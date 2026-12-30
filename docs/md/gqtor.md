# GQTor (ALPHA)

> **Alpha quality.** GQTor is new in Signum 2.0.0 and is **experimental**.
> It is **disabled by default** and is **not yet verified on the air** — the
> performance figures below are design targets from modelling and simulation,
> not measured on-air results. Enable it only for testing, and expect it to
> change. It is **Signum-to-Signum only** and always falls back to P1/P2/P3
> with any other station, so turning it on cannot break compatibility.
>
> **No cross-version compatibility during alpha.** While GQTor is in alpha its
> on-air waveform **may change between Signum versions without notice** — two
> stations running **different versions are not guaranteed to interoperate on
> GQTor**, and a GQTor link may simply fail to form or fall back to P3 if the
> versions differ. (P1/P2/P3 are unaffected — they stay bit-compatible across
> versions and with the reference hardware, always.) Do not rely on GQTor
> interop across versions until it leaves alpha. **Once GQTor is declared
> stable, the waveform freezes** and will change only rarely and **compatibly**.
> This churn is a key reason GQTor is **off by default**: an operator turning it
> on is opting into a moving target, not a frozen standard.
>
> **Design priority: reliability first, speed second.** The goal is a rock-solid
> all-around mode; raw speed is improved over time. GQTor therefore engages at a
> **robust rung** matched to the channel (never its fastest rung by default), and
> its receiver tracks fading. The fastest rungs are earned as adaptation matures.

## What GQTor is

GQTor is a fourth mode alongside P1, P2 and P3. P1/P2/P3 stay bit-compatible
with the reference hardware; GQTor deliberately drops that constraint — so it
is used **only when both ends are Signum** — to go faster and to stay alive in
worse conditions than the PACTOR family can. The two stations detect each other
as Signum and negotiate the best mode and speed they share; against a hardware
modem (or an older Signum without GQTor) they simply use P1/P2/P3 as before.

What it adds over P3:

- **Modern LDPC error-correction coding** (stronger than the classic
  convolutional code), with up to four codewords sharing one block.
- **Higher-order modulation** (up to 256-QAM) for speed when conditions allow,
  and BPSK rate 1/4 across the whole band for when they don't.
- **Fade tracking** — the receiver interpolates each carrier's channel estimate
  across the frame's pilots, so the equalizer follows a fading channel instead
  of assuming it stands still, and under fast fading it asks the sender for
  pilots three times as often (see [The link layer](#the-link-layer)).
- **Per-carrier noise weighting** — a carrier under an interferer is trusted
  less — and an automatic notch for a steady carrier that would otherwise
  dominate a tone.
- **Impulse blanking when the burst is impulsive** (static crashes), detected per
  burst and otherwise left off.
- **Compression**: one deflate stream per link, so later text is compressed
  against earlier text.
- **A direct call between Signum stations** — no P1/P3 phase at all (see
  [Calling with GQTor](#calling-with-gqtor)).
- **A speed ladder** that the link moves along burst by burst, from BPSK rate 1/4
  to 256-QAM rate 0.85.

## No changeover on a GQTor link

Unlike P1/P2/P3 — where one station sends at a time and you press **Ctrl-Y**
(changeover) to take your turn — **GQTor is a connected two-way data link: both
stations can send at any time** and the link interleaves the traffic for you. So
on a GQTor link you simply type; there is **no changeover, and Ctrl-Y is not
needed**. A changeover or break-in key sent while GQTor is engaged (Ctrl-Y, the
host `%O`/`%I`) is accepted and harmlessly ignored, so host software that expects
an SCS PACTOR modem keeps working. When the link is on P1/P2/P3 (before any
upgrade, or with a non-Signum station) the normal Ctrl-Y turn-taking applies as
always.

## Enabling it

GQTor is **off by default**. Turn it on only when you want to test it.

- **Console / terminal:** `GQTor 1` enables it, `GQTor 0` disables it (the
  default). When enabled, a Signum-to-Signum link may step up to GQTor; with any
  other station the link stays P1/P2/P3.
- **`MYLevel 4`** is the same switch: GQTor is the level above P3, so
  `MYLevel 4` (or `--mylevel 4`, or `mylevel 4` in the settings file) allows P3
  *and* GQTor, and `MYLevel 3` or lower turns GQTor off — as on a reference modem,
  `MYLevel` is the highest level the station will run. `MYLevel` reads back 4
  while GQTor is on.
- **Web GUI:** a **GQTor** toggle on the Configure tab (also **off by default**),
  and a **GQTor** button on the Highest level (MYLevel) row; they are the same setting.
- **`GQCall OFF|KNOWN|ALWAYS|ONLY`** chooses how a call is placed (below; default
  `KNOWN`). Also `--gqtor-call` and `--gqtor-only` on the command line and
  `gqtor-call` / `gqtor-only` in the settings file.
- **`GQMax N`** caps the GQTor speed level at **SL N** (`GQMax 0`, the default,
  is no cap; the slowest usable cap is SL5). It limits the ladder this station
  offers, so both ends stay at or below it — the lower of the two stations' caps
  wins. It takes effect from the **next** link (the ladder is agreed once per
  link). Also a **GQMax** field on the Configure tab and the `gqmax` key of the WebSocket `config` message; it has no command-line option or settings-file line, so it starts at 0 each time.
- **`GQMIn N`** sets the **slowest** level: the
  M-FSK floor rung **MF N** (1-5; `GQMIn 6` leaves the M-FSK rungs out, so the ladder
  starts at SL5). The default is **MF3** (about 56 bit/s): a station that carries mail
  should not drop to a level where one message takes half an hour. Set `GQMIn 1` or
  `GQMIn 2` for emergency traffic on a very weak path. Like `GQMax` it limits the ladder
  this station offers, so the agreed ladder is the overlap of the two stations' ranges
  (if they do not overlap, the link stays on P3), and it takes effect from the next
  link. A direct call goes out at the CALL frame of this station's own slowest rung, so a
  call is never slower than the caller allows; a listening station decodes the CALL frames
  of every rung it accepts. Also `--gqtor-min N` on the command line, `gqtor-min` in the
  settings file, a **GQMin** field on the Configure tab and the `gqmin` key of the WebSocket `config` message.
- **Several blocks per turn at the M-FSK floor** (developers, `GQTOR_MF_WINDOW=N`, both
  ends the same; default 3, `GQTOR_MF_WINDOW=1` for one). At an MF rung the sender puts up to N blocks back to back in
  one transmission. The receiver cannot hear where a transmission ends below 0 dB, so
  after a block that is full of data it waits for the next block's slot before it
  answers (it answers at once after a part-full block, an ack, or the N-th block), and
  acknowledges everything that arrived, gaps included, in one reply. Measured in the
  simulator (4 seeds, 400 s, 2026-12-07), clean channel, characters a minute with
  N = 1 / 3: +2 dB 954 / 1631, 0 dB 840 / 1620, -2 dB 577 / 1249, -6 dB 474 / 802,
  -10 dB 344 / 453; fading channels at +4 dB unchanged within the seed spread (they
  spend most of the time on OFDM levels). The cost: a transmission that ends with a
  full block keeps the receiver waiting one block slot before it answers.
- **Speed adaptation (on whenever GQTor is, since 2026-12-06).** The sender picks a
  level for every burst from what the receiver measures (see
  [The link layer](#the-link-layer)); every figure under
  [Performance](#performance--measured-in-the-simulator-not-yet-on-air) was measured
  with it. `GQTOR_ADAPT=0` in the environment turns it off (testing): the link then
  stays on its entry level (SL5, about 1.5 kbit/s) for the whole link.
- **`GQWindow N`** fixes the number of blocks per burst (testing); `GQWindow 0`, the
  default, sizes each burst from the channel: about 4 s of blocks at its level, growing
  by 2 s after every 3 bursts acknowledged in full, up to 8 s, and 2 s shorter after a
  burst that loses a block, down to 4 s (up to 40 blocks either way). Growing
  faster was measured and is worse: after 2 or 1 clean bursts instead of 3, quiet
  rural 20-25 dB lost 23-42 % (longer bursts walked into the next fade); only clean
  40 dB (+1-2 %) and polar flutter (+20-36 %) gained (3 runs each, 120,000
  characters, 2026-12-06). `GQTOR_GROW=n` sets the count, for testing. Until
  2026-12-06 a lossy burst went straight back to 4 s; stepping down measured +10 % on
  clean 14 dB and the same elsewhere.
- **Chat mode** (`GQChat 1`, or the **GQChat** toggle on the Configure tab; off by
  default): a low-latency profile for interactive keyboard-to-keyboard work. When on,
  an upgraded link is held at a **robust** rung (good sensitivity, lower latency)
  instead of climbing to the fastest — responsiveness and SNR over raw speed, which is
  what chat wants; with adaptation on it may step down from there in a fade, never
  above it. Off (the default) is the bulk/throughput profile: with adaptation on, the
  link climbs to the fastest rung the channel allows.

  > **Set chat mode before the link upgrades to GQTor.** The rung is chosen once, when
  > the link upgrades, from each station's chat setting at that moment, and **both
  > stations should have the same setting**. Toggling GQChat *after* a link has already
  > upgraded does **not** change that link's rung (and a mismatch between the two ends
  > is not yet reconciled). Set it the way you want before connecting (or before the
  > upgrade), or drop and remake the link to change it. Coordinated and mid-link rung
  > changes are planned.

## Calling with GQTor

With GQTor on, a call can skip P1 and P3 altogether. The calling station sends
**CALL** bursts at SL5 (BPSK rate 1/4 across the band, one block behind the chirp,
about 1.6 s) every 5 s. A station in Listen with GQTor on scans for them; when one
is for its callsign it answers with an **ANSWER** burst and the link is up as a
GQTor link. The CALL goes at the slowest rung offered, since nothing is known about the channel yet: with
the M-FSK floor on (the default, `--gqtor-min 3`) that is the floor rung MF3, not SL5; SL5 only with
`--gqtor-min 6` (no floor). The SL5 figures in this paragraph are for that case.
The ANSWER goes at SL8 (0.35 s) when the CALL arrived strong enough for SL10, at SL7
(0.7 s) when it was good for SL8, and otherwise at SL5 (1.5 s); a CALL repeated
after an ANSWER (the caller missed it) is answered at SL5. On a clean channel the
link is up about 2.8 s after the first CALL instead of 4 s (simulator, 2026-12-06).
Builds from before 2026-12-06 cannot
call or answer this one (new call version, and a new SL5 code, below): both ends
need the same build while GQTor is alpha. Both frames carry
the two callsigns and the sender's speed ladder, and the ANSWER carries the level
the answering station measured the CALL good for, so the first data burst goes
out at that level instead of climbing from the bottom (never SL7b, which needs two
bursts of a steady channel first). If the caller does not hear the ANSWER it
keeps calling and then falls back to P1; the answering station drops back to
listening when it has heard nothing from the caller for 22 s after its last
ANSWER, so it is listening again when that P1 call comes. Encryption, signing and
the capability marker work exactly as on any other link.

**Two stations calling each other (fix 360, 2026-12-30).** A station that is calling another and hears
that station's CALL for it used to ignore it as "busy", and the other did the same, until both gave up and
fell back to P1 (the loopback lost about 45 s when a schedule and an operator called at once). Now the
lower call sign (compared in capitals) drops its own call and answers, if it takes calls at all (Listen
on), and the higher one keeps calling and takes that ANSWER; both decide the same way from the same two
calls, so nothing new goes on the air. Calls that start within about 3 s of each other still key over
each other every cycle and fall back to P1, as before ([known issues](known-issues.md)).
`GQTOR_CROSS_OLD=1`: as before.

**A missed ANSWER is answered again (fixed 2026-12-17).** The answering station's
link listens for a repeated CALL until the caller's first burst arrives, and answers
it again. With an M-FSK CALL that never worked: the link's frame check read the CALL
as a compact data frame, its CRC (XORed so a CALL is never taken for data) failed,
and the repeat was taken for an undecodable burst of the caller's, which also
counted as "the caller has been heard", so the answering station stayed on a dead
link. One missed ANSWER therefore cost the whole call: the caller called three more
times, fell back to P1, and the answering station was not listening for it (simulator,
the caller made to miss its first ANSWER: 4 of 4 runs connected only through P1,
~98 s after the call; with the fix 8 of 8 connected as a direct GQTor link on the
second CALL, 25-28 s). And the caller sends its next CALL (or gives up for P1) only
once its scanner has decoded the audio up to when that CALL was due, waiting at
most one CALL frame: on a busy CPU a look could still be decoding the ANSWER when the
CALL timer fired, and the CALL then either moved the scanner past the ANSWER's audio
(lost) or keyed while the ANSWER was being decoded (the link's first burst then went
out over that CALL). With nothing to wait for the CALL goes at once; a look ends
within about half a second of the due time on an idle computer. With each of the
caller's looks slowed by 4 s (`GQTOR_TEST_SCAN_DELAY_MS`), a second CALL went out over
the link's first burst in 10 of 10 runs before the fix (2,000 characters in 30 s:
6,300 characters a minute) and in none after (21,800). On a link where the first
ANSWER is heard nothing changes: paired runs, 60,000 characters in 200 s, 20 seeds a
channel at 25 dB PEP (NVIS 36), clean 80,247 → 79,604 cpm (±1,070, 7 better / 13
worse), noisy urban 5,872 → 5,733 (±391, 9/11), NVIS 6,206 → 5,917 (±384, 18/18): all
within the run-to-run spread; link-up 11 s median in both, one CALL every time.
`GQTOR_TEST_ANS_MISS=<n>` makes the caller ignore its first n ANSWERs.

**Only a decoded burst tells the answering station that the caller heard it (fixed
2026-12-17).** Until then a burst it could not decode, but whose start correlated with
the GQTor chirp, counted as the caller's first burst: "it heard our ANSWER". A repeated
M-FSK CALL that the link could not decode reads exactly like that (the chirp search
reads 0.8-0.97 on an M-FSK CALL at 25 dB), so when the caller had missed the ANSWER
and the CALLs that followed were not decoded either, the answering station stayed on
the dead link until its 90 s idle timeout, while the caller called three more times and
fell back to P1, which nobody was listening for. Now such a burst only keeps the
answering station waiting (its answered-dead time starts again from it), and only for
as long as the caller could still be calling: until its last CALL could have come (from
the first ANSWER: the caller's call time less one cycle, plus a CALL frame and 2 s).
After that, with nothing from the caller decoded, it is back in Listen, where it hears
both the P1 fall-back and a late GQTor CALL. A decoded data frame from the caller
remains the proof, and so are two undecoded bursts that start less than a CALL cycle
apart: the caller keys a CALL at most once a cycle, so such bursts are its link
traffic (without this rule a live link on noisy urban 5 dB, whose first bursts were
not decoded for 50 s, was given up in 1 of 20 runs). An undecoded burst still lets the
answering station reply, as before (the reply carries the level the caller should
drop to). Simulator, the caller made to miss its first ANSWER and the
answering station's link made deaf to repeated CALLs (`GQTOR_TEST_ANS_MISS=1`,
`GQTOR_TEST_CALL_DEAF=1`, clean 25 dB): the P1 link was up about 98 s after the call
before (6 of 6), 64-65 s after (4 of 4; the caller only starts its P1 call at 60-63 s).
Without the test hooks the case is rare: near the call floor (clean −14 dB, NVIS −12 dB,
20 seeds each) an undecoded burst never correlated with the chirp at all, so nothing
changed there; it shows on channels with static and fading where bursts fail with a
clear chirp (NVIS +2 dB, noisy urban +5 dB: an undecoded burst after the ANSWER in 11
and 14 of 20 links). There, paired with the old build (20 seeds, 300 characters in 60
s), every link came up on the first CALL but one (old build), link-up 11.2-11.5 s median in both, and
the text arrived in 19 of 20 links each (old: 17 and 18); on clean and NVIS 25 dB
(20 seeds, 20,000 characters in 120 s) link-up 10.8/11.1 s in both and throughput
within the spread (clean 66,158 → 65,994 cpm ± 676, NVIS 5,645 → 5,197 ± 652).
`GQTOR_TEST_CALL_DEAF=1` makes the answering station's link decode no repeated CALL.

**Near the call floor: the first contact (`GQTOR_FIRST_CONTACT`, 2026-12-17).** The M-FSK
CALL and ANSWER (rate 1/4) are deeper than the data at the same rung (MF3, rate 1/2), so
just above the call floor the ANSWER is heard and the first data burst is not. Three
things then went wrong together (simulator, clean −14 dB, NVIS −10 and −12 dB, 6 seeds
each, 2.7.0): the answering station decoded the caller's first MF3 burst in 1 of 18
links; the caller, which had not decoded the answerer's reply either, left the floor on
its next burst for an OFDM rung its controller rated at p 0.01 (0.01 × the OFDM rate
outscores the floor), then stepped down through the OFDM ladder, none of which the
answerer could decode; the answerer gave up 27.6 s after its ANSWER, and the caller sent
on to nobody until its idle timeout, 180 s after the ANSWER. A P1 call does no better
there: with `--gqtor-call off` none of 17 links connected in 300 s, and a fresh direct
call would only repeat the CALL/ANSWER that already worked. `GQTOR_FIRST_CONTACT` is a bit
mask:

- **1** (caller): a direct link placed with an M-FSK CALL whose first burst went at an
  M-FSK rung stays at that rung until a frame of the answerer's is decoded, and after
  that does not leave the M-FSK rungs for OFDM while the answerer advises nothing above
  the floor (the exit probe still runs once it advises an OFDM rung).
- **2** (answerer): it waits for the caller's first frame until the caller could have
  stopped calling (the same deadline that limits the wait on undecoded bursts), not 27.6 s.
  A caller that missed the ANSWER is still calling until then, and its CALLs are re-answered
  on the link, so this costs its P1 fall-back nothing.
- **4** (caller): nothing of the answerer's decoded, and no burst of its heard (chirp),
  by the time the answerer must have given up: its wait (as above, counted from our decode
  of the ANSWER), but never less than its 90 s idle limit, plus one floor burst and 3 s
  (~103 s). Then the link is ended ("it has stopped waiting for us") instead of at the
  caller's own idle limit, 180 s after the ANSWER with data outstanding. The 90 s floor is
  there because an answerer that decodes our bursts stays on the link while we cannot
  decode its replies, and such a link can still turn two-way: with the answerer's wait as
  the only limit (~62 s), NVIS −6 dB lost one link the old build delivered (1 of 8). Alone
  (without 1, at the old 45 s) it cut every clean −11 dB link (8 of 8) while the old build
  got 21 % of the text through, so it is meant with 1 and 2.

On by default (7) since 2026-12-17. Simulator, paired seeds, 300 characters in 120 s near the
floor, old build against 7 (each number measured):

| channel | seeds | text all through | share of the text through | caller ends a dead link |
|---|---|---|---|---|
| clean −11 dB | 8 | 0 → 8 | 21 % → 100 % | — |
| NVIS −6 dB | 8 | 3 → 4 | 56 % → 80 % | — |
| NVIS −8 dB | 8 | 0 → 2 | 2 % → 60 % | — |
| clean −14, NVIS −10/−12 dB | 18 | 0 → 0 | ~1 % both | 180 s → 102 s after the ANSWER (14 of 18) |

The required channels did not move beyond run-to-run spread (base → 7, link-up on the caller's
clock, characters a minute): clean 25 dB (10 seeds, 20,000 characters in 120 s) 10.9 → 11.3 s,
67,613 → 66,635 (−1.4 % ± 2,116); NVIS 25 dB (10) 11.5 → 11.3 s, 10,484 → 10,490 (+0.1 % ± 2,043);
noisy urban 5 dB (19, 300 characters in 60 s) 11.3 → 11.5 s, 546 → 571 (+4.6 % ± 89), text through
16 → 18; NVIS 2 dB (10) 11.4 → 11.3 s, 524 → 559 (+6.6 % ± 82), 9 → 10. Bit 4 ended no link on those
channels, and bit 1 hardly acts there (the ANSWER advises an OFDM rung at 25 dB; at noisy urban
and NVIS 2 dB it advises MF5 and the old build stays there too, but for one noisy urban link that
tried an OFDM rung once); the clean 25 dB link-up is measured before any of the rules acts.
Bits 1 and 2 without 4: NVIS −6 dB 79 %, NVIS −8 dB 42 % of the text (8 seeds).

`GQTOR_TEST_LINK_DEAF=1` makes the answering station's link decode nothing and hear no chirp
(`tests/gqtor_call_reanswer_test.py --case dead`): the caller ends the link ~103 s after the ANSWER
with bit 4, 180 s without.

With the M-FSK floor on, the CALL and ANSWER go at the floor in a compact form
that packs each callsign into 42 bits: up to 8 characters of A–Z, 0–9 and `-`, so
a callsign with an SSID (`N0GQ-1`) can be called directly (since 2026-12-10;
before, such a call sent nothing and waited about a minute before its P1 call). A
pair of callsigns that does not fit (longer than 8, or with a `/`) is called with
P1 straight away.

On a **noiseless** channel (digital silence: snd-aloop, `signum-netloop`, a simulator
run without `--snr`) the M-FSK frames did not decode until 2026-12-10: the receiver
finds an M-FSK block from its sync tones against the median slot energy, and with no
noise that median was only the tone's own leakage, so every cell near the tone read
as strong and the search found starts and offsets that do not decode. An MF3 block
or CALL frame decoded 0 of 15 times with no noise (or noise 90 dB under the transmit
peak, below one PCM step), 15 of 15 with noise 70 dB under it. The sync search now
never takes the noise as more than 70 dB under the strongest slot, and every case
decodes. Any radio's own noise is far above that, so nothing changes on the air (the
direct calls on the 2026-12-10 bench connected every time). `GQTOR_MFSK_SYNCDR=<dB>`
sets the floor, `0` turns it off.

`GQCall` chooses when a call is made this way:

| `GQCall` | What a `C CALL` does |
|---|---|
| `OFF` | always the P1 call (the link may still upgrade from P3 to GQTor) |
| `KNOWN` (default) | a direct GQTor call to a station this one has had a GQTor-capable link with before; otherwise the P1 call |
| `ALWAYS` | a direct GQTor call to every station first |
| `ONLY` | direct GQTor calls only, for 90 s, never P1 (`--gqtor-only`) |

With `KNOWN` and `ALWAYS`, a call nobody answers within 20 s (four CALLs) becomes
the ordinary P1 call, so a station without GQTor is still reached. `ONLY` is for
calling a station that scans several frequencies: its scanner may need a while to
reach ours, and a P1 call would never be heard by a scan that only stops for
GQTor. The P3-to-GQTor upgrade remains for every link that starts with a P1 call.

The stations remembered for `KNOWN` are kept one per line in `gqtor-peers` in the
configuration directory (`~/.config/signum/`); a callsign is added the first time
a link shows that the other station is a Signum with GQTor on.

Measured in the simulator on build 2b698e1 (2026-12-07): 40,000 characters of
GPL-3, characters per minute over the whole transfer, connect included, mean of 6
runs (P3: 3 runs). S/N is the simulator's PEP S/N in 3 kHz (`--pep-snr`; add 0.8 dB for 2500 Hz). These are
**simulator figures only**; nothing here has been measured on air yet.

| channel | direct GQTor call | P1 call, P3, upgrade | P3 |
|---|---|---|---|
| clean, 14 dB | **33,700** | 16,800 | 21,400 |
| clean, 20 dB | **52,800** | 36,800 | 31,800 |
| clean, 26 dB | **90,200** | 53,100 | 31,800 |
| clean, 40 dB | **139,300** | 67,000 | 31,800 |
| quiet rural, 15 dB | **17,600** | 15,400 | 11,700 |
| quiet rural, 20 dB | **30,000** | 20,400 | 18,500 |
| quiet rural, 25 dB | **37,600** | 25,900 | 25,200 |
| residential, 25 dB | **17,100** | 15,400 | 11,300 |
| polar flutter, 25 dB | **19,000** | 15,000 | 10,000 |
| NVIS (heavy static), 25 dB | 2,700, 56% delivered | 1,900, 39% | 750, 16% |
| noisy urban (heavy static), 25 dB | 4,200, 86% delivered | 2,900, 54% | 2,600, 54% |

Every run on the first nine channels delivered the whole text. On the two heavy-
static channels no mode finishes in the 500 s allowed; that is the S/N work, not a
speed problem. The upgrade path is slower than a direct call because the link spends
its first 20–40 s on P1 and P3; at clean 14 dB it is slower than staying on P3.

Two-way (each side sends 20,000 characters at once, listen-before-talk on), all 18
runs complete in both directions; characters per minute in one direction:
clean 14 dB 15,200, clean 26 dB 79,400, quiet rural 20 dB 22,800, 25 dB 36,600,
residential 25 dB 13,900, polar flutter 25 dB 9,700.

### The first bursts after an upgrade (2026-12-07)

The station that asked for the upgrade had sent no GQTor burst yet, so it had no
reading of the band's noise floor, and below about 20 dB S/N it could not tell where
the peer's first bursts ended: it decoded each only at the 10 s capture limit. At
clean 14 dB that made the upgrade path slower than staying on P3. It now seeds the
floor from the short quiet gaps between packets in the last 4 s of P3 (the 10th
percentile of 12.5 ms chunks, used only if it sits well below the median).
Simulator, P1 call then upgrade, 40,000 characters: clean 14 dB +14.5% (12 runs
each), clean 20 dB −3.4% (12 runs, within the run-to-run spread), quiet rural
20 dB +6%, residential 25 dB +10%, polar flutter 25 dB +8%, clean 26 and 40 dB
unchanged (6 runs each).

Two regressions in the upgrade, fixed 2026-12-10 (in-process two-station test, P1
call, P3 at SL5, upgrade):
- **The upgrade started at MF5, not SL5.** The entry rung is chosen by its place in
  the ladder, and adding MF5 below SL5 (2026-12-07) moved that place onto MF5: every
  upgrade began at 226 bit/s with ~9 s bursts, slower than the P3 it came from, and
  on a clean channel the peer's 15 s wait for the first GQTor burst ran out (it never
  engaged; the link stayed on P3). It starts at SL5 again.
- **The first burst at about 10 dB never decoded.** When the floor seed fails (no
  quiet P3 gaps), the receiver decodes the first burst only at its capture limit,
  which was sized for the longest block of any agreed rung; an M-FSK floor block made
  it ~26 s, past the same 15 s wait, so at 10 dB the upgrade fell back to P3 every
  time. The limit now counts only the OFDM rungs (a floor-rung burst has its own look
  timing), and the first burst decodes ~10 s after the upgrade, as before the floor.

Tried and not adopted:
- **Asking for GQTor when the peer hands over the turn**, instead of breaking in to
  P3 and climbing again (the upgrade starts ~5 s sooner at 40 dB). It cost 12–13% at
  clean 26 and 40 dB, with some runs badly slow: the station with nothing to send
  became the GQTor lead.
- **Reading the per-turn floor from the first unmuted sample** after our own burst.
  It sometimes waited long enough to read the peer's reply as noise.

## Speed levels

Like PACTOR, GQTor presents a set of speed levels in the console, GUI and LCD:
the M-FSK floor **MF1–MF5**, then the OFDM levels **SL5–SL14**. The levels are negotiated: two Signums agree on the set they both
support, so an older and a newer Signum interoperate on the levels they share.
The link adapts automatically (fastest level the channel will carry; backs off on
failures), or you can cap it with `mylevel`.

### The speed-level ladder

> **The weak end is the M-FSK floor, MF1–MF5** (on whenever GQTor is on, since
> 2026-12-08). Below SL5 the ladder continues with five constant-envelope 16-tone
> M-FSK levels, slowest first, each decoded without a preamble from its own sync
> tones, with full ARQ like every other level:
>
> | level | data rate per block | 90 % of single blocks decode at |
> |---|---|---|
> | MF1 | 7 bit/s | about −20.6 dB (−19.1 with the binary code and BICM-ID, −18.4 before it) |
> | MF2 | 18 bit/s | about −15.0 dB (−14.6) |
> | MF3 | 56 bit/s | about −11.4 dB (−10.8) |
> | MF4 | 113 bit/s | −7.6 dB (not re-measured) |
> | MF5 | 226 bit/s | about −3.5 dB (−3.3) |
>
> (MF2–MF5: measured before the GF(16) code and the long window of 2026-12-13, not yet re-measured
> through the whole receiver; at the true start the code alone looks worth about 1 dB on each,
> estimated from single points, see below.)
>
> **Iterative demapping (BICM-ID, on by default since 2026-12-12; `GQTOR_MFSK_ID=0` turns it
> off).** After an M-FSK block fails, the decoder's view of each symbol's other bits is fed back
> to the tone demapper and the block is decoded again, 6 rounds. On the whole receiver
> (acquisition included) MF1 at −19 dB went from 34 to 56 of 60 blocks, about +0.5 dB; the
> other rungs gained 0.2–0.6 dB and none got worse. It is receiver only, so it works with any
> peer, and it costs CPU only on blocks that failed (about 6 ms per failed MF1 block on a PC; not
> measured on a Pi). Since 2026-12-13 it applies only with the binary code (`GQTOR_MFSK_NB=0`):
> the GF(16) code below decodes from the tone likelihoods and needs no demapper.
>
> **A code over GF(16): one code symbol per tone (on by default since 2026-12-13; `GQTOR_MFSK_NB=0`
> on both ends brings back the binary code).** A binary code under the 16-tone mapping throws
> away how a symbol's four bits belong together: for noncoherent 16-FSK at 1 bit per symbol the
> bit-wise (BICM) capacity needs Es/N0 4.2 dB, the symbol-wise capacity 2.6 dB, and the receiver
> sat at 5.0 dB (BICM-ID had won back about 0.7). Every M-FSK frame (data, ack, call) now
> carries a nonbinary LDPC code over GF(16) whose symbols are the tones, decoded by belief
> propagation on the tone likelihoods directly (degree-2 variables with one in six of degree 4,
> PEG graph). Same block length, same sync, same info bits, so no link timer changes, but **it is
> an on-air change: both ends need it**. MF1 at the true start, 200 blocks a point: −20, −20.5
> and −21 dB decoded 199, 160 and 79 times against 38, 8 and 0 with the binary code and BICM-ID;
> through the whole receiver (100 blocks) 91, 65 and 21 against 10, 0 and 0. All-degree-2 codes
> were weaker and let 6 wrong codewords in 1000 blocks through; this mix let one through in
> about 3500 (at MF2, 2 dB under its old floor; the frame CRC is there for those). The idea is the nonbinary LDPC of Davey and MacKay (1998) with FFT-based belief
> propagation (Barnault and Declercq 2003); the implementation is our own.
>
> **The long window (on by default since 2026-12-13; `GQTOR_MFSK_WX=0` turns it off).** Each
> M-FSK symbol is the window plus a guard of a quarter of it, and only the guard's first quarter
> is the glide between tones; the rest is the same steady tone, which the detector never used (at
> MF1 192 of 1280 samples, 0.75 dB). The receiver now integrates every tone over the whole
> steady part and re-finds the start with that longer window (its sync score has no flat top).
> Receiver only, any peer. MF1, whole receiver, 100 blocks a point on the same blocks: −19.5,
> −20 and −20.5 dB decoded 93, 55 and 20 times against 42, 10 and 0 (about +0.65 dB); on
> Watterson fading it gained too (moderate −18 dB 84 against 62, NVIS −18 dB 86 against 65, poor
> −17 dB 99 against 93). With the GF(16) code: 98, 94, 72 and 34 at −20, −20.5, −21 and −21.5 dB,
> **half of the MF1 blocks decode at about −21.3 dB, against −19.4 before (+1.9 dB)**. The code
> gains on every rung (true start, long window on in both arms, 100 blocks): MF2 at −17 dB 92
> against 31, MF3 at −12.5 dB 98 against 39, MF5 at −5 dB 100 against 29, the MF1 ack at −21 dB
> 99 against 53. In simulated links (`simlink.py`, both ends the same build) at −19.5 dB PEP on a
> clean channel with `GQMIn 1`, 100 characters: the new floor delivered them in 697 and 602 s,
> the old one 2 % in 1500 s (two seeds each); on quiet rural at −17 dB the old floor failed to
> connect once and delivered 47 % in 1500 s the other time, the new one delivered in 770 and 670 s. Clean 14 dB links (OFDM, 13
> paired seeds, 20000 characters): every run delivered; −1.9 % characters per minute, ±1.3 %
> (not significant). CPU: the long window adds about 12 % (MF1) to 20 % (MF3) to an M-FSK look
> on a PC; the GF(16) decoder costs the same as the binary decoder with BICM-ID.
>
> **The offset from the whole block (`GQTOR_MFSK_WF=2`; off by default: it was on for a day
> after 2.3.0, and two idle test stations on the build VM then reported the CPU as busy in 5 of
> 10 one-minute runs, against 0 of 5 with it off and 1 of 5 for 2.3.0; it needs to become cheaper,
> or run only where a signal is likely, before it goes back on).** Where an MF1 block failed although the same block decoded
> at its true start and offset, and acquisition had put the true start among its three
> candidates, the cause was the fine sync: the offset is measured on the 16 sync symbols only and
> was often 1–2 Hz off, which costs a 127 ms window energy and pulls the window's timing search
> off the start (−21 dB, 175 such blocks: 146 decoded as found, 159 with the true offset given).
> The receiver now re-measures the offset with the likelihood of the whole block (every symbol
> votes, not 16) at ±2 steps of a sixteenth of the tone spacing (MF1: ±1.2 Hz, 0.59 Hz steps,
> a parabola through the best) and then re-finds the start at that offset. Receiver only, any
> peer. MF1, whole receiver, the same blocks in both arms, 150 blocks a point: −20.5 dB 147
> against 139, −21 dB 124 and 113 against 106 and 105 (two seed sets), −21.25 dB 89 against 72,
> −21.5 dB 62 against 53: **half of the MF1 blocks decode at about −21.4 dB (−21.26 before) and
> 90 % at about −20.7 (−20.56), +0.15 dB each, ±0.07**. Watterson fading, 100 blocks:
> moderate −19.5 dB 79 against 73, NVIS −19.5 dB 79 against 73, poor −18.5 dB 97 against 96,
> polar flutter (5 Hz) −15 dB 192 against 192 of 200 and −16 dB 81 against 79. A wider search
> (±2.3 Hz) gained a little more on white noise but lost on flutter (−15 dB 180 against 192
> of 200, −16 dB 73 against 79), so the search stays at ±1.2 Hz. CPU: +31 % on an MF1 look
> that decodes nothing (PC; six looks of three candidates, 20.7 against 15.8 s), not measured
> on a Pi. Measured and not adopted with it: a joint timing × offset grid (worse: 117 and 55
> against 124–126 and 64), the wider search tried again only after a failed decode
> (`GQTOR_MFSK_WFU=1`: the best, 130 of 150 at −21 dB and no loss on flutter, but +130 % CPU),
> the metric's Es/N0 from every symbol instead of the sync symbols (the true value would gain
> 0.03 dB), and a code over GF(256) on pairs of tones (`GQTOR_MFSK_Q=256`, both ends: about
> +0.1 dB with 2 wrong codewords in 600 blocks; off).
>
> Measured and not adopted (2026-12-13): half the guard in the window (`GQTOR_MFSK_WX=0.5`: 78,
> 40, 6 against the full guard's 93, 55, 20; its own timing plateau) and 0.85 of it (242 against
> 263 of 300 at −21 dB); GF(16) codes with
> every variable of degree 2 (weaker, and wrong codewords got through) or 3 (much weaker); more
> tones per symbol (32 or 64: in theory worse with a binary code and only 0.2–0.4 dB better with
> a symbol-level one, not built).
>
> **Tone-level memory ARQ (developers, `GQTOR_CHASE_TONES=1`, off by default).** Every stored
> copy of a failed M-FSK block is summed at the tone level, not as bit LLRs. In the harness, 8
> copies of an MF1 block at −23 dB decoded 27 of 30 times, against 0 today. It stays off until a
> simulated-link soak. Below about −23 dB the limit becomes finding each copy, not decoding it.
> Note (2026-12-13): with the GF(16) code on (2.3.0's default) the older bit-level memory does
> nothing on the M-FSK rungs (`Mfsk::decode` skips it for the nonbinary code), so until this
> switch is on, every retry at the floor is decoded alone. Two simulated floor links at −21.5 dB
> PEP (with and without it) never connected in 900 s: the caller sends four CALLs, the callee
> decoded the fourth and answered once, and the caller did not decode that one ANSWER. At the
> floor the call set-up, not the data, is what stops a link first.
>
> **Offset-anchored floor acquisition (developers, `GQTOR_MFSK_ANCHOR=1`, off by default).**
> Once a link has decoded anything, it knows the peer's frequency offset. The M-FSK search then
> also looks within ±`GQTOR_ANCHOR_FW` Hz (default 2.4, a quarter tone at MF1) of that offset
> and decodes those candidates first. The full ±150 Hz search still runs, so nothing that decodes
> without the anchor stops decoding. It is receiver only. With the tone-level memory on, 8
> copies of an MF1 block at −24 dB were found and decoded 54 times in 120 (three seed sets, one
> with the anchor 1.5 Hz off), against 8 in 120 without it. At −23 dB it was 80 of 80 against 70
> of 80, and at −25 dB 0 either way. Single blocks are unchanged (−18.5 to −20 dB, 400 blocks).
> Also knowing the start to ±0.3 s added nothing measurable (24 against 23 of 40), so the
> receiver does not try to predict when the burst is due.
>
> dB here are white noise against the transmit peak in the simulator's 4.8 kHz
> (simulator only, not yet on the air), the same scale the SL rows' "need" uses; SL5
> sits near +1 dB on it. **`GQMIn`** sets the slowest level a station offers and calls
> at: MF3 by default, so a mail gateway never drops to a level where a message takes
> half an hour; MF1 and MF2 are for stations that want the reach (`GQMIn 1`).
> The OFDM SL1–SL4 rungs were retired on 2026-12-10, now that MF1–MF5 are the floor (their ids 1, 2, 11 and 12 are never reused).
>
> **Pi 4.** Measured CPU per block on a Pi 4 (harness, not a live link): MF1 1.9–3.2 s,
> MF2 0.6–1.0 s, MF3 0.4 s, MF5 0.2 s. MF1 looks every ~6.5 s, so about a third to a
> half of one core; the other levels are light. Not yet confirmed in a real-time link.

Every GQTor waveform uses carriers spaced **100 Hz** apart from 500 Hz, a pilot
symbol every **6** data symbols for channel tracking, and a **9600 Hz** sample rate.
The OFDM symbol is a fixed **12.5 ms** (120 samples, including a 20 % cyclic-prefix
guard against multipath) → **80 symbols/s per carrier**, the same for every rung; the
rungs differ by carrier count, constellation, code rate and how many LDPC codewords
share one block. A burst on the air is a **100 ms chirp preamble** (detection and
sample timing) followed by up to a window's worth of blocks. Since 2026-12-07 the
chirp goes out at the burst's peak level rather than at its average power (a chirp
has an almost constant envelope, so the average left several dB of the
transmitter unused): SL3's bursts are found about 3 dB deeper and SL5's chirp no
longer limits it. On the slow rungs the
chirp is still what sets the floor: SL1–SL3 decode every block with perfect timing
at 8 dB of noise above the peak, but their bursts are found only to about 5 dB
above it (see the S/N work in `wip/snr-plan.md`). The OFDM ladder runs from
BPSK at SL5 to 256-QAM at SL14; SL1–SL4 are kept in the table for reference only
(retired, not offered on a link):

| SL | Modulation | Carriers | Code rate | Codewords/block | Payload/block | Block airtime | Rate inside a burst | Holds at (noise below peak) | White noise, average S/N (90 % of blocks) |
|----|-----------|---------:|----------:|---:|--------------:|-------:|----------:|:---:|:---:|
| SL1 (retired) | BPSK    |  2 | 1/24 | 1 |   45 bits | 7.90 s |   6 bps | ~ −20 dB SNR \* | — |
| SL2 (retired) | BPSK    |  2 | 1/12 | 1 |   90 bits | 7.90 s |  11 bps | ~ −19 dB SNR \* | — |
| SL3 (retired) | BPSK    |  2 | 1/6  | 1 |  180 bits | 7.90 s |  23 bps | ~ −16 dB SNR \* | — |
| SL4 (retired) | BPSK    |  4 | 1/4  | 1 |  270 bits | 3.96 s |  68 bps | robust | — |
| SL5  | BPSK    | 22 | 1/4  | 2 |  540 bits | 1.46 s | 315 bps | 4 dB | −3 dB |
| SL6  | BPSK    | 22 | 1/2  | 2 | 1008 bits | 1.36 s | 681 bps | 6 dB | −0.5 dB |
| SL7  | QPSK    | 22 | 1/2  | 2 | 1008 bits | 0.69 s | 1.35 kbps | 6 dB | 2.5 dB |
| SL7b | QPSK    | 22 | 3/4  | 2 | 1512 bits | 0.69 s | 2.07 kbps | 9.5 dB | 6 dB |
| SL8  | 16-QAM  | 22 | 1/2  | 2 | 1008 bits | 0.35 s | 2.65 kbps | 14 dB | 7.5 dB |
| SL9  | 16-QAM  | 22 | 3/4  | 2 | 1512 bits | 0.35 s | 4.09 kbps | 18 dB | 11.5 dB |
| SL10 | 64-QAM  | 22 | 2/3  | 3 | 2016 bits | 0.35 s | 5.53 kbps | 24 dB | 14.5 dB |
| SL11 | 64-QAM  | 20 | 5/6  | 3 | 2520 bits | 0.40 s | 6.10 kbps | 28 dB | 17 dB |
| SL12 | 64-QAM  | 22 | 0.85 | 4 | 3672 bits | 0.50 s | 7.18 kbps | 28 dB | 17.5 dB |
| SL13 | 256-QAM | 22 | 3/4  | 4 | 3024 bits | 0.35 s | 8.41 kbps | 32 dB | 21 dB |
| SL14 | 256-QAM | 22 | 0.85 | 4 | 3672 bits | 0.39 s | 9.27 kbps | 34 dB | 23 dB |

- **SL7b (QPSK 3/4, 2026-12-06)** fills the 5 dB gap between SL7 and SL8 and is
  used **only while the channel is steady**: the receiver allows it after two decoded
  bursts in a row with coherent pilots (no fast fading) and a flat band (the
  carriers' gains spread less than 0.5 dB: no multipath notch), and drops it at the
  first burst that is not. A high-rate code has too little redundancy to ride over
  faded carriers: always on, it lost 5–20 % under rural, residential and flutter
  fading, while on a steady channel it gains ~10 % (clean 10–14 dB at the same peak
  power). It counts as SL7 for `GQMax`.
- **Holds at** (noise below the transmit peak) for SL5–SL9 is with their lower peaks
  (crest-factor reduction, below); **white noise, average S/N** is measured through
  the burst receiver, one block a burst, with the noise in 3 kHz against the burst's
  average power: it is within ~1 dB of what the modulation and code rate allow, so
  the ladder, not the modem, decides how fast a link runs at a given S/N.
- **Rate inside a burst** is the payload rate while a multi-block burst is on the air
  (one 10-byte frame header and CRC per block come out of it). With dense pilots
  (below) each block is about 22 % longer.
- **SL5–SL10 use the whole band** (22 carriers) since 2026-12-05; they used 8–18. A
  fade took out much of a narrow block (the old 8-carrier SL5 was *less* reliable
  under fading than SL6), and the narrow levels left band unused. Measured through
  the burst receiver: the new SL5 holds where the old one did on white noise and
  2 dB lower under fading, a sixth faster; QPSK 1/2 is 2–4 dB more robust than the
  old SL7; 16-QAM 1/2 is 12 % faster than the old SL8 at a 2 dB lower threshold. The link's real rate
  is lower by the chirp, the reply turnaround and the ack: see the measurements below.
- **Codewords/block.** On every level from SL5 up, two to four 1008/1080-bit LDPC codewords share one
  block's pilot grid, bit-interleaved so that each codeword is spread over the whole
  block (and, rotated, over every bit position of the QAM symbol). Sharing the
  pilots and the padding makes the top rungs 15–29 % faster than one codeword per
  block at the same SNR, and spreads each codeword over more of a fade.
- **Holds at** is the noise level, in dB below the transmit peak, at which the rung
  decodes every block on white noise, measured through the whole burst receiver
  (re-measured 2026-12-05). The receiver uses this table for its **rung advice**
  (below). SL11 holds no lower than SL12 and carries less, so the advice skips it.
- **\*** The SL1–SL3 sensitivities are measured in simulation (AWGN, 2500 Hz
  reference) at a longer n = 6144 code block; the shipped rungs use n = 1080, so the
  on-air floor will be a little shallower.
- **The floor's limit (decided 2026-12-13).** −24 dB is **not reachable** on this
  waveform within the floor's link timers. MF1 (noncoherent continuous-phase M-FSK,
  GF(16) LDPC, k = 180, fixed burst length) decodes half its single blocks at about
  −21.4 dB; the theoretical bound for this waveform and block is about −22.3 dB, and
  the ~0.9 dB between them is mostly finite-length code loss. Going deeper would need
  combining retries over many minutes (memory ARQ, which the timers cut short), a
  much longer block, or a different waveform (e.g. coherent detection, or a
  JS8/FT8-style slotted mode). None is planned; the floor work stops here unless a
  new waveform is chosen. Details: the S/N write-ups of 2026-12-12 and 2026-12-13.

### The link layer

- **Frames carry stream offsets.** Every frame says where its data starts in the
  link's byte stream, and every ack says how many bytes have been delivered. A
  frame re-cut for a new rung can never be mistaken for an old one, and an overlap
  delivers only the new part. (Counting frames instead corrupted text when acks were
  lost to fading.)
- **Selective repeat** (2026-12-06). A frame that arrives past a lost one is kept,
  and delivered once the gap is filled. In its ack the receiver reports the first
  range it holds past the gap, and the sender sends only the frames outside it. Until
  then the ARQ was go-back-N: a block lost early in an 8 s burst threw away every
  block after it, decoded or not, and the sender sent them all again. The report rides
  only in an ack that carries no data and is a full frame at its level (from SL8 up;
  the short ACK below SL8 has no room for it), flagged by the top bit of the frame's
  first byte, so data frames keep their 10-byte header. Measured against go-back-N (6 runs each, simulator, PEP S/N):
  quiet rural 15/20/25 dB +4/+18/+1 %, residential 25 dB +15 % (3 of 6 runs
  delivered all the text, against 1), polar flutter 25 dB +7 %, clean unchanged. With
  6 runs, differences under about 10 % on the fading channels are within the spread.
  A first version put the report in every frame's header (14 bytes): that cost 5-8 %
  on every channel, clean ones included.
- **Compression.** Text is sent as one zlib deflate stream for the whole link, so
  later text is compressed against earlier text. English shrinks to about a third
  (GPL-3: 0.34). Short typed lines go uncompressed, since a flush costs about 5 bytes.
- **Rung advice.** The receiver measures the SNR of every block it decodes, from the
  decoded codeword itself, and sends back the fastest rung that SNR supports (the
  "holds at" column, with 2 dB to spare). The sender jumps straight there instead of
  climbing one rung at a time. It steps down only when advice and losses agree, since
  fading makes the measurement read low.
- **Per-burst speed level.** The receiver does not need to be told the sender's
  level: it finds the burst's chirp, then tries the agreed levels on the first block
  (the sender's last level first) and takes the first whose block passes both the
  LDPC check and the frame CRC. So the sender picks a level for **every burst** from
  the receiver's advice, with no handshake to lose. A burst that draws no ack sends
  the next one a level lower (the cap lifts one level per acknowledged burst). A
  receiver that hears a chirp but decodes no level advises one level lower, and a
  station with nothing to send acks no faster than the level the other is sending
  at. (`GQTOR_NO_AUTODETECT=1` restores the older SWITCH handshake.)
- **Idle links stay up.** While neither side has text, the station that upgraded
  the link sends a short keepalive every 15 s, which the other answers. Nothing heard
  for 90 s on an idle link is a dead link, and it disconnects. The no-progress
  watchdog runs only while there is data outstanding.
- **How a link ends: an acknowledged QRT** (2026-12-10). `D` (or Ctrl-D) first
  waits until everything queued has been acknowledged, then that end sends a QRT
  burst at once (not with the next keepalive) and waits for the other end's QRT
  acknowledgement, sending the QRT again if none comes, up to 4 tries in all
  (`GQTOR_QRT_TRIES`). It disconnects as soon as the acknowledgement arrives (log:
  `disconnected: QRT acknowledged`), or after the last try anyway (`disconnected:
  QRT, not confirmed by the peer`). The other end answers the QRT with one
  acknowledgement burst and disconnects once that has gone out (`disconnected: GQTor
  QRT from peer`). Either end may send the QRT, and both print the usual
  `*** DISCONNECTED` lines. If both send one at once, the first QRT that gets through
  is acknowledged; the other end may then use all its tries.
  - A QRT burst at an OFDM level is three QRT frames behind one chirp. At an M-FSK
    level it is one of the level's short ack frames, which take less time than a
    data block and hold as deep. The acknowledgement is the same burst with the top
    bit of the frame's first byte set. The wait between tries is sized for the
    other end's acknowledgement at its level, plus a quarter block when an M-FSK
    level is in use (2.8-3.8 s at SL14, 8 s at MF4).
  - If the acknowledgement is lost, the station that acknowledged has already
    gone, so the QRT sender uses all its tries and then disconnects. A station that
    has disconnected never answers a QRT: GQTor frames carry no callsign, so a QRT
    heard in standby could be for anyone.
  - An older alpha Signum drops on any QRT frame, the acknowledgement included,
    and never acknowledges. Against one, the new end uses all its tries before it
    disconnects.
  - Measured in the simulator (`signum-simplex`, and the private in-process test):
    clean, both ends down 3-3.4 s after the `D`; the first QRT lost, 7.1-7.6 s; the
    acknowledgement lost, the acknowledging end 3.4 s and the QRT sender 16-20 s
    (4 tries). At -3 dB on MF4 (`signum-simplex --snr -3`, one run each): the first
    QRT lost to the noise and the second acknowledged, both down 13-13.5 s after the
    `D`; the acknowledgement withheld, the acknowledging end 12.3 s and the QRT sender
    39.8 s (4 tries, 9.6 s apart); the first QRT withheld and the second's
    acknowledgement lost to the noise, 17.4 s and 25.4 s. Test hooks: `GQTOR_QRT_DROP=n`
    withholds a station's first n QRT bursts, `GQTOR_QRTACK_DROP=1` its
    acknowledgement.
  - Before this the QRT was sent once and not acknowledged. When the other end
    missed it (on the air, 6 m, at an M-FSK level on a weak return path,
    2026-12-10), that end stayed in the link sending acks until its idle timeout,
    90 s or more.
- **Low-crest pilots.** Pilot symbols use Newman phases (π·k²/N) on levels with 8 or
  more carriers, so the carriers do not all peak together. The fast levels run at
  11–12 dB peak-to-average instead of 15–16.5 dB, which is 4–5 dB more average power
  from a transmitter limited by its peak.
- **Per-carrier noise.** Each carrier's soft bits are weighted by that carrier's own
  measured noise (from the pilots, pulled toward the median carrier), so a carrier
  under an interferer is trusted less.
- **Whitening.** On levels with 8 or more carriers every coded bit is XORed with a
  fixed pseudo-random sequence before it is mapped. Without it a zero-padded block
  (every short burst and every ack) put the same point on every carrier, the symbol
  summed into a spike, and a transmitter limited by its peak sent it about half as
  loud: SL14 decoded half its padded blocks at 40 dB, against all of them at 34 dB
  for random data. With whitening, all of them.
- **Pilot spacing chosen from the channel.** The receiver measures how well
  consecutive pilot symbols agree (their coherence). On a steady channel it is
  1.00; under 5 Hz flutter it falls to 0.06–0.40. Below 0.90 on two bursts in a row
  the receiver asks the sender for **dense pilots** (one every 2 symbols instead of
  every 6, about 22 % more airtime per block); above 0.95 on two bursts it asks for
  normal pilots again. The request is one bit in the ack, and the receiver tries
  the requested spacing first. (`GQTOR_DENSE=0|1` forces it.) Every 3 symbols was
  tried and does not follow 5 Hz flutter.
- **Encryption and system sequences carry over.** A GQTor link carries the same
  byte stream as P3, system sequences included, so an encrypted or signed link stays
  encrypted across the upgrade (and a handshake that started on P3 can finish on
  GQTor). Text queued but not yet sent on P3 moves to GQTor at the upgrade.
- **Listen before talk.** A station does not key up while the peer is on the air:
  its retransmit timer, its reply and newly typed text all wait (up to about 10 s)
  while the median 12 ms chunk of the last 0.1 s is above 1.5× the receiver's own
  noise floor (the median, so static crashes alone do not count as the peer). Until
  2026-12-06 the test used a floor of its own, seeded at its first use, which could
  fall inside the peer's burst; the peer's 8 s data burst then read as quiet, and
  with text going both ways each side's retransmit keyed over the other's burst.
  Measured with 20,000 characters each way (both directions counted, 3 runs each,
  simulator): clean 26 dB 26,600 → 158,900 characters a minute, quiet rural 25 dB
  20,000 → 66,200, polar flutter 25 dB 3,900 → 23,800 (and every run now
  completes, against 12 of 18). One-way traffic is unchanged within the spread.
- **An upgrade that does not engage falls back to P3.** The receiver asks for the
  upgrade with S at the P3 entry level and then listens for GQTor. If the sender never
  takes that S, the receiver goes back to P3 after 15 s, the link carries on in P3,
  and it asks again once it has enough good packets. Two bugs made that fallback a
  dead link until 2026-12-06 (a soak run sat 570 s delivering nothing):
  - the S was not counted as the acknowledgement of the packet it answered, so the
    sender's repeat of that packet drew the previous packet's letter, which the
    sender reads as a repeat request; the pair repeated one packet for good with
    every decode clean, so no timeout came;
  - after the 15 s without looks, the receiver's looks restarted on the short-packet
    cycle while the sender was on long packets, and never lined up again.

  On a GQTor link, a P3 receiver with text waiting also takes the link if the
  peer's last 8 packets carried no text (the "over" it waits for may have been lost
  in a failed switch), and right away after a failed switch. With an SCS peer
  nothing changes: no ladder is agreed with one. `GQTOR_TEST_DROP_S=n` drops the
  first n upgrade requests (test hook).
- **Impulse blanking when a burst is impulsive.** The receiver zeroes static
  crashes at 4× the local level, but only in a burst where more than 0.5 % of the
  samples are crashes; otherwise it leaves the burst alone, so a clean channel never
  pays for it (`GQTOR_BLANK=0|1` forces it off or on).
- **Rebuilding the static-hit samples, and per-symbol noise weighting (on by default
  since 2026-12-07).** Where the suppressor has cut static, the receiver finds the hit
  samples from what doesn't fit the expected signal and solves for the signal under
  them, instead of trusting zeroed samples (`GQTOR_LSQ=3`, 16-QAM rungs and up). Each
  OFDM symbol that still fits badly has its noise raised, so its bits come out weak
  rather than confidently wrong. Together, over 6 seeds on quiet
  rural 20 dB, NVIS and urban crash static at 15 and 25 dB, and polar flutter 25 dB,
  they won 23 of 30 paired runs, +8.7 % on average (largest: urban crashes 15 dB
  +20 %, NVIS crashes 15 dB +14 %); clean was unchanged. Either one alone was not a
  significant gain. Simulator only. `GQTOR_LSQ=0` turns the rebuild off.
- **Burst length from the channel.** Every burst has a fixed cost (the chirp, the
  turnaround, the ack), so on a steady channel longer bursts are faster, and on a
  fading one shorter bursts lose less. Bursts start at about 4 s of data, grow by
  2 s after every 3 fully acknowledged bursts up to 8 s, and drop back to 4 s at the
  first lost block (`GQTOR_BURST_MAX=4` holds them at 4 s). Clean channel +5–6 %,
  the fading channels unchanged.
- **Probing above the advice.** The level the receiver advises carries a margin of
  about 9 dB. After 3 clean bursts the sender tries the next level up; a probe that
  fails is abandoned, and the next probe waits twice as long. A probe level that has
  carried 2 clean bursts survives one loss, since under static the losses come at
  random and the faster level still wins.
  Over 3 runs each: residential +16 %, noisy urban +23 %, NVIS +9 %, others unchanged.
- **Frequency offset between the radios, up to ±150 Hz.** Every GQTor symbol is
  cyclic (each carrier sits on a multiple of 100 Hz, so a symbol's last 96 samples
  repeat its first 24), and an offset turns the signal by a fixed angle between the
  two copies. The receiver reads that angle from every symbol of the burst, which
  gives the offset modulo 100 Hz to a few hundredths of a hertz. It then finds the
  whole number of 100 Hz steps from where the band's edges are (median power each
  side of each edge, so a comb line near an edge cannot pull it), and turns the burst
  back before decoding. Inside each block, the phase drift shared by all carriers
  (what is left of the offset, or a steady Doppler shift) is measured from the pilots
  and taken out too. Without this, 2 Hz cost a third of the speed, 5 Hz 40 % of the
  text, and 10 Hz or more broke the link (simulator, `--freq-offset`). A difference of up to 100 ppm between
  the two sound cards' clocks did no harm. **Under static** the crashes dominated
  that prefix measurement, and a zero offset read as anything from 0.6 to 3.4 Hz;
  the "correction" then broke every block of the burst. Each prefix sample is now
  weighted by its chance of being free of static (from the same fit the static
  suppressor uses). Single bursts under close-lightning static (8 % of samples,
  800× the background): SL5 at 5 dB 70 % → 87 % of blocks, SL7 at 10 dB
  0 % → 66 %, SL8 at 22 dB 50 % → 75 %.
  **At low S/N** (2026-12-07) the estimate is itself noise: on SL3 (2 carriers) at
  4 dB of noise above the peak, with no real offset, it read anywhere from −4.6 to
  +2.5 Hz, and applying it lost 7 of 30 blocks that decode uncorrected. The
  receiver now works out the estimate's own spread from how well the prefixes
  match (about 2 Hz there) and shrinks the correction toward zero by it: a small,
  uncertain one is dropped, a large, confident one applies in full. SL3 at 4 dB
  over the peak 23 → 29 of 30 blocks; links at ±100 Hz and 50 ppm unchanged (60
  runs, all delivered).
  **Since 2026-12-17 the burst is not turned when there is static** (`GQTOR_CFO_RX`,
  default on): turning it (on its analytic signal) spreads each crash over the
  samples around it, where the static suppressor no longer finds it, so the decoder
  instead demodulates the carriers at the measured offset, and the whole-carrier
  step is read with the static suppressed. See "NVIS: the timing window and the
  offset under static" below.
- **A steady transmit level.** Every burst used to be scaled so that its single
  highest sample reached the peak level, so on the 64- and 256-QAM rungs a burst's
  average power depended on its data: ±0.5 dB typical, 1.8 dB between two copies of
  the same probe in one test, which decided whether that probe decoded. Now the
  99.9th percentile of the samples goes to 90 % of the peak and the few above the
  peak are limited to it, as a rig's ALC would (at most 0.1 % of samples, by at
  most ~1.6 dB: under −45 dB of distortion). On those rungs the average power is
  ~1 dB higher at the same peak and varies by 0.2 dB; near their thresholds, at the
  same peak S/N, SL10 69 % → 100 % of blocks, SL11 65 % → 100 %, SL13 95 % → 100 %.
  The crest-reduced rungs (BPSK to 16-QAM) are unchanged.
- **The link remembers its frequency offset.** Two radios' offset stays the same from
  burst to burst, but each burst's estimate comes from that burst alone, and near the
  floor it is off by several hertz (a rate-1/12 BPSK test rung at −7 dB: estimates
  from −12 to +5 Hz around a true 0; 40 % of blocks decoded with them, 85 % with the
  true offset). The offsets of the link's last six bursts that decoded are kept, and a
  burst that decodes nowhere with its own estimate is tried once more at their median
  (only when the two differ by more than 1 Hz). It costs one more decode, and only on
  a failure. On today's ladder the gain is small (SL5 at −4 dB 40 % → 43 % of bursts):
  there the burst is lost to detection first. It matters for anything slower than
  SL5.
- **The rung advice re-measured.** The table of what S/N each rung needs (below the
  transmit peak, 29 of 30 blocks decoding) was measured before the steady transmit
  level and the new SL5 code. Re-measured: SL5 2.0 dB (was 4.0), SL6 4.5 (6.0), SL8
  13.0 (14.0), SL9 17.5 (18.0), SL10 23.5 (24.0), SL11 and SL12 26.5 (28.0), SL13
  30.5 (32.0), SL14 32.5 (34.0); SL7 and SL7b unchanged. The advice had been holding
  links up to 1.5 dB below what they could carry.
- **A better code for SL5.** SL5 (BPSK rate 1/4) carries every CALL and ANSWER and
  is the bottom of the data ladder, but it used a regular (3,4) LDPC code: the rates
  with a designed code did not include 1/4. It now has an irregular PEG code (variable
  degrees 2, 3, 6 and 20). BPSK on white noise, one 1080-bit codeword: 10 % of blocks
  lost at −1.75 dB S/N per symbol instead of −1.3 dB, 1 % at −1.4 instead of −0.85,
  so about 0.5 dB more reach for calls and the floor rung; no errors in 3,000 blocks
  from −1.0 dB up. It is a different code on the air: older builds cannot decode it.
- **The first decode no longer takes 1.5 s.** Each rung's LDPC code was built the
  first time it was used (about 0.1-0.2 s each), and a link's first burst is tried
  against every agreed rung, so the first decode took 1.5-1.9 s instead of ~0.05 s.
  The codes are now built once per process, in a background thread started with the
  first codec (SL5 and the short ACK first), and shared. No lock is held while a code
  is built, so the audio loop never waits for that thread.
- **No full timeout after an empty burst.** A direct call's caller sends an opening
  burst the moment the link is up, usually before the host has sent any text, so it
  carries nothing. The peer has nothing to ack and stays silent, and the caller used
  to hold its text until its full reply timer ran out (3-4 s). After an empty burst
  the peer would reply only if it has data of its own, and would be on the air within
  about 0.8 s, so text now goes 1.2 s after that burst ends if the channel is quiet
  (re-checked every 0.3 s while the peer is transmitting). With the shared codes,
  clean 40 dB: 60,000 characters in 22.4 s instead of 24.2 (161,000 characters a
  minute instead of 148,000).
- **Lower peaks on the robust rungs (crest-factor reduction).** A rig is limited by
  its peak power, and an OFDM block of 22 carriers peaks 11-14 dB over its average
  where P3 peaks 9-10 dB, so at the same PEP GQTor sent ~5 dB less average power.
  The data rows of the BPSK, QPSK and 16-QAM rungs are now clipped and filtered back
  into the band (up to ten passes, stopping once the peaks stay down): peaks 99.9 %
  of the time 5-7 dB over the average, and 4-5 dB (BPSK/QPSK) or 3 dB (16-QAM) more
  noise tolerated at the same PEP. 64- and 256-QAM are not clipped: no level that
  leaves them clean gained anything end to end. The receiver decodes as before; to
  measure the channel's SNR it rebuilds the clipped block from the decoded bits, so
  the transmitter's own clipping noise is not counted as channel noise, and the
  rung-advice table has its own entries for the clipped rungs (they read their SNR
  nearer the peak). Each burst is scaled to the same peak, so lower peaks are more
  average power on the air. At the same peak power, quiet rural 20 dB:
  ~19,000 -> ~32,000 characters a minute (P3 ~19,000); 15 dB: from a third of the
  text delivered to all of it. At the same AVERAGE power the clipping noise costs
  (rural 15 dB ~30 % slower), which matters only to a rig limited by its average
  power. `GQTOR_CLIP=0` turns it off and `GQTOR_CLIP_BITS=n` clips rungs up to n
  bits a symbol (both ends must agree: the advice table follows it).
- **A receiver's AGC followed.** An AGC scales the whole passband at once and moves
  with the signal's peaks and with static; a few percent of amplitude error breaks
  256-QAM. With the simulator's slow AGC on a 30 dB channel GQTor fell from ~135,000
  to ~39,000 characters a minute (P3 was unaffected). Each block now measures, from
  its pilots, a gain shared by all carriers and divides it out, but only when one
  gain explains at least three quarters of how the pilots move and the pilots are
  coherent, which is true of an AGC and not of fading: slow AGC at 30 dB +60 %,
  rural 15 dB with the rig filter and AGC +20 %, polar flutter unchanged over six
  runs. Still well short of no AGC, so **run the rig's
  AGC off or fast for GQTor** where it allows it.
- **Steady lines removed (simulator only so far).** A power-line comb or an idle
  carrier is learned from the band's quiet audio — the 0.1 s or more of it after
  each of the other station's bursts, which the receiver waits through to see the
  burst end, and the silence before a chirp when there is any — averaged over the
  link (powerline lines are steady for minutes), then fitted over each whole burst
  and subtracted. The silence before the chirp alone did not work on a live link:
  our receiver is muted while our own PTT is held and the reply comes right after,
  so that stretch is digital zero. Muted samples are left out of the fit. On single
  bursts under the simulator's urban comb with its static, SL7 and SL8 went from
  66 % and 0 % of blocks to 100 %; it also removes a false 1–2 Hz frequency offset
  the comb put into the offset estimate. Since 2026-12-16 the quiet audio and the
  burst are compared by their median power, not their mean: under heavy static the
  mean of either is mostly static, the quiet stretches read too loud to count, and
  nothing was learned (see "Heavy static: the line canceller", below).
- **End of the other station's burst judged above the noise floor.** The receiver
  decides a burst has ended when its last 0.1 s falls back to the quietest level
  heard since its own transmission, not to silence: a loud comb or a low SNR made
  the old test wait for a safety cap of 8 s or more per turn.
- **Timing advance.** Each symbol is demodulated half its guard interval (1.25 ms)
  early. With multipath the chirp can lock onto a later path; starting early keeps
  every path inside the guard (64-QAM under 2-path fading went from 50 % to ~100 %
  of blocks).
- **A short frame for acks.** A burst with no data in it (an ack, a keepalive) used
  to go out at the sender's current speed level, and on the robust levels that is a
  full 1.46 s block: a quarter of every cycle under heavy static. Such a burst now
  uses a frame of its own (mode-id 16: 22 BPSK carriers, rate 1/6, 96 bits, 0.41 s)
  that needs the same signal as SL5. It is advertised in the capability marker like
  a level but is never on the ladder, and it is used only once the link has decoded
  the other station, and only when it is shorter than the current level's block.
  Its code changed on 2026-12-07 (capability tag `S`): a short rate-1/3 code
  (288 bits) sent twice, in place of a rate-1/6 code of the full 576 bits. On
  BPSK in plain noise the repeated short code is 0.8 dB better (S/N idea 6); in
  the burst receiver it decodes more often near its threshold (e.g. 54 against 26
  of 300 at 2 dB above it) and the same higher up. Whole links at 2-10 dB moved
  between −2 % and +15 %, within run-to-run spread except quiet rural 10 dB
  (+15 %), where acks are lost in fades.
- **Memory ARQ (soft combining).** When a block fails, the receiver keeps its soft
  bits (the last 8 failed blocks). When the same block is sent again it is decoded
  on its own first, then, if that fails, together with each stored copy at the same
  level: two copies of a block that were each a little too noisy often decode
  together. Every combined decode must also pass the frame's CRC and the stream-offset
  check, so a wrong pairing cannot deliver text.

  **Copies turned to the new header (2026-12-23, `GQTOR_CHASE2`, on; `=0` the old
  memory).** The old memory almost never won (3 combined decodes in about 8000
  tries over 8 simulated links), because a resent block is not the same bits: its
  blocks-left count and rung advice change, so its frame check and about half the
  parity of two codewords change too (over 14 links, 595 of 1015 resends had another
  header, 69 another rung of the same code). Now each stored copy is tested against
  all 4096 header differences; the copies that match are turned to the new header
  and summed, also across rungs that share a code. A summed decode must also name
  its own header from the block's own soft bits (`GQTOR_CHASE2_SETTLE`, 3 sigma) or
  it is refused. The memory keeps the LMMSE estimate's soft bits
  (`GQTOR_CHASE2_L=1`). Block level, white noise, one stored copy: +3.0 dB at SL5,
  +3.3 at SL7, +2.7 at SL8, +3.1 at SL10; two copies at SL8 +4.2 dB. Simulated
  links, 6 paired seeds on 6 channels (72 links): NVIS 10 dB +6.7 %, noisy urban
  18 dB +5.9 %, residential 8 dB +2.5 %, quiet rural 10 dB +0.8 %, clean and polar
  flutter unchanged byte for byte; 24 of 36 pairs identical, 9 better, 3 worse (a
  changed decode sends a link down another path). Decode CPU +2.4 % in replay.
- **Dense pilots when nothing is heard.** Under fast flutter a link could come up in
  a fade and stop for good: the receiver decoded nothing at normal pilot spacing, so
  it never sent an ack, so it never asked for dense pilots, and the other station
  never sent them. A station that has decoded nothing from the other for 8 s now
  sends with dense pilots until it hears something. In the case that showed it
  (polar flutter 25 dB) the link delivered 52–66 % of the text in 120 s in 4 runs
  out of 4, against 0 % in 2 runs out of 3 before.
- **Advice that does not flap.** A receiver advising the level it is already
  receiving keeps it until the SNR falls 1.5 dB below the threshold for moving there
  (`GQTOR_HYST=dB`). A receiver that lost at least 2 of the blocks of a burst of 3 or
  more advises one level lower, whatever the SNR says (not while the rung controller,
  `GQTOR_CTRL`, is on). Measured over 4 runs on each of 6 channels, both are within the
  run-to-run spread (−1.5 % to +12 %); they are kept for the residential channel,
  where blocks are lost to static at a good SNR.
- **How long the receiver keeps trying a level inside a burst.** After two failed
  blocks in a row on the level a burst is most likely at, the receiver stops
  decoding that burst (`GQTOR_MISS=n`; 6 measured no better). Since 2026-12-18
  (`GQTOR_REM_MISS`) that rule applies only past the burst's end as its decoded
  blocks announce it; see "NVIS 10 dB: the burst end under static".
- **The first level after an M-FSK call (bench, 2026-12-10).** A call sent at an
  M-FSK level measures the SNR of a constant-envelope signal. A real transmitter or
  receiver passes that undistorted but can spoil OFDM. On the first on-air bench
  (IC-7300 and FT-817 on 6 m) the call read 42–48 dB while OFDM blocks read about
  10 dB, and the link started its data at SL7–SL10, decoded nothing, and lost
  25–40 s stepping down (or never came up). Advice measured on an M-FSK call is now
  capped at the lowest OFDM level, on both ends; the first OFDM burst's own block SNR
  advises the climb. (`GQTOR_FSKADV_CAP=0` turns it off.)
- **Bursts are made off the audio thread.** A burst is made on a worker thread. Its
  length comes from the level's layout first, so the link's timers do not wait for
  it; the burst starts that level's recent make time later (150 ms before the first
  one is measured). Made on the audio thread it stalled a Raspberry Pi 4 for about
  100 ms a burst: 23 of 33 real-time underruns on the bench. (`GQTOR_TX_ASYNC=0`
  makes them in place.)
- **Disconnecting (bench, 2026-12-10).** `D` sends the QRT once everything queued
  has been acknowledged, also when it was typed while the link was still on P3, and
  at once on an idle link. Once the QRT is queued nothing more is sent on the link,
  so a keepalive cannot replace it. The QRT is acknowledged and repeated until it
  is (see "How a link ends" above).
- **Carrier sense re-reads a stale floor.** The noise floor is read just after our
  own burst and otherwise only moves down. A floor read while the receiver's gain
  was pulled down (an AGC after a strong burst) sat under the noise once the gain
  recovered: the channel read busy for good, replies waited out every deferral and
  the idle keepalive never went (bench, 2026-12-10: both ends silent until the idle
  timeout). Busy for longer than any burst the peer can send now re-reads the floor
  from the current level. (`GQTOR_CS_STALE=0` turns it off.)
- **Random back-off before a retransmit.** A retransmit waits a random 0–1.5 s
  (0–4 s at an M-FSK level) before its listen-before-talk check. With data both
  ways, two stations whose reply timers ran out 0.16 s apart both found the channel
  quiet and keyed together for a whole 26.8 s MF3 burst, twice (bench, 2026-12-10).
  (`GQTOR_RETX_JITTER=0` turns it off.)
- **Carrier sense follows the noise.** A burst is held while the channel is busy:
  the level over the last 0.1 s above a threshold times the noise floor. The
  threshold is 1.25 times how much the quiet noise has moved over the last ~6 s
  (40th over 10th percentile of 100 ms chunks), between 1.5× (a steady floor) and
  3× (an OFDM burst 6 dB over the noise still counts). A receiver's AGC moved the
  noise between bursts about 2.5× on the bench (FT-817), and the old fixed 1.5×
  held replies for up to 10 s with neither radio keyed. A hold of 2 s, and one at
  the 10 s cap, is logged with the level, floor and threshold.
  (`GQTOR_CS_RATIO=<x>`: a fixed threshold.)
  The floor itself follows the quiet noise (the 20th percentile of the last 6 s)
  down, and up by at most 3×: the FT-817's noise
  stepped up about 3× for tens of seconds at a time.
- **The first burst of a link is always answered.** A caller sends its first
  burst at once (its ack and "I heard your ANSWER", nothing typed yet) and holds
  its next one for a reply, which an empty frame never drew: about 4.4 s lost at
  every link-up, with the text typed meanwhile waiting. The answer also carries
  the advice, so the caller climbs at once (loopback: SL14 three seconds after
  link-up instead of eight). (`GQTOR_FIRST_REPLY=0` turns it off.)
- **QRT bursts are short ACK frames at the OFDM levels.** A QRT and its
  acknowledgement went as three frames at the sender's level: three SL5 frames
  (4.4 s) from a station with only acks to send, which never leaves SL5, while
  the caller waited 2.8 s for an SL14 one and keyed its second try over it. Now
  three copies of the short ACK frame (about 1.6 s with the chirp, a little more
  robust than SL5) at any OFDM level: a link's end went from 7.2 s (or a second
  try) to 3.7 s on loopback. (`GQTOR_QRT_SHORT=0`: at the level, as before.)
- **One step down per advice the peer could have heard.** A burst heard but not
  decoded advises the peer one level lower. Several looks at one burst (the
  capture cap, then the burst's end) and the peer's next burst, sent before it
  could have heard us, each stepped the advice down again: SL6, SL5, MF5 in 5 s
  on the bench (2026-12-10), and the sender then spent 13 s at MF5 on a channel
  that carried SL7. A further step now waits until we have sent a burst since
  the last one. (`GQTOR_FAIL_STEP_ONCE=0`: a step at every failed look.)
- **A burst heard but not decoded on two looks is passed over.** A look that
  decodes nothing keeps its audio for a look at another level, so after a failed
  probe the receiver re-read the dead burst at every capture cap, about 1.5 s a
  look, fell about 10 s behind the air, and the cap then cut the sender's next
  burst after its first few blocks (the rest carry no chirp and were lost). Now,
  after a second look at the same audio decodes nothing, the next look starts at
  that window's end. Simulator, 2026-12-11, paired seeds, 60,000 characters in
  200 s: clean 14 dB 30,500 -> 36,800 (6 of 6), quiet rural 20 dB 18,100 ->
  24,300 (5 of 6), quiet rural 25 dB 22,600 -> 32,600 (5 of 6), polar flutter
  25 dB 11,100 -> 14,300 (48 pairs, 33 won), residential 25 dB 5,600 -> 5,900
  (36 pairs, within the spread). About one skip in six passed over audio that a
  later look would have decoded; the net is still a gain. Starting the next look
  just past the dead burst's chirp instead lost the whole clean 14 dB gain.
  (`GQTOR_SKIP_DEAD=0` turns it off.) Since 2026-12-12 a skip stops short of a
  second chirp found inside the skipped window (`GQTOR_SKIP_SECOND=0`: off). It
  never fired in 175 skips across residential, polar flutter and clean channels, so
  it has no measured effect.
- **The peer's level is known from link-up.** Both ends start at the level the
  call advised. When it was unknown (a peer that had only sent short ACKs), a
  burst heard but not decoded advised the peer the ladder's floor, MF3, instead
  of one level down (bench, 2026-12-10).
- **Acks follow the peer's level only while it sends data.** A station with
  nothing of its own to send acks no faster than the level the peer sends at.
  That level was also taken from the peer's ANSWER (an M-FSK call frame), and a
  peer that sends only short acks never changes it: a data sender whose queue had
  just emptied dropped from SL10 to MF3 for its QRT and keepalives (bench,
  2026-12-10: 8 s more at every link's end, and in a keyboard QSO every pause).
  The rule now applies only within 60 s of the peer's last data.
  (`GQTOR_ACK_FOLLOW_ANY=1`: as before.)
- **Carrier sense by band contrast.** Once the receiver has heard both bursts and
  quiet (at least 20 of the last 100 chunks, 8 dB between their 10th and 90th
  percentile band contrast), carrier sense uses the burst band's contrast instead
  of the audio level: busy at 6 dB over the quiet contrast, free at 2 dB, with the
  level test between those and before enough has been heard. The contrast does
  not move with the receiver's AGC. Bench, 2026-12-10, text both ways at once, 60
  lines each way, three pairs: 8,400–14,400 cpm with it, 2,300–4,200 without it
  (every line delivered in all six runs). On the one-way weak path it changed
  nothing (overlaps there were already about zero). (`GQTOR_CS_CONTRAST=0` turns
  it off.)
- **Each block says how many follow it (2026-12-12).** A fade or a static crash
  near the end of a burst could make the receiver decide the burst was over and
  key its reply into the rest of it: the reply was lost, and the sender waited out
  its reply timer. In the simulator, 233 of 312 such collisions (NVIS and noisy
  urban) came right after the replying station had decoded blocks of the very burst
  it keyed into. Now the first byte of every OFDM data and ping frame carries, in
  its top three bits, how many more blocks of the same burst follow (up to 7), and
  the sequence count in its low four bits. A receiver that decoded any block holds
  its reply until the last announced block has ended (log: "the peer's burst has
  blocks to come"). Both ends must advertise it (capability id 12, the retired SL1
  rung's, which no earlier build advertised by default), so a link with an older
  build is unchanged. Simulator, 144 links in pairs, 12–24 seeds a channel:

  | Channel | Throughput | Collisions per link |
  |---|---|---|
  | NVIS 25 dB | +921 cpm (+29 %, 16 of 24 seeds better) | 5.8 → 2.7 |
  | Noisy urban 25 dB | +812 cpm (+32 %, 16 of 24) | 4.3 → 2.6 |
  | Clean 14 dB | +90 (no change) | 0 → 0 |
  | Polar flutter 25 dB | −842 ± 1,171 (within the spread) | 0.1 → 0.1 |

  (`GQTOR_BURST_REM=0` leaves the capability out.)
  The first version took a block's length from the normal pilot spacing, but under
  fading bursts use dense pilots (blocks about 30 % longer), so most of the replies
  that still hit the peer's burst keyed 0.4–0.85 s early. Fixed the same day:
  NVIS 25 dB +20 % (17 pairs, 11 better; within about 1.5 standard errors), collisions
  per link 2.8 → 2.3.
- **No reply into a burst the peer has already begun (2026-12-12).** A late NAK, or
  a reply delayed by carrier sense, could key after the peer had started its next
  burst. Before keying, the receiver now looks for a chirp in audio it has not yet
  decoded; if there is one, it holds the reply until it has looked at that burst
  (at most one burst length plus 1 s), and drops the reply if the new burst made
  it stale. Simulator, 96 links: collisions per link noisy urban 25 dB 1.8 → 1.2
  and NVIS 25 dB 1.8 → 1.3; throughput unchanged within the spread on every
  channel (NVIS −263 ± 327, noisy urban +71 ± 584 cpm). It fired 49 times in 48
  links. Kept on for the airtime it no longer wastes (`GQTOR_CHIRP_HOLD=0` turns it off).
- **A burst's end is checked against its band.** The receiver decides a burst is
  over when the last 0.1 s of audio falls back to the noise floor. A radio's AGC
  holds the audio's power nearly constant: an IC-7300 hearing a weak FT-817
  turned its gain down while the burst was on, the noise outside the burst's band
  fell 6–13 dB, and the whole audio rose only ~1 dB though the burst decoded at
  9 dB per carrier. The test then fired inside bursts (the chirp found, its first
  block not yet in: "heard but not decoded at any rung", advice one level down;
  or some blocks in: the rest stranded, and our reply keyed over them), one block
  before a burst's end (the AGC's undershoot after it), or after a long burst not
  at all until the ~10 s cap. A burst's band (600–2500 Hz) against the bands just
  outside it does not move with the AGC (~6 dB in noise, ~19 dB with the burst
  on). Each 0.1 s of the capture window is scored by it: while the last 0.1 s
  still stands well over the window's noise, the burst is not over; once it is
  back at the noise (and quiet), it is, however little the burst raised the
  power. With no noise in the window to compare, a weak burst, nothing outside
  the band, or our muted receiver in the last 0.1 s, the power test decides
  alone, as before (`GQTOR_BURST_CONTRAST=0`: off). Replayed on the bench
  recording: blocks decoded 394 → 475, looks inside a burst 119 → 9, looks at the
  cap 157 → 94. A look
  launched by the ~10 s capture cap whose chirp came too late in it for the
  slowest level's first block is kept for the look at that burst's end instead of
  being logged as a failure (`GQTOR_CAP_INCOMPLETE=0`: off). `tools/gqtor-replay`
  replays a recording (`SIGNUM_REC_AUDIO`) through the receiver: every burst with
  a full window, one window, or the live capture's looks (`--live`).
  It also ended the SL7/SL6 ping-pong on the weak bench path (FT-817 at lowest
  power into the IC-7300): the receiver's ack keyed about 0.9 s before the
  sender's burst had ended (a power-based end at 563.6 s, the true end at
  564.8 s), the collision lost the ack, and the sender took the missing ack as a
  failed level and stepped down, then back up. Since the band test: 9 missed
  acks in 103 bursts, 7 of them in runs with it turned off, the other 2 failed
  probes of a faster level.
- **A late NAK.** A station that has heard two of the peer's bursts in a row
  without decoding either, and has sent nothing for 10 s, answers with its
  acknowledgement and its advice to go lower. A receiver with only
  acknowledgements to send used to stay silent while it could not decode, so
  its advice never left it and the sender took the silence for a dead peer
  (`GQTOR_LATE_NAK=0`: off). With data outstanding, the dead-peer limit is
  twice the idle one (180 s or more), so a link recovering at the floor is not
  cut off.
- **A failed probe answered by the peer** (`GQTOR_PROBE_NOPROG=0`: off). When
  a probe of a faster level fails, the receiver's late NAK (an acknowledgement
  with nothing new and lower advice) used to drive the sender's next burst at
  once, at the failed level. The reply timer, where a lost burst is counted,
  never fired, so the sender resent at the probe level until the 25 s watchdog
  dropped the link to the floor. Such a reply now counts as a lost burst.
  Simulator, clean 14 dB, 60,000 characters in 200 s, 6 paired seeds: 17,900 to
  31,300 characters a minute, every run complete (before: 5 of 6 stopped at
  83 %). On quiet rural 20 dB it acted in 3 of 12 runs (+164 %, 0, +16 %); on
  polar flutter 25 dB it never acted.
- **The receiver follows the sender to the floor.** A sender's watchdog resets it
  to the floor level on its own after 25 s without acknowledgements, but a
  receiver with nothing of its own outstanding runs no watchdog. One that has
  decoded nothing for 25 s from a peer that was sending it data now listens at
  the floor too; before, it kept expecting OFDM, ran no M-FSK looks, and dropped
  the live link (`GQTOR_RX_FOLLOW=0`: off).
- **Into the M-FSK floor on a second loss.** A burst at the lowest OFDM level
  that gets no reply is sent once more there before the next burst drops to an
  M-FSK level, unless the peer is advising an M-FSK level itself. One missed
  reply at link-up had put the sender on MF5 for ~15 s (`GQTOR_MFCROSS_NOW=1`:
  drop on the first loss).
- **No burst stacked behind one on the air.** While a burst of ours is on the
  air, no second one is queued behind it (the peer answers the first, and the
  second keyed over that answer); a retransmit also waits while a decode of the
  peer's burst is still running. The wait for a reply on a new link is sized for
  a reply at the level the link started at, not the slowest agreed level (an MF3
  block made every missed reply cost ~10 s). The QRT acknowledgement wait allows
  for the level we advised the peer.
- **A sender with text queued is never left with nothing to send it
  (2026-12-13).** Under static the receiver is often behind the air, so the peer's
  reply to a burst is sometimes decoded only after the sender's next burst (its
  retransmit) has keyed. That late reply acknowledged the burst on the air as well,
  so nothing was outstanding any more, and the burst it should have driven was
  refused (no burst is stacked behind one on the air). If the peer's reply to the
  burst on the air was then lost too, the reply timer found nothing outstanding and
  did nothing: the sender sat silent with text queued until the watchdog, about
  25 s later, and in the old logic that watchdog then dropped the link to the M-FSK
  floor (a 27 s MF3 burst). Now the reply timer sends what is queued when everything
  it had out is acknowledged (log: "our burst is acknowledged but nothing followed
  it"). `GQTOR_TIMER_SEND=0` turns it off. Simulator, 25 dB, 60,000 characters in
  200 s, seeds 4101-4108 on noisy urban and NVIS, old logic and `GQTOR_CTRL=1`, the
  two arms interleaved (64 links, build VM heavily loaded): without it, 6 such
  stalls in 5 of 32 links, silent for 5-32 s after the reply timer did nothing,
  and 4 silences on the channel longer than 20 s (21-35 s); with it, the timer
  sent the queued text 7 times in 5 of 32 links, and no silence was longer than
  17 s. Throughput: no change beyond the spread (it acts in about one link in
  six, and links under static vary by ±30 % between runs): noisy urban −2 %
  (CTRL) and −38 % ± 38 % (old logic, with two links stuck from link-up in which
  it never acted), NVIS +4 % (CTRL) and +47 % ± 27 %; 15 of 32 seeds better.
  The 10-17 s silences that remain (42 in the 32 links with it) are not this stall.
  In 30 the sender's reply timer was running and fired inside the silence; in the
  ones looked at, it was held by listen-before-talk, up to its 12 s cap, while a
  look at the peer's audio was still decoding (under static the receiver, behind
  the air, launches one look after another; `GQTOR_HOLD_ONE`, measured and not
  adopted and since removed, is the one attempt at that so far). The other 12 ended with the peer's
  reply, mostly the slow turnaround after an M-FSK floor burst.
- **Measured, not adopted: the reply timer waits only for a look that may hold
  the answer (2026-12-14, `GQTOR_FRESH=6`; off by default).** The timer is held
  while a look at the peer's audio is decoding, 0.3 s at a time up to 12 s. With
  it, the timer is held only if the peer has sent a chirp since our burst ended (the
  station searches the new audio for one, incrementally, at most once per hold
  step). Two kinds of look are no longer waited for while no such chirp has come:
  a look whose audio began before our burst ended (bit 2: it cannot hold the
  answer to that burst), and a repeat look at a burst whose first block was
  already wholly in a look and decoded at no rung (bit 4: a "dead" chirp; a look
  that decodes nothing keeps its audio, so the receiver re-reads such a burst with
  a little more audio each time, and the M-FSK keep can hold the window start
  there). Not at an M-FSK floor rung, whose frames carry no chirp. Nothing changes
  on the air. Where the time went first (simulator, 25 dB, noisy urban and NVIS,
  10 seeds each, each link on two VM cores, 2.4.0): of the answered bursts, the
  median from the end of the peer's burst to our reply was 0.4 s (p90 1.5-2.0 s),
  split into waiting behind an earlier look (32-59 s in all), finding the chirp
  (72-115 s), decoding (75-104 s) and the reply's own lead-in (36-51 s). Of the
  silences over 6 s, 7 of 31 were the held timer (57 s, 35 s of it the hold
  itself), 19 were the listen after an M-FSK floor burst (the floor's timing, the
  peer never keyed) and 5 a late reply. With it (same seeds, two VM cores a link,
  the arms interleaved): the timer's hold inside silences over 6 s fell from 56 s
  to 7 s, silences over 10 s from 5 (54 s) to 0; NVIS +26 % (+1226 ± 386 cpm,
  9 of 10 seeds better), noisy urban +6 % (+193 ± 496, 6 of 10), clean 14 dB
  -0.3 % (6 seeds, within the spread; it never acted there). But on one VM core
  a link, closer to a Pi 4 (same seeds, VM load average 20-45 from other work):
  noisy urban -18 % (-416 ± 496, 4 of 10 better), NVIS -7 % (-234 ± 712, 5 of 10),
  clean 14 dB -1.4 % (-649 ± 437, 2 of 6); the held-timer silences over 6 s still
  fell (13, 132 s -> 3, 28 s) but the listen silences after an M-FSK floor burst
  rose (8, 67 s -> 13, 113 s). Not a robust win, so it stays off. A guess, not
  checked: retransmitting sooner on a slow CPU drops the link to the floor more
  often. Also measured and not adopted: abandoning a look in flight (a cancel flag the decoder
  polls) and starting the next look at the peer's new chirp, so the receiver goes
  to the newest audio (bit 1; first version, with bit 2): noisy urban -33 %,
  NVIS -16 % (10 seeds, two cores). The station's bursts that no look covered
  rose 13 -> 22; the likely cause (inferred) is that at the receiving end of a
  transfer the audio before our burst holds the peer's data, and skipping it
  costs a retransmission. That code is not kept.
  All three bits (=7) were no better than the baseline (noisy urban +2 %, NVIS -10 %).
  CPU (one station's looks replayed, one core): a Pi 4 decodes them 1.45-1.65x
  slower than a build-VM core, and in the heaviest link it needed about 95 % of
  real time even with all four cores, so under heavy static the receiver on a Pi
  is close to the CPU's limit. Neither change makes the decoder cheaper.
- **The silences after an M-FSK floor burst, and an acknowledging end at the
  floor (2026-12-14, `GQTOR_MFACK=1|2`; measured, not adopted; the switch was removed on 2026-12-15).**
  Where the time goes (simulator, 25 dB, noisy urban and NVIS, 10 seeds each, two
  VM cores a link, `GQTOR_RXDBG`, 2.4.0): of 19 silences over 6 s (160 s), 16
  (134 s) followed a data burst of the sending end at an OFDM level while the
  acknowledging end was at MF5, the M-FSK floor (the "acknowledging end stuck at
  the floor" case above). In all 16 the acknowledging end had found the burst's
  chirp (in 2 to 9 looks) but decoded no block, so it sent nothing; the sender
  waited out its reply timer, which at a floor rung allows the peer's reply plus a
  quarter of a floor *data* block plus 3 s (7.65 s at MF5, against 3.2 s with the
  peer at an OFDM level), and its 0-1.5 s random back-off: 7.6-9.9 s. A lost burst
  cost a median 8.8 s with the peer at the floor and 4.1 s with it at OFDM. Two
  more were an MF5 acknowledgement the sender did not decode (the same timer), one
  a late reply. The peer's MF5 acknowledgements themselves came fast: a median
  0.20 s after our burst ended (90th percentile 2.1 s, longest 5.5 s, 132 acks).
  A larger loss sat in gaps under 6 s: the sender decoded an MF5 acknowledgement a
  median 2.85 s after it ended (an OFDM one 0.23 s), 2.8 s of idle air after every
  one (noisy urban: 302 s in 10 links, 15 % of the link time). Its receiver timed
  its looks for an M-FSK data block: the first look came only once a block and a
  quarter of audio (5.7 s at MF5) had gathered from where its window started,
  which was the start of its own muted burst, so it came a median 1.85 s after the
  acknowledgement ended and decoded a 10 s window (0.3-2.2 s). The switch acts only
  when the sender is at an OFDM level and the peer's last burst was an M-FSK one
  (decoded within 20 s) and the peer has sent no data for 30 s: `=1` sizes the
  timed looks for the peer's 0.83 s acknowledgement frame and starts the window
  where our own burst ended; `=2` also takes the floor block out of the reply
  timer (a quarter of the acknowledgement frame plus 1.5 s: 5.2 s at MF5). Unlike
  `GQTOR_ACKMF_FAST` above, the receiver keeps its M-FSK looks. It did what it was
  meant to: the acknowledgement was decoded a median 0.5 s after it ended (window
  1.8 s; `=1`, 17 acks), and the time from a data burst's end to our next burst
  while the peer was at the floor fell from 5.5 to 3.9 s (`=2`, two cores) and
  from 4.0 to 3.0 s (one core).
  Throughput, `=2` against off, paired seeds, the arms interleaved, 60,000
  characters in 200 s:

  | cores a link | channel | n | off | `=2` | difference | `=2` better |
  |---|---|---|---|---|---|---|
  | 2 | noisy urban 25 dB | 12 | 3,314 | 3,383 | +69 ± 600 (+2 %) | 6 of 12 |
  | 2 | NVIS 25 dB | 12 | 5,129 | 4,769 | -360 ± 683 (-7 %) | 6 of 12 |
  | 2 | clean 14 dB | 6 | 42,962 | 42,908 | -55 ± 235 (0 %) | 3 of 6 |
  | 1 | noisy urban 25 dB | 12 | 1,874 | 1,523 | -351 ± 328 (-19 %) | 6 of 12 |
  | 1 | NVIS 25 dB | 12 | 3,248 | 3,048 | -200 ± 652 (-6 %) | 5 of 12 |
  | 1 | clean 14 dB | 6 | 44,227 | 44,544 | +317 ± 581 (+1 %) | 3 of 6 |

  It can act only in links whose acknowledging end goes to the floor, which in
  these batches was 5 to 7 of 12 noisy urban links and 0 to 2 of 12 NVIS links per
  arm; in the rest the two arms run the same code, and their spread (NVIS 1,083
  against 4,328 cpm on one seed with neither end ever at the floor) is what these
  tables measure. So the case was forced: with the test hook
  `GQTOR_TEST_ACKRUNG=21` the acknowledging end acks at MF5 in every link
  (cpm, 200 s, paired seeds):

  | batch | cores a link | links at once | channel | n | off | `=2` | difference | `=2` better | silences > 6 s (off -> `=2`) |
  |---|---|---|---|---|---|---|---|---|---|
  | f1 | 1 | 12 | noisy urban 25 dB | 12 | 1,365 | 2,141 | +776 ± 563 (+57 %) | 8 of 12 | 30 (251 s) -> 23 (149 s) |
  | f1 | 1 | 12 | NVIS 25 dB | 12 | 2,233 | 3,016 | +783 ± 584 (+35 %) | 7 of 12 | 32 (289 s) -> 22 (179 s) |
  | f2 | 2 | 6 | noisy urban 25 dB | 12 | 2,278 | 2,518 | +241 ± 440 (+11 %) | 7 of 12 | 35 (322 s) -> 24 (160 s) |
  | f2 | 2 | 6 | NVIS 25 dB | 12 | 4,171 | 4,041 | -130 ± 914 (-3 %) | 6 of 12 | 26 (227 s) -> 22 (187 s) |
  | r2 | 2 | 5 | noisy urban 25 dB | 8 | 2,515 | 2,688 | +173 ± 1,000 (+7 %) | 3 of 8 | 27 (221 s) -> 19 (133 s) |
  | r2 | 2 | 5 | NVIS 25 dB | 8 | 4,608 | 4,550 | -58 ± 1,039 (-1 %) | 4 of 8 | 22 (185 s) -> 13 (96 s) |
  | r1 | 1 | 5 | noisy urban 25 dB | 8 | 1,132 | 1,563 | +431 ± 189 (+38 %) | 6 of 8 | 30 (241 s) -> 18 (123 s) |
  | r1 | 1 | 5 | NVIS 25 dB | 8 | 4,025 | 3,609 | -416 ± 553 (-10 %) | 2 of 8 | 18 (152 s) -> 17 (130 s) |
  | r1 | 1 | 5 | clean 14 dB | 4 | 44,035 | 44,302 | +266 ± 330 (+1 %) | 3 of 4 | 0 -> 0 |

  f1 and f2 ran with the build VM's load average at 45-120 (other work on it);
  r1 and r2 at five links at once, still at a load of 39-49, part of it other
  helpers' unpinned stations. In every batch the silences over 6 s fell by a
  quarter to a half and the sender's turnaround with the peer at the floor by
  0.5-1.0 s (r2 4.09 -> 3.44 s, r1 3.09 -> 2.64 s), but throughput moved only on
  noisy urban, and NVIS went from +35 % (f1) to -10 % (r1) on one core.
  Not adopted: in ordinary links it is not a measured gain on either channel, on
  one core or two; forced, it gains on noisy urban in all four batches but only
  once beyond two standard errors, and is level or worse on NVIS in three of four.
  Why the shorter silences do not turn into throughput on NVIS is not
  established. Also
  measured: on noisy urban the simulator itself ran slower than real time, because
  its stations are joined in lockstep and one whose audio loop falls behind holds
  the channel back: the stations' clocks reached 83-87 % of real time on two VM
  cores and 51-53 % on one (NVIS 98 % and 73 %, clean 100 %), 43-69 % in the
  forced tests. On the air the receiver would fall behind instead; the throughput
  figures under heavy static are partly a measure of CPU.
- **The answerer waits for the caller's first burst.** On a direct call the
  answering station sends nothing, even text typed as the link came up, until it
  has heard the caller's first data burst; that text then goes with its reply.
  Before, both sent at once at link-up and neither decoded the other.
- **No OFDM advice from an M-FSK burst.** Like the call's, the advice from a burst
  received at an M-FSK level is at most the lowest OFDM level: an MF3 burst read
  54 dB and advised SL13, where nothing decoded.
- **A dead peer ends the link with data outstanding too.** Nothing heard from the
  other station for the idle limit (90 s, longer with the M-FSK floor; twice that
  with data outstanding) ends the link whether or not data is waiting; a sender used to keep resending at the floor
  for about 12 minutes to a station that had already gone.
- **The front panel on a GQTor link.** Characters received, packet checks
  (good / error / repeat) and Quality count GQTor frames as they count P3 packets;
  before, a receiving station's counters stayed at 0 (P1 links' characters received
  too).

## Performance — measured in the simulator, not yet on air

**2026-12-06, at the same transmit PEAK power** (`--pep-snr`: the noise is fixed
against a tone at the transmitter's peak, which is how a rig is limited and the one
reference that does not move with the rung: every burst is sent at the same peak, so
a rung with lower peaks puts more average power on the air). Two real stations over
the simplex simulator on its fixed noise floor ([simulators](simulators.md#the-noise-floor-is-fixed)),
the first 60,000 characters of the GPL-3 text, a direct GQTor call
(`--gqtor-call always`) against the same text over P3, 200 s at most. Characters per
minute over the whole transfer, start-up included; a percentage is the share of the
text delivered in the 200 s. Two runs each (two noise seeds).

**Measured 2026-12-06 afternoon, three runs each (three noise seeds),** on the code
committed with this table (advice table re-measured, rate-1/4 SL5 code, offset
memory, entry level 2, fast ANSWER), after the simulator fix of the same day (atmos
38b469a: until then the simulated band went almost silent between transmissions,
and every earlier figure, P3's too, was measured on that channel). A range is the
share of the text delivered in the 200 s, worst and best run.

| channel, S/N against the peak | GQTor | P3 |
|---|---|---|
| clean, 40 dB | **~161,000** | ~34,000 |
| clean, 26 dB | **~101,000** | ~34,000 |
| clean, 14 dB | **~38,500** (12-11: ~31,300, see below) | ~21,800 |
| quiet rural, 25 dB | **~48,000** | ~26,800 |
| quiet rural, 20 dB | **~31,500** | ~18,400, 90-100 % |
| residential, 25 dB (power-line comb) | **~16,900**, 78-100 % | ~11,800, 59-70 % |
| polar flutter, 25 dB | **~20,200**, 91-100 % | ~10,400, 54-61 % |
| NVIS, 25 dB (heavy static) | 8-14 % | 0-14 % |
| noisy urban, 25 dB (static, a carrier, a comb) | 15-28 % | 0-24 % |

(Where the text did not all arrive, the characters per minute are what arrived over
the 200 s.) **Re-measured 2026-12-11 (clean 14 dB):** the table was
measured at commit 0b53ee3 with `GQTOR_ADAPT=1` (speed adaptation was still opt-in
then). The same commit still gives ~38,500 today on the same simulator, so the
simulator has not changed. Later code fell to ~15,000 in three steps: ~33,000 with
the M-FSK floor on by default (c29b0bf: the reply wait was sized for an MF block,
so a failed probe cost 18 s instead of 11 and the watchdog fired; the same commit
before it, b38f282, gives ~38,300), ~23,000 with the shorter reply wait of 4ad29be,
and ~15,000 from the failed-probe bug fixed the same day. With that fix it is
~31,000. Most of the rest is a receiver that falls behind after a failed probe
(fixed the same day: ~36,800, see the link layer above); the link also starts one level
lower after an M-FSK call (~2 s). The other rows have not been re-measured. GQTor is now at or ahead of P3 on every channel, the two heavy-static
ones included, where it was behind in the morning's table; there both move only a
fraction of the text, and the runs vary more than the difference. **Why not average
S/N:** with
`--snr` the simulator sets the noise against each transmitter's average power over
the run, and that average depends on which rungs it happened to send (the clipped
robust rungs carry ~4 dB more average power at the same peak than 64/256-QAM), so a
change to the ladder moved every rung's noise by 1–2 dB and confounded A/B
comparisons. The earlier tables below are on `--snr`, and on the old channel.

**Measured and not adopted** (three seeds each, 2026-12-06; the switches named here were removed on 2026-12-15 with
the code of the losing side, and their names are kept for the record):
- `GQTOR_FAIL_BACKOFF=1` (a level that keeps failing waits longer: each loss
  doubles the clean bursts needed below it before it is tried again, 1 to 8): on
  the air, on the weak bench path, alternating runs of 60 lines, off ~5,200
  characters/min, on ~1,200 (2026-12-10). The lower levels lost bursts too, so
  holding the sender there only cost speed.
- **Heavy static (2026-12-11, simulator, six seeds each).** On `nvis` and
  `noisy_urban` GQTor delivers about 10 % and 7 % of the text in 200 s, and only
  28 % and 12 % even at 35 dB, so the limit is timing, not S/N: the decoder is
  busy about 80 % of the time (most of it trying every M-FSK level on every
  look), so acks are decoded late; a third of the data bursts the far end decoded
  did not advance the sender; and the watchdog's drops to the M-FSK floor
  delivered nothing. Carrier sense and the burst end by band contrast read "can't
  tell" on the simulator's white static and fall back to power, which is
  harmless. Three changes were measured and not built in: trying only nearby
  M-FSK levels (`noisy_urban` +65 %, `nvis` −8 %, flutter −10 %), sizing the
  reply wait from the peer's actual replies (worse everywhere), and a longer
  watchdog after long bursts (12 seeds: `nvis` −3 %, `noisy_urban` −16 %). The
  next candidate is a cap on the decoder's work per look (untested).
- `GQTOR_CAP_SPLIT=1` (2026-12-11, simulator): a capped look that cut a burst
  looks again from its chirp. Clean 14 dB ~36,800, the same as passing over a dead burst
  (above, which keeps the cut from happening); a first version, which dropped the
  cut look's blocks, lost on quiet rural and flutter.
- **A short probe burst** (a faster level tried with a 2 s burst instead of the
  normal length): on the air, weak bench path, five alternating pairs of 60
  lines, normal length 10,700 characters/min, short 9,000 (2026-12-10). With so
  little text queued the bursts were short anyway; the runs differ by whether
  one SL8 probe fails, not by its length. Not built in.
- `GQTOR_NAK=1` (answer at once when a burst's preamble is heard but nothing
  decodes): clean 14 dB 35,600 -> 9,100 characters/min; a false NAK costs a cycle.
- `GQTOR_NOACK_SAME=1` (resend the first unacknowledged burst at the same rung):
  quiet rural 20-25 dB -25 %; the step-down after a lost ack is the better guess.
- `GQTOR_SHORTACK_ALL=1` (the 0.41 s ACK frame on every rung, not only the robust
  ones): within the run-to-run spread on every channel (clean 14 dB +6 %, quiet
  rural 25 dB -9 %).
- **A smaller advice margin** (2 dB over a rung's need, the default): 1 dB or 0.5 dB
  everywhere lost 7-40 % on quiet rural and flutter; 1 dB only while the channel reads
  steady lost 8-27 % on quiet rural, because the steadiness test (pilot coherence, a
  flat band) also passes on a slowly fading channel; clean channels gained 0-2 %. Left at
  2 dB.
  **One exception, adopted 2026-12-08:** between the top M-FSK level (MF5) and the lowest
  OFDM level (SL5), and only while the channel reads steady, the margin is 0.5 dB, the same
  in both directions. With the full 2 dB, a clean +2 dB link sat on MF5 at about half
  SL5's rate. Measured (6 seeds per channel): +6 to +11 % on clean +6/+2/0/-2 dB, quiet
  rural +4 dB and polar flutter +4 dB, -6 % on clean +4 dB (within the spread).
  `GQTOR_UPX_MARGIN=-1` restores the full margin; another value replaces 0.5.
- **A longer first burst** (`GQTOR_BURST_START`, 4 s default; it then grows to the
  8 s cap): starting at 6 or 8 s moved throughput between -9 and +12 % with no pattern
  across channels (6 runs each, 60,000 and 6,000 characters). Left at 4 s.
- `GQTOR_MISS=99` (the expected level decodes past any number of failed blocks
  instead of stopping after 2): halves the bursts that deliver nothing on quiet
  rural, but with or without selective repeat throughput moved -11 to +12 % with no
  pattern (6 runs each). Left at 2. `GQTOR_LENIENT2=1` (the advised level as lenient
  as the expected one) likewise showed nothing outside the spread.
- **SL7b re-checked** (6 runs each, 2026-12-06 afternoon): with it against without,
  clean 10 dB +19 %, clean 14 dB +2.5 %, quiet rural 15 dB -2 % (within the spread),
  quiet rural 20 dB +19 %. It stays.
- **The burst length cap** (`GQTOR_BURST_MAX`, 8 s): 4, 6 and 10 s were all within the
  run-to-run spread (clean 40 dB: 4 s -4 %, 6 s +2 %; quiet rural 20 dB: 4 s +5 %, 10 s
  +11 %; residential 10 s +17 %, with seeds differing by up to 2x). Left at 8 s. On the
  fading channels three runs are too few to see a 10 % effect.
- **SL9b, 16-QAM rate 0.85** (between SL9 and SL10, 6 dB apart; it decodes at 20.5 dB
  below the peak, half-way): +1.6 % on clean 23 dB, -3 % on clean 20 dB, +2-3 % on quiet
  rural as a steady-channel-only rung, -10 to -25 % on rural and flutter when allowed
  everywhere. The sender already probes one rung above the advice after 3 clean bursts
  (clean 23 dB: SL9 -> SL10, which held), so the gap costs less than the table suggests.
  Removed.
- `GQTOR_ADVTAIL=1` (advise the rung from the last 3 decoded blocks of a burst, not
  its median, for slow fades): no better anywhere (quiet rural 20 dB -7 %, 25 dB
  +2 %, residential -12 %, flutter -5 %, clean 14 dB -6 %): one burst's tail is a
  noisier guess than its median.

Fixed in the receiver on 2026-12-06 (in these numbers):

- **Deaf after a collision.** The noise floor is read once per turn, just after our
  own burst ends, when the peer cannot have begun its reply. If our burst overlapped
  the peer's, that read took signal + noise, no chunk then looked loud enough to
  start a burst, and the receiver heard nothing more until the link timed out (it
  re-reads only after its own next transmission). The floor is now also held at or
  below the 20th percentile of the last ~6 s of 100 ms chunks: the noise between
  bursts. Clean 4 dB average S/N went from 2–40 % of the text to 30–39 %.
- **A lost first block lost the burst.** The first block decides the rung, so a
  burst near its rung's threshold whose first block failed was thrown away whole
  (17 frames at SL10). The most likely rung now decodes on past a failed block
  (stopping after two in a row; each block after a failure must pass the frame
  check itself).
- **Noise alone started bursts.** In noise, every 25 ms chunk counted as "loud"
  against 1/16 of the loudest, so the receive window never advanced and noise alone
  passed the burst-end test every few tens of ms, each a wasted decode. A chunk now
  has to clear the floor by more than a noise chunk varies, and a "burst" has to be
  above the floor by more than the window's noise varies.
- **Static is suppressed softly.** The receiver used to zero samples over 4x the
  local level; under heavy static most impulses sit inside the signal's own
  amplitude range, where no threshold can reach them. It now fits each 2048-sample
  stretch as a mixture of two Gaussians (signal plus background, and impulses on
  top), and replaces each sample by its expected clean value: nothing to tune, and
  a stretch with no impulses, or one across a burst's edge, is left alone. Through
  the burst decoder under the simulator's close-lightning static (8 % of samples at
  800x the background), at the same transmit peak: SL5 82 % -> 100 % of blocks at
  5 dB below the peak, SL7 40 % -> 100 % at 14 dB, SL8 0 % -> 97 % at 24 dB; no
  change on plain noise. On whole links the gain is smaller (NVIS 20 dB 4 % -> 9 %
  of the text, 30 dB 15 % -> 19-25 %): the link then runs on the robust rungs, where
  the ack and the turnaround take half of each cycle. `GQTOR_BLANK=3` is the old
  blanker, `=0` none.
- **The agreed ladder is in speed order** (it was sorted by mode id, which put the
  new SL7b, id 15, last: the receiver's "fastest first" trial order was wrong).

**Older table (2026-12-05, on the old noise floor, link starting on P3):**

Two real stations over the simplex (half-duplex) simulator, sending the first
40,000 characters of the GPL-3 text, with the link starting on P3 and upgrading to
GQTor. Characters per minute over the whole transfer, start-up included; P3 is the
same text on the same channel with GQTor off. Measured 2026-12-05.

| channel | GQTor | P3 |
|---|---|---|
| clean | **~65,000** | ~32,000 |
| quiet rural, 15 dB | **28,000–34,000** | ~22,000 |
| residential, 20 dB (with the power-line comb) | **~16,000** | ~13,000 |
| polar flutter, 25 dB | **20,000–25,000** | ~14,000 |
| polar flutter, 20 dB | **~22,000** | ~9,300 |
| NVIS, 20 dB (heavy static) | 50 % of the text in 400 s | 57 % |
| noisy urban, 20 dB | 40 % of the text in 400 s | 81 % |

GQTor rows: upgrading as soon as both ends are known Signum
(`GQTOR_ENTRY_LEVEL=2`) and adaptive pilots. With the default (upgrade only once P3
reaches its top level) a fading link spends 40–140 s on P3 first: polar flutter
20 dB then runs at ~12,000 and quiet rural at ~28,000, and the two static channels
stay on P3 (80 % of the text).

On a clean channel the top level (SL14, 256-QAM rate 0.85, four LDPC codewords
per block) delivers about 6.4 kbit/s after ARQ, and compression turns that into
the text rate above. In steady state 82 % of the airtime is data; the rest is the
turnaround and the ack. Where GQTor is behind:

- **Heavy static (NVIS, noisy urban).** GQTor falls to SL5 and moves less text than
  P3. Being worked on. Under such static both deliver little (0–18 % of 60,000
  characters in 200 s in the simulator).
- **Start-up through P3.** A link that starts with a P1 call reaches GQTor only
  through P3. Since 2026-12-06 it steps up to GQTor at P3 level 2 instead of 5
  (`GQTOR_ENTRY_LEVEL`, both ends the same): quiet rural 20 dB +25 %, 25 dB +12 %,
  polar flutter +26 %, residential +15 %, clean 14 dB +5 %, clean 26 dB unchanged
  (3 runs each). A direct GQTor call ([Calling with GQTor](#calling-with-gqtor))
  skips P3 altogether.

> **Reachability note:** a link that starts with a P1 call is upgraded from an
> established P3 link, so on a channel too poor for P3 to negotiate the upgrade it
> stays on P3. A direct GQTor call does not depend on P3: its CALL and ANSWER are
> sent at SL5, which holds (29 of 30 blocks) with white noise only 2 dB below the
> transmit peak, measured over the simulator's whole 4.8 kHz band (2026-12-06).

### Heavy static and timing races (2026-12-11, simulator; measured, not adopted)

The measurements are in `wip/` (not published). The A/B switches named here were removed on 2026-12-15 with the code
behind them, except `GQTOR_GOODPUT` (kept, undecided); `signum --list-knobs` lists what is left.

- **The sender waits for the peer's late NAK (`GQTOR_LNAK_GUARD=<s>`, off).** In 2.4.0 a clean channel no longer
  produces late NAKs at all (43 simulated links at 14 dB), so the collision with the sender's retransmit seen in 2.3.0
  is gone there. Under heavy static about 1 late NAK in 14 still collides; it costs that exchange, not a watchdog.
  Adding 1.5 s to the sender's retransmit back-off while the peer has been silent 9.5 s did not reduce those
  collisions (6 of 47 against 4 of 39): they come from a receiver seconds behind the air or from the end of a
  carrier-sense defer, not from the timer. cpm within the spread on noisy urban, NVIS and residential 25 dB (12 paired
  seeds each). Not adopted.

- **Adopted: an OFDM burst is decoded before the M-FSK search (`GQTOR_OFDM_FIRST`, 2026-12-13).**
  Most of the idle air under heavy static followed bursts that were decoded, but late, and
  the decode time grew with the look's window. Timing each stage of the decoder
  (`GQTOR_PROF=1`, 4 links of noisy urban and NVIS at 25 dB) showed where it went: the M-FSK
  acquisitions took 75 % of all decode time (149 of 192 s at the data sender, 221 of 308 s at
  the receiver), and they ran first, on nearly every look, because the short acks of the floor
  level next to the lowest OFDM level are always candidates. A look holding an OFDM burst that
  would decode paid for a search of its whole window for M-FSK frames before the OFDM decode
  began. Now, when the peer's last burst was at an OFDM level, the OFDM levels are tried first
  and the M-FSK search runs only if they decode nothing; with the peer at an M-FSK level the
  order is unchanged. One thing is given up: an M-FSK frame ahead of a decoded OFDM burst in the
  same window is not looked for (the peer keys once per turn, so that frame was already a missed
  turn). A/B on paired seeds (60,000 characters in 200 s, on a build VM at load 70–90):

  | channel | n | cpm off | cpm on | difference | on better |
  |---|---|---|---|---|---|
  | noisy urban, 25 dB | 16 | 1,542 | 1,969 | +426 ± 335 (+28 %) | 11 of 16 |
  | NVIS, 25 dB | 16 | 1,755 | 2,651 | +896 ± 330 (+51 %) | 11 of 16 |
  | clean, 14 dB | 8 | 34,879 | 38,293 | +3,414 ± 923 (+10 %) | 8 of 8 |

  From a data burst's end to its decode (median / 90th percentile): noisy urban 1.37 / 6.40 s →
  0.35 / 2.70 s, NVIS 1.38 / 5.44 s → 0.20 / 1.72 s, clean 14 dB 0.98 / 1.69 s → 0.40 / 0.81 s.
  The VM was heavily loaded, which stretches every decode; on a quiet machine the absolute times
  are shorter and the gain probably smaller (not measured). It saves CPU rather than spending
  it, which matters on a Raspberry Pi. `GQTOR_OFDM_FIRST=0`: the old order. Replayed offline on
  308 windows the live receiver saw (one noisy urban and one NVIS link), both orders reached the
  same decision on every one.
- **Measured, not adopted: the M-FSK spectrogram's rows kept by stream position
  (`GQTOR_GRID_ABS=1`, 2026-12-13).** Successive looks transform the same audio again, because
  the window start moves and the exact-match row reuse needs the same start. With the switch
  the rows (and the static suppressor's stretches) sit on the receive stream's own grid and a
  row whose audio matches an earlier look's within −30 dB is reused. Replayed on 176 windows of a
  noisy urban link (with `GQTOR_OFDM_FIRST` on): the same decision on every window, 61 % of rows
  reused, but total decode time fell only about 5 % (130 → 123 s); after the change above, the
  spectrogram is no longer where the time goes (failed OFDM decodes and M-FSK candidate decodes
  are). Not run as a link A/B. Off.
- **Adopted: less decoding of what cannot decode (`GQTOR_RHO_GATE`, `GQTOR_FSK_NOREDO`,
  2026-12-13).** Replaying 694 windows that the stations of a noisy urban link and an NVIS
  link (25 dB) received showed where the decode work went after the change above: M-FSK
  candidate decodes, failed OFDM decodes and the M-FSK spectrogram. Two kinds of decode could
  never succeed:
  - *Fallback levels whose pilots are not there.* A look whose chirp is found but whose most
    likely level fails tries every other level at both pilot spacings, on the suppressed
    audio and then on the raw audio, ~30 decodes. Before each of those, the pilot coherence
    of its first block is now measured from the pilot rows alone (about 1 % of a decode). In
    the replay every block that decoded read at least 0.62, while about half of the failed
    tries read under 0.45 (a level of the wrong block length or pilot spacing reads its pilots
    partly off the burst). Under static, a fallback level reading under 0.45 is not decoded.
    Not without static (fast flutter decodes at 0.06–0.4), and never the most likely level
    or a BPSK level (SL5 decodes where the coherence is only ~0.2). `GQTOR_RHO_GATE=0`: off.
  - *An M-FSK candidate already decoded on the same audio.* A look that decodes nothing keeps
    its audio, so the next one searches it again and finds the same candidates: 2,436 of
    7,212 candidate decodes (34 %) were such repeats, and none of them decoded. A candidate
    whose whole block was in an earlier look and failed there is not decoded again.
    `GQTOR_FSK_NOREDO=0`: off.

  Replayed with both on, 228 windows reached the same decision as without them, with 25–61 %
  fewer OFDM decodes and 8–16 % fewer M-FSK candidate decodes. A/B on paired seeds (60,000
  characters in 200 s, on a build VM at load 20–55, which roughly halves the heavy-static
  figures against a quiet machine):

  | channel | n | cpm off | cpm on | difference | on better |
  |---|---|---|---|---|---|
  | noisy urban, 25 dB | 16 | 2,027 | 2,142 | +115 ± 484 (+6 %) | 10 of 16 |
  | NVIS, 25 dB | 16 | 4,082 | 4,305 | +223 ± 443 (+5 %) | 8 of 16 |
  | clean, 14 dB | 8 | 38,198 | 38,420 | +222 ± 250 | 5 of 8 |

  The throughput gain is inside the spread; the change is kept because it reaches the same
  decisions with less work, which matters most on a slow machine such as a Raspberry Pi.
- **Measured, not adopted: no second pass over the raw audio (`GQTOR_RAW_PASS=0`, 2026-12-13).**
  When nothing decodes on the static-suppressed audio, every level is tried again on the audio
  as it was. In the replay that pass decoded no block in about 2,000 tries (~40 % of the OFDM
  decodes left after the gate above), and skipping it changed no decision on 228 windows; on
  live links it still mattered: NVIS 25 dB 4,511 → 3,251 cpm (−1,260 ± 498, better on 4 of
  16 seeds), noisy urban +335 ± 522 (9 of 16). Off: a replay of a few stations is not enough to
  call a decode path dead.
- **Adopted: the sender measures the peer's S/N from its acknowledgements (2026-12-12).**
  Short ACK frames returned before their S/N was recorded, so on a one-way transfer the
  sending end never knew how well it heard the peer, and the static hold above never
  applied there (0 of 33 cases in the simulator). Throughput measured neutral (noisy urban
  +90 ± 332, NVIS +339 ± 445 cpm, 12 paired seeds); kept for correctness
  (`GQTOR_ACK_SNR=0`: off).
- **Adopted: the fallback rungs decode in parallel (`GQTOR_PAR`, 2026-12-12).** A burst that
  decodes on no rung was tried on about 30 rung, pilot-spacing and pass combinations one after
  another, about 1–2 s on the build VM, and the reply waited for it. When the two most likely
  candidates fail the first block, the others now decode it at once on 3 threads, each with its
  own codec; the decisions and their order are unchanged (checked on a recording). A/B on 66
  paired links under 25 dB static: noisy urban +347 ± 337 cpm, NVIS +642 ± 430, residential
  +3,290 ± 1,674; clean 14 dB −492 ± 426 (no clear change). The median failed-look decode on
  noisy urban fell from 2.1 to 1.5 s. It costs CPU only on bursts the likely rung could not
  decode. `GQTOR_PAR=1` turns it off (for example on a Pi that reports CPU BUSY).
- **Adopted: the watchdog waits for a reply that may be on its way (`GQTOR_WD_WAIT`,
  2026-12-12).** A quarter of the watchdog resets under heavy static fired with the peer's
  reply in the air or starting within 1 s; the sender dropped to the M-FSK floor and keyed
  over the reply. It now waits up to 10 s more while the channel is busy, a heard burst is
  being decoded, or its own burst ended under 2 s ago. 72 paired links at 25 dB: noisy
  urban +293 ± 282 cpm (22 of 36 better), NVIS +98 ± 305, residential +102 ± 1419; 14
  resets avoided. On by default (`GQTOR_WD_WAIT=0`: off).
- **Where the idle air goes under heavy static (2026-12-13).** Every burst of 16 links (8 each
  of noisy urban and NVIS at 25 dB) was matched to the far end's looks. Bursts the receiver did
  not detect at all were rare: 2 of about 390 on noisy urban and none on NVIS, outside
  collisions. About two-thirds of the idle air came after bursts that were decoded, but late.
  Most of the rest came after bursts whose chirp was found but that no level decoded. The
  latency was the decode itself: a look's decode time grows by about 0.2 s per second of
  audio in its window, and the window held seconds of audio in front of the burst (median
  window 7–8 s for 3–4 s bursts; median 1.6–1.8 s from a data burst's end to its decode, on a
  loaded build VM).
- **Measured, not adopted: an M-FSK ack heard well advises its sender out of the floor
  (`GQTOR_ACK_ADV=1`, 2026-12-13).** A station that only acknowledges sends no data bursts,
  and only data bursts set the advice its peer gives it. So one of its short acks that the
  peer could not decode advised it into the M-FSK floor, and it stayed there: both ends then
  run floor timing. This happened in 5 of 8 noisy urban and 2 of 8 NVIS links. In those links
  the acknowledging end spent 100–190 s of 200 at the floor. With the switch on, the advice
  goes back to the lowest OFDM level, and the station did return within 7–25 s. But in this
  test the case came up in only 2 of 12 links, and both of those links delivered less than
  their pairs. Overall: noisy urban −835 ± 772 cpm, NVIS −714 ± 652 (6 seeds each). Off.
- **Measured, not adopted: a look's decode starts at its chirp (`GQTOR_TRIM=1`, 2026-12-13).** A long look holds seconds of audio in front of the burst, and the decode pays for every one of them. With the
  switch on, a look longer than 1.5 s first searches its window for a chirp and drops the audio more than 0.3 s
  ahead of it. It did what it was meant to do. On 5 seeds the median window went from 5.6–6.5 s to 1.0–3.2 s, and
  the median time from a data burst's end to its decode went from 1.1–1.3 s to 0.4 s. But throughput did not follow:
  noisy urban +78 ± 331 cpm (3 of 8 better), NVIS −588 ± 517 (−17 %, 3 of 8 better), clean 14 dB −305 ± 196 (−1 %).
  Under NVIS, the acknowledging end spent more time at the M-FSK floor with it on (57 s against 1 s, per link). The
  likely cause, not measured: a cut at the first chirp loses any burst ahead of it whose chirp correlated weakly. Off.
- **Measured, not adopted: no M-FSK floor timing for an end that only acknowledges (`GQTOR_ACKMF_FAST=1`,
  2026-12-13).** In 61 heavy-static links, throughput fell with the time the acknowledging end spent at an M-FSK
  rung: per-link correlation −0.57 on noisy urban, −0.2 on NVIS. Noisy urban averaged 3690 cpm with under 30 s
  there and 1654 with more. That end's M-FSK acks put both ends in floor timing: the data sender's listen grows by
  a quarter floor block plus 3 s, and the data receiver runs timed looks over at least a floor block. The switch
  drops floor timing when the only M-FSK rung on the link belongs to the end that acknowledges. Two conditions:
  the data goes at OFDM, and the peer was heard within 30 s at 4 dB or better. Results on 8 seeds: noisy urban
  −640 ± 478 cpm (−32 %, 3 of 8 better), NVIS +933 ± 633 (+29 %, 5 of 8 better), clean 14 dB −53 ± 134. The two
  channels pull opposite ways, each by less than 1.5 standard errors. Off.
- **Adopted: an acknowledgement at an OFDM level takes the peer's level off the floor (`GQTOR_ACK_RUNG`,
  2026-12-13).** A station keeps the level its peer last sent at, to try first and to time its listening. A short
  acknowledgement is not a level, so it never changed that record. When the acknowledging end came back from the
  M-FSK floor and acked with short OFDM frames again, the data sender still had it on record at the floor for the
  rest of the link. It kept floor timing: looks over a whole floor block, a quarter block plus 3 s more in every
  listen. And it never saw a lost OFDM ack as lost. In the earlier heavy-static logs the data sender ran 452 looks
  sized for the floor while both ends were at OFDM levels. Now a decoded short OFDM ack moves the record to the level
  we advise (or the lowest OFDM level). Simulator, 25 dB, 32 paired seeds per channel: noisy urban +206 ± 310 cpm
  (+11 %, 17 of 32 better), NVIS +376 ± 269 (+16 %, 22 of 32), clean 14 dB +33 ± 85 (12 seeds). Positive on both
  channels, but neither result is outside the spread. It is on for correctness: the level on record is now the
  peer's real one. `GQTOR_ACK_RUNG=0`: off.
- **Why the acknowledging end could not leave the floor (2026-12-13, simulator logs).** In 50 heavy-static links the
  acknowledging end was advised into the floor 14 times, and then acked at MF5 for about 185 s of 200. The data sender
  set that advice on one lost short ack. Each case came right after a short ack that measured 0 to 3.7 dB, or at
  link-up before any measurement. The static hold (4 dB) did not apply: a short ACK frame measures lower than data
  bursts (median 2.2 dB on noisy urban and 4.4 dB on NVIS, against 6.0 and 5.3 dB for data on the same links), and
  about one short ack in 20 is heard but lost. `GQTOR_ACK_ADV` did bring the end back in every link where it acted,
  but the data sender kept floor timing (see `GQTOR_ACK_RUNG` above). And with 6 seeds, of which it acted in 2, the
  measured loss was the spread between seeds.
- **Measured, not adopted: the acknowledging end probes its way back up from the floor (`GQTOR_ACK_UP=<n>`,
  2026-12-13).** After *n* M-FSK acks in a row (2 at first), the data sender advises the lowest OFDM level again. Three
  OFDM acks confirm the move. A lost one sends the end back and doubles *n*, up to 16. With `GQTOR_ACK_RUNG` on, on 16
  seeds: noisy urban −135 ± 471 cpm, NVIS +280 ± 369, clean 14 dB +2,708 ± 1,983 (6 seeds). It probed only 6 times in
  31 links, and 2 of 5 probes on noisy urban lost an OFDM ack within 30 s. Off.
- **Measured, not adopted: an acknowledging end is not advised into the floor while its short acks get through
  (`GQTOR_ACK_HOLD=1`, 2026-12-13).** It holds a lost short ack when one was decoded within 30 s, or at link-up. It
  held 4 losses in 2 noisy urban links, and its arm had no drop into the floor mid-link (5 in the two other arms). The
  link-up case did not act in the test: a condition required a decode the ANSWER does not record. That was fixed
  afterwards and has not been re-measured. It acted too rarely to measure throughput: noisy urban −107 ± 531 cpm. On
  NVIS and clean 14 dB it never acted, so its +1,055 ± 384 and −969 ± 677 there are only the spread between two arms
  running the same code. Off; worth re-testing with the link-up fix.
- **Measured, not adopted: into the M-FSK floor only on the second lost peer burst in a row
  (`GQTOR_FLOOR2=1`, 2026-12-13).** One short ack lost to a static crash advised the acknowledging end from
  the lowest OFDM level into the floor. With the switch the first loss is held (it fired 22 times in 32 links),
  but the second loss still sends that end to the floor (noisy urban 4 of 16 links against 5 of 16) and
  nothing raises it again. Noisy urban +271 ± 516 cpm (9 of 16 better), NVIS −502 ± 410 (5 of 16), clean
  14 dB +132 ± 186. Off. What remains to fix is the way back up, not the first step down.
- **Where a link sits on the ladder, and the sender's own frame count (`GQTOR_GOODPUT=1|2`, 2026-12-13; measured,
  not adopted).** Each burst's rung and the share of its frames the receiver decoded were logged on 51 baseline
  links (`GQTOR_ADLOG=1`, 25 dB unless stated). The rung advice is read from the S/N of the blocks that decoded,
  so on channels that lose blocks at a good S/N it names a rung that loses most of them: on residential the link
  spent 36 % of its data airtime on SL9, which got 18 % of its frames through, against SL8's 49 % (744 against
  1,288 bit/s of airtime); on polar flutter 53 % on SL9 at 47 %, against SL8 at 94 %. On noisy urban and NVIS
  the rung was not the problem: SL7 at about 38 % still carried more than SL6 at about 62 %. On clean 14, 20 and
  25 dB every probe of the level above the advice failed (0 of 154, 0 of 92 and 15 of 63 frames; about a tenth of
  the data airtime), and the same on the owner's 80 m QRN recording at 20 dB (0 of 165), where the advice itself
  was right (SL9, every frame through): a 120 Hz-modulated noise floor did not mislead it. With the switch, the
  sender counts per OFDM level how many of the frames it sent were acknowledged or held by the peer (halving
  every 30 s, `GQTOR_GP_HL`) and sends one level lower while that level's rate times its success beats the
  chosen one's by 10 %; never into or out of the M-FSK floor. Simulator, 7–8 paired seeds, build VM at load
  30–70: residential +49 % (5 of 7 better; delivered 51 % → 75 %), polar flutter +43 % (5 of 7), noisy urban
  +16 % (5 of 8, within the spread), clean 25 dB +2 %, but **NVIS −20 % (2 of 7)**: there `=1` guessed the
  success of a level with too few frames on record, and lost or late acknowledgements made SL7 look worse than it
  was, so it stepped down to SL6, which carries less there. `=2` (no guess) could not be measured cleanly before
  the build VM's load reached 60–90. Off; worth re-measuring `=2` on a quiet machine, and counting only bursts that
  drew a reply. The idea (rate choice by measured delivery, not S/N) is SampleRate/Minstrel's from 802.11; the
  implementation is our own.
- **Measured, not adopted: a watchdog reset goes to the lowest OFDM level first, not the
  M-FSK floor (`GQTOR_WD_OFDM=1`, 2026-12-12).** In noisy urban 25 dB the sender spends
  about 27 % of a link at M-FSK levels after ~2.75 watchdog resets. With the peer last heard
  at 4 dB or better, the first reset went to SL5 instead. Noisy urban: +371 ± 218 cpm on 12
  seeds, then +22 ± 250 on 24 new seeds; NVIS and residential within the spread.
- **Measured, not adopted: a 0.5 s late-NAK hold (2026-12-12).** Clean 14 dB −3 % (5 of 24
  seeds better), and the collision it targets still happened.
- **Measured, not adopted: hold the retransmit only for the decode already running
  (`GQTOR_HOLD_ONE=1`, 2026-12-12).** Under heavy static the reply timer is held while
  the receiver keeps launching longer looks of the same audio, up to the 10 s cap; debug
  logs put about 28 % of the long silent gaps there. Holding only for the first decode
  cut noisy urban 25 dB throughput 26 % (12 paired seeds, 3 better; −677 ± 384 cpm) and
  NVIS 25 dB 10 % (within the spread): the longer looks often decode the peer's reply.
- **Where the time goes under heavy static.** On one recorded NVIS 25 dB link the receiver decoded live 30 of
  the 31 bursts its decoder can read offline, and the sender 26 of 26 acknowledgements. The time went to silence:
  nothing was on the air for 145 s of about 270 s, mostly in gaps of over 3 s while each station waited for the
  other after a lost burst.
- **Moving the static suppressor's grid on a repeat look (`GQTOR_BLANK_ROTATE`).** The soft impulse suppressor
  works on 2048-sample stretches counted from the start of a look's window and leaves a stretch with a step in
  power alone, so under heavy static whether a burst decoded could depend on where the window started (one burst
  decoded from 93 of 135 starts 10 ms apart), and repeat looks from the same start all failed alike. Moving the
  grid on each repeat look rescues that burst, but it is rare (about 1.5 % of the decodable bursts) and whole links
  showed no difference beyond the run-to-run spread. Anchoring the grid at the chirp (248 against 253 burst decodes
  over 8 window starts) and a median-based step test (251) were worse.
- **Late NAK yield (`GQTOR_LATE_NAK_YIELD=<s>`).** The late NAK is decided when the second failed look at a burst
  ends, about 1.5 s after the burst on a clean channel; the sender's reply timer fires 1–3 s after its burst. So
  the two can key within carrier sense's ~0.15 s blind spot (26 ms apart on clean 14 dB), and nothing decodes
  until the 25 s watchdog. Holding a late NAK on old audio for 2 s, dropped if the peer keys, removed that race
  (0 of 36 clean 14 dB runs against 3 of 36) but cost about 3 % on every other run, and on residential 25 dB
  complete deliveries fell (23 of 36 against 34 of 36). 366 runs.
- **Carrier sense by cyclic prefix, under static (`GQTOR_CP_CS=1`).** Every OFDM symbol repeats its tail as a
  prefix, so the correlation of the audio with itself 96 samples later (folded on the 120-sample symbol) shows a
  burst under noise and static that a power test misses. Used as an extra "busy" test while static is being
  blanked: noisy urban 25 dB collisions per link 6.1 → 1.6 and no change on clean 14 dB, but the throughput gain
  was within the spread (60 links). With "each block says how many follow it" (link layer) also on, it cut collisions further (noisy
  urban 2.6 → 1.0 per link, NVIS 2.7 → 1.9) and throughput again did not move (+51 ± 439 and +198 ± 458 cpm, 24 seeds
  each). Used ungated it cost 4.5 % on clean 14 dB (all 12 seeds), because its 0.5 s
  window delays every reply. Over the 0.1–0.2 s a burst-end veto would need, noise reads up to 0.50 and real
  bursts at 0 dB as low as 0.17, so it cannot veto a false burst end.
- **Owed reply (`GQTOR_OWED=1|2`).** A reply decided while a burst of ours is on the air is dropped (no burst is
  stacked behind ours). About once a run on weak channels; in 19 of 25 cases the burst on the air already carried
  the same acknowledgement. Sending it when our burst ends changed nothing measurable. (That looked at the
  acknowledgement owed to the peer. The other half of the same drop, our own queued text that the reply should
  have sent, did stall the sender; it is fixed in the reply timer, see "A sender with text queued is never left
  with nothing to send it".)
- **Decoding when the reply timer runs out (`GQTOR_DEADLINE_LOOK`)**, and **floor chunks by median power
  (`GQTOR_QCHUNK_MEDIAN`)**: no gain beyond the spread (6–12 seeds on NVIS and noisy urban 25 dB).
- **No floor rise (`GQTOR_FLOOR_RISE=0`).** The carrier-sense floor's rise, added for a radio's AGC on the bench,
  also follows heavy static up. Off, NVIS 25 dB gained on 12 seeds (4,630 against 3,170 cpm), but noisy urban was
  split and polar flutter 25 dB lost about 10 %, so it stays on.
- **Burst end over the heard samples only (`GQTOR_PALL_UNMUTED=1`).** The burst-end test averages the look's window,
  and a window that spans our own transmission holds that stretch as muted zeros, which pulled the average below
  the floor: the test could not fire, and the station re-decoded the same window until the 10 s cap (30 looks
  from one start, noisy urban 25 dB). Counting only the heard samples fixes that, but 72 links (12 seeds each of
  NVIS and noisy urban, 6 each of clean 14 dB and polar flutter) showed no gain beyond the spread: clean 0 %,
  noisy urban −3 %, NVIS +8 %. Off by default. Also tried: not repeating a failed look until more heard audio
  arrives. It halved the decode attempts but lost throughput (NVIS 5 of 6 seeds), so it was removed.
- **Adopted: no drop to the M-FSK floor after a static crash (`GQTOR_STATIC_HOLD`, default 4 dB).** On OFDM the
  sender waits ~3 s for a reply; with either end at an M-FSK level that wait is ~24 s (a floor block plus a quarter
  block and a decode). Under heavy static one burst lost to a crash at SL5 made the receiver advise an M-FSK level,
  although its recent decodes measured 6–10 dB, and the link then spent long stretches at the floor. Neither end now
  crosses into the floor on a lost burst while the peer's last decoded burst (within 30 s) measured at least
  4 dB. Noisy urban 25 dB +19 % (12 seeds, 9 wins; floor advice 16 → 4, watchdog resets 17 → 6), NVIS −3 % and
  clean 14 dB ±0 (within the spread), polar flutter −1 % over 21 seeds. (The simulator's paired runs diverge within
  the first seconds, so a pair is not a control: compare arms over many seeds.) `GQTOR_STATIC_HOLD=off`: the old
  behaviour. **Caveat (2026-12-12):** the throughput gains above did not survive a larger test. The night's code
  (this hold plus the faster receive path below) against the previous night's, 24 seeds per channel: noisy urban
  2,592 → 2,461 cpm (difference −131, standard error 423), NVIS 3,623 → 3,428 (−195, se 358), neither
  distinguishable from zero. The run-to-run spread on these channels (sd ~1,000–1,500 cpm) hides changes under
  about 20 % at 12 seeds. What is measured with confidence is the mechanism (fewer floor drops and watchdog
  resets), not a throughput gain.
- **Adopted: a faster receive path (`gqtor_fastdsp.hpp`, `GQTOR_FASTDSP=0` for the old code).** perf on two simulated
  stations under noisy urban 25 dB: the M-FSK acquisition spectrogram (`Mfsk::grid`) took 40 % of the CPU and the
  chirp search 22 %, and the decoder ran more seconds than the link lasted (202 s in 150 s), which delayed every
  reply (median 0.7–1.3 s from burst end to decode, 90th percentile 2–3.5 s). The chirp search now correlates by
  overlap-save FFT, a block of offsets at a time, keeping the same skip and early stop; the spectrogram puts two
  real rows through one complex FFT with a cached twiddle table, and reuses a row whose input samples are
  identical to the previous look's. Decode time per look: 411 → ~160 ms. The results match the old code to 1e-6
  (tests/gqtor_fastdsp_test, 19,008 values). Throughput, new against old on the same build (simulator, 25 dB): NVIS +56 % (6 seeds,
  5 wins), noisy urban −10 % on the mean with the same median (3 wins of 6), clean 14 dB unchanged. The LDPC
  decoder (then ~20 % of the CPU) runs on a flattened copy of the code's graph: the same arithmetic in the same
  order, contiguous arrays, no allocation per check (identical hard decisions in the test). On the Raspberry Pi 4
  the same decode workload (the test's chirp searches, spectrograms and LDPC decodes) takes 1.80 s against 4.28 s
  (2.4×). The throughput figures above are within the spread (see the caveat under the static hold); the CPU
  saving is the measured result.
- **Extra advice margin while static crashes are being blanked (`GQTOR_STATIC_MARGIN=3`).** The idea: a crash
  wipes a block at a fast level that a slower level's code would survive, so advise a level 3 dB more
  conservatively while the blanker is active. NVIS 25 dB lost 1,664 cpm (3,604 → 1,940, se 441, 2 wins of 12),
  noisy urban −397 (se 440), residential +2,041 (se 2,086, 6 seeds). The blanker is active on NVIS most of the
  time, so the margin there simply ran every burst a level too low. The code was removed.
- **Every candidate level decoding past a lost first block** (the most likely level already does). Under heavy
  static a sender that lost its ack steps a level down, and a crash on that burst's first block lost it whole. On
  noisy urban 25 dB (12 seeds) it cut throughput by 60 % and clean 14 dB by 12 %: each burst's level search tried
  two blocks at every wrong level, and the decode time cost more than it saved. The existing
  `GQTOR_LENIENT2=1` (only the advised level as well) was −19 % on noisy urban, ±0 on clean. The code was removed.

### Decoding less under heavy static (2026-12-14, simulator; two switches on by default)

Under heavy static a GQTor receiver could not keep up with the air. Replaying the receive windows of
two 1-core links (noisy urban and NVIS, 25 dB, `GQTOR_DUMPDIR` + `GQTOR_PROF`) one at a time on one core
showed where the time went. A Raspberry Pi 4 core took 1.22–1.46 times as long as a build-VM core.

| station (87 s / 246 s of air) | looks | decode CPU, Pi 4 core | of which M-FSK | OFDM decode | CPU / air time |
|---|---|---|---|---|---|
| noisy urban, waiting for acks (peer at the floor) | 506 | 174 s | 126 s | 21 s | 2.00 |
| noisy urban, receiving data | 49 | 153 s | 42 s | 99 s | 1.79 |
| NVIS, station 1 | 164 | 82 s | 23 s | 49 s | 0.33 |
| NVIS, station 2 | 752 | 204 s | 107 s | 60 s | 0.83 |

Above 1.0 the receiver falls behind the air. Most of that time went to audio that had already failed
to decode. A look that decodes nothing keeps its audio: the M-FSK keep holds the longest candidate's
block (8.9 s for MF3), and the capture cap holds the rest. The next look then decoded the same audio
again. The first station above decoded 24 times as much audio as there was air. Two kinds of work
were repeated:

- **`GQTOR_DEAD_MEM=1`: a fallback level that failed on a chirp is not tried on that chirp again.**
  The link remembers, for the last four chirps that decoded at no level, which (level, pilot
  spacing, suppressed or raw audio) tries ended on failed blocks or were refused by the pilot gate.
  A later look over the same chirp skips those tries at the fallback levels. The two tries at the
  most likely level are always made again: in a replay, a new offset estimate once decoded one of
  them. A try that ran out of audio is not remembered, because more audio could still decode it.
  `=0` turns it off, `=2` makes every try and logs any repeat that decodes, `=3` skips the most
  likely level's tries too.
- **`GQTOR_FSK_INCR=3`: each M-FSK acquisition covers only new audio.** For each M-FSK candidate
  frame (suppressed and raw audio apart), the link remembers the stretch of the stream its last
  failed acquisition covered. Bit 1: the next look computes the spectrogram and scores starts only
  from where the earlier one could not yet see a whole block. Bit 2: the candidate is not acquired
  again until a quarter of its block of new audio has come (`GQTOR_FSK_STEP`). `=0` turns it off.

Replayed on the Pi (same windows, one core), the two together made the same decision on every look
except 4 of 506 at the first station. In those 4, the peer's ack decoded at a later look, 0.2 s of
stream later at most (inferred from the windows; a replay cannot move its windows the way a live
station does). Decode CPU: noisy urban −46 % and −42 % (CPU / air time 2.00 → 1.07 and 1.79 → 1.04),
NVIS −3 % and −17 % (0.83 → 0.69).

Live A/B, paired seeds, 60,000 characters in 200 s, 25 dB static and clean 14 dB. On the build VM
each link had one core (both arms on sibling cores, swapped each seed). On the Pi each link had two
of its four cores:

| channel | machine | n | cpm off | cpm on | difference (± s.e.) | on better |
|---|---|---|---|---|---|---|
| noisy urban, 25 dB | VM, 1 core a link | 6 | 2,347 | 3,602 | +1,254 ± 934 (+53 %) | 5 of 6 |
| NVIS, 25 dB | VM, 1 core a link | 6 | 3,761 | 5,258 | +1,497 ± 648 (+40 %) | 5 of 6 |
| clean, 14 dB | VM, 1 core a link | 8 | 44,199 | 44,308 | +0.2 % | 4 of 8 |
| noisy urban, 25 dB | Pi 4, 2 cores a link | 8 | 1,944 | 3,409 | +75 % | 7 of 8 |
| NVIS, 25 dB | Pi 4, 2 cores a link | 8 | 5,364 | 5,273 | −2 % | 4 of 8 |

The simulator runs in lockstep, so a station that falls behind slows the simulated clock. On the VM
the clock reached 61 % → 77 % of real time on noisy urban and 75 % → 95 % on NVIS. On the Pi, NVIS
throughput was unchanged, but decode time per link fell 317 → 208 s in the second batch. Neither
switch touches an idle station's call listener, which has no link memory. Idle CPU on the Pi was
unchanged (two idle stations, noisy urban: 189 % → 190 % of two cores). The Pi throttled for
temperature during some runs (`vcgencmd get_throttled` 0xe0000), which adds noise to its numbers.

Measured, not adopted:

- **`GQTOR_LOOK_STEP=0.25`**: after a look that decoded nothing, a look not launched by a burst's
  end waits for 0.25 s of new audio. With the two switches above, on the VM: noisy urban +81 %
  (10 of 12), NVIS +13 % (7 of 12), clean +1 % (5 of 6). On the Pi: noisy urban +44 % (2 of 3),
  NVIS −14 % (1 of 3). Its gain on the VM was no larger than the two switches' alone, and it cost
  NVIS on the Pi. It stays as a switch, off.
- **The idle call listener under static.** It is the largest idle cost found. On a Pi 4, two idle
  stations listening for GQTor calls on noisy-urban static used 260 % of a core with four cores
  free (clean: 53 %). Each listener look took 1.4–1.6 s for about 1 s of new audio, and each decodes
  the acquisition's best three candidates at every M-FSK call level. Three fixes were tried and
  their code removed:
  - Giving the listener the link's failed-candidate memory (`GQTOR_FSK_NOREDO` and the
    incremental acquisition): no change. Each look's best candidates are at new starts.
  - A look every whole call frame instead of every quarter (`GQTOR_SCAN_STEP=1`): 260 % → 142 %,
    but 7 of 12 test calls connected 100 s late or never (one-frame steps miss the caller's
    repeats), and the rest about 3 s later.
  - A cheaper gate first: a candidate's sync score does not separate real frames from static. Real
    MF5 acks decoded at scores of 3.5–16, while failed ones had a median of 4.3 and reached 11.
  Solved since by a noise-normalised detector ahead of the candidate decodes: see the next section.

### The idle listener's presence gate (2026-12-14, simulator; on by default)

An idle station listening for GQTor calls under heavy static spent most of its CPU decoding static
(above). The listener looks every quarter of a call frame. Each look acquires the three best
candidates at each M-FSK call level (MF3, MF4, MF5), on the suppressed and on the raw audio, and
decoded all 18. Under static every look finds candidates, and a call frame is rare. Two switches, on
by default, now cut that work. Both act only in the idle listener's looks. A link stops the listener,
so a link decodes exactly as before.

- **`GQTOR_SCAN_GATE`: rank the candidates by a presence statistic and decode only the best.**
  Before any decode, every candidate gets a score for "a whole call frame starts here". It is the
  frame's noncoherent likelihood ratio against noise, summed over all 136 symbols and read from the
  acquisition's own spectrogram (no new transforms). A sync symbol adds φ(cell) at its known tone, and
  a data symbol adds log(mean over the 16 tones of exp φ(cell)), with φ(x) = log I0(2√x) − 1. The
  value is compared with the same statistic at up to 64 other starts of the same look
  (`GQTOR_SCAN_REF`). Those starts are at least two symbols from the candidate, at its frequency
  ± 2 quarter tones: z = (Λ − median) / (1.4826 · MAD). This is a CFAR test (radar's cell-averaging
  idea, with a median for robustness), so the level of the static, a buzz or a QRN line does not move
  the threshold. Two kinds of candidate are decoded at once, as they are scored: the first call
  level's best-z candidate on the first audio (where the ungated listener starts), and any candidate
  with z ≥ 8 (`GQTOR_SCAN_Z`). After that the look decodes the best of the rest
  (`GQTOR_SCAN_TOPK`, 1). `GQTOR_CFAR_LOG=1` logs every candidate's z. `=0` turns it off.
- **`GQTOR_SCAN_GRID`: reuse the spectrogram rows of the previous look.** Successive looks overlap
  by four fifths, and each look recomputed every row. The listener now places its window in the
  receive stream (as the links' looks did in the `GQTOR_GRID_ABS` measurement), and a row whose audio matches the earlier
  look's is copied. The listener's looks share one row cache, whichever decode thread runs them.
  Without that, a pool thread rarely found the previous look's rows, and the switch saved nothing.
  `=0` turns it off.

**Why not a threshold.** A fixed z threshold loses calls near the floor. Under static the look's
other starts reach z 5–10. A real frame near the floor can score 3.8, because it fills most of the
window and widens the reference spread. A running noise reference across looks did not fix it. In
its own look, though, the real frame was always the most frame-like candidate, so ranking keeps it.

**ROC.** The listener's windows were replayed with every candidate decoded and its z logged. A
"frame" is a CALL frame that the ungated listener decoded.

- Static-only sets: simulator presets at 25 dB with no one transmitting, white noise, and the
  owner's New Mexico QRN recordings (`tests/noise/nm-qrn-20261213/`, Christmas-light buzz with
  120 Hz pulsing and 1 kHz-spaced tones) cut into listener windows.
- Call sets, 7 CALLs each: clean −9 to −16 dB, noisy urban −9 to 25 dB, NVIS −9 to 25 dB,
  residential −14 to 0 dB, polar flutter −12 to 0 dB, quiet rural −14 and −16 dB, and calls over
  the 3590, 7103 and 14100 kHz QRN.

| static only | candidates | z ≥ 4 | z ≥ 6 | z ≥ 8 | max z |
|---|---|---|---|---|---|
| noisy urban | 3,240 | 4.7 % | 0.46 % | 0.06 % | 10.2 |
| NVIS | 3,240 | 5.0 % | 0.09 % | 0 | 6.5 |
| residential | 3,276 | 12.3 % | 0.09 % | 0 | 7.8 |
| polar flutter | 3,276 | 5.5 % | 0 | 0 | 5.5 |
| quiet rural | 2,016 | 5.3 % | 0.10 % | 0 | 6.5 |
| NM QRN 3590 / 7103 / 14100 / 28120 kHz | 6,867 | 3.7–5.3 % | 0 | 0 | 6.0 |
| white noise | 1,152 | 4.6 % | 0.09 % | 0 | 6.7 |

With a fixed threshold, the 153 call frames lose 1 at z ≥ 4, 3 at z ≥ 6 and 7 at z ≥ 8. The weakest
decoded frame scored z 3.8 (clean −14 dB). Ranked by z, decoding the best candidate of each look and
any at z ≥ 8 lost none of the 153, and decoded 9 % of what the ungated listener decoded. The best two
would have decoded 17 %.

**Replay** of the same windows through the code, one core, on minime: in every set the same CALL
frames decoded at the same looks, with none later and none extra. The final code kept 42 of 42
frames over 8 call sets. Every earlier version kept 147 of 147. The gate also kept every frame on
5 live gated runs' own windows (7 of 7), which were replayed ungated to check them. Listener CPU,
final code:

- static only: −65 % to −69 %;
- call sets: −44 % to −65 %;
- the gate alone: about −20 %. Once the decodes are gone, the spectrogram is most of the cost, and
  the row reuse removes most of that.

The look that holds a call takes 45–130 ms, as before (ungated: 90–130 ms).

**Idle CPU on a Raspberry Pi 4.** Two idle stations, simulator at 25 dB, CPU over 100 s after
30 s, in % of one core. Each "on" figure is from the final code, then from two runs of the same code
before the first-level decode was added:

| channel | off | gate only | gate + grid |
|---|---|---|---|
| noisy urban | 272, 281, 267 | 201, 198 | **169**, 142, 164 |
| NVIS | 291, 301, 279 | 198, 216 | **168**, 165, 164 |
| residential | 250, 250, 251 | 182, 182 | **148**, 138, 139 |
| clean (silence) | 57, 57 | 54, 57 | 62, 62 |

That is about −40 % under heavy static. On a silent channel the row cache costs about 5 points
across the two stations. It copies each look's audio and compares rows that a silent look would have
transformed just as fast. The Pi reported a past soft temperature limit throughout
(`vcgencmd get_throttled` 0xe0000). Two "off" runs started while it was throttling (0xe0008), and
those runs read highest.

**Call set-up**, base against both switches, paired seeds, arms swapped each seed. Direct GQTor
calls (`--mylevel 4 --gqtor-call always`); connect time is from start to link up. Build VM, 4–6 links
at once. Where n is 12, 6 runs are the final code and 6 the version before the first-level decode.
The −15 dB row is final code only. The last three rows are the earlier version only:

| channel | n | linked off / on | connect median off / on |
|---|---|---|---|
| clean 14 dB | 12 | 12 / 12 | 10.9 / 11.0 s |
| clean −15 dB (near the floor) | 36 | 28 / 30 | 11.1 / 10.9 s |
| noisy urban 25 dB | 12 | 12 / 12 | 11.2 / 11.2 s |
| NVIS 25 dB | 12 | 12 / 12 | 11.1 / 11.3 s |
| residential 25 dB | 12 | 12 / 12 | 11.1 / 11.1 s |
| residential −6 dB | 6 | 6 / 6 | 10.9 / 10.9 s |
| polar flutter 25 dB | 6 | 6 / 6 | 11.0 / 11.2 s |
| NM QRN (7103 kHz recording), −8 dB | 6 | 6 / 6 | 11.3 / 11.4 s |

At −15 dB the callee answered the first CALL in 26 of 36 runs with the gate off and 24 of 36 with it
on. The call linked at the first CALL in 18 and 20. On the Pi (one link at a time, 6 seeds each),
noisy urban 25 dB linked 6 of 6 in both arms, with medians 11.5 / 11.1 s. Clean −15 dB linked 6 of 6
off and 5 of 6 on in 60 s, both arms at the first CALL in 3 of 6.

An earlier version computed every level's spectrogram and z before decoding anything. The look that
held a call then took 0.25–0.55 s instead of 0.1 s. Set-up was 0.5 s later on every static channel
(5–6 of 6 seeds each), and near the floor the ANSWER went out 0.25 s later in every run. The
decode-at-once rules above restored both: the ANSWER now leaves at the same time in both arms
(6.25 s after the call starts).

**Linked throughput** is unchanged by construction: the listener stops when a link comes up. On the
same runs (3,000 characters in 120 s, paired), the chars/min difference, on minus off, was:

| channel | n | chars/min difference (± s.e.) |
|---|---|---|
| clean 14 dB | 12 | +46 ± 116 |
| noisy urban | 12 | +316 ± 710 |
| NVIS | 12 | −35 ± 485 |
| residential | 12 | −271 ± 1,655 |
| polar flutter | 6 | −1,668 ± 1,264 |

Measured, not adopted along the way:

- A fixed z threshold (lost 1–7 of 153 frames, above).
- A running noise reference across looks (no better).
- 128 reference starts instead of 64: the same frames at twice the presence cost.

### The rung controller (on by default since 2026-12-14; `GQTOR_CTRL=0` restores the old rules)

The level choice above grew rule by rule: follow the receiver's advice, probe one level up after three clean
bursts, cap the level after an unacknowledged burst, hold out of the M-FSK floor in three places, reset to the
floor after 25 s without progress, and a dozen measured-and-rejected variants. Each was measured alone. One lost
burst is charged several times (the sender's cap, the receiver's advice step, the burst length, later the
watchdog), a lost acknowledgement is charged to the data level as if the data had been lost, and the advice is
read from the blocks that survived, so it names a level that loses most of its frames on channels that lose
blocks at a good S/N.

`GQTOR_CTRL=1` replaces those rules, for the station that is sending data, with one model and one rule. Nothing
changes on the air; both ends should run it (the receiving end then leaves its advice a plain measurement).

- **A record per level**: of each data burst that got something through, the share of its frames the peer holds
  (from the acknowledgement and the selective-repeat report). Bursts are the unit, not frames: the frames of a
  burst share its fade or its crash. The record is forgotten with a half-life of 180 s (`GQTOR_CTRL_HL`).
- **A prior for every level**, so none is ever guessed: the peer's advice says the channel clears that level's
  need plus the 2 dB advice margin; the need table then gives each level's chance (0.92 at the advised level,
  about 0.2 one level up across a 3 dB step, 0.98 below). The prior weighs as much as one burst. A level with no
  record of its own is not expected to do better than a tried level below it, nor worse than a tried one above.
- **Whole-burst losses are kept apart.** A burst of which nothing got through (no reply, or a reply that holds
  none of it) is mostly a collision, a static crash on the chirp, a lost acknowledgement or a receiver behind the
  air, and those do not depend on the level. Their rate is measured per class of level (OFDM, M-FSK), and the
  level is charged only the share of the loss that, by Bayes' rule, is the level's own: about 0.6 of a burst on a
  clean link, 0.2 under heavy static, 0.9 for a level already in doubt. From the second such loss in a row the old
  successes at that level and above are discounted.
- **Is the OFDM path there at all?** A belief, moved by each silent OFDM burst (by the measured burst-loss rate)
  and reset by a reply. On a clean link four silent bursts put it above 0.95; under heavy static, where silence is
  common, about ten. This is the watchdog's question, answered from what the link has measured.
- **One rule**: every data burst goes at the level with the highest expected goodput: chance of success, times
  the bytes a burst carries, over the whole exchange (burst, acknowledgement, turnaround, and the time a lost burst
  costs). The level in use keeps a 20 % advantage (a change re-cuts the frames, and the estimates are noisy).
- **The M-FSK floor** is scored by the same rule, with its long exchanges counted, but the link leaves OFDM for it
  only when the OFDM path is believed down (0.9) or the peer itself advises a floor level, and the floor carries
  half as much again as the best OFDM level. The plain rule was measured and was wrong: a link under static
  starts with a few bursts lost to crashes, the lowest OFDM level and MF5 carry about the same, and at the floor
  the advice says nothing about the faster levels, so a floor chosen on those few bursts was never unlearned
  (noisy urban 25 dB: 84 % of the airtime on the floor). The way back is a probe of the lowest OFDM level every
  30 s (doubling with each failure) while the peer advises OFDM.
- **Probing upward is a priced, bounded cost**: while the level in use delivers (0.85 or better), one burst of at
  most 2 s goes one level up, at most every 30 s, the interval doubling with each probe that fails (to 480 s;
  at the floor levels every 8 exchanges, doubling likewise);
  one that pays is repeated at full length up to three times, and by then the record
  carries the level or it does not. "Pays" (since 2026-12-24, `GQTOR_PROBE_STRICT`, on; `=0`: the old "half its
  frames or more"): the share of its frames held, times the probed level's rate, is at least 1.05 times what the
  level it left is expected to carry. From SL10 to SL11 the rate rises 1.25 times, so a probe that holds 4 of 5
  frames shows no gain; under the old rule it was repeated as a 10-frame burst that lost 3-7 of them, whose
  survivors read low and took the peer's advice down two levels for the rest of a short link (simulator, 36
  paired links at clean 22/25/28 dB: +2.2 %, at 25 dB +5.9 %, 5 better, none worse; 50 links of 200 s on eight
  channels: identical). The first burst at any faster level with no record is short in the same way.
  Nothing probes downward: an untried lower level has its prior, and is tried
  when the level in use stops paying.

What it turns off while on: the advice-follow / probe / loss-cap / `GQTOR_GOODPUT` choice for data bursts, the
"once more before the floor" and static-hold rules of the sender, the loss advice above and (for a peer that is sending
data) the advice step-down on an undecoded burst at the receiver. The watchdog stays, changed: the reset to the
floor comes after 75 s without progress, not 25; before that, an expiry with no burst of ours in the last 15 s
only resends, at the level the model picks. That resend mattered: under static the sender was at times left
with text queued and nothing to send it, and it was the watchdog that restarted it. That stall was a fault of its
own, found and fixed 2026-12-13 (see "A sender with text queued is never left with nothing to send it" in the
link layer section).
Not covered yet: the level of the acknowledging end's replies (still the
old advice loop), the burst length, and the receive-timing rules. Ideas: rate choice by measured delivery
(SampleRate, Minstrel), telling collision loss from channel loss (the loss-differentiation line of 802.11 rate
control), change-point detection; the implementation is our own.

Measured 2026-12-13 (simulator, 60,000 characters, 200 s, paired seeds 2801-2810, old logic and `GQTOR_CTRL=1`
interleaved in one batch, three jobs at a time, build VM load 3-21; characters per minute delivered):

| Channel | Pairs | Old logic | `GQTOR_CTRL=1` | Difference | Seeds better | Floor resets per link |
|---|---|---|---|---|---|---|
| clean 3 dB | 6 | 2,290 | 4,054 | +1,765 ± 343 (+77 %) | 6/6 | 1.17 → 0 |
| clean 14 dB | 6 | 38,491 | 41,780 | +3,290 ± 126 (+9 %) | 6/6 | 0 → 0 |
| clean 25 dB | 6 | 74,578 | 77,164 | +2,586 ± 2,305 (+3 %) | 5/6 | 0 → 0 |
| residential 25 dB | 10 | 11,607 | 15,708 | +4,102 ± 1,160 (+35 %) | 8/10 | 0.30 → 0 |
| noisy urban 25 dB | 10 | 3,212 | 3,862 | +650 ± 806 (+20 %) | 7/10 | 1.30 → 0 |
| polar flutter 25 dB | 10 | 16,872 | 23,056 | +6,184 ± 2,267 (+37 %) | 9/10 | 0.40 → 0 |
| NVIS 25 dB | 10 | 3,455 | 5,196 | +1,741 ± 673 (+50 %) | 7/10 | 0.90 → 0.40 |

No channel loses on the mean; noisy urban is within its spread (one seed 6,473 → 1,250). Share of the data
airtime on the M-FSK floor: noisy urban 21 % → 2 %, NVIS 12 % → 3 %, polar flutter 5 % → 0. It stays off: one
batch, one simulator, no radio; three earlier versions of the same controller lost noisy urban badly (to -80 %)
through the floor rule and the watchdog, so the result depended on those two details.

A second, independent batch (2026-12-14, new seeds 3101-3108, eight pairs per point, old logic and the controller
interleaved, build VM heavily loaded, so the spread is wide) confirmed it on every channel and S/N:

| Channel | Old logic | Controller | Change | Seeds better |
|---|---|---|---|---|
| clean 3 dB | 1,818 | 2,628 | +45 % | 6/8 |
| clean 14 dB | 36,313 | 41,748 | +15 % | 8/8 |
| clean 25 dB | 70,034 | 75,273 | +7 % | 6/8 |
| residential 10 dB | 1,201 | 2,372 | +97 % | 8/8 |
| residential 25 dB | 12,118 | 16,611 | +37 % | 8/8 |
| noisy urban 25 dB | 979 | 2,435 | +149 % | 7/8 |
| polar flutter 25 dB | 17,050 | 23,501 | +38 % | 8/8 |
| NVIS 10 dB | 543 | 641 | +18 % | 5/8 |
| NVIS 25 dB | 2,445 | 4,413 | +80 % | 6/8 |

So it is now the default. The rules it replaces are still in the code behind `GQTOR_CTRL=0`, until it has been
used on the air; they will then be deleted. Not yet measured: a radio bench, and a link with data flowing both
ways (chat). The same batch tried the controller with the receive package of the previous section
(`GQTOR_TCENTER=1 GQTOR_CPE_MAX=0.35 GQTOR_CLIPHI=7 GQTOR_HPNEED=1`): NVIS gained more (+83 % at 10 dB, +123 %
at 25 dB) but residential lost (+52 % and +12 % against the controller's +97 % and +37 %), so that package
stays off.

### The fast rungs' receiver, second pass (2026-12-14/15, simulator; the channel estimate on by default)

The receive switches of 2026-12-13 (`GQTOR_CE`, `GQTOR_TCENTER`, `GQTOR_CNC`, `GQTOR_CLIPHI`, `GQTOR_HPNEED`,
`GQTOR_CPE_MAX`) were measured again on links, paired (both arms of a seed side by side), 4-5 links at a time on
the build VM, then on one core per link. Characters per minute; full tables in the helper's results
(`wip/snr-results/hiphy2-2026-12-14.md`, not in git).

**The package** (`GQTOR_CNC=2 GQTOR_TCENTER=1 GQTOR_CPE_MAX=0.35 GQTOR_CLIPHI=7 GQTOR_HPNEED=1`): NVIS 25 dB
+85 % (16 of 16 seeds), noisy urban +6 % (7 of 16), clean 14 dB -1 %, clean 25 dB **-10 % (0 of 8)**. Off.
The clean loss is `GQTOR_HPNEED=1`: its SL10-SL14 needs include the gain of the channel estimate (CE), and without
CE a calibration of the receiver in use (burst decoder, 160 blocks a point, the S/N where 90 % of blocks decode and
the SNR the receiver reads there) showed it advising SL10, SL12 and SL13 1.0, 1.1 and 1.8 dB too early.
The same calibration of the defaults reproduced the default table within 0.15 dB.

**Why CE helped single blocks and hurt links.** Not its decoding: the short acknowledgement and SL5 decode as
often or slightly more often with it. Its per-carrier noise estimate (`GQTOR_CE_NOISE`, and the new
`GQTOR_CE_NFB` for where it is used) changed nothing. CE moved the SNR the receiver *reports*:
- BPSK frames (SL5, the short acknowledgement) read 3-4 dB lower on NVIS and noisy urban, at the same decode rate.
- 16-QAM read about 0.5 dB higher.

The LMMSE estimate is shrunk toward zero where a cell's S/N is low, so through it the signal looks smaller and the
error larger. Two things read that number:
- The static hold (`GQTOR_STATIC_HOLD`, 4 dB) reads the acknowledgement's SNR. At 25 dB the acknowledgement read
  about 4 dB without CE and 0-1 dB with it, so the hold never held.
- The rung advice reads the SL5 blocks' SNR, and with CE it advised the link down.

`GQTOR_CE_SNRI=1` fixes it: a block decoded through CE reports the SNR measured through the two-pilot
interpolation, the receiver the tables were calibrated with. Readings return to within 0.4 dB and the decode gain
stays.

CE with that fix (`GQTOR_CE=1 GQTOR_CE_SNRI=1`) against the old defaults (all off):

| Channel | Pairs | Change | Seeds better |
|---|---|---|---|
| residential 25 dB | 8 | **+38 %** | 8/0 |
| residential 10 dB | 8 | +23 % | 5/3 |
| NVIS 25 dB | 16 | +34 % | 12/4 |
| NVIS 25 dB, one core a link | 6 | +23 % | 4/2 |
| NVIS 10 dB | 8 | +19 % | 5/3 |
| noisy urban 25 dB | 16 | +10 % | 7/9 |
| noisy urban 25 dB, one core a link | 6 | +13 % | 5/1 |
| polar flutter 25 dB | 8 | +7 % | 4/4 |
| clean 6 dB | 8 | +2 % | 5/3 |
| clean 25 dB | 16 | 0 % | 11/5 |
| clean 14 dB | 39 | **-0.5 to -0.9 %** in each of 4 batches | 10/29 |

Three things kept that from being the default.

**Clean 14 dB lost a little.** Both ends made exactly the same decisions there. The CE link fell behind when the
receiver took longer to give up on an undecodable burst (one link read in detail: 0.7 s). A failed block was
decoded three times with CE (CE, interpolation, block average) against twice without. `GQTOR_CE_NOAVG` skips the
block average after CE and the interpolation have both failed:
- `=1` skips it always. That removed the clean-14 cost (39 pairs over three batches, 19 better and 20 worse,
  0.0 %), but the average still rescues a few blocks at the clean threshold (SL10 at 22 dB: 65 → 63 of 240).
- `=2` skips it when the interpolation's failure was far. It rescued none of those blocks.
- `=3` skips it when CE's own failure was far (a codeword's share of failed checks over `GQTOR_CE_GATE`, 0.35):
  a wrong rung candidate in the rung search, or a block far below its rung. Every one of those blocks came back
  (77 and 65 of 240, as without NOAVG).

`GQTOR_CE=3` (the interpolation first, CE only for a failed block that came near) kept the clean-14 cost and lost
CE's gain under static (noisy urban -9 %, 2/6). Rejected.

**Clean 25 dB had rare deep losses** (-15 % in 1-3 links of 8). After a failed probe of the next rung, the CE
receiver decoded some of the probe's blocks, the marginal ones, which read low (16 dB). It advised two rungs down,
and the rung controller stayed a rung low for 65 s, until its next probe. Without CE the same probe decoded nothing
and advised nothing. `GQTOR_PROBEADV` holds the advice: a burst at a rung above the one we last advised does not
advise below that advice. The probe's failure is the sender's to count.
- `=1` held it for every such burst. Clean 25 dB, 16 pairs: CE + NOAVG -1 % (8/8, three deep losses); with
  PROBEADV=1 +3 % (12/4), none.
- `=1` broke clean 6 dB (-10 %, 2/6; -13 %, 0/3 in a second batch). There the controller settles on a rung above
  the receiver's advice, every burst looked like a probe, the advice never came down, and the sender kept a rung
  that lost whole bursts.
- `=2` holds it only for a burst a rung above the peer's previous burst: the step up, the probe itself.

The four together (`GQTOR_CE=1 GQTOR_CE_SNRI=1 GQTOR_CE_NOAVG=3 GQTOR_PROBEADV=2`) against all four off, paired:

| Channel | Pairs | Change | Seeds better/worse |
|---|---|---|---|
| clean 6 dB | 12 | -2 % (within noise) | 5/7 |
| clean 14 dB | 12 | +0.4 % | 5/7 |
| clean 25 dB | 12 | +2 % | 9/3 |
| noisy urban 25 dB | 24 | +6 % | 12/11 |
| noisy urban 25 dB, an earlier batch | 8 | -8 % (within noise) | 4/4 |
| noisy urban 25 dB, one core a link | 6 | +8 % | 3/3 |
| NVIS 25 dB | 8 | **+22 %** | 8/0 |
| residential 10 dB | 8 | +15 % | 4/4 |

Not run with exactly these four: residential 25 dB and polar flutter 25 dB (+34 %, 7/1 and +7 %, 7/1 with
NOAVG=1 and PROBEADV=1), NVIS on one core a link (+107 %, 5/1, the same).

They are the default since 2026-12-15. `GQTOR_CE=0` turns the channel estimate off (SNRI and NOAVG then do
nothing); `GQTOR_CE_SNRI=0`, `GQTOR_CE_NOAVG=0` and `GQTOR_PROBEADV=0` turn the others off. Receive side only: a
link with an older peer works, and gains on what this end receives. CPU per burst (one idle core): about the same
where blocks decode (0-5 %), more where many fail, because the CE decode is tried first (noisy urban SL5 bursts
+14-21 % without NOAVG; NOAVG=3 skips only the hopeless blocks' third decode).

Noisy urban is where this is least settled. With CE alone or with NOAVG=1, every batch gained on noisy urban:
- with whole cores: +10 % (16 pairs), +14 % (8), +39 % (16, NOAVG=1);
- one core a link: +13 % (6), +23 % (6).

With the final four it measured -8 % (8 pairs, 4/4) and +6 % (24 pairs, 12/11) with whole cores, and +8 % (6
pairs, 3/3) on one core a link: no loss, a small gain at most. Inferred: under static NOAVG=1's saving was part of
the gain. =3 keeps the third decode for blocks that came near, and those are many under static.

**TCENTER alone** (`GQTOR_TCENTER=1`, the DFT window on the delay spread): NVIS 25 dB +78 % (15 of 16), clean
unchanged, noisy urban -2 % (8/8) with a whole core per station. On one core a link, noisy urban **-45 % (1 of 6)**:
- It raises the noisy-urban reading 1.8-2.4 dB, so the link moves to SL8 (5 of 6 links).
- SL8 still loses 62 % of its blocks there to the static.
- Every failed SL8 block costs a full rung search, which a one-core receiver cannot afford.

Off. It needs an advice that sees the block losses under static, not a different window. `GQTOR_TCENTER=2`
(the delay profile from the lead pilot row only, the same in every layout) lost everywhere but NVIS (clean 14 dB
-30 %, noisy urban -39 %). Rejected.

**The high-rung package alone** (`GQTOR_CLIPHI=7 GQTOR_CNC=2 GQTOR_CNC_MINBITS=6 GQTOR_HPNEED=2`):
- CNC only on the 64/256-QAM rungs (`GQTOR_CNC_MINBITS`).
- `GQTOR_HPNEED=2` is the SL10-SL14 advice from the calibration above, a second table when CE+SNRI is on.

Clean 25 dB +5 % (7 of 8; SL11 and SL12 become reachable), clean 20 and 30 dB -2 %, noisy urban +6 %, NVIS -7 %.
Off. Clipping at 8 dB gains 1.8-2.2 dB on SL10-SL12 but nothing on SL13, where a 30 dB link spends its time.

### Real radios: the bench's amplitude errors in the simulator (2026-12-15; nothing changed by default)

The 2026-12-15 two-radio bench (IC-7300 and FT-817 at minimum power, 6 m) decoded OFDM blocks 6–10 dB under
the in-band S/N, and the error was amplitude that follows the signal's envelope (see
[the simulators](simulators.md), "The radios' own signal path"). `signum-simplex --radio bench` now puts the two
measured paths into the simulator, calibrated so that clean-channel block SNR by rung, the FT-817 path's 16-QAM
penalty and what `GQTOR_DDROW` gets back match the bench within about 1 dB. With it, the high-rung ideas were
measured again (block-level sweeps, then paired-seed links, 4–10 pairs a case, CE on as the new default).
Characters per minute, paired difference against the defaults, seeds better/worse:

| Switch | Clean 14 / 25 dB | Noisy urban 25 | NVIS 25 | IC-7300 path 25 / 35 dB | FT-817 path 27 / 37 dB |
|---|---|---|---|---|---|
| `GQTOR_DDROW=1 GQTOR_DDROW_STEP=1.5 GQTOR_DNOISE=1` | −1 % / +1 % | −16 % (6/12) | +4 % (10/6) | −5 % (5/7) / +13 % (10/0) | +3 % (10/0) / +7 % (11/1) |
| the same, `GQTOR_DDROW_SNR=0` | – | −18 % (4/6) | −12 % (4/4) | 0 / +3 % | 0 / −2 % |
| `GQTOR_CLIP16=5` (SL8 clipped at 5 dB) | −1 % / −3 % | −7 % (pooled) | +10 % / −11 % (two batches) | 0 / −3 % | 0 / +8 % (11/1) |
| `GQTOR_TADV=6` (old base, CE off) | +1 % / −5 % | −36 % (2/6) | +4 % | – | – |
| `GQTOR_CE=0` package off | 0 / −2 % | −15 % | −10 % (8 pairs) | 0 / −4 % | 0 / +9 % (6/0) |

None is a win without a regression, so none is on by default:

- **`GQTOR_DDROW`** (a decision-directed gain per data row; on by default since 2026-12-20, see "Four receiver switches on by default") gains 2–17 % on both radio paths at a good S/N,
  where it raises SL9–SL10 block decoding (IC-7300 path SL10: 18 → 31 of 120 blocks at 23.5 dB) and reads the
  block SNR ~2 dB higher. It loses at the IC-7300 path's 25 dB: the higher reading sends a third of the bursts at
  SL9 (16-QAM 3/4), which that path cannot carry, against 5–11 % without it. Noisy urban lost in both new-base
  batches (−13 %, −19 %) but not on the old base (−2 %); the cause was not found. The pilot-SNR gate is now
  `GQTOR_DDROW_MIN` (8 dB) + `GQTOR_DDROW_STEP` (default 3) dB per bit above one per axis; 3 kept 64-QAM out of the
  correction entirely on the radio model, 1.5 lets it in and is what was measured. Reading the SNR on the
  uncorrected rows (`GQTOR_DDROW_SNR=0`) removed the 25 dB loss and the gains with it.
- **`GQTOR_DNOISE=1`**: each carrier's noise from its decided data cells instead of the pilot rows. On the
  radio model it decoded more SL9 blocks on the FT-817 path (35 → 47 of 160 at 17.2 dB, 91 → 129 at 19 dB), with
  `GQTOR_DDROW` 72 and 142; nothing changed on a linear channel. It does nothing when the CE decodes (the CE has
  its own noise estimate). Measured only with `GQTOR_DDROW` at link level.
- **`GQTOR_CLIP16=<dB>`**: SL8 (16-QAM 1/2) clipped harder than 6 dB. At 5 dB SL8 decodes ~0.7 dB lower on a
  peak-limited channel (11.5 dB: 40 → 71 of 80 blocks) and on the FT-817 path; 4 dB is too much, and SL9 (rate
  3/4) loses badly at any harder clip, so SL9 keeps 6. Links: FT-817 path at 37 dB +8 %, elsewhere mixed.
- **`GQTOR_TADV`**: a later FFT window (6 instead of 12 samples early) helped the IC-7300 path's skirts (SL10
  14 → 18 of 80 blocks) and lost noisy urban badly; it stays 12.
- **The channel estimate (CE) on real radios**: on the model it did not cost anything on the IC-7300 path (it
  gained 4 % at 35 dB; block level SL10 18 vs 22 at 23.5 dB, 28 vs 27 at 30 dB) and lost 9 % on the FT-817 path
  at 37 dB, where it read the SNR ~0.5 dB lower. The bench (12-15) saw the loss on the other direction
  (IC-7300 → FT-817, ~15 % slower), so the model does not reproduce it; CE with `GQTOR_DDROW` beat CE alone on
  both paths at block level.
- **The rung controller** with a ~15 dB ceiling: it settles at SL9 (IC-7300 path) or SL8 (FT-817 path) and
  spends 5–11 % of the airtime one rung higher, which is its probing working as designed; SL10–SL14 are never
  reached on the model. The losses above all come from extra time at SL9 when a change lifts the SNR reading
  without lifting SL9's decoding as much: the advice table's needs assume a linear radio. A table per measured
  radio, or advice from decode success rather than SNR, is the open fix.

Advice from decode outcomes, tested 12-16 (simulator with the radio model, paired seeds, lockstep
retransmission timing). The rung controller already learns from decode outcomes: on the radio model its
rung choice matched the best fixed rung (SL9 on the IC-7300 path at 35 dB, SL8 elsewhere), so a learned
table had little left to win. What was left, and what was tried (all **off** by default):
- `GQTOR_BURST_TOL` — a burst with at least 1 − tol of its frames through counts as clean for the burst
  length (now any lost frame shortens it). On the IC-7300 path at 35 dB the bursts were held at 4–6 s by
  single lost frames; with tol 0.25 they reached 8 s. 16 paired runs: IC-7300 25 dB +2.1 %, 35 dB +3.3 %
  (se 1.7 / 2.2), FT-817 paths and clean within ±0.5 %, fading channels within noise. Too small to adopt.
- `GQTOR_CTRL_PRIOR` bit 1 — when no rung is expected to get through, send at the rung most likely to,
  not at the one whose near-zero chance times its many bytes scores highest. It ends the SL11–SL14
  bursts the controller sent on NVIS 10 dB with SL5 advised (24 dead fast bursts in 24 runs → 0), but
  throughput there did not move beyond the noise. Bit 4 — a pending probe repeat ends once the rung has
  carried a burst of its own.
- A learned per-link S/N offset (fit from each burst's outcome) was removed: under static it fell
  5–7 dB, because every rung loses there, and took noisy urban 25 dB to SL5 (−26 %).

Both together (32 paired runs on the radio paths): IC-7300 +0.9 / +3.1 %, FT-817 −1.4 / +2.4 %, clean
±0.1 %; on the fading channels (24 paired runs) urban 25 −7.6 %, NVIS 25 −11.1 %, NVIS 10 −14.0 % with an se
of 7–10 %, where an A/A run (identical arms, 8 seeds) differed by −0.3 / −6.5 / −5.1 %. Each fading loss is
within its noise, but all three lean the same way: probably a small real loss. Not adopted.

CPU: `GQTOR_DDROW` + `GQTOR_DNOISE` add one pass over the cells per block and, on a block the corrected rows
fail, one more decode (rcal, whole runs including the channel: +0–9 %).

### Heavy static: the line canceller, and static found from the decisions (2026-12-16, simulator; the first on by default)

Where noisy urban and NVIS lose their throughput, measured in the burst decoder (120 blocks a point) by
switching parts of the simulated channel off:

| channel, rung, PEP S/N | as simulated | without the impulses | without the comb and carrier, impulses kept |
|---|---|---|---|
| noisy urban, SL6, 15 dB | 13 % | 86 % | 83 % |
| noisy urban, SL6, 25 dB | 87 % | 98 % | — |
| noisy urban, SL7, 25 dB | 74 % | 95 % | 98 % |
| NVIS, SL6, 15 dB | 75 % | 92 % | — |
| NVIS, SL7, 25 dB | 76 % | 91 % | — |

Noisy urban's loss was neither the static nor the comb alone but the two together: the steady-line memory
learns the comb from the quiet audio after the other station's bursts, and counts a stretch as quiet when its
power is under 0.4 of the burst's. With the static (made louder by the simulated receiver's intermodulation and
clipping) the MEAN power of a quiet stretch read above that, so nothing was learned and the comb stayed in;
the live log showed the canceller going between "cancelling 8" and "idle". Both powers are now the MEDIAN of
the squared samples, which a few crashes cannot move (`GQTOR_LC_MED`, default 1; 0 = the mean).

| burst decoder | before | median |
|---|---|---|
| noisy urban, SL6, 15 / 20 / 25 dB | 13 / 44 / 87 % | 57 / 89 / 98 % |
| noisy urban, SL7, 25 dB | 74 % | 90 % |
| NVIS, residential, urban crashes, clean | — | unchanged |

Whole links, 60,000 characters, 200 s, `GQTOR_RETX_JITTER=0`, 22 paired seeds a channel:

| channel | before (cpm) | median (cpm) | change | seeds better / worse | CPU (signum, s) |
|---|---|---|---|---|---|
| noisy urban, 25 dB | 3,982 | 5,823 | **+46 %** (± 12 %) | 18 / 4 | 261 → 224 |
| NVIS, 25 dB | 5,669 | 5,834 | +3 % (± 7 %) | 12 / 10 | 216 → 205 |
| NVIS, 10 dB | 624 | 726 | +16 % (± 12 %) | 14 / 8 | 276 → 276 |
| urban crash static, 20 dB | 6,148 | 6,369 | +4 % (± 9 %) | 14 / 8 | 245 → 228 |
| residential, 25 dB | 22,005 | 21,607 | −2 % (± 4 %) | 7 / 15 | 128 → 113 |
| clean, 14 dB | 42,439 | 42,323 | 0 % | 9 / 13 | 34 → 34 |
| clean, 25 dB | 79,594 | 79,557 | 0 % | 8 / 14 | 25 → 25 |

No link aborted in either arm; the text counted is the part received correct from its start.

**Measured, not adopted:**

- **Static found against the block's own decisions (`GQTOR_DDIMP`; on by default since 2026-12-20, see "Four receiver switches on by default").** The suppressor and `GQTOR_LSQ`
  look for static in the received samples, where the signal hides every crash smaller than itself. With the
  true static positions (simulator only) SL7 on NVIS at 25 dB would reach 22 dB SINR, against 16 dB after the
  suppressor and LSQ; with the true DECISIONS (a decoded block), finding the static on the residual and
  solving each row by weighted least squares reaches the same 22 dB. `GQTOR_DDIMP=n` does that for real on a
  block that failed but came near (its worst codeword's share of failed checks under `GQTOR_DDIMP_GATE`,
  0.35), n rounds. Burst decoder: +2 to +19 points under every static (NVIS SL7 20 dB 56 → 75 %, noisy
  urban SL8 34 → 49 %), clean unchanged. Whole links against the median canceller alone (16 seeds): NVIS 25 dB
  +7 %, crash static +1 %, noisy urban −2 %, NVIS 10 dB −14 %, residential −4 %, all within noise, for up to
  23 % more CPU. Most of the blocks it is tried on sit near the gate and are not rescued.
- **More LSQ rounds and studentised residuals.** The LSQ fit reads the background low by the samples' leverage
  (a row's fit takes 44 unknowns from ~90 samples), so it flags too much as static; more rounds made it worse
  (NVIS SL7 20 dB: 13.9 dB SINR after 3, 13.4 after 10). Dividing each residual by sqrt(1 − leverage) did not
  change the decode. A hard threshold, iterated, was worse than the soft fit. Removed.
- **LSQ on BPSK (`GQTOR_LSQ_MINBITS=1`).** +1 to +4 points in the burst decoder (NVIS SL6 15 dB 75 → 79 %);
  not tried on links.

### Static behind a radio's AGC: the line canceller and the burst-end test (2026-12-24, simulator; three switches, on by default)

The link simulator's radio model (`--ssb LO,HI --agc slow|fast --freq-offset --ppm`) showed two things under static.

**One-sample static and the SSB filter (not fixed; a property of two presets).** NVIS 15 dB delivered 13,778 cpm
plain and 1,466 with `--ssb 300,2700` alone (noisy urban 15 dB: 7,684 -> 974; 3 seeds); the AGC alone cost 3-6 %,
the offset and clock error nothing. Those two presets' static is one-sample impulses on 8 % of the samples; the
filter spreads each over its ringing, so nearly every sample carries static and the impulse suppressor (a
two-Gaussian fit per sample) has nothing to separate. A real radio's static has already been through its filter,
and the presets with crashes a few ms long (`nvis_crashes`, `urban_crashes`) lose nothing to it (+12.6 %, +4.7 %,
not significant). Undoing the filter in the receiver was tried three ways and failed (it would need the filter
to within a few percent). For work with the radio model use the crash presets.

**An AGC and the powerline comb (fixed).** On urban crash static (a comb every 120 Hz and a carrier in the band) an
AGC alone, no filter, cost a third to a half of the throughput. Three causes:

1. *The steady-line memory learned nothing.* It learns the lines from the quiet audio after the other station's
   bursts, and "quiet" was power under 0.4 of the burst's. Behind an AGC the gain comes up in the gap and the
   quiet audio is as loud as the burst. `GQTOR_LC_QSHAPE=1`: a stretch is also quiet when its spectrum is not a
   burst's: the median log bin power in 520-2580 Hz over that in the guard bands (330-440 and 2680-2880 Hz), four
   spectra of 1024 samples, read under 0.4 of the burst's own (which must be at least 2.5,
   `GQTOR_LC_QSHAPE_MIN`). Medians, so the lines themselves do not count.
2. *One amplitude a line for a buffer whose gain moves.* The canceller fits each line once over the whole buffer;
   with the gain 10 dB up in the quiet seconds around a burst the fit is wrong inside the burst.
   `GQTOR_LC_GAIN=1`: after the plain fit, the gain of the fitted lines is followed in 5 ms steps (samples over 6
   sigma left out), cut where it steps, a straight line fitted per stretch of at most 0.2 s, and used only where
   it removes more than 4 times what noise alone would (`GQTOR_LC_GAIN_GATE`).
3. *The burst-end test fired at nothing (slow AGC).* It is power over a noise floor; behind a slow AGC every crash
   pumps the noise, a window of noise stands over the floor like a burst, and our own muted receiver reads as
   its quiet tail. Looks were launched through our own acks, the two that fell just after the peer's next chirp
   decoded nothing, and the burst was passed over ("a burst heard but not decoded on two looks": 43 times in ten
   links against 18 with no AGC). The contrast test built for AGCs (2026-12-10) could not tell: with the comb in
   the band its sums read a quiet band 11.6 dB and a burst 16.0 dB. `GQTOR_BC_MED=1`: the contrast from the MEDIAN
   bin power of the signal band (520-2580 Hz) and of the guards (150-440, 2680-3200 Hz): quiet 0.8 dB, burst 8.6 dB
   on the same audio, with or without the AGC.

Blocks (SL7, urban crashes, 1.5 s of audio around the burst, 12 / 16 dB PEP): no AGC 80 / 99 %; slow AGC 34 / 72 %;
with 1: 74 / 99 %; with 1 and 2: 78 / 100 %. Recorded links replayed on identical audio (786 data blocks): no AGC
386; slow AGC 349 -> 394 (28 bursts better, 2 worse); fast AGC 325 -> 398 (38 / 0); no false decodes.

Whole links, urban crashes 15 / 20 dB PEP, 60,000 characters, 200 s, 10 paired seeds, cpm:

| receiver | no AGC | fast AGC | slow AGC |
|---|---|---|---|
| before | 8,864 / 11,084 | 6,189 / 9,597 | 4,825 / 6,254 |
| 1 + 2 | — | 8,761 / 10,514 | 5,922 / 7,192 |
| 1 + 2 + 3 | 9,692 / 12,562 (7 of 10 better, both) | 10,877 / 13,486 (10 / 10) | **9,188 / 12,016** (10 / 10, 9 / 10) |

No-harm checks, links, new against old (cpm change; better / worse / same seeds). Plain presets: clean 20 and
NVIS 15 byte-identical (12 links); clean 10 -0.5 %; quiet rural 12 -1.0 % (6 seeds), +1.6 % (12 new seeds), -8.7 %
(8 seeds, on the 12-24 defaults); residential 15 -5.2 % (6), +2.8 % (14 new), +1.5 % (8); noisy urban 25 +18 %
(5/1), +16 % (9/3), -8 % (2/6); NVIS crashes 15 -7.2 % (0/4/2), +1.1 % (8/5/1), -3.4 % (1/4/3), -4.0 % (5/6/1): about
-2.5 % over 40 seeds, not significant; polar flutter 18 +1.5 %; urban crashes 15 +18 % (7/1). Behind the full
radio model (`--ssb 300,2700 --agc slow --freq-offset 2 --ppm 15`), 8 seeds on the 12-24 defaults: urban crashes
15 6,202 -> 9,828 (+58 %, 8/0); noisy urban 25 6,088 -> 8,112 (+33 %, 7/1); residential 15 +3.1 %; NVIS crashes 15
+2.3 %; quiet rural 14 +2.1 %; polar flutter 20 -2.3 % (3/5, ns); clean 22 / 24 / 26 / 28 / 30 +0.5 / +0.8 / -8.2 /
-2.9 / -0.3 %. **Clean 26 dB behind the radio is the one point that reads worse** (the contrast switch alone: -11 %,
1 better, 7 worse): a 45 s transfer that sits at a rung edge, where the receiver's first advice came one rung
higher with the old burst-end timing; with the switch the link takes the same path as with no radio at all. A
fourth change (a dead-burst skip that waits for a whole block) gained nothing and was removed. `GQTOR_LC_QSHAPE=0`,
`GQTOR_LC_GAIN=0`, `GQTOR_BC_MED=0`: as before.

### NVIS: the timing window and the offset under static (2026-12-17, simulator; two switches on by default)

Where NVIS lost its bits, measured with the burst decoder (120 blocks a point) and whole links:

- **The timing window.** The simulator's NVIS has two equal paths 3 ms apart; the receiver started the DFT window
  1.25 ms (kCP/2) before the chirp's path, so the late path ran 1.8 ms into the next symbol: about 8 dB SINR at
  any S/N, and nothing above SL8 decoded. `GQTOR_TCENTER` (in since 2026-12-13, off until now) puts the window on
  the delay profile read from the first block's pilots; that leaves 0.5 ms of the 3 ms outside the 2.5 ms prefix
  (13-15 dB SINR). SL8 at 20 dB 14 → 52 % of blocks, SL7 at 15 dB 52 → 74 %.
- **The offset fix under static**, the larger loss. The receiver measured the frequency offset and turned the
  burst by it on its analytic signal. The Hilbert transform of a one-sample crash is a 1/t tail, so turning the
  audio spread every crash over the samples around it, where the static suppressor and the LSQ fit no longer
  find it. Under static the estimate itself is off by 0.7-1.9 Hz, so even with no offset at all whole bursts were
  lost, and one burst in six was stepped 100 Hz wrong (crashes are white and flattened the band edges the step is
  judged on). With a real offset it was much worse: SL8 at 20 dB, 2 Hz, 8 % of blocks; 25 Hz, 0 %.
  `GQTOR_CFO_RX` (new, default on): when the offset fix finds static, the audio is left as it is and the OFDM
  decoder demodulates every carrier at the measured offset (the chirp search alone reads a turned copy); the
  whole-carrier step reads the spectrum with the static suppressed. The audio is real, so a carrier's image at
  -(f + offset) is orthogonal to the others only when twice the offset is a multiple of 100 Hz; otherwise (up to
  ~-17 dB at 25 Hz) each row is solved by least squares with the image terms in the model (`Phy::img_ls`, and
  the same terms in the static reconstruction's normal equations). Without static nothing changes: turning clean
  audio loses nothing.

Burst decoder, % of blocks decoded, `GQTOR_TCENTER` on in both columns:

| channel, rung, S/N (PEP) | true offset | offset turned (before) | `GQTOR_CFO_RX` |
|---|---|---|---|
| NVIS SL8 20 dB | 0 Hz | 52 | 66 |
| NVIS SL8 20 dB | 2 Hz | 8 | 64 |
| NVIS SL8 20 dB | 25 Hz | 0 | 70 |
| NVIS SL6 10 dB | 2 Hz | 20 | 78 |
| noisy urban SL7 20 dB | 2 Hz | 52 | 91 |
| residential SL10 30 dB | 50 Hz | 31 | 42 |
| clean SL12 30 dB (its light static) | 25 Hz | 31 | 91 |
| clean SL12 30 dB, no static | 25 Hz | 100 | 100 |

Whole links, 60,000 characters, 200 s, 20 paired seeds per channel (`GQTOR_RETX_JITTER=0`), characters per
minute; ± is the standard error of the mean paired change:

| channel | before | both switches | change | seeds better / worse | `GQTOR_CFO_RX` alone | CPU (s) |
|---|---|---|---|---|---|---|
| NVIS 25 dB | 6,449 | 11,671 | **+81 %** (± 16 %) | 18 / 2 | −2 % | 201 → 209 |
| NVIS 10 dB | 690 | 1,026 | **+49 %** (± 21 %) | 14 / 6 | +4 % | 276 → 301 |
| NVIS 20 dB, radios 5 Hz apart | 1,019 | 6,109 | **+500 %** (± 39 %) | 20 / 0 | +322 % | 321 → 237 |
| noisy urban 25 dB | 6,300 | 6,640 | +5 % (± 7 %) | 12 / 7 | +16 % | 220 → 268 |
| residential 25 dB | 21,834 | 21,503 | −2 % (± 3 %) | 10 / 10 | +1 % | 111 → 113 |
| clean 14 dB | 42,066 | 42,300 | +1 % (± 1 %) | 11 / 9 | 0 % | 34 → 34 |
| clean 25 dB | 78,539 | 75,644 | −4 % (± 2 %) | 9 / 11 | +2 % | 25 → 27 |
| clean 30 dB, the bench's radios | 48,884 | 50,862 | +4 % (± 2 %) | 14 / 6 | −2 % | 32 → 32 |

With the radios 25 Hz apart (10 paired seeds, no dead band yet): NVIS 25 dB 2,637 → 12,455 (+372 % ± 51 %, 10 / 0;
`GQTOR_CFO_RX` alone +160 %), residential 25 dB −5.5 % (± 6.8 %, 6 / 4), clean 25 dB −6.7 % (± 3.4 %, 5 / 5;
`GQTOR_CFO_RX` alone −1 %).

Read: on NVIS the window is what lets SL8 through and the offset fix is what keeps it there once the radios are
not exactly on frequency, which real radios never are; alone, each gains little on the simulator's
zero-offset NVIS. The cost is noisy urban's CPU (+22 %: more SL8 tried). The clean 25 dB loss was the window's: with no echoes
it read 1-4 samples of jitter per burst and moved by it, and the link sat on SL9 more often. Shifts of 4 samples or
fewer are therefore not made (`GQTOR_TCENTER_DEAD`, default 4; NVIS's shifts are 11-24): against the window without
it, clean 25 dB +3.2 % (± 1.5 %, 16 / 4); NVIS 25 dB −9 % (± 8 %, 10 / 10) and −1 % (± 10 %, 9 / 11) in two
batches of 20 seeds, residential −4 % and +5 %, all within the spread. The tables above were measured without the
dead band.

**Each shift checked before it is made** (`GQTOR_TC_VERIFY`, on since 2026-12-25; `GQTOR_TC_VERIFY_TOL`, 0.03). The
delay profile misreads at high S/N: one path's profile is the carriers' Dirichlet kernel, whose sidelobes (−13, −18,
−21 dB on 16 carriers) stand over the arc's threshold, so a single path read as a 4–6 ms spread and the arc's centre
fell wherever the borderline sidelobes did; pilot rows that were not alike read as equal "paths" 2.5 ms apart. On a
clean 35 dB channel (simulator, plain OFDM) that moved the window −14 and +20 samples: the first SL13 burst read
19–25 dB where the rest read 26–27, the advice dropped the link three rungs, and a later SL13 burst moved 20 samples
was lost whole (121k characters a minute against 160k with the shift off). Now the pilot rows are demodulated at the
window as found and at the moved one, the channel's paths are taken out of each by iterative peak removal
(`Phy::delay_paths`, 0.05 ms grid, at most 6 paths), and the shift is refused when the moved window leaves clearly
more of the pilot power unexplained (a window off the channel puts part of each symbol into the next, which no path
explains). On the clean 35 dB link the three bad shifts lost 0.04–0.33 of the share and were refused; NVIS's shifts
are kept. Simulator, 96 paired links (current defaults): +1.6 % overall, 9 better / 1 worse; clean 25 dB long
transfers +4.4 % (5 / 0), clean 30 +1.3 %, NVIS 20 / 28 +1.2 / +1.0 %, noisy urban 20 +1.9 %; NVIS 10, noisy urban 28,
residential 14 / 24, polar flutter 14 / 25 and clean 12 identical. With no margin (refused whenever the share fell at
all) it refused NVIS's close calls (by 0.007–0.02) and one NVIS 20 dB link lost 28 %. Receiver only; CPU: two pilot
demodulations and peak removals a burst when a shift is proposed.

**Measured, not adopted:**

- **Static found from the slicer's decisions before the first decode** (decision-directed weights from the
  sliced cells, then the row solve; an earlier start for `GQTOR_DDIMP`). SL9 at 25 dB 22 → 33 %, SL7 and SL8
  unchanged, 1.5-2x the decode time. Removed.
- **Turning only the static-free part of the audio** (the crash samples left unturned, by the suppressor's
  weights): the crashes it misses still smear. Removed in favour of `GQTOR_CFO_RX`.
- **`GQTOR_DDIMP` with the window on** (8 seeds): NVIS 25 dB +137 % against +105 % for the window alone, NVIS
  10 dB +50 % against +61 %, NVIS 10 dB CPU +20 %. Still off.
- **Bounds** (8 seeds, window on): without static NVIS 25 dB moves ~6x what it does with it; a 2.4 ms NVIS path
  (no prefix overrun) +155 % against +105 %. Static is still the limit; a longer prefix for the NVIS rungs is worth
  ~20-25 % more and was not built.

### NVIS: a longer cyclic prefix (2026-12-18, simulator; `GQTOR_LONGCP`, off)

The simulator's NVIS has a 3 ms echo (29 samples) and the OFDM rungs a 2.5 ms prefix (`kCP` 24 samples): even with
the window centred (`GQTOR_TCENTER`) about 5 samples run into the next symbol. `GQTOR_LONGCP` gives every OFDM rung a
second row layout with a longer prefix (`GQTOR_LONGCP_LEN`, default 36 samples = 3.75 ms, 9.1 % more airtime),
chosen by the receiver:

- **What the receiver measures.** The delay profile `GQTOR_TCENTER` already reads from the first block's pilots
  gives the share of its power (over its floor) that no 2.75 ms window holds (`Phy::delay_arc`, "outside").
  Measured per decoded burst (40 bursts a channel at 12 and 25 dB): clean, quiet rural, residential and polar
  flutter read ≤ 0.07, noisy urban ≤ 0.11, NVIS median 0.29 (10th percentile 0.07-0.12). After 2 bursts
  ≥ `GQTOR_LONGCP_ON` (0.15) the receiver asks for the long prefix; after `GQTOR_LONGCP_OFF_N` (6) bursts
  ≤ `GQTOR_LONGCP_OFF` (0.08) it stops asking. `GQTOR_LONGCP=2` always asks.
- **The ask** is bit 6 of header byte 6 (byte 6 bit 7 is the dense-pilot ask). In the compact M-FSK ack frames,
  which are what a one-way transfer's receiver sends, it rides in compact bit 4 (their sack report bit, unused in
  a frame that short).
- **The sender** uses the long prefix on every OFDM burst while the peer asks (`gqtor_tx_layout`).
- **The receiver tells which prefix a burst has** from the prefix correlation it already runs for the frequency
  offset, read at both row lengths (a row of the wrong length lines up with its copy only once or twice per
  burst): a clear winner (ratio `GQTOR_LONGCP_HINT`, 1.5) decides; a burst that reads unsure is decoded at both;
  noise is tried only at the one it asked for (trying both on noise doubled the idle CPU on clean 25 dB).
  Measured on 40 bursts each on clean, residential, noisy urban and NVIS at 25 dB: all read correctly.

Burst decoder, NVIS, % of blocks decoded at 15 / 20 / 25 / 30 dB (240 blocks a point):

| rung | prefix 24 | 32 | 36 (default) | 48 |
|---|---|---|---|---|
| SL7 | ~90-100 in every column | | | |
| SL8 | 35 / 72 / 90 / 98 | 45 / 80 / 94 / 97 | 45 / 79 / 96 / 98 | 44 / 84 / 97 / 99 |
| SL9 | 2 / 17 / 25 / 40 | as 36 | 2 / 38 / 76 / 95 | as 36 |
| SL10 (25 / 30 dB) | 5 / 10 | 18 / 54 | 19 / 56 | 22 / 62 |

Whole links, 60,000 characters, 200 s, 20 paired seeds a channel (`GQTOR_RETX_JITTER=0`), characters per minute,
`GQTOR_LONGCP` 0 against 1 (adaptive); ± is the standard error of the mean paired change:

| channel | off | adaptive | change | seeds better / worse | CPU (s) |
|---|---|---|---|---|---|
| NVIS 25 dB | 13,722 | 12,697 | −7.5 % (± 9.4 %) | 9 / 11 | 216 → 284 |
| NVIS 10 dB | 1,656 | 1,653 | −0.2 % (± 17.3 %) | 9 / 11 | 295 → 286 |
| noisy urban 25 dB | 6,965 | 7,010 | +0.6 % (± 5.3 %) | 8 / 12 | 308 → 290 |
| residential 25 dB | 21,601 | 22,561 | +4.4 % (± 5.8 %) | 11 / 9 | 131 → 117 |
| clean 14 dB | 42,382 | 41,743 | −1.5 % (± 0.7 %) | 6 / 14 | 37 → 37 |
| clean 25 dB | 76,571 | 78,068 | +2.0 % (± 2.3 %) | 12 / 8 | 29 → 29 |
| clean 30 dB, the bench's radios | 51,332 | 49,369 | −3.8 % (± 1.9 %) | 6 / 14 | 36 → 36 |

Read: the block gains are at SL8-SL10, and NVIS links do not live there. They spend their time at SL5-SL7, where
static, not the echo, limits them and the long prefix only costs its 9 % of airtime. With it the controller did
climb more (of its rung choices on NVIS 25 dB, SL7 9 → 45 and SL8 0 → 15 across the 20 seeds), but those bursts
failed often enough that the link moved no more. So `GQTOR_LONGCP` stays off. The clean 14 dB and bench
losses (−1.5 %, −3.8 %) are with no long prefix ever asked for, so they are seed spread or the extra decode
of unsure bursts; not chased, since the switch is off. Off, the decoder is unchanged.

**Kept, on: the offset fix's prefix correlation by running sums.** `cfo_fix` summed the products of each
prefix with its copy afresh for every trial start; it now takes them from running sums. Same estimate and the
same blocks decoded (eq8 172 and 215 of 240, eq9 61 and 97 of 240, before and after); less CPU, more so with
`GQTOR_LONGCP` on, which reads the correlation at two row lengths.

**Measured, not adopted: the image terms in the two cheap pilot reads.** With `GQTOR_CFO_RX` the pilot
coherence gate and the window-centring read do not model a carrier's mirror image (up to ~-17 dB at 25 Hz).
Adding the terms (25 Hz offset, 480 blocks each): NVIS SL8 20 dB 322 → 322 blocks, noisy urban SL7 20 dB
438 → 438, residential SL10 30 dB 204 → 202, clean SL12 30 dB 429 → 429, for 7-14 % more CPU. Removed.

### NVIS 10 dB: the burst end under static (2026-12-18, simulator; `GQTOR_RPOW` and `GQTOR_REM_MISS` on)

On the simulator's NVIS at 10 dB PEP, links lived at SL5-SL7 and moved ~1,700 characters a minute, though the
burst decoder alone decodes 89 / 72 / 58 % of SL5 / SL6 / SL7 blocks there (200 blocks each). Where the bursts died,
from the per-look logs (`GQTOR_RXDBG=1`) of 6 links, every data burst and acknowledgement matched to the peer's
decode of it:

- **Not the decoder: when the receiver decoded.** A look at the receive audio is launched when the burst has
  ended (its last 0.1 s back at the noise floor) or at the ~10 s capture cap. The floor reads and the burst-end
  test used the mean square. Under the simulator's NVIS static (8 % of the samples at 800x the background power)
  the noise's mean square is 18 dB above its background, so a burst at 10 dB PEP lifted it by about 1 dB and the
  end test seldom fired. Of the 64 acknowledgements the senders decoded, 48 came from looks launched by the cap,
  a median 4.8 s after the acknowledgement ended (0.4 s when the end test fired), long after the sender's reply
  timer; 43 more were not decoded at all. The sender resent frames the peer already held, the rung controller
  read the late acknowledgements as lost bursts (its whole-burst loss rate reached 0.6-0.7), its records ran down,
  and with every level's chance near its 0.01 floor it sent SL9-SL14 bursts (22 in 16 links) that could not decode,
  or fell to the M-FSK floor. Data bursts at the receiver: 45 % of decodes via the cap.
- **Inside a burst**, the decoder stopped at the second failed block in a row (`GQTOR_MISS`), so a fade over two
  blocks lost the rest of the burst. Burst decoder, 5-block bursts at NVIS 10 dB, 600 blocks: decoding on past the
  misses took SL6 66 → 72 % and SL7 50 → 57 %.
- **The static at the block level**: without the impulses SL6 85 % / SL7 71 % of blocks, with them 72 / 58 %; the
  rest is the fading and the echo.
- **The short acknowledgement** decodes ~85 % at NVIS 10 dB and saturates at ~94 % without the static at any S/N:
  every failure at 16 dB (13 of 200) was the offset fix choosing a 100 Hz wrong whole-carrier step on a 0.4 s
  block whose band edge sat in a fade notch. In a link the second round at the link's known offset (OffsetMemory)
  covers this; not changed.

**`GQTOR_RPOW` (on; `=0` restores the mean square): the receive path's power tests read a robust power.** Per
12.5 ms sub-chunk, the median of the squared samples divided by the median of chi-square(1) (0.4549): the power of
the Gaussian part of the audio (the noise, and an OFDM burst, which is near Gaussian), blind to impulses on a few
percent of the samples. It is used by every power test on the receive path: the per-turn and running floor reads,
the burst's start and end, and carrier sense, so the floor and what is compared with it are on one scale.
Sub-chunk values are memoised by index; it costs less than the mean squares it replaces (those summed the whole
look window at every poll). With it, 236 of 246 acknowledgements in 8 links were decoded via the end test, median
0.41 s after they ended, and no link sent a level above SL7 (0 of 16; 22 bursts at SL9-SL14 before).

**`GQTOR_REM_MISS` (on; `=0` restores the two-misses rule): a burst's own length.** Every data block already
carries the number of blocks of its burst after it (`kBurstRemCap`, 0-7, 7 = "7 or more"). Once a block has
decoded, the decoder knows where the burst ends: a lost block before that end no longer stops the burst (each block
after a miss must still pass its frame check, as before), and nothing past it is decoded. Receiver only. On top
of `GQTOR_RPOW`, 32 paired seeds at NVIS 10 dB: 3,601 → 4,204 characters a minute (+16.7 % ± 9.3 %, 21 better / 11
worse); NVIS 25 dB +1.6 % (± 4.2 %, 16 seeds). The smaller of the two gains and less than two standard errors, but
in the direction the burst decoder measures (above) and lost nowhere in the table below, so it is on.

**`GQTOR_CTRL_GAP=<dB>` (off): no level far above the channel.** A level whose white-noise need is more than this
over the channel implied by the peer's advice is neither chosen nor probed (its chance is 0 instead of the 0.01
floor). It was aimed at the SL9-SL14 bursts above, but with `GQTOR_RPOW` the controller's records no longer collapse
and those bursts stopped without it. With 8 dB, over 16 paired seeds against `GQTOR_RPOW` + `GQTOR_REM_MISS`:
NVIS 10 dB −19.4 % (± 11.3 %, 8 better / 8 worse), NVIS 25 dB −3.0 % (± 4.2 %, 5 / 11). The advice reads the
blocks of a fading channel low, so the gap also removes SL7 when it would decode. Stays off.

Simulator, both switches against neither (the 2.7.1 build), 60,000 characters or 200 s, 16 paired seeds per channel
(8001-8016), mean characters a minute, change with its standard error, better / worse seeds, CPU seconds per link:

| channel | before | after | change | better / worse | CPU |
|---|---|---|---|---|---|
| NVIS 10 dB | 1,683 | 4,394 | +161 % (± 26 %) | 15 / 1 | 310 → 225 |
| NVIS 25 dB | 11,603 | 27,140 | +134 % (± 9 %) | 16 / 0 | 213 → 98 |
| NVIS 2 dB | 1,377 | 1,415 | +2.7 % (± 6.2 %) | 9 / 7 | 297 → 292 |
| residential 25 dB | 21,396 | 25,626 | +19.8 % (± 5.2 %) | 13 / 3 | 138 → 109 |
| noisy urban 25 dB | 6,896 | 9,229 | +33.8 % (± 6.2 %) | 14 / 2 | 282 → 246 |
| clean 14 dB | 42,287 | 42,391 | +0.2 % (± 0.4 %) | 11 / 5 | 38 → 36 |
| clean 25 dB | 78,020 | 77,908 | −0.1 % (± 1.7 %) | 7 / 9 | 26 → 25 |
| clean 30 dB, the bench's radios | 48,785 | 50,285 | +3.1 % (± 2.7 %) | 9 / 7 | 34 → 34 |

`GQTOR_RPOW` alone, same seeds: NVIS 10 dB +106 % (± 32 %, 14 / 2), NVIS 25 dB +130 % (± 6 %, 16 / 0). NVIS 2 dB runs
at the M-FSK floor, which neither switch touches. The NVIS 25 dB links now deliver the whole text in ~2 minutes.

**Caveat: the simulator's static is white single samples.** The NVIS preset adds its impulses after any receive
filter, so the receiver sees one-sample spikes that the impulse suppressor and a median remove almost entirely. A
radio's SSB filter spreads each impulse over about a millisecond. With simplex-sim's receive filter
(`--ssb 300,2700`, 12 paired seeds) both builds lose most of their throughput (NVIS 25 dB about 2,500 characters a
minute, with a block S/N of 5-7 dB: the 18 dB of impulse energy is now noise), and the switches still help:
NVIS 10 dB 430 → 639 (+48.7 % ± 21.5 %, 9 / 3), NVIS 25 dB 2,537 → 2,805 (+10.6 % ± 15.5 %, 5 / 7). How real static
looks after a real radio's filter, noise blanker and AGC decides which of the two the air resembles; not measured.

### Real band noise (2026-12-18, simulator with the owner's recordings)

Four recordings of heavy local noise (New Mexico, 2026-12-13, IC-7300 3 kHz filter, AGC MID: 3590, 7103, 14100 and
28120 kHz, S9+3 to S4) are **not impulsive**: after a 300-2700 Hz filter their kurtosis is 3.05-3.71 (Gaussian
3.0), no envelope peak in 150 s is more than 15 dB over the median, and a median-based power reads within 0.1-0.8 dB
of the mean square. They look like the clean preset's Gaussian floor (plus a weak 120 Hz swell on 80 m and two
steady carriers), not like any of the simulator's impulsive presets (see [simulators](simulators.md), "Recording
real band noise"). So `GQTOR_RPOW`, which exists for impulses, should change little on them, and it does not.
2.8.0 against 2.7.1's behaviour (`GQTOR_RPOW=0 GQTOR_REM_MISS=0`), the recording as the only noise
(`--noise-file F --noise-start seed`, each seed a different stretch), 12 paired seeds (8101-8112), 60,000
characters or 200 s, mean characters a minute:

| channel | 2.7.1 | 2.8.0 | change | better / worse |
|---|---|---|---|---|
| 80 m recording, 8 dB PEP | 22,108 | 22,105 | −0.0 % (± 3.6 %) | 6 / 6 |
| 80 m recording, 13 dB | 41,274 | 41,658 | +0.9 % (± 0.7 %) | 9 / 3 |
| 40 m recording, 8 dB | 21,458 | 22,436 | +4.6 % (± 3.4 %) | 7 / 5 |
| 40 m recording, 13 dB | 41,414 | 40,897 | −1.2 % (± 1.2 %) | 5 / 7 |
| 20 m recording, 8 dB | 22,294 | 22,526 | +1.0 % (± 1.1 %) | 8 / 4 |
| 20 m recording, 13 dB (24 seeds) | 41,753 | 41,490 | −0.6 % (± 0.4 %) | 10 / 14 |
| 10 m recording, 8 dB | 21,412 | 21,819 | +1.9 % (± 2.3 %) | 8 / 4 |
| 10 m recording, 13 dB (24 seeds) | 41,541 | 41,154 | −0.9 % (± 0.9 %) | 15 / 9 |
| NVIS fading + 80 m recording, 10 dB | 5,309 | 6,051 | +14.0 % (± 10.2 %) | 8 / 4 |
| NVIS fading + 80 m recording, 16 dB | 13,896 | 14,743 | +6.1 % (± 6.6 %) | 9 / 3 |
| NVIS preset, receive SSB filter, 10 dB | 528 | 520 | −1.4 % (± 10.8 %) | 5 / 4 |
| NVIS preset, receive SSB filter, 25 dB | 2,740 | 3,618 | +32.1 % (± 17.5 %) | 7 / 5 |
| NVIS preset, receive SSB filter, 35 dB | 14,708 | 15,538 | +5.6 % (± 5.9 %) | 7 / 5 |

Nothing is lost on real noise (the 13 dB rows' first 12 seeds read −2.3 % and −1.1 %, at a VM load of 11-16; 12 more
seeds at a lower load read +0.5 % and −0.1 %). The NVIS fading with real noise gains a little, within the spread,
in the direction `GQTOR_REM_MISS` measures on fades. With the receive filter, NVIS 10 dB is a dead link either way
(3 % of the text). **The +161 % at NVIS 10 dB is a result on the simulator's single-sample white impulses, which no
recording shows**; on the noise recorded so far, 2.8.0 is as good as 2.7.1 and no better. Lightning static has not
been recorded yet; that is the case it was built for.

### The late NAK and the retransmit: one turn schedule (2026-12-18/19, simulator; `GQTOR_TURN`, off)

**What 2.8.0 did to the late NAK.** Simulator, 16 paired seeds per channel, 2.8.0 against `GQTOR_RPOW=0
GQTOR_REM_MISS=0`, every keying change in simplex-sim's timeline. A collision means the NAK's burst overlapped any
keyed stretch of the sender.

| | 2.8.0 | RPOW=0 REM_MISS=0 |
|---|---|---|
| late NAKs, 64 links of static (residential, NVIS 25, noisy urban, NVIS 10) | 25 | 57 |
| NAK bursts that collided (incl. ones a late decode replaced) | 4 | 9 |
| per late NAK | 16 % | 16 % |
| clean 14 dB, 16 links | 0 late NAKs | 0 late NAKs |

2.8.0's burst-end tests halved the late NAKs, and with them the collisions per link (0.14 → 0.06). The share of late
NAKs that collide did not move. A collided NAK delayed the sender's next decode of anything from the receiver by a
median 13.2 s, against 2.1 s when it did not collide, so about 11 s each. That comes to about 0.3 % of the link time
on these channels, too little to show in characters a minute.

**Why it collides.** Two unrelated clocks decide the two key-ups:

- The sender keys its retransmit from a schedule: its burst's end, plus the reply it expects (a preamble and a
  block), plus 1.2 s (the link's lead) or 2.2 s, plus a random 0-1.5 s back-off, then carrier sense.
- The receiver keys the late NAK when a look finishes decoding. Under static that look covers 10-20 s of audio and
  takes seconds of CPU, so the decision lands 1.5-11 s after the burst ended.

All four 2.8.0 collisions were the same race. The NAK keyed 3.5-3.9 s after the sender's burst ended, inside the
sender's back-off, and the sender's own timer had keyed 0.03-0.13 s earlier. Neither end heard the other. No timer on
one side can fix this, which is why the 2.4.0 sender guard and the 2026-12-11 hold both failed.

**The rule (`GQTOR_TURN=1`).** Both ends can compute when the sender is sure to be listening. After its burst ends
at E, the sender does not key before E + `pre_max` + the longest block of the slowest agreed rung + 1.2 s or
2.2 s. Exactly one end leads, so the receiver knows which margin applies.

- The receiver takes E from the audio of the look launched at that burst. E is the end of the last 0.2 s stretch
  that stands 2 dB over the floor. The first try used a single 25 ms chunk 1.3 dB over the floor; static after a
  burst met that test, put E 2.9 s late, and keyed a NAK onto the retransmit.
- The late NAK keys only inside [E, window − 0.35 s]. Carrier sense is re-checked every 0.1 s while the window
  lasts.
- A late NAK decided after the window is **owed**. It is keyed 0.3 s before the window after the sender's next
  burst closes, unless the look at that burst answers first (a decode replies in the usual way and clears it).
- Fallbacks: a burst with no stretch over the floor, or a NAK owed for 15 s, is sent at once, as without the
  switch.
- Nothing else changes: acks, data, first replies.

Over 16,616 estimates, E landed a median 8 ms after the sender's real key-down (10th percentile −0.78 s, 90th
+0.03 s). An early E only shortens the window.

**Measured, 16 paired seeds per channel (two runs on noisy urban, NVIS 10 dB, clean 25 dB and the bench radios).**
Late-NAK accounting over the 96 static links per arm:

| | off | `GQTOR_TURN=1` |
|---|---|---|
| late NAKs decided | 57 | 61 |
| NAK bursts sent | 48 | 20 |
| replaced by a reply to a later decode | 7 | 31 |
| NAK bursts that collided | 3 (1 the race, 2 keyed 5 s into a burst carrier sense missed) | **0** |
| replacing replies that collided | 0 | 4 (2 the race, 2 a reply that carrier sense held 10 s and then sent) |
| every collision of the link, any cause | 145 | 128 |

Characters a minute, `GQTOR_TURN=1` against off:

| channel | change ± se | better / worse |
|---|---|---|
| clean 14 dB | +0.4 % (± 0.8 %) | 9 / 7 |
| clean 25 dB (two runs) | −4.5 % (± 2.7 %), −1.8 % (± 2.7 %) | 4 / 12, 6 / 10 |
| clean 30 dB, the bench's radios (two runs) | −0.6 % (± 2.6 %), −0.9 % (± 2.4 %) | 9 / 7, 7 / 9 |
| residential 25 dB | −1.5 % (± 5.5 %) | 8 / 8 |
| NVIS 25 dB | −0.6 % (± 5.0 %) | 7 / 9 |
| noisy urban 25 dB (two runs) | +8.9 % (± 8.0 %), +6.2 % (± 10.2 %) | 10 / 6, 10 / 6 |
| NVIS 10 dB (two runs) | +16.0 % (± 14.9 %), −8.3 % (± 17.7 %) | 11 / 5, 9 / 7 |

No clean or bench link decided a late NAK, so the switch never acted there; those rows show the simulator's spread.

**Why it is off.** The switch removes what it targets: every late NAK it keyed went 0.1-1.15 s after the burst's
end, inside the window, and none collided. The collisions themselves were not removed, though. A withheld NAK is
usually overtaken by a decode of the same burst (31 of 61), and that decode's ack is decided by the same CPU-timed
look, so it races the retransmit in exactly the same way (2 of the 4). Putting those acks on the turn schedule too
would mean holding an ack the sender needs until after a retransmit it could have skipped. That costs a burst
almost every time, to save an 11 s collision about one time in seven, so it was not tried. Throughput shows no
change outside the spread on any channel.

The real fix would be a receiver that decides inside the window: a look that keeps up with the air under static,
which is CPU, not timing. The remaining collisions under static are mostly ordinary acks keyed in the last 0.1-1.7 s
of the sender's burst (noisy urban: 23 of 29 in 16 links on 2.8.0). In the one traced case, the burst's
blocks-to-come count is capped at 7, so the REM hold ended two blocks early on an 11-frame burst. That is taken up
in the next section.

### The rest of the peer's burst: a count past 7, and SL5 (2026-12-19, simulator; `GQTOR_REM_WIDE`, `GQTOR_REM_SL5` on)

**How the count works.** With `kBurstRemCap` agreed, byte 0 of every OFDM data block carries, in bits 6-4, the
number of blocks of its burst still to come (bits 3-0: the sequence number, only logged). Two readers use it:

- the station (`gqtor_note_burst_rem`): after a decoded block, the burst ends at that block's end + count × the
  block length (at the burst's own pilot spacing, capped at now + the longest burst + 1 s). A reply decided before
  then waits for that end + 0.08 s (`gqtor_reply_or_defer`, "the peer's burst has blocks to come");
- the decoder (`GQTOR_REM_MISS`): inside that length a lost block does not end the burst; past it nothing is decoded,
  unless the count was saturated, which means "this many or more" and leaves the old two-misses rule.

Nothing else reads it.

**Two faults [measured].**

- *The cap.* The field held 0-7, but bursts are longer. On noisy urban 25 dB, 41 of 176 data bursts had 11 or 17
  blocks, and 7 was sent for every block with 7 or more to come, which gives "7 or more". The station took it as
  exactly 7, so a receiver that decoded only the first blocks ended its hold 3-4 blocks early, and the ack keyed
  over the tail. On 2.8.0 the count saturated 169-1,561 times per 16 links per channel (NVIS 10 dB, almost all
  SL5: once).
- *SL5 never held.* SL5's block carries 540 info bits, which is not a whole number of bytes. The unpacked frame is
  one byte longer than the frame (68 against 67), and the station's frame check ran over all of it, so it always
  failed. No SL5 burst was ever held for. SL5 is the rung that heavy static drives a link to, and NVIS 10 dB acks
  keyed 2-4 s into the peer's SL5 burst with the hold silent. Every other rung is a whole number of bytes (a probe
  over the registry). The decoder's reader computed the size correctly, so `GQTOR_REM_MISS` was not affected.

**The fixes.**

- `GQTOR_REM_WIDE` (on; `=0`: capped at 7). A count of 7 or more puts 7 in bits 6-4 and the count above 7 in bits
  3-0, in place of the sequence number, so counts up to 22 are exact. 22 now means "22 or more". The decoder's
  saturation test follows. A peer without the change still reads 7 as "7 or more". A peer with it, receiving
  from an older sender, takes that sender's sequence number for the excess and holds too long, at most to the
  longest burst (alpha: both ends upgrade together). The "RX text (seq N)" log shows `?` for such blocks.
- `GQTOR_REM_SL5` (on; `=0`: the old check). The frame check covers the frame's own bytes.

**Measured, both on (`W`) against neither (`A`).** 16 paired seeds per channel (9301-9316), 60,000 characters in
200 s, both arms on one binary. Three links at a time, each pinned to 4 cores (two at a time for the last 120).
A collision is any stretch with both stations keyed inside the text window (simplex-sim's keying log).

| channel | cpm A | cpm W | change ± se | W better / worse | collisions A → W |
|---|---|---|---|---|---|
| noisy urban 25 dB | 9,028 | 9,318 | +3.2 % ± 6.8 | 7 / 9 | 16 → 3 |
| NVIS 10 dB | 3,537 | 3,537 | +0.0 % ± 14.0 | 10 / 6 | 23 → 14 |
| NVIS 25 dB | 26,748 | 26,869 | +0.5 % ± 5.0 | 10 / 6 | 0 → 1 |
| residential 25 dB | 24,459 | 25,553 | +4.5 % ± 6.0 | 10 / 6 | 12 → 0 |
| clean 14 dB | 41,619 | 42,396 | +1.9 % ± 1.2 | 9 / 7 | 0 → 0 |
| clean 25 dB | 88,207 | 87,370 | −0.9 % ± 3.2 | 6 / 10 | 0 → 0 |
| bench radios (clean 30 dB) | 52,293 | 51,476 | −1.6 % ± 2.2 | 6 / 10 | 0 → 0 |

Collisions under static fell from 51 to 18 in 64 links. Characters a minute did not move outside the spread on any
channel, in either direction. Two earlier batches agree. `GQTOR_REM_WIDE` alone (seeds 9101-9116): 37 → 25
collisions. On 7-8 seeds of 9201-9216 per static channel, both together: 28 → 18; `GQTOR_REM_SL5` alone: 28 → 15.
Both of those batches ran six links at once, two cores each, with a load of 20-30 on 14 cores, so they are
supporting evidence only. They show no more lateness than the run above: no burst keyed over 0.25 s later than its
link's usual delay after the decision, and the looks' CPU time was similar (90th percentile 0.4-0.6 s under
static, 0.5-0.8 s in the run above). By the same count over every both-keyed stretch of a link, the late-NAK tool's,
the run above went from 58 to 21.

One measure went the other way. Late NAKs that collided with the sender's retransmit: 0 in 64 static links
without the fixes, 7 with them (5 of the 7 on NVIS 10 dB, in 3 links). All 7 are the timer race of the previous
section: the sender keyed 0.06-1.8 s before the NAK. Pooled over all three batches: 4 in 159 links without, 11 in
95 with both. The cause was not known then (part of it found 2026-12-30: "Keying into the peer's burst" below). Fewer acks collide, and those cost about as much as a NAK collision, so the
total still falls by more than half.

**Cost.** Two shifts and a compare per decoded block. The saturated count no longer leaves the decoder on the
two-misses rule past the announced end, so a little less is decoded after a burst.

### Carrier sense "held 10 s" under static: the decode, not the channel (2026-12-19, simulator; `GQTOR_CS_DEC`, off)

The late-NAK study counted 33 "carrier sense: our burst held 10 s by a busy channel" give-ups per 96 static links.
After each give-up the burst keyed anyway. **Carrier sense was not at fault [measured].** Every give-up traced (4 in
the first diagnosis, then 35 in 128 static links, timer path logged per defer) came from the reply timer of the
data receiver's ack. That timer counts as "busy" both a busy channel and a decode of ours still running, and both
use carrier sense's budget of 40 defers. Under static one look follows another for many seconds. Of the 40 defers,
about 40 % read the channel busy, matching the time the peer was really keyed (on average 5 s of each 11.7 s
hold), and about 60 % waited only on our own decode with the channel quiet. The power test read the peer's bursts
correctly. The log line blamed the channel for all of it. It now also says how many defers were the decode alone.
Five of the 35 bursts keyed at the give-up collided.

`GQTOR_CS_DEC=1` gives the decode wait a budget of its own: at its end the burst still goes only into a quiet
channel. Measured with 16 paired seeds per channel in the six-at-once batch: it fired 8 times in 64 static links.
Collisions went from 37 to 55, characters a minute from −13.3 % ± 9.0 (noisy urban) to +10.0 % ± 6.3 (NVIS
25 dB). Residential moved −7.7 % ± 4.7 (5 / 11), but the switch never fired there, so that is the run-to-run
spread. The event it removes is rare and usually harmless, so the switch stays off.
### Each level's threshold against theory (2026-12-19, simulator; five switches, all off)

Each speed level's 90 % block threshold was measured against what its modulation and code could do in theory
(BICM capacity with the finite-length normal approximation for its K codewords), on white noise, the simulator's
clean, residential and NVIS channels (block harness and the burst decoder; `wip/snr-results/hisl-2026-12-19.md`).
On white noise every level sits 2.3-3.9 dB from theory (Es/N0 per data cell). Roughly: the LDPC codes 0.7-1.5 dB
(rate 1/4 the worst; a better decoder buys only 0.05-0.2 dB of it), the peak-to-average side 0.5-2.2 dB (clipping
distortion on the BPSK/QPSK/16-QAM levels, which the lower peak more than repays, and at a fixed peak power the
block-to-block spread of average power, ~0.6 dB), the channel and noise estimate 0.1-1 dB, and the burst's sync and
framing 0.1-1.3 dB more. Four fixes came out of it, each behind a switch:

- **`GQTOR_ARC_WIN=2` / `=1`** (default `2` since 2026-12-20; `-1`, `=2` on SL11 only, from 2026-12-19). The delay profile that places the DFT window (`GQTOR_TCENTER`) and sets the channel
  estimate's smoothing window (`GQTOR_CE`) was a plain sum over the carriers: one path gives a Dirichlet kernel
  whose -13 dB sidelobes counted as paths once the noise was low. On the 22-carrier levels the window read
  2.5-6 ms for a single path from ~20 dB; on SL11's 20 carriers the kernel's zeros fall on the 0.25 ms grid, the
  floor read ~0, the arc spanned 9 ms with a random centre and the window moved by a whole prefix: **SL11 decoded
  less as the S/N rose** (burst decoder, white noise: 88 % of blocks at 25.9 dB PEP, 38 % at 27.9; clean 100 % at
  27, 73 % at 30; single blocks none at 30-60 dB). `=2` keeps the profile's floor at most 30 dB under its peak:
  SL11 reaches 90 % at 25.9 dB PEP (white noise) / 26.7 dB (clean) and stays at 100 % from 28 dB; the other levels
  are within 0.2 dB of off (only a profile whose floor read deeper than that changes). `=1` adds a Hann taper over
  the carriers: SL11 25.8 / 26.2 dB, SL12-SL14 0.1-0.4 dB lower than off, SL8-SL10 unchanged.
- **`GQTOR_LDPC_LAYER=1`** (on by default since 2026-12-20). Layered (row-by-row) min-sum: 25-40 % fewer iterations to the same frame error
  rate, thresholds 0.05-0.2 dB lower (SL5 most). `GQTOR_LDPC_LAYER_A` sets its normalisation.
- **`GQTOR_CPE_LS`** (on by default since 2026-12-22; `=0` the coarse slope alone). The common-phase slope (what is left of the radios' offset) was the angle of the
  summed neighbouring pilot-row products, one pilot gap each: near SL5's threshold it read +-0.012 rad a row with
  no offset at all, ~1 rad by the end of a 117-row block. The switch refines it with a straight-line fit over every
  pilot row: single blocks SL5 ~0.7 dB, SL6 ~0.3, SL7 ~0.15 dB better; burst decoder with a 37 Hz radio offset SL5
  clean 32 / 67 -> 54 / 80 % at -1 / 0 dB PEP, NVIS and residential +3-5 points. Measured again on 2026-12-22
  (the protograph codes and layered decoder on): SL5 burst decoder on clean audio 90 % at about -0.4 dB PEP
  instead of +0.8 (1.2 dB), NVIS and residential +1-5 points, SL6/SL7 single blocks 0.1-0.3 dB; no channel or
  level worse (flutter equal). Deterministic links (same seeds both ways): NVIS 10 dB +4.8 % (3 better, 0 worse,
  5 identical), NVIS 25 dB +2.5 % (2/2/4), residential 15 dB +0.4 %, noisy urban 25 dB +5.9 % (3/1/3), bench
  radios 30 dB +2.0 % (2/0/5), clean 6, 10 and 25 dB identical. The -8 % /
  -3 % of the 2.8.0 link runs below were run-to-run spread of non-deterministic links.
- **`GQTOR_CLIP_LO=<dB>`** (off; both ends must agree; since 2026-12-20 not the ACK, and still off: "Four receiver switches on by default"). The BPSK/QPSK levels SL5-SL7b clipped at dB instead of
  3.5. At 4.5 dB, single blocks at a fixed peak: SL6 0.6 dB lower, SL5 / SL7 / SL7b 0.15-0.2 dB; burst decoder SL6
  ~0.4-0.6 dB lower on white noise, clean and NVIS, more on residential (60 bursts a point: rough); SL5 ~0.4 dB on white noise, ~0.2 on NVIS; SL7 neutral. The rung
  advice tables were measured at 3.5 dB and were not re-measured.

**On links none of them won** (simplex-sim, paired seeds, 60,000 characters, clean 14/25, residential 25, noisy
urban 25, NVIS 10/25, the bench radio model; table below). The differences stayed inside the run-to-run spread, and
that spread is large: `GQTOR_ARC_WIN=2` changes nothing at NVIS 10 dB (bit-identical burst decodes there), yet read
-17.7 % (3 of 16 seeds won) on one machine and +31 % (6 of 8) on the other. At 12-16 seeds, a link A/B cannot resolve
a 0.2-0.6 dB receiver gain on the faded channels; a block-level gain this size is a gain on the level's threshold,
not a guaranteed throughput gain.

| 16 paired seeds (build VM) | base, chars/min | `ARC_WIN=2` | `LDPC_LAYER=1` | `CLIP_LO=4.5` |
|---|---|---|---|---|
| clean 14 | 42,048 | +1.1 % | -0.4 % | -0.3 % |
| clean 25 | 89,273 | -0.3 % | **-8.2 %** | -4.0 % |
| residential 25 | 27,299 | -3.4 % | -6.0 % | -3.6 % |
| noisy urban 25 | 9,772 | -1.8 % | -6.6 % | +3.0 % |
| NVIS 10 | 4,130 | -17.7 % (no-op here) | -14.6 % | -10.4 % |
| NVIS 25 | 26,675 | -6.9 % | +1.8 % | -1.9 % |
| bench radio, 30 | 51,353 | +1.4 % | +0.4 % | +0.1 % |

Clean 25 is the one tight case (standard error 0.4 %). There `LDPC_LAYER` and `CLIP_LO` sometimes finish at
~69,000 characters a minute instead of ~87,000-91,000: 5 and 3 links of 16, against none for the base and for
`ARC_WIN=2`. The cause was not traced. `ARC_WIN=2` lost nowhere outside the spread and fixes SL11, but did not win
clearly on the other levels, so the default since 2026-12-19 (`GQTOR_ARC_WIN=-1`) applies its floor rule to the
20-carrier rows only, as an SL11 bug fix (since 2026-12-20 `=2` on every level: "Four receiver switches on by default"): every other level decodes exactly as with `=0`. `ARC_WIN=1` (clean 25 -3.5 %,
4 of 15 won) and `CPE_LS=1` (NVIS 25 -8 %, clean 25 -3 %) lost on the 2.8.0 base.

### The LDPC codes against theory, and protograph codes (2026-12-19, simulator; `GQTOR_PROTO` on since 12-20, `GQTOR_LONGCW` off)

Each level's code alone (the code and its Gray-mapped QAM on complex white noise, the production decoder: normalised
min-sum, 50 iterations; 400-1000 blocks a point; the block needs all its K codewords) against the finite-length
normal approximation for the same n, k and K at 90 % of blocks (`wip/snr-results/codes-2026-12-19.md`), Es/N0 dB:

| level (rate, cells) | today | theory | `PROTO` | `LONGCW` | theory, one codeword | `PROTO`+`LONGCW` |
|---|---|---|---|---|---|---|
| SL5 (1/4, BPSK, K 2) | -4.58 | -6.16 | **-5.10** | -4.95 | -6.44 | **-5.41** |
| SL6 (1/2, BPSK, K 2) | -1.36 | -2.33 | -1.42 | -1.62 | -2.54 | -1.74 |
| SL7 (1/2, QPSK, K 2) | 1.66 | 0.66 | 1.55 | 1.39 | 0.45 | |
| SL7b (3/4, QPSK, K 2) | 4.56 | 3.79 | | 4.29 | 3.61 | |
| SL8 (1/2, 16-QAM, K 2) | 7.11 | 5.83 | 7.00 | 6.76 | 5.59 | 6.63 |
| SL9 (3/4, 16-QAM, K 2) | 10.70 | 9.79 | | 10.42 | 9.58 | |
| SL10 (2/3, 64-QAM, K 3) | 14.65 | 13.39 | | 14.09 | 12.99 | |
| SL11 (0.83, 64-QAM, K 3) | 17.77 | 16.73 | | 17.31 | 16.39 | |
| SL12 (0.85, 64-QAM, K 4) | 18.22 | 17.12 | 18.05 | 17.54 | 16.72 | 17.49 |
| SL13 (3/4, 256-QAM, K 4) | 21.40 | 20.02 | | 20.66 | 19.50 | |
| SL14 (0.85, 256-QAM, K 4) | 23.64 | 22.46 | 23.49 | 22.94 | 22.02 | |

The codes sit 0.8-1.6 dB from theory on QAM and 0.8-0.9 dB on BPSK (the same codes' bits alone); rate 1/4 is the
worst at 1.58 dB. The new rate-1/4 code takes 0.5 dB of that (1.06 dB left) and decodes in fewer iterations (19 against
22 at its threshold, ~35 % less decoder time on the same machine); with one long codeword it is 0.83 dB from
today's. The rate-1/2 and rate-0.85 codes gain only 0.06-0.17 dB.

**`GQTOR_PROTO=<mask>`** (default 7; both ends must agree): 1 = rate 1/4 (SL5, and with it every CALL and ANSWER), 2 = rate
1/2 (SL6-SL8), 4 = rate 0.85 (SL12, SL14). Each is a protograph code (Thorpe 2003): a small base matrix lifted to the
block's length by progressive edge growth within each edge type (Hu, Eleftheriou and Arnold 2005), then its variables
renumbered so that each base column is spread over the whole block and rotated over the QAM bit positions. Every base
was found by our own search: protograph EXIT analysis (Liva and Chiani 2007) to screen candidates, then the production
decoder itself on the same noise for every candidate, checked again on fresh noise. Bases optimised for their
asymptotic threshold (EXIT thresholds 0.2-0.4 dB better, a punctured high-degree column as in AR4JA) decoded *worse*
than today's codes at this length under min-sum, so the search scores what decodes, not the threshold. The spreading
matters: without it the rate-1/4 code gained ~0.35 dB with the genie channel estimate but only ~0.1 dB through the
real receiver (each base column had sat in one stretch of the block's time); spreading today's codes the same way
changed nothing (measured, dropped).

**`GQTOR_LONGCW=1`** (2026-12-13, off; both ends): a level that carried K codewords a block carries one K times as long
(the same degree mix). Code alone it is worth 0.25-0.7 dB on every level (more on the K = 3-4 levels).

On the real receiver (block harness, 4-block bursts, 240 blocks a point, the burst decoder; SL5, dB PEP at 90 % of
blocks, rough to ~0.3 dB at this count):

| SL5 | white noise | clean | residential | NVIS |
|---|---|---|---|---|
| today | 0.73 | 0.91 | 7.00 | 8.28 |
| `PROTO=1` | 0.50 | 1.15 | 6.42 | 7.68 |
| `LONGCW=1` | 0.12 | 0.86 | 6.89 | 8.13 |
| both | -0.05 | 0.57 | 5.96 | 7.67 |

The other levels (`PROTO=7`; SL6 and SL8 carry the rate-1/2 code, SL12 the rate-0.85 one):

| level, channel | today | `PROTO=7` | `LONGCW=1` | both |
|---|---|---|---|---|
| SL6 white noise / clean | 3.28 / 3.53 | 3.09 / 3.50 | 3.04 / 3.62 | 3.19 / 3.48 |
| SL6 residential / NVIS | 11.69 / 12.82 | 11.73 / 13.09 | 11.60 / 12.86 | 11.31 / 12.67 |
| SL8 white noise / clean | 11.77 / 11.94 | 11.66 / 11.92 | 11.25 / 11.83 | 11.14 / 11.76 |
| SL8 residential / NVIS | 20.38 / 23.73 | 19.60 / 23.89 | 20.10 / 23.86 | 18.69 / 23.53 |
| SL12 white noise / clean | 26.79 / 27.51 | 26.81 / 27.38 | 25.97 / 26.88 | 25.91 / 26.83 |

On the faded channels the 90 % point sits on a floor of failed blocks that the code does not move (NVIS SL8 hovers
at 80-93 % from 20 to 27 dB in every arm), so the differences there are mostly noise; on white noise and the clean
channel `LONGCW` is worth 0.2-0.8 dB (SL12 most) and the rate-1/2 and rate-0.85 codes ~0.1 dB.

Decoder time (same core, SL5 residential 6 dB, 60 bursts, twice): today 137 / 139 ms a burst, `PROTO=1` 141 / 133,
`LONGCW=1` 173 / 165, both 171 / 162. The long codeword costs ~20 % more a burst (SL8, SL12 white noise ~25 %): it
needs more iterations (code alone, SL8: 23 against 14), since it stops only when every part of it has converged.
`GQTOR_LDPC_LAYER=1` takes that back: code alone with `LONGCW` the layered decoder reaches the same threshold (SL8 6.76
dB either way, SL5 with `PROTO` -5.48 against -5.41) in about half the iterations (SL8 13 against 23, SL5 18
against 26). On the rate-1/4 protograph code alone the layered decoder gains nothing (-5.09 against -5.10; today's code
gains 0.17 dB from it).

**Links** (the deterministic simulator, `tools/detlink.py`: the same seed and binary give the same link, so a code
that changes no decode reads exactly 0; 16 paired seeds, 60,000 characters or 200 s, the same channels as above;
`PROTO=7` = all three codes):

| 16 paired seeds | base, chars/min | `PROTO=7` | `LONGCW=1` | both |
|---|---|---|---|---|
| clean 14 | 40,942 | 0.0 % | 0.0 % | 0.0 % |
| clean 25 | 73,675 | 0.0 % | +0.1 % (5 / 6) | +0.1 % (5 / 6) |
| residential 25 | 28,863 | -0.2 % +- 2.7 (6 / 9) | +4.9 % +- 2.3 (10 / 6) | +2.4 % +- 2.4 (9 / 7) |
| noisy urban 25 | 10,254 | -1.3 % +- 6.1 (7 / 9) | -1.1 % +- 4.8 (9 / 7) | +3.0 % +- 4.3 (10 / 5) |
| NVIS 10 | 4,430 | +0.4 % +- 6.8 (9 / 7) | +1.6 % +- 9.2 (7 / 9) | +15.1 % +- 11.0 (9 / 7) |
| NVIS 25 | 27,879 | +2.7 % +- 4.9 (8 / 8) | +6.3 % +- 4.5 (9 / 7) | +6.2 % +- 4.6 (10 / 6) |
| bench radio, 30 | 47,275 | +0.9 % +- 1.2 (3 / 4) | **+10.7 % +- 3.5 (11 / 5)** | **+13.1 % +- 3.4 (13 / 3)** |

(seeds better / worse). The clean channels run above every threshold, so nothing changes there. `PROTO` alone is
neutral on links: none of these channels holds a link on SL5 for long, and the CALL decoded the same. `LONGCW` wins
clearly on the bench radio model (whose links live on the K = 3-4 levels, where its gain is largest) and is ahead
or level everywhere else; nowhere is there a clear loss. On the faded channels 16 pairs cannot resolve a few tenths
of a dB even in deterministic mode (a changed decode still reshuffles the rest of the link).

CPU, the same links (both stations, a single-threaded build, one core each, build VM): wall seconds per second of
audio today 0.70, `PROTO=7` 0.75 (+7 %), `LONGCW=1` 0.95 (+35 %), both 0.97 (+38 %).

With `GQTOR_LDPC_LAYER=1` added to both (the same 16 seeds): clean 14 / 25 0.0 / +0.1 %, residential 25 +2.8 % +- 2.8
(9 / 7), noisy urban 25 +6.1 % +- 3.8 (12 / 3), NVIS 10 +19.7 % +- 7.9 (11 / 5), NVIS 25 +8.2 % +- 4.7 (10 / 6), bench
+13.7 % +- 3.1 (13 / 3): ahead on every faded channel, the best arm measured. The layered decoder's halved iteration
count buys less CPU on a link than it suggests: four links side by side on one machine (residential 25, one seed),
wall seconds per audio second today 0.57, `LONGCW` 0.76, both 0.86, both + `LDPC_LAYER` 0.82. Why the long codeword
costs a third more on a link while its code-alone decode time per bit is about the same was not traced (a failed or
retried decode runs every iteration over K times the bits).

**Since 2026-12-20 `GQTOR_PROTO=7` is the default**: block-level gains, link-neutral, less decoder CPU. This breaks
compatibility with 2.9.0 and older (the rate-1/4 code is the CALL's: a station with `GQTOR_PROTO` odd cannot call one
without); `GQTOR_PROTO=0` restores the old codes. `GQTOR_LONGCW` stays off: with `PROTO` it met the bar
(+13 % on the bench model, no clear loss), but cost ~35 % more link CPU; in deterministic links (2026-12-23, below)
it gives no robust gain.

### The M-FSK floor's turnaround: probes, looks and the opening burst (2026-12-20, simulator; three switches on)

A corpus of deterministic links (simulators.md, "Decoder A/B on recorded bursts") reported that floor links below
about -9 dB on a clean channel delivered almost nothing: 0 characters in 200 s at -11 and -14 dB, 360 in 600 s at
-12. Reproduced and traced (deterministic links, `wip/snr-results/floor-2026-12-20.md`):

- **Not a regression.** 2.7.1, 2.8.0, 2.9.0 (each with the det-mode commit applied), today's build and today's build
  with `GQTOR_PROTO=0` give byte-identical results: clean -11 dB with the default floor (`GQMIn` MF3) 470 characters a
  minute, all at MF3, and 300 characters in 76 s (the 2026-12-17 call-floor test: 8 of 8 within 120 s); clean -9 and
  -12 dB the same 470 (every MF3 block decodes, so the link is the same link). NVIS -6 and -8 dB deliver too (the
  table below).
- **Those links ran with `GQMIn 1`** (MF1 and MF2 offered), and three faults showed only there. The CALL then goes at
  MF1 (41 s to connect instead of 11), and the first ~100 bytes of a long paste are a deflate block header that
  prints nothing, which at MF2 (42 bytes a 50 s turn) is two minutes of nothing on the screen.

The faults:

1. **The probe one rung up was never decoded (`GQTOR_FSK_NEXT`).** A receiver tries at most 6 M-FSK candidates a look
   (`GQTOR_MFSK_MAXIDS`). With `GQMIn 1` there are five floor rungs and five short (ack) frames; the short frames of
   the rungs near ours came before the data rungs, so the rung above the peer's, where its controller probes, was not
   among the six. The MF3 probes of a link at MF2 all failed and the link stayed at MF2 (18 bit/s) where MF3 decodes
   every block. Now the data rungs next to the peer's come right after its own; with the default `GQMIn` the
   candidates are the same six as before, in another order.
2. **The look after a decoded floor block waited for the longest floor block (`GQTOR_FSK_RELOOK`).** At a floor rung
   the receiver looks once the audio past its last decode holds the longest block that may come (the MF1 block,
   26 s, whenever MF1 is offered) plus a quarter. After a decode at MF2 the rest of the burst is at MF2, but the next
   look still waited for 33 s of new audio, so the reply to a 30 s, three-block burst came 13-23 s after it ended.
   Now the look after a decoded data block waits for one more block of that rung plus a quarter; a slower block it
   cuts short is kept for the next look, as before. Replies came 2.7-3 s after the burst.
3. **The caller's first data keyed over the answerer's reply (`GQTOR_EARLY_FLOOR`).** Text typed after a direct
   call's empty opening burst goes 2.5 s after that burst, on the rule that the peer answers an empty burst only when
   it has data. The answerer of a direct call always answers the first burst, and at the floor its answer comes a
   look later (2.2 s at MF3, 4.2 s at MF2 with `GQMIn 1`) where carrier sense cannot hear it. At MF2 the caller's
   30 s data burst went out over the answerer's 6 s ack and the answerer lost it (~55 s lost per link). Now, at a
   floor rung before the peer has heard us, that text waits for the peer's short frame plus an eighth of the longest
   floor block. A quarter block plus 3 s (the reply timer's allowance) cost 4.6 s at MF3 for nothing.

Deterministic links, 60,000 characters of GPL-3 offered, characters a minute over 300 s, the same 12 seeds both
arms (today's build against the three switches on):

| channel | `GQMIn` | n | before | after | difference (± s.e.) | links better / worse / same |
|---|---|---|---|---|---|---|
| clean -12 dB | 1 | 12 | 1 | 340 | +339 ± 1 | 12 / 0 / 0 |
| clean -14 dB | 1 | 12 | 0 | 0 | 0 | 0 / 0 / 12 |
| NVIS -6 dB | 1 | 12 | 206 | 269 | +63 ± 26 | 8 / 3 / 1 |
| clean -14 dB | 3 (default) | 12 | 0 | 0 | 0 | 0 / 0 / 12 |
| NVIS -6 dB | 3 (default) | 12 | 389 | 407 | +18 ± 52 | 7 / 5 / 0 |
| NVIS -8 dB | 3 (default) | 12 | 222 | 267 | +45 ± 34 | 9 / 3 / 0 |

At clean -14 dB neither MF3 nor (in 300 s, with a 41 s MF1 call and the deflate header) MF1/MF2 delivers a
character; links up 12 of 12 in every row, both arms.

The non-floor channels are unchanged link for link (the switches act only at floor rungs): clean 25 dB, NVIS 10 dB
and NVIS 25 dB, 8 seeds each, 200 s, every link the same characters before and after. Clean-channel seeds at the
floor are nearly one link (every block decodes, so the noise seed changes nothing); the fading channels carry the
statistics.

With the default `GQMIn` (MF3) only `GQTOR_EARLY_FLOOR` changes a link: `GQTOR_FSK_RELOOK` has nothing to shorten
(the longest candidate is the MF3 block) and `GQTOR_FSK_NEXT` reorders the same six candidates (an NVIS -6 dB link,
each switch off in turn: the same characters with either of the two off). On the fading floor channels the opening
burst's new timing moves every later burst against the fades, so a single link can lose (NVIS -6 dB seed 9200:
452 to 344), which is why the table counts links better and worse. Each switch `=0` restores the old behaviour.

Seen, not changed: at MF3 with three-block bursts, a middle block lost to a fade ends the receiver's hold (the look
over that block slot found nothing), so it acks into the sender's third block; the sender loses the ack and resends
(NVIS -6 dB, seed 9200 at 215 s). Below 0 dB the receiver cannot tell a fade from the burst's end.

### Four receiver switches on by default (2026-12-20, corpus replay on the new codes)

A decoder A/B on recorded link bursts ([the simulators](simulators.md), "Decoder A/B on recorded bursts") on a
fresh corpus recorded with the defaults of the day (`GQTOR_PROTO=7`): 184 deterministic links, 25,735 link decodes
(clean 14/25 dB, residential 25, noisy urban 25 with 30 links, NVIS 10/25, the bench radio model at 30 dB, each at
−2/0/+2 dB; clean capped at each level SL5-SL14 around its threshold, SL12-SL14 long; residential and NVIS capped at
SL6-SL8). Every replay at the defaults matched the stations' own decodes (0 mismatches). Blocks decoded against the
defaults, all data levels of a channel together, bursts better/worse, sign test (≈ dB from the +0.3 dB re-run of the
same corpus; noisy urban has no usable dB scale, its +0.3 dB re-run moved bursts both ways, 27/24):

| switch | bench model | clean | NVIS | residential | noisy urban |
|---|---|---|---|---|---|
| `GQTOR_DDIMP=2` | +8, 7/0 | +3, 3/0 | **+151, 96/0** (≈+1.6 dB) | **+11, 9/0** (≈+0.3) | **+115, 57/0** |
| `GQTOR_LDPC_LAYER=1` | +7, 7/0 | **+70, 33/2** (≈+0.1) | **+19, 18/0** (≈+0.2) | +5, 5/0 | **+27, 20/0** |
| `GQTOR_ARC_WIN=2` | +7, 3/1 | +6, 5/1 | 0 | 0 | 0 |
| `GQTOR_DDROW=1` | **+26, 26/0** (≈+0.9) | 0 | 0 | 0 | 0 |
| the four, `GQTOR_DDIMP_GATE` 0.35 | **+44, 33/0** | **+97, 38/3** | **+224, 126/0** (≈+2.3) | **+17, 13/0** | **+134, 67/0** |
| `DDIMP` + `LDPC_LAYER`, gate 0.30 | +14, 12/0 | +78, 35/2 | +218, 123/0 | +17, 13/0 | +134, 67/0 |

Bold: sign test p < 0.01. No arm lost on any channel (the clean "worse" bursts are 1-2 blocks each, at SL11/SL12).
`ARC_WIN=2` alone is not significant here; on the corpus of the old codes it gained on SL13/SL14 (+29 blocks,
15/2, p 0.002) and lost nowhere, so it is adopted on both corpora together.

**The layered decoder and `GQTOR_DDIMP` interact.** `DDIMP` re-decodes a failed block whose worst codeword has fewer
than `GQTOR_DDIMP_GATE` (0.35) of its checks failed. A failed layered decode ends with far fewer failed checks than
a failed flooding decode, so at 0.35 many more blocks qualified: more gain on NVIS (+224 against +151 + 19), and
decode time +33-39 % on the corpus against +6-16 % for `DDIMP` alone and +2-5 % for the layered decoder alone. At
0.30 the gain stays (NVIS +218 against +222 for the same pair at 0.35; noisy urban and residential equal) and decode
time is +12-13 %; at 0.25 it costs nothing (decode time −2 to +1 %) but NVIS falls back to +159, `DDIMP` alone. The
default gate is now 0.30 with the layered decoder, 0.35 with flooding (`GQTOR_LDPC_LAYER=0`).

**Defaults since 2026-12-20:** `GQTOR_DDIMP=2`, `GQTOR_LDPC_LAYER=1`, `GQTOR_ARC_WIN=2` (the SL11 fix of `-1`
everywhere), `GQTOR_DDROW=1`, `GQTOR_DDIMP_GATE` 0.30 with the layered decoder. Each switch's `=0` (and
`GQTOR_ARC_WIN=-1`) gives the old behaviour. Receiver only: no compatibility change.

CPU: decode time, the whole corpus, `SIGNUM_COMPUTE_THREADS=0`: +12-13 % on both halves of the corpus (one heavy on
static, one not). Nine links replayed single-threaded on one core each (user CPU, 3 repeats, ±0.5 %): +19-24 %
(static-heavy links weigh more in that sample); the layered decoder alone −7 %, `DDROW` alone −11 %.

Whole links (deterministic simulator, the corpus's G1 seeds plus four more a channel, the defaults against the
old, 16 pairs a channel, 30 on noisy urban; chars/min, mean of the per-link change ± se, links better/worse/same):

| channel | old | new | change |
|---|---|---|---|
| bench radio model 28-32 dB | 47,151 | 54,388 | **+15.6 % ± 2.3 (15/0/1)** |
| bench radio model 25 dB (where `DDROW` lost on 2026-12-15) | 40,058 | 39,694 | −0.7 % ± 1.5 (4/5/7) |
| clean 12-16 dB | 41,181 | 41,379 | +0.4 % ± 0.6 (2/1/13) |
| clean 23-27 dB | 74,708 | 75,364 | +1.2 % ± 1.1 (2/1/13) |
| NVIS 8-12 dB | 4,117 | 4,558 | +16 % ± 13 (6/4/6) |
| NVIS 23-27 dB | 25,437 | 27,590 | **+9.3 % ± 4.8 (12/4/0)** |
| residential 23-27 dB | 26,124 | 25,837 | −1.2 % ± 2.6 (4/2/10) |
| noisy urban 23-27 dB | 9,430 | 9,752 | +5.0 % ± 3.4 (11/10/9) |

No connection failed in either arm; one link of the new arm stopped at start-up once ("station gone" after 5.7 s)
and ran normally when repeated. With the gate at 0.35 the same links read residential +2.4 % ± 1.1, NVIS 25 +12 %,
noisy urban +7.5 %: the 0.30 links differ from those on 3 residential, 8 NVIS 25, 1 NVIS 10 and 4 noisy urban links only, all
within the reshuffle a changed decode brings (the replay shows the same blocks).

The defaults as built, replayed: bench model +44 (33/0), clean +98 (39/3), NVIS +196 (120/0), residential +23
(12/0), noisy urban +130 (64/0). On NVIS that is 22 blocks under the same set without `DDROW` (+218): with the gate
at 0.30 `DDROW` changes which blocks `DDIMP` re-decodes there (6 bursts better, 11 worse, p 0.33; at 0.35 the same
pair differed by +2). Not significant and `DDROW` alone changes no NVIS block; it stays on for the bench model's
gain, and the interaction is open.

**`GQTOR_CLIP_LO=4.5` stays off.** On the replay (transmit side, `--resynth`) it gains on the BPSK/QPSK rungs where
static is heavy (NVIS SL6 8/0, SL7 23/7, noisy urban SL7 19/4) but moves noisy urban both ways (44 better, 18
worse); on whole links, against the new defaults, NVIS 10 dB +12 % ± 7 and residential +4.2 % ± 1.9, but the bench
model −2.1 % ± 1.1 (0 better, 3 worse) and noisy urban +1 % ± 5 (15/14). Mixed, and the rung choice tables were
measured at 3.5 dB. Since 2026-12-20 the switch no longer clips the ACK (BPSK, rate 1/6), which lost blocks on
every channel at 4.5 (0 better, 12 worse bursts over two corpora).

Details: `wip/snr-results/replay2-2026-12-20.md`.

### Noiseless channels: carrier sense and the floor (2026-12-20; `GQTOR_NOISELESS` on)

Two stations joined by snd-aloop on one laptop (2.9.0, file sync, 17 KB) spent most of the link at SL5 and SL6:
the peer's bursts decoded at 38-71 dB and the advice was rung 14, yet the controller saw a reply loss of 0.6-0.7,
stepped down, and the watchdog reset the link to the M-FSK floor 18 and 27 times. Reproduced on minime's
snd-aloop (`wip/loopback-sl5/report.md`). **The cause was carrier sense on a channel with no noise [measured].**
Recordings of both stations (`SIGNUM_REC_AUDIO`) showed 40 % of the bursts keyed while the other station was
still sending (19 of 50 and 18 of 53 in one link), including runs of collisions in lock step; one-way text on the
same loopback ran at SL14 throughout, because there every reply is a short ack that fits the reply timer.

Between the peer's bursts a loopback delivers exact zeros. Two things then went wrong:

1. **The band floor climbed to the peer's burst level.** The floor reads leave out 12.5 ms chunks with exact zeros
   (they are taken as our own muted receiver). On a noiseless channel those are all the quiet chunks, so whatever
   set the floor non-zero (a reply that began inside the per-turn read, the seed from P3 gaps, carrier sense's
   12 s re-read) read only signal, and the floor became the burst (logged floors 5-21 M against bursts of 5-55 M).
   Against that floor a burst is "quiet" at 1.5x.
2. **With the floor at 0, carrier sense fell back to its older test, which seeds its own floor at its first call.**
   On digital silence that seed is 0 and resets at every silence; the next call, inside the peer's burst, seeded
   at the burst and read it quiet ("held 2 s ... 8 of 8 defers the decode alone" in the owner's log: the channel
   test said quiet throughout a busy channel).

A data burst longer than the reply timer (file sync: both stations send data) then keys over the peer's. The
collisions cost whole bursts, the controller reads them as channel loss and steps down, and the watchdog's resets
put the link at the floor, where 27 s M-FSK bursts outlast carrier sense's 10 s budget (the "held 10 s" lines).

Now a station that hears 0.1 s of exact zeros, unmuted, at least 0.3 s after its own transmission and after it has
heard non-zero audio, treats the channel as noiseless for 30 s: the band floor is held at 0 and carrier sense is
busy when the median 12 ms chunk of the last 0.1 s is over 150 rms (the old test's absolute gate). It is logged
("digital silence between the peer's bursts: a noiseless channel"). A radio's receiver never gives 0.1 s of exact
zeros. Zeros before any audio do not count (a simulator is silent until the first burst in each direction); a
per-turn floor read with no exact zero ends the state; a capture stall's zero fill is undone by
`note_audio_slip()`. `GQTOR_NOISELESS=0` restores the old behaviour.

Loopback file sync on minime's snd-aloop (17 KB A to B, 2 KB B to A, both stations on one machine, 3 links idle
and 3 with three busy loops at nice 10, the arms alternated; "collided" from the recordings: bursts during
which the other station keyed):

| build | load | seconds to finish (each link) | bursts collided | A's air time at SL13-14 |
|---|---|---|---|---|
| 2.9.0 | idle | 233, 226, 283 | 41-46 of 101-119 | 19-25 % |
| 2.9.0 + this | idle | 35.8, 35.8, 35.8 | 0 of 21 | 91 % |
| 2.9.0 | loaded | 243, 247, 251 | 35-51 of 96-108 | 28-47 % |
| 2.9.0 + this | loaded | 35.5, 37.2, 35.7 | 0 of 21-23 | 91 % |
| today's build | idle | 173, 287, 146 | 21-57 of 67-93 | 40-59 % |
| today's build + this | idle | 43.2, 43.0, 42.9 | 1 of 25 | 91 % |
| today's build | loaded | 174, 186, 141 | 29-34 of 60-79 | 42-54 % |
| today's build + this | loaded | 43.1, 43.2, 43.2 | 0-1 of 25-26 | 91 % |

One watchdog reset in all of them (today's build, before). One-way typed text (17,000 characters) took 20 s on today's build with or without this,
at SL14: that case was never broken. The one collided burst left with the fix comes at a 93-125 ms capture
stall that every link of today's build has 27 s in, when the first sync frames arrive (below).

Deterministic links (`tools/detlink.py`, 60,000 characters of GPL-3, 200 s, `GQTOR_RETX_JITTER=0`, decodes seen
after 250 ms; "two-way" = B types 4,000 characters too), characters a minute, today's build before and after:

| channel | seeds | before | after | links identical |
|---|---|---|---|---|
| noiseless, one-way | 2 | 136,882 | 136,882 | 2 of 2 |
| noiseless, two-way | 2 | 14,984 (49,947 of 60,000 delivered) | 105,882 | 0 of 2 |
| clean 25 dB, two-way | 4 | 60,991 | 60,991 | 4 of 4 |
| NVIS 25 dB, two-way | 3 | 26,531 | 26,531 | 3 of 3 |
| residential 25 dB | 2 | 27,204 | 27,204 | 2 of 2 |
| clean 14 dB | 4 | 41,276 | 41,276 | 4 of 4 |
| NVIS 10 dB | 1 | 4,552 | 4,552 | 1 of 1 |
| clean -11 dB (M-FSK floor) | 3 | 470 | 470 | 3 of 3 |

"Identical" = the same characters in the same seconds. The noiseless two-way link before the fix collided,
stepped down from rung 13 (reply loss 0.44) and never finished.

**Seen, not changed: the file-sync session runs on the audio loop's thread.** `Frontend::pump()` calls the
sync session every 2.5 ms period from the audio loop, and the session's file work runs there: the scan,
hashing, compression, and file writes with fsync. A loopback link stalls the capture 93-125 ms each time the
first sync frames arrive. The owner's logs show 456 ms (A) and five stalls of 113-206 ms (B), each right after
a sync manifest arrived. A capture stall feeds zeros, so the burst being received then is lost. The session
belongs on a thread of its own.

Not changed: carrier sense's fallback test (floor 0, seed at the first call) is still used on a noisy channel
before the first per-turn floor read; the 10 s defer budget is shorter than an M-FSK floor burst.

### The common-phase slope under flutter (2026-12-23, simulator, deterministic links)

- **`GQTOR_CPE_C`** (0.7 by default since 2026-12-23; `=0` always take the slope out, as before). The common-phase
  slope is taken out only when the pilot gaps agree (|sum of the per-gap sums| / the sum of their sizes at least
  0.7). Under fast flutter each gap turns its own way and the "slope" turned the rows by the fade. Deterministic
  links, 16 seeds each: polar flutter 12 / 18 / 25 dB +2.8 / +5.4 / +5.2 % (25 seeds better, 13 worse); every other
  channel (clean, bench radios, residential, NVIS; 104 links) the same link byte for byte; recorded-burst replay
  +14 flutter blocks (7 bursts better, 0 worse). Receive side only. Re-measured the same day on today's code:
  `GQTOR_CPE_LS` (the fit itself) gains on residential 8 dB (+31 % links, all 8 seeds), NVIS 10/15 dB and
  residential 22 dB and loses nowhere on links; the 2.8.0 NVIS loss was real-time spread. Measured and not adopted
  (switches kept, off): `GQTOR_CPE_C=0.95` (NVIS 6 dB -11 %, 1/4), `GQTOR_CPE_LS_MAXB=2` (the fit on BPSK/QPSK rungs
  only: flutter a little better, residential 22 dB -2.1 %, 0/3), `GQTOR_CPE_LS_RHO=0.8` (residential SL6 -7 blocks,
  0/7), `GQTOR_CPE_FB=2` (a failed block decoded again without the slope: +13 flutter blocks for +17 % decode CPU;
  on by default since the same day, gated by the CPU health: see "CPU for the Raspberry Pi 4" below).

### The M-FSK floor, round two, and the long codewords' CPU (2026-12-23, simulator, deterministic links)

Deterministic 300 s links, paired seeds, collisions counted from the simulator's log.

- **A fade inside the sender's burst no longer makes the receiver talk over it** (`GQTOR_MF_FADE_HOLD`, default
  on; 0 restores the old behaviour). The receiver knows where the burst began (from the stream offset of the first
  block it decoded) and waits out all 3 block slots before it replies; the sender's reply wait grows to match.
  Before, an empty middle slot looked like the end of the burst, and the reply keyed on top of the sender's next
  block. Over 26 paired links (NVIS -6/-8 dB, polar flutter -4, residential -6) collisions went from 18 to 0; NVIS
  -6 dB 338 → 441 characters a minute (5 better, 3 the same, none worse). The OFDM rungs carry a blocks-remaining
  count in every block and are not affected (read in the code, not run).
- **The first characters of a paste print sooner** (`GQTOR_DEFL_FIXED`, default 200, 0 off): the first 200
  characters of each text record go in a fixed-code deflate block, so the receiver prints them at once instead of
  after the dynamic block's code tables (about 70 bytes: 9 s sooner at MF3, 40 s at MF2; 6 of 6 pairs). About 0.1 %
  more on the wire, throughput unchanged; sender only, every receiver reads it.
- **Not adopted:** a corrected M-FSK S/N table (`GQTOR_FSK_NEED`): the old table is 2.1-2.6 dB high on single
  white-noise blocks, but that surplus works as fading margin; correcting it won at clean -11 dB and lost at clean -12,
  NVIS -6 and polar flutter -4, and killed two NVIS links. An earlier decode of the peer's short frame after our own
  burst (`GQTOR_FSK_EARLY`): mixed (+115 characters a minute on NVIS -6, -57 and -36 on clean -11/-12).
- **The MF1 CALL's 41.7 s** is two 18.3 s frames plus one listener look: shortening it needs an on-air protocol
  change (not done).
- **Long codewords (`GQTOR_LONGCW`, still off).** Worth +0.3-0.55 dB at the block level, but no robust link gain
  (8-16 paired seeds: clean 0 %, bench +3.7 %, residential +5.7 %, polar flutter -0.3 %, NVIS -6 to -7 %; none
  beyond 2 standard errors; untested guess for NVIS: one codeword per block makes each block all-or-nothing). Most
  of its CPU cost had two causes, both fixed: the pilot-coherence gate that skips hopeless decodes never fired with
  long codewords (a bug: every candidate rung got a full decode, 2.4x the LDPC work), and every code was built
  twice when two threads needed it (`GQTOR_CODE_WAIT`, on: each code built once). Under `GQTOR_FASTDSP` the GF(2)
  encoder and its construction work on 64-bit words: identical codes, built in two-thirds of the time, encoding
  about 90x faster. `GQTOR_LCW_SPLIT=1` (off) makes the receiver's "came near" gates read the worst of the K check
  groups instead of the long codeword's average: links unchanged, up to 19 % less LDPC work, for use with LONGCW.

### CPU for the Raspberry Pi 4 (2026-12-23, corpus replay, deterministic links, Pi 4)

Measured by replaying 26 recorded deterministic links (52 stations, 5,831 looks) on the build VM and on a Pi 4,
one core each; the per-rung table is in [performance](performance.md), "GQTor on a Raspberry Pi 4". Where the time
went on the Pi before (perf): an M-FSK floor receiver spent 26 % in the GF(16) decoder, 24 % in the acquisition
spectrogram's FFT and 10 % in the timing sums; a heavy-static OFDM receiver 23 % in the LDPC decoder, 16 % in the
GF(16) decoder (the floor's acquisition runs in every look) and 9 % in libm's sincos (the carrier tables).

Bit-identical speedups (every look the same on x86-64; `=0` restores the old code):

- `GQTOR_FFT_PAD`: the spectrogram's 4N-point FFT of N samples no longer transforms the 3N zeros (the first two
  butterfly stages are done on the one value per group, with the same arithmetic) and reads each stage's twiddles
  contiguously. VM: all stations -21.8 %, floor stations -19 to -35 %.
- `GQTOR_MFSK_FAST`: the slot energies four slots at a time, the timing sums with each tone's phasor sequence made
  once and four tones side by side. MF2 receiver -18 %.
- `GQTOR_NB_FAST`: the GF(16) decoder's check and variable updates from running prefix products, GF(16) products
  from a table. MF2 receiver -9 %.
- `GQTOR_TABCACHE`: the OFDM carrier tables kept between decodes (at most about 48 MB, shared by the decoding
  threads). Pi: OFDM receivers -8 to -31 %. VM: NVIS receiver -13 %, clean sender -17 %.
- `GQTOR_CPE_FB_SKIP`: no near-miss second decode of a block whose first decode took no slope out (it would decode
  the same).

Decode gain, CPU-gated: `GQTOR_CPE_FB=2` on (deterministic links: polar flutter 18 / 25 dB +6.1 / +2.1 %,
residential 14 +2.1 %, clean 12 and NVIS 10 identical; +10-18 % decode CPU). The CPU-lean state (the station's CPU
health not OK, `Phy::cpu_lean`, now `lean_now()` in `ldpc.hpp`) leaves it out, and caps the M-FSK floor's GF(16)
decoder at `GQTOR_LEAN_NBIT` (40) iterations instead of 100: successful decodes converge within 6 iterations above
the threshold and 97.5 % within 40 near it, while the failed ones (mostly candidate starts holding noise) ran all
100. Lean, same blocks: MF3 white noise 50/156/198 -> 47/153/196 of 200, NVIS 16/61 -> 14/56 of 150 (about 0.02 dB
on white noise, up to ~0.15 dB on fading, only on a computer already short of CPU).

Pi 4 totals (one core, all 52 stations): -16 % before `GQTOR_CPE_FB=2`; idle listener, two stations on noisy
urban static, 273 / 216 -> 188 / 171 % of a core. arm64 builds now default to -O3 (about -5 % more on the Pi).
Measured and left: an LDPC iteration cap for lean mode (not tried: the binary LDPC give-up rules cost decode before,
longcw-cpu 2026-12-22), the static suppressor's per-sample exponentials and the least-squares row solves (no exact
saving found), float instead of double (not bit-identical; not measured).

### The channel estimate fitted to the block, decisions as pilots, non-uniform QAM (2026-12-23/24, simulator)

Since 2026-12-24 `GQTOR_CE2=1` and `GQTOR_CE2_SNR` are on by default (the owner's decision: the measured gains
below, no robust loss on any channel); `GQTOR_NUC` and `GQTOR_XRUNGS` stay off (no link gain). Set a switch to `0`
for the old receiver. `GQTOR_TCE=2` was on for part of that day and is off again: no gain on links, and on a clean
channel the time it spends on windows that hold no block delayed a QRT's acknowledgement past the sender's wait
(the QRT test then needed two tries; with it off, one).

Simulator only; nothing here has been on the air. Blocks are single blocks with the true timing given unless
"link" is said; S/N is dB below the transmit peak in 3 kHz.

**What was wrong.** Given the true channel, a block decoded 1-1.5 dB lower than with the receiver's own estimate
on CCIR poor at SL7-SL10, 3 dB lower at SL5, and 0.7-1 dB lower on CCIR moderate; the noise estimate was not the
problem. The estimate (`ce_lmmse`) reads how fast the channel changes from how alike neighbouring pilot rows are,
corrected for noise; near a rung's threshold that correction is the difference of two noisy numbers, the reading
was 1.0000 ("steady") on 16 of 16 SL5 blocks on CCIR poor at 1 dB, and the estimate then averaged every pilot row
of a block the channel moved through.

**`GQTOR_CE2=1` (default since 2026-12-24): the model fitted by maximum likelihood (`Phy::ce_ml`).** The pilot cells are taken
as channel plus noise, the channel's correlation a product of one in frequency (a uniform delay window: 7 widths,
5 centres) and one in time (two families: Gaussian, coherence 0.99999 to 0.45 a pilot spacing apart, and a flat
Doppler spectrum 0.35 to 5.6 Hz wide, after the robust estimator of Li, Cimini and Sollenberger, 1998). In the
eigenvectors of the two correlations the cells are independent, so each candidate's likelihood is one pass over
the pilots and the Wiener estimate is a per-cell shrink. It no longer hands fast fades to the straight line
between two pilots (`GQTOR_CE2_RMIN`, default 0). `GQTOR_CE2_TM` picks the families (3 = both).

| blocks decoded, of 200 (flutter: of 150), old -> new | |
|---|---|
| SL5 CCIR poor at -2 / 0 / 2 / 4 dB | 3 / 21 / 96 / 175 -> 32 / 101 / 179 / 199 (~2.3 dB) |
| SL7 CCIR poor at 4 / 6 / 8 / 10 | 15 / 54 / 111 / 173 -> 38 / 100 / 160 / 189 (~1.3 dB) |
| SL10 CCIR poor at 22 / 24 / 26 / 28 | 34 / 74 / 109 / 142 -> 47 / 92 / 128 / 164 (~1 dB) |
| SL7 CCIR moderate at 4 / 6 / 8 / 10 | 40 / 94 / 128 / 177 -> 59 / 112 / 149 / 187 (~0.7 dB) |
| SL7 CCIR good at 4 / 6 / 8 / 10 | 65 / 109 / 150 / 175 -> 64 / 111 / 151 / 180 |
| SL7 white noise at 3 / 4 | 57 / 185 -> 68 / 185 |
| SL14 white noise at 30 / 31 | 76 / 166 -> 98 / 180 (~0.2 dB) |
| SL7 polar flutter at 8 / 12 / 16 | 0 / 66 / 138 -> 71 / 149 / 150 |
| SL8 polar flutter at 18 / 22 / 26 | 9 / 43 / 67 -> 115 / 136 / 142 |

**The flutter figures flatter the estimator.** The simulator's fader is a sum of sinusoids inside +-5 Hz, which a
flat-Doppler model fits exactly and the pilot rows (11.4 a second) can just sample. With the same harness and a
Gaussian Doppler spectrum of the same RMS width (nearer a real ionosphere; part of the fade is then faster than
the pilots) the flutter gain is ~1.5 dB (SL7 at 12 / 16 dB: 47 / 97 -> 80 / 111 of 150; SL8 at 22: 24 -> 37), while
the CCIR poor and moderate gains are the same size as above. Nothing was worse with either spectrum.

Links (deterministic, 8 paired seeds a case, 60,000 characters or 200 s): polar flutter 25 dB +34 % and 18 dB
+28 % (8 of 8 seeds each), noisy urban 12 dB +21 %, residential 12 +8 %, NVIS 15 +7 %, quiet rural 8 +4 %, noisy
urban 20 +3 %, residential 18 +2 %, clean 8 +1.5 %, quiet rural 15 +0.6 %, clean 25 -4.7 %; the ten everyday cases
together +3.4 % (41 seeds better, 19 worse, 20 identical). Only the flutter cases are beyond doubt one by one. The
clean 25 dB loss is two seeds of eight, and the logs show why: the new estimate decodes more of a burst at a
marginal 64-QAM rung, the sender stays there a burst longer, that burst fails and the advice drops two rungs for
the rest of a 47 s link. With no switch set the links are byte for byte those of the previous build. Fourteen fresh
seeds a case: noisy urban 12 dB +40 % (11 better, 3 worse), residential 12 +7 %, residential 15 and quiet rural
10 +0.7 %; the four together +6.0 % (31 better, 11 worse, 14 identical).

CPU: +0.1-0.2 ms on a decoded SL14 block (1.2 -> 1.3 ms on the build desktop); a block near threshold on a fade
decodes sooner (SL5 CCIR poor at 2 dB: 12.1 -> 8.4 ms), because the retries with the other estimates are needed
less. With it on, those retries (the two-pilot interpolation, the block average) changed at most 2 blocks of
160-200 on white noise, CCIR poor, the simulator's flutter, residential and noisy urban, and still won blocks
under NVIS static (SL8 at 15 dB: 70 of 160 with, 60 without) and on the Gaussian-spectrum flutter (SL7 at 16 /
20 dB: 111 / 118 of 150 with, 106 / 108 without). Without them a failed block costs about half (SL7 white noise
at 2 dB: 16.0 -> 7.8 ms). Nothing switched: where they are skipped needs choosing first.

**`GQTOR_TCE=N` (default 0): decisions as pilots.** A block every attempt failed, but whose failed decode came
near (`GQTOR_TCE_GATE`, the codewords' mean share of failed checks at most 0.4), is estimated again from every
row: the failed decode's decisions are mapped back to symbols and each data row becomes a row of channel
observations, 12.5 ms apart instead of a pilot spacing; `ce_ml` fits and filters over all of them (wrong decisions
read as noise, which the fit measures), and the block is decoded again, up to N rounds. With `GQTOR_CE2=1` in
both arms, N = 0 -> 2: SL7 CCIR poor at 4 / 6 / 8 dB 38 / 100 / 160 -> 42 / 107 / 169; SL9 CCIR poor at 18 / 20
90 / 129 -> 102 / 136; SL9 white noise at 14 / 15 16 / 140 -> 21 / 153; SL14 white noise at 30 98 -> 109; and on the
Gaussian-spectrum flutter, where pilots alone cannot follow, SL7 at 12 / 16 dB 80 / 111 -> 134 / 145 of 150 and SL8
at 22 dB 37 -> 83 (four rounds: 112). A near-miss block costs 2-3 times its decode time; it is left out while the
CPU health is not OK. **At link level it is not shown**: over the same ten cases +3.3 % against +3.4 % without it
(better on noisy urban 12 and residential 12, worse on NVIS 15 and quiet rural 8, all inside the seed spread);
with 14 seeds on four cases +1.5 % (17 better, 12 worse, 27 identical).

**`GQTOR_CE2_SKIP` (default 1 since 2026-12-24): the retry the fitted estimate made useless.** A block that fails
its first decode was decoded again through the straight line between two pilots. With the fitted estimate that
second decode almost never wins and costs about half a failed block's time, so it is now tried only where it
still does: when the burst's impulse suppressor found static, or when the pilots' coherence a spacing apart is
under 0.8 (`GQTOR_CE2_SKIP_R`; failed blocks on CCIR poor read 0.90-0.95, on polar flutter 0.05-0.45). Blocks
decoded, off -> on: SL7 CCIR poor at 4 / 6 / 8 dB 38 / 100 / 160 of 200 both, 27.6 / 19.1 / 14.1 -> 18.0 / 13.3 / 6.5 ms
a block; SL5 CCIR poor at -2 / 0 / 2 dB 33 / 103 / 179 -> 33 / 105 / 180, 29.7 / 25.7 / 15.9 -> 14.6 / 12.2 / 9.1 ms; SL5
white noise 23 / 104 / 189 -> 24 / 107 / 189; flutter, NVIS, noisy urban, residential, urban crashes: the same
counts (times taken on a loaded machine). Links, 54 paired (five plain presets and four behind the radio model,
6 seeds each): 53 identical, one better. `GQTOR_CE2_SKIP=0`: always tried.

**`GQTOR_CE2_SNR=1` (default 0): the S/N a fast fade reports.** A decoded block reports its S/N measured through
the two-pilot interpolation (the receiver the advice tables were calibrated with). On polar flutter that read
2.7 / 5.0 / 5.8 dB at 12 / 20 / 28 dB PEP, and the rung advice works from it. With the switch, a block decoded
through `ce_ml` whose fitted coherence is under 0.8 (`GQTOR_CE2_SNR_R`) reports through that estimate, less 1.8 dB
(`GQTOR_CE2_SNR_OFF`: what the two readings differ by on white noise): 5.8 / 11.9 / 15.6 dB. Slower channels report
as before. Links, polar flutter 12 dB: +10.7 % over the default against +3.5 % without the switch; 18 dB +35 %
against +30 %.

**`GQTOR_NUC=1` (default 0; BOTH stations): non-uniform 64- and 256-QAM.** The eight or sixteen levels of each
axis are spaced unevenly, a set per rung, chosen to maximise what the max-log soft bits carry at that rung's
working S/N (the idea is the non-uniform constellations of DVB-NGH and ATSC 3.0; the levels are from our own
optimiser). Same mean power, same Gray labels. White noise, blocks of 300, uniform -> non-uniform: SL10 at 21 /
21.5 dB 144 / 200 -> 179 / 228 (~0.25 dB); SL12 at 24.5 / 25 115 / 182 -> 138 / 205 (~0.2); SL13 at 28 / 28.5 159 / 214
-> 224 / 255 (~0.5); SL14 at 29.5 / 30 51 / 121 -> 99 / 164 (~0.3), the peak-to-average included. It changes the
waveform, so it needs a capability bit before it can be on. **In links it is not a gain**: clean 23 / 26 / 30 /
31 dB, 6 paired seeds each, 400,000 characters or 200 s: -3.1 / -10.8 / -6.2 / +4.4 %, 10 seeds better and 13
worse, none significant. The reported S/N reads ~0.3 dB lower with these levels while the blocks decode ~0.3 dB
better, so the rung advice, calibrated on uniform levels, moves against the gain (the probable cause; not
isolated). The advice table's 64/256-QAM rows would have to be read again with it on.

**`GQTOR_XRUNGS` (default 0): rungs in the ladder's holes.** 16-QAM rate 2/3 (between SL8 and SL9, 90 % of blocks
at 13.9 dB on white noise) and 16-QAM rate 0.85 (between SL9 and SL10, 17.5 dB) each lead the ladder only in a
1.6-4 dB window on a steady channel (+36 % and +11 % there) and nowhere on fading, where a rung's waterfall is
10 dB wide and the neighbours overlap; an 8-QAM rate 1/2 rung never led. Block level only; the link path
(ladder mask, advice) is untested.

### The transmit level of a burst (2026-12-24; `GQTOR_TXLVL`, on)

A transmitter is limited by its peak power, so a burst is scaled until its peak sits at the transmitter's peak,
and what the receiver gets is the burst's average power. Since 2026-12-06 the scale is taken from the 99.9th
percentile of the burst's samples (the few above are limited, as a rig's ALC would), so that one sample does not
set the level of a whole burst. On 2026-12-07 the chirp in front of the burst was raised to the frame's single
highest sample, to be found deeper in the noise. The chirp is 1 to 2 % of a burst: it then *was* the 99.9th
percentile, and that one sample set the level again. Nobody noticed, because every burst still decoded on
average; what it cost was a spread:

| data power under the peak, 20 bursts of 10 blocks | before: mean (weakest burst) | `GQTOR_TXLVL`: mean (weakest burst) |
|---|---|---|
| SL5, SL6 | 7.3 dB (10.2) | 6.4 dB (6.7) |
| SL7, SL7b | 5.8 dB (7.1) | 5.8 dB (6.0) |
| SL8, SL9 (peaks already flat) | 7.9 dB (8.1) | the same |
| SL10 to SL14 | 12.1 to 12.5 dB (13.2 to 14.2) | 11.0 dB (11.4) |

So the fast rungs sent 1.1 to 1.5 dB less than they could on average and up to 3 dB less in an unlucky burst, and
a link at a rung that the average holds lost most of the blocks of the weak bursts: on a clean 26 dB channel with
every burst at SL11, the receiver's S/N was 15.6 to 16.9 dB from burst to burst and 4 bursts of 18 lost blocks;
with the level steady it is 17.4 to 18.0 dB and none does (100,539 to 117,954 characters a minute in that 90 s
link). The needs of SL10 to SL14 in the advice table were measured on 2026-12-06 with the steady level, so they
are right again.

The chirp now goes at the level the scale uses (the frame's 99.9th percentile over 0.9) and the frame's few
samples above it (0.02 to 0.03 %) are limited to it. The chirp is sent at the transmitter's peak, as before; a
frame with flat peaks (the M-FSK floor, SL8, SL9) is sent exactly as before. Transmit side only: an older station
receives it like any other burst. `GQTOR_TXLVL=0`: the chirp at the single highest sample. `GQTOR_TXLVL_DBG=1`
logs every burst's level.

Paired 150 s direct calls, `GQTOR_TXLVL=0` against the default, seeds 7931-7950 (characters a minute):

| channel, dB | pairs | old | new | change (better / worse / identical) |
|---|---|---|---|---|
| clean 35 | 3 | 153,675 | 159,146 | +3.6 % (1 / 0 / 2) |
| clean 32 | 5 | 151,193 | 165,308 | +9.3 % (3 / 0 / 2) |
| clean 29 | 3 | 120,095 | 147,453 | +22.8 % (3 / 0 / 0) |
| clean 26 | 5 | 95,584 | 115,289 | +20.6 % (5 / 0 / 0) |
| clean 23 | 3 | 68,703 | 98,070 | +42.7 % (3 / 0 / 0) |
| clean 20 | 3 | 75,610 | 75,610 | identical |
| clean 14 | 3 | 49,540 | 49,540 | identical |
| clean 8 | 3 | 17,829 | 27,849 | +56.2 % (3 / 0 / 0) |
| NVIS 20 | 3 | 21,841 | 21,841 | identical |
| quiet rural 20 | 5 | 35,488 | 35,476 | 0.0 % (1 / 1 / 3) |
| polar flutter 18 | 5 | 27,525 | 27,495 | -0.1 % (0 / 1 / 4) |
| residential 16 | 5 | 15,818 | 16,724 | +5.7 % (1 / 2 / 2) |
| quiet rural 12 | 5 | 12,902 | 13,126 | +1.7 % (1 / 1 / 3) |
| NVIS 12 | 9 | 9,499 | 9,977 | +5.0 % (3 / 2 / 4) |
| noisy urban 25 | 5 | 8,515 | 9,083 | +6.7 % (2 / 2 / 1) |
| noisy urban 18 | 20 | 8,992 | 8,449 | -6.0 % (5 / 9 / 6) |
| **all** | 85 | 41,439 | 45,998 | **+11.0 %** (31 / 18 / 36) |

Noisy urban 18 dB is not settled: 20 pairs, mean -543 cpm with a spread of 1,694 between pairs (t = -1.4, not
significant), and on that channel with the rung pinned at SL7 the two levels hold the same share of frames
(12 links each: 1,211 of 2,425 against 1,228 of 2,446). The difference is in which rung the controller sits on
when a static crash comes, not in the level.

### The first burst after a direct call, and the reply that reports what is held (2026-12-24, simulator; three switches on)

Simulator only, deterministic links of 150 s, the peak S/N in 3 kHz given; nothing here has been on the air.

**What was wrong at link-up.** After every direct call the caller keyed its second burst into the callee's first
one, 0.3 s before it ended. The callee never heard that burst, waited out its own timer, and the link's first
real data went out about 10 s late, at every S/N. Carrier sense reads the power in the burst's band against the
bands beside it (`GQTOR_CS_CONTRAST`), and takes "quiet" as the lowest tenth of the last 10 s of it. A station
that has mostly heard bursts has fewer quiet chunks than a tenth: after the 5 s M-FSK ANSWER (contrast about
33 dB) and the callee's first OFDM burst (about 20 dB), 8 of the caller's 81 chunks were noise (about 4 dB). The
tenth fell on the OFDM burst, and the burst, compared with itself, read "noise only".

- **`GQTOR_CS_LO` (on; `0` = off).** When three or more chunks lie within 3 dB of the second lowest and the
  lowest tenth is 6 dB or more above them, they are the quiet level. And "noise only" is never said of audio
  13 dB over the noise floor: the power test decides there (a receiver's AGC moved the noise 7 dB at most on the
  bench, which is what the contrast test is for).
- **`GQTOR_KICK_DEC` (on; `0` = off).** With the collision gone, queued text was keyed in the 0.3 s between the
  end of the peer's burst and the result of the look at it: a 3 s SL5 burst of 114 bytes, 70 ms before the
  ANSWER's "advise SL12" was known. Queued text now waits for a look in flight (at most 1.5 s; the look's result
  sends it, as the reply).

**What was wrong with selective repeat.** The held-range report (the frames a receiver holds past a lost one)
rides only in a full-size ack frame; the short ACK (12 bytes) has no room. The short ACK goes out whenever it is
shorter than a frame at the *receiver's own* rung. That was meant for SL5-SL7b, but it is also true of the
four-codeword rungs SL12-SL14 (0.60 s against 0.51 s), where a station receiving a one-way transfer on a clean
channel sits, and of a receiver whose own rung is a slow one while the sender's is fast. There every reply was a
short ACK, no held range was ever reported, and one lost block threw away every block after it in the burst
(clean 32 dB, SL14: 14 of 15 blocks decoded, 4 counted, 11 sent again).

- **`GQTOR_SACK_FULL` (on; `0` = off).** A reply that holds frames past a gap goes as the full frame with the
  report, whatever its length.
- **`GQTOR_SACK_N=1` (off).** The report holds one range: the first run of frames past the gap. A burst
  that loses two blocks leaves two or three runs, and everything after the second gap is sent again (clean 26 dB,
  SL11: 7 of 15 blocks decoded, 1 "not resent"). With the switch the reply lists every run it holds, in the
  ack-only frame's unused data bytes (byte 12 = `0xA0` + count, then start and end of each, 16 bits); an older
  station does not read them and sends none. It works (NVIS 20 dB: 84 and 89 frames not sent again in two links,
  against 50 and 68) and it carries nothing more: 20 paired links -0.3 %, 3 better / 3 worse / 14 identical. A
  frame not sent again shortens the burst by its length and saves no turnaround. Left off.

Simulator, direct-call links of 150 s with the defaults of 2026-12-24, all three switches off against on,
seeds 7921 and up (characters a minute; pairs better / worse / identical):

| channel, dB | pairs | off | on | change |
|---|---|---|---|---|
| clean 35 | 3 | 151,128 | 157,439 | +4.2 % (2 / 1 / 0) |
| clean 32 | 5 | 112,300 | 159,299 | +41.9 % (5 / 0 / 0) |
| clean 29 | 3 | 106,856 | 123,816 | +15.9 % (3 / 0 / 0) |
| clean 26 | 5 | 92,425 | 96,010 | +3.9 % (3 / 1 / 1) |
| clean 20 | 5 | 70,510 | 75,610 | +7.2 % (5 / 0 / 0) |
| clean 14 | 3 | 45,488 | 49,540 | +8.9 % (3 / 0 / 0) |
| clean 8 | 3 | 23,278 | 26,066 | +12.0 % (3 / 0 / 0) |
| NVIS 20 | 5 | 23,308 | 26,411 | +13.3 % (4 / 1 / 0) |
| polar flutter 18 | 3 | 26,099 | 28,781 | +10.3 % (2 / 1 / 0) |
| noisy urban 18 | 3 | 7,427 | 7,513 | +1.2 % (1 / 1 / 1) |
| residential 16 | 10 | 13,558 | 14,157 | +4.4 % (5 / 4 / 1) |
| quiet rural 20 | 9 | 34,455 | 34,894 | +1.3 % (4 / 4 / 1) |
| NVIS 12 | 8 | 7,994 | 7,627 | -4.6 % (3 / 2 / 3) |
| quiet rural 12 | 8 | 13,675 | 13,499 | -1.3 % (2 / 3 / 3) |
| **all** | 73 | 43,734 | 49,189 | **+12.5 %** (45 / 18 / 10) |

The clean channels gain at every level (the first fast burst 10 s sooner; at 32 dB selective repeat as well). The
four fading channels at the bottom were run with five more seeds each after the first three to five pairs showed
losses (quiet rural 20 dB -12.7 % on 4 pairs, then +14.2 % on 5; residential -2.4 % then +11.0 %): their links
differ by 50 % from seed to seed, and none shows a loss that holds. In the pair that lost most (quiet rural 20 dB,
45,378 against 28,290) the fixed link went to SL9 at its first burst, as advised, and the rung controller then held
SL9 through seven bursts that drew no reply at all (a fade takes the whole burst; SL8 carried 379 of 404 blocks in
the other link): the controller's known slowness on that channel, reached by another road.

Also found here with a bounds-checked build (`-D_GLIBCXX_ASSERTIONS`): every M-FSK CALL and ANSWER wrote 6 bytes
past a 16-byte buffer (the unused full-format frame was built into the compact frame's vector), and the channel
estimate called `std::polar` with a negative magnitude. Both fixed; 50 links of every kind then ran clean under
that build.

### DFT-spread OFDM on the BPSK and QPSK rungs (2026-12-24/25, simulator; `GQTOR_DFTS`, on)

A transmitter is limited by its peak power, and a row of 22 independent carriers peaks about 10 dB over its
average. GQTor already clips the data rows of SL5-SL7b at 3.5 dB over their RMS, which put the average 2.3-3.1 dB
under the peak, at the price of the clipping's own distortion on every carrier. DFT-spread OFDM (the idea is
SC-FDMA's, the LTE uplink; the implementation is our own) removes most of that price: the 22 values of a data row
are sent as their 22-point DFT on the row's carriers, so the row is a single-carrier signal of 22 symbols inside
the same body, prefix and band, and its peaks are far lower before any clipping. Pilot rows, the codes, the block
length and the clip level are unchanged. The receiver equalises each carrier with the channel estimate it already
has (MMSE, each carrier weighted by its own noise), transforms back and gives every value of the row the one S/N
left after the equaliser.

What it gains is not more average power (at the same clip level the average is the same within 0.2 dB): it is the
same power with far less clipping distortion, and on a fading channel the equaliser spreads a faded carrier over
the whole row, which a high-rate code cannot ride over by itself.

**Single blocks at equal peak power** (the transmitter's own scaling and limiting, plain OFDM clipped as before;
200 blocks a point on white noise in 0.5 dB steps, 300 on the fading channels in 1 dB steps, true timing; the dB
PEP at which 90 % of blocks decode, plain → DFT-spread):

| Rung | White noise | CCIR moderate | CCIR poor | Flutter |
|---|---|---|---|---|
| SL5 | −2.08 → −2.85 (−0.5 against the best plain clip) | 1.83 → 1.00 | 1.90 → 1.55 | 1.27 → 0.77 |
| SL6 | 1.91 → 0.92 | 6.79 → 5.89 | 6.77 → 5.88 | 6.10 → 5.52 |
| SL7 | 3.95 → 2.88 | 9.37 → 8.78 | 8.97 → 8.15 | 8.58 → 7.62 |
| SL7b | 7.80 → 5.96 | 15.69 → 13.53 | 16.25 → 13.60 | 15.86 → 13.67 |
| short ACK | −3.50 → −3.87 | | | |

On the full presets (150 blocks a point, 2 dB steps) SL5/SL6/SL7 moved by: quiet rural −0.3 / −1.0 / −1.0 dB,
residential −0.5 / −1.5 / −1.5, noisy urban −1.4 / −1.5 / (50 % point −3.3; neither reaches 90 %), NVIS −0.6 /
−1.05 / −0.5, polar flutter −0.3 / −1.0 / −0.9. No channel was worse on these rungs.

**Not on the QAM rungs.** SL8 gained 1.1 dB on white noise and lost 1.4 dB under flutter and 0.75 dB on CCIR
moderate. SL9-SL14, which are not clipped, did gain the 1.5 dB of average power the lower peaks give (white noise
−1.4 to −1.6 dB on every one), but lost under fading: SL9 flutter about 10 % fewer blocks at every level, SL10,
SL13 and SL14 on CCIR moderate +1.7 to +2.1 dB. One S/N for a whole row throws away what the soft bits knew about
each carrier, and a dense constellation needs that more than it needs the power. `GQTOR_DFTS_BITS` (2) is the
largest constellation it is used on.

**Not the tapered form.** `GQTOR_DFTS=2` gives 4 edge carriers up to a root-raised-cosine taper (18 values a row):
another 0.8 dB at SL5 and 1.1-1.2 dB at SL6/SL7, for 18 % longer blocks. The ladder already trades rate for S/N
at a better price (SL5 to SL6 is twice the rate for 4 dB), so it is a wash at best. Kept as a study switch.

**Whole links** (deterministic simulator, direct GQTor call, 60,000 characters in at most 200 s, paired seeds,
`GQTOR_DFTS=0` against 1; characters a minute):

| Channel, dB PEP | Seeds | Plain | DFT-spread | Change | Better / worse |
|---|---|---|---|---|---|
| Clean 0 | 8 | 2,241 | 2,226 | −0.7 % (the floor rung; 3 cpm) | 0 / 8 |
| Clean 4 | 8 | 7,677 | 14,973 | +95 % | 8 / 0 |
| Clean 8 | 8 | 23,373 | 30,228 | +29 % | 8 / 0 |
| Clean 12 | 8 | 36,306 | 37,796 | +4 % | 6 / 2 |
| Clean 18 | 16 | 57,971 | 57,971 | identical | 0 / 0 |
| Clean 25 | 24 | 83,400 | 81,530 | −2.2 % (see below) | 4 / 9 |
| Clean 25, 240,000 characters | 16 | 105,558 | 109,584 | +3.8 % | 13 / 3 |
| Clean 35, 240,000 characters | 16 | 139,836 | 160,692 | +14.9 % | 16 / 0 |
| Quiet rural 6 | 8 | 5,978 | 6,150 | +3 % | 4 / 4 |
| Quiet rural 12 | 8 | 13,931 | 15,545 | +12 % | 7 / 1 |
| Residential 8 | 8 | 5,434 | 6,528 | +20 % | 7 / 1 |
| Residential 14 | 8 | 11,603 | 12,449 | +7 % | 5 / 3 |
| Noisy urban 12 | 8 | 5,739 | 6,261 | +9 % | 5 / 3 |
| Noisy urban 20 | 24 | 10,312 | 10,236 | −0.7 % | 12 / 12 |
| NVIS 10 | 8 | 6,362 | 7,146 | +12 % | 5 / 3 |
| NVIS 20 | 8 | 24,032 | 25,390 | +6 % | 6 / 2 |
| Polar flutter 8 | 8 | 3,968 | 4,706 | +19 % | 7 / 1 |
| Polar flutter 14 | 24 | 12,898 | 12,928 | +0.2 % | 14 / 10 |
| Bench radio model, clean 6 | 8 | 2,254 | 2,257 | the same | |
| Bench radio model, clean 12 | 8 | 9,779 | 11,840 | +21 % | 7 / 1 |
| Bench radio model, residential 12 | 8 | 1,177 | 2,038 | +73 % | 7 / 1 |

The one minus sign with a pattern is the short transfer on clean 25 dB: 60,000 characters go through in 43 s
there, a link that takes one more turn reads 4 % slower, and that happened in 9 of 24 links against 4. Those links
climb from SL5 to SL11 in their first four bursts, and the controller took one step a burst earlier. With a
transfer four times as long the same channel reads +3.8 % (13 of 16) and clean 35 dB +14.9 % (16 of 16).

**Both ends.** It is a different waveform on the same rung ids and it is NOT negotiated (owner, 2026-12-25: GQTor
is alpha, no backwards compatibility). A 3.0.0-pre2 station and a later one agree on SL5, SL6, SL7, SL7b and the
short ACK but cannot read each other's blocks there; the M-FSK floor and SL8 up still interoperate. Upgrade both
ends. `GQTOR_DFTS=0` (both ends, a test switch) is plain OFDM, identical to 3.0.0-pre2.

The rung advice needs less for these rungs (SL5 0.5 dB, SL6 and SL7 1.0, SL7b 1.8); the S/N a block reads is
within 0.6 dB of the plain rung's from the working point up. The receiver's per-row gain (`GQTOR_DDROW`) and
per-row noise work on the despread values; the stages that use single cells as decisions (`GQTOR_CNC`,
`GQTOR_TCE`, `GQTOR_CWFB`, `GQTOR_DNOISE`) are skipped on a DFT-spread rung. With `GQTOR_DFTS=0` every result is
identical to 3.0.0-pre2 (the block harness against the unchanged source; `gqtor_fastdsp_test` 0 of 19,038 lines
differ). Not measured: on the air, the CPU on a Pi 4 (a row costs two 22-point transforms more), SL7b's
steady-only rule (it now holds under fading in single blocks, 2.2-2.65 dB better, and may no longer need it).

### Less CPU in the receiver, and a shared pilot row that is not on (2026-12-29/30, simulator)

Three changes cut the link receiver's CPU by 18 % with nothing lost; one waveform change gained on clean channels
and lost on NVIS, and is in as a switch that is off.

**The static solver's matrix (`GQTOR_LSQ_FLOOR`, 0.05; fix 330).** The receiver's least-squares demodulation
(LSQ) weighs every sample of a row by the probability that it holds static, and paid a rank-one update of the
row's 44 x 44 matrix for every sample with any probability at all. The two-Gaussian fit gives nearly every sample
a small one (about 0.01 for a sample with no residual; on a clean channel what it finds is the transmitter's own
clipping), so 18,239 of 20,000 solves on a clean SL9 link updated 80 or more of the 96 samples, and that solve was
45 % of an OFDM burst's decode (perf). Now the samples under the floor share their mean weight in the matrix (one
scale factor, no update), and what each differs from the mean by is put back to first order in the solution (two
more triangular solves). A round that solved no row and found no static ends the iterations (the rest would
repeat it exactly).

- A clean SL9 burst at 20 dB decodes in 262 ms instead of 457, an SL8 burst on NVIS in 269 instead of 337 (build
  VM, one core; timed before the first-order term was added).
- 24 recorded deterministic links replayed (12 channels, 3,673 looks, 6,182 blocks decoded by the unchanged
  build): 7 looks differ, 5 with more blocks and 2 with fewer, 6,200 blocks; the receiver's CPU time 862 -> 770 s
  (-10.7 %). Without the first-order term the same replay lost a block or two in 8 looks on residential and noisy
  urban static against 2 that gained: it is needed. A floor of 0.15 was no faster and 12 looks differed (4 better,
  8 worse). `GQTOR_LSQ_FLOOR=0` replays as the unchanged build.

**The M-FSK floor's decoder stops at a standstill (`GQTOR_NB_PLATEAU`, 20; fix 331).** Every look tries the M-FSK
candidates, and on an OFDM burst or on noise their GF(16) decodes fail: in the 24 links 5,267 decodes ran all 100
iterations and failed against 4 that succeeded, and that was the largest single item of the link receiver's CPU
(17.7 %, perf). A decode that will succeed keeps changing its hard decisions until it does: of 2,721 successful
decodes on six channels (MF1-MF5 at and 2 dB over their waterfalls) none had gone more than 4 iterations without
a change. A decode that fails mostly reaches a fixed point that is not a codeword: of 1,405 failures on five
recorded stations 1,318 (94 %) had stood still for 10 iterations by iteration 11-15 and then ran on to 100. So a
decode whose decisions have not changed for 20 iterations in a row, with the checks still failing, stops.

- The 24 links replayed: no look differs (3,673), CPU 780 -> 706 s (-9.5 %).
- Single M-FSK blocks under their waterfalls, where 5-50 % decode (MF3, MF4, MF5 clean; 1,800 blocks, the same
  audio): 332 decoded without the stop, 331 with it at 20, 329 at 10, 332 at 30. That is why it is 20: 10 saves
  a little more (replay CPU 693 s) and costs 3 blocks in 332 there. From the waterfall up, 3,000 blocks on eleven
  channel and rung pairs: the only blocks lost at 10 were at two points decoding 7 and 15 %.

**Making a burst: the clipping's transform tables (fix 332).** The peak clipping of a burst looked its 96-point
transform factors up by `(b * j) % 96` in the inner loops; they are now two tables laid out in the loops' order,
the same factors in the same order. All 207 bursts of six recorded stations come out sample for sample as
recorded (`gqtor-corpus --resynth`), and making them takes 27 % less time (four data senders' 110 bursts: 2.87 ->
2.09 s). On a real-time station a burst starts 1.5 x its make time + 20 ms after the decision to send, so this is
turnaround as well as CPU.

Together: the 24 links replayed take 862 -> 706 s of receiver CPU (-18.1 %) with 6,200 blocks decoded against
6,182. On live deterministic links (200 s each; NVIS 20 dB 10 seeds, noisy urban 20 dB and residential 22 dB 4
seeds each), the new build against the old: 10 of 18 links moved exactly the same number of characters, 5 more
and 3 fewer, +2.4 % ± 2.6 over the 18, and the CPU of the whole link (two stations and the channel simulator) was
12 % lower. A deterministic link gives the decode a fixed 250 ms, so the turnaround a faster decode saves on a real
station is not in these figures. The seven GQTor unit tests pass with the defaults and with the three switches
off; `tests/emu_signum_link_test.py` (plain) against the SCS emulator passes.

**One pilot row between two blocks of a burst (`GQTOR_SHPILOT`, OFF; both ends).** Every OFDM block begins with a
pilot row and ends with one, so inside a burst each block's last pilot row is followed at once by the next
block's first: the same known row sent twice, one row in 28 on SL8-SL10 and SL13. With the switch a block's last
pilot row counts its carriers' phase from its own start, which makes it sample for sample a first pilot row, and
every block of a burst but the last is sent without it: the receiver's window for a block ends with the next
block's first row. Each block is still decoded alone, from a window of the same length with the same pilots in
the same places; only the blocks' spacing in the burst changes (`Framer::pitch`). Airtime of a burst's data: SL8,
SL9, SL10 and SL13 -3.6 %, SL14 -3.2 %, SL11 -3.1 %, SL12 -2.5 %, SL7 and SL7b -1.8 %, SL5 and SL6 -0.9 %
(calculated).

- Blocks, the same noise and channel for both: 6-block bursts on clean, moderate, poor, flutter, polar flutter and
  residential at offsets 13 and -37 Hz, 15,266 decoded with the shared row against 15,303 of 29,760; NVIS, noisy
  urban and polar flutter on SL6-SL9, 4,411 against 4,423 of 7,920; single-block bursts on NVIS and clean, 1,870
  against 1,856 of 2,200; at the waterfalls of SL9, SL10, SL12 and SL13 on the clean channel, 20,170 against
  20,453 of 32,400 (about 0.03 dB: a pilot row used to have a copy of itself as a neighbour, so a timing error
  leaked pilot into pilot, and now the neighbour is the next block's data).
- Deterministic links, clean channels: 14 dB +8.5 % (4 of 4 better), 20 dB +4.1 % (4 of 4) and +3.5 % (3 of 3),
  26 dB +1.0 % (4 of 4), 32 dB +2.5 % (4 of 4) and +2.3 % (3 of 3); 8 dB +6.2 % (3 of 4) and -0.9 % (2 of 3).
- Deterministic links, **NVIS 20 dB: -11 % over 28 pairs in four batches** (-12.7 % of 2, -21.3 % of 4, -3.6 %
  of 10, -14.4 % ± 3.3 of 12; 9 better, 19 worse). The links that lose spend most of their bursts on SL7 where
  the old build holds SL8 or SL7b; the ones that win hold SL8 and move 11-38 % more. The cause was not found: blocks
  decode the same alone and in bursts (above), the delay-spread estimate and the steady-channel test read the
  same, and the build with the switch off behaves as the old build (10 of 18 links identical). Other impaired
  channels have no clear sign: noisy urban 20 dB -6.9 % and -3.4 % (4 pairs each), noisy urban 14 dB +1.2 %,
  polar flutter 18 dB -1.1 %, 25 dB -2.7 %, residential 14 dB -3.3 % and -1.2 %, residential 22 dB +13.1 %, 0.0 %
  and +7.9 %, NVIS 12 dB +11.2 % (4 pairs).

So it is off: a gain of 2-4 % on clean channels does not pay for a loss on NVIS that is not understood. It is not
negotiated; with `GQTOR_SHPILOT=1` both ends need it (single blocks, the M-FSK floor and P1/P2/P3 are the same
either way). What to look at next: why a link with it leaves SL8 for SL7 on NVIS 20 dB.

Measured and left (deterministic links, 38 pairs on clean 2-32 dB, residential 14 and 22 dB, NVIS 12 and 20 dB,
unless said):

- **QPSK for the short ACK** (`GQTOR_ACK_BITS=2`, a test switch, off; both ends): 0.225 s on the air instead of
  0.4125 s. Clean 8 / 20 / 26 / 32 dB +3.9 / +8.0 / +1.1 / +1.6 %, but residential 14 dB -15.1 % and NVIS 12 dB
  -17.9 % (0 of 4 better on each): alone it needs 8 dB PEP for 98 % where the BPSK one needs 3, and a lost ack
  costs a whole burst. It would have to follow the rung, which the receiver of a burst it could not read does not
  know.
- **Bursts up to 12 s** (`GQTOR_BURST_MAX=12`, 8 is the default): +1.8 % ± 1.1 (21 better, 9 worse, 8 the same);
  an earlier batch of 50 pairs +2.3 % ± 1.9. Clean channels +2 to +3 %, NVIS 20 dB -7.6 and -11.1 % in the two
  batches. Left at 8 s: the gain is small where it is sure, and a longer burst is a longer key-down and a slower
  break-in.
- **Bursts growing after every clean burst** instead of every third (`GQTOR_GROW=1`): residential 14 dB -23 %,
  NVIS 12 dB -14.5 %, NVIS 20 dB -35 %.
- **A shorter quiet window before a burst counts as ended** (60 ms instead of 100): +0.4 % ± 2.3 with clean 8 dB
  -5.1 %, residential 14 dB -6.8 %, NVIS 12 dB -7.9 %. Not kept, no switch.
- An early stop for failing binary LDPC decodes: on the 24 links a stop at iteration 20 would save about 2 % of
  the receiver and lose about 5 of 13,507 good blocks.

Found and not fixed: the short ACK decoded cold (no offset known yet) fails 12-15 % of the time at 0 dB PEP, where
an SL5 block decodes 98 % at -2 dB: the whole-carrier step of the offset estimate is read from the band edges of a
0.4 s burst and takes a step that is not there. From the third decoded burst of a link the offset memory decodes
such a burst again at the link's offset, so it costs the first acks of a link only. And the reply to a burst is
the short BPSK ACK only when that is shorter than a block of the replying station's own rung: at SL8-SL11, SL13
and SL14 the reply is a block of the rung itself (0.35-0.40 s against 0.41), and a single SL8 block on NVIS at
20 dB decodes 72 % of the time (216 of 300) where the BPSK ACK decodes 85 % at 10 dB. The short ACK at every rung
(tried, not kept, no switch) did not show as a gain on deterministic links: +1.6 % ± 1.9 over 26 pairs (7
better, 9 worse, 10 the same; NVIS 20 dB +3.1 % of 10 pairs, clean 14 / 20 / 32 dB 0.0 / 0.0 / -0.1 %,
residential 22 dB -3.4 %, polar flutter 25 dB +3.8 %, noisy urban 20 dB 0.0 %). Not measured: any of this on the
air or on a Pi 4.

### Keying into the peer's burst: memory ARQ, the noise floor, carrier sense, the reply timer (2026-12-30, simulator; four fixes on)

The late NAK's collisions were looked at again on deterministic links with the simulator's keying log. Nearly all
stretches with both stations keyed were not races: 35 of 36 were a station keying 0.4-3.4 s into a burst it should
have heard. Four causes, four fixes, each with a switch that restores the old behaviour.

**Memory ARQ and the long count (fix 350, `GQTOR_CHASE2_REMW_OLD=1`: as before).** The combiner of failed copies
(`GQTOR_CHASE2`) tries every difference between two copies' headers that the protocol allows. `GQTOR_REM_WIDE`
(12-19) put the count of blocks to come, past 7, in the low four bits of byte 0, and the combiner still took those
bits for fixed. Copies from bursts of more than 7 blocks were then not recognised as the same block, memory ARQ
did nothing, and under static whole bursts were lost (residential 25 dB, one seed: 9 of 11 blocks of a burst
decoded with `GQTOR_REM_WIDE=0`, none with it on). The four bits are in the model now (16 header bits, a
65,536-point transform against 4,096). 76 pairs: +4.5 % ± 1.6 (25 better, 10 worse, 41 identical); residential
25 dB +9.9 % ± 3.0, NVIS 25 dB +2.4 %, noisy urban 25 dB +5.5 %, NVIS 10 dB and clean 14 / 25 dB identical. Late
NAKs decided in 64 links of static: 15 -> 7 (8 with the burst-length fixes off). Cost: where memory ARQ runs often
and gains nothing (NVIS 10 dB, all 16 links identical) the link used about 6 % more CPU; measured once, and not on
a Pi 4.

**The noise floor followed the burst (fix 351, `GQTOR_FLOOR_UP_OLD=1`: as before).** The floor moved up to the
20th percentile of the last 6 s of 100 ms chunks, by at most 3x. That history holds only chunks with the receiver
not muted, and a station that mostly listens hears the peer for more than 80 % of them (a 4-8 s data burst, then
about 0.5 s of band either side of its own ack; a caller after the 4.6 s answer). So the 20th percentile was the
burst, and where the burst stood less than 3x over the noise (static, weak signals) the floor became the burst.
Carrier sense then read the burst as an empty band and the burst-end test fired inside bursts: on noisy urban
25 dB and NVIS 10 dB the caller's first retransmit keyed 2-3 s into the callee's first burst on nearly every link.
Now the floor moves up only to the 5th percentile of the last 12 s, and only when that quiet tail is level (the
5th percentile within 1.5x of the chunk a third of the way down to it). Without the last condition a chunk that
straddles a burst's edge was taken on a clean band under 7.8 s bursts, and the floor climbed to the burst in two
steps (clean 14 dB: 4 links in 14 lost 6 %; with it all 14 are identical to before).

**Carrier sense's threshold followed the burst (fix 352, `GQTOR_CS_SPREAD_OLD=1`: as before).** The threshold was
1.25 x (40th / 10th percentile of the same 6 s), between 1.5 and 3. With the peer on the air 60 % of the history
that is 1.25 x the burst over the noise, so a burst less than 2.4x over the noise could never read busy. Now
1.25 x (5th / 2nd percentile of the 12 s): how much the quiet noise itself moves, which is what the rule was made
for (the FT-817's AGC, 12-10).

**The reply timer and the text kick know the peer is sending (fix 353, `GQTOR_OWN_TX_HOLD_OLD=1`: as before).**
What was left keyed into a burst during a fade or a gap in the static, when the energy read free. The protocol
knows better: a decoded header gives the burst's end, and a chirp in audio not yet decoded means a burst has
begun. The reply timer and both paths of the typed-text kick now wait for the announced end (+50 ms), or for the
longest burst + 1 s after a chirp found in the audio since the last look (OFDM rungs only).

All four against fix 350 alone, 152 deterministic links, the same seeds (characters a minute; CPU of the link):

| channel | links | before | after | change | better / worse / same | CPU |
|---|---|---|---|---|---|---|
| noisy urban 25 dB | 16 | 12,971 | 19,723 | +52.0 % | 14 / 2 / 0 | -36 % |
| NVIS 10 dB | 16 | 6,846 | 10,562 | +54.3 % | 15 / 1 / 0 | -10 % |
| NVIS 25 dB | 16 | 29,489 | 29,740 | +0.9 % | 3 / 2 / 11 | +3 % |
| residential 25 dB | 16 | 33,150 | 33,467 | +1.0 % | 9 / 7 / 0 | -5 % |
| noisy urban 14 dB | 6 | 7,106 | 12,365 | +74.0 % | 6 / 0 / 0 | -7 % |
| residential 14 dB | 6 | 12,828 | 16,390 | +27.8 % | 6 / 0 / 0 | -19 % |
| quiet rural 14 dB | 6 | 19,992 | 21,897 | +9.5 % | 5 / 1 / 0 | -1 % |
| polar flutter 18 dB | 14 | 28,109 | 28,569 | +1.6 % | 4 / 5 / 5 | -5 % |
| polar flutter 25 dB | 8 | 41,775 | 40,993 | -1.9 % | 0 / 1 / 7 | -4 % |
| clean 8 dB | 8 | 30,506 | 32,327 | +6.0 % | 8 / 0 / 0 | -11 % |
| clean 14 dB | 14 | 40,041 | 40,041 | 0 | 0 / 0 / 14 | -2 % |
| clean 20 dB | 8 | 56,962 | 59,801 | +5.0 % | 8 / 0 / 0 | -5 % |
| clean 25 dB | 6 | 83,002 | 83,002 | 0 | 0 / 0 / 6 | -1 % |
| bench radio model, 30 dB | 6 | 57,749 | 59,769 | +3.5 % | 2 / 0 / 4 | -4 % |
| a radio's AGC, clean 20 dB | 6 | 57,204 | 60,117 | +5.1 % | 6 / 0 / 0 | -4 % |

Mean +19.0 % ± 2.9, 86 better, 19 worse, 47 identical, CPU -12.8 % (fewer wasted looks and bursts). Stretches
with both stations keyed, over the 112 links run at every step: 49 with fix 350 alone, 39 with 351, 10 with 352,
5 with 353, 2 in the final tree (2 in all 152: a timer retransmit 1.4 and 2.7 s into a burst of which the station
found no chirp and too little energy). Fix 352 is kept for the collisions; it moved characters by +0.6 % ± 1.2.

**The race proper is not fixed.** Deterministic links decode in a fixed 250 ms, so the race of the 12-18 section
(a decode that finishes late keys its reply as the sender's timer runs out) does not occur in them. With a test
hook that makes the decode take 0.15 s more for each second of audio (`GQTOR_DET_SLOPE=0.15`; the build machine
measures 0.07-0.12, 3-4 s at most), 48 links of static: the four fixes +20.5 % ± 4.9 (32 better, 11 worse),
both-keyed stretches 29 -> 14, but those that began within 0.2 s of the other station's key-up were 6 before and
6 after (four acks 0-0.11 s after the sender's retransmit keyed, two retransmits 0.02 and 0.09 s after the reply
keyed). Four of the six are under 40 ms apart; no listening catches that.

Why late-NAK collisions rose on 12-19 is explained only in part. Measured: the burst-length fixes doubled the
late NAKs decided (8 -> 15 in 64 links), and fix 350 takes that back. But `GQTOR_CHASE2` dates from 12-23, so on
12-19 it was something else; the likely reading (not proven) is that exchanges which used to end in an ack
collision reached the late-NAK stage instead, and the floor and carrier-sense faults above let the NAK key into
the retransmit.

Not measured: any of this on the air. To check there: the floor and threshold rules behind a real AGC (the
FT-817's noise steps were the reason for the old rules; the simulator's AGC case is identical or better), the
chirp hold's false alarms on a band with other signals, and fix 350's transform on a Pi 4.

## Over-the-air bench results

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

### Simulator figures quoted in the README up to 3.0.0-pre1

The full tables are under "Performance" above; these are the later single figures.

**Measured in the simulator** (2026-12-06; the on-air bench results are above): at the same transmit peak power, a 60,000-character text runs at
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


## How it was developed — the HF channel simulator

Real HF conditions — impulsive/atmospheric noise, man-made interference,
multipath, fading, receiver front-end effects — are, without exception, worse
than any Gaussian or textbook channel model. To design GQTor against realistic
conditions, Signum's author built a dedicated **realistic HF channel simulator**:

> **atmos** — <https://github.com/jfrancis42/atmos>

Testing GQTor's receiver against it surfaced design changes that clean-channel
testing never would — most notably that soft-decision decoding collapses under
realistic lightning QRN unless the receiver blanks the impulses first, and that
a single strong carrier can kill a link unless the receiver cancels it per
carrier. Both are now core parts of GQTor. The simulator is an independent,
open project usable by any HF-DSP work.

## Soundings

The narrow sounding mode for ALE uses the M-FSK floor's modulation and code in one fixed 150 Hz
group (no hopping), so that it fits the 500 Hz limit for unattended data. Its frame, waveform and thresholds are
in [Soundings](sounding.md).

## Compatibility and legality

- **Compatibility:** GQTor never goes on the air with a non-Signum station. It is
  negotiated only between GQTor-capable Signums and otherwise falls back to
  P1/P2/P3. Different Signum versions interoperate on the speed levels they share.
  GQTor is alpha and keeps no backwards compatibility: a 3.0.0-pre2 station and a later
  one do not interoperate on SL5-SL7b, which are DFT-spread since (see [DFT-spread OFDM](#dft-spread-ofdm-on-the-bpsk-and-qpsk-rungs-2026-12-2425-simulator-gqtor_dfts-on));
  upgrade both ends.
- **Legality:** GQTor's data waveform stays within a standard SSB bandwidth
  (≤ 2.8 kHz), within the current U.S. HF data-emission bandwidth limit. As with
  any mode, operate within your licence and local regulations. Encryption, where
  built in, remains **not for amateur use** (see [Encryption](encryption.md)).

See also: [modes](modes.md), [performance](performance.md),
[connections](connections.md).
