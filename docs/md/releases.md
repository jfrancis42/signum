# Release history

What each version added and fixed, newest first. Packages for 1.0.2 and
later are on the [releases page](https://github.com/jfrancis42/signum/releases).

## Unreleased

## 3.0.0-pre6 (pre-release, 2026-12-30)

Mostly the simulator and the loopback; the PACTOR-3 lockup fix (fixes 300, 301) was also tried on the air between two IC-7300s about ten miles apart. Every change below has a switch back to the old behaviour unless it says otherwise.

- The Disconnect button is about half as wide, square, gunmetal grey like the faceplate, with its lamp above the word ([GUI](gui.md)).
- Chat: the status lines in the conversation (linked with, chat ended, and the other notices) show the time they happened, like the chat lines ([GUI](gui.md)).
- GQTor direct calls: two stations calling each other at about the same time no longer each ignore the other's call until both give up; the lower call sign drops its own call and answers (fix 360, `GQTOR_CROSS_OLD=1`: as before). Simulator: calls 5 s apart now link in 15 s instead of falling back to P1 after about a minute. Calls within about 3 s of each other still collide on the air ([known issues](known-issues.md)).
- GUI audio cues (Configure, Sounds): incoming chat and sync connections, chat lines received and acknowledged, sync finished, mail, messages and files received; each on or off, all on by default, with a volume and a Play button each, kept in the browser ([GUI](gui.md#sounds)).
- Front panel: a small button in its top-left corner folds the panel to its top row of lamps (channel, link, TX, RX audio, and the Crypto lamps while encryption is switched on) and back; kept in the browser, the same for the panel for other modems ([GUI](gui.md)).
- GQTor under static: stations no longer key into a burst they should have heard, four changes (fixes 350-353; simulator only, not yet on the air; [GQTor](gqtor.md), "Keying into the peer's burst"). 152 deterministic simulated links, all four on against fix 350 alone: +19 % ± 3 characters a minute (86 links better, 19 worse, 47 identical), the link's CPU -13 %. Noisy urban at 25 dB +52 %, at 14 dB +74 %, NVIS at 10 dB +54 %, residential at 14 dB +28 %, a clean band at 8 dB +6 %, at 14 and 25 dB identical; nothing worse beyond run-to-run noise (polar flutter at 25 dB -1.9 %, one link of 8). Stretches with both stations keyed, 112 links: 49 -> 2. PACTOR is not touched.
  - Memory ARQ knows the long burst count (fix 350, `GQTOR_CHASE2_REMW_OLD=1`: as before). `GQTOR_REM_WIDE` put a count in four header bits that the combiner of failed copies took for fixed, so copies from long bursts were not recognised and whole bursts were lost. Against the tree before: residential at 25 dB +9.9 % ± 3.0 (16 pairs), 76 pairs of static and clean +4.5 % ± 1.6, late NAKs 15 -> 7. It costs CPU where it does not help (NVIS at 10 dB: about 6 % of the link, measured once).
  - The noise floor no longer follows the peer's burst upward (fix 351, `GQTOR_FLOOR_UP_OLD=1`: as before). A station that mostly listens hears the peer over 80 % of the time, so the "quiet fifth of the last 6 s" was the burst, and a burst under 3x the noise became the floor: carrier sense then read the burst as an empty band. Now the quietest twentieth of 12 s, and only when that tail is level.
  - Carrier sense's threshold is read from the quiet noise only (fix 352, `GQTOR_CS_SPREAD_OLD=1`: as before); it had followed the burst's level too, so a burst under 2.4x the noise could not read busy.
  - The reply timer and the typed-text kick wait while the peer's burst is known to be on the air, from its announced length or from a chirp in audio not yet decoded (fix 353, `GQTOR_OWN_TX_HOLD_OLD=1`: as before). A clean band at 20 dB with a typed text: +5 % (8 of 8 links).
  - Not fixed: the race proper, two stations keying within 0.15 s of each other when a decode finishes late. With a simulated slow receiver it is still about 1 link in 8 under static, the same before and after ([known issues](known-issues.md)).
- PACTOR-3 receiver, four changes, receive side only: nothing sent and no timing changes, so a real SCS modem sees the same station (fixes 340-343; simulator only, not yet on the air; [waveforms](waveforms.md)).
  - Long packets get the second detection that short ones have had since 2026-12-24 (fix 340, `P3_LONG_VFB_OLD=1`: as before): a long packet that fails is detected again with the failed Viterbi output as the phase reference. White noise, single copy, the S/N at which half the packets decode: SL3 -0.9 -> -1.75 dB, SL4 2.5 -> 1.25, SL5 5.8 -> 4.55, SL6 8.25 -> 7.2 (200 packets a point). On a real-time station a round starts only while there is time left before the answer, and none while the CPU fallback is on.
  - The same on the memory-ARQ sum of failed copies (fixes 341 long, 343 short; `P3_MQ_VFB_OLD=1`: as before): the sum's failed decode is the reference, every stored copy is detected again against it, the copies are summed again. About 1 dB at every level, two and three copies, white noise (long, two copies, SL4 at -0.5 dB: 3 % -> 95 %; short, two copies, SL5 at 2 dB: 22 % -> 95 %).
  - Steady carriers under the tones are found in the demodulated pulses and subtracted (fix 342, `P3_LINES_OLD=1`: as before): a mains comb, a tuner-upper. The simulator's "residential" and "noisy urban" bands have a 120 Hz comb, which there falls exactly on P3's tones; a real comb would be offset, and that case is not measured yet. At 30 dB, short packets: residential SL5 62 % -> 100 %, SL6 15 % -> 78 %; noisy urban SL5 2 % -> 30 %. White noise and plain fading: no change (same counts within one packet in 600).
  - Simulated links (plain P3, 96 pairs with the same seeds, fixes 340-342 on against off; six kinds of band, 4 to 30 dB): +17 % characters a minute on average, no kind of band worse (the worst -0.4 %). Residential at 25 dB +58 %, noisy urban at 30 dB +44 %, NVIS at 20 dB +31 %, a clean band at 4 dB +19 %, a clean band at 8 and 12 dB the same. Most of the residential and urban gain is the comb, with the caveat above.
- Two Signums learn how much longer their audio paths are than both expect (fix 315, `SIGNUM_PEER_PATH_OLD=1`: as before). Each station's hardware round trip is a 20 ms guess until it calibrates against an SCS, which between two Signums never happens, so with longer paths (an SDR, a USB sound server) each station's break-in reached the other after its look and a two-way chat never turned over. The caller now reads from the callee's P1 answers how much later they came than both stations' timing expects (the sum of both errors) and sends it in its capability record (new `d` tag, ms); the callee answers that much, less 6 ms, earlier for the rest of the P3 link, and a break-in of its own that went out late and whole is sent again where it was meant to go. Loopback, prime 40 ms, both stations' receive delay raised, a two-way chat: 0/15/20/25 ms passed as before; 30 ms passes 5 of 5 (before: nothing delivered, 3 of 3); 35 ms passes 2 of 3, the third 15 of 16 lines (before: nothing, 3 of 3); 40 ms still no link; one station 0 ms and the other 30 ms passed as before. Only the callee's answers to another Signum move; the caller's timing never changes and an SCS skips the record. A Signum 3.0.0-pre5 at either end links as before. [How long an audio path](radio-setup.md#how-long-an-audio-path-signum-tolerates)

- GQTor receiver CPU, three changes, nothing lost (fixes 330-332; simulator; [GQTor](gqtor.md), "Less CPU in the receiver, and a shared pilot row that is not on"). 24 recorded links replayed: 862 -> 706 s of receiver CPU (-18 %), 6,200 blocks decoded against 6,182; live deterministic links: 10 of 18 identical, the rest +2.4 % ± 2.6, the link's CPU -12 %.
  - The OFDM static solver updates its matrix only for the samples whose static probability is over a floor; the rest share one weight and are put back to first order (fix 330, `GQTOR_LSQ_FLOOR` 0.05; `=0`: as before). A clean SL9 burst decodes in 262 ms instead of 457.
  - The M-FSK floor's GF(16) decoder stops when its decisions have stood still for 20 iterations with the checks failing (fix 331, `GQTOR_NB_PLATEAU`; `=0`: runs to 100). Those decodes, nearly all failures on looks over OFDM bursts and noise, were 17.7 % of the link receiver.
  - Making a burst: the clipping's transform factors from tables in loop order, sample for sample the same burst in 27 % less time (fix 332).
- GQTor, measured and NOT on: one pilot row between two blocks of a burst instead of two (`GQTOR_SHPILOT=1`, both ends; airtime -3.6 % on SL8-SL10 and SL13). Clean channels +2 to +4 % on deterministic links, NVIS 20 dB -11 % over 28 pairs, cause not found. Also measured and left: a QPSK short ACK (`GQTOR_ACK_BITS=2`: clean +1 to +8 %, residential 14 dB and NVIS 12 dB -15 to -18 %), 12 s bursts, bursts growing after every clean burst, a shorter end-of-burst quiet window.
- As caller, deaf while keyed from later when the far station's tones are still coming in where it goes deaf (fix 308, `SIGNUM_RX_MUTE_ADAPT_OLD=1`: as before). Fix 303 made Signum deaf from its key-down plus half the hardware round trip; between two Signums that is half the 20 ms guess, never measured. With a longer receive path the end of the callee's P1 answer was still thrown away: on the loopback with 25 ms more receive delay at each station (prime 40 ms) the answer came at +1.134 s, ran past the blanking (key-down 1.230 s + 10 ms), read 0.66 every cycle and no link was set up. Now, when P1 tones are still there over the 10 ms before the blanking, it starts at the prime less 5 ms after the key-down for the rest of the run, and the answer is read whole one cycle later. Loopback, both stations' receive delay raised, prime 40 ms, a two-way chat (3 runs each): 0/15/20 ms passed as before; 25 ms set up and passed 3 of 3 (before: no link 3 of 3); 30 and 35 ms now set up (before: no link) but the chat still fails (each station's break-in is read too late by the other: the P3 turnaround budget, both stations' round trips about 73 ms and each 10 ms longer than its estimate; not fixed here); 30 ms at prime 20 passed 3 of 3. Only what Signum reads changes, never when it sends: an SCS sees nothing different. [How long an audio path](radio-setup.md#how-long-an-audio-path-signum-tolerates)
- GPS (fix 322, owner 2026-12-29): gpsd is read by default at 127.0.0.1:2947 and the GPS readouts and lamp show only while it is there (`--gps off` turns it off; `--no-gps-position` locks it out as before). gpsd's fix becomes the station's position only with the new **Position from GPS** switch, off by default (`--position-from-gps on`, settings file, Configure tab, `position_set from_gps`): **this changes `--gps`**, which used to set the position too. The readouts gain the 8-character Maidenhead locator (a fourteen-segment window) and no longer flash with a flaky gpsd (shown after 2 s, hidden after 30 s gone, a lost fix held 10 s).
- The GPS readouts also show the fix (`no`, `2d`, `3d`, `dGPS`) and the satellites used, in a more compact row, and the row is not shown at all with no gpsd or under `--no-gps-position` (fix 321, owner 2026-12-29).
- GPS readouts on the front panel (fix 320, owner request 2026-12-29): latitude, longitude (decimal degrees), speed, course (true) and altitude in seven-segment LEDs, from gpsd's TPV reports over the connection the GPS lamp and the position already use (no second one), with `NO GPS` / `NO FIX` / `2D FIX` / `3D FIX` engraved beside them, dashes for a value gpsd did not give (a 2D fix has no altitude), and dark with `LOCKED` under `--no-gps-position`. Imperial (mph, ft) by default; `--gps-units metric` (settings file `gps-units`, the Configure tab's GPS units, the API's `position_set units`) gives km/h and m. The panel JSON carries `gps_units` and `gps_fix` (SI units); no work in the modem path.

- P3 set-up: a sender whose long level-1 packets went on an R read only weakly (the answer to its A2 or break-in) now takes a T from the receiver as proof the R was misread (fix 306, `P3_SOFT_R_OLD=1`: as before). A receiver that asked for long level-1 packets has no lower level and sends no T; this one was answering S, stepped down to short level 1 and could not read the long packets, so every later T was a repeat request and the link stayed up with nothing delivered until the receiver's timeout. Now the sender goes to short level-1 packets, and the packet that the receiver's letter seemed to acknowledge goes again first (the chat lost its first words to that "acknowledgement"). Simulator, two-way chat, polar flutter 16 dB, seed 9204 (measured from the logs: the receiver's S read twice as a soft R): 0 characters either way before, all 6,000 both ways after. A clearly read R, or one acknowledged twice, is untouched, so an SCS that asks for long packets is answered as before.
- P3 set-up: the called station takes the caller's fall-back P read only weakly, after its first reply went again, as it already took a weak T, S or R (fix 307, `P3_B1_SOFT_P_OLD=1`: a hard P only, as before). The caller had taken the first reply and answered every repeat of it as a failed packet, P and then T for good; read as weak P's only, none was taken and the called station repeated its first reply for the whole 90 s set-up timeout. Simulator, two-way chat, residential 8 dB, seed 9203 (the called station hearing the caller at −1.5 dB): 0 characters either way before, 2,803 and 3,008 after. A soft P that was only noise (the caller still waiting for the first reply) is not undone: the called station then follows the greeting rules, as after a misread hard P before.
  Both measured on deterministic links: the sweep's 72 two-way configurations (residential, NVIS, noisy urban and polar flutter at 8, 12 and 16 dB, seeds 9200-9205) gave the same characters, link for link, in all 70 but these two; 48 more two-way links (polar flutter, residential, NVIS and clean at 8-25 dB) and 24 one-way links, each run with both fixes on and off, were identical (neither fix acted in them).
- P3 between two Signums: a break-in is answered T (the new sender starts at level 5) below 8° phase error, not the SCS's 1.94° (fix 305, `P3_BK_ERR_T_SIGNUM`; 0 restores 1.94). On the air (2026-12-29, 10 miles on 40 m) mother's break-ins read 2.9-6.5° at minime, so every turnover of a two-way chat restarted at level 3. Simulated two-way chat, 288 links over five channel types at 8-20 dB: +10.6 % and +1.8 % characters a second (geometric means of two sweeps; clean 16 dB 74 s to 37 s). An SCS is answered as before.

- The P3 looks' least-squares fits (26 pulses) are split across cores, as fits of 40 pulses and more already were (fix 304, `P2_LS_MIN_SPLIT` default 20). The fit was 60 % of a look's work; on the loopback a look fell from 11-12 to 7-8 ms and our bursts' waits for it from 12 to 7-8 ms. `P2_LS_MIN_SPLIT=40`: as before.

- Deaf while keyed from where the key-down shows in what we hear (fix 303): our key-down plus half the hardware round trip (10 ms with the 20 ms guess). It was deaf from the key-down itself and threw away the last milliseconds heard before it: as caller, the end of the callee's P1 answer when the audio paths are long, so no link was set up. On the loopback, with both stations' receive delay raised, links now set up with 20 ms more (default 40 ms prime; before 15) and 30 ms more at a 20 ms prime (before 25). On the air today, minime's answer to the call was lost twice before the link came up. `SIGNUM_RX_MUTE_OLD=1`: as before.

- A P3 look demodulates its window once per set of carriers (fix 302): it did the same work up to five times. The look's work fell from 9-10 to 6-7 ms on average on the build VM, so fewer of our bursts wait for it (on the air minime's waited up to 38 ms). `P3_LOOK_MEMO_OLD=1`: as before.

- The playback prime is chosen automatically (fix 301) when `--prime-ms` is not given: 40 ms until a run with a link has measured the audio loop, then its worst period plus 10 ms, 20-40 ms, from the next start; a playback underrun raises it. The IC-7300 set-up no longer writes `prime-ms = 40` (delete such a line to let Signum choose). `SIGNUM_PRIME_AUTO_OLD=1`: always 40 ms.

- P3 between two Signums (fix 300): after a short packet the sender now reads the receiver's answer once all the audio it reads is in (the place + 300 ms + two symbols, 5 ms after); it read 2 symbols too early. A chat (both stations breaking in) locked up on the air when the real round trip was 10-20 ms longer than Signum's estimate: the receiver's break-in ended after the sender had decided, the sender repeated its packet every cycle and the receiver broke in every cycle until the link was aborted. `--prime-ms 20` on the sender was the workaround. `P3_SHORT_LOOK_OLD=1` gives the old timing.

- `radio = auto` (or a named radio) with no `radio-NAME.conf` yet now uses the settings file's own radio lines (sound card, PTT, rigctld, TX gain) instead of dropping them and stopping for want of a sound card.

Added:
- **An emoji picker in the Chat tab** (owner, 2026-12-28): the smiley button next to Send opens a panel like a phone
  keyboard's: categories with tabs, recently used, search by name and CLDR keyword, one skin tone for every emoji that
  takes one, Enter / arrow keys / Escape. All 1,898 emoji of Unicode emoji 15.1, from a table in the GUI
  (`www/emoji-data.js`, `tools/emoji-data.py`): nothing is fetched from the internet. Emoji cross a link as UTF-8,
  unchanged (tested over TCP: skin tone, variation selector, flag, ZWJ family). The emoji are drawn by the browser
  computer's emoji font: built into Windows, macOS, iOS and Android; on Linux install one (`fonts-noto-color-emoji`
  and others, [Install: an emoji font](install.md#an-emoji-font-for-the-gui)). [Emoji](chat.md#emoji)

- **knobs lint clean** (fix 310): the Windows `set_dir_env` read the system variables through a computed `getenv`/`_wgetenv`
  name, which `tools/knobs_lint.sh` rejects; it now uses `GetEnvironmentVariableW` (HOME, XDG_* stay registered knobs).
- **`--alsa null` runs at real time** (fix 311): the null device returns silence at once and nothing paced the audio loop, so
  the sample clock, the log's timestamps and every timer ran about 15 times faster than the wall clock. The loop now waits
  for the wall clock on `null`; the `--det-ctl` link and the `--audio-in`/`--audio-out` FIFOs are untouched.
- **A move reissues the node record promptly** (fix 312): a changed position (as the soundings send it) now starts a node/bundle
  pass at once instead of waiting for the minute's pass, so the record other stations hold follows as soon as
  `min_interval_s` allows (a change held back by the limit is picked up by the next passes). [nodes](nodes.md)

## 3.0.0-pre5 (pre-release, 2026-12-28)

Changed:
- **One bundle for many destinations** (pre5 item 14): a message for several stations (typed, or an alias's members, or
  anycast labels) goes as ONE bundle carrying the destination set, split at each station only where the routes diverge
  ("one copy for 20 destinations via N0HUB", "split here: 2 via A, 3 via B"); held destinations stay in one held copy
  with their reasons; custody per copy; a receipt from each destination, the sent item tracking each member. A group
  label's copies for the members known at once are one set too. New bundle format 3 (written only for a set: a single
  destination is format 2 as before) and receipt format 2 (only when it names members): an older station refuses a
  format 3 bundle with the reason and does not read a format 2 receipt. The network flavor stays `alpha-1`: the flavor
  itself is new in pre5 and has never been released, so its first release includes bundle format 3
  ([compatibility](compatibility.md)). Mail to stations is still one bundle per station (Bcc stays blind).
  [bundles](bundles.md#one-bundle-for-many-destinations)
- **Portable and mobile destinations**: a small bundle (`stage_kb`, default 32 kB) for a station whose record says
  portable or mobile is staged by the first backbone node of its area at every backbone node of that area and its home;
  the first it syncs with hands it over, its receipt goes to the source and a `taken` notice withdraws the other
  copies. A larger one (or any, with no area) follows the node it was last seen at; area summaries now carry where
  each member and each visitor was last seen, and how it is operated. [routing](routing.md#portable-and-mobile-destinations)
- **Backbone node records go to every station**, whatever its area (they went only among the backbone nodes): every
  leaf knows every hub. [routing](routing.md#areas-and-the-backbone)
- **One `signum-loopback`, the modem a parameter** (owner, 2026-12-28): `signum-loopback [MODEM] [start|stop|status|reset]`
  replaces the separate per-modem commands of the earlier pre5 work (gone, no aliases): no MODEM is Signum's own modem, otherwise one of the external modems by the names in use (`1200-direwolf`, `xara-licensed`,
  ..., `unlicensed` for `xara-unlicensed`). `--help` lists every option and every modem, and whether this computer has it;
  `--list` keeps the list alone. It is installed in all three packages (the signum-comms package offers only the external
  modems, the signum-modem package only its own). The test stations' sync folders are `~/signum-loopback/MODEM/A` and `/B`.
  [Getting started](getting-started.md#1b-the-same-with-another-modem-signum-loopback-modem).
- **The sync folders are in `~/signum`** (owner, 2026-12-28): the files you work with (one folder per station, `inbox/`,
  `sent/`, `maps/`) are in `~/signum` (Windows `%USERPROFILE%\signum`) instead of `~/.local/state/signum/sync`; chat,
  keys, schedules and logs stay in the state folder. An existing `STATE/sync` is moved there once (a rename, a link left
  behind; nothing is copied, nothing moves while another Signum holds the state folder, and a `~/signum` that is something
  else is not adopted). `--sync-dir` still names another; a named `--state-dir` keeps its sync folders inside it. The
  `signum-loopback` stations use `~/signum-loopback/MODEM/A` and `/B`. [Where the sync folders are](sync.md#where-the-sync-folders-are).

Added:
- **Beacons on 2 m and 70 cm** (owner, 2026-12-28): one connectionless frame, never a link, through a KISS modem or
  Dire Wolf (an AX.25 UI frame to `BEACON`, PID F0; AGW as unproto) or VARA FM / XARA FM through the modem's KISS port
  (`kiss=PORT` on `--vara-modem`, FM only). Off by default; every 15 to 60 min (default 30), each interval +/- a random
  0 to 3 min counted from the last beacon actually sent; the first 5 to 30 s after switching on; never while a link is up,
  the modem is busy or a frame was heard in the last 3 s. Readable text, versioned and extensible:
  `SGNB1|call=N0GQ-8|sw=signum 3.0.0-pre5|fl=fe` (`fl`: the map entry's letters, e = emergency power); unknown keys are kept
  and shown, lat/lon/temp and others reserved for later versions, no position sent in version 1. Every station heard
  is listed (also other software's UI frames to BEACON, ID or CQ, marked "not Signum") with its metadata, first/last
  heard, count, modem and frequency, kept in `STATE/beacons.json` for 30 days; a 24 h chart, and an orange triangle on
  the Soundings map for 3 h when its map entry has a position. A heard beacon also counts as hearing the station in the
  Soundings tab's station list. HF beacons are not available (the design leaves room for them). Options `--beacon`,
  `--beacon-interval`, `--beacon-expire`, `--beacon-map-hours`; the Beacons tab; API `beacon_state`, `beacon_set`,
  `beacon_forget`. Tested on the air on 2 m (FT-817 and IC-9700 through Dire Wolf, 145,070 kHz). [Beacons](beacons.md)
- **Emergency power in the map entries** (owner, 2026-12-28): in an outage the station has backup power and is likely on
  it (not that it runs on it now), so others know whom to try first when the grid is down. The letter `e` among the node
  record's `kd` letters, so the area summaries and the active list carry it too and older builds keep it. Set with
  `--emergency-power yes|no`, the Network tab's **Power** checkbox or the API's `node_power`; shown as a lightning mark after the call
  on the Soundings map and in the node list. Routing does not use it. [Emergency power](nodes.md#emergency-power)
- **2 m SSB and packet between an FT-817 and an IC-9700, as measured**: the settings, levels, keying and timing that
  worked on the bench (P3 at level 5, GQTor, Dire Wolf 1200 baud). [2 m SSB](radio-2m-ssb.md)
- **Picking a station in Chat or Sync selects its modem and frequency** (owner, 2026-12-28): Signum looks up the station's
  map entry (its node record's watch plan) for the current UTC time and day, keeps the entries where it answers calls on a
  modem this station has, takes the best (the transport ranking's first for that station, else the plan's order), puts
  that modem first for the Chat and Sync tab calls to it (for that station only, until the entry's span ends; not set
  up or not connecting: the usual ranking, and the tab says so; scheduled and LAN syncs, bundles, probes and Link
  Control's Connect keep the usual choice; `--use-modem` is not changed) and
  tunes the radio to the entry's frequency and mode through the scheduler's rigctld. Rig control only: nothing is keyed,
  and only when no link is up and nothing is being sent (a link already up is never retuned). The tab says what was chosen
  and done, or why not ("the modem's radio is not under Signum's control ..., tune it to 145050 kHz yourself", "TESTB's
  map entry lists nothing for now: Signum will use the usual route"). **Use my own modem and frequency** next to it names
  the modem, the kHz and a mode for that station, this run, with no fallback; it wins over `--use-modem`, which wins over the map entry. A
  Call made while the radio is being tuned waits for it. New option `--dest-tune all|own|off` (an external modem on a
  radio of its own: `own`). API: `dest_select`, `dest_manual`, `dest_state`.
  [Transports: picking a station](transports.md#picking-a-station-its-map-entry).
- **Fixed, portable, mobile in the map entries** (owner, 2026-12-28): a station says how it is operated, any combination of
  fixed, portable and mobile (not exclusive; not said is the default). In the node record as `kd` (letters `f`, `p`, `m`;
  additive, left out when not said, so no flavor change; an older build passes it on as it came). Set with
  `--station-kind fixed,portable` (settings file `station-kind`), the Network tab's **Operation** checkboxes or the API's
  `node_kind`; shown as small F / P / M tags in the Network tab and on the Soundings map, in the node details, and in
  `node_list` (`kind`, `kind_words`). Routing does not use it. [Fixed, portable, mobile](nodes.md#fixed-portable-mobile).
- **Soundings over external modems and TCP** (owner, 2026-12-27): a connect / PROBE / ACK connectivity check over any transport
  (VARA, ARDOP, KISS and AX.25, SCS PACTOR, TCP), recorded in the channel chart (pass or fail with the reason, connect time,
  round trip, and the S/N, speed level, bit rate and retries the modem gives), feeding routing's contact history and the
  Soundings map. Run by the scheduler's `sound` and `probe` entries over a `transport` (a station, a list, `@LABEL` or
  `*`), by the Schedule tab's **Link probe**, `SCHED PROBE PEER [KHZ] [TRANSPORT]` and `sched_probe`. The far Signum
  answers while listening. The `signum-lqa` chart is version 2 once it holds a probe (an older build refuses it until
  updated); `probe` is a new registered format. [Probes over external modems and IP](sounding.md#probes-over-external-modems-and-ip).
- **Signum instances over a LAN, WAN or VPN, as part of the mesh** (owner, 2026-12-27): a TCP link is of class `lan`
  (private, loopback, link-local and ULA addresses, `.local`/`.lan`/`.home.arpa` names, or marked: address book kind
  `lan` or `class=lan|internet`, `--tcp-listen lan` or `,class=`) or `internet`. The router counts LAN links as
  mesh links like RF (they may join two parts of the mesh; every class); the public internet stays an accelerator
  only. Node records say the LAN addresses (`r.l`, set from the listeners; `--tcp-lan` for NAT/VPN), and a station
  with the far station's key stored connects from them without an address-book line. Designated port 7390
  (`--tcp-port`), the next free one when another Signum on the machine has it. A station whose best way to a
  neighbour is a LAN link syncs with it by itself (`--lan-sync`), so N0AAA (packet) -> N0BBB-1 -(LAN)- N0BBB-2 ->
  N0CCC (HF) delivers with the receipt back, routed from the map entries alone. The node details in the Network tab
  show the LAN addresses and each link's class. Additive: no flavor change; an older build reads a `lan` link as not
  RF. [Signum instances over a LAN, WAN or VPN](transports.md#signum-instances-over-a-lan-wan-or-vpn),
  [Routing](routing.md#lan-links-are-part-of-the-mesh).
- **Encryption over every modem** (owner, 2026-12-27): the switch now protects links over the external modems (VARA,
  XARA, ARDOP, KISS, Dire Wolf AGW, SCS): `--encryption on` uses the modem's own encryption on wrol-xara (switched on
  and required, not stacked) and **Signum's payload encryption** on every other (the same keys, trust, pre-shared keys,
  post-quantum hybrid and compression as the link encryption, run over the modem's byte stream); `verify` checks the
  other Signum's key there (data in clear, `--sign on` tags every record); `otp` refuses those links. Never clear
  text: a link that cannot be protected is ended and both stations say why, also a station with the switch off. Sync,
  chat and the keyboard link alike; signum-comms takes `--encryption verify|on` (with `--encryption-ack NOT-AMATEUR`).
  The status says which kind (`protection`: `payload`, `native`, `link`, `internet`, ...), and so do the panels, the
  Crypto lamps and the readiness check. With the switch off the stream is unchanged. New wire format `payload` v1.
  [Over every modem](encryption.md#over-every-modem-native-or-payload).
- **A loopback for every external modem** (owner, 2026-12-27): `signum-loopback MODEM` with MODEM one of
  `xara-licensed`, `xara-unlicensed` (also `unlicensed`), `xara-fm`, `wrol-xara`, `mercury`, `data2g-hf`, `data2g-fm`,
  `aether-hf`, `aether-fm`, `ionhf`, `vardefm`, `ardop`, `modem73`, `1200-direwolf`, `9600-direwolf`, `agw-direwolf`
  (one command, `signum-loopback MODEM`, above). Each starts two
  copies of that modem joined by the ALSA loopback and two Signum stations on them, says what is missing and where to
  get it if the modem is not installed, and keeps its files in its own folder. All 16 were run with a small sync on
  the build VM. [Getting started](getting-started.md#1b-the-same-with-another-modem-signum-loopback-modem).
- **Chat over every transport** (owner, 2026-12-27: Call & chat on the Dire Wolf 1200 loopback went out on Signum's
  own modem): a chat call is chosen exactly as a sync's (address book, measured links, fallback), so it goes over the
  external modem (VARA-protocol modems, ardopcf, KISS, Dire Wolf AGW, SCS PACTOR) or TCP when that is the way to the
  station, and over Signum's own modem only when that is (unchanged on the air). Incoming chats are answered on every
  transport (`--chat-listen`). A chat and a sync share one link of any transport. The Chat tab says which way the chat
  went ("via ..."; the chat state gains `via` and `last_via`). Tested on the loopback over Dire Wolf (KISS and AGW),
  ardopcf, XARA and TCP. [Transports](transports.md#which-transport-is-used), [Chat](chat.md).
- **`--use-modem auto|own|vara|ardop|kiss|agw|scs|tcp[:WHERE]`** (owner, 2026-12-27): forces the modem every outgoing
  chat and sync link uses (settings file `use-modem`; the Configure tab's **Modem for chat and sync**, applied at once;
  WebSocket `transport_use_modem`). Answering is not restricted. The front panel shows the forced modem while no link is up (`modem_panel`
  gains `forced`, `use_modem`, `use_modem_why`). `signum-loopback MODEM` sets it for that modem, so a
  signum-all station on a loopback never calls on its own modem. [Forcing a modem](transports.md#forcing-a-modem---use-modem).

- **The keyboard link over every transport**: Link Control's Connect (and the GUI terminal's `C CALL`, the WebSocket
  `connect`) goes the way a chat or a sync would, so on a loopback or with an external modem the two operators type to
  each other over that modem; Signum's own `C` is unchanged when the way is its own modem. Signum to Signum (a marker
  at the start of the stream, versioned for a later encryption layer). The `link` event gains `via`.
  [The keyboard link over the transports](transports.md#the-keyboard-link-over-the-transports), with a list of what
  does not work over an external modem yet (probes and payload encryption, then missing, came later in this release).

- **Areas and the backbone** (OSPF's area 0 idea; owner, 2026-12-27): a station may name an area (`--area ROCKY`,
  settings file `area`, the Network tab's **Area**, `node_area`) and be a backbone node (`--backbone on`, typically an
  HF hub). A record with an area (`ar`, and `bb` on a backbone node) floods only within its area, and a backbone node's
  among the backbone nodes too, so a leaf holds no detailed records of other areas. The one list that crosses every
  area is the **active list**: each backbone node publishes a small signed area summary (call, last seen, labels;
  about 20 bytes a station; the new registered format `area`, file `SGNS`), flooded to every station that uses areas
  and aged out 3 days after its backbone node goes quiet. A leaf routes a bundle for another area to the nearest
  reachable backbone node of its own area, the backbone routes it on backbone records to the destination area's
  backbone node, and that area's records take it on; the receipt returns the same way. One backbone node per area
  works fully (two or more are only recommended, an informational note says when there is one). Labels held in
  other areas (`@HQ`) are carried in the active list and stay findable everywhere. LAN links count as mesh at every
  level; the internet stays an accelerator. With no area set nothing changes (records and summaries byte for byte
  as before). The Network tab shows each node's area, this station's area and backbone setting, and the active
  list; `node_list` gains `areas`. Additive: no flavor change. [Areas and the backbone](routing.md#areas-and-the-backbone),
  [Areas and the active list](nodes.md#areas-and-the-active-list).

- **The watch plan in node records** (owner, 2026-12-27): a station's record (the map entry) says which modems or
  transports and frequencies it uses at what UTC times of day, and whether it answers calls there (body key `w`, at
  most 32 entries, about 2 KB when full). It is built from the active schedule (where the station sits, from each
  qsy/listen/sound entry until the next), the external modems on a radio (frequency 0: Signum does not know the
  modem radio's frequency) and what the operator declares: `--watch "vara-fm 145050 00:00-24:00 daily"`
  (repeatable, settings file too), the Network tab's **This station → Watch**, or the new request `node_watch`.
  Shown in each station's details on the Network tab, beside a station's labels on the map (what it listens on
  now), and in `node_list` (`watch` per node and for this station). Older stations keep and pass the field on
  unchanged; the router does not use it yet.
  [The watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day).

- **Format versions and the network flavor** (owner, 2026-12-27): groundwork for stations of different releases
  to work together. Every on-the-wire and synced format (node records, aliases, bundles, receipts, forms, mail,
  bulletins, schedules, channel charts, the sync, chat, KISS and TCP handshakes, soundings, connectivity probes, payload encryption, area summaries, the web API; 35 in
  all) is in one registry (`src/util/flavors.hpp`) with the version this build writes and the oldest it reads;
  the build fails if a format's constant and the registry differ. Stations carry a **network flavor**, `alpha-1`:
  in their node record (`fl`), the sync and chat HELLO and the API's hello (`flavor`, `compat`). During the alpha,
  stations of different flavors refuse each other and say which side to update ("N0XYZ runs alpha-2, this
  station alpha-1: update this station"): a refused record is listed on the Network tab and in `node_list`
  (`other_flavor`), and that station is not routed to. Records and HELLOs from earlier builds name no flavor and
  count as `alpha-1`, so nothing changes with them; hf-sync and hf-chat are never refused for it. A newer format
  byte (node record, alias, bundle) is refused with the same kind of reason. Channel charts relayed for other
  stations now pass on as their bytes came (unknown keys kept). Test knobs `SIGNUM_TEST_FLAVOR`,
  `SIGNUM_TEST_FORMATS`. The policy after the first release (accept N-1, translate, degrade) is a documented stub.
  [Compatibility](compatibility.md).

- **Signing and encryption in every release package, OFF until switched on** (owner, 2026-12-27): all three packages
  (and the Windows zip) are now built `--enable-encryption`, and do nothing new out of the box: with the switch off
  nothing on the air is signed or encrypted and nothing arriving is checked for a signature, exactly as the unsigned
  packages before. **One switch** turns it on: `--encryption off|signing|verify|on|otp` (settings file `encryption`,
  console `CRYPTO OFF|SIGNING|VERIFY|ON|OTP`, the Configure tab's Encryption card, which says "Available, but OFF");
  `signing` is its own level (records, bundles, bulletins and soundings signed and checked, links untouched); encryption
  still asks for `NOT-AMATEUR`. signum-comms takes `off|signing` and carries the keys, rosters and readiness check.
  [Signing](signing.md#the-switch).
- **OpenSSL 3.5 linked into the release packages** (statically, built in the release workflow from the pinned
  tarball): post-quantum (X25519 + ML-KEM-768) works on every distribution, Debian 12 and Ubuntu 22.04 included, and
  no package depends on the system's libssl. `signum --version` has a third line naming the OpenSSL and post-quantum,
  and the GUI's About and `hello` carry them. A release is rebuilt when OpenSSL publishes a security fix.
  `./configure --with-openssl=DIR` does the same for a build of your own. [Installing](install.md#release-packages).
- **Keys before the bad day** ([recipe](encryption-keys.md#before-the-bad-day)): pre-approve a key whose fingerprint
  you compared, at import (`CRYPTO IMPORT FILE PATH VERIFIED [FP]`, the Import card's tick, the API's `verified`);
  **rosters**: many stations' keys in one versioned, printable file, optionally signed by an HQ signer key, so that
  trusting one key pre-approves the whole roster (`CRYPTO ROSTER ...`, `CRYPTO SIGNER ...`, the Rosters card;
  export of this station's verified stations as a roster); the **readiness check** (`CRYPTO CHECK`, `signum
  --crypto-check`, the Readiness card, API op `check`): green / amber / red for the build, post-quantum, the switch,
  the keys, their permissions, the backup, the rosters and every known station (stored keys, rosters, the address
  book, the map's advertised keys), with what a link would do if encryption were switched on now and what to do.

Fixed:
- **No build warnings on GCC 16** (mother's Arch): misleading indentation in the GQTor and P3 code, unused variables
  and a function, a date buffer and a memset GCC could not prove safe. No behaviour change.
- **Beacon ages in the GUI follow the station's clock**, not the browser's: a browser whose clock was off showed hours
  for a beacon heard a minute before.
- **signum-loopback skips a modem copy too old for it**: it takes the first copy in PATH whose `--help` has the options
  it uses (modem73: `--audio-backend`, `--frame-auto`), and names the old one if none fits; an old `/usr/local/bin/modem73`
  ahead of `~/.local/bin` had started and only printed its usage.
- **Encryption switched on with no key pair makes one** (owner, 2026-12-28): `--encryption on` or `verify` (start,
  GUI, console, API; signum-all and signum-comms) at a station with no key pair and no pre-shared key now makes the
  key pair instead of refusing every link.
- **The Registered lamp only on VARA and XARA**: Mercury, Data2G, Aether and the other VARA-protocol modems say
  `REGISTERED <call>` only to acknowledge `MYCALL`, so their panels lit a lamp that meant nothing; it is not shown for them.
- **A key stored over an external modem now shows in Known stations at once** (owner: "the key is not there for me to
  verify"): the payload encryption stored the other station's key but did not tell the GUI, so the Configure tab kept
  the old list until the page was reloaded.
- **A Disconnect button on the panel of every external modem** (owner: "there's no way to shut down the link"): one press
  ends the link in order, a second press while its lamp is lit cuts it at once, as on Signum's own panel. API `link_end`.
- **A sync call over TCP refused at once no longer wedges the station** (found by the multi-destination live test): a
  call to a station that was gone (connection refused on the spot) could end before the station looked, the end went
  unnoticed and the station then refused every later call and every incoming link as busy, until restarted.
- **A chat refused at its start now says why at both ends** (found while testing the network flavor): the refusing end
  logs the reason and sends it to the other side (an ERROR frame), and the caller reads what arrived with the link's end
  instead of dropping it, so a chat to a station on another flavor, an older protocol or the wrong call ends with the
  reason in both logs and on the Chat tab instead of a bare hang-up.

Changed:
- `signum-loopback --crypto aes|pqc|verify|signing` now works with every modem (it was wrol-xara's only): it switches
  on Signum's encryption at both stations (`--encryption on` and the NOT-AMATEUR acknowledgement for aes and pqc, plus
  `--encryption-pq on` for pqc), and refuses with the reason when the binary has no encryption built in.
- **An encryption build of your own with `encryption = off` (or no line) no longer signs.** Before 3.0.0-pre5 such a
  build signed everything whatever the setting; now off is off for everything. Write `encryption = signing` to keep
  signing without link protection. `--unsigned refuse` and `--sound-sign on` are kept with the switch off and act once
  signing is on. A mail gateway's verified-sender rule and an rf-ip listener's preamble follow the switch at the next
  start; everything else at once.
- The loopback GUIs open on their modem's panel (owner: `-1200-direwolf` showed Signum's own panel), through
  `--use-modem` (above); `--front-panel`, added for this earlier in this release, is gone. The panel picked on the
  selector is now kept per set of modems, so a pick made on one loopback no longer follows the browser to another on the
  same port.
- Docs: chat is stated as a direct link between two stations; it is not carried over store-and-forward paths (a
  message is). Chat across store-and-forward links may be considered later ([Chat](chat.md)).

## 3.0.0-pre4 (pre-release, 2026-12-27)

Added:
- **The front panel for other modems** (owner, 2026-12-27): with an external modem (VARA protocol, ardopcf, KISS,
  Dire Wolf AGW, SCS PACTOR, the internet) the GUI's panel is rebuilt once per modem with the lamps that modem honestly
  reports, plus the seven-segment throughput windows every modem gets from Signum's own link counters. It shows the
  modem carrying the link (`signum-all` switches to it and back), else the one picked on the panel. `signum-comms`
  shows its panel again (dark, with a hint, when no modem is set up). New WebSocket stream and request `modem_panel`
  (src/web/README.md). [The panel for other modems](gui.md#the-panel-for-other-modems). Checked live during syncs on
  the loopback over XARA HF and FM, wrol-xara with AES, ardopcf, Dire Wolf as a KISS TNC, Dire Wolf through AGW and
  SCS host mode (Signum's own SCS emulation).
- **External modems as transports for the comms software**, each tested over an ALSA audio loopback (no radio):
  XARA 0.1.2 HF and FM, Mercury 1.9.29, Data2G 1.0.0 HF and FM, Aether HF and FM 0.3.0-beta.30, Ion HF
  0.1.0-beta.1, VardeFM 0.3.3 (all through `--vara-modem`), ardopcf 1.0.4.1.3 (`--ardop-modem`), modem73 2.5.0 and
  Dire Wolf 1.7 as a KISS TNC (`--kiss-modem`). Numbers and set-up: [Transports](transports.md).
- `--vara-modem` identifies the modem by its `VERSION` reply (`modem=auto`, the new default) and applies its quirks
  from a table; the status gains `known_as`. FreeDATA is recognised and never called.
- `--ardop-modem [HOST:]PORT[,bw=][,call=][,window=]`: Signum as a client of ardopcf (address-book kind `ardop`).
- `--kiss-modem [HOST:]PORT|SERIAL[,...]`: any KISS modem or TNC, with Signum's own selective-repeat link (protocol SK
  version 1, AX.25 UI frames; both ends Signum); `enter=kantronics|kantronics-old` puts a Kantronics TNC into KISS and
  back (untested with real hardware). Address-book kind `kiss`.
- **wrol-xara's own encryption, driven through its host port** (in every package): Signum recognises wrol-xara
  (`WROL`), sets its mode (`crypto=off|aes|pqc` on `--vara-modem` or per station in the address book), holds a link
  until the modem reports it encrypted, and with `require_crypto` ends a link the modem has not encrypted before any
  sync data. State, SAS and fingerprints in the transport status, the sync's `via`, the GUI's Sync tab and Crypto
  lamps, the log, `--on-event` and MQTT (`modem-crypto`); the `transport_modem_crypto` request verifies a key or
  accepts a changed one. Turning it on needs `--modem-encryption-ack NOT-AMATEUR`. Tested on the loopback (AES and
  PQC on HF, AES on FM, a changed key, plain XARA unaffected). AES costs only its handshake (16-23 s a link):
  first sync on HF 193 s against 181 s with it off.

Changed:
- The GUI's tuning bar is gone (owner: it never visibly did anything); the Offset Hz readout shows the offset, and
  the Peer lamps take its place. The TUI keeps its tuning row.
- `--vara-modem`: the window of bytes handed to the modem ahead of the far end's acknowledgement grows with the
  modem's reported transmit rate (15 s of it, 4096 to 32768 bytes) on XARA, wrol-xara and modems answering in VARA's
  words; a fixed 4096 bytes let the modem's queue run dry mid-turn, after which XARA lost about a minute at level 1.
  XARA on the loopback: HF first sync 179 s (was 258 s), FM 99 s (was 152 s). `window=N` still sets it exactly.
- README reorganised: the three packages, then the modems, then the comms software and the modems it works with.

Fixed:
- `SIGNUM_SCS_TRACE` registered in the knob list.

## 3.0.0-pre3 (pre-release, 2026-12-25)

### Added
- **A Windows build of `signum-comms`** (a `.zip`, no modems; [Installing: Windows](install.md#windows-signum-comms-only)).
  Native MinGW-w64, one static `signum-comms.exe`, built and smoke-tested (it is started, answers its WebSocket hello
  and syncs files between two copies) by the release workflow on a Windows machine; not yet tried by a person on a
  Windows desktop. The operating system's calls (sockets, files, processes, signals) go through one layer,
  `src/os_compat.hpp`, which is a set of `using` lines on Linux, so the Linux builds are unchanged.
  - **Windows file names in the sync** ([File sync](sync.md#windows-file-names)): names Windows cannot hold are
    translated on the disk only and back on reading (`%XX` for `< > : " / \ | ? *` and control characters, `%25` for `%`,
    reserved device names and trailing dots or spaces escaped); two names that differ only in case get a second disk
    name `name (2).ext`, recorded in the state folder and reported every time; long paths work; a file another
    program holds open is retried at the next sync and reported.
  - Why no modems: PACTOR-1/2/3's fixed ARQ cycle needs audio and turnaround timing that ordinary Windows does not
    guarantee, so a Windows P1/P2/P3 modem that stays reliably compatible with real SCS modems is very unlikely ever
    to exist. GQTor sets its own, more forgiving timing, so a Windows GQTor modem is plausible in the future.
  - Settings in `%APPDATA%\signum`, state in `%LOCALAPPDATA%\signum`.
- **Sync over an external SCS PACTOR modem** ([Transports](transports.md#an-external-scs-modem-pactor)), in the
  `all` and `comms` packages: `--scs-modem PORT[,SPEED][,FRAME][,FLOW][,call=..][,level=..][,init=FILE]` (also
  `scs-modem` in the settings file and the Configure tab) drives a PTC-II, PTC-IIex, PTC-IIusb, PTC-IIIusb or P4dragon
  on a real serial port, Linux (`/dev/ttyUSB0`, `/dev/serial/by-id/...`, termios) or Windows (`COM3`, `\\.\COM10`,
  the Win32 comm API), with the speed, data bits, parity, stop bits, flow control and DTR/RTS given. Signum is the
  modem's host, as Pat is: terminal-mode set-up (`MYcall`, `PTCH`, `CMsg 0`, `MYLevel`, an init file), then CRC host
  mode (`JHOST4`) with calls, incoming calls, break-in (`%I`) when the reply waits in our modem, back-pressure from the modem's `L` answer, an orderly end only after the
  last frame was acknowledged, the PACTOR level from the status block, and every error in the transport state. Address
  book kind `pactor`. Tested over ptys: between two Signum modems, both ways; with the emulated reference firmware
  answering a call and calling one. Signum gives the modem no link data while its status block still says level 1
  in the first 10 s of a link (the P1 set-up of a P2/P3 link): an SCS modem codes the bytes it takes then the P1 way
  (a literal 0x1D, no run-length coding) but sends them in P2/P3 packets, where every receiver, an SCS modem's own
  included, reads a 1D as the start of a run, so binary data was garbled (the emulated firmware calling a Signum
  modem, and calling a second emulated firmware, alike). **Not yet with real SCS hardware, a radio, or on Windows** (the
  Windows serial code compiles). `SIGNUM_SCS_TRACE=1` logs the host-mode exchange.

### Fixed
- **The Key, Secure and Verified lamps lit again on unencrypted links** (fixed once on 12-22). Since pre2 turns
  plaintext compression on between two Signums, a link with only compression agreed reported its state as `secure`,
  so the GUI and TUI showed it as encrypted. With encryption, verify and the one-time pad all off, a link is now always
  reported `plain` (compression still shows as agreed), and a failed compression exchange no longer marks the Key lamp
  red. A test now checks it.
- **P3: every long packet from an SCS modem was refused after the switch from short packets** (fix 303; a
  regression of fix 301 in 3.0.0-pre2). The first long packet after our R carries a counter that is neither the last
  nor the next (short 2, then long 1, 2, 3, ...), which fix 301 took for a false decode: on a clean channel the
  emulated firmware's long packets all failed, the link stepped down from SL6 and delivered nothing more. The counter
  check now waits while a switch of packet length is pending.
- **P3 callee after a CS4 (100 Bd) set-up: the caller sent its set-up packet 5 to 15 times before it took our
  P3-accept** (fix 304, `P1_SU_CENTRE`). We timed the reply from the first position whose CRC passed; over a
  100 Bd packet that is ~2.5 ms earlier than over a 200 Bd one, outside an SCS modem's window (emulated firmware:
  6-19 s lost per call). A 100 Bd set-up packet is now timed from the centre of its CRC-good span, as a 200 Bd one.

### Changed
- **GQTor: each window-timing shift is checked before it is made** (`GQTOR_TC_VERIFY`, on;
  [GQTor](gqtor.md)). The delay-profile estimate misread high-S/N single paths (sidelobes read as a 4-6 ms spread)
  and moved the receive window by up to 20 samples on a clean channel, which lowered the S/N reading, dropped the
  link several rungs, or lost a burst. A shift is now refused when the moved window clearly explains less of the pilot
  power. Simulator, 96 paired links: +1.6 % overall (9 better, 1 worse), clean 25 dB +4.4 %; nothing slower on NVIS,
  noisy urban, residential or flutter. Receiver only.
- **Three packages instead of two** ([Installing: Three packages](install.md#three-packages)), one code base, chosen at
  configure time with `--profile=modem|all|comms` (`--disable-network` is the old spelling of `--profile=modem`):
  - **`signum-modem`**: the HF modems only (PACTOR-1/2/3, GQTor), the browser GUI, terminal and LCD front panels, rig
    control and the host interfaces. No chat and no file sync any more (the old `signum-modem` kept them), no network.
  - **`signum-all`**: everything, exactly what the package `signum` was. `signum-all` provides `signum`.
  - **`signum-comms`** (new): everything except the HF modems: chat, file sync, messages, mail, forms, post offices,
    routing, gateways, the scheduler and training mode over the internet, Dire Wolf packet and an external VARA modem.
    No PACTOR, no GQTor, no soundings or ALE, no sound card (it links neither ALSA nor Opus), no real-time priority,
    no front panels. Its own program entry (`src/comms_main.cpp`, `src/comms_core.hpp`) runs the same front ends with
    no audio loop.
- Each `.deb` conflicts with and replaces the other two and the old `signum`, so an upgrade from `signum` works and only
  one of the three is ever installed. All three are built unsigned, as before. `signum --version` names the profile;
  the GUI's `hello.build` gained `modem` and `profile`, and the GUI hides what the build lacks (a comms build hides the
  Status, Terminal and Soundings tabs and the modem's Configure cards; a modem build hides Chat and Sync too).
- The release workflow builds and smoke-tests all three per architecture, including swapping between them and an upgrade
  from the old package name.
- **GQTor: DFT-spread OFDM on SL5, SL6, SL7, SL7b and the short ACK** (`GQTOR_DFTS`, on;
  [GQTor](gqtor.md#dft-spread-ofdm-on-the-bpsk-and-qpsk-rungs-2026-12-2425-simulator-gqtor_dfts-on)). Each data
  row's values are DFT-precoded onto its carriers, so the row has far lower peaks and the clipping that keeps the
  average power up costs far less distortion; the receiver equalises per carrier and transforms back. Same band,
  block length and codes. Simulator: single blocks at equal peak power need 0.35-1.1 dB less on SL5-SL7 and
  1.8-2.65 dB less on SL7b, white noise and fading alike; whole links +29 % at clean 8 dB PEP, +95 % at 4 dB,
  +7 to +20 % on residential, NVIS, rural 12 dB and flutter 8 dB, +21 % through the bench radio model; nothing
  robustly slower. Not used on the QAM rungs (they lose under fading). **A waveform change, not negotiated:**
  GQTor is alpha, so SL5-SL7b and the short ACK of a 3.0.0-pre2 station and a later one no longer interoperate
  (the M-FSK floor and SL8 up still do); upgrade both ends. `GQTOR_DFTS=0` (both ends) restores plain OFDM,
  identical to 3.0.0-pre2. Not yet on the air.

## 3.0.0-pre2 (pre-release, 2026-12-24)

### Added
- **Per-file expiry** ([Bundles: Expiry](bundles.md#expiry)): say when a file or message stops being worth sending.
  `expire=` (a duration such as `23h` or `1d12h`, a UTC date/time such as `2026-12-31T18:00Z`, or `never`) and
  `renew=` (replaced every N: each copy expires after N less a day, and the next one, whatever its name, supersedes
  it) on `.signum-priority` pattern lines (`to/@ALL-CLUB/bulletin-* = 5 renew=7d`), `expire =` / `renew =` in
  `.signum-dest`, an **Expires** field in the Messages tab (by priority, after…, at…, never), and `expire` in the API
  (`bundle_send`, `msg_send`, `msg_preview`; `bundle_send`'s `ttl` takes -1 for never). Stamped into the bundle at
  the source: relays need no rules. `never` keeps a bundle until it is delivered or cancelled. A date already past
  is refused, with the reason in the status file or the Messages tab.
- **Too late to matter: dropped early.** When the router expects a bundle to arrive after it expires, it is not sent
  (no airtime) and the sender is told "would arrive too late", at the source or by a receipt (status `late`) from the
  station further on that dropped it; the Messages tab warns before sending. `"late_drop": false` in the bundle
  `config.json` turns it off.
- **Expiry and age shown**: each status file names a bundle's expiry; the Sync tab's Messages and outbox list and
  a sent message show its age and when it expires (or never).
- **`prune = 30d`** in a folder's `.signum-sync` ([Sync: Pruning old files](sync.md#pruning-old-files)): a plain shared
  folder's files older than that are deleted at both ends (every 10 minutes and before each sync), each deletion
  listed in `.signum-prune.signum-status` and told in the Sync tab's log.
- **Format:** `never` is format 2's largest lifetime value (2^40 s, 6 bytes); a 3.0.0-pre1 station reads it as
  34,800 years, and pre1's bundles are read as before. No other change on the air.
- The bulletin example's outbox mode now gives its bulletins `--expire` too (the `.signum-priority` line it adds).

### Fixed
- **GQTor behind a radio's AGC under static with powerline lines lost a third to a half of its throughput**
  (simulator). The steady-line canceller learned nothing (its "quiet audio" test was on power, which an AGC
  levels), fitted one amplitude to a buffer whose gain moved, and behind a slow AGC the burst-end test fired on
  pumped noise and whole bursts were passed over. Three changes, on by default (`GQTOR_LC_QSHAPE`, `GQTOR_LC_GAIN`,
  `GQTOR_BC_MED`; 0 = as before): urban crash static 15 / 20 dB behind a slow AGC 4,825 / 6,254 -> 9,188 / 12,016
  characters a minute (10 seeds), no AGC 8,864 / 11,084 -> 9,692 / 12,562. docs/md/gqtor.md, "Static behind a
  radio's AGC".
- **Crash at link-up:** the PACTOR-2 monitor could read audio from before the start of its buffer in a link's
  first seconds (station died in 3 of about 130 simulated links); it now reads silence there.
- **GQTor: a burst's transmit level followed its single highest sample again** (since the chirp was raised to the
  frame's peak on 2026-12-07). The fast rungs (SL10 to SL14) sent 1.1 to 1.5 dB less average power than they could
  at the same peak, and up to 3 dB less in an unlucky burst; SL5 and SL6 0.9 dB and up to 3.9 dB. A link at a rung
  the average level holds lost most of the blocks of its weak bursts. Fixed (`GQTOR_TXLVL`, on; transmit side only,
  the peak and the chirp's level unchanged). Simulator: 85 paired 150 s links +11.0 % (31 better / 18 worse / 36 identical): clean 23 to 29 dB +21 to +43 %, clean 8 dB +56 %, the fading channels unchanged; noisy urban 18 dB -6.0 % over 20 pairs, not significant, and identical with the rung pinned.
- **GQTor selective repeat was off for most one-way transfers.** A receiver whose
  own rung is SL12 to SL14, or slower than the sender's, answered with the short ACK, which has no room for the
  report: one lost block threw away every block after it. Such a reply is now the full frame (`GQTOR_SACK_FULL`,
  on). (`GQTOR_SACK_N=1` lists every range held, not the first alone: measured neutral, off.)
- **GQTor: the caller keyed over the callee's first burst after every direct call.** Carrier sense by band contrast
  took its quiet level from the lowest tenth of its history; after the 5 s M-FSK ANSWER that tenth was the callee's
  OFDM burst itself, which then read as noise. The first data went out about 10 s late on every direct-call link
  (`GQTOR_CS_LO`, on: the quiet level from the quiet chunks). And queued text is no longer keyed while a look at the
  peer's burst is in flight (`GQTOR_KICK_DEC`, on). Simulator numbers under Changed.
- **GQTor: a 6-byte write past a buffer in every M-FSK CALL and ANSWER** (the unused full-format frame was built
  into the compact frame's 16 bytes), found with a bounds-checked build; no effect seen on 64-bit Linux.
- **GQTor M-FSK floor: a fade inside the sender's burst made the receiver reply on top of it.** An empty block
  slot looked like the end of the burst; the receiver now waits out the whole burst (`GQTOR_MF_FADE_HOLD`, on).
  Simulator: collisions 18 → 0 over 26 paired links; NVIS -6 dB 338 → 441 characters a minute.
- **GQTor with long codewords (`GQTOR_LONGCW`, off by default) skipped no hopeless decodes:** the pilot-coherence
  gate read the wrong codeword count (2.4x the decoding work).

- **P3: duplicated text after a step down** (fix 297), and **a lost packet when a damaged one passed its CRC by
  chance** (fix 301).
- **P1 set-up deadlock:** a caller that missed our answer and called again used up our set-up looks, so its set-up
  packets went unheard for about 90 s (fix 299); also memory ARQ on set-up packets (298), a timing check on the
  caller's side (300) and a refusal of impossible set-up packets (302). Simulator: links that never connected 14 of
  144 → 0. P3 set-up greeting combined over repeats (295).

### Changed
- **GQTor: about a third less CPU on blocks that fail** (`GQTOR_CE2_SKIP`, on): with the fitted channel estimate
  the old interpolation retry is tried only under static or fast flutter. Same blocks decoded; 53 of 54 simulated
  links identical.
- **Signum's compression between two Signums is in every build**, the release packages (`signum`,
  `signum-modem`) included: before, only a build made with `./configure --enable-encryption` had it, so the
  packages sent PACTOR's compression only. A plain P2/P3 link between two Signums now compresses its text
  (zstd with an English dictionary, `--plaintext-compression`, default on; the settings key, `CRYPTO STATUS`,
  `CRYPTO PLAINCOMPRESS ON|OFF`, the GUI's Compression card, the API's station setting `compress_plain`), and any other
  station still gets plain text. The wire format is unchanged: a build without encryption, an encryption build
  and 3.0.0-pre1 compress between them. A build without encryption still has no encryption code at all.
  **zstd (libzstd, 1.4 or later) is now needed by every build** (`libzstd-dev`, Fedora `libzstd-devel`, Arch
  `zstd`; the packages depend on `libzstd1`).
- **Measured receiver gains turned on by default** (owner, 2026-12-24; each switch `=0` for the old behaviour):
  - GQTor channel estimate fitted to the block (`GQTOR_CE2=1`): +0.7 to 1.3 dB a block on CCIR moderate/poor
    fading, never worse; simulated links +3 to 6 % on everyday channels, polar flutter +28 to 34 %. Its S/N report
    under flutter (`GQTOR_CE2_SNR`): flutter 12 dB +10.7 %.
  - (GQTor decision-aided channel estimation on a failed block, `GQTOR_TCE=2`, was turned on with these and then
    off again the same day: +0.2 to 0.5 dB a block, but no gain on links, and the time it spends on windows that
    hold no block delayed a QRT's acknowledgement past the sender's wait on a clean channel, so the QRT went twice.)
  - PACTOR-3 Viterbi-fed second detection (`P3_VFB=2`): +2.5 % over 32 paired links; receive side only.
    It runs only where the packet's header is there (`P3_VFB_HDR`, 0.4): without that gate it doubled the chance
    frame-check passes on noise alone (counted with the check cut to 8 bits, 6,000 noise windows: 195 → 417; with
    the gate 195).
  - GQTor burst length: a burst with 75 % of its frames through still counts as clean (`GQTOR_BURST_TOL=0.25`):
    +2 to 3 % with the radio model, neutral elsewhere.
- **P2 and P3 receivers blank static crashes by default** (`P3_BLANK`, `P3_CS_BLANK`, `P2_BLANK`
  = `soft`). Before, the PACTOR-3 data packets were cleaned only when asked for, and the control signals and every
  PACTOR-2 look never. Simulator, 55 paired PACTOR-3 links: NVIS static at 12 dB went from 45 to 2,546 characters a
  minute, noisy urban 12 dB from 977 to 2,994; channels without static identical. Receive side only; about 15 % more
  modem CPU while there is static. Set the variables to `0` for the old behaviour.
- **GQTor probes repeat at full length only when that pays** (`GQTOR_PROBE_STRICT`, on): a probe that held half its
  blocks used to be repeated at the faster rung and then pulled the advice down two rungs. 36 short links +2.2 %.
- **GQTor memory ARQ now works** (`GQTOR_CHASE2`, on): a resent block carries a changed header, so the old memory
  almost never matched its stored copies; copies are now turned to the new header before they are summed. Block
  level +2.7 to +4.2 dB on a resend; simulated links NVIS 10 dB +6.7 %, noisy urban 18 dB +5.9 %, residential
  8 dB +2.5 %, others the same. See [GQTor](gqtor.md), "Memory ARQ".
- **GQTor under fast flutter:** the common-phase slope is taken out only on blocks whose pilots agree
  (`GQTOR_CPE_C=0.7`, receive side only; `=0` as before). Simulator: polar flutter +3 to +5 %, every other channel
  the same link byte for byte.
- **P3 throughput: answers after long packets read at the predicted time** (fix 296): +15-55 % near a level change
  on fading and noisy channels (simulator). P1-P3 changes are receive side only; see
  [modes](modes.md), "Receiver fixes for P1, P2 and P3".
- **GQTor: the first 200 characters of a paste print at once** (`GQTOR_DEFL_FIXED`, 200): 9 s sooner at MF3, 40 s
  at MF2.
- **GQTor builds each LDPC code once** (`GQTOR_CODE_WAIT`), and the encoder works on 64-bit words: identical codes,
  faster start and encoding.
- Details: [GQTor](gqtor.md), "The M-FSK floor, round two" (2026-12-23).
- **GQTor decodes with less CPU, with the same results** (aimed at the Raspberry Pi 4): the M-FSK spectrogram's FFT
  skips its zero padding (`GQTOR_FFT_PAD`), faster M-FSK slot energies and timing sums (`GQTOR_MFSK_FAST`), a
  faster GF(16) decoder (`GQTOR_NB_FAST`), and the OFDM carrier tables are kept between decodes (`GQTOR_TABCACHE`).
  Every decision is the same (recorded links replayed: 5,831 looks, none differ). Build VM: M-FSK floor receivers
  -19 to -35 %, OFDM ones up to -17 %. Pi 4: OFDM receivers -10 to -31 %; two idle stations listening for calls on
  heavy static 273/216 → 188/171 % of a core. Each switch `=0` restores the old code.
- **GQTor's near-miss second decode is on** (`GQTOR_CPE_FB=2`): a block that failed but came near is decoded again
  without the common-phase slope. Simulator: polar flutter +2 to +6 %, residential +2 %, clean and NVIS the same
  links. It costs 10-18 % decode CPU and is left out while the CPU health is not OK.
- **GQTor skips decodes that cannot succeed** (`GQTOR_MI_GATE=0.8`, `GQTOR_ACK_FIRST`, both on; `=0` turns each off). A
  codeword whose soft bits hold under 0.8 code rates of information and whose soft syndrome is under 0.05 is not sent
  to the LDPC decoder, and a station that is sending data tries the short ACK first while the peer's last burst was
  one. Simulator, 16 deterministic link cases x 6 seeds (plus 14 on the polar flutter and NVIS cases): the same
  throughput on 94 % of the seed runs, the others +-5 to 13 % in both directions (mean +0.03 %), no corrupted
  delivery, link CPU -22 % (gate), -15 % (ack first), -27 % (both).
- **GQTor's codeword feedback** (`GQTOR_CWFB=2`, off by default; +0.2 dB at SL8 on white noise only) is left out
  while the CPU health is not OK, like the near-miss second decode.
- **arm64 builds use -O3** (`./configure`'s default there; x86-64 stays at -O2): GQTor decode about -5 % on a Pi 4.
- **A computer short of CPU (CPU health not OK) caps the M-FSK floor's decoder at 40 iterations**
  (`GQTOR_LEAN_NBIT`; 100 otherwise): about -14 % decode CPU on a floor link, at most ~0.15 dB at the threshold, and
  only while the computer is falling behind. Details: [performance](performance.md), "GQTor on a Raspberry Pi 4".

## 3.0.0-pre1 (pre-release, 2026-12-22)

**A store-and-forward network on top of the modem: messages, mail, post offices, routing over every transport,
forms, the scheduler with soundings and ALE, the map, training mode, and two packages.** An overview, the use
cases and how far each part has been tested are in [What's new in 3.0](whats-new-3.md). **A pre-release:**
everything below is believed to work, but not every feature has been tested in every scenario yet (most of the
network features only between stations on one computer, not across a real network on the air).

### Added

- **`--no-gps-position`: the GPS position locked off** ([Positions](position.md#this-stations-position)). Command
  line only (no settings-file, GUI or API control; a restart changes it); default allows the GPS. Signum then never
  connects to gpsd, refuses `--gps` with it at start, ignores a settings file's `gps`, and refuses every run-time
  gpsd setting with the reason; the GPS lamp and the Soundings tab show it locked, the API carries `gps_locked`.
  Tested: a fake gpsd that must never see a connection, every route refused, the settings-file key ignored, the GUI.

- **Example: a station status round-up ([Example](example-status-roundup.md)).**
  `examples/status-roundup/status-roundup.py` sends a *Station status* form (`station-status.json`: power,
  water, comms, people OK, a note, with map colours) to a group label or a list of calls, collects the reports as
  they arrive, and writes a CSV and a one-line summary ("12 of 15 answered, 3 on generator"); `collect` only
  reports.

- **Example: a message auto-responder ([Example](example-auto-responder.md)).**
  `examples/auto-responder/auto-responder.py` answers messages by keyword (HELP, WX from a weather-station
  folder, PROP from the station's space-weather bulletin, PING), with per-sender and hourly rate limits, never
  answering itself, internet mail or an automatic message (no reply loops), and a log line per decision. The
  page explains the U.S. automatic-control rules (97.221).

- **Example: position reports from a GPS ([Example](example-position-reports.md)).**
  `examples/position-reports/position-reports.py` reads gpsd every N minutes and publishes the position rounded to
  grid4, grid6 or ll2-ll5, as a JSON file into a synced folder and/or as the station's own position
  (`position_set`), which HQ's map shows from the node record; `--fake LAT,LON[,STEP]` without a GPS.

- **Examples installed together:** every `examples/NAME/` directory is installed under
  `/usr/share/signum/examples/NAME/` (scripts executable).

- **Example: a weather station on periodic syncs ([Example](example-weather-station.md)).**
  `examples/weather-station/wx-station.py` (installed under `/usr/share/signum/examples/`) writes a small JSON
  weather reading into a synced folder every few minutes (a stand-in fed from the NWS and Open-Meteo; swap in real
  sensors), and a schedule entry syncs it to HQ every hour.

- **Example: a daily bulletin to a group label ([Example](example-bulletins.md)).** `examples/bulletins/bulletin.py`
  sends the day's bulletin (a text file, a folder of dated files, or NOAA SWPC's public text products) to every
  member of a group label such as `@ALL-CLUB`, at the bulk class: through the outbox (one file name, so a newer
  bulletin replaces the older one everywhere) or through the API with a 24 h lifetime.

- **Example: exercise traffic for drills ([Example](example-exercise.md)).** `examples/exercise/exercise.py` plays
  a scenario file's messages, files, form definitions, form reports and shared status files into the stations
  step by step (Enter, or `--auto MINUTES`), with real stations or a `signum-training` network started from the
  same file; `--reset` removes the generated files and each station's sync state and content cache for the others,
  so a replay really transfers again. Sample: EXERCISE SPRING STORM 27, a three-day blizzard in Elbert and
  Douglas Counties, Colorado (EOC, shelter, fire station, ARES field team), every item marked EXERCISE.

- **Example schedules ([Example](example-schedules.md)).** `examples/schedules/`: a daily NVIS net (40 m by day,
  80 m at night, net control and members), an hourly field-report window (the weather station's), and an ALE
  sounding plan with probes and an ALE sync; every transmitting entry unattended inside the 97.221(b) segments,
  each file checked with no error by `--rules us`.

- **Messages tab as a mail client:** attachments of received mail (and received files) can be viewed in a new
  tab or saved; **Archive** and **Trash** folders, Delete (to the Trash, which empties itself after 30 days),
  Restore, Delete for good (with the kept file), Empty Trash, and tick boxes for acting on many at once
  ([GUI](gui.md#messages-tab)). API: `msg_attachment`, `msg_move`, `msg_purge`, `msg_empty_trash`.

- **Build tiers: nothing signed or encrypted over the air by default ([Signing](signing.md)).** `./configure`
  alone (`--no-encryption`, the release packages) sends node records, aliases, bundles, mail, receipts, forms,
  post-office offers, space-weather bulletins and soundings **unsigned**, explicitly marked (record and alias kind
  bit 7, a bundle signature field of one zero byte, bulletin format 0x81, rf-ip preamble mode `R`), and takes signed
  and unsigned objects without checking any signature; key rotation, revocation, grants, controlled labels, the
  call-key proof and signed soundings need a signing build and are refused with a message saying so.
  `--enable-signing` restores today's signing and checking without encryption; `--enable-encryption` is as before
  and implies signing. Internet links stay Noise-encrypted and authenticated in every build, so OpenSSL is needed
  by every build. A signing build takes unsigned objects marked unverified, or refuses them with the new
  `--unsigned refuse` (`unsigned = refuse`); it never lets an unsigned record replace a key it pinned from a signed
  one. `signum --version` and the `hello` message (`"build":{...}`) say the tier.
- **Two packages ([Installing](install.md#three-packages)):** `signum`, the full suite, and `signum-modem`, the modem
  with chat and direct file sync only (`./configure --disable-network`: no bundles, records, routing, mail, forms,
  post offices, gateways, transports, scheduler, soundings, ALE or training; their tabs, options and API requests
  hidden or refused). Both are built unsigned; each `.deb` conflicts with and replaces the other.

- **Post offices ([Post offices](postoffice.md)):** an optional central mail host. A station offers the service in its
  signed record (for anyone who names it, or listed calls and `@labels`; retention, 30 days; a quota per user); a
  user names one or two offices in its own record, and mail is redirected only when both records agree. Mail for
  the user goes to its office and waits in its mailbox until the user's station syncs with the office, over any link
  (**Collect now**, or a scheduled sync). The sender sees two receipts, *held at HQ-1* and *delivered*; what is not
  collected in time is deleted and the sender told *undeliverable: not collected in 30 days*. A backup office gets a
  copy and the two keep each other current through ordinary sync; a user's station sends everything through its
  office (the smart host, on by default); with no word from the office in 24 h and a direct route, the sender routes
  directly (the fallback, on by default). Network tab → Post office and Offer one (with a mailbox view); API
  `po_status`, `po_set`, `po_mailboxes`, `po_collect`. On the wire: two record keys, two receipt statuses and one
  unsigned header byte (tag 9). Sealed (end-to-end) mail for commercial use is not built yet.

- **ALE** ([ALE](ale.md)): an ALE call picks the channel from where the other station's schedule puts it in the
  next half hour, ranked by both stations' charts, sends a narrow CALL there and, on the ACK, syncs; no answer,
  the next channel (`SCHED ALE CALLSIGN`, the Schedule tab's ALE card, `sched_ale_call`, a sync entry with
  `"ale": true`). A probe checks a path both ways without a link: PROBE, ACK (how it heard us), REPORT (how we
  heard it), and both stations keep both numbers (`SCHED PROBE`, schedule action `probe`, `sched_probe`). Four new
  frame types in the sounding waveform (CALL, PROBE, ACK, REPORT). Tested over the sound-card loopback only.
- **A state folder per station (`--state-dir DIR`, `state-dir` in the settings file; [Running Signum](running.md#two-signums-on-one-machine)).**
  Chat, sync, schedules, the channel chart, positions, the station log, the transports' state and the node key
  live under one folder per station, so one account can run two Signums at once. Signum holds its folder while it
  runs; a second one finding it taken logs a warning and keeps its scheduler off instead of running the other
  station's schedule. `signum-loopback` gives each of its stations its own.
- **VARA modem transport tested with a real modem ([Transports](transports.md#vara-protocol-modems)).** Two XARA
  modems over the ALSA loopback: first and delta syncs identical, up to 7050 bps with XARA's licensed speeds.
  Only XARA has been tested, not VARA itself (it runs only on Windows, and no Windows machine was available); it
  is believed to work fine.

- **Modem only ([Modem only](modem-only.md)):** one switch (`--modem-only`, `modem-only = on`, or the Configure
  tab) that makes Signum nothing but a modem: no soundings, scheduler, chat or sync listening, network, gateways or
  updates; the GUI shows only Status, Configure, Terminal and Log, and the API refuses the rest. Off by default;
  switching back restores every other setting.
- **The Soundings map has four zoom levels ([Positions](position.md#the-map)):** World, Continent (the U.S. or
  Europe), Region (several states or countries) and State (one state or country), as buttons; + / − and the wheel
  step a level (the wheel keeps the place under the cursor), double-click zooms in on a place, fit picks the level.
  Zoomed in, the map shows towns (more the closer you zoom) and, for North America and Europe, major highways
  (`www/map-detail.js`, 196 KB, loaded on first zoom; the **towns** box turns them off).

- **Aliases ([nodes.md](nodes.md#aliases-distribution-lists)).** A distribution list owned by the station that
  made it: call signs, `@labels`, other `@aliases` and internet addresses. Each alias is its own small signed file
  that floods with the node records (summary first); only its owner changes it, first claim wins. Mail or a
  message to `@NETS` is expanded at the source into one bundle per station plus one mail to `@INTERNET` for every
  internet address, each with its own receipt; the Messages tab shows each member's status, suggests aliases in To
  and shows what one expands to, with routes, before sending.
- **One call, several nodes ([nodes.md](nodes.md#one-call-several-nodes)).** `N0GQ`, `N0GQ-2`, `N0GQ-HOME` each with
  their own node key, proven to be one operator by a call key that signs each node's key. Mail to `N0GQ-2` goes
  to that node; mail to the bare call to the call's mail home (else the nearest of its nodes); a receipt from
  any of them counts; gateways treat them as the call.
- **The Network tab ([gui.md](gui.md#network-tab)).** Every node and alias on the map with filters, details and
  the signed JSON (read only); edit this station's labels, services, position sharing, call key, mail home,
  grants and aliases. The Nodes table moved here from the Soundings tab.
- **A designated folder layout ([sync.md](sync.md#folder-layout)).** Each neighbour's folder has `shared/`, `to/`
  and `.signum/{out,nodes,lqa,schedule,keys}/`; the root has `inbox/{messages,mail,files,forms}/<SENDER>/`, `sent/`,
  `maps/` and `.hf-sync/`, local and never synced. Signum makes them at start, before every sync and every 10
  minutes. Two Signums leave the mandatory folders out of the sync entirely (HELLO `"lay":1`; `hf-sync` gets them
  as ordinary folders), so a deleted one never becomes a delete at the other end; a first sync is about 100 bytes
  smaller. Old arrivals move from `inbox/<SENDER>/` and `.hf-sync/bundles/sent/` once at start (logged in
  `.hf-sync/layout.log`); your own files in a peer folder stay where they are. A legend in the Sync tab.
  `SIGNUM_SYNC_NO_LAYOUT=1` turns the negotiation off.
- **Signed software updates over the network ([updates.md](updates.md)).** A release signed by the project's
  offline Ed25519 release key (never a node key; public key compiled in, rotation by certificate, revocation in
  each manifest) travels as a small `@UPDATES` manifest, checked at every station before it is passed on; each
  station fetches only its own package, in Merkle-checked pieces from the nearest holder (internet hops preferred:
  on HF a package is days). Never installed by itself unless `--updates install=auto`; install = verify again,
  then a small root helper (`signum-update-install`, one sudoers line) that verifies once more and runs dpkg. No
  downgrades, no replays. `signum-release-sign` (keygen, certify, manifest, sign, verify). **Until the owner puts
  the real release key in `src/sync/release_key.hpp`, nothing verifies and the feature does nothing.**
- **The Messages tab ([gui.md](gui.md#messages-tab)).** Messages and mail in one place: write to a call sign, an
  `@label` (suggested from the network map) or an internet address (mail through the nearest gateway), pick
  routine / priority / emergency / bulk, attach a file; the route and expected delivery (or why it would wait, the
  airtime, a refusal) show before sending, and no transport is ever chosen. Sent items show their status live
  (queued, on its way via, held and why, delivered at ... (verified), expired, failed) with Cancel and Send again;
  the Inbox has messages, mail (also from the internet) and files, unread marks and a tab badge, the signature
  mark, TRAINING, Reply, Forward and the conversation. Kept by the station (`.hf-sync/bundles/messages.json`), so
  every open page sees the same; `msg_*` WebSocket requests and `bundle_cancel`.

- **Training mode ([training.md](training.md)).** `--training NAME` (or Configure → Training, confirmed by typing
  `TRAINING`, and back by typing `REAL`; Signum restarts with status 75) makes the station a node of a separate
  training network with no radio at all: the audio loop is never entered and every radio layer refuses by itself.
  Its keys, folders and settings live apart (the real station is untouched); its TCP handshake, bundles (tag 8,
  signed) and node records (signed `net`) carry the network, and real stations and other networks refuse them, and
  the other way round. Links are TCP shown as simulated HF, VHF packet or VARA FM (`sim-*` address-book kinds,
  `hours=`, `fail=`) shaped to their speed, set-up and latency at a speed dial (`instant`, `fast` 20x, `real`);
  routing and ETAs see them as RF. A striped TRAINING banner and purple scheme in the GUI, TRAINING on delivered
  messages, form CSVs and print; the API reports it. Nodes sync by themselves. `signum-training` starts a class
  network on one computer (topologies or a scenario file with positions, labels, links, forms, messages) and
  gives the instructor's controls: a node dark, a link down.

- **Signed bundles ([bundles.md](bundles.md#signatures)).** Every bundle is signed by its source's node key
  (Ed25519, 67 bytes: a form report's bundle file 85 -> 152 bytes, one report end to end 555 -> 690 bytes on the
  air) over its unchanging fields and payload, never re-signed in transit. The destination refuses a bad signature
  (a "signature failed" receipt to the station it names) and marks unsigned or unknown-key bundles as not
  verified; transit stations drop forgeries; receipts are signed, so the source shows `delivered (verified)`; the
  mail gateway sends only verified mail (an unknown key waits for the record); HQ's form results show verified or
  not per report. After a key rotation the old key signs during a hand-over and verifies for `key_grace_days`.
- **Space-weather gateway ([gateways.md](gateways.md#space-weather---gw-spacewx)).** `--gw-spacewx` on a station
  with internet fetches NOAA SWPC's public files (solar flux, Kp, A, X-rays and flares, R/S/G, solar wind,
  alerts; at most every 15 min, cached, backed off) and sends a binary bulletin of about 50 bytes plus a 64-byte
  signature by its node key to `@SPACEWX` every 2.5 h or on a material change: class 2, 3 h, the newest
  supersedes the older one in every queue, no receipts. Stations tick **receive space weather** on the
  Soundings tab, see it on one line there, and get the event `spacewx`; WebSocket `spacewx_get`,
  `spacewx_subscribe`.
- **Mail gateway ([gateways.md](gateways.md#mail---gw-mail-file); in development: incomplete and untested).** `--gw-mail FILE`: mail to an internet
  address goes as a bundle to `@INTERNET` (the nearest gateway), which sends it through its smarthost (SMTP,
  STARTTLS, login from a file) as `CALL@domain`; the receipt says the internet took it, a later failure comes
  back as a bounce. Mail for `CALL@domain` in the gateway's Maildir comes back over the air as text (attachments
  held at the gateway, the receiver told). Never an open relay: only stations on the map that the operator
  allows, inbound only from those they wrote to (or patterns), a daily cap. WebSocket `mail_send`, event `mail`.
  How Winlink, web/AI queries and SMS/Signal bridges would follow the same pattern is written up there.
- **Internet links through NAT ([transports.md](transports.md#getting-through-nat-direct-addresses-and-relays)).**
  A station's node record says where it can be called directly (`--tcp-public`, its global IPv6 addresses) and,
  behind NAT, which relay it is registered with; relays (`--relay-offer`) are on the map as `@RELAY`, and a station
  behind NAT keeps one connection out to one (`--relay-use auto`, re-registering elsewhere when it goes). The
  stations' own Noise session runs end to end through the relay, which sees only ciphertext and admits only
  stations whose key it has stored or a valid record carries. Direct addresses are tried first, so a station
  that gains one is called directly next time.
- **Compact sync between Signums ([sync.md](sync.md#compact-mode-signum-to-signum)).** Two Signums agree in the
  greeting (`"cx":1`, which hf-sync ignores) to send the rest of the sync in a binary form: raw hashes, varints,
  no fields the receiver already has, several messages per frame (new frame type 15, versioned). A sync with
  nothing to send drops from 957 to 450 bytes, one small file from 1268 to 599, ten from 3958 to 1434, a 35-byte
  form report end to end from 3880 to 1900. hf-sync and older Signums get today's protocol unchanged;
  `SIGNUM_SYNC_NO_COMPACT=1` turns it off.
- **Routing ([routing.md](routing.md)).** Each station picks a bundle's next hop by the earliest expected
  delivery over the node records and its own measured links (contact hours, speed, reliability, freshness, its
  sync schedule): a time-dependent shortest path, no loops (path vector, hop limit), anycast to the soonest
  holder, static routes still win. The internet only as a head start for bulk files where an RF path exists (or
  when the sender allows it); stations reachable only through the internet are held and shown. A hop that does
  not take custody in twice its expected time is replaced. Messages list: route and ETA per bundle; WebSocket
  `route_table`, `route_partitions`, `route_explain`, event `route`.
- **Winlink Standard Forms ([forms.md](forms.md#winlink-standard-forms)).** **Update Forms** (Forms tab;
  WebSocket `form_update`) downloads Winlink's current Standard Forms over the station's internet connection, from
  the source Pat uses (never over the radio; the forms are the Winlink Development Team's and are not shipped with
  Signum), and adapts every template as a Signum form without running the forms' HTML or JavaScript: on the 1.1.23.0
  set, 155 templates, 66 adapted fully, 89 approximately (fields the form's script fills in become plain text),
  none failed. Adapted forms are byte-identical at every station that adapts the same set, so only their compact
  reports travel on the Signum network; one can be sent to a call or a `@group` like any form. A report for an
  internet address or `CALL@winlink.org` leaves through a mail gateway as Winlink's message: the rendered text and
  the `RMS_Express_Form_*.xml` attachment, identical byte for byte to what Pat builds (checked against Pat's own
  code on all 155 templates, one deliberate difference: Windows-1252 text becomes UTF-8). **Winlink copy** gives the
  same for answers or a report (`form_winlink`); a received mail's `RMS_Express_Form_*.xml` gets a **Form** button
  that shows its values with the adapted form's labels and can fill the form in (`form_wl_view`). The library is
  grouped (made here, received, Winlink by folder) and searchable.
- **Forms: the issue time ([forms.md](forms.md#versions-and-the-issue-time)).** Every definition carries `issued`
  (added when saved without one; more than 10 minutes ahead refused, as for node records). A higher version wins;
  a different definition with the same name and version from another station is kept and flagged, and the later
  issue time is used. A definition may now be 64 KiB with 512 fields (adapted Winlink forms are up to 32 KB).
- **Forms ([forms.md](forms.md)).** A versioned JSON form (text with a length limit, pick-one with colours, pick-any,
  number, position; a default destination such as `@HQ`, a class, a reminder every N hours or "on change",
  supersede) is sent once as a bundle. A station that fills it in sends only a compact report: the form's name,
  version and tag, then the answers by field index (35 bytes for three pick-one answers and a position). Reports
  go to the form's destination unless the operator names another. A report for a form a station lacks is kept and
  the form fetched from the sender. Every version is kept. New Forms tab (library, fill in, editor, results table,
  CSV), and form results on the Soundings map (colours, counts, fading, silent stations). WebSocket `form_*`;
  event `form`.
- **Node records and labels.** Every station publishes one small signed record (Ed25519 node key; call,
  position at the soundings' precision, labels, links with speed and hours, services, storage), flooded peer to
  peer as plain files under `.signum/nodes/` (summary first, so a quiet link trades two small summaries; a
  renewal is a 175-byte envelope; rate-limited; expires in 7 days unless renewed). Keys are pinned on first use;
  a changed key without the old key's signature is refused and reported until accepted by hand; rotation and
  revocation records. Bundles now resolve `@label` from the records: anycast to the best holder, group to every
  member once; controlled labels need a signed grant. Soundings tab: nodes on the map and a Nodes table;
  WebSocket `node_*`; event `node`. Details: [nodes.md](nodes.md).
- **Sync over other transports: TCP and AX.25 packet through Dire Wolf ([Transports](transports.md)).** A sync can
  now reach a station over TCP (`internet`: a Noise XX session, encrypted and mutually authenticated, **in every
  build** including those without `--enable-encryption`; `rf-ip` for AREDN/HamWAN: the same handshake in verify
  mode, data in clear with a tag per record) or connected-mode AX.25 through Dire Wolf's AGW port (1200 and
  9600), as well as over Signum's own radio link, which is unchanged on the air. **Signum picks the transport**
  (measured throughput × reliability, per station; a failed call falls back to the next); the Sync tab shows
  which one carried the sync, and the API can pin one for tests. TCP links need the far station's key stored
  for its call sign (a changed key is always refused; first contact only through a bootstrap started by hand).
  New options `--address-book`, `--tcp-listen`, `--tcp-trust`, `--tcp-bootstrap`, `--tcp-sign`, `--agw`; API
  `transport_*` requests and the `transport` stream; `sync_state` gains `via`/`trying`/`last_via`. **OpenSSL 3
  (libcrypto) is now needed by every build** (it was only for `--enable-encryption`): the internet transport's
  encryption uses it; nothing on the air is encrypted in an amateur build.
- **Sync over VARA FM and VARA HF modems ([Transports](transports.md#vara-protocol-modems)).** `--vara-modem HOST:PORT[,modem=fm|hf,bw=...]` drives an external VARA modem through its TCP command and data ports as a client (not `--vara`, Signum's own server for Pat and Winlink Express, which a `--vara-modem` refuses to point at); address-book kinds `vara-fm` and `vara-hf`; the orderly end waits for the modem's buffer to empty; throughput priors (800 and 300 B/s) are guesses until a sync is measured. Tested against a stand-in modem only.
- **Bundles: store-and-forward on top of sync.** Files and messages for a station you do not sync with go
  station to station and a receipt comes back: drop a file in `to/<CALL>/` in any sync folder (it moves out of
  the folder into the store, a `NAME.signum-status` file beside it says where it is), give a folder a
  `.signum-dest` file (`to = CALL, @label`, mode `deliver`; `replicate` and `flood` say "not built yet"), or send
  a message from the Sync tab's **Messages and outbox**. Each hop picks the next one itself (a station it syncs
  with, else a static route, else hold); a path vector and a hop limit stop loops; custody (the next hop deleting the handed file) lets a station
  passing it on delete its copy; one receipt acknowledges many; no receipt in twice the expected time: sent
  again; expiry (by class, or as the sender sets) deletes every copy and tells the source; a file too big for one
  transfer toward the next hop goes in chunks, put together and hash-checked at the destination; bundles go out
  by class, and a newer version replaces one still queued. Arrivals in `inbox/<SOURCE>/`. Status per bundle in the
  Sync tab, the WebSocket (`bundle_*`), the `--on-event`/`--mqtt` event `bundle`, and the station log. Bundles are
  plain files in `.signum/out/`, so hf-sync carries them unchanged and the sync protocol is unchanged. Static
  routes only for now; routing from a network map comes later. Details: [bundles.md](bundles.md).
- **Position and gpsd from the GUI and API.** The Soundings tab sets this station's position (decimal lat/lon or a
  locator, and **Clear**), what soundings carry of it (`none`, `grid4`, `grid6`, `ll2`..`ll5`), and which gpsd to read
  (`HOST:PORT` with a name, an address or `[IPv6]`, or off), all while Signum runs; `position_set {key:"gps"}` in the
  API, saved as `gps` in the settings file ([position.md](position.md)).
- **Sync: every file is checked before it uses airtime, and nothing is left out silently.** A changed file is
  **sent**, **waiting for a faster link** (longer than the airtime limit, 10 min, at the link's speed: it goes by
  itself when it fits), **held** (over the hard cap, 1 MB on HF, or a video: needs a decision) or **ignored** by a
  rule (built-in junk such as `.DS_Store`, `*.swp`, partial downloads, and the folder's own `.signumignore`). The
  speed is the link's measured speed, else the last links with that station, else an assumed 100 bytes/s. Held
  and waiting files are left out of the file list this station offers, so the other station (Signum or hf-sync)
  needs nothing new and never loses its copy. Decisions on each file in the Sync tab: Send anyway (confirming the
  airtime), Leave held, Never sync this file or `*.ext`. Reported on a badge on the Sync tab, a list with the
  reasons, a line at each sync's start and end, a warning when the queue exceeds the daily budget (2 h), the
  `--on-event`/`--mqtt` event `sync-held`, and the station log; the other Signum is told why. Limits in the Sync
  tab (`.hf-sync/limits.json`, per transport). Details: sync.md "What is sent, and what is not".
- **Sync: priority order.** Files go by class, then smallest first: `.signum/` files first (class 1), classes
  set per folder and pattern by a `.signum-priority` file, or one file marked in the Sync tab. The send order
  is the sender's own: nothing changes on the air. Details: sync.md "Priority: what goes first".
- **Sync: radio copies of held photos (`./configure --enable-images`).** For a held or waiting JPEG, PNG, WebP
  or HEIC, **Radio copy…** previews and makes `NAME.radio.jpg` beside it: 320-1280 px (640 default), JPEG or
  WebP, upright, with every piece of metadata (GPS position included) removed; the original stays held, never
  changed. Folder policy `auto` makes them by itself. Optional at build time (libjpeg; libpng, libwebp, libheif
  when found); the released packages are built without it. Details: sync.md "Radio copies of photos".
- **Scheduler, channel chart, positions and map** ([schedule.md](schedule.md), [position.md](position.md)). A
  schedule is a UTC timetable (daily, weekdays, one date, every N minutes in a window) of frequencies in kHz, each
  entry with an optional mode/filter/power hold and tune, and an action: `qsy`, `sound`, `listen` (SOUNDRx on) or
  `sync` with a named station (on its own frequency, then back, or on the current scheduled one). Frequencies change
  through rigctld (`--sched-rig`, else `--rig-freq`/`--ptt rig:`/`--own-rigctld`), read back to confirm. Nothing
  runs during a link, a call, a transmission or a sync: an entry waits up to its grace, then is skipped, and the log
  says which. U.S. rule checks by default (`--rules us`): 97.305(c) data segments, 97.303(h) 60 m, 97.221(b)
  automatic control (unattended entries only inside its segments; no unattended tune), unattended soundings at most
  one per channel per 15 minutes, 97.221(c) warning; attended entries transmit only while the operator's presence is
  confirmed (I am here, `SCHED PRESENT`). Schedules travel through file sync (`.signum/schedule/`), are listed with
  their rule check and adopted by hand (or from a trusted peer). The channel chart records every sounding heard and
  every link's mean S/N by station, kHz, channel and UTC hour, and gossips through sync (`.signum/lqa/`). This
  station's position (`--position`, `--gps`) goes into soundings at `--position-precision` (default `grid4`);
  lat/lon needs the new **sounding frame version 2** (41 bytes, 45.9 s instead of 32.0 s; version 1 unchanged and
  still decoded). Other stations' positions as sent or typed in (with a label). The GUI's **Schedule** tab and
  **Soundings** tab (an offline Natural Earth line map with Maidenhead grid, stations coloured by how they are
  heard, the station list, the chart by hour); WebSocket `sched_*`, `lqa_get`, `station_*`, `position_set`; the
  `SCHED` console command; `schedule`, `position` and `station` events for `--on-event` and `--mqtt`. The model is
  transport-neutral: entries and chart cells carry a `transport` (only `signum-hf` runs so far; VARA FM, AX.25,
  robust packet and TCP names are reserved), and a scheduled sync names the station, not the link.

- **Signed soundings** (`--sound-sign on`, off by default; [sounding.md](sounding.md#signed-soundings)). TESLA-style
  delayed key disclosure: an 8-byte tag per sounding (frame version 3, 37 bytes, 41.6 s), keys from a per-station
  one-way chain published in the clear by sync 15 minutes after use, new chains every 7 days linked from the old,
  the first taken on first use (fingerprint shown). Verdicts verified / pending / failed / late / unknown / unsigned
  in the API, the Soundings tab's list, map and key table, and the `signed` event. Nothing negotiated on the air.

### Fixed

- **Signum's log arrived late** (to a file, a pipe or the journal): a line printed at start (the state folder,
  new in this release) came before stdout was set to line buffering, which made the setting ineffective, so log
  lines waited in a buffer. Line buffering is now set before any output.

- **P3: a link stuck for good with both ends decoding cleanly (two Signums, a scheduled sync).** A station that
  asked for a higher level (S) and then ended the link with QRT on the very next packet kept that request
  pending into its next link. There, after the caller's first burst was answered T, the first good packet was
  answered with the letter from before the old S (P) instead of Q; the sender read P as "one level lower",
  sent the same text at SL4, and every copy was decoded, recognised as a repeat and answered P again, which the
  sender read as a repeat request. No side counted a failure, so nothing timed out (ALSA loopback, a perfect
  channel: 8 minutes, ~350 cycles, until the operator aborted). Three changes: a receiver's speed-change state
  (S pending, T state) is cleared when a link ends and when a receiving turn starts; a P3 receiver that keeps
  getting a packet it already holds answers it with the other letter after 4 repeats (as P2 has done since
  fix 170), which acknowledges it to a sender that waits for that letter; and a sender that reads MAXErr
  repeat requests in a row with nothing acknowledged ends the link ("timeout"), as it already did when it read
  nothing at all.

- **The Crypto lamps lit on an unencrypted link.** With encryption and verify off (Armed dark), the link's
  capability exchange for plaintext compression showed as a blinking amber Key lamp, and other lamps could follow.
  Key, Secure and Verified now stay dark unless the link really is encrypted or checked (GUI and TUI).

- **Messages tab: Remove from the list did nothing:** the page's request lost its item on the way (the WebSocket
  layer takes `id` for itself); requests now name it `item`.

- **The Soundings map showed only stations heard sounding.** A station you sync with but never heard a sounding
  from stayed off the map even with its position set; the map now takes the position in its node record too
  (`source: "record"`; the newer of a sounding and a record wins).
- **Soundings refused call signs without a digit** ("sounding: call sign ... a letter and a digit"), as the
  scheduler did; the P2 monitor also ignored such calls. Both now take one letter, so TESTA can sound.
- **The scheduler refused call signs without a digit.** A station called TESTA (as sync, chat and
  `signum-loopback` accept) could not save a schedule ("owner \"TESTA\": a call sign") or name TESTB as a sync
  peer; the station list refused such calls too. A call needs one letter now; the character set and the -SSID rule
  are unchanged.
- **Two `signum-loopback` stations shared one node key and one scheduler folder.** Each now has its own state folder.

### Changed

- **Docs: accurate time is a requirement for the network, not only for schedules
  ([Running](running.md#why-the-time-matters-and-how-accurate-it-must-be)).** A table of what uses the clock and how
  close to UTC it must be: map entries (timestamped; the newer copy wins; one issued more than 10 minutes ahead is
  refused), schedules and ALE (a second or two), soundings, message lifetimes. A test now covers the map's rules:
  an older copy arriving late is ignored, an entry 30 minutes ahead is refused, 5 minutes ahead is taken.

- **Docs: clocks for schedules.** Stations that sync or change frequency on a schedule need NTP (with internet)
  or NTP fed by a GPS through gpsd (without); clocks that drift apart make calls near frequency changes fail at
  random ([Schedule](schedule.md#every-stations-clock-must-be-right)).

- **Software updates over the network are turned off in every build ([Software updates](updates.md)).** The code
  is kept (`make UPDATES=yes` for a developer build); update bundles are neither taken, delivered nor passed on,
  `--updates` is taken and ignored, the GUI's Software update card and the `updates_*` requests are gone, and
  `make` no longer builds or installs `signum-release-sign` (`make release-tools`). The release workflow no longer
  signs releases for the network.

- **GQTor: the precise common-phase slope fit is on by default (`GQTOR_CPE_LS`, [GQTor](gqtor.md)).** The slope of
  what is left of the radios' offset is fitted over every pilot row instead of read from neighbouring pairs, whose
  noise turned SL5 blocks by up to a radian at their end. SL5 bursts on a clean channel decode at about 1.2 dB less
  S/N (90 % at -0.4 dB PEP instead of +0.8), NVIS and residential a little better, nothing worse; NVIS links +2.5 to
  +4.8 % in the deterministic simulator. Receive side only: no change on the air, works with any GQTor station.
- **Small bundles cost a third on the air ([bundles.md](bundles.md#what-a-small-bundle-costs-on-the-air)).** Bundle
  format 2: a compact binary header (an 85-byte file for a 35-byte form report, was 336; ids unchanged, format 1
  still read and passed on as it came), compact receipts (8-byte id prefixes), short file names
  (`<class>-<12 hex>.sgb`), and no custody notes: the next hop deleting the handed file is the custody. One form
  report to a neighbour, end to end: 1,010 bytes over 3 syncs, was 2,924 over 4. Stations from before this read
  format 2 as a bad bundle (moved to `bad/`, no crash): upgrade every station.

## 2.10.0 (2026-12-20)

### Added

- **GQTor: protograph LDPC codes (`GQTOR_PROTO`, ON by default), and `GQTOR_LONGCW` measured.** Each level's code alone sits
  0.8-1.6 dB from the finite-length bound (rate 1/4, SL5 and every CALL/ANSWER, the worst at 1.58 dB). New
  protograph codes, found by our own search scored with the production decoder: rate 1/4 0.52 dB better (1.06 dB
  from the bound) in fewer iterations, rate 1/2 and 0.85 0.06-0.17 dB. `GQTOR_PROTO` is a mask (1 = rate 1/4, 2 =
  rate 1/2, 4 = rate 0.85); both ends must agree. `GQTOR_LONGCW` (one long codeword a block) is worth 0.25-0.7 dB
  code alone, 0.83 dB together with the rate-1/4 code. On links (deterministic simulator, 16
  paired seeds) the two together are +13 % on the bench radio model (13 of 16 seeds), level on the clean channels
  and ahead on the faded ones (NVIS 10 dB +15-20 %, 1.4-2.5 standard errors); `PROTO` alone is
  neutral on links but better at block level and needs less decoder CPU, so it is **on by default** (`GQTOR_PROTO=7`).
  **Incompatible with 2.9.0 and older: the rate-1/4 code is also the CALL's, so stations must upgrade together**
  (`GQTOR_PROTO=0` talks to older versions). The long codeword costs ~35 % more CPU on a link and stays off for now. Details: gqtor.md "The LDPC codes against theory,
  and protograph codes".
- **Simulator: decoder A/B on recorded bursts (`GQTOR_CORPUS`, `tools/gqtor-corpus`, `tools/gqtor_ab.py`).** A link
  A/B cannot see a receiver gain of a few tenths of a dB on a fading channel: the first decode a change alters
  makes the rest of the link a different draw. `GQTOR_CORPUS=DIR` on a det link records each station's receive
  audio, every link-receiver decode's inputs and result, and every burst it sent with its frames (the peer's
  ground truth). `gqtor-corpus` (`make tools`) replays every decode through `find_decode_burst_auto` with the
  station's memories, under any `GQTOR_*` environment, many stations in parallel; on a 139-link corpus (20,621
  decodes, clean, residential, noisy urban, NVIS, the bench radio model, SL5-SL14 and the M-FSK floor) the
  baseline replay matched every decode the stations made. `gqtor_ab.py compare` counts blocks decoded against
  the frames sent per channel and level, with a bootstrap interval over links, a sign test over bursts, and a dB
  scale and minimum detectable effect from the same corpus re-run through the same channel 0.3 dB stronger
  (`gqtor_ab.py rechannel`, bit-exact at 0 dB). `--resynth` remakes the sent bursts under a transmit-side switch.
  Testing only: nothing changes unless `GQTOR_CORPUS` is set. Details: simulators.md "Decoder A/B on recorded
  bursts".

### Changed

- **Signum compression on plain links is on by default** (`--plaintext-compression`, was ALPHA and off): two
  Signums with it on compress an unencrypted P2/P3 link with zstd and the English dictionary; any other station
  gets PACTOR's compression as before. In builds with encryption (`./configure --enable-encryption`) only.
- **Plaintext compression no longer holds your text.** A link starts plain (PACTOR's compression) and each
  direction switches to Signum's compression once the other station's record has arrived, marked by an `FZ`
  system sequence; a station that sends no record (another modem, a silent unit) costs nothing, where 2.9.0 held
  the first text up to `--encryption-wait` (60 s). New method id `zen2`: with a 2.9.0 Signum (`zen1`) the link
  stays plain.
- **GUI: the compression settings are together** on a new Configure card, **Compression**: PACTOR's (`MOde`,
  from the Station card) and Signum's on plain and on encrypted links (from the Encryption card).
- **GUI: the advanced panel is optional and off by default.** The front panel's row of link readouts (Link time,
  characters in and out, characters a minute, To send, Quality, Offset) shows only when Configure, **Display**,
  **Advanced panel** is On (kept per browser); the panel is shorter without it.
- **Chat and sync: Listen is on by default, and Call works on a link that is already up.** "Listen for calls"
  (Chat) and "Listen for sync calls" (Sync) start ticked; `--chat-listen off` / `--sync-listen off` turn them
  off. **Call** (Chat) and **Call & sync** start over a link to the same station that is up already, with no
  hang-up and new call; a chat and a sync run side by side on one link, and the link ends when the last of the
  two ends (the automatic changeover setting is put back once, at the end). The answering station now starts a
  chat or a sync when that protocol's greeting arrives, not when a link comes up: with both boxes ticked, a sync
  link no longer starts a chat as well, and a Pat or terminal link gets neither.
- **`./configure --enable-encryption` now builds post-quantum encryption too** (hybrid X25519 + ML-KEM-768),
  so it needs OpenSSL 3.5 or later; configure stops and says so when OpenSSL is older. `--no-pqc` builds
  classical encryption only (OpenSSL 3.0 is enough, as before); `--enable-pqc` is kept and means the same as
  `--enable-encryption`. Post-quantum is still off at run time until `--encryption-pq on`. The release packages
  (built without encryption) are unchanged.

### Fixed

- **GUI: typed chat lines showed late, tens of seconds on a busy computer.** The panel comes ~20 times a second
  and the page drew every one; on a loaded computer the page fell behind and the chat, the received text and the
  clicks waited (measured on a CPU-slowed Chromium: 21-28 s before, 0.2-0.6 s after). The page now draws the
  newest panel once per screen frame (none while the tab is hidden), a typed chat line shows at once as
  "sending…" until the station's record replaces it, and a browser that falls behind is skipped waterfall, panel
  and receive-audio updates so text, chat and settings are never queued behind them.
- **Plaintext compression: an encrypting station's call to a Signum with encryption off but compression on**
  now fails at once on the record (it said why after the 60 s wait before), and the waiting station's Key lamp
  stays dark: offering compression is not key work. Compression is not offered with the peer marker off
  (`PEERmark 0`), since its record names the station.
- **Plaintext compression: a station that handed the turn over for the other's record took it back only when
  text was held**, so after a fallback to plain its first line could wait for the other operator. (Moot with the
  2.10.0 switch-over, which never hands the turn over for compression.)

- **GQTor on a loopback (snd-aloop, `signum-netloop`): a two-way link no longer falls to SL5/SL6 (`GQTOR_NOISELESS`,
  on).** With digital silence between bursts, carrier sense read the peer's bursts as a quiet channel (its floor
  climbed to the burst level, or its fallback test seeded at the burst), so when both stations had data (file sync)
  about 40 % of the bursts keyed over the other station's. The controller read the collisions as channel loss and
  stepped down, and the watchdog reset the link to the M-FSK floor. A station now recognises a noiseless channel
  (0.1 s of exact zeros after heard audio, not muted) and holds the band floor at 0 with an absolute carrier-sense
  test. Loopback file sync (17 KB one way, 2 KB back), idle or with the CPU loaded: 140-287 s before, 43 s after,
  with collisions from about 40 % of bursts to 0-1. A radio never gives exact zeros, so links over the air are
  unchanged (simulator: 23 links on clean, NVIS, residential and floor channels, the same characters in the same
  seconds). `GQTOR_NOISELESS=0` restores the old behaviour. gqtor.md, "Noiseless channels".

- **Sync: an answer that came before this side's plan was dropped, and the sync never ended.** The other station
  plans and acts at once (a folder it makes, a file it already holds), so its ACK can arrive before this side has
  made its plan; it was thrown away and the op it settled was waited for until the link ended (seen as a sync
  sharing a link with a chat that "never finished": every file there, the link up 12 minutes). Frames other than
  HELLO, MANIFEST and NEEDFULL are now held until the plan is made, then handled in order, as hf-sync does.
- **Sync no longer stalls the audio loop.** The sync session ran on the station's audio loop, which must never
  block: its folder scan and hashing, the reads, compression and deltas of the files it sends, and the `fsync`'d
  writes of what it receives, its state and its cache all ran there. On minime every sync link stalled the
  capture for 93-125 ms about 27 s in, and the owner's laptop for 113-456 ms right after a sync manifest arrived;
  a stall feeds the receiver silence, so the burst on the air at that moment was lost. The session now runs on
  a worker thread of its own (normal priority); the audio loop only passes it the received bytes and takes back
  the bytes to send and the GUI's events, through queues it never waits on. The Sync tab's folder list is
  scanned there too. Two stations on a real-time FIFO link synced 400 KB (a 340 KB text file, a one-line edit of
  it as a delta, a 60 KB file cut part way and resumed): the front end's pump took the audio loop for up to
  171 ms before (152 and 159 ms of it CPU: compressing the big file and its delta), 1.5 ms after at the sender
  and 40 ms at the receiver (no CPU: the scheduler, not the sync). Nothing on the air changes: interoperates with
  `hf-sync` and with 2.9.0 as before, resume and delta included. `--pace` FIFO links now log the audio loop's
  gaps and slow front-end pumps (options.md).
- **Chat no longer waits on the disk in the audio loop.** Every chat record (a message, each status change) was
  appended and `fsync`'d on the audio loop: about 12 ms each on minime, up to 52 ms in one period when several
  came together (1.4 ms of it CPU). A writer thread of its own now does that, in order; the history read back
  includes records still waiting to be written. During a 12-message-each-way chat on a FIFO link the front
  end's longest pump went from 52 ms to 4 ms. The file format is unchanged.
- **Sync: an interrupted file is resumed, not sent again from the start.** What has arrived of a file is kept on
  disk as it comes (`partial/` in the sync's state folder, as `hf-sync` does); the next sync lists it in its
  greeting and the sender continues from there. Matched by content, so a file moved or renamed in between
  still resumes. Interoperates with `hf-sync` both ways.
- **Sync: an edit goes as the changed bytes again.** Three faults stopped the difference ("delta") path:
  the station never kept the agreed versions in its sync cache at the end of a sync (`hf-sync` does), so it had
  no old version to diff against and sent the whole file; a receiver could not decode a delta that went
  uncompressed (and allocated 2 GB for a compressed one); and a delta the receiver refused was sent again as
  the same delta, forever, where `hf-sync` sends the whole file. A few-byte edit to a 300 KB file now moves
  about 1.5 KB. The C++ deltas are byte-identical to `hf-sync`'s, and each side applies the other's (60 cases).
  The cache keeps a copy-on-write clone where the file system can, and stores a file only when it still has the
  agreed hash. A malformed delta can no longer read past its end.
- **Sync: the progress bar never moved.** The receiving station's total counted only its own outgoing files (0
  when it only receives), and the sending station sent no progress after the plan, counting a file as sent when it
  was queued. Now there is a bar each way, **sending** and **receiving**, each against its own total, updated on
  every ARQ cycle: sending by what the link has acknowledged, receiving by what has arrived (part of a frame
  included). Checked with two sync sessions over an in-memory link at 150, 600 and 5,000 bytes a cycle: both bars
  move every cycle once data flows, never go back, and end at 100 %.
- **Sync: the rate and times are rounded.** Under 1 KB/s the rate showed every decimal (623.8587225201659 B/s); it
  now shows 624 B/s. The ETA no longer shows "1m 60s", and runs over an hour show hours and minutes.
- **GQTor at the M-FSK floor: three turnaround faults, mostly with `GQMIn 1` or 2.** Floor links in a recorded
  corpus delivered almost nothing below -9 dB on a clean channel. Not a regression (2.7.1 to today give the same
  deterministic links); with the default floor (MF3) clean -9 to -12 dB run at 470 characters a minute. The corpus
  links offered MF1 and MF2, and there: (1) a receiver tries 6 M-FSK candidates a look, the short frames crowded out
  the rung above the peer's, and the controller's probes up were never decoded: a link at MF2 stayed there where MF3
  decodes every block (`GQTOR_FSK_NEXT`); (2) after a decoded floor block the next look waited for the longest floor
  block (MF1, 26 s) of new audio, so replies came 13-23 s after a burst instead of ~3 s (`GQTOR_FSK_RELOOK`); (3) the
  caller's first text went 2.5 s after its empty opening burst, over the answerer's reply, which comes a look later
  at the floor and cannot be heard there, and the answerer lost that burst (`GQTOR_EARLY_FLOOR`). All three on;
  `=0` restores each. Deterministic links, 12 seeds, characters a minute over 300 s: clean -12 dB
  with `GQMIn 1` 1 to 340 (12 of 12 better), NVIS -6 dB `GQMIn 1` 206 to 269 (8 better, 3 worse), NVIS -8 dB 222 to
  267 (9/3), NVIS -6 dB 389 to 407 (7/5, within noise); clean 25 and NVIS 10/25 dB unchanged link for link.
  Details: gqtor.md "The M-FSK floor's turnaround".
- **Simulator: `tools/detlink.py` also reports `chars`**, the characters delivered, next to `frac` (rounded to 0.001,
  it read 0.0 for the 1-100 characters a floor link moves in 200 s).
- **GQTor: four receiver switches on by default (`GQTOR_DDIMP=2`, `GQTOR_LDPC_LAYER=1`, `GQTOR_ARC_WIN=2`,
  `GQTOR_DDROW=1`).** Decided on recorded link bursts with the new codes (184 deterministic links, 25,735 decodes):
  static found against a failed block's own decisions (`DDIMP`), the layered LDPC schedule, the delay-profile floor
  rule on every level (it was SL11 only) and the per-row gain correction for real radios (`DDROW`). Together they
  decode more blocks on every channel and fewer on none: NVIS ≈ +2.3 dB (126 bursts better, 0 worse), noisy urban
  67/0, the bench radio model ≈ +1.5 dB (33/0), residential 13/0, clean 38/3. With the layered decoder, `DDIMP`'s
  gate (`GQTOR_DDIMP_GATE`) is now 0.30 (0.35 with `GQTOR_LDPC_LAYER=0`): at 0.35 it re-decoded far more blocks for
  nearly no more gain. Whole links (16-30 paired seeds a channel): bench radio model +15.6 % (15 of 16 better),
  NVIS 25 dB +9.3 %, NVIS 10 dB +16 % ± 13, noisy urban +5.0 % ± 3.4, clean and residential level. Decode CPU
  +12-24 %, more on static-heavy channels. Receiver only (`=0` restores each). Details: gqtor.md "Four receiver
  switches on by default".
- **GQTor: `GQTOR_CLIP_LO` no longer clips the ACK** (it lost ACK blocks on every channel). The switch stays off:
  mixed on whole links (NVIS 10 dB and residential up, the bench radio model −2 %).
- **Soundings** ([docs](sounding.md)): a narrow sounding mode for the coming ALE work, designed to the U.S. rules
  for unattended data (publicly documented, plain ASCII, CW ID at 20 wpm, 500 Hz or less). One 32 s frame
  (8-bit clean: type and version bytes, 24 payload bytes of ASCII call, locator, channel id and UTC time, CRC-16) in a fixed 150 Hz group of MF1's 16-FSK, then the call in
  CW on the same centre; 149 Hz occupied bandwidth (99 %). `SOUND` / `--sound-once` sends one (the operator's act;
  no schedule). `SOUNDRx 1` / `--sound-rx` decodes others' soundings in standby and reports the call, locator,
  channel, S/N, offset, drift, fading rate and S4 to the log, the station log, the WebSocket API and
  `--on-event`/`--mqtt` (event `sounding`). New commands `SOUNDHz`, `SOUNDGrid`, `SOUNDChan`; options
  `--sound-hz`, `--grid`, `--sound-chan`.

## 2.9.0 (2026-12-19)

### Added

- **Simulator: deterministic links (`signum-simplex --det`, `tools/detlink.py`, `signum --det-ctl`).** A real-time
  simulator link is not a function of its seed. Decode completion, typing and timers run on the wall clock, so
  one seed and binary gave NVIS 10 dB 2,448-5,195 chars/min over 7 runs. The runs part when the caller collects
  the answer to its call: in one run that look finished 0.15 s later than in another. In det mode, worker
  tasks run in the station's thread and a GQTor look's result is seen a fixed 250 ms of audio after its launch.
  The terminal is exchanged with the driver every 0.1 s of audio over FIFOs, and the retransmit jitter is
  seeded. The same seed and binary then give byte-identical station logs, keying and delivery, run after run
  and across machines, at 1.3-11 times real time. A no-op change reads exactly 0. On fading channels, though, a
  real change still reshuffles the link after the first decode it alters: +0.5 dB on 16 paired seeds has a
  paired sd of 9 % (noisy urban) and 36 % (NVIS), close to the real-time spread. The real-time path is unchanged
  and stays the default. Details: simulators.md "Deterministic runs".

- **GQTor: `GQTOR_TURN` (off), a turn schedule for the late NAK.** Measured again on 2.8.0 (simulator, 16 paired
  seeds): 2.8.0 halved the late NAKs under static, and with them the late-NAK collisions with the sender's
  retransmit (0.14 → 0.06 a link). About 1 late NAK in 6 still collides, at about 11 s each. None of this happens on
  a clean channel. The cause is two clocks: the sender keys on its reply timer, while the receiver keys when a slow
  look finishes decoding. `GQTOR_TURN=1` keys the late NAK only inside the stretch after the sender's burst in which
  its own schedule keeps it listening; a NAK decided later is owed to the window after the sender's next burst.
  None of its NAKs collided. Usually, though, a later decode replaced the withheld NAK, and that decode's ack raced
  the retransmit the same way, so collisions and throughput did not change outside the spread. It is left off. Details:
  gqtor.md "The late NAK and the retransmit: one turn schedule".

- **GQTor: `GQTOR_CS_DEC` (off).** The "carrier sense: our burst held 10 s by a busy channel" give-ups under
  static were not carrier sense. The reply timer also waits on a decode of ours still running, on the same budget
  of defers, and about 60 % of each 10 s was that wait with the channel quiet. Carrier sense itself read the
  peer's bursts correctly. `GQTOR_CS_DEC=1` gives that wait its own budget and still keys only into a quiet
  channel. It fired 8 times in 64 static links and changed nothing measurable, so it is off. The log line now
  says how many of the defers were our decode alone. Details: gqtor.md "Carrier sense held 10 s under static".

- **GQTor: five receiver and waveform switches from a per-level threshold study (all off).** Each speed level's
  90 % block threshold was measured against theory: 2.3-3.9 dB from it on white noise (code 0.7-1.5 dB, peak to
  average 0.5-2.2, channel and noise estimate 0.1-1, burst sync and framing 0.1-1.3). Details: gqtor.md "Each
  level's threshold against theory".
  - `GQTOR_ARC_WIN=2` fixes SL11, which decoded *less* as the S/N rose (the delay profile's floor read ~0 on its
    20 carriers, and the timing window moved by a whole prefix). Burst decoder on white noise: never 90 % before,
    25.9 dB PEP with it; other levels within 0.2 dB. `=1` adds a Hann taper over the pilots (SL12-SL14 0.1-0.4 dB
    lower on single blocks, but it lost on clean links).
  - `GQTOR_LDPC_LAYER=1`: layered min-sum, 25-40 % fewer iterations, thresholds 0.05-0.2 dB lower.
  - `GQTOR_CPE_LS=1`: the common-phase slope fitted over every pilot row; SL5 ~0.7 dB lower on single blocks.
  - `GQTOR_CLIP_LO=<dB>`: the BPSK/QPSK levels clipped at dB instead of 3.5 (both ends); at 4.5 SL6 ~0.4-0.6 dB lower
    (white noise, clean, NVIS).
  None won on links (simulator, 16 paired seeds). Most differences stayed inside the run-to-run spread, which a
  no-op arm put at -18 % / +31 % on NVIS 10 dB. On clean 25 dB, `LDPC_LAYER` and `CLIP_LO` lost: 5 and 3 links of
  16 finished ~20 % slower, against none for the base. `ARC_WIN=2` lost nowhere; its floor rule is now on by
  default for SL11 only (see Fixed).

### Changed

- **GQTor: the hold for the rest of the peer's burst now works on long bursts (`GQTOR_REM_WIDE`, on).** The
  blocks-to-come count in each data block stopped at 7, and the receiver took 7 as exact. On an 11-block burst it
  replied 3-4 blocks early, over the burst's tail. Counts up to 22 are now carried (7 or more uses the 4 bits of the
  logged sequence number). Simulator, 16 paired seeds a channel, together with the fix below: collisions under
  static 51 → 18 in 64 links. Characters a minute unchanged within the spread everywhere (−1.6 % to +4.5 %).
  Late NAKs that collided with the retransmit went from 0 to 7 in the same links (cause unknown).
  A receiver with this change, hearing an older sender's burst of 8 or more blocks, holds its reply too long.
  `GQTOR_REM_WIDE=0`: the old count. Details: gqtor.md "The rest of the peer's burst".

- **2.8.0 measured on real band noise.** The owner's four recordings of heavy local noise (80, 40, 20 and 10 m,
  New Mexico) are close to Gaussian, with no impulses, unlike the simulator's impulsive presets. Against 2.7.1's
  behaviour, with each recording as the only noise, 12-24 paired seeds: every case within its spread (−1.2 % to
  +4.6 %); NVIS fading with the 80 m recording +14 % ± 10 % at 10 dB, +6 % ± 7 % at 16 dB. 2.8.0's large NVIS gain
  is a result on the simulator's single-sample impulses. See [GQTor](gqtor.md), "Real band noise".
- **Simulator: `--noise-start seed|S`** chooses where each receiver starts in a `--noise-file` recording. Until now
  every seed heard the same stretch from the same point, so paired seeds were repeats of one noise; `seed` draws a
  start from `--seed`.

### Fixed
- **SL11 decoded less as the S/N rose** (it dropped blocks above about 27 dB on clean channels; white noise: 88 % of
  blocks at 25.9 dB, none from 30 dB). Its 20 carriers made the delay profile's floor read ~0, so the timing window
  could move by a whole prefix. The default (`GQTOR_ARC_WIN=-1`) now keeps that floor within 30 dB of the peak on the
  20-carrier rows only: SL11 reaches 100 % from 28 dB; every other level is unchanged. `GQTOR_ARC_WIN=0` restores
  the old profile, `=2` applies the floor rule to every level.

- **GQTor: the reply hold never worked at SL5** (`GQTOR_REM_SL5`, on; `=0` restores the bug for A/B). SL5's
  block is 540 info bits, not a whole number of bytes, so the frame check of the hold always failed. Acks were
  then keyed into the peer's SL5 bursts, the rung that heavy static drives a link to.

- **Simulator: `--preset clean` with any channel override** (`--cw`, `--no-cw`, `--doppler`, ...) silently added
  impulsive static (2 % of the samples at 20 dB over the floor, the channel library's default). The clean preset is
  now clean; `--qrn` still adds static on purpose.
- **Simulator: `--noise-file` with `--snr`** kept the synthetic noise floor under the recording; it now replaces it,
  as with `--pep-snr` and as the help says.

## 2.8.0 (2026-12-18)

### Changed

- **GQTor on NVIS static: the receiver now sees where a burst ends.** The receive path's power tests (the noise
  floor, the burst's start and end, carrier sense) read the mean square, which impulsive static dominates: on the
  simulator's NVIS (8 % of the samples at 800x the background) the noise's mean square is 18 dB over its
  background, a burst at 10 dB hardly lifted it, and half the looks waited for the ~10 s capture cap. Most
  acknowledgements were decoded seconds after the sender's reply timer, so it resent frames the peer held and the
  rung controller, reading those bursts as lost, wandered to SL9-SL14 bursts that could not decode. Now
  (`GQTOR_RPOW`, on) they read a median-based power per 12.5 ms that impulses do not move, with less CPU.
  Also on, `GQTOR_REM_MISS`: inside the burst length its decoded blocks announce, a lost block no longer ends the
  burst. Simulator, 16 paired seeds against 2.7.1: NVIS 10 dB 1,683 → 4,394 characters a minute (+161 % ± 26 %),
  NVIS 25 dB 11,603 → 27,140 (+134 % ± 9 %), residential 25 dB +20 %, noisy urban 25 dB +34 %; clean 14 and 25 dB,
  the bench radios and NVIS 2 dB within the spread. With a receive SSB filter on the simulator, which spreads each
  impulse, both builds are much slower and the gain is smaller (NVIS 10 dB +49 %, 25 dB +11 %). See
  [GQTor](gqtor.md), "NVIS 10 dB: the burst end under static".
- **New, off by default: `GQTOR_CTRL_GAP`**, which keeps the rung controller off levels far above the channel the
  peer's advice reports. It lost at NVIS 10 dB (−19 %), and the hopeless probes it was meant for stopped without it.

## 2.7.1 (2026-12-18)

### Changed

- **GQTor's receiver measures the frequency offset with less CPU.** The prefix correlation the offset is read
  from now comes from running sums instead of being summed again for every trial start; the same blocks decode.
- **New, off by default: a longer cyclic prefix for NVIS (`GQTOR_LONGCP`).** A receiver that measures a long
  delay spread can ask the sender for OFDM rows with a 3.75 ms instead of a 2.5 ms prefix (9 % more airtime). It
  helps the fast rungs on the simulator's NVIS (SL9 at 25 dB 25 → 76 % of blocks), but NVIS links spend their
  time at SL5-SL7, where static is the limit. Over 20 paired seeds it moved no more on any channel (NVIS 25 dB
  −7.5 % ± 9.4 %, clean, residential, noisy urban and the bench radios within about 4 %), so it stays off. See
  [GQTor](gqtor.md), "NVIS: a longer cyclic prefix".

### Fixed

- **A direct GQTor call just above the call floor no longer leaves the caller sending to nobody.** The M-FSK
  CALL and ANSWER are deeper than the data at the same level, so near the floor the caller heard the ANSWER
  but the answering station did not decode its first burst. The caller then left the floor for a fast level
  nothing could decode, the answering station gave up 28 s after its ANSWER, and the caller kept sending for
  180 s. Now (`GQTOR_FIRST_CONTACT`, on by default) the caller stays at the floor until it has heard the
  answering station, the answering station waits as long as the caller could still be calling, and a caller
  that has heard nothing at all ends the link after ~103 s instead of 180 s. Simulator, paired seeds: clean
  −11 dB delivered the text in 8 of 8 links (old build 0 of 8), NVIS −8 dB carried 60 % of it (old 2 %),
  NVIS −6 dB 80 % (old 56 %), 8 seeds each; clean and NVIS 25 dB, noisy urban 5 dB and NVIS 2 dB within run-to-run spread.
  Below that (clean −14, NVIS −10 and −12 dB) no level carries data either way, and P1 does not connect
  there at all. See [GQTor](gqtor.md), "Near the call floor: the first contact".

## 2.7.0 (2026-12-17)

### Changed

- **GQTor on NVIS: the receiver's timing window sits on the channel's echoes, and the frequency offset no longer
  spreads the static.** Two receive-side changes, on by default (simulator only; not yet tried on the air):
  - `GQTOR_TCENTER`: the DFT window is centred on the delay profile read from the first block's pilots, not
    placed 1.25 ms before the chirp's path. The simulator's NVIS has a 3 ms echo that ran into the next symbol;
    the window now keeps most of it inside the guard interval. Shifts of 4 samples or fewer are not made
    (`GQTOR_TCENTER_DEAD`): on a channel without echoes they are jitter, and cost clean 25 dB ~4 %.
  - `GQTOR_CFO_RX`: under static, the burst is no longer turned to take out the radios' frequency offset (turning
    it spread every static crash over its neighbours, where the static suppressor cannot find it); the decoder
    demodulates at the offset instead. Under static even a 2 Hz offset used to lose most blocks.
  Whole links, 20 paired seeds: NVIS 25 dB +81 % (18 of 20 better), NVIS 10 dB +49 %, NVIS 20 dB with the radios
  5 Hz apart +500 % (20 of 20), NVIS 25 dB 25 Hz apart +372 % (10 seeds); noisy urban, residential, clean and the
  bench radios' model within run-to-run spread. Noisy urban uses ~20 % more CPU. See [GQTor](gqtor.md), "NVIS: the
  timing window and the offset under static".

### Fixed

- **2.6.0 could crash when a GQTor burst's audio was late.** When a station's CPU was so busy that a GQTor
  burst (a CALL, an ANSWER or data) was still being made 25 ms after its start, 2.6.0 gave up waiting for it, as
  intended, but then read the missing audio and crashed with a segmentation fault. Such a burst now sends
  silence, keyed, until its audio is ready, and the rest of it then goes out. Only a station on a sound card
  (real time) could hit this; the simulator and the tests run the other path, which is why they missed it.
- **MQTT: a connection that died without closing is noticed within about 25 s during a link too.** The
  keepalive ping went out only when nothing had been published for 15 s, which never happened while a link was
  up, so a broker that vanished silently (a NAT timeout, a dropped VPN) went unnoticed for about 15 minutes.
- **GQTor: a direct call whose first ANSWER is missed now comes up on the next CALL, not through P1.** The
  answering station listens on its new link for a repeated CALL and answers it again, but an M-FSK CALL (the
  default since 2.0.0) failed that link's frame check, so it was never answered, and the undecoded CALL counted
  as the caller's first burst, which kept the answering station on a dead link while the caller fell back to P1.
  One missed ANSWER cost the whole direct call (simulator, the caller made to miss its first ANSWER: connected
  only through P1, ~98 s after the call, 4 of 4 runs; now a direct link on the second CALL, 25-28 s, 8 of 8).
- **GQTor: the caller's next CALL waits for its look at the ANSWER.** CALLs went out on a timer, so when a busy
  computer was still decoding the audio that held the ANSWER, the next CALL either skipped that audio (the ANSWER
  lost) or keyed while it was decoded, and the link's first burst then went out over that CALL. The next CALL,
  and the fall-back to P1, now wait until the scanner has decoded the audio up to their time (at most one CALL
  frame). Simulator, each look slowed by 4 s: a second CALL over the first burst in 10 of 10 runs before, none
  after. Seen in the 2026-12-16 static runs on a loaded build VM (one clean 25 dB link fell back to P1).
  Calls whose first ANSWER is heard are unchanged (paired simulator runs, clean, noisy urban and NVIS at 25 dB:
  link-up and throughput within run-to-run spread). Two test hooks for these: `GQTOR_TEST_ANS_MISS`,
  `GQTOR_TEST_SCAN_DELAY_MS`. See [GQTor](gqtor.md), "Calling with GQTor".
- **GQTor: a direct call's answering station no longer sits on a dead link when the caller's repeated CALLs
  are too weak to decode.** After answering, it waited until the caller's first burst was heard, and a burst it
  could not decode but whose start looked like a GQTor chirp counted as heard. A repeated M-FSK CALL looks like
  that, so a caller that missed the ANSWER and whose next CALLs were not decoded called on and fell back to P1
  while the answering station stayed on the link until its 90 s idle timeout. Only a decoded frame from the
  caller counts now; an undecoded burst keeps the station waiting only while the caller could still be calling,
  and then it is back in Listen for the P1 call (simulator, the caller made to miss its ANSWER and the repeated
  CALLs made undecodable: the P1 link up ~98 s after the call before, ~64 s after). Two undecoded bursts less
  than a CALL cycle apart still count as the caller's link traffic, and an undecoded burst still lets the
  answering station reply, as before. Paired simulator runs, 20 seeds each: link-up unchanged on clean 25 dB,
  NVIS 25 dB, NVIS +2 dB and noisy urban +5 dB (11 s median), text delivered in 19 of 20 links on the last two
  (17 and 18 before), throughput on clean/NVIS 25 dB within the spread. New test hook `GQTOR_TEST_CALL_DEAF`.

## 2.6.0 (2026-12-17)

### Fixed

- **GQTor no longer stalls the audio at start-up and at a link's first bursts.** GQTor's error correction codes
  were built in the background, but the first one needed before the background reached it was built on the audio
  loop: 35-530 ms each time (the Listen scanner's first look, a CALL, a link's first burst), a playback underrun
  every time, even on an idle computer with real-time priority (seen on the 2026-12-15 bench as "this period's work
  70-80 ms" when a GQTor link came up). Every code is now built at start, on every core, before the audio starts
  (about 1.6 s on three cores; longer on a Raspberry Pi). `GQTOR_LAZY_CODES=1` restores the old way.
- **A burst whose audio is not ready at its start no longer holds the audio loop.** P3 and GQTor burst audio is
  made on a decode worker; when a busy computer starved the worker, the audio loop waited for it as long as it
  took (121 ms measured): a playback underrun, a capture stall, and the station's timing moved. It now waits at
  most 25 ms per burst (`TX_WAIT_MS`; 0 = as before), then sends what is ready and leaves out what is not.
  New log lines name what holds the audio loop: `TX audio not ready at its start`, `P3: control-signal look not
  done by our next burst`, and `[slow]` for any sample's work over 10 ms (`SLOW_TICK_MS`).
  See [Late transmissions](performance.md#late-transmissions).

- **GQTor: the steady-line canceller works under heavy static.** It learns a power-line comb or a carrier from
  the quiet audio after the other station's bursts, and a stretch counted as quiet when its power was under 0.4 of
  the burst's. Under heavy static that mean power was mostly static, nothing counted as quiet, and the comb stayed
  in. Both are now median powers (`GQTOR_LC_MED`, default on). In the simulator, noisy urban at 25 dB moves 46 %
  more text in 200 s (18 of 22 paired runs better), with less CPU; NVIS, urban crash static, residential and clean
  channels are unchanged within run-to-run spread. A decision-directed static estimate, `GQTOR_DDIMP`, is in but
  off: it decodes more blocks in the burst test but did not move whole links. See [GQTor](gqtor.md), "Heavy static".

- **P3: a break-in that arrives off the expected timing is taken on its second cycle again.** A break-in
  more than about 2 ms from where the sender expects the reply is refused once, as a possible false match,
  and taken when the next cycle shows it at the same place. That check compared the two looks to the exact
  sample, but the sender's packet timing follows the other station's sound-card clock by a few samples a
  cycle. So on two radios whose clocks differ, a real break-in was refused every cycle until the link aborted
  (bench, 12-15: FT-817 against IC-7300, 60 refusals in a minute). The looks now only need to be a cycle
  apart within one pulse (2 ms). The refusal log line shows how far apart the looks were.
- **`--own-rigctld` no longer starts a second rigctld on a port that is already in use.** Linux let it bind
  127.0.0.1:4532 beside another rigctld, and connections were then shared between the two, so Pat's QSY, the
  frequency readout and a `--ptt rig:` could reach the other radio (seen on a two-radio bench, where one station's
  settings file also asked for its own rigctld). Signum now refuses to start and says why.

### New

- **MQTT telemetry.** `--mqtt HOST[:PORT]` publishes the station's state to an MQTT broker, for Home Assistant,
  Node-RED or `mosquitto_sub`: `PREFIX/status` (retained, with a Last Will), `PREFIX/state` (link, peer, level, SNR,
  PTT, frequency, channel busy, CPU health; on change and every 30 s), `PREFIX/event` (the `--on-event` events) and
  `PREFIX/stats` (throughput and CPU counters). **Publish-only:** nothing received over MQTT can change a setting or
  key the transmitter. Off by default; plain TCP, no TLS. Several stations can share one broker: `--mqtt-id` names
  each (default the call sign), every payload carries `id`, `call`, `host` and a per-run `instance`, client IDs are
  unique per run, and a duplicate name is reported as a warning and an `mqtt-collision` event. Also `--mqtt-topic`,
  `--mqtt-user`, `--mqtt-pass`, `--mqtt-pass-file`, the settings file and the Configure tab.
  See [MQTT telemetry](connections.md#mqtt-telemetry---mqtt-hostport).

- **Simulator: the bench radios' own signal path.** `signum-simplex --radio bench` (or `--radio-a/-b ic7300|ft817`,
  `SIMPLEX_RADIO`) adds the envelope-following gain, expansion, gain wander and filter measured on the 2026-12-15
  IC-7300 / FT-817 bench, calibrated on block SNR; parts can be set one by one (`--radio-comp`, `--radio-gate`,
  `--radio-expand`, `--radio-wander`, `--radio-noise`, `--radio-filter`). Off by default. New receive/transmit
  switches measured with it, all off by default: `GQTOR_DNOISE`, `GQTOR_CLIP16`, `GQTOR_DDROW_STEP`,
  `GQTOR_DDROW_SNR`. See [the simulators](simulators.md) and [GQTor](gqtor.md), "Real radios".

### Improved

- **GQTor decodes faded and dispersive channels better: a channel estimate is on by default.**
  - **The estimate:** each OFDM block now decodes first with a two-dimensional channel estimate (LMMSE across the
    carriers and the pilot rows, `GQTOR_CE`), then with the two-pilot interpolation as before.
  - **The S/N reading** for the rung advice and the static hold is still taken through the interpolation
    (`GQTOR_CE_SNRI`): through the estimate, the BPSK frames read 3-4 dB low and links fell to slower levels.
  - **CPU:** a block whose estimate decode failed far from decoding (a wrong level candidate, a hopeless block) is
    not tried a third time with the block average (`GQTOR_CE_NOAVG=3`). Blocks that came near still are, and at the
    clean threshold that rescues a few.
  - **Failed probes:** when the sender steps up a level above the one the receiver last advised (a probe), that
    burst no longer advises below the advice (`GQTOR_PROBEADV=2`). A failed probe's marginal blocks read low, and
    the link then sat a level low for a minute.
  - **Measured** (simulator, paired seeds, characters per minute): NVIS 25 dB +22 % (8 of 8 seeds), residential 10 dB
    +15 %, noisy urban 25 dB +6 % (24 pairs, 12/11), clean 25 dB +2 % (9 of 12), clean 6 and 14 dB unchanged.
  - Receive side only. `GQTOR_CE=0` turns it off; see [GQTor](gqtor.md), "The fast rungs' receiver, second pass".
- **An idle station listening for GQTor calls uses about 40 % less CPU under heavy static.** The call
  listener decoded its best candidates at every call level on every look, and under static every look
  finds candidates. Now each candidate first gets a presence score: the whole call frame's likelihood
  against noise, compared with the same score at other places in the look. Only the most frame-like
  candidates are decoded (`GQTOR_SCAN_GATE`). Successive looks also reuse the spectrogram rows they
  share (`GQTOR_SCAN_GRID`). Two idle stations on a Raspberry Pi 4 with 25 dB static: noisy urban
  272 % → 169 % of a core, NVIS 291 % → 168 %, residential 250 % → 148 %. Silent channel 57 % → 62 %.
  In replay the listener decoded the same calls at the same moments (153 call frames, none lost, from
  −16 dB clean to 25 dB static and over the New Mexico QRN recordings). In simulator A/B tests, call
  set-up time and success were unchanged on every channel, including near the floor. Links are not
  affected: the listener stops when a link comes up. `GQTOR_SCAN_GATE=0` and `GQTOR_SCAN_GRID=0`
  turn them off. See [GQTor](gqtor.md), "The idle listener's presence gate".

### Changed

- **Internal clean-up: 287 environment switches removed, no change in behaviour.** Every adopted fix had left
  the behaviour it replaced behind an environment switch (`..._OLD=1`, `..._NO_...=1`, `..._OFF=1`, or an
  experiment measured and not adopted) for its A/B test. Those switches and the code behind them are gone
  from the P1, P2 and P3 code (206), the unproto receivers (10), the audio and PTT code (4) and GQTor (67:
  its link layer, receiver and modem), so most of the protocol code has one path instead of two or three. The default behaviour is unchanged: two stations in lockstep
  through a seeded channel (P1, P2, P3 and unproto; clean, noisy, faded and off-frequency) send and receive
  the same samples, text and log lines as before, and the test suite gives the same results as before. A switch set in an
  old script now has no effect. Kept: tuning values, the switches the test suite uses (including its checks
  that the old behaviour still fails a regression test), and debug output. GQTor's switches whose A/B is still
  open stay, marked `[undecided]` in `signum --list-knobs`.
- **`signum --list-knobs`** prints every environment variable Signum still reads (458: tuning values, test
  hooks, debug output, paths) with its default, its value if set, and what it is for. They are registered in
  `src/knobs.hpp`; the rule for new ones is in the [developer notes](development.md#environment-knobs).

## 2.5.0 (2026-12-14)

### Improved

- **GQTor keeps up better under heavy static.** A look that decodes nothing keeps its audio, and the next look
  decoded all of it again. Now a fallback level that failed on a burst's chirp is not tried on that chirp again
  (`GQTOR_DEAD_MEM`), and each M-FSK search covers only audio it has not searched before (`GQTOR_FSK_INCR`).
  Replayed on a Raspberry Pi 4, the same decisions took 42-46 % less decode CPU on noisy urban and 3-17 % less on
  NVIS. Simulator, 60,000 characters in 200 s: noisy urban 25 dB +53 % (5 of 6, build VM, one core a link) and
  +75 % (7 of 8, Pi); NVIS 25 dB +40 % (5 of 6, VM) and unchanged on the Pi (4 of 8), where it spent a third
  less decode time; clean 14 dB unchanged. Receive side only. `GQTOR_DEAD_MEM=0` and `GQTOR_FSK_INCR=0` turn
  them off. See [GQTor](gqtor.md), "Decoding less under heavy static".
- **The waterfall shows your own transmission** while you are keyed (the audio Signum sends, scaled to its own peak) instead of a black band where the radio mutes its receiver.
- **The CPU temperature lamp is always lit:** green under 70 °C, amber from 70, red from 80 (it was dark below 70 °C, so it looked broken).
- **A shorter front panel.** The GQTor level lamps are columns in the same row as P1/P2/P3 (TX over RX), not three lines under them; the mode row sits beside the display, under the other lamps, from 1101 px up (on a screen 1640 px or wider the panel is wider too); narrower, it goes under the display: 620 → 457 px tall at 1920 px.

### New

- **`--rig-mode MODE[:PASSBAND]` and `--rig-power PERCENT`** keep the radio in its data mode, filter and RF POWER on every band, whoever moves it (Pat's QSY, the front panel): checked through rigctld when the frequency changes and every 30 s, set in standby only, each correction logged. Any radio Hamlib knows. (A radio left in CW on one band came back to Signum with a 500 Hz filter.)

### Fixed

- **P3 set-up under fast fading: a P3 link that connected and then delivered nothing (fix 288).** When the called
  station missed the caller's answer to its first reply and then read the caller's next letter (P, its fall-back)
  as a weak R, it took that R as "send the long level-1 packet", the answer the reference unit gives when the line
  is poor. The caller had asked for nothing of the kind and never looks for the long packet while setting up, and
  no later letter (P, then T every cycle) moved the called station off it: it sent the long packet until the
  2-minute set-up timeout. Measured: one natural stall in 69 links (polar flutter 25 dB, −100 Hz, seed 78039) was
  exactly this; with the misreading forced (test hooks `P3_TEST_B1_ANS_MISS=1 P3_TEST_B1_SOFT_R=2`) 6 of 6 links
  stalled before and 0 of 6 after on a clean channel, and 6 of 6 against 0 of 6 on polar flutter 25 dB (delivered
  in 17-32 s). Now a called station whose long packet went on an R read only weakly treats a T, S or P from the
  caller as proof the R was misread, leaves the long packet and follows the caller's fall-back from T or S. A
  clearly read R (the reference unit's letter) is untouched. `P3_SOFT_R_FB=0`: off.
- **P3 set-up: the caller now also looks for the called station's first packet above the level it expects
  (fix 287).** The caller lowers the level it expects on its own count of failed looks, while the called
  station steps down only on the letters it reads; under flutter the two parted with the called station sending
  faster than the caller was looking for, and its packets were not even tried (simulator, polar flutter: 13
  looks in 12 of 69 links at 25 dB, 6 in 30 links at 20 dB; one link went 6 cycles like this). Every level
  above the expected one, up to the one the caller asked for, is now decoded too, and a packet found there sets
  the level. Receive side only. Simulator, paired seeds: polar flutter 25 dB 68 pairs and 20 dB 30 pairs, no
  look left with the sender above the levels tried, delivery time unchanged (16.8 against 17.2 s, 18.8 against
  18.6 s), clean channel identical; with the called station's levels forced (SL2, SL2, then SL5) 28 s to 9 s.
  `P3_SU_ABOVE=0`: off.
- Both work against the SCS emulator as before (we call it, and it calls us).

## 2.4.0 (2026-12-14)

### Improved

- **GQTor chooses its speed with one model instead of a stack of rules.** The sending station keeps, for each
  level, the share of its frames the other station actually received, keeps lost acknowledgements apart from lost
  data, and picks the level that is expected to deliver the most text, probing faster levels with short bursts. It
  drops to the M-FSK floor only when OFDM is believed to be getting nothing through. Simulator, two independent
  batches: faster on every channel tested, for example noisy urban +149 %, residential +37 to +97 %, NVIS +18 to
  +80 %, polar flutter +38 %, clean 14 dB +15 %. Nothing changes on the air, so it works with any 2.3.0 station.
  `GQTOR_CTRL=0` restores the old rules. See [GQTor](gqtor.md), "The rung controller".
- GQTor M-FSK floor, optional: `GQTOR_MFSK_WF=2` makes the receiver re-measure each
  block's frequency offset from the whole block (every symbol, not only the 16 sync
  symbols). MF1 single blocks gain about 0.15 dB, but it costs about +31 % CPU for every
  M-FSK look, enough that idle stations on a busy PC reported the CPU as busy, so it is off
  by default.
- GQTor decodes less of what cannot decode under heavy static (simulator only): a fallback
  level whose first block's pilots are not there is skipped (`GQTOR_RHO_GATE`, under static
  only), and an M-FSK candidate that failed on the same audio in an earlier look is not
  decoded again (`GQTOR_FSK_NOREDO`). On 228 replayed windows the same decisions with 25-61 %
  fewer OFDM decodes; throughput at 25 dB noisy urban +6 %, NVIS +5 %, clean 14 dB unchanged
  (16/16/8 paired seeds, inside the spread). See [GQTor](gqtor.md).

### Fixed

- **A GQTor sender could go silent with text waiting.** Under static, a late reply sometimes acknowledged
  everything outstanding while our next burst was already on the air; if the following reply was lost, the
  reply timer found nothing outstanding and did nothing, and the text waited for the 25 s watchdog. The timer now
  sends the waiting text. Simulator: every silence over 20 s gone (4 in 32 links before). `GQTOR_TIMER_SEND=0`
  restores the old behaviour.
- **P3 connections under fast fading set up much faster.** While setting up a P3 link, the caller threw away
  the callee's answer whenever more than one of its 12 bits had faded, so under flutter it missed answer after
  answer (20 in a row, 26 s, in one run). In the set-up phase, where the callee has already answered and its
  timing is known, an answer with up to 3 faded bits now counts; it must still read cleanly and pass the tone
  signal-to-noise check. Simulator, mean connect time: polar flutter 33 to 22 s (48 links), NVIS 18 to 6 s,
  noisy urban 32 to 21 s, clean unchanged. `P1_SU_WEAK=1` restores the old rule.
- **The IC-7300 set-up gave Signum's rigctld the wrong CI-V rate.** It always wrote 115200, not the rate the
  radio answered at. On a radio set to 9600 the rigctld got no answer, reopened the port on every retry, and
  each open raised RTS, which keys the radio: the transmitter pulsed every 2 s. The set-up now writes the
  measured rate. If you ran the set-up on a radio whose CI-V USB Baud Rate is not Auto or 115200, check the
  `own-rigctld` line in your settings file.

## 2.3.0 (2026-12-13)

GQTor under heavy static, about twice as fast, and a deeper M-FSK floor. All
together, in the simulator at 25 dB (16 paired seeds each, characters per minute,
against 2.2.0's code on the same seeds): noisy urban 1,415 → 3,081 (+118 %, faster
on 14 of 16 seeds), NVIS 2,097 → 4,472 (+113 %, 15 of 16); clean 14 dB 33,918 →
38,679 (+14 %, 8 of 8). **The M-FSK floor's waveform changed: a 2.2.0 station
cannot decode 2.3.0's floor blocks** (see below).

**Improved**

- **GQTor: faster replies under static.** The receiver now decodes an OFDM burst
  before searching the same audio for the slow M-FSK floor frames (that search was
  three-quarters of its decode time). In the simulator the time from the peer's burst
  to its decode fell from about 1.4 s to 0.2–0.4 s (median), and throughput rose
  28 % on noisy urban and 51 % on NVIS at 25 dB and 10 % on a clean 14 dB channel.
  `GQTOR_OFDM_FIRST=0` restores the old order.
- **GQTor under heavy static: the data sender no longer keeps M-FSK floor timing after
  the acknowledging end has come back to OFDM acknowledgements.** A short acknowledgement
  now updates the level the sender has on record for its peer. In the simulator, at 25 dB,
  on 32 seeds per channel: noisy urban +11 %, NVIS +16 %. Neither gain is outside the
  run-to-run spread. Clean channels unchanged. `GQTOR_ACK_RUNG=0` turns it off.
- **GQTor: a deeper M-FSK floor (about 2 dB at MF1), and a new floor waveform.**
  The M-FSK levels now use an error-correcting code whose symbols are the tones
  themselves (a code over GF(16)) instead of a binary code, and the receiver now
  listens to the whole steady part of each tone, guard included. In the simulator a
  single MF1 block now decodes half the time at about −21.3 dB (was −19.4) and on
  Watterson fading it gained as well. Block lengths and every link timer are
  unchanged. **This changes what goes over the air at the floor: a 2.2.0 station
  cannot decode the new floor, so both ends need this version** (`GQTOR_MFSK_NB=0`
  on both ends brings back the 2.2.0 floor; `GQTOR_MFSK_WX=0` turns off the longer
  listening window, which works with any peer).
- **GQTor: the watchdog waits for a reply that may be on its way.** When a link
  makes no progress for the watchdog's limit, the sender used to step down at
  once, even with the peer's reply already on the air; it then keyed over that
  reply and spent about 40 s on one exchange at the M-FSK floor. It now waits,
  up to 10 s more, while the channel is busy, a heard burst is being decoded, or
  its own burst ended under 2 s ago. In the simulator under heavy static
  (25 dB) this gave noisy urban +15 % and NVIS and residential +2–3 %; small,
  but in the same direction on every channel. `GQTOR_WD_WAIT=0` turns it off.
- **GQTor: faster decoding of bursts the likely rung misses.** The other rungs are
  now tried on 3 threads at once instead of one after another, so the reply goes out
  about half a second sooner. In the simulator under heavy static: noisy urban +18 %,
  NVIS +19 %, residential +43 % (wide spread); clean channels unchanged.
  `GQTOR_PAR=1` turns it off.

**Fixed**

- **P3 set-up under fast fading: the caller never decoding the called station's first packets (fix 286).**
  About 1 P3 link in 100 on a polar-flutter channel connected and then delivered nothing until the 2-minute
  set-up timeout. The caller places its looks for the called station's first P3 packet from where the called
  station's B1 burst began, and searched only ±2 ms around that. When the low carrier's first pulses of the B1
  were in a fade, the caller found that carrier's first pulse two pulses late; the B1 words still matched
  (about 85 % of them fit, just over the bar) and the burst's start was taken 14–20 ms early (measured from the
  recordings: three stalled links, 14.4, 15.6 and 19.8 ms; healthy links within ±0.5 ms). Every packet the
  called station sent after that, at every speed level, lay outside the search, and both ends stepped down to
  level 1 for nothing. Two receive-side changes: (a) when the two carriers' first pulses are found more than
  1.25 pulses apart, the B1 words are also scored with each carrier's timing taken from the other's (fix 235's
  realignment, until now tried only when nothing matched) and the best fit sets the start
  (`P3_SU_REALIGN=0`: off; the cause is reconstructed from the recordings, and this change did not fire in
  the links run so far, so its effect is not yet measured); (b) failed looks for the first packet
  widen the timing search, every other look (the others stay ±2 ms on the matched lattice), by 5 ms per failed
  look up to ±30 ms (fix 219's search), so a misplaced start is found again (`P3_SU_WIDEN=0`: off;
  `P3_SU_WIDE_ALL=1`: every look wide, as first merged). What Signum transmits, and when, is unchanged; P1, P2
  and P3 stay compatible with SCS modems. Measured, polar flutter 25 dB: with the B1 start forced 15 ms early
  (test hook `P3_TEST_B1_SHIFT_MS=-15`, −100 Hz), 12 of 12 links stalled with the old code, 1 of 12 with every
  look wide and 2 of 12 with every other look wide; against the SCS emulator a B1 taken 14 ms early set up in
  8 s with the fix and only at level 1, 24 s later, without it, unshifted and 12 ms late links unchanged.
  Natural links, no forced offset (±100 Hz and 0 Hz): old code 4 stalls in 263, every look wide 5 in 263,
  every other look wide 3 in 600 (1 on the same 269 seeds). The natural rate is too low to show a difference. The stalls
  left are of other kinds: the callee's B1 data not decoded and the link falling to long level-1 packets that
  the callee then does not read, the callee answering the caller's next A1 (fix 271) and the caller then not
  decoding packets whose header it sees (header score 0.95–0.98), and the callee taking the caller's answer as
  R (fix 210). Each was seen with the old code too, and each is still open.

## 2.2.0 (2026-12-12)

**GQTor under heavy static, and a deeper M-FSK floor.** In the simulator GQTor moves about 30 % more text on NVIS
and noisy urban channels than 2.1.0, and its slowest level, MF1, decodes about 0.5 dB deeper. P1, P2 and P3 are
unchanged. GQTor is still alpha and off by default. The new burst-length signal is negotiated: against 2.1.0 a
link behaves as before.

**Improved**
- **GQTor M-FSK floor about 0.5 dB deeper (iterative demapping).** A failed M-FSK block is decoded again with the
  code's view of each symbol fed back to the tone demapper (BICM-ID). MF1 at −19 dB: 34 → 56 of 60 blocks; other
  M-FSK levels +0.2 to +0.6 dB. Receiver only, works with any peer. `GQTOR_MFSK_ID=0` turns it off.

**Fixed**
- **GQTor: no reply keyed into the rest of the peer's burst.** A fade or a static crash near a burst's end could
  make the receiver reply while blocks were still coming; the reply was lost and the sender waited out its timer.
  Each OFDM block now says how many blocks of the burst follow it, and a receiver that decoded any of them waits
  for the last. Both ends must have it (a link with 2.1.0 is unchanged). Simulator, 144 links: NVIS 25 dB +29 %
  and noisy urban 25 dB +32 %, collisions per link halved; clean and polar flutter unchanged. Under fading
  (dense pilots) the burst end is now computed from the longer dense block: NVIS a further +20 % (not conclusive).
- **GQTor: no reply into a burst the peer has already begun.** A late NAK or a delayed reply is held while there
  is an unread chirp in the receive audio, and dropped if the new burst made it stale. Simulator: collisions per
  link down a third on NVIS and noisy urban; throughput unchanged.
- **GQTor under heavy static: no drop to the M-FSK floor after a burst lost to a static crash.** One lost burst at
  SL5 made the receiver advise an M-FSK level, where every reply wait grows from ~3 s to ~24 s, although its recent
  decodes measured 6–10 dB. Now neither end goes to the floor while the peer's last decoded burst (within 30 s)
  measured 4 dB or better (`GQTOR_STATIC_HOLD=<dB>`, `off` for the old behaviour). Simulator: floor advice and
  watchdog resets cut about 3×. Throughput is unchanged within the spread (24 seeds each of noisy urban and NVIS
  25 dB). The sending end of a one-way transfer now measures the peer's S/N from its acknowledgements too; without
  that, the hold never applied on the sender (`GQTOR_ACK_SNR=0`: off).
- **GQTor's receiver uses far less CPU.** Under heavy static the two simulated stations spent more CPU decoding than
  the link lasted (202 s of decoding in 150 s). Two exact speedups: the chirp search correlates by FFT a block at a
  time instead of a dot product at every offset (22 % of the CPU → 4 %), and the M-FSK acquisition spectrogram
  transforms two real rows per complex FFT with a cached twiddle table. The decode time per look fell from 411 to
  ~160 ms on noisy urban 25 dB. Results are unchanged to rounding (a new test compares old and new on 19,008
  values). The LDPC decoder runs on a flattened copy of the code's graph (identical results). `GQTOR_FASTDSP=0`:
  the old code. On a Raspberry Pi 4 the same decode workload runs 2.4× faster (4.28 → 1.80 s).

## 2.1.0 (2026-12-11)

**Post-quantum encryption, and a second round of GQTor fixes from on-air testing.** P1, P2 and P3 stay
compatible with SCS modems (the P3 changes below are receive side only). GQTor is still alpha and off by
default.

**New**
- **Post-quantum encryption (PQC).** A hybrid Noise handshake, X25519 + ML-KEM-768, so a link stays private
  even against a future quantum computer, as long as either half holds. `--encryption-pq on`, `CRYPTO PQ ON`
  on the console, or the Post-quantum switch in the GUI's encryption settings. No fallback: if either station
  requires it, both must, or the link ends before any data is sent. Like the existing encryption it is only in
  a build made with `./configure --enable-pqc` (OpenSSL 3.5 or later); the release packages are built without
  encryption. Distributions with OpenSSL 3.0 (Ubuntu 24.04, Debian 12) need OpenSSL 3.5 built beside it
  ([Encryption](encryption.md#post-quantum-encryption-pqc)). Tested on the air bench (2026-12-11, IC-7300 and
  FT-817 a few feet apart): a first link (hybrid XX) and later links (hybrid IK) over
  GQTor and over P3, in both directions, 20 lines each, all delivered; the frames on the air carry no plaintext;
  a station requiring post-quantum against one that does not, either way round, ends the link with nothing sent in
  clear. The handshake adds about 10-35 s to a link on the bench.
- **Every encryption setting on every surface.** Plaintext compression is now in the GUI and the settings file;
  `CRYPTO STATUS` and the GUI show whether a link is post-quantum.

**GQTor, fixed** (each is described in [GQTor](gqtor.md)):
- Faster on good paths: the first burst of a link is answered at once; the QRT goes as short frames (a link
  ends in 3.7 s instead of 7.2 s); the peer's level is known from link-up; a sender whose queue empties no
  longer drops to the call's level. On the air bench the strong path's median went from ~17,600 to ~35,000
  characters a minute.
- A failed probe of a faster level answered by the peer's late NAK kept the sender resending at the failed level
  until the 25 s watchdog dropped the link to the floor. It now counts as a lost burst (simulator, clean 14 dB:
  ~15,000 to ~31,000 characters a minute, every run complete). `GQTOR_PROBE_NOPROG=0`: off.
- After a failed probe the receiver fell ~10 s behind, re-reading the dead burst at every capture cap, and the
  cap then cut the sender's next burst. A burst heard but not decoded on two looks is now passed over.
  Simulator, paired seeds: clean 14 dB +20 % (6/6), quiet rural 20 dB +34 %, quiet rural 25 dB +44 %, polar
  flutter 25 dB +28 % (48 pairs), residential 25 dB unchanged within its spread (36 pairs); no change on the air
  bench. About 1 skip in 7 passes over audio a later look could have decoded; the net is positive on every
  channel. `GQTOR_SKIP_DEAD=0`: off.
- An undecoded burst steps the advice down only once per advice sent (three looks at one burst could drop the
  peer from SL7 to MF5 in 5 s).
- Carrier sense and the end of a burst are judged by the band's contrast, not only the audio's power (fewer
  bursts sent over the peer's, fewer silences with neither radio keyed).
- A rung's failure count also holds against the peer's advice; the rung-failure back-off is off by default
  (on-air A/B, weak path: ~4,100 against ~1,200 characters a minute).
- The old OFDM SL1-SL4 floor rungs are retired; the M-FSK floor (MF1-MF5) replaces them.
- GUI: the speed-level lamp rows fit a 375 px screen; the GQMin field answers to `--gqtor-min`.

**On-air soaks of this version** (IC-7300 and FT-817 on 6 m, a few feet apart, 60 lines each): 26 of 26 runs
delivered every line, with no corrupted line and an orderly disconnect. Strong path 13,000-27,000 characters a
minute (SL9), weak path 7,000-13,500 (SL8), both ways at once 11,000-19,600 combined. 200 lines (~18,000
characters) on the final code: random text ~21,000-23,400 a minute strong, ~15,300 weak (was ~2,900 on the
12-10 build); English ~44,200 strong, ~31,200 weak (was ~4,600).

**Known issues in 2.1.0**
- **P3 calls on one bench pair stalled for an hour, then didn't.** P3 calls from the IC-7300 to the FT-817
  connected and delivered nothing in 13 of 13 runs one morning, then delivered every line in 10 of the next 11,
  with the same build, settings and frequency offset (~36 Hz). The only change between was a CAT frequency write
  to the FT-817. The cause is not known; it may be in the radio, not in Signum. Calls the other way worked
  throughout, and GQTor on the same path delivered every line in every run.
- **GQTor: a late NAK can collide with the sender's retransmit.** The receiver decides its late NAK at about the
  moment the sender's reply timer fires; now and then both key within ~0.15 s, too close for listen-before-talk,
  and the link waits for the 25 s watchdog (about 1 run in 12 on a clean 14 dB simulated channel). Holding the
  late NAK removes it but costs as much as it saves (`GQTOR_LATE_NAK_YIELD`, off). (A reply decided while our own
  burst is on the air is still dropped, but measured: it almost always carried nothing the burst on the air did
  not; `GQTOR_OWED`, off.)
- **GQTor under heavy static** (NVIS, noisy urban in the simulator) moves only a fraction of the text. The
  receiver decodes almost every burst it can read (30 of 31 in one recorded link); the time goes to silence while
  each station waits for the other (145 s of ~270 s). Work continues.
- **The simulator's clean 14 dB figure** is ~36,800 characters a minute, below the ~38,500 measured on 12-06
  (traced: see [GQTor](gqtor.md)).

**P3, fixed**
- **P3 callee's frequency correction (fix 285).** With the radios 33–40 Hz apart, a
  callee that heard the call below fix 145's 40 Hz did not shift its own transmit,
  while a Signum caller shifted its own by the full offset at once (fix 223). The
  callee averaged its call reading (before the caller's shift) with the set-up
  packet's (after it) and began every P3 link 17–19 Hz off. A set-up packet more than
  8 Hz from the call's reading now restarts the measurement. A reference caller moves
  its transmit gradually, so nothing changes against one. Verified on the air bench
  (the callee now starts at −0.75 Hz instead of +18). `P1_AFC_SETUP_RESTART=0`: the
  old averaging.

**P3 link set-up under fast fading** (receive side only: what Signum transmits, and when, is unchanged; P1, P2
and P3 stay compatible with SCS modems).
- **The called station's P3 accept read as "P1 only" (fix 283).** Read three bits early, the 12-bit P3 accept
  matches the P1-only answer on 8 of its 9 bits. Under flutter the caller took that misreading (score 0.76–0.79,
  22–39 ms ahead of where this callee's clear answers had landed) and set up P1 while the called station set up
  P3: connected, nothing delivered, a timeout after ~2 minutes. A weak answer (score under 0.95) more than 12 ms
  off this callee's clear answers is now not taken; the call goes on and the next answer is read. Real answers
  land within 6 ms. Simulator, polar flutter 25 dB, offsets 0/±100 Hz: the mismatch in 9 of 192 links before,
  0 of 192 after. A P1-only callee is still recognised (its answers are clear ones). `P1_TRACK_GATE=0`: as before.
- **Our request for long packets lost (fix 284).** When the sender misses our R and repeats the packet, the
  repeat is answered R again, and that R turns the sender to long packets. Signum had taken the repeat as "R not
  taken" and went on expecting short packets: the two ends then disagreed for the rest of the link (the receiver
  stepping its level down, the sender sending long packets nobody read). The switch now stays pending, both packet
  lengths are looked for. Checked against the reference unit's firmware on the emulator with the first R
  suppressed (`P3_TEST_R_MUTE=1`): the unit repeats, takes the second R and goes to long packets; with fix 284
  Signum follows, without it Signum asks for SL5, SL4, SL3 while the unit sends long packets. `P3_R_REPEAT_KEEP=0`:
  as before.
- Together, simulator, polar flutter 25 dB, 0/±100 Hz, 192 links per arm: links that connected and delivered
  nothing 12 before, 2 after. Calls to a P1-only station (24 links per arm) unchanged.
- Still open: about 1 P3 link in 100 under polar flutter 25 dB stalls with the caller decoding none of the
  called station's first P3 packets ([known issues](../../README.md#known-issues)).

## 2.0.0 (2026-12-10)

**GQTor, a fourth mode for Signum-to-Signum links (ALPHA, off by default).** Everything in 2.0.0-pre1 below,
plus the first round of fixes from on-air testing. P1, P2 and P3 behave as in 1.14.3 and stay compatible with
SCS modems. GQTor is still alpha: its waveform may change in a later version, and two different versions may
not form a GQTor link (they then stay on P1/P2/P3).

**First on-air tests (bench, 2026-12-10).** Two radios a few feet apart on 6 m (50,640 kHz), an IC-7300 at
minimum power and an FT-817 at its lowest, each on a short wire: real transmitters, receivers and AGC, no cables
or attenuators. 200 lines of text each way, every line intact:

| Text | Direction | Time | Rate | Highest level |
|---|---|---|---|---|
| Random | IC-7300 → FT-817 (strong) | 33 s | ≈33,300 characters/min | SL10 |
| English | IC-7300 → FT-817 (strong) | 23 s | ≈46,100 characters/min | SL10 |
| Random | FT-817 → IC-7300 (weak, ~9 dB) | 375 s | ≈2,900 characters/min | SL8 |
| English | FT-817 → IC-7300 (weak) | 230 s | ≈4,600 characters/min | SL8 |

Not yet tested on HF over a real distance.

**Fixed, from the on-air tests** (each is described in [GQTor](gqtor.md)):
- Both radios keying at once: the answerer of a direct call waits for the caller's first burst; a random
  back-off before a retransmit; no burst stacked behind one already on the air; a retransmit waits for a decode
  in flight; text typed on an idle link is sent only on a quiet channel.
- Long silences with neither radio keyed: carrier sense now follows the receiver's noise (an adaptive busy
  threshold, and a noise floor that follows the quiet noise up as well as down, read after the radio's
  transmit-to-receive recovery); the reply wait on a new link is sized for the level the link started at.
- Links dropped while both ends were alive: a receiver that cannot decode answers with a late NAK; a receiver
  follows a silent sender down to the M-FSK floor; a dead peer ends a link with data outstanding only after
  twice the idle limit.
- Disconnecting: `D` on an idle link sends the QRT at once; the QRT is acknowledged and repeated until it is;
  a QRT is never replaced by a later burst; a new link no longer re-reads the old one's QRT.
- Level choice: the advice from an M-FSK burst or call is capped at the lowest OFDM level; the sender drops into
  the M-FSK floor only on a second missed reply; a level that keeps failing waits longer before it is tried again.
- Direct calls work with SSID callsigns (`N0GQ-1`); a callsign pair that cannot be called directly goes to P1 at once.
- GQTor bursts are built on a worker thread, not the audio thread (a Raspberry Pi starved its audio loop).
- The P3 → GQTor upgrade starts at SL5 again (it had started at MF5 since 2026-12-07), and engages at 10 dB.
- M-FSK frames decode on a noiseless channel (Signum's own loopback paths).
- Front panel counters (characters in and out, per minute) count GQTor traffic.

**Radios:** the FT-817 set-up turns the Digirig's automatic gain control off and sets its capture volume
(it clipped received OFDM); leave the FT-817's own AGC on AUTO, not FAST (FAST cost ~5 dB on OFDM).

**Simulator:** `signum-simplex` models real radios: separate SNR each way, transmitter compression and phase
noise, transmit-to-receive recovery, receiver AGC, per-station frequency offset, key-up delay
([simulators](simulators.md)).

## 2.0.0-pre1 (pre-release, 2026-12-08)

**A pre-release, for testing.** It contains everything in 1.14.2 plus GQTor. P1, P2 and P3 behave as in 1.14.2
and stay compatible with SCS modems. Install it only if you want to try GQTor; stay on 1.14.x otherwise.

**New: GQTor, a fourth mode, Signum-to-Signum only (ALPHA, off by default).** When both stations run Signum
with GQTor turned on (`GQTor 1` or `MYLevel 4` in the console, or the GQTor toggle in the web GUI), a P3 link
upgrades itself to GQTor, or the two stations call each other in GQTor directly (`GQCall`). With any other
station, or with GQTor off at either end, the link stays P1/P2/P3 exactly as before. GQTor has:

- OFDM speed levels SL5 to SL14 (BPSK rate 1/4 up to 256-QAM) with LDPC coding, and below them a weak-signal
  M-FSK floor, MF1 to MF5 (7 to 226 bit/s, constant envelope), all with full ARQ. `GQMin` and `GQMax` set the
  slowest and fastest level a station will use; the default slowest is MF3, so MF1 and MF2 (minutes per
  message) are an explicit choice for emergency traffic.
- A receiver that tells the sender how good the channel is after every burst, so the speed follows the band
  burst by burst; frequency offsets up to about ±150 Hz between the two radios are measured and removed.
- Compression of the whole link's text, and the same encryption and signing as P3 links.
- In the simulator only (not yet on the air): about 4.7 times P3's speed on a clean, strong channel, nearly twice
  P3 on quiet rural and polar-flutter channels (1.7 to 1.9 times), and still moving text at −10 dB on the M-FSK floor, where P3
  cannot connect. See [GQTor](gqtor.md) for the tables.

**GQTor is alpha.** Its on-air waveform may change in any later version, and two stations on different
versions may not form a GQTor link (they then stay on P3). It has not yet been tested on the air or on a real
radio, and its CPU load on a Raspberry Pi 4 in a real link is not yet measured.

**Front panels show GQTor:** the web GUI (a GQTor lamp and the level each way, `P1/P2/P3/GQTor` in the title
row), the terminal panel (a GQTOR readout) and the LCD panel (a GQ lamp; the TX/RX windows show F1–F5 for the
M-FSK floor and 5–14 for SL5–SL14).

**Packaging:** `dist/package.sh --host=aarch64-linux-gnu` builds a Raspberry Pi package on a PC. Pre-release
versions are tagged `vX.Y.Z-preN` and packaged as `X.Y.Z~preN`, so the final release installs over them.

**Fix (also in 1.14.3): a P3 link to an SCS station could stall at level 1.** See 1.14.3.

**Known issue (all P3 links, also in 1.14.x):** under fast flutter, about 3 to 5 in 100 simulated P3 links
connect and then deliver nothing; to be fixed in a later release.

## 1.14.3 (2026-12-08)

**Fix: a P3 link to an SCS station could stall for good at speed level 1.** When the receiving station
refused our speed-up from level 1 with long packets (or the link fell back to level 1 long for any reason),
Signum resent the packet with its header toggle restarted the same way as at every other level. Level-1 long
packets carry that toggle differently, so the SCS station asked for the same packet again on every cycle
until the link timed out (seen on the air with a Winlink RMS: about 30 repeats over two minutes, then the
link was lost). The toggle now restarts the other way there. Checked against the SCS firmware in the emulator:
the packet is taken at once and the link speeds up again. `P3_SL1L_HDR_OLD=1` in the environment restores the
old behaviour.


## 1.14.2 (2026-12-07)

**Better P1 reception in static.** The P1 receiver (calls, P1 links, and the call part of every P2/P3 link)
now clips static crashes before it measures its tones. P1's FSK signal has a constant level, so a sample far
above the running level is noise; it is cut to three times that level. Nothing on the air changes, so links
with SCS modems are unaffected. In the simulator: P1 links under heavy static at 15 dB went from 1 to 4 of 4
connecting, and from about 760 to 1060 characters a minute under crash-shaped static; clean channels are
unchanged. `P1_CLIP=0` in the environment turns it off, `P1_CLIP=k` sets the factor.

Also in this release, off by default and for testing only: two P3 receive options for static,
`P3_WT_CAP` (limit how much one hit word can weigh) and `P3_MQ_CAP` (limit one copy's weight in memory ARQ).

The P2 station's source files were renamed after what each holds (no code change).

## 1.14.1 (2026-12-06)

**Fix: a short audio stall at the end of every link.** The station log (`--station-log`, on by default) wrote
its record for the link, and waited for it to reach the disk (`fsync`), in the audio loop. That wait took 50 to
380 ms on a fast machine and can take longer on an SD card. The sound card's playback queue (about 40 ms) ran
dry, and the restart could send a few milliseconds of stale audio just after the link ended (heard as a click
after an aborted tuning tone). The log is now written by a thread of its own, in the same order, and still
reaches the disk before Signum exits.

**Fix: Signum did not start with an IC-7300 and a second radio plugged in.** With `radio = auto` (the
default) and an IC-7300 plugged in next to an FT-891 or an FT-817's Digirig, Signum refused to choose and
exited; run as a service, it restarted every few seconds with no web page to say why. It now uses the
IC-7300 and the start log says so; `radio = ft891` or `radio = ft817` selects the other radio.

## 1.14.0 (2026-12-01)

**New: the Sync tab shows a live, per-file list instead of only an after-the-fact summary.** When a sync
starts, Signum lists every file it will move — one row each with a direction arrow (send / receive / delete /
new folder / rename), the name, the size, a **status** that advances queued → transferring → done (or *local* /
*skipped* / *failed*), and a per-file **ETA** projected from the current transfer rate. The file in flight is
highlighted, so you can watch a sync progress file by file. The overall bar, rate and ETA stay above it. The
session now emits a `plan` event (the file list) and `file` events (per-file status) over the WebSocket API.

## 1.13.4 (2026-12-01)

**Fix: the Sync tab's folder path now shows on page load, not only after clicking the tab.** 1.13.3 made the
page show each station's real sync folder, but it only updated when the Sync tab was opened — so a page that
loaded straight onto Sync (or an older cached page) kept showing the generic default. The GUI now asks for the
sync (and chat) state as soon as it connects. If you still see the old `~/.local/state/signum/sync/<CALL>/`
after updating, reload the page — a browser tab opened before 1.13.3 keeps running its old script.

## 1.13.3 (2026-12-01)

**Fix: the Sync tab showed the wrong folder and the folder did not exist yet.** The page hard-coded the sync
location as `~/.local/state/signum/sync/<CALL>/` for every station, ignoring `--sync-dir` — so two stations
(e.g. under `signum-loopback`) looked like they shared one directory. The sync state now reports the station's
real root and the GUI shows it, so each station shows its own folder. The sync root is also created at start
(and each peer's folder when you call or answer), so it exists and you can drop files in before the first
sync — previously nothing created it. The per-peer layout is unchanged: `<root>/<PEER>/` is the shared folder.

## 1.13.2 (2026-12-01)

**Fix: the web GUI would not connect and the front panel rendered wrong** (LEDs and the dot-matrix far too
small). A duplicate `const` declaration in the page script — introduced with the Sync tab in 1.12.0 — was a
parse error that stopped the whole page script before it ran, so neither the WebSocket connection nor the
JavaScript that sizes the panel ever started. Affected 1.12.0 through 1.13.1. The Sync tab's byte/time
formatters are renamed so they no longer collide with the existing ones.

## 1.13.1 (2026-12-01)

**New helper: `signum-pad-watch`** (installed beside `signum`) — reports how much unused one-time pad is left
for each OTP peer and warns when one is low, so you make and swap fresh pads before a link fails for want of
pad. It only reads the pad directory (never transmits, never touches a pad). `--low 1M` flags and exits
non-zero for any peer under the threshold; `--run CMD` runs your own notifier (Signal, e-mail, MQTT) once per
low peer; `--quiet` suits a cron job or timer. See [One-time pad](otp.md#watching-the-pad-signum-pad-watch).

## 1.13.0 (2026-12-01)

**New: a call-sign allow list for incoming calls.** `--allow-calls LIST` (a comma-separated list of call
signs; the SSID is ignored) makes Signum answer **incoming** calls only from those stations — a call from any
other is answered and then dropped at once (logged `[allow] incoming call from X refused`). Empty (the
default) answers any caller, and your own outgoing calls are never affected. A simple gate for an unattended,
internet-reachable station. Also in the settings file (`allow-calls = ...`).

## 1.12.0 (2026-12-01)

**New: built-in file sync (the Sync tab).** A per-peer folder kept identical at two stations over the radio
link, like a cloud folder — `~/.local/state/signum/sync/<PEER>/`. Either side adds, changes or deletes files;
a sync calls the other station (or waits for its call), compares both folders against the last agreed state,
and moves **only what changed, both ways**: a three-way merge (a file changed at both sides is kept twice as a
conflicted copy; an edit beats a deletion), content the other side already has taken from a **content cache**
by hash with no transfer, edits sent as **deltas**, the rest **compressed** (zlib or LZMA), every file
verified by its SHA-256 and written atomically. The **Sync tab** has a folder list, **Call & sync** (connects
on the radio's current frequency, like Chat's Call — a future version will use a per-station or time-of-day
frequency), **Listen for sync calls**, **Stop**, and a live **progress bar with bytes/rate/ETA** and the
sent/received/local counts.

It is **wire-compatible with [`hf-sync`](https://github.com/jfrancis42/hf-tools)** — verified end to end
against the real program (initial and incremental syncs leaving the two folders byte-identical) and over the
air between two Signums. Options: `--sync-dir DIR`, `--sync-listen [on|off]`. New chapter:
[File sync](sync.md). (Build note: the sync compression needs **liblzma** — `liblzma-dev` on Debian/Ubuntu/
Raspberry Pi OS, `xz` on Arch — in addition to zlib.)

## 1.11.1 (2026-12-01)

**Chat: the Call button connects from a typed or a selected call sign.** Pressing **Call** now places the
call on the **radio's current frequency** (a `C <callsign>`) when no link is up, using the call sign you typed
*or*, if the box is empty, the conversation you have selected in the list — so you can call a station straight
from its history. (Calling on a frequency designated per station, and a time-of-day schedule the two radios
step through together, are planned.)

## 1.11.0 (2026-12-01)

**New: a self-healing watchdog.** When Signum runs as a `Type=notify` systemd service with `WatchdogSec=`,
it sends a heartbeat from its **audio loop**; if that loop stalls — the process is alive but no longer
processing audio, as a **wedged sound card** can leave it — the heartbeats stop and systemd restarts the
service. This closes the one failure the existing self-healing did not cover (a lost sound card already makes
Signum exit, and it restarts its own `rigctld`). The heartbeat (`sd_notify`, no `libsystemd` dependency) is a
no-op when Signum is not run under such a service, so running it by hand is unchanged. The example
`signum.service` now sets `Type=notify` and `WatchdogSec=15`; see [Running — the self-healing
watchdog](running.md#the-self-healing-watchdog).

## 1.10.0 (2026-12-01)

**New: built-in keyboard-to-keyboard chat (the Chat tab).** Short text messages between two stations over the
link, the way phone texts work — one-to-one, named by call sign, kept per station and reloaded. A message
typed while no link is up waits queued and goes at the next connect; each shows what became of it (**queued →
sent → delivered**, or **failed** after several links with no acknowledgement), and incoming messages appear
as they arrive. **Call** a station or turn on **Listen for calls**; **Hang up** ends it gracefully. While a
chat is up Signum turns on automatic changeover so the link turns around for the other side's messages and
acknowledgements. Histories live under `$XDG_STATE_HOME/signum/chat` (one `chat.jsonl` per peer).

It is **wire-compatible with [`hf-chat`](https://github.com/jfrancis42/hf-tools)**: a Signum chat user and an
`hf-chat` user can talk to each other on the air (verified frame-exact and in a live session against the real
`hf-chat`). Options: `--chat-dir DIR`, `--chat-listen [on|off]`. New chapter: [Chat](chat.md). (Build note:
Signum now also needs **zlib** — `zlib1g-dev` on Debian/Ubuntu/Raspberry Pi OS, `zlib` on Arch — for the
chat framing.)

## 1.9.0 (2026-12-01)

**New: Signum runs its own `rigctld`, for any radio — no separate rigctld service to install.**
`--own-rigctld MODEL[:DEVICE[:BAUD[:CONF]]]` has Signum launch and supervise a Hamlib `rigctld` of its
own on `127.0.0.1:4532`, so Pat's frequency control (QSY) and the front-panel readout work with nothing
else to set up. It is **model-agnostic** — any radio Hamlib supports (`MODEL` from `rigctl -l`), not only
the ones Signum has a set-up for; `CONF` is Hamlib's `--set-conf` string. The rigctld dies with Signum and
is restarted if it exits; keying stays on the proven path (`rts:`/`civ:`), so this rigctld does CAT
frequency only and can share a single-port radio's one serial port with the keying.

The **IC-7300, FT-891 and FT-817 set-ups now write this for you** (`own-rigctld` + `rig-freq` in
`radio-NAME.conf`), replacing the hand-written `rigctld-*.service` units — which are no longer needed (the
examples stay in `dist/`, and a `.deb` upgrade retires an old one it finds so the two do not fight for the
port). The FT-817 moves from keying through rigctld to direct RTS keying plus this frequency-only rigctld,
which is lower latency; `--ft817-no-cat` keeps the keying-only set-up (frequency on the dial, no QSY). On a
radio whose single port carries both CAT and RTS keying (FT-817, IC-7300), the written conf holds RTS and
DTR low so the rigctld never keys the radio when it opens the port.

## 1.8.0 (2026-12-01)

**New: Yaesu FT-817 / FT-817ND / FT-818 support.** Signum now sets up an FT-817-family radio through a
[Digirig](https://digirig.net/) on the radio's rear **ACC** jack, the same way it handles the IC-7300 and
FT-891. `--detect-ft817` finds the Digirig/FT-817 and reads its frequency and mode over CAT, changing
nothing; `--configure-my-ft817-and-overwrite-its-settings` sets the operating mode to **DIG**, writes
`radio-ft817.conf` (the Digirig's sound card and **RTS keying** on the ACC jack's PTT pin), and sets
`radio = auto`. `--backup-ft817-settings` and `--restore-ft817-settings FILE` save and restore the
CAT-readable state. `radio = auto` now also recognises a lone Digirig (no FT-891, no IC-7300) as the FT-817.

The FT-817 speaks only the old **5-byte CAT protocol** (8N2), which can read/set frequency, mode and PTT
but has **no command to read or write the radio's menu** — unlike the FT-891's text CAT. So Signum does what
it safely can over CAT and lists the few menu items you set by hand once (chiefly **DIG MODE = `USER-U`**,
menu #26). Keying is the Digirig's **RTS** line, held low during set-up so reading never keys the radio.
Nothing undocumented is ever sent. New chapter: [Yaesu FT-817](radio-ft817.md).

## 1.7.1 (2026-12-01)

**New: a Prometheus `/metrics` endpoint.** `--metrics [ADDR:]PORT` turns on a small **read-only** HTTP
endpoint that answers `GET /metrics` in the Prometheus text format, so a monitoring system — LibreNMS,
Prometheus, or a plain `curl` — can watch the modem. It exposes the link (state, role, speed level, SNR,
transmitting, channel busy, bytes buffered), cumulative throughput and link count, the CPU-health state and
its load-event counters (the "xruns"), the stuck-key count, the sound-card clock-error warning, and whether
real-time priority and the pinned clock are in place. It cannot key the radio or change a setting, so it is
safe to bind to the LAN (`--metrics 0.0.0.0:9839`); a bare port binds `127.0.0.1`. **Off by default.** Also
in the settings file (`metrics = ...`) and on the GUI's Configure tab. New chapter:
[Monitoring with LibreNMS](monitoring.md); and [the metrics
endpoint](connections.md#the-metrics-endpoint-prometheus---metrics-addrport).

## 1.7.0 (2026-12-01)

**New: an ARDOP host interface.** Programs written for an
[ARDOP](https://github.com/pflarue/ardop) TNC can now drive Signum — Pat's `ardop` transport and
anything that speaks an ARDOP TNC's host protocol. ARDOP is the **open** connected-mode ARQ host
protocol, so this is the open counterpart of the VARA-style interface: a command channel on **8515**
(CR-terminated ASCII — a set echoes `CMD now VALUE`, a query `CMD VALUE`, an error `FAULT <text>`)
and the link's data, framed, on **8516** (`[length][data]` out, `[length]["ARQ"][data]` in, as an
ARDOP TNC does). Over the air nothing changes — the links are still P1, P2 and P3, so the far station
must be a P1/P2/P3 station, not an ARDOP one. As with the VARA interface, an ARDOP client can
**answer calls**, so Pat can be a peer-to-peer listener (`pat --listen ardop http`). The commands
Signum takes include `MYCALL`, `GRIDSQUARE`, `ARQBW` (200/500/1000/2000 Hz), `PROTOCOLMODE`,
`LISTEN`, `ARQCALL`, `DISCONNECT`/`ABORT` and `STATE`; `ARQBW` ≤ 500 limits a link to P2. New options
`--ardop`, `--ardop-bind` and `--ardop-ptt`, also in the settings file and on the GUI's Configure
tab. The ARDOP and VARA interfaces can both be on at once. New chapter section:
[The ARDOP interface](connections.md#the-ardop-interface-ports-8515-and-8516).

## 1.6.0 (2026-11-30)

**New: one-time-pad encryption (OTP).** A second encryption mode, `--encryption otp`, that protects a link with
a shared file of truly random bytes instead of AES and a key exchange. Used correctly it is
**information-theoretically secure** — no amount of computing power recovers the message. Each pad is split so the
two directions use disjoint halves (never a "two-time pad"), a pad is agreed per link and **marked used on disk
before any data is sent** (so a crash can only waste a pad, never reuse one), a used pad is always refused, and
every record carries a one-time (Wegman-Carter) authentication tag. When the pad runs out the link ends — and,
exactly like the AES mode, **it never falls back to clear text**. Make and exchange pads with
`signum --make-pad <peer>` (system CSPRNG, or bring your own from a hardware source), kept per peer in
`--pad-dir` (default `~/.config/signum/pads`). All three front ends — GUI, TUI and LCD — show the OTP state, the
agreed pad and how much is left. Like AES, OTP is **illegal on the amateur bands**, needs the `NOT-AMATEUR`
acknowledgement, is Signum-to-Signum only, and is built only with `./configure --enable-encryption`. New chapter:
[One-time-pad encryption](otp.md); options `--encryption otp`, `--pad-dir`, `--make-pad`
([options](options.md#encryption)).

## 1.5.0 (2026-11-30)

**New: listen to the radio from the web GUI.** A **Listen** button on the waterfall card streams the modem's
received audio to your browser, so you can hear the band from anywhere the GUI reaches — no extra software, no
second connection to the radio. The audio is [Opus](https://opus-codec.org/)-encoded on demand (nothing is sent
until you press Listen, so it costs nothing otherwise), carried as binary WebSocket frames, and played through
the Web Audio API with a small jitter buffer. The decoder is vendored into the page, so it works offline on the
Raspberry Pi's browser as well as the desktop ([Listen](gui.md#status-tab)).

**New dependency: Opus.** `libopus` — `libopus0` at run time (Debian, Ubuntu, Raspberry Pi OS, Mint; Fedora
`opus`; Arch `opus`), `libopus-dev` to build. It installs in one line everywhere Signum runs, and `./configure`
checks for it. The `.deb` depends on it automatically.

## 1.4.0 (2026-11-30)

**New: a GPS status lamp on the front panel.** A lamp on the LCD and the web GUI, just left of the CPU lamp,
from gpsd: **red** no GPS (gpsd unreachable or no receiver), **yellow** a receiver but no lock, **green**
locked. `--gps` turns it on (default `127.0.0.1:2947`, or a `HOST:PORT`; `off` to turn it off). Pairs with
`signum-gps-time-setup` ([`--gps`](options.md#audio-and-radio)).

**New: a persistent station log.** `--station-log` (on by default) appends one JSON line per link to
`~/.local/state/signum/stationlog.jsonl`: the start and end (UTC), the duration, the other station,
caller/callee, whether it connected, the speed-level range, the frequency (with `--rig-freq` or `--ptt rig:`),
the SNR range, and the bytes each way. A grep-able log book that survives restarts, appended and `fsync`'d as
each link ends; `off` turns it off. The web GUI's **Links** list still shows this run's links live
([`--station-log`](options.md#logging-and-events)).

**New: an event/notification hook.** `--on-event CMD` runs a command on a link event — `connected <call>
<plevel>`, `disconnected <call>`, `incoming <call>`, `stuck-key`, `cpu-starved` — so Signum can drive any
notifier (a webhook, Signal, MQTT, a lamp) without that living in Signum. It runs non-blocking and off the
audio loop (a worker thread forks and execs `CMD`), so a slow notifier never delays the modem
([`--on-event`](options.md#logging-and-events)).

## 1.3.0 (2026-11-30)

**New: a second radio — the Yaesu FT-891 with a Digirig.** Signum now sets up an FT-891 for you, the way it
already does an IC-7300 ([Yaesu FT-891](radio-ft891.md)).

- `signum --configure-my-ft891-and-overwrite-its-settings` reads **every** setting the radio has, saves them
  all to a backup, then sets it up for Signum over CAT (plain USB, the rear DATA jack, the filters, DSP off),
  each change read back. It writes the radio's own options to `radio-ft891.conf` and `radio = auto` to the
  settings file. `--detect-ft891`, `--backup-ft891-settings` and `--restore-ft891-settings` round it out.
- Tested on the air: P3 Winlink links through a gateway, with Pat setting the frequency through a new example
  `rigctld-ft891.service`.
- It uses plain **USB**, not DATA-USB, on purpose — DATA-USB's OTHER SHIFT moves the carrier off the dial
  ([why](radio-ft891.md#why-usb-and-not-data-usb)).

**New: more than one radio.** `radio = auto` (or `--radio`) uses the settings of the radio plugged in, each
radio's own options in `radio-NAME.conf` beside the settings file, so swapping an IC-7300 for an FT-891 needs
only a restart ([More than one radio](options.md#more-than-one-radio)). New `--alsa-mixer` sets a sound card's
mixer at every start (a Digirig forgets its gains when unplugged), and `--rig-freq` reads the front panel's
radio kHz from rigctld for a radio keyed another way (RTS), so the GUI shows the frequency without `--ptt rig:`.

**New: the clock from GPS in the field.** `signum-gps-time-setup` (opt-in) sets up chrony and gpsd so the clock
comes from the network when there is one and from a USB GPS when there is not — for a field station with no
internet and no clock battery ([The clock](running.md#the-clock-network-first-gps-when-there-is-none)).

**The LCD front panel** now shows the **UTC and local** clocks side by side, in a bright **VFD blue** that reads
far more easily than the old red ([The LCD front panel](lcd.md)).

**Fixed: a slow sound card's clock drift.** A card whose playback runs at a different rate than its capture (a
Digirig's C-Media chip drifts ~130 ppm) made the transmit/receive round trip grow over a long session, until
links failed. Signum now holds the playback queue at the measured round trip, continuously, for any device —
it dropped or added about a millisecond a minute on the bench and kept the round trip flat.



**New: a front panel on a 3.5" SPI LCD.** `signum-panel` shows the GUI's
front panel, cut down and with the same look, on a 480x320 ILI9488 screen
wired to a Raspberry Pi's SPI bus ([The LCD front panel](lcd.md),
[wiring and first start](display.md)).

- It shows your call, the UTC clock, the CPU health and TNC lamps, and the
  two-line display. It also shows the Channel, Link, RX audio and mode
  lamps, the TX and RX speed levels, quality, frequency offset, and the CPU
  temperature with a warning lamp. In an encryption build, it shows the
  encryption state with the SAS.
- It is a separate program, a WebSocket client like the GUI and the TUI, so
  it cannot slow the modem down. It sends the screen only what changed.
- `--sim [ADDR:]PORT` shows the same pixels in a browser, and `--demo` shows
  made-up states without Signum.
- The `.deb` installs `signum-panel.service`, enabled but idle until
  `/etc/default/signum-panel` sets its options. It runs as a new system user
  `signum-panel` in the `spi` and `gpio` groups. The `.deb` now recommends
  `python3-pil` and `fonts-dejavu-core`.

Also: the README shows the screen and has a VARA compatibility table. No
change to the modem.

## 1.1.0 (2026-11-28)

**New: a VARA-style host interface.** Programs written for VARA HF drive
Signum through VARA's TCP ports: commands on 8300, data on 8301
([the VARA-style interface](connections.md#the-vara-style-interface-ports-8300-and-8301)).

- Over the air the links are still P1, P2 and P3. A station running VARA
  does not hear Signum.
- Pat can answer calls in these modes through its `varahf` driver, which its
  `pactor` driver cannot do.
- While a VARA program is connected, Signum behaves as VARA does. Calls are
  answered only after `LISTEN ON`, automatic changeover is on, no connect
  text is sent, `MYCALL` sets the call, and `BW500` limits links to P2.
  Everything is put back when the program disconnects.
- New options `--vara`, `--vara-bind` and `--vara-ptt`, also in the settings
  file and on the GUI's Configure tab.

Fixed:

- `signum-loopback` failed at once in a build without encryption (the
  default, and the 1.0.2 packages) with `unknown argument --key-dir`.
- `signum-loopback` gives station A VARA ports 8300/8301 and station B
  8302/8303.

## 1.0.2 (2026-11-27)

- **Real-time priority under an rtprio limit.** Without capabilities,
  Signum used to get real-time priority only if the user's rtprio limit was
  80 or more, and none at all otherwise. It now takes what the limit allows,
  with the decoders one below it, and says so in the log.
- **Locked memory only when it is safe.** Later memory is locked only with
  `cap_ipc_lock` or an unlimited memlock limit. Under a small limit, a new
  thread's stack could otherwise fail to start.
- **Ready-built packages:** a `.deb` and a tarball for 64-bit x86 and ARM,
  with the debug symbols in a separate file. They are installed and tested on
  Debian 12 and 13, Ubuntu 22.04 and 24.04, and Fedora before each release.

## 1.0.1 (2026-11-26)

Fixed:

- **The busy detector held busy too long after a strong signal:** 6 to 8 s
  instead of the 3.75 s hang. It now clears 4.3 s after a signal ends, at
  any level. Digital silence after a signal no longer counts as a signal.
  The detection threshold and onset are unchanged.
- The build has no compiler warnings.

## 1.0.0 (2026-11-26)

The first public release:

- P1, P2 and P3 ARQ links at every speed level, with short and long packets,
  Huffman and PMC compression, memory ARQ, automatic speed changes,
  break-in and changeover.
- Automatic changeover (`PDuplex 1`) for gateways and peer-to-peer
  listeners. Unproto in every mode, and Listen mode.
- A host-mode serial port for Pat and other host programs: terminal mode
  with the classic commands, and WA8DED host mode with and without CRC.
- The browser GUI with a hardware-style front panel, the terminal front
  panel (TUI), telnet, a WebSocket command shell and a JSON WebSocket API.
- PTT by RTS, DTR, Icom CI-V or rigctld, with a key-down watchdog.
  Optional tuning before each call.
- One-step IC-7300 set-up, and self-calibration of the audio path's timing
  and the sound card's clock.
- Real-time priority, the CPU clock held up during links, the CPU health
  lamp, and adaptive CPU features for small computers.
- Optional encryption between two Signums, for non-amateur use only.
- Detection of a Signum at the other end, and `signum-loopback` for trying
  it without a radio.
