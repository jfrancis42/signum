#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
"""auto-responder.py: answer Signum messages by keyword (docs/md/example-auto-responder.md).

Connects to a station's WebSocket API (ws://127.0.0.1:8770/ by default), waits for messages that arrive in its
Messages inbox (the "msg_in" event) and answers those whose first word is a keyword:

  HELP   the list of keywords
  WX     the newest weather reading in --wx-dir, in one line (the JSON files of examples/weather-station)
  PROP   the newest space-weather bulletin this station holds (it must receive @SPACEWX: docs/md/gateways.md)
  PING   PONG, with how long the message took to get here

The keyword is the first word of the subject, or of the text when there is no subject; case does not matter.
Anything else gets no answer (unless --help-on-unknown). The answer goes back to the sender with msg_send, as an
ordinary message that waits for the next link to that station like any other.

What it never answers (so two responders, or a responder and a mailing list, cannot talk to each other forever):
its own messages; messages from internet addresses; files; anything whose subject or first line starts with
"[auto]" (every answer it sends starts so) or "Auto:", or that says "Auto-Submitted:"; and more than --per-sender
answers to one station in --window minutes (default 3 in 60), or --max-per-hour in all. Receipts are not
messages in Signum (they never reach the inbox), so they are never answered. Messages already in the inbox when
it starts are left alone. Every decision is logged, one line each, to standard output (or --log FILE).

The legal side (U.S.: 47 CFR 97.221): an answer sent while nobody is at the station is a transmission under
automatic control. Read the guide page before running it unattended on HF.

Usage:
  auto-responder.py [--url ws://127.0.0.1:8770/] [--auth USER:PASS] [--wx-dir DIR] [--log FILE]
                    [--per-sender N] [--window MIN] [--max-per-hour N] [--class 4] [--help-on-unknown] [--dry-run]

--wx-dir is the folder the weather files arrive in, e.g. ~/.local/state/signum/sync/FIELD1/shared/weather/nyc
(searched recursively for wx-*.json). Standard library only (Python 3.7 or later): it carries its own minimal
WebSocket client.
"""
import argparse
import base64
import collections
import datetime as dt
import glob
import hashlib
import json
import os
import select
import signal
import socket
import struct
import sys
import time
import urllib.parse

MARK = "[auto]"                                   # starts every answer; a message starting so is never answered
LOGF = None


def log(msg):
    line = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M:%SZ") + " " + msg
    print(line, flush=True, file=LOGF or sys.stdout)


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
    """Connect, log in if asked, subscribe to the sync events, and return (ws, our call sign)."""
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
                raise ConnectionError("this Signum is the modem-only build: it has no messages")
            ws.send({"type": "subscribe", "streams": ["sync"]})   # msg_in, messages, spacewx: all "sync" events
            return ws, m.get("mycall", "").upper()
        elif m.get("type") == "error":
            raise ConnectionError(m.get("error", "refused"))


# ---------------------------------------------------------------- the answers

def ago(seconds):
    s = max(0, int(seconds))
    return "%d s" % s if s < 120 else "%d min" % (s // 60) if s < 7200 else "%.1f h" % (s / 3600)


def wx_line(wx_dir):
    """The newest wx-*.json under wx_dir (examples/weather-station's files) as one line, or why there is none."""
    if not wx_dir:
        return "WX: no weather data at this station"
    files = glob.glob(os.path.join(wx_dir, "**", "wx-*.json"), recursive=True)
    if not files:
        return "WX: no weather readings here yet"
    f = max(files, key=lambda p: (os.path.basename(p).rsplit("-", 1)[-1], os.path.getmtime(p)))   # (named by UTC time)
    try:
        r = json.load(open(f, encoding="utf-8"))
    except (OSError, ValueError) as e:
        return "WX: the newest reading cannot be read (%s)" % e
    t, p, w, rain = r.get("temperature") or {}, r.get("pressure") or {}, r.get("wind") or {}, r.get("rain_last_hour") or {}
    parts = []
    if t.get("c") is not None:
        parts.append("%s C / %s F" % (t["c"], t.get("f")))
    if p.get("hpa") is not None:
        parts.append("%s hPa" % p["hpa"])
    if r.get("humidity_pct") is not None:
        parts.append("RH %s%%" % r["humidity_pct"])
    if w.get("kmh") is not None:
        parts.append("wind %s km/h %s" % (w["kmh"], w.get("dir") or ""))
    if rain.get("mm") is not None:
        parts.append("rain %s mm/h" % rain["mm"])
    when = (r.get("sampled") or "?").replace("T", " ")
    name = os.path.basename(f)[3:].rsplit("-", 1)[0]       # wx-NAME-YYYYMMDDTHHMMSSZ.json
    return "WX %s at %s: %s" % (name, when, ", ".join(parts) or "no values")


def prop_line(ws, me, other):
    """The newest space-weather bulletin this station holds, as one line."""
    ws.send({"type": "spacewx_get"})
    end = time.monotonic() + 10
    while time.monotonic() < end:
        m = ws.recv(max(0.1, end - time.monotonic()))
        if m is None:
            break
        if m.get("type") == "sync" and m.get("event") == "spacewx" and (m.get("data") or {}).get("event") == "current":
            b = m["data"].get("bulletin")
            if not b:
                return "PROP: no space-weather data at %s (it does not receive @SPACEWX)" % me
            alerts = ", ".join(x.get("code", "") for x in b.get("alerts") or [])
            return "PROP %s%s (observed %s ago, bulletin from %s%s)" % (
                b.get("text", ""), "; alerts " + alerts if alerts else "", ago(time.time() - b.get("t", 0)), b.get("src", "?"),
                "" if b.get("verified") or not b.get("signed") else ", not verified")
        other.append(m)                                # (a message that arrived meanwhile: handled after this)
    return "PROP: the station did not answer"


HELP = "HELP: send one word as the subject or first word: HELP (this), WX (latest weather), PROP (space weather), PING"


def first_word(item):
    s = (item.get("subject") or "").strip() or (item.get("text") or "").strip()
    w = s.split(None, 1)[0] if s else ""
    return w.strip(".,:;!?").upper()


def why_not(item, me):
    """Why this item must not be answered ("" = answer it)."""
    src, frm = (item.get("src") or "").upper(), (item.get("from") or "").upper()
    head = ((item.get("subject") or "") + "\n" + (item.get("text") or "")).lstrip()
    if item.get("kind") not in ("msg", "mail"):
        return "a %s, not a message" % item.get("kind")
    if src == me or frm == me:
        return "from this station"
    if "@" in frm:
        return "from an internet address"
    if not frm:
        return "no sender"
    low = head.lower()
    if low.startswith(MARK) or low.startswith("auto:") or MARK in (item.get("subject") or "").lower() or "auto-submitted:" in low:
        return "an automatic message"
    return ""


def main():
    global LOGF
    ap = argparse.ArgumentParser(description="Answer Signum messages by keyword: HELP, WX, PROP, PING.",
                                 epilog="Example: auto-responder.py --wx-dir ~/.local/state/signum/sync/FIELD1/shared/weather/nyc "
                                        "--log ~/.local/state/signum/auto-responder.log")
    ap.add_argument("--url", default="ws://127.0.0.1:8770/", help="the station's WebSocket API (default ws://127.0.0.1:8770/)")
    ap.add_argument("--auth", default=os.environ.get("SIGNUM_WS_AUTH", ""), help="USER:PASS for --ws-auth (or env SIGNUM_WS_AUTH)")
    ap.add_argument("--wx-dir", default="", help="where the weather files are (searched recursively for wx-*.json)")
    ap.add_argument("--per-sender", type=int, default=3, help="at most this many answers to one station per --window (default 3)")
    ap.add_argument("--window", type=float, default=60, help="minutes (default 60)")
    ap.add_argument("--max-per-hour", type=int, default=20, help="at most this many answers in all per hour (default 20)")
    ap.add_argument("--class", dest="prio", type=int, default=4, choices=[3, 4, 5], help="the answers' class (default 4, routine)")
    ap.add_argument("--help-on-unknown", action="store_true", help="answer an unknown first word with the HELP line (default: no answer)")
    ap.add_argument("--dry-run", action="store_true", help="log what would be answered, send nothing")
    ap.add_argument("--log", default="", help="append the log here instead of standard output")
    a = ap.parse_args()
    if a.log:
        LOGF = open(os.path.expanduser(a.log), "a", buffering=1, encoding="utf-8")
    a.wx_dir = os.path.expanduser(a.wx_dir)
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
    sent_to = collections.defaultdict(collections.deque)   # call -> times of our answers
    sent_all = collections.deque()
    pause = 5
    while not stop:
        try:
            ws, me = connect(a.url, a.auth)
        except (OSError, ConnectionError, ValueError) as e:
            log("cannot reach Signum at %s: %s (again in %d s)" % (a.url, e, pause))
            for _ in range(pause):
                if stop:
                    break
                time.sleep(1)
            pause = min(pause * 2, 300)
            continue
        pause = 5
        if not me or me == "N0CALL":
            log("the station has no call sign of its own (%s): not answering anything" % (me or "none"))
            return 1
        log("answering messages to %s (%s)%s" % (me, a.url, ", dry run" if a.dry_run else ""))
        pending = []
        try:
            while not stop:
                m = pending.pop(0) if pending else ws.recv(1.0)
                if m is None or m.get("type") != "sync":
                    continue
                if m.get("event") == "msg_result" and (m.get("data") or {}).get("op") == "msg_send":
                    d = m["data"]
                    if not d.get("ok"):
                        log("an answer was NOT sent: %s" % d.get("error"))
                    continue
                if m.get("event") != "msg_in":
                    continue
                item = m.get("data") or {}
                frm = (item.get("from") or item.get("src") or "").upper()
                what = "%s %s from %s" % (item.get("kind"), item.get("id", "")[:8], frm)
                why = why_not(item, me)
                if why:
                    log("%s: not answered: %s" % (what, why))
                    continue
                word = first_word(item)
                if word not in ("HELP", "WX", "PROP", "PING") and not a.help_on_unknown:
                    log("%s: not answered: no keyword (%r)" % (what, word[:20]))
                    continue
                now = time.time()
                q = sent_to[frm]
                while q and now - q[0] > a.window * 60:
                    q.popleft()
                while sent_all and now - sent_all[0] > 3600:
                    sent_all.popleft()
                if len(q) >= a.per_sender:
                    log("%s: not answered: %d answers to %s in the last %g min already" % (what, len(q), frm, a.window))
                    continue
                if len(sent_all) >= a.max_per_hour:
                    log("%s: not answered: %d answers in the last hour already" % (what, len(sent_all)))
                    continue
                if word == "WX":
                    body = wx_line(a.wx_dir)
                elif word == "PROP":
                    body = prop_line(ws, me, pending)
                elif word == "PING":
                    body = "PONG from %s at %s; your message took %s" % (me, dt.datetime.now(dt.timezone.utc).strftime("%H:%M:%SZ"),
                                                                       ago(now - item.get("t", now)))
                else:
                    body = HELP
                text = MARK + " " + body
                req = {"type": "msg_send", "to": [frm], "text": text, "class": a.prio, "in_reply_to": item.get("id", "")}
                if item.get("kind") == "mail":         # mail is answered as mail (a subject makes it mail)
                    req["subject"] = MARK + " Re: " + (item.get("subject") or word)[:60]
                if a.dry_run:
                    log("%s: %s: would answer: %s" % (what, word, text))
                    continue
                ws.send(req)
                q.append(now)
                sent_all.append(now)
                log("%s: %s: answered: %s" % (what, word, text))
        except KeyboardInterrupt:
            stop.append(1)
        except (OSError, ConnectionError) as e:
            log("lost Signum: %s (reconnecting)" % e)
            time.sleep(2)
    log("stopped")
    return 0


if __name__ == "__main__":
    sys.exit(main())
