# Beacons

A **beacon** says "this station is here" on a 2 m or 70 cm packet or VARA FM channel: one connectionless frame, sent
every 15 to 60 minutes, never a link. Every Signum that hears it keeps a list of who was heard, when, how often, on
which modem, and what the beacon said. The list is the **Beacons** tab (a table and a 24 h chart); a station whose map
entry has a position is also drawn on the **Soundings** map.

Beacons are **off by default**. The heard list is always kept, beacons on or off.

```
signum --kiss-modem 127.0.0.1:8001,call=N0XYZ-7,freq=145010 --beacon on                      # Dire Wolf's KISS port
signum --agw 8000,call=N0XYZ-7,freq=145010 --beacon on --beacon-interval 20                    # Dire Wolf's AGW port
signum --vara-modem 127.0.0.1:8300,modem=fm,kiss=8100,freq=145050 --beacon on                  # VARA FM / XARA FM
```

## Which modems

| Modem | Option | Sent as | Heard from |
|---|---|---|---|
| A KISS TNC or soft modem (Dire Wolf, a Kantronics, modem73) | `--kiss-modem` | an AX.25 UI frame | every UI frame the modem passes up |
| Dire Wolf over AGW | `--agw` | AGW `M` (unproto), PID F0 | Dire Wolf's raw monitoring (`k`), every frame it decodes |
| VARA FM, XARA FM | `--vara-modem ...,kiss=[HOST:]PORT` | an AX.25 UI frame to the modem's **KISS port** | the same KISS port |

- **Packet:** an AX.25 UI frame, PID F0, from the modem's call (`call=` on the option, else the station's call: that
  is also the station's legal identification) to **`BEACON`**. A plain packet monitor shows the text.
- **VARA FM and XARA FM:** both have a KISS port (TCP 8100 by default) that takes an AX.25 UI frame and **broadcasts it
  unconnected** with the modem's own waveform; what other VARA-protocol stations on the channel receive comes back
  out of the same port. Signum opens that port as a third connection beside the command and data ports, only when
  `kiss=` is given. Only VARA-protocol modems decode it (not a 1200 baud packet station). Sources: XARA's KISS server
  (its `--kiss-port N|off`, default 8100, on in FM; the frame is re-encoded compactly for the air and given back as
  AX.25), kept the same in the wrol-xara fork; VARA FM 4.1.7 and later (its KISS interface, port 8100). The idea is
  theirs; nothing of their code is in Signum. Not yet tried against VARA FM itself (Windows) or over the air.
- **Not on HF.** `kiss=` on an HF modem (`modem=hf`, or one that says it is HF) is refused, and an HF modem never
  sends one. A KISS modem or Dire Wolf on HF: `beacon=off` on its option (it then neither sends nor lists beacons).
  Signum's own modem (P1-P3, GQTor) and ARDOP send none. **HF beacons are a possible later addition, not available
  today**: the format, the timing and the heard list are not tied to packet or FM (a transport field says where a
  beacon was heard), and a modem joins through four calls of the transport interface (`beacon_medium`,
  `beacon_idle`, `send_beacon`, the `on_ui` hook), so an HF sender would be one more implementation.

`freq=KHZ` on `--kiss-modem`, `--agw` and `--vara-modem` says where that modem's radio is; it is shown with what that
modem hears (informational: Signum does not tune a packet radio).

## When a beacon goes out

- **The first** a random 5 to 30 s after beacons are switched on (at start-up or at run time), when the channel is idle.
- **Then every interval** (`--beacon-interval`, 15 to 60 minutes, default 30; anything else is refused) **plus or
  minus a random 0 to 3 minutes**, drawn again every time, so two stations that collided once rarely collide again.
- **Counted from the last beacon actually sent**, never aligned to clock times: a beacon that waited 10 minutes for a
  busy channel moves the next one 10 minutes too. Changing the interval moves the next one to the last beacon plus
  the new interval.
- **Never while a link is up** through that modem, while it still has data to send, while it is transmitting or says
  the channel is busy (VARA's `BUSY`, `PTT ON`, `BUFFER`), or within 3 s of a frame heard or sent. A beacon that is due
  waits until all of that is clear and then goes out at once (the modem's own CSMA, persist and slot time decide the
  moment); the Beacons tab and `BEACON` say what it waits for.
- Not without a call sign (`--call`, not N0CALL). Each modem that can beacon has its own schedule.
- For tests, `SIGNUM_TEST_BEACON_INTERVAL_S=N` (environment, read at start) replaces the minutes with N seconds, the
  dither with N/10 s and the first delay with 1-3 s ([knobs](development.md)). For tests (on the loopback or a bench), not for a station left running.

## The format (version 1)

The AX.25 info field (at most 256 bytes):

```
SGNB1|call=N0XYZ|sw=signum 3.0.0-pre5|fl=fe
```

- **`SGNB`** then the **format version** (decimal digits, 1 today), then fields **`|key=value`**.
- **Keys:** 1 to 16 of `a-z 0-9 _ . -`, the first a letter. A key not of that form is skipped (and counted).
- **Values:** any bytes, escaped as `%XX` (two hex digits) for `%`, `|`, every byte below 0x20, 0x7F and every byte
  0x80 and above (so UTF-8 is escaped too, and the frame on the air is printable ASCII). `=` needs no escape (the first
  `=` splits key from value). A value is at most 200 bytes before escaping; fields that would pass 256 bytes are left
  out, the last first (they are sent in priority order).
- **The reader is lenient:** a `%` without two hex digits after it is kept as it is; raw 8-bit bytes are kept as
  they are (8-bit clean); a CR or LF at the end is dropped; a repeated key keeps its last value; at most 32 fields.
- **Every key is kept and shown, known or not.** A newer station's fields appear on an older one with no change to its
  code. A version 2 keeps the meaning of every version 1 field; a change that cannot uses another tag.

Version 1 sends only:

| Key | Value |
|---|---|
| `call` | the station's call (`--call`; the frame's AX.25 source is the modem's call, which may carry an SSID) |
| `sw` | the software and version (`signum 3.0.0-pre5`) |
| `fl` | the letters of the station's map entry ([Node records](nodes.md#fixed-portable-mobile)): `f` fixed, `p` portable, `m` mobile, `e` emergency power ([Emergency power](nodes.md#emergency-power)); left out when none is set. Set with `--station-kind` and `--emergency-power` or the Network tab |

**Reserved for later versions** (a station that does not know them still shows them): `lat`, `lon` (decimal degrees,
south and west negative), `grid` (a Maidenhead locator), `prec` (the precision sent, as in [Positions](position.md)),
`alt` (m), `temp` (°C), `hum` (%), `pres` (hPa), `wind` (m/s), `wdir` (degrees), `batt` (V), `txt` (free text),
`node` (the station's node record id). **Version 1 never sends a position**: a station that wants its position
known has its map entry; a privacy-minded station (and `--no-gps-position`) sends none.

### Frames from other software

A UI frame to **`BEACON`, `ID` or `CQ`** (any SSID) that is not Signum's (Dire Wolf's `CBEACON`, a TNC's ID, an
APRS-less digipeater's beacon) is listed too, marked **not Signum**, with its call and its text as received. A station
that has sent Signum beacons keeps the fields of its last one when its TNC's own ID is heard. Other UI frames
(APRS, to anything else) are not listed. Our own frames, as the modem echoes them, are not listed.

## The heard list

One entry per station (its AX.25 source): first and last heard, the count, the destination, where it was heard (the
medium, `kiss`, `ax25` or `vara-fm`, and the modem), the modem's `freq=`, the latest beacon's fields and text, and the
times it was heard in the last 24 h (at most 500, for the chart). **S/N or audio level: none of these modems gives one
per frame** (Dire Wolf logs the audio level but does not pass it over KISS or AGW; VARA's KISS port carries the frame
only), so the field is there and empty.

- Kept in **`STATE/beacons.json`** (`~/.local/state/signum/beacons.json`; format `signum-beacons` version 1, values
  `%`-escaped so every byte survives), saved within 30 s of a change by a thread of its own and at the end of the run,
  read back at the start.
- A station not heard for **30 days** (`--beacon-expire DAYS`) leaves the list; at most 2000 stations (the one heard
  longest ago makes room).
- **The Soundings map** draws a station heard by beacon **within the last 3 hours** (`--beacon-map-hours H`) whose
  map entry (node record) has a position, as an orange triangle with its call and "beacon N min ago" (the node record
  by the same call, else one of the same bare call). One with no position in its map entry is listed, not drawn;
  after 3 h its marker goes, and it stays in the table and chart until it expires. The map is in the Soundings tab,
  which the `signum-comms` package does not have: there the list and chart are shown, not the map.
- **The Soundings tab's station list** counts a beacon as hearing the station: when its beacon is newer than the last
  sounding, link or probe, the row's last heard is the beacon's (marked "(beacon)") and its status is good for an hour.
- Every age shown (the table, the map, the chart) is worked out on the station's clock, not the browser's.

## Settings

| Option | Settings file | Default | |
|---|---|---|---|
| `--beacon on\|off` | `beacon` | off | send beacons |
| `--beacon-interval MIN` | `beacon-interval` | 30 | 15 to 60 |
| `--beacon-expire DAYS` | `beacon-expire` | 30 | forget a station not heard this long |
| `--beacon-map-hours H` | `beacon-map-hours` | 3 | the map drops a beacon station not heard this long |
| `freq=KHZ` on a modem's option | | | the modem's frequency, shown with what it hears |
| `beacon=off` on `--kiss-modem` / `--agw` | | on | no beacons sent or heard through that modem |
| `kiss=[HOST:]PORT` on `--vara-modem` | | none | the VARA FM / XARA FM KISS port (8100): beacons through that modem |

The **Beacons** tab and the Configure tab's **Beacons** card switch beacons on and off and set the interval, the
expiry and the map hours at once, and keep them in the settings file for the next start. The console: `BEACON`
([Commands](commands.md)). The API: `beacon_state`, `beacon_set`, `beacon_forget` and the `beacon` stream
([src/web/README.md](../../src/web/README.md#beacons)).

**Modem only** ([Modem only](modem-only.md)) and the `signum-modem` package have no beacons: none sent, the options
taken and ignored, the tab and card hidden, the requests refused. The `signum-comms` and `signum-all` packages have
them.

## Tested

On the build VM, no radio: the format, the timing and the heard list in a unit test (3305 checks: escaping of every
byte value, unknown keys, bad input, the 5-30 s first beacon, the ±3 min dither over 2000 draws, counting from the
last sent, a link holding a beacon back for 20 minutes, the 30-day expiry, the file round trip); two Signums on two
Dire Wolf 1200 baud AFSK modems over the ALSA loopback, one through AGW and one through KISS, beaconing every 20 s
(`SIGNUM_TEST_BEACON_INTERVAL_S`): each lists the other with its fields, the gaps were 18-19 s, Dire Wolf's own
`CBEACON` to ID listed as not Signum, switched off and on at run time, the list back after a restart; the GUI (table,
chart, controls, the map marker, modem-only hiding it). **Not yet:** over the air, VARA FM or XARA FM's KISS port
(the code path is there; no two-modem audio loopback test), a hardware KISS TNC.
