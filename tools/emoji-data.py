#!/usr/bin/env python3
# Copyright (C) 2026 Jeff Francis, N0GQ
# SPDX-License-Identifier: GPL-3.0-or-later
#
# emoji-data.py: makes www/emoji-data.js, the chat emoji picker's table (docs/md/chat.md "Emoji"), from
#   - Unicode's emoji-test.txt (the emoji, in order, by group, with their names): /usr/share/unicode/emoji/ on
#     Debian/Ubuntu (package unicode-data), or https://unicode.org/Public/emoji/<version>/emoji-test.txt
#   - CLDR's English annotations (the search words), from https://github.com/unicode-org/cldr-json:
#     cldr-json/cldr-annotations-full/annotations/en/annotations.json and
#     cldr-json/cldr-annotations-derived-full/annotationsDerived/en/annotations.json
# Both are under the Unicode License v3 (https://www.unicode.org/license.txt), which allows this use with the notice.
#
#   tools/emoji-data.py EMOJI_TEST ANNOTATIONS DERIVED > www/emoji-data.js
#
# Only fully-qualified emoji; the skin-tone variants are not listed: an emoji that takes a skin tone is marked, and the
# picker applies the tone the user chose (one modifier after the first code point), as the phone keyboards do.
import json, sys

if len(sys.argv) != 4:
    sys.exit("usage: emoji-data.py EMOJI_TEST ANNOTATIONS DERIVED > www/emoji-data.js")
test, ann_f, der_f = sys.argv[1:4]
ann = json.load(open(ann_f, encoding="utf-8"))["annotations"]["annotations"]
der = json.load(open(der_f, encoding="utf-8"))["annotationsDerived"]["annotations"]
TONES = [chr(c) for c in range(0x1F3FB, 0x1F400)]
ICON = {"Smileys & Emotion": "😀", "People & Body": "👋", "Animals & Nature": "🐻", "Food & Drink": "🍔",
        "Travel & Places": "🚗", "Activities": "⚽", "Objects": "💡", "Symbols": "❤️", "Flags": "🏳️"}

groups, order, allq, version = {}, [], set(), ""
for line in open(test, encoding="utf-8"):
    if line.startswith("# Version:"):
        version = line.split(":", 1)[1].strip()
    if line.startswith("# group:"):
        g = line.split(":", 1)[1].strip()
        if g not in groups and g != "Component":
            groups[g] = []; order.append(g)
        cur = g
        continue
    if "; fully-qualified" not in line:
        continue
    cps, rest = line.split(";", 1)
    e = "".join(chr(int(c, 16)) for c in cps.split())
    allq.add(e)
    if cur == "Component" or any(t in e for t in TONES):
        continue
    name = rest.split("#", 1)[1].strip().split(" ", 2)[2]      # "😀 E1.0 grinning face" -> "grinning face"
    groups[cur].append([e, name])


def toned(e, t):
    # the skin-tone form: the modifier after the first code point (its FE0F, if any, dropped)
    first, rest = e[0], e[1:]
    if rest.startswith("️"):
        rest = rest[1:]
    return first + t + rest


out = []
for g in order:
    items = []
    for e, name in groups[g]:
        a = ann.get(e) or ann.get(e.replace("️", "")) or der.get(e) or der.get(e.replace("️", "")) or {}
        nw = set(name.lower().replace(":", " ").replace(",", " ").split())
        kw = [w for w in a.get("default", []) if w.lower() not in nw and w.lower() != name.lower()]
        tone = 1 if toned(e, TONES[0]) in allq else 0
        items.append([e, name, " ".join(kw)] + ([1] if tone else []))
    out.append([g, ICON.get(g, items[0][0] if items else ""), items])

n = sum(len(g[2]) for g in out)
sys.stdout.write("// emoji-data.js: the chat emoji picker's table (made by tools/emoji-data.py; do not edit).\n"
                 "// Unicode emoji %s (emoji-test.txt) and CLDR English annotations: Unicode License v3,\n"
                 "// https://www.unicode.org/license.txt. Copyright (C) 1991-2026 Unicode, Inc.\n"
                 "// [group, icon, [[emoji, name, search words, 1 if it takes a skin tone], ...]]; %d emoji.\n" % (version, n))
sys.stdout.write("window.EMOJI = " + json.dumps(out, ensure_ascii=False, separators=(",", ":")) + ";\n")
sys.stderr.write("%d emoji in %d groups (Unicode emoji %s)\n" % (n, len(out), version))
