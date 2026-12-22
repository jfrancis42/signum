# Example schedules

Ready-to-import [schedules](../../docs/md/schedule.md) (`signum-schedule` version 1), one plan per pair of files.
Every frequency is a dial frequency in kHz, upper sideband (`PKTUSB:3000`), and every transmitting entry is
**unattended** inside the U.S. **97.221(b)** automatic-control segments, so each file passes Signum's
`--rules us` check with no error. The guide, with the rules and the times explained, is
[docs/md/example-schedules.md](../../docs/md/example-schedules.md).

| File | Station | What |
|---|---|---|
| `NETCTL-nvis-net.json` | net control | a daily NVIS net: listen on 40 m (7102.0 kHz) 14:00-23:00 UTC and 80 m (3590.0 kHz) 23:00-14:00 UTC; sync with MEMBER1, MEMBER2, MEMBER3 every hour at :05, :20, :35 on the band of the hour |
| `NETCTL-nvis-member.json` | each member | the same two listen entries: be where net control calls |
| `FIELD1-field-report.json` | a field station | an hourly report window (the [weather station](../../docs/md/example-weather-station.md)): listen on 30 m (10142.0 kHz) 14:00-01:00 UTC and 80 m (3592.0 kHz) 01:00-14:00 UTC; sync with HQ every hour at :05 |
| `HQ-field-report-hq.json` | HQ | the same two listen entries |
| `N0CALL-ale-sounding.json` | each ALE station | an [ALE](../../docs/md/ale.md) sounding plan: by day (14-24 UTC) a sounding then listening on 40 m (7102.0), 30 m (10142.0) and 20 m (14096.0), one channel every 20 minutes; at night (00-14 UTC) on 80 m (3590.0) and 40 m every 30 minutes; probes of PEER1 on the three day bands at 16:10, 16:30, 16:50; an ALE call and sync to PEER1 every 6 hours |

## Before importing

Replace the placeholder calls with your stations' (`owner`, and `peer` in the `sync` and `probe` entries):
`NETCTL`, `MEMBER1`-`MEMBER3`, `FIELD1`, `HQ`, `N0CALL`, `PEER1`. The file name is `OWNER-name.json`; the
schedule's id is `OWNER-name` whatever the file is called. Two stations running the ALE plan must not sound at the
same minute: shift one station's `at` times by 5-10 minutes.

## Importing

- **Schedule tab:** **Import**, pick the file, then **Make active** and switch the scheduler on.
- **API** (`ws://127.0.0.1:8770/`, [src/web/README.md](../../src/web/README.md#schedule)): `sched_check` with
  `text` (the file's contents) gives the rule check without saving; `sched_import` saves it (not active);
  `sched_activate` with `sched` (`OWNER-name`) makes it active and is refused if the check finds an error;
  `sched_on` switches the scheduler on.
- **Console:** after the import, `SCHED USE OWNER-name`, `SCHED ON`, and `SCHED` for the state.

The scheduler needs rigctld to change frequency (`--sched-rig`, `--own-rigctld` or `--ptt rig:`), and every
station's clock on NTP or GPS time ([the clock](../../docs/md/schedule.md#every-stations-clock-must-be-right)).
