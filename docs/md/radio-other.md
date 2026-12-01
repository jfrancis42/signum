# Any other radio

Signum has a guided set-up for three radios — the [IC-7300](radio-ic7300.md),
the [FT-891](radio-ft891.md) and the [FT-817](radio-ft817.md) — where it finds
the radio and writes its settings for you. **Every other HF radio works too;
you just set it up by hand.** Most SSB transceivers with a data/line connection
and a sound-card interface are fine. This chapter is the short version of
[Radio set-up](radio-setup.md), in the order you actually decide things.

There are five parts: the **audio** (a sound card), the **mode**, the
**keying** (the one that catches people out — read it), the **transmit level**,
and, optional, the **frequency** so Pat can change bands.

## 1. Audio — a sound-card interface

Signum sends and receives through a sound card, not the radio's CAT port. You
need an interface between the computer and the radio's **data / line** jack — a
[Digirig](https://digirig.net/), a SignaLink, a RIGblaster, a home-brew
isolation board, or the radio's own built-in USB codec if it has one. It
presents a USB sound card to Linux.

Find it and name it with `--alsa` ([Sound card](radio-setup.md#sound-card---alsa-dev)):

```
arecord -l        # e.g. "card 2: Device [USB Audio Device]"
--alsa plughw:CARD=Device
```

Wire the interface to the radio's **DATA / ACC / LINE** jack, not the
microphone, so the transmit audio and the fixed-level receive audio are on the
jack meant for data. (If your radio has only a mic/phone connection, it can
still work, but the levels are fussier and mic processing must be off.)

## 2. Mode — USB data

Put the radio in its **data** mode on **upper sideband**: `USB-D`, `DATA-U`,
`PKT-U`, `USER-U` or `RTTY-U-with-SSB` depending on the make. Data mode routes
the transmit audio from the rear jack (not the mic) and sends the receive audio
to it, and it bypasses the mic processing. If the radio has no data mode, plain
**USB** works as long as the audio is on the rear jack and you turn processing
off. Set a filter **at least 2.4 kHz** wide, and turn **off** speech
compression, noise reduction, the noise blanker (if it distorts) and any VOX
([The radio](radio-setup.md#the-radio)).

## 3. Keying — use an RTS or DTR line, **not VOX and not CAT/CI-V**

> **This is the part that decides whether an unlisted radio works.** Signum's
> P1/P2/P3 links turn around fast — the other station answers about **0.14 s**
> after your packet ends. Two common keying methods **do not meet that**, and
> most radios Signum does not list reach them only through one of those two, so
> plan for a hardware keying line from the start.

- **VOX will not work.** A VOX circuit holds the transmitter for its hang time
  after the audio stops — longer than 0.14 s — so the other station's answer
  arrives while you are still transmitting and is never heard. The far station
  answers every call and you hear none. ([Why not VOX](radio-setup.md#why-not-vox).)
- **CAT / CI-V "TX on/off" keying is unlikely to work well, and many radios
  have none.** Keying over the CAT serial line is a software command with no
  bounded latency, and on the bench a radio did not always *drop* transmit on
  the "TX off" command — it stayed keyed and went deaf to the next packet
  ([`civ:` on the bench](radio-setup.md#civ-on-the-bench)). Treat CAT/CI-V
  keying as a last resort that may simply be unusable; do not count on it.

**What does work: a hardware keying line.** Key the radio with the **RTS** (or
**DTR**) line of a serial/USB port — the way every sound-card interface is
built. The line goes up the instant the modem starts transmitting and down the
instant it stops, which is what the fast turnaround needs.

```
--ptt rts:/dev/serial/by-id/usb-...-if00-port0      # most interfaces
--ptt dtr:/dev/serial/by-id/usb-...                 # if the interface keys on DTR
```

Set the radio's rear-jack / data **PTT source** to that line (often the
interface's own PTT output wired to the radio's DATA PTT pin). Use a stable
`/dev/serial/by-id/` path, and make sure your user is in the `dialout` group
([PTT](radio-setup.md#ptt)). If the interface has no serial/keying line at all,
get one that does (the Digirig and SignaLink both key on RTS) — it is cheaper
than fighting VOX or CAT keying.

If you genuinely have no hardware keying line and must try CAT keying anyway,
Signum can do it — `--ptt civ:TTY:ADDR` for an Icom, or `--ptt rig:` through
`rigctld` for anything Hamlib supports (see part 5) — but expect the
turnaround and drop-out problems above.

## 4. Transmit level — start low, keep the ALC at rest

Overdriving an SSB data signal splatters and loses data. Set the drive with the
sound card and Signum's gain, not the radio:

- Start with a **low** level and raise it until the radio's **ALC** meter just
  begins to move, then back off slightly ([Transmit](radio-setup.md#transmit)).
- Use `--tx-gain DB` (and the interface's output mixer) to get there. A QRP
  radio like a 5 W rig needs a low level; a 100 W radio set to a lower power
  needs less still.
- Check the receive level too: band noise should put the **RX audio** lamp at
  **OK** (roughly -40 to -30 dBFS); raise the interface's capture gain if it
  reads Low ([Receive](radio-setup.md#receive)).

## 5. Frequency — optional, lets Pat change bands

Keying (part 3) is separate from **frequency control**. If you want Pat to
change the frequency (QSY) and the front panel to show the radio's kHz, Signum
can **run its own `rigctld`** for your radio — no separate service to install,
and it works for **any** radio Hamlib supports:

```
--own-rigctld MODEL[:DEVICE[:BAUD[:CONF]]]
--rig-freq 127.0.0.1:4532
```

Find `MODEL` with `rigctl -l` (e.g. an Elecraft K3 is 2029, a Kenwood TS-590S
is 2031). `DEVICE` is the radio's **CAT** serial port, `BAUD` its CAT rate, and
`CONF` is Hamlib's `--set-conf` string. Signum launches `rigctld` on
`127.0.0.1:4532`, keeps it alive, and reads the frequency there; keying still
goes over your RTS/DTR line, so this `rigctld` does CAT **frequency only**
([`--own-rigctld`](options.md#audio-and-radio)).

**If CAT and keying share one serial port** (the radio has a single USB port
carrying both, as the FT-817 and IC-7300 do), add `rts_state=OFF,dtr_state=OFF`
to `CONF` so `rigctld` opening the port does not key the radio, and
`serial_handshake=None` so it leaves the RTS line free for your keying:

```
--own-rigctld 2031:/dev/serial/by-id/usb-...:115200:serial_handshake=None,rts_state=OFF,dtr_state=OFF
```

## Put it in the settings file

There is no `radio = NAME` for an unlisted radio, so put the options straight in
`~/.config/signum/signum.conf` ([The settings file](options.md#the-settings-file)).
A worked example — a Kenwood TS-590S (Hamlib model 2031) with a Digirig, keyed on
RTS, CAT on the radio's own USB port, Signum running `rigctld` for the frequency:

```
call = N0CALL
alsa = plughw:CARD=Device
ptt  = rts:/dev/serial/by-id/usb-...-if00-port0
tx-gain = 0
own-rigctld = 2031:/dev/serial/by-id/usb-Kenwood_..._TS-590-if00-port0:115200:serial_handshake=None
rig-freq = 127.0.0.1:4532
```

Then run the [first on-air checklist](radio-setup.md#checklist-for-a-first-on-air-test):
confirm receive (the RX lamp and a decode), then a short keyed test with the ALC
at rest, before a real link. If an unlisted radio works well and you would like a
guided set-up for it, that is a good candidate to add.
