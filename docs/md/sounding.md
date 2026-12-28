# Soundings

A **sounding** is a short transmission that says *"this station, at this grid
square, is on this channel and can be called here"*. Any station that hears it
learns that the path is open and measures it: the signal-to-noise ratio, the
frequency offset, how fast the path is fading. Soundings are the base of
automatic link establishment (ALE): a station picks the channel to call on from
the soundings it has heard.

Signum's sounding is its own narrow mode, designed to meet the U.S. amateur
rules (below). A sounding goes out when the operator asks for one (`SOUND`,
`--sound-once`) or when a [schedule](schedule.md) entry says so. The same
waveform carries [ALE](ale.md) frames: CALL, PROBE, ACK and REPORT (type
letters `C`, `P`, `A`, `R`, the same 24-byte payload), described there.

Over an external modem (VARA, ARDOP, KISS, AX.25, SCS) or TCP there is no sounding waveform: the equivalent is a
connect-and-ACK [probe](#probes-over-external-modems-and-ip), recorded in the same channel chart.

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

Nothing here makes an unattended sounding legal by itself: the
[scheduler](schedule.md#the-us-rule-checks---rules-us-the-default) applies the
segment checks and the control-operator rules to soundings and
[ALE](ale.md#the-rules-us---rules-us-the-default) frames.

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

A receiver acts only on the types and versions it knows; this release knows
SOUND versions 1, 2 and 3 (below) and ignores every other frame. A new frame type or version can
be added later without changing the waveform. A signed SOUND (version 3, "Signed
soundings" below) adds a tag and hides nothing; a type for encrypted content
would be for non-amateur builds only.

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

### Version 2: latitude and longitude

A station that sends its position as decimal latitude and longitude
(`--position-precision ll2`..`ll5`, [positions](position.md)) sends **SOUND
version 2**. Its frame is 41 bytes (type, version, a 37-byte payload, the
CRC), coded the same way at its own length: 328 information bits, a rate-1/4
code of 1312 coded bits (`Mfsk::nb_code(1312, 328)`), 328 data symbols plus
the same 16 sync symbols spread over 344 (`floor(i * 344 / 16)`). The CRC
covers bytes 0-38 and is XORed with 0x5D0D as in version 1.

| Bytes | Length | Field |
|---|---|---|
| 2-11 | 10 | call sign, as version 1 |
| 12-15 | 4 | channel id, as version 1 |
| 16-19 | 4 | UTC time, `HHMM` |
| 20-28 | 9 | latitude, decimal degrees, sign always given, 2-5 decimals, left-aligned, space-padded: `+39.53   ` |
| 29-38 | 10 | longitude, the same: `-104.77   ` |

Example: `SN0GQ-12   40A 1405+39.53   -104.77   ` (as the log and API show it).
There is no locator in version 2: a station that sends a locator (`grid4`,
`grid6`, the default) sends version 1.

**Airtime** (measured, `tests/sounding_test.cpp`): the frame 45.87 s
instead of 32.00 s (+13.87 s, 43 %); the whole transmission with the 20 wpm
CW ID 49.5 s instead of 35.6 s. Occupied bandwidth is the same (the same
tones).

**Receiving:** every look tries both frame lengths, so a version 1 receiver
of this release decodes both; an older Signum ignores version 2 (its CRC and
length do not match). The look window grows from a frame and a quarter of the
short frame to the long frame plus a quarter of the short one (54.4 s of
audio, inside the 54.6 s ring). Decoded at -12 dB and +60 Hz in the unit test;
its thresholds have not been swept separately (a longer code at the same rate:
expected no worse than version 1's).

**CPU** (build VM, one core, noise only): a look with both lengths takes
4.7 s every 8 s, against 1.6 s for the version-1-only look before, so
`SOUNDRx` now costs about 58 % of a core instead of 20 %. Nearly all of it is
spent decoding the acquisition's three best candidates of each length, which on
plain noise all pass the score threshold (scores ~2 against a threshold of 1):
a tighter candidate threshold could cut most of it, but it has to be measured
against the decode thresholds first and is not done yet. `SOUNDRx` stays off
by default.

## Signed soundings

Only in a build with signing (`./configure --enable-signing` or `--enable-encryption`, the release packages since
3.0.0-pre5) **with signing switched on** (`--encryption signing` or more; [the switch](signing.md#the-switch)). With
the switch off (the default), or in a build without signing, soundings are always the unsigned version 2 frame,
received signatures are not checked, and the Soundings tab shows no signing keys; `--sound-sign on` is kept (and
acts once signing is on) in a build that can sign, ignored with a warning in one that cannot.

Off by default (`--sound-sign on`, or the Soundings tab). A signed sounding
proves it came from the station whose call it carries; it hides nothing. The
text stays readable and the tag obscures nothing of its meaning, which is why
it is offered on amateur frequencies (a reading of 97.113(a)(4), not a ruling).

**The choice: delayed key disclosure (TESLA), not a shared key.** A key sent
in the clear and shared by everyone who verifies authenticates nothing:
anyone holding it can sign. Encrypting it in transit is not allowed on amateur
frequencies. Public-key signatures (Ed25519) would do, but a signature is 64
bytes: a sounding three times as long. TESLA gives an 8-byte tag with keys
that can be sent in the clear:

- Each station makes a **chain** of 768 keys, one per 15-minute UTC interval
  (8 days): a random secret K(767), and K(i-1) = SHA-256(K(i)). K(0), the
  **anchor**, commits to all of them.
- A sounding in interval i carries the chain id and an 8-byte tag,
  HMAC-SHA256 under a key derived from K(i), over the version-1 text and the id.
- K(i) is published only after interval i **and 15 minutes more** are over,
  in the station's key file, which goes to its peers by sync (in the clear,
  `.signum/keys/<CALL>.json`).
- A receiver keeps the sounding as **pending** until the key arrives, checks
  the key against the anchor (hashing it down i times), then the tag. A
  sounding received after its key could be public proves nothing and is
  **late**. Nothing is negotiated on the air.
- **Rotation**: a new chain every 7 days, each lasting 8 (a day of overlap).
  The key file carries a **link**: the new anchor, tagged under a key of the
  old chain that is not yet disclosed. A receiver takes the new chain once
  that key arrives and the link checks. Old chains drop out after they end.
- **The first anchor** of a station is taken on first use, as SSH does. Its
  fingerprint (16 hex digits) is in the Soundings tab to compare by voice or
  text; `keys_forget` drops a station's keys after a genuine reset.

Replay protection comes from the time: the tag is bound to the interval of
the sounding's own UTC `HHMM`, and a copy heard after the key's disclosure is
late. The receiver's clock has to be right to within a few minutes (it is
also needed for the schedule).

Known limits, accepted by the owner: the keys are static between rotations and
distributed automatically; anyone who gets a station's secret file
(`~/.local/state/signum/keys/secret.json`, mode 0600) can sign as it until the
chain ends. Verification needs the key file to arrive by sync, so a station
never synced with shows `unknown`, and a sounding is `verified` only after the
next sync that carries its key (15 minutes or more later).

**Verdicts** (API, GUI list and map, `--on-event` `signed`): `verified`,
`pending` (the key has not come yet), `failed` (wrong tag, or a key that does
not hash to the anchor), `late`, `unknown` (no keys for that station),
`unsigned` (a station that has keys sent an unsigned sounding).

**Frame: SOUND version 3** = version 1 plus a 9-byte trailer (key id, tag):
37 bytes, any byte values (8-bit clean). Measured airtime 41.6 s against 32.0 s
for version 1. A signed sounding carries a 6-character locator (a station set
to send latitude and longitude sends the locator of that position when
signing; version 2 plus a trailer would not fit the receive window). A
receiver looks for version 3 only while it holds some station's keys, so
the extra decoding costs nothing until then. The other side of that: **a station that holds
no keys at all does not decode signed soundings**; sync with the signing
station first. (Looking for all three frame sizes always would cost about
half a core more on SOUNDRx; see CPU above. A tighter candidate threshold
would remove most of it, at a cost in sensitivity not yet measured.) Keys go
with the sync after the one that made the station's folder; a scheduled sync
carries them at once.

**Commercial builds** (`--enable-encryption`, `--rules none`): the frame
layer leaves room for a symmetric net key (one shared key per net, sent over
encrypted sync and rotated the same way) and for an encrypted payload as a new
frame type that amateur builds never send. Neither is built yet.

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

## Probes over external modems and IP

Signum's own sounding is a broadcast frame on Signum's own waveform; a VARA, ARDOP, KISS, AX.25 or SCS modem cannot
carry it, and neither can TCP. Over those, "sounding" means what the owner asked for (2026-12-27): **can I connect,
with this mode on this frequency, and get an ACK from the other end?** A **probe** is exactly that: the station calls
a named station over the transport, a tiny **PROBE** goes over the link, the far Signum answers **PROBE-ACK**, and
the link is closed. It is a periodic connectivity check, recorded in the [channel chart](schedule.md) beside the
HF soundings, so an FM or packet path, or an IP path, shows up the way an HF sounding does.

It is **Signum to Signum**: the far station must be a Signum that is listening on that transport (the same switch
that answers sync and chat calls: `--sync-listen` or `--chat-listen`; no other action). Against anything else the call
may connect but no ACK comes, and the probe is recorded as failed ("connected, but no PROBE-ACK in 45 s").

### What goes over the link

Two frames, versioned (`probe` in [compatibility.md](compatibility.md); source `src/transport/probe.hpp`), 8-bit clean,
about 25 bytes with a six-letter call, the first bytes on the link:

| Field | Bytes | |
|---|---|---|
| magic | 4 | `A5 3C 50 52` (not a sync or chat marker, so the far end tells a probe from a sync at once) |
| version | 1 | 1 |
| type | 1 | `P` PROBE, `A` PROBE-ACK |
| flags | 1 | 0 |
| nonce | 4 | chosen by the caller; the ACK echoes it |
| S/N | 1 | an ACK: the S/N in dB (signed byte) that the answering modem reports of the caller; `80` = none |
| call length, call | 1 + n | the sender's call sign (the call the transport proves wins when it knows one: an AX.25 or VARA call, the TCP handshake's) |
| CRC-16 | 2 | CCITT-FALSE over every byte before it |

A station that gets a PROBE of a version it does not read says so in its log and does not answer; the caller records
"no PROBE-ACK". The answering station closes the link after 20 s if the caller has not.

### What is recorded

Each probe, at either end, is one sample in that station's channel chart, in the cell for **the far station, the
transport the link ran on** (`vara-fm`, `vara-hf`, `ardop`, `ax25`, `kiss`, `pactor`, `internet`, `rf-ip`), **the
frequency** and the UTC hour:

- **pass or fail**, with the reason for a fail: no answer from the station (the modem's own words: "no answer",
  "refused the call"), "connected, but no PROBE-ACK in 45 s", "the link dropped before the PROBE-ACK came",
  "no answer in 240 s". A probe that could not be tried at all (no way to that station over the transport, the modem
  not set up, another link up for two minutes) is **not** a sample: it is reported in the run's result and nowhere
  else, so a missing modem does not look like a dead path.
- **the connect time** (from the call to the link coming up) and **the round trip of the PROBE and its ACK** (the
  link's own latency, measured end to end through the modem), as means over the passes.
- **what the link gives**, where the modem says it (each is left out when it does not): the **S/N** its modem reports
  of the far station (VARA, ARDOP and XARA FM and the others that send one: a sample in the chart's S/N, so the Soundings
  map colours and the chart's S/N cells use it); the **S/N the far modem heard us at** (in the ACK; kept the way ALE
  keeps an ACK's: how it hears us); the **speed level** (VARA-style levels, the PACTOR level); the **bit rate**
  (VARA's BITRATE, or the KISS link's measured rate); the **retries** (frames sent again, rejects, the SCS modem's tries).
- the **frequency**: the entry's `khz` when it has one (and the scheduler's radio is moved to it when it controls a
  radio: the shared-radio case); else the frequency the declared [watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)
  gives that transport at that time; else **0, "not known"**. An external modem keeps its own radio and Signum cannot
  read it, so nothing is guessed.

A chart cell that holds probes carries: the probes made and answered, the aged pass count (the same 7-day half-life
the S/N means use), the means of connect time, round trip, bit rate and retries, the last speed level, and the last
probe's time, result, S/N and reason. The chart file is `signum-lqa` version 2 once it holds a probe, and is still
written as version 1 while it holds none (so an older build keeps reading it; **an older build refuses a version 2
chart**, said why, until it is updated). Soundings and links are unchanged. The chart tab shows a probe cell as
*answered/sent* for that UTC hour, green when the last one was answered and red when it failed, with the details in its
tooltip; the Soundings map and its station list count a probe as the station's latest evidence: an ACK is **good**, a
failure is **weak**, and either is **stale** after an hour. ALE reads only Signum-modem cells, so a probe over FM is
never mistaken for an HF sounding.

Everything else that learns from links learns from a probe: the transport Hub's call statistics (a call that connected
or failed counts for the ranking of the transports), and the contact history routing uses (a probe that was answered is
a contact over that transport at that hour; one that connected and got no ACK is a lost one).

### Running probes

- **From a schedule** ([schedule.md](schedule.md)): a `probe` or `sound` entry whose `transport` is an external one
  (`vara-fm`, `vara-hf`, `ardop`, `ax25-1200`, `ax25-9600`, `robust-packet`, `kiss`, `tcp`) probes the stations in
  `peer`: a call, a list (`N0AAA,N0BBB-7`), `@LABEL` (every station given that label on the Soundings map) or `*`;
  empty means every station the address book (and the node records) has a way for over that transport, at most 20 per run,
  one after the other. The result of the entry is "3 of 4 answered over vara-fm" with each station's line. An entry can
  repeat (`every`) down to every 5 minutes. A `qsy` entry on the transport moves the rig (the shared-radio case);
  `sync` and `listen` do not exist over an external transport.
- **By hand**: the Schedule tab's **Link probe** (transport, the station in the call box, **Probe link**; the result shows in the Soundings tab's chart), the console's
  `SCHED PROBE PEER [KHZ] [TRANSPORT]`, and the WebSocket's `sched_probe` with a `transport`. Without a transport it is the
  ALE probe on Signum's own modem, as before.
- **Answering**: nothing to switch on beyond listening. Each probe answered is logged (`[probe]`), put in the chart, and
  sent as the `probe` event.

### Airtime, the radio, the law

- A probe is the modem's **own connect**: nothing is keyed by Signum, and nothing is sent that the modem was not
  already set up to send. **The station identification is the modem's** (VARA, ARDOP, AX.25 and PACTOR identify
  themselves in their frames; TCP is not on the air). The U.S. rule checks in `--rules us` are for Signum's own
  emissions and are **not applied** to an entry over an external transport (a schedule says so with a note); the operator
  answers for the modem's emission and, where it matters, for a control operator being present: an `attended` entry
  still sends only while **I am here** is pressed (or run by hand).
- Airtime is limited: a repeating probe entry must be at least 5 minutes apart (a schedule that asks for less is
  refused), a run probes at most 20 stations, the same station over the same transport is not probed again within a
  minute by a scheduled entry, and only one link exists at a time (a probe waits up to two minutes for another link to end
  and then skips the station, saying so).
- Over **TCP** (`tcp`, `internet`, `rf-ip`) the probe is the same code with no radio: this is how **soundings over IP**
  work for the IP mesh. A probe that connects and is answered tells the path is up, with the connect time and round trip;
  there is no S/N or bit rate to report.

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
