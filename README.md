# Signum

**A P1/P2/P3 HF data modem in software, for Linux.**

Signum turns a Linux computer with a sound card into an HF data modem
for P1, P2 and P3 links, the protocol family widely used for e-mail
over HF radio. Host programs such as Pat (Winlink) use it through a
virtual serial port exactly as they would a hardware modem of the
classic class (terminal commands and WA8DED/CRC host mode), and
programs written for the VARA HF modem use it through a VARA-style TCP
interface. You watch and drive it from a browser GUI modelled on a
hardware front panel, a terminal front panel, telnet or a
WebSocket. It runs on anything from a Raspberry Pi 4 up (though note
that you WILL need a heat sink and a fan on a Pi 4 - without it, the
code will start shedding functionality as the CPU starts to overheat
until it finally just stops responding to incoming transmissions until
the CPU cools again).

**3.0.0-pre1 (pre-release)** adds a **store-and-forward network** on top
of the modem: messages and mail (with optional post offices) to any
station, hop by hop over HF, VHF packet, VARA or the internet with
receipts back; forms; a scheduler with soundings and ALE; an offline
map; and a training mode. It is believed to work, but not every feature
has been tested in every scenario yet: see
[What's new in 3.0](docs/md/whats-new-3.md). The `signum-modem` package
is the modem alone, with chat and file sync.

Since **2.0.0** Signum also has **GQTor**, an experimental,
Signum-to-Signum-only high-performance mode that goes beyond the
P1/P2/P3 hardware-compatibility envelope. The 2.x releases (up to **2.10.0**)
were a series of GQTor speed and sensitivity improvements
(see the [release notes](docs/md/releases.md)); optional post-quantum
encryption came in 2.1.0. GQTor is **alpha quality and
is disabled by default** in this release (enable it with `GQTor 1` in
the console or the web GUI toggle); it falls back to P1/P2/P3
automatically with any non-Signum station, so nothing it does breaks
compatibility. **During alpha its on-air waveform may change between
Signum versions without notice — two different versions are not
guaranteed to interoperate on GQTor** (they fall back to P1/P2/P3,
which stay compatible across versions and with the reference
hardware). It stabilizes and freezes compatibly when it leaves alpha;
that churn is a key reason it is off by default. The design priority
is **reliability first, speed second**. See the **Features** list and
[GQTor](docs/md/gqtor.md).

This is REALLY REALLY important. While GQTor is crazy fast, it's also
crazy new. So far, it's been tested with an audio loopback, between
two radios with a big attenuator between them, and on the air between
two radios a few feet apart on a bench (results below), but not yet
over a real HF path. So you're asking yourself, "Then why the hell
would Jeff release this when it's barely tested on the air and doesn't
quite even work right?". That's a really good question. Two reasons:
1. FCC Part 97.113(a)(4) says a modulation has to be publicly
available before you can use it on the air. I've had my ham license
since 1979, and I like it and want to keep it. 2. So other people can
get a look at the code and give feedback, offer PRs, and play with it
themselves. 3. There is no reason three.

GQTor is turned off on purpose (you can turn it on yourself in the GUI
if you want to try it). Feel free to do so. It does work. Mostly. Kind
of. Most of the time, except when it doesn't. The
modulation/demodulation actually works quite well. The problem I'm
fighting right now is random stalls (pauses) in traffic for no obvious
reason. I'm working on that. But I need on-air testing to do it. Which
means I legally have to publish the code before I can test it. So
don't judge. Yes, in testing, it's as fast (or faster) than VARA or
P4. But that's lab testing, not on-the-air testing. Building
Atmos (see my other github repos) helped find and squash a bunch of
potentially serious bugs before going on the air, but nothing beats
real airtime in real world conditions. The good news is that all of
this testing also helped me make some improvements in the P1/P2/P3
decoding, making them that much better than the real hardware. Just
give me a few more weeks before you judge the new mode. It works, but
it has issues. They'll get fixed. I'm not claiming GQTor is
production-ready or production-quality yet. But it will be.

Last, but not least, there has been zero code optimization for GQTor
to run on a pi4. I suspect it runs fine on a pi5 (I'm not willing to
pay over $300 for one, so I haven't tried it). I suspect I can
optimize the code to run on a pi4, but I have to get closer to a final
state before I start optimizing (as Donald Knuth famously said,
"Premature optimization is the root of all evil."). Some GQTor levels
probably work fine. The slow ones almost certainly don't. Yet. We'll
see.

**Over-the-air bench results (2.5.0 development build, 2026-12-15).** These are bench
tests, not a real path: two radios about 18 inches apart on 6 m (50,640
kHz), each on a short wire antenna, an IC-7300 at minimum power and
an FT-817 at its lowest setting. But they are genuinely over the air:
real transmitters, real receivers, real AGC, no cables or attenuators
between the stations. Each test sent 200 lines of text over a GQTor
link set up by a direct call, four runs of each:

| Text | Direction | Characters | Time | Rate | Highest level | 2.1.0, same bench |
|---|---|---|---|---|---|---|
| Random characters | IC-7300 → FT-817 | 18,101 | 42–55 s (three of four 42 s) | ≈19,700–25,900 characters/min | SL10 | 71 s, 146 s (≈7,400–15,300) |
| English (the GPL-3 text) | IC-7300 → FT-817 | 17,477 | 28–31 s | ≈33,800–37,500 characters/min | SL10 | 31 s, 30 s (≈33,800–35,000) |
| Random characters | FT-817 → IC-7300 | 18,101 | 60–96 s (three of four 60–63 s) | ≈11,300–18,100 characters/min | SL9 | 81 s, 150 s (≈7,200–13,400) |
| English (the GPL-3 text) | FT-817 → IC-7300 | 17,477 | 39–56 s (three of four 39–40 s) | ≈18,700–26,800 characters/min | SL8–SL9 | 37 s, 38 s (≈27,600–28,300) |

Every line arrived intact in all sixteen runs. English moves faster than
random text because GQTor compresses it. The rates run from the first
line sent to the last line received, to the nearest second, so the
short English runs are only good to about ±5 % each, and run-to-run
spread on this bench is larger than that (one run in four took up to
50 % longer). The last column is 2.1.0 run on the same bench the same day (two runs
each): random text now moves about 1.3–3 times as fast in both directions,
and English is the same as it was (English was already fast because it
compresses well). An earlier 2.1.0 bench on 12-11, set up differently,
gave higher English figures (≈44,200 and ≈31,200 characters a minute, one
run each); on today's set-up 2.1.0 does not reach them either.

What limits the top speed on this bench is the radios, not the noise:
an analysis of recorded bench audio found the decoded OFDM blocks
capped at about 12–15 dB by an amplitude error that follows the
signal's envelope (probably the transmitters' ALC at minimum power;
to be confirmed with a dummy load), so the links stay at SL8–SL10.
Work on tracking that in the receiver is under way.

The 12-11 bench also ran 26 soak runs of 60 lines (about 5,400
characters) each on 2.1.0: every line arrived in every run, at
13,000–27,000 characters a minute (most above 21,000) on the strong
path (SL9), 7,000–13,500 on the weak path (SL8), and 11,000–19,600
combined with text going both ways at once. HF, with fading, noise and
a real distance between the stations, will be slower; those tests
come next.

![Signum's front panel during a P3 link](docs/images/gui-panel.png)

On a Raspberry Pi, a cut-down copy of the same panel can run on a 3.5"
480x320 SPI LCD beside the radio, with no browser needed. Here it is
during a P3 link to a Winlink gateway ([The LCD front
panel](docs/md/lcd.md)):

![The LCD front panel on a 3.5" ILI9488 screen during a P3 link](docs/images/lcd.jpg)

Memory requirements for running the modem are very modest. Even the
smallest Pi 4 will run it without issue. It does, however, require a
fairly substantial amount of CPU. Don't expect to run the modem
successfully on a Pi 4 with a GUI desktop and web browser up and
running. The code utilizes multiple cores in order to encode and
decode packets within the tight tolerances required, and requires the
process to run with realtime priority in order to not miss
packets. Because of this, I'm doubtful this code can be successfully
ported to Windows, though feel free to prove me wrong.

Don't try to build this code on a low-RAM Pi 4. While it runs well
with very little memory, compiling the code is a substantial
task. Either cross-compile from a big x86-64 system or at least build
it on a bigger Pi. You could grow old and die waiting for this to
build on a Pi with 2 gig of RAM. This code has not been tested on a Pi
3, but is incredibly unlikely to run there. The CPU requirements are
already extremely tight on a Pi 4 (within a few percent).

Note that timing is incredibly critical with this modem (it's the
protocol itself, not the implementation). Shifting a reply by plus or
minus two milliseconds can be the difference between success and
failure, and the radio has to switch between transmit and receive
quickly and consistently. Three set-ups are tested and work on the air,
and Signum can configure either radio for you in one step (after
saving all of its settings to a file), or you can set it up by hand
from the docs:

- an **Icom IC-7300** with its built-in USB sound card and RTS keying
  ([Icom IC-7300](docs/md/radio-ic7300.md));
- a **Yaesu FT-891 with a Digirig** on its rear DATA jack, keyed by the
  Digirig's RTS line, in plain USB mode
  ([Yaesu FT-891](docs/md/radio-ft891.md)). P3 Winlink links with a
  gateway work; the whole audio path is slower than the IC-7300's (about
  59 ms round trip against 20), which Signum calibrates for.
- a **Yaesu FT-817/817ND/818 with a Digirig** on its rear ACC jack, keyed by
  the Digirig's RTS line, in DIG mode ([Yaesu FT-817](docs/md/radio-ft817.md)).
  Its old 5-byte CAT reaches only the frequency and mode, so the set-up is
  narrower than the FT-891's and a few menu items are set by hand.

Other radios are untested. An earlier attempt with a KX2 could not
switch TX/RX within the tolerances required, and an earlier FT-891
attempt failed too before the set-up above. I'd be surprised if the
modem didn't work with other Icom models with a USB sound card, such
as the IC-705, IC-7200 and IC-7610, as they share similar TX/RX
characteristics. A radio with a separate interface (Digirig,
SignaLink) needs its keying on a hardware line (RTS or DTR), not
VOX. Setting up a radio Signum has no guided set-up for, by hand — the
sound card, the data mode, keying (why VOX and CAT/CI-V TX keying are
unlikely to work), the transmit level, and letting Signum run its own
`rigctld` for the frequency: [Any other
radio](docs/md/radio-other.md).

## Features

- **P1, P2 and P3 ARQ links**, every speed level, short and long
  packets, Huffman and PMC compression, memory ARQ; automatic speed
  changes, break-in and changeover. Defaults match the reference
  hardware's.  Throughput matches the reference class: roughly **tens
  of bps on P1**, **up to ~800 bps on P2**, and **up to ~3.6 kbps
  gross on P3** (Signum measures ~3.1 kbps on a clean P3 link), the
  modem stepping its speed up and down with conditions. Net throughput
  on compressible traffic is higher with compression.
- **Changeover as on the reference unit:** in a keyboard QSO each side
  hands over with **Ctrl-Y** (host mode `%O`/`%I`); text typed while
  receiving waits for it.
- **Automatic changeover** (`PDuplex 1`, GUI "Auto break-in") breaks
  in whenever text is waiting and hands over whenever the text has run
  out, in every mode: what a gateway or peer-to-peer host program that
  answers calls needs (off by default, as on the reference unit:
  [gateways and
  listeners](docs/md/connections.md#running-a-gateway-or-peer-to-peer-listener-set-pduplex-1)).
- **Unproto** (broadcast) in every mode, including P3; **Listen mode**
  to follow other stations' QSOs.
- **Soundings** (`SOUND`, `SOUNDRx 1`): a narrow (150 Hz), publicly
  documented, plain-ASCII sounding with a CW ID, for the coming ALE work;
  other stations' soundings are decoded with the path's S/N, offset and
  fading. Optionally signed in a build with signing (an 8-byte tag, keys
  exchanged by sync and rotated by themselves, nothing hidden)
  ([soundings](docs/md/sounding.md)).
- **Scheduler and channel chart**: move the radio through a UTC timetable
  of frequencies (rigctld), with an optional tune, a sounding, listening
  for soundings, or a sync with a named station at each step. Schedules
  are shared through file sync and adopted by hand. Built-in U.S. rule
  checks refuse what Part 97 does not allow (unattended operation only
  inside the 97.221(b) segments). Every sounding heard and every link's
  S/N goes into a channel chart by station, channel and UTC hour
  ([scheduler](docs/md/schedule.md)). Every station that runs schedules
  needs an accurate clock: NTP with internet, NTP plus a GPS through gpsd
  without; drifting clocks make calls near frequency changes fail. The
  network needs it too: map entries are timestamped (the newer copy wins,
  one more than 10 minutes ahead is refused), and soundings and message
  lifetimes are timed
  ([why the time matters](docs/md/running.md#why-the-time-matters-and-how-accurate-it-must-be)).
  Example: a field weather station that reports to HQ on an hourly
  scheduled sync ([example](docs/md/example-weather-station.md),
  `examples/weather-station/wx-station.py`).
- **ALE** (alpha, not yet tried on the air): call a station on the best
  channel its schedule puts it on, ranked by both stations' charts
  (narrow CALL, its ACK, then a sync there; no answer, the next channel),
  and probe paths both ways on any band at any time (PROBE, ACK,
  REPORT), by hand or from a schedule ([ALE](docs/md/ale.md)).
- **Positions and an offline map**: this station's position from GPS or
  set by hand, sent in soundings at the precision you choose (none,
  locator, or lat/lon to 2-5 decimals); other stations' positions as
  sent or typed in, with a label; a line map (no internet needed) of the
  stations by how well they are heard ([positions](docs/md/position.md)).
- **File sync between two Signums** — a built-in
  folder-synchronisation application (a store-and-forward,
  Dropbox-style sync) that mirrors files across the HF link, resuming
  where it left off and using Signum's compression so only what
  changed goes over the air ([file sync](docs/md/sync.md)). The same
  sync also runs over TCP (encrypted on the internet, in every build),
  AX.25 packet through Dire Wolf, and a VARA HF or VARA FM modem
  (tested with the open-source XARA only, not VARA itself, for want of a
  Windows machine; believed to work fine); Signum picks the transport
  ([transports](docs/md/transports.md)).
- **A store-and-forward network (alpha, new in 3.0.0-pre1)** built on
  sync: [messages and mail](docs/md/bundles.md) to a call sign, an
  internet address (internet mail is incomplete, untested and still in
  development) or an `@alias` (expanded at the sender, members as
  blind copies), [forms](docs/md/forms.md) whose short answers travel
  back to HQ and show on the map, priority classes (routing and
  emergency traffic first), airtime limits per transfer, and receipts
  back to the sender. Each station publishes a
  [node record](docs/md/nodes.md) (key, position, labels, links); the
  [router](docs/md/routing.md) picks the next hop over every link it
  knows, and nobody picks a transport. Stations with the internet act as
  [gateways](docs/md/gateways.md) (mail, space-weather
  bulletins) and relays for stations behind NAT. An optional
  [post office](docs/md/postoffice.md) holds mail for stations until
  they collect it (both sides sign up; "held" and "delivered" receipts,
  a backup office, a fallback to a direct route), so a station need
  only ever reach its office. The Network and Messages tabs show and
  edit it all.
- **Nothing signed or encrypted over the air by default.** The release
  packages (and `./configure` alone) send records, messages, mail and
  soundings unsigned and explicitly marked so; `./configure
  --enable-signing` signs and checks them all (no encryption), and
  `--enable-encryption` adds link encryption for non-amateur use.
  Internet links are encrypted in every build ([signing](docs/md/signing.md)).
- **Two packages:** `signum`, the full suite, and `signum-modem`, the
  modem with chat and direct file sync only (`./configure
  --disable-network`); each replaces the other
  ([installing](docs/md/install.md#two-packages)). Software updates over
  the network are turned off in every build ([why](docs/md/updates.md)).
- **Several Signums on one account:** each with its own state folder
  (`--state-dir`; [running](docs/md/running.md#two-signums-on-one-machine)).
- **Chat** — a built-in keyboard-chat application for live
  Signum-to-Signum conversations over the link
  ([chat](docs/md/chat.md)).
- **Host-mode serial port** (a pty) for Pat and other host programs:
  terminal mode with the classic command set, WA8DED host mode with
  and without CRC.
- **VARA-style host interface** (TCP ports 8300 and 8301) for programs
  written for VARA HF: Pat's `varahf` driver, Winlink Express and
  others.  Over the air the links are still P1/P2/P3, so the other
  station is a P1/P2/P3 station, not a VARA one. It also lets Pat
  **answer calls** in these modes, which its `pactor` driver cannot: a
  peer-to-peer Winlink listener. Tested with Pat on both ends
  ([details](docs/md/connections.md#the-vara-style-interface-ports-8300-and-8301)).
  Becoming a **full Winlink client** itself (no Pat needed) is a future
  goal; it also needs the Winlink Development Team's approval, and the
  team has paused certifying new clients until it clears its backlog
  ([details](docs/md/whats-new-3.md#future-a-full-winlink-client)).
- **ARDOP host interface** (TCP ports 8515 and 8516) for programs
  written for an ARDOP TNC: Pat's `ardop` transport and others. ARDOP
  is the *open* connected-mode ARQ host protocol, so this is the open
  counterpart of the VARA-style interface. Over the air the links are
  still P1/P2/P3, and it too lets Pat answer calls
  ([details](docs/md/connections.md#the-ardop-interface-ports-8515-and-8516)).
- **Prometheus metrics** (`--metrics [ADDR:]PORT`): a read-only
  `/metrics` endpoint — link state, throughput, CPU health and the
  "xruns", stuck-key count, SNR — for LibreNMS, Prometheus or a plain
  scrape. Off by default; safe to bind to the LAN
  ([monitoring](docs/md/monitoring.md)).
- **MQTT telemetry** (`--mqtt HOST[:PORT]`): publish-only state, events
  and stats on an MQTT broker for home automation; several stations can
  share one broker (`--mqtt-id`). Off by default, no TLS
  ([details](docs/md/connections.md#mqtt-telemetry---mqtt-hostport)).
- **Browser GUI**: a hardware-style front panel (lamps, seven-segment
  readouts, tuning row, UTC and local clocks), receive waterfall,
  every setting on one Configure tab (live, or kept in a settings file
  for the next start), a terminal, the log. Self-contained, works
  offline.
- **Terminal front panel (TUI)** for SSH sessions, a **telnet**
  command interpreter (port 3000), a **WebSocket command shell** and a
  **JSON WebSocket API** (port 8770) for your own programs.
- **LCD front panel** (`signum-panel`) for a 3.5" 480x320 ILI9488 SPI
  screen on a Raspberry Pi: the GUI's panel cut down, with the same
  look, the CPU temperature and, in an encryption build, the
  encryption state. The `.deb` installs it as a systemd service, which
  starts once its options are set. A browser simulator of the screen
  lets you try it without one ([LCD front panel](docs/md/lcd.md),
  [wiring](docs/md/display.md)).
- **PTT** by RTS or DTR, Icom CI-V, or Hamlib's rigctld; a key-down
  watchdog that is always on, and a check that unkeys a radio held
  keyed by a second keying path. Optional **tuning** before each new
  call for an automatic antenna tuner (off by default): the radio's
  own tune cycle through rigctld when the rig supports it, else a
  steady tone.
- **Icom IC-7300 set-up in one step:** Signum finds the radio on USB,
  backs up its settings, sets its menus for Signum over CI-V (each
  setting read back; never its power or frequency) and fills in the
  sound card and PTT; a restore puts the radio back. Command line or
  GUI.
- **Yaesu FT-891 set-up in one step** (with a Digirig): Signum finds
  the radio and the Digirig, saves **every** setting the radio has
  (all menu items, VFOs, memory channels) to a file, sets it up for
  Signum over CAT (plain USB, rear DATA jack in, filters, DSP off;
  each setting read back; never the frequency or memories), and fills
  in the sound card, its mixer and PTT. A restore puts the radio
  back. Command line.
- **Yaesu FT-817/818 set-up** (with a Digirig on the ACC jack): Signum
  reads the frequency and mode over the radio's old 5-byte CAT and
  sets the operating mode to DIG; the menu items it cannot reach over
  CAT are a short set-by-hand list. A backup and restore cover the
  frequency and mode. Command line.
- **More than one radio:** `radio = auto` uses the settings of the
  radio plugged in (each radio's own file), so swapping an IC-7300,
  FT-891 or FT-817 needs only a restart.
- **Self-calibration** of the audio path's timing and the sound card's
  clock error from normal links.
- **Made for small computers:** real-time priority, the CPU clock held
  up during links, a **CPU health** lamp (OK / BUSY / STARVED) that
  says what is late and what to do, and adaptive CPU features that
  drop expensive options level by level on a slow computer.
- **Optional encryption between two Signums, for non-amateur use
  only** (**illegal on the amateur bands**); built in only with
  `./configure --enable-encryption`, off until turned on, first use
  needs the `NOT-AMATEUR` acknowledgement: pre-shared keys or station
  key pairs (Noise IK/XX, AES-256-GCM, fresh keys every link for
  forward secrecy), checked by fingerprint or by an 8-digit SAS
  compared by voice; zstd compression with an English dictionary
  before encryption; never a fallback to clear text; a **Verify** mode
  proves the other station's key without encrypting. Also an optional
  **one-time-pad (OTP)** mode: a pre-exchanged pad gives
  information-theoretic confidentiality, with the pad consumed as the
  link runs. Not compatible with any other modem's AES
  ([Encryption](docs/md/encryption.md)).
- **Post-quantum encryption (PQC):** built in with encryption
  (`./configure --enable-encryption`, OpenSSL 3.5 or later; `--no-pqc`
  leaves it out) and off until turned on,
  that adds quantum-resistant key exchange (**ML-KEM-768**, the NIST
  standard) alongside today's X25519, so traffic recorded now stays
  private even against a future quantum computer ("harvest now,
  decrypt later"). `--encryption-pq on` requires it: the link is **PQC
  or it fails, never a fallback** to non-PQC. The larger keys make the
  connect longer (seconds on a good channel, more on a poor one); data
  then runs at normal speed
  ([Encryption](docs/md/encryption.md#post-quantum-encryption-pqc)).
- **The clock from GPS in the field:** `signum-gps-time-setup`
  (opt-in) sets chrony and gpsd up so the clock comes from the network
  when there is one and from a USB GPS when there is not
  ([details](docs/md/running.md#the-clock-network-first-gps-when-there-is-none)).
- **Learn it without a radio:** [training mode](docs/md/training.md)
  (`--training NAME`, or Configure → Training) runs the station on a
  separate network over the internet with simulated HF/VHF/VARA FM
  links, never touching a radio; `signum-training` starts a whole class
  network on one computer.
- **Try it without a radio:** `signum-loopback` runs two stations
  joined by the ALSA loopback driver for testing, evaluation, and
  development (or just playing around). For work that depends on
  taking turns (ARQ, the GQTor upgrade, break-in), `signum-simplex`
  joins two stations through a proper **simplex (half-duplex)**
  channel — one frequency, a keyed station deaf, collisions if both
  key at once — with an optional realistic HF atmosphere.  See
  [Testing without radios](docs/md/simulators.md).
- **Automatic Detection of a Signum Peer** Signum can detect when the
  modem on the other end is another instance of Signum and switch off
  bug emulation and use more modern compression (zstd with an English
  dictionary on a plain link, in every build) or other features not
  implemented by the hardware manufacturer. This is indicated by an
  LED on the virtual front panel.
- **Improved Performance** All Signum features match hardware
  specifications at a minimum, but many features (sensitivity, etc)
  exceed the original hardware while remaining 100% compatible.
- **GQTor — a new high-performance mode, Signum-to-Signum only (ALPHA).**
  When both ends are Signum, the stations can negotiate up to **GQTor**, a
  fourth mode that drops the hardware-compatibility constraint to go faster:
  OFDM with **LDPC** coding from BPSK up to **256-QAM**, a receiver that
  detects each burst's speed level by itself (so the sender changes level
  every burst with no handshake, from the SNR the receiver reports back),
  zlib compression of the whole link's text, and cancellation of steady
  carriers in the passband. Below the OFDM levels the ladder continues into a
  **weak-signal M-FSK floor** (MF1–MF5, 7 to 226 bit/s per block, constant
  envelope, full ARQ), so a GQTor link keeps going when the band fades far below
  where P3 stops; `GQMIn N` sets the slowest level a station will use (MF3 by
  default). It falls back to P1/P2/P3 automatically with
  hardware modems, so it never breaks compatibility. `MYLevel 4` is the
  level that allows GQTor (`MYLevel 3` and below keep a link P1/P2/P3-only, as
  on a reference modem), and `GQMax N` caps the GQTor speed level. Two
  Signum stations can also **call each other directly in GQTor**, with no
  P1/P3 phase (`GQCall`, `--gqtor-only` for a station that scans
  frequencies); a call nobody answers that way becomes the ordinary P1 call.
  **GQTor is
  ALPHA in this release and is DISABLED by default** — enable it with
  **`GQTor 1`** (or `MYLevel 4`) in the console (`GQTor 0` turns it back off)
  or the GQTor toggle in the web GUI (also off by default). See
  [GQTor](docs/md/gqtor.md). **Measured in the simulator** (2026-12-06; for
  the on-air bench results see the top of this page): at the same transmit peak power, a 60,000-character text runs at
  ~161,000 characters per minute with a direct GQTor call against P3's ~34,000
  on a clean channel 40 dB below the peak; ~101,000 at 26 dB; ~38,500 against
  ~21,800 at 14 dB (~36,800 in 2.1.0); quiet rural 20 dB ~31,500 against ~18,400; polar flutter 25 dB
  ~20,200 against ~10,400; and the same with the two radios up to 100 Hz apart
  (the receiver measures and removes the offset, to ±150 Hz). Under heavy static
  (25 dB, 2026-12-13, 16 paired seeds) GQTor 2.3.0 moves ~4,500 characters per
  minute on NVIS and ~3,100 on noisy urban, a little over twice what 2.2.0 moved on
  the same seeds (~2,100 and ~1,400), and ~38,700 on a clean 14 dB channel (+14 %):
  the receiver decodes an OFDM burst before searching for M-FSK floor frames, tries
  the fallback rungs in parallel, and the ends no longer stay in floor timing after
  one lost acknowledgement. 2.4.0 chooses its speed with one model of
  what each level actually delivers instead of a stack of rules; in the simulator
  (2026-12-14, 8 paired seeds per point) that moved noisy urban at 25 dB from ~1,000 to
  ~2,400 characters per minute, NVIS from ~2,400 to ~4,400, residential from ~12,100
  to ~16,600, polar flutter from ~17,000 to ~23,500 and a clean 14 dB channel from
  ~36,300 to ~41,700, all on the same seeds and load. In 200 s that is still only part of the text. At the weak end, on the same
  scale: ~2,400 characters per minute at a clean 0 dB, ~1,300 at −2 dB, ~800 at
  −6 dB and ~450 at −10 dB, all on the M-FSK floor (simulator). The slowest
  level, MF1, decodes half of single blocks at about −21.3 dB and 90 % at about
  −20.6 dB (a code over GF(16) and a longer listening window, new in 2.3.0; −19.4 and
  about −19.0 dB in 2.2.0). GQTor was
  developed against a purpose-built HF channel
  simulator ([atmos](https://github.com/jfrancis42/atmos)) that models
  impulsive noise, interference, multipath, fading and front-end effects.

## Requirements

- Linux with ALSA. A Raspberry Pi 4 (64-bit OS) is the slowest supported
  computer; any current x86-64 machine works
  ([measured details](docs/md/performance.md#minimum-hardware)).
- To build: a C++17 compiler (g++ 12 or later), GNU make, the ALSA,
  Opus, zlib, liblzma and zstd development files (`libasound2-dev libopus-dev
  zlib1g-dev liblzma-dev libzstd-dev` / `alsa-lib-devel opus-devel zlib-devel
  xz-devel libzstd-devel`), OpenSSL 3 (`libssl-dev` / `openssl-devel`: internet
  links are encrypted in every build), and, only for an encryption
  build (`./configure --enable-encryption`), OpenSSL 3.5 or
  later (post-quantum encryption comes
  with it; `--no-pqc` for classical encryption only, which needs
  OpenSSL 3.0), and `setcap`
  (`libcap2-bin`) for real-time priority. About 2 GB of memory for the
  compiler.
- Python 3 for the terminal front panel (standard library only).
- Package lists for Raspberry Pi OS, Debian, Ubuntu, Linux Mint, Fedora and
  Arch, and the optional extras (Hamlib's `rigctld`, Pat):
  [Installing](docs/md/install.md#packages-by-distribution).
- For a radio: a sound card or the radio's USB audio, and a PTT line (a
  serial port's RTS/DTR, CI-V, or rigctld). **Not VOX** ([why](docs/md/radio-setup.md#why-not-vox)).

## Quick start

Ready-built packages for 64-bit x86 and ARM (Debian, Raspberry Pi OS,
Ubuntu, Mint: a `.deb`; anything else: a tarball), the full suite
`signum` and the modem-only `signum-modem`, are on the
[releases page](https://github.com/jfrancis42/signum/releases)
([details](docs/md/install.md#release-packages)). To build it yourself,
on Debian, Ubuntu, Linux Mint or Raspberry Pi OS ([other distributions](docs/md/install.md#packages-by-distribution)):

```
sudo apt install g++ make pkg-config libasound2-dev libopus-dev zlib1g-dev liblzma-dev libzstd-dev libssl-dev libcap2-bin alsa-utils python3   # Debian, Ubuntu, Mint, Raspberry Pi OS
./configure && make                  # unsigned on the air; --enable-signing, or --enable-encryption
sudo make install                                                 # optional: runs from the source tree too
```

Try it with no radio: two stations on this computer.

```
signum-loopback                  # station A: http://127.0.0.1:8771/  station B: http://127.0.0.1:8772/
```

Open station A's GUI, connect to `TESTB`, type. `signum-loopback stop` ends
it.

With a radio:

```
signum-start --call N0CALL --alsa plughw:CARD=CODEC --ptt rts:/dev/ttyUSB0
```

then open **http://127.0.0.1:8770/** in a browser. The terminal shows the TUI;
quitting it stops Signum.

An **Icom IC-7300** needs nothing but its USB cable. Signum sets the radio
up itself (after a backup of its settings and your typed confirmation; never
its power or frequency) and fills in the sound card and PTT:

```
signum --configure-my-ic7300-and-overwrite-its-settings
signum-start --call N0CALL
```

(or **Configure » Radio & audio » Set up my IC-7300…** in the GUI;
[details](docs/md/radio-ic7300.md#zero-effort-set-up)). To use the radio with a hardware modem on its ACC socket instead, and back, there is a second
set-up ([details](docs/md/radio-ic7300.md#using-the-radio-with-an-external-modem-instead)).

A **Yaesu FT-891 with a Digirig** (the radio's USB cable for CAT, the Digirig on its rear DATA jack) is set up the
same way, after a backup of every setting it has
([details](docs/md/radio-ft891.md)):

```
signum --configure-my-ft891-and-overwrite-its-settings --ft891-power 25
signum-start --call N0CALL
```

Connect Pat: in Pat's `config.json`

```json
"pactor": {"path": "/tmp/ttysignum0", "baudrate": 57600, "rig": "", "custom_init_script": ""}
```

and `pat connect pactor:///CALL` (`pactor` is Pat's own name for this class
of modem). Or through the VARA-style interface, which also lets Pat answer
calls (`pat --listen varahf http`):

```json
"varahf": {"addr": "127.0.0.1:8300", "rig": "", "ptt_ctrl": false}
```

and `pat connect varahf:///CALL`. Keep `ptt_ctrl` false: Signum keys the
radio itself.

## Documentation

The [user guide](docs/md/README.md):

- [Release history](docs/md/releases.md): what each version added and fixed
- [Installing](docs/md/install.md) and [Getting started](docs/md/getting-started.md)
- [The GUI and the TUI](docs/md/gui.md), [the LCD front panel](docs/md/lcd.md) and [its wiring](docs/md/display.md)
- [Connecting programs](docs/md/connections.md): Pat, gateways and listeners (`PDuplex 1`), telnet, the VARA-style interface, WebSocket, logins
- [Radio set-up](docs/md/radio-setup.md): sound card, PTT, levels, calibration;
  the [Icom IC-7300](docs/md/radio-ic7300.md), the [Yaesu FT-891 with a Digirig](docs/md/radio-ft891.md),
  the [Yaesu FT-817 with a Digirig](docs/md/radio-ft817.md) step by step, and [any other radio](docs/md/radio-other.md)
- [Modes and speed levels](docs/md/modes.md), [GQTor](docs/md/gqtor.md), [Console commands and host mode](docs/md/commands.md)
- [Signing and the build tiers](docs/md/signing.md), [Encryption](docs/md/encryption.md) (non-amateur use only), [chat](docs/md/chat.md), [file sync](docs/md/sync.md),
  [transports](docs/md/transports.md), [bundles and messages](docs/md/bundles.md), [forms](docs/md/forms.md),
  [node records](docs/md/nodes.md), [routing](docs/md/routing.md), [gateways](docs/md/gateways.md),
  [software updates](docs/md/updates.md) (turned off), [scheduler](docs/md/schedule.md), [example: a weather station](docs/md/example-weather-station.md), [ALE](docs/md/ale.md), [soundings](docs/md/sounding.md),
  [positions](docs/md/position.md), [modem only](docs/md/modem-only.md), [training](docs/md/training.md), [monitoring](docs/md/monitoring.md), [testing without radios](docs/md/simulators.md)
- [Hardware and performance](docs/md/performance.md): real-time priority, CPU clock, CPU health
- [Running Signum](docs/md/running.md) (systemd service), [Command-line options and the settings file](docs/md/options.md)
- [Troubleshooting and FAQ](docs/md/troubleshooting.md)

The same as PDF: the [user guide](docs/signum-user-guide.pdf), the [WebSocket API](docs/signum-websocket-api.pdf)
and the [man page](docs/signum.1.pdf) (`man signum` after installing); `make docs` rebuilds them
(needs pandoc, LuaLaTeX and groff: [docs/pdf/README.md](docs/pdf/README.md)). Developers: the
WebSocket protocol in [src/web/README.md](src/web/README.md).

## Compatibility

Signum interoperates over the air with PACTOR-1, PACTOR-2 and PACTOR-3
equipment, and its host interface is compatible with host software
written for the SCS PTC-II. Its defaults match the PTC-II's (one
deliberate exception: Signum's [peer
marker](docs/md/connections.md#the-peer-marker-is-the-other-station-a-signum),
which the PTC-II skips silently), and its console answers were checked
byte for byte against recordings of the PTC-II's firmware.  PACTOR,
SCS and PTC-II are trademarks of their respective owners (SCS GmbH &
Co. KG). Signum is not affiliated with, endorsed by or supported by
them; do not ask them for help with it. Apart from this section, this project calls that hardware "the
reference unit" and its firmware "the reference firmware", and the
modes P1, P2 and P3 in order to avoid infringing on Trademarks.

### VARA

Signum also offers VARA HF's host interface (TCP ports 8300 and 8301),
so programs written for VARA HF can drive it. This is compatibility
with VARA's *programs*, not with its radio protocol. Over the air the
links are still P1/P2/P3, so the station at the other end must be a
P1/P2/P3 station.

| At your end, or at the other end | Works with Signum |
|---|---|
| Pat, `pactor` driver (the serial port) | yes, tested |
| Pat, `varahf` driver (ports 8300/8301) | yes, tested on both ends of a link; it can also answer calls, which the `pactor` driver cannot |
| Winlink Express and other VARA HF programs | expected to, through ports 8300/8301; not tested yet |
| a Winlink gateway listed for P1, P2 or P3, another Signum, the reference unit | yes, over the air |
| a VARA HF or VARA FM gateway, VarAC, any station running VARA | **no**: Signum does not speak VARA on the air, so neither side hears the other |

VARA-only extras (VarAC's CQ frames, VARA's own encryption) have no
counterpart in Signum and are refused. Set-up and the full command
list: [the VARA-style
interface](docs/md/connections.md#the-vara-style-interface-ports-8300-and-8301).
VARA is the work of José Alberto Nieto Ros, EA5HVK. Signum is not
affiliated with or supported by him.

### Known issues

- **P3 link set-up under fast fading.** In the simulator, a few percent
  of P3 links on a polar-flutter channel (25 dB) used to connect but
  never finish setting up, delivering nothing until they timed out
  (~2 minutes). The most common cause, the caller reading the called
  station's P3 accept as "P1 only", is fixed (receive side only; see
  the [release history](docs/md/releases.md)). The commonest remaining
  stall, the caller taking the start of the called station's first
  reply 14–20 ms early when one tone is fading and then never finding
  its P3 packets, is fixed too (fix 286, receive side). Two rarer
  causes of the caller timing the reply correctly yet decoding none of
  the called station's first P3 packets are addressed: the caller
  now also looks above the level it expects (fix 287), and a called
  station that misread the caller's fall-back as a request for the
  long level-1 packet now notices and follows the caller (fix 288). In
  the simulator no stall was seen in 138 links on polar flutter 25 dB
  with these fixes, but a cause rarer than about 1 in 100 links cannot
  be ruled out, and none of this has been seen on the air.
- **P3 calls on one bench radio pair.** On the air bench, P3 calls from
  an IC-7300 to an FT-817 connected and delivered nothing in 13 of 13
  runs one morning, then every line in 10 of the next 11, with nothing
  changed but a CAT frequency write to the FT-817. The cause is not
  known and may be in the radio. GQTor on the same path delivered
  every line in every run.
- **GQTor: a late NAK can collide with the sender's retransmit.** A
  receiver that could not decode two bursts answers with a "late NAK",
  and now and then it keys within about 0.15 s of the sender's
  retransmit, too close for listen-before-talk; that exchange is lost.
  Since 2.4.0 this no longer happens on a clean channel (no late NAK at
  all in 43 simulated links at 14 dB, none in 2.8.0's 16). Under heavy
  static 2.8.0 halved it: about 1 collision in 16 links (simulator,
  64 links of static), at about 11 s each. The cause is that the
  receiver decides the NAK when a slow decode finishes, not on the
  sender's schedule. `GQTOR_TURN=1` keys the late NAK only while the
  sender is sure to be listening. None of its NAKs collided, but a
  later decode's ack often takes the NAK's place and races the same
  way, so collisions and throughput are unchanged and it is off.
  Neither holding the NAK nor making the sender wait for it helps
  either. With the burst-length fixes (`GQTOR_REM_WIDE`,
  `GQTOR_REM_SL5`, on after 2.8.0) acks collide far less (all
  collisions under static 51 → 18 in 64 links), but late-NAK
  collisions rose to about 1 in 9 links (7 in 64; 11 in 95 over three
  batches, against 4 in 159 without). The cause of the rise is not
  known.
- **GQTor under heavy static** (NVIS, noisy urban, in the simulator)
  still moves only part of a 60,000-character text in 200 s, although
  2.3.0 moves about twice what 2.2.0 did. 2.5.0's receiver no
  longer decodes the same failed audio twice, which helps noisy urban
  most (+53 % to +75 %). Since 2.6.0 the steady-line canceller also
  learns under static, which moves noisy urban another +46 %
  ([GQTor](docs/md/gqtor.md), "Heavy static"). Since 2.7.0
  the receiver centres its timing window on NVIS's 3 ms echo and no
  longer spreads the static when it corrects the radios' frequency
  offset: NVIS +81 % at 25 dB, +49 % at 10 dB, several times more with
  the radios a few hertz apart. NVIS is still limited by impulses the
  receiver cannot tell from the signal (without static it would move
  about six times as much). Part of its echo is still longer than the
  fast levels' guard interval; a longer guard interval (`GQTOR_LONGCP`,
  off) lets those levels decode but did not raise NVIS throughput, since
  NVIS links run at the slower levels, where static is the limit. Since
  2.8.0 the receiver's burst start/end tests are no longer fooled by
  impulses, so acks arrive on time: NVIS +161 % at 10 dB and +134 % at
  25 dB, noisy urban +34 % (smaller gains, +49 % and +11 % on NVIS, when
  the simulator filters the static like an SSB receiver). The owner's
  recordings of heavy local noise on 80, 40, 20 and 10 m (New Mexico,
  2026-12) turned out loud but not impulsive, like plain Gaussian noise;
  on them 2.8.0 moves the same as 2.7.1. So that gain applies to
  impulsive static such as lightning, and how closely the simulator's
  impulses match real lightning is still unmeasured. Work continues.
- **An idle GQTor station on a noisy band still uses more CPU than on a
  quiet one.** In the simulator, two stations listening for GQTor calls on
  noisy-urban, NVIS or residential static used 1.5–1.7 cores of a
  Raspberry Pi 4, down from 2.5–2.9 before the call listener's presence
  gate. On a silent channel they use about 0.6 of a core. The rest is the
  other receivers' work under static, not the call listener.
- **The GQTor rung controller (default since 2.4.0) is untested on
  the air.** It was chosen on simulator results only. If a link picks
  levels badly, `GQTOR_CTRL=0` brings back the earlier rules; please
  report it.
- **The IC-7300 keys on RTS when USB SEND = RTS.** Any program that
  opens the radio's serial port (gpsd, a second rigctld, a USB
  re-plug) can key the transmitter. Keying over CI-V (`--ptt civ:`)
  avoids it but lost receive in 5 of 7 bench links, so RTS stays the
  default: keep gpsd and other programs off the port (see the
  [IC-7300 chapter](docs/md/radio-ic7300.md)).
- **The M-FSK floor changed in 2.3.0.** A 2.2.0 station cannot decode a
  2.3.0 station's MF1–MF5 blocks, and the other way round: both ends need
  2.3.0, or `GQTOR_MFSK_NB=0` on the newer end.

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
(details elsewhere in this document).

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

Rather than chase P4 compatibility, Signum 2.0.0 heads in a different
direction: **GQTor**, a new Signum-to-Signum-only mode that drops the
hardware-compatibility constraint to go faster and reach deeper into the
noise than P1/P2/P3 can (see [GQTor](docs/md/gqtor.md)). It is
**alpha and off by default** in this release.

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
and do it yourself. I'm open.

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
| Opus (libopus) | BSD-3-Clause | the receive-audio stream to the GUI; dynamically linked |
| zlib | Zlib | GQTor and chat compression; dynamically linked |
| liblzma (xz) | 0BSD / public domain | file sync compression; dynamically linked |
| OpenSSL libcrypto 3 | Apache-2.0 | every build: X25519, AES-256-GCM, SHA-256 and Ed25519 for the internet links' encryption and the node key; with `--enable-signing`, Ed25519 signatures on the air; with `--enable-encryption` also HMAC, PBKDF2 and ML-KEM-768 (OpenSSL 3.5+, not in a `--no-pqc` build); dynamically linked |
| zstd (libzstd) | BSD-3-Clause (or GPL-2.0) | Signum's compression between two Signums, plain or encrypted links; dynamically linked; every build |
| libjpeg-turbo, libpng, libwebp, libheif (for radio copies) | IJG/BSD-3-Clause/zlib, libpng, BSD-3-Clause, LGPL-3.0 | the sync's radio-sized photo copies; dynamically linked; only with `--enable-images` (libjpeg needed, the others when found) |

The GUI loads nothing from elsewhere: no web fonts, no JavaScript
libraries.  Signum's own code (the WebSocket server, SHA-1 and base64
for its handshake, the JSON reader, the TUI's WebSocket client) is
written for Signum.
