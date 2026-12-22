#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
"""status-roundup.py: send a "Station status" form to a group and collect the answers (docs/md/example-status-roundup.md).

HQ runs this against its own Signum (the WebSocket API, ws://127.0.0.1:8770/ by default). It puts the form
(station-status.json beside this script, or --form FILE) in the station's form library, sends it to every
destination given with --to (group labels such as @ALL-NM, or call signs), then watches the reports come back and
prints a one-line summary each time one arrives:

  12 of 15 answered, 3 on generator, 1 without power, 2 without water, 4 radio only, 37 people OK

When everyone has answered, or --wait runs out, it writes the answers as CSV (--csv FILE: one row per station,
the latest report from each, then the stations that have not answered) and exits. "collect" does only the second
half: no form is sent, the reports already here (and any that arrive within --wait) are summarised.

Usage:
  status-roundup.py send --to @ALL-NM[,N0ABC,...] [--wait MINUTES] [--csv FILE] [--url URL] [--auth USER:PASS]
  status-roundup.py collect [--since HOURS] [--wait MINUTES] [--csv FILE] [--url URL]

The form's reports come back to --dest (default: this station's own call sign). Who counts as "expected" is
Signum's: every station the form was sent to by call sign, and every holder of a label it was sent to, as this
station's node records know them (form_results' "silent" list). Talks the JSON WebSocket API of src/web/README.md
("forms": form_save, form_send, form_results, and the "form" events). Standard library only (Python 3.7 or later):
it carries its own minimal WebSocket client.
"""
import argparse
import base64
import csv
import datetime as dt
import hashlib
import json
import os
import select
import socket
import struct
import sys
import time
import urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))


def log(msg):
    print(dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M:%SZ"), msg, flush=True)


# ---------------------------------------------------------------- a minimal WebSocket client (RFC 6455)

class WS:
    """Just enough RFC 6455 for Signum's JSON API: one connection, text frames out (masked), frames in."""

    def __init__(self, url, auth=None, timeout=10):
        u = urllib.parse.urlsplit(url)
        if u.scheme != "ws":
            raise ValueError("a ws:// URL (Signum has no TLS: use an SSH tunnel to reach another computer)")
        host, port = u.hostname or "127.0.0.1", u.port or 80
        path = (u.path or "/") + ("?" + u.query if u.query else "")
        self.s = socket.create_connection((host, port), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        hdr = ["GET %s HTTP/1.1" % path, "Host: %s:%d" % (host, port), "Upgrade: websocket", "Connection: Upgrade",
               "Sec-WebSocket-Key: " + key, "Sec-WebSocket-Version: 13"]
        if auth:
            hdr.append("Authorization: Basic " + base64.b64encode(auth.encode()).decode())
        self.s.sendall(("\r\n".join(hdr) + "\r\n\r\n").encode())
        resp = b""
        while b"\r\n\r\n" not in resp:
            c = self.s.recv(4096)
            if not c:
                raise ConnectionError("closed during the WebSocket handshake")
            resp += c
        head, self.buf = resp.split(b"\r\n\r\n", 1)
        lines = head.decode("latin-1").split("\r\n")
        if len(lines[0].split()) < 2 or lines[0].split()[1] != "101":
            raise ConnectionError("the WebSocket upgrade was refused: " + lines[0])
        want = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        if not any(l.lower().startswith("sec-websocket-accept:") and l.split(":", 1)[1].strip() == want for l in lines[1:]):
            raise ConnectionError("bad Sec-WebSocket-Accept in the answer")
        self.s.settimeout(60)                         # (inside a frame; waiting for one uses select)

    def _read(self, n):
        while len(self.buf) < n:
            c = self.s.recv(65536)
            if not c:
                raise ConnectionError("the connection closed")
            self.buf += c
        d, self.buf = self.buf[:n], self.buf[n:]
        return d

    def _frame(self, op, data):
        n = len(data)
        h = bytes([0x80 | op]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n) if n < 65536
                                  else bytes([0x80 | 127]) + struct.pack(">Q", n))
        m = os.urandom(4)
        self.s.sendall(h + m + bytes(b ^ m[i & 3] for i, b in enumerate(data)))

    def send(self, obj):
        self._frame(1, json.dumps(obj).encode())

    def recv(self, timeout=None):
        """The next JSON message from Signum, or None after `timeout` seconds without one."""
        end = None if timeout is None else time.monotonic() + timeout
        msg, fop = b"", None
        while True:
            if not self.buf and fop is None:
                left = None if end is None else max(0.0, end - time.monotonic())
                if not select.select([self.s], [], [], left)[0]:
                    return None
            b0, b1 = self._read(2)
            op, n = b0 & 15, b1 & 127
            if n == 126:
                n = struct.unpack(">H", self._read(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", self._read(8))[0]
            mask = self._read(4) if b1 & 128 else None
            data = self._read(n)
            if mask:
                data = bytes(b ^ mask[i & 3] for i, b in enumerate(data))
            if op == 8:
                raise ConnectionError("Signum closed the connection")
            if op == 9:
                self._frame(10, data)
                continue
            if op in (1, 2):
                fop, msg = op, data
            elif op == 0:
                msg += data
            else:
                continue
            if b0 & 0x80:
                done, fop = fop, None
                if done == 1:
                    try:
                        return json.loads(msg.decode("utf-8", "replace"))
                    except ValueError:
                        pass
                msg = b""


def connect(url, auth):
    """Connect, log in if asked, and return (ws, our call sign) from the hello."""
    ws = WS(url, auth)
    while True:
        m = ws.recv(15)
        if m is None:
            raise ConnectionError("no hello from Signum")
        if m.get("type") == "hello" and m.get("auth") == "required":
            if not auth:
                raise ConnectionError("Signum wants a login: --auth USER:PASS")
            u, _, p = auth.partition(":")
            ws.send({"type": "auth", "user": u, "pass": p})
        elif m.get("type") == "hello":
            if m.get("modem_only") or not m.get("build", {}).get("network", True):
                raise ConnectionError("this Signum is the modem-only build: it has no forms")
            # the answers to form_* requests are "sync" events, a stream no client gets until it asks for it (this
            # replaces the default list, so the front panel's 20 updates a second stop too)
            ws.send({"type": "subscribe", "streams": ["sync"]})
            return ws, m.get("mycall", "")
        elif m.get("type") == "error":
            raise ConnectionError(m.get("error", "refused"))


def sync_event(ws, event, timeout, pred=lambda d: True, on_other=None):
    """Wait for {"type":"sync","event":EVENT} whose data passes pred; other messages go to on_other."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        m = ws.recv(max(0.1, end - time.monotonic()))
        if m is None:
            break
        if m.get("type") == "sync" and m.get("event") == event and pred(m.get("data") or {}):
            return m["data"]
        if on_other:
            on_other(m)
    raise TimeoutError("no %s answer from Signum within %d s" % (event, timeout))


def form_result(ws, op, timeout=15):
    """The form_result that answers our last request of this op (form_save, form_send)."""
    d = sync_event(ws, "form_result", timeout, lambda d: (d.get("request") or {}).get("op") == op)
    return d.get("ok"), d.get("error", ""), d


# ---------------------------------------------------------------- the round-up

def summary(r, choice_fields):
    """ "12 of 15 answered, 3 on generator, ..." from a form_results answer."""
    st, silent = r.get("stations", []), r.get("silent", [])
    n, total = len(st), len(st) + len(silent)
    parts = ["%d of %d answered" % (n, total) if total else "%d answered" % n]
    count = lambda fid, val: sum(1 for s in st if (s.get("answers") or {}).get(fid) == val)
    for fid, val, words in choice_fields:
        k = count(fid, val)
        if k:
            parts.append("%d %s" % (k, words))
    people = [s["answers"]["people"] for s in st if isinstance((s.get("answers") or {}).get("people"), (int, float))]
    if people:
        parts.append("%g people OK" % sum(people))
    return ", ".join(parts)


# the summary's wording for the shipped form; a form of your own still works (only these words are left out)
WORDS = [("power", "generator", "on generator"), ("power", "off", "without power"), ("water", "no", "without water"),
         ("water", "limited", "on limited water"), ("comms", "radio only", "radio only")]


def pos_text(p):
    if not p:
        return ""
    return p.get("grid") or "%s,%s" % (p.get("lat"), p.get("lon"))


def write_csv(path, r, fields):
    """One row per station (its latest report), then the silent stations."""
    tmp = path + ".tmp"
    with open(tmp, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["station", "time_utc", "age_min", "verified", "position"] + [fd["label"] or fd["id"] for fd in fields])
        for s in sorted(r.get("stations", []), key=lambda s: s.get("call", "")):
            a = s.get("answers") or {}
            t = dt.datetime.fromtimestamp(s.get("t", 0), dt.timezone.utc).strftime("%Y-%m-%d %H:%M:%S")
            row = [s.get("call", ""), t, round(s.get("age_s", 0) / 60), "yes" if s.get("verified") else s.get("sig") or "no",
                   pos_text(s.get("pos"))]
            for fd in fields:
                v = a.get(fd["id"])
                row.append("; ".join(v) if isinstance(v, list) else pos_text(v) if isinstance(v, dict) else "" if v is None else v)
            w.writerow(row)
        for s in sorted(r.get("silent", []), key=lambda s: s.get("call", "")):
            w.writerow([s.get("call", ""), "", "", "", pos_text(s.get("pos")), "(no answer)"] + [""] * (len(fields) - 1))
    os.replace(tmp, path)


def main():
    ap = argparse.ArgumentParser(
        description="Send the Station status form to a group and collect the answers into a CSV and a one-line summary.",
        epilog="Examples: status-roundup.py send --to @ALL-NM --wait 120 --csv ~/status-$(date -u +%%Y%%m%%dT%%H%%MZ).csv ; "
               "status-roundup.py collect --since 6 --csv ~/status.csv")
    ap.add_argument("mode", choices=["send", "collect"], help="send: the form, then collect; collect: only report what came back")
    ap.add_argument("--to", default="", help="send: where the form goes, comma-separated: @labels and/or call signs")
    ap.add_argument("--form", default=os.path.join(HERE, "station-status.json"), help="the form definition (default: station-status.json beside this script)")
    ap.add_argument("--dest", default="", help="where the reports come back to (default: this station's call sign)")
    ap.add_argument("--wait", type=float, default=0, help="minutes to keep collecting (0, the default: send mode waits 60, collect mode not at all); "
                    "stops early when every expected station has answered")
    ap.add_argument("--since", type=float, default=None, help="only reports filled in during the last HOURS (default: send mode, from now; collect mode, 24)")
    ap.add_argument("--csv", default="", help="write the answers here as CSV at the end (e.g. ~/status-roundup.csv)")
    ap.add_argument("--url", default="ws://127.0.0.1:8770/", help="the station's WebSocket API (default ws://127.0.0.1:8770/)")
    ap.add_argument("--auth", default=os.environ.get("SIGNUM_WS_AUTH", ""), help="USER:PASS for --ws-auth (or env SIGNUM_WS_AUTH)")
    a = ap.parse_args()
    if a.mode == "send" and not a.to:
        ap.error("send: --to @LABEL or CALL[,...]")
    wait_min = a.wait if a.wait > 0 else (60 if a.mode == "send" else 0)
    try:
        text = open(os.path.expanduser(a.form), encoding="utf-8").read()
        form = json.loads(text)
        name, version = form["name"], int(form["version"])
    except (OSError, ValueError, KeyError) as e:
        ap.error("--form: %s" % e)

    try:
        ws, me = connect(a.url, a.auth)
    except (OSError, ConnectionError, ValueError) as e:
        log("cannot reach Signum at %s: %s" % (a.url, e))
        return 1
    log("connected to %s at %s" % (me or "(no call sign)", a.url))
    start = time.time()

    if a.mode == "send":
        # the reports come back here: the form's dest is filled in (a form with its own "dest" keeps it unless --dest)
        dest = a.dest or form.get("dest") or me
        if form.get("dest") != dest:
            form["dest"] = dest
            text = json.dumps(form, ensure_ascii=False)
        ws.send({"type": "form_save", "text": text})
        ok, err, _ = form_result(ws, "save")
        if not ok:
            log("the form was refused: %s" % err)   # e.g. the same name and version with other content: raise "version"
            return 1
        log("form %s v%d in the library (reports to %s)" % (name, version, dest))
        for d in [x.strip() for x in a.to.split(",") if x.strip()]:
            ws.send({"type": "form_send", "name": name, "version": version, "dst": d})
            ok, err, r = form_result(ws, "send")
            log(("sent to %s (bundle %s)" % (d, r.get("id"))) if ok else ("NOT sent to %s: %s" % (d, err)))
        since = int(start) - 60 if a.since is None else int(start - a.since * 3600)
    else:
        since = int(start - (24 if a.since is None else a.since) * 3600)

    def results():
        ws.send({"type": "form_results", "form": name, "latest": True, "since": since, "tag": "roundup"})
        try:
            return sync_event(ws, "form_results", 15, lambda d: d.get("tag") == "roundup" and d.get("form") == name)
        except TimeoutError:
            # an unknown form is answered by a form_result with ok false, not form_results
            log("no results for form %s (is it in this station's library?)" % name)
            return None

    ws.send({"type": "form_get", "name": name, "version": 0})
    try:
        fields = sync_event(ws, "form_def", 15, lambda d: (d.get("def") or {}).get("name") == name)["def"]["fields"]
    except TimeoutError:
        log("form %s is not in this station's library" % name)
        return 1
    r = results()
    if r is None:
        return 1
    log(summary(r, WORDS))
    end = time.monotonic() + wait_min * 60
    try:
        while time.monotonic() < end and (r.get("silent") or not r.get("stations")):
            m = ws.recv(max(0.1, min(60.0, end - time.monotonic())))
            # a report that arrives is a "form" event "fill" (docs/md/forms.md "What arrives"); a slow re-ask every
            # minute too, for reports decoded later (a form that arrived after its reports)
            if m is None or (m.get("type") == "sync" and m.get("event") == "form" and (m.get("data") or {}).get("form") == name
                             and m["data"].get("event") in ("fill", "definition")):
                if m is not None:
                    log("%s: %s" % (m["data"].get("src"), m["data"].get("detail")))
                n0 = len(r.get("stations", []))
                r = results() or r
                if m is not None or len(r.get("stations", [])) != n0:
                    log(summary(r, WORDS))
    except KeyboardInterrupt:
        pass
    except ConnectionError as e:
        log("lost Signum: %s" % e)
    if a.csv:
        path = os.path.expanduser(a.csv)
        write_csv(path, r, fields)
        log("wrote %s" % path)
    print(summary(r, WORDS), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
