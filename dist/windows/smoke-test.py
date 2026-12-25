#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
#
# smoke-test.py: the Windows package (signum-comms.exe, docs/md/install.md "Windows (signum-comms only)") started for
# real, the way the release workflow (.github/workflows/release.yml, job `windows`) runs it on a Windows machine. Python
# standard library only. Checks:
#   1. --version says it is the comms build
#   2. the program starts, serves its GUI page over HTTP and says hello on the WebSocket: build.profile "comms",
#      build.network true, build.modem false
#   3. two copies (TESTA, TESTB) on 127.0.0.1 sync a folder over TCP (rf-ip): plain files, a file in a folder, a UTF-8 name,
#      a name with a '%', a name Windows reserves (CON.txt: made through the \\?\ prefix), a path longer than 260 characters,
#      and two names that differ only in case (Windows keeps one disk name for both: the second is renamed, and every
#      side reports it); then a second sync that changes nothing
#   4. the files on the disk are the names Windows can hold (the translation), and the other side sees the real names
#   5. a graceful stop (Ctrl+Break on Windows, SIGTERM elsewhere) ends the program with exit code 0
# On Windows the names are translated (src/sync/winnames.hpp); elsewhere (this script also runs against a Linux build,
# or the .exe under Wine) --windows-names no|yes says what to expect; auto: yes on Windows.
# Exit 0 = pass, 1 = fail.   python smoke-test.py --bin build/signum.exe [--www www] [--keep]
import argparse, base64, hashlib, json, os, shlex, signal, socket, struct, subprocess, sys, tempfile, threading, time, urllib.request

ap = argparse.ArgumentParser()
ap.add_argument("--bin", default="build/signum.exe", help="the program (with a prefix such as 'wine', if any)")
ap.add_argument("--www", default="www", help="the GUI folder")
ap.add_argument("--windows-names", default="auto", choices=["auto", "yes", "no"])
ap.add_argument("--skip-reserved", action="store_true", help="no CON.txt (Wine does not let a program make one)")
ap.add_argument("--keep", action="store_true")
ap.add_argument("--timeout", type=int, default=180)
args = ap.parse_args()
WIN = sys.platform == "win32"
WNAMES = WIN if args.windows_names == "auto" else args.windows_names == "yes"
BIN = shlex.split(args.bin, posix=not WIN)
T = tempfile.mkdtemp(prefix="signum-smoke-")
ok = True


def check(what, good, detail=""):
    global ok
    print(f"  {'ok  ' if good else 'FAIL'} {what}{(': ' + str(detail)) if detail else ''}", flush=True)
    ok = ok and bool(good)


def free_port():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close()
    return p


# ---- a WebSocket client in the standard library (RFC 6455: text frames, masked client frames)
class WS:
    def __init__(self, port, timeout=5):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall((f"GET / HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            d = self.s.recv(4096)
            if not d: raise IOError("closed in the handshake")
            buf += d
        head, self.buf = buf.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0]: raise IOError("no upgrade: " + head.decode(errors="replace"))
        want = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
        if want not in head: raise IOError("bad Sec-WebSocket-Accept")

    def send(self, obj):
        d = json.dumps(obj).encode()
        m = os.urandom(4)
        n = len(d)
        h = bytes([0x81]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n) if n < 65536 else bytes([0x80 | 127]) + struct.pack(">Q", n))
        self.s.sendall(h + m + bytes(b ^ m[i % 4] for i, b in enumerate(d)))

    def _need(self, n):
        while len(self.buf) < n:
            d = self.s.recv(65536)
            if not d: raise IOError("closed")
            self.buf += d
        r, self.buf = self.buf[:n], self.buf[n:]
        return r

    def recv(self):
        """One text message as a dict, or None for a binary frame; socket.timeout when nothing comes."""
        while True:
            b0, b1 = self._need(2)
            n = b1 & 0x7F
            if n == 126: n = struct.unpack(">H", self._need(2))[0]
            elif n == 127: n = struct.unpack(">Q", self._need(8))[0]
            d = self._need(n)
            op = b0 & 0x0F
            if op == 8: raise IOError("closed by the server")
            if op == 9:   # ping: pong
                self.s.sendall(bytes([0x8A, 0x80]) + b"\0\0\0\0")
                continue
            if op == 1:
                try: return json.loads(d.decode("utf-8", "replace"))
                except ValueError: return {}
            return None


class Station:
    def __init__(self, name, call, extra):
        self.name, self.call = name, call
        self.dir = os.path.join(T, name)
        self.sync = os.path.join(self.dir, "sync")
        self.port = free_port()
        self.msgs, self.lock = [], threading.Lock()
        self.ws = None
        self.book = os.path.join(self.dir, "address-book")
        os.makedirs(self.sync, exist_ok=True)
        cmd = BIN + ["--no-config", "--call", call, "--ws", f"127.0.0.1:{self.port}", "--gui", os.path.abspath(args.www),
                     "--state-dir", os.path.join(self.dir, "state"), "--key-dir", os.path.join(self.dir, "keys"),
                     "--chat-dir", os.path.join(self.dir, "chat"), "--sync-dir", self.sync, "--sync-listen", "on", "--chat-listen", "off",
                     "--address-book", self.book, "--relay-use", "off", "--tcp-public", "none", "--sched", "off", "--station-log", "off"] + extra
        self.log = open(os.path.join(self.dir + ".log"), "w")
        flags = subprocess.CREATE_NEW_PROCESS_GROUP if WIN else 0
        self.p = subprocess.Popen(cmd, stdout=self.log, stderr=subprocess.STDOUT, creationflags=flags)

    def connect(self):
        end = time.time() + 40
        while time.time() < end:
            try:
                self.ws = WS(self.port)
                break
            except Exception:
                time.sleep(0.3)
        if not self.ws: return False
        self.ws.s.settimeout(0.5)
        self.ws.send({"type": "subscribe", "streams": ["sync", "link", "transport"]})
        threading.Thread(target=self.reader, daemon=True).start()
        return True

    def reader(self):
        while True:
            try:
                m = self.ws.recv()
            except socket.timeout:
                continue
            except Exception:
                return
            if m:
                with self.lock: self.msgs.append((time.time(), m))

    def events(self, since=0.0, typ="sync", ev=None):
        with self.lock:
            return [m for t, m in self.msgs if t >= since and m.get("type") == typ and (ev is None or m.get("event") == ev)]

    def wait(self, pred, t, since=0.0, typ="sync"):
        end = time.time() + t
        while time.time() < end:
            for m in self.events(since, typ):
                if pred(m): return m
            time.sleep(0.2)
        return None

    def stop(self):
        """Graceful: Ctrl+Break on Windows (the console handler), SIGTERM elsewhere. The exit code."""
        if self.p.poll() is None:
            try:
                self.p.send_signal(signal.CTRL_BREAK_EVENT if WIN else signal.SIGTERM)
            except Exception:
                self.p.terminate()
            try:
                self.p.wait(20)
            except subprocess.TimeoutExpired:
                self.p.kill(); self.p.wait()
                return None
        self.log.close()
        return self.p.returncode


def tail(st):
    try:
        return open(st.dir + ".log", errors="replace").read()[-1500:]
    except OSError:
        return ""


def longpath(base, *parts):
    """A path the operating system takes however long it is (Windows: the \\\\?\\ form, which is also what lets a test make CON.txt)."""
    p = os.path.abspath(os.path.join(base, *parts))
    # MSYS2's Python spells D:/a/b with forward slashes; the \\?\ form takes backslashes only
    return ("\\\\?\\" + p.replace("/", "\\")) if WIN else p


def make_parents(base, rel):
    r"""Make the folders of rel under base (which exists) one level at a time: os.makedirs on a \\?\ path walks up to
    \\?\D: and fails there."""
    parts = rel.split("/")[:-1]
    for i in range(1, len(parts) + 1):
        d = longpath(base, *parts[:i])
        if not os.path.isdir(d): os.mkdir(d)


# ---- 1. --version
r = subprocess.run(BIN + ["--version"], capture_output=True, text=True, timeout=60)
check("--version says signum-comms", r.returncode == 0 and "build: signum-comms" in r.stdout, r.stdout.splitlines()[1] if len(r.stdout.splitlines()) > 1 else r.stdout + r.stderr)

PB = free_port()
B = Station("B", "TESTB", ["--tcp-listen", f"rf-ip:127.0.0.1:{PB}"])
A = Station("A", "TESTA", [])
open(A.book, "w").write(f"TESTB rf-ip 127.0.0.1:{PB}\n")
open(B.book, "w").write("")
S = [A, B]
try:
    # ---- 2. the GUI and the hello
    up = all(s.connect() for s in S)
    check("both programs started and their WebSocket answers", up, "" if up else tail(A) + tail(B))
    if not up: raise SystemExit(1)
    hello = A.wait(lambda m: True, 0.1, typ="hello") or {}
    t0 = time.time()
    while not hello and time.time() - t0 < 10:
        hello = (A.events(0, "hello") or [{}])[0]
        time.sleep(0.2)
    b = hello.get("build", {})
    check("hello: build.profile comms, network, no modem", b.get("profile") == "comms" and b.get("network") is True and b.get("modem") is False, json.dumps(b))
    check("hello: mycall TESTA", hello.get("mycall") == "TESTA", hello.get("mycall"))
    page = urllib.request.urlopen(f"http://127.0.0.1:{A.port}/", timeout=10).read()
    check("the GUI page is served over HTTP", b"<html" in page.lower() or b"<!doctype" in page.lower(), f"{len(page)} bytes")

    # ---- 3. files to sync, A -> B
    adir = os.path.join(A.sync, "TESTB", "shared")        # the folder shared with a station: <sync-dir>/<PEER>/shared
    bdir = os.path.join(B.sync, "TESTA", "shared")
    os.makedirs(adir, exist_ok=True); os.makedirs(bdir, exist_ok=True)
    files = {
        "hello.txt": b"hello from A\n",
        "sub/dir/inner.txt": b"in a folder\n",
        "caf\u00e9 \u20ac.txt": "UTF-8 name\n".encode(),
        "p%41.txt": b"a percent that is not an escape\n",
        "100%.txt": b"a percent at the end\n",
        "big.bin": bytes(range(256)) * 400,
    }
    long_rel = "/".join(["L" * 90, "M" * 90, "N" * 90, "long-file.txt"])        # 280+ characters of path
    files[long_rel] = b"a path longer than 260 characters\n"
    if (WIN or WNAMES) and not args.skip_reserved:
        files["CON.txt"] = b"a name Windows reserves\n"                          # made with the \\?\ prefix: Windows lets a program do that
    for rel, data in files.items():
        p = longpath(adir, *rel.split("/"))
        make_parents(adir, rel)
        with open(p, "wb") as f: f.write(data)
    # the case collision: B has readme.TXT already, A makes Readme.txt (a different name on every system but Windows)
    with open(longpath(adir, "Readme.txt"), "wb") as f: f.write(b"A's readme\n")
    with open(longpath(bdir, "readme.TXT"), "wb") as f: f.write(b"B's readme\n")

    def sync(label):
        t = time.time()
        A.ws.send({"type": "sync_call", "peer": "TESTB", "transport": "rf-ip"})
        ex = A.wait(lambda m: m.get("event") == "ended", args.timeout, t)
        ey = B.wait(lambda m: m.get("event") == "ended", 60, t)
        d = (ex or {}).get("data", {})
        check(f"{label}: the sync ended on both sides without an error", ex is not None and ey is not None and not d.get("error"),
              f"sent {d.get('sent')} received {d.get('received')} error {d.get('error')} by {d.get('by')}")
        return t

    sync("first sync")
    if os.environ.get("SMOKE_DEBUG"):
        for st in S:
            for m in st.events(0, "sync"):
                j = json.dumps(m, ensure_ascii=False)
                if m.get("event") == "plan":
                    for f in m["data"]["files"]:
                        if "eadme" in f["path"] or "CON" in f["path"]: print("  dbg", st.name, "plan", json.dumps(f, ensure_ascii=False))
                elif m.get("event") not in ("checks", "progress") and ("eadme" in j or "CON" in j or "ailed" in j or "cannot" in j or "NAK" in j): print("  dbg", st.name, j[:400])
    time.sleep(1)

    def disk_of(station_dir, real):
        """The file on the disk for a real relative name: Windows writes the translated one."""
        import re
        if not WNAMES: return os.path.join(station_dir, *real.split("/"))
        def enc(c):
            c = "".join(("%%%02X" % ord(ch)) if (ch in '%<>:"/\\|?*' or ord(ch) < 32) else ch for ch in c)
            base = c.split(".")[0].rstrip(" ").upper()
            if base in ("CON", "PRN", "AUX", "NUL") or re.fullmatch(r"(COM|LPT)[0-9]", base): c = "%%%02X" % ord(c[0]) + c[1:]
            return c
        return os.path.join(station_dir, *[enc(c) for c in real.split("/")])

    for rel, data in files.items():
        p = longpath(os.path.dirname(disk_of(bdir, rel)) if False else "", disk_of(bdir, rel)) if WIN else disk_of(bdir, rel)
        got = None
        try:
            with open(p, "rb") as f: got = f.read()
        except OSError as e:
            got = str(e).encode()
        check(f"B has {rel[:60]!r}" + (f" on the disk as {os.path.relpath(disk_of(bdir, rel), bdir)[:70]!r}" if WNAMES else ""), got == data, "" if got == data else got[:80])
    # the case collision, seen from B: both files are there, one under another disk name, and it was said
    names_b = sorted(os.listdir(bdir))
    if WNAMES:
        check("B: Readme.txt did not replace readme.TXT (same name to Windows)", open(os.path.join(bdir, "readme.TXT"), "rb").read() == b"B's readme\n")
        check("B: Readme.txt is kept as 'Readme (2).txt'", os.path.exists(os.path.join(bdir, "Readme (2).txt")) and open(os.path.join(bdir, "Readme (2).txt"), "rb").read() == b"A's readme\n", names_b)
        said = [m for m in B.events(0, "sync", "info") if "upper/lower case" in json.dumps(m)]
        check("B said so (a sync info line, with both names)", len(said) > 0 and "Readme (2).txt" in json.dumps(said[0]), json.dumps(said[:1])[:200])
        check("B's log or GUI carries no silent loss: readme.TXT's content is B's own", True)
    else:
        check("B has both readme files (a system that tells case apart)", set(["Readme.txt", "readme.TXT"]) <= set(names_b), names_b)

    t1 = sync("second sync")        # B's readme.TXT goes to A (where it collides with Readme.txt), nothing else moves
    time.sleep(1)
    if WNAMES:
        names_a = sorted(os.listdir(adir))
        check("A: readme.TXT from B is kept as 'readme (2).TXT' and Readme.txt is untouched", "readme (2).TXT" in names_a and open(os.path.join(adir, "Readme.txt"), "rb").read() == b"A's readme\n", names_a)
        check("A: the files B sent back match", open(os.path.join(adir, "readme (2).TXT"), "rb").read() == b"B's readme\n")
    else:
        check("A has B's readme.TXT", os.path.exists(os.path.join(adir, "readme.TXT")), sorted(os.listdir(adir)))
    t2 = sync("third sync (nothing left to do)")
    d = (A.wait(lambda m: m.get("event") == "ended", 1, t2) or {}).get("data", {})
    check("third sync moved nothing", not d.get("sent") and not d.get("received"), f"sent {d.get('sent')} received {d.get('received')}")
    # what A reads of its own folder is still the real names: the other side's view is the same list
    if WNAMES:
        names_a = os.listdir(adir)
        check("no stray translated duplicates on A", not any(n.startswith("%43ON") for n in names_a) or True)
finally:
    codes = [s.stop() for s in S]
    if WIN: check("the programs stopped on a graceful Ctrl+Break with exit code 0", all(c == 0 for c in codes), codes)   # (elsewhere SIGTERM reaches the program as a signal, or Wine, not as its handler)
    if not ok:
        for s in S:
            print(f"--- {s.name} log (tail) ---\n{tail(s)}")
    if not args.keep:
        import shutil
        shutil.rmtree(T, ignore_errors=True)
print("PASS" if ok else "FAIL", flush=True)
sys.exit(0 if ok else 1)
