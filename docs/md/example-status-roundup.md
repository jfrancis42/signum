# Example: a station status round-up

Something has happened (a storm, a power cut across a county), and HQ needs to know, station by station: is
there power, is there water, are communications working, are people all right? HQ sends one short
[form](forms.md) to the whole group. Every station answers in a few taps, and each answer comes back as a report
of a few dozen bytes. HQ then wants the answers as a table and one line it can read out on the net: **"12 of 15
answered, 3 on generator"**.

`examples/status-roundup/status-roundup.py` (installed as
`/usr/share/signum/examples/status-roundup/status-roundup.py`) does HQ's half from the command line. It puts the
*Station status* form in HQ's library, sends it to a group label or a list of calls, watches the reports come in
(a summary line for each), and writes a CSV file at the end. `collect` mode skips the sending and summarises the
reports already received. The form itself is `station-status.json` in the same directory. Python 3.7 or later,
standard library only (the script carries a small WebSocket client of its own). It needs the full suite: the
`signum-all` or `signum-comms`, not `signum-modem`, which has no forms.

The same thing can be done by hand in the GUI's Forms tab (**Import…**, **Send this form to**, **Results**,
**Export CSV**; [GUI](gui.md)). The script is for an HQ that runs the same round-up every time something
happens, or wants the summary in a log or a script of its own.

## The parts

```
HQ (N0HQ)                                         field stations (members of @ALL-NM)
  status-roundup.py send --to @ALL-NM
    form_save, form_send  --- the form, once --->  in each library; the operator fills it in
                                                   (Forms tab, Send report)
  form_results  <--- a ~40-byte report each ---   to the form's dest: N0HQ
  summary line, CSV
```

Everything travels as [bundles](bundles.md): the form, once, to every member of the label; each report back to
HQ. The router picks the links (HF, packet, the internet where there is one); nothing here names a frequency or a
transport.

## The form

`station-status.json`:

| Field | Kind | Answers | Map colours |
|---|---|---|---|
| `power` | pick one (required) | on, off, generator | green, red, amber |
| `water` | pick one | yes, no, limited | green, red, amber |
| `comms` | pick one | normal, limited, radio only | green, amber, red |
| `people` | number, 0 or more | people OK | red (low) to green (high) |
| `note` | text, 200 bytes | anything else | |

It is class 3 (priority, [classes](sync.md)) and `supersede`: an updated report from a station replaces its
older one still on the way. Edit the file to make your own. Once a form has gone out, change its `version` when
you change anything in it: a station that already holds `station-status` v1 refuses a different v1
([The definition](forms.md#the-definition)).

The file has no `dest`. The script fills it in with HQ's own call sign (or `--dest`), so every report comes back
to the station that sent the form. To have reports go to a label instead (say `@HQ`, held by HQ and its backup),
give `--dest @HQ`.

## Running it

At HQ, with Signum running (the WebSocket API on `127.0.0.1:8770`, the default):

```
status-roundup.py send --to @ALL-NM --wait 120 --csv ~/status-$(date -u +%Y%m%dT%H%MZ).csv
```

```
2026-12-22 20:37:10Z connected to N0HQ at ws://127.0.0.1:8770/
2026-12-22 20:37:10Z form station-status v1 in the library (reports to N0HQ)
2026-12-22 20:37:10Z sent to @ALL-NM (bundle 07751d09760ea19a5473a3e6385cfa0b)
2026-12-22 20:37:10Z 0 of 15 answered
2026-12-22 20:52:29Z N0FLD: a station-status report from N0FLD
2026-12-22 20:52:29Z 1 of 15 answered, 1 on generator, 1 on limited water, 1 radio only, 7 people OK
...
```

- `--to` takes group labels (`@ALL-NM`) and call signs, comma-separated: `--to @ALL-NM,N0ABC,W1XYZ`.
- `--wait MINUTES` (send mode default 60): how long to keep collecting. It stops early once every expected
  station has answered. Ctrl-C stops it too, and the CSV is still written.
- `--since HOURS`: only reports filled in during that window. Send mode counts from the moment it sends (so
  last week's answers do not count); collect mode defaults to the last 24 hours.
- `--csv FILE`: one row per station (its latest report: time, age, signature, position, every field), then a
  row for each station that has not answered.
- `--url`, `--auth USER:PASS` (or `SIGNUM_WS_AUTH`): another port, or a station with `--ws-auth`.

Later, or from a cron job, without sending anything:

```
status-roundup.py collect --since 6 --csv ~/status.csv
```

**Who counts as expected.** The second number in "12 of 15" is Signum's, not the script's: every station the
form was sent to by call sign, and every holder of a label it was sent to *as HQ's node records know them*
(`form_results` → `silent`, [Results](forms.md#results-the-table-csv-and-the-map)). A member whose record HQ has
not received yet is not counted until it is. The list grows with every destination the form has ever been sent
to; a round-up for a different group is clearer as a form of its own name.

**On the map.** At HQ, the Soundings tab's *form results* row with *Station status* and *Power* colours every
station by its answer, and greys the stations that have not answered. Reports carry each station's position at
the precision it shares ([Positions](position.md)); a station that shares none is placed by its node record or
listed beside the map.

## In the field

Nothing to install. The form arrives in each station's Forms tab; the operator fills it in and presses **Send
report** (it goes to the form's `dest`, HQ). A station with a script of its own can answer with the API's
`form_fill`:

```json
{"type":"form_fill","name":"station-status","version":0,
 "answers":{"power":"generator","water":"limited","comms":"radio only","people":7,"note":"fuel for 2 days"}}
```

## Things to get right

- **The label.** `@ALL-NM` must be a group label its members hold ([Network tab](gui.md#network-tab): **This
  station → Labels**, `ALL-NM (group)`; or `node_labels_set` `groups`), and HQ must have their node records, or
  the form reaches nobody ([Labels](nodes.md)).
- **Airtime.** The form (about 850 bytes) goes once per member; each report is a few dozen bytes plus the bundle
  around it ([What it really costs](forms.md#the-report-byte-by-byte)). Fifteen reports are cheap; fifteen
  free-text messages would not be.
- **Unattended links.** The form and the reports travel on whatever links run. Scheduled syncs with nobody at a
  station are automatic control, with the [97.221(b)](schedule.md#the-us-rule-checks---rules-us-the-default)
  segment limits in the US.

## Trying it without radios

`signum-loopback-default` runs two stations on one computer ([Two Signums on one
machine](running.md#two-signums-on-one-machine)). Give station B a group label (`node_labels_set` with
`"groups":["ALL-TEST"]`), sync once so A learns it, then at A:

```
status-roundup.py send --to @ALL-TEST,N0SIL --wait 10 --csv /tmp/roundup.csv --url ws://127.0.0.1:8771/
```

Sync again (Sync tab, or `sync_call`): the form is in B's Forms tab. Fill it in at B, sync, and A prints "1 of 2
answered, ..." (N0SIL, a call that never answers, stays silent and gets its own CSV row).
