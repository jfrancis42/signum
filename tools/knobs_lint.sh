#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
# knobs_lint.sh: every environment variable read in src/ is registered in src/knobs.hpp, and every entry
# there is still read somewhere (docs/md/development.md, "Environment knobs").
#   tools/knobs_lint.sh            from the repository root; exit status 1 on a mismatch
# A read is std::getenv("NAME") or SIGNUM_KNOB("NAME") (SIGNUM_KNOB already fails to compile for an
# unregistered name; plain getenv, still used by the GQTor code, is checked only here).
set -u -o pipefail
cd "$(dirname "$0")/.."
reg=$(grep -oE '^\s*\{"[A-Z][A-Z0-9_]*", Type::' src/knobs.hpp | grep -oE '"[A-Z0-9_]+"' | tr -d '"' | sort -u)
# names read: direct reads, plus names chosen by a ternary inside getenv(...) / SIGNUM_KNOB(...)
src_=$(find src -name '*.cpp' -o -name '*.hpp' | grep -v '^src/knobs.hpp$')
read_=$( { grep -hoE '(getenv|SIGNUM_KNOB)\(\s*"[A-Z][A-Z0-9_]*"' $src_; \
          grep -hoE '(getenv|SIGNUM_KNOB)\([^()";]*\?\s*"[A-Z][A-Z0-9_]*"\s*:\s*"[A-Z][A-Z0-9_]*"' $src_; } \
        | grep -oE '"[A-Z][A-Z0-9_]*"' | tr -d '"' | sort -u)
missing=$(comm -13 <(echo "$reg") <(echo "$read_"))
unused=$(comm -23 <(echo "$reg") <(echo "$read_"))
fail=0
# a name the lint cannot see (a helper taking the name as an argument) hides a knob from the registry
computed=$(grep -nE 'getenv\(' $src_ | grep -vE 'getenv\(\s*"' | grep -vE 'getenv\([^()";]*\?\s*"')
if [ -n "$computed" ]; then echo "knobs_lint: getenv with a computed name (pass SIGNUM_KNOB(\"NAME\")'s value instead):"; echo "$computed" | sed 's/^/  /'; fail=1; fi
if [ -n "$missing" ]; then echo "knobs_lint: read in src/ but not registered in src/knobs.hpp:"; echo "$missing" | sed 's/^/  /'; fail=1; fi
if [ -n "$unused" ]; then echo "knobs_lint: registered in src/knobs.hpp but read nowhere in src/:"; echo "$unused" | sed 's/^/  /'; fail=1; fi
[ $fail = 0 ] && echo "knobs_lint: ok ($(echo "$reg" | wc -l) knobs, all registered and all read)"
exit $fail
