# Post offices: an optional central mail host

A **post office** is a station that holds mail for other stations until they collect it. A station that uses one
never needs a path to the stations it writes to, or that write to it: it only ever talks to its post office. It is
optional. A network without post offices routes [bundles](bundles.md) station to station as before.

In a build without signing (the default and the release packages; [Signing](signing.md)) the offer, the
naming and the mail are all unsigned: the "both sides must say so" rule below still holds, but each side's word
is its unsigned record, so a post office is as trustworthy as the records it is named in. A signing build
checks both records' signatures.

It extends the call's [mail home](nodes.md#one-call-several-nodes), which is always one of the call's own nodes, to a
station run by someone else. Because someone else runs it, **both sides must say so** before any mail is redirected.

## Roles

- **The post office** offers the service in its signed [node record](nodes.md): whom it serves (anyone who names
  it, or listed calls, node ids and `@labels`), how long it keeps what is not collected (the **retention**, 30 days
  by default) and how much it holds per user (the **quota**, 10 MB by default). Its record lists the service
  `postoffice`.
- **A user** names one post office, or two (a **primary** and a **backup**), in its own record.

**Mail is redirected only when both records say so**: the user's record names the office, and the office's record
serves the user (it is open to anyone who names it, or it lists the user's call, node id or one of its labels). So:

- a stranger cannot pull your mail to a station it runs: your own signed record has to name it;
- a post office cannot claim users: listing a call does nothing until that station names the office.

A station checks this from the records it holds, as it checks everything on the map. Until both records have reached
it, mail for the user goes the ordinary way.

For a call with several nodes, the setting of its mail home's node counts for the bare call (else the newest setting
among its nodes); each node id can name its own post office for mail sent to that node.

## Setting it up

**On the post office:** Network tab → **This station → Offer one**: tick **this station is a post office**; either
tick **for anyone who names it**, or list who it serves (`N0AAA, N0BBB-2, @CREW`); set the retention in days and the
quota in MB a user (0: no limit); **Save**. Or `po_set` with `offer`. Its next record says so at once.

**On each user's station:** Network tab → **This station → Post office**: the primary, optionally a backup; **Set**.
Or `po_set` with `offices`. The line under it says whether the office is in use (both records seen), and why not.

**Collecting.** Mail waits at the post office until the user's station syncs with it, over whatever link that is.
- **Collect now** (the button, or `po_collect`) calls the primary, else the backup.
- **On a schedule**: a [scheduler](schedule.md) `sync` entry with the post office as `peer`, for instance daily at
  07:00 and 19:00 UTC: `{"days": "daily", "at": "07:00", "action": "sync", "peer": "HQ-1"}` and the same at 19:00.
  Nothing new is needed: a sync with the office is the collection.
- **The post office can call its users**, the same way, from its own schedule.

## How mail flows

**Inbound.** Mail for `N0XYZ`, whose record names post office `HQ-1`, is routed to `HQ-1`, not to `N0XYZ`. Every
station on the way decides this from its own copy of the map (it is a routing decision, like any other next hop), so
the sender needs a route to the post office only. With two post offices it goes to whichever the router expects to
deliver to first.

At the post office the bundle goes into **N0XYZ's mailbox**: it stays in the store, and its copy is queued in
N0XYZ's own sync folder there (`<sync root>/N0XYZ/.signum/out/HQ-1/`), so the next sync with N0XYZ carries it, and a
sync cut short resumes it, like any other file. It is handed to N0XYZ and to no one else; it is not sent again
another way while it waits.

**Outbound: the smart host.** A station with a post office sends everything it makes through its post office (on by
default when one is set; **send all mail through it**, `po_set` `smarthost`). The station never routes anything
itself: the post office does. Receipts are the exception: they go the way the router finds (which, for a source with a
post office of its own, is that office), so a receipt never waits at an office that has no way to its destination.

**Two receipts.** The sender sees both:

| Status at the sender | When |
|---|---|
| `mailbox`: *held at HQ-1 for N0XYZ (verified): delivered when N0XYZ collects it (kept 30 days)* | the post office took custody. The sender stops sending it again: the office has it |
| `delivered`: *delivered (verified) at N0XYZ* | N0XYZ's own receipt, as for any bundle |

"verified" on the first one means the receipt is signed by a station the sender's map shows as a post office of the
destination.

**Custody and retention.** The post office keeps each message until the user's node takes it (custody: it deleted the
handed file, as at every hop) or the retention runs out. Then the copy is deleted, and the sender gets
**undeliverable: not collected in 30 days (held at HQ-1 for N0XYZ)**, a failed receipt. The bundle's own lifetime
still applies on top ([expiry](bundles.md#how-it-works)).

**Quota.** A mailbox holds at most the quota (every bundle waiting for that user counts, receipts included). A bundle
that would go over it is refused: *undeliverable: N0XYZ's mailbox at HQ-1 is full*, and the sender is told.

**What waits for you.** At every pass a post office writes a small note into each user's folder,
`.signum/po/HQ-1.json` (count, bytes, the oldest), so after any sync with it, even one cut short, the user's station
shows *HQ-1 holds 3 for you* on the Network tab (`po_status`, `held_for_me`).

## Not a single point of failure

A central host is exactly what the mesh is meant to survive without, so:

**A backup post office.** A user may name two. The office that takes a message in copies it to the other one: it
writes the copy into the other office's sync folder, so ordinary sync between the two carries it (the two offices
must sync with each other, over any link). The copy is marked as such (it sends no `held` receipt and makes no copy
of its own). The user collects from whichever office it reaches. The office it collects from tells the other one
(`collected`, a receipt entry), which deletes its copy. If the user takes the same message from both, its station
takes it once (bundles are taken once by id) and sends its receipt again; the second office takes the custody as
collection.

Each office applies its own retention to the copy it holds; only the office that took the message in first tells the
sender it was not collected.

**Fallback to a direct route.** If no word has come from the post office (neither its custody nor its `held` receipt)
within **24 hours** of sending, and a direct route to the recipient exists, the sender's station sends the message
directly (**route directly after N h with no word from it**, `po_set` `fallback` and `fallback_h`; on by default).
The bundle then carries a flag that tells every station on the way to route it to the recipient itself, not to its
post office. Turn the fallback off where policy requires everything to pass through the office: the bundle then waits
for the office until it expires.

## Costs and limits

- Every message crosses the post office's link twice, so its airtime is the network's bottleneck. A post office on HF
  can serve tens of users, not hundreds; give it the best antenna, and a VHF/packet or internet side where possible.
  The quota and the ordinary airtime limits apply.
- The post office can read everything it holds. On amateur links that is true of every hop anyway (nothing is
  encrypted). For commercial use, mail would be sealed to the recipient's key end to end so that a post office stores
  opaque blobs; nothing in the format stands in the way (below), but it is **not built yet**.
- A post office with an internet connection is a natural [mail gateway](gateways.md) too, but the two roles stay
  separate settings.

## On the wire

Nothing new is a frame of its own; every addition is 8-bit clean and versioned.

- **The user's record** (body, signed): `"po": ["HQ-1", "HQ-2"]`, `"pot"`: when it was set.
- **The post office's record** (body, signed): `"pof": {"on": 1, "o": 0|1 (open), "d": days, "q": bytes a user,
  "u": [calls, node ids, @labels]}`, and the service `postoffice`. A station that does not know these keys keeps them
  and passes them on, as for any key.
- **Receipt entries**: two more status names in the existing "another status" slot (status code 2, then the name):
  `held` (the office took custody; to the source) and `collected` (the user took it from one office; to the other
  office). An older station reads them as statuses it does not know.
- **The bundle header**: tag 9 in format 2 (`"po"` in format 1), one byte of flags: 1 *direct* (the fallback: route
  to the destination itself), 2 *replica* (a copy between a user's two post offices). It is **not signed**: like the
  path, it changes on the way, and setting it only changes where a bundle goes, never what it says or who sent it.
  It costs 3 bytes when set, nothing otherwise.

## Settings and API

`.hf-sync/nodes/config.json` (what goes in the record): `"post_offices": ["HQ-1","HQ-2"]`, `"post_offices_t"`, and
`"post_office": {"on": 1, "o": 0, "d": 30, "q": 10000000, "u": ["N0AAA"]}`.
`.hf-sync/bundles/config.json` (what this station does): `"po_smarthost": true`, `"po_fallback": true`,
`"po_fallback_h": 24`.

| WebSocket request | Fields | |
|---|---|---|
| `po_status` | | a `sync` event `po` (below) |
| `po_set` | any of: `offices` (0-2 node ids, primary first; `[]` = none), `smarthost`, `fallback`, `fallback_h` (0.1-720), `offer` {`on`, `open`, `users`, `days` (1-365), `quota_mb` (0 = no limit)} | answered by `node_result`, then `po` and `nodes` |
| `po_mailboxes` | | the same `po` event (its `mail.mailboxes`) |
| `po_collect` | | a sync with this station's post office now (the primary, else the backup); answered by a `result` |

The `po` event: `me`; `node`: `named` (the offices this station names), `offices` (those in use: both sides),
`note` (why a named office is not used), `offer` (`on`, `open`, `users`, `days`, `quota`), `users` (at a post office:
the stations that name it and that it serves); `mail`: `smarthost`, `fallback`, `fallback_h`, `mailboxes` (at a post
office, one per user: `user`, `n`, `bytes`, `oldest`, `items` with `id`, `src`, `type`, `name`, `size`, `since`,
`status`, `detail`, `replica`, `rep`, `rep_st`), `via` (bundles this station sent that are on their way through a
post office), `held_for_me` (`po`, `n`, `bytes`, `oldest`: what each office said waits there, as of the last sync).

A bundle's record (`bundle_list`, the `bundle` event) carries `po` (the office it was sent toward) and, at a post
office, `mbox`, `mbox_t`, `replica`, `rep`, `rep_st`. The node list (`node_list`) shows each record's `po`, `pof`
and, for a user, `po_ok` and `po_note`, and this station's `post_office` (as `po_status`'s `node`).

## Not yet

- **Sealed mail** for commercial use (opaque to the post office): later. The header and receipts are ready for it.
- **A network default** post office (a `@POSTOFFICE` label the user picks without naming a station) is not built:
  a user names its office.
- The two offices of a user must **sync with each other directly** for the copy to pass; a copy is not routed
  through other stations.
- The router's table (`route_table`) shows routes to the stations themselves, not the redirect; a bundle's status and
  `msg_preview` (`po`) show it.
