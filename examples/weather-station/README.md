# A remote weather station on periodic syncs

A stand-in weather station: every few minutes it fetches the current weather (US National Weather Service, then Open-Meteo; no API keys) and writes one JSON file into a synced folder. A schedule carries the new files to headquarters once an hour, unattended. Replace its `sample()` function with real sensors, or use the same pattern for any periodic report.

Python 3.7 or later, standard library only.

**Files**

- `wx-station.py`: the collector (Python 3, standard library only)

**Quick start** (`--help` lists every option)

```
wx-station.py --dir ~/.local/state/signum/sync/HQ/shared/weather/nyc
wx-station.py --dir DIR --interval 60 --once        # one sample, then exit
```

The full guide, with setup, details and caveats: [docs/md/example-weather-station.md](../../docs/md/example-weather-station.md) (also a chapter of the user guide PDF).
