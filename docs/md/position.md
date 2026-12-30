# Positions and the map

Signum knows **this station's position** (from a GPS or set by hand), sends
as much of it as you choose in [soundings](sounding.md), keeps the **other
stations' positions** (as they send them, or as you type them in, with a
label) and draws them on a **line map** in the GUI's **Soundings** tab, each
coloured by how well we hear it. The map is built in: no internet access is
needed.

The tab's top line shows the newest **space-weather bulletin** this station holds (SFI, Kp, A, X-rays, alerts;
hover for the alerts), with **receive space weather** to join `@SPACEWX` and get them from a gateway on the
network ([Gateways](gateways.md#space-weather---gw-spacewx)).

Positions are decimal degrees, south and west negative (`39.5254,-104.7675`),
or a Maidenhead locator (`DM79`, `DM79om`). Never degrees-minutes-seconds.

## This station's position

In order of preference:

1. **GPS** (gpsd, the same connection as the GPS lamp; only with
   **Position from GPS** on: `--position-from-gps on`, the settings file's
   `position-from-gps`, the Configure tab, or `position_set {key:"from_gps"}`;
   off by default, fix 322): its position while it has a 2D or 3D fix no
   older than 30 s. gpsd itself is read at 127.0.0.1:2947 unless `--gps
   HOST:PORT` names another or `--gps off`. Signum never
   opens the GPS's serial port itself. The gpsd can also be set, changed or
   turned off while Signum runs: the Soundings tab's **gpsd** field (`HOST:PORT`,
   a name, an address or `[IPv6]`; blank or `off` for none), or `position_set
   {key:"gps"}`. It is saved in the settings file as `gps`.
   The same gpsd connection also feeds the front panel's **GPS readouts**
   (on by default, a display only unless Position from GPS is on:
   fix, satellites used, 8-character Maidenhead locator, latitude, longitude, speed, course, altitude in seven-segment windows;
   [GUI](gui.md)); their units are `--gps-units imperial|metric` (settings
   file `gps-units`, Configure tab, or `position_set {key:"units"}`; `own`
   in `station_list` carries `gps_units`). They are not shown at all with no
   gpsd or under `--no-gps-position`.
2. **Fixed** (`--position LAT,LON` or `--position LOC`, or typed in the
   Soundings tab; **Clear** forgets it).
3. **`--grid` alone**: shown on the map (the square's centre) but not a source
   for sending: the soundings carry exactly the locator given, as before.

**GPS position never allowed: `--no-gps-position`** (new in 3.0.0-pre1). For stations that must never use or
reveal a GPS position. It exists **only on the command line**: no setting in the settings file, the GUI or the API
turns it on or off (a `no-gps-position` line in the settings file is reported as an unknown option and ignored), so
the only way to change it is to restart Signum with a different command line. The default is to allow the GPS; a
station opts out only by giving the option. While it is given:

- Signum never connects to gpsd for a position (it does not connect to gpsd at all).
- `--gps` on the same command line is refused at start ("give one or the other"); a settings file's `gps` line is
  ignored, and the log says so.
- Every way of setting a gpsd at run time is refused with the reason: the Soundings tab's gpsd field (disabled),
  `position_set {key:"gps"}` (`off` is accepted: there is nothing to turn off), and the examples' `--api` mode.
- The GUI and the API only **show** it: the GPS lamp is shown dark with "GPS position locked off
  (--no-gps-position)", the gpsd field says the same, and the position state in the API (`station_list`'s
  `own`) carries `"gps_locked": true`.
- A fixed position, or none, still works.

The clock is not affected: chrony reading the GPS for the time (`signum-gps-time-setup`) is separate from Signum and
gives it no position.
time (`signum-gps-time-setup`) is separate from Signum and gives no position to it.

## What soundings carry: the precision

`--position-precision P` (or the Soundings tab), rounded at this station
before anything is sent:

| P | Sent | About |
|---|---|---|
| `none` | nothing | |
| `grid4` (default) | a 4-character locator, `DM79` | 1° x 2°, ~110 km |
| `grid6` | a 6-character locator, `DM79OM` | ~5 km |
| `ll2` | `+39.53,-104.77` | ~1.1 km |
| `ll3` | `+39.525,-104.768` | ~110 m |
| `ll4` | 4 decimals | ~11 m |
| `ll5` (`exact`) | 5 decimals | ~1 m |

The precision is never finer than the source: a position set as `DM79` is sent
as `DM79` even with `ll3`. The locators fit the sounding frame Signum has
always sent (version 1, 32 s); lat/lon needs the longer **version 2** frame
(45.9 s, [soundings](sounding.md#version-2-latitude-and-longitude)), so the
default stays a 4-character locator.

A change of what is sent is logged (`[position] ...`) and is an event:
`position <lat> <lon> <precision> <source>` for `--on-event` and `--mqtt`.

## Other stations

- **Sent**: the position in the last sounding heard from a station (a locator
  is kept as its square).
- **From its node record**: the position a station's [node record](nodes.md)
  carries (at the precision it sends; a record arrives with sync, so a station
  you only sync with is on the map without a sounding). Of a sounding and a
  record, the newer counts as the station's own position.
- **Typed in**: a position and a label for any call sign (the Soundings tab,
  or the API's `station_set`), for stations that do not send one. Empty
  position and label removes it.
- **Which wins**: by default a station's own sent position wins over the one
  typed here ("sent position wins", `station_prefer`); the map and the API say
  which was used (`source`: `sent`, `record`, `manual`, `none`).

They are kept in `positions.json` in the state folder (`--state-dir`, default
`~/.local/state/signum/`; format `signum-positions` version 1). Record
positions are not saved there: they come from the records held.

## The map

The **Soundings** tab: coastlines, country borders and U.S. state and Canadian
province borders, drag to pan, Maidenhead fields (and squares when zoomed in).
It has four zoom levels, each a button:

| Level | Shows about |
|---|---|
| **World** | the wide view, 210° of longitude |
| **Continent** | the U.S. or Europe (62°) |
| **Region** | several U.S. states or European countries (24°) |
| **State** | one U.S. state or European country (9°) |

**+** and **−** step one level; the mouse wheel steps one level, keeping the
place under the cursor where it is; double-click zooms in one level on that
place. **fit** picks the closest level that shows every station. Each station is drawn
with its call sign and label:

| Marker | Meaning |
|---|---|
| green | heard in the last hour (a sounding or a link), S/N -12 dB or better |
| amber | heard in the last hour, weaker |
| grey-blue | heard, but not in the last hour |
| hollow | never heard (a position typed in only) |
| dashed square, hollow dot | the position is a locator: the station is somewhere in that square |
| blue diamond | this station |

The status comes from the [channel chart](schedule.md#the-channel-chart-lqa).
Below the map: the station list (click a row to edit its position and label)
and the chart by UTC hour.

**Towns and highways** (the **towns** box, on by default): from Continent down,
towns are drawn with their names, more of them the closer you zoom (the biggest
cities at Continent, all 7,342 Natural Earth populated places at State; where
labels would clash the bigger town wins, and stations always win). At Region
and State, major highways are drawn too, for North America and Europe only.

The map data is Natural Earth (public domain, https://www.naturalearthdata.com/):
the lines are 1:50m, simplified to 0.02° and stored as `www/map-data.js`
(283 KB) by `tools/map-data.py`; the towns and highways are 1:10m, the highways
merged end to end and simplified to 0.04°, stored as `www/map-detail.js`
(196 KB) by `tools/map-detail.py`, which the page loads only the first time the
map is zoomed in.

## API

Over the WebSocket (src/web/README.md "Schedule"): `station_list` (answered
by `{"type":"sched","event":"stations","data":{"mycall","own","prefer_sent","stations":[...]}}`),
`station_set {call, at, label}`, `station_prefer {sent}`, `position_set {key,
value}` (also saved in the settings file): `key` `"precision"` (a value from the
table above), `"fixed"` (`LAT,LON` or a locator; `"none"` or empty clears it) or
`"gps"` (`HOST:PORT`, `"on"` for 127.0.0.1:2947, or `"off"`). `own` is
`{"have","source","precision","gps","gpsd","fixed","lat","lon","grid","sends","sent":{...}}`
(`gpsd` the gpsd in use or `"off"`, `fixed` the typed position);
each station `{"call","label","source","pos","sent","manual","status","last_t","last_snr","khz","chan"}`
with `pos` `{"lat","lon","precision","grid","box":[S,W,N,E]}` (`box` for a
locator).

See also: [soundings](sounding.md), [scheduler](schedule.md).
