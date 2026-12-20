#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
#
# gqtor_ab.py: the statistics and the channel re-run for a decoder A/B on a recorded corpus (GQTOR_CORPUS,
# tools/gqtor-corpus.cpp; docs/md/simulators.md "Decoder A/B on recorded bursts").
#
#   gqtor_ab.py compare CORPUS BASE.rep ARM.rep [--cal CAL.rep [--cal-db 0.3]] [--by snr] [--min-bursts N]
#       BASE/ARM/CAL: gqtor-corpus outputs over the same stations. Per channel and level: bursts the peer sent that a
#       look covered, blocks in them, blocks each replay decoded (a CRC-good block whose frame is one the peer sent in
#       that burst), bursts found (a look over the burst tried a block), the paired difference, its 95 % interval by a
#       bootstrap over station recordings (links are the independent unit: memories and fades tie a station's looks
#       together), the exact sign test over bursts that differ, and decodes of frames the peer never sent (false CRC).
#       --cal: a replay of the same corpus re-run through the channel at --cal-db more S/N (rechannel below): it turns
#       the block differences into dB (difference / calibration gain x cal-db) and gives the minimum detectable effect.
#   gqtor_ab.py rechannel CORPUS SUFFIX DB [-j N] [--sim PATH] [--tx TXSUF]
#       re-runs every link's channel (simplex-sim on the two recorded transmit streams, the link's own preset, seed and
#       options) with its --pep-snr moved by DB, and writes STATION.rxin.SUFFIX.zst next to the recording. DB 0 must
#       give the recorded rxin bit for bit (printed as "same"/"DIFF"): the check that the channel is a function of the
#       transmit streams alone. --tx TXSUF: the channel on STATION.tx.TXSUF where it exists (bursts made again by
#       gqtor-corpus --resynth TXSUF with a transmit-side switch), the recorded stream elsewhere.
import math
import os
import random
import re
import subprocess
import sys
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor

LAT = 256          # samples from a sample sent to its arrival (simplex-sim's pre-fill 128 + Hilbert lookahead 128)
NAMES = {3: "SL5", 4: "SL6", 5: "SL7", 15: "SL7b", 6: "SL8", 7: "SL9", 8: "SL10", 9: "SL11", 10: "SL12", 13: "SL13",
         14: "SL14", 16: "ack", 17: "MF1", 18: "MF2", 19: "MF3", 20: "MF4", 21: "MF5"}
ORDER = ["MF1", "MF2", "MF3", "MF4", "MF5", "SL5", "SL6", "SL7", "SL7b", "SL8", "SL9", "SL10", "SL11", "SL12", "SL13",
         "SL14", "data", "ack", "MF ack", "MF call"]


def level(i):
    if i in NAMES:
        return NAMES[i]
    if 22 <= i <= 26:
        return "MF ack"
    if 27 <= i <= 31:
        return "MF call"
    return "id%d" % i


def read(path):
    for p in (path, path + ".zst"):
        if os.path.exists(p):
            if p.endswith(".zst"):
                return subprocess.run(["zstd", "-dcq", p], capture_output=True, check=True).stdout
            return open(p, "rb").read()
    return None


def meta(d):
    m = {}
    t = read(os.path.join(d, "meta"))
    for ln in (t or b"").decode().splitlines():
        k, _, v = ln.partition(" ")
        m[k] = v
    sa = m.get("simargs", "")
    pep = re.search(r"--pep-snr\s+(-?[0-9.]+)", sa)
    m["pep"] = float(pep.group(1)) if pep else None
    ch = m.get("preset", "?")
    if "--radio bench" in sa:
        ch = "bench"
    m["chan"] = {"noisy_urban": "urban", "residential": "resid"}.get(ch, ch)
    return m


def truth(d, peer):
    """the peer's sent bursts: [(rx_first, len, id, [hex...])]"""
    out = []
    for ln in (read(os.path.join(d, peer + ".txlog")) or b"").decode().splitlines():
        f = ln.split()
        if not f or f[0] != "T":
            continue
        first, ln_, i, n = int(f[1]), int(f[5]), int(f[7]), int(f[11])
        out.append((first + LAT, ln_, i, f[12:12 + n]))
    return out


def replay(path):
    """{prefix: [(base, len, nblocks, [hex...])]} in look order"""
    r = defaultdict(list)
    for ln in open(path, errors="replace"):
        if not ln.startswith("R "):
            continue
        f = ln.split()
        pre, base, ln_, nb = f[1], int(f[4]), int(f[6]), int(f[14])
        oks = [(int(x.split(":", 2)[0]), x.split(":", 2)[2]) for x in f[17:]]
        r[pre].append((base, ln_, nb, oks))
    return r


def outcomes(bursts, looks):
    """per burst: (blocks decoded, found); and the count of decoded frames no burst under the look sent"""
    res = [[0, False] for _ in bursts]
    got = [set() for _ in bursts]
    wrong = 0
    starts = [b[0] for b in bursts]
    for base, ln_, nb, oks in looks:
        lo, hi = base, base + ln_
        cand = [k for k in range(len(bursts)) if starts[k] < hi and starts[k] + bursts[k][1] > lo]
        for k in cand:
            if nb > 0 and max(lo, starts[k]) < min(hi, starts[k] + bursts[k][1]):
                res[k][1] = True
        for idx, h in oks:
            best, bov = None, -1
            for k in cand:
                if h in bursts[k][3]:
                    ov = min(hi, starts[k] + bursts[k][1]) - max(lo, starts[k])
                    if ov > bov:
                        best, bov = k, ov
            if best is None:
                wrong += 1
            else:
                fr = bursts[best][3]   # the block's place in its burst: its own index when that frame is this one
                got[best].add(idx if 0 <= idx < len(fr) and fr[idx] == h else fr.index(h))
    for k in range(len(bursts)):
        res[k][0] = len(got[k])
    return res, wrong


def covered(burst, looks):
    s, n = burst[0], burst[1]
    return any(min(b + l, s + n) - max(b, s) >= n // 2 for b, l, _, _ in looks)


def binom_two_sided(k, n):
    if n == 0:
        return 1.0
    k = min(k, n - k)
    p = sum(math.comb(n, i) for i in range(0, k + 1)) / 2.0 ** n
    return min(1.0, 2 * p)


def compare(args):
    corpus, fb, fa = args[0], args[1], args[2]
    cal = args[args.index("--cal") + 1] if "--cal" in args else None
    cal_db = float(args[args.index("--cal-db") + 1]) if "--cal-db" in args else 0.3
    by_snr = "--by" in args and args[args.index("--by") + 1] == "snr"
    minb = int(args[args.index("--min-bursts") + 1]) if "--min-bursts" in args else 20
    reps = {"base": replay(fb), "arm": replay(fa)}
    if cal:
        reps["cal"] = replay(cal)
    # groups: (chan, level) -> list of (station, [per burst (n, {rep: (k, found)})], {rep: wrong})
    G = defaultdict(lambda: defaultdict(list))
    wrong = defaultdict(lambda: defaultdict(int))
    for pre in sorted(reps["base"]):
        d, st = os.path.dirname(pre), os.path.basename(pre)
        peer = "TESTA" if st == "TESTB" else "TESTB"
        m = meta(d)
        bs = truth(d, peer)
        looks = {k: v.get(pre) for k, v in reps.items()}
        if any(v is None for v in looks.values()):
            print("# skipped %s (not in every replay)" % pre, file=sys.stderr)
            continue
        cov = [covered(b, looks["base"]) for b in bs]
        oc = {k: outcomes(bs, v) for k, v in looks.items()}
        for k, b in enumerate(bs):
            if not cov[k]:
                continue
            key = (m["chan"] + ("%+g" % m["pep"] if by_snr and m["pep"] is not None else ""), level(b[2]))
            G[key][pre].append((len(b[3]), {r: tuple(oc[r][0][k]) for r in oc}))
            if key[1] not in ("ack", "MF ack", "MF call"):   # every data level of the channel together
                G[(key[0], "data")][pre].append((len(b[3]), {r: tuple(oc[r][0][k]) for r in oc}))
        for r in oc:
            wrong[m["chan"]][r] += oc[r][1]
    rng = random.Random(20261220)
    print("| channel | level | stations | bursts | blocks | found base/arm | decoded base | arm | diff | 95 % CI (bootstrap, stations) | bursts arm+/arm- | sign p |" + (" cal +%.1f dB | effect dB [95 %%] | MDE dB |" % cal_db if cal else ""))
    print("|---|---|---|---|---|---|---|---|---|---|---|---|" + ("---|---|---|" if cal else ""))
    keys = sorted(G, key=lambda k: (k[0], ORDER.index(k[1]) if k[1] in ORDER else 99))
    for key in keys:
        sts = sorted(G[key])
        nb = sum(len(G[key][s]) for s in sts)
        if nb < minb:
            continue
        per = {s: {r: sum(x[1][r][0] for x in G[key][s]) for r in reps} for s in sts}
        nblk = sum(x[0] for s in sts for x in G[key][s])
        tot = {r: sum(per[s][r] for s in sts) for r in reps}
        fnd = {r: sum(x[1][r][1] for s in sts for x in G[key][s]) for r in reps}
        up = sum(1 for s in sts for x in G[key][s] if x[1]["arm"][0] > x[1]["base"][0])
        dn = sum(1 for s in sts for x in G[key][s] if x[1]["arm"][0] < x[1]["base"][0])
        diff = tot["arm"] - tot["base"]
        # bootstrap over stations: the difference, and (with --cal) the ratio diff / cal gain
        boots, ratios, cboots = [], [], []
        for _ in range(2000):
            smp = [sts[rng.randrange(len(sts))] for _ in sts]
            dd = sum(per[s]["arm"] - per[s]["base"] for s in smp)
            boots.append(dd)
            if cal:
                cg = sum(per[s]["cal"] - per[s]["base"] for s in smp)
                cboots.append(cg)
                ratios.append(dd / cg * cal_db if cg > 0 else float("nan"))
        boots.sort()
        lo, hi = boots[50], boots[1949]
        row = "| %s | %s | %d | %d | %d | %d/%d | %d | %d | %+d (%+.2f %%) | [%+d, %+d] | %d/%d | %.2g |" % (
            key[0], key[1], len(sts), nb, nblk, fnd["base"], fnd["arm"], tot["base"], tot["arm"], diff,
            100.0 * diff / max(1, tot["base"]), lo, hi, up, dn, binom_two_sided(up, up + dn))
        if cal:
            cg = tot["cal"] - tot["base"]
            rr = sorted(x for x in ratios if x == x)
            if cg > 0 and len(rr) > 100:
                eff = diff / cg * cal_db
                q = lambda p: rr[min(len(rr) - 1, int(p * len(rr)))]
                # MDE: 2.8 x the standard error of a calibrated 0.3 dB difference, in dB (5 % two-sided, 80 % power)
                cb = sorted(cboots)
                se_cal = (cb[1949] - cb[50]) / 3.92
                mde = 2.8 * se_cal / cg * cal_db if cg > 0 else float("nan")
                row += " %+d (%+.1f %%) | %+.2f [%+.2f, %+.2f] | %.2f |" % (cg, 100.0 * cg / max(1, tot["base"]), eff, q(0.025), q(0.975), mde)
            else:
                row += " %+d | n/a | n/a |" % cg
        print(row)
    print()
    print("false decodes (CRC-good frames the peer never sent), per channel: " + ", ".join(
        "%s %s" % (c, "/".join("%s %d" % (r, wrong[c][r]) for r in reps)) for c in sorted(wrong)))


def rechannel_one(d, suffix, db, sim, txs=None):
    m = meta(d)
    sa = m.get("simargs", "")
    if db != 0:
        sa = re.sub(r"--pep-snr\s+(-?[0-9.]+)", lambda x: "--pep-snr %g" % (float(x.group(1)) + db), sa)
    tmp = os.path.join(d, ".rech-" + suffix)
    os.makedirs(tmp, exist_ok=True)
    tx = {}
    for st in ("TESTA", "TESTB"):
        # --tx SUF: the station's bursts as gqtor-corpus --resynth SUF made them again (a transmit-side A/B)
        alt = read(os.path.join(d, st + ".tx." + txs)) if txs else None
        tx[st] = alt or read(os.path.join(d, st + ".tx")) or b""
    n = max(len(v) for v in tx.values()) // 2
    n = (n + 63) // 64 * 64
    for st in tx:
        open(os.path.join(tmp, st + ".tx"), "wb").write(tx[st] + b"\0" * (2 * n - len(tx[st])))
    cmd = [sim, "--a-out", os.path.join(tmp, "TESTA.tx"), "--a-in", os.path.join(tmp, "TESTA.rx"),
           "--b-out", os.path.join(tmp, "TESTB.tx"), "--b-in", os.path.join(tmp, "TESTB.rx"), "--preset", m.get("preset", "clean")] + sa.split()
    for st in tx:
        open(os.path.join(tmp, st + ".rx"), "wb").close()
    subprocess.run(cmd, capture_output=True)
    res = []
    for st in tx:
        rec = read(os.path.join(d, st + ".rxin")) or b""
        # the station's sample i is the channel's sample i - 1 (it reads its first sample before the channel's first
        # block); and in the first seconds of a det link, before its first link look, the callee's recording can
        # differ (the det start-up). Checked from the first link look on, which is all a replay decodes.
        new = (b"\0\0" + open(os.path.join(tmp, st + ".rx"), "rb").read())[:len(rec)]
        if db == 0 and not txs:
            lk = (read(os.path.join(d, st + ".looks")) or b"").decode().split()
            b0 = int(lk[lk.index("base") + 1]) if "base" in lk else 0
            diff = [i for i in range(b0, len(rec) // 2) if new[2 * i:2 * i + 2] != rec[2 * i:2 * i + 2]][:1]
            res.append("%s %s from sample %d" % (st, "same" if not diff and len(new) == len(rec) else "DIFF at %s" % diff, b0))
        p = os.path.join(d, st + ".rxin." + suffix)
        open(p, "wb").write(new)
        subprocess.run(["zstd", "-q", "-f", "--rm", p], check=True)
        res.append("%s %d samples" % (st, len(new) // 2))
    for f in os.listdir(tmp):
        os.remove(os.path.join(tmp, f))
    os.rmdir(tmp)
    return d + ": " + ", ".join(res)


def rechannel(args):
    corpus, suffix, db = args[0], args[1], float(args[2])
    j = int(args[args.index("-j") + 1]) if "-j" in args else 1
    txs = args[args.index("--tx") + 1] if "--tx" in args else None
    sim = args[args.index("--sim") + 1] if "--sim" in args else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "simplex-sim")
    dirs = sorted(os.path.join(corpus, x) for x in os.listdir(corpus) if os.path.exists(os.path.join(corpus, x, "meta")))
    with ThreadPoolExecutor(j) as ex:
        for line in ex.map(lambda d: rechannel_one(d, suffix, db, sim, txs), dirs):
            print(line, flush=True)


if __name__ == "__main__":
    if len(sys.argv) < 2 or sys.argv[1] not in ("compare", "rechannel"):
        print(__doc__ if __doc__ else "usage: gqtor_ab.py compare|rechannel ...")
        sys.exit(2)
    (compare if sys.argv[1] == "compare" else rechannel)(sys.argv[2:])
