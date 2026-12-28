# Testing without radios: the audio-channel simulators

You cannot test everything on the air, and you will not always have a radio
(or a second one) to hand. Signum ships three ways to join two stations on a
bench so that what one transmits, the other hears — each a closer model of a
real contact than the last. They are development and evaluation tools; none of
them touches a radio.

| Tool | Channel | Keying | Atmosphere |
|---|---|---|---|
| `signum-loopback-default` | clean, **full-duplex** (ALSA `snd-aloop`) | none — both stations hear each other at all times | no |
| `signum-loopback-MODE` (`-xara-licensed`, `-1200-direwolf`, `-mercury`, ... [list](getting-started.md#1b-the-same-with-another-modem-signum-loopback-mode)) | the same clean full-duplex loopback, but between **two copies of another modem** (not Signum's own) | none | no |
| `signum-hfsim-loopback` | **full-duplex**, two independent channels (`tools/hfsim-bridge`) | none | yes (always; needs atmos) |
| `signum-simplex` | **simplex** (half-duplex), one shared channel (`tools/simplex-sim`) | yes — a keyed station is deaf, two keyed at once collide | optional |

## Which one to use

- **Just trying Signum, the GUI, a host program:** `signum-loopback-default`. It is the
  simplest — a clean, always-on cross-wire through the kernel's loopback sound
  card — and needs nothing beyond `snd-aloop`. See
  [Getting started](getting-started.md).
- **Anything that turns on taking turns** — ARQ cadence, the GQTor connect-time
  upgrade, break-in, busy detection: `signum-simplex`. A real single-frequency
  link is half-duplex, and the full-duplex tools hide the three things that
  actually break turn-taking:
  1. **keying** — a station is on the air only while it is transmitting;
  2. **receive mute** — a transceiver cannot hear the band while it transmits on
     the same frequency, so a keyed station's receiver goes silent;
  3. **collisions** — if both ends key at once, each is deaf and neither decodes.
  `signum-simplex` models all three, so a protocol that only *looks* right on a
  cross-wire shows its real behaviour here.
- **The old always-on atmosphere path:** `signum-hfsim-loopback` is kept because
  the robustness benches use `hfsim-bridge`'s two-channel full-duplex model; for
  new work prefer `signum-simplex`.

## signum-simplex

```
signum-simplex [start] [--preset P] [--snr dB] [--sim-args "..."] [--bin PATH] [--bin-b PATH] [--calls A B] [-- signum opts...]
signum-simplex stop
signum-simplex status
```

Starts two stations (TESTA, TESTB) joined by one simplex channel. `--bin-b PATH` runs station B on another
binary, for testing one release against another (for example 2.0.0 calling 1.14.x):

- Station A: telnet `127.0.0.1:3321`, pty `/tmp/ttysimplexA`, GUI
  `http://127.0.0.1:8791/`
- Station B: telnet `127.0.0.1:3322`, pty `/tmp/ttysimplexB`, GUI
  `http://127.0.0.1:8792/`

Open A's GUI (or `telnet 127.0.0.1 3321`), `C TESTB`, and type. For GQTor,
enable it on **both** ends (`GQTor 1`) before you call.

The channel is **clean by default**. Add a white-noise floor with `--snr dB`
(S/N in a 3 kHz band). A clean channel is digital silence between bursts and no
noise under them, which no radio produces; until 2026-12-10 it made the GQTor M-FSK
floor frames (MF3 data, the direct CALL at the default `GQMIn`) undecodable, so a
direct call on a clean channel was missed while the same call at `--snr -3` was
heard. The receiver now copes (see [GQTor](gqtor.md#calling-with-gqtor)), so a clean
run is valid again for M-FSK, but `--snr` is still the closer model of a radio. The realistic atmosphere — fading, Doppler, QRM, QRN — is
an **optional feature** (see below); once it is built in, `--preset` picks a
condition:

```
signum-simplex start --preset polar_flutter        # fast auroral flutter
signum-simplex start --preset quiet_rural --snr 6   # mild path, forced 6 dB S/N
```

Presets: `clean` (default), `quiet_rural`, `residential`, `noisy_urban`,
`polar_flutter`, `nvis`. A plain build accepts only `clean` + `--snr` and says
so if you ask for a preset.

`--sim-args "..."` passes more options to `simplex-sim`, to isolate one
impairment at a time on top of a preset (`clean` included):

```
signum-simplex start --snr 15 --sim-args "--qrn 0.02,300"      # impulsive QRN only
signum-simplex start --snr 15 --sim-args "--cw 1500,1.0"       # a steady carrier at 1500 Hz
signum-simplex start --preset residential --sim-args "--no-multipath"   # its noise, no fading
```

| Option | What |
|---|---|
| `--no-multipath` | no fading paths |
| `--doppler HZ` | every path's Doppler spread |
| `--qrn EPS,GAMMA` / `--no-qrn` | impulsive noise: a fraction EPS of samples at GAMMA times the floor power / none |
| `--cw HZ,AMP` / `--no-cw` | add a steady carrier, AMP times the signal RMS (repeatable) / drop the preset's |
| `--lookahead N` | the channel's Hilbert-transform lookahead in samples (default 128, 13 ms of delay) |
| `--no-comb` | drop the preset's power-line comb |
| `--freq-offset HZ` | the two radios differ by HZ: A's signal reaches B HZ high, B's reaches A HZ low (any build, `clean` included) |
| `--ppm N` | the two sound-card clocks differ by N ppm, the same way round (any build) |
| `--pep-snr dB` | the noise level as S/N in 3 kHz against each transmitter's PEAK, as a rig limited to its PEP sees it: a mode with a higher peak-to-average ratio gets that much less average power. Overrides `--snr`. The simulator's periodic report shows each side's peak-to-average |
| `--rel-noise` | the old noise floor, set against each block's own received power: it follows a fade (a flat fade never lowers the S/N) and drops away between transmissions. The default since 2026-12-06 is a fixed floor (see below) |
| `--ssb LO,HI` | each receiver's SSB filter, 4th order (e.g. `300,2700`) (any build) |
| `--agc fast\|slow` | each receiver's AGC: ~1.5 ms attack, 100 ms or 500 ms decay (any build) |
| `--noise-file F` | real recorded band noise at each receiver, looped (the two receivers start at different points): a WAV (16/24/32-bit PCM or float, any sample rate, the first channel; resampled) or raw 16-bit little-endian mono at the simulator's rate (9600 Hz). **Alone, it replaces the synthetic noise floor** (and the preset's impulses; its fading, carriers and comb stay) and is set to the `--pep-snr` (or `--snr`) level, on the same fixed reference. Until 2026-12-18 `--snr` kept the synthetic floor under the recording; `--pep-snr` was always right |
| `--noise-snr dB` | keep the synthetic floor and add the recording on top, at this S/N in 3 kHz |
| `--noise-start seed\|S` | where in the recording each receiver starts. `seed`: a point drawn from `--seed` for each receiver, so paired seeds hear different stretches (use it for A/B runs: by default every seed hears the same noise from the same point). A number: A starts S seconds in, B half the file later. Default: A at 0, B half the file later (2026-12-18) |

### Real-radio behaviour (2026-12-10)

The first on-air bench (an IC-7300 and an FT-817 on 6 m, a few feet apart) showed
things no simulated link had: an M-FSK call read 42–54 dB while OFDM blocks on the
same path decoded at about 10–16 dB; the return path was much weaker than the
forward one; each receiver was deaf or low for a moment after its own transmission;
and the AGC moved the noise floor between bursts. These options model them. All are
off by default, work in any build (`clean` included), and live in
`tools/radio_model.hpp`, a header with no Signum or atmos dependency, so an
in-process lockstep test can use the same models (`#include "../tools/radio_model.hpp"`,
namespace `simrig`). Options ending in `-a` / `-b` apply to one station only; without
the suffix, to both.

| Option | What |
|---|---|
| `--snr-ab dB` / `--snr-ba dB` | the S/N of each direction separately (A→B, B→A); default `--snr` |
| `--pep-snr-ab dB` / `--pep-snr-ba dB` | the same against the transmitter's peak; default `--pep-snr` |
| `--freq-a HZ` / `--freq-b HZ` | each radio's own frequency error: A→B is shifted by A − B, B→A by B − A (adds to `--freq-offset`) |
| `--phase-noise HZ` | oscillator phase noise on both directions: a random-walk phase whose line is HZ wide (Lorentzian) |
| `--phase-noise-a HZ` / `-b` | one station's oscillator; it is in both directions (it sets what that station sends and what it hears), so its width is added to both |
| `--tx-drive[-a\|-b] DB[,P]` | the transmitter's ALC / power stage compresses the signal's **envelope** (Rapp model, smoothness P, default 2), saturating DB below the loudest envelope that transmitter has sent. A constant-envelope burst (M-FSK, the chirp) passes undistorted; an OFDM burst's peaks become in-band distortion that no S/N removes. On a 40-tone test signal (10.5 dB peak-to-average) the distortion is 27 dB down at 0 dB, 15 dB at 6 dB, 11 dB at 10 dB; on a tone, 73 dB or better |
| `--tx-ampm DEG` | with `--tx-drive`: the power stage's phase shift at saturation (AM/PM) |
| `--tr-recovery[-a\|-b] MS,DB[,FRAC]` | after the station's own transmission its receiver is muted for the first FRAC of MS ms, then DB dB low for the rest (bench: FT-817 about `100,5`, IC-7300 about `100,0,0.33`). The exact shape on the radios is not known; this is the simplest reading of what was measured |
| `--agc-decay S` | each receiver's AGC with this decay time constant (turns `--agc` on): the gain comes back up 8.7 dB per S seconds, so with a 20 dB knee 0.45 s is back in about 1 s |
| `--agc-knee DB` | the AGC ignores anything more than DB below the far transmitter's level, so after a strong burst the gain recovers by at most DB over the decay time, and the noise floor between bursts moves by that much. Without it the AGC raises the gain without limit between bursts |
| `--keyup[-a\|-b] MS` | the radio radiates MS ms after it is keyed: that much of the start of every burst is lost, while the station's receiver is already muted |
| `--tx-late[-a\|-b] MS[,j]` | every burst goes on the air MS ms late (`,j`: a random 0–MS each burst); the silence after it is shortened to catch up. The station does not know (its timers run as if it had sent on time). Signum's own burst build already starts bursts its make time late in real time; this adds more, as a slower computer would |

A link like the bench's (A the IC-7300, B the FT-817):

```
signum-simplex start --sim-args "--snr-ab 40 --snr-ba 8 --tx-drive 8 --phase-noise-b 0.3 \
    --agc-decay 0.45 --agc-knee 20 --tr-recovery-a 100,0,0.33 --tr-recovery-b 100,5 --freq-a 40"
```

The simulator's log says which of these are on. It now also counts how often both
stations were keyed at once and for how long (`coll=N (n times, s s)` in the periodic
report, and a `both keyed at once` line when it stops; SIGTERM now ends it cleanly
so that line is written). With `SIMPLEX_KEYLOG=1` every change of keying is logged
with its channel time and the wall clock (`w=`, Unix seconds). The noise floor
(`--snr`, `--pep-snr`) is set against what each transmitter **radiates**, after its
compression and key-up cut.

**What the bench-like link above showed (build e6163cc, 2026-12-10).** The
discrepancy from the bench is reproduced: the M-FSK call read 46–48 dB at B, while
B's OFDM blocks on the same 40 dB path read 13 dB, and the link topped out at SL7–SL8
where a plain 40 dB channel reaches SL14. Every line got through (a direct call, 20
lines one way, 20 each way at once, 120 s idle, 20 each way, D, a call again 20 s
later), but with the stations keyed over each other 5–8 times a run (7–14 s in all)
against once (0.9 s) on a plain 40 dB channel, the QRT taking 8–46 s against 5 s,
and the weak direction's two-way throughput down to 1,300–4,700 characters per minute.
Taking the AGC out removed nearly all of it (one overlap, 0.8 s; QRT 6 s); taking the
T/R recovery out changed little. With the AGC acting on the band noise, energy-based
carrier sense misreads both ways: the strong-path receiver reads its own AGC
recovering as a signal and defers its reply up to its 40-defer limit, and the
weak-path receiver cannot see an 8 dB burst once the AGC has levelled noise and
signal. `tests/bench_profile_test.py` (private) runs this.

### The radios' own signal path (2026-12-15)

The second bench (the same two radios at minimum power, antennas an inch apart,
6 m, recorded at both ends) found why OFDM decoded so far under the in-band S/N:
the radios change the signal's **amplitude**, following its envelope, by ±1–2 dB
from one 12.5 ms row to the next and by up to 10–25 dB in the envelope's dips,
and the outer carriers sit on the filter skirts. With in-band S/N of 25 dB
(IC-7300 → FT-817) and 19 dB (FT-817 → IC-7300), the blocks read 14.4 and
8.4–11.7 dB. A linear simulated radio reads ~22 dB at the same S/N, so every
high-rung result from the simulator overstated what a real station gets. These
options put the measured paths in (`simrig::RadioPath` in
`tools/radio_model.hpp`), applied to what each station radiates, before the band:

| Option | What |
|---|---|
| `--radio[-a\|-b] P` | `bench`: A sends as the IC-7300 was heard, B as the FT-817 was (the two calibrated paths); `ic7300` / `ft817`: that path on the station(s); `none`: off (default). `SIMPLEX_RADIO=P` in the environment does the same |
| `--radio-comp[-a\|-b] ATT,DEC,DEPTH` | envelope-following gain (ALC / AGC kind): a detector with attack/decay ATT/DEC ms; the gain is (detector / its mean)^−DEPTH, so DEPTH 1 holds the smoothed envelope flat |
| `--radio-gate[-a\|-b] ATT,DEC,THR,N` | downward expander on a detector (ATT/DEC ms): gain 1/(1+(T/d)^N), T THR dB below the loudest envelope that transmitter has sent |
| `--radio-expand[-a\|-b] THR,N` | the same law on the instantaneous envelope (AM/AM expansion, as a class-AB stage near cut-off) |
| `--radio-wander[-a\|-b] DB,HZ` | a slow random gain, rms DB, one-pole bandwidth HZ |
| `--radio-noise[-a\|-b] DB` | noise carried on the transmission, DB below its mean keyed power (a floor no S/N improves) |
| `--radio-filter[-a\|-b] ic7300\|ft817\|none` | the measured \|H(f)\| and group delay of that path (adds a fixed 10 ms latency) |

The parts override a preset's. The S/N options are still set against what the
transmitter radiates, now after its radio path. The calibrated paths (fitted to
the recordings' waveforms, then tuned on block SNR; how, and what is measured and
what inferred: `wip/snr-results/radio-model-2026-12-15.md`):

- **ic7300**: compressor 0.75 / 17 ms, depth 0.95; wander 1 dB at 20 Hz; filter.
- **ft817**: expansion 8 dB below the peak, n 2.4; gate 0.3 / 1 ms, 12.1 dB below
  the peak, n 2.6; filter.

Block SNR (median, decoded blocks) on a clean channel at the bench's in-band S/N:

| Path, S/N | | SL5 | SL7 | SL8 (16-QAM) | SL5 / SL8 with GQTOR_DDROW |
|---|---|---|---|---|---|
| IC-7300 → FT-817, 23.5 dB | bench | 14.4 | – | 14.4 | 17.0 / ~17 |
| | `--radio ic7300` | 14.8 | – | 14.0 | 17.6 / 16.2 |
| | linear (no radio) | 22.5 | 22.5 | 22.5 | – |
| FT-817 → IC-7300, 17.2 dB | bench | 11.7 | 11.7 | 8.4 | 12.6 / 9.0–9.5 |
| | `--radio ft817` | 10.7 | 11.4 | 8.6 | 12.0 / 9.0 |
| | filter only | 16.2 | 16.2 | 15.8 | – |

The model reproduces the level, the FT-817 path's 16-QAM penalty (~3 dB) and
what GQTOR_DDROW gets back, not the cause: where in the two radios this happens
(transmitter ALC or power stage, receiver AGC or DSP) the bench could not tell.

### The noise floor is fixed

Since 2026-12-06 the simulator's noise is a constant floor, as on a real band: with
`--snr` it is set against the far transmitter's mean keyed power over the run (so the
average S/N is the one asked for), with `--pep-snr` against a tone at its peak.
Before, the channel set the floor against each 6.7 ms block of the signal as
received, so the noise followed a fade down and back up (flat fading never lowered
the S/N, which flattered every fading preset), and between transmissions it
vanished, which hid a real receiver bug (a noise-floor tracker that read digital
silence). Results from before that date are on the old floor; `--rel-noise`
reproduces it. It needs atmos with `Channel::noise_ref_power` (commit 4ac92af) for
the fading presets.

**The band is there between transmissions, and carriers and combs are steady**
(2026-12-06, atmos 38b469a). The fixed floor above did not actually reach the
receivers between bursts: atmos clipped at 8 times "the signal RMS", taken from each
64-sample block, and in the first silent block after a transmission that came from
the filters' residue, so the clip collapsed and pinned the noise floor, the comb and
the carriers to almost nothing until the next transmission. Carriers and combs
(`--cw`, the presets' combs) also rose and fell with every fade and symbol, which no
real interference does. simplex-sim now gives atmos a fixed reference for them, the
far transmitter's mean keyed RMS over the run, so "AMP times the signal RMS" is a
steady tone; atmos's own block-anchored mode now falls at most ~3 dB per second.
Every measurement before this, P3's included, was on the old channel; under static
and interference they moved the most. The Makefile now rebuilds the simulators when
atmos's headers change (it did not, and runs went on with a stale binary).

**Prefer `--pep-snr` for comparisons between modes or ladders.** With `--snr` the
reference is the transmitter's average power over the run, and that depends on
which modes it happened to send: a GQTor link that spends more time on its clipped
robust rungs (more average power at the same peak) gets more noise on every rung.
A change to the ladder then moved every rung's noise by 1–2 dB, and an A/B
comparison measured that instead of the change (found 2026-12-06). The peak is the
same for every burst, and it is what a rig is limited by.

### Recording real band noise for `--noise-file`

Receive only; nothing is transmitted. Tune the rig to a quiet spot on a band you
use (no signal in the passband), USB, the usual data filter (2.4–3 kHz) and AGC
as you would run it, and record what the sound card hears for a few minutes.
Any WAV will do (a recording program's default, 44.1 or 48 kHz, mono or stereo):

```
arecord -D plughw:CARD=<card>,DEV=0 -f S16_LE -c 1 -r 48000 -d 300 band-noise.wav
signum-simplex start --sim-args "--noise-file band-noise.wav --pep-snr 15"
```

(`arecord -l` lists the cards.) Do not normalise or filter the file: its level
does not matter (the simulator sets it), but its spectrum and its impulses are
the point.

**How its level is set.** "S/N in 3 kHz" for a recording means its power in
300–3300 Hz, measured through a filter whose noise bandwidth (2522 Hz) is
corrected for, so a recording of white noise gives the same result as the
synthetic floor (checked 2026-12-06: GQTor 37,700 against 38,400 characters per
minute, P3 21,100 against ~22,000, clean 14 dB, 3 runs). A recording that came
through a rig's 2.4 kHz filter has all its power inside that band, so at the same
setting it is about 1 dB denser where the signal is than white noise; that is how
the receiver hears it on the air.

**First recordings (2026-12-06, 21:16-21:35 UTC, an IC-7300 on 80, 40, 30, 20, 17 and
15 m, 3 kHz filter, receive only).** All six are close to white Gaussian noise: kurtosis
3.0-3.2 (Gaussian is 3.0; 80 m 3.7, slightly impulsive), passband ripple 1-2 dB, and
0.4-0.5 dB denser in GQTor's 500-2700 Hz than the 3 kHz rule assumes. On a clean
channel 20 dB below the peak (3 runs each), GQTor ran at 54,200-56,700 characters per
minute on the 80, 40 and 20 m recordings against 60,300 on the synthetic floor, the
link sitting at a rung boundary where half a dB moves it; P3, at its top level there,
was unchanged (34,100). No mitigation switched itself on (no lines found, no static
blanked). An afternoon band with no storms and no power-line noise: recordings with
static crashes or a comb are still needed to check those features against real noise.
**New Mexico, 2026-12-13 (3590, 7103, 14100, 28120 kHz, 150 s each, IC-7300 USB 3 kHz,
AGC MID, NB off; heavy local noise, S9+3 on 80 m, thought to be Christmas lights).**
Loud, but not impulsive: after a 300-2700 Hz filter, kurtosis 3.05-3.71, no envelope
excursion more than 15 dB over the median on any band in 150 s (the highest 11-14 dB,
what Gaussian noise of that length reaches), the power steady within ±0.3 dB a second.
80 m's envelope is modulated at 120 Hz and its harmonics, but weakly (0.4 dB folded);
every band has two steady carriers 1000 Hz apart, ~16 dB under the noise power. The
simulator's impulsive presets look nothing like this: through the same filter NVIS has
kurtosis 6-12, 140-210 excursions a second more than 15 dB over the median, and its
impulses add 13-18 dB of in-band power over the floor its S/N names; noisy urban and
residential are similar. These recordings are the clean preset's Gaussian floor, which is
what they should be played as (`--noise-file`, `--noise-start seed`). Lightning static has
still not been recorded. What GQTor does on them: [GQTor](gqtor.md), "Real band noise".

A noisy time of day (local power-line noise, static from distant storms) is the
useful case. Several recordings from different bands and times are better than
one long one.

`--freq-offset` and `--ppm` model the two radios, not the band, so they work
in a plain build too. Real rigs differ by a few Hz (with TCXOs) to 50 Hz or
more; sound cards by tens of ppm. Before 2026-12-05 every simulated link had
both radios on exactly the same frequency, and GQTor turned out to have no
frequency-offset correction at all: 5 Hz cost it 40 % of the text and 10 Hz
broke it.

**The simulated station is not real time, and P3 must not notice (fixed 2026-12-07).**
Over the simulator's FIFO link a station decodes in no simulated time, so code that in
real time polls for a decode to finish instead looked at a fixed moment. P3's caller
looked at each packet at 0.92 s, where the real-time station acts at ~0.86 s, as soon
as the decode is ready. Whenever its answer fell due before 0.92 s (a caller with a
radio offset, under flutter) every answer went out 22 ms late with its start cut off,
and P3 set-up failed links the station on air would not. Polar flutter 25 dB, P3 only,
4 seeds: at +50 Hz 1 of 4 runs delivered before, 4 of 4 after; at ±25/−50 Hz 3 of 4 →
4 of 4; the P3-to-GQTor upgrade path under flutter with ±50/100 Hz offsets 3 of 12 → 12
of 12. Results with P3 under flutter and an offset from before this date understate P3.
Still failing: polar flutter
at +100 Hz, P1 call set-up (2 of 4 runs never got past it).

The P1 caller's early read of an answer (fix 78) runs in real time only, so over the FIFO link
the misreading it guards against (the called station's P3 accept read three bits early, as
"P1 only") reached the caller in the simulator; fix 283 (2026-12-10) guards both paths.

**A seed does not make a run repeatable.** `--seed` fixes the channel, but the two stations
start at slightly different moments against it, so the same seed and offset can connect at
4 s in one run and fail at 120 s in the next (polar flutter 25 dB: one build, the same 96
seed/offset pairs twice, 3 and 9 links that connected and delivered nothing). Compare arms by counts over
many links run the same way, never seed by seed. For seed-by-seed comparisons use the deterministic link below.

The lookahead matters whenever the channel fades: the fading needs the
signal's quadrature part, which needs a few milliseconds of signal *after*
each sample. Without it (`--lookahead 0`, the behaviour before 2026-12-05)
the channel itself adds distortion about 27 dB below the signal on every
fading preset, whatever `--snr` says; with 128 samples it is about 58 dB down.

### Deterministic runs (`--det`, 2026-12-19)

A real-time link is not a function of its seed. The stations run against the wall clock: when a decode finishes,
when the driver's typing reaches the terminal and when a timer looks at a result all depend on thread scheduling
and machine load. A burst keys tens of milliseconds earlier or later, meets a different stretch of fading and noise,
and from then on the two runs are different links. Measured (minime, one binary, seed 7201, 7 runs each, 200 s):
clean 25 dB 90,729-94,092 chars/min (sd 1.6 %), noisy urban 25 dB 11,506-14,375 (sd 7.6 %), NVIS 10 dB
2,448-5,195 (sd 26 %, a factor 2.1). Every run is the same until the caller collects the answer to its call: that
look finished 11.15 s into one run and 11.30 s into another, so the first data burst keyed at 11.35-11.80 s, and the
runs differ from there (wip/snr-results/detsim-2026-12-19.md).

`--det` makes the link a function of the seed, the binary and the options only:

```
python3 tools/detlink.py . TAG --preset nvis --sim-args "--pep-snr 10 --seed 7201" --chars 60000 --secs 200 \
    --textfile /usr/share/common-licenses/GPL-3 -- --mylevel 4 --gqtor-call always
signum-simplex start --preset nvis --sim-args "--pep-snr 10 --seed 7201" --det -- --mylevel 4 --gqtor-call always
```

`tools/detlink.py` takes the arguments of the real-time link scripts, starts `signum-simplex --det` itself, drives
the link and prints the same result line plus `sim_s`, `wall_s` and `speed` (audio seconds a wall second). The
second form starts the stations for a driver of your own.

- **No real time.** The stations run without `--pace`, as fast as the computer allows, still in lockstep with
  `simplex-sim` sample by sample.
- **Decodes on the sample clock.** Every task a station would give its worker threads runs at once, in the
  station's own thread, when it is submitted (the work inside a decode is still spread over cores as usual). A
  GQTor look's result is seen at the first look at least MS ms of audio after its launch (`--det MS`,
  `--det-decode-ms MS`; default 250 in both scripts, 0 in `signum --det-ctl` itself); every other result at the
  first look. A slow decode costs wall time, never link time.
- **The terminal on the sample clock.** The stations have no pty; every 0.1 s of audio each stops and exchanges its
  terminal with the driver over two FIFOs (`signum --det-ctl PREFIX`: `PREFIX.out` "S sample bytes" + the output,
  `PREFIX.in` "G bytes" + the typing, or "Q" to stop).
- **Random choices seeded.** The retransmit back-off (`GQTOR_RETX_JITTER`) is seeded from the call sign.
- **No VARA or ARDOP listeners** in the stations it starts (`--vara 0 --ardop 0`): two stations racing for the same
  port wrote different logs.

The real-time path is unchanged; `--det` only takes effect with `--det-ctl`. Both stations must be built with it
(`--bin-b` with an older release does not work). The one field that still differs between runs is the wall-clock
time printed in the terminal's "RECEIVED ... HH:MM:SS" line; it is display only.

**Which decode delay.** In real time a GQTor look takes 160-450 ms (median on the build VM), p90 280-1,770 ms,
longest 9 s under static. The delay sets how often the receiver can look, and with it the link's timing:

| delay | clean 25 dB | noisy urban 25 dB | NVIS 10 dB |
|---|---|---|---|
| real time, mean of 7 runs (spread) | 91,873 (± 1.6 %) | 12,724 (± 7.6 %) | 3,717 (± 26 %) |
| 0 (an infinitely fast computer) | 92,545 | | 3,593 (0.35 x real time) |
| 250 (the default) | 86,957 (−5 %) | 12,188 (−4 %) | 4,202 (+13 %) |
| 500 | 78,261 (−15 %) | 7,323 (−42 %) | 4,553 (+22 %) |

(chars/min, seed 7201, one det run each, as it is the same every time). 0 tracks real time on a clean channel, but
on static each look costs a second or more of CPU and the receiver looks every 30 ms, so the link runs slower than
real time. 500 looks too seldom: noisy urban loses 42 %. 250 is within the real-time spread on all three.
A change that makes decoding slower or faster is invisible to a det A/B: test that one in real time.

**What it buys, and what it does not (measured 2026-12-19).**

- **Repeats are byte-identical.** Every station log, the keying log and the delivered text match: four runs each
  on clean 25, noisy urban 25 and NVIS 10, and the same runs on two machines (Ubuntu and Debian).
- **A no-op arm reads exactly 0.** A change that never alters a decode leaves the link identical, seed by seed.
  GQTOR_ARC_WIN=0 against the default on clean 30 dB: 12 of 16 seeds byte-identical. It touched 4 links, all
  worse, −1.55 % ± 1.44 overall.
- **Both arms run the same link until the change first alters a decode.** A comparison of the two arms'
  keying logs shows where: 119 s into one NVIS pair, 64 s into a noisy urban pair. From there it is a different
  link.

That last point limits what det mode does for small S/N changes on fading channels. Raising the S/N by 0.5 dB
changes some decode, and the rest of the link is then a different draw. 16 paired seeds, the default delay:

| channel | +0.5 dB change ± se | paired sd | better / worse / same |
|---|---|---|---|
| clean 14 dB | +0.06 % ± 0.14 | 0.6 % | 2 / 1 / 13 |
| noisy urban 25 dB | +2.3 % ± 2.2 | 8.7 % | 10 / 6 / 0 |
| NVIS 10 dB | +14 % ± 9 | 36 % | 10 / 5 / 1 |

The paired sd on fading channels is about what the real-time no-op spread already was (10.7 % and 37 %). Det mode
removes the scheduler's noise, not the channel's sensitivity to burst timing.

A 0.3 dB change, scaled from these, needs about 160 seed pairs on noisy urban and 75 on NVIS at 2 se. A real-time
A/B needs about 250 and 80. Use det links:

- to prove a change is a no-op;
- to find the exact seed and moment a change first acts;
- for clean-channel A/Bs, where the paired sd falls from ~2.3 % to 0.6 %.

For decoder S/N gains on fading channels, compare decoders on the same recorded bursts instead: next section.

### Decoder A/B on recorded bursts (`GQTOR_CORPUS`, `tools/gqtor-corpus`, 2026-12-20)

A link A/B cannot see a receiver change of a few tenths of a dB on a fading channel: the first decode the change
alters makes the rest of the link a different draw. A corpus A/B decodes the same received audio twice instead,
once per receiver variant, look by look, as the station decoded it, and counts the blocks each variant gets right.

**Recording.** `GQTOR_CORPUS=DIR` on a det link (the two stations of `signum-simplex --det` or `tools/detlink.py`)
makes each station write, indexed by its own sample clock:

| file | what |
|---|---|
| `CALL.rxin` | int16 a sample: the channel's output as the station got it, before its own receive mute |
| `CALL.mute` | a byte a sample: 1 where the receiver was muted (it heard 0) |
| `CALL.tx` | int16 a sample: what it transmitted |
| `CALL.looks` | every link-receiver decode (`gqtor_rx_poll`): window, candidates, maxb, the station's memory generation and flags at launch ("B"), and its result ("E": rung, blocks, every CRC-good block's info bits) |
| `CALL.txlog` | every GQTor burst it put on the air: first sample, length, rung, layout, each frame's info bits. The peer's ground truth |

It costs nothing when unset, records nothing in real time (the sample clock is only repeatable in det mode), and
the listen monitor's passive stations do not record. About 4 MB a 120 s link with `zstd -3` (most of it the
receive audio). The tools read `FILE` or `FILE.zst`.

**Replay.** `build/gqtor-corpus` (`make tools`) replays every look of every station given, in order:

```
GQTOR_CPE_LS=1 SIGNUM_COMPUTE_THREADS=0 build/gqtor-corpus -j 6 corpus/*/TESTA corpus/*/TESTB > cpels.rep
build/gqtor-corpus --check -j 6 corpus/*/TESTA corpus/*/TESTB > base.rep     # baseline + fidelity check
```

Each look decodes the same slice of `rxin` (mute applied) through `find_decode_burst_auto` with the station's
candidates, maxb, dense/long-CP/OFDM-first hints, rest-of-burst reader and repeated-CALL check, and with the line,
chase and offset memories the station had: fresh at each link start (the recorded generation), carried from look
to look within it. So memory ARQ, the impulse suppressor and every receive-side `GQTOR_*` switch act as in the
station, under whatever environment the replay is given. One station is one task (`-j` stations at once, each in a
fresh thread so the decoder's thread-local state starts as the station's did). `--check` compares every look with
the station's own "E" line: rung, samples consumed and every decoded block must match. `--rx SUF` decodes
`CALL.rxin.SUF` instead (a re-run channel, below), `--limit N` the first N looks.

**Fidelity (measured 2026-12-20).** The baseline replay of the whole corpus below, 20,621 looks, reproduced the
stations' decodes exactly (0 mismatches), the part replayed on minime (Ubuntu, gcc 13) as well as on the build VM
(Debian, gcc 14) where the links ran. Two baseline replays are byte-identical, and so is a no-op arm (an
environment that changes nothing: 2,513 looks, 0 differences).

**Statistics.** `tools/gqtor_ab.py compare CORPUS BASE.rep ARM.rep [--cal CAL.rep] [--min-bursts N] [--by snr]`
matches each burst the peer sent (its `txlog`, shifted by the channel's 256-sample latency) with the looks that
covered it, and a decoded block with a sent frame by block index and info bits. Per channel (the link's preset)
and level, and for all data levels together ("data"): bursts, blocks, bursts found, blocks decoded by each arm,
the difference with a 95 % interval from a bootstrap over station recordings (a link's looks are not independent:
memories and the fade tie them together), the bursts where the arm decoded more or fewer blocks with an exact sign
test, and CRC-good frames the peer never sent (false decodes).

**Turning blocks into dB.** `gqtor_ab.py rechannel CORPUS SUF DB [-j N]` re-runs every link's channel:
`simplex-sim` on the two recorded transmit streams with the link's preset, seed and options and its `--pep-snr`
moved by DB, into `CALL.rxin.SUF.zst`. The channel is a function of the two transmit streams, so the same fades and
the same noise come back, scaled: at DB 0 the re-run equals the recording sample for sample from the first link
look on (checked on clean, noisy urban, NVIS and the bench radio model). A replay with `--rx r03` of a +0.3 dB
re-run is the calibration arm: with `--cal`, compare converts an arm's difference into dB (difference / the
calibration's difference x 0.3; crude: it assumes the block count is linear in S/N over a few tenths of a dB) and
gives the minimum detectable effect (2.8 x the calibration's bootstrap standard error, in dB: 5 % two-sided at
80 % power).

**Transmit-side switches.** A switch that changes the waveform (`GQTOR_CLIP_LO`, `GQTOR_CLIP16`, `GQTOR_CLIPHI`,
`GQTOR_LONGCW`) cannot be judged on the recorded audio. `gqtor-corpus --resynth SUF` makes every burst a station
sent again from its frames under the replay's environment into `CALL.tx.SUF` (with the station's own environment
every burst comes out sample for sample as recorded), `gqtor_ab.py rechannel CORPUS SUF 0 --tx SUF` runs the same
channel on it, and `gqtor-corpus --rx SUF` with the same environment decodes it (most of these must be set at both
ends). The bursts keep their recorded timing, so the comparison is still paired on the same fades and noise; what
it cannot show is a link that would have chosen another rung.

**What it measures, and what it does not.** It counts the blocks that real link traffic loses: the bursts sit
where the link's own rung choice put them, mostly with margin, so a block-level threshold gain (single blocks at
a fixed S/N) shows up diluted, in proportion to how much of the traffic sits near the edge. It cannot see a change
to capture, timing, the controller or the reply timers (`GQTOR_ROBUST_CAP`, `GQTOR_FRESH`, `GQTOR_LOOK_STEP`,
`GQTOR_CTRL_PRIOR`, ...): the look windows are the recorded ones. A memory-ARQ gain (`GQTOR_CHASE_TONES`) shows
only on the retransmissions the recorded link happened to make. And a change that makes decoding slower or faster
is invisible, as in det mode.

**The corpus of 2026-12-20** (169 det links, `--mylevel 4 --gqtor-call always`, 23,679 decodes, 0.8 GB, 1.5 GB
with the +0.3 dB re-run): clean 14/25, residential 25, noisy urban 25, NVIS 10/25 and the bench radio model at
30 dB, each at −2/0/+2 dB and 3 seeds, 120 s; clean capped at each level SL5-SL14 (`GQMax`) 1 dB under and over
its burst threshold, and SL12-SL14 again at +0/+2 dB with 400,000 characters; residential and NVIS capped at
SL6-SL8; the M-FSK floor (`GQMin 1;GQMax 5`) at clean −3 to −16 dB and NVIS −4 to +4 dB, 200-600 s. The recipe
(`genjobs.py`, `corpjob.sh`, `runner.sh`) is in wip/snr-results/replay-tools/. A replay of the 139 main links takes
about 25 minutes on 5 cores of the build VM (`GQTOR_LDPC=spa` 2.7 times that); the M-FSK floor costs about 0.8 s
of CPU a look.

What it can resolve there (the +0.3 dB re-run, all data levels together): the sign test detects +0.3 dB on
clean (37 bursts better, 0 worse), NVIS (31/2), residential (18/3) and the bench radio model (11/1), not on noisy
urban (7/3: the corpus has 9 noisy urban links, and they spend their bursts away from the edge). The minimum
detectable effect is 0.20 dB on clean, 0.25 NVIS, 0.33 residential, 0.36 bench, 1.6 noisy urban; per level
0.3-0.7 dB where a level has a few hundred blocks. The floor's MF1-MF4 bursts number only 5-60 a level (a floor
link moves a block every few seconds): too few to judge an M-FSK switch. Those links ran `GQMIn 1`, where three
turnaround faults kept them slower than the floor allows (fixed 2026-12-20: gqtor.md, "The M-FSK floor's turnaround").

Results on the receive-side switches of 2026-12-19 and the undecided list (blocks decoded against the default, all
data levels of a channel together; better/worse bursts; sign test; wip/snr-results/replay-2026-12-20.md has the
per-level tables):

| switch | bench | clean | NVIS | residential | noisy urban |
|---|---|---|---|---|---|
| `GQTOR_DDIMP=2` | +9, 7/0 | +6, 2/0 | **+114, 88/1, p 3e-25** | **+28, 14/0** | **+22, 11/0** |
| `GQTOR_LDPC_LAYER=1` | **+19, 13/1** | **+11, 8/0** (SL13 +54, 15/1) | **+11, 13/2** | +13, 12/4 | +3, 3/0 |
| `GQTOR_DDROW=1` | **+23, 21/0** | −1 | 0 | 0 | 0 |
| `GQTOR_CLIP_LO=4.5` (both ends) | +2 | −8, 5/7 | **+36, 40/6** | +5 | +21, 16/6 |
| `GQTOR_ARC_WIN=2` | +5 | +1 (SL13/14: **+29, 15/2**) | 0 | 0 | 0 |
| `GQTOR_CPE_LS=1` | +6 | +14, 10/2 (p 0.04) | +5 | +6 | −2 |
| `GQTOR_LOGMAP=1` | +8 | +9 (SL12-14: −40, 4/7) | +3 | +12 | +2 |
| `GQTOR_ARC_WIN=1` | **−30, 4/34** | −90 | −48 | −4 | −20 |
| `GQTOR_ARC_WIN=0` | 0 | SL11 **−108 and −86 (two link sets), 2/15, p 0.007** | 0 | 0 | 0 |
| `GQTOR_CPE_MAX=0.35` | 0 | −7, 0/4 | **−12, 1/13** | −5 | −13, 0/7 |
| `GQTOR_LDPC=spa` | **−91, 0/54** | −17, 14/37; acks −48 % | −3 | +1; acks −12 % | −13, 4/17 |
| `GQTOR_MITIGATE=1` | **−72** | **−470, 0/51** | −46 | −59 | +35, 34/23 |
| `GQTOR_CHASE_TONES` package, `GQTOR_MFSK_ANCHOR`, `GQTOR_MFSK_METRIC=1` | 0 | 0 | MF5 +8 (METRIC) | 0 | 0 |

Bold: p < 0.01 and a 95 % interval that excludes 0. Known effects came out as known: `GQTOR_ARC_WIN=0` loses the
SL11 blocks the default was made to recover, and `GQTOR_DDROW` gains on the bench radio model only.

A second corpus (2026-12-20, 184 links, 25,735 decodes, the codes of `GQTOR_PROTO=7`, 30 noisy urban links) decided
four receiver switches (`GQTOR_DDIMP`, `GQTOR_LDPC_LAYER`, `GQTOR_ARC_WIN=2`, `GQTOR_DDROW`), now on by default:
gqtor.md "Four receiver switches on by default". The +0.3 dB re-run there still moves noisy urban both ways (27
bursts better, 24 worse): that channel gives a sign test but no dB scale.

### Keying timeline

`signum-simplex` leaves `simplex-sim`'s log in its run directory
(`$XDG_RUNTIME_DIR/signum-simplex-<uid>/sim.log`). It prints a compact timeline
— `.` idle, `A`/`B` one station keyed, `X` a collision — plus, every few seconds,
the receive energy delivered each way and a running collision count. A healthy
clean-channel contact alternates `A`/`B` with `coll=0`; collisions or a stuck
`A`/`B` point straight at a turn-taking fault.

## The optional atmosphere

The simulators build **clean with no external dependency** out of the box; a
clean simplex channel plus `--snr` white noise covers a great deal. The
realistic HF atmosphere comes from
[atmos](https://github.com/jfrancis42/atmos) (impulsive and
atmospheric noise, QRM, multipath, fading, front-end effects — the same engine
GQTor was developed against), and is turned on at build time:

```
./configure --enable-hfsim                 # headers at ~/Dropbox/build/atmos/include
./configure --hfsim-include=/path/to/atmos/include
make tools                                 # builds build/simplex-sim (+ build/hfsim-bridge)
```

`make tools` is separate from `make` — the simulators are never required to
build or run Signum itself. Without `--enable-hfsim` the tools still build and
run; they just offer the clean channel and `--snr` only.

`simplex-sim` can also be used directly (any two programs that speak Signum's
lockstep FIFO link — `--audio-in`/`--audio-out`); `simplex-sim --help` lists its
options (block size, latency, VOX hang and threshold, scale, seed).
