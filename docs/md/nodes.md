# Node records and labels

Every Signum station that syncs publishes a **node record**. This is one small signed file that says who the
station is and what it offers:

- its call and node key;
- its position, at the precision its soundings carry;
- the labels it holds (`@HQ`, `@internet`, ...);
- the stations it links with, and how fast;
- its services and a rough figure for free storage.

Records travel through the mesh the way [sync](sync.md) carries any file. Each station keeps the newest record
from every other station. Together they are the network map. [Bundles](bundles.md) use that map to deliver to an
`@label`, or to a station two or more hops away with no static route set.

Nothing here changes the sync protocol. Records are plain files under `.signum/nodes/` in the per-peer folder,
so an hf-sync peer carries them like any other file, unread.

**In a build without signing** (the default and the release packages; [Signing](signing.md)) a record is the
same file **unsigned**: its kind byte has bit 7 set and it ends without the 64-byte signature. Such a build
checks no record's signature, keeps the newest record's key (no pinning, nothing refused for a changed key),
and has no key rotation, revocation, grants, controlled labels or call-key proof; everything else on this page
(the map, labels, aliases, routing, post offices) works the same. A signing build takes unsigned records marked
unverified, or refuses them with `--unsigned refuse`, and never lets one replace a key it pinned from a signed
record. [Signing](signing.md#what-a-signing-build-does-with-unsigned-objects) has the rules.

## What a record holds

| Field | |
|---|---|
| call | the station |
| key | its **node key**: Ed25519, made on first start in `~/.local/state/signum/keys/node.key` (mode 0600). It is a key of its own, because the station's encryption key (X25519) cannot sign and the sounding keys (TESLA) are hash chains |
| sequence, issued, valid until | the sequence starts at the issue time, so a rebuilt station still counts up; valid 7 days |
| position | what the soundings carry ([position.md](position.md): `none`, a locator, or lat/lon to the precision set) |
| labels | each label is anycast or group, and may carry a grant (see below) |
| links | each station this one has had a contact with, per transport (Signum on HF, AX.25, rf-ip, the internet, ...): channel, the measured speed, the UTC hours contacts happened or it was heard in (the contact history and the channel chart), the day of the last contact (`ls`) and the link's reliability in percent (`q`). Only proved links: a peer folder or an address book entry alone is not listed. What the [router](routing.md) builds its map from |
| reach (`r`) | how it is reached over the internet ([transports.md](transports.md#getting-through-nat-direct-addresses-and-relays)): `tk` its transport key (X25519, base64: what a relay checks its clients against), `a` the addresses it can be called at directly over the internet (at most 8), `l` the addresses it is called at on a LAN or VPN (HOST:PORT, at most 8, class lan: [LAN links](transports.md#the-map-entry-lan-addresses-in-the-node-record); a station with its key stored connects from them without an address book line), `ro` the address of the relay it offers (it then also holds `@RELAY`), `via` the relays it is registered with (at most 4). A part that does not check is left out, never the whole record |
| post offices | `po`: the [post offices](postoffice.md) it names (primary, backup) and when (`pot`); `pof`: at a post office, what it offers (whom it serves, retention, quota; the service `postoffice`). Mail is redirected only when both records agree |
| services, storage | what it offers (free text, for example `relay`, `internet`, `winlink`; a [gateway](gateways.md) adds `spacewx` and `mail`, with the labels `@SPACEWX` and `@INTERNET`, while its option is on), and free disk space to the nearest power of ten |
| flavor (`fl`) | the network flavor the station speaks (`{"n":"alpha-1"}`), and any format it writes at another version than its flavor's. A record of another flavor is refused, said why and listed (`other_flavor`); the station is not routed to until one side updates ([Compatibility](compatibility.md)). A record without `fl` (before 3.0.0-pre5) speaks `alpha-1` |
| area (`ar`, `bb`) | the station's [area](routing.md#areas-and-the-backbone) (`"ar":"ROCKY"`), and `"bb":1` on a backbone node. Both keys are left out when no area is set, so such a record is byte for byte as before. A record with an area floods only within its area; a backbone node's record goes to every station ([Areas and the active list](#areas-and-the-active-list)) |
| watch plan (`w`) | which modems or transports and frequencies the station sits on at what UTC times of day, and whether it answers calls there: from its active schedule, its external modems and what its operator declares ([The watch plan](#the-watch-plan-modems-and-frequencies-by-time-of-day)). At most 32 entries |
| operation (`kd`) | how the station is operated: letters, any combination of `f` fixed, `p` portable, `m` mobile (`"kd":"fp"`). Left out when not said, so such a record is byte for byte as before; a letter this build does not know is kept and passed on ([below](#fixed-portable-mobile)) |

The format is `SGNR`, format 1. It has three parts:

1. an envelope, as JSON: call, sequence, issued, expires, and the body's hash;
2. the body, as JSON;
3. an Ed25519 signature over the envelope.

Every field is 8-bit clean. Unknown JSON keys are kept and passed on unchanged, so a newer station's record
survives an older one. A whole record is about 400 bytes.

**A renewal is only the envelope** (about 175 bytes): a new sequence number and expiry over the same body hash.
A station reissues its record:

- when something in it changes (labels, links, position, services, the watch plan; a link only when it changes noticeably:
  another hour or speed, reliability by a quarter, the last contact by three days);
- every day otherwise;
- at most once in 10 minutes, unless the change is a key event.

A move (a new position as the soundings send it: a GPS fix, a typed position, a changed precision) is looked at every 30 s
and starts a pass at once, so the record follows as soon as the 10 minutes allow; one held back by the limit is
reissued by the passes that follow (every minute), never left with the old position.

## How records move: summary first

There are two kinds of file in each per-peer folder:

- `.signum/nodes/<ME>.sum` is a **summary**: one line per record held, giving the origin, the sequence and a
  short hash, plus a line for each revocation.
- `.signum/nodes/<ME>/<CALL>.rec` (a whole record), `.ren` (a renewal) or `.rev` (a revocation) are the records
  themselves.

Before each sync, a station compares the peer's summary with what it holds. It writes only the records the peer
lacks or holds an older copy of. It never writes one the peer itself sent. Once the peer's summary shows it has
them, the station deletes those files.

A station that uses [areas](#areas-and-the-active-list) adds a line `+areas` to its summary, then one line
`%HUB SEQ HASH8` for each area summary it holds. A station with no area writes neither, so its summary is as before.

A quiet pair of stations therefore trades two small summaries, which sync sends as deltas. After a renewal they
trade one envelope each.

A peer that writes no summary (hf-sync, an older Signum) gets every record once. After that it gets only this
station's own record.

When a record arrives, the station acts on it before the bundle pass:

- **Newer** (a higher sequence) replaces the copy held. An event `new`, `changed` or `renewed` follows.
- **Older or equal** is ignored.
- **Unsigned, a bad signature, or a body that does not match its hash** is refused. The record is kept in
  `.hf-sync/nodes/bad/` and an event `refused` says why. A refused record is never dropped silently.
- **Issued more than 10 minutes in the future, or valid for more than 400 days**, is refused.
- **A second newer record from the same origin within 5 minutes** waits for a later pass. This is the rate
  limit: one bad station cannot flood the mesh.

**Expiry.** A record past its valid-until date is dropped from routing and labels, and listed as `expired`
(greyed on the map). An event `expired` follows. It is not passed on. After 7 more days it is removed (event
`removed`).

**Clocks.** Which copy of a record is newer is decided by its timestamp (the sequence number is the issue time),
so every station's clock must be close to UTC: well under a minute, and never 10 minutes fast. Run NTP, and NTP
with a GPS off the internet ([Running: why the time matters](running.md#why-the-time-matters-and-how-accurate-it-must-be)).

A [training node](training.md)'s record carries `"net"` (its training network) in the envelope and in the body,
both signed; a station takes in only records of its own network (a real station: those without `net`), and moves
any other to `bad/` with an event saying why. A real record's bytes are unchanged.

## Trust: keys are pinned

(A build with signing. A build without it pins nothing: see the top of this page.)

- **First use.** The first record seen from a call is trusted on first use, and its key is pinned
  (`.hf-sync/nodes/pins.json`).
- **A different key without the old key's signature** is refused. Signum raises a `key_changed` event, shows a
  warning on the Network tab, and lists the record under `refused`. The old record stays in use.
  - A person can accept the new key with `node_trust` (the **Accept this key** button).
  - A record that claims this station's own call under another key is always refused.
- **Rotation** (`node_key`, `action: rotate`): the new record carries the old key and the old key's signature
  over the new one. Every station takes it at once.
  - The node key also signs the station's [bundles](bundles.md#signatures). While its records carry the rotation
    statement (their validity, 7 days by default), the station goes on signing bundles with the **old** key
    (kept as `node.key.old`), so no bundle overtakes the record announcing the new key; then it uses the new one.
  - A station that took the rotation keeps the old key in `pins.json` (`rotated`: key and when) and accepts
    bundles signed with it for `key_grace_days` (30 by default), then refuses them. Keep `key_grace_days` at
    least as long as records are valid.
- **Revocation** (`action: revoke`): the station signs a revocation record with the old key. It is a separate
  file that floods on its own for a year. A new key is made at the same time.
  - Stations that receive the revocation stop trusting the old key: anything signed by it is refused from then
    on, bundles included (no grace period for a revoked key). Until a person accepts the new key, the station's
    bundles are "unknown key" there: delivered marked, and mail for a gateway waits.
  - The new key is treated as a key change. Each station's operator accepts it by hand, because whoever stole
    the old key could also sign a "revocation".
  - The revoked key is kept as `node.key.revoked` beside the new one.

## Labels

A label names a role rather than a station. It is either anycast or group:

- **Anycast** (`@HQ`): any one station that holds it. A bundle goes to the best holder.
- **Group** (`@ALL-NM`): every station that holds it. The source sends a copy to each member. Each member takes
  a message only once, even if two copies reach it. A station that joins the group before the bundle expires
  also gets a copy. The source shows `@ALL-NM: 3 member(s): 2 delivered, 1 on the way`.

A station sets its own labels on the [Network tab](gui.md#network-tab) (**This station → Labels**,
`HQ, ALL-NM (group)`) or with `node_labels_set`.
It holds them and delivers bundles addressed to them.

**Controlled labels.** By default anyone may claim any label. A station can make a label **controlled** with
`node_controlled`, naming its **authorities**. An authority is a call (that station's pinned key counts) or a
base64 public key. A claim to a controlled label then counts only if it carries a **grant**:

- An authority makes a grant with `node_grant` (label, holder's call or key, days).
- The holder adds it with `node_labels_set` (`grants`) or `node_grant_add`.

Control is each station's own setting. Two stations may disagree about who holds `@HQ`.

**Choosing an anycast holder**: the [router](routing.md#the-next-hop) takes the holder with the earliest expected
delivery over the map, not the nearest by hops (a static route for the label still wins). `Bundles::anycast_fn`
stays as one replaceable function: set, it decides instead. With no holder reachable: the label's own static
route, `*`, or hold until the map changes.

A bundle for a call sign with no route works the same way: it goes through a peer that the destination's record
lists as a neighbour.

## Aliases (distribution lists)

An alias (`@NETS`) is a list kept by one station and known to all: its members are call signs, `@labels`, other
`@aliases` and internet addresses. Mail or a message to `@NETS` reaches every member.

- **Who owns it.** The station that publishes it first. Its definition is one small signed file, signed by the
  owner's node key (or by another node of the owner's call: [one call, several nodes](#one-call-several-nodes)).
  Only the owner may change or withdraw it. Each station pins the owner the first time it sees the name, like a
  node key. A definition of the same name by anyone else is refused there with "claimed it first here", listed
  under the Network tab's warning line, and can be accepted by hand (`node_alias_trust`) when a list has really
  changed hands. Two stations that first heard different owners may therefore disagree, as they may about an
  uncontrolled label.
- **Names.** 1-32 of `A-Z 0-9 - _`. `INTERNET`, `SPACEWX` and `RELAY` are reserved for gateways. A station refuses
  to make an alias with the name of a label some station holds. If a name is both (the label claimed later), the
  alias wins wherever it is known and the Network tab marks it "also a label".
- **Expansion happens at the source**, at the moment of sending, recursively: a member `@X` that is an alias
  expands in turn; a group label expands to its holders; an anycast label stays one destination (its best holder).
  Loops are cut (a note says where), depth is at most 6, one definition holds at most 100 members and the
  expansion at most 200 destinations (the rest is dropped with a note). The sender is left out.
- **One bundle for the members, a receipt from each** ([bundles.md](bundles.md#one-bundle-for-many-destinations)):
  a message goes as ONE bundle carrying the members' calls (split only where their routes diverge), mail as one
  bundle per station (a Bcc stays blind), and one mail bundle to `@INTERNET` carries every internet address of the
  expansion.
- **Privacy.** A definition floods to every station, internet addresses included: anyone on the map can read
  them. The GUI says so when one is added, and asks again before publishing.
- **Validity.** 30 days, renewed by the owner every 10 days (a renewal is a small `.aln` file, as for records).
  Withdrawn (`node_alias_delete`): a signed tombstone floods and every station stops using the alias. The name is
  free again after the old definition would have expired, plus the grace period.
- **Files.** `NAME.ali` (whole) and `NAME.aln` (renewal) beside the records in `.signum/nodes/<ME>/`, and an
  `@NAME SEQ HASH8` line in the summary, so aliases ride the same summary-first flood. Each station keeps them in
  `.hf-sync/nodes/aliases/`. A definition is at most 8 KB; one with 3 members is about 350 bytes whole, 190 bytes
  as a renewal.

## One call, several nodes

A call may run more than one node (home and portable, two bands, two sites). Each node needs its own **node
name**: the call with an SSID or a word, `N0GQ`, `N0GQ-2`, `N0GQ-HOME`. Each has its own node key and record, keyed
by that name; the map groups them under the call.

**What happened before** (read from the code, not run): a second station publishing the same call with another key
was refused everywhere as a key change, with a warning, and its traffic was "unknown key". Different SSIDs were
unrelated stations, and nothing was addressed to the bare call.

**Proving they are one operator: the call key.** One more Ed25519 key per call. It is made on the call's first node
(Network tab → **Make call key**, or `node_callkey` `make`), exported (`export`, confirmed: it is a secret) and
imported on each other node by a safe path, never over the air. Every node's record then carries `op`: the call
key and its signature over the node's name and node key. A station checks that signature and pins the call key the
first time it sees one for that call; a different call key later is refused and listed for a person to accept
(`node_trust` with `=CALL`). The node keys stay separate, so each node still rotates its own key; it re-signs with
the call key.

- **Mail to `N0GQ-2`** goes to that node.
- A station run by someone else can hold a call's mail too: a [post office](postoffice.md), with both records agreeing.
- **Mail to the bare `N0GQ`** goes to the call's **mail home**, set on any of its nodes (Network tab → Mail home,
  or `node_home`); the newest setting wins. With no home set, it goes to the nearest node by the router's estimate,
  and any node of the call takes it. A receipt signed by any node of the call counts as the call's.
- A node named exactly the bare call that does not carry a valid `op` stops the grouping (no "nearest of them"),
  so a stranger cannot pull a call's mail away by publishing `N0GQ-9`: without the call key that record is just
  another station.
- Gateways treat the nodes as their call: the mail allow list may name the call, and mail goes out `From:` the call.

Files: `call.key` in the key directory (mode 0600, text `signum-call-key 1`, the call, the seed). `forget` renames it
to `call.key.old`.

## Fixed, portable, mobile

A station can say how it is operated: **fixed** (it stays where it is), **portable** (set up away from home for a while:
field day, a trip, an exercise) and **mobile** (it operates while moving). They are not exclusive: a station can be fixed
and portable (a home station that also goes to the park), or portable and mobile, and so on. Not said is a fourth state,
and the default: nothing is assumed from a missing word.

- **In the record:** `"kd":"fpm"`, the letters of the ones that apply, always in the order f, p, m. Left out when none is
  said, so a record without it is byte for byte as before, and it is not a flavor change (additive; `node_v` stays 1). An
  older build keeps the key and passes the signed bytes on as they came; a letter a newer build adds is kept the same way
  and shown as it is.
- **Set** with `--station-kind fixed,portable` (letters work too: `fp`; `none` says nothing; for the run, never saved; the
  settings file's `station-kind`), the Network tab's **Operation** line in the This station card (three checkboxes, saved
  and the record reissued at once) or the API's `node_kind` (`kind`: `"fixed,portable"` or a list; `none`).
- **Shown** in the Network tab (a small `F`, `P`, `M` tag after the call in the node list, the words in Details), on the
  Soundings map next to the station's call, and in the API: `node_list` gives each node `kind` (the letters) and
  `kind_words`; `kind` at the top (`saved`, `run`, `fixed` when `--station-kind` set it) is this station's own.
- **Use:** information for the person reading the map (a mobile or portable station's position is more likely to be
  old), and **routing**: a small bundle for a portable or mobile station of an area is staged at every backbone node of
  that area and its home, and a large one follows the node it was last seen at
  ([routing.md](routing.md#portable-and-mobile-destinations)).

## Emergency power

A station can say that **emergency power is available**: in a power outage it has a backup source (a battery bank,
solar, a generator) and is likely to be running on it. It does not say the station runs on backup power now, only that
it should still be on the air when the grid is down. In a grid-down situation the other operators use it to decide
which stations to try first.

- **In the record:** the letter `e` among the `kd` letters ([Fixed, portable, mobile](#fixed-portable-mobile)), after
  f, p, m: `"kd":"fe"` is a fixed station with emergency power. Carried in `kd` on purpose: the area summaries and the
  active list copy a station's `kd`, so the flag reaches every station of the network, not only those holding the full
  record; and an older build keeps the unknown letter and passes it on (no flavor change).
- **Set** with `--emergency-power yes|no` (for the run, never saved; the settings file's `emergency-power`), the
  Network tab's **Power** line in the This station card (a checkbox, saved and the record reissued at once), or the
  API's `node_power` (`{"type":"node_power","on":true}`; refused while `--emergency-power` sets it for the run).
- **Shown** as a **lightning mark** after the call and its F/P/M tag on the Soundings map and in the Network tab's node list, as
  "emergency power" in Details, and in the API: `node_list` gives each node `emergency_power` (true/false), and `power`
  at the top (`saved`, `run`, `fixed`) is this station's own.
- **Not used for routing.** It is information for the operator choosing whom to call; routing does not prefer these
  stations on its own.

## The watch plan: modems and frequencies by time of day

A record can say where its station listens and when: on which modem or transport, on which frequency, at what
UTC times of day, on which days, and whether it answers calls there. Other operators see it on the
[Network tab](gui.md#network-tab) and on the map, so they know where to find the station without asking.

The plan is built from three sources, in this order:

1. **What the operator declares.** These are things Signum cannot know, such as a VARA FM modem on its own radio
   on 145,050 kHz all day. They are set on the Network tab (**This station → Watch**, one entry per line), or
   with `node_watch`, or with `--watch` (repeatable; `;` separates entries, so the
   [settings file](options.md#the-settings-file)'s one `watch = ...` line can hold several). A line from `--watch` or the settings file is fixed for the
   run and is not saved; a line set on the tab or through the API is kept in `config.json`.
2. **The external modems** on a radio (`--vara-modem`, `--ardop-modem`, `--scs-modem`, `--kiss-modem`, `--agw`).
   Each is listed all day under its address-book word (`vara-hf`, `vara-fm`, `ardop`, `pactor`, `kiss`, `ax25`),
   with its bandwidth when the modem reports one. The frequency is **0**: it belongs to the modem's own radio, and
   Signum does not know it and does not guess it. To give the frequency, declare the entry yourself.
3. **The active schedule** (only while the scheduler is on). Each `qsy`, `listen` or `sound` entry with a frequency
   counts from its time until the next such entry, with its transport and mode
   ([Schedule](schedule.md#it-feeds-the-network-map)). A `sync` or `probe` with a frequency of its own is an
   excursion and does not count. The plan covers the 7 UTC days from today, so a one-off entry (a date) appears
   only in the week it falls in.

The same entry from two sources is carried once, and the first source wins (yours, before the program's). An
entry from the modems or the schedule says it answers calls only while the station listens for sync calls
(`--sync-listen`, the Sync tab).

**Size.** A record carries at most **32** entries. If the merged plan has more, the last are left out: the
schedule's first, then the modems'. Signum says so once in the log (`the watch plan has N entries; ... are left
out`), and the tab shows how many. Each entry takes about 30 to 70 bytes, so a full plan adds about 2 KB to the
whole record. A renewal is still only the envelope.

**When it changes.** A change reissues the record under the usual rules: at most once in 10 minutes
(`min_interval_s`). A plan set on the tab or with `node_watch` reissues it at once, as labels do.

The text form, as `--watch`, the tab and `node_watch` take it:

```
TRANSPORT KHZ [HH:MM-HH:MM] [DAYS] [mode=MODE[:BW]] [bw=HZ] [listen|nolisten]

vara-fm 145050 00:00-24:00 daily
signum-hf 7102 14:00-16:00 sat,sun mode=PKTUSB:3000
ardop 3585 22:00-06:00 weekdays nolisten
vara-hf 0
```

- `TRANSPORT`: one of the schedule's names (`signum-hf`, `vara-hf`, `vara-fm`, `ardop`, `ax25-1200`,
  `ax25-9600`, `robust-packet`, `tcp`) or an address-book word. Any plain word is taken, so a newer transport
  needs no change of format.
- `KHZ`: the dial frequency in kHz, or 0 for none or not known.
- The times are UTC. The default is `00:00-24:00`. An end before the start runs past midnight and belongs to the
  day it starts.
- `DAYS`: `daily` (the default), weekdays (`mon,wed,fri`, `weekdays`, `weekends`) or one date (`2026-12-24`), as in a
  schedule.
- `mode=`: a Hamlib mode, optionally with the passband in Hz. `bw=` gives the bandwidth on its own.
- `nolisten`: the station is there but does not answer calls (`listen`, the default, says it does).

**In the record** the plan is the body key `w`, a list of objects with short keys. A key at its default value is
left out.

| Key | | Default |
|---|---|---|
| `t` | transport | (required) |
| `f` | frequency, kHz | 0: none, or not known |
| `m` | mode | none |
| `bw` | bandwidth or passband, Hz | none |
| `s`, `e` | start and end, minutes of the UTC day (`e` < `s`: past midnight) | 0, 1440 |
| `d` | days: a number is the weekdays (bit 0 = Sunday, so 62 = Monday to Friday); `"YYYY-MM-DD"` is that date only | daily |
| `l` | `0`: does not answer calls there | answers |
| `o` | where it came from: `m` declared, `x` an external modem, `s` the schedule | |

For example: `"w":[{"t":"vara-fm","f":145050,"o":"m"},{"t":"signum-hf","f":7102,"m":"PKTUSB","bw":3000,"s":840,"e":960,"d":65,"o":"m"}]`.

The plan is ordinary body JSON. It is covered by the body's hash, and so by the signature over the envelope, like
every other field. An older Signum reads a record with `w`, verifies it, and passes it on unchanged, because
unknown keys are kept. A newer station's entry that this build cannot read (a form of `d` it does not know, for
example) is skipped, but the record is kept, and so are unknown keys inside an entry. A record without a plan has
no `w` key, so its bytes are as before.

**Picking a station uses it.** When you pick a station in the Chat or Sync tab, Signum takes the entry of its plan that
holds now (where it answers calls, on a modem this station has), puts that modem first for the calls you start to it
from those tabs and tunes the
radio to the entry's frequency and mode ([Transports: picking a station](transports.md#picking-a-station-its-map-entry)).
So a plan entry with its frequency (`vara-fm 145050`, not `vara-fm 0`) is what lets other stations find you there.

**The router does not use the plan yet.** For bundles and messages it is data for operators and for the map. Using it to
prefer a transport or frequency that is open at the time is left for later ([Routing](routing.md)).

## Areas and the active list

With an [area](routing.md#areas-and-the-backbone) set (`--area`, the Network tab, `node_area`), a record no longer
floods everywhere. It goes only to neighbours of the same area. A **backbone node's record goes to every station**,
whatever its area (since 3.0.0-pre5): every leaf knows every hub, so it has another to try when its own fail. Every
station still hands its own record to each neighbour. A neighbour whose record has not arrived yet (so its area is
not known) gets only records without an area, and backbone nodes' records, until it has. Revocations and aliases
flood everywhere, as before.

**The active list.** It is the one list that crosses every area. Each backbone node issues an **area summary** of
its area: one signed file listing, for each station whose valid record it holds (itself included), the call, when it
was last seen (the record's issue time, to the hour) and its labels (a controlled label only with a grant that
checks there). Nothing more: no links, frequencies, positions or plans.

- Summaries flood to every station whose summary says `+areas`, whatever its area, by the same summary-first
  rule: `<HUB>.ars` beside the records in the peer folder, never back to the peer that sent it. Each station keeps
  the newest summary from each backbone node in `.hf-sync/nodes/areas/`.
- The union of the valid summaries is the active list: per station, its call, its area, when it was last seen and
  which backbone nodes list it. A station seen within `active_hours` (48) is **active**; older entries are shown as
  quiet.
- A summary is reissued when a member or a label changes (at most once in `min_interval_s`) and every day
  otherwise. It is valid `area_valid_days` (3). When it expires its area drops off the list (aged out), with no
  event.
- **The file** (`area` format 1 in the [format registry](compatibility.md)): `SGNS`, the format byte, the kind (1;
  bit 7 set: unsigned), the document's length (u32), the document (JSON), then the Ed25519 signature over
  `signum-area-v1\n` + the document. A build without signing writes it unsigned.
  - The document holds `v`, `c` (the backbone node), `a` (its area), `s`, `i`, `e` (sequence, issued, expires),
    `k` (its node key), `fl` (its flavor), `net` in training, and `m`, the members: `["N0RRR",491234,"HQ +ALL-NM"]`.
    The number is hours since 1970, and a group label is marked `+`. When known, a member goes on with where it was
    last seen and how it is operated: `["N0RRR",491234,"","N0HUB",491230,"pm"]` (the node, its hour, the `kd`
    letters; an older build reads the first three).
  - `x`, the **visitors**: stations of another area (or none) that a station of this area had a contact with in the
    last `active_hours`, where: `["N0MOB","N0HB2",491233,"m"]`. Backbone nodes are left out (their records are on
    every station). The active list takes from both the newest last-seen node per station (`at`, `at_t` in
    `areas_json`), which the follow rule for large bundles uses
    ([routing.md](routing.md#portable-and-mobile-destinations)).
  - Unknown keys are kept in the signed bytes. A summary of 2 stations is about 230 bytes, and each further station
    adds about 20.
- **Taking one in**: the same checks as a record (format, training network, flavor, signature, clock, expiry,
  `--unsigned refuse`). The key must be the one pinned for that backbone node when its record was ever held here.
  Otherwise it must be the key of its earlier summaries (trusted on first use). Where the node's record is held, the
  record must say the same area and that it is a backbone node. A refused summary is an event `refused` with
  `"reason":"area"`, said once per reason and kept in `bad/`. A backbone node's first summary is an `info` line.

## Why one file per node, not one file with deltas

Measured with `alias_test` (52 records, one changed): the whole map is 16,439 bytes; one record is about 340 bytes.

| To carry one change between two stations | n files (summary first) | one map file + delta |
|---|---|---|
| a changed record | 428 B | 397 B |
| a renewal | 514 B | 745 B |
| nothing changed | ~560 B (the summary both ways) | about the same (hashes) |

Over a single link they cost about the same. The n files win on the rest:

- **the summary deduplicates across neighbours**: a station with three peers fetches a record once;
- a delta needs the receiver to hold exactly the sender's base. A lost or different base means the whole 16 KB
  file again, which on HF is minutes;
- each record stays signed by its own node and is checked alone; one bad record cannot spoil the rest;
- each record expires and is replaced on its own.

So aliases are their own small files too.

## Settings and API

`.hf-sync/nodes/config.json` under the sync root:

```json
{"valid_days": 7, "renew_hours": 24, "min_interval_s": 600, "grace_days": 7, "key_grace_days": 30, "share_position": true,
 "services": ["relay"], "controlled": {"HQ": ["N0GQ"]}, "grants": ["..."], "watch": ["vara-fm 145050 00:00-24:00 daily"]}
```

`watch`: the declared [watch plan](#the-watch-plan-modems-and-frequencies-by-time-of-day), one entry per line, as
the tab and `node_watch` set it (a line edited by hand that does not read is left out of the record and kept in
the file).

`area`, `backbone`: this station's [area](routing.md#areas-and-the-backbone) and whether it is a backbone node (as
the Network tab and `node_area` set them; `--area` and `--backbone` win for the run). `active_hours` (48): seen
within this long counts as active on the active list. `area_valid_days` (3): how long this station's area summary is
valid, at a backbone node.

`grace_days`: how long an expired record is still listed. `key_grace_days`: how long a rotated-away key still
verifies bundles.

The labels themselves live with the bundles (`.hf-sync/bundles/config.json`, `labels` and `groups`).
`share_position: false` keeps the position out of the record even when soundings carry one.

| WebSocket request | Fields | |
|---|---|---|
| `node_list` | | a `sync` event `nodes`: `me`, `key`, `config`, `nodes`, `refused`, `revocations`, `labels`, `calls` (a call with several nodes: `members`, `home`, `note`), `op_refused`, `operator`, `call_key`, `home`, `watch` (this station's plan by source: `declared`, `fixed` (from `--watch`), `modems`, `schedule`, then `carried` (what the record says), `dropped`, `max`), `aliases` (`list`, `refused`; each alias with `name`, `owner`, `node`, `state`, `members`, `desc`, `expanded`, `notes`, `expires`, `raw_env`, `raw_body`), `areas` (this station's `area`, `backbone`, `saved_area`, `saved_backbone`, `fixed` (from `--area`/`--backbone`), `backbone_nodes` (of its area, on the map), `note` (one backbone node or none: information only), `active_hours`, `summaries` (each `by`, `area`, `seq`, `issued`, `expires`, `members`, `bytes`, `from`, `valid`) and `active` (the active list: each `call`, `area`, `seen`, `active`, `labels` (a group marked `+`), `by`, `record` (its record is held here too))), `compat` (this station's network flavor, policy and every format's version) and `other_flavor` (stations whose records were refused for their flavor: `call`, `flavor`, `mine`, `why`, `from`, `seq`, `t`; [compatibility](compatibility.md)). Each node has `call`, `base`, `op_call`, `op_proven`, `raw_env`, `raw_body`, `state` (valid, expired, revoked, other_flavor), `seq`, `issued`, `expires`, `from`, `age`, `key`, `trust` (own, tofu, rotated, manual), `pos`, `labels`, `links` (each with `peer`, `transport`, `bps`, `hours`, `last`, `q`, `rf`), `services`, `store`, `watch` (each entry with `transport`, `khz`, `mode`, `bw`, `from`, `to` (UTC `HH:MM`), `days`, `listen`, `now` (it holds at the time of the list), `source` (`declared`, `modem`, `schedule`) and `text`), `bytes`, `area` and `backbone` (what its record says), `flavor` (what its record names), `flavor_said` (false: it names none, an older build) and `flavor_note` (why a newer record of it was refused). Each label lists its `holders` and whether it is a `group` |
| `node_labels_set` | `labels`, `groups` (lists), optionally `services`, `grants` | the labels this station holds; the record is reissued at once |
| `node_trust` | `call` | accept a refused (changed) key by hand |
| `node_grant` | `label`, `call` or `key`, `days`, `group` | as an authority: make a grant (answered with `grant`) |
| `node_grant_add` | `grant` | add a grant for a label this station holds |
| `node_services` | `services` | |
| `node_controlled` | `label`, `authorities` (empty: uncontrolled) | |
| `node_key` | `action` (`rotate`, `revoke`), `why`, `confirm: true` | |
| `node_position` | `share` | the position in our record or not |
| `node_watch` | `watch` (a list of lines, as `--watch` takes them; `[]` = none) | the declared watch plan; a line that does not read refuses the whole request, naming it; the record is reissued at once |
| `node_kind` | `kind` (`"fixed,portable"`, a list of words, or `none`) | how this station is operated ([fixed, portable, mobile](#fixed-portable-mobile)); saved, the record is reissued at once (`--station-kind` still wins for the run) |
| `node_area` | `area` (a name, or empty / `none`), `backbone` (bool) | this station's [area](routing.md#areas-and-the-backbone) and whether it is a backbone node; saved, the record is reissued at once (`--area` / `--backbone` still win for the run) |
| `node_alias_set` | `name`, `members` (list), `desc` | make or change one of our aliases; published at once |
| `node_alias_delete` | `name` | withdraw it (a signed tombstone) |
| `node_alias_trust` | `name` | accept another owner's definition refused as "claimed it first here" |
| `node_home` | `home` (one of the call's nodes, or empty) | the call's mail home |
| `node_callkey` | `action` (`make`, `import` with `key`, `export` and `forget` with `confirm: true`) | the call key; `export` answers with `call_key` |
| `po_status`, `po_set`, `po_mailboxes`, `po_collect` | | [post offices](postoffice.md#settings-and-api): a mail home run by someone else |

Each request is answered with `node_result` (`ok`, `error`) and then `nodes`.

**Events** go to the `sync` stream as `node` (`event`, `call`, `detail`). Every one except `issued` and
`renewed` also goes to `--on-event` / `--mqtt` as `node <event> <call> <detail>` and to the station log. The
events are `new`, `changed`, `expired`, `removed`, `refused`, `key_changed`, `rotated`, `revoked` and `trusted`.

Alias events use the call `@NAME`: `new`, `changed`, `renewed`, `deleted`, `expired`, `removed`, `refused`, `trusted`, `issued`. `call_key` when this node
makes, takes or forgets the call key.

**In the GUI**: the [Network tab](gui.md#network-tab) shows every node and alias and edits what this station owns.
The Soundings map still draws stations known only from their record, as purple squares (grey when expired).

## Not yet

- **Group copies** are made only at the source. A relay passes each copy on like any bundle.
- **Speed by hour** is not in the record. A link carries the heard-hours mask from the channel chart and one
  measured speed.
- **First contact** with a Signum peer sends every record once, before its summary is known.
- **Areas** are one level deep: areas and a backbone ([Areas and the backbone](routing.md#areas-and-the-backbone)),
  with no summaries of summaries.
