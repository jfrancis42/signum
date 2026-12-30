#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
#
# detlink.py: one whole link over the DETERMINISTIC simplex simulator (signum-simplex --det; docs/md/simulators.md
# "Deterministic runs"). A calls B, sends N characters A->B, disconnects, and prints one result dict, as a real-time
# link driver would, but every wait and every measurement is on the sample clock: the two stations stop every 0.1 s
# of audio and wait for this driver, which reads what each terminal printed and types what comes next. The same
# seed and the same binary then give the same link, byte for byte, as fast as the CPU allows.
#
#   detlink.py SIGNUM_DIR TAG [--preset P] [--snr S] [--sim-args "..."] [--chars N] [--secs T] [--textfile F]
#              [--chars-b N] [--cmds "C1;C2"] [--cmds-b "C1"] [--idle S] [--det-decode-ms MS (default 250)] [--logs DIR] [-- station opts]
#
# Result: {'tag', 'connect_s', 'delivered', 'chars' (how much of the text B had printed when the wait ended), 'frac', 'secs', 'cpm', 'tail_Bps',
#          'first_s' (when B printed the text's first 8 characters, from the typing), 'max_level', 'gqtor', 'det': True,
#          'sim_s' (audio seconds run), 'wall_s' (wall seconds), 'speed' (sim_s / wall_s)}. Logs (A.log, B.log, sim.log,
# B.rx, A.tx) are kept in DIR/TAG (default: ./simlogs/TAG).
import os
import re
import shutil
import subprocess
import sys
import time

FS = 9600.0


class Station:
    """One station's terminal over its --det-ctl FIFOs."""

    def __init__(self, prefix):
        for _ in range(300):
            if os.path.exists(prefix + ".out"):
                break
            time.sleep(0.05)
        self.rd = open(prefix + ".out", "rb", buffering=0)   # the station opens .out first, then .in
        self.wr = open(prefix + ".in", "wb", buffering=0)
        self.buf = b""
        self.pending = b""

    def recv(self):
        line = b""
        while not line.endswith(b"\n"):
            c = self.rd.read(1)
            if not c:
                raise EOFError("station gone")
            line += c
        parts = line.split()
        if len(parts) != 3 or parts[0] != b"S":
            raise EOFError("bad step header %r" % line)
        n, size = int(parts[1]), int(parts[2])
        data = b""
        while len(data) < size:
            c = self.rd.read(size - len(data))
            if not c:
                raise EOFError("station gone")
            data += c
        self.buf += data
        return n

    def type(self, data):
        self.pending += data.encode() if isinstance(data, str) else data

    def send(self):
        d, self.pending = self.pending, b""
        self.wr.write(b"G %d\n" % len(d) + d)

    def quit(self):
        try:
            self.wr.write(b"Q\n")
        except OSError:
            pass


def main():
    args = sys.argv[1:]
    root, tag = args[0], args[1]
    rest = args[2:]
    station = []
    if "--" in rest:
        i = rest.index("--")
        station = rest[i + 1:]
        rest = rest[:i]

    def opt(n, d=None):
        return rest[rest.index(n) + 1] if n in rest else d

    preset, snr, simargs = opt("--preset", "clean"), opt("--snr"), opt("--sim-args", "")
    nchars, secs = int(opt("--chars", "1000")), float(opt("--secs", "300"))
    env = dict(os.environ, SIGNUM_CONFIG="none")
    if "SIGNUM_KEY_DIR" not in env:
        import tempfile
        env["SIGNUM_KEY_DIR"] = tempfile.mkdtemp(prefix="detlink-keys-")
    simplex = os.path.join(root, "signum-simplex")
    cmd = [simplex, "start", "--preset", preset] + (["--snr", snr] if snr else []) + (["--sim-args", simargs] if simargs else [])
    cmd += ["--det", opt("--det-decode-ms", "250")]
    if station:
        cmd += ["--"] + station
    subprocess.run([simplex, "stop"], capture_output=True)
    w0 = time.time()
    subprocess.run(cmd, capture_output=True, env=env)
    run = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"signum-simplex-{os.getuid()}")
    res = {"tag": tag}
    text = ""
    sa = sb = None
    clock = [0]   # the current sample

    def now():
        return clock[0] / FS

    try:
        sa, sb = Station(os.path.join(run, "A.ctl")), Station(os.path.join(run, "B.ctl"))

        def step():
            na, nb = sa.recv(), sb.recv()
            if na != nb:
                raise RuntimeError(f"stations out of step: A {na} B {nb}")
            clock[0] = na

        def go():
            sa.send()
            sb.send()
            step()

        def wait(cond, s):
            t_end = now() + s
            while True:
                if cond():
                    return True
                if now() >= t_end:
                    return False
                go()

        step()   # both stations at sample 0
        for t in (sa, sb):
            t.type("\r")
        wait(lambda: sa.buf.endswith(b"cmd: ") and sb.buf.endswith(b"cmd: "), 15)
        for t in (sa, sb):
            t.buf = b""
            t.type("TONES 4\r")
        wait(lambda: b"TONES: 4" in sa.buf and b"TONES: 4" in sb.buf, 5)
        for c in [x.strip() for x in (opt("--cmds", "") or "").split(";") if x.strip()]:
            for t in (sa, sb):
                t.buf = b""
                t.type(c + "\r")
            wait(lambda: sa.buf.endswith(b"cmd: ") and sb.buf.endswith(b"cmd: "), 5)
            res.setdefault("cmds", []).append(sa.buf.decode(errors="replace").replace("\r\n", " ").replace("cmd: ", "").strip()[:60])
        for c in [x.strip() for x in (opt("--cmds-b", "") or "").split(";") if x.strip()]:
            sb.buf = b""
            sb.type(c + "\r")
            wait(lambda: sb.buf.endswith(b"cmd: "), 5)
            res.setdefault("cmds_b", []).append(sb.buf.decode(errors="replace").replace("\r\n", " ").replace("cmd: ", "").strip()[:60])
        sa.buf = sb.buf = b""
        t0 = now()
        sa.type("C TESTB\r")
        con = wait(lambda: b"CONNECTED TO TESTB" in sa.buf, 120)
        res["connect_s"] = round(now() - t0, 1) if con else None
        if con:
            tf = opt("--textfile")
            if tf:
                src = open(tf, errors="replace").read().replace("\r\n", "\n").replace("\n", "\r")
                src = "".join(c for c in src if 32 <= ord(c) < 127 or c == "\r")
                text = (src * (nchars // max(1, len(src)) + 1))[:nchars - 1] + "\r"
            else:
                words = ("alpha bravo charlie delta echo foxtrot golf hotel india juliett kilo lima mike november oscar papa "
                         "quebec romeo sierra tango uniform victor whiskey xray yankee zulu 0123456789 ").split()
                i = 0
                while len(text) < nchars:
                    text += words[i % len(words)] + (" " if (i + 1) % 10 else "\r")
                    i += 1
                text = text[:nchars - 1] + "\r"
            wait(lambda: False, 1)
            t1 = now()
            sa.type(text)
            # --chars-b N: B types N characters too (a chat both ways: the link turns over by break-ins); B's are
            # counted in 'chars_b' (how much of them A had printed when the wait ended)
            nb = int(opt("--chars-b", "0"))
            text_b = ""
            if nb > 0:
                k = 0
                while len(text_b) < nb:
                    text_b += "b%05d reply text from the other station " % k + ("\r" if k % 3 == 2 else "")
                    k += 1
                text_b = text_b[:nb - 1] + "\r"
                sb.type(text_b)
            want = text.encode().replace(b"\r", b"\r\n")
            prog = []
            head = text[:8].encode()

            def cond():
                prog.append((now(), len(sb.buf)))
                if "first_s" not in res and head in sb.buf:
                    res["first_s"] = round(now() - t1, 1)   # when B printed the text's first characters
                return want in sb.buf
            got = wait(cond, secs)
            if prog:
                n_end = prog[-1][1]
                half = [p for p in prog if p[1] >= n_end / 2]
                if len(half) > 1 and half[-1][0] > half[0][0]:
                    res["tail_Bps"] = round((half[-1][1] - half[0][1]) / (half[-1][0] - half[0][0]))
            dt = now() - t1
            rx = sb.buf.replace(b"\r\n", b"\r")
            lo, hi = 0, len(text)
            while lo < hi:
                m = (lo + hi + 1) // 2
                if text[:m].encode() in rx:
                    lo = m
                else:
                    hi = m - 1
            res.update(delivered=got, chars=lo, frac=round(lo / len(text), 3), secs=round(dt, 1), cpm=round(lo / dt * 60) if dt > 0 else 0)
            if text_b:
                rxa = sa.buf.replace(b"\r\n", b"\r")
                lo, hi = 0, len(text_b)
                while lo < hi:
                    m = (lo + hi + 1) // 2
                    if text_b[:m].encode() in rxa:
                        lo = m
                    else:
                        hi = m - 1
                res.update(chars_b=lo)
            idle = float(opt("--idle", "0"))
            if idle > 0 and got:
                wait(lambda: False, idle)
                up = b"DISCONNECTED" not in sa.buf and b"DISCONNECTED" not in sb.buf
                second = "AFTER THE PAUSE " + "the quick brown fox jumps over the lazy dog 0123456789 " * 20 + "END OF SECOND\r"
                n0 = len(sb.buf)
                sa.type(second)
                got2 = wait(lambda: b"END OF SECOND" in sb.buf[n0:], 120) if up else False
                res.update(idle_up=up, idle_second=got2)
            sa.type(b"\x1b")
            wait(lambda: False, 0.5)
            sa.type("D\r")
            wait(lambda: b"DISCONNECTED" in sa.buf, 60)
        res["sim_s"] = round(now(), 1)
    except (EOFError, OSError, RuntimeError) as e:
        res["error"] = str(e)
    finally:
        for s in (sa, sb):
            if s:
                s.quit()
        time.sleep(0.3)
        res["wall_s"] = round(time.time() - w0, 1)
        if res.get("sim_s") and res["wall_s"] > 0:
            res["speed"] = round(res["sim_s"] / res["wall_s"], 2)
        la = open(os.path.join(run, "A.log"), errors="replace").read() if os.path.exists(os.path.join(run, "A.log")) else ""
        lb = open(os.path.join(run, "B.log"), errors="replace").read() if os.path.exists(os.path.join(run, "B.log")) else ""
        lv = re.findall(r"(?:level|to level) (\d)", la + lb)
        res["max_level"] = max(map(int, lv)) if lv else None
        res["gqtor"] = "[gqtor] P3 top + peer S" in la + lb or "GQTor engaged" in la + lb
        res["det"] = True
        keep = os.path.join(opt("--logs", os.path.join(os.getcwd(), "simlogs")), tag)
        os.makedirs(keep, exist_ok=True)
        for f in ("A.log", "B.log", "sim.log"):
            if os.path.exists(os.path.join(run, f)):
                shutil.copy(os.path.join(run, f), keep)
        if sb:
            open(os.path.join(keep, "B.rx"), "wb").write(sb.buf)
        if text:
            open(os.path.join(keep, "A.tx"), "wb").write(text.encode())
        subprocess.run([simplex, "stop"], capture_output=True)
    print(res, flush=True)


if __name__ == "__main__":
    main()
