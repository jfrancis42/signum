#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
"""position-reports.py: report this station's position from gpsd, at a chosen precision (docs/md/example-position-reports.md).

Every INTERVAL minutes (default 10) it reads one fix from gpsd (TCP, default 127.0.0.1:2947, the JSON ?WATCH
protocol), rounds it to --precision, and publishes it in one or both of two ways:

  --dir DIR   a small JSON file into a folder Signum syncs with HQ (as examples/weather-station does): by default one
              file, pos-NAME.json, rewritten each time (a sync carries only the newest); --track keeps one file per
              report instead (pos-NAME-YYYYMMDDTHHMMSSZ.json), a track HQ can draw
  --api URL   this station's own position through Signum's WebSocket API (position_set "fixed"): it goes out in the
              station's node record and its soundings, at the precision the station sends, and HQ sees it on the
              Soundings tab's map

Precision (the words of docs/md/position.md): grid4 (DM79, ~110 km), grid6 (DM79om, ~5 km), ll2 (39.53,-104.77,
~1.1 km), ll3, ll4, ll5. Rounding happens here, before anything is written or sent.

No GPS: --fake LAT,LON[,STEP] reports LAT,LON, moving STEP km east at each report (default 0: standing still).

Usage:
  position-reports.py (--dir DIR | --api URL) [--precision grid6] [--interval MIN] [--once] [--name NAME]
                      [--gpsd HOST:PORT | --fake LAT,LON[,STEP]] [--track] [--auth USER:PASS]

Suggested DIR: SYNC_ROOT/HQ/shared/positions (SYNC_ROOT is Signum's --sync-dir, by default ~/.local/state/signum/sync).
Standard library only (Python 3.7 or later); the API mode carries its own minimal WebSocket client.
"""
import argparse
import base64
import datetime as dt
import hashlib
import json
import math
import os
import select
import signal
import socket
import struct
import sys
import time
import urllib.parse

PRECISIONS = ("grid4", "grid6", "ll2", "ll3", "ll4", "ll5")


def log(msg):
    print(dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M:%SZ"), msg, flush=True)


# ---------------------------------------------------------------- the position

def locator(lat, lon, n):
    """The Maidenhead locator of lat/lon, n = 4 or 6 characters (DM79, DM79om)."""
    lon, lat = min(max(lon + 180, 0), 359.999999), min(max(lat + 90, 0), 179.999999)
    s = chr(65 + int(lon // 20)) + chr(65 + int(lat // 10)) + str(int(lon % 20 // 2)) + str(int(lat % 10))
    if n >= 6:
        s += chr(97 + int(lon % 2 * 12)) + chr(97 + int(lat % 1 * 24))
    return s


def rounded(lat, lon, prec):
    """What is published at that precision: {"grid": ...} or {"lat": ..., "lon": ...}, and the text for Signum."""
    if prec.startswith("grid"):
        g = locator(lat, lon, int(prec[4]))
        return {"grid": g}, g
    d = int(prec[2])
    la, lo = round(lat, d), round(lon, d)
    return {"lat": la, "lon": lo}, "%.*f,%.*f" % (d, la, d, lo)


def gpsd_fix(host, port, timeout=20):
    """One 2D/3D fix from gpsd: (lat, lon, alt_m or None, time text). Raises on no fix within timeout."""
    end = time.monotonic() + timeout
    with socket.create_connection((host, port), timeout=timeout) as s:
        s.sendall(b'?WATCH={"enable":true,"json":true}\n')
        buf = b""
        while time.monotonic() < end:
            if not select.select([s], [], [], max(0.1, end - time.monotonic()))[0]:
                break
            c = s.recv(4096)
            if not c:
                raise ConnectionError("gpsd closed the connection")
            buf += c
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                try:
                    m = json.loads(line)
                except ValueError:
                    continue
                if m.get("class") == "TPV" and m.get("mode", 0) >= 2 and "lat" in m and "lon" in m:
                    s.sendall(b'?WATCH={"enable":false}\n')
                    return m["lat"], m["lon"], m.get("altMSL", m.get("alt")), m.get("time", "")
    raise TimeoutError("no 2D/3D fix from gpsd at %s:%d within %d s" % (host, port, timeout))


# ---------------------------------------------------------------- a minimal WebSocket client (RFC 6455), for --api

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
        self.s.settimeout(60)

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


def api_set(url, auth, text, prec=""):
    """position_set {key: fixed, value: text} (and {key: precision} first when prec): (ok, why not, the station's "own")."""
    ws = WS(url, auth)
    try:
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
                    raise ConnectionError("this Signum is the modem-only build: it has no positions")
                break
        ws.send({"type": "subscribe", "streams": ["sched"]})   # the answer's "stations" event
        if prec:
            ws.send({"type": "position_set", "id": 2, "key": "precision", "value": prec})
        ws.send({"type": "position_set", "id": 1, "key": "fixed", "value": text})
        ok, why, own = None, "", None
        end = time.monotonic() + 15
        while time.monotonic() < end and (ok is None or (ok and own is None)):
            m = ws.recv(max(0.1, end - time.monotonic()))
            if m is None:
                break
            if m.get("type") == "result" and m.get("id") == 2 and not m.get("ok"):
                log("Signum refused the precision %s: %s" % (prec, m.get("text", "")))
            elif m.get("type") == "result" and m.get("id") == 1:
                ok, why, own = m.get("ok"), m.get("text", ""), None   # (the "stations" event after this result is the one)
            elif m.get("type") == "sched" and m.get("event") == "stations":
                own = (m.get("data") or {}).get("own")
        if ok is None:
            raise TimeoutError("no answer to position_set")
        return ok, why, own or {}
    finally:
        ws.s.close()


# ---------------------------------------------------------------- the loop

def write(dirpath, name, t, rec, track):
    os.makedirs(dirpath, exist_ok=True)
    fn = "pos-%s-%s.json" % (name, t.strftime("%Y%m%dT%H%M%SZ")) if track else "pos-%s.json" % name
    tmp = os.path.join(dirpath, "." + fn + ".tmp")
    with open(tmp, "w") as f:
        json.dump(rec, f)
        f.write("\n")
    os.replace(tmp, os.path.join(dirpath, fn))      # (renamed: a sync never sees half a file)
    return fn


def main():
    ap = argparse.ArgumentParser(description="Report this station's position from gpsd (or a fake one) at a chosen precision.",
                                 epilog="Suggested --dir: ~/.local/state/signum/sync/HQ/shared/positions (HQ: the station it goes to). "
                                        "--api: ws://127.0.0.1:8770/ (this station's own Signum).")
    ap.add_argument("--dir", default="", help="write the position as JSON into this (synced) folder")
    ap.add_argument("--api", default="", help="set this station's own position through Signum's WebSocket API at this URL")
    ap.add_argument("--auth", default=os.environ.get("SIGNUM_WS_AUTH", ""), help="USER:PASS for --ws-auth (or env SIGNUM_WS_AUTH)")
    ap.add_argument("--precision", default="grid6", choices=PRECISIONS, help="what is published (default grid6, ~5 km)")
    ap.add_argument("--interval", type=float, default=10, help="minutes between reports (default 10; at least 1)")
    ap.add_argument("--once", action="store_true", help="one report, then exit")
    ap.add_argument("--name", default="", help="the name in the file names (default: the call sign given with --call, else 'station')")
    ap.add_argument("--call", default="", help="the call sign written in each file (optional)")
    ap.add_argument("--track", action="store_true", help="--dir: one file per report instead of one file rewritten")
    ap.add_argument("--gpsd", default="127.0.0.1:2947", help="gpsd's HOST:PORT (default 127.0.0.1:2947)")
    ap.add_argument("--fake", default="", help="LAT,LON[,STEP]: no GPS; start there, move STEP km east per report")
    ap.add_argument("--set-station-precision", action="store_true",
                    help="--api: also set the station's sent precision to --precision (otherwise the station's own, default grid4, "
                         "applies: it never sends more than either)")
    ap.add_argument("--changes-only", action="store_true", help="publish only when the rounded position changed")
    a = ap.parse_args()
    if not a.dir and not a.api:
        ap.error("give --dir DIR, --api URL or both")
    if a.interval < 1:
        ap.error("--interval: at least 1 minute")
    fake = None
    if a.fake:
        try:
            v = [float(x) for x in a.fake.split(",")]
            assert len(v) in (2, 3) and -90 <= v[0] <= 90 and -180 <= v[1] <= 180
            fake = v + [0.0] * (3 - len(v))
        except (ValueError, AssertionError):
            ap.error("--fake LAT,LON[,STEP]: decimal degrees, south and west negative; STEP in km")
    host, _, port = a.gpsd.rpartition(":")
    try:
        port = int(port)
    except ValueError:
        ap.error("--gpsd HOST:PORT")
    host = host.strip("[]") or "127.0.0.1"
    name = a.name or (a.call.lower() if a.call else "station")
    if not all(c.isalnum() or c in "-_" for c in name):
        ap.error("--name: letters, digits, - and _ only")
    a.dir = os.path.expanduser(a.dir)
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
    to = [x for x in ("into " + a.dir if a.dir else "", "to " + a.api if a.api else "") if x]
    log("a %s position every %g min %s, from %s" % (a.precision, a.interval, " and ".join(to),
                                                     "--fake " + a.fake if fake else "gpsd " + a.gpsd))
    last, nxt, n = None, time.monotonic(), 0
    try:
        while not stop:
            try:
                t = dt.datetime.now(dt.timezone.utc)
                if fake:
                    lat, lon = fake[0], fake[1] + n * fake[2] / (111.32 * max(0.01, math.cos(math.radians(fake[0]))))
                    lon = (lon + 180) % 360 - 180
                    alt, fix_t, src = None, t.strftime("%Y-%m-%dT%H:%M:%SZ"), "fake"
                else:
                    lat, lon, alt, fix_t, src = gpsd_fix(host, port) + ("gpsd",)
                    t = dt.datetime.now(dt.timezone.utc)
            except (OSError, ConnectionError, TimeoutError) as e:
                log("no position this time: %s" % e)
                lat = None
            n += 1
            if lat is not None:
                pos, text = rounded(lat, lon, a.precision)
                if a.changes_only and text == last:
                    log("%s: unchanged, not published" % text)
                else:
                    if a.dir:
                        rec = {"signum_position": 1, "call": a.call, "reported": t.strftime("%Y-%m-%dT%H:%M:%SZ"), "fix": fix_t,
                               "precision": a.precision, **pos, "source": src}
                        try:
                            log("%s: %s" % (write(a.dir, name, t, rec, a.track), text))
                        except OSError as e:
                            log("cannot write into %s: %s" % (a.dir, e))
                    if a.api:
                        try:
                            ok, why, own = api_set(a.api, a.auth, text, a.precision if a.set_station_precision else "")
                            if not ok:
                                log("Signum refused the position %s: %s" % (text, why))
                            else:
                                sent = own.get("sent") or {}
                                note = "" if own.get("source") in (None, "", "fixed", "fixed-grid") else \
                                    " (but the station uses its %s position, which wins over a fixed one)" % own.get("source")
                                log("station position %s set; it sends %s at %s%s" % (
                                    text, sent.get("grid") or ",".join(str(sent.get(k, "")) for k in ("lat", "lon")) or "nothing",
                                    own.get("precision", "?"), note))
                        except (OSError, ConnectionError, ValueError, TimeoutError) as e:
                            log("cannot reach Signum at %s: %s" % (a.api, e))
                    last = text
            if a.once:
                break
            nxt += a.interval * 60
            while not stop and time.monotonic() < nxt:
                time.sleep(min(1.0, nxt - time.monotonic()))
            if time.monotonic() - nxt > a.interval * 60:   # fell far behind (a suspend): restart the cadence
                nxt = time.monotonic()
    except KeyboardInterrupt:
        pass
    log("stopped")
    return 0


if __name__ == "__main__":
    sys.exit(main())
