#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
"""bulletin.py: a daily bulletin, sent to a label (every member of a club, say) through Signum's network.

An example of one-to-many distribution over store-and-forward (docs/md/example-bulletins.md). Once a day (or at
the UTC times given with --at, or once with --once) it takes the day's bulletin from a source, puts a short header
on it (who, when, until when), and hands it to Signum for a label such as @ALL-CLUB. Signum's bundles then carry
it to every member, station to station, at the bulk priority, while the scheduled syncs run. It runs on its own
timer until stopped (Ctrl-C or SIGTERM); it needs no cron.

Sources (--from or --swpc):
  --from FILE         a text file the club keeps up to date: sent when its text changed since the last bulletin
  --from DIR          a folder of dated files the club writes (bulletin-2026-12-22.txt, 20261222.txt, ...):
                      the file with today's date (local time) is sent, once
  --swpc PRODUCT      at a station with internet: a NOAA Space Weather Prediction Center text product, fetched
                      from services.swpc.noaa.gov (public, no key): 3-day-forecast (the default), wwv,
                      discussion, 27-day-outlook

Two ways to hand it to Signum (--via):
  outbox (the default)  the bulletin is written into the outbox, SYNC_ROOT/PEER/to/@LABEL/bulletin-NAME.txt, and
                        Signum takes it from there within a minute (docs/md/bundles.md "Sending something").
                        Always the same file name, so a newer bulletin replaces an older one still on its way,
                        and every member's copy (SYNC_ROOT/inbox/files/SENDER/bulletin-NAME.txt) is the newest.
                        The priority comes from the folder's .signum-priority: this script adds the line
                        `to/@LABEL/* = 5 expire=1440m` (bulk, --expire hours) there if no line names that folder
                        yet; after that every copy still on its way is deleted (docs/md/bundles.md "Expiry").
  api                   the bulletin goes as a message through the WebSocket API (bundle_send) with a lifetime
                        of --expire hours (default 24): after that every copy still on its way is deleted, and it
                        is never delivered late. Arrives in each member's Messages tab and inbox/messages/SENDER/.

Usage:
  bulletin.py --to @LABEL (--from FILE|DIR | --swpc PRODUCT) [--via outbox --sync-root DIR --peer PEER]
              [--via api --api HOST:PORT] [--at HH:MM[,HH:MM]] [--once] [--expire HOURS] [--name NAME]

Suggested paths: --sync-root is Signum's --sync-dir, by default ~/.local/state/signum/sync; --peer is any station
this one syncs with (the folder SYNC_ROOT/PEER exists); --api is Signum's --ws address, 127.0.0.1:8770 by default.
The last text sent is remembered in --state (default $XDG_STATE_HOME/signum-bulletins/NAME.json, else
~/.local/state/signum-bulletins/NAME.json), so an unchanged bulletin is not sent twice.
Standard library only (Python 3.7 or later).
"""
import argparse
import base64
import datetime as dt
import hashlib
import json
import os
import re
import signal
import socket
import struct
import sys
import time
import urllib.request

SWPC = {
    "3-day-forecast": "https://services.swpc.noaa.gov/text/3-day-forecast.txt",
    "wwv": "https://services.swpc.noaa.gov/text/wwv.txt",
    "discussion": "https://services.swpc.noaa.gov/text/discussion.txt",
    "27-day-outlook": "https://services.swpc.noaa.gov/text/27-day-outlook.txt",
}
UA = "signum-bulletins/1.0"          # a generic User-Agent, no personal details
DATED = re.compile(r"(?<!\d)(\d{4})-?(\d{2})-?(\d{2})(?!\d)")


def log(msg):
    print(dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M:%SZ"), msg, flush=True)


# ---------------------------------------------------------------- the sources: (title, text) or None
def from_file(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return os.path.basename(path), f.read()


def from_dir(path, today):
    """The file in path whose name carries today's date (YYYY-MM-DD or YYYYMMDD), or None."""
    hits = []
    for n in sorted(os.listdir(path)):
        if n.startswith(".") or not os.path.isfile(os.path.join(path, n)):
            continue
        m = DATED.search(n)
        if m and m.groups() == (today.strftime("%Y"), today.strftime("%m"), today.strftime("%d")):
            hits.append(n)
    if not hits:
        return None
    if len(hits) > 1:
        log(f"{len(hits)} files carry today's date in {path}: sending {hits[-1]} (the last by name)")
    return from_file(os.path.join(path, hits[-1]))


def from_swpc(product):
    req = urllib.request.Request(SWPC[product], headers={"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=30) as r:
        text = r.read().decode("ascii", errors="replace")
    # the '#' lines are SWPC's boilerplate ("Prepared by ..."): airtime for nothing
    text = "\n".join(l for l in text.splitlines() if not l.startswith("#")) + "\n"
    return "NOAA SWPC " + product, text


# ---------------------------------------------------------------- the bulletin
def compose(a, title, body, now):
    exp = now + dt.timedelta(hours=a.expire)
    head = [f"BULLETIN {a.name.upper()} for {a.to}" + (f" from {a.sender}" if a.sender else ""),
            f"Issued {now:%Y-%m-%d %H:%MZ}" + (f", valid until {exp:%Y-%m-%d %H:%MZ}" if a.via == "api" else
                                                f", superseded by the next bulletin"),
            f"Source: {title}", "-" * 40]
    return "\n".join(head) + "\n" + body.strip("\n") + "\n"


def ensure_priority(peer_dir, label, klass, expire_h):
    """Make sure the outbox folder's files go at the class and with the lifetime asked for: a .signum-priority line
    (`to/@LABEL/* = 5 expire=1440m`, docs/md/bundles.md "Expiry") if none names it. A line already there is left as it is."""
    pf = os.path.join(peer_dir, ".signum-priority")
    want = f"to/{label}/*"
    lines = open(pf, encoding="utf-8").read().splitlines() if os.path.exists(pf) else []
    for l in lines:
        k = l.split("=", 1)[0].strip()
        if not l.lstrip().startswith("#") and k.lstrip("/") in (want, f"to/{label}", f"to/{label}/"):
            return False
    with open(pf, "a", encoding="utf-8") as f:
        if lines and lines[-1].strip():
            f.write("\n")
        f.write(f"# added by bulletin.py: bulletins for {label} go at class {klass} (5 = bulk) and expire after {expire_h:g} h\n"
                f"{want} = {klass} expire={max(1, round(expire_h * 60))}m\n")
    return True


def put_outbox(a, text):
    peer_dir = os.path.join(a.sync_root, a.peer)
    box = os.path.join(peer_dir, "to", a.to)
    os.makedirs(box, exist_ok=True)
    if ensure_priority(peer_dir, a.to, a.klass, a.expire):
        log(f"added 'to/{a.to}/* = {a.klass} expire={max(1, round(a.expire * 60))}m' to {os.path.join(peer_dir, '.signum-priority')}")
    fn = f"bulletin-{a.name}.txt"
    tmp = os.path.join(box, "." + fn + ".tmp")          # a hidden name first: Signum skips dot files
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(text)
    os.replace(tmp, os.path.join(box, fn))
    return os.path.join(box, fn)


# ---- a minimal WebSocket client (as signum-training's): enough for one request and its answer
class WS:
    def __init__(self, hostport, auth=None, timeout=10):
        host, _, port = hostport.rpartition(":")
        self.s = socket.create_connection((host or "127.0.0.1", int(port)), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        extra = f"Authorization: Basic {base64.b64encode(auth.encode()).decode()}\r\n" if auth else ""
        self.s.sendall((f"GET / HTTP/1.1\r\nHost: {hostport}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n{extra}\r\n").encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            d = self.s.recv(4096)
            if not d:
                raise OSError("no WebSocket handshake")
            buf += d
        head, self.buf = buf.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise OSError("WebSocket refused: " + head.split(b"\r\n")[0].decode(errors="replace"))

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

    def ask(self, obj, pred, timeout=15):
        self.send(obj)
        t0 = time.time()
        while time.time() - t0 < timeout:
            m = self.recv(max(0.1, timeout - (time.time() - t0)))
            if m is not None and pred(m):
                return m
        return None

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def put_api(a, text):
    w = WS(a.api, a.api_auth)
    try:
        w.send({"type": "subscribe", "streams": ["sync"]})
        m = w.ask({"type": "bundle_send", "dst": a.to, "text": text, "class": a.klass, "ttl": int(a.expire * 3600)},
                  lambda m: m.get("type") == "sync" and m.get("event") == "bundle_result")
    finally:
        w.close()
    d = (m or {}).get("data") or {}
    if not d.get("ok"):
        raise RuntimeError(d.get("error") or "no answer from Signum's API")
    return "bundle " + d.get("id", "?")


# ---------------------------------------------------------------- one run, and the timer
def load_state(path):
    try:
        return json.load(open(path))
    except (OSError, ValueError):
        return {}


def run_once(a):
    now = dt.datetime.now(dt.timezone.utc).replace(second=0, microsecond=0)
    try:
        if a.swpc:
            got = from_swpc(a.swpc)
        elif os.path.isdir(a.src):
            got = from_dir(a.src, dt.date.today())
            if got is None:
                log(f"no file with today's date ({dt.date.today()}) in {a.src}: nothing sent")
                return
        else:
            got = from_file(a.src)
    except Exception as e:                                # a source down is not fatal: the next run tries again
        log(f"source: {e}: nothing sent")
        return
    title, body = got
    if not body.strip():
        log(f"{title} is empty: nothing sent")
        return
    h = hashlib.sha256(body.encode()).hexdigest()
    st = load_state(a.state)
    if st.get("hash") == h and not a.force:
        log(f"{title}: unchanged since the bulletin of {st.get('sent', '?')}: not sent again (--force sends it)")
        return
    if a.via == "api" and not a.sender:                   # the header names the station: its call from the API's hello
        try:
            w = WS(a.api, a.api_auth)
            m = w.recv(5)
            w.close()
            a.sender = (m or {}).get("mycall", "")
        except OSError as e:
            log(f"not sent: Signum's API at {a.api}: {e}")
            return
    text = compose(a, title, body, now)
    n = len(text.encode())
    if n > a.max_bytes:
        log(f"{title}: {n} bytes, over --max-bytes {a.max_bytes} (airtime for every member): not sent")
        return
    try:
        where = put_outbox(a, text) if a.via == "outbox" else put_api(a, text)
    except Exception as e:
        log(f"not sent: {e}")
        return
    os.makedirs(os.path.dirname(a.state), exist_ok=True)
    json.dump({"hash": h, "sent": now.strftime("%Y-%m-%d %H:%MZ"), "title": title, "to": a.to}, open(a.state, "w"))
    log(f"{title}: {n} bytes for {a.to}: {where}")


def next_time(times, after):
    """The next of the daily UTC times (minutes after midnight) strictly after `after`."""
    day = after.replace(hour=0, minute=0, second=0, microsecond=0)
    for d in (0, 1):
        for m in sorted(times):
            t = day + dt.timedelta(days=d, minutes=m)
            if t > after:
                return t
    return day + dt.timedelta(days=1, minutes=min(times))


def main():
    ap = argparse.ArgumentParser(
        description="A daily bulletin to a label (a club's members, say), through Signum's store-and-forward network.",
        epilog="Suggested: --sync-root ~/.local/state/signum/sync (Signum's --sync-dir), --peer a station this one syncs "
               "with, --api 127.0.0.1:8770 (Signum's --ws). Guide: docs/md/example-bulletins.md.")
    ap.add_argument("--to", required=True, help="the destination: a group label such as @ALL-CLUB (or an anycast label, or a call)")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--from", dest="src", help="a text file, or a folder of dated files (today's is sent)")
    src.add_argument("--swpc", choices=sorted(SWPC), help="a NOAA SWPC text product (needs internet)")
    ap.add_argument("--via", choices=("outbox", "api"), default="outbox", help="the outbox folder (default) or the WebSocket API")
    ap.add_argument("--sync-root", default="~/.local/state/signum/sync", help="Signum's sync root (--via outbox)")
    ap.add_argument("--peer", help="the sync folder whose outbox is used: any station this one syncs with (--via outbox)")
    ap.add_argument("--api", default="127.0.0.1:8770", help="Signum's WebSocket, HOST:PORT (--via api; default 127.0.0.1:8770)")
    ap.add_argument("--api-auth", help="USER:PASS when Signum runs with --ws-auth")
    ap.add_argument("--at", default="13:00", help="UTC times of day to send, comma-separated (default 13:00, 06:00 in Colorado in winter)")
    ap.add_argument("--once", action="store_true", help="send one bulletin now and exit")
    ap.add_argument("--force", action="store_true", help="send even when the text is unchanged since the last bulletin")
    ap.add_argument("--expire", type=float, default=24, help="hours a bulletin lives (default 24; --via outbox: in the .signum-priority line it adds)")
    ap.add_argument("--class", dest="klass", type=int, default=5, choices=(0, 3, 4, 5), help="the priority class (default 5, bulk)")
    ap.add_argument("--name", default="club", help="a short name: the file name bulletin-NAME.txt and the header (default club)")
    ap.add_argument("--sender", default="", help="the sender's name or call in the header (default: --via api the station's call, else none)")
    ap.add_argument("--max-bytes", type=int, default=4000, help="refuse a bulletin longer than this (default 4000)")
    ap.add_argument("--state", help="where the last bulletin sent is remembered (see the top of the file)")
    a = ap.parse_args()
    if not re.fullmatch(r"@[A-Za-z0-9_-]{1,32}|[A-Za-z0-9/-]{1,16}", a.to):
        ap.error("--to: an @label (1-32 letters, digits, - or _) or a call sign")
    a.to = a.to.upper()
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,32}", a.name):
        ap.error("--name: 1-32 letters, digits, - and _")
    if a.via == "outbox":
        a.sync_root = os.path.expanduser(a.sync_root)
        if not a.peer:
            ap.error("--via outbox needs --peer (the station whose sync folder holds the outbox)")
        a.peer = a.peer.upper()
        if not os.path.isdir(os.path.join(a.sync_root, a.peer)):
            ap.error(f"no sync folder {os.path.join(a.sync_root, a.peer)} (--sync-root, --peer)")
    if not (1 / 60 <= a.expire <= 24 * 365):
        ap.error("--expire: 1 minute to a year")
    if a.src:
        a.src = os.path.expanduser(a.src)
        if not os.path.exists(a.src):
            ap.error(f"--from {a.src}: no such file or folder")
    try:
        times = []
        for t in a.at.split(","):
            h, m = t.strip().split(":")
            if not (0 <= int(h) < 24 and 0 <= int(m) < 60):
                raise ValueError
            times.append(int(h) * 60 + int(m))
    except ValueError:
        ap.error("--at: HH:MM in UTC, comma-separated")
    if not a.state:
        base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
        a.state = os.path.join(base, "signum-bulletins", a.name + ".json")
    a.state = os.path.expanduser(a.state)
    if a.once:
        run_once(a)
        return 0
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
    try:
        while not stop:
            t = next_time(times, dt.datetime.now(dt.timezone.utc))
            log(f"next bulletin at {t:%Y-%m-%d %H:%MZ}")
            while not stop and dt.datetime.now(dt.timezone.utc) < t:
                time.sleep(1)
            if not stop:
                run_once(a)
    except KeyboardInterrupt:
        pass
    log("stopped")
    return 0


if __name__ == "__main__":
    sys.exit(main())
