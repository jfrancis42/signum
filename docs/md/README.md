# Signum user guide

Signum is two things in one code base: an HF data modem in software for a
Linux computer with a sound card (P1, P2 and P3, compatible with the hardware,
and GQTor between two Signums), and store-and-forward comms software (chat,
file sync, messages, mail, forms, routing across a mesh) that works the same
over Signum's modems, over other people's modems (VARA-protocol modems such as
XARA, ardopcf, Dire Wolf, KISS TNCs, SCS PACTOR modems) and over TCP. The aim is
that **the modem is invisible**: every feature over every modem
([Transports](transports.md)). This guide covers everything a station operator
meets, from installing it to working stations and finding faults.

![Signum mesh: three HF hubs over a USA map, each with VHF/UHF packet leaf nodes](../images/mesh-usa.png)

*A mesh of HF hubs with VHF/UHF packet leaves. N0AAA-1 sends to N0QQQ by call sign and the stations work out the
path ([Routing](routing.md)).*

New in 3.0.0-pre5, and where each is described: chat and the keyboard link over every modem, `--use-modem`
([Transports](transports.md#forcing-a-modem---use-modem)); chat for directly linked stations only
([Chat](chat.md)); picking a station in Chat or Sync selects its modem and tunes the radio, `--dest-tune`
([Transports](transports.md#picking-a-station-its-map-entry)); a Disconnect button on every modem's panel
([The GUI](gui.md#the-panel-for-other-modems)); the sync folders in `~/signum` ([File sync](sync.md#where-the-sync-folders-are)); encryption over every modem
([Encryption](encryption.md#over-every-modem-native-or-payload)); signing and encryption in every package, off by
default, one switch ([Signing](signing.md#the-switch)); keys before the bad day
([Encryption keys](encryption-keys.md#before-the-bad-day)); Signum instances over a LAN, WAN or VPN
([Transports](transports.md#signum-instances-over-a-lan-wan-or-vpn)); areas and the backbone
([Routing](routing.md#areas-and-the-backbone), [Node records](nodes.md#areas-and-the-active-list)); the watch plan
([Node records](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)); fixed, portable, mobile
([Node records](nodes.md#fixed-portable-mobile)); beacons on packet and VARA FM / XARA FM, the heard list and its chart
([Beacons](beacons.md)); probes over external modems
([Soundings](sounding.md#probes-over-external-modems-and-ip)); one `signum-loopback` with the modem as a parameter, `--crypto` for every modem
([Getting started](getting-started.md#1b-the-same-with-another-modem-signum-loopback-modem)); format versions and the
network flavor ([Compatibility](compatibility.md)). The full list: [Release history](releases.md).

| Page | What it covers |
|---|---|
| [What's new in 3.0](whats-new-3.md) | the store-and-forward network added in 3.0 (messages, mail, post offices, routing, forms, transports, scheduler and ALE, map, training mode, build options), what it is for, and how far it has been tested |
| [Installing](install.md) | the three release packages (`signum-modem`, the modems only; `signum-all`, everything; `signum-comms`, everything but the modems), package lists for Debian, Ubuntu, Linux Mint, Fedora and Arch, building unsigned, with signing or with encryption, `make install`, what goes where, real-time priority set-up |
| [Getting started](getting-started.md) | trying it with no radio (`signum-loopback`), the same over somebody else's modem (`signum-loopback MODEM`: `xara-licensed`, `1200-direwolf` and 14 more), `signum-start`, a first link on the air, where to go next for the network |
| [The GUI and the TUI](gui.md) | the browser GUI: front panel, every tab, card and setting; the terminal front panel |
| [The LCD front panel](lcd.md) | the front panel on a 3.5" 480x320 ILI9488 SPI screen on a Raspberry Pi: wiring, set-up, the service, the browser simulator |
| [The LCD: wiring and first start](display.md) | connecting the ILI9488 screen to the Pi: pins, checks before powering it, pins kept for touch, the first start and what to do if the picture is wrong |
| [Connecting programs](connections.md) | the host-mode serial port and Pat, running a gateway or peer-to-peer listener (`PDuplex 1`), telnet (port 3000), the VARA-style interface for programs written for VARA (ports 8300/8301), the ARDOP interface for programs written for an ARDOP TNC (ports 8515/8516), the Prometheus `/metrics` endpoint, the WebSocket shell and API (port 8770), logins and security |
| [Chat](chat.md) | the built-in keyboard-to-keyboard chat (the Chat tab): one-to-one text messages between two directly linked stations (not carried over store-and-forward paths), over whichever transport reaches the station (Signum's modem, an external modem, TCP), queued until a connect, delivered/failed receipts, per-call-sign histories; wire-compatible with `hf-chat` |
| [File sync](sync.md) | the built-in file sync (the Sync tab): a per-peer folder (in `~/signum`) kept identical at two stations over the link (three-way merge, deltas, compression, content cache, progress + ETA); wire-compatible with `hf-sync` |
| [Bundles](bundles.md) | store-and-forward over sync: files and messages to stations you do not sync with (`to/<CALL>/`, `.signum-dest`, the Messages list), with custody, receipts, expiry, chunks and priority |
| [Forms](forms.md) | forms sent once, compact reports (a few dozen bytes of answers) back to the form's destination; the Forms tab, the HQ results table and CSV, form results coloured on the map |
| [Gateway services](gateways.md) | stations with internet serving the rest: signed space-weather bulletins (`--gw-spacewx`), mail to and from the internet (`--gw-mail`); how Winlink, web/AI and SMS bridges would fit |
| [Software updates](updates.md) | **turned off in every build** (the code is kept). Was: new releases over the network for stations off the internet: the offline release key, signed manifests and packages checked at every hop, fetch on request, install only on a click (or `--updates install=auto`), the root helper, `signum-release-sign` |
| [Node records](nodes.md) | the network map: one record per station (key, position, labels, links, LAN addresses, the watch plan, area), flooded summary first; areas and the active list; pinned keys, rotation and revocation; anycast and group labels, controlled labels with grants |
| [Compatibility](compatibility.md) | every on-the-wire and synced format with its version, the network flavor (`alpha-1`) stations of different releases compare, what a station does with another flavor (refuses it and says which side to update), the rules for changing a format now and after the first release |
| [Post offices](postoffice.md) | an optional central mail host: a station that holds mail for others until they collect it (both records must agree), "held" and "delivered" receipts, retention, a backup office, sending everything through it, the fallback to a direct route |
| [Routing](routing.md) | which station a bundle goes to next: the idea (OSPF adapted for slow links that connect now and then) point by point, a worked example over several days, earliest expected delivery over every link it knows, LAN links as part of the mesh, the internet as an accelerator only, areas and the backbone (area 0), resends and reroutes, receipts |
| [Transports](transports.md) | the modem is invisible: how a sync, a chat or the keyboard link reaches a station: Signum's own modem, TCP (`internet` encrypted in every build, `rf-ip` verify, LAN links between your own Signums), AX.25 through Dire Wolf, KISS modems and TNCs, VARA-protocol modems, ardopcf, SCS PACTOR modems; Signum picks one by measured throughput and reliability, `--use-modem` forces one; the address book; what works over every modem and what does not yet; the loopback tests per modem |
| [Monitoring with LibreNMS](monitoring.md) | the read-only Prometheus `/metrics` endpoint, scraping it, and a ready-made LibreNMS application (SNMP extend) to watch a Signum station |
| [Radio set-up](radio-setup.md) | the sound card, PTT (RTS, DTR, CI-V, rigctld) and why not VOX, audio levels, tones, the tuning (the radio's own tune cycle or a tone) for an automatic tuner, timing calibration |
| [Icom IC-7300](radio-ic7300.md) | the IC-7300 with its built-in USB sound card and USB keying: the zero-effort set-up (Signum configures the radio itself, after a backup; command line or GUI), and the same for a hardware modem on the ACC socket instead (flip back and forth), the same by hand menu by menu, keying by RTS rather than CI-V, every menu setting, the Linux side, Signum's settings, setting the levels step by step |
| [Yaesu FT-891](radio-ft891.md) | the FT-891 with a Digirig on its DATA jack: the set-up over CAT (after a backup of every setting), what it sets and why, the Digirig's mixer, keying, switching between radios |
| [Yaesu FT-817](radio-ft817.md) | the FT-817/817ND/818 with a Digirig on the ACC jack: why only the frequency and mode are reachable over its old 5-byte CAT, the set-up (sets the DIG mode), the menu items to set by hand, RTS keying, switching between radios |
| [2 m SSB: FT-817 to IC-9700](radio-2m-ssb.md) | P3 and GQTor over 2 m SSB, measured: every FT-817, IC-9700 (CI-V menu numbers) and Digirig setting, RTS against CI-V keying, the timing allowance, transmit drive, frequency and phase checks, a checklist |
| [Any other radio](radio-other.md) | setting up a radio Signum has no guided set-up for, by hand: the sound-card interface, the data mode, keying (why VOX and CAT/CI-V TX keying are unlikely to work — use an RTS/DTR line), the transmit level, and letting Signum run its own rigctld for the frequency |
| [Modes and speed levels](modes.md) | P1, P2 and P3 in plain terms, ARQ links, speed levels, Listen mode, unproto |
| [GQTor (alpha)](gqtor.md) | the new Signum-to-Signum high-performance mode (**ALPHA, off by default**): what it is, enabling it (`GQTor 1` or the GUI toggle), the adaptive speed ladder, projected performance, how it falls back to P1/P2/P3 with hardware modems, and the HF channel simulator used to develop it |
| [Waveforms and protocols](waveforms.md) | an engineer's and programmer's description of P1, P2, P3 and GQTor's two waveforms (OFDM and the M-FSK floor): signal, timing, framing, FEC, ARQ, adaptation, what the receiver does, and per speed level the bit rates and the S/N it needs, with the source and date of every number |
| [Console commands and host mode](commands.md) | every command Signum understands, converse-mode keys, host mode, differences from the reference firmware |
| [Hardware and performance](performance.md) | minimum hardware (measured), real-time priority, the CPU clock unit, the CPU health lamp, adaptive CPU features |
| [Running Signum](running.md) | foreground and background, the systemd service, stopping, exit status, files |
| [Command-line options](options.md) | every option of `signum`, `signum-start`, `signum-training`, `signum-loopback` (with a MODEM or without), and the settings file |
| [Signing](signing.md) | the switch (`--encryption off\|signing\|verify\|on\|otp`, off by default: nothing signed or encrypted over the air until it is switched on) and the three build tiers (unsigned, signing, encryption: the release packages); internet links always encrypted; the wire format of unsigned records, bundles and bulletins; what a signing station does with unsigned ones (`--unsigned accept\|refuse`) |
| [Encryption](encryption.md) | encryption between two Signums (off by default, illegal on the amateur bands), over every modem: Signum's link encryption, the modem's own (wrol-xara), Signum's payload encryption over the other external modems; post-quantum; verify; keys, pre-shared keys, fingerprints, what you see when it cannot be used |
| [Encryption keys](encryption-keys.md) | handling the keys: making, backing up, exchanging and verifying them (fingerprint and SAS), trust settings, a changed key, pre-shared keys and rotation, a compromised key, what is and is not protected; before the bad day: pre-approved keys, rosters signed by an HQ key, the readiness check; a quick recipe and a maximum-assurance recipe |
| [One-time-pad encryption](otp.md) | OTP: information-theoretic encryption from a shared pad of random bytes (off by default, illegal on the amateur bands): making and exchanging pads, the per-link pad agreement, single-use enforcement, pad exhaustion, and the warnings that make or break it |
| [Beacons](beacons.md) | beacons on 2 m / 70 cm packet and VARA FM / XARA FM: one connectionless frame every 15-60 min, the format (`SGNB1\|key=value`, the reserved future fields), when one goes out, the heard list, the 24 h chart, the map marker |
| [Soundings](sounding.md) | the narrow sounding mode (`SOUND`, `SOUNDRx`): the publicly documented frame and waveform, the rules it is designed to, what a receiver measures, the decode thresholds; probes (connect / PROBE / ACK) over external modems and TCP |
| [ALE](ale.md) | automatic link establishment: an ALE call on the best channel the other station's schedule puts it on (CALL, ACK, then a sync), probes of a path both ways (PROBE, ACK, REPORT), the frames, the rules |
| [Scheduler](schedule.md) | the scheduler (the Schedule tab, `SCHED`): a UTC timetable of frequencies with tune, sounding, listen and sync actions, the U.S. rule checks, schedules shared through sync, the channel chart |
| [Example: a weather station](example-weather-station.md) | a use case for periodic syncs: a field station writes a reading every few minutes (`examples/weather-station/wx-station.py`, a stand-in fed from the web), a schedule syncs it to HQ every hour; unattended rules, clocks, airtime, housekeeping |
| [Example: a station status round-up](example-status-roundup.md) | HQ sends a *Station status* form (power, water, comms, people, a note; map colours) to a group label and collects the answers: a summary line ("12 of 15 answered, 3 on generator") and a CSV (`examples/status-roundup/status-roundup.py`, forms API) |
| [Example: a message auto-responder](example-auto-responder.md) | answers messages by keyword: HELP, WX (the newest weather reading), PROP (space weather), PING; rate limits and no reply loops; the U.S. automatic-control rules (`examples/auto-responder/auto-responder.py`, messages API) |
| [Example: position reports from a GPS](example-position-reports.md) | reads gpsd every few minutes and publishes the position at a chosen precision (grid4, grid6, ll2...), as a file in a synced folder or as the station's own position on HQ's map; `--fake` without a GPS (`examples/position-reports/position-reports.py`) |
| [Example: a daily bulletin](example-bulletins.md) | one-to-many over store-and-forward: `examples/bulletins/bulletin.py` drops the day's bulletin (a club's file, a folder of dated files, or NOAA SWPC's text products) in the outbox for a group label such as `@ALL-CLUB`, at the bulk class; group vs anycast labels, expiry, supersede, cost |
| [Example: exercise traffic](example-exercise.md) | drills and training: `examples/exercise/exercise.py` plays a scenario's messages, files, forms and form reports into the stations step by step (Enter or `--auto`); `--reset` wipes the files and the sync cache so a replay travels again; sample scenario: a spring blizzard in Elbert and Douglas Counties, Colorado |
| [Example: ready-made schedules](example-schedules.md) | `examples/schedules/`: a daily NVIS net (40 m by day, 80 m at night), an hourly field-report window, an ALE sounding plan; all unattended inside the 97.221(b) segments and checked by Signum's `--rules us` |
| [Positions](position.md) | this station's position (GPS or set), what soundings carry of it (precision), other stations' positions, the offline map (the Soundings tab) |
| [Modem only](modem-only.md) | one switch that makes Signum nothing but a modem: soundings, the scheduler, chat and sync listening, the network, gateways and updates off, only the modem's tabs shown; `--modem-only` or the Configure tab |
| [Training mode](training.md) | a separate network for learning the software, no radio at all: `--training NAME` or the Configure tab's switch, simulated HF/VHF/VARA FM links over TCP with a speed dial, how real and training traffic are kept apart, `signum-training` for a whole class on one computer, the instructor's controls |
| [Testing without radios](simulators.md) | the bench simulators that join two stations with no radio: `signum-loopback` (clean), `signum-simplex` (a proper simplex/half-duplex channel for turn-taking work — ARQ, the GQTor upgrade, break-in), and the optional realistic atmosphere (fading, QRM, QRN) behind them |
| [Known issues](known-issues.md) | what is known to be wrong, partly fixed or untested, with the measurements behind each item |
| [Troubleshooting and FAQ](troubleshooting.md) | common problems and what to do |
| [Release history](releases.md) | what each version added and fixed, newest first |

For developers: the [developer notes](development.md) (the environment knobs
and their rules), the WebSocket protocol in
[src/web/README.md](../../src/web/README.md) and the PDF
toolchain in [pdf/README.md](../pdf/README.md).

## Quick reference

| What | Default |
|---|---|
| GUI | http://127.0.0.1:8770/ |
| JSON WebSocket API | `ws://127.0.0.1:8770/` |
| WebSocket command shell | `ws://127.0.0.1:8770/shell` |
| telnet (command interpreter) | `127.0.0.1:3000` |
| VARA-style interface (commands / data) | `127.0.0.1:8300` / `8301` |
| ARDOP interface (commands / data) | `127.0.0.1:8515` / `8516` |
| TCP links between Signums (`--tcp-listen`, designated port) | 7390 (off until a listener is given) |
| MQTT telemetry (publish-only) | `--mqtt HOST[:PORT]` (off by default) |
| Prometheus metrics (read-only) | `--metrics [ADDR:]PORT` → `/metrics` (off by default) |
| host-mode serial port (for Pat) | `/tmp/ttysignum0` |
| calibration file | `~/.config/signum/calibration.conf` (optional) |
| log under `signum-start` | `~/.local/state/signum/tnc.log` |
| key-down watchdog | 90 s |
| tones | 1400 / 1600 Hz |
| highest mode | P3 |
