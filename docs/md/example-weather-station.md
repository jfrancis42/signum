# Example: a remote weather station on periodic syncs

A station in the field gathers readings every few minutes; once an hour a scheduled [sync](sync.md) carries
everything new to headquarters over the radio. Nobody touches either station. This is the simplest kind of data
gathering Signum does: **a program writes small files into a synced folder, and the [scheduler](schedule.md)
decides when they travel.** The same pattern fits river gauges, generator logs, shelter counts or any other
periodic report.

`examples/weather-station/wx-station.py` (installed as
`/usr/share/signum/examples/weather-station/wx-station.py`) is a stand-in weather station for trying this out. It
has no sensors: it fetches the current weather from the web (the US National Weather Service's observations, then
Open-Meteo for anything missing; no API keys) and writes one JSON file per sample. Replace its `sample()` function
with real sensor reads and it is a real station. Python 3.7 or later, standard library only. The schedule needs the full
suite (`signum-all` or `signum-comms`, not `signum-modem`, which has no scheduler).

## The parts

```
FIELD1 (the weather station)                         HQ
  wx-station.py, every 5 min                           files arrive in
  -> SYNC/HQ/shared/weather/nyc/wx-nyc-...json         SYNC/FIELD1/shared/weather/nyc/
  schedule: sync with HQ every 60 min  ---- radio --->
```

`SYNC` is each station's sync root (`--sync-dir`, by default `~/.local/state/signum/sync`). At FIELD1 the folder
shared with HQ is `SYNC/HQ/`; at HQ the same files are in `SYNC/FIELD1/` ([Folder layout](sync.md#folder-layout)).
Put the readings under `shared/`, the ordinary two-way shared folder.

## 1. The readings, at FIELD1

```
wx-station.py --dir ~/.local/state/signum/sync/HQ/shared/weather/nyc
```

Every 300 s (`--interval SECONDS` to change it; `--once` for a single sample) it writes
`wx-nyc-YYYYMMDDTHHMMSSZ.json` (UTC), about 700 bytes: temperature, sea-level pressure, humidity, rainfall in the
last hour, wind speed and direction, each with the source and time it came from. A file is written under a hidden
temporary name and renamed, so a sync never sees half of one. It runs until stopped; it needs no cron.

The defaults report New York's Central Park. Elsewhere: `--name` (in the file names), `--label`, `--lat`/`--lon`
(Open-Meteo, worldwide) and `--nws` (NWS station ids, US only; `--nws ''` for none), for example
`--name den --label "Denver" --lat 39.85 --lon -104.66 --nws KDEN`.

To keep it running in the background, a systemd user unit is enough:

```ini
# ~/.config/systemd/user/wx-station.service
[Unit]
Description=weather readings into the Signum sync folder
[Service]
ExecStart=/usr/share/signum/examples/weather-station/wx-station.py --dir %h/.local/state/signum/sync/HQ/shared/weather/nyc
Restart=on-failure
[Install]
WantedBy=default.target
```

`systemctl --user enable --now wx-station` (and `loginctl enable-linger` so it runs without a login).

## 2. The schedule, at FIELD1

One `sync` entry: **sync with HQ every 60 minutes**. In the Schedule tab: a new entry, action `sync`, peer `HQ`,
days `daily`, at `00:05`, every `60`; frequency 0 (stay on the current scheduled frequency) or one of its own. As
JSON ([file format](schedule.md#file-formats)):

```json
{"id":"wx","on":true,"days":"daily","at":"00:05","every":60,"until":"","khz":0,"mode":"","power":0,"tune":false,
 "action":"sync","peer":"HQ","chan":"","transport":"signum-hf","also_current":true,"control":"unattended","grace":10}
```

The sync moves only what changed since the last one, both ways, so each hour carries that hour's dozen new files.
Either station can be the caller: HQ can just as well poll each field station in turn on its own schedule, which
keeps the calls from colliding when several field stations report to one HQ (give each a different minute).

Things to get right:

- **Unattended operation.** A station running a schedule with nobody present is under automatic control. In the
  US that is allowed only in the [97.221(b)](schedule.md#the-us-rule-checks---rules-us-the-default) segments, and
  the scheduler's rule checks refuse an unattended entry anywhere else. Pick the frequency accordingly, or keep
  an operator present (`attended`).
- **Clocks.** Both stations must agree on the time, or a call near a frequency change misses: NTP with internet,
  NTP fed by a GPS without ([Every station's clock must be right](schedule.md#every-stations-clock-must-be-right)).
- **Airtime.** Twelve 700-byte files an hour is about 8 KB before the link's compression. File sync checks every
  file before it uses airtime and holds anything that would keep the link busy past its airtime limit
  ([sync](sync.md)); the Sync tab shows the estimate. On a slow or poor path, sample less often or sync less often
  rather than letting the backlog grow.

## 3. At HQ

The files appear in `SYNC/FIELD1/shared/weather/nyc/` after each sync, and the Sync tab lists what came in. Any
tool can read them; for example, everything so far as CSV:

```
python3 - <<'EOF'
import glob, json, os
d = os.path.expanduser("~/.local/state/signum/sync/FIELD1/shared/weather/nyc")
print("sampled,temp_c,pressure_hpa,humidity_pct,rain_mm,wind_kmh,wind_dir")
for f in sorted(glob.glob(d + "/wx-*.json")):
    r = json.load(open(f))
    print(r["sampled"], r["temperature"]["c"], r["pressure"]["hpa"], r["humidity_pct"],
          r["rain_last_hour"]["mm"], r["wind"]["kmh"], r["wind"]["dir"], sep=",")
EOF
```

## Housekeeping

The folder is **shared**: deleting a file at either station deletes it at the other at the next sync. So keep the
station's folder trimmed (FIELD1, say, deletes readings older than a week), and have HQ **copy** what it wants to
keep out of the sync folder into its own archive first. That keeps every sync's comparison small and the radio
busy only with new readings.

## Trying it without radios

`signum-loopback-default` runs two stations on one computer joined by a simulated audio link
([Running: two Signums on one machine](running.md#two-signums-on-one-machine)): point `--dir` at station A's
folder shared with B (`STATE/loopback/A/sync/TESTB/shared/weather/nyc`), give A a schedule entry that syncs with
TESTB every few minutes, and watch the files appear in B's `TESTA/shared/weather/nyc`.
