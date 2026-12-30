# Getting started

This page takes you from a fresh build to a first link: first two stations
on one computer with no radio, then a real radio.

**Which modem you use is up to you.** Signum's comms side (chat, file sync,
messages, mail, forms, routing, encryption) works the same over Signum's own
modem, over somebody else's (a VARA-protocol modem such as XARA, ardopcf, Dire
Wolf, a KISS TNC, an SCS PACTOR modem) and over TCP: the goal is that the modem
is invisible, so you pick the one that suits your radio, location and
conditions, change it later, and lose nothing, as long as you have a peer to
connect to. Section 1 tries Signum's own modem, section 1b the same with another
modem; nothing else changes between them
([Transports](transports.md)).

## 1. Try it without a radio: `signum-loopback`

`signum-loopback` starts two Signum stations on this computer, joined by
the ALSA loopback driver (`snd-aloop`) as if by two radios: what one plays,
the other hears. Nothing is keyed (`--ptt none`).

```
./signum-loopback            # start stations TESTA and TESTB
./signum-loopback status     # what runs, with the addresses
./signum-loopback stop       # stop both
./signum-loopback reset      # delete both stations' settings and keys
./signum-loopback start --crypto aes   # the same, every link encrypted (pqc: post-quantum; verify; signing)
```

(Installed, the command is `signum-loopback`, without `./`; `signum-loopback --help` lists every command, option and modem.)

The first start loads `snd-aloop` with `sudo modprobe snd-aloop` and asks
for your password. `stop` tries to unload it again if the script loaded it.

| | Station A | Station B |
|---|---|---|
| call | `TESTA` | `TESTB` |
| GUI | http://127.0.0.1:8771/ | http://127.0.0.1:8772/ |
| telnet | `127.0.0.1:3001` | `127.0.0.1:3002` |
| VARA-style interface (commands / data) | `127.0.0.1:8300` / `8301` | `127.0.0.1:8302` / `8303` |
| host-mode serial port (pty) | `/tmp/ttysignumA` | `/tmp/ttysignumB` |
| sound device | `plughw:CARD=Loopback,DEV=0,SUBDEV=0` | `plughw:CARD=Loopback,DEV=1,SUBDEV=0` |
| log | `~/.local/state/signum/loopback-A.log` | `~/.local/state/signum/loopback-B.log` |
| settings and keys | `~/.local/state/signum/loopback/A/` | `~/.local/state/signum/loopback/B/` |
| sync folders (what is shared) | `~/signum-loopback/default/A/` | `~/signum-loopback/default/B/` |

Each station has its own settings file (what its Configure tab saves) and its own
encryption keys, so the two behave like two separate computers, and your own
`~/.config/signum` is not touched. Two stations must never share a key directory: they
would have one station key between them and overwrite each other's list of known stations,
and encryption between them then fails.

To make a link, open station A's GUI, type `TESTB` in **Link control** and
press **Connect** (or, in A's Terminal tab, type `C TESTB` and Enter). Then
type text: B's GUI shows it. The front panel shows the link climbing through
the speed levels. **Disconnect** on the front panel ends it.

Options:

- `--calls A B` uses other call signs.
- Options after `--` go to both stations, e.g.
  `./signum-loopback -- --mylevel 2` for a P2 link.
- `--bin PATH` runs another `signum` binary.

Real-time priority is not needed on the loopback; the script says when the
stations run without it. The stations run with self-calibration off
(`--no-autocal`), because there is no radio to measure.

## 1b. The same with another modem: `signum-loopback MODEM`

Signum's comms layer (file sync, chat, the keyboard link, messages, mail, encryption) runs over other people's modems ([Transports](transports.md)).
`signum-loopback` does the same with any supported modem, named as its first word: `signum-loopback MODEM [start|stop|status|reset]`
(none is Signum's own modem, above), with two copies of THAT modem between the stations: two modem processes joined by the ALSA loopback, two Signum stations driving them. Nothing is keyed.
You need the modem installed (found in `PATH`, or named by the environment variable `signum-loopback --list` shows);
a modem that is missing is said, with where to get it, and nothing starts. They need a Signum with the comms
layer (`signum-all` or `signum-comms`), and `snd-aloop` as above. Only one loopback runs at a time.

```
signum-loopback xara-licensed              # start; the station URLs are printed
signum-loopback xara-licensed status
signum-loopback xara-licensed stop         # both stations AND both modems, by PID
signum-loopback --list                     # every modem, what it is, and whether this computer has it (--help has it too)
```

Station A is on http://127.0.0.1:8771/ and station B on http://127.0.0.1:8772/, as before. To sync: put a file in
`~/signum-loopback/MODEM/A/TESTB/`, open A's GUI, **Sync** tab, call `TESTB` (each station's address
book already says which transport reaches the other). To chat: A's **Chat** tab, Call & chat `TESTB`; the status line
says "via" the modem. Both stations listen for sync and chat calls, and both are started with `--use-modem` for their
modem ([Forcing a modem](transports.md#forcing-a-modem---use-modem)), so neither ever calls on Signum's own modem, even
in `signum-all`; the front panel shows that modem. The modems use ports from 28000 on, never 8300-8303.

| `signum-loopback` MODEM | Modem | Tested on the loopback (2026-12-27): one sync A to B of about 3 kB, trees identical |
|---|---|---|
| `1200-direwolf` | Dire Wolf 1.7 as a KISS TNC, 1200 baud AFSK | passed, 60 s |
| `9600-direwolf` | Dire Wolf 1.7 as a KISS TNC, 9600 baud G3RUH | passed, 27 s |
| `agw-direwolf` | Dire Wolf 1.7, AX.25 connected mode through its AGW port (1200) | passed, 46 s |
| `xara-licensed` | XARA 0.1.2 HF 2300 Hz, `--registered` | passed, 77 s |
| `xara-unlicensed` (also `unlicensed`) | XARA 0.1.2 HF 2300 Hz, not registered (175 bps) | passed, 182 s (1 kB) |
| `xara-fm` | XARA 0.1.2 FM narrow, `--registered` | passed, 47 s |
| `wrol-xara` | wrol-xara 0.1.2 HF; `--crypto aes|pqc` for the modem's own encryption | passed, 77 s; with `--crypto aes` 91 s (pqc not run) |
| `mercury` | Mercury (Rhizomatica) 1.9.29 + 99 commits, `138b2e06`, HF 2300 | passed, 50 s |
| `data2g-hf` | Data2G 1.0.0 HF (joined by its own audio pipes) | passed, 23 s |
| `data2g-fm` | Data2G 1.0.0 FM (joined by its own audio pipes) | passed, 18 s |
| `aether-hf` | Aether HF 0.3.0-beta.30 | passed, 126 s |
| `aether-fm` | Aether FM 0.3.0-beta.30 | passed, 88 s |
| `ionhf` | Ion HF 0.1.0-beta.1 | passed, 55 s |
| `vardefm` | VardeFM 0.3.3, narrow | passed, 16 s |
| `ardop` | ardopcf 1.0.4.1.3, 2000 Hz | passed, 102 s |
| `modem73` | modem73 (build of 2026-12-27), OFDM QPSK 1/2, KISS over TCP | passed, 96 s |

`unlicensed` is a second name of `xara-unlicensed`. `signum-loopback wrol-xara --crypto aes`
(or `pqc`) turns on the modem's own encryption and gives `--modem-encryption-ack NOT-AMATEUR` for you: **encryption is
illegal on the amateur radio bands**; use it only where the law and your licence allow it.
`--crypto aes|pqc|verify|signing` works with every MODEM: on wrol-xara `aes` and `pqc` are the modem's own encryption,
on every other external modem Signum's payload encryption, on Signum's own modem its link encryption
([Encryption over every modem](encryption.md#over-every-modem-native-or-payload)).

## 2. Start Signum for a radio: `signum-start`

```
./signum-start --call N0CALL --alsa plughw:CARD=CODEC --ptt rts:/dev/ttyUSB0
```

(`--alsa null` runs with no sound card at all, for trying the software out; it keeps real time.)

Replace `N0CALL` with your call sign, and the sound card and PTT with yours
([Radio set-up](radio-setup.md) explains how to find them).

**An Icom IC-7300 on USB:** let Signum set the radio up and find the sound
card and PTT itself (it saves a backup of the radio's settings first and asks
you to type `YES`; it never changes the power or frequency):

```
./build/signum --configure-my-ic7300-and-overwrite-its-settings
./signum-start --call N0CALL
```

([Zero-effort set-up](radio-ic7300.md#zero-effort-set-up); the GUI has the
same as **Configure » Radio & audio » Set up my IC-7300…**.)

**A Yaesu FT-891 with a Digirig** (the radio's USB cable for CAT, the
Digirig on its rear DATA jack): the same, over CAT; it saves every setting
the radio has first, and sets the power only when asked
([Yaesu FT-891](radio-ft891.md)):

```
./build/signum --configure-my-ft891-and-overwrite-its-settings --ft891-power 25
./signum-start --call N0CALL
```

`signum-start` starts `signum` and the terminal front panel (TUI) together
and prints the GUI's address:

```
signum: GUI http://127.0.0.1:8770/   (log: /home/you/.local/state/signum/tnc.log)
```

- Open **http://127.0.0.1:8770/** in a browser on the same computer for the
  GUI ([The GUI and the TUI](gui.md)).
- The terminal shows the TUI. Quitting it (`/q` or Ctrl-C) stops Signum.
- While the TUI has the terminal, Signum's own log goes to
  `~/.local/state/signum/tnc.log` (or `$XDG_STATE_HOME/signum/tnc.log`).
- `--no-tui` runs Signum alone in the foreground, its log on the terminal.
- Every other option goes to `signum` ([Command-line options](options.md)).
- `--ws ADDR:PORT` and `--ws-auth USER:PASS` move the GUI and add a login;
  `signum-start` passes both to the TUI too.

You can also run `signum` directly with the same options.

### What to check on the first start

The log's first lines tell you what Signum found. Look for:

- `[rt] no real-time priority ...`: real-time priority is missing. Fine for
  a try, but set it up before working stations
  ([Real-time priority](performance.md#real-time-priority)).
- `[cal] ...`: the timing calibration in use. Without a calibration file
  Signum calibrates itself from the first links
  ([Timing calibration](radio-setup.md#timing-calibration)).
- `[ptt] rts:/dev/ttyUSB0, key-down watchdog 90 s`: the PTT method.
- `[ws] GUI ...`: the GUI's address.
- the CPU clock line: whether Signum can hold the CPU clock up during a
  link ([CPU clock](performance.md#cpu-clock)).

## 3. A first link on the air

1. Set the radio for data: USB, a 2.4 kHz or wider filter, compression and
   speech processing off, the interface's VOX keying **off**
   ([why](radio-setup.md#ptt)).
2. Set the output level: start low and follow
   [Audio levels](radio-setup.md#audio-levels).
3. Call a station you have arranged a test with: `C THEIRCALL` in the
   Terminal tab or the TUI, or **Connect** in the GUI.
4. Watch the front panel: **Connect/Call** red while calling, green once
   linked; the mode lamp (P1, P2 or P3) and the speed level light; **Quality %**
   and **Offset Hz** show how the link goes.
5. Type to send. **Disconnect** (or `D`) ends the link in an orderly way;
   pressing it again while its lamp is lit drops the link at once (`DD`).

Mail with Pat: see [Connecting programs](connections.md#pat-winlink).

## Next

- [The GUI and the TUI](gui.md)
- [Radio set-up](radio-setup.md)
- [Running Signum as a service](running.md)

Into the network (the comms packages, `signum-all` and `signum-comms`):

- **Reach stations over other modems or a LAN:** the address book and how Signum picks the way
  ([Transports](transports.md#which-transport-is-used)), forcing one modem (`--use-modem`,
  [Forcing a modem](transports.md#forcing-a-modem---use-modem)), two of your own Signums on one LAN or VPN
  ([LAN, WAN, VPN](transports.md#signum-instances-over-a-lan-wan-or-vpn)).
- **Send to stations you never link with:** drop a file in `to/<CALL>/` or write a message; the network carries it
  hop by hop and brings a receipt back ([Bundles](bundles.md), [Routing](routing.md)). Larger meshes: an area per
  region and HF hubs as backbone nodes ([Areas and the backbone](routing.md#areas-and-the-backbone)).
- **Where your files are:** one sync folder per station in `~/signum` (Windows `%USERPROFILE%\signum`), with
  `inbox/`, `sent/` and `maps/`; keys, chat and schedules stay in `~/.local/state/signum`
  ([Where the sync folders are](sync.md#where-the-sync-folders-are)).
- **Chat** is for two stations linked to each other directly (it is not carried over store-and-forward paths; send a
  message for that) ([Chat](chat.md)).
- **Say where you listen:** the watch plan in your node record (`--watch`,
  [The watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)); how
  the station is operated: `--station-kind fixed,portable` ([Fixed, portable, mobile](nodes.md#fixed-portable-mobile)).
  Picking a station in the Chat or Sync tab then takes the modem and frequency from its map entry and tunes the radio
  (`--dest-tune`, [Picking a station](transports.md#picking-a-station-its-map-entry)).
- **Check a link without traffic:** a sounding on Signum's own modem, a probe over the others
  ([Soundings](sounding.md#probes-over-external-modems-and-ip)).
- **Signing and encryption** (built in, off until you switch them on; encryption is illegal on the amateur bands):
  [Signing](signing.md#the-switch), [Encryption](encryption.md), and keys ready before you need them
  ([Before the bad day](encryption-keys.md#before-the-bad-day)).
- **Stations of different releases:** [Compatibility](compatibility.md).
