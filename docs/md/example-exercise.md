# Example: exercise traffic for drills and training

An emergency-communications drill needs traffic: messages, forms, status reports and files flowing between an
EOC and its field stations the way they would in a real incident, at a pace the exercise controller sets.
`examples/exercise/exercise.py` (installed as `/usr/share/signum/examples/exercise/exercise.py`) plays a
**scenario file** into Signum stations one step at a time: each time the controller presses Enter (or every
`--auto MINUTES`), the next step's items go into the stations, and Signum's [syncs](sync.md),
[bundles](bundles.md) and [forms](forms.md) carry them as they would on the air. With **`--reset`** the same
exercise can be run again from the start, and everything really travels again.

It works with [training mode](training.md) (a whole exercise network on one computer, no radio) as well as with
real stations. Python 3.7 or later, standard library only; the full suite (`signum-all` or `signum-comms`, not `signum-modem`).

**The sample scenario**, `examples/exercise/spring-storm.json`, is EXERCISE SPRING STORM 27: a late-March blizzard
on the Palmer Divide closes I-25 over Monument Hill, SH-86 between Franktown and Kiowa and I-70 east of Denver,
CORE Electric loses power to thousands of meters around Elizabeth and Kiowa, and the shelter at Elizabeth High
School fills over three days. Four stations: the county EOC in Kiowa (`EOC1`, label `@EOC`), the shelter
(`SHLT1`), the fire station in Elizabeth (`FIRE1`) and an ARES field team at Agate on I-70 (`FLD1`). Seven steps,
33 items: ICS-213 general messages and a resource request, an ICS-205 communications plan, ICS-209-style
situation reports, a shelter status form and its reports, a running shelter log and a road-closure board. Each
item is a few hundred bytes to under a kilobyte (HF airtime). **Every item is marked EXERCISE** (the first and last
line of each text, `EXERCISE:` in every subject, the form's title). **The events and the call signs are fictional;
real place names, roads and agencies are used for realism only.** The call signs (`EOC1`, `SHLT1`, ...) cannot be
real amateur calls.

## The scenario file

```json
{"format": "signum-exercise", "version": 1, "name": "exblizzard", "tag": "EXBZ",
 "title": "EXERCISE SPRING STORM 27: ...", "incident": "SPRING STORM 27",
 "nodes": [{"call": "EOC1", "role": "Elbert County EOC, Kiowa (exercise role)", "labels": ["EOC"], "pos": "39.3472,-104.4636"}, ...],
 "links": [{"a": "EOC1", "b": "SHLT1", "kind": "sim-vhf"}, {"a": "EOC1", "b": "FIRE1", "kind": "sim-hf"}, ...],
 "speed": "fast",
 "steps": [{"title": "Day 1, 2027-03-23 06:00 MDT: Blizzard Warning; the EOC activates",
            "items": [{"kind": "message", "ics213": true, "from": "EOC1", "to": "SHLT1", "when": "2027-03-23 0605 MDT",
                       "subject": "EOC activated; prepare to open the Elizabeth HS shelter", "text": "..."}, ...]}, ...]}
```

`nodes`, `links` and `speed` are the [`signum-training`](training.md#many-nodes-on-one-computer-signum-training)
scenario keys, so the **same file starts the training network**; `exercise.py` reads `nodes` only for each
station's `role` (the ICS-213 To and From lines). `name` names the shared folders, `tag` (2-12 letters and digits)
marks every file name (`EXBZ-...`) and the EXERCISE lines.

| Item `kind` | Keys | How it goes in, and where it arrives |
|---|---|---|
| `message` | `from`, `to` (a call or `@label`), `subject`, `text`, optional `class`; `ics213: true` with `when`, `to_pos`, `from_pos`, `approved`, `reply` lays it out as an ICS-213 | the sending station's WebSocket API, `msg_send`: it is mail (it has a subject), in the other station's Messages tab and `SYNC/inbox/mail/SENDER/`. A station given without an API address drops it as a text file instead (as `file`) |
| `file` | `from`, `to`, `name`, `text` | written to the sending station's outbox, `SYNC/PEER/to/CALL/TAG-name` (PEER: the destination when it is a neighbour, else the first neighbour; the router chooses the way): a bundle, delivered to `SYNC/inbox/files/SENDER/` |
| `shared` | `from`, `with` (a neighbour), `name`, `text` | written in place in the folder the two sync, `SYNC/WITH/shared/exercise/NAME/name`: a status board rewritten at each step; the sync carries only the change |
| `form` | `from`, `to` (a list), `form` (a [form definition](forms.md#the-definition)) | `form_save` at the sending station, then `form_send` to each |
| `fill` | `from`, `form`, `answers` (by field id), optional `to`, `version` | `form_fill`: a report to the form's destination (`@EOC` in the sample); arrives in the EOC's Forms tab and `SYNC/inbox/forms/SENDER/`. While the form has not reached that station yet, it waits and is tried again at each later step |

`SYNC` is the station's sync root ([Folder layout](sync.md#folder-layout)).

## Running it in training mode

```
signum-training start --dir ~/drill --scenario /usr/share/signum/examples/exercise/spring-storm.json
exercise.py /usr/share/signum/examples/exercise/spring-storm.json --training ~/drill
```

`--training DIR` reads the network's `training.json` for each node's sync root and API port. The script prints
each step's title and waits for Enter; each line says what went where:

```
step 4: Day 2, 2027-03-24 08:00 MDT: the morning picture
  file    EOC1 -> SHLT1: SHLT1/to/SHLT1/EXBZ-sitrep-eoc-d2-0800.txt (709 B)
  message SHLT1 -> EOC1: EXERCISE: Resource request: diesel, formula, oxygen (738 B)
  fill    SHLT1 -> the form's destination: exbz-shelter (112 B)
  shared  FLD1 <-> EOC1: EOC1/shared/exercise/exblizzard/travelers-agate.txt new (343 B)
  message FIRE1 -> SHLT1: EXERCISE: Patient coming to the shelter (via EOC relay) (584 B)
```

`--auto MINUTES` plays a step every MINUTES instead (a step needs a minute or so at the `fast` speed for its
traffic to arrive, longer at `real`), `--step N` starts at step N, `--list` shows every step and item. The
students work the traffic in each node's GUI (`http://127.0.0.1:8800/` for EOC1, 8801, ...): the Messages tab,
the Forms tab's Results table and the map, the Sync tab. The instructor can make a node go dark or a link fail
mid-exercise (`signum-training dark`, `link`), and the traffic waits and goes around as the network allows.

## Running it with real stations

Give each station's sync root and API address (its `--ws`):

```
exercise.py spring-storm.json --station EOC1=~/.local/state/signum/sync@127.0.0.1:8770 \
                              --station SHLT1=/mnt/shelter/signum/sync@10.0.0.12:8770 ...
```

The calls in the scenario must be the stations' calls (edit the file: in the sample they are placeholders), and
the script must reach each station's files and API, so this suits stations on one computer (`signum-loopback-default`,
[Running](running.md#two-signums-on-one-machine)) or a lab network. A real exercise on the air also needs the
stations' [schedules](example-schedules.md). Everything stays marked EXERCISE.

## Starting again: `--reset`

Played a second time, the files would not travel: sync never sends content the other station already has, and
each station keeps a **content cache** of everything it has agreed with each neighbour
(`SYNC/.hf-sync/PEER/cache/`, [How it works](sync.md#how-it-works-and-what-it-is-built-for)). A replayed status
board is found in the cache and rebuilt locally, and the sync shows it as *local* instead of moving it.

```
exercise.py spring-storm.json --training ~/drill --reset
```

lists what it will delete and asks (`--yes` does not):

- at every station, the shared exercise folders (`SYNC/PEER/shared/exercise/NAME/`), files of the exercise left
  in the outboxes (`TAG-*` and their `.signum-status`), what arrived (`inbox/files/*/TAG-*`, the form reports in
  `inbox/forms/`, the messages and mail in `inbox/messages/` and `inbox/mail/` that carry the EXERCISE line) and the
  originals in `sent/`;
- each station's **sync state, content cache and partial transfers for the other exercise stations**
  (`SYNC/.hf-sync/PEER/state.json`, `cache/`, `partial/`; the decisions in `checks.json` stay), so the next sync
  between them is a first sync;
- through each station's API: the exercise's messages in the Messages tab (`msg_purge`, for good) and its forms
  in the Forms library (`form_delete`).

Run it between syncs, once the traffic has been delivered (a bundle still on its way is not touched). The form
reports already listed in a station's Forms tab Results are not removed (there is no API to delete them). Other
files in the same folders are untouched; after the reset they are compared at the first sync, not sent.

## Writing your own

Copy the sample and change the steps. Keep each item short (a few hundred bytes: on a 100 byte/s HF link a
kilobyte is about ten seconds, plus the per-file cost, [What a small bundle costs](bundles.md#what-a-small-bundle-costs-on-the-air)),
give `fill` items a `form` item in an earlier step, and use `shared` for anything rewritten during the exercise (a
log, a board) so the sync carries only the changes. Mark the scenario as an exercise in its `title` and texts;
the script adds the EXERCISE lines to every text by itself.
