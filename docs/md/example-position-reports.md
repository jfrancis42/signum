# Example: position reports from a GPS

A mobile or portable station (a vehicle, a search team, an expedition camp) reports where it is every few
minutes, at a precision it chooses: a 4-character grid square for "roughly where", two decimals (about a
kilometre) for "which road". HQ sees it on its map or in a file, with no operator at either end.

`examples/position-reports/position-reports.py` (installed as
`/usr/share/signum/examples/position-reports/position-reports.py`) reads one fix from gpsd every N minutes,
rounds it, and publishes it in one or both of two ways:

- **`--dir DIR`: a file in a synced folder**, as the [weather station](example-weather-station.md) does. HQ
  gets the file at the next [sync](sync.md); any program can read it. With `--track`, one file per report: a
  track.
- **`--api URL`: the station's own position**, through Signum's WebSocket API (`position_set`, key `fixed`). It
  goes out in the station's [node record](nodes.md) and its [soundings](sounding.md), and HQ's Soundings tab
  draws it on the map ([Positions](position.md)).

`--fake LAT,LON[,STEP]` stands in for a GPS. Python 3.7 or later, standard library only. The full suite is
needed for `--api` and for sync (`signum-all` or `signum-comms`, not `signum-modem`).

**First, check you need it.** If gpsd runs on the same computer as Signum and you only want the station's position on
HQ's map, Signum does that itself: `--gps` (or the Soundings tab's **gpsd** field) and `--position-precision`
([This station's position](position.md#this-stations-position)). This script is for the other cases: a file HQ
can process or keep as a track, a report rate of your own, the GPS on another computer, or a position rounded
by a program before Signum ever sees it.

## The precision

The words of [position.md](position.md#what-soundings-carry-the-precision):

| `--precision` | Published | About |
|---|---|---|
| `grid4` | `DM79` | ~110 km |
| `grid6` (default) | `DM79om` | ~5 km |
| `ll2` | `39.53,-104.77` | ~1.1 km |
| `ll3`, `ll4`, `ll5` | 3, 4, 5 decimals | ~110 m, ~11 m, ~1 m |

The rounding is done by the script, before anything is written or sent: the exact fix never leaves it.

With `--api`, the station then sends **the coarser of** this precision and its own `--position-precision`
(default `grid4`; a position set as a locator is never sent finer than the locator). So `--precision ll2` alone
still goes out as `DM79`. `--set-station-precision` sets the station's precision to `--precision` as well
(`position_set` key `precision`). Latitude and longitude need the longer version 2 sounding frame
([soundings](sounding.md#version-2-latitude-and-longitude)), which is why the station's default is a locator.

## Running it

From gpsd, every 10 minutes, into the folder this station shares with HQ:

```
position-reports.py --dir ~/.local/state/signum/sync/HQ/shared/positions --call N0FLD --precision grid6
```

```
2026-12-22 20:45:19Z a grid6 position every 10 min into /home/op/.local/state/signum/sync/HQ/shared/positions, from gpsd 127.0.0.1:2947
2026-12-22 20:45:19Z pos-n0fld.json: DM65qc
```

The file (`pos-NAME.json`; NAME is `--name`, else the call in lower case), written under a hidden name and
renamed so a sync never sees half of it:

```json
{"signum_position": 1, "call": "N0FLD", "reported": "2026-12-22T20:47:53Z", "fix": "2026-12-22T20:47:53.000Z",
 "precision": "ll2", "lat": 35.08, "lon": -106.65, "source": "gpsd"}
```

(`"grid": "DM65qc"` in place of `lat`/`lon` at `grid4`/`grid6`; `source` is `gpsd` or `fake`.) By default the one
file is rewritten each time, so each sync carries only the newest position. `--track` writes
`pos-NAME-YYYYMMDDTHHMMSSZ.json` per report instead; keep that folder trimmed as the weather example's
[Housekeeping](example-weather-station.md#housekeeping) says.

As the station's own position, through its API:

```
position-reports.py --api ws://127.0.0.1:8770/ --precision ll2 --set-station-precision
```

```
2026-12-22 20:47:53Z station position 35.08,-106.65 set; it sends 35.08,-106.65 at ll2
```

Both at once: give `--dir` and `--api`.

- `--interval MINUTES` (default 10), `--once` (one report), `--changes-only` (skip a report whose rounded
  position is the same as the last: at `grid4`, a parked vehicle sends nothing).
- `--gpsd HOST:PORT` (default `127.0.0.1:2947`). It connects, sends `?WATCH={"enable":true,"json":true}`, takes
  the first `TPV` with a 2D or 3D fix (`mode` 2 or 3) within 20 s, and closes. No fix: that report is skipped and
  logged.
- `--fake LAT,LON[,STEP]`: no GPS; start at LAT,LON and move STEP km east at each report (0, the default, stands
  still).
- `--auth USER:PASS` (or `SIGNUM_WS_AUTH`) for a station with `--ws-auth`.

**Things to get right with `--api`.**

- A GPS that Signum reads itself (`--gps` with a fix) **wins** over the fixed position this script sets; the log
  then says "the station uses its gps position". Use one or the other.
- `position_set` also writes the position to the settings file (`position = ...`), as the Soundings tab does, so
  it survives a restart. That is one small write per report.
- The node record carrying the position is reissued at most every 10 minutes (`min_interval_s`, 600 s: a change
  waits), and reaches HQ with the next sync. A report every 2 minutes does not move HQ's marker every 2 minutes.

A systemd user unit keeps it running:

```ini
# ~/.config/systemd/user/position-reports.service
[Unit]
Description=position reports from gpsd
After=gpsd.service
[Service]
ExecStart=/usr/share/signum/examples/position-reports/position-reports.py --dir %h/.local/state/signum/sync/HQ/shared/positions --call N0FLD
Restart=on-failure
[Install]
WantedBy=default.target
```

`systemctl --user enable --now position-reports` (and `loginctl enable-linger` so it runs without a login).

## At HQ: on the map

- **`--api`**: nothing to do. The field station's node record arrives with a sync (with this station or through
  others), and the Soundings tab draws the station at the position the record carries (`source` `record` in
  `station_list`; [Other stations](position.md#other-stations)). Its soundings carry the same position to
  every station that hears them. Reports from [forms](forms.md) the station fills in carry it too.
- **`--dir`**: the file arrives in `SYNC/FIELD/shared/positions/` (SYNC is HQ's sync root, FIELD the field
  station's call). It is a file, not a position Signum knows: Signum's map does not read it. To put it on the
  map, type it in (the Soundings tab's station list), or have a script at HQ do so with `station_set`:

  ```json
  {"type":"station_set","call":"N0FLD","at":"35.08,-106.65","label":"report 20:47Z"}
  ```

  A position typed in is drawn only while the station's own sent position does not win ("sent position wins",
  `station_prefer`; [Other stations](position.md#other-stations)).

## Trying it without radios

`signum-loopback-default` runs two stations on one computer ([Two Signums on one
machine](running.md#two-signums-on-one-machine)). Point the script at station B with a fake fix:

```
position-reports.py --api ws://127.0.0.1:8772/ --fake 39.53,-104.77,2 --interval 1 \
  --dir ~/.local/state/signum/loopback/B/sync/TESTA/shared/positions --call TESTB
```

B's Soundings tab shows its own position moving east; after a sync the file is in A's `TESTB/shared/positions`,
and after B's next record (within 10 minutes) and another sync, A's map shows TESTB.
