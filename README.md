# Signum

**Signum is two things in one code base: an HF data modem in software for Linux (P1, P2 and P3, compatible with the real hardware, plus a faster mode of its own, GQTor), and store-and-forward communications software (chat, file sync, messages, mail, forms and routing across a mesh of stations) that works the same over Signum's modems or anybody else's: VARA, XARA, ARDOP, Mercury, Data2G, Dire Wolf packet, KISS TNCs, SCS PACTOR modems, or TCP.**

![Signum's front panel during a P3 link](docs/images/gui-panel.png)

| ![The terminal front panel](docs/images/tui.png) | ![The LCD front panel on a 3.5-inch screen beside the radio during a P3 link](docs/images/lcd.jpg) |
|:---:|:---:|
| The same panel in a terminal | On a 3.5" LCD beside the radio (Raspberry Pi) |

![Signum mesh: three HF hubs over a USA map, each with VHF/UHF packet leaf nodes](docs/images/mesh-usa.png)

*The network Signum is built for: HF hubs joined by HF, each with VHF/UHF packet leaves (two of them one
operator's boxes on a LAN). N0AAA-1 sends a file to N0QQQ by call sign; the stations work out that it goes by
packet to the N0AAA hub, over HF to the N0CCC hub and by packet to N0QQQ, and pick another way when a link is
down. Fictional calls and sites ([Routing](#routing-like-ospf-for-links-that-come-and-go)).*

**Why Signum:**
- **No modem box.** A Linux computer (a Raspberry Pi 4 will do) and the radio's USB sound card replace a hardware
  HF modem. Pat and other Winlink programs use it exactly as they would the hardware, through a virtual serial
  port, and VARA-style and ARDOP-style programs through TCP.
- **Talks to the real thing.** P1, P2 and P3 links interoperate with the classic hardware modems and Winlink
  gateways on the air.
- **Faster between two Signums.** GQTor, Signum's own OFDM mode, adapts from a weak-signal M-FSK floor up to
  256-QAM and is several times faster than P3 on a good channel ([speed table](#the-speed-table)).
- **The modem is invisible.** Every feature (chat, sync, messages, mail, forms, routing, encryption) works over
  every modem Signum supports, so you use whichever modem suits your radio, location and conditions and lose
  nothing ([below](#the-modem-is-invisible)). Chat is for two stations linked directly to each other; it is not
  carried across the network's store-and-forward paths (send a message for that). `signum-comms` has no modem of its own at all, and runs on Windows
  too.
- **A network that finds its own way.** Messages, mail, files and forms to any station by call sign or label, hop
  by hop over HF, VHF packet, a LAN or (for bulk files only) the internet, with receipts back. Routing in the
  spirit of OSPF, rebuilt for links that meet once a night and stations that vanish for a week
  ([below](#routing-like-ospf-for-links-that-come-and-go)). Or switch it all off and run Signum as nothing but a
  modem.
- **Built to be watched.** A browser front panel modelled on the hardware, a terminal and an LCD version of it, a
  waterfall, and an API for everything.
- **Free software** (GPL-3), with optional encryption, built in and off until switched on, for links where it is
  legal.

This README describes **3.0.0-pre6**, the newest pre-release. The [user
guide](docs/md/README.md) documents everything below in detail.

## Contents

- [The modem is invisible](#the-modem-is-invisible) · [Routing](#routing-like-ospf-for-links-that-come-and-go) · [New in 3.0.0-pre6](#new-in-300-pre6) · [Status](#status-what-is-solid-and-what-is-not)
- [The modems](#the-modems): [hardware and radios](#hardware-and-radios), [P1/P2/P3](#p1-p2-and-p3), [GQTor](#gqtor-alpha), [the speed table](#the-speed-table), [programs that use the modem](#programs-that-use-the-modem)
- [The comms software](#the-comms-software): [modems it works with](#modems-it-works-with), [the network features](#the-network-features)
- [The three packages](#the-three-packages) · [Encryption and signing](#encryption-and-signing) · [Quick start](#quick-start) · [Documentation](#documentation)
- [Installing](#installing), [interfaces](#interfaces), [other features](#other-features), [accurate time](#accurate-time), [security notes](#security-notes)
- [Compatibility and trademarks](#compatibility-and-trademarks) and [VARA](#vara), [known issues](#known-issues), [earlier pre-releases](#earlier-pre-releases)
- [The name](#the-name), [development](#development), [other operating systems](#other-operating-systems), [licence](#licence), [third-party software](#third-party-software)

## The modem is invisible

The goal is that the modem stops mattering. All modes, all encryption and all features work over every modem
Signum supports, so the operator can swap modems for his preference, or for whatever works best with his
equipment, location and circumstances, with **no change in what he can do**, provided he has one or more peers to
connect to. A station with only a 2 m packet radio, one with an HF rig and an ARDOP or VARA-protocol modem, one with
a hardware PACTOR modem and one on a LAN exchange the same messages, files and forms, and the network routes
between them.

In practice nobody picks a transport. Each station keeps an address book of the ways it can reach its neighbours,
measures every link it uses (speed, reliability, the hours it works), and for each sync, chat or keyboard link
picks the best way at that moment, falling back to the next one when a call fails. `--use-modem` forces one modem
when the operator wants that. Picking a station in the Chat or Sync tab looks up its map entry (the modems and
frequencies it says it listens on, and when), selects that modem for the call and tunes the radio to the entry's
frequency (`--dest-tune all|own|off`; nothing is keyed, a link already up is never retuned); **Use my own modem and
frequency** overrides it for that station. Every external modem's panel has a **Disconnect** button, as Signum's own
does (one press ends the link in order, a second cuts it). Details: [Transports](docs/md/transports.md),
[Picking a station](docs/md/transports.md#picking-a-station-its-map-entry).

What works over every modem today (Signum's own P1-P3 and GQTor; the external modems: VARA-protocol modems such as
XARA, Mercury and Data2G, ardopcf, KISS modems and TNCs, Dire Wolf's AGW port, SCS PACTOR modems; and TCP):

| Feature | Over every modem? |
|---|---|
| File sync, messages and mail, forms, bundles and their routing, receipts, node records and aliases, bulletins, scheduled syncs, gateways | yes: they ride on the sync, which uses whichever transport it picks |
| Chat (Call & chat) and the keyboard link (Link Control's Connect) | yes, chosen the same way as a sync (since 3.0.0-pre5); over an external modem, Signum to Signum |
| Encryption (`--encryption on`) | yes (since 3.0.0-pre5): Signum's link encryption on its own modem, the modem's own encryption on wrol-xara, Signum's payload encryption on every other external modem, Noise on the internet; never clear text |
| Identity check (`--encryption verify`) and signing (`--encryption signing`) | yes |
| A link check | a sounding on Signum's own modem; a connect / PROBE / ACK probe over the others (since 3.0.0-pre5), into the same channel chart |

Not yet, or not by nature: one-time-pad encryption runs on Signum's own modem only; soundings as a broadcast
frame, ALE and the chart's HF measurements (offset, fading) are Signum's own waveform; Pat and other host programs
are pointed at the external modem itself, not through Signum; the telnet terminal's `C` uses Signum's own modem;
each modem's own settings (P-levels, GQTor rungs, a VARA modem's bandwidth) stay that modem's. The full table:
[What works over every modem](docs/md/transports.md#what-works-over-every-modem-and-what-does-not-yet).

## Routing: like OSPF, for links that come and go

N0AAA-1 should be able to send a file to N0QQQ without knowing how the plumbing in the middle connects. In
the diagram above that means 2 m packet to a hub in Colorado, 80 m to a hub in the Southeast and packet again; on
a night 80 m is closed, it means 40 m to the Upper Midwest first. Nobody configures that path. It is worked out
again at every hop, from what each station has measured, as links and paths come and go over days.

The idea is OSPF's, adapted to very slow links that connect only now and then:

- **Every station publishes one small record** (a map entry, the counterpart of OSPF's link-state advertisement):
  its key, position, labels and services, and each link it has really had, with the UTC hours it works in, its
  measured speed, its reliability and the day of its last contact. Records flood from station to station on the
  syncs that happen anyway, summary first; they are valid 7 days and renewed daily by a 175-byte envelope.
- **Each station computes its own routes** from that map, as OSPF does, but instead of the shortest path over fixed
  costs it looks for the **earliest expected delivery** over contacts that are periodic and slow: a link that
  meets at 03 UTC is worth nothing to a bundle that reaches it at 04. A link's weight fades with silence (halving
  every 3 days) and the link is gone after 21 days; there are no hello packets.
- **Store and forward, hop by hop.** Each station holds a bundle until the next has taken custody of it, and the
  sender keeps its copy until the destination's **receipt** comes back. A hop that does not take it in time is
  avoided for that bundle; a station that vanishes for a week costs time, not data. Each bundle carries its path
  and a hop limit, so maps that disagree between stations for days never make a loop.
- **Areas and the backbone** (OSPF's area 0): a station may name its area, and an HF hub may be a backbone node. A
  leaf then holds only its own area's records plus the **active list** (about 20 bytes a station: call, area, last
  seen, labels), sends traffic for another area to its area's nearest backbone node, and the backbone carries it to
  the destination's area. One backbone node per area works; two give an alternate. Without areas nothing changes.
- **What counts as the mesh:** every radio link and every **LAN link** (two Signums on one operator's network or
  VPN). The **public internet is only an accelerator**: it may speed up a bulk file along a path the mesh could
  carry, and never holds the mesh together.

In depth, with the OSPF comparison point by point and a worked example over several days (a band closing, a
reroute, a hub going away and coming back): [Routing](docs/md/routing.md). The records: [Node
records](docs/md/nodes.md). Two Signums on a LAN: [Signum instances over a LAN, WAN or
VPN](docs/md/transports.md#signum-instances-over-a-lan-wan-or-vpn).

## New in 3.0.0-pre6

Since 3.0.0-pre5. Most of it was tested in the simulator and on the loopback; the PACTOR-3 lockup fix was also tried
on the air. Each item is in full in the [release history](docs/md/releases.md):
- **PACTOR-3 between two Signums no longer locks up** on a break-in when the audio path is longer than Signum
  assumes (fix 300; the same in 2.10.0 and every 3.0.0 pre-release). The playback prime is now chosen from the
  measured audio loop (fix 301), and two Signums learn their real round trip from each other (fix 315). Fixes 300
  and 301 were tried on the air between two IC-7300s about ten miles apart.
- **PACTOR-3 receive:** a second detection on long packets and on memory-ARQ sums, and steady carriers (mains hum,
  a tuner-upper) subtracted. +17 % characters a minute over 96 simulated links, no kind of band worse. Receive side
  only, so a real SCS modem sees the same station.
- **GQTor under static:** stations no longer key into a burst they should have heard. +19 % characters a minute over
  152 paired simulated links (noisy urban +52 to +74 %), and link CPU −13 %. The receiver uses 18 % less CPU too.
- **GQTor direct calls:** two stations calling each other at the same moment link at once; the lower call sign
  answers. Before, each ignored the other until both gave up.
- **GPS on the front panel:** latitude, longitude, speed, course, altitude, fix, satellites and the 8-character
  Maidenhead locator, read from gpsd by default and shown only while gpsd answers. gpsd sets the station's position
  only with `--position-from-gps on` (**a change**: `--gps` used to do that).
- **The GUI:** audio cues (chat and sync connections, chat received and acknowledged, mail, messages, files), each
  switchable; a button that folds the front panel to its top row of lamps; an emoji picker in Chat; times on chat
  notices; a smaller Disconnect button.

## Status: what is solid and what is not

| Part | Status |
|---|---|
| **P1, P2, P3 modem** (serial port, VARA-style and ARDOP interfaces, Pat) | Stable. Tested on the air against real hardware modems and Winlink gateways, and against a software emulation of the reference firmware. |
| **Chat and file sync** between two Signums | Has run for many hours between two stations on a loopback pair, syncing every five minutes; also over TCP; on the loopback, syncs over every external modem below. |
| **GQTor** (Signum-to-Signum only) | **Alpha, off by default.** Tested on the bench and in simulation, not over a real HF path. Its waveform may change between versions. See [GQTor](#gqtor-alpha). |
| **The 3.0.0 network features** (messages, mail, post offices, routing, areas, LAN links, forms, gateways, scheduler, soundings and probes, positions and map, training) | **New, believed to work.** Every feature has its own tests, but most have only run between stations on one computer or a local network, not across a real network on the air. Not every feature has been tested in every scenario. |
| **Internet mail** (the mail gateway) | **Incomplete, untested with real mail servers, still in development.** Mail between Signum stations does not depend on it. |
| **ALE** | Alpha. Not yet tried on the air. |
| **External soundcard modems and TNCs** (XARA, Mercury, Data2G, Aether, Ion HF, VardeFM, ARDOP, modem73, Dire Wolf, KISS TNCs) as transports | **Tested over a loopback, not yet over a radio** ([the list](#modems-it-works-with)): sync with each; chat, the keyboard link and Signum's payload encryption with Dire Wolf, ardopcf and XARA. VARA itself is untested (Windows only); believed to work, since the others answer its host protocol the same way. |
| **Dire Wolf packet** | Tested through a loopback only, not with real radios yet. |
| **An external SCS modem** (PTC-II, PTC-IIex, PTC-IIusb, PTC-IIIusb, P4dragon on a serial port, as a transport for sync, messages and mail; Linux and Windows) | **New, untested with real SCS hardware.** Tested over ptys against Signum's own emulation of the modem (passes) and against the emulated reference firmware (it answers a call and syncs; when it calls a Signum modem the data arrives changed, an open problem between the two modems). The Windows serial code compiles but has not been run. See [Transports](docs/md/transports.md#an-external-scs-modem-pactor). |
| **Winlink** | Signum is the *modem* for Winlink (Pat or Winlink Express runs the session over it). Becoming a full Winlink client is a future goal; it needs the Winlink Development Team's approval, and the team has paused certifying new clients. See [What's new in 3.0](docs/md/whats-new-3.md#future-a-full-winlink-client). |

What has and has not been tried is spelled out in [What's new in
3.0](docs/md/whats-new-3.md#how-far-it-has-been-tested). Please report what
you find.

## The modems

Signum's first half is a **software HF modem**: P1, P2 and P3, compatible with the hardware modems and Winlink
gateways on the air, and GQTor, Signum's own faster mode between two Signums. It is in `signum-modem` and
`signum-all`. Host programs (Pat, Winlink Express, anything written for a hardware P1/P2/P3 modem, a VARA HF
modem or an ARDOP TNC) drive it as they would those.

### Hardware and radios

- A Linux computer with ALSA. **A Raspberry Pi 4 (64-bit OS) is the slowest
  supported computer**; any current x86-64 machine works ([measured
  details](docs/md/performance.md#minimum-hardware)). A Pi 3 has not been
  tested and is very unlikely to work.
- **On a Pi 4 you WILL need a heat sink and a fan.** Without one, the code
  starts shedding functionality as the CPU overheats, and finally stops
  responding to incoming transmissions until it cools.
- The modem needs fairly substantial CPU: it uses several cores to encode and
  decode within tight tolerances, and wants real-time priority (the packages
  and `make install` set it). Do not expect it to run well on a Pi 4 that
  also runs a desktop and a web browser. Run headless and use the GUI from
  another computer.
- Timing is critical (it is the protocol itself, not the implementation):
  shifting a reply by two milliseconds can be the difference between success
  and failure, and the radio has to switch between transmit and receive
  quickly and consistently. **PTT must be a hardware line (RTS or DTR), CI-V
  or rigctld. Not VOX** ([why](docs/md/radio-setup.md#why-not-vox)).

Three set-ups are tested and work on the air. Signum can configure each
radio for you in one step (after saving all its settings to a file), or you
can set it up by hand from the docs:

- an **Icom IC-7300** with its built-in USB sound card and RTS keying
  ([Icom IC-7300](docs/md/radio-ic7300.md));
- a **Yaesu FT-891 with a Digirig** on its rear DATA jack, keyed by the
  Digirig's RTS line, in plain USB mode ([Yaesu FT-891](docs/md/radio-ft891.md)).
  P3 Winlink links with a gateway work; the audio path is slower than the
  IC-7300's (about 59 ms round trip against 20), which Signum calibrates for;
- a **Yaesu FT-817/817ND/818 with a Digirig** on its rear ACC jack, in DIG
  mode ([Yaesu FT-817](docs/md/radio-ft817.md)). Its old 5-byte CAT reaches
  only the frequency and mode, so a few menu items are set by hand.

`radio = auto` uses the settings of whichever of these is plugged in, so
swapping radios needs only a restart.

Other radios are untested. An earlier attempt with a KX2 could not switch
TX/RX within the tolerances required, and an earlier FT-891 attempt failed
too before the set-up above. I would be surprised if the modem did not work
with other Icom models with a USB sound card, such as the IC-705, IC-7200
and IC-7610, as they share similar TX/RX characteristics. A radio with a
separate interface (Digirig, SignaLink) needs its keying on a hardware line,
not VOX. Setting up any other radio by hand: [Any other
radio](docs/md/radio-other.md).

On a Raspberry Pi, a cut-down copy of the same panel can run on a 3.5"
480x320 SPI LCD beside the radio, with no browser needed
([The LCD front panel](docs/md/lcd.md), [wiring](docs/md/display.md)).

### P1, P2 and P3

Signum interoperates over the air with PACTOR-1, -2 and -3 equipment: every
speed level, short and long packets, Huffman and PMC compression, memory
ARQ, automatic speed changes, break-in and changeover. Defaults match the
reference hardware's. Throughput matches the reference class: roughly tens
of bps on P1, up to about 800 bps on P2 and up to about 3.6 kbps gross on P3
(about 3.1 kbps measured on a clean P3 link), the modem stepping its speed
up and down with conditions; compressible traffic goes faster. Also unproto
(broadcast) in every mode, Listen mode, and **automatic changeover**
(`PDuplex 1`) for gateways and peer-to-peer hosts
([details](docs/md/modes.md), [gateways and
listeners](docs/md/connections.md#running-a-gateway-or-peer-to-peer-listener-set-pduplex-1)).
In a keyboard QSO each side hands over with **Ctrl-Y**, as on the reference
unit.

Signum detects when the other end is another Signum (an LED on the virtual
front panel), then switches off the bug emulation and may use more modern
compression and other features the hardware lacks. Many of its receiver
features (sensitivity and others) exceed the original hardware while staying
100% compatible. Signum also finds the audio path's timing and the sound
card's clock error by itself, from normal links.

### GQTor (alpha)

Since 2.0.0, when both ends are Signum they can negotiate **GQTor**, a
fourth mode that drops the hardware-compatibility constraint to go faster
and reach deeper into the noise: OFDM with LDPC coding from BPSK up to
256-QAM, a speed level chosen burst by burst from the receiver's reports,
compression of the whole link's text, cancellation of steady carriers,
blanking of static crashes, and below the OFDM levels a **weak-signal M-FSK
floor** (MF1 to MF5) that keeps a link going far below where P3 stops. Two
Signums can also call each other directly in GQTor. Design priority:
**reliability first, speed second.** Full description: [GQTor](docs/md/gqtor.md).

- **Alpha, and off by default.** Turn it on with `GQTor 1` (or `MYLevel 4`)
  in the console, or the GQTor toggle in the web GUI.
- **It never breaks compatibility:** with any non-Signum station it is not
  used, and the link is plain P1/P2/P3.
- **During alpha its on-air waveform may change between Signum versions
  without notice. Two different versions are not guaranteed to talk GQTor to
  each other** (they fall back to P1/P2/P3, which stay compatible across
  versions and with the reference hardware). It stabilizes and freezes
  compatibly when it leaves alpha. That churn is a key reason it is off by
  default.

**This is REALLY important.** While GQTor is crazy fast, it is also crazy
new. So far it has been tested with an audio loopback, between two radios
with a big attenuator between them, and on the air between two radios a few
feet apart on a bench ([bench results](docs/md/gqtor.md#over-the-air-bench-results); the speed table
below is the audio loopback), but not yet over a real HF path.
So why release it? Two reasons. 1. FCC Part 97.113(a)(4) says a modulation
has to be publicly available before you can use it on the air. I have had
my ham license since 1979, and I like it and want to keep it. 2. So other
people can get a look at the code and give feedback, offer PRs and play
with it themselves.

It works, mostly. The modulation and demodulation work quite well. The
problem I am still fighting is random stalls (pauses) in traffic for no
obvious reason, and I need on-air testing to find them, which legally means
publishing the code first. So do not judge it yet. In lab testing it is as
fast as VARA or P4 or faster, but that is lab testing, not on-the-air
testing. Building [Atmos](https://github.com/jfrancis42/atmos) (see my other
GitHub repositories) helped find and squash a number of potentially serious
bugs before going on the air, and the same testing improved the P1/P2/P3
decoding, making it better than the real hardware's. I am not claiming
GQTor is production-ready or production-quality yet. But it will be.

On the Raspberry Pi 4, the CPU requirements are already extremely tight
(within a few percent). GQTor has had CPU work aimed at the Pi 4 since 2.x
(see [GQTor on a Raspberry Pi 4](docs/md/performance.md#gqtor-on-a-raspberry-pi-4)):
every level decodes there, and heavy static is the limit. I have not tried a
Pi 5 (I am not willing to pay over $300 for one); I expect it runs fine.

### The speed table

<!-- SPEED-TABLE: regenerated for 3.0.0-pre2 -->
**Loopback results (3.0.0-pre2, 2026-12-24). On-the-air figures are pending.** These were measured with
two Signum stations on one computer joined by the ALSA loopback card (`signum-loopback`): real-time audio
through the whole modem, both directions, but **no radio, no noise and no fading**. They are the best case,
an upper limit for each mode, not what an HF path gives. The over-the-air bench (two radios on 6 m) is packed
for a move and will be re-run; until then its last results (2.5.0) are in
[GQTor, over-the-air bench results](docs/md/gqtor.md#over-the-air-bench-results).

Each test sent numbered lines of text over a link set up by a call (GQTor by a direct GQTor call, P1-P3 by
the normal call with the station's level set to that mode), two runs each, one in each direction:

| Mode | Text | Lines (characters) | Time, two runs | Rate, characters a minute |
|---|---|---|---|---|
| GQTor | Random characters | 200 (17,901) | 23 s, 26 s | ≈41,300-46,700 |
| GQTor | English (the GPL-3 text) | 200 (17,277) | 22 s, 14 s | ≈47,100-74,000 |
| P3 | Random characters | 60 (5,280) | 26 s, 26 s | ≈12,200 |
| P3 | English | 60 (5,095) | 18 s, 18 s | ≈17,000 |
| P2 | Random characters | 15 (1,320) | 36 s, 36 s | ≈2,200 |
| P2 | English | 15 (1,279) | 29 s, 29 s | ≈2,650 |
| P1 | Random characters | 4 (348) | 23 s, 23 s | ≈910 |
| P1 | English | 4 (340) | 18 s, 18 s | ≈1,130 |

Every line arrived intact in all sixteen runs, and every link closed cleanly. GQTor reached its top level,
SL14. The rates run from the first line sent to the last line received, timed to the second, so the short
runs are good to a few percent each. The P1-P3 texts were kept short (P1 at about 900 characters a minute
needs 20 minutes for GQTor's 18,000), so they include the time each mode takes to step up its speed after the
link opens, which longer texts would spread out. English moves faster than random text because it compresses;
between two Signums that is Signum's compression (zstd with an English dictionary, in every build since
3.0.0-pre2), so these P2/P3 English figures are higher than against a hardware modem, which gets PACTOR's own
compression. Simulator figures for every channel (fading, static, noise):
[GQTor, performance](docs/md/gqtor.md#performance--measured-in-the-simulator-not-yet-on-air).
<!-- /SPEED-TABLE -->

Simulator headline (2026-12-06, same transmit peak power, a 60,000-character
text, long enough that the start of the link hardly counts, unlike the 18,000 characters above): a direct GQTor call moves about 161,000 characters per minute on a
clean channel 40 dB below the peak, against P3's about 34,000; at a 14 dB
channel about 38,500 against about 21,800. Heavy static is still slow
(a few thousand characters a minute). At the weak end the M-FSK floor moves
about 2,400 characters a minute at a clean 0 dB and about 450 at -10 dB, and
its slowest level decodes half of single blocks at about -21 dB. These are
simulator figures, not on-air results.

### Programs that use the modem

- **Host-mode serial port** (a pty, `/tmp/ttysignum0`) for Pat and other host
  programs: terminal mode with the classic command set, WA8DED host mode
  with and without CRC ([commands](docs/md/commands.md)).
- **VARA-style interface** (TCP 8300 and 8301) for programs written for VARA
  HF (Pat's `varahf`, Winlink Express and others). Over the air the links are
  still P1/P2/P3. It also lets Pat **answer calls**, which its `pactor`
  driver cannot ([details](docs/md/connections.md#the-vara-style-interface-ports-8300-and-8301)).
- **ARDOP interface** (TCP 8515 and 8516) for programs written for an ARDOP
  TNC, the open counterpart of the VARA-style interface
  ([details](docs/md/connections.md#the-ardop-interface-ports-8515-and-8516)).

## The comms software

Signum's second half is **communications software**: chat, file sync, messages and mail, forms, a network map
with routing, post offices, a scheduler and a training mode. It is in `signum-comms` (with no modems at all, and
on Windows too) and `signum-all`. **It does not need Signum's modems.** It runs over the internet, over AX.25
packet, over an external SCS PACTOR modem, and over **other people's soundcard modems**: VARA and XARA, ARDOP,
Mercury, Data2G and the others below. Each station measures the links it has and picks the best one for each
message; nobody picks a transport by hand.

The front panel follows the modem in use: it rebuilds itself once for each external modem, with the lamps that
modem really reports and the seven-segment throughput windows every modem gets (all four below are during a sync on
the loopback test bench, no radio):

| ![The panel for wrol-xara with its AES encryption on](docs/images/panel-wrolxara-aes.png) | ![The panel for ardopcf](docs/images/panel-ardopcf.png) |
|:---:|:---:|
| **wrol-xara (FM narrow) with its AES encryption on**, driven by signum-comms: the modem's Key and Secure lamps lit, the key not yet verified (amber); S/N, speed level, bit/s each way and the modem's buffer as the modem reports them. | **ardopcf (ARDOP, 2000 Hz)**: sending (ISS), TX on, the bandwidth, the modem's buffer and the turns so far. ardopcf reports no S/N or speed level during a link, and the panel says so. |

| ![The panel for a KISS TNC](docs/images/panel-kiss-direwolf.png) | ![The panel for XARA FM](docs/images/panel-xara-fm.png) |
|:---:|:---:|
| **Dire Wolf at 9600 bd as a KISS TNC on a serial port**: KISS reports nothing back, so the lamps and windows come from Signum's own link over it: frames out and in, frames in flight, resends, rate and round-trip latency. | **XARA FM** (it introduces itself in VARA FM's words, which is how Pat sees it too): S/N, speed level 7, bit/s each way, TX and the busy channel. |

### Modems it works with

<!-- EXT-MODEMS-TABLE -->
Every modem below is somebody else's program, run beside Signum and driven through the host interface its author
documents (nothing of theirs is copied into Signum). Each was **tested over a loopback**: two copies of the modem on one
computer joined by the ALSA loopback sound card (real-time audio through the whole modem, but **no radio, no noise and
no fading**), a Signum station driving each, and a first sync of about 62 kB (a 50 kB random file and 12 kB of text),
then a delta sync, with the two trees compared byte for byte afterwards. All passed with identical trees. The times
are the best case: an HF path is slower, often much slower. None has been tried over a radio with Signum yet.

| Modem | Version tested | Signum option | First sync, about 62 kB | Delta |
|---|---|---|---|---|
| [XARA](https://github.com/NR5P/xara) HF (licensed speeds) | 0.1.2 | `--vara-modem` | 179 s (258 s before pre4's window change) | 75 s |
| XARA FM | 0.1.2 | `--vara-modem` | 99 s (152 s before) | 47 s |
| [Mercury](https://github.com/Rhizomatica/mercury) (HERMES) | 1.9.29 (git `138b2e06`) | `--vara-modem` | 276 s | 43 s |
| [Data2G](https://github.com/arodland/Data2G) HF | 1.0.0 | `--vara-modem` | 110 s | 21 s |
| Data2G FM | 1.0.0 | `--vara-modem ...,modem=fm` | 614 s | 42 s |
| [Aether HF](https://github.com/KK4ODA/aether-hf) | 0.3.0-beta.30 | `--vara-modem` | 861 s | 46 s |
| Aether FM | 0.3.0-beta.30 | `--vara-modem` | 406 s (a smaller, 16 kB sync) | 136 s |
| [Ion HF](https://github.com/jesseforkum/ion-hf) | 0.1.0-beta.1 | `--vara-modem` | 113-124 s | 51 s |
| [VardeFM](https://github.com/notepid/vardeFM) | 0.3.3 | `--vara-modem` | 85 s | 12 s |
| [ardopcf](https://github.com/pflarue/ardop) (ARDOP, 2000 Hz) | 1.0.4.1.3 | `--ardop-modem` | 445 s (61.5 kB) | 73 s |
| [Dire Wolf](https://github.com/wb2osz/direwolf) (AX.25 packet, 1200 AFSK) | 1.7 | `--agw` | 499 s (64 kB) | 24 s |
| [modem73](https://github.com/RFnexus/modem73) (OFDM, KISS) | 2.5.0-8 (git `af5babb`) | `--kiss-modem ...,mtu=510` | 773 s (64.5 kB; 630 s with its `--csma-burst 4`) | 87 s |
| Dire Wolf 9600 bd, as a KISS TNC on a serial port (a pseudo-terminal) | 1.7 | `--kiss-modem` | 95 s (64.5 kB) | 22 s |
| [wrol-xara](https://github.com/jfrancis42/wrol-xara) HF, encryption off | 0.1.2 + host-port extension | `--vara-modem` | 181 s | 74 s |
| wrol-xara HF, AES | same | `--vara-modem ...,crypto=aes` | 193 s (handshake 16-23 s a link) | 87 s |
| wrol-xara HF, PQC | same | `--vara-modem ...,crypto=pqc` | 203 s (handshake 19-41 s a link) | 97 s |
| wrol-xara FM narrow, encryption off | same | `--vara-modem` | 101 s | 48 s |
| wrol-xara FM narrow, AES | same | `--vara-modem ...,crypto=aes` | 106 s (handshake 11-12 s a link) | 54 s |

- **Chat and the keyboard link go over them too** (the Chat tab's Call & chat, Link Control's Connect), chosen the same way as a sync; `--use-modem` (the
  Configure tab's Modem for chat and sync) forces one modem for every outgoing link
  ([Forcing a modem](docs/md/transports.md#forcing-a-modem---use-modem)). The times above are syncs.
- **One option for every VARA-protocol modem.** `--vara-modem` asks the modem who it is (`VERSION`) and applies what
  is known about it (HF or FM, whether it takes bandwidth commands); `modem=hf|fm` overrides. Data2G's FM program
  answers exactly like its HF one, so it needs `modem=fm`.
- **VARA HF and VARA FM themselves are untested.** VARA runs only on Windows and no Windows machine was available.
  XARA, Mercury and the others answer VARA's host protocol the same way, so VARA is believed to work.
- **KISS modems and TNCs** (`--kiss-modem`, over TCP or a serial port) only move single frames, with no retries, so
  Signum runs its own reliable link over them (selective repeat in AX.25 UI frames, documented in
  [Transports](docs/md/transports.md)); **both ends must be Signum**. That covers modem73 (which has no connected mode
  of its own), Dire Wolf's KISS ports and hardware KISS TNCs. **Kantronics** TNCs (KPC-3, KAM) are put into KISS and
  back by Signum (`enter=kantronics`): the byte sequence is tested on a pseudo-terminal, **real Kantronics hardware is
  untested**. Never on an APRS frequency: the frames look like malformed APRS to an iGate.
- **wrol-xara** is XARA with encryption (AES, or post-quantum PQC) inside the modem, between two wrol-xara
  stations. Signum recognises it (it answers `WROL`; plain XARA and VARA do not), sets the modem's encryption,
  holds every link until the modem reports it encrypted, and with `require_crypto` ends any link it has not
  encrypted before a byte of sync data moves. The SAS and both stations' key fingerprints show in the GUI and the
  API, where you can also verify a key or accept a changed one (by typing its fingerprint). Private keys never leave
  the modem. Tested on the loopback: AES and PQC on HF, AES on FM, a changed key refused and then accepted, and
  plain XARA unaffected. **Encryption is illegal on the amateur bands**: turning it on needs
  `--modem-encryption-ack NOT-AMATEUR`, in every package. On HF, AES costs the handshake (16-23 s a link) and
  nothing else: 193 s against 181 s for the first sync. (It looked 70 % slower until the window to the modem followed the
  modem's bit rate: a fixed 4096 bytes let XARA's queue run dry, and it then lost a minute at level 1.) The
  host-port extension Signum needs is on wrol-xara's `host-crypto` branch, not yet published.
- **Aether** was slow on the loopback because the loopback starves its capture (about 25 ms holes), not because of
  the modem; its FM test was cut to a 16 kB sync for that reason.
- **Also:** Signum's own P1/P2/P3 and GQTor (in `signum-all`), an external SCS PACTOR modem on a serial port
  (`--scs-modem`, tested against emulations only), and TCP over the internet or an amateur IP network.
- **Looked at and not usable:** ProjectUltra 0.6.4.5 connects but delivered no bulk data (on two machines, at its
  release tag too); FreeDATA's socket interface changes the bytes, so Signum recognises it and refuses it by name;
  Hush, RadioPost, hermes-net, packet.net and PC-ALE are not modems with a byte-stream link
  ([details](docs/md/transports.md#other-modems-looked-at)).

Set-up for each modem (the flags each needs on the loopback, and its quirks): [Transports](docs/md/transports.md).
<!-- /EXT-MODEMS-TABLE -->

### The network features

Up to 2.x, Signum was a modem. 3.0 adds a store-and-forward network on top,
built on file sync: anything addressed to a station that is not a neighbour
moves hop by hop on ordinary syncs, each hop holding it until the next one
acknowledges it. Nobody picks a route or a transport; each station works
that out from what it has measured. Overview, use cases and exactly how far
each part has been tested: [What's new in 3.0](docs/md/whats-new-3.md).

- **Messages and mail** to a call sign, an `@alias` (expanded at the sender,
  members as blind copies) or an internet address (internet mail is
  incomplete, see Status); attachments; receipts back ([bundles and
  messages](docs/md/bundles.md)). Priority classes send routing data and
  emergency traffic first; airtime limits and chunking keep one file from
  tying up a slow link.
- **Post offices:** an optional central mail host that holds mail for
  stations until they collect it ("held" and "delivered" receipts, a backup
  office, a fallback to a direct route) ([post offices](docs/md/postoffice.md)).
- **The network map and routing:** each station publishes a [node
  record](docs/md/nodes.md) (key, position, labels, links, the modems and
  frequencies it watches at what times, and whether it is fixed, portable or
  mobile); the [router](docs/md/routing.md) picks
  the next hop over every link it knows, by earliest expected delivery
  ([above](#routing-like-ospf-for-links-that-come-and-go)). Large meshes split
  into **areas** joined by a backbone of HF hubs.
- **Mixed releases:** every format on the air and in sync is versioned in one
  registry, and stations compare a network flavor (`alpha-1`). During the
  alpha, stations of different flavors refuse each other and say which one
  to update ([compatibility](docs/md/compatibility.md)).
- **Forms:** sent once; only the short answers travel back to HQ and show on
  the map. Winlink's Standard Forms can be downloaded and adapted ([forms](docs/md/forms.md)).
- **Transports** ([transports](docs/md/transports.md)): Signum's own HF
  modes, TCP (encrypted on the internet; an amateur IP mesh), AX.25 packet
  through Dire Wolf, an SCS PACTOR modem, and the external soundcard modems
  [above](#modems-it-works-with). Signum picks the transport; relays get stations behind NAT onto
  the internet. **Signum instances on one LAN, WAN or VPN** link to each other
  over TCP (port 7390) and those links count as part of the mesh, so one
  operator's packet box and HF box on a LAN carry traffic between the two
  ([LAN, WAN, VPN](docs/md/transports.md#signum-instances-over-a-lan-wan-or-vpn)).
- **Gateways:** a station with internet can serve the rest: mail in and out,
  and live space-weather bulletins ([gateways](docs/md/gateways.md)).
- **Scheduler, soundings and ALE:** a UTC timetable of frequencies with an
  optional tune, a sounding, listening, a probe or a sync at each step,
  checked against the U.S. rules for unattended operation (97.221(b)
  segments); soundings (narrow, 150 Hz, publicly documented, ASCII with a
  CW ID) and probes fill a channel chart, and an ALE call uses it to pick
  the best channel for a station ([scheduler](docs/md/schedule.md),
  [soundings](docs/md/sounding.md), [ALE](docs/md/ale.md)).
- **Positions and an offline map** that needs no internet: your position from
  GPS or set by hand, sent at the precision you choose; other stations'
  positions; `--no-gps-position` locks the GPS position off
  ([positions](docs/md/position.md)).
- **Training mode:** a separate practice network over the internet with
  simulated HF, VHF and VARA FM links, never touching a radio; `signum-training`
  starts a whole class on one computer ([training](docs/md/training.md)).
- **Chat** and **file sync** between two Signums (the base of all of the
  above): resuming where it left off, compressed, so only what changed goes over
  the air; over every transport. The sync folders are in `~/signum`, one per
  station. Chat is between two stations linked directly ([chat](docs/md/chat.md),
  [file sync](docs/md/sync.md)).
- **Modem only:** one switch (`--modem-only`, or the Configure tab) turns all
  of the above off in the full package ([modem only](docs/md/modem-only.md)).
- **Several Signums on one account:** each with its own state folder
  (`--state-dir`; [running](docs/md/running.md#two-signums-on-one-machine)).

## The three packages

Each release has a `.deb` (Debian, Raspberry Pi OS, Ubuntu, Mint; 64-bit x86
and ARM) and a `.tar.gz` for anything else, in three packages built from one code
base. All install `/usr/bin/signum`, so only one can be installed at a time (each
replaces the other two, and the old package name `signum`):

| Package | What it is |
|---|---|
| `signum-modem` | the HF modems only: PACTOR-1/2/3 and GQTor, the browser GUI, the terminal and LCD front panels, rig control and the host (SCS/Pat) interface. No chat, no sync, no network (`./configure --profile=modem`) |
| `signum-all` | everything: the modems, chat, file sync and all the 3.0.0 network features (`--profile=all`; was `signum`) |
| `signum-comms` | everything except the HF modems: chat, sync, messages, mail, forms, routing and the scheduler over the internet, packet, an SCS PACTOR modem and external soundcard modems (VARA, XARA, ARDOP, Mercury, Data2G and [others](#modems-it-works-with)), with no sound card and no modem of its own: no P1/P2/P3, no GQTor, no soundings or ALE (`--profile=comms`) |

**Windows:** `signum-comms-VERSION-windows-x64.zip` is the `signum-comms` package for Windows 10 (1903) and later: **comms only, with no modems.** PACTOR-1/2/3 need audio and turnaround timing that ordinary Windows does not guarantee, so a Windows P1/P2/P3 modem that stays reliably compatible with real SCS modems is very unlikely ever to exist; GQTor sets its own, more forgiving timing, so a Windows GQTor modem is plausible in the future. Built and smoke-tested in the release workflow on a Windows machine (it starts the program and syncs files between two copies); not yet tried by a person on a Windows desktop. Settings in `%APPDATA%\signum`, state in `%LOCALAPPDATA%\signum`, the sync folders in `%USERPROFILE%\signum`; file names Windows cannot hold are translated on the disk only ([Installing: Windows](docs/md/install.md#windows-signum-comms-only)).

All three, and the Windows zip, have signing and encryption built in since 3.0.0-pre5, off until switched on
([Encryption and signing](#encryption-and-signing)). Details, checksums and verifying a download:
[Installing](docs/md/install.md).

## Encryption and signing

**Off by default, one switch, the same over every modem.** Every release package (and the Windows zip) since
3.0.0-pre5 has signing and encryption built in and does nothing with them until you switch them on: with the switch
off nothing on the air is signed or encrypted and nothing arriving is checked for a signature, exactly as before.
**Encryption is illegal on the amateur bands**; it is there for non-amateur use (the first `--encryption on` asks
for the `NOT-AMATEUR` acknowledgement). Internet links are encrypted in every build, whatever the switch says.

| `--encryption` | What it does |
|---|---|
| `off` (default) | nothing signed, encrypted or checked over the air |
| `signing` | node records, aliases, bundles, mail, receipts, forms, bulletins and soundings signed and checked; links unchanged |
| `verify` | signing, and each link checks the other Signum's key at the start; data in clear (`--sign on` tags every record) |
| `on` | signing, and every link encrypted: Signum's own (Noise, AES-256-GCM, fresh keys every link, optional post-quantum ML-KEM-768 hybrid), the modem's own on wrol-xara, Signum's payload encryption on every other external modem. A link that cannot be protected is ended and both stations say why: never a fallback to clear text |
| `otp` | one-time-pad encryption, on Signum's own modem only |

Also the settings file's `encryption`, the console's `CRYPTO OFF|SIGNING|VERIFY|ON|OTP` and the Configure tab's
Encryption card ("Available, but OFF"). `signum-comms` takes `off|signing|verify|on` (its links are the external
modems and TCP). Signum's encryption is between two Signums and not compatible with any other program's.

**Keys before the bad day** ([recipe](docs/md/encryption-keys.md#before-the-bad-day)): exchange and verify keys
while it is calm, so that switching encryption on during an emergency works the first time. Pre-approve a key
whose fingerprint you compared at import; **rosters** put many stations' keys in one versioned, printable file,
optionally signed by an HQ signer key so that trusting one key approves them all; the **readiness check**
(`signum --crypto-check`, `CRYPTO CHECK`, the Configure tab's Readiness card) says green, amber or red for the
build, the keys, their permissions and backup, the rosters and every known station: what a link would do if
encryption were switched on now.

**The build tiers**, for a build of your own ([Signing](docs/md/signing.md)): the tier decides what the program
**can** do over the air; the switch decides what it **does**.

| `./configure` | Can, over the air |
|---|---|
| nothing, or `--no-encryption` (the configure default) | nothing: node records, mail, messages, forms and soundings always go out unsigned and marked so |
| `--enable-signing` | signing, once switched on (`--encryption signing`); nothing encrypted |
| `--enable-encryption` (**what the release packages use, since 3.0.0-pre5**) | signing, encryption and the keys, rosters and readiness check. Post-quantum included; needs OpenSSL 3.5 or later (`--no-pqc` for classical only, OpenSSL 3.0); `--with-openssl=DIR` links an OpenSSL of your own in statically, as the release packages do |

The release packages carry OpenSSL 3.5's libcrypto linked in, so post-quantum works on every distribution;
`signum --version` names the OpenSSL, and a release is rebuilt when OpenSSL publishes a security fix. An external
modem's **own** encryption (wrol-xara, `--vara-modem ...,crypto=aes|pqc`) is a separate setting, in every package,
with its own acknowledgement (`--modem-encryption-ack NOT-AMATEUR`). Full detail: [Encryption](docs/md/encryption.md),
[Encryption keys](docs/md/encryption-keys.md), [One-time pads](docs/md/otp.md).

## Quick start

Ready-built packages for 64-bit x86 and ARM are on the [releases
page](https://github.com/jfrancis42/signum/releases) ([details](docs/md/install.md#release-packages)).
To build it yourself on Debian, Ubuntu, Linux Mint or Raspberry Pi OS ([other
distributions](docs/md/install.md#packages-by-distribution)):

```
sudo apt install g++ make pkg-config libasound2-dev libopus-dev zlib1g-dev liblzma-dev libzstd-dev libssl-dev libcap2-bin alsa-utils python3
./configure && make                  # no signing or encryption built in: see "Encryption and signing" above
sudo make install                    # optional: it runs from the source tree too
```

Try it with no radio: two stations on this computer.

```
signum-loopback                  # station A: http://127.0.0.1:8771/  station B: http://127.0.0.1:8772/
```

Open station A's GUI, connect to `TESTB`, type. `signum-loopback stop` ends
it; `signum-loopback --help` lists every option and modem. The files the two stations sync are in
`~/signum-loopback/default/A` and `/B`. (More: [Getting started](docs/md/getting-started.md), [Testing without
radios](docs/md/simulators.md).)

The same with somebody else's modem between the stations: `signum-loopback MODEM` (two copies of the modem joined by
the ALSA loopback, a Signum on each; the comms packages; the modem must be installed, and the command says where to
get it if not). `signum-loopback --list` shows which are found; `--crypto aes|pqc|verify|signing` works with every
one. Each was run on 2026-12-27 with one small sync A to B (about 3 kB,
trees identical):

- `1200-direwolf`: Dire Wolf 1.7 as a KISS TNC, 1200 baud AFSK; passed, 60 s.
- `9600-direwolf`: Dire Wolf 1.7 as a KISS TNC, 9600 baud G3RUH; passed, 27 s.
- `agw-direwolf`: Dire Wolf 1.7, AX.25 connected mode through its AGW port (1200); passed, 46 s.
- `xara-licensed`: XARA 0.1.2 HF 2300 Hz, `--registered`; passed, 77 s.
- `xara-unlicensed` (also `unlicensed`): XARA 0.1.2 HF 2300 Hz, not registered (175 bps); passed, 182 s (1 kB).
- `xara-fm`: XARA 0.1.2 FM narrow, `--registered`; passed, 47 s.
- `wrol-xara`: wrol-xara 0.1.2 HF; `--crypto aes|pqc` for the modem's own encryption; passed, 77 s; with `--crypto aes` 91 s (pqc not run).
- `mercury`: Mercury (Rhizomatica) 1.9.29 + 99 commits, `138b2e06`, HF 2300; passed, 50 s.
- `data2g-hf`: Data2G 1.0.0 HF (joined by its own audio pipes); passed, 23 s.
- `data2g-fm`: Data2G 1.0.0 FM (joined by its own audio pipes); passed, 18 s.
- `aether-hf`: Aether HF 0.3.0-beta.30; passed, 126 s.
- `aether-fm`: Aether FM 0.3.0-beta.30; passed, 88 s.
- `ionhf`: Ion HF 0.1.0-beta.1; passed, 55 s.
- `vardefm`: VardeFM 0.3.3, narrow; passed, 16 s.
- `ardop`: ardopcf 1.0.4.1.3, 2000 Hz; passed, 102 s.
- `modem73`: modem73 (build of 2026-12-27), OFDM QPSK 1/2, KISS over TCP; passed, 96 s.

(`unlicensed` is the same as `xara-unlicensed`. `--crypto aes` and `pqc` are illegal on the amateur bands.
Details: [Getting started](docs/md/getting-started.md#1b-the-same-with-another-modem-signum-loopback-modem).)

With a radio:

```
signum-start --call N0CALL --alsa plughw:CARD=CODEC --ptt rts:/dev/ttyUSB0
```

then open **http://127.0.0.1:8770/** in a browser. The terminal shows the TUI;
quitting it stops Signum.

An **Icom IC-7300** needs nothing but its USB cable. Signum sets the radio up
itself (after a backup of its settings and your typed confirmation; never its
power or frequency) and fills in the sound card and PTT:

```
signum --configure-my-ic7300-and-overwrite-its-settings
signum-start --call N0CALL
```

(or **Configure » Radio & audio » Set up my IC-7300…** in the GUI;
[details](docs/md/radio-ic7300.md#zero-effort-set-up)). A **Yaesu FT-891 with
a Digirig** is set up the same way, after a backup of every setting it has
(`signum --configure-my-ft891-and-overwrite-its-settings --ft891-power 25`;
[details](docs/md/radio-ft891.md)).

**Connect Pat.** In Pat's `config.json`

```json
"pactor": {"path": "/tmp/ttysignum0", "baudrate": 57600, "rig": "", "custom_init_script": ""}
```

and `pat connect pactor:///CALL` (`pactor` is Pat's own name for this class of
modem). Or through the VARA-style interface, which also lets Pat answer calls
(`pat --listen varahf http`):

```json
"varahf": {"addr": "127.0.0.1:8300", "rig": "", "ptt_ctrl": false}
```

and `pat connect varahf:///CALL`. Keep `ptt_ctrl` false: Signum keys the
radio itself.

## Documentation

The [user guide](docs/md/README.md) has a page for everything; the main ones:

- [What's new in 3.0](docs/md/whats-new-3.md) and the [release history](docs/md/releases.md)
- [Installing](docs/md/install.md) and [Getting started](docs/md/getting-started.md)
- [The GUI and the TUI](docs/md/gui.md), [the LCD front panel](docs/md/lcd.md) and [its wiring](docs/md/display.md)
- [Connecting programs](docs/md/connections.md): Pat, gateways and listeners, telnet, the VARA-style and ARDOP interfaces, WebSocket, logins
- [Radio set-up](docs/md/radio-setup.md): the [Icom IC-7300](docs/md/radio-ic7300.md), the [Yaesu FT-891](docs/md/radio-ft891.md), the [Yaesu FT-817](docs/md/radio-ft817.md), [any other radio](docs/md/radio-other.md)
- [Modes and speed levels](docs/md/modes.md), [GQTor](docs/md/gqtor.md), [waveforms and protocols](docs/md/waveforms.md) (engineering reference: signal, framing, FEC, rates and S/N per level), [console commands and host mode](docs/md/commands.md)
- The network: [routing](docs/md/routing.md) (the OSPF-like idea, areas, a worked example), [bundles and messages](docs/md/bundles.md), [forms](docs/md/forms.md), [node records](docs/md/nodes.md), [compatibility between releases](docs/md/compatibility.md), [post offices](docs/md/postoffice.md), [gateways](docs/md/gateways.md), [transports](docs/md/transports.md), [file sync](docs/md/sync.md), [chat](docs/md/chat.md), [scheduler](docs/md/schedule.md), [ALE](docs/md/ale.md), [soundings](docs/md/sounding.md), [positions](docs/md/position.md), [training](docs/md/training.md), [modem only](docs/md/modem-only.md)
- [Signing and the switch](docs/md/signing.md), [Encryption](docs/md/encryption.md) (non-amateur use only), [encryption keys](docs/md/encryption-keys.md) (rosters, the readiness check), [one-time pads](docs/md/otp.md), [software updates](docs/md/updates.md) (turned off)
- [Hardware and performance](docs/md/performance.md), [Running Signum](docs/md/running.md) (systemd service), [command-line options and the settings file](docs/md/options.md), [monitoring](docs/md/monitoring.md), [testing without radios](docs/md/simulators.md)
- [Known issues](docs/md/known-issues.md), [troubleshooting and FAQ](docs/md/troubleshooting.md)

The same as PDF: the [user guide](docs/signum-user-guide.pdf), the
[WebSocket API](docs/signum-websocket-api.pdf) and the [man
page](docs/signum.1.pdf) (`man signum` after installing); `make docs`
rebuilds them (needs pandoc, LuaLaTeX and groff:
[docs/pdf/README.md](docs/pdf/README.md)). Developers: the WebSocket
protocol is in [src/web/README.md](src/web/README.md), the environment knobs
in [development](docs/md/development.md).

### Examples

[`examples/`](examples/) has small programs that use Signum's APIs, each with
a README and a page in the guide:

- [`weather-station`](examples/weather-station/): a field station that reports to HQ on an hourly scheduled sync ([guide](docs/md/example-weather-station.md))
- [`status-roundup`](examples/status-roundup/): HQ sends a status form and counts the answers ([guide](docs/md/example-status-roundup.md))
- [`auto-responder`](examples/auto-responder/): answers messages by keyword (HELP, WX, PROP, PING) ([guide](docs/md/example-auto-responder.md))
- [`position-reports`](examples/position-reports/): publishes a GPS position at a chosen precision ([guide](docs/md/example-position-reports.md))
- [`bulletins`](examples/bulletins/): a daily bulletin to a group label ([guide](docs/md/example-bulletins.md))
- [`exercise`](examples/exercise/): plays a drill's messages, forms and reports into the stations ([guide](docs/md/example-exercise.md))
- [`schedules`](examples/schedules/): ready-made schedules, such as a daily NVIS net ([guide](docs/md/example-schedules.md))

## Installing

The three packages (`signum-modem`, `signum-all`, `signum-comms`) and the Windows zip: [The three packages](#the-three-packages).

### Building from source

Needs Linux with ALSA, a C++17 compiler (g++ 12 or later recommended), GNU
make, and these development libraries, **all needed by every build**:

- ALSA, Opus, zlib, liblzma: `libasound2-dev libopus-dev zlib1g-dev liblzma-dev`
- OpenSSL 3 (`libssl-dev`): internet links are encrypted in every build
- **zstd (`libzstd-dev`)**: needed by every build from 3.0.0-pre2, because Signum's compression no longer lives in the encryption code. (Before it, only an encryption build needed it.)
- `libcap2-bin` (`setcap`, for real-time priority) and `alsa-utils`; Python 3 for the terminal front panel (standard library only)
- About 2 GB of memory for the compiler.

Package lists for Raspberry Pi OS, Debian, Ubuntu, Linux Mint, Fedora and
Arch, and the optional extras (Hamlib's `rigctld`, Pat):
[Installing](docs/md/install.md#packages-by-distribution). `./configure
--help` lists every option; the table is in
[Installing](docs/md/install.md#configure-options).

**Do not build on a low-RAM Pi 4.** Compiling is a substantial task: either
cross-compile from a big x86-64 system or build on a bigger Pi. You could
grow old waiting for it on a Pi with 2 GB of RAM. Running needs very little
memory.

## Interfaces

- **Browser GUI** (http://127.0.0.1:8770/): a hardware-style front panel
  (lamps, seven-segment readouts, GPS fix/satellites/grid/position/speed/course/altitude readouts, UTC and local clocks), waterfall, every
  setting on one Configure tab, a terminal, the log; and tabs for the
  network features. Self-contained, works offline ([GUI](docs/md/gui.md)).
- **Terminal front panel (TUI)** for SSH sessions; a **telnet** command
  interpreter (port 3000); a **WebSocket command shell** and a **JSON
  WebSocket API** (port 8770) for your own programs.
- **LCD front panel** (`signum-panel`) for a 3.5" 480x320 SPI screen on a
  Raspberry Pi ([LCD](docs/md/lcd.md)).
- **Prometheus metrics** (`--metrics [ADDR:]PORT`) and **MQTT telemetry**
  (`--mqtt HOST[:PORT]`), both off by default ([monitoring](docs/md/monitoring.md),
  [MQTT](docs/md/connections.md#mqtt-telemetry---mqtt-hostport)).

## Other features

- **PTT** by RTS or DTR, Icom CI-V, or Hamlib's rigctld; a key-down watchdog
  that is always on, and a check that unkeys a radio held keyed by a second
  keying path. Optional tuning before each new call for an automatic antenna
  tuner (off by default).
- **One-step set-up** of an IC-7300 and an FT-891 (and an FT-817/818, in
  part), with a backup and restore of the radio's settings.
- **Made for small computers:** real-time priority, the CPU clock held up
  during links, a **CPU health** lamp (OK / BUSY / STARVED), and adaptive CPU
  features that drop expensive options on a slow computer
  ([performance](docs/md/performance.md)).
- **Learn it without a radio:** `signum-loopback` (two stations over the
  ALSA loopback), `signum-simplex` (a proper half-duplex channel, optionally
  with a realistic HF atmosphere) and [training mode](docs/md/training.md)
  ([testing without radios](docs/md/simulators.md)).
- **The clock from GPS in the field:** `signum-gps-time-setup` (opt-in)
  sets chrony and gpsd up so the clock comes from the network when there is
  one and from a USB GPS when there is not.
- **Encryption and signing**, built in and off until switched on, the same over
  every modem: [Encryption and signing](#encryption-and-signing).

## Accurate time

The modem itself does not need the clock, but the network does, and so does
every station that runs schedules: the map keeps the newest entry by its
timestamp and refuses one issued more than 10 minutes ahead; schedules, ALE
and probes change channel by the clock; soundings and message lifetimes are
timed. Keep UTC **to within a second or two**: NTP with internet; NTP fed by
a GPS (gpsd) without (`signum-gps-time-setup`). Drifting clocks make calls
near frequency changes fail ([why the time
matters](docs/md/running.md#why-the-time-matters-and-how-accurate-it-must-be)).

## Security notes

- Nothing sent over the air is signed or encrypted by default: the switch
  is off in every build ([Encryption and signing](#encryption-and-signing)). Anyone can read it, and an
  unsigned record, message or mail is taken on trust. Switch signing on
  (`--encryption signing`) where signing is allowed.
- Internet links are encrypted and authenticated in every build.
- **Encryption on the amateur bands is illegal.** The release packages have
  it built in, off until turned on, and its first use needs the
  `NOT-AMATEUR` acknowledgement.
- **OpenSSL is linked into the release packages** (3.5, statically), so a
  distribution's OpenSSL update does not reach them: a Signum release is
  rebuilt when OpenSSL publishes a security fix. `signum --version` says
  which OpenSSL it carries.
- **Links over external modems** (VARA, ARDOP, KISS, AGW, SCS) are protected by the same switch since 3.0.0-pre5:
  `--encryption on` uses the modem's own encryption on wrol-xara and Signum's payload encryption on the others
  (Signum to Signum, never clear text); it hides the data, not the call signs, timing or sizes
  ([Over every modem](docs/md/encryption.md#over-every-modem-native-or-payload)).
- **An external modem's own encryption** (wrol-xara) is a separate switch, in every package, since the modem
  encrypts and Signum does not: `--modem-encryption-ack NOT-AMATEUR`. It is just as illegal on the amateur bands.
- The IC-7300 keys on RTS when USB SEND = RTS: any program that opens the
  radio's serial port (gpsd, a second rigctld, a USB re-plug) can key the
  transmitter. Keep other programs off the port
  ([IC-7300](docs/md/radio-ic7300.md)).
- The GUI, telnet and WebSocket ports have logins and bind choices
  ([connections](docs/md/connections.md)); read that page before exposing
  them beyond the local computer.
- The GUI loads nothing from elsewhere: no web fonts, no JavaScript
  libraries.

## Compatibility and trademarks

Signum interoperates over the air with PACTOR-1, PACTOR-2 and PACTOR-3
equipment, and its host interface is compatible with host software written
for the SCS PTC-II. Its defaults match the PTC-II's (one deliberate
exception: Signum's [peer
marker](docs/md/connections.md#the-peer-marker-is-the-other-station-a-signum),
which the PTC-II skips silently), and its console answers were checked byte
for byte against recordings of the PTC-II's firmware. PACTOR, SCS and PTC-II
are trademarks of their respective owners (SCS GmbH & Co. KG). Signum is not
affiliated with, endorsed by or supported by them; do not ask them for help
with it. Apart from this section, this project calls that hardware "the
reference unit" and its firmware "the reference firmware", and the modes P1,
P2 and P3, in order to avoid infringing on trademarks.

### VARA

Signum offers VARA HF's host interface (TCP ports 8300 and 8301), so
programs written for VARA HF can drive it. This is compatibility with VARA's
*programs*, not with its radio protocol. Over the air the links are still
P1/P2/P3, so the station at the other end must be a P1/P2/P3 station.

| At your end, or at the other end | Works with Signum |
|---|---|
| Pat, `pactor` driver (the serial port) | yes, tested |
| Pat, `varahf` driver (ports 8300/8301) | yes, tested on both ends of a link; it can also answer calls, which the `pactor` driver cannot |
| Winlink Express and other VARA HF programs | expected to, through ports 8300/8301; not tested yet |
| a Winlink gateway listed for P1, P2 or P3, another Signum, the reference unit | yes, over the air |
| a VARA HF or VARA FM gateway, VarAC, any station running VARA | **no**: Signum does not speak VARA on the air, so neither side hears the other |

VARA-only extras (VarAC's CQ frames, VARA's own encryption) have no
counterpart in Signum and are refused. Set-up and the full command list: [the
VARA-style interface](docs/md/connections.md#the-vara-style-interface-ports-8300-and-8301).
VARA is the work of José Alberto Nieto Ros, EA5HVK. Signum is not affiliated
with or supported by him. (Using a VARA *modem* as a transport for the
network features is a separate matter: see Status.)

## Known issues

The full list, with the measurements, is in [Known issues](docs/md/known-issues.md). In short:

- **P3 link set-up under fast fading:** several causes of links that connect
  but never finish setting up are fixed (simulator: none in 138 links), but a
  cause rarer than about 1 in 100 links cannot be ruled out, and none of it
  has been seen on the air.
- **P3 calls on one bench radio pair:** from an IC-7300 to an FT-817, P3
  calls connected and delivered nothing in 13 of 13 runs one morning, then
  worked in 10 of the next 11. The cause is not known and may be in the
  radio. GQTor on the same path delivered every time.
- **GQTor stalls:** random pauses in traffic remain the main open problem.
  A late NAK can still collide with the sender's retransmit (about 1 link in
  16 under heavy static, simulator); heavy static (NVIS, noisy urban) moves
  only part of a long text in 200 s; an idle GQTor station on a noisy band
  uses more CPU than on a quiet one (1.5-1.7 cores of a Pi 4 in the simulator).
- **The GQTor rung controller is untested on the air** (chosen on simulator
  results only); `GQTOR_CTRL=0` brings back the earlier rules. Please report
  it if a link picks levels badly.
- **The M-FSK floor changed in 2.3.0:** a 2.2.0 station cannot decode a
  2.3.0 station's MF1-MF5 blocks, or the other way round.
- **The IC-7300 keys on RTS** when USB SEND = RTS (see Security notes). CI-V
  keying avoids it but lost receive in 5 of 7 bench links.
- **Internet mail, VARA, Dire Wolf with real radios and ALE on the air** are
  not finished or not tested (see Status).

## Earlier pre-releases

### New in 3.0.0-pre5

Since 3.0.0-pre4 (most of it tested on the loopback and the build VM; beacons and the external-modem packet path also on the air on 2 m). Each in full in the [release
history](docs/md/releases.md):
- **Chat and the keyboard link over every modem**, chosen like a sync; `--use-modem` forces one modem for every
  outgoing link ([Transports](docs/md/transports.md#forcing-a-modem---use-modem)). Chat is for directly linked
  stations; it is not carried over store-and-forward paths (that may be considered later).
- **Picking a station selects its modem and tunes the radio:** in the Chat or Sync tab, from the station's map
  entry for the current time; `--dest-tune all|own|off`, or set your own modem and frequency
  ([Picking a station](docs/md/transports.md#picking-a-station-its-map-entry)).
- **A Disconnect button on every external modem's panel** (bottom right, as on Signum's own).
- **Encryption over every modem:** the one switch protects links over the external modems too (the modem's own
  encryption on wrol-xara, Signum's payload encryption on the others), never clear text
  ([Encryption](docs/md/encryption.md#over-every-modem-native-or-payload)).
- **Encryption and signing built into every release package, off until switched on**, with OpenSSL 3.5 linked in
  so post-quantum works on every distribution; one switch, `--encryption off|signing|verify|on|otp`
  ([Signing](docs/md/signing.md#the-switch)).
- **Keys before the bad day:** pre-approved keys, signed rosters and a readiness check
  ([recipe](docs/md/encryption-keys.md#before-the-bad-day)).
- **Signum instances over a LAN, WAN or VPN**, LAN links counted as part of the mesh (port 7390, `--lan-sync`)
  ([Transports](docs/md/transports.md#signum-instances-over-a-lan-wan-or-vpn)).
- **Areas and the backbone** (OSPF's area 0) and the active list ([Routing](docs/md/routing.md#areas-and-the-backbone)).
- **One bundle for many destinations:** a message to @group crosses the backbone once and splits only where its
  destinations' paths part, near the stations they normally sync with; files never flood every backbone node. A small
  bundle for a portable or mobile station is staged at the backbone nodes of its area so it can collect it wherever it
  turns up; a large one follows the node it was last seen at. Every backbone node's map entry reaches every station
  ([Bundles](docs/md/bundles.md#one-bundle-for-many-destinations)).
- **The watch plan** in node records: which modems and frequencies a station listens on, and when
  ([Node records](docs/md/nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)).
- **Emergency power** in the map entries (`--emergency-power yes`, the Network tab's Power checkbox): the station has
  backup power in an outage, shown as ⚡ on the map so others know whom to try first when the grid is down
  ([nodes.md](docs/md/nodes.md#emergency-power)).
- **Fixed, portable, mobile** in the map entries (`--station-kind`, the Network tab's Operation checkboxes), shown
  as F / P / M tags ([Node records](docs/md/nodes.md#fixed-portable-mobile)).
- **Beacons on 2 m and 70 cm** (packet through a KISS modem or Dire Wolf, VARA FM / XARA FM through the modem's KISS
  port): one connectionless frame every 15-60 min (+/- 0-3 min, never while a link is up), off by default; every
  station heard is listed with its metadata, a 24 h chart, and on the Soundings map from its map entry
  ([Beacons](docs/md/beacons.md)).
- **Probes over external modems and TCP:** connect / PROBE / ACK, recorded in the channel chart
  ([Soundings](docs/md/sounding.md#probes-over-external-modems-and-ip)).
- **One `signum-loopback`, the modem a parameter:** `signum-loopback [MODEM] [start|stop|status|reset]` with Signum's
  own modem or any of 16 external ones, `--list`, `--help`, and `--crypto aes|pqc|verify|signing` with every modem.
  ([Getting started](docs/md/getting-started.md#1b-the-same-with-another-modem-signum-loopback-modem)).
- **The sync folders are in `~/signum`** (Windows `%USERPROFILE%\signum`), moved there once from
  `~/.local/state/signum/sync`; keys, chat, schedules and logs stay in the state folder
  ([Where the sync folders are](docs/md/sync.md#where-the-sync-folders-are)).
- **Format versions and the network flavor:** every format in one registry (35); stations of different flavors
  refuse each other and say which to update ([Compatibility](docs/md/compatibility.md)).
- Fixed: a chat refused at its start now says why at both ends; switching encryption on at a station with no key
  pair makes one instead of refusing every link; the Registered lamp shows only for VARA and XARA. Changed: an
  encryption build of your own with the switch off no longer signs.

### New in 3.0.0-pre4

Since 3.0.0-pre3 (loopback figures, no radio):
- **The comms software works with other people's modems.** Tested over an audio loopback: XARA (HF and FM), Mercury,
  Data2G (HF and FM), Aether HF and FM, Ion HF, VardeFM, ardopcf (ARDOP), modem73 and Dire Wolf. Full table:
  [modems it works with](#modems-it-works-with).
- **`--vara-modem` identifies the modem** behind the port by its `VERSION` reply and applies what is known about
  it (HF or FM, bandwidth commands); FreeDATA, whose socket interface changes the bytes, is recognised and refused.
- **`--ardop-modem`:** Signum drives an ARDOP modem (ardopcf). Until now it could only *be* one, for Pat.
- **`--kiss-modem`:** any KISS modem or TNC, over TCP or a serial port (modem73, Dire Wolf, Kantronics TNCs), with
  Signum's own reliable link on top. Kantronics hardware itself is untested.
- **wrol-xara's encryption, driven by Signum** (in every package, comms included): `--vara-modem ...,crypto=aes|pqc`
  turns on the modem's own encryption, `require_crypto` refuses any link the modem has not encrypted, and the GUI and
  API show its state, SAS and keys and can verify or accept a changed key. **Illegal on the amateur bands**; it needs
  `--modem-encryption-ack NOT-AMATEUR`. See [the modems table](#modems-it-works-with).
- **The front panel shows other modems too** (`signum-all` and `signum-comms`): for every external modem the panel
  lights what that modem reports (levels, TX, busy, errors, S/N and speed where it says them) and always the
  seven-segment throughput windows; it follows the modem carrying the link.

### New in 3.0.0-pre3

Since 3.0.0-pre2 (simulator figures; on-air figures are pending):
- **Three packages:** `signum-modem` (the HF modems and front panels only), `signum-all` (everything, the old
  `signum`) and the new `signum-comms` (chat, sync, mail and the network over the internet, packet and VARA, with no
  HF modems). See [Installing](docs/md/install.md#three-packages).
- **Windows: `signum-comms` as a `.zip`.** It's comms only. PACTOR-1/2/3 need audio and turnaround timing that
  ordinary Windows doesn't guarantee, so a Windows P1/P2/P3 modem is very unlikely ever to exist; a Windows GQTor
  modem is plausible later. File names Windows can't hold are translated on disk. Built and smoke-tested by the
  release workflow; not yet tried by a person on a Windows desktop.
- **Sync, chat and mail through an external SCS PACTOR modem** on a serial port (Linux or Windows), with the port,
  speed, data bits, parity, stop bits and flow control you give. Tested against emulated SCS firmware, **not yet with
  real SCS hardware**.
- **GQTor: DFT-spread OFDM** on SL5-SL7b and the short ACK. Lower peaks, so the same peak power carries more:
  0.35-2.65 dB less S/N needed per block, whole links +7 to +95 % depending on the channel. **A waveform change:**
  SL5-SL7b no longer talk to a 3.0.0-pre2 station; upgrade both ends.
- **GQTor: each receive-window shift is checked first.** +1.6 % over 96 paired links, +4.4 % on clean channels.
- **P3 with real SCS modems:** two interop fixes. Long packets after the switch from short ones were all refused (a
  pre2 regression), and our answer to a 100 Bd set-up came ~2.5 ms early, costing 6-19 s per call.
- **The Key, Secure and Verified lamps** no longer light on unencrypted links.

Earlier versions (3.0.0-pre2 and before): [release history](docs/md/releases.md).

## The Name

Signum (Latin noun, neuter) has the formal English meaning:

A sign, mark, signal, token, or indication. In classical Latin it
refers to anything that conveys meaning or serves as a signal — a
visual mark, a standard or banner, a military signal, a token, or an
omen. The English words “sign,” “signal,” and “signature” are all
derived from it. In a technical or communications context, the most
natural English rendering is simply “signal.”

## Development

This code was developed over the course of roughly a thousand hours
with significant AI assistance and several very good DSP books, online
references, tutorials, and more than a few youtube "DSP How-To"
videos. It was developed on Omarchy Linux and tested on Omarchy, Mint,
and RaspberryPiOS. You should be able to build it on any modern Linux
(details above).

The project began with reading and analysis of documentation provided
by the original developer. They've published multiple documents over
the years describing the internals of the P1, P2, and P3 protocols
with a fair amount of detail, though leaving out key
information. Recordings of both successful and unsuccessful QSOs were
made and carefully analyzed to first learn about the waveforms, then
about the data encoded in those waveforms.

The original hardware modems from the 1990s were fairly simple
devices. They consisted of a 68360 (a specialized version of the
Motorola 68K CPU) and a 56156 DSP chip, plus an audio CODEC and a
bunch of LEDs on a front panel. I used the MAME framework as a
starting point, added the missing 68360 instructions to the existing
MAME 68020 core, then modified the 56156 MAME core to add instructions
that the original MAME author didn't bother to implement (the firmware
kept crashing, so each time it crashed, I found another missing
instruction I had to implement). Eventually, the stock firmware booted
and ran.

Once I had a virtual version of a modem, development moved more
quickly. I could then test the virtual modem against a real modem and
work out the remaining timing issues. Figuring out the LED "wiring"
was a major obstacle, and took significant time comparing the physical
and virtual displays under varying connections and conditions. Once
the virtual modem was 100% compatible with a physical modem,
development improved again. The virtual modems weren't tied to the
real world, so I could run two against each other faster than real
time. This allowed for more test cycles in a given amount of wall
clock time. Once two virtual instances of the modem proved to be 100%
compatible, development moved on to the C++ code in this repository,
with periodic checks against a physical modem. These checks mostly
revealed timing issues that had to be addressed. The protocol is
incredibly strict, often succeeding or failing in single-digit
milliseconds of timing changes.

Having the virtual modem was priceless for testing the C++ code. As
with the earlier virtual-to-virtual testing, time could be "sped up"
and tests run sometimes as much as 10x normal speed. Combined with
assistance from AI in producing test cases (as well as various coding
tasks), an encouraging level of progress was made. When trying to
track down elusive details of a protocol implementation, being able to
test a thousand variations of a waveform or bit pattern in an
automated way overnight was very useful. In all, in excess (possibly
in significant excess, as I lost count of emulator runs mid-way
through development) of 30,000 emulated QSOs were run over an ALSA
audio loopback to figure out the protocol and track down bugs in my
code. Incidentally, I found about half a dozen bugs in the
manufacturer's firmware over the course of building this code. This
code emulates all of them, though a few have a build-time option to
"fix" them virtually. Leave them on for full compatibility.

30,000+ cycles of black-box testing have located the vast majority of
bugs, backed up by tests against a physical modem and dozens of
Winlink mail transfers. That said, there's no way to know that all of
the incompatibilities and bugs have been found. A noise glitch at just
the right time in a real QSO could still send the modem off to
Never-Never Land as happened so many times in development.

This code implements P1, P2, and P3. P4 was not attempted. P1 was
fairly easy. It's been implemented by a dozen modem manufacturers in
both hardware and software over the last 30 years. Counterintuitively,
P3 was easy relative to P2. Getting P2 right took significantly more
effort than P3. I've only taken a cursory look at P4, and it's not
clear I'm going to attempt it at this time. P3 is fast enough, and I'd
like to move on to other projects. I've seen nothing that indicates P4
is not possible, I'm simply losing motivation to spend another six
months on this project at this time.

Rather than chase P4 compatibility, Signum 2.0.0 headed in a different
direction: **GQTor**, a Signum-to-Signum-only mode that drops the
hardware-compatibility constraint to go faster and reach deeper into the
noise than P1/P2/P3 can (see [GQTor](docs/md/gqtor.md)).

Where the hardware **emulator** was the key tool for getting P1/P2/P3
exactly right, a different tool proved essential for GQTor: a
**realistic HF channel simulator**
([atmos](https://github.com/jfrancis42/atmos)). Real HF conditions
are, without exception, worse than any Gaussian or textbook channel
model, and a modem tuned only against clean channels falls apart on
the air. So I built a standalone simulator that models the impairments
real HF actually throws at a modem — impulsive/atmospheric (lightning)
noise, man-made interference and carriers, multipath, fading and
Doppler, and receiver front-end effects — and developed GQTor against
it. It earned its keep immediately: testing GQTor's receiver against
realistic lightning noise showed that modern soft-decision (LDPC)
decoding **collapses** under impulsive noise unless the receiver
blanks the impulses first, and that a single strong interfering
carrier can kill a link unless the receiver cancels it per
carrier. Both became core parts of GQTor — design changes that
clean-channel testing would never have surfaced, exactly as the
emulator surfaced the protocol's unforgiving timing for P1/P2/P3. The
simulator is its own open-source project, usable by any HF-DSP work.

## Other Operating Systems

**Update (3.0.0-pre3): there is now a Windows build of `signum-comms`**, the network without the HF modems ([Installing: Windows](docs/md/install.md#windows-signum-comms-only)). The modems are still Linux only, for the reasons below.

I've been asked multiple times when this will be available for
Windows. That's a fair question, and one I don't have an answer
for. I'm a Linux guy, not a Windows guy. To the point I've never
actually even used a Windows 11 machine (I've seen them in Costco when
I walk through the computer section, and my only question is, "Will it
run Linux?") So there's two parts to the answer: 1. From what I've
read on the INTARWEBZ, Windows cannot meet the timing requirements for
the audio. That's what other people have told me. Don't hold me to
that, I have zero first-hand knowledge. I'd be very happy for you to
prove me wrong. 2. When a Windows Person ports it and figures out the
timing problems (if any). I'll happily accept PRs. Or just go fork it
and do it yourself. I'm open. (The modem also wants real-time priority
and several cores, which is another reason I doubt a Windows port is
simple.)

I do have a Mac, so I'll almost certainly at least try to get this
running on OSX at some point. No promises. But it seems at least
plausible that should work without too much fiddly stuff to deal
with. There is a question on real-time-ability and a second question
on how different OSX audio is from Linux audio. But it seems
reasonable to think both of those questions could be answered in an
afternoon. Once I have an afternoon to spare on non-core work.

## Licence

Copyright (C) 2026 Jeff Francis, N0GQ.

Signum is free software: you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation, either version 3 of the License, or (at your
option) any later version (`GPL-3.0-or-later`). It is distributed in
the hope that it will be useful, but WITHOUT ANY WARRANTY; without
even the implied warranty of MERCHANTABILITY or FITNESS FOR A
PARTICULAR PURPOSE. See [COPYING](COPYING) for the full text.

## Third-party software

| Component | Licence | How Signum uses it |
|---|---|---|
| ALSA library (libasound) | LGPL-2.1-or-later | sound card access; dynamically linked |
| GNU C++ standard library (libstdc++), GNU C library | GPL-3.0 with the GCC Runtime Library Exception; LGPL-2.1-or-later | the C++ and C runtime; dynamically linked |
| Hamlib `rigctld` (optional) | LGPL-2.1-or-later / GPL-2.0-or-later | a separate program, reached over TCP for `--ptt rig` |
| websocket-client (Python, optional) | Apache-2.0 | the example shell client (`requirements.txt`); not needed to run Signum |
| Playwright (Python, optional) | Apache-2.0 | browser checks in the tests only |
| Pat (optional) | MIT | a separate program; the tests run it if installed |
| Pillow (Python, optional) | MIT-CMU (HPND) | drawing the LCD front panel (`signum-panel`) only |
| DejaVu fonts (optional) | Bitstream Vera licence / public domain | the LCD front panel's lettering; read from the system, not shipped |
| An emoji font, e.g. Noto Color Emoji (optional) | OFL-1.1 (Noto) | the Chat tab's emoji, drawn by the browser from its own computer's fonts; not shipped ([Install](docs/md/install.md#an-emoji-font-for-the-gui)) |
| Unicode emoji list and CLDR annotations | Unicode License v3 | the emoji picker's table (`www/emoji-data.js`, made by `tools/emoji-data.py`) |
| Opus (libopus) | BSD-3-Clause | the receive-audio stream to the GUI; dynamically linked |
| zlib | Zlib | GQTor and chat compression; dynamically linked |
| liblzma (xz) | 0BSD / public domain | file sync compression; dynamically linked |
| OpenSSL libcrypto 3 | Apache-2.0 | every build: X25519, AES-256-GCM, SHA-256 and Ed25519 for the internet links' encryption and the node key; with `--enable-signing`, Ed25519 signatures on the air; with `--enable-encryption` also HMAC, PBKDF2 and ML-KEM-768 (OpenSSL 3.5+, not in a `--no-pqc` build); the release packages link OpenSSL 3.5 statically (`--with-openssl`), a build of your own dynamically |
| zstd (libzstd) | BSD-3-Clause (or GPL-2.0) | Signum's compression (every build from 3.0.0-pre2; before that only with `--enable-encryption`); dynamically linked |
| libjpeg-turbo, libpng, libwebp, libheif (for radio copies) | IJG/BSD-3-Clause/zlib, libpng, BSD-3-Clause, LGPL-3.0 | the sync's radio-sized photo copies; dynamically linked; only with `--enable-images` (libjpeg needed, the others when found) |

Signum's own code (the WebSocket server, SHA-1 and base64 for its handshake,
the JSON reader, the TUI's WebSocket client) is written for Signum.
