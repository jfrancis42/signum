# Transports: how a sync or a chat reaches the other station

**The modem is invisible.** The goal (owner, 2026-12-27): all modes, all encryption and all features work over
every modem, so an operator can swap modems for his preference, or for whatever works best with his equipment,
location and circumstances, with **no change in what he can do**, provided he has one or more peers to connect to.
The modem is a property of a link, chosen per link by the station, not a feature limit. Signum's own P1-P3 and
GQTor, a VARA-protocol modem, ardopcf, a KISS TNC, Dire Wolf, an SCS PACTOR modem and TCP all carry the same sync,
chat, keyboard link, messages, mail, forms, routing and encryption; [What works over every modem, and what does
not yet](#what-works-over-every-modem-and-what-does-not-yet) lists the few exceptions and why.

File sync ([Sync](sync.md)) and chat ([Chat](chat.md)) used to have one way to reach a station: Signum's own radio
link. They now have several, and **Signum picks which one**: from the station's map entry for the time of day when you
pick it in the Chat or Sync tab, else from the ways it is known to be reached. The Sync tab shows which transport
carried a sync ("syncing with N0XYZ over TCP, encrypted (host:7390)"), the Chat tab which one carries a chat
("linked with N0XYZ via window 8, 256 B frames (N0XYZ via 127.0.0.1:28100)"). One setting overrides the choice for
every outgoing link ([Forcing a modem](#forcing-a-modem---use-modem)), and for one station you can name the modem and
frequency yourself ([Picking a station](#picking-a-station-its-map-entry)).

| Transport | What it is | On the wire |
|---|---|---|
| `signum` | Signum's own HF link (PACTOR / GQTor), as before | unchanged: the same frames, the same timing |
| `internet` | TCP to a host or address on the internet or a LAN (a link of class `lan` is part of the mesh: [Signum instances over a LAN, WAN or VPN](#signum-instances-over-a-lan-wan-or-vpn)) | a Noise session: **encrypted**, both ends prove their key |
| `rf-ip` | TCP over an amateur IP mesh (AREDN, HamWAN): amateur RF | the same handshake in **verify** mode: both ends prove their key, the data is **in clear**, each record carries a tag |
| `ax25` | connected-mode AX.25 packet through [Dire Wolf](https://github.com/wb2osz/direwolf)'s AGW port, 1200 or 9600 baud | plain AX.25 I-frames; Dire Wolf does the retries, the window and PTT |
| `vara-fm`, `vara-hf` | an external modem that speaks VARA's host protocol: **VARA FM** or **VARA HF** (its own program, licensed by its author), or XARA, wrol-xara, Mercury, Data2G, Aether, Ion HF, VardeFM ([VARA-protocol modems](#vara-protocol-modems)), driven through its TCP ports | the modem's own protocol; Signum only sends it the sync stream |
| `ardop` | an external **ARDOP** modem, [ardopcf](https://github.com/pflarue/ardop), driven through its TCP ports | the modem's own ARDOP ARQ; Signum only sends it the sync stream |
| `pactor` | an external **SCS PACTOR modem** (PTC-II, PTC-IIex, PTC-IIusb, PTC-IIIusb, P4dragon DR-7400/DR-7800) on a serial port, driven in CRC host mode | the modem's own PACTOR ARQ link; Signum only sends it the sync stream |
| `kiss` | a **KISS modem**: [modem73](#kiss-modems-modem73-dire-wolf-kiss-tncs), Dire Wolf's KISS port, a hardware KISS TNC (Kantronics, ...), over TCP or a serial port | AX.25 UI frames carrying **Signum's own ARQ link** (the modem moves single frames, with no connection and no retries); both ends must be Signum |

The sync protocol is the same on all of them (wire-compatible with `hf-sync`): a sync interrupted on one
transport resumes on any other. The chat protocol is the same on all of them too (wire-compatible with
`hf-tools/chat`, [Chat](chat.md)): a chat and a sync can share one link of any transport, as they share the radio link.

## Which transport is used

The choice is made in this order, for each station:

1. **Your own modem and frequency** for that station, when you set one (the Chat or Sync tab's **Use my own modem and
   frequency**, below). It wins over everything else, for the calls you start from those tabs.
2. **`--use-modem`**, when it forces a modem ([Forcing a modem](#forcing-a-modem---use-modem)).
3. **The station's map entry** for now, when you picked it in the Chat or Sync tab (below): its modem first for the
   calls you start from those tabs, then the ranking when that modem is not set up here or does not connect.
4. **The ranking** of the ways to it (the address book and the measurements, below).

Steps 1 and 3 count only for **Call** in the Chat tab and **Call & sync** in the Sync tab (the API's `chat_call` and
`sync_call`). Everything else Signum calls by itself (scheduled syncs, the automatic LAN syncs, bundles passed on,
probes) and Link Control's Connect go by steps 2 and 4 only.

### Picking a station: its map entry

When you pick a destination in the **Chat** tab or the **Sync** tab (type its call, or click a conversation or a
folder), Signum looks up that station's [watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)
in its node record (its map entry) for the current UTC time and day. It keeps the entries where the station answers
calls whose transport this station has a modem for (Signum's own modem, a VARA-protocol modem, ardopcf, a KISS modem,
Dire Wolf's AGW port, an SCS modem, TCP), and takes the best one: the one the ranking below puts first for that
station, else the first in the plan. Then, at once:

- **That modem goes first for the calls you start to that station from the Chat and Sync tabs** (**Call**, **Call &
  sync**), for this station only and only until the entry's time span ends. The global `--use-modem` setting is not
  changed. When the span has ended, the next Call looks at the plan again. **When that modem is not set up here or its
  call does not connect, the call falls back to the usual ranking** and the tab says so ("TESTB's map entry says KISS,
  it did not connect (...): calling over Signum's own modem instead"). **Nothing else is steered by a pick**: scheduled
  syncs, the automatic LAN syncs, bundles passed on, probes and Link Control's Connect keep the router's usual choice,
  and the automatic LAN sync with that station goes on as before.
- **The radio is tuned to the entry's frequency** (and its mode, when the entry gives one) through the scheduler's
  rigctld (`--sched-rig`, by default `--rig-freq`'s: [Schedule](schedule.md#options)), the same path a schedule's
  frequency changes take. This is rig control only: nothing is keyed and nothing goes on the air until you press Call.
  The radio is tuned only when it is under Signum's rig control, no link is up or being set up, nothing is being sent,
  no sync runs and no schedule entry runs. **A link already up is never retuned.** An entry without a frequency, or on
  TCP, leaves the radio where it is.
- **The tab says what was done**, next to the station:

  | | |
  |---|---|
  | `TESTB listens now on VARA FM, 145050 kHz (map entry, 14:00-22:00 UTC): radio tuned (rigctld reads 145050 kHz)` | chosen and tuned |
  | `...: the modem's radio is not under Signum's control (...), tune it to 145050 kHz yourself` | no rigctld, or `--dest-tune` says not this modem |
  | `...: a link, a transmission or a sync is in progress: the radio is not retuned` | busy |
  | `TESTB's map entry lists nothing for now: Signum will use the usual route` | the plan has no entry for now (or none where it answers calls) |
  | `TESTB listens now on ARDOP, 7102 kHz (...): ARDOP is not set up here: the call goes over KISS (127.0.0.1:8001) instead` | no modem here for it: the usual ranking's first |
  | `no map entry for TESTB: Signum will use the usual route` | no record of the station is held |

  With nothing chosen, everything is as before.

**Which radio is tuned.** Signum has one rigctld for frequency changes. For its own modem that is its radio. An external
modem is taken to be on that same radio (the shared-radio case the scheduler uses too) when a rigctld is set: Signum
cannot tell whether a VARA FM or a Dire Wolf sits on the same radio or on one of its own. When an external modem has a
radio of its own, start with **`--dest-tune own`** (only Signum's own modem's radio is tuned; for the others the tab says
"tune it yourself") or **`--dest-tune off`** (the modem is still chosen, the radio is never tuned). The default is `all`.

**`--use-modem` wins over the map entry.** With a modem forced, the map entry's choice is made only among the entries on
that modem; when there is none, the tab says so ("Modem (--use-modem kiss, Configure tab) wins over the map entry: the
call goes over KISS ... and the radio is not tuned").

**The scheduler.** A tune from picking a station is your own act: it is done even while the scheduler is on (not while one
of its entries runs), and the scheduler is not paused. The tab says when the scheduler moves the radio again ("the
scheduler is on: it moves the radio again at its next entry (16:00 UTC)"). An entry due while the radio is being tuned
waits the second or two it takes.

**A Call right after a pick** (typing a call and pressing Call at once) waits for the radio to be tuned, then is placed
("calling TESTB once the radio is tuned for it"); if the tuning fails, it is not placed, and the tab says why.

**Use my own modem and frequency.** The toggle next to the station opens a modem list (Signum's own modem and each
modem this station has, by name: `KISS 127.0.0.1:8001`), a kHz field and an optional mode (`PKTUSB`, `FM`,
`USB:2400`). **Use** applies it: the Chat and Sync tab calls to that station go over that modem only, and the radio is
tuned to that frequency (as above; kHz empty or 0 leaves it where it is). **It does not fall back**: when that modem is
not set up or its call does not connect, the call fails and says why (you chose it). It wins over the map entry and
over `--use-modem`, for that station only. It holds for this run (Signum does not save it) until you untick the toggle, which goes back to the map
entry. Picking the station again tunes to your own frequency again. To chat on a frequency and modem the map entry does
not list, this is the way.

The WebSocket API's `dest_select`, `dest_manual` and `dest_state` are the same (src/web/README.md "Destination: modem and
frequency").

### The ranking

The address book (below) lists the ways each station can be reached. When a sync is called, Signum ranks them:

- **score = throughput × reliability.** Throughput is the last measured rate with that station over that
  transport (bytes moved / seconds linked); before anything is measured, a prior: TCP 200 kB/s, AX.25 9600
  700 B/s, 1200 90 B/s, VARA FM 800 B/s, VARA HF 300 B/s, ARDOP 15-130 B/s by bandwidth (the last three are guesses: see [VARA](#vara-protocol-modems), [ARDOP](#ardop-ardopcf)), a KISS modem its `rate=` (150 B/s unless given), the radio link 150 B/s. Reliability is (calls that connected + 1) / (calls + 2)
  × (syncs that ended normally + 1) / (syncs + 2), so a transport that keeps failing sinks below a slower one that
  works, and one failure does not bury a fast one.
- The radio link is always a candidate. If the address book does not list it for the station, it is tried
  **after** every listed transport until it has been measured with that station (the address book is how the
  operator says where a station is; once there are numbers, the numbers decide).
- A call that does not connect falls back to the next transport at once. A refusal (an unknown or a changed
  key) falls back too and is reported in the Sync log, so the reason is seen.
- The measurements are kept in `~/.local/state/signum/transport-stats` across restarts.

An incoming sync on any transport is answered the same way as one on the radio link (Listen for sync calls on; for a chat, Listen for chat calls),
one sync at a time: a call that comes in while a sync is running, on any transport, is not answered.

A **chat** call (the Chat tab's Call & chat) is chosen exactly the same way, by the same ranking, with the same
fallback (chat is always a direct link between the two stations, never relayed through a third: [Chat](chat.md)): when the best way to the station is another transport, the chat goes over it; when it is Signum's radio
link, the chat calls on the radio link as it always did (nothing about P1-P3 or GQTor changes). An incoming chat on
any transport is answered when Listen for chat calls is on (`--chat-listen`, default on), as on the radio link. The
other transports carry one link at a time, shared by the chat and the sync: a chat started while a sync's link is
up (or a sync while a chat's is) goes over that link, and the link ends when neither has a session on it. A link that
comes in and carries neither a sync nor a chat for 2 minutes is ended.

For tests, the WebSocket API can pin one for a sync: `{"type":"sync_call","peer":"N0XYZ","transport":"ax25"}`. That
is the only place a transport is named by hand, apart from the setting below.

## Forcing a modem: `--use-modem`

`--use-modem auto|own|vara|ardop|kiss|agw|scs|tcp` (settings file `use-modem = ...`, the Configure tab's **Modem for
chat and sync** in Connections & logins) overrides the choice above for **every outgoing chat and sync link** (and a
station's map entry; only your own modem and frequency for one station wins over it):

| Value | Outgoing chat and sync links go over |
|---|---|
| `auto` (default) | the station's choice (the ranking above) |
| `own` | Signum's own modem only (P1-P3, GQTor). Not in signum-comms, which has no modem of its own |
| `vara` | the external VARA-protocol modem (`--vara-modem`: VARA, XARA, wrol-xara, Mercury, Data2G, Aether, Ion HF, VardeFM) |
| `ardop` | the external ARDOP modem (`--ardop-modem`) |
| `kiss` | the KISS modem (`--kiss-modem`: Dire Wolf's KISS port, modem73, a KISS TNC) |
| `agw` | Dire Wolf's AGW port (`--agw`, AX.25 connected mode) |
| `scs` | the external SCS PACTOR modem (`--scs-modem`) |
| `tcp` | the TCP transport (`internet`, `rf-ip`; the address book must give the station's address) |

With more than one modem of a kind, the first one configured is used, or the one named: `vara:127.0.0.1:8300`,
`kiss:28100` (its port is enough), `scs:/dev/ttyUSB1`. With a forced external modem, the address book's ways to the
station that this modem carries are used (another instance of the same kind named in the book: the call, through this
one); when it lists none, the modem calls the station by its own call (`ax25`: its call without an SSID). There is no
fallback: if the forced modem is not set up, or cannot reach the station, nothing is called and the Chat or Sync tab
says why (and the Configure field's "now:" says it is not set up).

- **Answering is not restricted**: calls are answered on every modem whatever is forced (it is the simpler and the
  safer rule: a station you set to KISS still hears a station calling it on its own modem).
- **Link Control** (the Status tab's Connect, the GUI terminal's `C CALL`, the WebSocket `connect`) goes the same
  way: over the forced modem ([The keyboard link over the transports](#the-keyboard-link-over-the-transports)). Pat's
  host interfaces (`--vara`, `--ardop`, the pty) and the telnet terminal drive Signum's own modem as before: they are
  that modem's interfaces.
- **The front panel** (the Status tab) shows the forced modem's panel while no link is up (Signum's own for `own`),
  ahead of a pick on the panel's selector, which is hidden while a modem is forced; during a link it shows the modem
  carrying it, as before.
- It applies at once when changed on the Configure tab (the WebSocket `transport_use_modem`) and is kept in the
  settings file for the next start; the command line wins over the file, as for every option.
- `signum-loopback MODEM` gives both stations `--use-modem` for their modem (`kiss` for the Dire Wolf
  1200/9600 and modem73 variants, `agw` for agw-direwolf, `ardop` for ardop, `vara` for the others), so even a
  signum-all station on a loopback never calls on its own modem.

## The keyboard link over the transports

Link Control's **Connect** (the Status tab; the GUI terminal's `C CALL` in command mode; the WebSocket `connect`) is
chosen the same way as a chat or a sync: when the way to the station is another transport (the address book, the
measurements, `--use-modem`), the call goes over it, and what is typed goes to the other station's terminal and back,
as on Signum's own link. Otherwise it is Signum's own `C CALL`, exactly as before (nothing changes on the air).

- The terminal says `*** CONNECTED to N0XYZ over kiss (N0XYZ via 127.0.0.1:28100)` and, at the end,
  `*** DISCONNECTED from N0XYZ`; the `link` event carries `via` (the same object as a sync's). **Disconnect** (and
  `D`, `DD` typed in command mode) ends it.
- The other station needs nothing set: an incoming link that starts with the keyboard marker (below) is shown in its
  terminal, `*** CONNECTED to N0AAA over ...`, and what its operator types goes back. It listens when it listens for
  sync or chat calls.
- **Signum to Signum only.** The caller sends the marker `ESC SIGNUM-KBD/1 CR` first; after it the stream is the text,
  Latin-1 with lines ending in CR, as on Signum's own link. A station that is not Signum (a VARA or ARDOP BBS, Winlink)
  sees the marker as a line of text: a keyboard link to a BBS is best made with that program, or over Signum's own
  modem. The `/1` is a version. With the switch on or verify, the keyboard link (like the sync and chat) runs inside
  Signum's payload encryption: the stream opens with `ESC SIGNUM-SEC/1 CR` instead, and the keyboard marker travels
  encrypted inside it ([Over every modem](encryption.md#over-every-modem-native-or-payload)).
- One link at a time over the other transports (they have one between them): a keyboard link while a sync or a chat
  has one up, or the other way round, is refused with the reason. A keyboard link that is idle is not ended after 2
  minutes, as an idle sync link is; the operator ends it.
- A `C` with digipeaters (`C N0XYZ WIDE1-1`) is the modem's own command, on Signum's own modem as before; while an
  external modem is forced it is refused with the reason.
- Not over the transports: the reference unit's changeover (Ctrl-Y; the external modem turns the link around by
  itself), the P-level and PACTOR-specific commands, Pat's host interfaces, the telnet terminal's `C`.

## What works over every modem, and what does not yet

Every feature that runs over a sync (file sync, messages and mail, forms, bundles and their routing, receipts, node
records and aliases, the bulletins, the scheduler's scheduled syncs, the gateways) uses the transport the sync
picks, so it works over every modem in the table above. Chat and the keyboard link do too (above). So does the
switch (since 3.0.0-pre5): `--encryption on` encrypts every link over an external modem (the modem's own encryption
on wrol-xara, Signum's payload encryption on the others, never clear text), `--encryption verify` checks the other
Signum's key, `otp` refuses them: [Over every modem](encryption.md#over-every-modem-native-or-payload). Signing
(`--encryption signing`) signs the records themselves, so it is the same over every transport. Not yet:

| Feature | Why | What it needs |
|---|---|---|
| Soundings as a broadcast frame, ALE, the chart's HF measurements (offset, fading, delay spread) | they are Signum's own waveform (a broadcast frame, a CALL answered by an ACK at the PHY) | nothing: an external modem has its own |
| Pat and the other host programs over an external modem | `--vara`, `--ardop`, the pty and the SCS host interface are Signum's own modem's interfaces | nothing to build: point the host program at the external modem itself |
| The telnet terminal's `C CALL` | it is the TNC command interpreter of Signum's own modem | the same routing as the GUI terminal (not done) |
| Signum's own modem's knobs (P-levels, GQTor rungs, changeover, CMsg, the tuning, the throughput ladder) | they are that modem's | nothing: an external modem has its own |

### Soundings and probes over the transports

The equivalent of a sounding over an external modem or TCP is a **connectivity probe**: connect to the station, exchange
a tiny PROBE and PROBE-ACK, disconnect, and record pass or fail (with the connect time, the round trip and whatever
S/N, speed level, bit rate and retries the modem reports) in the channel chart. It runs from the scheduler's `sound` and
`probe` entries with a `transport` and by hand (the Schedule tab's Link probe, `SCHED PROBE`, `sched_probe`), and the far Signum
answers while it listens. [Probes over external modems and IP](sounding.md#probes-over-external-modems-and-ip).

### Chat and the keyboard link over the transports: what was tested

2026-12-27, signum-all on the build VM, no radio. Chat: Call & chat from A, a line each way (delivered, i.e.
acknowledged), hang-up and the link's end, then a sync called over the same modem. Keyboard link: Connect from A
(and the terminal's `C TESTB` / `D` on KISS), a line each way, idle 5 s, Disconnect, both terminals showing the
link's start and end; on AGW also a sync and a chat refused while it is up. The logs show no call on Signum's own
modem (`[pt2] calling`), and the front panel's active modem is the external one during the link.

| Transport | How | Result |
|---|---|---|
| `kiss` | `signum-loopback 1200-direwolf` (Dire Wolf 1200 AFSK), `--use-modem kiss`; chat again with `auto` (the address book), and B calling A | chat, keyboard, terminal C/D, sync: all passed |
| `ax25` | `signum-loopback agw-direwolf`, `--use-modem agw` | chat, keyboard, the refusals, sync: all passed |
| `ardop` | `signum-loopback ardop` (ardopcf, 2000 Hz) | chat, keyboard, sync: all passed |
| `vara-hf` | `signum-loopback xara-licensed` (XARA) | chat, keyboard, sync: all passed |
| `internet` | two stations, TCP on 127.0.0.1 with keys exchanged, `auto` | chat, keyboard, sync: all passed |
| `signum` | the same two stations with no address book (the FIFO audio link): the chat and the Connect on P3, as before | passed (the keyboard link is Signum's own `C`: one call, P3, the text arrives) |

Not tested: `pactor` (no SCS modem here; the same link as a sync's), `rf-ip`, `vara-fm`, wrol-xara and the other
VARA-protocol modems (the adapter is XARA's), modem73, anything over a radio.

## The address book

`~/.config/signum/address-book` (or `--address-book FILE`), one line per way to reach a station, `#` comments:

```
# CALL     TRANSPORT  ADDRESS
N0XYZ      internet   n0xyz.example.org:7390
N0XYZ      ax25       N0XYZ-7
W1ABC      rf-ip      w1abc.local.mesh:7390
W1ABC      ax25       W1ABC-2@127.0.0.1:8010     # through the Dire Wolf on AGW port 8010
W1ABC      signum                                # the radio link (listed: ranked by its prior from the start)
N0XYZ      vara-hf                               # through a VARA HF modem; the modem connects to N0XYZ
W1ABC      vara-fm    W1ABC-1@127.0.0.1:8310     # VARA FM: the call the modem connects to, and which `--vara-modem`
N0XYZ      ardop                                 # through an ardopcf modem; it connects to N0XYZ
W1ABC      ardop      W1ABC-1@127.0.0.1:8610     # ARDOP: the call to connect to, and which `--ardop-modem`
N0XYZ      pactor                                # through an SCS PACTOR modem; it connects to N0XYZ
W1ABC      pactor     W1ABC-2@/dev/ttyUSB1       # the call to connect to, and which `--scs-modem` (its serial port)
N0XYZ      kiss                                  # through a KISS modem; the link is addressed to N0XYZ (AX.25)
W1ABC      kiss       W1ABC-5@/dev/ttyUSB2       # the far station's AX.25 call, and which `--kiss-modem` (HOST:PORT or serial port)
```

The call is the station's call sign (an SSID-less base call matches the station). An `ax25` address is the
call-SSID its AGW client listens on; `@HOST:PORT` picks one of this station's `--agw` ports (otherwise the
first). The same table maps an incoming AX.25 call (`N0XYZ-7`) back to the station (`N0XYZ`), so its sync
folder is the same whichever transport it came by. For `vara-fm` and `vara-hf` the address is the call the modem is told to connect to (default: the station's own call; VARA calls may carry an SSID) and, after `@`, which of this station's `--vara-modem` ports to use (otherwise the first of that kind). For `pactor` it is the same: the call the SCS modem connects to (default the station's own call) and, after `@`, which `--scs-modem` (its serial port as given, e.g. `@/dev/ttyUSB1` or `@COM3`; otherwise the first). It is read at start and on `transport_reload`.

## TCP: `internet` and `rf-ip`

```
signum --tcp-listen internet:7390                 # accept encrypted links on every address, port 7390
signum --tcp-listen rf-ip:10.54.1.2:7390          # accept verify-mode links on the mesh address only
signum --tcp-listen lan                           # encrypted, as internet, but every link answered is a LAN link (port 7390)
```

`lan` is the `internet` wire (encrypted) with the link counted as part of the mesh: [Signum instances over a LAN,
WAN or VPN](#signum-instances-over-a-lan-wan-or-vpn).

Calling out needs no listener. Both modes use the station key (`--key-dir`, the same keys as
[Encryption](encryption-keys.md); made on first use) and a Noise XX handshake (`Noise_XX_25519_AESGCM_SHA256`; `Noise_XXhfs_25519+MLKEM768_AESGCM_SHA256`, with the hybrid ML-KEM-768 when **both** ends were built with
post-quantum support).

**Trust.** The far station's public key must already be stored here for its call sign, or the link is refused:

| Situation | Result |
|---|---|
| key stored for the call, and it matches | linked |
| a **different** key stored for the call | refused, always ("not the one stored here"); a changed key is never replaced by itself |
| no key stored | refused, unless a **bootstrap** for that call is running (below) |
| `N0GQ-2` with its own key, and a key stored only for `N0GQ` | treated as no key stored for `N0GQ-2`: another node of the call ([nodes.md](nodes.md#one-call-several-nodes)), not a changed key. `transport_import` of N0GQ-2's block stores it beside N0GQ's. The same key under the SSID still matches the bare call's entry |
| `--tcp-trust verified` and the stored key not verified | refused |

The refusal is sent to the other end before the link is closed, so both operators see why.

**First contact.** Exchange public keys (`transport_key` / `transport_import` in the API; in a build with encryption also the Configure tab's Import keys card) and
compare fingerprints, or start a **bootstrap**: `--tcp-bootstrap N0XYZ` (or `transport_bootstrap`) lets the next
link with N0XYZ store its key (unverified) within 30 minutes. It is used once, and only ever started by hand. Then
compare the SAS both ends show ("SAS 1370 5974") by voice or another channel and mark the key verified.

**`internet`** is encrypted in **every** build, including the default amateur build without
`--enable-encryption`: the amateur rules govern the radio, not the internet, and an internet link must not be
readable or forgeable by the networks in between. Every record is AEAD-sealed; the call signs travel inside the
encrypted handshake. A record that does not open ends the link.

**`rf-ip`** is amateur radio, so nothing is hidden: the call signs are in the opening preamble in clear, the
data is in clear, and each record carries a 16-byte tag from the session keys (`--tcp-sign off` drops the
tags). As in Signum's on-air verify mode, only the handshake's own key exchange is not readable. A record whose
tag does not check ends the link (tested: one flipped bit ends it).

**`rf-ip` in a build without signing** (the default and the release packages; [Signing](signing.md)) sends
nothing signed over the radio: its preamble says mode `R`, there is no handshake and no tags, and the far call
is the one its preamble names (the trust table above does not apply: no key is involved). A signing build takes
such a link unless it runs `--unsigned refuse`; it says which it does in preamble flag bit 4 (16). Between two
signing builds `rf-ip` is as described above. `internet` is unchanged in every build.

Wire format, version 1: `type(1) length(2, big-endian) body`. `P` preamble (`SGNT`, version, mode `I`, `V` or `R`, flags
[rf-ip: call sign]), `H` the three handshake messages, `A` accept, `D` data (at most 16 kB a record), `E` an
error in words, `C` orderly end. Both preambles are in the handshake prologue: a changed mode, flag or call sign
fails the handshake. TCP keepalive (30 s, 6 × 10 s) notices a dead peer.

## Signum instances over a LAN, WAN or VPN

Two or more Signum stations joined by a network (a LAN, a WAN between sites, a VPN) exchange data the same way as
over the air: sync and file transfer, messages, mail, forms and bundles with their routing and receipts, chat, the
keyboard link, node records, schedules. The link is the `internet` transport's TCP link (Noise, encrypted, both
ends proving their key); what differs is its **class**.

### LAN or internet: the class of a link

Every TCP link and address is of one of two classes (owner, 2026-12-27: "lan links count as part of the mesh"):

| Class | What it is | In [routing](routing.md#lan-links-are-part-of-the-mesh) |
|---|---|---|
| `lan` | the operator's own network: a LAN, a VPN he marks | part of the mesh, like an RF link: it may be the only link between two parts of the mesh (N0BBB-1 on packet and N0BBB-2 on HF, joined by a LAN) |
| `internet` | the public internet | an accelerator only, never the only link ([the rule](routing.md#the-internet-an-accelerator-never-the-only-link)) |

A LAN link's transport name is `lan` (the Sync tab, the Chat tab, the node record's links, the route table:
`TESTB-1 kiss -> TESTB-2 lan -> TESTC signum`). An explicit marking always wins; without one, the address decides:

| Address | Class |
|---|---|
| private IPv4 (10/8, 172.16/12, 192.168/16), loopback (127/8, `::1`), link-local (169.254/16, fe80::/10), unique local IPv6 (fc00::/7), a v4-mapped one of those | `lan` |
| 100.64/10 (carrier-grade NAT; also Tailscale's addresses) | `internet`, unless marked: a carrier's NAT is not the operator's network |
| a name: `localhost`, or ending in `.local`, `.lan`, `.home.arpa`, `.localhost` | `lan` |
| any other name or address | `internet` (names are not looked up for this: the class must not depend on DNS) |

**Markings.** In the address book, the kind `lan` or the word `class=lan` / `class=internet` after the address:

```
N0BBB-2    lan        192.168.1.21:7390               # a LAN link (also what an internet line to this address is)
N0BBB-2    internet   192.168.1.21:7390               # the same: a private address is lan by itself
N0XYZ      lan        n0xyz.vpn.example.org:7390      # a VPN the operator counts as his own network
N0XYZ      internet   10.8.0.2:7390  class=internet   # a VPN over the internet, NOT counted as the mesh
```

On a listener: `--tcp-listen lan[:[ADDR:]PORT]` (encrypted; every link answered there is a LAN link),
`--tcp-listen internet[:...]` (a caller from a private address is a LAN link, any other the internet), and
`,class=lan|internet|auto` after either. A relay is always the internet. `rf-ip` (an amateur IP mesh) is RF
already, and takes no class.

**A VPN over the internet fails when the internet does.** A WireGuard or OpenVPN tunnel with private addresses is
`lan` by its addresses, so the router counts it as part of the mesh; if it rides the public internet and the
mesh must not depend on the internet (the reason for the accelerator rule), mark it `class=internet` (address
book) or listen with `,class=internet`.

**Each end classes its own side** (the address it called, the listener it answered on); nothing about the class
goes on the wire. When the two ends of one link disagree, the router takes it as the internet (the safe side).

### Designated ports

A listener given without a port takes the **designated port**, 7390 (`--tcp-port N` sets another): `--tcp-listen
lan` is enough. When the port is taken (another Signum on this machine), the listener takes the next free one, up
to 9 above, and says so (`--tcp-listen lan: port 7390 is taken (another Signum on this machine?): using 7391`); the
node record says the port it got, so the other stations still find it. A port given (`lan:7391`) is that port or
an error. Two instances on one machine therefore need nothing but their own folders (as `signum-loopback`
gives them) and `--tcp-listen lan` each; to pin the ports, give them (`lan:127.0.0.1:7391` and `lan:127.0.0.1:7392`).
A firewall must let the designated port in on the LAN, and should not
forward it from the internet unless the station is meant to be called from there (its links are refused without a
stored key either way).

### The map entry: LAN addresses in the node record

A station's [node record](nodes.md#what-a-record-holds) says where it is called on a LAN or VPN (`r` → `l`, at most
8 addresses, each `HOST:PORT`; the class is the field: `a` holds the internet ones). By default (`--tcp-lan auto`)
these are the addresses its `lan` and `internet` listeners answer at: the bound address when a listener is bound to
one (a private one, or any one on a `lan` listener), or every private address of the machine for a listener on all
addresses (never loopback or link-local: no use to another machine). `--tcp-lan HOST:PORT` (repeatable) adds the
address others should use where it differs from the bound one (a VPN, a NAT between sites); `--tcp-lan none` says
nothing. A listener with `class=internet` adds none. The record floods the mesh like any record, so every station
learns these addresses: say none if the LAN's addressing is private information.

**A station that reads it connects without an address-book line**, under the TCP trust rules, which do not change:
the far station's transport key must be **stored here** for its call (`transport_import`, the Configure tab's Import keys card; or a
bootstrap running for that call, `--tcp-bootstrap` / `transport_bootstrap`, which stores it on the first link). A
record never makes a key trusted for data. So the one step between two of an operator's own nodes is the key
exchange (once); after it, either reaches the other at the address its record gives, and the router uses the link.
A LAN address is called as the record gives it (a private address learnt for the *internet* class is still never
called: `learnt_addr_ok`).

**The first contact needs a way to get the record.** A record travels with a sync. Two stations that have never
linked get each other's records over any other link (two that met on the air, or through a third station), or the
first link is made from an address-book line; after that the record's address is enough. Finding each other on a
LAN with no record and no address-book line (a broadcast or mDNS announcement) is not built.

### Moving traffic on by itself: the LAN sync

A station whose best way to a neighbour is a LAN link syncs with it **by itself** (`--lan-sync on|off|MIN`, default
on, every 5 minutes): within seconds when something is queued for that neighbour (a bundle passed on), and every
`MIN` minutes otherwise, so what the neighbour holds comes in too. That is how N0BBB-1 hands a bundle to N0BBB-2
without anyone calling. It uses the LAN ways only (it never falls back to a radio), and never while another link or
sync is up or being set up, or while the station is not listening for sync calls. Each sync takes the station's
one sync at a time for its few seconds, so an HF call that comes in during one is not answered (it is called
again). RF hops are not called by themselves: they go with the next sync (the [schedule](schedule.md), or by hand),
as before.

### The owner's example: packet, a LAN, HF

N0AAA has 1200 baud packet only; N0CCC Pactor/P3 on HF only; N0BBB runs two nodes, N0BBB-1 on packet and N0BBB-2
on HF, joined by his LAN:

```
N0BBB-1:  signum --call N0BBB-1 --kiss-modem 127.0.0.1:8001 --tcp-listen lan        # address book: N0AAA kiss N0AAA
N0BBB-2:  signum --call N0BBB-2 --tcp-listen lan                                     # (HF: Signum's own modem)
          (once: transport_import of each other's key; the first link from an address-book line or a record)
```

Once each link has had a contact and the records have flooded, N0AAA's router finds `N0BBB-1 kiss -> N0BBB-2 lan ->
N0CCC signum` from the map entries alone (no address book entry for N0CCC anywhere). N0AAA hands the bundle to
N0BBB-1 at its next packet sync; N0BBB-1 passes it to N0BBB-2 over the LAN by itself; N0BBB-2 to N0CCC at its next
HF sync; the receipt comes back the same way. Every hop takes custody, as on RF ([Bundles](bundles.md)).

### Every feature over IP

| Feature | Over a LAN link | Notes |
|---|---|---|
| File sync, messages, mail, forms, bundles, receipts, node records, aliases, schedules (`sched_export`), bulletins | yes | they ride the sync, which runs over any transport |
| Routing across transports (packet -> LAN -> HF) with custody and a receipt | yes | tested (below) |
| Chat | yes | chosen as a sync's way; tested |
| The keyboard link (Link Control's Connect) | yes | the same choice of way as a chat; not run over a `lan` link in these tests |
| Soundings and the connectivity probes | not a sounding | a sounding is Signum's own on-air waveform; over IP the equivalent is a reachability probe, built separately as a transport-agnostic feature. The hook it needs is here: a TCP link of class `lan` or `internet`, its transport name in `Link::info()` (`lan`, `internet`), `Hub::routes()` for the ways to a station, and each sync's contact (`contacts.json`) as the link's history |
| The channel chart (LQA) | no | it is measured from soundings on the air |
| Pat and the host interfaces | no | they are Signum's own modem's interfaces |

### What was tested (2026-12-27, build VM, no radio)

`tests/ipmesh_live_test.py` (not in the public repository): part 1, four stations: TESTA and TESTB-1 over two Dire
Wolfs (1200 AFSK, KISS) on the ALSA loopback, TESTB-1 and TESTB-2 over TCP on 127.0.0.1 (class lan; TESTB-1's address
book names TESTB-2 once, TESTB-2 learns TESTB-1's address from its record), TESTB-2 and TESTC on Signum's own modem
(P3) over a FIFO audio pair. A's message to TESTC went by the path A found from the records, TESTB-1 passed it on
over the LAN by itself, it was delivered and the receipt came back (235 s from the send to the receipt at A, with the test's syncs called by hand on the RF hops; 27 checks, all ok). Part 2, two instances on one machine with
`--tcp-listen lan`: the second took the next port by itself; after one sync on the air (the records), a sync and a
chat went over the LAN with no address book. `tests/ipmesh_test.cpp`: the classes and markings, the listener's
syntax, the address book, the record's addresses, the router (a LAN-only bridge used, an internet-only one held,
a disagreeing link held), per-node measurements, and the same four-station example in memory.

Not tested: a real LAN between two machines, a VPN, IPv6 LAN addresses on the wire, Windows (the address listing
is written for it, not run), a station behind a firewall that drops the designated port.

## AX.25 packet through Dire Wolf

```
signum --agw 8000                                 # Dire Wolf on this machine, AGW port 8000, as the station call
signum --agw 192.168.1.20:8000,call=N0XYZ-7,modem=9600
```

`--agw [HOST:]PORT[,call=CALL-SSID][,modem=1200|9600][,channel=N][,paclen=N][,window=N]`, repeatable (one per
Dire Wolf radio channel or machine). `call` is the call-SSID registered with Dire Wolf (default the station
call); `modem` is for the throughput prior only (set the speed in Dire Wolf's `MODEM`); `paclen` the I-frame
size (default 256, Dire Wolf's maximum for v2.2); `window` the bytes handed to Dire Wolf before it has sent
them (default 2048 at 1200, 4096 above; Dire Wolf's own window of 7 or 32 frames does the rest). Signum
reconnects to Dire Wolf every 5 s if it goes away.

Dire Wolf does connected mode itself: SABM(E), retries, the window, acknowledgements, PTT. Signum hands it the
sync stream in `paclen` chunks and follows how much is still unsent (AGW `Y`), so a sync's 1 kB frames are
never piled up in Dire Wolf faster than the radio sends them, and a sync is not ended before the last frame
is acknowledged (Dire Wolf throws away unsent data when a link is disconnected). An incoming connect to the
registered call is answered when listening for sync or chat calls.

The Dire Wolf side needs nothing special: `AGWPORT 8000`, the radio's `ADEVICE`/`PTT`, `MODEM 1200` or `9600`.

Measured (two Dire Wolf 1.7 joined through the ALSA loopback, no radio, no noise; 2026-12-20), a first sync of
about 64 kB (a 50 kB random file, four small ones), a delta, a sync cut at 35 % and resumed:

| Modem | First sync | Throughput | Delta | Resume |
|---|---|---|---|---|
| 1200 AFSK | 499 s | about 125 B/s | 24 s | resumed where it stopped |
| 9600 G3RUH | 86 s | about 715 B/s | 7 s | resumed where it stopped |

The same Signum also synced through Dire Wolf with the Python `hf-sync` (its `ax25:` driver) both ways round, at
1200. Over a real radio, add the transmitter's key-up and the other station's turnaround (`TXDELAY`, `DWAIT`).

A sync's own frames are up to about 1 kB and the sync protocol has no timers of its own, so the slow,
half-duplex link needed no change to it: AX.25's own acknowledgements and retries carry it.

## VARA-protocol modems

```
signum --vara-modem 127.0.0.1:8300,bw=2300                  # any VARA-protocol modem on this machine (commands 8300, data 8301)
signum --vara-modem 192.168.1.30:8300,call=N0XYZ-1           # on another machine; HF or FM is found from its VERSION reply
signum --vara-modem 127.0.0.1:8300,modem=fm                  # say it, for a modem that does not (Data2G FM)
```

`--vara-modem [HOST:]PORT[,modem=auto|fm|hf][,bw=500|2300|2750][,call=CALL][,window=N][,crypto=off|aes|pqc][,require_crypto]`,
repeatable (one adapter per modem; `crypto` and `require_crypto` are wrol-xara's, [below](#wrol-xara-the-modems-own-encryption)).
 `PORT` is the modem's command port (data is `PORT + 1`; VARA's default is 8300). `modem=auto`, the default, asks
the modem `VERSION` as soon as the ports are open and goes by the answer (below); `modem=hf` or `modem=fm` overrides the
band it says. `bw` is sent as `BW500` / `BW2300` / `BW2750` to an HF modem and is refused with `modem=fm`; `call` is the
call sent as `MYCALL` (default the station's call); `window` is how many bytes may be outstanding at the modem (default
4096; with `window=N` written, exactly N). For XARA, wrol-xara and the modems that say VARA's words the window is 4096 at
least and grows with the modem's transmit rate (its `BITRATE (n) <bps> bps TX` lines): 15 s of that rate, at most 32768
(11 kB at level 15 of XARA HF). A fixed 4096 let the modem's queue run dry mid-turn (below).

**Signum is the client.** The modem is a separate program that the operator runs and connects to the radio and sound
card; Signum only drives it through the host interface its author documents for programs such as Pat and Winlink
Express (nothing of any modem is copied here). Signum sends `VERSION`, `MYCALL`, `LISTEN ON` (when listening for sync
calls), `BW...`, `CONNECT <me> <peer>`, `DISCONNECT` and `ABORT`, and reads `CONNECTED`, `DISCONNECTED`, `PENDING`,
`CANCELPENDING`, `BUFFER`, `PTT`, `BUSY`, `REGISTERED`, `LINK REGISTERED`/`UNREGISTERED`, `IAMALIVE`,
`MISSING SOUNDCARD` and `WRONG`; the data port carries the sync stream as raw bytes. One link at a time per modem.

**Do not confuse it with `--vara PORT`**, which is the opposite direction: Signum's own *server* that lets Pat or
Winlink Express use Signum's P1-P3 modes as if it were a VARA modem ([Connections](connections.md)). `--vara-modem`
points Signum at somebody else's modem and never at Signum's own `--vara` ports; a station started with a
`--vara-modem` on its own `--vara` command or data port (the same machine and port) refuses to start and says so.
(`--vara`'s default port is 8300, the same as a VARA modem's: with no `--vara` given and a VARA modem already on 8300,
Signum's server stays off and `--vara-modem 127.0.0.1:8300` is accepted; `--vara 0` turns the server off for certain.)

### Which modem it is: identification

Right after the two ports are open Signum sends `VERSION` and reads what comes back (up to 2 s; a modem that answers
`WRONG` or nothing is taken as the settings say). Nothing else is sent, and no call is placed, until that is settled. The
answer is looked up in a small table in `src/transport/vara_modem.cpp` (`kVaraQuirks`, one line per modem: its name in
the reply, whether it is HF or FM, whether it takes the `BW` commands, a throughput prior and a flag word for oddities):

| Modem | What `VERSION` says | Taken as |
|---|---|---|
| Mercury | `VARA version 4.9.0 registered`, then `VERSION MERCURY HF v4.9.0 (Mercury ...)` | `mercury`, HF |
| XARA, VARA | `VERSION VARA HF v4.9.0` / `VERSION VARA FM v4.4.0` (the same words as VARA's own), then `WRONG` to `WROL` | `vara-hf`, HF / `vara-fm`, FM |
| wrol-xara | VARA's words, then `WROL 1 wrol-xara 0.1.2 crypto` to `WROL` | `wrol-xara-hf` / `wrol-xara-fm`: its encryption ([below](#wrol-xara-the-modems-own-encryption)) |
| Aether | `VERSION Aether HF 0.3.0-beta.30` / `VERSION Aether FM ...` | `aether-hf`, HF / `aether-fm`, FM (no `BW`: `WRONG`) |
| Data2G | `VERSION Data2G 1.0.0` (the HF and the FM program say the same) | `data2g`, band not told: HF unless `modem=fm` |
| Ion HF | `VERSION IonHF 0.1.0-beta.1` | `ion-hf`, HF |
| VardeFM | `VERSION VardeFM 0.3.3` | `vardefm`, FM (no `BW`) |
| FreeDATA | `VERSION FREEDATA` | `freedata`: **never called** (its data port changes the bytes; [below](#freedata-not-usable-its-socket-interface-changes-the-data)) |

Identified HF modems get `BW`; an FM modem never does. An address-book line of kind `vara-hf` or `vara-fm` reaches a
modem that has not been identified yet either way; once it has, only its own kind. A modem that is not in the table is
taken as the settings say (HF unless `modem=fm`) and is driven exactly as before. The sync tab's transport state shows
what it said (`identity`) and what it was taken for (`known_as`); the station log has one line for it.
To add a modem, add its line to `kVaraQuirks` (and, if it needs something that is not a table value, a bit in
`VaraQuirk::flags`).

How the link behaves:

- The modem has a buffer of its own and reports it (`BUFFER n`, the bytes it still has to send). Signum keeps no more than
  `window` bytes outstanding there, so a sync that is stopped does not leave minutes of frames in the modem, and **the
  orderly end (`DISCONNECT`) is sent only when everything has been given and `BUFFER` has reached 0**. Stopping a sync
  (or a call still being set up) sends `ABORT`, and the modem is not given a new call until it has said `DISCONNECTED`.
- An incoming connect (`PENDING`, then `CONNECTED`) is answered when listening for sync or chat calls (`LISTEN ON` is only sent then).
- If the modem's ports go away (the program was closed), the links end with a reason and Signum tries again every 5 s,
  sending its set-up (`VERSION`, `MYCALL`, `BW`, `LISTEN`) again. The Sync tab's transport state shows the modem's `PTT`
  and `BUSY`, `BUFFER`, its registration and whether it has a sound card. A modem that reports `MISSING SOUNDCARD` is not
  called.
- The throughput priors, **800 B/s for an FM modem and 300 B/s for an HF modem, are guesses** (the modems' own rates run
  from about 40 B/s in the narrow HF modes to well over 1 kB/s on FM and the widest HF mode, and depend on the signal);
  they only decide the first order of tries and are replaced by the measured rate after the first sync of 4 kB or more.
  A table line can carry a better prior for its modem.

Tested with a stand-in modem that speaks the host protocol (`tests/vara_modem_test.cpp`, `tests/varalink.py`: first sync,
delta, a sync cut at a third and resumed, the modem's ports vanishing and coming back, a busy channel with a call
stopped, an unanswered call, the refusal of the station's own `--vara` port, and the identification of each modem's
`VERSION` reply above), and against real modems:

### wrol-xara: the modem's own encryption

**wrol-xara** is a fork of XARA that can encrypt the link between two wrol-xara modems. It uses Noise X25519
(`aes`), or hybrid X25519 + ML-KEM-768 (`pqc`), with AES-256-GCM. It never falls back to clear: a link that cannot be
encrypted is ended. Its host port has an opt-in extension for this, documented in wrol-xara's docs/encryption.md
"Host port". Signum uses that extension in every build, the comms and release packages included, because the
encryption is the **modem's**, not Signum's ([Encryption](encryption.md) "An external modem's encryption").

**ENCRYPTION IS ILLEGAL ON THE AMATEUR RADIO BANDS** (47 CFR 97.113(a)(4) in the USA, the same in most countries).
Turning it on needs `--modem-encryption-ack NOT-AMATEUR`; use it only where the law and your licence allow it.

```
signum --vara-modem 127.0.0.1:8300,crypto=aes,require_crypto --modem-encryption-ack NOT-AMATEUR
# address book: per station
N1XYZ   vara-hf  crypto=pqc require_crypto
W1ABC   vara-hf  W1ABC-2 crypto=off
```

- **Identification.** wrol-xara answers `VERSION` with VARA's own words, so Pat and Winlink Express still accept it.
  Signum therefore asks every modem that answers like that `WROL`. XARA and VARA answer `WRONG`, and Signum sends
  them nothing more of the extension. wrol-xara answers `WROL 1 wrol-xara 0.1.2 crypto`. Signum then records the
  identity as `VERSION VARA HF v4.9.0 | WROL 1 wrol-xara 0.1.2 crypto` and takes the modem as `wrol-xara-hf` /
  `wrol-xara-fm`, a `kVaraQuirks` line with the flag `VQ_WROL`. It then sends `CRYPTO STATUS` to read the modem's
  mode, trust, wait, this station's key, and the last link.
- **`crypto=off|aes|pqc`** on `--vara-modem` is the modem's mode for incoming calls. Signum sets it between links
  (`CRYPTO MODE AES NOT-AMATEUR`). On an address-book line, it is the mode for calls to that station: it is set just
  before the `CONNECT`. Left out, the modem keeps the mode it was started with. `aes`/`pqc` need the acknowledgement.
  A modem that is not wrol-xara refuses the call with the reason.
- **`require_crypto`**, on `--vara-modem` or on a station's line, is Signum's own never-fall-back rule, on top of the
  modem's. A link through that modem, or to that station, must be encrypted by the modem before any sync data
  moves. Otherwise Signum ends it with the reason: the modem's encryption is off, or the modem is not wrol-xara. An
  incoming call that needs it and is not encrypted is turned away (`ABORT`).
- **The gate.** With the modem's encryption on, a link stays "calling" for the sync, with no data either way, from
  `CONNECTED` until the modem says `ENCRYPTED LINK`. An incoming call is handed to sync only then. If the modem
  reports `CRYPTO FAILED` (a plain peer, another mode, a changed or unknown key, a timeout), the link ends with the
  modem's reason. Nothing was sent. If the modem neither says `ENCRYPTED LINK` nor ends the link within its handshake
  wait plus 30 s (at least 210 s with `pqc`), Signum ends it.
- **Status.** The status shows, everywhere:
  - in the transport state, each wrol-xara modem's `crypto` object (below);
  - in the sync's `via`, `modem_crypto`, `crypto_state`, `encrypted`, `verified`, `pq`, `sas` and `peer_key`;
  - on the Sync tab, the mode, this station's key, and the last link's state, SAS, the other key and whether it is
    verified;
  - in the front panel's Crypto lamps: Armed = the modem's encryption on; Key = setting up (blinking), agreed, or
    failed; Secure = this link encrypted by the modem; Verified = the other key verified (green) or not (amber).
  - in the log;
  - in the station log and `--on-event` / MQTT: `modem-crypto encrypted|failed|key-changed PEER DETAIL`, as a
    `{"type":"modem_crypto",...}` line.

  The lamps stay **dark** on a link the modem does not encrypt. In a build without encryption, the Crypto lamp group
  appears only while a wrol-xara modem is connected.
- **Keys.** The keys are the modem's, in its key directory. Signum never sees a private key or a pre-shared key. It
  relays the operator's decisions:
  - verify the other station's key after comparing the SAS or the fingerprint (Sync tab "Verify their key", API
    `transport_modem_crypto` `verify`);
  - accept a changed key, only by typing the new key's fingerprint (`replace`).

  A changed key is shown with both fingerprints and a warning, and the link is ended by the modem. The modem allows
  these changes only from a host on its own machine (127.0.0.1) unless it runs with `--encryption-host-remote on`.
- **What the modem is told is for this connection.** When Signum disconnects from the modem, wrol-xara goes back to
  its own configured settings. Signum sets them again when it reconnects.

The real loopback runs are in [Loopback tests with real modems](#loopback-tests-with-real-modems-2026-12-21-and-2026-12-27).

### Loopback tests with real modems (2026-12-21 and 2026-12-27)

Method, the same for each: two instances of the modem on one computer (the Linux build VM), joined by the ALSA loopback
driver (`snd-aloop`, no radio, nothing on the air), each driven by a Signum
(`--vara-modem 127.0.0.1:PORT,bw=2300`, `modem=` left out so the modem is identified), `tests/varalink.py --real --auto`:
a first sync of about 62 kB (a 50 kB random file, three small ones and 10 kB of text) from A to B and 4 kB the other way,
then a delta sync (one line edited at A, a new file at B). Both ends must hold identical trees. The channel is a digital
cable: no noise, no fading, so the speeds are what each modem reaches on a perfect channel and the loopback's timing
allows, not what a radio will give.

| Modem (version) | Band | First sync | Delta sync | Fastest rate the modem showed |
|---|---|---|---|---|
| XARA 0.1.2 (`d4c1ef7`), `--registered` | HF 2300 | 179 s, identical (258 s with the old fixed 4096-byte window) | 75 s, identical | 7050 bps (level 16) |
| XARA 0.1.2, `--registered` | FM narrow | 99 s, identical (152 s with the old window) | 47 s, identical | 7087 bps (level 7) |
| Mercury 1.9.29 + 99 commits (`138b2e06`, `master`) | HF 2300 | 276 s, identical | 43 s, identical | 3703 bps (level 25) |
| Aether HF 0.3.0-beta.30 (`c92003de`) | HF 2300 | 861 s, identical | 46 s, identical | 9928 bps (raw), the sync ran at about 70 B/s |
| Data2G 1.0.0 (`086bab1a`) | HF 2300 | 110 s, identical | 21 s, identical | 7805 bps (level 48) |
| Data2G 1.0.0, FM profile | FM | 614 s, identical | 42 s, identical | 17270 bps (raw); the sync ran in the narrow 16-QAM mode |
| Aether FM 0.3.0-beta.30 (beta) | FM | 406 s for a smaller set (about 16 kB: the file was 3 kB, not 50), identical | 136 s, identical | 9545 bps (raw); the sync ran at about 10 B/s |
| wrol-xara (`host-crypto`, XARA 0.1.2 + encryption), encryption off | HF 2300 | 181 s, identical | 74 s, identical | 7050 bps (level 16): XARA's own figures |
| wrol-xara, `crypto=aes,require_crypto` set by Signum | HF 2300 | 193 s, identical | 87 s, identical | handshake 16-23 s per link |
| wrol-xara, `crypto=pqc,require_crypto` | HF 2300 | 203 s, identical | 97 s, identical | handshake 19-41 s per link |
| wrol-xara, encryption off | FM narrow | 101 s, identical | 48 s, identical | |
| wrol-xara, `crypto=aes,require_crypto` | FM narrow | 106 s, identical | 54 s, identical | handshake 11-12 s per link |

The wrol-xara runs (2026-12-27, `tests/wrolxara_link.sh`) also checked the following.

- The modem was identified by `WROL`, and Signum set its mode.
- Every link was encrypted before any sync data moved: `via` showed `modem_crypto`, `encrypted`, the SAS and the
  other station's key.
- A wrong fingerprint was refused, and the right one, given through Signum, marked the key verified (the next link
  showed `verified`).
- B's modem was restarted with a new key. The first call failed (IK), the second showed the change with both
  fingerprints, and nothing was synced. Signum accepted the new key only with its own fingerprint; the old one was
  refused. The sync then ran.
- Unmodified XARA 0.1.2 on the same day gave 252 s / 74 s. It answered `WRONG` to `WROL`, was sent nothing more of
  the extension, and showed `crypto: null`: plain modems are driven as before.

With the window of 4096 bytes Signum used before 2026-12-27 the same runs gave 253 / 74 s (encryption off), 432 / 86 s
(AES), 442 / 98 s (PQC) on HF and 152 / 48 s (off), 162 / 54 s (AES) on FM. The AES gap was not the encryption. It was a
stall that plain XARA 0.1.2 has too: Signum kept 4096 bytes in the modem, a level-15 frame carries about 2.7 kB, and the
modem's queue ran dry in the middle of a turn. XARA then handed the turn over, Signum's next write came about a second
later, and the next turn started at level 5 while the other station still listened for level 15. That frame was lost, and
the link crawled at level 1 (a few bytes a frame, 18 bps) for about 55-60 s before it recovered. The AES first sync had
three such stalls (same data), the encryption-off one had one, plain XARA 0.1.2 one: two stalls and one handshake are the
179 s between 432 s and 253 s. The modem's log showed it (`tx L1` frames, Signum's writes of 2 to 3 kB
every 5 s into a modem that was not sending them), and a run with `window=16384` had none (205 s). Now the window follows
the modem's transmit rate, and no run had a stall. What is left of the encryption's cost on HF is the handshake (16-23 s
AES, 19-41 s PQC, once a link): 193 s against 181 s for the first sync, 87 s against 74 s for the delta. The numbers move
by up to 15 s from run to run on the loopback (181 s and 167 s for the same encryption-off run).

How each was started (the command lines are for a loopback; with a radio the sound card and PTT options are the modem's
own):

- **XARA** (open source, the VARA-compatible modem: <https://github.com/x0rro/xara>), `cargo build --release`:
  `xara --call CALL --audio alsa --capture plughw:Loopback,1,1 --playback plughw:Loopback,0,0 --hf 2300 --radio --ptt vox
  --audio-latency-ms 400 --registered --port 28300 --kiss-port off` for HF; for FM `--fm narrow` and **no**
  `--audio-latency-ms`. XARA needs `--radio --ptt vox` before it will play into any sound device but its null one. With
  `--audio-latency-ms 400` the FM pair connected and then lost the link within 20 s without moving a byte, twice: that
  flag is for HF's long frames and is wrong for FM's short exchanges (the loopback's real latency is a few ms).
  `--registered` gives XARA's licensed speeds: unregistered it stays at 175 bps. Both ends must use the same HF
  bandwidth.
- **Mercury** (Rhizomatica HERMES, C: <https://github.com/Rhizomatica/mercury>), `make HAVE_HAMLIB=0`:
  `mercury -x alsa -i plughw:Loopback,1,1 -o plughw:Loopback,0,0 -p 28300 -b 28100 -P none -C /dev/null` (`-p` is the
  command port, data is the next one; `-b`, the broadcast port, must differ between two instances on one machine).
  Mercury takes one client per port, which Signum is.
- **Aether HF** (Rust, <https://github.com/KK4ODA/aether-hf>, needs a Rust newer than 1.85: it uses `let` chains),
  `cargo build --release -p aetherd` in `core/`: a `station.toml` per station with `callsign`, `[audio]` input and output,
  `[ptt] kind = "host"`, `[radio] air = "hf"`, `bandwidth = 2300`, `call_tries = 6`, `[host] enabled = true`, `bind =
  "127.0.0.1:28300"`, and `aetherd --config station.toml`. Quirks found: it asks the sound devices by name and gives up
  for a second if the capture device cannot open yet; on the ALSA loopback a capture stream opens only after the other
  end's playback does, so two Aether stations on one loopback each wait for the other until one is restarted. Its
  debug recordings (a `recordings/` folder beside where it runs, 70 MB of WAV per 12 minutes) fill a disk quickly. It must not be run at `nice`:
  its capture thread then misses audio and the rate falls. Its link is slower than the others on the same cable
  because the loopback gives it ~25 ms holes in the capture (it logs them as "capture skipped"), each costing frames.
- **Data2G** (<https://github.com/arodland/Data2G>, C++/Qt6 `data2g-host`; the FM program is the same code built with
  `-DDATA2G_PROFILE=fm`): `data2g-host --mycall CALL --input-device "d2g A in" --output-device "d2g A out"
  --command-port 28300 --kiss-port 28100 --ptt-method vox --no-rig --sample-rate 8000 --output-volume -6` (FM:
  `data2g-host-fm ... --sample-rate 16000`), with the loopback subdevices named in an ALSA configuration. The
  first attempts, at its default 48 kHz through ALSA's own converter and with digital silence between the bursts, never
  connected (it measures a noise floor); the passing runs had a faint noise source mixed into the cable, its own
  sample rate set to the cable's (8000 HF, 16000 FM: no conversion) and `--output-volume -6`. Which of these three
  mattered was not separated. **Data2G FM answers `VERSION Data2G 1.0.0` like the HF program, so it must be given
  `modem=fm`.** It reports `BUFFER` less the next burst's capacity (`--buffer-credit`, default -1) so Pat keeps a burst
  queued; Signum waits for `BUFFER 0` before `DISCONNECT` and lost nothing with it.

**Chat** (2026-12-27, signum-all, `--use-modem vara`): Call & chat on XARA licensed, text both ways, delivered and
acknowledged, hang-up and the link's end, then a sync over the same modem; Signum's own modem never called.

**Not tested:** VARA itself (Windows only), anything over a radio, chat over wrol-xara and the other VARA-protocol
modems (the same adapter as XARA), and XARA unregistered since the 2026-12-21 run (13 kB first sync in 592 s at
175 bps).

### The loopback commands: one per modem

The method above is packaged as one command (2026-12-27; one command with the modem as its first word since 3.0.0-pre5):
`signum-loopback MODEM` with MODEM one of `xara-licensed`, `xara-unlicensed`, `xara-fm`, `wrol-xara`, `mercury`, `data2g-hf`,
`data2g-fm`, `aether-hf`, `aether-fm`, `ionhf`, `vardefm`, `ardop`, `modem73`, `1200-direwolf`, `9600-direwolf` and
`agw-direwolf` (`signum-loopback --list` shows them and which this computer has;
[Getting started](getting-started.md#1b-the-same-with-another-modem-signum-loopback-modem)). Each starts the two
modems with the command lines of this section (the quirks too: XARA HF with `--audio-latency-ms 400` and FM without it;
`--radio --ptt vox`; Mercury's `-b` different per instance; Ion and VardeFM and Aether given two named ALSA PCMs from a
configuration of the variant's own, through `ALSA_CONFIG_PATH`; Aether not niced, its `recordings/` in the modem's folder
of the variant; the Dire Wolf `ADEVICE` by a short name and no PTT line; ardopcf with its `--logdir` in the variant's folder)
and two Signum stations (`--vara-modem`, `--ardop-modem`, `--kiss-modem` or `--agw`, `modem=fm` for Data2G FM and VardeFM,
`bw=2300` for HF, `mtu=510` for modem73). **Data2G is joined by its own `--audio-io pipe:` (raw float32 FIFOs), not by
the sound card**: it needs no noise source and no sample-rate setting that way. A checked run of every command (one sync
of about 3 kB, A to B, trees identical; seconds from the call to the end): Dire Wolf 1.7 1200 60 s, 9600 27 s, AGW 46 s;
XARA 0.1.2 HF registered 77 s, unregistered 182 s (1 kB), FM 47 s; wrol-xara 0.1.2 77 s, with `--crypto aes` 91 s; Mercury
(`138b2e06`) 50 s; Data2G 1.0.0 HF 23 s, FM 18 s; Aether 0.3.0-beta.30 HF 126 s, FM 88 s; Ion HF 0.1.0-beta.1 55 s;
VardeFM 0.3.3 16 s; ardopcf 1.0.4.1.3 102 s; modem73 96 s. They are quick checks of the commands, not speed
measurements (the tables above are).

### Ion HF (VARA HF's protocol on the host port)

Ion HF is an open-source HF modem (Rust, `jesseforkum/ion-hf`) that offers a VARA-style host interface on `127.0.0.1`
(command port 8300, data port 8301) and answers `VERSION` with `VERSION IonHF 0.1.0-beta.1`. It needs no setting in
Signum beyond the VARA HF adapter described above; no change to `--vara-modem` was needed:

```
ionhf --headless TCPIP 127.0.0.1 8300                         # the modem, no window (call, sound card and PTT from ionhf.toml)
signum --vara-modem 127.0.0.1:8300,modem=hf,bw=2300          # and in the address book:  N0XYZ  vara-hf
```

`ionhf.toml` for a sound card with no radio control: `call = "N0ABC"`, `answer = true`, `host_enabled = true`,
`host_port = 8300`, `[radio] backend = "none"`, `ptt = "vox"` (Ion keys nothing itself; use `cat`/`rts`/`dtr` with a
real radio), `audio_in` and `audio_out` (the sound card's names as `ionhf` lists them in Setup). **The input and the
output must be two different device names.** Ion opens the input first and then asks its audio library (cpal 0.15)
for the output devices, which probes both directions of every name; a single duplex name (a `plug` PCM on one
loopback subdevice) is then found busy and the output is reported "not found". Two names that reach the two
directions separately work.

**Tested** (2026-12-27): Ion HF 0.1.0-beta.1 (the owner's tree; built with Rust 1.101, the crate needs 1.95), two
instances on one computer joined by the ALSA loopback driver (A plays on loopback 0/sub 2 and hears 0/sub 3; B plays
on 1/sub 3 and hears 1/sub 2), each driven by a Signum with `--vara-modem 127.0.0.1:PORT,modem=hf,bw=2300`, CW ID off
at the modems. The sync was a 50 kB random file and 11 kB of text (62.4 kB):

| Ion HF | First sync | Delta sync (200 bytes changed in the big file, one new 880-byte file each way) | Speed reached |
|---|---|---|---|
| 0.1.0-beta.1, 2300 Hz | 113, 117, 124 s in three runs (the same files), identical at both ends; 485 B/s measured by the transport | 51 s, identical | level 16 (the top of Ion's ladder) most of the time |

Signum set the modem up (`MYCALL`, `BW2300`, `LISTEN ON`), called, and the sync ran over the data port unchanged;
the `BUFFER` counts and `PTT`/`BUSY` lines needed nothing special. Ion keeps a quiet link alive with an
idle check-in every 10 s on the air; the orderly `DISCONNECT` after the sync still ends the link within seconds.
Not tried: a real radio, 500 Hz (`BW500`), Ion's broadcast groups and nets (not part of a link).

### VardeFM (VARA FM's protocol)

VardeFM (Rust, `notepid/vardeFM`) is an open-source data modem for FM radios that speaks VARA FM's host protocol
on 127.0.0.1:8300/8301 (`VERSION VardeFM 0.3.3`). It is a **VARA FM** adapter for Signum (`modem=fm`, no `bw=`);
no change to `--vara-modem` was needed. Both stations must run VardeFM, in the same `--mode` (it does not talk to the
original VARA FM on the air).

```
vardefm modem --audio-in "USB" --audio-out "USB" --ptt cm108     # narrow mode (a radio's mic/speaker): about 420-2670 Hz
signum --vara-modem 127.0.0.1:8300,modem=fm                      # address book:  N0XYZ  vara-fm
```

**Tested** (2026-12-27): VardeFM 0.3.3 (the owner's tree, built with Rust 1.101), narrow mode, two instances on the
loopback as for Ion (`--audio-in h2ai --audio-out h2ao --ptt none` and the other pair, `--port 18320` / `18330`), a
Signum on each with `modem=fm`. Same files as above (62.4 kB):

| VardeFM | First sync | Delta sync | Speed reached |
|---|---|---|---|
| 0.3.3, narrow | 85 s, identical at both ends; 664 B/s measured by the transport | 12 s, identical | 64QAM 5/6 (the top level) |

Not tried: wide mode (needs a 9600 data port), digipeaters (`--digi`), a real radio.

## ARDOP (ardopcf)

**Tested with ardopcf 1.0.4.1.3** (the open ARDOP modem by Rick Muething KN6KB, John Wiseman GM8BPQ, Peter LaRue and the ardopcf
authors, [github.com/pflarue/ardop](https://github.com/pflarue/ardop); discontinued by its maintainer, still the ARDOP modem in
use). The release tag and its 8-commit-newer HEAD (e27af04) both identify as `ardopcf_1.0.4.1.3` and both carried a sync.

```
ardopcf 8515 hw:Loopback,1,0 hw:Loopback,0,0          # the modem: command port 8515, data port 8516, capture and playback devices
signum --ardop-modem 127.0.0.1:8515,bw=2000,call=N0XYZ  # Signum drives it
```

`--ardop-modem [HOST:]PORT[,bw=200|500|1000|2000][,call=CALL][,window=N]`, repeatable. `PORT` is ardopcf's command port (data is
`PORT + 1`; its default is 8515); `bw` is sent as `ARQBW <n>MAX` (default 500: **both stations must allow a common bandwidth**,
a 500 Hz station and a 2000 Hz one connect at 500; `REJECTEDBW` ends the call with that reason); `call` is the call sent as
`MYCALL` (default the station's call: ARDOP wants 3 to 7 letters and digits and an optional `-SSID`); `window` is how many bytes
may be outstanding at the modem (default 2048). Address-book kind `ardop`: `W1ABC ardop [W1ABC-1][@127.0.0.1:8515]`.

**Signum is the client** and speaks only ardopcf's documented host interface (its `Host_Interface_Commands.md`): it sends
`VERSION` first, then `PROTOCOLMODE ARQ`, `MYCALL`, `ARQBW`, `LISTEN TRUE|FALSE` (only while listening for sync or chat calls),
`ARQCALL <peer> 10`, `DISCONNECT`, `ABORT` and `BUFFER`; it reads `CONNECTED <call> <bw>`, `DISCONNECTED`, `BUFFER`, `NEWSTATE`,
`PENDING`, `TARGET`, `BUSY`, `PTT`, `STATUS`, `FAULT`, `REJECTEDBW` and `REJECTEDBUSY`. The data port carries the sync stream:
host to modem `[u16 big-endian length][bytes]`, modem to host `[u16 length][3-byte tag][bytes]`, of which only the `ARQ` tag is
the link's (`FEC`, `ERR` and `IDF` frames are dropped). Over the air the modem is a real ARDOP modem, so the far station must be
ARDOP too. One link at a time per modem.

**Detection.** The first thing sent is `VERSION`, and nothing else until the answer is `VERSION ardopcf_...`. A program that
answers anything else is refused by name and left alone (tried again every 30 s): a VARA modem (`WRONG`) is told to use
`--vara-modem`; Signum's own `--ardop` server (`VERSION <signum version>`) and other TNCs are named as "not ardopcf"; a port
that says nothing for 6 s "does not answer VERSION". The Sync tab's transport state shows the modem's version, state
(`NEWSTATE`), PTT, BUSY and BUFFER.

**Do not confuse it with `--ardop PORT`** ([Connections](connections.md#the-ardop-interface-ports-8515-and-8516)), the
opposite direction: Signum's own *server* that lets Pat use Signum's P1-P3 modes as if it were an ARDOP TNC. `--ardop-modem`
points Signum at somebody else's ARDOP modem and never at Signum's own `--ardop` ports; a station started with an
`--ardop-modem` on its own `--ardop` command or data port (the same machine and port) refuses to start and says so.

How the link behaves is as for [VARA](#vara-protocol-modems): no more than `window` bytes outstanding at the modem
(`BUFFER n` is ardopcf's count, which falls as frames are acknowledged; Signum also polls `BUFFER` every 2 s), **`DISCONNECT`
only once everything has been given and `BUFFER` has reached 0**, `ABORT` when a sync or a call is stopped (no new call until the
modem has answered), an incoming connect answered only while listening, and the ports reconnected every 5 s, with the set-up
sent again, when ardopcf goes away. The throughput prior is a guess by bandwidth (15, 40, 80, 130 B/s for 200, 500, 1000, 2000 Hz),
replaced by the measured rate after the first sync of 4 kB or more.

**Tested with two real ardopcf modems** (2026-12-27, no radio: both on one computer joined by the ALSA loopback card, ardopcf's
`-m` unused, PTT never keyed), each driven by a Signum comms build with `--ardop-modem 127.0.0.1:PORT,bw=2000`
(`tests/ardop_transport_test.py`): a first sync of 61.5 kB (a 50 kB random file, 10 kB of text, 1.5 kB at the other end, and a
message each way) took 445 s with the 1.0.4.1.3 release (about **138 B/s**; 401 s, 153 B/s, with the newer HEAD, though another test's script briefly sent commands to those two stations during that run, so take its figure loosely) at 2000 Hz, no noise, and was identical at both ends; a delta sync
(one edit, one 800-byte file, a message each way) called the other way, an incoming connect at the first station's modem, took
73 s (both builds), identical. Both over `ardop` (rf). A stand-in ardopcf (`tests/ardop_modem_test.cpp`) covers the parser, the framing at every
cut point, the window and the orderly end, aborts, refused calls, the modem vanishing and returning, and the refusals above.

Known limits: **ardopcf does not bind its ports to loopback** (it listens on every address and has no option to change that):
firewall it, or run it only on a trusted machine. Building ardopcf with GCC 14 (Debian 13) fails in `lib/rawhid/rawhid.c`
(an int-conversion error that GCC 14 made fatal): `make CFLAGS="-g -MMD -Wno-int-conversion"` builds it, and the code is for
CM108 PTT only. 500 Hz links moved about a third of the 2000 Hz rate (about 40 B/s). An ardopcf with `-p`/`-c` (PTT, CAT) keys a real radio:
Signum never sends it anything about the radio.

## Other modems looked at

Tried on 2026-12-27 and not usable as a transport, for the reasons below. Also looked at and not modems, or with no
byte-stream link for Signum to use: Hush (a text-only JSON prototype), RadioPost (an e-mail program that uses modems),
hermes-net (the HERMES network layer around Mercury), packet.net (an AX.25 node; Signum reaches packet through Dire
Wolf) and PC-ALE (ALE only, no data link).

### ProjectUltra (not working in the loopback test)

ProjectUltra (C++, `secup/ProjectUltra`, `ultra_tnc` on TCP 8300/8301, `VERSION 0.6.4.5`) speaks VARA's commands
and **connects and moves a few bytes** with Signum's adapter and with a plain host client (a 65-byte message
arrived intact), but **no sync completed**, and bulk data (6 and 20 kB written straight to the data port, no Signum
involved) was not delivered in 80 s and 300 s. Tried: the owner's tree (0.6.4.5, `-O3`), the release tag
`v0.6.4.5-pre-alpha` (`7c80eba9`), and the tree rebuilt with `-march=native`; the same result each time. What
happens: `ultra_tnc`'s main thread runs at 100 % of a core in the tone-burst ACK detector
(`ToneBurstDetector`, `gridPrefixSums`, 93 % of its CPU in `perf`), the receive FIFO overruns ("Consumer can't keep
up", dropped audio), the TX stall guard drops the transmit queue ("TX audio stalled: 374080 samples queued, none
played for 1000 ms") and the link retries. The build computer's CPU is a 2.7 GHz Xeon E5-2680 (Sandy Bridge, no
AVX2) and the modem was the only load on its cores.

**Retest on a faster machine (2026-12-27, i7-9700, 3.0 GHz, AVX2, 8 cores; release tag `v0.6.4.5-pre-alpha`, release build, two
`ultra_tnc` on cores 4-7 joined by the ALSA loopback): it still fails, so the CPU is not the whole cause.** Each modem
ran at 15-40 % of one core, not 100 %. The host link connected (`CONNECTED TESTA TESTB 2300`, mode OFDM-CHIRP QPSK
R1/2), but **0 of 20000 bytes written to A's data port reached B in 200 s**. Warnings seen: `searchForSync: CURSOR
AHEAD OF LIVE ... Impossible state; re-anchoring` (listener, at start), `LOAD-SHED 636624 samples (13.3 s)` (search fell
behind live, with the CPU not busy), `OFDMChirpWaveform: Unsupported modulation 2, using QPSK`, and in an earlier
attempt with the first audio wiring (a mis-routed loopback, since fixed) `ChirpSync: Rejecting detection: CFO=-764 Hz`.
A tone test through the same ALSA wiring showed a clean 1000 Hz tone at the far end. HEAD was not rebuilt.
The project documents an open real-time overrun bug (`BUG-GUI-RX-CONSUMER-STALL-OVERRUN`) and calls itself pre-alpha. Not carried. Start line
used (ALSA default device mapped to the loopback pair by an `asound.conf`, the SDL names are not selectable):
`ultra_tnc --audio-output Default --audio-input Default --callsign N0ABC --port 8300`.

### FreeDATA (not usable: its socket interface changes the data)

FreeDATA (`DJ2LS/FreeDATA`, Python server, `VERSION FREEDATA`) has a VARA-style "socket interface" (`[SOCKET_INTERFACE]
enable = True`, `cmd_port`, `data_port` = the next one; **marked "WORK IN PROGRESS" in its source**). It connects
(`CONNECTED` on both ends, over the loopback) and carries text, but **its data port is not a byte stream**:
`socket_interface_data.py` appends a `\r` to every chunk it hands to the client (`sendall(data + b"\r")`), and the
receive path strips trailing whitespace, so 65 bytes sent (`hello from A\n` x 5) arrive as 64 bytes plus `\r`. A Signum
sync (binary frames) cannot survive that, and a sync started over it stalled after the first frames. The same
file is in the release v0.17.8 and in 0.18.2 (the owner's tree), so there is no release to fall back to; Signum
cannot work around it (the chunk boundaries are not visible on a TCP stream). Not carried.

### hfmodem (not carried yet: its station needs a rig and a self-heard output)

hfmodem 0.10.1 (`pip install --pre hfmodem`; Saul St John, W9SSJ) is a station framework whose `kestrel` modem has a
VARA host port (`VERSION 4.9.0.KestrelOpen`, from its documentation) and whose `shrike` modem has a PACTOR host on a pty that emulates an
SCS PTC (`host = "ptc"`), so both could be driven by `--vara-modem` and `--scs-modem`. It was **not** brought to a
sync. The station refuses to start without a rig it can key (`[rig] cat = "none"` needs `transmit = false`; a
dummy `rigctld -m 1` and `backend = "vox"` satisfy the loader) and runs a preflight that, besides a capture-only check
(which needs a live, non-silent input and a normal-priority process: under `nice` the capture overflowed), measures
its own output heard on its own input (the "ADC to DAC" offset). Two stations joined output-to-peer-input by the
loopback never hear themselves, and the preflight ended with `own exceeded its 40 s admission budget`. A loopback
that returns each station's own audio and also carries the peer's would be needed; not attempted.

## An external SCS modem (PACTOR)

**Tested against emulations only, not yet against real SCS hardware.** No PTC or P4dragon was connected to
anything for this; see [what was tested](#what-was-tested-with-an-scs-modem) below.

```
signum --scs-modem /dev/ttyUSB0,115200,8N1,rtscts                  # a PTC-IIusb on Linux, hardware flow control
signum --scs-modem /dev/serial/by-id/usb-SCS_PTC-IIusb-if00-port0  # the same, by a name that survives re-plugging
signum --scs-modem COM3,57600,8N1                                  # Windows (COM10 and above: COM10, or \\.\COM10)
signum --scs-modem /dev/ttyS0,115200,8N1,call=N0XYZ-2,level=3,init=/etc/signum/ptc-init.txt
```

`--scs-modem [scs:]PORT[,SPEED][,FRAME][,FLOW][,dtr=on|off][,rts=on|off][,call=CALL][,channel=N][,level=N][,init=FILE][,window=N]`,
repeatable (one adapter per modem), also `scs-modem = ...` in the [settings file](options.md#the-settings-file) and on
the Configure tab's network card (one modem there). The `scs:` in front is optional. After the port, in any order:

| Word | Meaning | Default |
|---|---|---|
| `SPEED` | 300, 600, 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800 or 921600 | 115200 |
| `FRAME` | data bits, parity, stop bits: `8N1`, `8E1`, `8O1`, `8N2`, ... (parity N, E, O, M mark, S space). The modem's host mode is binary, so **8 data bits** are required; `7E1` and the like are refused with a reason | `8N1` |
| `FLOW` | `none`, `rtscts` (hardware) or `xonxoff` (software; risky in binary host mode, where 0x11 and 0x13 are data: only if the modem is set up for it) | `none` |
| `dtr=`, `rts=` | the lines' state after opening (`rts=` is refused with `rtscts`, which drives RTS itself) | on, on |
| `call=` | the call sent as `MYcall` (up to 9 characters) | the station's call |
| `channel=` | the PACTOR channel in host mode (`PTCH`), 1-31 | 31, as Pat uses |
| `level=` | sent as `MYLevel N`: the highest PACTOR level the modem may use (on a Signum modem, 4 is GQTor) | the modem's own setting |
| `init=` | a file of terminal-mode commands sent after Signum's own and before host mode, one per line, `#` comments (for example `TONES 4`, `MAXErr 35`); `JHOST` lines are skipped | none |
| `window=` | how many bytes may be in the modem and not yet sent (256-16384) | 1024 |

Linux: any device path works (`/dev/ttyUSB0`, `/dev/ttyACM0`, `/dev/serial/by-id/...`); the user needs to be in the
`dialout` group (the error says so). The port is opened exclusively (`TIOCEXCL`), so Pat or a terminal program cannot
open it at the same time by accident. Windows: `COM1` to `COM256` (opened as `\\.\COMn`, so `COM10` and above work),
through the Win32 comm API (`DCB`, `COMMTIMEOUTS`); that code compiles (MinGW-w64) but has not been run on Windows yet.

**Signum is the modem's host here**, as Pat, Airmail or paclink are: the modem does PACTOR, its ARQ, the radio's PTT
and its own audio; Signum only sends it the sync stream. **Do not confuse it with `--pty`**, the opposite direction:
Signum *emulating* an SCS modem so that Pat and other host programs can use Signum's own PACTOR ([Connections](connections.md)).
A station started with `--scs-modem` on its own `--pty` (the same device, symbolic links followed) refuses to start and says so.

What Signum sends the modem (the commands Pat's PTC driver uses; the answers were checked against Signum's own emulation
of the reference firmware, itself checked answer by answer against the emulated V.4.1r firmware, and against that
emulated firmware directly):

1. **Out of any host mode a program left behind**: the CRC host-mode frame `JHOST0` (what Pat sends), then CR until the
   `cmd:` prompt; if none comes, the plain host-mode `JHOST0` and CR again. A modem that does not answer is tried again
   every 5 s (it may be off, or still starting).
2. **Terminal mode**: `MYcall CALL`, `PTCH 31`, `CMsg 0` (a connect text would arrive at the far station inside the sync
   stream), `MYLevel N` (with `level=` only), the `init=` file, `VERsion` (shown in the transport state). A refusal of
   `MYcall` or `PTCH` stops the set-up (it is retried, the reason shown); any other refusal is logged and the set-up goes on.
3. **`JHOST4`: CRC host mode** (WA8DED host mode with SCS's CRC: each frame `AA AA`, the channel, a command/data byte with
   the toggle bit, the length, the bytes, a CRC-16/X.25; `AA` inside a frame sent as `AA 00`; `AA AA AA 55` asks for the
   last frame again, either way). One request is outstanding at a time; an answer that does not come in 3 s is asked for
   again with the same toggle, and after 5 tries the modem is taken as gone (the link ends and the set-up starts again).
4. **In host mode**: `G` on channel 255 every 0.1 s while a link is up (0.5 s idle): which channels have something to
   fetch; then `L` on the PACTOR channel (frames not yet sent, frames not yet acknowledged, the link state); `G` on the
   channel to fetch link texts (`(31) CONNECTED to CALL`, `(31) DISCONNECTED fm CALL`) and link data; `G3` on channel 254
   (the status block: the status byte, and in its second byte the **PACTOR level** of the link, shown as `P1` to `P4`)
   when channel 255 says it changed and every few seconds; `C CALL` to call; `D` to end in order, `DD` at once; `%I`
   to break in (below); link data in frames of up to 256 bytes.
5. When the program ends: `DD` if a link is up, then `JHOST0`, so the modem is left in terminal mode for the next program.

How the link behaves:

- **Calling**: `C CALL`. The link is up on `CONNECTED to`; a call that the modem reports as ended (`DISCONNECTED`,
  `LINK FAILURE`, `BUSY`), or whose state goes back to disconnected after its set-up, fails with that reason; 180 s
  without an answer gives up (`DD`).
- **Incoming calls**: the modem answers calls to its `MYcall` by itself in standby; no host-mode command that keeps it
  from answering could be confirmed here. Signum takes the link when it is listening for sync or chat calls, and ends it at
  once (`DD`) when it is not, or while the last link is still ending.
- **Turns**: PACTOR is half duplex, and a modem in host mode does not hand the link over by itself (the reference
  firmware with `PDuplex` off): the station that is sending keeps the link, idling, while the other's reply waits in its
  modem, and the sync stalls. So Signum **breaks in** (`%I`, at most once every 4 s) when the status byte says this
  station is receiving (its bit 3, "sending", clear), bytes Signum gave the modem (not a frame the modem queued itself)
  or more of them are waiting, and the other side has nothing more: the status byte's low bits say IDLE (3), as the
  emulated reference firmware reports it, or no link data has come for 4 s (for a modem that does not report IDLE,
  such as Signum's own emulation). The station that has
  finished sending does nothing: the other breaks in when it has something to say. (`%I` is the break-in Signum's own
  emulation of the modem accepts; that real firmware takes it the same way in host mode could not be confirmed here.
  `breakins` in the transport state counts them.)
- **Back-pressure**: no more than `window` bytes are given to the modem before its `L` answer says they were sent (each
  unsent frame counted as 256 bytes). The orderly end (`D`) is sent only when everything was given, sent and
  acknowledged (`L`: no frame unsent, none unacknowledged): a sync must not end before its last frame arrived. After 60 s
  without the end, `DD`; after 90 s the link is taken as ended. Stopping a sync sends `DD`.
- **No link data during the P1 set-up**: for the first 10 s of a link, while the status block still says level 1,
  Signum gives the modem nothing. `CONNECTED` comes at the P1 set-up of a P2/P3 link, before the switch, and an SCS
  modem codes the bytes it takes then the P1 way (only the `0x1C` escapes: a literal `0x1D`, no run-length coding)
  though it sends them in P2/P3 packets, where every receiver, an SCS modem's own included, reads `1D x n` as a run of
  `n` copies of `x`: binary data given that early arrives garbled. Seen with the emulated reference firmware
  (calling a Signum modem, and calling a second emulated firmware: the same garbled bytes at both); data given once the
  status block says level 2 or more arrived intact. A link still at level 1 after 10 s is a P1 link and gets its
  data then; with `level=1`, or a modem that gives no status block, there is no wait.
- **Errors** go to the transport's status (`transport_state`: `phase` closed / starting / setting up / host mode,
  `serial`, `identity`, `call`, `channel`, `mylevel`, `level`, `listening`, `busy`, `status_byte`, `unsent`, `links`,
  `calls`, `incoming`, `resends`, `breakins`, `error`) and to the log: a port that cannot be opened (no such device, no permission,
  in use), no prompt, a refused command, a modem that stops answering, a pulled USB cable (the port reads an error: the
  link ends with that reason and Signum opens the port again every 5 s).
- **To see what a modem says**: `SIGNUM_SCS_TRACE=1` in the environment puts every host-mode request and answer
  in the log (polls with nothing to report left out; link data shortened to 80 bytes). Useful with real hardware.
- The throughput prior, **150 B/s, is a guess** (PACTOR runs from tens of bytes per second at P1 to a few hundred at P3,
  more at P4); it is replaced by the measured rate after the first sync of 4 kB or more.

Facts that could not be confirmed without real hardware, so Signum does not depend on them: whether every firmware
accepts `CMsg 0` (a refusal is only logged); what the status block's bytes mean on a P4dragon (the level byte is shown
as reported, 1 to 4; the busy flag is read from the status byte's mode bits as Signum's emulation sets them); the exact
link-status texts of every firmware (Signum also follows the `L` state, so a link is seen up and down without them);
the plain host-mode `JHOST0` fallback (only for a modem another program left in `JHOST1`); `%I` as the host-mode break-in
and the status byte (bit 3 "this station is sending", low bits 3 "idle"), which match Signum's emulation and the
emulated PTC-II firmware (status bytes 0xAA/0xAC while sending, 0xA2 while receiving were seen from it) but not
checked against a P4dragon.

### What was tested with an SCS modem

All without a radio and without real SCS hardware (`tests/scs_transport_test.py` and `tests/scs_modem_test.cpp`):

- **Two Signum modems as the SCS modems**: two Signum programs, each with its host interface (its emulated PTC) on a pty,
  joined by audio over FIFOs in real time, carrying a PACTOR link. A station of the `all` build and one of the `comms`
  build each drove one of them through `--scs-modem PTY,115200,8N1`: a sync each way (each side called once, so each
  modem also answered an incoming call), files both ways, a delta, and a text message each way in each sync.
- **The emulated reference unit as one SCS modem**: the PTC-II firmware running in the emulator (`$GATES_EMU`,
  `ptc2run --pty-link`, its terminal serial port on a pty), joined by audio to a Signum modem; two `comms` stations drove
  the emulated unit and the Signum modem, with the same syncs and messages both ways. The emulated firmware took
  Signum's whole set-up (it answers `VERsion` with `PTC-II ... PACTOR - Level-III`), CRC host mode, the call, the
  `CONNECTED` text, the `L` and status answers, `MYLevel 2`, and answered an incoming call. **The sync in which the
  emulated unit answered a call from the Signum modem passed** (folders identical, a message each way; at P3 twice, at P2 once).
  The sync in which the emulated unit called failed in every run until Signum waited for the end of the P1 set-up
  before giving the modem data (above): the bytes given at once came out of the far Signum modem with a `1D 95 13`
  read as nineteen `0x95`, exactly as a second emulated unit delivers them (`tests/emu_binary_rx_test.py`).
- The serial settings, the framing (CRC, stuffing, answers cut anywhere in the serial reads, noise, a damaged answer,
  the resend request), the options, the refusal of the station's own `--pty`, the address book's `pactor` lines.

Not yet: a real PTC-II, PTC-IIex, PTC-IIusb, PTC-IIIusb or P4dragon; any of them over a radio; PACTOR-4; a real RS-232
port or USB serial adapter (the tests used ptys, which have no modem lines, speed or flow control); Windows.

## KISS modems (modem73, Dire Wolf, KISS TNCs)

Beacons go through a KISS modem, Dire Wolf's AGW port and a VARA FM / XARA FM modem's KISS port (`kiss=8100` on
`--vara-modem`), never HF: [Beacons](beacons.md). `freq=KHZ` on any of the three says where its radio is.

```
signum --kiss-modem 127.0.0.1:8001,mtu=510                         # modem73 on this machine (its default KISS port; 512-byte OFDM frames)
signum --kiss-modem 127.0.0.1:8001,call=N0XYZ-5                    # Dire Wolf's KISS-over-TCP port (KISSPORT 8001)
signum --kiss-modem /dev/ttyUSB0,9600,enter=kantronics,txdelay=30  # a Kantronics KPC-3+ in terminal mode: into KISS, and back out at the end
signum --kiss-modem /dev/pts/7                                     # Dire Wolf's KISS pseudo-terminal (direwolf -p), or a TNC already in KISS
```

`--kiss-modem [HOST:]PORT[,KEY=VALUE...]` (KISS over TCP) or `--kiss-modem SERIAL[,SPEED][,FRAME][,FLOW][,dtr=on|off][,rts=on|off][,KEY=VALUE...]`
(a serial port: a device path, `COMn`, `\\.\COMn`, or `serial:NAME`; the serial words are those of
[`--scs-modem`](#an-external-scs-modem-pactor), here with a default of **9600**, 8N1, no flow control). Repeatable (one
adapter per modem); address-book kind `kiss`.

| Key | Meaning | Default |
|---|---|---|
| `call=` | this end's AX.25 call (1-6 letters and digits, SSID 0-15): what the far end addresses, and the source of every frame sent | the station's call |
| `mtu=` | the largest KISS frame payload (the whole AX.25 frame) to send, 64-8192. **modem73: its `payload_size` minus 2** (510 in its default OFDM modes, 170 in the short RDM modes); modem73 cuts a longer frame short, which the link would never get through. The two ends use the smaller of the two | 256 |
| `window=` | frames in flight before an acknowledgement, 1-32 | 8 |
| `rate=` | bytes/s assumed before anything is measured (the first timeouts, and the transport's prior for the Hub) | 150 |
| `kport=` | the TNC's KISS port (the high nibble of the type byte), 0-15 | 0 |
| `txdelay=`, `persist=`, `slottime=`, `txtail=` | KISS parameters sent once when the modem is reached, 0-255 in KISS units (10 ms; persist = p × 256 - 1). Not sent unless given (modem73 ignores them: its own settings rule) | not sent |
| `enter=` | serial only: `kantronics` sends `INTFACE KISS` and `RESET` to a TNC in its terminal mode (`kantronics-old`: `KISS ON` and `RESET`, for older firmware), waits 4 s for the reset, then speaks KISS. **When Signum ends it sends `C0 FF C0`**, which takes a Kantronics back to its terminal mode, but only if Signum put it into KISS: a TNC that was in KISS before is left in KISS | `none` |

**Why Signum's own link.** modem73 (by RFnexus; OFDM modes built on Ahmet Inan's aicodix modem, plus its own ROBUST
and MFSK modes) has **no connected or ARQ mode**: its KISS port (8001) moves single data frames, unconnected, with no
retries, and its control port (8073, JSON) only reports and configures. Its `fragmentation` option splits a long frame
but resends nothing, and its changelog names an "integrated ARQ system" as future work. Dire Wolf's KISS port and
KISS TNCs are the same: frames, no link. So Signum runs a small selective-repeat ARQ of its own inside the frames
(`src/transport/kiss_arq.hpp`), and **the far station must be Signum**: an AX.25 connected-mode program (a BBS, a
packet terminal) does not understand it. For AX.25 connected mode through Dire Wolf use [`--agw`](#ax25-packet-through-dire-wolf).
Nothing of modem73, Dire Wolf or any other code base is copied: they are driven through KISS only.

**Real Kantronics hardware is untested.** No KPC-3, KPC-3+ or KAM was reachable. The `enter=` sequence, the KISS
parameters and the closing `C0 FF C0` were checked byte for byte on a pseudo-terminal, and the serial path carried real
syncs through Dire Wolf's KISS pseudo-terminal (below), but no real TNC, serial line or radio was involved.

### The frame format (version 1)

Each packet is one KISS data frame (`C0`, the type byte `port << 4`, the frame with `C0` and `DB` escaped, `C0`) holding
one **AX.25 UI frame**: destination and source address (6 shifted characters and an SSID each, the C bit set in the
destination), control `03`, PID `F0`, then the info field below. AX.25 so that Dire Wolf and KISS TNCs take it as any
other packet, and so that the source call identifies the station on the air. The info field is 8-bit clean and big-endian:

| Bytes | Field |
|---|---|
| 0-1 | `S` `K`: the magic (anything else is not this protocol and is ignored) |
| 2 | version: 1 (a CONN of another version is answered REJECT 3) |
| 3 | type: 1 CONN, 2 ACCEPT, 3 DATA, 4 ACK, 5 DISC, 6 DISC_ACK, 7 REJECT |
| 4 | flags: bit 0 POLL (answer at once) |
| 5-6 | session id, chosen at random by the caller (a frame of another session is never taken for this one) |
| CONN, ACCEPT: 7; 8-9 | window (frames, 1-32); mtu (the largest KISS frame payload this end takes) |
| DATA: 7-8; 9-10; 11-14; 15- | seq; ack; sack bitmap; the bytes |
| ACK: 7-8; 9-12 | ack; sack bitmap |
| DISC, DISC_ACK, REJECT: 7 | reason (REJECT: 1 busy, 2 not listening, 3 another version; DISC: 0 orderly, 1 aborted, 2 no such link) |

`ack` is the next sequence number expected (everything before it has arrived); bit *i* of the bitmap says `ack + 1 + i`
has arrived too. Sequence numbers are 16 bits and wrap. A DATA frame costs 31 bytes of header (16 AX.25, 15 Signum).

### How the link behaves

- **The call**: the caller sends CONN (POLL), again on its timeout (each time half as long again, 8 tries, 180 s in all).
  The called station answers ACCEPT with the smaller window and mtu of the two ends and is up; the caller is up on the
  ACCEPT (or on the first DATA of the session). A station not listening for sync or chat calls answers REJECT 2, one with a link
  up REJECT 1, so the call fails at once and the Hub tries the next transport. One link at a time per modem.
- **Data**: up to `window` frames in flight, POLL on the frame that fills the window, and then no new frame until the
  far end acknowledges something of that burst. An older answer, delayed in the modem queues, does not count; a window
  refilled frame by frame would make the far end answer every frame or two, and on a half-duplex channel it misses the
  next frame while it transmits. The receiver answers a POLL at once and otherwise acknowledges when the frames stop
  coming (1.5 × the longest recent gap between them: modem73 sends two frames, then listens), one ACK for the whole
  burst; a DATA frame going the other way carries the acknowledgement as well. Its own new frames wait while the far
  end is in the middle of a burst, and go when the burst ends, with the acknowledgement. A frame the bitmap shows
  missing behind a later one that arrived is sent again at once (selective repeat), and so is the POLL frame when the
  rest of its burst is acknowledged without it. When nothing comes back in time, the oldest unacknowledged frame is
  sent again with POLL, the timeout doubled (once), and after 8 such timeouts in a row the link is given up.
- **The timeout** is fitted to the link: a latency plus the bytes that may still wait in the modem over a rate, by least
  squares over the recent round trips (POLL frames sent once, no timeout since), plus four times the fit's error, 2-90 s.
  Before anything is measured: 6 s and `rate=`, or what the last link through the same modem measured. On half-duplex
  HF a timeout too short costs air time, so it errs long. Of a frame sent twice, which copy arrived is not known, so
  it is taken for the first (the frames sent in between are not resent on its account).
- Writes close together (0.5 s) go in one frame; frames are filled up to `mtu`.
- **An idle link** is probed (an ACK with POLL) after 60 s with nothing heard, and given up after 8 unanswered probes.
- **The end**: DISC once everything given has been acknowledged, answered by DISC_ACK (4 tries). A frame for a session
  this end does not have is answered DISC (reason 2), so a far end that restarted is noticed at once; stopping a sync
  sends DISC (reason 1). If the KISS port or the serial port goes away, the link ends with a reason and Signum tries
  the modem again every 5 s.
- The transport's status (Sync tab, `transport_state`) shows the frames in and out, the last station heard, and on a
  link the fitted rate and latency, frames sent, sent again and timeouts.

### What was tested with KISS modems

No radio and no air: two Signum stations, each with its own modem, the modems joined by an ALSA loopback
(`tests/kisslink.py`: keys exchanged, then a first sync of 64.5 kB of files, 60.5 kB A to B of which 50 kB random, 4 kB
B to A; a delta, one line edited and a 2 kB file new; a 50 kB file cut off part way and resumed). Trees compared file
by file after each sync.

| Modem | Settings | First sync | Delta | Resumed (50 kB, cut at ~18 kB) | Trees |
|---|---|---|---|---|---|
| modem73 v2.5.0-8-gaf5babb (KISS over TCP) | `--frame-auto`, OFDM QPSK 1/2 normal frames (512 B), CSMA defaults; `mtu=510` | 773 s (83 B/s) | 87 s | 361 s | identical |
| the same | modem73 `--csma-burst 4` | 630 s (102 B/s) | 79 s | not run | identical |
| Dire Wolf 1.7, 9600 bd G3RUH, KISS pseudo-terminal (`-p`: the serial path) | defaults (`mtu` 256) | 95 s (679 B/s) | 22 s | 45 s | identical |

With modem73 the time is mostly modem73's own: each 512-byte frame is 2.6 s on the air, and by default it sends two
frames per turn and then listens for some 6-7 s (`--csma-burst 4` halves those pauses). No frame was lost on the
loopback; of 129 frames 6 were sent twice and there were no timeouts.

`tests/kiss_arq_test.cpp` (268 checks) runs the link over a simulated half-duplex channel (600 B/s, 0.4 s per frame
of turn-round) with losses, copies and reordering, and always ends with both streams identical:

| Channel | Rate |
|---|---|
| clean (window 8, 256 B frames) | 242 B/s |
| clean, window 16, 510 B frames | 308 B/s |
| 10 % of frames lost | 143 B/s |
| 30 % of frames lost | 24 B/s |
| 10 % duplicated | 242 B/s |
| 20 % reordered (up to 4 s late) | 205 B/s |
| all three, window 4 | 128 B/s |
| window 1 (stop and wait) | 117 B/s |

It also checks: an unanswered call ends (254 s), a far end gone in the middle of a transfer (down after 8 timeouts)
or while idle (after 8 probes), refusals (not listening, busy, a bad call), a lost ACCEPT, the KISS port lost and
reconnected, and, on a pseudo-terminal, the `enter=kantronics` / `kantronics-old` byte sequence, the KISS parameter
frames and the closing `C0 FF C0` (sent only when Signum entered KISS).

**Limits.** Both ends must be Signum. One link at a time per modem (a chat and a sync share it). A KISS modem gives no channel-busy or queue information over KISS, so
the timeout is learned per link (and carried to the next link through the same modem). Dire Wolf tries to decode
every UI frame as APRS and logs that this one is not: harmless, but **do not use an APRS frequency** (an iGate could
pass the frames on). Real Kantronics hardware, Windows serial ports and any real radio channel are untested.

## Training: simulated transports

A [training node](training.md) links only over TCP, and its address book gives each link a simulated kind,
`sim-hf`, `sim-vhf` or `sim-vara-fm` (`CALL sim-hf HOST:PORT [hours=H-H] [fail=P]`): the link is shaped to that
transport's speed, set-up time and latency at the speed dial (`instant`, `fast`, `real`), and the routing and the
displays treat it as that transport (RF, not the internet). A real station refuses `sim-*` lines; a training node
refuses every kind but `internet` and `sim-*`, and its TCP handshake refuses real stations and other training
networks (flag bit 3 of the preamble and the network name, mixed into the prologue).

## Getting through NAT: direct addresses and relays

Most stations sit behind home NAT, often carrier-grade NAT (Starlink, mobile), where no port can be forwarded.
The internet's job here is narrow (a head start for bulk files, never the only link), so the design is simple and
always works rather than fastest. Ideas from Tailscale's DERP relays and from TURN (RFC 8656); nothing copied.

**1. A direct address, said in the node record.** A station that can be called directly says where in its
[node record](nodes.md#what-a-record-holds) (field `r`): the addresses given with `--tcp-public HOST:PORT`
(repeatable, said as given), and by default (`--tcp-public auto`) the global IPv6 addresses it has when an
`internet` listener is on every address (`--tcp-listen internet:PORT`). `--tcp-public none` says nothing. A
private address (RFC 1918, loopback, link-local, 100.64/10, fc00::/7) is never found by itself, and one learnt
from someone else's record is never called: a record must not point a station at its own LAN (the environment
variable `SIGNUM_TCP_LAN_ADDRS=1` lifts that, for tests and for a mesh that is all one LAN; an address book line
is always called). Another station calls those addresses first.

**2. A relay.** A station with a public address can be a relay:

```
signum --relay-offer 7400 --tcp-public relay.example.org:7390     # record: @RELAY, ro relay.example.org:7400
signum --relay-offer 203.0.113.5:7400                              # the advertised address is the bound one
```

Its record carries the anycast label `@RELAY` and its address (`ro`), so relays are named destinations on the map,
and expire with their record like everything else: a relay that goes away drops off the map. A station behind NAT
that listens for internet links and has no public address (`--relay-use auto`, the default) picks a relay from
the map (one whose key is stored here first, then by call), keeps **one outbound connection** to it (TCP
keepalives every 30 s keep the NAT mapping open) and its record says `via` that relay. `--relay-use CALL` names
the relay (its address from the map), `--relay-use CALL@HOST:PORT` gives it outright, `--relay-use off` never
registers. A caller reaches it through the relay: the [hub](#which-transport-is-used) adds, for a peer whose key is
stored here, the record's direct addresses and then `relay:R@HOST:PORT` for each relay it is registered with; an
address book line can name one too:

```
N0AAA internet relay:K0RLY@relay.example.org:7400
```

**The relay is a pipe, never trusted.** The two stations' own Noise session runs **end to end through it**: the
relay passes bytes and sees only ciphertext (the call signs travel inside the encrypted handshake, as on a
direct link), and it cannot impersonate either end, because each end checks the other's key against the one
stored for its call sign exactly as on a direct link (tested: a relay that splices the caller to an impostor
holding its own key is refused, "not the one stored here").

**What the relay checks is who uses it**, so that it is not an open proxy. Every connection to a relay is a Noise
session of its own (the *relay control channel*, preamble flag bit 2: a relay's port and a station's own port never
answer each other's handshake). The client proves the key stored at the relay for its call sign, or the
transport key (`tk`) its valid node record carries; the client checks the relay's key the same way. Inside it:

| From | Line | Meaning |
|---|---|---|
| client | `REG` | register: reachable through this relay while the connection lasts (a second registration of the same call replaces the first) |
| relay | `OK` | registered |
| caller | `CALL TARGET` | connect me to TARGET |
| relay | `IN ID CALLER` | (on the registration) CALLER asks for you |
| target | `ACC ID` / `BUSY ID` | (a new connection) I take it / (on the registration) not now |
| relay | `S` record | on the caller's and the target's connections: from here on the relay passes bytes between them |

A refusal is the channel's `E` with the reason ("TESTB is not registered with this relay", "no key stored here
for ... and no valid node record of ... carries that key"). Limits (`--relay-offer PORT,clients=N,pairs=N,quota=MB`):
64 registered stations, 32 connected pairs, 16 handshakes at a time, 2000 MB a call a UTC day (both ends of a pair
count), 25 s for a target to answer. The relay logs call signs, times and byte counts, nothing else.

**Upgrade to direct.** The hub ranks a relayed way at half a direct one's assumed speed, so a direct address is
always tried first; a direct address that failed more than a day ago is tried again as if new. So when a station
gains a forwarded port or IPv6 (its record then says so), the next sync goes direct, and the relay stays the
fallback. Not done, on purpose: moving a live session from the relay onto a direct path, and TCP hole punching
(simultaneous open). Internet syncs are short sessions, so "next time direct" captures nearly all of the gain;
hole punching needs both ends' observed addresses and tight timing through the relay, and fails on exactly the
NATs that need it most (symmetric and carrier-grade), while the relay always works.

**Not yet:** registering with two relays at once (redundancy) and choosing a relay by measured round-trip time;
UPnP-IGD / NAT-PMP / PCP port mapping.

## WebSocket API

Requests (answer `{"type":"transport","event":"reply","id":..,"ok":..,...}`):

| Request | What it does |
|---|---|
| `transport_state` | adapters (TCP listeners, trust, key fingerprint, links, `relay`: `use`, `registered`, `relay`, `address`, `state` registered / connecting / waiting / idle, `why`, `calls_in`, `calls_out`, and on a relay `offer`: `advert`, `clients`, `pairs`, `connected`, `bytes`, `refused`, `last_refusal`, limits; each AGW port: connected, registered, links; each SCS modem: `phase`, `serial`, `identity`, `level`, `busy`, `links`, `error`; each ardopcf: `connected`, `identity`, `state`, `bw`, `listening`, `busy`, `ptt`, `buffer`, `links`, `error`), `reach` (what our record says: `direct`, `relay`, `via`; `map_relays`), the address book, the measurements |
| `transport_reload` | read the address book again |
| `transport_key` | this station's public key block and fingerprint |
| `transport_import` `{text, call?}` | store public key block(s) |
| `transport_verify` `{call, fingerprint}` | mark a stored key verified (the fingerprint must match) |
| `transport_bootstrap` `{call, minutes?}` | allow first contact with `call` (default 30 minutes) |
| `transport_modem_crypto` `{modem?, action, call?, fingerprint?, verified?, mode?, ack?}` | a wrol-xara modem's encryption, relayed to it: `action` `status`, `peers`, `peer` (`call`), `verify` (`call`, `fingerprint`), `unverify` (`call`), `replace` (`call`, the NEW key's `fingerprint`, `verified`), `mode` (`off`\|`aes`\|`pqc`; on needs `"ack":"NOT-AMATEUR"`). `modem`: the adapter's name, needed when there are several. The reply carries the modem's `crypto` object; the modem's answer follows in the transport state (`last_command`, `last_reply`) |

The `transport` stream (subscribe) posts `{"event":"state",...}` when anything above changes, and relay events:
`relay` (`event` registered / lost / refused, `relay`, `why`), on a relay `relay_client` (registered / gone, `call`),
`relay_pair` (connected / ended, `calls`, `bytes`) and `relay_refused` (`call`, `from`, `why`). `sync_state`
carries `via` (the transport of the running sync: `transport`, `detail`, `channel`, `rf`, `encrypted`,
`authenticated`, `signed`, `pq`, `sas`; over a wrol-xara modem that encrypts also `modem_crypto` aes\|pqc, `crypto_state`
none\|handshake\|secure\|failed and `verified`, with `peer_key` and `sas` the modem's), `trying` (the transport being called)
and `last_via`.

A VARA-protocol modem's entry in `transport_state` also has `crypto_setting` and `require_crypto` (its options) and
`crypto`: `null`, or for wrol-xara `{software, version, mode, trust, wait_s, can_change, fingerprint, state, peer,
method, protocol, sas, peer_fingerprint, peer_verified, reason, changed_key: null | {call, stored, presented},
last_command, last_reply, handshake_s, peers: {CALL: {call, fp, verified, changed, psk, psk_id}}}`. Fingerprints and
the SAS are in groups of four.

## Between stations that do not sync

The hub picks how to reach a peer; the [router](routing.md) picks which peer a [bundle](bundles.md) goes to next,
over every transport, from each sync session's contact history (transport, bytes, seconds, hour, normal end) and
the hub's statistics. An internet link carries only bulk bundles, and only where a mesh path (RF or LAN) exists
too.

## Not yet

- Chat and the keyboard link over an SCS PACTOR modem are built (the same link as a sync's) but untested (no modem
  here).
- VARA's own KISS-style broadcast mode for anything but beacons (`kiss=` on `--vara-modem` carries beacons only:
  [Beacons](beacons.md)); beacons through it are not yet tested against a real VARA FM or XARA FM.
- Every external modem over a real radio: so far all were tested on the ALSA loopback only.
