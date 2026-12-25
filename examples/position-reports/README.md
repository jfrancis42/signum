# Position reports from a GPS

Reads gpsd every few minutes and publishes the position at a chosen precision (grid4, grid6, or lat/lon to 2-5 decimals): as a file in a synced folder, or as the station's own position on the network map, or both.

Python 3.7 or later, standard library only. It needs the full suite (`signum-all` or `signum-comms`; `signum-modem` has no network features).

**Files**

- `position-reports.py`: the reporter

**Quick start** (`--help` lists every option)

```
position-reports.py --dir ~/.local/state/signum/sync/HQ/shared/positions --call N0FLD --precision grid6
position-reports.py --api ws://127.0.0.1:8770/ --precision ll2 --set-station-precision
position-reports.py --dir DIR --fake 39.53,-104.77 --once     # no GPS: a made-up fix
```

The full guide, with setup, details and caveats: [docs/md/example-position-reports.md](../../docs/md/example-position-reports.md) (also a chapter of the user guide PDF).
