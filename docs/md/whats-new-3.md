# What's new in 3.0: from a modem to a network

**3.0 is in pre-release:** 3.0.0-pre4 is published, 3.0.0-pre5 is in preparation (this guide describes it). Everything described here is built, has its own tests and is believed to work,
but **not every feature has been tested in every scenario yet**: most of the network features have so far run
on a computer's simulated audio link (the ALSA loopback), in simulations and in unit tests, not across a real
network of stations on the air. The section [How far it has been tested](#how-far-it-has-been-tested) at the end
says what has and has not been tried. Please report what you find.

Up to 2.x, Signum was a modem: P1/P2/P3 (and GQTor between Signums) carrying text and files between two
stations, with chat and file sync on top. 3.0 adds a **store-and-forward network** on top of the modem: messages,
mail, files and forms travel from any station to any other, hop by hop, over whatever links exist (HF, VHF packet,
VARA, an IP mesh, or the internet), and the sender gets a receipt when they arrive. Nobody picks a route or a
transport; each station works that out from what it has measured.

Two ideas run through all of it. **The modem is invisible:** every feature works over every modem Signum supports,
its own or somebody else's, so the operator picks the modem that suits his equipment, location and conditions and
loses nothing ([Transports](transports.md)). **Routing is OSPF's idea adapted to slow links that connect only now
and then:** each station publishes its links in a small record, the records flood, and each station computes the
earliest expected delivery over contacts that come and go over days, with custody hop by hop, receipts back, and
areas joined by a backbone for large meshes ([Routing](routing.md), with a worked example).

If you only want the modem, nothing changes: the **`signum-modem`** package (or `--modem-only` in the full
package) is the HF modems with no chat, sync or network ([Modem only](modem-only.md),
[Installing](install.md#three-packages)).

`signum-comms` also comes as a **Windows zip** (no modems; [Windows](install.md#windows-signum-comms-only)).

## What's new

**Messages and mail** ([GUI: Messages tab](gui.md#messages-tab), [Bundles](bundles.md))
: Short messages and full RFC 5322 mail with attachments, to a call sign, an `@ALIAS` (a distribution list) or an
  internet address through a mail gateway (internet mail is **incomplete, untested and still in development**:
  see below). The Messages tab works like a mail client: Inbox, Sent, Archive and
  Trash, attachments to view or save, receipts ("on the way", "delivered", "expired").

**Post offices** ([Post offices](postoffice.md))
: An optional central mail host. A station names its post office (and a backup); mail for it is held there until
  it calls in, so stations do not need to reach each other directly to exchange mail. Two receipts: "held at the
  post office", then "delivered".

**Store-and-forward and routing** ([Bundles](bundles.md), [Routing](routing.md))
: Anything addressed to a station that is not a neighbour becomes a **bundle** that moves hop by hop on ordinary
  syncs. Each hop holds it until the next one acknowledges it (custody), so a station that disappears for hours
  or days costs time, not data. **Priority classes** send routing data and emergency traffic first; **airtime
  limits** keep any one file from tying up a slow link; large files are split; everything has an expiry, and the
  sender is told when something could not be delivered. **You choose when a file expires** (since 3.0.0-pre2): per
  file pattern, folder or message, a lifetime, a deadline or "never"; `renew` for files whose next copy replaces the
  last; and anything that would arrive too late to matter is dropped early, with the sender told, so a slow link
  does not carry a backlog of useless files ([Bundles: Expiry](bundles.md#expiry)). Plain shared folders can prune
  old files at both ends (`prune = 30d`, [Sync](sync.md#pruning-old-files)).

**The network map** ([Node records](nodes.md), [GUI: Network tab](gui.md#network-tab))
: Every station publishes one small record: its call, position (at the precision it chooses), labels such as
  `@HQ` or `@WINLINK`, services, and links. Records spread through the network, expire if not renewed, and feed the
  router and the map. Aliases and labels let you write to a role (`@HQ`) instead of a call sign.

**Forms** ([Forms](forms.md))
: A form (text fields, multiple choice, pick-one) is sent once; afterwards only the filled-in answers travel,
  addressed by default to wherever the form says. Answers that carry a position can be shown on the map, colour-coded
  per question: "who has power, water, internet" at a glance. **Update Forms** downloads Winlink's Standard Forms
  (ICS 213, ICS 213RR, Radiograms and the rest) over the station's internet connection and adapts them as Signum
  forms; on the Signum network only their answers travel, and a report sent to an internet address or
  `CALL@winlink.org` leaves as Winlink's own message and XML, which Winlink Express and Pat open with their viewer
  ([Winlink Standard Forms](forms.md#winlink-standard-forms)).

**Every modem, not just Signum's** ([Transports](transports.md))
: Besides Signum's own HF modes: TCP over the internet (always encrypted), over an amateur IP mesh, or between your
  own Signums on a LAN, WAN or VPN (counted as part of the mesh); AX.25 packet through Dire Wolf; KISS modems and
  TNCs (modem73, Dire Wolf's KISS port, Kantronics); modems that speak VARA's host protocol (XARA, wrol-xara,
  Mercury, Data2G, Aether, Ion HF, VardeFM); ardopcf; and SCS PACTOR modems. Sync, chat, the keyboard link and
  encryption work over all of them; each was tested over an audio loopback, none yet over a radio. VARA itself is
  untested (it runs only on Windows); the modems that speak its protocol work, so VARA is believed to. Relays get
  stations behind NAT onto the internet. The internet is a way to bring a new station up to date quickly, never the
  only thing joining two parts of the network.

**Scheduler, soundings and ALE** ([Scheduler](schedule.md), [Soundings](sounding.md), [ALE](ale.md))
: A UTC timetable that changes frequency (with an optional tune), sends soundings, listens, probes a path and runs
  syncs, checked against the U.S. rules for unattended operation. Soundings and probes fill a **channel chart** of
  who was heard where and when, in both directions; an ALE call uses it to pick the best channel for a station.
  Schedules and charts are shared between stations through sync.

**Positions and the map** ([Positions](position.md))
: A built-in map that needs no internet (coastlines, borders, towns and roads to state level), showing stations
  from soundings and the network map. Your position comes from a locator, latitude/longitude or gpsd, and you
  choose how precisely it is sent (a 4- or 6-character grid square, two decimals, or not at all). For stations that
  must never reveal where they are, `--no-gps-position` (command line only) locks the GPS position off: Signum never
  reads gpsd, refuses every way of setting it, and the GUI and API only show it locked.

**Gateways** ([Gateways](gateways.md))
: A station with internet can act as a gateway: internet mail in and out, and live space-weather data spread
  through the network for propagation work. **The mail gateway is incomplete and untested: consider it still in
  development**, not something to rely on yet.

**Training mode** ([Training](training.md))
: A whole practice network over the internet, or on one computer, with no radio and no licence needed: every
  feature behaves as it would on the air, at instant, fast or real speed, with an instructor console. It cannot be
  mistaken for the real thing or reach the real network.

**Signing and encryption: built in, off by default** ([Signing](signing.md), [Encryption](encryption.md))
: Since 3.0.0-pre5 every release package has signing and encryption built in and does nothing with them until
  switched on: nothing sent over the radio is signed or encrypted by default (internet links are always
  encrypted). One switch, `--encryption off|signing|verify|on|otp`: `signing` signs and checks records, mail and
  stations without hiding anything; `on` encrypts every link, over every modem, for where encryption is legal (it
  is illegal on the amateur bands). Keys can be exchanged, verified and checked for readiness before they are
  needed ([Before the bad day](encryption-keys.md#before-the-bad-day)). Software updates over the network exist but
  are turned off.

## What it is for

- **Emergency and public-service communications.** Served agencies and ARES-style groups pass mail, forms and
  status reports when the internet and phones are down. A post office at the EOC holds mail for field stations
  that check in on a schedule; a form ("power / water / comms / casualties") goes out once, every station answers,
  and the EOC sees the answers on its map. Priority classes keep emergency traffic ahead of everything else.
  [Example: a station status round-up](example-status-roundup.md) sends that form and counts the answers ("12 of
  15 answered, 3 on generator"); [Example: position reports](example-position-reports.md) keeps mobile teams on
  the EOC's map from their GPS.
  [Example: ready-made schedules](example-schedules.md) has a daily NVIS net to start from.
- **Remote data gathering.** A field station writes readings into a synced folder and a schedule carries them to
  headquarters every hour, unattended. [Example: a weather station](example-weather-station.md) does exactly that,
  and [Example: a message auto-responder](example-auto-responder.md) lets anyone ask the station for its newest
  reading (`WX`), the space weather (`PROP`) or a `PING`.
- **A group's own network.** A club, a family spread over several states, an expedition or a remote site: mail and
  files between members over whatever mix of HF, VHF packet and internet each has, with no central service to
  depend on. [Example: a daily bulletin](example-bulletins.md) sends the same text to every member of a
  group label each day.
- **Bridging regions.** Fast local links (packet, VARA FM, an IP mesh) inside each city; HF between cities. The
  router uses each link where it is best, and users never choose.
- **Learning and exercises.** Training mode lets a group practise the whole system, or run a drill with an
  instructor, before anything goes on the air. [Example: exercise traffic](example-exercise.md) plays a drill's messages,
  forms and reports into the stations step by step (a sample: a three-day Colorado blizzard).
- **Just a modem.** For Winlink through Pat, or any program that talks to a P1/P2/P3 modem, `signum-modem` (or
  `--modem-only`) is exactly that, with nothing else running.

## Accurate time is a requirement

The modem does not need the clock, but the network does: the map keeps the newest entry by its timestamp and
refuses entries issued more than 10 minutes ahead; schedules, ALE and probes change channel by the clock;
soundings and every message's lifetime are timed. This is not FT8's sub-second precision, but every station
should keep UTC **to within a second or two**: NTP with internet, NTP fed by a GPS (gpsd; `signum-gps-time-setup`)
without. What needs how much: [Running: why the time matters](running.md#why-the-time-matters-and-how-accurate-it-must-be).

## Future: a full Winlink client

Becoming a **full Winlink client** is a goal for a later version: sending and receiving Winlink mail directly,
with no Pat or Winlink Express in between, over Signum's own links to Winlink gateways (RMS stations and the
CMS). Today Signum is the **modem** for Winlink: Pat or Winlink Express runs the Winlink session over it (P1/P2/P3
through the serial port, or the VARA-style and ARDOP interfaces), and Signum's forms convert to and from
Winlink's format for mail that leaves the Signum network.

A caveat: a client program has to be approved ("certified") by the Winlink Development Team before it may connect
to the Winlink system, and as of December 2026 the team has **paused certifying new Winlink clients** until it
catches up with its backlog. So even when Signum's client is written, when it can be used on Winlink depends on
that approval, not only on the code. Until then, Pat (an approved client) over Signum is the way to use Winlink.

## How far it has been tested

**Tested:** every feature has unit tests and end-to-end tests between stations on one computer (simulated audio
links, the ALSA loopback, TCP on the local machine). File sync, chat and the scheduler have run for
many hours on a two-station loopback pair, syncing every five minutes. Sync over every external modem in
[the table](transports.md#loopback-tests-with-real-modems-2026-12-21-and-2026-12-27) was tested with two copies of
the real modem on one computer (loopback audio); chat, the keyboard link and Signum's payload encryption over Dire
Wolf, ardopcf and XARA; LAN links between stations on the build VM. P1/P2/P3 and GQTor themselves have been tested on the air between real radios (see the release
history for each version).

**Not yet tested, or only partly:**

- The network features (bundles, routing, post offices, mail, forms, aliases, gateways, relays) across a **real
  network of stations on the air**: so far they have run between stations on one computer or a local network.
- Routes with several hops over **mixed transports** on real links, and the behaviour over days when stations
  come and go.
- **Every external modem with real radios** (so far all were tested on the loopback only). **VARA itself has not
  been tested**: it runs only on Windows and no Windows machine was available. XARA and the others speak the same
  host protocol, so VARA is believed to work fine.
- **ALE calls and probes on the air**, and channel charts built from real propagation.
- **Internet mail (the mail gateway) is incomplete and untested** with real mail servers in either direction:
  treat it as still in development. Mail between Signum stations does not depend on it.
- Relays across real NAT routers.
- Training mode with a real class.
- Large networks: the end-to-end tests use a handful of stations.

GQTor is still **alpha**: its waveform may change between versions, and two different versions are not guaranteed
to talk GQTor to each other (they fall back to P1/P2/P3).
