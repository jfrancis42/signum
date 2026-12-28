#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
"""exercise.py: plays an exercise's traffic into Signum stations, one step at a time, for drills and training.

An example of exercise traffic generation (docs/md/example-exercise.md). A scenario file (JSON) lists the stations
and a series of timed steps ("Day 1, 06:00: the EOC activates"); each step holds items -- messages, files, form
definitions, form answers and shared status files -- from one named station to another. The script plays each step
into the stations when the operator presses Enter (or every --auto MINUTES), and Signum's syncs and bundles carry
the traffic as they would on the air. Every item it makes is marked EXERCISE.

How each kind of item goes in (docs/md/bundles.md, sync.md, forms.md):
  message  a text message (ICS-213 style when "ics213" is set) through the sending station's WebSocket API
           (msg_send): it arrives in the other station's Messages tab. A station without an API address gets the
           message as a text file in its outbox instead (as "file").
  file     a file dropped in the sending station's outbox, SYNC_ROOT/PEER/to/CALL/TAG-NAME: a bundle, routed
           station to station; it arrives in SYNC_ROOT/inbox/files/SENDER/ at the destination.
  shared   a file in the folder two neighbours sync, SYNC_ROOT/PEER/shared/exercise/NAME/..., written again in place
           at each step (a running log, a status board): the sync carries only the change.
  form     a form definition, saved at the sending station and sent to each destination (form_save, form_send).
  fill     a station's answers to a form (form_fill), to the form's destination; tried again at the next step
           while the form has not reached that station yet.

Stations: --training DIR (a network started with `signum-training start --dir DIR --scenario FILE`: the same
scenario file names the nodes and links), or --station CALL=SYNC_ROOT[@HOST:PORT] for each station (a real station,
or a signum-loopback-default pair: the API address is its --ws).

--reset wipes what earlier runs made, so a replay really transfers again: the generated files at every station (the
shared exercise folders, the outbox leftovers, what arrived in inbox/, the originals in sent/), each station's
sync state, content cache and partial transfers for the other exercise stations (SYNC_ROOT/.hf-sync/PEER/state.json,
cache/, partial/: without that, a second run finds every shared file's content in the cache and rebuilds it
locally instead of sending it), and, through the API, the exercise's messages and forms. Run it between syncs,
after the traffic has been delivered.

Usage:
  exercise.py SCENARIO (--training DIR | --station CALL=SYNC_ROOT[@HOST:PORT] ...) [--auto MINUTES] [--step N]
  exercise.py SCENARIO ... --reset [--yes]
  exercise.py SCENARIO --list

Suggested: SYNC_ROOT is a station's --sync-dir (default ~/.local/state/signum/sync); a training node's is
DIR/CALL/state/signum/sync. Standard library only (Python 3.7 or later).
"""
import argparse
import base64
import json
import os
import re
import shutil
import signal
import socket
import struct
import sys
import time

RESERVED = {"inbox", "sent", "maps"}


def say(msg):
    print(msg, flush=True)


# ---- a minimal WebSocket client (as signum-training's)
class WS:
    def __init__(self, hostport, timeout=10):
        host, _, port = hostport.rpartition(":")
        self.s = socket.create_connection((host or "127.0.0.1", int(port)), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall((f"GET / HTTP/1.1\r\nHost: {hostport}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            d = self.s.recv(4096)
            if not d:
                raise OSError("no WebSocket handshake")
            buf += d
        head, self.buf = buf.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise OSError("WebSocket refused: " + head.split(b"\r\n")[0].decode(errors="replace"))
        self.send({"type": "subscribe", "streams": ["sync"]})

    def send(self, obj):
        data = json.dumps(obj).encode()
        mask, n = os.urandom(4), len(data)
        hdr = bytes([0x81]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n) if n < 65536
                               else bytes([0x80 | 127]) + struct.pack(">Q", n))
        self.s.sendall(hdr + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def _need(self, n):
        while len(self.buf) < n:
            d = self.s.recv(65536)
            if not d:
                raise OSError("WebSocket closed")
            self.buf += d

    def recv(self, timeout):
        self.s.settimeout(timeout)
        try:
            while True:
                self._need(2)
                op, n, off = self.buf[0] & 0x0F, self.buf[1] & 0x7F, 2
                if n == 126:
                    self._need(4); n = struct.unpack(">H", self.buf[2:4])[0]; off = 4
                elif n == 127:
                    self._need(10); n = struct.unpack(">Q", self.buf[2:10])[0]; off = 10
                self._need(off + n)
                payload, self.buf = self.buf[off:off + n], self.buf[off + n:]
                if op == 8:
                    raise OSError("WebSocket closed")
                if op == 1:
                    try:
                        return json.loads(payload)
                    except ValueError:
                        pass
        except socket.timeout:
            return None

    def ask(self, obj, event, timeout=15):
        """Send obj; the data of the first sync event named `event` (None on timeout)."""
        self.send(obj)
        t0 = time.time()
        while time.time() - t0 < timeout:
            m = self.recv(max(0.1, timeout - (time.time() - t0)))
            if m and m.get("type") == "sync" and m.get("event") == event:
                return m.get("data") or {}
        return None

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


# ---------------------------------------------------------------- the scenario and the stations
class Exercise:
    def __init__(self, sc, stations):
        self.sc, self.st = sc, stations             # stations: CALL -> {"root": sync root, "api": "HOST:PORT" or ""}
        self.tag = sc["tag"].upper()
        self.marker = f"EXERCISE EXERCISE EXERCISE ({self.tag})"
        self.ws = {}
        self.pending = []                            # fills whose form has not reached the station yet

    def api(self, call):
        if not self.st[call]["api"]:
            return None
        if call not in self.ws:
            self.ws[call] = WS(self.st[call]["api"])
        return self.ws[call]

    def close(self):
        for w in self.ws.values():
            w.close()
        self.ws = {}

    def peers(self, call):
        root = self.st[call]["root"]
        return sorted(d for d in os.listdir(root) if not d.startswith(".") and d.lower() not in RESERVED
                      and os.path.isdir(os.path.join(root, d)))

    def outbox_folder(self, frm, to):
        """The sync folder whose outbox a file for `to` is dropped in: the destination's own when it is a neighbour,
        else the first neighbour (the folder does not choose the route: the router does)."""
        p = self.peers(frm)
        if not p:
            raise RuntimeError(f"{frm} has no sync folder for any station")
        return to if to in p else p[0]

    def wrap(self, item):
        """The item's text with the exercise markings (and the ICS-213 layout when asked for)."""
        body = item.get("text", "").strip("\n")
        if item.get("ics213"):
            nodes = {n["call"]: n for n in self.sc.get("nodes", [])}
            to_who = item.get("to_pos") or nodes.get(item["to"], {}).get("role", item["to"])
            fr_who = item.get("from_pos") or nodes.get(item["from"], {}).get("role", item["from"])
            date, _, tm = item.get("when", " ").partition(" ")
            lines = ["GENERAL MESSAGE (ICS 213)",
                     f"1. Incident name: {self.sc.get('incident', '')} (EXERCISE)",
                     f"2. To: {to_who} ({item['to']})",
                     f"3. From: {fr_who} ({item['from']})",
                     f"4. Subject: {item.get('subject', '')}",
                     f"5. Date: {date}   6. Time: {tm}",
                     "7. Message:"] + ["   " + l if l else "" for l in body.splitlines()]
            if item.get("approved"):
                lines.append(f"8. Approved by: {item['approved']}")
            if item.get("reply"):
                lines.append(f"9. Reply requested: {item['reply']}")
            body = "\n".join(lines)
        return f"{self.marker}\n{body}\n{self.marker}\n"

    def fname(self, item):
        n = item["name"]
        base = os.path.basename(n)
        pre = os.path.dirname(n)
        return os.path.join(pre, base if base.upper().startswith(self.tag + "-") else f"{self.tag}-{base}")

    @staticmethod
    def write(path, text):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = os.path.join(os.path.dirname(path), "." + os.path.basename(path) + ".tmp")
        with open(tmp, "w", encoding="utf-8") as f:
            f.write(text)
        os.replace(tmp, path)

    # ---- one item: a line saying what happened
    def play(self, item):
        k, frm = item["kind"], item["from"]
        if frm not in self.st:
            return f"  skipped {k} from {frm}: not one of the stations given"
        if k == "message":
            w = self.api(frm)
            text = self.wrap(item)
            subj = "EXERCISE: " + item.get("subject", "")
            if w is None:                                 # no API: the message as a file in the outbox
                return self.play(dict(item, kind="file", name=re.sub(r"[^A-Za-z0-9]+", "-", item.get("subject", "msg")).strip("-")[:40] + ".txt",
                                      text="Subject: " + subj + "\n\n" + text, _wrapped=True))
            d = w.ask({"type": "msg_send", "to": item["to"], "subject": subj, "text": text, "class": item.get("class", 4)}, "msg_result")
            if not d or not d.get("ok"):
                return f"  FAILED message {frm} -> {item['to']}: {(d or {}).get('error', 'no answer')}"
            return f"  message {frm} -> {item['to']}: {subj} ({len(text.encode())} B)"
        if k == "file":
            text = item["text"] if item.get("_wrapped") else self.wrap(item)
            peer = self.outbox_folder(frm, item["to"])
            p = os.path.join(self.st[frm]["root"], peer, "to", item["to"], self.fname(item))
            self.write(p, text)
            return f"  file    {frm} -> {item['to']}: {os.path.relpath(p, self.st[frm]['root'])} ({len(text.encode())} B)"
        if k == "shared":
            text = self.wrap(item)
            p = os.path.join(self.st[frm]["root"], item["with"], "shared", "exercise", self.sc["name"], item["name"])
            old = open(p, encoding="utf-8").read() if os.path.exists(p) else None
            if old == text:
                return f"  shared  {frm} <-> {item['with']}: {item['name']} unchanged"
            self.write(p, text)
            return f"  shared  {frm} <-> {item['with']}: {os.path.relpath(p, self.st[frm]['root'])} {'new' if old is None else 'rewritten'} ({len(text.encode())} B)"
        if k == "form":
            w = self.api(frm)
            if w is None:
                return f"  skipped form {item['form']['name']}: {frm} has no API address"
            d = w.ask({"type": "form_save", "text": json.dumps(item["form"])}, "form_result")
            if not d or not d.get("ok"):
                err = (d or {}).get("error", "no answer")
                if "already" not in err:
                    return f"  FAILED form {item['form']['name']} at {frm}: {err}"
            out = []
            for to in item["to"]:
                d = w.ask({"type": "form_send", "name": item["form"]["name"], "version": item["form"]["version"], "dst": to}, "form_result")
                out.append(to + ("" if d and d.get("ok") else f" (FAILED: {(d or {}).get('error', 'no answer')})"))
            return f"  form    {frm} -> {', '.join(out)}: {item['form']['name']} v{item['form']['version']}"
        if k == "fill":
            return self.fill(item)
        return f"  skipped: unknown kind {k}"

    def fill(self, item, again=False):
        w = self.api(item["from"])
        if w is None:
            return f"  skipped fill {item['form']} from {item['from']}: no API address"
        ans = dict(item["answers"])
        req = {"type": "form_fill", "name": item["form"], "version": item.get("version", 0), "answers": ans}
        if item.get("to"):
            req["dst"] = item["to"]
        d = w.ask(req, "form_result")
        if d and d.get("ok"):
            return f"  fill    {item['from']} -> {item.get('to') or 'the form' + chr(39) + 's destination'}: {item['form']}" + (" (held over from an earlier step)" if again else "") + f" ({d.get('bytes', '?')} B)"
        err = (d or {}).get("error", "no answer")
        if not err.startswith("no form"):
            return f"  FAILED fill {item['form']} from {item['from']}: {err}"
        self.pending.append(item)
        return f"  WAITING fill {item['form']} from {item['from']}: {err} (the form may not have reached it yet: tried again at the next step)"

    def step(self, i):
        s = self.sc["steps"][i]
        out = []
        held, self.pending = self.pending, []
        for it in held:
            out.append(self.fill(it, again=True))
        for it in s["items"]:
            try:
                out.append(self.play(it))
            except (OSError, RuntimeError, KeyError) as e:
                out.append(f"  FAILED {it.get('kind')} from {it.get('from')}: {e}")
                self.ws.pop(it.get("from"), None)
        return out

    # ---- --reset
    def reset_plan(self):
        """(paths to delete, what the API will do)."""
        tag, calls = self.tag + "-", set(self.st)
        paths = []
        def files(d, pred):
            if os.path.isdir(d):
                for dp, _, fs in os.walk(d):
                    for f in fs:
                        if pred(os.path.join(dp, f), f):
                            paths.append(os.path.join(dp, f))
        def marked(p, _f):
            try:
                with open(p, "rb") as fh:
                    return self.marker.encode() in fh.read(1 << 20)
            except OSError:
                return False
        forms = [it["form"]["name"] for s in self.sc["steps"] for it in s["items"] if it["kind"] == "form"]
        for c, x in self.st.items():
            r = x["root"]
            for p in self.peers(c):
                d = os.path.join(r, p, "shared", "exercise", self.sc["name"])
                if os.path.exists(d):
                    paths.append(d)
                files(os.path.join(r, p, "to"), lambda q, f: os.path.basename(f).upper().startswith(tag) or
                      (f.endswith(".signum-status") and f.upper().startswith(tag)))
                if p in calls:
                    for n in ("state.json", "cache", "partial"):
                        q = os.path.join(r, ".hf-sync", p, n)
                        if os.path.exists(q):
                            paths.append(q)
            files(os.path.join(r, "inbox", "files"), lambda q, f: f.upper().startswith(tag))
            files(os.path.join(r, "inbox", "messages"), marked)
            files(os.path.join(r, "inbox", "mail"), marked)
            files(os.path.join(r, "inbox", "forms"), lambda q, f: any(f.startswith(n + "-") for n in forms))
            files(os.path.join(r, "sent"), lambda q, f: tag in f.upper())
        return paths, forms

    def reset(self, yes):
        paths, forms = self.reset_plan()
        api = [c for c in self.st if self.st[c]["api"]]
        say(f"--reset deletes {len(paths)} files and folders:")
        for p in paths:
            say("  " + p)
        if api:
            say(f"and, through the API of {', '.join(api)}: the messages marked {self.tag} (for good) and the forms {', '.join(forms) or '(none)'}")
        if not yes and input("Go ahead? [y/N] ").strip().lower()[:1] != "y":
            say("nothing deleted")
            return
        for p in paths:
            shutil.rmtree(p) if os.path.isdir(p) and not os.path.islink(p) else os.remove(p)
        for c in api:
            try:
                w = self.api(c)
                d = w.ask({"type": "msg_list"}, "messages") or {}
                ins = [m["id"] for m in d.get("inbox", []) if self.marker in (m.get("text") or "") or self.tag in (m.get("subject") or "")]
                outs = [m["sid"] for m in d.get("sent", []) if self.marker in (m.get("text") or "")]
                if ins or outs:
                    r = w.ask({"type": "msg_purge", "in": ins, "out": outs}, "msg_result") or {}
                    say(f"  {c}: {len(ins)} received and {len(outs)} sent messages purged" + ("" if r.get("ok", True) else f" ({r.get('error')})"))
                for n in forms:
                    w.ask({"type": "form_delete", "name": n, "version": 0}, "form_result")
            except OSError as e:
                say(f"  {c}: API not reachable ({e}): its Messages tab and form library keep the exercise's items")
        self.close()
        say("reset: the next sync between the exercise stations is a first sync, and every item travels again")


def stations_from(a, sc):
    st = {}
    if a.training:
        t = json.load(open(os.path.join(os.path.expanduser(a.training), "training.json")))
        for n in t["nodes"]:
            st[n["call"].upper()] = {"root": os.path.join(n["dir"], "state", "signum", "sync"), "api": f"127.0.0.1:{n['gui']}"}
    for s in a.station or []:
        call, _, rest = s.partition("=")
        m = re.fullmatch(r"(.*?)(?:@([^@/]*:\d+))?", rest)
        st[call.upper()] = {"root": os.path.expanduser(m.group(1)), "api": m.group(2) or ""}
    for c, x in st.items():
        if not os.path.isdir(x["root"]):
            sys.exit(f"{c}: no sync root at {x['root']}")
    need = {it[k] for s in sc["steps"] for it in s["items"] for k in ("from",) if k in it}
    missing = sorted(need - set(st))
    if missing:
        say(f"note: no station given for {', '.join(missing)}: their items are skipped")
    return st


def main():
    ap = argparse.ArgumentParser(description="Plays an exercise scenario's traffic into Signum stations, a step at a time.",
                                 epilog="Guide: docs/md/example-exercise.md. A sample scenario: examples/exercise/spring-storm.json.")
    ap.add_argument("scenario", help="the scenario file (JSON, format signum-exercise)")
    ap.add_argument("--training", metavar="DIR", help="the stations of a signum-training network started from DIR")
    ap.add_argument("--station", action="append", metavar="CALL=SYNC_ROOT[@HOST:PORT]", help="a station: its sync root, and its WebSocket API (repeat for each)")
    ap.add_argument("--auto", type=float, metavar="MINUTES", help="play a step every MINUTES instead of waiting for Enter")
    ap.add_argument("--step", type=int, default=1, help="the first step to play (default 1)")
    ap.add_argument("--reset", action="store_true", help="wipe what earlier runs made, then exit (see the top of the file)")
    ap.add_argument("--yes", action="store_true", help="--reset without asking")
    ap.add_argument("--list", action="store_true", help="list the steps and items, play nothing")
    a = ap.parse_args()
    sc = json.load(open(a.scenario, encoding="utf-8"))
    if sc.get("format") != "signum-exercise" or sc.get("version") != 1:
        sys.exit(f"{a.scenario}: not a signum-exercise version 1 file")
    if not re.fullmatch(r"[A-Za-z0-9]{2,12}", sc.get("tag", "")):
        sys.exit(f"{a.scenario}: tag: 2-12 letters and digits")
    steps = sc["steps"]
    if a.list:
        for i, s in enumerate(steps, 1):
            say(f"step {i}: {s['title']}")
            for it in s["items"]:
                what = it["form"] if it["kind"] == "fill" else it.get("subject") or it.get("name") or it["form"]["name"]
                to = it.get("to") or it.get("with") or "the form's destination"
                say(f"  {it['kind']:8} {it['from']} -> {', '.join(to) if isinstance(to, list) else to}: {what}")
        return 0
    if not (a.training or a.station):
        ap.error("give the stations: --training DIR or --station CALL=SYNC_ROOT[@HOST:PORT]")
    ex = Exercise(sc, stations_from(a, sc))
    if a.reset:
        ex.reset(a.yes)
        return 0
    if not (1 <= a.step <= len(steps)):
        ap.error(f"--step: 1 to {len(steps)}")
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
    say(f"{sc.get('title', sc['name'])}: {len(steps)} steps, stations {', '.join(sorted(ex.st))}")
    say("EVERY ITEM IS MARKED EXERCISE." + (" " + sc["note"] if sc.get("note") else "") + "\n")
    try:
        for i in range(a.step - 1, len(steps)):
            if stop:
                break
            if a.auto:
                if i > a.step - 1:
                    t = time.time() + a.auto * 60
                    while not stop and time.time() < t:
                        time.sleep(1)
                    if stop:
                        break
            else:
                try:
                    input(f"<Enter> to play step {i + 1} of {len(steps)}: {steps[i]['title']} ... ")
                except EOFError:
                    break
            say(f"step {i + 1}: {steps[i]['title']}")
            for l in ex.step(i):
                say(l)
            say("")
        else:
            say("ENDEX: every step played." + (f" {len(ex.pending)} form answers never found their form." if ex.pending else ""))
    except KeyboardInterrupt:
        pass
    ex.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
