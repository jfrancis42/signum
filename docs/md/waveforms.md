# Waveforms and protocols: an engineering reference

This page describes, at the level of an engineer or programmer, what Signum puts on the air and how its
receiver reads it: P1, P2 and P3 (the three generations of the protocol family Signum interoperates with;
the trademark note is in the README's Compatibility section), and GQTor's two waveforms, the OFDM ladder
and the M-FSK floor; P4, which Signum does not implement, is described for comparison. For each it gives the signal, the timing, the framing, the error correction, the ARQ,
the adaptation, and per speed level the bit rates and the S/N it needs.

What it is not: an operating guide ([Modes and speed levels](modes.md), [GQTor](gqtor.md)), or a
specification of the reference firmware. P1, P2 and P3 are described from Signum's own implementation
(`src/modem/signum/p1*`, `p2*`, `p3*`), which was built from the published protocol descriptions and from
measurements of the reference unit's signals, and is bit-compatible with it.

> **GQTor is alpha.** Its waveform may change between versions without notice, and two different
> versions are not guaranteed to work together on GQTor. Every GQTor figure here is from the simulator;
> nothing on this page has been measured on a real HF path (the only over-the-air GQTor runs are a 6 m
> bench with the radios 18 inches apart, [GQTor](gqtor.md#over-the-air-bench-results)).

## How to read the numbers

**Where each number comes from.** Every rate and timing below is either read from the code (the file is
named) or **calculated** from it, and the calculation is shown. Every S/N and throughput figure is a
measurement from Signum's own simulator runs, with its date and source; where none exists the table says
**not measured**. No figure comes from a third party.

**The receiver defaults changed on 2026-12-24.** On that date these receive-side switches went on by
default: `GQTOR_CE2=1` (the channel estimate fitted to each block), `GQTOR_CE2_SNR`, `GQTOR_TCE=2`
(decision-aided channel estimation on a failed block), `GQTOR_BURST_TOL=0.25`, `P3_VFB=2` (a second P3
detection fed by the failed Viterbi output) and the impulse blanking of P2 and P3 (`P3_BLANK`,
`P3_CS_BLANK`, `P2_BLANK` = `soft`). `GQTOR_CHASE2` (GQTor memory ARQ that works across a changed header)
went on on 2026-12-23. **Every threshold and throughput on this page was measured before 2026-12-24**
unless the row says otherwise, so it describes a receiver without those switches; the measured effect of
each is given where it matters. They were measured as gains, so the older figures are, if anything,
pessimistic.

### S/N scales

The sources use four scales. They are not interchangeable, and a figure is useless without its scale.

| Scale | Definition | Used by |
|---|---|---|
| **PEP, 3 kHz** | noise power in 3 kHz against the power of a sine whose amplitude is the transmitter's peak: what a rig limited by its peak power sees (`--pep-snr`, [simulators](simulators.md)) | all link measurements; the GQTor OFDM block thresholds of 2026-12-19 |
| **PEP, 2.5 kHz** | the same in 2.5 kHz: PEP 3 kHz + 0.79 dB (calculated: 10·log10(3000/2500)) | for comparison with figures quoted in 2.5 kHz |
| **ndb** | the M-FSK block harness: white noise of σ = 7000·10^(−ndb/20) over the whole 4.8 kHz against a 7000 peak; by the harness's own conversion, PEP S/N in 2.5 kHz = ndb − 0.17 dB, so PEP 3 kHz = ndb − 0.96 dB (calculated) | the GQTor M-FSK thresholds (`wip` S/N notes, 2026-12-07 to 12-13) |
| **average, 3 kHz** | noise in 3 kHz against the signal's average power | the "white noise, average S/N" column in [GQTor](gqtor.md#the-speed-level-ladder) |
| **Es/N0** | energy per data cell (one modulation symbol on one carrier) over the noise density | code-level thresholds and theory |

For a constant-envelope signal (P1's FSK, the M-FSK floor) PEP and average S/N are the same. For P2, P3
and OFDM the difference is the peak-to-average ratio: P3 peaks about 9-10 dB over its average, GQTor's
clipped rungs 5-7 dB, its 64- and 256-QAM rungs 11-12 dB ([GQTor](gqtor.md#the-link-layer)).

### Simulator channels

The channel names are the simulator's presets (atmos `hfsim/hfchan.hpp`), plus Watterson-only channels in
the block harnesses. "CCIR good / moderate / poor" are two equal Rayleigh paths with the delay and Doppler
spread below.

| Name | Fading | Noise and interference |
|---|---|---|
| white noise (AWGN) | none | Gaussian only |
| clean | none | Gaussian, plus 2 % of samples 20 dB over the floor |
| quiet rural | CCIR good: 0.5 ms, 0.1 Hz | Gaussian |
| residential | CCIR moderate: 1 ms, 0.5 Hz | a power-line comb, light impulses (1 % of samples, 20 dB) |
| noisy urban | CCIR poor: 2 ms, 1 Hz | a strong comb, a carrier at 1500 Hz, heavy impulses (5 % of samples, 25 dB), front-end intermodulation and clipping |
| polar flutter | fast auroral flutter (Doppler spread within ±5 Hz) | light impulses |
| NVIS | two paths 3 ms apart, 0.3 Hz | close-lightning static: 8 % of samples carry noise 29 dB over the floor |
| CCIR moderate / poor | as above | Gaussian (block harness only) |

These are stress-test models, not calibrated paths. Results under static depend heavily on the impulse
blanker, which changed on 2026-12-24 for P2 and P3.

## P1, P2 and P3: the common frame

All three share one ARQ structure. Two stations take turns on one frequency: the **information sending
station** (ISS) sends a packet, the **information receiving station** (IRS) answers within a fixed gap with
a short **control signal**, and the cycle repeats at a fixed period. The cycle is **1.25 s** (short) or
**3.75 s** (P2/P3 long packets); P1's long-path variant is 1.4 s. A packet that fails is sent again; the
receiver keeps the soft values of failed copies and combines them with the next one (memory ARQ). The
control signal acknowledges, asks for a repeat, or asks for a change of speed level, packet length or
direction (break-in). Every link starts with a P1 call, and P2/P3 are negotiated during set-up.

The gaps are short (a P2 callee answers 0.879 s after the start of the burst it answers, its packet having
ended 59 ms earlier: `p2_station.hpp`), so the sound card, computer and PTT latency matter
([Radio set-up](radio-setup.md#ptt)).

## P1

### Signal

Two-tone FSK, **1400 / 1600 Hz** (200 Hz shift, the default tones; `p1_station.hpp` `P1Config`), at
**100 or 200 baud**. Every burst starts with 20 ms of the mark tone. The shift polarity inverts with every
transmission of a station, so a receiver tries both polarities. At 200 baud the tones are 1/T apart, so
Signum detects each bit non-coherently from the two tones' energies over the bit (orthogonal FSK), not
with an FM discriminator.

### Packets and the cycle

A packet is `header (8) + data (N) + status (8) + CRC-16 (16)` bits, sent LSB first (`p1_frame.hpp`):

| Speed | Packet | Data field | Airtime |
|---|---|---|---|
| 100 Bd | 96 bits | 64 bits (8 bytes) | 0.96 s |
| 200 Bd | 192 bits | 160 bits (20 bytes) | 0.96 s |

The header is 0x55, or 0xAA on a packet with new information. The status byte holds a 2-bit packet
counter, the data type (ASCII or Huffman), the break-in bit and the QRT bit. The CRC is the X.25 CRC over
data and status. There is no forward error correction: a packet passes its CRC or it is repeated.

Control signals are 12-bit words at 100 Bd (0.12 s): CS1 and CS2 acknowledge alternate packets (the same
one again asks for a repeat), CS3 asks for a break-in, CS4 asks for a change of speed. The callee answers
1.003 s after the first bit of the caller's packet; the caller, as receiver, 1.095 s after the callee's
(measured from the reference unit, `p1_station.hpp`).

```
ISS  |<------ packet 0.96 s ------>|               |<------ packet ------> ...
IRS                                  |CS 0.12 s|
     0                          0.96 1.003  1.123            1.25
```

The **call** is a 100 Bd packet with the callee's call sign followed by 6 bytes at 200 Bd; how the callee
reads the 200 Bd part grades the channel, and it answers CS1 (start at 200 Bd) or CS4 (start at 100 Bd).

### Adaptation, compression, memory ARQ

The receiver asks for 100 Bd (CS4) after 5 failed 200 Bd packets, and for 200 Bd after 4 good 100 Bd
packets; a speed-up not taken within 2 cycles is abandoned (the reference firmware's values,
`p1_station.hpp`). Text is sent as 8-bit ASCII or Huffman-coded (a fixed table, `p1_huffman_table.inc`),
whichever is shorter. Memory ARQ: the soft values of up to 30 failed copies are summed, each at its own
best timing within ±3.1 ms (`p1_station.cpp`).

### Rates and S/N

| Speed | Gross | Net (calculated: data bits / 1.25 s) | Characters a minute, uncompressed (calculated) | S/N |
|---|---|---|---|---|
| 100 Bd | 100 bit/s | 51.2 bit/s | 384 | 89 % of packets at −4.3 dB (white noise) |
| 200 Bd | 200 bit/s | 128 bit/s | 960 | 50 % of packets at −1.6 dB (white noise) |

The S/N figures are single packets through the detector on white noise, from a bench tool of 2026-10-20
recorded in `p1_station.hpp`; **the bandwidth they refer to is not stated there**, so treat them as
relative. Measured link: Signum calling a reference unit on a clean bench channel, about 24 characters a
second (1,440 a minute) with Huffman coding ([modes](modes.md#what-to-expect-measured)), above the 960
uncompressed bytes a minute the 200 Bd packets carry. P1 link throughput against S/N: **not measured**.

## P2

### Signal

Two carriers on the station's tone pair (**1400 / 1600 Hz** by default), each a stream of **10 ms
pulses** (100 Bd per carrier). The pulse is a root-raised cosine with roll-off 1 for T = 10 ms, truncated
at ±2T, measured from the reference unit's audio to 0.95 % (`p2_codec.hpp`). The second carrier is
staggered by about half a pulse. Each pulse carries a **differential phase step in sixteenths of a turn**
on its carrier: level 1 DBPSK, 2 DQPSK, 3 8-DPSK, 4 16-DPSK (Gray-coded step index). Because the pulses
overlap their neighbours, Signum's receiver fits every pulse's complex amplitude jointly by least squares
with the known pulse shape, then takes the phase steps; per-pulse filtering would leave intersymbol
interference that 16-DPSK cannot tolerate.

### Packets, coding, interleaving

```
short packet:  9 header pulses | 72 data pulses (8 rows x 9) | 1 tail   = 82 pulses, 0.82 s, 1.25 s cycle
long packet:   header          | 320 data pulses (8 rows x 40) | tail    = 330 pulses, 3.30 s, 3.75 s cycle
```

The information block is `N data bytes + status + CRC-16` (X.25). It is coded with a **K = 9, rate 1/2
convolutional code** (generators 0x171 and 0x1EB, 8 tail bits), punctured to rate 2/3 at level 3 and 7/8
at level 4, block-interleaved per level, and mapped to Gray-coded phase steps (`p2_codec.hpp`). The header
pulses tell the level and the counter parity. Data bytes per packet (`p2::data_bytes`):

| Level | Short | Long |
|---|---|---|
| 1 | 5 | 36 |
| 2 | 14 | 76 |
| 3 | 32 | 156 |
| 4 | 59 | 276 |

(A check of the short packet, calculated: level 4 carries (59 + 3)·8 + 8 = 504 coded-in bits at rate
7/8 = 576 channel bits = 72 pulses × 2 carriers × 4 bits.)

### Control signals and the ARQ

Control signals are 22 pulses of DBPSK with the same bits on both carriers (`p2_station.hpp`): **P** and
**Q** acknowledge alternately, **R** acknowledges and toggles long packets, **S** acknowledges and asks for
one level up, **T** asks for one level down. A break-in is a packet whose header is a 24-pulse DBPSK
pattern followed by 56 data pulses. The receiver decodes with soft-decision Viterbi and combines failed
copies (memory ARQ). Text is ASCII, Huffman or PMC, whichever is shortest (`MOde`).

### Rates and S/N

| Level | Modulation | Code rate | Gross (2 × 100 Bd × bits) | Net, short / long (calculated) | Characters a minute uncompressed, short / long (calculated) | S/N per level |
|---|---|---|---|---|---|---|
| 1 | DBPSK | 1/2 | 200 bit/s | 32.0 / 76.8 bit/s | 240 / 576 | not measured |
| 2 | DQPSK | 1/2 | 400 bit/s | 89.6 / 162.1 bit/s | 672 / 1,216 | not measured |
| 3 | 8-DPSK | 2/3 | 600 bit/s | 204.8 / 332.8 bit/s | 1,536 / 2,496 | not measured |
| 4 | 16-DPSK | 7/8 | 800 bit/s | 377.6 / 588.8 bit/s | 2,832 / 4,416 | not measured |

Net = data bytes × 8 / cycle (1.25 s short, 3.75 s long). Per-level S/N thresholds have not been measured
for P2. Measured P2 links (`--mylevel 2`, the simulator, deterministic links of 200 s, PEP 3 kHz,
3-4 paired seeds, 2026-12-24), characters a minute, without and with `P2_BLANK=soft` (the default since
2026-12-24):

| Channel, S/N | Before 2026-12-24 | With `P2_BLANK=soft` |
|---|---|---|
| clean 4 dB | 4,353 | 4,353 |
| clean 8 dB | 4,172 | 4,172 |
| clean 20 dB | 8,006 | 8,006 |
| quiet rural 12 dB | 3,590 | 3,590 |
| residential 12 dB | 1,545 | 1,770 |
| polar flutter 15 dB | 971 | 1,035 |
| noisy urban 18 dB | 518 | 2,260 |
| NVIS 9 / 12 / 20 dB | 54 / 90 / 245 | 1,595 / 2,240 / 2,615 |

A reference unit sending to Signum on a clean channel delivered 8,674 characters in 150 s (about 3,470 a
minute; [modes](modes.md#what-to-expect-measured)).

## P3

### Signal

Up to **18 carriers at 480 + 120·k Hz** (k = 0..17, 480-2520 Hz), each a stream of 10 ms pulses
(100 Bd per carrier) carrying **differential phase steps in sixteenths of a turn**: DBPSK at SL1-SL3, DQPSK
(Gray) at SL4-SL6 (`p3_levels.hpp`, `p3_modem.hpp`). All carriers of a level switch together, with a
flat-topped pulse; SL2 uses the narrower control-signal pulse and staggers half its carriers. SL1 is P2's
level 1 (K = 9 code, 2 carriers) moved to **1080 / 1920 Hz** with the narrow pulse and a fixed scrambler.
The control signals, the set-up packets and the QRT packet are also two-carrier P2-style bursts on
1080 / 1920 Hz.

A short packet is 82 pulses (0.82 s, with the 1.25 s cycle): 9 header pulses, 72 data pulses, 1 tail; the
header uses the widest carrier set of the level (18 at SL5 and SL6, 16 at SL4). A long packet is 330 pulses
(3.30 s, with the 3.75 s cycle) with 320 data pulses. The repeat of a packet uses a fixed permutation of the
carriers (`kOdd16`, `kOdd18`), so a carrier in a notch carries different bits the second time.

Signum's receiver fits every pulse of every carrier jointly by least squares (a banded normal matrix,
pulses overlapping their neighbours), takes the phase steps, forms soft bits and runs a soft-decision
Viterbi decoder. Since 2026-12-24 (`P3_VFB=2`) a flat-level packet that fails is detected again with the
failed Viterbi output as the phase reference; the impulse blanker runs on the data windows and the control
signals. Since 2026-12-30 the second detection also runs on long packets (fix 340) and on the memory-ARQ
sum of failed copies, long and short (fixes 341, 343): the sum's failed decode is the reference, every copy
is detected again against it and the copies are summed again.

Steady carriers under the tones are taken out after the fit (fix 342, `P3_LINES_OLD=1`: off). A tone
carries scrambled, coded phase steps, so the row of its pulses along the packet has a flat spectrum; a
steady carrier inside the tone's filter adds one line to it, at (carrier - tone) x 10 ms turns per pulse.
The line is found, fitted and subtracted. The audio spectrum cannot tell a carrier that sits on a tone
from the tone; this one can, because the tone is modulated and the carrier is not. A comb whose spacing
divides the tones' 120 Hz (mains combs of 60 or 120 Hz) puts its lines at the same place in every tone
and is found in the tones' summed spectra, far below what one tone shows; a lone carrier is found in
its own tone. All of this is receive side: nothing sent changes.

### Coding

| SL | Data carriers (header) | Modulation | Code | Data bytes, short / long |
|---|---|---|---|---|
| SL1 | 2, at 1080 / 1920 Hz | DBPSK | K = 9, r 1/2 | 5 / 36 |
| SL2 | 6 (840-2160 Hz, every other slot) | DBPSK | K = 7, r 1/2 | 23 / 116 |
| SL3 | 14 (720-2280 Hz) | DBPSK | K = 7, r 1/2 | 59 / 276 |
| SL4 | 14 (16) | DQPSK | K = 7, r 1/2 | 122 / 556 |
| SL5 | 16 (18) | DQPSK | K = 7, r 3/4 | 212 / 956 |
| SL6 | 18 | DQPSK | K = 7, r 8/9 | 284 / 1,276 |

The K = 7 code has generators 0x6D and 0x4F with 8 tail bits, punctured at SL5 and SL6; the information is
scrambled and the coded bits pass through a per-level interleaver (`p3_codec.hpp`, `p3_sl6.hpp`,
`p3_long.hpp`). A check of SL6 short, calculated: (284 + 3)·8 + 8 = 2,304 code-input bits at rate 8/9 =
2,592 channel bits = 72 pulses × 18 carriers × 2 bits.

### Control signals and adaptation

The receiver answers each packet with a two-carrier control signal on 1080 / 1920 Hz. As in P2, alternating
acknowledgements, **R** (toggle long packets), **S** (one level up) and **T** (one level down). Each
direction has its own level, set by how well the far end hears it. The receiver asks for a level up after a
run of good packets while the sender has more data; a speed-up the sender does not take doubles the run
needed before the next request (4, 8, 16 good packets). It asks for long packets when it can decode them in
time ([adaptive CPU features](performance.md#adaptive-cpu-features-cpuadapt)). Memory ARQ combines up to 2
stored short copies by default (`P3_MQ_MAX`). Text: ASCII, Huffman or PMC, whichever is shortest.

When the link changes direction, the station that was sending answers the other's break-in with a letter
that sets the new sender's first level: T (level 5) if the break-in's phase error is below 1.94°, S (level 3)
below 19.3°, otherwise P (level 1). These are the thresholds that match an SCS's answers on the emulator. Between two
Signums the T threshold is 8° (fix 305, `P3_BK_ERR_T_SIGNUM`): with chat both ways the link turns over
every few seconds, and an S answer kept each turn at level 3.

### Rates and S/N

| SL | Gross (carriers × 100 Bd × bits) | Net, short / long (calculated) | Characters a minute uncompressed, short / long (calculated) | S/N per level |
|---|---|---|---|---|
| SL1 | 200 bit/s | 32.0 / 76.8 bit/s | 240 / 576 | not measured |
| SL2 | 600 bit/s | 147.2 / 247.5 bit/s | 1,104 / 1,856 | not measured |
| SL3 | 1,400 bit/s | 377.6 / 588.8 bit/s | 2,832 / 4,416 | not measured |
| SL4 | 2,800 bit/s | 780.8 / 1,186.1 bit/s | 5,856 / 8,896 | not measured |
| SL5 | 3,200 bit/s | 1,356.8 / 2,039.5 bit/s | 10,176 / 15,296 | not measured |
| SL6 | 3,600 bit/s | 1,817.6 / 2,722.1 bit/s | 13,632 / 20,416 | not measured |

Net = data bytes × 8 / cycle. Gross counts every data pulse's channel bits on the data carriers. Per-level
packet thresholds have not been measured for P3; the link measurements below show where a whole link
runs.

Measured P3 links (Signum to Signum, the simulator, deterministic links, 40,000 characters of the GPL-3
text, 200 s, 8 seeds a point, PEP 3 kHz; `wip` PACTOR receive notes, 2026-12-23). Characters a minute of
the correct delivered text, mean of the seeds (dead links counted in), before that day's receiver fixes;
the second column is the change with fixes 295-302, which are on by default since then
([modes](modes.md#receiver-fixes-for-p1-p2-and-p3-2026-12-23-simulator-only)):

| Channel | S/N → characters a minute (dead links of 8) | With the fixes |
|---|---|---|
| clean | 0 dB → 19 (7) · 4 → 2,598 · 8 → 8,241 · 12 → 15,066 | 0 dB → 627; 4 dB +20 %; 8 dB +1 %; 12 dB 0 |
| quiet rural | 6 → 1,271 · 10 → 4,297 · 14 → 8,881 · 18 → 15,308 | +56 / +34 / +10 / +4.5 % |
| residential | 12 → 4,613 · 16 → 7,507 · 20 → 10,994 · 25 → 12,435 | +12 / +15 / +2 / +2 % |
| polar flutter | 12 → 5,014 · 16 → 6,182 · 20 → 9,435 · 25 → 7,428 | +22 / +30 / +33 / +59 % |
| noisy urban | 15 → 1,112 · 20 → 1,144 (1) · 25 → 2,822 (2) · 30 → 4,390 (2) | +17 / +92 / +24 / +48 % |
| NVIS | 15 → 229 (3) · 20 → 275 (1) · 25 → 1,783 (2) · 30 → 4,359 (2) | −21 / +75 / +4 / +46 % |

These predate the P3 impulse blanking and `P3_VFB` of 2026-12-24. Measured effect of the blanking
(55 paired links, 2026-12-24): NVIS 12 dB 45 → 2,546 characters a minute, noisy urban 12 dB 977 → 2,994,
channels without static identical. `P3_VFB=2`: +2.5 % over 32 paired links on white-noise-limited channels,
nothing measurable under static ([releases](releases.md)).

Other P3 figures, all with compression on ([modes](modes.md#what-to-expect-measured)): two Signums on one
x86 computer with no noise, 8,000 characters in 24 s at SL6 (20,000 a minute, start-up included; the
uncompressed long-SL6 rate is 20,416, calculated above); a Signum on a Raspberry Pi 4 sending 12,000
characters to a reference unit, 45-46 s at long SL6.

## GQTor

GQTor runs only between two Signums, after a direct GQTor call or an upgrade from a P3 link. It has two
waveforms on one ladder: the **M-FSK floor**, MF1-MF5, for weak channels, and the **OFDM rungs**,
SL5-SL14, above it. The two stations advertise the rungs they support by mode id and use the
intersection (`src/gqtor_modes.hpp`: ids are append-only). `GQMIn` sets the slowest floor rung offered
(MF3 by default; `GQMIn 1` offers MF1 and MF2), `GQMax` caps the OFDM rungs.

Everything common to both waveforms: 9600 samples a second; one deflate stream per link for text
(`gqtor_stream.hpp`); an ARQ over a byte stream with stream offsets, selective repeat and memory ARQ; and
a burst that starts with a 100 ms chirp.

### The burst

```
| chirp 100 ms | block 1 | block 2 | ... | block n |        (OFDM: 4 s of data at first, up to 8 s;
  500->2500 Hz                                               M-FSK: up to 3 blocks)
```

The chirp is a linear sweep from 500 to 2500 Hz over 960 samples, sent at the burst's peak amplitude
(`gqtor_link.hpp` `Framer`). It gives the receiver detection and sample timing for the OFDM blocks; an
M-FSK block is found from its own sync symbols instead, and the chirp in front of an M-FSK burst serves the
receiver's burst capture. Blocks follow back to back with no gaps. The receiver is not told the rung: it
tries the agreed rungs on the first block (the sender's last first) and takes the first that passes the
LDPC check and the frame CRC, so the sender may change rung on every burst.

### Frames

Every OFDM block carries one frame of the rung's full capacity: an 8-byte header, the data, a CRC-16
(`kGqHdr` = 10 bytes outside the data, `p2_station.hpp`):

```
[0]   blocks of this burst still to come (bits 6-4) | sequence (bits 3-0); on an ack-only frame bit 7 flags a held-range report
[1-2] stream offset of the data (low 16 bits)
[3-4] ack: stream bytes delivered (low 16 bits)
[5]   established | kind (2 bits) | length high (5 bits)
[6]   rung advice (with the dense-pilot and long-prefix requests)
[7]   length low
data ... | CRC-16
```

M-FSK frames use a compact 6-byte header with the same fields (no sequence number) plus the CRC
(`gqtor_compact.hpp`), at most 63 data bytes.

### OFDM: the signal

| Parameter | Value (`gqtor_phy.hpp`, `src/gqtor_modes.hpp`) |
|---|---|
| Carriers | 22 at 500 + 100·k Hz (500-2600 Hz); SL11 uses 20 |
| Occupied band | about 450-2650 Hz, 2.2 kHz (calculated: carrier span plus half a spacing each side) |
| OFDM symbol | 120 samples, 12.5 ms: a 96-sample (10 ms) body, so 100 Hz spacing, and a 24-sample (2.5 ms) cyclic prefix → 80 symbols a second per carrier |
| Long prefix (option) | 36 samples (3.75 ms), asked for by the receiver when the delay spread is long; `GQTOR_LONGCP`, off by default |
| Pilots | a pilot row at the start, one after every 6 data rows, one at the end; every 2 data rows (dense pilots, about 22-30 % more airtime) when the receiver asks for it under fast fading |
| Pilot phases | Newman phases (π·k²/N) on 8 or more carriers, so the carriers do not peak together |
| Modulation | Gray-mapped BPSK, QPSK, 16-, 64- and 256-QAM, unit mean energy |
| Interleaving | the K codewords of a block are bit-interleaved over the whole grid, rotated so each codeword gets every bit position of the QAM symbol equally |
| Whitening | every coded bit XORed with a PN15 sequence (x^15 + x^14 + 1), so a padded block does not put the same point on every carrier |
| DFT-spread rows | on the BPSK and QPSK rungs (SL5, SL6, SL7, SL7b, the short ACK) since 2026-12-25: the 22 values of a data row are sent as their 22-point DFT (unitary) on the row's carriers, so the row is a single-carrier signal of 22 symbols in the body; pilot rows unchanged; a short last row is the DFT of its values and zeros. `GQTOR_DFTS`, a capability both ends must have (ladder id 11), else those rungs are not used |
| Crest-factor reduction | the data rows of BPSK/QPSK rungs clipped at 3.5 dB over their RMS and 16-QAM at 6 dB, then filtered back into the band (up to ten passes); 64- and 256-QAM not clipped |
| Transmit level | the 99.9th percentile of the burst at 90 % of the peak; at most 0.1 % of samples limited |

**What the receiver does with a block.** It finds the chirp; estimates the frequency offset from the
cyclic prefixes (a fixed phase turn between each symbol's prefix and its copy, so the offset modulo 100 Hz
to a few hundredths of a hertz) and the whole 100 Hz steps from the band edges, up to ±150 Hz; places the
DFT window from the delay profile, half a guard early so every path stays inside the prefix; suppresses
impulses with a two-Gaussian fit per 2048 samples and rebuilds the hit samples on the 16-QAM rungs and up;
cancels steady carriers and power-line combs learned from the quiet audio between bursts; estimates the
channel from the pilots (since 2026-12-24 by a model fitted to the block by maximum likelihood, `GQTOR_CE2`;
before, an LMMSE estimate); takes out the common phase slope and a common gain (an AGC) when the pilots
show them; weights each carrier's soft bits by its own measured noise (on a DFT-spread rung: equalises each
carrier by MMSE with that noise, transforms the row back and gives its 22 values the one S/N left after the
equaliser); and runs a layered normalised min-sum LDPC decoder. A block that fails but came near is decoded again with decisions as pilots
(`GQTOR_TCE`, since 2026-12-24) and is kept for memory ARQ. Each decoded block also yields its S/N,
measured from the decoded codeword, which drives the rung advice.

### OFDM: the codes

LDPC codes of about 1000 bits, two to four codewords a block sharing one pilot grid (`gqtor_codec.hpp`).
Rates 1/4, 1/2 and 0.85 are protograph codes lifted by progressive edge growth (default since 2026-12-20,
`GQTOR_PROTO=7`); 2/3, 3/4 and 5/6 are irregular PEG codes. The receiver decodes with layered normalised
min-sum, up to 50 iterations.

| Rate | n | k | Construction | Rungs |
|---|---|---|---|---|
| 1/4 | 1080 | 270 | protograph, 6 × 8 base, Z = 135 | SL5 (and the OFDM CALL/ANSWER) |
| 1/2 | 1008 | 504 | protograph, 4 × 8 base, Z = 126 | SL6, SL7, SL8 |
| 2/3 | 1008 | 672 | PEG, variable degrees 2/3/10 | SL10 |
| 3/4 | 1008 | 756 | PEG, degrees 3/10 | SL7b, SL9, SL13 |
| 5/6 | 1008 | 840 | PEG, regular degree 3 | SL11 |
| 0.85 | 1080 | 918 | protograph, 3 × 20 base, Z = 54 | SL12, SL14 |
| 1/3 sent twice | 576 | 96 | PEG n 288 repeated | the short ACK frame |

### OFDM: the ladder

Calculated from the code with `Phy::layout`: data rows = ⌈n·K / (bits × carriers)⌉; rows = data rows +
⌊data rows / 6⌋ + 2 pilot rows; airtime = rows × 12.5 ms. Gross = carriers × bits × 80 (the coded bit rate
on the data cells). Net = (k·K − 80) / airtime: the payload rate while a multi-block burst is on the air,
the 10-byte frame header and CRC taken out, before the chirp, the turnaround and the acknowledgement.
Bytes a minute = net × 60 / 8, which is characters a minute of uncompressed text inside a burst.

| SL | Modulation | Carriers | Code rate × codewords | Info bits / block | Block, normal pilots | Gross | Net in a burst | Bytes a minute in a burst |
|---|---|---|---|---|---|---|---|---|
| SL5 | BPSK | 22 | 1/4 × 2 | 540 | 117 rows, 1.4625 s | 1,760 bit/s | 314.5 bit/s | 2,359 |
| SL6 | BPSK | 22 | 1/2 × 2 | 1,008 | 109 rows, 1.3625 s | 1,760 | 681.1 | 5,108 |
| SL7 | QPSK | 22 | 1/2 × 2 | 1,008 | 55 rows, 0.6875 s | 3,520 | 1,349.8 | 10,124 |
| SL7b | QPSK | 22 | 3/4 × 2 | 1,512 | 55 rows, 0.6875 s | 3,520 | 2,082.9 | 15,622 |
| SL8 | 16-QAM | 22 | 1/2 × 2 | 1,008 | 28 rows, 0.35 s | 7,040 | 2,651.4 | 19,886 |
| SL9 | 16-QAM | 22 | 3/4 × 2 | 1,512 | 28 rows, 0.35 s | 7,040 | 4,091.4 | 30,686 |
| SL10 | 64-QAM | 22 | 2/3 × 3 | 2,016 | 28 rows, 0.35 s | 10,560 | 5,531.4 | 41,486 |
| SL11 | 64-QAM | 20 | 5/6 × 3 | 2,520 | 32 rows, 0.40 s | 9,600 | 6,100.0 | 45,750 |
| SL12 | 64-QAM | 22 | 0.85 × 4 | 3,672 | 40 rows, 0.50 s | 10,560 | 7,184.0 | 53,880 |
| SL13 | 256-QAM | 22 | 3/4 × 4 | 3,024 | 28 rows, 0.35 s | 14,080 | 8,411.4 | 63,086 |
| SL14 | 256-QAM | 22 | 0.85 × 4 | 3,672 | 31 rows, 0.3875 s | 14,080 | 9,269.7 | 69,523 |
| ACK | BPSK | 22 | (1/3, twice) × 1 | 96 | 33 rows, 0.4125 s | 1,760 | (no data) | |

With dense pilots the same block is longer: SL5 150 rows (1.875 s), SL8 36 rows (0.45 s), SL14 39 rows
(0.4875 s) (calculated the same way). SL7b is used only while the channel is steady (two bursts in a row
with coherent pilots and a flat band); it counts as SL7 for `GQMax`. SL11 is skipped by the rung advice
(it holds no lower than SL12 and carries less). The registry also holds three rungs between SL7 and SL10
(`GQTOR_XRUNGS`, off: no link gain measured).

### OFDM: the S/N each rung needs

90 % of blocks decoded, **PEP in 3 kHz**, through the production burst decoder (chirp, offset, timing,
impulse suppressor; 60 bursts of 4 blocks a point, 1 dB steps), measured 2026-12-19 (`wip` per-level
threshold notes; [GQTor](gqtor.md#each-levels-threshold-against-theory-2026-12-19-simulator-five-switches-all-off)).
"Theory" is the BICM capacity with the finite-length normal approximation for the rung's K codewords, all
decoding (Es/N0 per data cell); "code" is the rung's code and constellation alone on white noise. Add
0.79 dB for PEP in 2.5 kHz. The table is plain OFDM on every rung, as measured then. With the DFT-spread rows
(2026-12-25) single blocks at true timing need less at the 90 % point: SL5 0.8 dB, SL6 1.0, SL7 1.1, SL7b 1.8 on
white noise, and 0.35-0.95 dB (SL5-SL7) or 2.2-2.65 dB (SL7b) on CCIR moderate, CCIR poor and flutter
([GQTor](gqtor.md#dft-spread-ofdm-on-the-bpsk-and-qpsk-rungs-2026-12-2425-simulator-gqtor_dfts-on)); the table
has not been re-measured through the burst decoder.

| SL | Theory, Es/N0 | Code alone, Es/N0 | White noise | Clean | Residential (CCIR moderate + comb + impulses) | NVIS |
|---|---|---|---|---|---|---|
| SL5 | −6.14 | −4.61 | 0.73 | 0.91 | 6.35 | 8.75 |
| SL6 | −2.34 | −1.35 | 3.34 | 3.45 | 11.69 | 12.82 |
| SL7 | 0.69 | not measured | 4.78 | 4.94 | 12.68 | 13.42 |
| SL7b | 3.83 | 4.50 | 8.38 | 8.62 | never (79 % at most) | never (79 %) |
| SL8 | 5.84 | 7.05 | 11.67 | 12.18 | 20.81 | 24.79 |
| SL9 | 9.80 | 10.75 | 15.73 | 16.51 | never (66 %) | never (38 %) |
| SL10 | 13.34 | 14.60 | 23.26 | 23.72 | never (39 %) | never (21 %) |
| SL11 | 16.72 | about 17.8 | 25.9 | 26.7 | never (3 %) | never (12 %) |
| SL12 | 17.11 | 18.20 | 26.79 | 27.51 | never (4 %) | never (4 %) |
| SL13 | 19.97 | 21.40 | 29.94 | 30.69 | never (0 %) | never (4 %) |
| SL14 | 22.45 | 23.65 | 32.22 | 32.95 | never (0 %) | never (1 %) |

"Never" means 90 % was not reached in the swept range (residential up to the need + 9 dB, NVIS up to the
need + 14 dB). On the residential channel above SL8 the burst harness is limited by the power-line comb,
which links cancel and this harness does not, so those cells say nothing about links. SL11's row is with
`GQTOR_ARC_WIN=2`, the default since 2026-12-20 (before it SL11 decoded less as the S/N rose, a bug).

What changed since these were measured, all receive side except the codes:

- **Protograph codes and the layered decoder (2026-12-20):** SL5 code alone 0.5 dB better; through the
  burst decoder SL5 white noise 0.73 → 0.50 dB; SL6, SL8, SL12 within about 0.2 dB
  ([GQTor](gqtor.md#the-ldpc-codes-against-theory-and-protograph-codes-2026-12-19-simulator-gqtor_proto-on-since-12-20-gqtor_longcw-off)).
- **The common-phase slope fitted over every pilot row (`GQTOR_CPE_LS`, 2026-12-22):** SL5 on the clean
  channel 90 % at about −0.4 dB PEP instead of +0.8; SL6 and SL7 0.1-0.3 dB.
- **The fitted channel estimate (`GQTOR_CE2`, 2026-12-24):** single blocks with the true timing, blocks
  decoded of 200, before → after (dB PEP in 3 kHz):

  | Rung, channel | S/N points | Before | After | 90 % point after (calculated, linear interpolation) |
  |---|---|---|---|---|
  | SL5, CCIR poor | −2 / 0 / 2 / 4 dB | 3 / 21 / 96 / 175 | 32 / 101 / 179 / 199 | about 2.1 dB |
  | SL7, CCIR poor | 4 / 6 / 8 / 10 dB | 15 / 54 / 111 / 173 | 38 / 100 / 160 / 189 | about 9.4 dB |
  | SL10, CCIR poor | 22 / 24 / 26 / 28 dB | 34 / 74 / 109 / 142 | 47 / 92 / 128 / 164 | above 28 dB |
  | SL7, CCIR moderate | 4 / 6 / 8 / 10 dB | 40 / 94 / 128 / 177 | 59 / 112 / 149 / 187 | about 9.6 dB |
  | SL7, CCIR good | 4 / 6 / 8 / 10 dB | 65 / 109 / 150 / 175 | 64 / 111 / 151 / 180 | about 10 dB |

  The source gives the gain as about 2.3 dB (SL5, CCIR poor), 1.3 dB (SL7, poor), 1 dB (SL10, poor) and
  0.7 dB (SL7, moderate). `GQTOR_TCE=2` adds 0.2-0.5 dB on a block that fails.
- **Memory ARQ (`GQTOR_CHASE2`, 2026-12-23):** a resent block decoded with one stored copy needs +3.0 dB
  less at SL5, 3.3 at SL7, 2.7 at SL8, 3.1 at SL10; two copies at SL8 4.2 dB less (white noise, block
  level).

The receiver's **rung advice** uses its own table of needs (`rung_snr` in `src/gqtor_modes.hpp`, measured
2026-12-05/06, 29 of 30 blocks, on the receiver's own reading of the block S/N): SL5 2.0, SL6 4.5, SL7 6.0,
SL7b 9.5, SL8 13.0, SL9 17.5, SL10 23.5, SL11 and SL12 26.5, SL13 30.5, SL14 32.5 dB, and advises the
fastest rung whose need the measured S/N clears by 2 dB. These are the table the link runs on, not a
calibrated threshold.

### M-FSK floor: the signal

One tone at a time, constant envelope, continuous phase (`gqtor_mfsk.hpp`). Each symbol is a detection
window of N samples, so a tone spacing of 9600/N Hz and orthogonal tones whatever their phase, plus a guard
of N/4 ahead of it, whose first quarter is a raised-cosine glide from the previous tone. Each symbol carries
one of 16 tones (4 coded bits). The 16-tone group **hops**: each symbol's group starts at a pseudo-random
slot of the 500-2600 Hz band, so a block is spread over the whole band for frequency diversity. Known sync
symbols (16 in a data block, 8 in an ack or call frame) are spread evenly through the block, the first symbol
being one.

| Rung | N | Tone spacing | Symbol (N + guard) | Symbols a second | Code | Info bits / block | Symbols / block (data + sync) | Block airtime |
|---|---|---|---|---|---|---|---|---|
| MF1 | 1024 | 9.375 Hz | 133.3 ms | 7.5 | GF(16), rate 1/4, n 720 | 180 | 180 + 16 | 26.13 s |
| MF2 | 512 | 18.75 Hz | 66.7 ms | 15 | GF(16), rate 1/3, n 540 | 180 | 135 + 16 | 10.07 s |
| MF3 | 256 | 37.5 Hz | 33.3 ms | 30 | GF(16), rate 1/2, n 1008 | 504 | 252 + 16 | 8.93 s |
| MF4 | 128 | 75 Hz | 16.7 ms | 60 | GF(16), rate 1/2, n 1008 | 504 | 252 + 16 | 4.47 s |
| MF5 | 64 | 150 Hz | 8.3 ms | 120 | GF(16), rate 1/2, n 1008 | 504 | 252 + 16 | 2.23 s |

(Calculated from `mfsk_rungs()` in `src/gqtor_modes.hpp`: symbols = n/4 + sync; airtime = symbols ×
(N + N/4) / 9600.) Each rung also has an **ack frame** (64 info bits: the compact header and CRC; rate 1/5,
n 320, 8 sync; MF1's rate 1/7, n 448) and a **call frame** (128 info bits, rate 1/4, n 512, 8 sync) on its
own tones. The MF3 ack frame is 88 symbols, 2.93 s; the MF5 ack 0.73 s; the MF3 call frame 4.53 s; the MF1
call frame 18.1 s (calculated).

**The code.** A nonbinary LDPC code over GF(16) whose symbols are the tones: each tone carries one code
symbol, decoded by FFT-based belief propagation on the tone likelihoods directly (degree-2 variables with
one in six of degree 4, PEG graph). It replaced a binary code under bit-interleaved mapping on 2026-12-13,
because the bitwise capacity of noncoherent 16-FSK at 1 bit a symbol needs Es/N0 4.2 dB and the symbolwise
capacity 2.6 dB ([GQTor](gqtor.md#the-speed-level-ladder)).

**What the receiver does.** It searches for a block's sync symbols in a spectrogram (timing and frequency,
±160 Hz in steps of a fraction of the tone spacing), keeps the best few candidates, reads every data
symbol's 16 tone energies with a direct DFT over the whole steady part of the symbol (the "long window"),
weights each symbol by its own noise (median of the bins without signal), and decodes; a candidate counts
only if the frame CRC passes.

### M-FSK floor: rates and S/N

Net = (⌊info bits / 8⌋ − 8) × 8 / block airtime: the data the compact frame carries, per block, inside a
burst (calculated). Bytes a minute = net × 60 / 8.

| Rung | Gross (coded bits / airtime) | Info rate | Net in a burst | Bytes a minute in a burst | 90 % of single blocks, ndb | = PEP 2.5 kHz | = PEP 3 kHz |
|---|---|---|---|---|---|---|---|
| MF1 | 27.6 bit/s | 6.9 bit/s | 4.3 bit/s | 32 | −20.6 | −20.8 | −21.6 |
| MF2 | 53.6 | 17.9 | 11.1 | 83 | −15.0 \* | −15.2 | −16.0 |
| MF3 | 112.8 | 56.4 | 49.3 | 369 | −11.4 \* | −11.6 | −12.4 |
| MF4 | 225.7 | 112.8 | 98.5 | 739 | −7.6 \* | −7.8 | −8.6 |
| MF5 | 451.3 | 225.7 | 197.0 | 1,478 | −3.5 \* | −3.7 | −4.5 |

White noise, single blocks through the whole receiver (acquisition included), from
[GQTor](gqtor.md#the-speed-level-ladder) (2026-12-07 to 2026-12-13); the PEP columns are converted with the
harness's convention (calculated). MF1 is measured with the GF(16) code and the long window: 90 % at about
−20.6 ndb, half its blocks at about −21.3; the theoretical bound for this waveform and block is about
−22.3 ndb. **\* MF2-MF5 were measured before the GF(16) code and the long window** and not re-measured
through the whole receiver; at the true start the GF(16) code alone was worth about 1 dB on each (MF2 at
−17 ndb 92 against 31 of 100 blocks, MF3 at −12.5 ndb 98 against 39, MF5 at −5 ndb 100 against 29). On
Watterson fading (MF1, 100 blocks, 2026-12-13, long window on): CCIR moderate −18 ndb 84 blocks, NVIS
paths −18 ndb 86, CCIR poor −17 ndb 99.

The floor's advice table (`rung_snr`, ndb): MF1 −17.5, MF2 −13.5, MF3 −10.0, MF4 −7.0, MF5 −3.0; a
re-measurement through the whole receiver (`GQTOR_FSK_NEED`, off) found it 2.1-2.6 dB high on white noise,
but correcting it lost links on fading channels, so the surplus stays as a fading margin.

### The ARQ and the link

- **A byte stream with offsets.** Every frame says where its data sits in the link's byte stream and how
  many of the peer's bytes have been delivered. A frame re-cut for another rung can never be mistaken for an
  old one.
- **Selective repeat.** Frames past a lost one are kept; an ack-only frame reports the first range held
  past the gap, and the sender resends only what is missing.
- **Memory ARQ.** A failed OFDM block's soft bits are kept (the last 8). A resent block is decoded alone,
  then with each stored copy. Since 2026-12-23 (`GQTOR_CHASE2`) each copy is first turned to the new block's
  header (a resent block's header differs, which changes its CRC and part of its parity), also across rungs
  that share a code. A combined decode must pass the CRC and the stream check. At the M-FSK floor the
  bit-level memory does nothing with the GF(16) code; tone-level memory (`GQTOR_CHASE_TONES`) is off.
- **Bursts and turns.** Both stations may send at any time; there is no changeover. A station keys only when
  carrier sense finds the channel free (band contrast once it has heard bursts and quiet, level otherwise),
  waits out the peer's announced remaining blocks, and backs off at random before a retransmit. OFDM bursts
  start with about 4 s of data and grow by 2 s after every 3 fully acknowledged bursts, to 8 s; the first
  lost block sets them back to 4 s. An acknowledgement with no data goes as the short ACK frame
  (0.41 s plus the chirp).
- **The rung controller** (`GQTOR_CTRL`, on since 2026-12-14). The receiver measures each decoded block's
  S/N and advises a rung. The sender keeps, per rung, a record of the share of each data burst's frames the
  peer holds (half-life 180 s), with the advice as a prior; it sends every burst at the rung with the highest
  expected goodput (chance of success × bytes carried / the whole exchange time), with a 20 % advantage to the
  rung in use. Whole-burst losses (collisions, crashes, lost acks) are charged to a rung only in proportion to
  how likely they are its own fault. It probes one rung up with a burst of at most 2 s, at most every 30 s
  (doubling after a failed probe, to 480 s). It leaves OFDM for the floor only when it believes the OFDM path
  is down (0.9) or the peer advises a floor rung.
- **Pilots and prefix on request.** The receiver asks, by bits in its advice, for dense pilots when the
  pilot coherence is low (under 0.90 on two bursts) and back when it is high (above 0.95), and for the long
  prefix when the delay spread it reads is long (the latter off by default).
- **Compression.** One deflate stream per link, so later text is compressed against earlier text; short
  typed lines go raw. The first 200 characters of each record go in a fixed-code block so they print at once.
  English GPL-3 text shrinks to about a third ([GQTor](gqtor.md#the-link-layer)).
- **Calling.** A direct call sends compact CALL frames at the caller's `GQMIn` rung (MF3 by default:
  4.5 s each) and is answered with an ANSWER frame carrying the measured level, so the first data burst goes
  at that level. A call nobody answers becomes a P1 call after a few tries (`GQCall`,
  [GQTor](gqtor.md#calling-with-gqtor)). A link that starts with a P1 call upgrades from P3 to GQTor once
  both ends know the other is a GQTor Signum.

### Measured GQTor links

Characters a minute over the whole transfer, start-up included, the simulator, PEP 3 kHz, GPL-3 text with
compression. All before 2026-12-24.

Deterministic links, 16 paired seeds, 60,000 characters or 200 s, 2026-12-19 base (before the protograph
codes became the default; [GQTor](gqtor.md#the-ldpc-codes-against-theory-and-protograph-codes-2026-12-19-simulator-gqtor_proto-on-since-12-20-gqtor_longcw-off)):

| Channel | Characters a minute |
|---|---|
| clean 14 dB | 40,942 |
| clean 25 dB | 73,675 |
| residential 25 dB | 28,863 |
| noisy urban 25 dB | 10,254 |
| NVIS 10 dB | 4,430 |
| NVIS 25 dB | 27,879 |
| bench radio model, 30 dB | 47,275 |

Deterministic links, 4 seeds a point, 60,000 characters or 200 s, 2026-12-23/24 (the base of the rung
controller work, before the 12-24 defaults; `wip` ladder notes): clean 10 dB 38,917; clean 20 dB 77,723;
quiet rural 14 dB 18,843; quiet rural 20 dB 37,962; residential 16 dB 13,778; polar flutter 12 dB 11,138;
polar flutter 18 dB 27,728; NVIS 20 dB 25,094.

The top of the ladder, 2026-12-06 (3 runs, 60,000 characters in 200 s;
[GQTor](gqtor.md#performance--measured-in-the-simulator-not-yet-on-air)): clean 40 dB about 161,000 (P3 on
the same channel about 34,000); clean 26 dB about 101,000. At SL14 on a clean channel the link delivered
about 6.4 kbit/s after ARQ, against SL14's 9.27 kbit/s inside a burst; 82 % of the airtime was data.

The floor (deterministic links, 60,000 characters offered, 300 s, 12 seeds; 2026-12-20 and 2026-12-23):

| Channel | `GQMIn` | Characters a minute |
|---|---|---|
| clean −11 dB and −12 dB | 3 (default) | 470, all at MF3 (every MF3 block decodes) |
| clean −12 dB | 1 | 340 |
| clean −14 dB | 1 or 3 | 0 (links up, nothing delivered in 300 s) |
| NVIS −6 dB | 3 | 441 (with `GQTOR_MF_FADE_HOLD`, 2026-12-23; 407 before) |
| NVIS −8 dB | 3 | 267 |

The floor links run above the uncompressed bytes a minute in the table above because of the deflate
compression.

## P4 (not implemented in Signum)

Signum does not send or receive P4. This section is for comparison, and is less complete than the others:
nothing in it has been checked against Signum's code or measured by Signum.

**Source and credit.** This section is adapted from Saul St John's (W9SSJ) protocol descriptions in the
hfmodem project (`docs/protocols/pactor/pactor4-framing.md`, `pactor4-c2-derivation.md` and
`docs/viz/pactor4-explained.html`), licensed under
[Creative Commons Attribution 4.0](https://creativecommons.org/licenses/by/4.0/). Those notes in turn rest on
the manufacturer's published P4 protocol description and on recordings of real stations. Changes: shortened,
reorganised, and the bit rates below calculated here from their packet sizes and the cycle lengths.

### Signal

Unlike P3's parallel carriers, P4 is a **single-carrier** system. It has three physical layers:

| Layer | Levels | Signal |
|---|---|---|
| Chirp | SL1 | two differential-BPSK carriers starting at 550 and 1530 Hz and sweeping upward at 294 Hz/s; 15 ms symbols (66.7 symbols/s on each carrier), staggered by half a symbol |
| Robust | SL2-SL4 | a differential symbol spread by a complex sequence of 16 chips (SF16: 112.5 symbols/s) or 8 chips (SF8: 225 symbols/s), at 1800 chips/s |
| Normal | SL5-SL10 | one carrier centred at 1500 Hz, 1800 symbols/s, BPSK, QPSK, 8-PSK, 16-QAM or 32-QAM (specific 16- and 32-point constellations, not square grids), root-raised-cosine pulse (129 taps); a known 32-symbol training sequence every 208 symbols for the receiver's equaliser |

The normal mode occupies roughly 280-2720 Hz (the −26 dB points of an offline rendering), so it needs the
radio's full 2.4 kHz passband, like P3.

### Packets, coding and the cycle

- **The net packet** is the source-coded data, one status byte and a CRC-16 (X.25, little-endian), and the
  whole field is whitened with a 32-bit scrambler reset every packet. The status byte carries the packet
  counter, the source-coding mode and one of four states: normal, CLOSE, CHANGEOVER (over to the other
  station) or speed-up.
- **The code** is a **turbo code**: two eight-state recursive systematic convolutional encoders (transfer
  function (1 + D + D³) / (1 + D² + D³)), the second fed through an interleaver; rate 1/3, or 1/2 or 5/6 by
  puncturing. A second permutation places the coded symbols in the packet. P1, P2 and P3 use plain
  convolutional codes, so this is P4's main gain in coding.
- **The cycle** is the family's: short packets in a 1.25 s cycle, long packets in a 3.75 s cycle, with the
  receiving station's short answer in the same cycle. A normal SHORT packet lasts 0.80 s on the air, a normal
  LONG 3.30 s. The robust layer has its own control words (a [64, 6, 32] Walsh code carrying a six-bit value),
  used for the link set-up and for acknowledgements on weak links.
- **Set-up:** a P4 link opens either with robust short packets or from a P1 link, and then switches to P4
  (hfmodem's `pactor4-entry.md` describes both routes).

### Rates

Net bytes per packet (data + status + CRC), from the hfmodem notes; the bit rates are **calculated** here as
net bits divided by the cycle, assuming one packet per cycle and every packet acknowledged, so they are
upper limits before compression (the data field is three bytes smaller than the net packet). Signum has
measured no P4 throughput and no S/N threshold; the manufacturer publishes its own figures.

| Level | Layer and form | Modulation | Code rate (calculated) | Net bytes | Cycle | Net bit/s (calculated) |
|---|---|---|---|---|---|---|
| SL1 | chirp | DBPSK on 2 sweeping carriers | 1/2 (the P2 K = 9 code) | 25 | not stated | not calculated |
| SL2 | robust LONG, SF16 | spread DPSK | not stated | 43 | 3.75 s | 92 |
| SL3 | robust LONG, SF16 | spread DPSK | not stated | 72 | 3.75 s | 154 |
| SL4 | robust LONG, SF8 | spread DPSK | not stated | 144 | 3.75 s | 307 |
| SL5 | normal LONG | BPSK | 1/3 | 206 | 3.75 s | 439 |
| SL6 | normal LONG | BPSK | 5/6 | 517 | 3.75 s | 1,103 |
| SL7 | normal LONG | QPSK | 5/6 | 1,034 | 3.75 s | 2,206 |
| SL8 | normal LONG | 8-PSK | 5/6 | 1,552 | 3.75 s | 3,311 |
| SL9 | normal LONG | 16-QAM | 5/6 | 2,069 | 3.75 s | 4,414 |
| SL10 | normal LONG | 32-QAM | 5/6 | 2,587 | 3.75 s | 5,519 |
| SL5/6 | normal SHORT | BPSK | 1/3 | 43 | 1.25 s | 275 |
| SL7 | normal SHORT | QPSK | 1/3 | 87 | 1.25 s | 557 |
| SL8 | normal SHORT | 8-PSK | 1/3 | 131 | 1.25 s | 838 |
| SL9/10 | normal SHORT | 16-QAM | 1/3 | 175 | 1.25 s | 1,120 |

The code rates are calculated from the packet sizes: a LONG body is 4,968 symbols and a SHORT body 1,056, so
for example SL7 LONG carries 1,034 × 8 = 8,272 data bits in 4,968 × 2 = 9,936 coded bits (5/6). At SL10 the
calculated 5,519 bit/s is about twice P3's top net rate (2,722 bit/s, long SL6) and about 60 % of GQTor's
SL14 burst rate, in a similar bandwidth.

## The four side by side

Calculated top rates and measured S/N, from the sections above.

| | P1 | P2 | P3 | GQTor M-FSK floor | GQTor OFDM |
|---|---|---|---|---|---|
| Waveform | 2-tone FSK, 200 Hz shift | 2 carriers, DPSK, RRC pulses | up to 18 carriers, 120 Hz apart, DPSK | 16-tone M-FSK, hopping over 500-2600 Hz | OFDM, 22 carriers, 100 Hz apart |
| Symbol rate | 100 / 200 Bd | 100 Bd per carrier | 100 Bd per carrier | 7.5-120 symbols/s | 80 symbols/s per carrier |
| FEC | none (CRC only) | convolutional K = 9 | convolutional K = 7 (SL1 K = 9) | GF(16) LDPC | binary LDPC, 2-4 codewords a block |
| ARQ | fixed 1.25 s cycle, memory ARQ | fixed 1.25 / 3.75 s cycle, memory ARQ | the same | bursts, selective repeat | bursts, selective repeat, memory ARQ |
| Levels | 2 | 4 | 6 | 5 | 10 (plus SL7b) |
| Top net rate (calculated) | 128 bit/s | 588.8 bit/s (long) | 2,722 bit/s (long SL6) | 197 bit/s (MF5, in a burst) | 9,270 bit/s (SL14, in a burst) |
| Deepest measured threshold | not comparable (bandwidth not stated) | not measured | not measured | MF1 −21.6 dB PEP 3 kHz (90 % of blocks) | SL5 0.5 dB PEP 3 kHz (90 % of blocks, white noise) |

## Sources

- The code (parameters, timing, frames, codes): `src/modem/signum/p1_frame.hpp`, `p1_station.hpp`,
  `p2_codec.hpp`, `p2_station.hpp`, `p3_modem.hpp`, `p3_codec.hpp`, `p3_levels.hpp`, `p3_lv23.hpp`,
  `p3_sl6.hpp`, `p3_long.hpp`, `p3_long_tables.hpp`, `gqtor_phy.hpp`, `gqtor_codec.hpp`, `gqtor_mfsk.hpp`,
  `gqtor_link.hpp`, `gqtor_compact.hpp`, `gqtor_stream.hpp`, `src/gqtor_modes.hpp`.
- Measurements: [GQTor](gqtor.md) (the ladder, the threshold and code sections of 2026-12-19, the channel
  estimate of 2026-12-23/24, the floor sections), [modes](modes.md), [releases](releases.md), and the
  project's simulator notes of 2026-12-07 to 2026-12-24 (single-block M-FSK sweeps, per-level OFDM
  thresholds, P1-P3 receive-side link runs, the ladder and blanking runs), which are not published.
- The simulator and its channels: [Testing without radios](simulators.md).
- P4: Saul St John's (W9SSJ) protocol descriptions in the hfmodem project, CC BY 4.0 (see [P4](#p4-not-implemented-in-signum)).
