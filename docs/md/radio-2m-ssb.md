# 2 m SSB: FT-817 to IC-9700

This chapter records how P3 and GQTor were set up over 2 m SSB, between a Yaesu FT-817 and an Icom IC-9700. It also records what was measured on the way. The test ran on 2026-12-28, over a few feet between the two radios, at low power.

Three settings mattered on 2 m that never did on 6 m or HF, and none of them was the modems themselves:

- **Transmit drive.** On SSB a radio's output follows its audio drive. The FT-817 started out under-driven, so its signal reached the other station at only 7.6 dB S/N. The IC-9700's signal reached the FT-817 at 29 dB. P3 failed in the weak direction and worked in the strong one.
- **The IC-9700's keying.** Keying it with a CI-V command is slow. Keying it with RTS on its USB port cut GQTor's lost replies from about a third to 12–15 %.
- **Timing allowance.** Both stations need 60 ms of extra hardware latency in their calibration files, or P3 does not set up at all.

The FT-817's frequency was *not* a problem once it was set: it held its frequency steady from key-up to key-down.

## The stations

| | Station A | Station B |
|---|---|---|
| Radio | Yaesu FT-817 | Icom IC-9700, with a GPSDO frequency reference |
| Interface | Digirig on the ACC jack | the radio's own USB (sound card and CP2102N serial) |
| Computer | laptop (mother) | i5-4310U, 2 cores and 4 threads (arnold) |
| Call | N0GQ-1 | N0GQ-8 |

The frequency was **144,950 kHz USB**. That spot falls inside 144,900–145,100 kHz, which the Colorado Council of Amateur Radio Clubs' 2 m band plan sets aside for weak signal, FM simplex and digital/packet.

## FT-817 settings

| Setting | Value | Notes |
|---|---|---|
| Mode | DIG, with **DIG MODE (menu 26) = USER-U** | upper-sideband data from the ACC jack |
| DIG SHIFT | 0 | |
| DIG DISP | 0 | the display then shows the real frequency |
| **DIG MIC (menu 25)** | **24** | The steps are coarse: 23 gave no ALC at all and 24 gave 2–3 bars, with Signum at 0 dB. Make the fine adjustment with Signum's `--tx-gain` instead (below). |
| Power | one step below 5 W | The FT-817 manual's steps are 5 W, L3 2.5 W, L2 1 W and L1 0.5 W. "One step below 5 W" should be L3, but that is inferred and was not read off the radio. |
| AGC | AUTO | not FAST, not OFF; see [Yaesu FT-817](radio-ft817.md) |
| Squelch | open | |
| RF gain | maximum | |
| Noise blanker, clarifier, VOX | off | |
| Dial | 144,949.68 kHz | **This FT-817 transmitted 320 Hz high** at 144 MHz, measured from its tones, so it is dialled 320 Hz low. After that it measured 7.7 Hz off the IC-9700, steadily. |

**The Digirig's mixer** (`amixer -c Device`):

| Control | SSB value | Packet value (FM, Dire Wolf) |
|---|---|---|
| Speaker Playback Volume | **119** of 151 (−6 dB) | 24 of 151 |
| Mic Capture Volume | **0** | 5 of 16 (+7.4 dB) |
| Auto Gain Control | off | off |

The packet values were set with Dire Wolf's level readings (below). The capture gain matters. At 16 (+24 dB), the strong IC-9700 clipped the Digirig's input, and the FT-817 station could not decode its answers. The playback level of 24, which was right for FM packet, left SSB with almost no drive.

**Dire Wolf 1200 baud FM packet** on 145,070 kHz (the FT-817 dialled at 145,069.68 kHz, PKT mode, **menu 25 = 50** for packet (24 on SSB); the IC-9700 FM-D, USB SEND off, Dire Wolf keying it over CAT). Levels set from Dire Wolf's "audio level" readings, aiming at about 50:

| Direction | Setting | Dire Wolf reads |
|---|---|---|
| IC-9700 → FT-817 | Digirig capture 16 of 16 | 198 (too high: Dire Wolf warns of distortion) |
| | capture 8 | 74 |
| | capture 6 | 52 at 1 % IC-9700 power, 92–103 at 20 % (mark/space 14/12 at both) |
| | **capture 5** | **44–49** at 20 % (mark/space 12–14/10–12) |
| FT-817 → IC-9700 | Digirig playback 24 or 39, IC-9700 USB AF output 50 % | 36–37 either way: the FT-817's deviation no longer follows its drive above 24 |
| | **playback 24, IC-9700 USB AF output 70 %** (178 of 255) | **56** (mark/space 13/6) |

The FT-817's packet signal arrives with its mark tone about twice its space tone (about 7 dB), at both IC-9700 output levels; Dire Wolf decodes it regardless. The IC-9700's USB MOD level stayed at 50 %.

**Dire Wolf keys the IC-9700 over CAT, so stopping Dire Wolf while it transmits leaves the radio keyed.** It happened on this bench. The `direwolf-9700` service now unkeys the radio over CI-V (`1C 00 00`) whenever it stops and before it starts.

**Signum on the FT-817 station:**

```
signum --call N0GQ-1 --alsa plughw:CARD=Device,DEV=0 \
       --ptt rts:/dev/serial/by-id/usb-Silicon_Labs_CP2102N_..._...-if00-port0 \
       --cal ~/packet-817/calibration.conf \
       --mylevel 4 --gqtor-call always --tx-gain -2
```

`calibration.conf` holds `hw_latency_s = 0.060`. With DIG MIC at 24, `--tx-gain -2` gave **no ALC** and the strongest clean signal. That was 14.8 dB S/N at the IC-9700 station, up from 7.6 dB at the first settings.

## IC-9700 settings

Every setting below except the GPSDO can be made over CI-V (address A2, 19200 baud). The 1A 05 menu numbers are from Icom's IC-9700 CI-V reference.

| Setting | Value | CI-V |
|---|---|---|
| Band, mode, filter | MAIN on 144,950.0 kHz, **USB-D**, FIL1 | |
| AGC | SLOW | 16 12 03. There is no CI-V command for AGC off. |
| RF power | 1 % (reads 3 of 255) | |
| TX Delay (144M) | OFF | 1A 05 00 38 = 00 |
| **USB SEND** | **USB(A) RTS** | 1A 05 01 20 = 02 (00 off, 01 USB(A) DTR, 02 USB(A) RTS, 03 USB(B) DTR, 04 USB(B) RTS) |
| Inhibit Timer at USB connection | ON (unchanged) | 1A 05 01 23 = 01 |

"USB(A)" is the radio's CI-V serial port, the CP2102N `..._IC-9700_..._A-if00-port0`. With USB SEND set to RTS, Signum keys the radio by raising RTS on the same port it would use for CI-V.

**Signum on the IC-9700 station:**

```
signum --call N0GQ-8 --alsa plughw:CARD=CODEC,DEV=0 \
       --ptt rts:/dev/serial/by-id/usb-Silicon_Labs_CP2102N_USB_to_UART_Bridge_Controller_IC-9700_..._A-if00-port0 \
       --mylevel 4 --tx-gain -6
```

The default `~/.config/signum/calibration.conf` holds `hw_latency_s = 0.060`. A small system service sets every CPU to the `performance` governor: this computer cannot hold its CPU clock up any other way, and P3 decodes came late without it.

At `--tx-gain -3` the IC-9700's ALC read 0.56–0.62 of full scale on P3. `-6` was chosen to keep it out of the ALC. That setting has not been measured, because reading the ALC needs `--ptt rig` through a rigctld, and the station now keys by RTS.

## What was measured

### Keying the IC-9700: CI-V against RTS

| GQTor link, FT-817 calling | CI-V keying (`--ptt civ:...:A2:19200`) | RTS keying (USB SEND = USB(A) RTS) |
|---|---|---|
| Replies lost | 32–36 % | 12–15 % |
| Speed reached | rung 5, about 440 bit/s | rung 5 at about 680 bit/s, briefly rung 6 at about 1,300 bit/s |

Keying through Signum's own rigctld (`--own-rigctld 3081:...:19200 --ptt rig`) was no faster than direct CI-V.

### Timing allowance (`hw_latency_s`)

| FT-817 station | IC-9700 station | Result (P3) |
|---|---|---|
| default | default | the IC-9700 station heard the call, but its answers were not decoded |
| 0.060 | default | no set-up, with either CI-V or RTS keying |
| 0.060 | **0.060** | **sets up**. The IC-9700 station's acknowledgements are still sometimes 12–30 ms late. |
| 0.090 | 0.060 | no better than 0.060 |

`--prime-ms 20` on the IC-9700 station, in place of the default 40, made it worse: its answers were cut short.

The IC-9700's TX Delay is off, so the extra latency seems to come from the radio's audio path through its DSP, not from keying. That is inferred: it was not measured directly.

### The FT-817's frequency and signal

A 10 s tone from each station was recorded at the other one:

| | FT-817 → IC-9700 | IC-9700 → FT-817 |
|---|---|---|
| Frequency error | −7.7 Hz, steady within about 1 Hz from key-up, with no chirp | +7.9 Hz, steady |
| Phase jitter left after a per-packet frequency fit | 4.6° rms | 0.8° rms |
| Hum sidebands | 60 and 120 Hz at about −35 dBc | 60 Hz at about −37 dBc |
| S/N in 2.4 kHz | 7.6 dB at first; 14.8 dB after the changes below | about 29 dB (the FT-817's AGC turned its gain down 20 dB) |

The FT-817's signal has more phase jitter and hum than the IC-9700's, but both are far too small to matter to P3 or GQTor. Its signal level did matter. Each change raised the S/N at the IC-9700 station:

| Change | S/N at the IC-9700 station |
|---|---|
| DIG MIC 16, `--tx-gain -4` | 7.6 dB |
| antenna moved about a foot, power one step below 5 W | 9.2 dB |
| `--tx-gain 0` | 13.6 dB |
| DIG MIC 24, `--tx-gain -2` (no ALC) | **14.8 dB** |

### P3 before and after the level change

| P3, FT-817 calling | Before | After |
|---|---|---|
| S/N at the IC-9700 station | 1–9 dB | 7.7–13 dB |
| S/N at the FT-817 station | about 15 dB | 13.6–15.3 dB |
| Decoding at the IC-9700 station | only by combining 2–3 copies (memory ARQ), every few seconds | first time |
| Speed level | dropped from 5 to 4 within seconds | held at 5 for the whole 2.7-minute link |
| Late acknowledgements from the IC-9700 station | almost every cycle | 4 in the link |

## Checklist for 2 m SSB

1. Set each radio's frequency so that a tone from one arrives within a few Hz at the other. A non-TCXO FT-817 can be hundreds of Hz off at 144 MHz.
2. Key Icom VHF radios by RTS (USB SEND), not with a CI-V command.
3. Set the drive with the transmitting radio's ALC: raise it until the ALC just moves, then back off slightly. On SSB, too little drive costs as much as too much: a few dB of drive was the whole difference between P3 failing and P3 working.
4. Keep a Digirig's capture gain at 0, so a strong nearby station does not clip it.
5. Start with `hw_latency_s = 0.060` on both stations if P3 does not set up, or if the far station keeps calling again because it never hears your answer.
6. GQTor tolerates all of this better than P3, because it corrects frequency and phase in every burst and measures its own turnaround. If P3 limps, try GQTor before changing timing.
