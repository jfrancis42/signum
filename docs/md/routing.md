# Routing: which station a bundle goes to next

A [bundle](bundles.md) goes from station to station until it reaches its destination. At every station the
**router** (`src/sync/route.hpp`) picks the next one. Nobody picks a transport: the router weighs every link it
knows (Signum on HF, AX.25, VARA FM, an amateur IP mesh, the internet) by how soon it is likely to deliver.

The network this is built for is slow and comes and goes: a link may be up for an hour a day, a station may be
off for a week, news of a change takes days to cross the mesh. So the router does not look for the shortest path
but for the **earliest expected delivery**, it never relies on a route being current, and it never lets the
internet be what holds the mesh together.

The user's side of this is one line: N0AAA-1 addresses a file to N0QQQ and gets a receipt when it arrives. He
does not know, and never says, that it went over 2 m packet to a hub, over 80 m to another hub and over packet
again, or that the second night it went the long way round because 80 m was closed. The stations work that out,
again at every hop, from what each has measured.

Routing carries bundles: messages, mail, files, forms, records and receipts. **Chat is not routed**: it is for two
stations linked directly to each other ([Chat](chat.md)); chat across store-and-forward links may come later but
does not work today.

![Signum mesh: three HF hubs over a USA map, each with VHF/UHF packet leaf nodes](../images/mesh-usa.png)

*Three HF hubs (backbone nodes), each with VHF/UHF packet leaves; N0BBB-1 and N0BBB-2 are one operator's two
nodes on a LAN. The orange path is the example below: N0AAA-1 to N0QQQ. Fictional calls and sites.*

## The idea: OSPF, adapted for links that come and go

The design borrows its shape from OSPF, the link-state routing protocol of IP networks, and changes nearly every
number and several mechanisms, because OSPF assumes links that are up all the time and answer in milliseconds,
and an HF mesh has links that exist for an hour a night and answer in minutes.

What is the same: every station describes its own links in one record; the records flood to every station that
needs them; each station holds the same map and computes its own routes from it; each station decides the next
hop for itself, with nothing fixed by the source; and a large network is split into areas joined by a backbone,
area 0, so that most stations need to know only their own area and the way to the backbone.

| OSPF | Signum | Why it differs |
|---|---|---|
| **Hello packets** every 10 s; a neighbour is dead after 40 s of silence | No hellos. A neighbour is known from real contacts: every sync session on any transport notes the transport, bytes, seconds, UTC hour and whether it ended well (the contact history), and every call that failed counts against the link. A link's weight halves every 3 days of silence and the link is gone after 21 days | a link that meets once a night is healthy, not dead; airtime is too dear to spend on keep-alives |
| **Link-state advertisement (LSA)**, refreshed every 30 min, aged out after 60 | The [node record](nodes.md) (the map entry): key, position, labels, services, links with their hours, speed, reliability and last contact; signed when signing is on. Valid 7 days, renewed daily by a 175-byte envelope; reissued only when a link changes noticeably | a whole record costs real airtime on a slow link; the renewal must stay tiny |
| **Reliable flooding** with database descriptions and acknowledgements, in seconds | Records ride on the syncs that happen anyway, **summary first**: the two stations swap a one-line-per-record summary and send only what the other lacks. A change crosses the mesh one sync per hop: hours to days | there is no separate control channel; flooding uses the same contacts as traffic |
| **Shortest path first** (Dijkstra) over fixed costs | A hop-bounded **earliest-arrival** search (time-dependent Bellman-Ford) over *expected contact times*: for each link, when the next contact is more likely than not, given the hours it has met in, its reliability and its freshness; then the transfer time at its measured speed | the cost of a link depends on the time of day the bundle reaches it: a link that meets at 03 UTC is worth nothing to a bundle that arrives at 04 |
| **Areas and area 0**; area border routers summarise their areas into the backbone | **Areas and the backbone** (`--area`, `--backbone`): records flood inside their area, backbone nodes' records to every station; each backbone node publishes a small **area summary** (call, last seen, labels), and all of them together are the **active list** every station holds | the same reason as OSPF's: a leaf need not hold every other leaf's record ([below](#areas-and-the-backbone)) |
| **Designated router** on a broadcast segment | not used: every link is between two stations, even on a shared packet channel | a sync is a two-station session |
| **Packets forwarded** at once; a lost packet is the sender's problem | **Store-and-forward with custody**: each hop keeps the bundle on disk until the next one has taken it, and the source keeps its copy until the destination's **receipt** comes back (routed back like any bundle) | a hop may wait days for its next contact; nothing may be lost meanwhile |
| A consistent database prevents loops | Each bundle carries its path and a hop limit (8 by default): it never visits a station twice, and each station holds one copy | maps on two stations can differ for days |
| (no counterpart) | **The internet is only an accelerator**: it may speed up a bulk file where a radio or LAN path exists too, and never joins two parts of the mesh alone ([below](#the-internet-an-accelerator-never-the-only-link)) | the mesh must work on the day the internet does not |

So "the network" is not a fixed set of paths. It is each station's current estimate of which contacts will happen
when, rebuilt every time it learns something: a contact that worked or failed, a record from another station, a
station that went quiet.

## A worked example over time

This walks the diagram's example path. **The calls, the hours and the times are an illustration, not a
measurement**; the rules each step follows are the ones described on this page, with the section named.

**The set-up.** Three areas, one per hub: `COLO` (hub N0AAA, leaves N0AAA-1, N0ADA, N0AEB, N0AFC), `MIDW` (hub
N0BBB, leaves N0BEF, N0BDE, and N0BBB-1 / N0BBB-2 on one LAN) and `SE` (hub N0CCC, leaves N0QQQ, N0CDG, N0CFJ,
N0CEH). Each hub runs `--area NAME --backbone on`, each leaf `--area NAME`. The leaves sync with their hub over
packet every 30 minutes by [schedule](schedule.md). The hubs' HF contacts, as their records show them:

| Link | Band | UTC hours it has had contacts in |
|---|---|---|
| N0AAA - N0CCC | 80 m | 02-05 |
| N0AAA - N0BBB | 40 m | 15-17 |
| N0BBB - N0CCC | 80 m | 04-06 |

**Monday 14:10, the message is written.** N0AAA-1 drops `report.txt` in `to/N0QQQ/`. N0AAA-1 holds no record of
N0QQQ (it is in another area), but the active list says N0QQQ is in `SE`, seen 5 hours ago. So the leaf sends it to
the nearest reachable backbone node of its own area, N0AAA; the Messages list says *N0QQQ is in area SE: through
backbone node N0AAA of area COLO (there in about 20 min)* ([Routing with areas](#areas-and-the-backbone)).

**Monday 14:30, the first hop.** The scheduled packet sync carries the bundle to N0AAA, which stores it and takes
custody; N0AAA-1's copy waits for the receipt ([When a hop does not take it](#when-a-hop-does-not-take-it)).

**At N0AAA, the backbone decision.** N0AAA holds the backbone records of N0BBB and N0CCC and the `SE` summary,
and searches for the earliest arrival at N0CCC, `SE`'s backbone node:

- direct: wait for the 80 m window, contact likely by 02 UTC Tuesday, then the transfer (90 s setup on HF plus
  the bytes at the link's speed): **about 02:05 Tuesday**;
- through N0BBB: 40 m at 15 UTC Monday, then N0BBB's 80 m window at 04 UTC: **about 04:05 Tuesday**.

The direct path wins. The bundle's status: *queued for N0CCC (goes with the next sync with N0CCC); route N0CCC
signum, expected at N0CCC in about 12 h* ([The cost](#the-cost-expected-delivery-time)).

**Tuesday 02:00, the band is closed.** A geomagnetic storm: N0AAA's scheduled 80 m calls to N0CCC fail all night.
Nothing is lost: the bundle stays at N0AAA. Each failed call counts in N0AAA's transport statistics, and the
link's reliability (counted against four successes and one failure) starts to fall.

**Tuesday about 13:30, the resend timer.** The hop has had twice its expected time (about 23 hours) without N0CCC
taking the bundle, so N0AAA avoids N0CCC as the next hop *for this bundle* while another way exists. The search now
finds the way through N0BBB: 40 m at 15 UTC, then 80 m to N0CCC at 04 UTC.

**Tuesday 15:20, the reroute.** The 40 m sync carries the bundle to N0BBB, which takes custody and makes its own
decision: N0BBB holds N0CCC's backbone record and its own measured 80 m link, and queues the bundle for 04 UTC.

**Wednesday 04:10 and 04:40, delivered.** N0BBB passes it to N0CCC on 80 m; N0CCC holds N0QQQ's record (same
area) and routes it as without areas; the next packet sync delivers it. N0QQQ sends a receipt, routed back like any
bundle (here N0QQQ - N0CCC - N0AAA in the 02-05 window of the next night, if 80 m is open again; otherwise
through N0BBB). When it reaches N0AAA-1, the status says *delivered* with the time it arrived, and N0AAA-1 drops
its copy.

**A link appears.** On Wednesday, N0BBB and N0CCC add a 20 m schedule at 18 UTC. After its first contacts N0BBB's
record changes (a new hour on a link is a noticeable change) and goes out at N0BBB's next syncs: to N0AAA, a
backbone neighbour, at the 15 UTC contact on Thursday. From then N0AAA's search has a third choice, through N0BBB
the same evening, and takes it whenever it arrives earlier. Nobody configured a route.

**A station goes away.** On Friday N0CCC loses power for ten days. Bundles already on their way stay in custody
where they are (at N0AAA or N0BBB), resent on a doubling timer of at most 7 days, until they reach N0CCC or expire,
and the source is told either way. Meanwhile the map forgets N0CCC step by step:

- its links to N0AAA and N0BBB lose half their weight every 3 days of silence (after the first day);
- its own record, no longer renewed, expires 7 days after its last renewal and is dropped from routing;
- its `SE` area summary, valid 3 days, lapses, and `SE`'s stations drop off the active list everywhere. A new
  message from N0AAA-1 to N0QQQ is then **held** at N0AAA-1 ("not on the network map") rather than sent over HF
  toward a hub that is not there.

Had `SE` a second backbone node (say N0CFJ, also on HF), its summary would keep `SE` on the active list and the
router would simply take the backbone node it expects to deliver first. One backbone node per area works; two give
an alternate ([One backbone node is enough](#areas-and-the-backbone)).

**N0CCC comes back.** Its first syncs renew its record (a new sequence number) and reissue `SE`'s summary; its
neighbours' contact histories show the links working again. The records flood out one sync per hop, so within a
day or so (the next 40 m and 80 m windows) every hub routes to `SE` again, and the bundles held in custody move on
with the next contacts. Held messages at the leaves move once the active list shows `SE` again.

**What N0AAA-1 saw** through all of this: *queued*, *custody* (taken by N0AAA), and *delivered* with a time, or an
expiry notice if the deadline passed first. The route, the reroute and the outage were the network's business;
the Messages list showed the route and the expected time at each moment for anyone who looked
([What you see](#what-you-see)).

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

## Which links make the mesh

Three kinds of link, three rules, the same at every level (inside an area, on the way to the backbone, between
backbone nodes):

- **RF links** (Signum's own modem, AX.25, KISS, VARA-protocol modems, ARDOP, PACTOR, `rf-ip`) are the mesh.
- **LAN links** (TCP inside the operator's own network or VPN) are part of the mesh too, and may join two parts of
  it (one operator's packet box and HF box on one LAN, say).
- **The public internet** is never part of the mesh. It may speed up a bulk file along a path the mesh could
  carry, and carries nothing else unless the sender explicitly allows it, so the mesh still works on the day the
  internet does not.

### LAN links are part of the mesh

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

### The internet: an accelerator, never the only link

- A bundle of class 0 to 4 never goes over the internet: small and urgent traffic stays on the mesh (RF or LAN),
  which works when the internet does not.
- A **bulk** bundle (class 5 or more; `internet_min_class` in the bundle config) may use an internet link as a
  head start, but **only if a mesh path (RF or LAN) to the same destination exists**. The internet speeds
  up what the mesh could carry; it never joins two parts of the mesh by itself.
- A destination reached only through the internet is **held** ("reachable only through the internet") and shown
  as such, unless the sender explicitly allowed it: `bundle_send` with `"internet_ok": true` (the header carries
  `"inet":true` along the whole path).

## Areas and the backbone

Areas change which records a station holds, not which links count: the rules above apply unchanged inside every
area and on the backbone.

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
  neighbours of the same area. **A backbone node's record goes to every station**, whatever its area (owner,
  2026-12-28: every leaf knows every hub, so it has another to try when its own fail). A leaf therefore holds its
  own area's records and every backbone node's, never the records of another area's leaves.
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

- The backbone must be **connected by itself**, as OSPF's area 0 must. Backbone records reach every station, but
  the routes between areas run over backbone links only: two backbone nodes joined only through another area's
  leaves know of each other and still carry nothing between them.
- **Post offices** and **mail homes** (a call with several nodes) are decided where the destination's record is
  held: in its own area. A bundle for a station in another area goes there first.
- With **signing switched on**, a bundle from another area arrives as "unknown key" (delivered, marked), because the
  destination holds no record of the source. Signing is off by default in every build. Carrying each station's
  key in the active list (44 bytes each) is a possible addition.
- A station without an area neither uses nor carries the active list. A mixed mesh therefore works only where the
  areas' stations are joined to one another, not only through stations with no area.
- An older Signum (before areas) treats a record with an area as any record and floods it everywhere. It does not
  read area summaries, and none are sent to it.

## One bundle for many destinations

A bundle for a set of destinations is routed destination by destination at every station: the router picks each
one's next hop as for a bundle to it alone, and the destinations that share a next hop go as one copy. It is split
only where the routes diverge, so a message for 20 stations behind one backbone link crosses that link once
([bundles.md](bundles.md#one-bundle-for-many-destinations)). Routing itself is unchanged: the split is the router's
answer, asked once per destination.

**Files go toward their destinations' usual nodes, never to every backbone node.** The router chooses one next hop
per destination, as it does for every bundle (this has always been so; it is stated here because the staging rule
below is the only exception). What floods is the map: node records, aliases and area summaries.

## Portable and mobile destinations

A station whose record says it is portable or mobile (`kd` contains `p` or `m`: [nodes.md](nodes.md#fixed-portable-mobile))
may turn up at any node of its area, not at the one it usually syncs with. Two rules follow.

- **Small bundles are staged.** A bundle for such a station of at most `stage_kb` (config.json of the bundle layer,
  default 32 kB; 0: never), one chunk, that asks for a receipt, is staged by the first backbone node of the
  destination's area it reaches (the last on the way in from another area, or the first of a station inside it). It
  makes one copy for every backbone node of that area and one for the destination's home (its mail home, else its
  first post office): each copy is routed to its staging station and waits there ("staged here for N0MOB ...: handed
  over when N0MOB syncs with N0HB2"). The first one the station syncs with hands it over; the destination's receipt
  goes to the source ("delivered at N0HB2; staged copies at N0HB1, N0HOME withdrawn"), and a **taken** notice (a
  receipt entry with the status `taken`) goes to every other staging station, which deletes its copy ("withdrawn").
  A copy still on its way when the notice arrives is dropped on arrival. Staged copies expire with the bundle. The
  source is told where it is staged (a receipt entry `staged`, not final: "staged at N0HB1, N0HB2, N0HOME (mobile
  destination N0MOB)"). Staging costs one copy per staging station, which is why it is only for small bundles.
- **Large bundles follow the station.** A bigger bundle, or any bundle for a portable or mobile station with no area,
  goes toward the node the station was **last seen at**, when this station does not sync with it directly. The last
  sighting is the newest of: this station's own contact with it, the links of the records held here (each to the
  day), and the active list, where each backbone node's summary says where each member and each visitor (a station of
  another area that one of its stations had a contact with) was last seen. The route says it: "following N0MOB
  (mobile): last seen at N0HB2 ...". At that node the bundle is routed as usual; there the station is usually a
  direct neighbour.
- **No area: no staging.** In a mesh without areas there is no area to stage in, so only the follow rule applies,
  when a sighting is known. Everything else is unchanged.

Not covered: the follow rule takes a large bundle away from a post office that holds a mailbox for a mobile station
(the bundle goes toward its last-seen node instead of waiting to be collected); a station that has never been seen
anywhere is routed as before. A staged copy is handed over when the station has a folder at the staging node
(it synced there once); a station that syncs with a node for the very first time gets it at the second sync there
if the staging pass ran before its folder existed.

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
