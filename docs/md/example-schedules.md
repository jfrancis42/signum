# Example: ready-made schedules

Three [schedules](schedule.md) to import and adapt, in `examples/schedules/` (installed under
`/usr/share/signum/examples/schedules/`): a daily NVIS net, an hourly field-station report window, and an
[ALE](ale.md) sounding plan. Each comes as the files its stations need, and each passes Signum's own U.S. rule
check (`--rules us`, the default) with no error. Their `README.md` lists the files; this page explains the
choices.

## How the frequencies were chosen

Every entry that transmits is **unattended** (automatic control, 97.109(d)), so every sounding, probe and sync
call must fall inside the **97.221(b)** automatic-control segments ([the rule checks](schedule.md#the-us-rule-checks---rules-us-the-default)).
The check is on the whole emission: the dial frequency plus the audio, upper sideband:

| Dial (kHz) | Band | A link (200-2800 Hz) | A sounding or probe (1500 ± 100 Hz) | Segment |
|---|---|---|---|---|
| 3590.0 | 80 m | 3590.2-3592.8 | 3591.4-3591.6 | 3585-3600 |
| 3592.0 | 80 m | 3592.2-3594.8 | | 3585-3600 |
| 7102.0 | 40 m | 7102.2-7104.8 | 7103.4-7103.6 | 7100-7105 |
| 10142.0 | 30 m | 10142.2-10144.8 | 10143.4-10143.6 | 10140-10150 |
| 14096.0 | 20 m | 14096.2-14098.8 | 14097.4-14097.6 | 14095-14099.5 |

These segments are narrow and shared with every other automatic station (Winlink RMS among them): listen before
you settle on a frequency, and move the plan by a kHz or two if a channel is busy where you are. The sounding's
audio centre is `SOUNDHz` (1500 Hz by default); a station that changes it moves its soundings with it, and the
check then judges the new figure.

The times are UTC. For Colorado (UTC-7 in winter, UTC-6 in summer): 14:00 UTC is 07:00 MST, 23:00 UTC 16:00 MST.
40 m NVIS works by day and fades out in the evening, especially in winter; 80 m takes over at night. Adjust the
switch-over times to your season and latitude.

## 1. A daily NVIS net

`NETCTL-nvis-net.json` runs at net control; `NETCTL-nvis-member.json` at every member.

```json
{"id":"day40","at":"14:00","khz":7102.0,"action":"listen","chan":"40N","control":"unattended", ...},
{"id":"night80","at":"23:00","khz":3590.0,"action":"listen","chan":"80N","control":"unattended", ...},
{"id":"poll1","at":"00:05","every":60,"khz":0,"action":"sync","peer":"MEMBER1","control":"unattended","grace":10, ...},
{"id":"poll2","at":"00:20","every":60, ... "peer":"MEMBER2"}, {"id":"poll3","at":"00:35","every":60, ... "peer":"MEMBER3"}
```

The two `listen` entries put the radio on 40 m at 14:00 UTC and on 80 m at 23:00 UTC and switch the sounding
decoder on. The `sync` entries have no frequency of their own (`khz` 0): each calls on the **current scheduled
frequency**, the band of the hour, so one entry with `every: 60` covers both bands. Net control calls one member
every 15 minutes, which keeps the calls from colliding; `grace: 10` lets a call wait up to 10 minutes for a link
still running. The members only listen: they are where net control calls, and the sync moves their traffic both
ways. Add a `pollN` entry per member (a different minute each).

## 2. An hourly field report window

`FIELD1-field-report.json` at the field station, `HQ-field-report-hq.json` at headquarters. This is the schedule
for [Example: a weather station](example-weather-station.md): the field station syncs with HQ at :05 every hour on
30 m by day (10142.0 kHz, 14:00-01:00 UTC) and 80 m at night (3592.0 kHz); HQ listens on the same plan. With
several field stations, give each its own minute (:05, :20, :35), or turn it round and let HQ poll them as net
control does above.

## 3. An ALE sounding plan

`N0CALL-ale-sounding.json`, at each ALE station (the calls changed, and the minutes shifted per station so two
stations never sound at once). Each channel gets a **sounding**, then a **listen** entry a minute later (SOUNDRx
on there):

| UTC | Channels, each hour |
|---|---|
| 14:00-23:59 (day) | 40A 7102.0 at :00, 30A 10142.0 at :20, 20A 14096.0 at :40 |
| 00:00-13:59 (night) | 80A 3590.0 at :00, 40A 7102.0 at :30 |

Each channel sounds once an hour (40 m twice in 30 minutes at the 14:00 change), clear of Signum's own rule of
one unattended sounding per channel per 15 minutes, and each sounding is about 36 s of a 150 Hz signal. An unattended sounding is the "available here,
call me" frame of [Soundings](sounding.md), so it goes out only while the station answers calls; the check says
so in a note. The plan also holds:

- **probes** of PEER1 on the three day bands at 16:10, 16:30 and 16:50 (`action: probe`, [the probe](ale.md#the-probe)):
  the path both ways, no link, about 2 minutes each; PEER1 must be listening there then (its own copy of this plan);
- an **ALE call**: `sync` with `"ale": true` and `khz` 0, every 6 hours from 02:45, which picks the best channel the
  peer's schedule puts it on from both stations' charts, calls there and syncs ([The ALE call](ale.md#the-ale-call)).

The charts fill in from the soundings and probes, and every later ALE call uses them.

## The check, as Signum gives it

Each file was loaded into a running Signum 3.0.0-pre1 (`--rules us`) with `sched_check`, `sched_import` and
`sched_activate` ([API](../../src/web/README.md#schedule)):

```
FIELD1-field-report.json    sched_check: no errors; imported; active: FIELD1-field-report
HQ-field-report-hq.json     sched_check: no errors; imported; active: HQ-field-report-hq
N0CALL-ale-sounding.json    sched_check: no errors; imported; active: N0CALL-ale-sounding
   note s40Ad [97.221(b)] unattended sounding: sent only while the station answers calls (it invites a call)
   note s40Ad [97.203(c)] a sounding is a beacon: 100 W PEP at most (the scheduler cannot measure watts)
   (the same two notes for each sounding entry)
NETCTL-nvis-member.json     sched_check: no errors; imported; active: NETCTL-nvis-member
NETCTL-nvis-net.json        sched_check: no errors; imported; active: NETCTL-nvis-net
```

Moved to 7110 kHz (outside 7100-7105), the net file draws the warnings it should: listening there unattended
while answering calls (97.221(c)), and each `poll` call skipped whenever the current frequency is 7110 kHz
(97.221(b)). Check your own changes the same way before you make a schedule active: the Schedule tab shows the
findings, or `sched_check` with the file's text.

How to import: [examples/schedules/README.md](../../examples/schedules/README.md).
