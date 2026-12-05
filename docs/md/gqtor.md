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
  convolutional code), with **incremental-redundancy ARQ** (a retransmission
  sends fresh parity rather than a plain repeat).
- **Higher-order modulation** (up to 64-QAM) for speed when conditions allow,
  and a very robust low end for when they don't.
- **Per-carrier adaptive bit-loading** — more bits on strong carriers, fewer or
  none on faded ones.
- **Fade tracking** — the receiver interpolates each carrier's channel estimate
  across the frame's pilots, so the equalizer follows a fading channel instead
  of assuming it stands still. This is the single biggest real-world robustness
  win (on by default; `GQTOR_NO_HINTERP` reverts to a static estimate).
- **Per-carrier carrier cancellation** — an automatic notch for a steady QRM
  carrier that would otherwise dominate a tone (on by default). Additional
  time-domain **impulse blanking** (QRN) and frequency-domain notching are
  available opt-in (`GQTOR_MITIGATE`); they showed only marginal benefit in
  simulation and are off by default pending on-air measurement.
- **Modern compression** of the payload (shared with Signum's other modes).
- A **wide adaptive speed ladder** that the link climbs and descends with
  conditions, from a "get-through-no-matter-what" floor to a high-speed ceiling.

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
- **`GQMax N`** caps the GQTor speed level at **SL N** (`GQMax 0`, the default,
  is no cap; the slowest usable cap is SL5). It limits the ladder this station
  offers, so both ends stay at or below it — the lower of the two stations' caps
  wins. It takes effect from the **next** link (the ladder is agreed once per
  link). Also a **GQMax** field on the Configure tab and the `gqmax` settings key.
- **Chat mode** (`GQChat 1`, or the **GQChat** toggle on the Configure tab; off by
  default): a low-latency profile for interactive keyboard-to-keyboard work. When on,
  an upgraded link is held at a **robust** rung (good sensitivity, lower latency)
  instead of climbing to the fastest — responsiveness and SNR over raw speed, which is
  what chat wants. Off (the default) is the bulk/throughput profile: the link climbs to
  the fastest rung the channel allows.

  > **Set chat mode before the link upgrades to GQTor.** The rung is chosen once, when
  > the link upgrades, from each station's chat setting at that moment, and **both
  > stations should have the same setting**. Toggling GQChat *after* a link has already
  > upgraded does **not** change that link's rung (and a mismatch between the two ends
  > is not yet reconciled). Set it the way you want before connecting (or before the
  > upgrade), or drop and remake the link to change it. Coordinated and mid-link rung
  > changes are planned.

## Speed levels

Like PACTOR, GQTor presents a set of speed levels **SL1 … SL _N_** in the console,
GUI and LCD. The levels are negotiated: two Signums agree on the set they both
support, so an older and a newer Signum interoperate on the levels they share.
The link adapts automatically (fastest level the channel will carry; backs off on
failures), or you can cap it with `mylevel`.

### The speed-level ladder

> **SL1–SL4 are work in progress and disabled in this release.** The deep, slow,
> highly-coded "weak" rungs are not usable by the connected ARQ yet (SL1 leaves no
> room for a data frame after the header; SL2–SL4 are slow enough that one
> frame-plus-ack round-trip can outlast the link's no-progress watchdog) and they
> are the most demanding to decode in real time. They remain in the table below for
> reference and for the roadmap deep-floor work, but the **advertised, usable ladder
> is SL5–SL12**. (Developers can re-enable them with `GQTOR_WEAK_RUNGS=1`.) A
> dedicated −24 dB deep-floor waveform is the roadmap item that will make the deep
> end real.
>
> **Pi 4 (and similar) real-time note.** The slower rungs' continuous correlator and
> end-of-frame LDPC can outrun a Raspberry Pi 4's CPU budget, so GQTor's low end may
> not keep up in real time on such hardware. Decode-path optimisation and automatic
> per-rung capability-gating (drop any rung this machine can't run) are planned for a
> later release; until then, run GQTor's faster rungs on constrained hardware.

Every GQTor waveform uses carriers spaced **100 Hz** apart, a pilot symbol every
**6** data symbols for channel tracking, and a **9600 Hz** sample rate. The OFDM
symbol is a fixed **12.5 ms** (120 samples, including a 20 % cyclic-prefix guard
against multipath) → **80 symbols/s per carrier**, the same for every rung; the rungs
differ by carrier count, constellation and code rate, not by symbol rate. Each frame
on the air is a **100 ms chirp preamble** (for detection and sample timing) followed
by one LDPC code block. The ladder runs from a deep, slow, highly-coded BPSK floor
(SL1) to a wide, lightly-coded 64-QAM ceiling (SL12):

| SL | Modulation | Carriers | Code rate | Payload/frame | Cycle (on-air) | Sustained net | Compressed English | Target sensitivity (2500 Hz) |
|----|-----------|---------:|----------:|--------------:|---------------:|--------------:|-------------------:|:----------------------------:|
| SL1  | BPSK   |  2 | 1/24 |  45 bits | 8.00 s | 5.6 bps   |   1.4 char/s | ~ −20 dB \* |
| SL2  | BPSK   |  2 | 1/12 |  90 bits | 8.00 s | 11 bps    |   2.8 char/s | ~ −19 dB \* |
| SL3  | BPSK   |  2 | 1/6  | 180 bits | 8.00 s | 23 bps    |   5.6 char/s | ~ −16 dB \* |
| SL4  | BPSK   |  4 | 1/4  | 270 bits | 4.06 s | 67 bps    |    17 char/s | robust |
| SL5  | BPSK   |  8 | 1/2  | 504 bits | 1.96 s | 257 bps   |    64 char/s | general |
| SL6  | QPSK   | 12 | 1/2  | 504 bits | 0.74 s | 683 bps   |   171 char/s | general |
| SL7  | QPSK   | 16 | 3/4  | 756 bits | 0.59 s | 1.29 kbps |   322 char/s | general |
| SL8  | 16-QAM | 18 | 1/2  | 504 bits | 0.33 s | 1.55 kbps |   388 char/s | ~ P3-class |
| SL9  | 16-QAM | 18 | 3/4  | 756 bits | 0.33 s | 2.33 kbps |   582 char/s | ~ P4-class |
| SL10 | 64-QAM | 18 | 2/3  | 672 bits | 0.26 s | 2.56 kbps |   640 char/s | fast |
| SL11 | 64-QAM | 20 | 5/6  | 840 bits | 0.25 s | 3.36 kbps |   840 char/s | fast |
| SL12 | 64-QAM | 22 | 5/6  | 918 bits | 0.25 s | 3.67 kbps |   918 char/s | ceiling |

- **Cycle (on-air)** is the real airtime of one frame: the 100 ms chirp preamble plus
  pilots plus the data block. **Sustained net** is the steady-state payload rate when
  frames are sent back-to-back — one chirp per frame — so it is the realistic
  throughput of a continuous transfer in one direction. The chirp is a fixed 100 ms,
  so it costs almost nothing at the slow rungs but a large fraction of each short
  frame at the fast rungs (which is why SL12's sustained rate is well under its raw
  64-QAM channel rate). This figure does **not** subtract the stop-and-wait ARQ ack
  turnaround, so a real connected link runs somewhat below it.
- **Compressed English** is the plaintext delivery rate with Signum's text
  compression on, using the **measured PMC ≈ 2×** ratio on English (shared with the
  P2/P3 modes) over 8-bit characters. A planned **session-streaming** compressor
  (≈ 7–9× on running text, not yet shipped) would raise this several-fold — that is
  the lever behind the "effective ~19–20 kbps" ceiling figure below.
- **\*** The SL1–SL3 sensitivities are measured in simulation (AWGN, 2500 Hz
  reference) at a longer n = 6144 code block; the shipped rungs use n = 1080 for a
  shorter cycle, so the on-air floor will be a little shallower. Every other figure is
  a projected design target. Code rate is the dominant floor lever (each halving buys
  ≈ 3 dB), but the return saturates near −20 dB, so an even deeper rung toward
  JS8Call-class (≈ −24 dB) needs pilot-overhead and block-length tuning that is
  **in development** (not shipped).

## Performance (projected — design targets, not yet on-air-verified)

| | throughput |
|---|---|
| **Floor** ("get through") | very slow, but reaches toward **JS8Call-class** sensitivity |
| **Typical** | adapts with conditions; targets **~2× PACTOR-4** on good paths |
| **Ceiling** | gross **~10–12 kbps** (excellent conditions); **~19–20 kbps** effective on compressible traffic with compression |

These are modelling/simulation targets. Real HF is always worse than simulation;
on-air figures will be published once measured. (For context, Signum's P3 measures
about 3.1 kbps on a clean link.)

### Measured over the simplex (half-duplex) simulator — alpha

Early end-to-end numbers between two real stations over a clean half-duplex
channel (payload is carried **uncompressed**, so these are true channel rates):

| rung / window | delivered |
|---|---|
| SL5 (the robust entry rung), stop-and-wait | ~10 B/s (~80 bit/s) |
| SL12 (fastest rung), stop-and-wait (`GQWindow 1`) | ~46 B/s (~370 bit/s) |
| SL12, 8-block window (`GQWindow 8`) | ~308 B/s (~2.5 kbit/s) |

The **multi-block window** is what makes a fast rung worthwhile: each over carries
one chirp plus up to *N* coded blocks, so the 100 ms chirp and the half-duplex
turnaround are amortised over *N* blocks instead of one. The window is **automatic
and self-setting by default** (`GQWindow 0`): it is sized by **burst duration** —
enough blocks to pack ~3 s of data into each over — so a fast rung (frame ~0.2 s)
gets the full 8-block window, a mid rung (frame ~1 s) gets 2–3, and a slow rung
(frame ~2 s) stays stop-and-wait. The cap keeps every burst ~3 s, short enough that
it never monopolises the half-duplex channel the way a 10–17 s multi-block over on
a slow rung once did. Both ends compute the same value from the agreed rung, so no
extra signalling is needed; the policy also shrinks the window under a run of
retransmits and grows it back on clean goodput. `GQWindow N` forces a fixed window
for testing. This lifts the mid rungs well above stop-and-wait (≈50–66 B/s at
SL6–SL8 in the simulator at a mid-SNR channel, versus ~4–10 B/s stop-and-wait).

A link **enters** at the robust rung and then **climbs** automatically
(`GQTOR_ADAPT`, alpha, off by default): it steps up one rung on sustained goodput
(tolerant of the odd lost frame, so a real HF rung that drops a frame now and then
still climbs instead of staying stuck at the entry rung), and steps **down** — a
raw step both ends converge on, learning a ceiling so it will not re-attempt an
unsustainable rung — on a no-progress watchdog or a run of retransmits. In the
simulator the link reaches the best rung the channel carries (SL5→SL11 on a clean
path, SL5→SL8 at a mid-SNR path) and windows it. Reaching the ladder's gross
ceiling also needs an even wider top rung (more carriers, higher-order QAM, lighter
pilots on clean paths).

> **Reachability note:** GQTor is entered by upgrading an established P3 link, so on
> a channel too poor for P3 to negotiate the upgrade the link stays on P3 and never
> reaches GQTor — even where GQTor's own robust rungs could carry data. GQTor's
> low-SNR reach is therefore gated by the P3 upgrade handshake, not by its own rung
> floor.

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

## Compatibility and legality

- **Compatibility:** GQTor never goes on the air with a non-Signum station. It is
  negotiated only between GQTor-capable Signums and otherwise falls back to
  P1/P2/P3. Different Signum versions interoperate on the speed levels they share.
- **Legality:** GQTor's data waveform stays within a standard SSB bandwidth
  (≤ 2.8 kHz), within the current U.S. HF data-emission bandwidth limit. As with
  any mode, operate within your licence and local regulations. Encryption, where
  built in, remains **not for amateur use** (see [Encryption](encryption.md)).

See also: [modes](modes.md), [performance](performance.md),
[connections](connections.md).
