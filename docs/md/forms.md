# Forms: send the form once, ship only the answers

A **form** is a small, versioned definition (a title, some questions, a default destination). It travels to the
stations that will fill it in once. After that, a station that fills it in sends only a **report**: the form's
name and version and the answers, in a compact binary encoding. Three pick-one answers and the station's
position come to **35 bytes**. HQ gets every report back on its own and sees them as a table, a CSV file or
colours on the map.

Forms ride on [bundles](bundles.md), so you name a destination (a call sign or an `@label` such as `@HQ`) and
nothing else. Which stations and which links carry a report is the network's job. The idea is the same as
Winlink's forms (ICS-213 and others; credited, nothing copied).

## An example: power, water, internet

HQ (which holds the label `@HQ`) makes this form in the Forms tab's editor, or imports it as a file:

```json
{"signum_form": 1, "name": "status", "version": 1, "title": "Station status",
 "dest": "@HQ", "class": 3, "repeat": {"every_h": 6}, "supersede": true,
 "fields": [
  {"id": "power",    "kind": "one", "label": "Power", "choices": ["on", "off", "generator"], "colors": ["#2a2", "#d22", "#da2"], "required": true},
  {"id": "water",    "kind": "one", "label": "Water", "choices": ["yes", "no"]},
  {"id": "internet", "kind": "one", "label": "Internet", "choices": ["up", "down"]},
  {"id": "people",   "kind": "number", "label": "People sheltering", "min": 0, "unit": "people"},
  {"id": "notes",    "kind": "text", "label": "Notes", "max": 200, "lines": 2}]}
```

HQ sends it with **Send this form to**, to a group label such as `@ALL-NM` or to one call sign at a time. The
definition goes at class 3 (0 for a class 0 form). Each station gets it in its library and fills it in. **Send report** sends it to `@HQ` (the form's destination) at class 3 unless the
operator changes either. At HQ, the Forms tab's **Results** table has the latest report from each station. On the
Soundings tab's map, pick *Station status* and *Power*: every station is a dot in its answer's colour, with counts
in the legend ("on 12, off 5, generator 3, no answer 9").

## The definition

One JSON object, UTF-8, at most 16 KiB. It is stored and sent byte for byte, and its SHA-256 names it exactly.

| Key | | |
|---|---|---|
| `signum_form` | required | `1`: the schema. A newer schema is refused, with the reason |
| `name` | required | 1-32 characters: `a-z`, `0-9`, `-` and `_`, starting with a letter or digit |
| `version` | required | 1-65535. A changed form needs a new version: a second, different definition with the same name and version is refused (old reports name the version they were filled in on) |
| `title`, `description` | | shown to the operator (80 and 1000 bytes at most) |
| `publisher` | | the call sign that made it (the editor fills it in) |
| `dest` | | the default destination for reports: a call sign or `@label`. Without one the operator must name one |
| `class` | | the reports' class: 0, 3, 4 (the default) or 5 ([priority](sync.md)) |
| `ttl` | | a report's lifetime in seconds (default: by class) |
| `repeat` | | `{"every_h": 6}`: the Forms tab marks the form **due** when this station's last report is older than that. `{"on_change": true}`: no timer, and **Send report** is only enabled when an answer differs from the last report |
| `supersede` | | `true`: a newer report from a station replaces its older one still on the way (the older one shows `superseded`) |
| `fields` | required | 1 to 64 fields, below |

Each field has an `id` (1-16 characters: `a-z`, `0-9`, `_`). The id is what matches answers across versions, so
keep its meaning when you change a form. Each field also has a `kind`, an optional `label` and `help`, and
`required`.

| `kind` | Extra keys | Answer |
|---|---|---|
| `text` | `max` (bytes, 1-4096; 4096 if not given), `lines` (1-20, for the input box) | UTF-8 text |
| `one` (also `pick-one`) | `choices` (2-64 texts), `colors` (optional, `#rgb` or `#rrggbb` per choice: the map's colours) | one choice |
| `many` (also `multiple-choice`) | `choices` (1-32 texts) | any number of choices |
| `number` | `min`, `max`, `decimals` (0-6), `unit` | a number (sent as an integer scaled by `decimals`) |
| `position` | `about`: `place` (somewhere else, "the bridge on CR 17") or `station` (where the filler is: left empty, it is this station's position) | `LAT,LON` or a locator |

Every problem is reported plainly, with the field it is in: `field 2 (power): choices: a list of 2 to 64 texts`.

## The library

Forms are kept under the sync root in `.hf-sync/forms/lib/<name>/v<N>.json`. **Every version is kept**: new
reports use the newest, and older reports stay readable. A form arrives in the library by:
- the editor or **Import…** in the Forms tab (WebSocket `form_save`),
- a form bundle from another station (**Send this form to**, WebSocket `form_send`),
- a **form request**: see below.

## The report, byte by byte

A report is one `fill` bundle. Its payload is:

| Bytes | |
|---|---|
| 1 | the format: `1` |
| 1 + n | the form's name (length, then the bytes) |
| varint | the form's version |
| 4 | the first 4 bytes of the definition's SHA-256 (the *tag*: two different definitions with the same name and version are never confused) |
| 1 + n | the sender's call sign |
| 4 | when it was filled in (UTC seconds, big-endian) |
| position | where the station is, at the precision it shares ([position.md](position.md)); a single 0 byte when it shares none, or when the form has its own `position` field |
| answers | to the end: for each answered field, its index (varint) and its value |

Values: a `one` answer is the choice's index (varint); a `many` answer is a bitmask (varint, bit *i* = choice
*i*); `text` is a length (varint) and the UTF-8 bytes; `number` is a zigzag varint of the value × 10^decimals; a
`position` is the position encoding. Unanswered fields are left out.

A position is one byte: the low 3 bits give the kind (0 none, 1 latitude/longitude, 2 locator) and the high 4 bits
the precision (2-5 = `ll2`-`ll5`, 6 `grid4`, 7 `grid6`). Latitude and longitude follow as two signed 24-bit
numbers (±90° and ±180° over ±8388607: about 1 m and 2 m). A locator follows as its length and its characters.

The example above, with three answers and a position at `ll2`, is **35 bytes**, or 29 without the position.
**What it really costs on the air.** The bundle around it (format 2, [bundles.md](bundles.md)) adds about 50
bytes, and the source's signature 67 more: a 35-byte report is a 152-byte bundle file (85 unsigned; 336 with the
JSON header of format 1), plus 5-7 bytes for each station it passes. Sync then adds its own cost per file: one
report sent to a neighbour, with its signed receipt back and the deletions sync carries, measured **690 bytes**
on the air over what the same syncs cost with nothing to send (555 unsigned; 2,924 with format 1 and custody
notes); each sync itself costs about 450 bytes. So a report is cheap next to a free-text message, but it does not cost "35 bytes": a station that has
several reports (or other traffic) for the same neighbour shares one sync and one receipt between them.

## What arrives

- **A definition**: added to the library. A newer version becomes the one used for new reports. An older version
  is kept for reading old reports. A different definition under the same name and version is refused, and the
  sender gets a `failed` receipt saying why.
- **A report**: decoded against the library and listed. If this station lacks the form (or that version), the
  report is **kept** and listed as `needs form status v2`. This station then sends the reporting station a
  `formreq` bundle, and that station answers with the definition. When the definition arrives, the waiting
  reports become readable (the event says how many). Nothing is dropped.
- **A report to yourself:** HQ filling in its own form for `@HQ` keeps the report here (`local-N`) without
  sending anything.

A readable copy of each definition and report that arrives is also written to **`inbox/forms/<SENDER>/`** under
the sync root ([Folder layout](sync.md#folder-layout)): a definition as its JSON (`<name>-v<N>.json`), a report as
JSON with its answers decoded (`<form>-<date>-<id>.json`: the same fields as `form_results` gives; `answers` is
`null` while the form is missing, and the copy is not rewritten when it arrives: the Forms tab is the record). The
library and `.hf-sync/forms/fills.json` stay what Signum reads.

Each of these is a `form` event: in the GUI's sync log, on the WebSocket, as the `--on-event` / `--mqtt` event
`form <event> <source> <form> <version> <detail>`, and as a `{"type":"form",...}` line in the station log. The
`event` values are `definition`, `definition_sent`, `definition_refused`, `fill`, `fill_sent`, `fill_refused`,
`needs_form` and `request`.

## Results: the table, CSV and the map

`form_results` puts every version of a form together, matching answers by field id. It returns:
- for each choice, its colour and its count, and how many stations gave no answer;
- a number field's scale (from `min`/`max`, else from the data);
- each station's report (the latest one by default, or every one) with its answers, a colour per field, its age
  and where it goes on the map;
- **silent** stations: those the form was sent to (by call sign, or as members of a label) that have not
  answered in the window;
- reports with **no position**.

**Where a report goes on the map:** the form's own `position` answer if there is one; otherwise the position the
report carried; otherwise the station's node record; otherwise (in the GUI) the station's position on the Soundings
tab. Reports with none of these are listed beside the map, not left out.

**The map** (Soundings tab, *form results* row): pick a form, one or more fields, and a window ("latest per
station", the last hour to 7 days, or since a UTC time).
- With one field, each station is a disc in its answer's colour: a choice's colour, or a number on a red (low)
  to green (high) scale.
- With several fields, each station is a row of small dots, one per field ("power but no water" at a glance).
- A report fades after an hour, down to a third after a day.
- Silent stations are a grey dashed ring marked "no answer".
- Click a marker to see the whole report.
- The legend has the counts, the scale, the silent stations and the stations without a position.
- The map updates as reports arrive.

**The table** (Forms tab, *Results*): one row per station (or per report), one column per field, the choices in
their colours, and the silent stations at the bottom. **Export CSV** writes one row per report.

**Verified or not.** Every report travels in a bundle signed by the station that filled it in
([signatures](bundles.md#signatures)). HQ shows **verified** beside the station in the table and in the map's
popup when the signature checks against that station's node key and the report names the same station; otherwise
**unverified**, with why on hover: not signed (an older version), no node key for the station here yet, or
another sender named inside the report. `form_results` gives each report `sig` (`verified`, `unsigned`,
`unknown`, `other sender`; empty when not checked) and `verified` (true or false), and so does each fill-in in
`form_list` and the `form` event. A report with a bad signature never gets here: it is refused like any forged
bundle. The signature costs 67 bytes a report (a 152-byte bundle file instead of 85).

## The API

WebSocket requests (answers come as `sync` events; [src/web/README.md](../../src/web/README.md)):

| Request | Fields | Answer |
|---|---|---|
| `form_list` | | `forms`: the library (each form's newest version, its versions, `due`, reports, where it was sent), `missing` (forms reports are waiting for), `fills` (the newest 500 reports sent and received, with status and answers) |
| `form_get` | `name`, `version` (0: newest) | `form_def`: the definition (`def`, `text`), `summary`, `versions`, `last` (this station's last answers, by field id), `my_pos` |
| `form_save` | `text` (the definition) | `form_result` (`ok`, `error`, `name`, `version`) |
| `form_delete` | `name`, `version` (0: every version) | `form_result` |
| `form_send` | `name`, `version`, `dst` | the definition to a call sign or label; `form_result` (`id`: the bundle's) |
| `form_fill` | `name`, `version`, `answers` (by field id: a choice by text or index, a list for `many`, a number, text, a position as `"LAT,LON"`, a locator or `{"lat","lon"}`), `dst` (default: the form's), `class` (default: the form's) | `form_result` (`id`, `bytes`), or the reason it was refused, before anything is sent |
| `form_results` | `form`, `fields` (ids; default: the choice and number fields), `since` (UTC s), `latest` (default true), `tag` (echoed) | `form_results` |
| `form_csv` | `form` | `form_csv` (`text`) |

A report's status is its bundle's: `queued`, `held`, `handed`, `custody`, `delivered`, `expired`, `failed`,
`superseded` ([bundles.md](bundles.md)).

## Not yet

- Forms go to the destinations you name. They are not yet flooded to every node.
- Automatic fields from sensors over MQTT, and a station's reachability test, are not built. Position is the only
  automatic field today.
- **Reply** from a marker, threads of replies, and publishing HQ's summary back to the field are not built.
- `many` fields are counted per choice in the legend and shown in the popup, but the markers are not coloured by
  them.
