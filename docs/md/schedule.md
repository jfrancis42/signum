# The scheduler and the channel chart

The **scheduler** moves the radio through a list of frequencies on a UTC
timetable, and at each step can tune, send a sounding, listen for soundings, or
call a station and sync with it. Schedules are files that travel to other
Signums through [file sync](sync.md), so a group of stations can share one
plan. The **channel chart** records what this station hears: every sounding
decoded and every link's S/N, by station, channel and UTC hour. Both are in the
web GUI (the **Schedule** tab) and the WebSocket API; the `SCHED` console
command covers the basics.

The chart is what [ALE](ale.md) uses to choose the channel to call on; ALE
probes fill it in both directions.

**Off by default.** Nothing moves the radio until you make a schedule active
and switch the scheduler on. **U.S. rule checks are on by default**
(`--rules us`, below): a schedule that would make the station transmit
something the U.S. amateur rules do not allow is refused when it is loaded,
with the rule named.

## A schedule

A schedule has a **name**, an **owner** (the call sign of the station that
made it), a **revision** (raised on every change, so the newest copy wins) and a
list of **entries**. Each entry says when, where and what:

| Field | What |
|---|---|
| when | `days`: `daily`, weekdays (`mon,wed,fri`), or one date (`2026-12-24`, once); `at`: the UTC start, `HH:MM` (or `HH:MM:SS`); `every`: repeat every N minutes (0: once) up to `until` (`HH:MM`, UTC; empty: the end of the day; earlier than `at`: past midnight) |
| frequency | `khz`: the dial frequency in kHz (`7102.0`); 0 for `sound` and `sync` = stay on the current scheduled frequency |
| radio | `mode`: a Hamlib mode and filter to hold there (`PKTUSB:3000`, as `--rig-mode`); `power`: the RF POWER setting in % (as `--rig-power`); both optional |
| `tune` | run the tuning (`--tune-method`: the radio's own tune cycle or the tone) after the frequency change |
| `action` | `qsy` (change frequency only), `sound` (send one [sounding](sounding.md)), `listen` (change frequency and decode soundings: SOUNDRx on), `sync` (call `peer` and [sync](sync.md) with it), `probe` (an [ALE probe](ale.md#the-probe) of `peer`: the path both ways, no link). Over an external transport, `sound` and `probe` are the [connectivity probe](sounding.md#probes-over-external-modems-and-ip) |
| `peer` | `sync`, `probe`: the station to call. Over an external transport (`sound` or `probe`): a call, a list (`N0AAA,N0BBB-7`), `@LABEL` (the label typed on the Soundings map) or `*`; empty = every station the transport has a way for |
| `ale` | `sync` with `khz` 0: choose the channel by [ALE](ale.md) (where the station's schedule puts it, ranked by both charts), CALL there, sync on its ACK |
| `chan` | the channel id put in a sounding and in the chart (up to 4 of A-Z 0-9 . -; else `SOUNDChan`) |
| `transport` | the link the entry uses (below, "Transports"): `signum-hf` (default, Signum's own modem) or an external modem or TCP |
| `also_current` | `sync` at a frequency of its own: if that call does not connect, go back to the current scheduled frequency and call there too |
| `control` | `attended` (an operator is present; the default) or `unattended` (automatic control) |
| `grace` | minutes an entry may wait for a link to end before it is skipped (default 5) |
| `on` | the entry is in use (default true) |

The **current scheduled frequency** is the frequency of the last `qsy`,
`listen` or `sound` entry with a frequency of its own. A `sync` with a
frequency of its own is an excursion: after the sync the radio goes back to the
current scheduled frequency.

### It feeds the network map

While the scheduler is on, the active schedule is part of this station's
[watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day): its
node record says where the station sits at each UTC time of day. Each `qsy`,
`listen` or `sound` entry with a frequency counts from its time until the next
such entry, with its transport and mode (`PKTUSB:3000` becomes the mode PKTUSB
and 3000 Hz). A `sync` or `probe` excursion does not count. The plan covers the
7 UTC days from today: an entry on some weekdays gives those weekdays, a one-off
(a date) gives that date while it is in the week. A span that runs past
midnight is one entry (`22:00-06:00`). Switching the scheduler off or making
another schedule active changes the record (at most once in 10 minutes).

### Transports

The model is transport-neutral. Signum's own HF modem (PACTOR/GQTor,
`signum-hf`) is one transport; VARA FM and HF, ARDOP, AX.25 1200/9600 and
KISS, SCS robust packet and TCP are the others:

- An entry's channel is a frequency (or none) and a channel id **on a
  transport**. `transport` defaults to `signum-hf`. The other names are
  `vara-fm`, `vara-hf`, `ardop`, `ax25-1200`, `ax25-9600`, `robust-packet`
  (`pactor`), `kiss`, `lan` (a LAN link between Signum instances: [LAN, WAN or VPN](transports.md#signum-instances-over-a-lan-wan-or-vpn))
  and `tcp` (a LAN link if there is one, else `internet`, `rf-ip`).
- Over those, this build runs the **connectivity probe** ([soundings over
  external modems and IP](sounding.md#probes-over-external-modems-and-ip)): `sound` and
  `probe` entries call the stations in `peer` over the transport (the way the
  address book or the node record gives), exchange a PROBE and its ACK, hang up,
  and put the result (pass or fail with the reason, the connect time, the round
  trip, and the S/N, speed level, bit rate and retries the modem reports) in the
  channel chart. `qsy` is allowed too (it moves the scheduler's rig, for a modem
  that shares the radio). A schedule that asks an external transport for
  anything else (`sync`, `listen`, `tune`, `ale`) is refused at activation
  ("transport ... carries the probe (probe, sound) and qsy in this build"), with
  `--rules none` too.
- `khz` on such an entry is the frequency the probe is recorded at. When the
  scheduler has a rig it is set there (the shared-radio case); with none (an
  external modem on its own radio) it is only declared, and with no `khz` the
  declared [watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)
  gives it, else "not known" (0).
- The **U.S. rule checks do not apply** to these entries: a probe is the
  modem's own connect, its identification is the modem's, and Signum keys
  nothing itself. `attended` still needs the operator's presence, and a probe
  entry may repeat at most every 5 minutes.
- The chart is keyed by station, transport, channel and UTC hour.
- A `sync` entry says **sync with STATION**. The operator does not pick the
  link: today it is the entry's frequency (or the current scheduled one) on
  `signum-hf`; when there are more transports, the system picks from the
  chart and what the station is reachable on.

### When an entry runs

1. The frequency changes (rigctld `F`), the mode and power with it when given,
   and the scheduler reads the frequency back to confirm it.
2. With `tune`, the tune runs (it keys the transmitter, so it is a
   transmission). A tune not followed by a transmission of ours (a `qsy` or
   `listen` entry) is followed by the CW ID (97.119).
3. The action: the sounding (refused while the channel is busy: tried again
   for up to a minute), SOUNDRx on, or the sync call.

**Never during a link.** While a link is up or being set up, while we transmit
(a call, a sounding, a tune), or while a sync runs, a due entry **waits**; it
runs once the station is back in standby, or is **skipped** when its `grace`
runs out. Each wait and skip is logged with the reason. Entries due at the same
time run one after the other. A computer that was off or asleep through an
entry's time does not run it late (beyond `grace`): it is logged as missed.

All times are UTC (the computer's clock: run it from NTP or GPS,
`signum-gps-time-setup`).

For a complete use of `sync` entries (a field station reporting weather readings to HQ every hour), see
[Example: a weather station](example-weather-station.md). Ready-made schedules to import (an NVIS net, an
hourly report window, an ALE sounding plan) are in [Example: ready-made schedules](example-schedules.md).

### Every station's clock must be right

A schedule is only as good as the clocks that run it. Each station changes frequency, listens and calls at the
times its own computer's clock says, and nothing on the air corrects that clock. Computer clocks drift (seconds a
day is common; a Raspberry Pi with no clock battery starts with whatever time it last saw), so across a fleet of
stations they drift apart. When they do, one station has already moved to the next channel, or not yet, when the
other calls: links set up **near an entry's start or end fail at random**, and more often the longer the clocks
run unattended. The channel-hopping parts (an ALE plan, a scan timetable, probes) suffer most.

So, on **every** station that uses schedules:

- **With internet:** keep the clock synchronised with **NTP** (chrony, or systemd-timesyncd; most distributions do
  this by default; check with `timedatectl` or `chronyc tracking`).
- **Without internet** (the field, an outage): **NTP fed by a GPS through gpsd**. `signum-gps-time-setup` sets up
  chrony and gpsd for a USB GPS ([Running: the clock](running.md#the-clock-network-first-gps-when-there-is-none)).
  Give it the GPS's own port (`--device /dev/serial/by-id/...`): a gpsd left to probe every serial port can open a
  radio's CAT port and key the transmitter ([IC-7300](radio-ic7300.md#the-serial-port)).
- With both, chrony uses whichever is available, so the station keeps the time when the internet goes away.

Keep every station within a second or two of UTC; leaving a few seconds of margin at each entry's edges (a
`grace`, and not calling in an entry's first or last minute) makes small errors harmless. A station without NTP
can still run schedules, but expect calls near frequency changes to fail now and then, increasingly as its clock
drifts.

## Control: attended and unattended

Anything the scheduler transmits on its own (a sounding, a tune, a sync call)
is sent without an operator pressing a key for it, so each entry is marked:

- **Attended:** an operator is at the station or at the GUI (local or remote
  control). Such an entry transmits only while the operator's **presence** is
  confirmed: the GUI's **I am here** button (or `SCHED PRESENT`, or the API's
  `sched_present`) confirms it for `--sched-presence` minutes (default 10).
  With no confirmation, the entry still changes frequency (receiving is not a
  transmission) but sends nothing, and the log says why.
- **Unattended:** automatic control (97.109(d)). Allowed only where the rules
  allow automatic control of the whole emission (below).

Pressing **Run now** on an entry (or `SCHED RUN id`) is the operator's own act
and needs no presence confirmation; the frequency and emission checks still
apply.

## The U.S. rule checks (`--rules us`, the default)

My reading of 47 CFR Part 97 (current as of 2026-12-20), not legal advice. The
checks are built in so that a schedule cannot do what they refuse; `--rules
none` turns them off (other countries, non-amateur licences: then the operator
answers for every transmission). The emission checked is the whole signal: the
dial frequency plus the audio it occupies (upper sideband unless the entry's
mode is an LSB mode):

| Emission | Audio checked |
|---|---|
| a sounding with its CW ID | `SOUNDHz` ± 100 Hz (149 Hz occupied, [measured](sounding.md#occupied-bandwidth-measured)) |
| the tuning tone | `TUnetone`'s Hz ± 10 Hz |
| the radio's own tune cycle | 0-3000 Hz (where a radio puts its carrier is not known here) |
| a link (a sync call and the link after it) | 200-2800 Hz (P1-P3 and GQTor are 2.4 kHz or less) |

| Rule | What the check does |
|---|---|
| 97.301, 97.305(c) | every transmission must fit inside a band segment where data (RTTY/data) emissions are allowed: 1800-2000, 3500-3600, 7000-7125, 10100-10150, 14000-14150, 18068-18110, 21000-21200, 24890-24930, 28000-28300, 50100-54000, 144100-148000, 219000-220000, 222000-225000, 420000-450000 kHz, and the bands from 902 MHz up. Licence-class sub-bands are not checked |
| 97.303(h) | 60 m (5330-5410 kHz): channelised, its own rules; the scheduler does not transmit there under `--rules us` |
| 97.221(b) | **unattended** data only inside the automatic-control segments: 3585-3600, 7100-7105, 10140-10150, 14095-14099.5, 14100.5-14112, 18105-18110, 21090-21100, 24925-24930, 28120-28189 kHz, and 6 m and up (inside the data segments above). An unattended sounding or sync call outside them is refused |
| 97.221(b) | automatic control is for RTTY and data emissions: an **unattended tune** (a carrier) is refused everywhere |
| 97.203(d), 97.221(b) | a sounding sent so that others measure the path is a beacon, and an HF beacon needs a control operator: an unattended sounding is allowed only as the "available here, call me" frame inside the 97.221(b) segments, with the station answering calls (the sounding invites them; checked when it runs) |
| (Signum's rule) | unattended soundings are sparse: no two on one channel less than 15 minutes apart |
| 97.221(c) | (a warning) an unattended `qsy` or `listen` entry outside the 97.221(b) segments while the station answers calls: an automatic station may answer an attended caller there only at 500 Hz or less, and Signum's links are wider |
| 97.203(c), 97.203(b) | (a note) a sounding's power must be 100 W or less (the scheduler cannot measure watts: the RF POWER % is not watts); one beacon per band at a time is met by one radio doing one thing at a time |
| 97.119 | every sounding ends with the CW ID; a scheduled tune with no transmission after it gets the CW ID too; a link identifies by its own frames |

A `sound` or `sync` entry without a frequency of its own ("the current
scheduled frequency") is checked against every frequency the schedule can be on
when it is loaded (a warning names those that fail) and again, against the
actual frequency, when it runs: a check that fails then skips the transmission
and logs the rule. Nothing the check would refuse is ever sent.

A schedule with an error is **refused** when it is made active, adopted, or
saved as the active one, with each error's entry, rule and reason. Warnings and
notes do not stop it.

## Sharing schedules through sync

Schedules ride on [file sync](sync.md) in a folder Signum reserves inside each
peer's sync folder:

```
~/signum/N0BBB/.signum/schedule/N0GQ-net40.json
```

`.signum/` is an ordinary folder to the sync (hf-sync carries it unchanged:
only `.hf-sync` and its temporary names are excluded), so this works with an
`hf-sync` station too; it just ignores the files.

- **Export** (the GUI's Export to, the API's `sched_export`): the schedule is
  written to that peer's sync folder; it goes over with the next sync.
- **Received** schedules (any file there whose owner is not us) are listed in
  the Schedule tab with their rule-check result. They are **never activated by
  themselves**: the operator **adopts** one (it is copied to our schedules,
  checked, and made active).
- **Trust** (off by default): trusting a peer (or one of its schedules,
  `N0BBB/net40`) adopts a newer revision of that peer's own schedule after each
  sync, after the same rule check. A schedule that fails the check is not
  adopted and the log says why.
- Plain files: **Download** saves a schedule as a JSON file; **Import** reads
  one (not activated).

The newest revision wins; a copy is never replaced by an older one.

## The channel chart (LQA)

Each station records **only what it received**:

- every sounding decoded (with SOUNDRx on: `listen` entries turn it on), and
- every link: its mean S/N.

A chart cell is one station heard, on one channel (the transport, the frequency
in kHz and the channel id), in one UTC hour: the mean S/N (aged: a sample's weight halves every
7 days), the number of samples, and the last S/N, time and frequency offset.
The Schedule tab's **Channels** view shows it as a table, a heat-row of the 24
hours per station and channel.

The chart is `~/.local/state/signum/lqa/<CALL>.json` (`$XDG_STATE_HOME`). It
travels by sync like the schedules, in `.signum/lqa/`: before each sync our own
chart and the newest copy of every other station's chart we hold are put in
the peer's folder; after it, the charts found there are kept when newer. So C's
chart reaches A through B. A station's chart has one writer (that station), so
merging is "newest wins". HF paths are not reciprocal: A's chart says how A
hears B, B's how B hears A.

## File formats

Both are JSON, plain ASCII, with a format name and version; a reader refuses
a format or version it does not know.

Schedule (`signum-schedule`, version 1):

```json
{"format":"signum-schedule","version":1,"name":"net40","owner":"N0GQ","rev":3,"updated":1766260800,"note":"",
 "entries":[{"id":"e1","on":true,"days":"daily","at":"14:00","every":0,"until":"","khz":7102.0,"mode":"PKTUSB:3000",
   "power":40,"tune":false,"action":"sound","peer":"","chan":"40A","transport":"signum-hf","also_current":false,"control":"unattended","grace":5}]}
```

The name is 1-32 of A-Z a-z 0-9 _ -; the file is `<OWNER>-<name>.json`.

Chart (`signum-lqa`, version 1):

```json
{"format":"signum-lqa","version":1,"station":"N0GQ","updated":1766260800,
 "cells":[{"from":"N0BBB","transport":"signum-hf","khz":7102.0,"chan":"40A","hour":14,"w":2.81,"snr":-8.2,"n":3,
   "last_t":1766260800,"last_snr":-7.9,"offset":12.3,"src":"sound"}]}
```

## Options

| Option | Default | What |
|---|---|---|
| `--rules us\|none` | `us` | the U.S. amateur rule checks above, or none |
| `--sched-rig HOST:PORT` | `--rig-freq`'s, else `127.0.0.1:4532` with `--own-rigctld` or `--ptt rig:` | the rigctld the scheduler changes frequency through (also when you pick a station in the Chat or Sync tab: [its map entry](transports.md#picking-a-station-its-map-entry)) |
| `--sched-presence MIN` | 10 | how long a presence confirmation lasts (1-120 minutes) |
| `--sched off` | | start with the scheduler off whatever was saved |
| `--sound-sign on\|off` | `off` | sign our soundings ([soundings](sounding.md), "Signed soundings") |

The schedules, the active one, on/off and the trusted peers are kept in
`schedule/` in the state folder (`--state-dir`, default `~/.local/state/signum`; two Signums on one
account need one each: [Running Signum](running.md#two-signums-on-one-machine)). The
scheduler is part of the front end (as sync is): `--no-ws` turns it off.

## Console: `SCHED`

| Command | What |
|---|---|
| `SCHED` | the state: on/off, the active schedule, the next entry and when, presence |
| `SCHED ON` / `SCHED OFF` | switch the scheduler on or off |
| `SCHED PRESENT` | confirm the operator's presence (attended entries may transmit) |
| `SCHED LIST` | the schedules held here and the received ones |
| `SCHED USE ID` | make a schedule active (rule-checked; `-` = none) |
| `SCHED RUN ENTRY` | run one entry of the active schedule now (the operator's act) |
| `SCHED ALE CALLSIGN` | an [ALE call](ale.md): the best channel the station's schedule puts it on, then a sync there (`SCHED ALE CALLSIGN ?`: the channels, without calling) |
| `SCHED PROBE CALLSIGN [KHZ]` | an [ALE probe](ale.md#the-probe): the path both ways, at KHZ or here, no link |
| `SCHED ADOPT PEER ID` | adopt a schedule received from PEER (rule-checked, made active) |
| `SCHED EXPORT ID PEER` | put one of ours in PEER's sync folder (it goes with the next sync) |

## Events

`--on-event` and `--mqtt` get `schedule <entry> <action> <khz> <result>` for
each entry run, waited, skipped or refused (result `ok`, `waiting`, `skipped`,
`failed`, `refused`), beside the `sounding` event; `signed <call> <verdict>`
for a signed sounding once judged (`verified`, `failed`, `late`, `unknown`).
An entry that comes due while another entry of ours runs (a sync, a sounding)
waits for it as it waits for a link. The WebSocket API's `sched`
stream carries the same, and the state (src/web/README.md "Schedule").

See also: [soundings](sounding.md), [file sync](sync.md), [options](options.md),
[commands](commands.md).
