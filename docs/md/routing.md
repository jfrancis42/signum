# Routing: which station a bundle goes to next

A [bundle](bundles.md) goes from station to station until it reaches its destination. At every station the
**router** (`src/sync/route.hpp`) picks the next one. Nobody picks a transport: the router weighs every link it
knows (Signum on HF, AX.25, VARA FM, an amateur IP mesh, the internet) by how soon it is likely to deliver.

The network this is built for is slow and comes and goes: a link may be up for an hour a day, a station may be
off for a week, news of a change takes days to cross the mesh. So the router does not look for the shortest path
but for the **earliest expected delivery**, it never relies on a route being current, and it never lets the
internet be what holds the mesh together.

## What the router knows

**The map.** Every valid, unexpired [node record](nodes.md) it holds (pinned or first-use trusted; never an
expired, revoked or refused one, and never a station whose newer record was refused for its network flavor:
[Compatibility](compatibility.md)) lists that station's links: the neighbour, the transport, the measured speed,
the UTC hours contacts happened in, the day of the last contact and how reliable the link has been. To that the
router adds this station's own links, measured here:

- the **contact history** (`.hf-sync/<PEER>/contacts.json`): every sync session, on any transport and whichever
  side called, notes the transport, the bytes, the seconds, the hour and whether it ended normally;
- the transport hub's statistics (calls, failures, speed per transport);
- the sync's measured speed per peer, the [LQA chart](sounding.md) (hours a peer was heard on the air);
- the address book (a way the operator says a station is reached, with nothing proved yet);
- this station's [schedule](schedule.md) of syncs with each peer.

Records also carry each station's [watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)
(which transports and frequencies it listens on, and when). **The router does not use it yet**: it is data for
operators and the map. Using it to prefer a transport or frequency that is open at the time is left for later,
because a link that has been proved (above) says more than a station's own plan.

A record lists only links that had a contact, a measured speed or a sounding: a station never advertises an RF
link it has not had. Records change only when a link changes noticeably (another hour, another speed, reliability
by a quarter, the last contact by three days), so the daily renewal stays the 175-byte envelope.

**Who passes bundles on.** Only a station with a valid record (a Signum node) is used in the middle of a path.
A station with no record (an hf-sync station, an older Signum) can be a destination but never a relay: it would
not pass the bundle on.

**Two graphs.** The full graph, and the **RF-only** graph (every transport but the internet and plain TCP). Its
connected parts are the **islands**: stations in another island can be reached only through the internet, or not
at all.

## The cost: expected delivery time

For each hop: wait for the next contact with that neighbour, then the transfer at the link's speed (plus a setup
time per transport: 5 s on TCP, 30 s on AX.25 or VARA FM, 90 s on HF). The next contact comes from the link's
contact likelihood hour by hour:

- 0.9 in a UTC hour the link has had contacts in, 0.03 in other hours; 0.5 in any hour when no hour pattern is
  known;
- times the link's reliability (the share of calls that connected, times the share of syncs that ended normally,
  each counted against four successes and one failure: one good contact makes a working link, a few failures
  pull it down, many decide it);
- times its **freshness**: 1 when heard within a day, then halving every 3 days; after 21 days of silence the
  link is gone;
- on this station's own links, each scheduled sync with the peer counts as a contact with the link's
  reliability.

The hop's contact time is the time by which a contact is more likely than not (the median), over a 7-day
horizon. The search is a time-dependent shortest path: the arrival at each station is the start time of the next
hop, so a link that meets at 03 UTC is worth its window only if the bundle gets there before 03 UTC.

The search is a **hop-bounded Bellman-Ford** over arrival times (layers of up to the bundle's remaining hop limit),
exact because the contact time never decreases with the start time (a later start never arrives earlier). It runs
in hops × links per destination, small for a mesh of hundreds of stations.

**Simplifications** (and why they are enough here):

- Hour granularity: contacts are planned and logged by the hour; finer would be noise.
- Each hop's contact time is a median, not a distribution: chaining distributions along a path would be more
  exact, but the windows are coarse and the estimate is recomputed at every station with fresher data.
- Another station's schedule is not known (only its hours of past contacts, from its record); this station's own
  schedule is used for its own links.
- Without areas every station keeps the whole map (n records), which is fine up to a few hundred stations. A
  larger mesh splits into areas joined by a backbone ([Areas and the backbone](#areas-and-the-backbone)).

## The next hop

In this order:

1. the destination is this station: delivered;
2. a **static route** for the destination (Messages list, `bundle_route`): it always wins, the operator's
   override;
3. a [post office](postoffice.md): the destination's (both records agree), or this station's own as its smart host
   for what it makes. The router then picks the way to the office (of two, the one it expects first); at the office
   itself, the user's mailbox. A bundle with the fallback's *direct* flag skips this step;
4. the router: the first hop of the earliest expected path, never through a station already on the bundle's
   path (no loops) and within its hop limit. A destination in another area goes toward a backbone node
   ([Areas and the backbone](#areas-and-the-backbone));
5. a `"*"` static route, as a last resort;
6. else held, with the reason, until the map changes or the bundle expires.

Every station decides again with its own view when it has the bundle; the source does not fix the route.

**Size.** An RF hop whose transfer at its speed would take longer than the airtime limit (10 min) is not used for
that bundle; files bigger than one transfer are chunked by the bundle layer before routing.

**Labels.** An anycast label (`@HQ`) is routed to the holder with the earliest expected delivery, not the
nearest by hops: a holder one hop away that is heard only at night loses to one two hops away over links met
every hour. `Bundles::anycast_fn` stays as the hook for another policy. Group labels are copied at the source,
then each copy is routed like any bundle.

## LAN links are part of the mesh

The **mesh** is every RF link (Signum's own modem, AX.25, KISS, VARA, ARDOP, PACTOR, `rf-ip`) **and every LAN link**
(owner, 2026-12-27): a TCP link of class `lan`, the operator's own network or a VPN he counts as his
([Signum instances over a LAN, WAN or VPN](transports.md#signum-instances-over-a-lan-wan-or-vpn)). A LAN link may be
the only link between two parts of the mesh, carries every class, and is priced like any link (a prior of 200 kB/s
and 5 s to set up until it is measured; no airtime limit, which is for radio). The public internet keeps the rule
below. Where the two ends of one TCP link disagree (one says `lan`, the other `internet`), the link is taken as the
internet. Records that say a link's transport is `lan` are read by an older build as not RF: it does not route over
them (the safe side).

Example (the owner's): N0AAA has only 1200 baud packet, N0CCC only HF; N0BBB-1 (packet) and N0BBB-2 (HF) are one
operator's two nodes on one LAN. N0AAA's route table shows `N0CCC by N0BBB-1: N0BBB-1 kiss -> N0BBB-2 lan -> N0CCC
signum`, of class rf (the mesh), with no address book entry for N0CCC anywhere; each node takes custody in turn and
the receipt returns the same way. N0BBB-1 passes a bundle for N0BBB-2 on within seconds by itself (the LAN sync);
the RF hops go with their next sync.

## Areas and the backbone

The idea is OSPF's area 0 (owner, 2026-12-27). A leaf only needs to know the way to the backbone. The backbone
carries a bundle to the nearest backbone node of the destination's area, and that area's own records take it the
rest of the way. So a leaf does not need a map entry for every other leaf.

**Nothing changes without an area.** With no area set (the default), a record carries no `ar` key and the summary no
`+areas` line, so both are byte for byte as before. Every record floods everywhere and the router is as described
above. Small meshes need nothing.

**Setting it up.**

- Each station may name its **area**: `--area ROCKY`, the settings file's `area = ROCKY`, the Network tab's **This
  station → Area**, or `node_area`. A name is 1-16 of `A-Z 0-9 - _`, and `none` means no area.
- A **backbone node** is a station of an area that also joins the backbone (`--backbone on`, `backbone = on`, the
  tab's **backbone node** box). It is typically an HF hub. It stays a member of its own area, like an OSPF area
  border router.
- `--area` and `--backbone` are fixed for the run and win over the saved setting. Without them, the tab's setting
  (`.hf-sync/nodes/config.json`, `area`, `backbone`) is used.

**What floods where.**

- **A record with an area** (all of its detail: links, watch plan, position, labels, post offices) goes only to
  neighbours of the same area. A backbone node's record also goes to the other backbone nodes. A leaf therefore
  never holds the records of another area's stations, not even those of its backbone nodes.
  - The exception is a direct neighbour: every station hands its own record to every neighbour, because that is
    how the neighbour learns its area.
  - A neighbour whose own record has not arrived yet gets only records without an area, plus ours. The rest
    follow at the next pass, once its area is known.
- **The active list** is the one master list (owner: "the only master list that needs to be shipped around").
  Each backbone node publishes a small signed **area summary** of its area. For each station whose valid record it
  holds, the summary gives the call, when the station was last seen (its record's issue time, to the hour) and its
  labels. It carries no transports, frequencies or schedules.
  - The summaries flood to every station that uses areas, in every area, through the same summary-first flood as
    records (a station's summary says `+areas`).
  - Together they are the active list: per station, its call, its area and when it was last seen.
  - A summary is reissued when a member or a label changes (at most once in 10 minutes) and every day otherwise,
    and it is valid 3 days. When a backbone node goes quiet, its area drops off the list everywhere 3 days later.
  - A station on the list is **active** when it was seen within 48 hours (`active_hours`). That allows a day for
    the station's own daily renewal and a day for the summary's.
  - Each entry is about 20 bytes, plus its labels.

**Routing with areas.** For a destination this station holds no record of (a call or a label), the router looks up
its area on the active list:

1. In this station's own area, or not on the active list at all: as before. With no record the bundle is held
   ("not on the network map").
2. **At a leaf**, a destination in another area goes to the **nearest reachable backbone node of the leaf's own
   area**. The router uses the earliest-delivery search above, over the area's records. The bundle says so:
   `TESTB2 is in area B: through backbone node TESTHA of area A (there in about 2 min)`.
3. **At a backbone node**, it goes over the backbone records to the nearest backbone node of the destination's
   area: `over the backbone to area B's backbone node TESTHB`.
4. **In the destination's area**, that area's records hold the destination, and the router works exactly as
   without areas.

A destination this station *does* hold a record of (its own area, a direct neighbour, or, at a backbone node,
another backbone node) is routed directly as before. The path vector and the hop limit still apply on every
station, so areas cannot make a loop.

Past the backbone node, the rest of the way is in another area's records. The source therefore has **no estimate**
of the delivery itself. It waits for the receipt as it does with no router (twice `expected_s`, 12 hours, then
doubling), not twice the time to the backbone node.

**One backbone node is enough.** A leaf whose area has exactly **one** reachable backbone node works fully: nothing
is refused and nothing nags. Some stations will only ever reach one, because of where they are, their licence or
their equipment (owner, 2026-12-27). Two or more are a recommendation only. The Network tab's Area line and
`node_list` → `areas.note` say, as information, when this station's area has one backbone node ("a second one, where
one can be reached, would be an alternate") or none yet. With two or more, the router simply takes the one it
expects to deliver first, and the other is the alternate.

**Labels across areas (the decision).** Each backbone node puts the **labels** of its area's stations in its area
summary: the anycast and group names, with any controlled label only if its grant checks there. So `@HQ`,
`@INTERNET` or `@RELAY` held in area B is found from area A through the active list.

- For an **anycast** label (`@HQ`), a holder whose record is held here (this area) is preferred. Only when none of
  those is reachable does the bundle go toward the backbone, to the nearest backbone node of a holder's area. At
  the holder's own area it is routed to the holder as before.
- A **group** label (`@ALL-NM`) still expands at the source, to every holder in every area. Each copy is routed as a
  call.
- Why the active list and not the backbone alone: a leaf must know that a label exists somewhere before it sends
  anything. Routing every unknown label to the backbone "to see" would send bundles for typing errors over HF. The
  labels cost a few bytes per holder in a file that floods anyway.
- **Controlled labels**: a remote holder's grant is checked by the backbone node that summarised it, under that
  node's own settings. As without areas, control is each station's own setting, and two stations may disagree.

**LAN links and the internet.** The rules do not change at any level. A LAN link is part of the mesh: inside an area,
on the way to a backbone node, and between backbone nodes (two hubs on one operator's LAN are a backbone link). The
public internet is only ever an accelerator for bulk files, and never the only link, on the backbone too.

**What it saves.** A leaf holds its own area's records (each about 400 bytes, more with a watch plan) and the active
list (about 20 bytes a station). A mesh of 10 areas of 50 stations costs a leaf about 50 records plus 500 list
entries, about 30 KB, where the flat mesh costs 500 records, about 200 KB and more on every renewal.

**Not covered (yet).**

- The backbone must be **connected by itself**, as OSPF's area 0 must. Backbone records cross only between backbone
  nodes, or inside the area of the node that issued them. Two backbone nodes joined only through another area's
  leaves do not learn of each other.
- **Post offices** and **mail homes** (a call with several nodes) are decided where the destination's record is
  held: in its own area. A bundle for a station in another area goes there first.
- In a build that **signs**, a bundle from another area arrives as "unknown key" (delivered, marked), because the
  destination holds no record of the source. The release packages do not sign by default. Carrying each station's
  key in the active list (44 bytes each) is a possible addition.
- A station without an area neither uses nor carries the active list. A mixed mesh therefore works only where the
  areas' stations are joined to one another, not only through stations with no area.
- An older Signum (before areas) treats a record with an area as any record and floods it everywhere. It does not
  read area summaries, and none are sent to it.

## The internet: an accelerator, never the only link

- A bundle of class 0 to 4 never goes over the internet: small and urgent traffic stays on RF, which works when
  the internet does not.
- A **bulk** bundle (class 5 or more; `internet_min_class` in the bundle config) may use an internet link as a
  head start, but **only if a mesh path (RF or LAN) to the same destination exists**. The internet speeds
  up what the mesh could carry; it never joins two parts of the mesh by itself.
- A destination reached only through the internet is **held** ("reachable only through the internet") and shown
  as such, unless the sender explicitly allowed it: `bundle_send` with `"internet_ok": true` (the header carries
  `"inet":true` along the whole path).

## When a hop does not take it

The bundle layer resends a bundle that the next hop has not taken custody of (or, at the source, that has had no
receipt) after **twice the router's expected time** for that hop (or for the delivery and the receipt back), at
least `resend_min_s` (10 min) and at most `resend_max_s` (7 days), doubling at each resend. The next hop that did
not take it in time is avoided for that bundle while another way exists. With no estimate (no router), it is
twice `expected_s` as before.

A queued bundle also moves when the map changes and another next hop is now clearly better (expected in under
0.8 of the remaining time): two nearly equal routes do not take turns. The path vector and the hop limit stay, so
even a map that changes for days never makes a loop or a flood: a bundle never visits a station twice, and each
station holds one copy.

## What you see

- **Messages list**: under each bundle on its way, the route and when it is expected
  (`route TESTB → TESTD · expected in 40 min`); a click asks the router why (`route_explain`, in the sync log).
  Above the list, a note when some stations are reachable only through the internet, or not at all.
- The bundle's status detail says it too: `queued for TESTB (goes with the next sync with TESTB); route TESTB
  rf-ip -> TESTD rf-ip, expected at TESTD in about 40 min`.
- A `route` event when a destination becomes reachable, internet-only or unreachable (in the sync log and the
  station log, and as the `--on-event` / MQTT event `route <event> <destination> <detail>`).

## API

| WebSocket request | Fields | Answer (`sync` event) |
|---|---|---|
| `route_table` | | `route_table`: `me`, `t`, `routes`: per destination `dst`, `hop`, `eta`, `eta_s`, `class` (`rf`, `internet_only`, `unreachable`), `path`, `why`, and `bulk` (`hop`, `eta_s`, `path`) where a bulk file would take the internet as a head start |
| `route_partitions` | | `route_partitions`: `islands` (the RF-only graph's parts), `split`, `internet_only`, `unreachable`, `note` (one line for the operator) |
| `route_explain` | `id` | `route_explain`: the bundle's `hop`, `route`, `eta_s`, `hop_eta_s`, `internet`, `tried`, and `now` (what the router would choose at this moment, and why) |

Event `route`: `event` (`reachable`, `internet_only`, `unreachable`), `dst`, `was`, `detail`.

Settings (`.hf-sync/bundles/config.json`): `resend_min_s`, `resend_max_s`, `internet_min_class`; static routes as
before ([bundles.md](bundles.md#settings-and-api)).

## Credits

The contact likelihood that rises with each contact and decays with silence is the idea of PRoPHET (Lindgren,
Doria, Schelén; RFC 6693); routing on expected contact times over a time-varying graph is the idea of contact
graph routing (Burleigh, the DTN work behind RFC 9171). Both are ideas only: nothing was copied, and neither
protocol's messages are used. Signum's routing travels as files in sync folders (node records), so the sync
stays wire-compatible with hf-sync.
