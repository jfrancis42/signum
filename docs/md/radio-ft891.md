# Yaesu FT-891

The FT-891 has no sound card of its own, so Signum uses it with a **Digirig**: the Digirig's sound card on the
radio's rear DATA jack for the audio, and the Digirig's RTS line on the same jack's PTT pin for the keying. The
radio's own USB port carries CAT, which the set-up uses to set the radio's menus and Pat uses (through rigctld)
to change its frequency. One command sets the radio up for Signum, after saving every setting the radio has.

**Status (2026-11-30):** tested on one FT-891 with a Digirig: the set-up, the backup and restore, receiving,
keying, the transmit level and the radio's switching times (into a dummy load), and P3 Winlink links with the
K0NTS gateway on 40 m, Pat setting the frequency.

## What is connected

| Cable | From | To | Carries |
|---|---|---|---|
| USB | the FT-891's USB port | the computer | CAT (the radio's "Enhanced" COM port, a CP2105 chip); the "Standard" COM port beside it can key the radio too (`--ft891-ptt usb`) |
| Digirig audio cable | the Digirig | the FT-891's rear DATA jack (6-pin mini-DIN) | receive audio, transmit audio, PTT |
| USB | the Digirig | the computer | the Digirig's sound card (a C-Media chip, ALSA card `Device`) and its serial port (a CP2102N), whose RTS drives the PTT line |

## Why USB and not DATA-USB

Most guides put an FT-891 in **DATA-USB** for digital modes. Signum's set-up uses plain **USB** on purpose.

In DATA-USB (menu 08-01 DATA MODE = OTHERS) the radio places its receive filter with 08-04 OTHER SHIFT, and the
same setting **moves the carrier**:

- With OTHER SHIFT +1500 (the usual advice), the filter is centred on 1500 Hz audio, where the data is, but the
  carrier is 1500 Hz **below** the dial. Measured: with the dial at 9.999.000 MHz, WWV's 10 MHz carrier came out
  at 2508 Hz instead of 1008 Hz. A Winlink gateway listed at a dial frequency is then 1.5 kHz off: our first call
  to one went unanswered, and the link with K0NTS worked only once the radio was set 1.5 kHz above K0NTS's
  listed dial. The busy detector also "heard" signals that were really 1.5 kHz below the dial.
- With OTHER SHIFT 0, the carrier is at the dial but the filter is centred on 0 Hz audio: a loud low rumble in
  the speaker, and little left above 1.5 kHz.
- 08-03 OTHER DISP changes only the display: the frequency over CAT (what Pat and rigctld set) does not move.

(DATA MODE = PSK places the filter by PSK TONE the same way.)

In **USB** the dial is the carrier, exactly as on an IC-7300 in USB-D: WWV's carrier came out at 1008 Hz, gateway
lists, Pat and rigctld work unchanged, and one Pat configuration serves both radios. The filters are the SSB ones,
which go up to 3.2 kHz.

What USB costs, and how the set-up deals with it:

- **The voice settings apply.** The set-up turns the speech processor and the MIC EQ off, and sets 11-09 SSB TX
  BPF to its widest, 100-3000 Hz.
- **The microphone is off.** 11-05 SSB MIC SELECT = REAR takes the transmit audio from the DATA jack. To talk on
  the radio again, set SSB MIC SELECT back to MIC (or restore the backup). The DATA menus are not touched.
- **SSB BFO**: its factory AUTO means LSB on 7 MHz and below; the set-up sets USB.

## Zero-effort set-up

```
signum --detect-ft891                                       # reads only: what is connected, what would change
signum --configure-my-ft891-and-overwrite-its-settings --ft891-power 25
```

The set-up:

1. finds the radio (a CP2105 that answers CAT `ID0650`) and the Digirig (a CP2102N with a C-Media sound card behind
   the same USB hub), and tries each CAT rate (4800, 9600, 19200, 38400) until the radio answers;
2. reads **every** setting: all 158 menu items (17-01 RESET is never sent), the operating settings, both VFOs and the
   99 memory channels, about 300 questions in 6 seconds;
3. refuses to go on if the radio is transmitting; shows what changes and asks you to type `YES`;
4. saves all of it to `~/.config/signum/ft891-backup-SERIAL-TIME.conf` (0600, synced to disk) **before** writing
   anything;
5. writes each change and reads it back; the settings the radio keeps per mode (power, width, AGC, processor) are
   read again after the mode change;
6. writes the radio's own Signum settings to `~/.config/signum/radio-ft891.conf` and `radio = auto` to the settings
   file ([More than one radio](options.md#more-than-one-radio)).

It never changes the frequency, the memory channels or the CAT rate, and it never transmits. The power changes only
with `--ft891-power W`. Stop rigctld first (`systemctl stop rigctld-ft891`): it holds the CAT port.

`signum --restore-ft891-settings FILE` writes a backup back: every menu item and operating setting that differs from
it, each read back (the speech processor and MIC EQ before the mode too, since a DATA mode refuses them).
`signum --backup-ft891-settings` saves one without changing anything.

### What it sets

| Setting | Signum's value | Why |
|---|---|---|
| 11-08 SSB PTT SELECT | DAKY | the DATA jack's PTT pin (the Digirig); RTS with `--ft891-ptt usb`. Written first |
| 11-05 SSB MIC SELECT | REAR | transmit audio from the DATA jack |
| 11-07 SSB BFO | USB | (written before the mode) |
| Mode | USB | the dial is the carrier (above) |
| Width | index 20 (`SH0120`) | flat within 5 dB from 300 to 2800 Hz, -11 dB at 3000 Hz (measured on band noise) |
| 11-09 SSB TX BPF | 100-3000 Hz | the widest; P3 is about 400-2600 Hz |
| 11-06 SSB OUT LEVEL | 30 | the receive audio to the Digirig (below) |
| 16-11 SSB DATA GAIN | 50 (factory) | the transmit audio's input level (below) |
| 16-16 VOX SELECT | MIC | data audio can never trigger VOX |
| Speech processor, MIC EQ | off | |
| AGC | MID | as on the IC-7300 |
| NB, DNR, DNF, notch, contour, APF, VOX, monitor, split | off | |
| Squelch | 0 (open) | |
| Power | `--ft891-power W` | each mode keeps its own: USB read 50 W while DATA-USB read 25 |

Recorded but not changed: RF gain, AF gain, IPO/AMP, ATT, MIC gain, the DATA menus, and everything else in the backup.

## Setting it up by hand

Everything the [zero-effort set-up](#zero-effort-set-up) does, done on the radio's own panel, plus the Linux side
and Signum's settings. The values are the ones the set-up writes, and the reasons are in [What it
sets](#what-it-sets) and [Why USB and not DATA-USB](#why-usb-and-not-data-usb). Note your present values first if
you may want them back (`signum --backup-ft891-settings` saves them all and changes nothing).

### The radio's menu

Enter the menu (on the FT-891, hold the **F** key; see the Operating Manual's "Menu Mode"), choose each item by its
number with the **MULTI** knob, set the value, and leave the menu to save:

| Menu | Item | Set to |
|---|---|---|
| 11-05 | SSB MIC SELECT | **REAR** (the microphone is not used while it is set) |
| 11-07 | SSB BFO | **USB** (not AUTO: AUTO is LSB on 7 MHz and below) |
| 11-08 | SSB PTT SELECT | **DAKY** (the DATA jack's PTT pin, keyed by the Digirig); RTS to key from the radio's own USB port instead |
| 11-09 | SSB TX BPF | **100-3000** |
| 11-06 | SSB OUT LEVEL | **30** |
| 16-11 | SSB DATA GAIN | **50** (factory) |
| 16-16 | VOX SELECT | **MIC** |
| 16-01 | HF SSB PWR | the power you want (**25** on the bench) |

Leave 11-01 to 11-04 (the SSB receive audio filters, factory 100 Hz and 3000 Hz at 6 dB/oct), 05-06 CAT RATE and the
DATA menus (08-xx) as they are.

### The front panel

| Setting | Set to |
|---|---|
| Mode | **USB** (not DATA-USB: [why](#why-usb-and-not-data-usb)) |
| Width | **3000 Hz** (the widest but one; `SH0120` over CAT) |
| Speech processor | **off** |
| Parametric MIC EQ | **off** |
| AGC | **MID** |
| NB, DNR, DNF, notch, contour, APF | **off** |
| VOX, monitor, split, clarifier | **off** |
| Squelch | **fully open** |
| IF shift | centre (0) |

The radio keeps power, width, AGC and the processor per mode: set them while in USB.

### Linux: the Digirig

The Digirig shows up as a C-Media sound card (`aplay -l`: card `Device`, "USB PnP Sound Device") and a CP2102N
serial port (`ls /dev/serial/by-id/`: `usb-Silicon_Labs_CP2102N_..._if00-port0`). Use the by-id name: `/dev/ttyUSBn`
numbers change from boot to boot. The FT-891's own USB port is the CP2105 beside it, two ports: `-if00-` is CAT,
`-if01-` the Standard port.

The C-Media chip forgets its mixer when it is unplugged, and its automatic gain control is on by default. By hand:

```
amixer -c Device cset name='Auto Gain Control' off
amixer -c Device cset name='Mic Capture Volume' 0
amixer -c Device cset name='Speaker Playback Volume' 87
```

`alsa-mixer` in Signum's settings does the same at every start, which also covers unplugging; `sudo alsactl store`
keeps it across reboots for other programs. Keep a sound server (PulseAudio, PipeWire) off the card, as for the
IC-7300 ([Keep the sound server off the radio's card](radio-ic7300.md#keep-the-sound-server-off-the-radios-card)).

### Signum's settings

In `~/.config/signum/radio-ft891.conf` (and `radio = auto` in `signum.conf`; [More than one
radio](options.md#more-than-one-radio)), or in `signum.conf` itself for a station with only this radio:

```
alsa = plughw:CARD=Device
alsa-mixer = Auto Gain Control=off;Mic Capture Volume=0;Speaker Playback Volume=87
ptt = rts:/dev/serial/by-id/usb-Silicon_Labs_CP2102N_USB_to_UART_Bridge_Controller_<serial>-if00-port0
tx-gain = 0
autocal-max-ms = 90
own-rigctld = 1036:/dev/serial/by-id/usb-Silicon_Labs_CP2105_..._<serial>-if00-port0:9600:serial_handshake=None
rig-freq = 127.0.0.1:4532
```

Then check the levels: band noise with the RX audio lamp **OK**, and the ALC at rest on Signum's tuning tone
([Transmit level](#transmit-level)). Signum runs rigctld itself for Pat's frequency control ([Pat and
rigctld](#pat-and-rigctld)); nothing more to install.

## The Digirig

The Digirig's C-Media chip has settings that matter and that it forgets when it is unplugged: its **automatic gain
control**, on by default, which pumps the level a modem measures, its **capture gain** and its **playback volume**.
Signum sets all three at every start (`alsa-mixer = Auto Gain Control=off;Mic Capture Volume=0;Speaker Playback
Volume=87` in `radio-ft891.conf`; [the option](options.md#audio-and-radio)).

**Receive:** SSB OUT LEVEL 30 with capture gain 0 put band noise at about -37 dBFS on a noisy 40 m (S-meter
reading 45), inside Signum's -40 to -30 dBFS ([Audio levels](radio-setup.md#audio-levels)), with 24 dB of
headroom. A quieter band reads lower: if the RX audio lamp shows Low, raise `Mic Capture Volume` a step at a time
in `radio-ft891.conf`.

## Transmit level

Measured at 25 W with a steady 1500 Hz tone at Signum's PSK peak level, which is where P2/P3 peaks reach:

| Mode | Digirig playback | TX gain | Power out | ALC |
|---|---|---|---|---|
| USB | 95 of 151 | -1 dB | 23.5 W | at rest |
| USB | 95 of 151 | 0 dB | 23.5 W | moving (12) |
| USB | 87 of 151 | 0 dB | 23.5 W | at rest |
| USB | 87 of 151 | +1 dB | 23.5 W | at rest |
| DATA-USB, for comparison | 151 (0 dB) | -14 dB | 23.5 W | at rest |

So the set-up writes `Speaker Playback Volume=87` and `tx-gain = 0` (the TX gain only when `radio-ft891.conf` has
none): P2/P3 peaks reach about 24 W with the ALC at rest and 1 dB to spare. (Power from the radio's meter over CAT,
`RM5`, through Hamlib's calibration for the FT-891; the ALC from `RM4`, which reads 2 at rest.) For another power,
set it (16-01 HF SSB PWR, or `--ft891-power W`) and keep the ALC at rest: a lower TX gain if it moves.

The FT-891's rear input is sensitive: at the Digirig's full volume, Signum's TX gain would have to sit near
-14 dB, wasting most of the sound card's range. That is why the playback is turned down instead.

## Keying and timing

Two RTS lines can key the radio; neither is VOX or CAT:

- **The Digirig** (default): its RTS pulls the DATA jack's PTT pin low, the same as a foot switch. SSB PTT SELECT = DAKY.
- **The radio's own USB port** (`--ft891-ptt usb`): RTS of its Standard COM port (the CP2105's second port).
  SSB PTT SELECT = RTS. Not measured.

Through the Digirig (5 key-downs each, no audio, in USB and in DATA-USB alike): the receive audio goes quiet 2-5 ms
after RTS rises, and the receiver's noise is back **36-38 ms** after RTS drops, within 1.5 ms every time.

Self-calibration measured the whole path (Digirig, radio, and back) at **58.7 and 59.2 ms** on two links with
K0NTS, against 20-22 ms for an IC-7300 on its own USB sound card. That is above self-calibration's default bound of
45 ms, which exists to keep out the reading another Signum gives (about 60 ms more than the hardware). The set-up
therefore writes `autocal-max-ms = 90` to `radio-ft891.conf`: this radio's readings are taken, and another Signum
(about 120 ms here) is still refused.

The first open of either RTS port after it is plugged in raises RTS for an instant (Linux does it before Signum can
stop it); with PTT on that line, the radio may key for about 15-20 ms with no audio. Later opens do not.

## Pat and rigctld

Pat changes the frequency through Hamlib's rigctld (model 1036, the FT-891's own USB CAT port at 9600, no PTT:
Signum keys the radio by RTS). **Signum runs that rigctld itself** — the set-up writes `own-rigctld =
1036:<CAT port>:9600:serial_handshake=None` to `radio-ft891.conf`, and Signum launches and supervises rigctld on
`127.0.0.1:4532` (where an IC-7300's rigctld does too, so Pat's rig entry works with either radio), starting and
stopping it with Signum. No `rigctld-ft891.service` to install. Gateways are dialled at their listed frequency, as
with the IC-7300. Signum reads the frequency for the GUI's radio kHz from the same rigctld (`rig-freq =
127.0.0.1:4532`, written by the set-up; read in standby only, never set), since its keying (RTS) gives it no CAT
connection of its own.

> The old way — a hand-written `rigctld-ft891.service` you start yourself — still works if you prefer it; just
> remove the `own-rigctld` line so Signum does not also start one on `4532`. The example service is in `dist/`.

## Switching between an IC-7300 and the FT-891

With `radio = auto` (the FT-891 set-up writes it), Signum uses the settings of the radio plugged in, each radio's
own options in `radio-ic7300.conf` and `radio-ft891.conf` ([More than one radio](options.md#more-than-one-radio)),
including each radio's own `own-rigctld` — so Signum starts the right rigctld for whichever radio it detected. Swap
the cables and restart Signum (or reboot). If both radios are plugged in at once, `auto` picks neither; name one
(`radio = ft891`).
