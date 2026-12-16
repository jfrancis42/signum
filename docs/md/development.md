# Developer notes

Notes for people changing Signum's code. The user guide is the rest of this
directory; the WebSocket protocol is in [src/web/README.md](../../src/web/README.md).

## Environment knobs

Signum reads a number of environment variables that are not options: tuning
values, test hooks that fake a fault or a device, debug and profiling output,
and a few paths. Each one is registered in **`src/knobs.hpp`**: its name, type,
what happens when it is not set, a category (`tune`, `test`, `debug`, `env`) and
a one-line purpose. `signum --list-knobs` prints that table, with the value of
each knob that is set in the environment.

The rules:

- **Register it first.** A new knob gets its entry in `src/knobs.hpp` and is read
  with `SIGNUM_KNOB("NAME")`, which returns `std::getenv("NAME")` and does not
  compile for a name that is not registered. The call site keeps its own parse
  rule (set or unset, `atoi`, `atof`, `"0"` against unset); the registry entry
  says what that rule is. `tools/knobs_lint.sh` checks the other direction too:
  every name read in `src/` is registered and every entry is still read.
- **An A/B switch lives only until the A/B is decided.** A change measured against
  the old behaviour may put the new path behind a switch for the comparison.
  Once the result is in, the losing side is deleted together with its switch:
  the code keeps one path and a short comment on why it is that one (the
  measurement belongs in the release notes or the design notes, not in a switch).
  Keep a switch only when it is a real tuning value, a hook the test suite uses
  (including the suite's checks that the old behaviour still fails a regression
  test), or debug output.
- **Prefixes:** `P1_`, `P2_`, `P3_` for the protocol code, `P1U_` / `P3U_` /
  `UNPROTO_` for the unproto receivers, `GQTOR_` for GQTor, `SIGNUM_` for the
  application around the modem. `_TEST_` in a name marks a test hook.

The 2026-12 clean-up removed the switches of decided A/B tests from the P1, P2,
P3, unproto, application and GQTor code (see the release notes), and every read
now goes through `SIGNUM_KNOB`. A switch whose A/B is still open is marked
`[undecided]` in its registry entry: decide it, then delete the losing side.
