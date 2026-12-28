# Example: a daily bulletin to every member

A club, an ARES group or a net wants the same short text at every member's station every day: the net schedule,
a meeting notice, the space-weather outlook. With Signum's network nobody has to be on the air at the same time
for it: **one station drops the bulletin into its outbox for a group label, and the [bundles](bundles.md) carry a
copy to every member**, station to station, while the scheduled [syncs](sync.md) run. The newest bulletin
replaces the older one everywhere.

`examples/bulletins/bulletin.py` (installed as `/usr/share/signum/examples/bulletins/bulletin.py`) does the
sending end: on its own timer (or `--once`) it takes the day's text from a file, a folder of dated files, or NOAA's
public space-weather text products, puts a short header on it and hands it to Signum. Python 3.7 or later,
standard library only. It needs the full suite (`signum-all` or `signum-comms`, not `signum-modem`, which has no network).

## The parts

```
CLUBSTN (has the bulletin, perhaps internet)              members N0AAA, N0BBB, ...
  bulletin.py, daily 13:00 UTC                              hold the group label @ALL-CLUB
  -> SYNC/N0AAA/to/@ALL-CLUB/bulletin-club.txt              the bulletin arrives in
  Signum: one copy per member of @ALL-CLUB  --- syncs --->  SYNC/inbox/files/CLUBSTN/bulletin-club.txt
```

`SYNC` is each station's sync root (`--sync-dir`, by default `~/.local/state/signum/sync`).

## 1. The label: group, not anycast

A label names a role instead of a station ([Labels](nodes.md#labels)). There are two kinds, and a bulletin needs
the second:

- **Anycast** (`@HQ`, `@EOC`): **any one** station holding it. A bundle goes to the single best holder, the one
  with the earliest expected delivery. Right for "whoever is net control today", wrong for a bulletin: only one
  member would get it.
- **Group** (`@ALL-CLUB`): **every** station holding it. The sending station makes one copy per member (the status
  reads `@ALL-CLUB: 3 member(s): 2 delivered, 1 on the way`), each member takes it once even if two copies reach
  it, and a station that joins the group before the bulletin expires still gets one.

Each member joins the group on its **Network** tab (**This station → Labels**, `ALL-CLUB (group)`), or with the
API's `node_labels_set` (`{"type":"node_labels_set","labels":[],"groups":["ALL-CLUB"]}`). The membership travels
in the station's node record, so the sending station learns it with the syncs; a member it has not heard of yet
gets its copy once its record arrives. Anyone may claim an uncontrolled label; a club that wants only its members
in the group makes it controlled ([Labels](nodes.md#labels), `node_controlled` and grants).

## 2. The bulletin, at the sending station

```
bulletin.py --to @ALL-CLUB --from ~/club/bulletins --peer N0AAA
```

| Source | |
|---|---|
| `--from FILE` | a text file the club keeps up to date: sent when its text changed since the last bulletin |
| `--from DIR` | a folder of dated files the club writes (`bulletin-2026-12-22.txt`, `20261222.txt`): the one with today's local date is sent, once; none today, nothing is sent |
| `--swpc PRODUCT` | a station with internet: one of NOAA SWPC's public text products from `services.swpc.noaa.gov` (no key): `3-day-forecast` (the default, about 1.9 kB), `wwv` (the WWV geophysical alert, about 0.5 kB), `discussion`, `27-day-outlook`. SWPC's `#` boilerplate lines are left out |

It runs until stopped and sends at `--at` (UTC, comma-separated; default `13:00`, 06:00 in Colorado in winter), or
once with `--once`. The last text sent is remembered (`--state`), so an unchanged file is not sent again
(`--force` sends it anyway). A bulletin over `--max-bytes` (4000) is refused: every member pays its airtime.

Each bulletin gets a short header:

```
BULLETIN CLUB for @ALL-CLUB from CLUBSTN
Issued 2026-12-22 20:51Z, superseded by the next bulletin
Source: bulletin-2026-12-22.txt
----------------------------------------
```

### Priority and expiry: two ways to hand it over

**`--via outbox`** (the default). The file is written to the outbox of a sync folder,
`SYNC/PEER/to/@ALL-CLUB/bulletin-club.txt` (`--sync-root`, `--peer`: any station this one syncs with; the folder
only holds the outbox, the router picks the way), under a hidden name first and renamed, so Signum never takes half
a file. Within a minute Signum moves it to `SYNC/sent/at-ALL-CLUB/` and sends it ([Sending
something](bundles.md#sending-something)); `bulletin-club.txt.signum-status` beside it shows each member's copy.

- **Priority:** a dropped file takes its class from the folder's `.signum-priority` ([Priority](sync.md#priority-what-goes-first)).
  The script adds `to/@ALL-CLUB/* = 5` there if no line names that folder yet, so bulletins go at **class 5,
  bulk**, behind every message, form report and file of the normal class 4.
- **Expiry:** the line the script adds carries `--expire` too (`to/@ALL-CLUB/* = 5 expire=1440m`, 24 h by default;
  [Bundles: Expiry](bundles.md#expiry)): after that every copy still on its way is deleted, and the sender is told. A
  line already there is left as it is (edit it to change the lifetime; `renew=1d` suits a daily bulletin: each copy
  expires after 20.6 h and the next replaces it). Also keeping a member from getting stale bulletins is the **name**: it is always `bulletin-NAME.txt`, so a newer bulletin **replaces** an older one still queued
  anywhere, the destination delivers only the newest, and each member's copy in
  `SYNC/inbox/files/CLUBSTN/bulletin-club.txt` is replaced in place (no ` (2)` copies).

**`--via api`**. The bulletin goes as a message through Signum's WebSocket API (`bundle_send`, `--api HOST:PORT`,
Signum's `--ws`, default `127.0.0.1:8770`; `--api-auth USER:PASS` with `--ws-auth`) with a **real lifetime**,
`--expire` hours (default 24), and the class (5). When it ends, every copy still on its way is deleted, so it is
never delivered late; the header says `valid until`. It arrives in each member's Messages tab and as
`SYNC/inbox/messages/CLUBSTN/msg-....txt`. Messages are not replaced by the next one: each day's is a new message.

Use the outbox for a "current bulletin" file that members read in place, the API for a new message each time.

To keep it running, a systemd user unit (as for the [weather station](example-weather-station.md)):

```ini
# ~/.config/systemd/user/club-bulletin.service
[Unit]
Description=daily club bulletin through Signum
[Service]
ExecStart=/usr/share/signum/examples/bulletins/bulletin.py --to @ALL-CLUB --from %h/club/bulletins --peer N0AAA --sender CLUBSTN
Restart=on-failure
[Install]
WantedBy=default.target
```

## 3. What it costs

A bulletin goes once **per member**: ten members, ten copies, each with its own receipt, though copies for members
behind the same neighbour share that neighbour's syncs. A 400-byte club notice is cheap; the 1.9 kB SWPC 3-day
forecast to twenty members is about 40 kB of bulk traffic a day across the network. Keep bulletins short (`wwv`
instead of `3-day-forecast`), and see [What a small bundle costs on the air](bundles.md#what-a-small-bundle-costs-on-the-air).

Signum also has its own **space-weather gateway** (`--gw-spacewx`, [Gateways](gateways.md#space-weather---gw-spacewx)):
compact structured data that stations show on their own pages, no receipts. Use that for space weather between
Signums; this example is for free text a club writes, or for SWPC's text as people read it.

## Trying it without radios

`signum-training start --dir ~/bt --nodes 3` (a chain TRN1-TRN2-TRN3, [Training mode](training.md)); make TRN2 and
TRN3 members (`node_labels_set` on their API ports 8801 and 8802, `groups: ["ALL-CLUB"]`), wait a minute for
their records, then at TRN1:

```
bulletin.py --to @ALL-CLUB --from ~/club --sync-root ~/bt/TRN1/state/signum/sync --peer TRN2 --once
bulletin.py --to @ALL-CLUB --swpc wwv --via api --api 127.0.0.1:8800 --name swpc --once
```

Both appear at TRN2 and TRN3 within a minute (`inbox/files/TRN1/bulletin-club.txt`,
`inbox/messages/TRN1/`), TRN3's through TRN2. Over a real modem link the same works on `signum-loopback-default`
([Running](running.md#two-signums-on-one-machine)): the bulletin goes with the next sync between the two.
