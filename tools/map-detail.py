#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
#
# map-detail.py: makes www/map-detail.js, the Soundings map's towns and highways (docs/md/position.md), from
# Natural Earth 1:10m (public domain, https://www.naturalearthdata.com/): every populated place (7342, with its
# scale rank, so the GUI shows big cities when zoomed out and small towns at the State level), and the major
# highways and beltways of North America and Europe (merged end to end, simplified, quantised as map-data.py does).
# The GUI loads it only when the map is first zoomed to the Region or State level.
#   tools/map-detail.py OUT.js PLACES.geojson ROADS.geojson
# (ne_10m_populated_places_simple and ne_10m_roads from github.com/nvkelso/natural-earth-vector, geojson/)
import collections, importlib.util, json, os, sys

spec = importlib.util.spec_from_file_location("map_data", os.path.join(os.path.dirname(os.path.abspath(__file__)), "map-data.py"))
md = importlib.util.module_from_spec(spec); spec.loader.exec_module(md)

ROAD_TOL = 0.04
ROAD_TYPES = ("Major Highway", "Beltway")
ROAD_AREAS = ("North America", "North America x-fade", "Europe")


def merge(ls):
    """Join road segments end to end where their endpoints meet (to 0.001 degree): far fewer, longer lines."""
    key = lambda p: (round(p[0], 3), round(p[1], 3))
    ls = [[tuple(q[:2]) for q in l] for l in ls if len(l) >= 2]
    ends = collections.defaultdict(list)
    for i, l in enumerate(ls): ends[key(l[0])].append(i); ends[key(l[-1])].append(i)
    used, out = [False] * len(ls), []
    for i in range(len(ls)):
        if used[i]: continue
        used[i] = True; cur = ls[i][:]
        for _ in range(2):
            while True:
                k = key(cur[-1]); nxt = [j for j in ends[k] if not used[j]]
                if not nxt: break
                j = nxt[0]; used[j] = True; l = ls[j]
                cur += l[1:] if key(l[0]) == k else l[::-1][1:]
            cur.reverse()
        out.append(cur)
    return out


def main():
    out, places, roads = sys.argv[1:4]
    p = [f["properties"] for f in json.load(open(places))["features"]]
    p.sort(key=lambda x: (x["longitude"], x["latitude"]))
    flat, px, py = [], 0, 0
    for x in p:
        X, Y = round(x["longitude"] * md.Q), round(x["latitude"] * md.Q)
        flat += [X - px, Y - py, int(x["scalerank"])]; px, py = X, Y
    names = "|".join((x["nameascii"] or x["name"]).replace("|", "/") for x in p)
    ls = []
    for f in json.load(open(roads))["features"]:
        q = f["properties"]
        if q.get("type") not in ROAD_TYPES or q.get("continent") not in ROAD_AREAS: continue
        g = f["geometry"]
        ls += [g["coordinates"]] if g["type"] == "LineString" else g["coordinates"] if g["type"] == "MultiLineString" else []
    md.TOL = ROAD_TOL
    data = {"places": flat, "names": names, "roads": md.encode(merge(ls))}
    with open(out, "w") as f:
        f.write("// map-detail.js: the Soundings map's towns and highways (made by tools/map-detail.py; do not edit). Natural Earth\n"
                "// 1:10m populated places and roads: public domain (https://www.naturalearthdata.com/).\n"
                "// places: [dlon, dlat, scalerank, ...] in 0.01 degree units, deltas, in the order of names ('|'-separated);\n"
                "// roads: lines as in map-data.js (major highways and beltways, North America and Europe).\n")
        f.write("window.SIGNUM_MAP_DETAIL = " + json.dumps(data, separators=(",", ":")) + ";\n")
    print(f"{out}: {len(p)} places, {len(data['roads'])} road lines, {os.path.getsize(out)} bytes")


if __name__ == "__main__":
    main()
