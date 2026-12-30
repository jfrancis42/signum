# Known issues

What is known to be wrong, partly fixed or untested in this release. The README lists the short
version; this page keeps the detail. Each item says what was measured and where (simulator or the air).

- **P3 link set-up under fast fading.** In the simulator, a few percent
  of P3 links on a polar-flutter channel (25 dB) used to connect but
  never finish setting up, delivering nothing until they timed out
  (~2 minutes). The most common cause, the caller reading the called
  station's P3 accept as "P1 only", is fixed (receive side only; see
  the [release history](releases.md)). The commonest remaining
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
  be ruled out, and none of this has been seen on the air. A sweep of
  two-way chat (2026-12-29, 288 links, 8-16 dB) found two more, both
  fixed: the caller reading the called station's S as a weak R and
  sending long level-1 packets it could not read (fix 306), and the
  called station never taking the caller's fall-back P because it read
  it only weakly (fix 307). A sender that misreads a plain
  acknowledgement as R later in the link (not in set-up) is not covered
  by fix 306; it has not been seen.
- **P3 calls on one bench radio pair.** On the air bench, P3 calls from
  an IC-7300 to an FT-817 connected and delivered nothing in 13 of 13
  runs one morning, then every line in 10 of the next 11, with nothing
  changed but a CAT frequency write to the FT-817. The cause is not
  known and may be in the radio. GQTor on the same path delivered
  every line in every run.
- **GQTor: two stations calling each other at the same moment.** Since fix 360 a station that hears the
  station it is calling call it too lets the lower call sign answer, so the two link at once (simulator: calls
  5 s apart linked in 15 s, where before both gave up and fell back to P1 after about a minute). Calls that
  start within about 3 s of each other still key over each other every call cycle, neither is heard, and both
  fall back to P1, as before. Spreading the call timing would fix that, but the called station's repeated
  answers rely on the caller's fixed cycle, so it is not done yet.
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
  batches, against 4 in 159 without). Since fixes 350-353
  (2026-12-30) far fewer late NAKs are sent at all (the burst-length
  fix had broken memory ARQ on long bursts: 15 late NAKs in 64 links
  of static, 7 with fix 350), and stations no longer key into a burst
  they should have heard (both stations keyed 49 times in 112
  simulated links before, twice after). The race itself is not fixed:
  with a simulated receiver whose decode lags (0.15 s for each second
  of audio) two stations still key within 0.15 s of each other in
  about 1 link in 8 under heavy static (6 in 48, the same with and
  without the fixes); four of the six were under 40 ms apart, which
  no listening can catch. All of this is simulator only.
- **GQTor under heavy static** (NVIS, noisy urban, in the simulator)
  still moves only part of a 60,000-character text in 200 s, although
  2.3.0 moves about twice what 2.2.0 did. 2.5.0's receiver no
  longer decodes the same failed audio twice, which helps noisy urban
  most (+53 % to +75 %). Since 2.6.0 the steady-line canceller also
  learns under static, which moves noisy urban another +46 %
  ([GQTor](gqtor.md), "Heavy static"). Since 2.7.0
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
  [IC-7300 chapter](radio-ic7300.md)).
- **The M-FSK floor changed in 2.3.0.** A 2.2.0 station cannot decode a
  2.3.0 station's MF1–MF5 blocks, and the other way round: both ends need
  2.3.0, or `GQTOR_MFSK_NB=0` on the newer end.
