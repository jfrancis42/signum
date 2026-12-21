# Soundings

A **sounding** is a short transmission that says *"this station, at this grid
square, is on this channel and can be called here"*. Any station that hears it
learns that the path is open and measures it: the signal-to-noise ratio, the
frequency offset, how fast the path is fading. Soundings are the base of
automatic link establishment (ALE): a station picks the channel to call on from
the soundings it has heard.

Signum's sounding is its own narrow mode, designed to meet the U.S. amateur
rules (below) so that a later, unattended ALE phase can use it. **In this
version a sounding is sent only when the operator asks for one** (`SOUND`, or
`--sound-once`). There is no schedule and no unattended sounding.

This page is the public documentation of the format: everything needed to
build a compatible transmitter or receiver is here or in the named GPL source
files.

## Sending and hearing soundings

| Command | Option | What |
|---|---|---|
| `SOUND [CHAN]` | `--sound-once [CHAN]` | send one sounding and the CW ID now (refused during a link or a call, while we are transmitting, or while the channel is busy). The option sends one as soon as the station is in standby and then exits |
| `SOUNDRx 0/1` | `--sound-rx` | decode other stations' soundings while in standby (off by default) |
| `SOUNDHz N` | `--sound-hz N` | the audio centre, Hz, 400-2600 (default 1500), for sending and for the search |
| `SOUNDGrid LOC` | `--grid LOC` | our Maidenhead locator in soundings, 4 or 6 characters (`-` clears it) |
| `SOUNDChan ID` | `--sound-chan ID` | the default channel id in soundings, up to 4 of A-Z 0-9 . - (`-` clears it) |

A decoded sounding shows up four ways:

- the log: `[sound] RX SOUND N0GQ DM79LJ ch 40A at 1405Z: S/N -12.3 dB, offset +37.2 Hz, drift +0.05 Hz/min, fading 0.21 Hz, S4 0.18, 3 iterations`
- the station log (`--station-log`): one JSON line, `{"type":"sounding",...}` (fields below)
- the web GUI's WebSocket API: a `{"type":"sounding",...}` message on the `monitor` stream
- `--on-event` and `--mqtt`: the event `sounding` with the arguments
  `call grid channel snr offset` (grid and channel may be empty)

The JSON fields: `t` (Unix time of the report), `frame` (the 25 characters as
received), `call`, `grid`, `channel`, `utc` (HHMM from the frame), `snr_db`
(S/N in 2500 Hz, as every Signum S/N), `offset_hz` (the sounding's frequency
against where it should be; positive = received high), `drift_hz_min` (the
change of that offset over the 32 s frame), `fading_hz` (the fading rate, as a
Doppler spread: `-1` too weak to measure, `99` faster than ~2.9 Hz),
`s4` (scintillation index: the standard deviation of the received power over the
frame divided by its mean, noise removed; 0 = steady, ~1 = Rayleigh fading),
`delay_ms` (a rough delay spread, as two equal paths' delay; `-1` not measured),
`esn0_db` (per-symbol S/N after the decode), `iterations` (the decoder's
iterations to converge, of 100: a decode margin, low = easy).

What the measurements mean, and their limits, are under
[Measurements](#measurements).

## The rules this is designed to (U.S., 47 CFR Part 97)

| Rule | What it asks | How the sounding meets it |
|---|---|---|
| 97.309(a)(4) | a digital code whose technical characteristics are publicly documented | this page and the GPL source |
| 97.113(a)(4), 97.309(a)(4) | no messages encoded to obscure their meaning | plain ASCII text in 8-bit bytes; the forward error correction is a published code, not a cipher |
| 97.307(f)(3) | no compression that obscures the meaning, no encryption | none of either |
| 97.119(a), (b)(1) | identify; CW at 20 wpm or slower | every sounding ends with the call sign in CW at 20 wpm on the same audio centre, and the call is in the frame |
| 97.221(c) | an automatically controlled station answering outside the automatic-control segments: bandwidth 500 Hz or less | 99 % occupied bandwidth 149 Hz, 99.9 % 181 Hz (measured on the generated audio, below) |
| 97.221(b) | automatic control of RTTY/data in the listed segments | the sounding also fits the narrow ACDS segments (e.g. 7.100-7.105 MHz) |

Nothing here makes an unattended sounding legal by itself: a schedule, the
segment checks and the control-operator rules belong to the later ALE phase.
In this version every sounding is sent by the operator.

## The waveform

| | |
|---|---|
| Modulation | 16-ary continuous-phase FSK, constant envelope |
| Tone spacing | 9.375 Hz (9600 / 1024) |
| Symbol | 1280 samples at 9600 Hz = 133.3 ms (7.5 baud); the tone is held for the last 1024 samples, the first 256 are a raised-cosine frequency glide from the previous tone (no phase jump, no amplitude change) |
| Tone group | 16 tones, 150 Hz wide, fixed (no hopping); the lowest tone is bin `round(centre / 9.375 - 7.5)`, so tone *t* is at `(b0 + t) * 9.375` Hz; at the default centre 1500 Hz that is bin 153: tones 1434.4-1575.0 Hz, group centre 1504.7 Hz |
| Frame | 240 symbols = 32.0 s: 224 data symbols + 16 sync symbols |
| Ramps | 10 ms raised-cosine amplitude ramp at each end of the frame |
| After the frame | 0.3 s of silence (keyed), then the CW ID |
| CW ID | the call sign without its SSID, International Morse (A-Z, 0-9, /), 20 wpm (a dot = 60 ms), 5 ms raised-cosine keying edges, at the group's centre (1504.7 Hz at the default) |
| Whole transmission | about 35.6 s for a 4-character call |

### Occupied bandwidth (measured)

On the generated audio (Welch spectrum, 8192-point FFT, the whole
transmission, `tests/sounding_test.cpp`):

| | 99 % power | 99.9 % power | power outside ±250 Hz of the centre |
|---|---|---|---|
| Whole transmission (frame + CW ID) | **148.8 Hz** (1429.7-1578.5 Hz) | 180.5 Hz | 0.0001 % |
| Frame alone | 148.8 Hz | 179.3 Hz | |
| CW ID alone | 82.0 Hz | 225 Hz | |

A real transmitter adds its own distortion; keep the audio level below ALC
action, as for any data mode.

### Sync and coding

- **Sync:** 16 of the 240 symbols are sync symbols, at positions
  `floor(i * 240 / 16)`, i = 0..15 (the first symbol is one). Sync symbol *i*
  carries tone `mix(i * 40503 + 777) mod 16`, where `mix` is the 32-bit hash
  `x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16`
  (`Mfsk::sync_tone`, `src/modem/signum/gqtor_mfsk.hpp`). The receiver finds a
  sounding from these and the data symbols' energy; there is no preamble.
- **Information:** 224 bits: the frame's 28 bytes (below), each byte most
  significant bit first.
- **Code:** a rate-1/4 low-density parity-check code over GF(16) (48 information
  symbols, 224 code symbols). Information symbol *i* is the 4 bits
  `info[4i] + 2 info[4i+1] + 4 info[4i+2] + 8 info[4i+3]`. The parity-check
  matrix is built by progressive edge growth with seed 7, 5 in 6 variable nodes
  of degree 2 and 1 in 6 of degree 4 (`Mfsk::nb_code(896, 224)` and
  `nb::Code::build`, `src/modem/signum/gqtor_mfsk.hpp` and `gqtor_nb16.hpp`);
  each code symbol is one data symbol's tone, in the order given by the fixed
  shuffles `Mfsk::nb_perm` and `Mfsk::perm` (same files). This is the same code
  family and mapping as GQTor's M-FSK floor; the sounding uses it at 896/224
  coded bits.
- **CRC:** CRC-16/CCITT, reflected, preset 0xFFFF, output inverted
  (`crc16_ccitt_reflected`, `src/util/crc16.hpp`), over the frame's first 26 bytes, then
  XOR 0x5D0D, so a sounding is never taken for any other Signum frame.

## The frame

The frame layer is **8-bit clean**: 28 bytes, any values, sent each byte most
significant bit first.

| Byte | Length | Field |
|---|---|---|
| 0 | 1 | frame type: `0x53` (`S`) = SOUND ("available on this channel, call me"); every other value is reserved |
| 1 | 1 | frame version: `1` for the SOUND described here |
| 2-25 | 24 | the payload: any bytes at this layer; its meaning is set by the type and version |
| 26-27 | 2 | CRC-16 (below) of bytes 0-25, high byte first |

A receiver acts only on the types and versions it knows; this version knows
SOUND version 1 and ignores every other frame. A new frame type or version can
be added later without changing the waveform. Any such type for authenticated
or encrypted content would be for non-amateur builds only: in amateur use only
the plain-text SOUND is ever sent.

**SOUND (type `S`, version 1):** the payload is 24 printable ASCII characters:

| Bytes | Length | Field |
|---|---|---|
| 2-11 | 10 | call sign, left-aligned, space-padded: A-Z, 0-9, `/`, at most one `-` followed by a 1-2 digit SSID; at least one letter and one digit |
| 12-17 | 6 | Maidenhead locator: 6 characters (`DM79LJ`), 4 and two spaces (`DM79  `), or six spaces (none given) |
| 18-21 | 4 | channel id, left-aligned, space-padded: A-Z, 0-9, `.`, `-`; four spaces = none given |
| 22-25 | 4 | UTC time the sounding was started, `HHMM` |

Example: the bytes `53 01` then `N0GQ-12   DM79LJ40A 1405` in ASCII, then the
CRC (type S, version 1, N0GQ-12, DM79LJ, channel 40A, 14:05 UTC). Signum's log
and API show a SOUND as its type letter and payload: `SN0GQ-12   DM79LJ40A 1405`.

A receiver accepts a SOUND only if the code converged, the CRC matches, the
type and version are S and 1, and every field is well formed (a real call sign,
a real locator, a valid time). A false decode has to pass all of them.

## Measurements

The receiver re-makes the decoded frame's waveform and measures the channel
from it (data-aided), symbol by symbol:

- **Timing:** to the sample on a steady channel (the start where consecutive
  symbols' channel gains agree best in phase); within tens of samples under
  flutter.
- **Offset:** within ±0.05 Hz on a steady channel, from the phase turn between
  symbols; ±3 Hz under 5 Hz flutter. The search covers ±160 Hz.
- **S/N:** the signal power from the per-symbol gains (plus the energy found one
  tone spacing either side, net of the window's leakage), the noise from what
  is left once the re-made signal is taken away, in 2500 Hz. Unbiased (within
  0.3 dB rms) on a steady channel from +10 dB down to the decode threshold.
  Under 5 Hz flutter it reads about 1.7 dB low.
- **Fading rate:** the correlation of the channel gain one symbol (133 ms)
  apart, from the symbol pairs whose tones are at most 19 Hz apart, reported as
  the Doppler spread whose Clarke spectrum gives it (J0(2π f T) = correlation).
  In the simulator it reads 0.3-0.6 Hz for a 0.5 Hz path and 0.6-1.1 Hz for a
  1 Hz path; at 0.1 Hz it is noisy (0-0.8 Hz). When the tone's energy spreads
  into its neighbours within a symbol (faster than ~2.9 Hz, where the
  correlation becomes ambiguous) it reads `99` ("fast").
- **S4:** the scintillation index of the received power over the frame.
- **Delay spread (rough):** the decorrelation of the gain between symbols whose
  tones are 75-140 Hz apart, against the close pairs, read as the delay between
  two equal paths (|R(Δf)| = |cos(π Δf τ)|). A 150 Hz signal resolves little:
  in the simulator a 3 ms two-path channel read 2.5-3.2 ms in 6 frames of 8,
  while 0.5-2 ms channels read anywhere from 0 to 3 ms. Treat a reading under
  ~2.5 ms as "short".

## Thresholds (simulator)

Single frames, measured with `tests/sounding_sweep.cpp` (the hfsim/atmos
channel models): 20 frames per point (40 at some), each at a random start,
phase and radio offset uniform in ±100 Hz. S/N is in 2500 Hz, as everywhere in
Signum. The MF1 column is GQTor's most sensitive data block on the same
channels and seeds, for comparison.

| Channel | Sounding 50 % | Sounding 90 % | MF1 block 50 % | MF1 block 90 % |
|---|---|---|---|---|
| no fading (AWGN) | -21.4 dB | -20.4 dB | -21.5 dB | -20.7 dB |
| AWGN, offset fixed at +100 / -100 Hz | -21.5 / -21.4 | -21.0 / -20.2 | | |
| moderate (0.5 Hz, 1 ms) | -19.8 | -18.4 | -19.7 | -18.3 |
| poor (1 Hz, 2 ms) | -20.0 | -18.2 | -20.0 | -18.4 |
| NVIS (0.3 Hz, 3 ms) | -20.5 | -18.6 | -19.3 | -18.3 |
| flutter (5 Hz, 1 ms) | -16.8 | -15.0 | -16.7 | -14.5 |
| residential (atmos) | -18.7 | -16.4 | -18.5 | -16.6 |
| noisy urban (atmos; a carrier at 1500 Hz) | -18.5 | -16.6 | -18.4 | -16.6 |
| polar flutter (atmos) | -15.6 | -13.3 | -15.5 | -14.0 |
| NVIS with a nearby storm (atmos) | -2.5 | -0.3 | -2.5 | -0.3 |

The narrow fixed group is as sensitive as hopping MF1 at the same rate on
every channel measured: the 16-ary FSK's own frequency diversity within the
group and the 32 s frame's time diversity are enough; hopping adds nothing
measurable at this length.

**False decodes:** none in 1200 noise-only looks of this frame (each 39 s of
audio, 13 hours: 200 looks each on plain noise, residential, noisy urban, NVIS
with a storm, polar flutter and NVIS crashes), none in 3000 looks (29 hours) of
an earlier 7-bit version of the frame on the same receiver, and no wrong text in
any of the 3,310 soundings sent through those channels at every S/N. A false decode has to converge the code and then pass the CRC-16 and
the field checks.

**CPU:** one look (35 s of audio, every 7 s while `SOUNDRx` is on) takes about
1 s of one core on a desktop x86 (noise only; ~0.8 s with a sounding), so about
15 % of a core. Expect several times that on a Raspberry Pi 4; `SOUNDRx` is off
by default.

## Why this waveform

- **Narrow by rule:** 500 Hz is the limit; the GQTor M-FSK floor hops its 16
  tones over 500-2600 Hz (about 2.1 kHz) and is out.
- **The floor's own modulation:** constant-envelope 16-FSK with the same tone
  spacing, symbol and code as MF1, the most sensitive GQTor rung. On a steady
  channel the narrow group decodes exactly where MF1 does (the energy per bit is
  the same). What it gives up is MF1's frequency hopping, which spreads a frame
  over many fades: on the channels measured that made no difference (see the
  thresholds).
- **Robust to offset:** a ±160 Hz search; the measured offset is the radio
  offset between the two stations, which ALE needs anyway.
- **150 Hz, not 500:** a wider group would carry the same information no
  better on a steady channel; a narrower one (fewer tones) loses the 16-ary
  FSK's efficiency. 150 Hz leaves room for three soundings side by side in a
  500 Hz segment, and the centre is configurable.
- **1500 Hz centre:** the middle of every SSB filter's passband, where the
  radio's group delay and amplitude ripple are smallest, and away from the
  low-frequency hum and the filter skirts.

See also: [GQTor](gqtor.md), [commands](commands.md), [options](options.md).

## Not a data rung

The sounding's waveform was also measured as a GQTor data block, to see whether
it could serve as a rung below MF1. At its own rate it decodes where MF1 does
(AWGN 50 % -21.4 dB against -21.5), so it adds nothing to the ladder. Halving
the rate (twice the symbol length) gains about 3 dB on steady and slowly fading
channels, but the hopping half-rate block gains as much as the narrow one, and
every half-rate variant fails under 5 Hz flutter, where MF1 still decodes
everything. So soundings stay soundings; a slower floor rung would be a separate
design.
