#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
#
# mesh-diagram.py: draws docs/images/mesh-usa.svg (and .png): three HF hub sites over a map of the contiguous USA,
# each with VHF/UHF packet leaf nodes. Map lines come from www/map-data.js (Natural Earth, public domain,
# https://www.naturalearthdata.com/). All callsigns and places are fictional.
#   tools/mesh-diagram.py [OUTDIR]        (default docs/images; PNG needs python3-cairosvg, rsvg-convert or inkscape)
import json, math, os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "docs", "images")
W = 1200

# --- map -------------------------------------------------------------------------------------------------------
txt = open(os.path.join(ROOT, "www", "map-data.js")).read()
data = json.loads(txt[txt.index("{"):txt.rindex("}") + 1])

def decode(line):
    x = y = 0; pts = []
    for i in range(0, len(line), 2):
        x += line[i]; y += line[i + 1]; pts.append((x / 100.0, y / 100.0))
    return pts

# Albers equal-area conic, standard parallels 29.5/45.5, origin 37.5N 96W
P1, P2, P0, L0 = map(math.radians, (29.5, 45.5, 37.5, -96.0))
N = (math.sin(P1) + math.sin(P2)) / 2
C = math.cos(P1) ** 2 + 2 * N * math.sin(P1)
R0 = math.sqrt(C - 2 * N * math.sin(P0)) / N
def albers(lon, lat):
    r = math.sqrt(C - 2 * N * math.sin(math.radians(lat))) / N
    t = N * (math.radians(lon) - L0)
    return r * math.sin(t), R0 - r * math.cos(t)

X0, X1 = albers(-124.8, 40)[0], albers(-66.9, 40)[0]
Y0 = albers(-96, 49.5)[1]; Y1 = albers(-96, 24.4)[1]
MX, MY, MW = 20, 70, 1160
S = MW / (X1 - X0)
def xy(lon, lat):
    x, y = albers(lon, lat)
    return MX + (x - X0) * S, MY + (Y0 - y) * S
MAPH = (Y0 - Y1) * S
H = int(MY + MAPH + 150)

def inbox(lon, lat): return -125.5 < lon < -66 and 24 < lat < 49.6

def path_d(line):
    segs, cur = [], []
    for lon, lat in decode(line):
        if inbox(lon, lat): cur.append(xy(lon, lat))
        else:
            if len(cur) > 1: segs.append(cur)
            cur = []
    if len(cur) > 1: segs.append(cur)
    return "".join("M" + " L".join("%.1f %.1f" % p for p in s) for s in segs)

# --- sites (fictional) -----------------------------------------------------------------------------------------
HUBS = {
    "N0AAA": dict(lon=-104.9, lat=39.7, place="Colorado"),
    "N0BBB": dict(lon=-93.3, lat=45.0, place="Upper Midwest"),
    "N0CCC": dict(lon=-84.4, lat=33.7, place="Southeast"),
}
# leaves: (call, dx, dy, label side) in pixels from the hub
LEAVES = {
    "N0AAA": [("N0AAA-1", -105, -10, "l"), ("N0ADA", -110, 55, "l"), ("N0AEB", 10, 95, "b"), ("N0AFC", 115, -12, "r")],
    "N0BBB": [("N0BBB-1", -50, 80, "l"), ("N0BBB-2", 35, 110, "b"), ("N0BDE", 95, 55, "r"), ("N0BEF", -75, -35, "l")],
    "N0CCC": [("N0QQQ", 90, -75, "r"), ("N0CDG", -110, 28, "l"), ("N0CEH", 55, 85, "r"), ("N0CFJ", -70, 92, "l")],
}
LAN = ("N0BBB-1", "N0BBB-2")
PATH_LEAF = ("N0AAA-1", "N0QQQ")

COL_MAP, COL_HF, COL_PK, COL_LAN, COL_HI = "#b4b9c2", "#1f5fbf", "#2a8a4a", "#8a4fbf", "#e8590c"
o = []
a = o.append
a('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d" font-family="Helvetica, Arial, sans-serif">' % (W, H, W, H))
a('<rect width="%d" height="%d" fill="#ffffff"/>' % (W, H))
a('<text x="%d" y="38" font-size="24" font-weight="bold" fill="#222" text-anchor="middle">Signum mesh: HF hubs with VHF/UHF packet leaves</text>' % (W // 2))
a('<text x="%d" y="58" font-size="13" fill="#666" text-anchor="middle">Fictional callsigns and sites; map lines: Natural Earth (public domain)</text>' % (W // 2))
a('<g fill="none" stroke="%s" stroke-linejoin="round" stroke-linecap="round">' % COL_MAP)
for k, w in (("states", 0.6), ("borders", 0.9), ("coast", 1.1)):
    d = "".join(path_d(l) for l in data[k])
    a('<path d="%s" stroke-width="%s"/>' % (d, w))
a('</g>')

pos = {h: xy(v["lon"], v["lat"]) for h, v in HUBS.items()}
leafpos = {}
for h, ls in LEAVES.items():
    hx, hy = pos[h]
    for c, dx, dy, side in ls: leafpos[c] = (hx + dx, hy + dy, side, h)

def hfcurve(p, q, bend):
    (x1, y1), (x2, y2) = p, q
    mx, my = (x1 + x2) / 2, (y1 + y2) / 2
    dx, dy = x2 - x1, y2 - y1
    L = math.hypot(dx, dy) or 1
    cx, cy = mx - dy / L * bend, my + dx / L * bend
    return "M%.1f %.1f Q%.1f %.1f %.1f %.1f" % (x1, y1, cx, cy, x2, y2), (0.25 * x1 + 0.5 * cx + 0.25 * x2, 0.25 * y1 + 0.5 * cy + 0.25 * y2)

# packet links
for c, (x, y, side, h) in leafpos.items():
    hx, hy = pos[h]
    hi = c in PATH_LEAF
    a('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="%s" stroke-width="%s"/>' % (hx, hy, x, y, COL_HI if hi else COL_PK, 4 if hi else 1.8))
# LAN
(x1, y1, _, _), (x2, y2, _, _) = leafpos[LAN[0]], leafpos[LAN[1]]
a('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="%s" stroke-width="2.4" stroke-dasharray="2 4" stroke-linecap="round"/>' % (x1, y1, x2, y2, COL_LAN))
# HF links
links = [("N0AAA", "N0BBB", -40), ("N0BBB", "N0CCC", 30), ("N0AAA", "N0CCC", 45)]
hfmid = {}
for p, q, b in links:
    d, m = hfcurve(pos[p], pos[q], b)
    hi = (p, q) == ("N0AAA", "N0CCC")
    a('<path d="%s" fill="none" stroke="%s" stroke-width="%s" stroke-dasharray="14 8"/>' % (d, COL_HI if hi else COL_HF, 6 if hi else 4.5))
    hfmid[(p, q)] = m

def label(x, y, s, size=14, anchor="start", fill="#222", bold=False):
    b = ' font-weight="bold"' if bold else ""
    a('<text x="%.1f" y="%.1f" font-size="%d" text-anchor="%s" fill="#fff"%s stroke="#fff" stroke-width="4" stroke-linejoin="round">%s</text>' % (x, y, size, anchor, b, s))
    a('<text x="%.1f" y="%.1f" font-size="%d" text-anchor="%s" fill="%s"%s>%s</text>' % (x, y, size, anchor, fill, b, s))

# leaves
for c, (x, y, side, h) in leafpos.items():
    hi = c in PATH_LEAF
    a('<circle cx="%.1f" cy="%.1f" r="8" fill="#fff" stroke="%s" stroke-width="%s"/>' % (x, y, COL_HI if hi else COL_PK, 3.5 if hi else 2.2))
    if side == "l": label(x - 14, y + 5, c, anchor="end")
    elif side == "r": label(x + 14, y + 5, c, anchor="start")
    else: label(x, y + 26, c, anchor="middle")
# hubs
for h, v in HUBS.items():
    x, y = pos[h]
    a('<rect x="%.1f" y="%.1f" width="30" height="30" rx="4" fill="%s" stroke="#fff" stroke-width="2"/>' % (x - 15, y - 15, COL_HF))
    a('<text x="%.1f" y="%.1f" font-size="11" font-weight="bold" fill="#fff" text-anchor="middle">HF</text>' % (x, y + 4))
    if h == "N0CCC":
        label(x + 24, y + 2, "%s  HF hub" % h, 17, "start", "#111", True)
        label(x + 24, y + 19, v["place"], 12, "start", "#444")
    else:
        label(x, y - 38, "%s  HF hub" % h, 17, "middle", "#111", True)
        label(x, y - 22, v["place"], 12, "middle", "#444")
# HF link labels
m = hfmid[("N0BBB", "N0CCC")]; label(m[0] + 12, m[1], "HF link", 13, "start", COL_HF, True)
m = hfmid[("N0AAA", "N0BBB")]; label(m[0] - 14, m[1] - 8, "HF link", 13, "middle", COL_HF, True)
m = hfmid[("N0AAA", "N0CCC")]; label(m[0] + 8, m[1] + 22, "HF link", 13, "middle", COL_HI, True)

# legend + caption
ly = int(MY + MAPH + 25)
a('<rect x="20" y="%d" width="1160" height="118" rx="8" fill="#f6f7f9" stroke="#d0d4da"/>' % ly)
def leg(x, y, kind, text):
    if kind == "hf": a('<line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="4.5" stroke-dasharray="14 8"/>' % (x, y, x + 50, y, COL_HF))
    elif kind == "pk": a('<line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="1.8"/><circle cx="%d" cy="%d" r="7" fill="#fff" stroke="%s" stroke-width="2.2"/>' % (x, y, x + 50, y, COL_PK, x + 50, y, COL_PK))
    elif kind == "lan": a('<line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="2.4" stroke-dasharray="2 4" stroke-linecap="round"/>' % (x, y, x + 50, y, COL_LAN))
    else: a('<line x1="%d" y1="%d" x2="%d" y2="%d" stroke="%s" stroke-width="5"/>' % (x, y, x + 50, y, COL_HI))
    a('<text x="%d" y="%d" font-size="14" fill="#222">%s</text>' % (x + 66, y + 5, text))
leg(40, ly + 28, "hf", "HF (PACTOR / GQTor / VARA HF / ARDOP)")
leg(640, ly + 28, "pk", "VHF/UHF packet (1200/9600, VARA FM)")
leg(40, ly + 58, "lan", "LAN (two boxes of one operator, N0BBB-1 / N0BBB-2)")
leg(640, ly + 58, "hi", "Example path")
a('<text x="40" y="%d" font-size="15" fill="#222">N0AAA-1 sends to N0QQQ: leaf, N0AAA hub, HF, N0CCC hub, leaf. The stations work out the path.</text>' % (ly + 98))
a('</svg>')

os.makedirs(OUT, exist_ok=True)
sp = os.path.join(OUT, "mesh-usa.svg"); pp = os.path.join(OUT, "mesh-usa.png")
open(sp, "w").write("\n".join(o))
try:
    import cairosvg
except ImportError:
    cairosvg = None
if cairosvg: cairosvg.svg2png(url=sp, write_to=pp, output_width=W, background_color="white")
elif shutil.which("rsvg-convert"): subprocess.check_call(["rsvg-convert", "-w", str(W), "-o", pp, sp])
elif shutil.which("inkscape"): subprocess.check_call(["inkscape", "-w", str(W), sp, "-o", pp])
else: sys.exit("no SVG converter; SVG written only")
print(sp, pp)
