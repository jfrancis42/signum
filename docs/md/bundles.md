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
| **Drop a file in `to/<CALL>/`** in any sync folder, for example `~/signum/N0BBB/to/N0CCC/report.pdf` | within a minute (or at the start of the next sync) it becomes a bundle for N0CCC. The file is **moved out** of the synced folder into `sent/N0CCC/` under the sync root, so it is never also sent as a plain file, and a status file **`report.pdf.signum-status`** appears beside where it was: queued, handed on, custody, delivered (with the time), expired or failed, and where the original is kept. Sub-folders keep their names. A file written in the last few seconds waits for the next pass. `to/@HQ/` sends to a label |
| **A `.signum-dest` file** in a folder | every file in that folder (and its sub-folders, unless one has its own `.signum-dest`) goes to the listed destinations, and again whenever it changes. The files stay where they are (the folder is still an ordinary synced folder with that peer). Status in `.signum-dest.signum-status` beside it |
| **The [Messages tab](gui.md#messages-tab)** (or the Messages list in the Sync tab, or the WebSocket `bundle_send`, `msg_send`) | a text message, mail or a file to a call sign, a label or an internet address; the route and ETA shown before sending, the status after |

`.signum-dest` (one setting per line, `#` comments):

```
to = N0CCC, @HQ          destinations (call signs or @labels)
mode = deliver           deliver (each destination gets a copy in its inbox) | replicate | flood
class = 3                optional: the class for these files (0, 3, 4 or 5; default: .signum-priority, else 4)
expire = 2d              optional: when they expire: a duration, a UTC date/time, or never (Expiry, below)
renew = 7d               optional: replaced every 7 days: each expires after 6 (Expiry, below)
from = N0GQ              which station acts on this folder (written by the first one that sees it)
```

The folder is synced, so the other station has the same `.signum-dest`. Only one station must act on it, or the
files would go twice: the first station that reads a `.signum-dest` without a `from` line adds `from = <its
call>`, and every other station leaves the folder alone. **`replicate` and `flood` are not built yet**: such a
folder sends nothing, and its status file and an info event say so.

Files that arrive for this station land under **`inbox/`** in the sync root, by type, the sending station a
sub-folder ([Folder layout](sync.md#folder-layout)): `inbox/files/<SOURCE>/` (files under their own names),
`inbox/messages/<SOURCE>/` (messages as `msg-<time>-<id>.txt`, and a `bundle_message` event), `inbox/mail/<SOURCE>/`
([mail](gateways.md)) and `inbox/forms/<SOURCE>/` ([forms](forms.md)); a newer version of the same file (same `to/`
path or `.signum-dest` file) replaces the older one, another file with a name already taken gets ` (2)`. A file
dropped in `to/<THIS STATION>/` is moved to `inbox/files/<THIS STATION>/`.

## What the user sees: never silent

Every bundle has a status, here and at every station it passes:

| Status | Meaning |
|---|---|
| `queued` | in the next hop's out folder; goes with the next sync with that station |
| `held` | no route to the destination yet: it waits (until it expires, or for ever with `never`) and goes as soon as a route exists |
| `handed` | the sync carried it to the next hop; waiting for that station to take custody |
| `custody` | the next hop has stored it. A station passing it on deletes its copy here; the source keeps its copy until the receipt |
| `mailbox` | (at the source) the destination's [post office](postoffice.md) holds it: "held at HQ-1"; delivered when the destination collects it, or "undeliverable: not collected" after the office's retention |
| `delivered` | the destination's receipt came back (with the time it arrived there) |
| `received` | at the destination: a chunk is here, the others are still on the way |
| `expired` | its lifetime ended first: every copy is deleted, and the source says "expired, not delivered"; or the network expected it to arrive after it expires and dropped it early ("expired early: it would arrive too late", [Expiry](#expiry)) |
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
| `created`, `expires` | UTC seconds; `expires` is `created` + 2^40 - 1 for a bundle that never expires ([Expiry](#expiry)) |
| `hops`, `path` | the hop limit (default 8) and the stations it has passed, the source first |
| `size`, `hash` | the payload's length and SHA-256 (32 hex) |
| `name`, `key`, `nonce` | a file's name; the supersede key; 8 random hex digits |
| `chunk`, `whole` | `[index, count]`; with more than one chunk, the whole file's `hash` and `size` |
| `sig` | the source's signature by its node key ([below](#signatures)); empty in a bundle from an older station and in a `wx` bulletin (signed inside its payload) |
| others | `inet` (the sender allowed the internet), `grp` and `gid` (a group's copy), `net` (a [training network](training.md); signed), `po` ([post offices](postoffice.md#on-the-wire): 1 direct, 2 a copy between two offices; not signed), and keys from newer stations, kept and passed on |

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
| varint | the lifetime: 0 = the class's default (below), else expires - created + 1; its largest value, 2^40, is **never** ([Expiry](#expiry)) |
| 4 | the nonce |
| string | the source |
| 1, strings | the number of destinations (1), each a string |
| 1, strings | the path: the number of stations, plus 128 when the first is the source (then it is not written again), then each a string |
| varint | the chunk count (1: a whole file). More than 1: the chunk's index (varint), the whole file's size (varint) and hash (16 bytes) |
| tags | to the header's end, each a varint tag, a varint length and the value: 1 name, 2 supersede key, 3 signature (65 bytes: the scheme, 1 = Ed25519, then the 64-byte signature; 67 with the tag and length), 4 another key (a string with its name, then its JSON value), 5 `inet` (no value), 6 `grp` (the label), 7 `gid` (16 bytes), 8 `net` (a [training network](training.md)'s name: signed; a station takes in only its own network's bundles, a real one only bundles without it), 9 `po` (one byte of [post office](postoffice.md#on-the-wire) flags: not signed). A tag this station does not know is kept and passed on as it is |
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
neighbour with the same 48 bits, about n²/2^49 for n of them, gets the whole id); what the peer handed over
arrives in `.signum/out/<PEER>/`. The name means nothing to the station that takes the file in: the id comes
from the contents. They are ordinary files, so sync carries them (and `hf-sync` carries them too, untouched).
The station's own store is `.hf-sync/bundles/` under the sync root: `store/` (the bundles it holds),
`index.json` (what it knows about each, and every id it has taken in, so nothing is forwarded or delivered
twice), `config.json`, `chunks/` (partly arrived files) and `bad/` (files that were not bundles). The originals
of `to/` files are kept in **`sent/<DEST>/`** under the sync root (local, never synced; before layout 1 they were in
`.hf-sync/bundles/sent/`, and are moved once at start: [Folder layout](sync.md#folder-layout)).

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
a status byte (0 delivered, 1 failed, 2 another, then its name as a string: `sigfail`, and a [post office](postoffice.md)'s `held` and `collected`; plus 128 when a reason follows), the
time against the receipt's created (a zigzag varint) and the reason (varint length, then the text): 10-12 bytes
an id. The source takes an entry for the one bundle of its own whose id starts with those 64 bits: another of
its n bundles matching too is about n/2^64 (10^-15 for 10,000), and two matches are taken as neither (that bundle
then ends as expired, never as wrongly delivered by the other). JSON receipts (`{"at","r":[{"id","s","t","why"}]}`,
from older stations) are still read. A receipt is signed by the station that sends it, and the source shows
`delivered (verified)` only when it is the destination's ([signatures](#signatures)).

**Sent again.** No custody (passing through) or no receipt (at the source) by twice the router's expected time
(for the hop; at the source, for the delivery and the receipt back), between `resend_min_s` (10 min) and
`resend_max_s` (7 days), doubled at each resend (twice `expected_s`, 6 h, with no estimate): the bundle goes
again, by another next hop if there is one (the late one is avoided for it), under a new file name (`-r1`,
`-r2`, ...: an unchanged file would lose to the neighbour's earlier deletion of it). A queued bundle also moves
when the router finds a clearly better next hop (under 0.8 of the remaining expected time).

**Expiry.** Every bundle has a lifetime: by default its class's (7 days for classes 0 and 1, 1 day for class 2,
14 days for class 3, 30 days for the rest), or the one its sender chose ([Expiry](#expiry), below). When it ends,
every copy is deleted wherever it is; the source marks it `expired, not delivered` (the original of a `to/` file
stays in `sent/`).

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

**Labels.** A station holds the labels in `labels` (anycast) and `groups` (Sync tab, the Network tab,
`bundle_labels` or `node_labels_set`); a bundle for one of them is delivered here, and the station's node record
says it holds them. Elsewhere an **anycast** label goes to the holder with the earliest expected delivery
([routing](routing.md#the-next-hop); `Bundles::anycast_fn` is the hook for another policy), else by a static
route for the label or `"*"`. A **group** label is expanded at the source into one copy per member (the parent bundle shows
`N member(s): delivered, on the way`; a member joining before expiry gets a copy too), and a member takes it
once. Who may hold a **controlled** label (a signed grant) is in [nodes.md](nodes.md#labels).

### Expiry

Some files matter only for a while: "if this has not reached the destination by Friday, do not bother". Others must
stay queued however long it takes. Others are replaced every few days, and an old copy still on its way is worth
nothing once the new one exists. The network is slow (a route can take days to appear) and stations come and go, so
the sender says how long each file is worth, and the network stops spending airtime on it after that.

**What you can say**, everywhere the same:

| Value | |
|---|---|
| a duration | `90s`, `30m` (or `30min`), `23h`, `7d`, `2w`, or several together, `1d12h`: from when the file is sent. 60 s to a year |
| a date and time | UTC: `2026-12-31T18:00Z`, `2026-12-31 18:00`, `2026-12-31T18:00:30`, or a date alone, `2026-12-31` (00:00Z: the start of that day). At most a year ahead. A date already past (or under a minute away) is refused: the file is **not sent**, and its status file or the Messages tab says why |
| `never` | kept until it is delivered or the sender cancels it, however long that takes: through every class lifetime, through stations that hold it for months. It still counts against every limit a station has (a [post office](postoffice.md)'s quota, the airtime limits), and it is listed with its age, so a forgotten one is seen |
| `renew = N` | the file is **replaced every N** (a daily or weekly bulletin): each copy expires after N less a day (N less N/7 when N is under a week: `renew = 7d` expires after 6 days, `renew = 1d` after 20.6 h), so a copy not received by then is deleted, and the next one, which supersedes it, is what goes. With `expire` too, the earlier of the two. 1 h to a year |

**Where you say it:**

- **A file pattern in `.signum-priority`** ([Priority](sync.md#priority-what-goes-first)): `expire=` and `renew=` after
  the class, or instead of it. Files dropped in `to/` and in `.signum-dest` folders take it.

  ```
  to/@ALL-CLUB/bulletin-* = 5 renew=7d       class 5, replaced every week
  to/HQ-1/sitrep-* = 0 expire=6h              emergency, worthless after 6 hours
  to/N0CCC/archive/* = expire=never           kept until delivered (the class is the folder's)
  to/*/net-* = expire=2026-12-31T18:00Z       a deadline (with a space: 2026-12-31 18:00)
  expire = 10d                                every other file the folder sends (or: class = 4 expire=10d)
  ```

  The last matching line that sets an expiry wins, as for the class. A bad value is not used, and the Sync tab's
  checks list the line and why (the class's lifetime applies). With `renew=` on a pattern, **every file the pattern
  matches replaces the one before**, whatever its name: `bulletin-2026-12-24.txt` supersedes
  `bulletin-2026-12-17.txt` still waiting anywhere, and the destination delivers only the newer one.
- **`.signum-dest`**: `expire =` and `renew =` lines; they win over `.signum-priority`. Each file of the folder is
  its own: a changed file replaces its older version (as always), not the folder's other files.
- **The Messages tab**: the **Expires** field ([GUI](gui.md#messages-tab)): by priority, after a duration, at a date
  and time (typed in your local time, sent as UTC), or never.
- **The API**: `bundle_send` (`ttl` in seconds, -1 for never, or `expire`), `msg_send` and `msg_preview`
  (`expire`) ([Settings and API](#settings-and-api)).

It is fixed when the bundle is made, as the header's `expires` (an absolute UTC time), and every station on the way
follows it: **relays need no rules**, and a relay's own `.signum-priority` does not change it. `never` is the
largest lifetime format 2 carries (2^40 seconds; 6 bytes on the air instead of 1): a station from before 3.0.0-pre2
has no "never" and reads it as 34,800 years, so it behaves the same. Bundles from 3.0.0-pre1 carry their class's
lifetime or a `ttl` and are read exactly as before.

**Too late to matter.** Each station that has the bundle asks the [router](routing.md) when it would arrive. When
that is **after it expires**, the bundle is not sent: no airtime goes to a file nobody needs any more, and the
sender is told. At the source it ends as `expired`: *expired early, not sent: it would arrive too late: expected at
N0CCC about 2026-12-24 20:00Z (in about 10 h), after it expires at 2026-12-24 12:00Z*. A station further on that finds
the same drops its copy ("dropped here, not forwarded") and sends the source a receipt with the status `late` and
that sentence; the source shows *expired early, not delivered: ... (reported by N0BBB)*. Only with an estimate: a
bundle with no route yet is `held` and waits (it may get one). Never for `never`, and not at the destination's
post office (its mailbox holds it). The Messages tab's Route line warns before you send ("would arrive too late").
`"late_drop": false` in `config.json` turns the early drop off: such a bundle then goes anyway, and expires on the
way if it is late.

**What the user sees.** The status file beside a `to/` file (and a `.signum-dest` folder's) gives each bundle's
expiry (`expires 2026-12-31 18:00Z`, `never expires`); the Sync tab's Messages and outbox list shows each bundle
still on its way with its **age** and when it expires; the Messages tab shows a sent item's Expires and Age. When it
expires (or is dropped as too late) its status says so, at the source and at every station that held it: never
silently.

**Plain shared folders** are not bundles and do not expire: a synced file stays until someone deletes it. Their
counterpart is `prune = 30d` in the folder's `.signum-sync`: files older than that are deleted at both ends
([Pruning old files](sync.md#pruning-old-files)).

### One bundle for many destinations

A message for several stations is **one bundle until the paths split**. The sending station resolves what was
typed (calls, an [alias](nodes.md#aliases-distribution-lists) such as `@NETS`, anycast labels) into a
**destination set** and sends ONE bundle whose header carries the whole set (format 3, up to 255 destinations).
Relays never see the alias, only the set it resolved to.

**At every station** the router takes each destination still carried, picks its next hop as it would for a
bundle to that destination alone, and groups the destinations by next hop. One next hop: the bundle goes on as
one copy ("one copy for 20 destinations via N0HUB"). Several: one copy per next hop, each carrying only the
destinations that lie that way ("split here: 2 via N0AAA, 3 via N0BBB"). Destinations with no route yet stay
together in one held copy, each with its reason ("held: N0XYZ: no route to N0XYZ yet"). A destination whose post
office is in the way, or that is staged ([Portable and mobile destinations](routing.md#portable-and-mobile-destinations)),
gets a copy of its own.

- **What is in the header.** The set (`dst`, in the id and the signature as it was made) and, per copy, a
  bitmask of the destinations this copy carries (tag 10, not in the id or the signature: a relay changes it when it
  splits). A copy that carries one destination behaves everywhere as a bundle for that one destination: routing,
  post offices, receipts, the inbox.
- **Custody is per copy.** Each copy is a record of its own at the station that split it (the same bundle id,
  its own destinations, its own next hop, its own custody and resends). The stored bundle is kept until the last
  copy of it here is off this station's hands.
- **Receipts.** Every destination sends its own receipt; a receipt about a destination set names the destinations
  it is about (receipt format 2). The source keeps each destination's answer on its record (`mstat`): the record is
  final when every destination it carries has its answer ("delivered to all 4 destinations", or "delivered to 3 of
  4: N0XYZ: failed: ..."). A copy sent again for want of receipts carries only the destinations that have not
  answered.
- **Each destination gets it once.** A station takes each destination of a set once, whichever copy brings it (a
  later copy is taken for the destinations it has not seen and dropped for the others); a destination that gets
  the same bundle again sends its receipt again, as for any bundle.
- **What is a set and what is not.** Calls and anycast labels go in one set. A **group label** keeps its own
  bundle (its members are found along the way and later members still get it); its copies for the members known
  at once are one destination set. **Internet addresses** keep the one mail bundle for `@INTERNET` (one per
  message, every address in it, a gateway's receipt covering them all). **Mail to stations** (a subject or an
  attachment) is still one mail bundle per station, so a Bcc stays blind: a destination set would show every
  member's call to every member.
- **Privacy.** A destination set is visible to every relay and every member (the header carries it, as it carries
  a single destination). An alias's members were blind copies of each other before: as messages, they now see the
  set in the header (the inbox shows only the member's own call). Send mail (a subject) when that matters.

The sent item keeps a `members` list (`to`, `kind`, `via`: the alias path that led there, `id`: the bundle) so
the Messages tab shows each member delivered, on its way, staged or held. A member that is the sender is left out.
A receipt for a bare call with several nodes is accepted from any node of that call.

Files go only toward their destinations' usual nodes, the way the router chooses for any bundle: a bundle is
never flooded to every backbone node. Only node records, aliases and area summaries flood
([nodes.md](nodes.md)); the one exception, staging, is small bundles for portable and mobile stations, below the
`stage_kb` limit ([routing.md](routing.md#portable-and-mobile-destinations)).

A station before this format refuses a format 3 bundle with the reason ("bundle format 3 is not known here"), and
a format 2 receipt is not read there (the source sends again). Single-destination bundles and their receipts are
byte for byte as before ([compatibility.md](compatibility.md)).

## Signatures

In a build without signing (the default and the release packages) no bundle is signed: the signature field is
the single byte 0 (*unsigned by choice*), no signature is checked, every bundle is delivered marked `unsigned`,
and a mail gateway sends outbound mail checked against its allow list only. A signing build delivers such a
bundle marked `unsigned` too, unless it runs `--unsigned refuse` ([Signing](signing.md)). The rest of this
section is a build with signing.

Every bundle is signed by its source with the station's **node key** (Ed25519, the key its [node
record](nodes.md) carries), so a station can prove who sent a bundle: a mail gateway knows the mail is really
from the call it names, a receipt really comes from the destination, a form report really comes from the station
on the map. Transit stations never sign; they only pass the signature on.

**What is signed.** `signum-bundle-v1\n`, then each of these as a varint length and its bytes: the source; the
number of destinations and each one; the type; created; expires; the nonce; the payload's hash (the 32 hex of the
id); the chunk as `index/count`; the supersede key; the whole file's hash and size; the name; the payload's whole
SHA-256 (64 hex); `1` when the sender allowed the internet (`inet`), else nothing; the group label (`grp`); the
group id (`gid`). Not signed: the path and the hop limit (they change at every hop) and the class (a station may
lower it); unknown keys from newer stations. Each chunk is signed on its own. The signature goes in tag 3 (format 2)
or `sig` (format 1): one byte for the scheme (1 = Ed25519), then 64 bytes, **67 bytes on the air** with the tag.
A space-weather bulletin (`wx`) carries no header signature: it is signed inside its payload already
([gateways.md](gateways.md#space-weather---gw-spacewx)).

**What a station finds** (the record's `sig`, and `delivered here: ... (signed by N0AAA, verified)`):

| | |
|---|---|
| `verified` | the signature checks against the key pinned for the source (or a key it rotated away from, within the grace period) |
| `bad` | it does not, and this station holds a **valid** node record for the source: a forgery, or damage |
| `unknown` | no key for the source yet (no record, its record expired here, or its key was revoked and the new one waits for a person); or a scheme this version does not know |
| `unsigned` | no signature: a station from before signatures |

**What happens to it:**

- **At the destination**: `bad` is refused: the bundle fails ("refused: signature failed: ..."), an `info`
  event says so, and the station it claims to be from gets a receipt with the status `sigfail`, "signature
  failed at N0CCC" (receipt status code 2 with its name). That station, if it never made the bundle, is told
  that another station may be sending in its name. If it did make it (and signed it), someone changed or
  stripped the signature of its genuine bundle (the id does not cover the signature): it is told, and the
  receipt is **not** taken as a failure; the bundle is sent again as usual. For the same reason a refused id is
  not remembered as seen, so a genuine copy arriving later is still taken. Everything else is delivered, marked: a message, a file
  or a form report from an `unknown` or `unsigned` source arrives with "not verified as from N0AAA". Holding such
  bundles would delay real traffic from a station whose record simply has not arrived yet; the mark is what the
  person acts on.
- **Where it must be verified** (`Bundles::must_verify`; today: mail for `@INTERNET` at a mail gateway): `unknown`
  waits (`held: waiting for N0AAA's node key ...`, checked again every pass until it expires, then `expired`),
  `unsigned` is refused ("not signed", a `sigfail` receipt), `bad` is refused as above. The source's record normally arrives with the
  next sync.
- **In transit**: `bad` is dropped, not forwarded (it would cost every further hop airtime), with an `info` event
  and no receipt. `unknown` and `unsigned` go on: the destination decides.
- **Receipts** are signed by the destination like any bundle. The source shows **`delivered (verified) at
  N0CCC`** when the receipt verifies and is signed by the destination itself (or by a station the map says holds
  the destination label, such as the gateway for `@INTERNET`); `delivered (unverified: ...)` otherwise. A receipt
  whose signature is `bad` is ignored (an `info` event): the bundle keeps waiting and is sent again.

**Key rotation** ([nodes.md](nodes.md#trust-keys-are-pinned)). A station that rotates its key keeps signing its
bundles with the **old** key while its records still carry the rotation statement (the record's validity, 7 days
by default): a station still holding its old record pins the old key, and one that has the new record accepts the
old key as rotated. So a bundle never overtakes the record that announces the new key. After that it signs with
the new key. A station accepts a key rotated away for `key_grace_days` (30 by default, the longest default bundle
lifetime; keep it at least the records' validity) after it took the rotation, then refuses it. A revoked key
never verifies. Because the hand-over covers rotations, a signature that fails against a valid record is called
`bad` at once: a forger cannot hide behind "maybe the key changed".

**Why every bundle, and what it costs.** 67 bytes a bundle: a 35-byte form report's bundle file grows from 85 to
152 bytes, a receipt for one id from 48 to 115. On the air, end to end (the report, its receipt, every deletion
sync carries back; below), one form report costs 690 bytes instead of 555 (+135: two signatures), and 2,037
instead of 1,902 counting the three syncs' own cost (+7 %). Signing only some types does not save much where it
matters: the small bundles are exactly the form reports and receipts that need the proof, and an unsigned type
would be the one a forger uses. Ed25519 has no shorter signature, and nothing shorter is invented here. The
saving that remains is the one below: fewer files.

## What a small bundle costs on the air

Measured by `tests/bundle_size_test.cpp` (two stations joined by real sync sessions in memory, every byte both
ways counted), format 1 (JSON header, a custody note per hop) against format 2, unsigned and signed:

| The bundle file | Format 1 | Format 2 | Format 2, signed |
|---|---|---|---|
| an empty message | 286 | 35 | 102 |
| a 40-byte text message | 325 | 73 | 140 |
| a 35-byte form report | 336 | 85 | 152 |
| a receipt for 1 id / 10 ids | 383 / 1041 | 48 / 147 | 115 / 214 |
| a custody note for 1 id / 10 ids | 362 / 678 | not sent | not sent |
| a chunk's header (2 of 5) | 372 | 76 | 144 |

**One 35-byte form report, end to end** (to a neighbour: the report, the receipt back, every custody and every
deletion sync carries back), over what the same syncs cost with nothing to send: 2,924 bytes over 4 syncs with
format 1, **555 bytes over 3 syncs** with format 2 (measured 2026-12-21), **690 signed**. Each
sync also costs about 450 bytes with nothing to send. So the way to make small traffic cheaper still is fewer
files, not smaller ones: one receipt answers every bundle delivered in a pass, and a report waiting in the same
sync as other traffic shares that sync's fixed cost.

## Settings and API

`.hf-sync/bundles/config.json` under the sync root (the Messages list and the WebSocket edit it):

```json
{"routes": {"N0CCC": "N0BBB", "@HQ": "N0BBB", "*": "N0BBB"}, "labels": ["HQ"], "expected_s": 21600, "resend_min_s": 600,
 "resend_max_s": 604800, "internet_min_class": 5, "hop_limit": 8, "po_smarthost": true, "po_fallback": true, "po_fallback_h": 24,
 "late_drop": true}
```

`late_drop` (default true): a bundle the router expects to arrive after it expires is dropped at once and its sender
told ([Expiry](#expiry)); false: it goes anyway.

| WebSocket request | Fields | |
|---|---|---|
| `bundle_list` | | a `sync` event `bundles`: `me`, `config`, `bundles` (every bundle known here, newest change first) |
| `bundle_send` | `dst`, `text` (any bytes; UTF-8 shows as text), `class` (0, 3, 4, 5; default 4), `ttl` (its lifetime in seconds, 60 s to a year; -1 or `"never"`: never; default by class) or `expire` (as [written](#expiry): `"2d"`, `"2026-12-31T18:00Z"`, `"never"`; wins over `ttl`), `internet_ok` (the sender allows the internet even where no RF path exists) | a message; answered by `bundle_result` (`ok`, `error`, `id`) |
| `bundle_route` | `dst` (a call, `@label` or `*`), `hop` (`""` removes) | a static route |
| `bundle_labels` | `labels` (a list) | the labels this station holds |
| `bundle_process` | | a pass now |
| `bundle_cancel` | `id` | the sender withdraws its own bundle still on its way: failed, "cancelled by the sender" (a copy already handed on may still arrive) |

Events (`sync` stream): `bundle` (one bundle's status changed: `id`, `src`, `dst`, `type`, `prio`, `name`,
`size`, `chunk`, `role`, `status`, `detail`, `hop`, `custody`, `path`, `route`, `eta`, `hop_eta`, `internet`, `signed`, `sig` and `sig_why` ([signatures](#signatures)), `created`, `expires`, `never` (true when it never expires), ...), `bundle_message` (a message arrived:
`src`, `text`, `file`), `bundles`, `bundle_result`, and `info` lines.

## Interop and what is not built yet

- **hf-sync** carries bundles as plain files and acts on none of them: a bundle for a station behind an hf-sync
  station waits there until it expires (the source is told). The ignore rules the bundle layer adds (`to/*`,
  `*.signum-status`) travel in the sync greeting, which hf-sync honours.
- **Transport-neutral:** the layer works on the folders only, before and after any sync, whatever link carried it.
- **Versions:** a bundle reads formats 1 (JSON header) and 2 (compact) and passes each on in the format it came
  in; a newer format is refused with a reason that names the side to update, and unknown header keys and tags
  are kept and passed on. Every format's version, and the network flavor that stations of different releases
  compare: [Compatibility](compatibility.md).
- Not yet: group copies made anywhere but the source, `replicate` and `flood`, daily airtime budgets per class, starting a link
  for class 0 traffic, re-splitting a chunk for a slower link further on.
- Handlers built: `form`, `fill`, `formreq` ([forms](forms.md)); `mail` and `wx` ([gateways](gateways.md)). A `wx`
  bundle asks for no receipt: the next bulletin replaces it. A group bundle with a supersede key replaces the
  older group bundle too (no new member copies of it are made).
