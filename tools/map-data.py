#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
#
# map-data.py: makes www/map-data.js, the Soundings map's line drawing (docs/md/position.md), from Natural Earth
# (public domain, https://www.naturalearthdata.com/): coastlines and country borders (1:50m), U.S. state and
# Canadian province borders (1:50m). Each line is simplified (Douglas-Peucker, TOL degrees) and quantised to
# 0.01 degree, stored as integer deltas so the file stays small; the GUI draws them with no internet access.
#   tools/map-data.py OUT.js COASTLINE.geojson BORDERS.geojson STATES.geojson
# (the GeoJSON files: ne_50m_coastline, ne_50m_admin_0_boundary_lines_land, ne_50m_admin_1_states_provinces_lines
#  from github.com/nvkelso/natural-earth-vector, geojson/)
import json, sys

TOL = 0.02
Q = 100   # 0.01 degree


def simplify(pts, tol):
    if len(pts) < 3: return pts
    keep = [False] * len(pts); keep[0] = keep[-1] = True
    stack = [(0, len(pts) - 1)]
    while stack:
        a, b = stack.pop()
        ax, ay = pts[a]; bx, by = pts[b]
        dx, dy = bx - ax, by - ay
        n2 = dx * dx + dy * dy
        best, bi = -1.0, -1
        for i in range(a + 1, b):
            px, py = pts[i]
            if n2 == 0: d = (px - ax) ** 2 + (py - ay) ** 2
            else:
                t = max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / n2))
                d = (px - ax - t * dx) ** 2 + (py - ay - t * dy) ** 2
            if d > best: best, bi = d, i
        if bi >= 0 and best > tol * tol:
            keep[bi] = True
            stack += [(a, bi), (bi, b)]
    return [p for p, k in zip(pts, keep) if k]


def lines(path, want=None):
    g = json.load(open(path))
    for f in g["features"]:
        if want and not want(f.get("properties") or {}): continue
        geo = f["geometry"]
        parts = [geo["coordinates"]] if geo["type"] == "LineString" else geo["coordinates"] if geo["type"] == "MultiLineString" else []
        for p in parts: yield p


def encode(ls):
    out = []
    for l in ls:
        s = simplify([(x, y) for x, y, *_ in l], TOL)
        q = []
        for x, y in s:
            p = (round(x * Q), round(y * Q))
            if not q or q[-1] != p: q.append(p)
        if len(q) < 2: continue
        flat, px, py = [], 0, 0
        for x, y in q: flat += [x - px, y - py]; px, py = x, y
        out.append(flat)
    return out


def main():
    out, coast, borders, states = sys.argv[1:5]
    data = {
        "coast": encode(lines(coast)),
        "borders": encode(lines(borders)),
        "states": encode(lines(states, lambda p: (p.get("adm0_a3") or p.get("ADM0_A3")) in ("USA", "CAN"))),
    }
    with open(out, "w") as f:
        f.write("// map-data.js: the Soundings map's lines (made by tools/map-data.py; do not edit). Natural Earth 1:50m coastlines,\n"
                "// country borders, U.S. state and Canadian province borders: public domain (https://www.naturalearthdata.com/).\n"
                "// Each line: [lon0, lat0, dlon, dlat, ...] in 0.01 degree units (deltas after the first point).\n")
        f.write("window.SIGNUM_MAP = " + json.dumps(data, separators=(",", ":")) + ";\n")
    n = sum(len(v) for v in data.values())
    print(f"{out}: {n} lines, {sum(len(l) for v in data.values() for l in v) // 2} points")


if __name__ == "__main__":
    main()
