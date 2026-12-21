# Bundles: store-and-forward over sync

[File sync](sync.md) keeps one folder identical with one station. **Bundles** carry a file or a message to a
station you do **not** sync with: it goes from station to station, each one syncing with the next, until it
reaches the destination, and a receipt comes back the same way. You name the destination (a call sign or an
`@label`), nothing else: which stations and which links carry it is the network's business.

This is the first part of the network design (store-and-forward, custody, receipts, expiry, chunking,
priority), with labels learnt from the signed [node records](nodes.md) and next hops chosen by the
[router](routing.md): the earliest expected delivery over the map of every link, RF first.

## Sending something

Three ways, all ending as bundles:

| How | What happens |
|---|---|
| **Drop a file in `to/<CALL>/`** in any sync folder, for example `~/.local/state/signum/sync/N0BBB/to/N0CCC/report.pdf` | within a minute (or at the start of the next sync) it becomes a bundle for N0CCC. The file is **moved out** of the synced folder into the store (`.hf-sync/bundles/sent/N0CCC/`), so it is never also sent as a plain file, and a status file **`report.pdf.signum-status`** appears beside where it was: queued, handed on, custody, delivered (with the time), expired or failed, and where the original is kept. Sub-folders keep their names. A file written in the last few seconds waits for the next pass. `to/@HQ/` sends to a label |
| **A `.signum-dest` file** in a folder | every file in that folder (and its sub-folders, unless one has its own `.signum-dest`) goes to the listed destinations, and again whenever it changes. The files stay where they are (the folder is still an ordinary synced folder with that peer). Status in `.signum-dest.signum-status` beside it |
| **The Messages list** in the Sync tab, or the WebSocket `bundle_send` | a text message to a call sign or label |

`.signum-dest` (one setting per line, `#` comments):

```
to = N0CCC, @HQ          destinations (call signs or @labels)
mode = deliver           deliver (each destination gets a copy in its inbox) | replicate | flood
class = 3                optional: the class for these files (0, 3, 4 or 5; default: .signum-priority, else 4)
from = N0GQ              which station acts on this folder (written by the first one that sees it)
```

The folder is synced, so the other station has the same `.signum-dest`. Only one station must act on it, or the
files would go twice: the first station that reads a `.signum-dest` without a `from` line adds `from = <its
call>`, and every other station leaves the folder alone. **`replicate` and `flood` are not built yet**: such a
folder sends nothing, and its status file and an info event say so.

Files that arrive for this station land in **`inbox/<SOURCE>/`** under the sync root (messages as
`msg-<time>-<id>.txt`, and a `bundle_message` event); a newer version of the same file (same `to/` path or
`.signum-dest` file) replaces the older one, another file with a name already taken gets ` (2)`.

## What the user sees: never silent

Every bundle has a status, here and at every station it passes:

| Status | Meaning |
|---|---|
| `queued` | in the next hop's out folder; goes with the next sync with that station |
| `held` | no route to the destination yet: it waits (until it expires) and goes as soon as a route exists |
| `handed` | the sync carried it to the next hop; waiting for that station to take custody |
| `custody` | the next hop has stored it. A station passing it on deletes its copy here; the source keeps its copy until the receipt |
| `delivered` | the destination's receipt came back (with the time it arrived there) |
| `received` | at the destination: a chunk is here, the others are still on the way |
| `expired` | its lifetime ended first: every copy is deleted, and the source says "expired, not delivered" |
| `failed` | refused on the way (hop limit, a loop, a chunk that does not fit back together), with why |
| `superseded` | a newer version replaced it before it was sent |

The status appears in the Sync tab's **Messages** list, as a WebSocket `sync` event `bundle` on every change,
as the `--on-event` / `--mqtt` event `bundle <id> <status> <source> <destination> <next hop> <name>`, and as a
`{"type":"bundle",...}` line in the station log.

## How it works

**A bundle** is one immutable file: `SGNB`, a format byte, a header, then the payload, byte for byte (8-bit
clean: any bytes). A new bundle is written in **format 2**, a compact binary header (about 35 bytes for a
message); **format 1**, a JSON header (about 290 bytes), is still read, and a station passes a bundle on in the
format it came in. Both carry the same fields:

| Field | |
|---|---|
| `id` | 32 hex: SHA-256 over the source, destination, type, created, expires, nonce, payload hash, chunk, supersede key, whole hash and name, the first 16 bytes. Not over the path (it grows at each hop) or the class (a station may lower it). The same bundle has the same id in either format. A station refuses a bundle whose id, size or hash does not match |
| `src`, `dst` | the source call; the destination, a list of one (a call sign or `@label`; several destinations are several bundles) |
| `type` | `file`, `msg`, `receipt`, `custody` (from older stations); `form`, `fill` and `formreq` for [forms](forms.md) (others, such as `mail`, are delivered as files until a handler exists; the API's `bundle_send` makes `msg` only, and a station's own code may submit any type it has a handler for) |
| `prio` | the class, 0-6 (below) |
| `created`, `expires` | UTC seconds |
| `hops`, `path` | the hop limit (default 8) and the stations it has passed, the source first |
| `size`, `hash` | the payload's length and SHA-256 (32 hex) |
| `name`, `key`, `nonce` | a file's name; the supersede key; 8 random hex digits |
| `chunk`, `whole` | `[index, count]`; with more than one chunk, the whole file's `hash` and `size` |
| `sig` | reserved for a signature (empty so far) |
| others | `inet` (the sender allowed the internet), `grp` and `gid` (a group's copy), and keys from newer stations, kept and passed on |

**Format 2, byte by byte.** Numbers are big-endian; a *varint* is 7 bits per byte, low first, the top bit set on
every byte but the last; a *string* is one length byte, then the bytes.

| Bytes | |
|---|---|
| 4 | `SGNB` |
| 1 | `2`, the format |
| varint | the header's length (what follows, up to the payload) |
| 4 | the first 4 bytes of the id: a check (the id itself is not sent: it is computed again from the header and the payload, and these bytes must match) |
| 1 | the class (bits 0-2) and the type (bits 3-7): 1 `file`, 2 `msg`, 3 `receipt`, 4 `custody`, 5 `form`, 6 `fill`, 7 `formreq`, 8 `mail`; 0: the type follows as a string |
| 1 | the hop limit |
| 4 | created: seconds since 2026-01-01 00:00 UTC (good to 2162) |
| varint | the lifetime: 0 = the class's default (below), else expires - created + 1 |
| 4 | the nonce |
| string | the source |
| 1, strings | the number of destinations (1), each a string |
| 1, strings | the path: the number of stations, plus 128 when the first is the source (then it is not written again), then each a string |
| varint | the chunk count (1: a whole file). More than 1: the chunk's index (varint), the whole file's size (varint) and hash (16 bytes) |
| tags | to the header's end, each a varint tag, a varint length and the value: 1 name, 2 supersede key, 3 signature, 4 another key (a string with its name, then its JSON value), 5 `inet` (no value), 6 `grp` (the label), 7 `gid` (16 bytes). A tag this station does not know is kept and passed on as it is |
| the rest | the payload: its size and hash are not sent, they are what arrives |

A bundle whose values format 2 cannot hold exactly (created before 2026, a nonce that is not 8 hex digits, a
path of more than 127 stations, a string over 255 bytes, ...) is written in format 1; nothing the software makes
does that. Call signs go as plain ASCII: a packed alphabet (3 characters in 2 bytes) would save about a third
of each call, 2-6 bytes a bundle, not worth a second encoding.

**Format 1 (legacy)**: `SGNB`, `1`, the header's length (4 bytes, big-endian), the header as one JSON object with
the keys above (`v`, the schema, is 1; `chunk` is `[index, count]`, `whole` is `{"hash", "size"}`; unknown keys
are kept), then the payload. A station from before format 2 refuses a format 2 bundle ("bundle format 2 is not
known here"): it moves it to `bad/` and says so, it does not crash. Such stations are alpha-only: every station
must run a version with format 2.

**Where they live.** Each per-peer folder has `.signum/out/<SENDER>/`: what this station hands to that peer is in
`.signum/out/<MYCALL>/`, named `<class>-<first 12 hex of the id>.sgb` (sync names every file in its manifest, in
the transfer and in the deletion that comes back, so the name is short; another bundle queued for the same
neighbour with the same 48 bits, about n²/2⁴⁹ for n of them, gets the whole id); what the peer handed over
arrives in `.signum/out/<PEER>/`. The name means nothing to the station that takes the file in: the id comes
from the contents. They are ordinary files, so sync carries them (and `hf-sync` carries them too, untouched).
The station's own store is `.hf-sync/bundles/` under the sync root: `store/` (the bundles it holds),
`index.json` (what it knows about each, and every id it has taken in, so nothing is forwarded or delivered
twice), `config.json`, `sent/` (the originals of `to/` files), `chunks/` (partly arrived files) and `bad/`
(files that were not bundles).

**A pass** runs before each sync starts (so what is queued goes in it), after it ends (so what arrived is taken
in) and every minute:

1. What each neighbour handed over is checked, stored, and deleted from the shared folder (the deletion goes
   back with the next sync, and tells the neighbour it has custody).
2. For this station: delivered. Otherwise the station is added to the path and the bundle is queued for the
   next hop, unless the hop limit is reached or the station is already on the path (a loop): then it is
   refused, and the source gets a failed receipt saying why.
3. `to/` files and `.signum-dest` folders become bundles.
4. Expiry, custody (handed files the neighbour deleted), resends, receipts.

**The next hop** (`next_hop`): a static route for the destination (`"N0CCC": "N0BBB"` or a label) always wins;
else the [router](routing.md) (`route_fn`): the first hop of the path with the earliest expected delivery, over the
node records and this station's measured links, with the internet only as a head start for bulk files where an RF
path exists; else a `"*"` static route; else hold, with the reason. Never a station already on the path. Each
station decides with its own view when it has the bundle; the source does not fix the route. With no router
attached (a test, an embedding), a direct peer, then the anycast hook.

**Custody.** A station deletes a file a neighbour handed over only once it has stored it (or refused it for good:
a duplicate, expired, a loop, not a bundle). Sync carries that deletion back with the next sync, and the
neighbour takes a handed file that is gone from the shared folder as custody: a station passing the bundle on
then deletes its copy; the source keeps its copy until the receipt. No note is sent: a separate `custody` bundle
(what stations before format 2 sent, still understood) cost a whole file on the air, about 750 bytes with sync's
own share, for what the deletion already says. If a neighbour loses a file some other way (a person deletes it),
a station passing it on has let it go; the source still has its copy and sends it again when no receipt comes.

**Receipts.** The destination sends one `receipt` bundle (class 1) per source, listing every id it delivered in
that pass, with the time; receipts are routed back like any bundle, possibly another way. A duplicate (an id
already taken in) is dropped, and if it was delivered here the receipt goes again (the source evidently missed
it). The payload is compact: a byte `1`, the number of entries (varint), then per entry the id's first 8 bytes,
a status byte (0 delivered, 1 failed, 2 another, then its name as a string; plus 128 when a reason follows), the
time against the receipt's created (a zigzag varint) and the reason (varint length, then the text): 10-12 bytes
an id. The source takes an entry for the one bundle of its own whose id starts with those 64 bits: another of
its n bundles matching too is about n/2⁶⁴ (10⁻¹⁵ for 10,000), and two matches are taken as neither (that bundle
then ends as expired, never as wrongly delivered by the other). JSON receipts (`{"at","r":[{"id","s","t","why"}]}`,
from older stations) are still read.

**Sent again.** No custody (passing through) or no receipt (at the source) by twice the router's expected time
(for the hop; at the source, for the delivery and the receipt back), between `resend_min_s` (10 min) and
`resend_max_s` (7 days), doubled at each resend (twice `expected_s`, 6 h, with no estimate): the bundle goes
again, by another next hop if there is one (the late one is avoided for it), under a new file name (`-r1`,
`-r2`, ...: an unchanged file would lose to the neighbour's earlier deletion of it). A queued bundle also moves
when the router finds a clearly better next hop (under 0.8 of the remaining expected time).

**Expiry.** Every bundle has a lifetime by class: 7 days for classes 0 and 1, 1 day for class 2, 14 days for
class 3, 30 days for the rest. When it ends, every copy is deleted wherever it is; the source marks it
`expired, not delivered` (the original of a `to/` file stays in `sent/`).

**Chunks.** A file bigger than one transfer toward the next hop may carry (its hard cap, or the airtime limit at
that station's measured speed: the sync's [limits](sync.md#what-is-sent-and-what-is-not)) is split into chunks,
each its own bundle (own id, routed, acknowledged and resent separately). The destination keeps them until all
are there, puts them together, checks the whole file's hash, then delivers and sends the receipt for every chunk.
A file that would need more airtime toward the next hop than the daily budget is **refused**, left where it was,
with the numbers in its status file. A station passing on a chunk does not split it again: if the next link is
slower, it waits there as any sync file does ([waiting](sync.md#what-is-sent-and-what-is-not)).

**Priority.** A bundle's file name starts with its class, and the sync sends **by class, then smallest**, so a
class 0 message goes before a class 4 file even in the same folder. Receipts are class 1.
A newer bundle with the same supersede key, source and destination (a `to/` file dropped again, a changed file
in a `.signum-dest` folder) replaces an older one still queued; one already handed on is left to the
destination, which delivers only the newest.

**Labels.** A station holds the labels in `labels` (anycast) and `groups` (Sync tab, the Soundings tab's Nodes,
`bundle_labels` or `node_labels_set`); a bundle for one of them is delivered here, and the station's node record
says it holds them. Elsewhere an **anycast** label goes to the holder with the earliest expected delivery
([routing](routing.md#the-next-hop); `Bundles::anycast_fn` is the hook for another policy), else by a static
route for the label or `"*"`. A **group** label is expanded at the source into one copy per member (the parent bundle shows
`N member(s): delivered, on the way`; a member joining before expiry gets a copy too), and a member takes it
once. Who may hold a **controlled** label (a signed grant) is in [nodes.md](nodes.md#labels).

## What a small bundle costs on the air

Measured by `tests/bundle_size_test.cpp` (two stations joined by real sync sessions in memory, every byte both
ways counted), format 1 (JSON header, a custody note per hop) against format 2:

| The bundle file | Format 1 | Format 2 |
|---|---|---|
| an empty message | 286 | 35 |
| a 40-byte text message | 325 | 73 |
| a 35-byte form report | 336 | 85 |
| a receipt for 1 id / 10 ids | 383 / 1041 | 48 / 147 |
| a custody note for 1 id / 10 ids | 362 / 678 | not sent |
| a chunk's header (2 of 5) | 372 | 76 |

**One 35-byte form report, end to end** (to a neighbour: the report, the receipt back, every custody and every
deletion sync carries back), over what the same syncs cost with nothing to send: **2,924 bytes over 4 syncs
before, 1,010 bytes over 3 now** (the third sync only carries deletions, 60 bytes). Of the 1,010, the bundle
files themselves are 133 bytes; the rest is sync's own cost per file (its FILE frame names the file and carries
two 64-hex hashes, about 180 bytes; the manifest entry, the acknowledgement and the end frame), which is sync's
wire protocol and the same for hf-sync. Each sync also costs about 960 bytes with nothing to send. So the way
to make small traffic cheaper still is fewer files, not smaller ones: one receipt answers every bundle delivered
in a pass, and a report waiting in the same sync as other traffic shares that sync's fixed cost.

## Settings and API

`.hf-sync/bundles/config.json` under the sync root (the Messages list and the WebSocket edit it):

```json
{"routes": {"N0CCC": "N0BBB", "@HQ": "N0BBB", "*": "N0BBB"}, "labels": ["HQ"], "expected_s": 21600, "resend_min_s": 600,
 "resend_max_s": 604800, "internet_min_class": 5, "hop_limit": 8}
```

| WebSocket request | Fields | |
|---|---|---|
| `bundle_list` | | a `sync` event `bundles`: `me`, `config`, `bundles` (every bundle known here, newest change first) |
| `bundle_send` | `dst`, `text` (any bytes; UTF-8 shows as text), `class` (0, 3, 4, 5; default 4), `ttl` (its lifetime in seconds, 60 s to a year; default by class), `internet_ok` (the sender allows the internet even where no RF path exists) | a message; answered by `bundle_result` (`ok`, `error`, `id`) |
| `bundle_route` | `dst` (a call, `@label` or `*`), `hop` (`""` removes) | a static route |
| `bundle_labels` | `labels` (a list) | the labels this station holds |
| `bundle_process` | | a pass now |

Events (`sync` stream): `bundle` (one bundle's status changed: `id`, `src`, `dst`, `type`, `prio`, `name`,
`size`, `chunk`, `role`, `status`, `detail`, `hop`, `custody`, `path`, `route`, `eta`, `hop_eta`, `internet`, ...), `bundle_message` (a message arrived:
`src`, `text`, `file`), `bundles`, `bundle_result`, and `info` lines.

## Interop and what is not built yet

- **hf-sync** carries bundles as plain files and acts on none of them: a bundle for a station behind an hf-sync
  station waits there until it expires (the source is told). The ignore rules the bundle layer adds (`to/*`,
  `*.signum-status`) travel in the sync greeting, which hf-sync honours.
- **Transport-neutral:** the layer works on the folders only, before and after any sync, whatever link carried it.
- Not yet: group copies made anywhere but the source, `replicate` and `flood`, signatures (the `sig` slot is empty), daily airtime budgets per class, starting a link
  for class 0 traffic, re-splitting a chunk for a slower link further on.
- Handlers built: `form`, `fill`, `formreq` ([forms](forms.md)); `mail` and `wx` ([gateways](gateways.md)). A `wx`
  bundle asks for no receipt: the next bulletin replaces it. A group bundle with a supersede key replaces the
  older group bundle too (no new member copies of it are made).
