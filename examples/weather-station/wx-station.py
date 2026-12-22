#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
"""wx-station.py: a stand-in weather station that reports through Signum's file sync.

An example of data gathering over a periodic sync (docs/md/example-weather-station.md). Every INTERVAL seconds
(default 300) it "reads the sensors" -- in this demonstration it fetches the current weather from the web -- and
writes one small time-stamped JSON file into a folder that Signum syncs with another station. Scheduled syncs then
carry the readings over the radio. No sensors and no cron: it runs on its own timer until stopped (Ctrl-C or
SIGTERM). Replace sample() with real sensor reads to make it a real station.

Data (no API keys): the US National Weather Service's latest observation from the stations given with --nws (in
order; each fills the values the ones before it left out), then Open-Meteo's current conditions at --lat/--lon for
anything still missing (Open-Meteo works anywhere; the NWS only in the US). Each value records where it came from
and when that source observed it. NWS observations change about hourly, so 5-minute samples often repeat.

Readings: temperature (C, F), sea-level pressure (hPa, inHg), humidity (%), rainfall in the last hour (mm, in),
wind speed (km/h, mph), wind direction (degrees true, compass point).

Files: DIR/wx-NAME-YYYYMMDDTHHMMSSZ.json (UTC, the time of the sample), about 700 bytes each, written to a hidden
temporary name and renamed, so a sync never picks up half a file.

Usage:
  wx-station.py --dir DIR [--interval SECONDS] [--once] [--name NAME] [--lat LAT --lon LON] [--nws IDS]

DIR is where the files go. To have them reach station PEER, put them in a folder this station shares with it:
  SYNC_ROOT/PEER/shared/weather/NAME
for example ~/.local/state/signum/sync/N0HQ/shared/weather/nyc (SYNC_ROOT is --sync-dir, by default
~/.local/state/signum/sync). The defaults report New York City's Central Park (KNYC, then LaGuardia KLGA).
Standard library only (Python 3.7 or later).
"""
import argparse
import datetime as dt
import json
import os
import signal
import sys
import time
import urllib.request

NWS_URL = "https://api.weather.gov/stations/%s/observations/latest"
OM_URL = ("https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
          "&current=temperature_2m,relative_humidity_2m,pressure_msl,precipitation,wind_speed_10m,wind_direction_10m"
          "&timezone=UTC")
UA = "signum-wx-station/1.0"          # the NWS asks for a User-Agent; a generic one, no personal details
POINTS = ["N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE", "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"]
KEYS = ("temp_c", "pressure_hpa", "humidity_pct", "rain_1h_mm", "wind_kmh", "wind_dir_deg")


def log(msg):
    print(dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M:%SZ"), msg, flush=True)


def get_json(url, timeout=20):
    req = urllib.request.Request(url, headers={"User-Agent": UA, "Accept": "application/geo+json, application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.load(r)


def nws(station):
    """A station's latest NWS observation: {key: value} in C / hPa / % / mm / km/h / degrees, and its time."""
    p = get_json(NWS_URL % station)["properties"]
    scale = {"wmoUnit:Pa": 0.01, "wmoUnit:m": 1000.0}     # to hPa, to mm; the rest is already in these units
    def v(k):
        x = p.get(k) or {}
        return None if x.get("value") is None else x["value"] * scale.get(x.get("unitCode"), 1.0)
    return {"temp_c": v("temperature"), "pressure_hpa": v("seaLevelPressure") or v("barometricPressure"),
            "humidity_pct": v("relativeHumidity"), "rain_1h_mm": v("precipitationLastHour"),
            "wind_kmh": v("windSpeed"), "wind_dir_deg": v("windDirection")}, p.get("timestamp")


def open_meteo(lat, lon):
    c = get_json(OM_URL % (lat, lon))["current"]
    return {"temp_c": c.get("temperature_2m"), "pressure_hpa": c.get("pressure_msl"),
            "humidity_pct": c.get("relative_humidity_2m"), "rain_1h_mm": c.get("precipitation"),
            "wind_kmh": c.get("wind_speed_10m"), "wind_dir_deg": c.get("wind_direction_10m")}, (c.get("time") or "") + "Z"


def sample(a):
    """One reading: the record to write, or None when no source answered. Replace this with real sensors."""
    vals, src, when = {}, {}, {}
    for st in a.nws:
        if len(vals) == len(KEYS):
            break
        try:
            n, t = nws(st)
            got = False
            for k, x in n.items():
                if k not in vals and x is not None:
                    vals[k], src[k], got = x, "NWS " + st, True
            if got:
                when["NWS " + st] = t
        except Exception as e:                            # a source down is not fatal: the next fills in
            log(f"NWS {st}: {e}")
    if len(vals) < len(KEYS):
        try:
            o, t = open_meteo(a.lat, a.lon)
            for k, x in o.items():
                if k not in vals and x is not None:
                    vals[k], src[k] = x, "Open-Meteo"
            when["Open-Meteo"] = t
        except Exception as e:
            log(f"Open-Meteo: {e}")
    if not vals:
        return None
    r = lambda x, n=1: None if x is None else round(x, n)
    t_c, p, h, rain, w, d = (vals.get(k) for k in KEYS)
    return {
        "station": a.label,
        "lat": a.lat, "lon": a.lon,
        "temperature": {"c": r(t_c), "f": r(None if t_c is None else t_c * 9 / 5 + 32)},
        "pressure": {"hpa": r(p), "inhg": r(None if p is None else p * 0.0295300, 2)},
        "humidity_pct": None if h is None else round(h),
        "rain_last_hour": {"mm": r(rain), "in": r(None if rain is None else rain / 25.4, 2)},
        "wind": {"kmh": r(w), "mph": r(None if w is None else w * 0.621371),
                 "dir_deg": None if d is None else round(d), "dir": None if d is None else POINTS[int((d % 360) / 22.5 + 0.5) % 16]},
        "source": src,
        "observed": when,
        "missing": [k for k in KEYS if k not in vals],
    }


def write(dirpath, name, t, rec):
    os.makedirs(dirpath, exist_ok=True)
    fn = f"wx-{name}-" + t.strftime("%Y%m%dT%H%M%SZ") + ".json"
    rec = {"sampled": t.strftime("%Y-%m-%dT%H:%M:%SZ"), **rec}
    tmp = os.path.join(dirpath, "." + fn + ".tmp")
    with open(tmp, "w") as f:
        json.dump(rec, f, indent=1)
        f.write("\n")
    os.replace(tmp, os.path.join(dirpath, fn))
    return fn


def main():
    ap = argparse.ArgumentParser(
        description="A stand-in weather station: one small JSON file per sample into a Signum sync folder.",
        epilog="Suggested DIR: SYNC_ROOT/PEER/shared/weather/NAME, e.g. ~/.local/state/signum/sync/N0HQ/shared/weather/nyc "
               "(SYNC_ROOT is Signum's --sync-dir; PEER the station the readings go to).")
    ap.add_argument("--dir", required=True, help="where the files go (see below)")
    ap.add_argument("--interval", type=float, default=300, help="seconds between samples (default 300; at least 10)")
    ap.add_argument("--once", action="store_true", help="take one sample and exit")
    ap.add_argument("--name", default="nyc", help="a short name used in the file names (default nyc)")
    ap.add_argument("--label", default="NYC (Central Park) -- demonstration, fetched from the web", help="the station's description in each file")
    ap.add_argument("--lat", type=float, default=40.7789, help="latitude for Open-Meteo (default Central Park)")
    ap.add_argument("--lon", type=float, default=-73.9692, help="longitude for Open-Meteo")
    ap.add_argument("--nws", default="KNYC,KLGA", help="NWS station ids, comma-separated, tried in order ('' = none; US only)")
    a = ap.parse_args()
    a.nws = [s.strip().upper() for s in a.nws.split(",") if s.strip()]
    if a.interval < 10:
        ap.error("--interval: at least 10 seconds (be kind to the free weather services)")
    if not all(c.isalnum() or c in "-_" for c in a.name):
        ap.error("--name: letters, digits, - and _ only")
    a.dir = os.path.expanduser(a.dir)
    stop = []
    signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
    log(f"sampling every {a.interval:g} s into {a.dir}")
    nxt = time.monotonic()
    try:
        while not stop:
            t = dt.datetime.now(dt.timezone.utc)
            rec = sample(a)
            if rec is None:
                log("no data from any source this time; trying again at the next sample")
            else:
                fn = write(a.dir, a.name, t, rec)
                w = rec["wind"]
                log(f"{fn}: {rec['temperature']['c']} C, {rec['pressure']['hpa']} hPa, {rec['humidity_pct']} %, "
                    f"rain {rec['rain_last_hour']['mm']} mm, wind {w['kmh']} km/h from {w['dir']}"
                    + (f" (missing: {', '.join(rec['missing'])})" if rec["missing"] else ""))
            if a.once:
                break
            nxt += a.interval                              # a fixed cadence: a slow fetch does not push later samples back
            while not stop and time.monotonic() < nxt:
                time.sleep(min(1.0, nxt - time.monotonic()))
            if time.monotonic() - nxt > a.interval:        # fell far behind (a suspend): restart the cadence from now
                nxt = time.monotonic()
    except KeyboardInterrupt:
        pass
    log("stopped")


if __name__ == "__main__":
    sys.exit(main())
