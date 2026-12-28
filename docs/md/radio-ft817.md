# Yaesu FT-817

Signum sets up a Yaesu **FT-817**, **FT-817ND** or **FT-818** the way it does
an [IC-7300](radio-ic7300.md) or an [FT-891](radio-ft891.md), with its audio
and keying through a [Digirig](https://digirig.net/) on the radio's rear
**ACC** jack. One difference matters and shapes everything below:

> **The FT-817 does not expose its menu over CAT.** Unlike the FT-891 — whose
> every menu item can be read and written over its modern text CAT — the
> FT-817 speaks the old 5-byte CAT protocol, which can only read and set the
> frequency, mode, PTT and a few status bytes. There is **no documented CAT
> command to read or write the FT-817's menu**. So Signum does the part it can
> do safely over CAT (reads the frequency and mode, sets the operating mode to
> **DIG**), and the handful of **menu items you set by hand once** are listed
> below. Nothing undocumented (no EEPROM poking) is ever sent to the radio.

## What is connected

The FT-817 has no USB of its own. Everything reaches it through the Digirig:

| On the Digirig | To the FT-817 | Carries |
|---|---|---|
| its serial port (TXD/RXD) | the ACC jack's CAT pins | **CAT** (5-byte, 8N2) |
| that same serial port's **RTS** | the ACC jack's PTT pin | **keying** |
| its C-Media sound card | the ACC jack's data-audio pins | **transmit and receive audio** |

So the Digirig *is* the radio interface here — CAT, keying and audio on one
cable to the ACC jack. The radio's **CAT RATE** (menu #14) must match; Signum
finds it for you (it tries the port's current rate first, then each rate).

Keying is the Digirig's **RTS**, not CAT. During set-up Signum holds RTS low,
so reading the radio never keys it; while it briefly raises RTS to change the
serial rate, that is an unmodulated SSB carrier at essentially zero output.

## Set it up

```
signum --detect-ft817
```

finds the Digirig/FT-817, reads the frequency and mode, and shows what the
set-up would do — **changing nothing**. Then:

```
signum --configure-my-ft817-and-overwrite-its-settings
```

saves the radio's current mode to a backup, sets the operating mode to **DIG**
(so the audio is on the ACC jack where the Digirig is), verifies it, and
writes Signum's own settings for this radio (`radio-ft817.conf`: the Digirig's
sound card, RTS keying, and a rigctld Signum runs itself for the frequency so
Pat can QSY) and `radio = auto` to the settings file. It does **not** change
the frequency and does **not** transmit.

Add `--ft817-no-cat` if you want keying only, with the frequency set on the
radio's own dial and **no** rigctld (so Pat cannot QSY) — see
[Signum's settings](#signums-settings) below.

`signum --backup-ft817-settings` saves just the CAT-readable state (frequency
and mode) to `~/.config/signum/ft817-backup-SERIAL-TIME.conf`; it is **not** a
full-menu backup, because the radio will not give the menu over CAT.
`signum --restore-ft817-settings FILE` sets the mode in such a backup back.
`--ft817-serial N` picks one Digirig when there is more than one.

## The menu items to set by hand (once)

These are the settings Signum cannot reach over CAT. Set them on the radio
once (**[A/B/C]** then **[F]**/**[SELECT]** to the menu — see your manual):

- **DIG MODE (menu #26) = `USER-U`.** This makes the radio's **DIG** mode behave
  like upper-sideband data with the ACC-jack audio — what Signum's P1/P2/P3
  modes need. (`USER-L` would be lower sideband.)
- **Transmit audio level.** On the FT-817 the DIG/data drive is set mostly by
  the audio you send it, not a radio menu — so you set it with the Digirig's
  output level (the Linux mixer) and Signum's transmit level, below. Keep it
  low enough that the **ALC** barely moves.
- **The Digirig's own automatic gain control must be off.** Its sound chip has
  one, on by default and back on whenever the Digirig is unplugged. On the bench
  (2026-12-10) it turned the gain up on the noise between bursts, so a nearby
  station's bursts arrived clipped (39 % of the samples at full scale) and OFDM
  decoded at ~10 dB while the M-FSK call read 42 dB. The set-up writes
  `alsa-mixer = Auto Gain Control=off;Mic Capture Volume=0`, applied at every
  start; by hand: `amixer -c Device cset name='Auto Gain Control' off`. On that
  bench a playback level of −21 dB (`Speaker Playback Volume=39`) with
  `tx-gain -7` kept the ALC at zero on the lowest power setting.
- **The radio's AGC: AUTO (or SLOW), not FAST.** On the bench (2026-12-10, a
  strong signal from a nearby IC-7300) FAST cost about 5 dB on OFDM: the median
  block SNR fell from 17 dB on AUTO to 12 dB, and the link ran two levels lower.
  A fast AGC rides the OFDM signal's peaks within a burst. A slow one holds its
  gain through the burst; its slow recovery afterwards (the noise took ~10 s to
  come back) is handled by GQTor's floor tracking. OFF would let a strong
  signal clip the audio.
- Optional: turn **AM/FM mic gain**, **DSP/NB** and the like to taste; they do
  not affect data on the ACC jack.

## Signum's settings

The set-up writes `radio-ft817.conf` beside the settings file:

```
alsa        = plughw:CARD=Device
ptt         = rts:/dev/serial/by-id/usb-Silicon_Labs_CP2102N_..._...-if00-port0
own-rigctld = 1020:/dev/serial/by-id/usb-Silicon_Labs_CP2102N_..._...-if00-port0:9600:serial_handshake=None,rts_state=OFF,dtr_state=OFF
rig-freq    = 127.0.0.1:4532
```

`alsa` is the Digirig's sound card; `ptt` keys the ACC-jack PTT by raising the
Digirig serial port's RTS. `own-rigctld` tells Signum to **run and supervise
its own Hamlib rigctld** for the FT-817 (model 1020) on `127.0.0.1:4532` — so
Pat can change the frequency (QSY) and the GUI shows the radio's kHz
(`rig-freq`), with **no separate rigctld service to install or start**. That
rigctld does CAT **frequency only**; Signum still keys by RTS, which is why the
conf holds RTS and DTR low (`rts_state=OFF,dtr_state=OFF`) so the rigctld never
keys the radio when it opens the port, and turns hardware flow control off
(`serial_handshake=None`) so RTS stays free for keying. CAT and keying share
the one Digirig serial port: the keying open sits at speed B0, where the USB
chip keeps the rate rigctld set, so the two coexist.

The rigctld starts and stops with Signum (it dies if Signum dies, and Signum
restarts it if it exits). If you already run your own rigctld on `4532`, stop
it first.

`--ft817-no-cat` writes just `alsa` and `ptt` (RTS keying, no rigctld): the
frequency is then set on the radio's own dial and Pat cannot QSY.

With `radio = auto`, Signum uses these whenever the Digirig is the only radio
plugged in; with an IC-7300 or FT-891 also present, name the radio
(`radio = ft817`).

## Transmit level

Start Signum, send a tuning carrier or let it key on a link, and raise the
transmit audio (the Linux mixer's playback level for `plughw:CARD=Device`, or
Signum's `tx-gain`) until the radio's **ALC** meter just begins to move, then
back off slightly. The FT-817 is a 5 W QRP radio; overdriving it splatters and
distorts the data. See also [Radio set-up](radio-setup.md#audio-levels).

## On 2 m SSB

At 144 MHz the FT-817's drive level, its frequency error and the Digirig's capture gain all matter far more than on HF. The measured settings are in [2 m SSB: FT-817 to IC-9700](radio-2m-ssb.md).

## Switching between radios

`radio = auto` picks the radio by its USB: an IC-7300 or FT-891 by its own
serial chip, and a lone Digirig (no FT-891, no IC-7300) as the FT-817. Plug in
one radio at a time and Signum follows it; plug in two and name one with
`radio = ft817` (or `ic7300`, `ft891`) in the settings file. Each radio keeps
its own `radio-NAME.conf`.
