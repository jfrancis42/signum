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
- No per-region summaries yet: every station keeps the whole map (n records); fine up to a few hundred stations.

## The next hop

In this order:

1. the destination is this station: delivered;
2. a **static route** for the destination (Messages list, `bundle_route`): it always wins, the operator's
   override;
3. a [post office](postoffice.md): the destination's (both records agree), or this station's own as its smart host
   for what it makes. The router then picks the way to the office (of two, the one it expects first); at the office
   itself, the user's mailbox. A bundle with the fallback's *direct* flag skips this step;
4. the router: the first hop of the earliest expected path, never through a station already on the bundle's
   path (no loops) and within its hop limit;
5. a `"*"` static route, as a last resort;
6. else held, with the reason, until the map changes or the bundle expires.

Every station decides again with its own view when it has the bundle; the source does not fix the route.

**Size.** An RF hop whose transfer at its speed would take longer than the airtime limit (10 min) is not used for
that bundle; files bigger than one transfer are chunked by the bundle layer before routing.

**Labels.** An anycast label (`@HQ`) is routed to the holder with the earliest expected delivery, not the
nearest by hops: a holder one hop away that is heard only at night loses to one two hops away over links met
every hour. `Bundles::anycast_fn` stays as the hook for another policy. Group labels are copied at the source,
then each copy is routed like any bundle.

## The internet: an accelerator, never the only link

- A bundle of class 0 to 4 never goes over the internet: small and urgent traffic stays on RF, which works when
  the internet does not.
- A **bulk** bundle (class 5 or more; `internet_min_class` in the bundle config) may use an internet link as a
  head start, but **only if an RF path to the same destination exists** in the RF-only graph. The internet speeds
  up what RF could carry; it never joins two parts of the mesh by itself.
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
