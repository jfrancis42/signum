# Command-line options

`signum --help` prints the same list; `man signum` has a summary.
`signum-start` passes every option except its own (`--no-tui`, `--bin PATH`)
to `signum`. Every option except the test ones and the one-shot actions can
also be written in the [settings file](#the-settings-file) (the option without
its `--`). The modem's, the radio's, the connections' and the encryption options
can also be set on the GUI's Configure tab ([The GUI](gui.md#configure-tab)),
which writes them to the settings file; the area, the backbone setting and the
watch plan on the Network tab. The transports (`--tcp-listen`, `--agw`,
`--vara-modem`, `--kiss-modem` and the others in [Transports](#transports)) are
set on the command line or in the settings file; of them, the Configure tab has
only `--use-modem` and `--scs-modem`.

## Station

| Option | Default | What it does |
|---|---|---|
| `--call CALL` | `N0CALL` | your call sign (MYcall) |
| `--mylevel 1\|2\|3\|4` | 3 | the highest mode: P1, P2, P3, or 4 = P3 + GQTor (Signum-to-Signum, ALPHA) (MYLevel) |
| `--gqtor-call off\|known\|always\|only` | known | with GQTor on (MYLevel 4), how a call is placed (GQCall): `known` calls a station remembered as a GQTor Signum with a direct GQTor call, then P1; `always` does so for every call; `only` sends GQTor calls for 90 s and never P1 (for a station that scans frequencies); `off` always calls with P1 ([GQTor](gqtor.md)) |
| `--gqtor-only` | off | the same as `--mylevel 4 --gqtor-call only` |
| `--sound-once [CHAN]` | off | send one [sounding](sounding.md) and its CW ID as soon as the station is in standby and the channel is free (up to a minute of trying), then exit; CHAN = the channel id (else `--sound-chan`). An operator's act: nothing repeats it |
| `--sound-rx` | off | decode other stations' soundings in standby (SOUNDRx): log, station log, WebSocket `monitor` stream, `--on-event`/`--mqtt` event `sounding` |
| `--sound-hz HZ` | 1500 | the audio centre of soundings, 400-2600 (SOUNDHz) |
| `--grid LOC` | none | our Maidenhead locator in soundings, 4 or 6 characters (SOUNDGrid) |
| `--sound-chan ID` | none | the channel id in soundings, up to 4 of A-Z 0-9 . - (SOUNDChan) |
| `--position POS` | none | this station's position: `LAT,LON` in decimal degrees (south and west negative) or a Maidenhead locator ([Positions](position.md)). `--gps` with a fix takes precedence |
| `--position-precision P` | `grid4` | what soundings carry of it: `none`, `grid4`, `grid6`, `ll2`, `ll3`, `ll4`, `ll5` (`exact`); never finer than the source. Lat/lon needs the longer sounding frame (version 2, 46 s instead of 32 s) |
| `--gqtor-min N` | 3 | the slowest GQTor rung offered and called at (GQMIn): the M-FSK floor rung MF N, 1-5 (MF1 about 7 bit/s, the deepest); 6 = none, the ladder starts at SL5 ([GQTor](gqtor.md#enabling-it)) |
| `--tones LO,HI` | `1400,1600` | the FSK tone pair (TONES 4) |
| `--listen [on\|off]` | on | Listen mode at start (Listen): other stations' links decoded and shown while idle, as on the reference unit; `off` saves CPU ([Modes](modes.md#listen-mode-monitoring)); a bare `--listen` is `on` |
| `--allow-calls LIST` | (any) | answer **incoming** calls only from these stations: a comma-separated list of call signs (the SSID is ignored, so `N0ABC` matches `N0ABC-7`). A call from any other station is answered (the modem has by then) and the link is dropped at once, logged `[allow] ... refused`. Empty (the default) answers any caller. Your own outgoing calls are never affected. A simple gate for an unattended, internet-reachable station |
| `--p3-unproto-rx` | off | Listen mode also prints P3 unproto (U 30-41); the reference unit cannot |
| `--peer-marker on\|off` | on | the Signum peer marker (PEERmark): a short system sequence on each P2/P3 link that the reference unit skips silently, so that two Signums recognise each other (the front panel's Peer lamps); never sent on P1; `off` sends nothing extra. On by default by the owner's decision: the reference unit has no such marker ([The peer marker](connections.md#the-peer-marker-is-the-other-station-a-signum)) |
| `--alc-warn on\|off` | on | warn when the radio's ALC acts while we send P2/P3 (ALCwarn): reads the ALC meter through rigctld (`--ptt rig:`, Hamlib `l ALC`) while keyed on a P2/P3 link and logs `[alc]` once per link when the ALC squashes the PSK peaks, with a summary at the link's end. Warns only: never changes TX gain or power. `off` reads nothing ([ALC warning](radio-ic7300.md#alc-warning)) |
| `--cpu-adaptive on\|off` | on | adaptive CPU features (CPUadapt) ([details](performance.md#adaptive-cpu-features-cpuadapt)) |
| `--pduplex on\|off` | off | automatic changeover in every mode (PDuplex): off breaks in only on the sender's changeover, Ctrl-Y or a disconnect and hands over only on Ctrl-Y, as the reference unit; on also breaks in whenever text is waiting and hands over whenever our text has run out ([Modes](modes.md#how-a-link-works-arq)) |
| `--pdtimer S` | 12 | with `--pduplex on`: seconds after the other station broke in before ours may (PDTimer, 2-30) |
| `--tune-tone S` | 0 (off) | tune for up to S seconds (1-10) before each new call we place, for an automatic antenna tuner: the radio's own tuner cycle through rigctld, or a steady tone (TUnetone) ([Tuning tone](radio-setup.md#tuning-tone)) |
| `--tune-method auto\|tone\|radio` | auto | how: `auto` = the radio's own tune (`G TUNE` through rigctld, `--ptt rig:`, the rig must list the TUNE VFO op), else the tone; `tone` = always the tone; `radio` = the radio's tune, the tone with the reason in the log when impossible. The radio's tune transmits at the radio's RF POWER, not the data level ([The radio's own tune cycle](radio-setup.md#the-radios-own-tune-cycle---tune-method)) |
| `--tune-hz HZ` | 1500 | the tuning tone's frequency, 300-2700 Hz (not used by the radio's tune) |
| `--tune-db DB` | 0 | the tuning tone's level against the data level, -30 to 0 dB (0 = the power of the P1 call packets) |

## Audio and radio

| Option | Default | What it does |
|---|---|---|
| `--alsa DEV` | (required) | the sound card, e.g. `plughw:CARD=CODEC` ([Radio set-up](radio-setup.md#sound-card---alsa-dev)) |
| `--alsa-mixer "NAME=VALUE;..."` | | sound-card mixer controls set at every start, before the audio is opened: `on`/`off` for a switch, a whole number (the control's own steps) or `max` for a volume, names as `amixer` shows them. For an interface whose card loses its settings when unplugged, such as a Digirig (`Auto Gain Control=off;Mic Capture Volume=0;Speaker Playback Volume=87`; [FT-891](radio-ft891.md#the-digirig)) |
| `--rig-freq HOST:PORT` | | the front panel's radio kHz from Hamlib's rigctld there, for a radio keyed some other way (RTS through an interface: the [FT-891](radio-ft891.md#pat-and-rigctld) writes `127.0.0.1:4532`). Read every 2 s in standby only, never set; with `--ptt rig:` not needed (its connection reads it) |
| `--own-rigctld MODEL[:DEVICE[:BAUD[:CONF]]]` | | Signum runs and supervises **its own** Hamlib rigctld for the radio, on `127.0.0.1:4532`, so Pat's frequency control (QSY) and the panel readout need **no separate rigctld service**. Works for **any** radio Hamlib supports (`MODEL` from `rigctl -l`), not only the ones Signum has a set-up for; `DEVICE` is the radio's CAT serial port, `CONF` is Hamlib's `--set-conf` string (e.g. `serial_handshake=None`, `civaddr=0x94`, `rts_state=OFF`). Point `--ptt rig:`/`--rig-freq` at `127.0.0.1:4532`. The rigctld starts and stops with Signum (and is restarted if it exits); stop any rigctld you run yourself on `4532` first. The IC-7300, FT-891 and FT-817 set-ups write this for you |
| `--rig-mode MODE[:PASSBAND]` | | keep the radio in this mode and filter whatever band it is moved to (Pat's QSY, the front panel, another program): Hamlib's mode name (`PKTUSB` is the IC-7300's USB-D, the FT-891's DATA-U), `PASSBAND` in Hz picks the filter (none: leave it). Through the rigctld of `--rig-freq` (else `127.0.0.1:4532`, `--own-rigctld`'s), **in standby only** (never during a call or a link), when the frequency changes and every 30 s; each correction is logged (`[rig] 7103.0 kHz: mode CW 500 -> PKTUSB 3000`). A mode set by hand on the panel is put back within 30 s |
| `--rig-power PERCENT` | | likewise keep the radio's **RF POWER setting** at `PERCENT` (1-100; Hamlib's RFPOWER). Not watts: on an IC-7300 use the value `--ic7300-power W` sets and prints ("the radio shows 41 %"), which goes with the `tx-gain` it saves |
| `--position-from-gps on\|off` | `off` | gpsd's fix (`--gps`) as this station's position (map entry, soundings, at the position precision); off: gpsd feeds the display only and a typed position stays. Also the settings file (`position-from-gps`), the Configure tab (Position from GPS) and `position_set {key:"from_gps"}`. Refused under `--no-gps-position` (fix 322) |
| `--gps-units imperial\|metric` | `imperial` | the units of the front panel's GPS readouts ([GUI](gui.md)): mph and ft, or km/h and m (latitude, longitude and course are degrees either way). Also the Configure tab's **GPS units**, the API's `position_set {key:"units"}` and the settings file's `gps-units`. Every build accepts it; the comms build has no front panel and only reports it |
| `--no-gps-position` | off (GPS allowed) | never use a GPS position: Signum never connects to gpsd, `--gps` with it is refused at start, a settings file's `gps` is ignored, and every run-time way of setting a gpsd (GUI, API) is refused. **Command line only**: the settings file cannot set or clear it; only a restart without it allows a GPS. The GUI and API show it locked ([Positions](position.md#this-stations-position)) |
| `--gps [HOST:PORT]` | `127.0.0.1:2947` | the gpsd to read (`off`: none): the GPS status lamp on the front panel (LCD and web GUI) and the web GUI's GPS readouts. Without `--gps` gpsd is still read at `127.0.0.1:2947`, and the lamp and readouts show only while it is there (fix 322). Its fix is this station's position only with `--position-from-gps on`. The lamp: **red** no GPS (gpsd unreachable or no receiver), **yellow** a receiver but no lock, **green** locked. Pairs with [`signum-gps-time-setup`](running.md#the-clock-network-first-gps-when-there-is-none), which sets gpsd up |
| `--radio auto\|ic7300\|ft891\|ft817\|none` | none | whose own settings to use: the radio's options come from `radio-NAME.conf` beside the settings file; `auto`: the radio plugged in ([More than one radio](#more-than-one-radio)) |
| `--ptt SPEC` | `none` | `rts:TTY`, `dtr:TTY`, `civ:TTY:ADDR[:BAUD]`, `rig[:HOST[:PORT]]`, `vox` (do not use), `none` ([PTT](radio-setup.md#ptt)) |
| `--rts TTY` | | the same as `--ptt rts:TTY` |
| `--max-key S` | 90 | key-down watchdog: the key is dropped after S seconds of continuous transmitting (the GUI takes 1-600 and changes it while running) |
| `--tx-gain DB` | 0 | output level in dB on top of PSKAmpl ([Audio levels](radio-setup.md#audio-levels)); the GUI takes -40 to 20 and changes it while running (from the next link when one is up) |
| `--cpu-clock auto\|max\|off` | auto | hold the CPU clock at its maximum while a link is up / always / never ([CPU clock](performance.md#cpu-clock)) |

## Logging and events

| Option | Default | What it does |
|---|---|---|
| `--station-log [PATH]` | on | a persistent log book: one JSON line per link appended to `PATH` (default `stationlog.jsonl` in the state folder, `--state-dir`: `~/.local/state/signum/` unless set). Each record has the start and end (UTC), seconds, the other station, caller/callee, whether it connected, the speed-level range, the frequency (with `--rig-freq` or `--ptt rig:`), the SNR range, and the bytes each way. `off` turns it off. Append-only, `fsync`'d, survives restarts; the web GUI's **Links** list shows this run's links live |
| `--on-event CMD` | | run `CMD` on a link event, as `CMD <event> [args]`: `connected <call> <plevel>`, `disconnected <call>`, `incoming <call>`, `stuck-key`, `cpu-starved`, `sounding <call> <grid> <channel> <snr> <offset>` (a decoded sounding, `--sound-rx`; grid and channel may be empty; a version 2 sounding gives `lat,lon` for grid), `schedule <entry> <action> <khz> <result>` (the [scheduler](schedule.md)), `ale <call|probe|report> <call> <khz> <text>` (an [ALE](ale.md) frame to us: answered or why not, a probe's result), `position <lat> <lon> <precision> <source>` (what our soundings carry changed), `station <call> <position> <precision or label>` (a station's position heard or typed), `signed <call> <verdict>` (a signed sounding judged: `verified`, `failed`, `late`, `unknown`), `sync-held <peer> <path> <size> <held|waiting> <cap|type|airtime>` (a file in a sync folder is first held back, [Sync](sync.md#what-is-sent-and-what-is-not)), `bundle <id> <status> <source> <destination> <next hop> <name>` (a bundle's status changed: queued, held, handed, custody, delivered, expired, failed, ..., [Bundles](bundles.md)), `node <event> <call> <detail>` (a node record: new, changed, expired, removed, refused, key_changed, rotated, revoked, trusted, [Node records](nodes.md)), `form <event> <source> <form> <version> <detail>` (a form definition or report arrived, was sent, or waits for its form: definition, definition_sent, fill, fill_sent, needs_form, request, ..., [Forms](forms.md)), `mail <event> <source> <destination> <subject>` (mail received here, sent to the internet, spooled, refused, refused_in, inbound, bounced, [Gateways](gateways.md)), `spacewx <published|received> <source> <text>` (a space-weather bulletin, [Gateways](gateways.md)), `modem-crypto <encrypted|failed|key-changed> <peer> <detail>` (a wrol-xara modem's own encryption on a link: the mode and verified or not, the reason, the new key's fingerprint, [wrol-xara](transports.md#wrol-xara-the-modems-own-encryption)), `mqtt-collision <host> <instance>` (with `--mqtt`). Non-blocking and off the audio loop (a worker thread forks and execs `CMD`, found on `PATH`), so it can drive any notifier — a webhook, Signal, MQTT, a lamp — without that living in Signum. The command's own output is ignored |

## Icom IC-7300 set-up

One action each; Signum does it and exits ([Zero-effort set-up](radio-ic7300.md#zero-effort-set-up)).
None of them changes the radio's frequency; only `--ic7300-power` changes its transmit power (RF POWER, and the drive: the USB MOD Level and Signum's TX gain).

| Option | What it does |
|---|---|
| `--detect-ic7300` | find every IC-7300 (USB serial port, sound card, CI-V rate and address); print its settings and what the set-up would change. Reads only |
| `--backup-ic7300-settings` | save the radio's settings to `~/.config/signum/ic7300-backup-SERIAL-TIME.conf`. Changes nothing |
| `--configure-my-ic7300-and-overwrite-its-settings` | reconfigure the radio for Signum over CI-V, each setting read back, after a backup and your typed `YES`; then write `alsa`, `ptt`, `tx-gain`, `prime-ms`, `no-autocal` into the settings file |
| `--configure-my-ic7300-for-an-external-modem-and-overwrite-its-settings` | the same, for a hardware modem on the radio's ACC socket instead of Signum on USB: DATA MOD = ACC, USB SEND and USB Keying OFF so nothing on USB can key the radio, ACC MOD Level 50 %, the rest as for Signum (so either command brings the radio back from the other). Does not touch the settings file; Signum cannot key the radio until the Signum set-up is run again ([details](radio-ic7300.md#using-the-radio-with-an-external-modem-instead)) |
| `--restore-ic7300-settings FILE` | write a backup file back to its radio, after your typed `YES` (a backup of `--ic7300-power` puts RF POWER back too; the USB MOD Level is in every backup) |
| `--ic7300-power W` | set the **drive** and **RF POWER** so that our P2/P3 PSK peaks reach W watts (1-100) with the ALC at rest: the TX gain the model names for W, chosen so the ALC stays at rest even on a hot radio (0.5 dB steps, never a peak above W; -7 dB for 20 W, -7.5 dB for 25 W); USB MOD Level written back to 100 % (the set-up's) if it differs; RF POWER a limit 1.1 dB above W. The TX gain is saved in the settings file (`tx-gain`; old and new printed; `--no-config`: printed only). Backup first (it restores RF POWER and the USB MOD Level); never transmits ([Setting the power](radio-ic7300.md#setting-the-power)) |
| `--measure` | with `--ic7300-power`: **transmits** short steady tones (1.5 s each, 12 s in all; RF POWER is the final one from the first tone and only the TX gain steps up from low, the tone never above about 0.82 × W) to find the TX gain that brings P2/P3 peaks to W with the ALC at rest, then sets RF POWER and saves that TX gain. A separate watchdog process unkeys the radio if Signum dies or hangs while keyed. Asks you to type `YES`; command line only: Signum must not be running (it needs the sound card, which a running Signum and so its console and GUI hold) |
| `--ic7300-serial N` | which radio, when more than one is plugged in |
| `--i-understand-this-overwrites-my-ic7300-settings` | for scripts: confirm without typing `YES` |

## Yaesu FT-891 set-up

One action each; Signum does it and exits ([Yaesu FT-891](radio-ft891.md)). None of them changes the frequency or the
memory channels, and none transmits.

| Option | What it does |
|---|---|
| `--detect-ft891` | find the FT-891 (its CP2105 USB port, the CAT rate) and a Digirig; print what the set-up would change. Reads only |
| `--backup-ft891-settings` | save **all** the radio's settings (every menu item but RESET, the operating settings, both VFOs, the memory channels) to `~/.config/signum/ft891-backup-SERIAL-TIME.conf`. Changes nothing |
| `--configure-my-ft891-and-overwrite-its-settings` | set the radio up for Signum over CAT, each setting read back, after such a backup and your typed `YES`; then write the radio's own options (`alsa`, `alsa-mixer`, `ptt`, `tx-gain`, `no-autocal`, `own-rigctld`, `rig-freq`, `autocal-max-ms`) to `radio-ft891.conf`, and `radio = auto` to the settings file when it names no radio |
| `--ft891-ptt digirig\|usb` | keying: the Digirig's RTS on the rear DATA jack's PTT pin (default; SSB PTT SELECT = DAKY), or RTS of the radio's own USB keying port (SSB PTT SELECT = RTS) |
| `--ft891-power W` | with the set-up: also set the transmit power in USB (5-100 W) |
| `--restore-ft891-settings FILE` | write a backup back to its radio, after your typed `YES`: every menu item and operating setting that differs (not the frequency, the memory channels or the CAT rate) |
| `--ft891-serial N` | which radio (its CP2105's USB serial number), when more than one is plugged in |
| `--i-understand-this-overwrites-my-ft891-settings` | for scripts: confirm without typing `YES` |

## Yaesu FT-817 set-up

One action each; Signum does it and exits ([Yaesu FT-817](radio-ft817.md)). The FT-817/817ND/818 is reached through a
Digirig on its rear ACC jack (CAT and RTS keying on the Digirig's serial port, audio on its sound card). Its old
5-byte CAT exposes only the frequency and mode, not the menu, so the backup and set-up are narrower than the FT-891's.
None of these changes the frequency, and none transmits.

| Option | Effect |
|---|---|
| `--detect-ft817` | find the Digirig/FT-817, read its frequency and mode; print what the set-up would change. Reads only |
| `--backup-ft817-settings` | save the CAT-readable state (the frequency and mode) to `~/.config/signum/ft817-backup-SERIAL-TIME.conf`. Not a full-menu backup (the menu is not reachable over CAT). Changes nothing |
| `--configure-my-ft817-and-overwrite-its-settings` | after a backup and your typed `YES`, set the operating mode to DIG (data on the ACC jack), read it back, then write the radio's own options (`alsa`, `alsa-mixer` (the Digirig's AGC off, capture gain 0), `ptt`, and `own-rigctld`+`rig-freq` so Signum runs rigctld for Pat's QSY) to `radio-ft817.conf` and `radio = auto` to the settings file. Set the [menu items](radio-ft817.md#the-menu-items-to-set-by-hand-once) (`DIG MODE = USER-U`, levels) by hand |
| `--restore-ft817-settings FILE` | set the operating mode in such a backup back on the radio |
| `--ft817-serial N` | which Digirig (its USB serial number), when more than one is plugged in |
| `--ft817-no-cat` | with the set-up: RTS keying only — write just `alsa` and `ptt`, no rigctld, so the frequency is set on the radio's dial and Pat cannot QSY |
| `--i-understand-this-overwrites-my-ft817-settings` | for scripts: confirm without typing `YES` |

## Timing calibration

| Option | Default | What it does |
|---|---|---|
| `--cal FILE` | `~/.config/signum/calibration.conf` | the calibration file |
| `--no-autocal` | | no self-calibration |
| `--autocal-state FILE` | `~/.config/signum/autocal-DEV.conf` | where self-calibration keeps what it measured |
| `--autocal-max-ms N` | 45 | hardware round-trip readings above N ms are refused (the environment variable `AUTOCAL_HW_MAX_MS=N` does the same; the option wins) |
| `--audio-ppm E` | | the sound card's rate error in ppm (else `AUDIO_PPM` in the environment, else the file, else self-calibration) |
| `--rt-latency S` | | a direct timing override instead of the file's (advanced) |
| `--prime-ms MS` | automatic, 20-40 | the playback buffer ahead of the sound card (advanced). Unset, Signum chooses it: 40 ms until a run with a link has measured the audio loop, then the loop's worst period plus 10 ms (5 ms steps, 20-40 ms, kept in the self-calibration state file `autocal-DEV.conf` as `loop_stall_ms`, used from the next start); a playback underrun raises it for the next start. A shorter prime leaves more answer time: at 40 ms two Signums' short answers went 18-22 ms late on the air. An older IC-7300 set-up wrote `prime-ms = 40` into the settings file: delete that line to let Signum choose |

See [Timing calibration](radio-setup.md#timing-calibration).

## Connections

| Option | Default | What it does |
|---|---|---|
| `--pty PATH` | `/tmp/ttysignum0` | the host-mode serial port; `none` for none. A link left by an earlier run is replaced; any other existing file at PATH is not (Signum stops with a message) |
| `--telnet PORT` | 3000 | the command interpreter on TCP; `0` = off |
| `--telnet-bind ADDR` | `127.0.0.1` | its address; `0.0.0.0` for every interface |
| `--telnet-auth PASS` | open | a password prompt before the interpreter attaches |
| `--vara PORT` | 8300 | the [VARA-style interface](connections.md#the-vara-style-interface-ports-8300-and-8301): commands on PORT, data on PORT + 1; `0` = off |
| `--vara-bind ADDR` | `127.0.0.1` | its address; `0.0.0.0` for every interface (it has no login) |
| `--vara-ptt on\|off` | off | send `PTT ON`/`PTT OFF` to the VARA client (Signum keys the radio itself either way) |
| `--ardop PORT` | 8515 | the [ARDOP interface](connections.md#the-ardop-interface-ports-8515-and-8516): commands on PORT, data on PORT + 1; `0` = off |
| `--ardop-bind ADDR` | `127.0.0.1` | its address; `0.0.0.0` for every interface (it has no login) |
| `--ardop-ptt on\|off` | off | send `PTT TRUE`/`PTT FALSE` to the ARDOP client (Signum keys the radio itself either way) |
| `--metrics [ADDR:]PORT` | off | a read-only [Prometheus metrics endpoint](connections.md#the-metrics-endpoint-prometheus---metrics-addrport) (`GET /metrics`); `ADDR` default `127.0.0.1` (use `0.0.0.0` for the LAN) |
| `--mqtt HOST[:PORT]` | off | publish state, events and stats to an [MQTT broker](connections.md#mqtt-telemetry---mqtt-hostport) (publish-only, QoS 0, no TLS; port 1883) |
| `--mqtt-id NAME` | the call sign | this station's name on the broker, used in the topic and the client ID: letters, digits, `-` `_` `.`; give every station on a broker its own |
| `--mqtt-topic PREFIX` | `signum/<id>` | the whole topic prefix: `PREFIX/status`, `/state`, `/event`, `/stats` |
| `--mqtt-user U`, `--mqtt-pass P` | none | the broker login |
| `--mqtt-pass-file F` | | the broker password from the first non-`#` line of a file (keeps it off the command line) |
| `--ws [ADDR:]PORT` | `127.0.0.1:8770` | the GUI, the WebSocket API and `/shell` |
| `--no-ws` | | none of them |
| `--web-auth USER:PASS` | open | a login for the GUI pages |
| `--ws-auth USER:PASS` | open | a login for the WebSocket API and `/shell` |
| `--web-auth-file F`, `--ws-auth-file F` | | the same, read from the first line of F that is not a `#` comment |
| `--gui DIR` | the installed or nearby `www/` | the directory served over HTTP |
| `--chat-dir DIR`, `--chat-listen [on\|off]` | | where native chat keeps its histories, and whether it accepts incoming chats (default on; [Chat](chat.md)); command line only, not in the settings file |
| `--use-modem auto\|own\|vara\|ardop\|kiss\|agw\|scs\|tcp[:WHERE]` | auto | the modem every outgoing **chat and sync** link goes over: `auto`, the station's choice (address book, measured links); `own`, Signum's own modem only (not in signum-comms); a kind, that external modem only, the first configured or the one at WHERE (`vara:127.0.0.1:8300`, `kiss:28100`), with no fallback. Answering is not restricted; Link Control's Connect goes the same way. The GUI's front panel shows the forced modem while no link is up. Settings file `use-modem`, the Configure tab's **Modem for chat and sync** (applies at once); the `signum-loopback MODE` commands set it ([Forcing a modem](transports.md#forcing-a-modem---use-modem)) |
| `--modem-only [on\|off]` | off | only a modem (settings file: `modem-only = on`): soundings, the scheduler, chat and sync listening, the network, gateways and updates off, the GUI shows the modem's tabs only ([Modem only](modem-only.md)) |
| `--sync-dir DIR`, `--sync-listen [on\|off]` | `~/signum` (with a named `--state-dir`: `DIR/sync`) | the same for file sync ([Sync](sync.md)). The limits on what a sync sends (airtime per file, the hard cap, the daily budget, the speed assumed before a link is measured) are not options: they are the Sync tab's **Limits**, kept in `DIR/.hf-sync/limits.json` ([What is sent, and what is not](sync.md#what-is-sent-and-what-is-not)) |
| `--watch "TRANSPORT KHZ [HH:MM-HH:MM] [DAYS] [mode=MODE[:BW]] [bw=HZ] [listen\|nolisten]"` | none | say in this station's node record where it listens and when (UTC), for what Signum cannot know (a VARA FM modem on its own radio: `vara-fm 145050 00:00-24:00 daily`); KHZ 0 = none or not known; repeatable, and `;` separates entries in one value (the settings file holds one line per option: `watch = vara-fm 145050; ardop 3585 06:00-08:00`); the settings file's and the command line's add up; at most 32. Fixed for the run; the Network tab's **Watch** and `node_watch` set the saved part. The schedule and the external modems are added by themselves ([The watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)) |
| `--area NAME\|none` | the Network tab's (none) | this station's area ([Areas and the backbone](routing.md#areas-and-the-backbone)): its node record then floods only within the area, and other areas are reached through the backbone; 1-16 of `A-Z 0-9 - _`; `none` = no area, the flat mesh as before. Fixed for the run (settings file `area = ROCKY`); the Network tab's **Area** and `node_area` set the saved one |
| `--station-kind LIST` | the Network tab's (not said) | how this station is operated, shown on the map and in the Network tab: any of `fixed`, `portable`, `mobile`, comma separated (`fixed,portable`; letters `fp` work too), or `none`. Not exclusive. It is in the node record (`kd`), for the run only; the Network tab and `node_kind` save it. In the settings file as `station-kind` ([Fixed, portable, mobile](nodes.md#fixed-portable-mobile)) |
| `--emergency-power yes\|no` | the Network tab's (no) | backup power (battery, solar, generator) is available in a power outage and likely in use: shown as a lightning mark on the map, in every station's node list and the area summaries ([nodes.md](nodes.md#emergency-power)). For the run, never saved |
| `--backbone [on\|off]` | the Network tab's (off) | this station is a backbone node of its area (area 0, typically an HF hub): its record also goes to the other backbone nodes, it publishes its area's part of the active list, and it carries bundles between areas. Needs an area. Fixed for the run (settings file `backbone = on`) |
| `--state-dir DIR` | `$XDG_STATE_HOME/signum`, else `~/.local/state/signum` | this station's state folder: chat (`chat/`) unless `--chat-dir` says otherwise, schedules (`schedule/`), the channel chart (`lqa/`), positions, the station log, the transports' state and the node key (`keys/node.key`). **The sync folders are not in it by default: they are in `~/signum`** ([`--sync-dir`](sync.md#where-the-sync-folders-are)); a named `--state-dir` keeps them inside it (`DIR/sync`), so two Signums do not share one. One running Signum per folder: a second Signum that finds the folder taken says so in its log and keeps its scheduler off ([Running Signum](running.md#two-signums-on-one-machine)). In the settings file as `state-dir` |
| `--rules us\|none` | `us` | the [scheduler](schedule.md)'s U.S. amateur rule checks, or none |
| `--sched on\|off` | | `off`: start with the scheduler off whatever was saved |
| `--sched-rig HOST:PORT` | `--rig-freq`'s, else the PTT's `rig:`, else `--own-rigctld`'s | the rigctld the scheduler changes frequency through |
| `--sched-presence MIN` | 10 | how long the operator's presence confirmation lasts (1-120 minutes) |
| `--dest-tune all\|own\|off` | `all` | picking a station in the Chat or Sync tab tunes the radio to its map entry's frequency through `--sched-rig`'s rigctld: for every modem on a radio (`all`: an external modem is taken to share that radio), for Signum's own modem only (`own`), or never (`off`: the modem is still chosen) ([Transports: picking a station](transports.md#picking-a-station-its-map-entry)) |
| `--sound-sign on\|off` | off | sign our soundings (frame version 3, 41.6 s): keys go to our peers by sync and rotate by themselves ([soundings](sounding.md#signed-soundings)). A build with signing only: elsewhere `on` is ignored with a warning ([Signing](signing.md)) |

See [Connecting programs](connections.md).

## Transports

Other ways for a sync to reach a station besides the radio link; Signum picks one, never the operator. See
[Transports](transports.md). Command line only, not in the settings file.

| Option | Default | What it does |
|---|---|---|
| `--address-book FILE` | `~/.config/signum/address-book` | which transports reach which station: lines `CALL internet HOST:PORT [class=lan\|internet]`, `CALL lan HOST:PORT`, (training only) `CALL sim-hf\|sim-vhf\|sim-vara-fm HOST:PORT [hours=H-H] [fail=P]`, `CALL rf-ip HOST:PORT`, `CALL ax25 CALL-SSID[@HOST:PORT]`, `CALL vara-fm [CALL][@HOST:PORT]`, `CALL vara-hf [CALL][@HOST:PORT]`, `CALL signum` |
| `--tcp-listen MODE[:[ADDR:]PORT][,class=lan\|internet\|auto]` | off | accept TCP links: `internet` (encrypted, in every build), `lan` (the same wire; every link answered is a LAN link, part of the mesh) or `rf-ip` (an amateur IP mesh: identity proved, data in clear); no port: the designated port (`--tcp-port`), or the next free one up to 9 above when it is taken; `class=` overrides the class by address (`internet` and `lan` only); repeatable; calling out needs none ([LAN, WAN, VPN](transports.md#signum-instances-over-a-lan-wan-or-vpn)) |
| `--tcp-port N` | 7390 | the designated port of a `--tcp-listen` given without one |
| `--tcp-lan HOST:PORT\|auto\|none` | `auto` | the LAN addresses this station's node record says (`r.l`); `auto`: the addresses its `lan` and `internet` listeners answer at on a LAN (private ones; never loopback or link-local); repeatable ([the map entry](transports.md#the-map-entry-lan-addresses-in-the-node-record)) |
| `--lan-sync on\|off\|MIN` | `on` (5 min) | sync by itself with each neighbour whose best way is a LAN link: within seconds when something is queued for it, every MIN minutes (0.2 to 1440) otherwise; LAN ways only ([the LAN sync](transports.md#moving-traffic-on-by-itself-the-lan-sync)) |
| `--tcp-trust stored\|verified` | `stored` | the far station's key must be stored here for its call (default), or stored and verified |
| `--tcp-bootstrap CALL` | | allow first contact with CALL over TCP for 30 minutes: its key is stored (unverified) |
| `--tcp-sign on\|off` | on | `rf-ip`: a 16-byte tag on every record |
| `--tcp-public HOST:PORT\|auto\|none` | `auto` | where this station can be called directly, said in its node record; repeatable. `auto`: the global IPv6 addresses it has, when an `internet` listener is on every address; `none`: say nothing ([NAT](transports.md#getting-through-nat-direct-addresses-and-relays)) |
| `--relay-offer [ADDR:]PORT[,public=HOST:PORT][,clients=N][,pairs=N][,quota=MB]` | off | be a relay for stations behind NAT; the record says `@RELAY` and the address (`public=`, else ADDR:PORT, else the first `--tcp-public` host with PORT). Defaults 64 clients, 32 pairs, 2000 MB a call a day |
| `--gw-spacewx on\|off\|URL` | off | a space-weather gateway: fetch NOAA SWPC's public files (at most every 15 min; `URL` for another server with the same paths) and send a small bulletin (signed in a build with signing) to `@SPACEWX` ([Gateways](gateways.md#space-weather---gw-spacewx)) |
| `--updates off\|notify\|fetch\|install=auto` | off | **turned off in every build**: the option is taken and ignored (a value other than `off` logs that it is). What it did in a developer build (`make UPDATES=yes`): signed software updates over the network ([Software updates](updates.md)): `notify` shows a verified release and fetches/installs only on a click; `fetch` also fetches this computer's package by itself; `install=auto` also installs it by itself (never in training mode); `off` wants no releases (it still carries others' update bundles, checked first). Command line only |
| `--updates-installer "CMD ARGS"` | `sudo -n …/share/signum/signum-update-install` | (updates are turned off) the privileged installer, called with the manifest and the package as its last two arguments ([Installing](updates.md#installing)) |
| `--updates-pubkey FILE` | — | a TEST release key (64 hex digits) instead of the compiled-in one: refused unless built with `make UPDATES_TEST=yes` ([why](updates.md#the-test-key-and-why---updates-pubkey-is-refused)) |
| `--gw-mail FILE\|off` | off | **in development: incomplete and untested.** A mail gateway: send stations' mail to the internet through the smarthost in `FILE` (JSON: domain, SMTP, allow list, Maildir) and bring mail for `CALL@domain` back; never an open relay ([Gateways](gateways.md#mail---gw-mail-file)) |
| `--relay-use auto\|off\|CALL\|CALL@HOST:PORT` | `auto` | be reachable through a relay: `auto` picks one from the map when this station has an `internet` listener and no public address |
| `--agw [HOST:]PORT[,call=CALL-SSID][,modem=1200\|9600][,channel=N][,paclen=N][,window=N]` | off | AX.25 connected-mode packet through Dire Wolf's AGW port (host default 127.0.0.1); repeatable |
| `--vara-modem [HOST:]PORT[,modem=auto\|fm\|hf][,bw=500\|2300\|2750][,call=CALL][,window=N][,crypto=off\|aes\|pqc][,require_crypto]` | off | drive an external modem that speaks VARA's host protocol (VARA, XARA, Mercury, Aether, Data2G) as a client (command port PORT, data PORT+1; default `127.0.0.1:8300`, `bw=2300`); repeatable. The modem is asked `VERSION` and identified (`modem=auto`, the default: HF or FM, its quirks, its speed prior); `modem=hf` or `modem=fm` overrides the band, and is required for a modem that does not say (Data2G FM). **The opposite of `--vara`** (Signum's own server for Pat and Winlink Express): it refuses to point at its own `--vara` ports ([VARA-protocol modems](transports.md#vara-protocol-modems)) `crypto` and `require_crypto` are for **wrol-xara** only: the modem's own encryption, between two wrol-xara modems (`aes`, `pqc`), and Signum ending a link the modem has not encrypted before any sync data; both also per station in the address book; `aes`, `pqc` and `require_crypto` need `--modem-encryption-ack` ([wrol-xara](transports.md#wrol-xara-the-modems-own-encryption)) |
| `--modem-encryption-ack NOT-AMATEUR\|none` | none | (every build) allow an external modem's encryption (wrol-xara `crypto=aes\|pqc`, `require_crypto`). **Encryption is illegal on the amateur radio bands**: only where it is lawful. Separate from `--encryption-ack`, which is for Signum's own ([An external modem's encryption](encryption.md#an-external-modems-encryption-wrol-xara)); setting `modem-encryption-ack` |
| `--ardop-modem [HOST:]PORT[,bw=200\|500\|1000\|2000][,call=CALL][,window=N]` | off | drive an external ARDOP modem, **ardopcf**, as a client (command port PORT, data PORT+1; default `127.0.0.1:8515`, `bw=500`); repeatable; address-book kind `ardop`. **The opposite of `--ardop`** (Signum's own server for Pat): it refuses to point at its own `--ardop` ports, and refuses a program that does not answer `VERSION` as ardopcf. See [Transports](transports.md#ardop-ardopcf) |
| `--scs-modem [scs:]PORT[,SPEED][,FRAME][,none\|rtscts\|xonxoff][,dtr=on\|off][,rts=on\|off][,call=CALL][,channel=N][,level=N][,init=FILE][,window=N]` | off | drive an external SCS PACTOR modem (PTC-II/IIex/IIusb/IIIusb, P4dragon) on a serial port as a transport for sync (address-book kind `pactor`): e.g. `/dev/ttyUSB0,115200,8N1,rtscts`, `COM3,57600,8N1`; defaults 115200, 8N1, no flow control, DTR and RTS on, channel 31; 8 data bits required (host mode is binary); repeatable; `scs-modem` in the settings file (one). **The opposite of `--pty`** (Signum's own emulated modem): it refuses to point at its own pty ([Transports](transports.md#an-external-scs-modem-pactor)) |
| `--kiss-modem [HOST:]PORT\|SERIAL[,SPEED][,FRAME][,FLOW][,call=CALL-SSID][,mtu=N][,window=N][,rate=N][,kport=N][,txdelay=N][,persist=N][,slottime=N][,txtail=N][,enter=none\|kantronics\|kantronics-old]` | off | a KISS modem (modem73, Dire Wolf's KISS port, a KISS TNC such as a Kantronics) over TCP or a serial port (default 9600, 8N1) as a transport for sync (address-book kind `kiss`), with **Signum's own ARQ link** in AX.25 UI frames on top, so the far end must be Signum too; `mtu` 256 by default (modem73: its payload size minus 2, e.g. 510), `window` 8 frames; `enter=kantronics` puts a TNC in terminal mode into KISS and takes it back out (`C0 FF C0`) at the end; repeatable ([Transports](transports.md#kiss-modems-modem73-dire-wolf-kiss-tncs)) |
| `freq=KHZ`, `beacon=on\|off` on `--kiss-modem` and `--agw`; `freq=KHZ`, `kiss=[HOST:]PORT` on `--vara-modem` | | the modem's frequency (shown with what it hears); `beacon=off`: no beacons sent or heard through it (a modem on HF); `kiss=`: the VARA FM / XARA FM KISS port (8100) beacons go through, refused on an HF modem ([Beacons](beacons.md)) |
| `--key-dir DIR` | `~/.config/signum/keys` | (builds without encryption) the station key and stored keys for TCP links; a build with encryption has it under Encryption |

## Beacons

One connectionless frame on 2 m / 70 cm packet or VARA FM / XARA FM ([Beacons](beacons.md)); also in the settings
file (the same names without `--`) and the Configure tab's Beacons card. Not in the `signum-modem` package or in
modem only (taken and ignored).

| Option | Default | What it does |
|---|---|---|
| `--beacon on\|off` | off | send a beacon through every modem that can (`--kiss-modem`, `--agw`, `--vara-modem ...,kiss=`): the first 5-30 s after start, then every interval; beacons heard are listed either way |
| `--beacon-interval MIN` | 30 | 15 to 60 (anything else is refused); each interval +/- a random 0-3 min, counted from the last beacon sent |
| `--beacon-expire DAYS` | 30 | a station not heard for this long leaves the heard list (1 to 3650) |
| `--beacon-map-hours H` | 3 | the Soundings map drops a beacon station not heard for this long (it stays in the list) |

The beacon's `fl` field is the map entry's letters (`--station-kind`, `--emergency-power`). For tests only:
`SIGNUM_TEST_BEACON_INTERVAL_S=N` in the environment, beacons every N s ([For tests and development](#for-tests-and-development)).

## Training mode

A separate network for learning the software, with no radio at all: [Training mode](training.md).

| Option | Default | What it does |
|---|---|---|
| `--training NAME\|off` | off | start as a node of training network NAME (1-32 letters, digits, `_`, `-`): its own keys, folders and settings under `--training-dir`, never a radio, sound card, PTT, rigctld, CAT or GPS (those options are ignored); links over TCP shown as simulated transports. In the settings file as `training = NAME`, written by the Configure tab's Training switch; `off` overrides the file |
| `--training-dir DIR` | `~/.local/state/signum-training/NAME` | where the training node keeps everything; must not overlap the real station's directories, and every explicit path option must be inside it |
| `--training-speed S` | `fast` | the simulated links' speed: `instant` (no delays), `fast` (20 times real), `real`, or a factor 1-100 (also `training-speed` in the settings file) |

## Signatures

**The switch** is in every build ([Signing](signing.md#the-switch)); `--unsigned` is what a build **with signing**
(`./configure --enable-signing` or `--enable-encryption`, the release packages) does, once signing is switched on,
with a node record, alias, bundle, space-weather bulletin or rf-ip link that carries no signature. With the switch
off, or in a build without signing, nothing is signed or checked over the air and `--unsigned` has no effect (kept,
so it is in force once signing is on).

| Option | Default | What it does |
|---|---|---|
| `--encryption off\|signing\|verify\|on\|otp` | off | THE SWITCH. off: nothing on the air signed or encrypted, no signature checked (as a build without them). signing: records, aliases, bundles, mail, receipts, forms, bulletins and soundings signed and checked; links unchanged. verify, on, otp: signing, plus the link protection below ([Encryption](#encryption)). A build takes only what it can do: an unsigned build `off`, a signing build `off\|signing`, signum-comms with encryption `off\|signing\|verify\|on` (its links over the external modems); anything else is refused at start with the reason. Also `encryption = ...` in the settings file, console `CRYPTO OFF\|SIGNING\|VERIFY\|ON`, the Configure tab's Encryption card |
| `--crypto-check` | | the readiness check (this build, post-quantum, the switch, keys, permissions, backup, rosters, every known station: would a link work if encryption were on now), printed; then exit. Does not take the key directory's lock, so it can run beside a running Signum. Every build with keys (an encryption build, signum-comms) ([Before the bad day](encryption-keys.md#before-the-bad-day)) |
| `--unsigned accept\|refuse` | `accept` | `accept`: take it, marked unverified (a key it carries is a claim, never a signing key); `refuse`: refuse it. Also `unsigned = ...` in the settings file |

## Signum compression

Between two Signums only, in every build (since 3.0.0; the release packages included). See
[Encryption](encryption.md#how-it-works-briefly), "Plaintext compression".

| Option | Default | What it does |
|---|---|---|
| `--plaintext-compression on\|off` | on | compress a plain (unencrypted) Signum-to-Signum P2/P3 link (zstd + English dictionary); the link starts plain and switches once both records have crossed, so nothing is held; a station that is not a Signum just gets plain text; not offered with the peer marker off. Also `plaintext-compression = ...` in the settings file |

## Encryption

Between two Signums only, off by default, **illegal on the amateur bands**; in a build made with
`./configure --enable-encryption` (the release packages since 3.0.0-pre5, not the configure default). See
[Encryption](encryption.md).

| Option | Default | What it does |
|---|---|---|
| `--encryption off\|signing\|verify\|on\|otp` | off | the switch ([Signatures](#signatures)); signing: signing alone. verify: check the other Signum's identity at link start (the same keys and handshake as encryption), then send the data in clear; no acknowledgement; a link where the check cannot be made is ended ([Verify](encryption.md#verify-identity-check-without-encryption)). on: encrypt every link (AES over Noise), Signum's own and every link over an external modem (the modem's own encryption on wrol-xara, Signum's payload encryption on the others: [Over every modem](encryption.md#over-every-modem-native-or-payload)); a link that cannot be encrypted is ended, never sent in clear. otp: one-time-pad encryption — a pad is agreed per link from `--pad-dir` and marked used; the link ends when the pad runs out, never clear text ([OTP](otp.md)); no link over an external modem is made. on and otp need `--encryption-ack` the first time (it is then stored) |
| `--encryption-ack NOT-AMATEUR` | | the acknowledgement that this station is not on the amateur bands; without it `--encryption on` refuses to start. Given once, it is stored in the settings file (`encryption-ack`) and not needed again; `none` withdraws it, removes `encryption` too and starts with encryption off (nothing is stored with `--no-config`) |
| `--encryption-trust stored\|tofu\|verified` | tofu | encryption's first-contact policy: tofu: a new station's key is stored unverified at first contact; stored: only a key already stored here; verified: only keys you verified |
| `--verify-trust stored\|tofu\|verified` | stored | the same for verify |
| `--sign on\|off` | off | verify: a 16-byte authentication tag on every record (data still in clear; a bad tag ends the link); off: the identity is checked at link start only and a takeover after it is not detected. No extra effect with encryption on |
| `--encryption-wait S` | 60 | the capability record and the handshake, each at most S s (10-600) |
| `--encryption-compression on\|off` | on | compress before encrypting (zstd with a dictionary), used when both Signums have it on |
| `--encryption-pq on\|off` | off | require post-quantum (hybrid X25519 + ML-KEM-768) key exchange; both stations must, or the link ends. Only in an encryption build (`./configure --enable-encryption`, not with `--no-pqc`) ([Encryption](encryption.md#post-quantum-encryption-pqc)) |
| `--key-dir DIR` | `~/.config/signum/keys` | the keys (environment `SIGNUM_KEY_DIR` instead of the default: the tests use it so that they never touch yours). One Signum per directory: a second one on the same directory refuses to start with `--encryption on` or `verify`, and otherwise runs with encryption unavailable ([Encryption](encryption.md#files)) |
| `--pad-dir DIR` | `~/.config/signum/pads` | the one-time pads root for `--encryption otp` (environment `SIGNUM_PAD_DIR` instead of the default); pads for a station live in `DIR/<their callsign>/` (base callsign, no SSID) ([OTP](otp.md)) |
| `--make-pad PEER` | | make a one-time pad for PEER from the system CSPRNG, print its id, and exit; with `--pad-size BYTES` (k/m/g suffix; default 1 MiB) and `--pad-id NAME` (default the next number). Copy the exact file to PEER out of band — never over the radio; single-use |
| `--keygen` | | make this station's key pair (if none), print the public key, exit |
| `--show-key` | | print the public key and its fingerprint, exit |

## Output

| Option | What it does |
|---|---|
| `--quiet` | no modem log on standard output |
| `--version` | version and licence |
| `--help` | the option list |
| `--list-knobs` | every environment variable Signum reads (tuning values, test hooks, debug output, paths): category, name, type, what happens when it is not set, its value if it is set, and what it is for; then exits. For developers and for checking what a test environment has set; none of them is needed to run a station ([developer notes](development.md#environment-knobs)) |

## The settings file

| Option | Default | What it does |
|---|---|---|
| `--config FILE` | `~/.config/signum/signum.conf` | the settings file (`SIGNUM_CONFIG=FILE` in the environment does the same) |
| `--no-config` | | no settings file (`SIGNUM_CONFIG=none` the same) |

Signum reads the settings file at start, **before** the command line, so an
option on the command line wins over the same option in the file. A missing
file is no error. One option per line, as `option = value`, the long option
without its `--`; flags (`p3-unproto-rx`, `gqtor-only`, `no-autocal`, `no-ws`, `quiet`)
and on/off options (`listen`, `peer-marker`, `cpu-adaptive`, `pduplex`) take `on` or `off`. `#` starts a comment line. An unknown option is
reported at start and skipped.

```
# ~/.config/signum/signum.conf
call = N0CALL
alsa = plughw:CARD=CODEC
ptt = rts:/dev/ttyUSB0
listen = off
tune-tone = 3
```

Every option of the tables above except `--rts` (use `ptt = rts:TTY`), the
`--*-auth-file` forms (use `web-auth` / `ws-auth`), the one-shot `--keygen` and
`--show-key`, the test options and `--config` itself can go in the file
(`encryption = on` needs `encryption-ack = NOT-AMATEUR`, which Signum writes the first time it is given). The start log names the file and the
options taken from it (`[config] settings file ...`; logins shown as `***`).

The GUI's Configure tab writes this file: a setting marked "applies at next
start" is saved there as you change it (emptied, its line is removed and the
default applies again), and **Keep live settings at next start** saves the
current live settings that have a start-up option (call sign, highest level,
tones, Listen, CPU features, auto break-in and its hold, tuning tone, TX gain, watchdog). Other lines and
comments are kept. The file is written with mode 0600, since it may hold
logins. Anyone who can use the GUI or the WebSocket API can change it; use
logins (`--web-auth`, `--ws-auth`) when the GUI listens beyond this computer.

### More than one radio

`radio = NAME` (or `--radio NAME`) keeps each radio's own settings in a file of its own, `radio-NAME.conf` beside
the settings file: the sound card and its mixer, the PTT, the TX gain, the prime, the calibration and tuning
options, `alc-warn`, and the rigctld Signum runs for it (`own-rigctld`, `rig-freq`). With a radio named, those
lines in the settings file itself are not used (the start log
lists them); everything else (call sign, connections, ...) stays in the settings file and is shared. When the
radio's file does not exist yet, the settings file's own radio lines are used instead (the start log says so), so
a station set up before it had a radio file keeps working with `radio = auto`.

`radio = auto` picks the radio plugged in, by its USB serial chip alone (nothing is sent to it): an IC-7300's
names the radio, an FT-891 has a CP2105, and a Digirig with no FT-891 is taken to be an FT-817/818's. An IC-7300 and
another radio plugged in: the IC-7300 (the start log says so; name the other with `radio = ft891` or `ft817`).
Neither: no radio's file is used and the start log says why. Swap the cables and restart Signum to change radios.

```
# ~/.config/signum/signum.conf            # ~/.config/signum/radio-ft891.conf
call = N0CALL                             alsa = plughw:CARD=Device
radio = auto                              alsa-mixer = Auto Gain Control=off;Mic Capture Volume=0;Speaker Playback Volume=87
                                          ptt = rts:/dev/serial/by-id/usb-Silicon_Labs_CP2102N_..._if00-port0
                                          tx-gain = 0
```

The FT-891 set-up writes `radio-ft891.conf` and, when the settings file names no radio, `radio = auto`; if the
settings file then holds an IC-7300's options (its set-up wrote them there) and `radio-ic7300.conf` does not
exist yet, it copies them there first, so the IC-7300 still works when it is plugged in again. With a radio
named, the IC-7300 set-up writes `radio-ic7300.conf` too. The GUI's Configure tab saves a radio's own option to
that radio's file.

A command-line option still wins over both files, so a service that names `--ptt` or `--alsa` on its command
line uses that for every radio: put them in the radio files instead.

A flag set in the file cannot be turned off on the command line; start with
`--no-config` (or another `--config FILE`) to ignore the file.
The test suite never reads it, and `signum-loopback` gives each of its stations a settings file of its own (below).

## For tests and development

| Option | What it does |
|---|---|
| `--audio-in F --audio-out F` | instead of a sound card, a lockstep audio link through files or FIFOs (two instances talk to each other; used by the test suite) |
| `--pace` | the FIFO link at real time (else as fast as the peer). It logs the audio loop's timing: each gap of 50 ms or more between periods and, at the end, the longest gap and the longest front-end pump (any FIFO link logs each front-end pump, web GUI, chat and sync, of 20 ms or more, with its CPU time) |
| `--duration S` | FIFO link: stop after S seconds of audio |
| `--det-ctl PREFIX` | FIFO link, deterministic (tests): the terminal is exchanged with a driver every 0.1 s of audio over the FIFOs `PREFIX.out` / `PREFIX.in`, worker tasks run in the station's thread and decodes are collected on the sample clock; no pty, no `--pace` ([Simulators](simulators.md#deterministic-runs---det-2026-12-19)) |
| `--det-decode-ms MS` | with `--det-ctl`: a GQTor look's result is seen MS ms of audio after it was launched (default 0; the scripts use 250) |
| `--rx-noise RMS` | FIFO link: noise added to what we hear |
| `SIGNUM_TEST_BEACON_INTERVAL_S=N` (environment) | beacons every N s instead of the configured minutes (dither N/10 s, the first 1-3 s after start); read at start, no rebuild; for tests, not for a station left running ([Beacons](beacons.md)) |

### P3 receive filters (environment)

Two filters can clean a P3 receive window before it is decoded. The impulse blanker is **on by default** (`soft`,
since 2026-12-24, on PACTOR-2 and PACTOR-3 receive windows and control signals); the carrier notch is off. Set a
variable to `0` to turn its blanker off. Receive side only: nothing sent on the air changes, so links with a real
SCS modem are unaffected.

| Variable | Values | What it does |
|---|---|---|
| `P3_NOTCH` | `0` (default), `1`, `auto` | removes a steady carrier (a CW signal, a birdie) from the window. `auto` removes a tone only if it is also there in the 50 ms before the other station's packet, where the modem's own carriers are silent; `1` removes any sharp tone, which can also remove a P3 carrier whose data held its phase for a window. |
| `P3_BLANK` | `0`, `1`, `auto`, `local`, `soft` (default) | suppresses impulses (static crashes) in the data packets' windows, short and long (before 2026-12-24 the long packet was never cleaned; `P3_BLANK_LONG=0` restores that). `auto` measures them against the local level in 20 ms blocks, so a fade is never taken for a crash, and zeroes 2 guard samples either side; `local` is the same without the guard samples, for dense static; `soft` runs the soft static suppressor GQTor uses (a two-level fit of the samples per 2048, each sample scaled by how likely it is a crash), then `local`. |
| `P3_CS_BLANK` | as `P3_BLANK` (default `soft`) | the same on the control-signal and break-in looks. Without it the sender misses 4 of 10 control signals under heavy static, and each miss is a repeated packet. |
| `P2_BLANK` | as `P3_BLANK` (default `soft`) | the same on every PACTOR-2 look (packets and control signals of a PACTOR-2 link). |
| `P3_VFB` | `0`, `1`, `2` (default) | rounds of a second detection of a PACTOR-3 packet (SL3-SL6) that failed its frame check, with the failed decode's own output as the phase reference. Receive side only. |
| `P3_VFB_HDR` | `0.4` (default); one number, or four for SL3,SL4,SL5,SL6; `0` = no gate | the second detection runs only when the packet's known header is there (its score, 1 = clean). Without the gate every window that holds no packet got one or two more frame checks: counted on 6,000 noise windows with the check cut to 8 bits, chance passes went from 195 to 417 (static: 190 to 430); with it they are 195 again. Noise scores 0.26 at most, packets the second detection rescued 0.42-0.96 on white noise. |
| `P3_LONG_VFB_OLD` | unset (default), `1` | `1`: a long packet that fails gets no second detection (as before fix 340). On a real-time station a round of it starts only while there is time before the answer, and never while the CPU fallback is on. |
| `P3_MQ_VFB_OLD` | unset (default), `1` | `1`: a memory-ARQ sum that fails gets no second detection (as before fixes 341 and 343). |
| `P3_LINES_OLD` | unset (default), `1` | `1`: steady carriers under the packet's tones (comb lines, a tuner-upper) are not taken out of the demodulated pulses (as before fix 342). `P3_LINES_DBG=1` prints each line found. |

Measured 2026-12-24 in the simulator, deterministic links of 200 s, characters a minute, off against `soft`:
PACTOR-3 with `P3_BLANK=soft P3_CS_BLANK=soft` (55 paired links): NVIS static at 9 / 12 / 15 / 20 / 30 dB PEP
48 -> 1,133, 45 -> 2,546, 218 -> 3,990, 934 -> 6,246, 6,610 -> 8,010; noisy urban 12 / 18 / 25 dB 977 -> 2,994,
1,521 -> 4,668, 3,828 -> 5,898; residential 12 / 18 dB +41 % / +26 %; clean 4, 20, 30 dB and quiet rural 12 dB
identical to the character; 41 pairs better, 2 worse, 12 identical. With 20 Hz between the radios: +62 % over
16 pairs. `local` gives about a third to a half of that. PACTOR-2 with `P2_BLANK=soft` (16 pairs): NVIS 12 dB
90 -> 2,240, NVIS 20 dB 245 -> 2,615, noisy urban 18 dB 518 -> 2,260, clean 8 dB identical. Receive side only.
Cost: about 15 % more modem CPU while there is static (PC; the Raspberry Pi 4 is not measured).
The older measurements below are of `1` and `auto` on the short packet's windows only.


Measured on real links through `signum-simplex` (4000 characters, 15 dB unless noted):

| Channel | off | `1` | `auto` |
|---|---|---|---|
| a steady carrier | 63 s | 54 s | 43 s (notch) |
| heavy impulsive noise | 120 s | 88 s | 100 s (blank) |
| plain noise | 24.2 s | 24.2 s | 24.2 s |
| the residential preset, 20 dB | 24.2 s | 30.5 s | 30.5 s (blank) |
| ALSA loopback, top level reached | yes | no (notch) | yes |

The notch in `auto` is worth turning on where a carrier is a problem. Blanking helps under heavy impulsive noise and costs time on the residential channel, so leave it off unless the noise is mostly static crashes.

## `signum-start`

```
signum-start [--no-tui] [--bin PATH] [signum options...]
```

| Option | What it does |
|---|---|
| `--no-tui` | Signum alone in the foreground, its log on the terminal |
| `--bin PATH` | the `signum` program to run (default: the build tree's, else the installed one) |

## `signum-training`

```
signum-training start --dir D [--nodes 4] [--base-port 8800] [--name class] [--speed fast]
                      [--topology chain|star|ring|mesh] [--kind sim-hf|sim-vhf|sim-vara-fm] [--scenario FILE] [--bin PATH]
signum-training status|stop --dir D
signum-training dark --dir D CALL [on|off]
signum-training link --dir D CALL1 CALL2 [down|up]
signum-training send --dir D FROM TO TEXT
```

N training nodes on 127.0.0.1 (GUI on base-port+i, TCP on base-port+100+i), their keys exchanged, linked in the
topology or as the scenario file says; the instructor's controls. See [Training mode](training.md#many-nodes-on-one-computer-signum-training).

## `signum-loopback` (two stations on one computer, over Signum's own modem or somebody else's)

```
signum-loopback [MODEM] [start] [--bin PATH] [--calls A B] [--sub N] [--crypto aes|pqc|verify|signing] [-- signum options...]
signum-loopback [MODEM] stop | status | reset
signum-loopback --list         # every MODEM, what it is, and whether this computer has the program
signum-loopback --help         # all of it, with that list
```

No MODEM is Signum's own modem (`default`; not in the signum-comms package). With one of `1200-direwolf`, `9600-direwolf`,
`agw-direwolf`, `xara-licensed`, `xara-unlicensed` (also `unlicensed`), `xara-fm`, `wrol-xara`, `mercury`, `data2g-hf`,
`data2g-fm`, `aether-hf`, `aether-fm`, `ionhf`, `vardefm`, `ardop`, `modem73` (the packages with the comms layer), each
station drives its own copy of that modem, and the two modems are joined by the ALSA loopback. It refuses to start if a port
is in use (one loopback at a time) or the modem is missing (it says what and where to get it). `--sub N` moves the two loopback
subdevices the modems use (N and N+1, default 1; 7 is the stations' own). `--crypto` works with every MODEM (the binary must
have encryption built in, as the release packages do): `aes` encrypts every link between the two stations (Signum's own link
encryption on its modem, its payload encryption over an external modem, the modem's own on wrol-xara), `pqc` the same with the
post-quantum key exchange required, `verify` checks the other station's key and sends in clear, `signing` signs records,
messages and soundings. `aes` and `pqc` give `--encryption-ack NOT-AMATEUR` for you: NOT for amateur bands (the loopback never
goes on the air). `aes`, `pqc` and `verify` make each station's key pair first (`signum --keygen`; kept if it has one).
Each station keeps its own settings file and encryption keys in `~/.local/state/signum/loopback/A/` and `.../B/` (default;
`loopback-MODEM/A/` and `/B/` with a modem, with the chat, address book, the modems' folders in `.../loopback-MODEM/modem/` and the
logs in `.../loopback-MODEM/log/`), never your `~/.config/signum`; its sync folders are `~/signum-loopback/MODEM/A/` and `.../B/`
(`default` for none). `reset` deletes them all (stop the stations first). The modems and what was tested are in
[Getting started](getting-started.md#1b-the-same-with-another-modem-signum-loopback-modem); the default in
[Getting started](getting-started.md#1-try-it-without-a-radio-signum-loopback).
