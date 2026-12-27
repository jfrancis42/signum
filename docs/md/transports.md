# Transports: how a sync reaches the other station

File sync ([Sync](sync.md)) used to have one way to reach a station: Signum's own radio link. It now has
several, and **Signum picks which one, never the operator**. The Sync tab shows which transport carried a sync
("syncing with N0XYZ over TCP, encrypted (host:7390)"); there is no transport chooser.

| Transport | What it is | On the wire |
|---|---|---|
| `signum` | Signum's own HF link (PACTOR / GQTor), as before | unchanged: the same frames, the same timing |
| `internet` | TCP to a host or address on the internet or a LAN | a Noise session: **encrypted**, both ends prove their key |
| `rf-ip` | TCP over an amateur IP mesh (AREDN, HamWAN): amateur RF | the same handshake in **verify** mode: both ends prove their key, the data is **in clear**, each record carries a tag |
| `ax25` | connected-mode AX.25 packet through [Dire Wolf](https://github.com/wb2osz/direwolf)'s AGW port, 1200 or 9600 baud | plain AX.25 I-frames; Dire Wolf does the retries, the window and PTT |
| `vara-fm`, `vara-hf` | an external **VARA FM** or **VARA HF** modem (its own program, licensed by its author), driven through its TCP ports | the modem's own protocol; Signum only sends it the sync stream |
| `pactor` | an external **SCS PACTOR modem** (PTC-II, PTC-IIex, PTC-IIusb, PTC-IIIusb, P4dragon DR-7400/DR-7800) on a serial port, driven in CRC host mode | the modem's own PACTOR ARQ link; Signum only sends it the sync stream |
| `kiss` | a **KISS modem**: [modem73](#kiss-modems-modem73-dire-wolf-kiss-tncs), Dire Wolf's KISS port, a hardware KISS TNC (Kantronics, ...), over TCP or a serial port | AX.25 UI frames carrying **Signum's own ARQ link** (the modem moves single frames, with no connection and no retries); both ends must be Signum |

The sync protocol is the same on all of them (wire-compatible with `hf-sync`): a sync interrupted on one
transport resumes on any other.

## Which transport is used

The address book (below) lists the ways each station can be reached. When a sync is called, Signum ranks them:

- **score = throughput × reliability.** Throughput is the last measured rate with that station over that
  transport (bytes moved / seconds linked); before anything is measured, a prior: TCP 200 kB/s, AX.25 9600
  700 B/s, 1200 90 B/s, VARA FM 800 B/s, VARA HF 300 B/s (the last two are guesses: see [VARA](#vara-fm-and-vara-hf)), a KISS modem its `rate=` (150 B/s unless given), the radio link 150 B/s. Reliability is (calls that connected + 1) / (calls + 2)
  × (syncs that ended normally + 1) / (syncs + 2), so a transport that keeps failing sinks below a slower one that
  works, and one failure does not bury a fast one.
- The radio link is always a candidate. If the address book does not list it for the station, it is tried
  **after** every listed transport until it has been measured with that station (the address book is how the
  operator says where a station is; once there are numbers, the numbers decide).
- A call that does not connect falls back to the next transport at once. A refusal (an unknown or a changed
  key) falls back too and is reported in the Sync log, so the reason is seen.
- The measurements are kept in `~/.local/state/signum/transport-stats` across restarts.

An incoming sync on any transport is answered the same way as one on the radio link (Listen for sync calls on),
one sync at a time: a call that comes in while a sync is running, on any transport, is not answered.

For tests, the WebSocket API can pin one: `{"type":"sync_call","peer":"N0XYZ","transport":"ax25"}`. That is
the only place a transport is named by hand.

## The address book

`~/.config/signum/address-book` (or `--address-book FILE`), one line per way to reach a station, `#` comments:

```
# CALL     TRANSPORT  ADDRESS
N0XYZ      internet   n0xyz.example.org:7390
N0XYZ      ax25       N0XYZ-7
W1ABC      rf-ip      w1abc.local.mesh:7390
W1ABC      ax25       W1ABC-2@127.0.0.1:8010     # through the Dire Wolf on AGW port 8010
W1ABC      signum                                # the radio link (listed: ranked by its prior from the start)
N0XYZ      vara-hf                               # through a VARA HF modem; the modem connects to N0XYZ
W1ABC      vara-fm    W1ABC-1@127.0.0.1:8310     # VARA FM: the call the modem connects to, and which `--vara-modem`
N0XYZ      pactor                                # through an SCS PACTOR modem; it connects to N0XYZ
W1ABC      pactor     W1ABC-2@/dev/ttyUSB1       # the call to connect to, and which `--scs-modem` (its serial port)
N0XYZ      kiss                                  # through a KISS modem; the link is addressed to N0XYZ (AX.25)
W1ABC      kiss       W1ABC-5@/dev/ttyUSB2       # the far station's AX.25 call, and which `--kiss-modem` (HOST:PORT or serial port)
```

The call is the station's call sign (an SSID-less base call matches the station). An `ax25` address is the
call-SSID its AGW client listens on; `@HOST:PORT` picks one of this station's `--agw` ports (otherwise the
first). The same table maps an incoming AX.25 call (`N0XYZ-7`) back to the station (`N0XYZ`), so its sync
folder is the same whichever transport it came by. For `vara-fm` and `vara-hf` the address is the call the modem is told to connect to (default: the station's own call; VARA calls may carry an SSID) and, after `@`, which of this station's `--vara-modem` ports to use (otherwise the first of that kind). For `pactor` it is the same: the call the SCS modem connects to (default the station's own call) and, after `@`, which `--scs-modem` (its serial port as given, e.g. `@/dev/ttyUSB1` or `@COM3`; otherwise the first). It is read at start and on `transport_reload`.

## TCP: `internet` and `rf-ip`

```
signum --tcp-listen internet:7390                 # accept encrypted links on every address, port 7390
signum --tcp-listen rf-ip:10.54.1.2:7390          # accept verify-mode links on the mesh address only
```

Calling out needs no listener. Both modes use the station key (`--key-dir`, the same keys as
[Encryption](encryption-keys.md); made on first use) and a Noise XX handshake (`Noise_XX_25519_AESGCM_SHA256`; `Noise_XXhfs_25519+MLKEM768_AESGCM_SHA256`, with the hybrid ML-KEM-768 when **both** ends were built with
post-quantum support).

**Trust.** The far station's public key must already be stored here for its call sign, or the link is refused:

| Situation | Result |
|---|---|
| key stored for the call, and it matches | linked |
| a **different** key stored for the call | refused, always ("not the one stored here"); a changed key is never replaced by itself |
| no key stored | refused, unless a **bootstrap** for that call is running (below) |
| `N0GQ-2` with its own key, and a key stored only for `N0GQ` | treated as no key stored for `N0GQ-2`: another node of the call ([nodes.md](nodes.md#one-call-several-nodes)), not a changed key. `transport_import` of N0GQ-2's block stores it beside N0GQ's. The same key under the SSID still matches the bare call's entry |
| `--tcp-trust verified` and the stored key not verified | refused |

The refusal is sent to the other end before the link is closed, so both operators see why.

**First contact.** Exchange public keys (`transport_key` / `transport_import` in the API; in a build with encryption also the Keys tab) and
compare fingerprints, or start a **bootstrap**: `--tcp-bootstrap N0XYZ` (or `transport_bootstrap`) lets the next
link with N0XYZ store its key (unverified) within 30 minutes. It is used once, and only ever started by hand. Then
compare the SAS both ends show ("SAS 1370 5974") by voice or another channel and mark the key verified.

**`internet`** is encrypted in **every** build, including the default amateur build without
`--enable-encryption`: the amateur rules govern the radio, not the internet, and an internet link must not be
readable or forgeable by the networks in between. Every record is AEAD-sealed; the call signs travel inside the
encrypted handshake. A record that does not open ends the link.

**`rf-ip`** is amateur radio, so nothing is hidden: the call signs are in the opening preamble in clear, the
data is in clear, and each record carries a 16-byte tag from the session keys (`--tcp-sign off` drops the
tags). As in Signum's on-air verify mode, only the handshake's own key exchange is not readable. A record whose
tag does not check ends the link (tested: one flipped bit ends it).

**`rf-ip` in a build without signing** (the default and the release packages; [Signing](signing.md)) sends
nothing signed over the radio: its preamble says mode `R`, there is no handshake and no tags, and the far call
is the one its preamble names (the trust table above does not apply: no key is involved). A signing build takes
such a link unless it runs `--unsigned refuse`; it says which it does in preamble flag bit 4 (16). Between two
signing builds `rf-ip` is as described above. `internet` is unchanged in every build.

Wire format, version 1: `type(1) length(2, big-endian) body`. `P` preamble (`SGNT`, version, mode `I`, `V` or `R`, flags
[rf-ip: call sign]), `H` the three handshake messages, `A` accept, `D` data (at most 16 kB a record), `E` an
error in words, `C` orderly end. Both preambles are in the handshake prologue: a changed mode, flag or call sign
fails the handshake. TCP keepalive (30 s, 6 × 10 s) notices a dead peer.

## AX.25 packet through Dire Wolf

```
signum --agw 8000                                 # Dire Wolf on this machine, AGW port 8000, as the station call
signum --agw 192.168.1.20:8000,call=N0XYZ-7,modem=9600
```

`--agw [HOST:]PORT[,call=CALL-SSID][,modem=1200|9600][,channel=N][,paclen=N][,window=N]`, repeatable (one per
Dire Wolf radio channel or machine). `call` is the call-SSID registered with Dire Wolf (default the station
call); `modem` is for the throughput prior only (set the speed in Dire Wolf's `MODEM`); `paclen` the I-frame
size (default 256, Dire Wolf's maximum for v2.2); `window` the bytes handed to Dire Wolf before it has sent
them (default 2048 at 1200, 4096 above; Dire Wolf's own window of 7 or 32 frames does the rest). Signum
reconnects to Dire Wolf every 5 s if it goes away.

Dire Wolf does connected mode itself: SABM(E), retries, the window, acknowledgements, PTT. Signum hands it the
sync stream in `paclen` chunks and follows how much is still unsent (AGW `Y`), so a sync's 1 kB frames are
never piled up in Dire Wolf faster than the radio sends them, and a sync is not ended before the last frame
is acknowledged (Dire Wolf throws away unsent data when a link is disconnected). An incoming connect to the
registered call is answered when listening for sync calls.

The Dire Wolf side needs nothing special: `AGWPORT 8000`, the radio's `ADEVICE`/`PTT`, `MODEM 1200` or `9600`.

Measured (two Dire Wolf 1.7 joined through the ALSA loopback, no radio, no noise; 2026-12-20), a first sync of
about 64 kB (a 50 kB random file, four small ones), a delta, a sync cut at 35 % and resumed:

| Modem | First sync | Throughput | Delta | Resume |
|---|---|---|---|---|
| 1200 AFSK | 499 s | about 125 B/s | 24 s | resumed where it stopped |
| 9600 G3RUH | 86 s | about 715 B/s | 7 s | resumed where it stopped |

The same Signum also synced through Dire Wolf with the Python `hf-sync` (its `ax25:` driver) both ways round, at
1200. Over a real radio, add the transmitter's key-up and the other station's turnaround (`TXDELAY`, `DWAIT`).

A sync's own frames are up to about 1 kB and the sync protocol has no timers of its own, so the slow,
half-duplex link needed no change to it: AX.25's own acknowledgements and retries carry it.

## VARA FM and VARA HF

**Tested with XARA only, not VARA itself.** VARA runs only on Windows and no Windows machine was available to
test with. XARA speaks the same host protocol (ports 8300/8301, the same commands), so VARA is believed to work
fine, but that is not yet confirmed.

```
signum --vara-modem 127.0.0.1:8300,modem=hf,bw=2300          # a VARA HF modem on this machine (commands 8300, data 8301)
signum --vara-modem 192.168.1.30:8300,modem=fm,call=N0XYZ-1  # VARA FM on another machine
```

`--vara-modem [HOST:]PORT[,modem=fm|hf][,bw=500|2300|2750][,call=CALL][,window=N]`, repeatable (one adapter per
modem). `PORT` is the modem's command port (data is `PORT + 1`; VARA's default is 8300); `modem` defaults to `hf`;
`bw` is sent as `BW500` / `BW2300` / `BW2750` to an HF modem and is refused with `modem=fm` (VARA FM has no such
command); `call` is the call sent as `MYCALL` (default the station's call); `window` is how many bytes may be
outstanding at the modem (default 4096).

**Signum is the client.** The VARA modem is a separate, closed-source program that the operator runs, licenses and
connects to the radio and sound card; Signum only drives it through the host interface its author documents for programs
such as Pat and Winlink Express (nothing of VARA is copied here). Signum sends `MYCALL`, `LISTEN ON` (when listening for
sync calls), `BW...`, `CONNECT <me> <peer>`, `DISCONNECT` and `ABORT`, and reads `CONNECTED`, `DISCONNECTED`, `PENDING`,
`CANCELPENDING`, `BUFFER`, `PTT`, `BUSY`, `REGISTERED`, `LINK REGISTERED`/`UNREGISTERED`, `IAMALIVE`, `MISSING SOUNDCARD`
and `WRONG`; the data port carries the sync stream as raw bytes. One link at a time per modem.

**Do not confuse it with `--vara PORT`**, which is the opposite direction: Signum's own *server* that lets Pat or
Winlink Express use Signum's P1-P3 modes as if it were a VARA modem ([Connections](connections.md)). `--vara-modem`
points Signum at somebody else's VARA modem and never at Signum's own `--vara` ports; a station started with a
`--vara-modem` on its own `--vara` command or data port (the same machine and port) refuses to start and says so.
(`--vara`'s default port is 8300, the same as a VARA modem's: with no `--vara` given and a VARA modem already on 8300,
Signum's server stays off and `--vara-modem 127.0.0.1:8300` is accepted; `--vara 0` turns the server off for certain.)

How the link behaves:

- The modem has a buffer of its own and reports it (`BUFFER n`, the bytes it still has to send). Signum keeps no more than
  `window` bytes outstanding there, so a sync that is stopped does not leave minutes of frames in the modem, and **the
  orderly end (`DISCONNECT`) is sent only when everything has been given and `BUFFER` has reached 0**. Stopping a sync
  (or a call still being set up) sends `ABORT`, and the modem is not given a new call until it has said `DISCONNECTED`.
- An incoming connect (`PENDING`, then `CONNECTED`) is answered when listening for sync calls (`LISTEN ON` is only sent then).
- If the modem's ports go away (the program was closed), the links end with a reason and Signum tries again every 5 s,
  sending its set-up (`MYCALL`, `BW`, `LISTEN`) again. The Sync tab's transport state shows the modem's `PTT` and `BUSY`,
  `BUFFER`, its registration and whether it has a sound card. A modem that reports `MISSING SOUNDCARD` is not called.
- The throughput priors, **800 B/s for VARA FM and 300 B/s for VARA HF, are guesses** (VARA's own rates run from about
  100 B/s in the narrow HF modes to well over 1 kB/s on FM and the widest HF mode, and depend on the signal); they only
  decide the first order of tries and are replaced by the measured rate after the first sync of 4 kB or more.

Tested with a stand-in modem that speaks the host protocol (no VARA program, no radio): first sync, delta, a sync cut at
a third and resumed, the modem's ports vanishing and coming back, a busy channel with a call stopped, an unanswered call,
and the refusal of the station's own `--vara` port.

**With a real modem: XARA** (2026-12-21), the open-source modem that speaks VARA HF's protocol on the air and on
its host ports. Two XARA 0.1.2 modems at 2300 Hz on one computer, joined by the ALSA loopback driver (no radio; XARA
needs `--radio --ptt vox` before it will play into any sound device but its null one, and `--audio-latency-ms 400`
for the loopback's buffering), each driven by a Signum with `--vara-modem 127.0.0.1:PORT,modem=hf,bw=2300`:

| XARA | First sync (about 62 kB: a 50 kB file and 10 kB of text) | Delta sync | Speed reached |
|---|---|---|---|
| `--registered` (licensed speeds) | 252 s, identical at both ends | 74 s, identical | up to 7050 bps (level 16) |
| unregistered | a 13 kB first sync in 592 s, identical | 198 s, identical | 175 bps (level 4), never higher on a clean channel: XARA's unregistered speeds, as far as can be told |

Signum set the modem up (`MYCALL`, `BW2300`, `LISTEN`), called, and the sync ran over the data port unchanged. Both
ends must use the same bandwidth: a 500 Hz caller and a 2300 Hz listener never connect. Not yet tried: a real VARA
program, VARA FM, and either over a radio.

## An external SCS modem (PACTOR)

**Tested against emulations only, not yet against real SCS hardware.** No PTC or P4dragon was connected to
anything for this; see [what was tested](#what-was-tested-with-an-scs-modem) below.

```
signum --scs-modem /dev/ttyUSB0,115200,8N1,rtscts                  # a PTC-IIusb on Linux, hardware flow control
signum --scs-modem /dev/serial/by-id/usb-SCS_PTC-IIusb-if00-port0  # the same, by a name that survives re-plugging
signum --scs-modem COM3,57600,8N1                                  # Windows (COM10 and above: COM10, or \\.\COM10)
signum --scs-modem /dev/ttyS0,115200,8N1,call=N0XYZ-2,level=3,init=/etc/signum/ptc-init.txt
```

`--scs-modem [scs:]PORT[,SPEED][,FRAME][,FLOW][,dtr=on|off][,rts=on|off][,call=CALL][,channel=N][,level=N][,init=FILE][,window=N]`,
repeatable (one adapter per modem), also `scs-modem = ...` in the [settings file](options.md#the-settings-file) and on
the Configure tab's network card (one modem there). The `scs:` in front is optional. After the port, in any order:

| Word | Meaning | Default |
|---|---|---|
| `SPEED` | 300, 600, 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800 or 921600 | 115200 |
| `FRAME` | data bits, parity, stop bits: `8N1`, `8E1`, `8O1`, `8N2`, ... (parity N, E, O, M mark, S space). The modem's host mode is binary, so **8 data bits** are required; `7E1` and the like are refused with a reason | `8N1` |
| `FLOW` | `none`, `rtscts` (hardware) or `xonxoff` (software; risky in binary host mode, where 0x11 and 0x13 are data: only if the modem is set up for it) | `none` |
| `dtr=`, `rts=` | the lines' state after opening (`rts=` is refused with `rtscts`, which drives RTS itself) | on, on |
| `call=` | the call sent as `MYcall` (up to 9 characters) | the station's call |
| `channel=` | the PACTOR channel in host mode (`PTCH`), 1-31 | 31, as Pat uses |
| `level=` | sent as `MYLevel N`: the highest PACTOR level the modem may use (on a Signum modem, 4 is GQTor) | the modem's own setting |
| `init=` | a file of terminal-mode commands sent after Signum's own and before host mode, one per line, `#` comments (for example `TONES 4`, `MAXErr 35`); `JHOST` lines are skipped | none |
| `window=` | how many bytes may be in the modem and not yet sent (256-16384) | 1024 |

Linux: any device path works (`/dev/ttyUSB0`, `/dev/ttyACM0`, `/dev/serial/by-id/...`); the user needs to be in the
`dialout` group (the error says so). The port is opened exclusively (`TIOCEXCL`), so Pat or a terminal program cannot
open it at the same time by accident. Windows: `COM1` to `COM256` (opened as `\\.\COMn`, so `COM10` and above work),
through the Win32 comm API (`DCB`, `COMMTIMEOUTS`); that code compiles (MinGW-w64) but has not been run on Windows yet.

**Signum is the modem's host here**, as Pat, Airmail or paclink are: the modem does PACTOR, its ARQ, the radio's PTT
and its own audio; Signum only sends it the sync stream. **Do not confuse it with `--pty`**, the opposite direction:
Signum *emulating* an SCS modem so that Pat and other host programs can use Signum's own PACTOR ([Connections](connections.md)).
A station started with `--scs-modem` on its own `--pty` (the same device, symbolic links followed) refuses to start and says so.

What Signum sends the modem (the commands Pat's PTC driver uses; the answers were checked against Signum's own emulation
of the reference firmware, itself checked answer by answer against the emulated V.4.1r firmware, and against that
emulated firmware directly):

1. **Out of any host mode a program left behind**: the CRC host-mode frame `JHOST0` (what Pat sends), then CR until the
   `cmd:` prompt; if none comes, the plain host-mode `JHOST0` and CR again. A modem that does not answer is tried again
   every 5 s (it may be off, or still starting).
2. **Terminal mode**: `MYcall CALL`, `PTCH 31`, `CMsg 0` (a connect text would arrive at the far station inside the sync
   stream), `MYLevel N` (with `level=` only), the `init=` file, `VERsion` (shown in the transport state). A refusal of
   `MYcall` or `PTCH` stops the set-up (it is retried, the reason shown); any other refusal is logged and the set-up goes on.
3. **`JHOST4`: CRC host mode** (WA8DED host mode with SCS's CRC: each frame `AA AA`, the channel, a command/data byte with
   the toggle bit, the length, the bytes, a CRC-16/X.25; `AA` inside a frame sent as `AA 00`; `AA AA AA 55` asks for the
   last frame again, either way). One request is outstanding at a time; an answer that does not come in 3 s is asked for
   again with the same toggle, and after 5 tries the modem is taken as gone (the link ends and the set-up starts again).
4. **In host mode**: `G` on channel 255 every 0.1 s while a link is up (0.5 s idle): which channels have something to
   fetch; then `L` on the PACTOR channel (frames not yet sent, frames not yet acknowledged, the link state); `G` on the
   channel to fetch link texts (`(31) CONNECTED to CALL`, `(31) DISCONNECTED fm CALL`) and link data; `G3` on channel 254
   (the status block: the status byte, and in its second byte the **PACTOR level** of the link, shown as `P1` to `P4`)
   when channel 255 says it changed and every few seconds; `C CALL` to call; `D` to end in order, `DD` at once; `%I`
   to break in (below); link data in frames of up to 256 bytes.
5. When the program ends: `DD` if a link is up, then `JHOST0`, so the modem is left in terminal mode for the next program.

How the link behaves:

- **Calling**: `C CALL`. The link is up on `CONNECTED to`; a call that the modem reports as ended (`DISCONNECTED`,
  `LINK FAILURE`, `BUSY`), or whose state goes back to disconnected after its set-up, fails with that reason; 180 s
  without an answer gives up (`DD`).
- **Incoming calls**: the modem answers calls to its `MYcall` by itself in standby; no host-mode command that keeps it
  from answering could be confirmed here. Signum takes the link when it is listening for sync calls, and ends it at
  once (`DD`) when it is not, or while the last link is still ending.
- **Turns**: PACTOR is half duplex, and a modem in host mode does not hand the link over by itself (the reference
  firmware with `PDuplex` off): the station that is sending keeps the link, idling, while the other's reply waits in its
  modem, and the sync stalls. So Signum **breaks in** (`%I`, at most once every 4 s) when the status byte says this
  station is receiving (its bit 3, "sending", clear), bytes Signum gave the modem (not a frame the modem queued itself)
  or more of them are waiting, and the other side has nothing more: the status byte's low bits say IDLE (3), as the
  emulated reference firmware reports it, or no link data has come for 4 s (for a modem that does not report IDLE,
  such as Signum's own emulation). The station that has
  finished sending does nothing: the other breaks in when it has something to say. (`%I` is the break-in Signum's own
  emulation of the modem accepts; that real firmware takes it the same way in host mode could not be confirmed here.
  `breakins` in the transport state counts them.)
- **Back-pressure**: no more than `window` bytes are given to the modem before its `L` answer says they were sent (each
  unsent frame counted as 256 bytes). The orderly end (`D`) is sent only when everything was given, sent and
  acknowledged (`L`: no frame unsent, none unacknowledged): a sync must not end before its last frame arrived. After 60 s
  without the end, `DD`; after 90 s the link is taken as ended. Stopping a sync sends `DD`.
- **No link data during the P1 set-up**: for the first 10 s of a link, while the status block still says level 1,
  Signum gives the modem nothing. `CONNECTED` comes at the P1 set-up of a P2/P3 link, before the switch, and an SCS
  modem codes the bytes it takes then the P1 way (only the `0x1C` escapes: a literal `0x1D`, no run-length coding)
  though it sends them in P2/P3 packets, where every receiver, an SCS modem's own included, reads `1D x n` as a run of
  `n` copies of `x`: binary data given that early arrives garbled. Seen with the emulated reference firmware
  (calling a Signum modem, and calling a second emulated firmware: the same garbled bytes at both); data given once the
  status block says level 2 or more arrived intact. A link still at level 1 after 10 s is a P1 link and gets its
  data then; with `level=1`, or a modem that gives no status block, there is no wait.
- **Errors** go to the transport's status (`transport_state`: `phase` closed / starting / setting up / host mode,
  `serial`, `identity`, `call`, `channel`, `mylevel`, `level`, `listening`, `busy`, `status_byte`, `unsent`, `links`,
  `calls`, `incoming`, `resends`, `breakins`, `error`) and to the log: a port that cannot be opened (no such device, no permission,
  in use), no prompt, a refused command, a modem that stops answering, a pulled USB cable (the port reads an error: the
  link ends with that reason and Signum opens the port again every 5 s).
- **To see what a modem says**: `SIGNUM_SCS_TRACE=1` in the environment puts every host-mode request and answer
  in the log (polls with nothing to report left out; link data shortened to 80 bytes). Useful with real hardware.
- The throughput prior, **150 B/s, is a guess** (PACTOR runs from tens of bytes per second at P1 to a few hundred at P3,
  more at P4); it is replaced by the measured rate after the first sync of 4 kB or more.

Facts that could not be confirmed without real hardware, so Signum does not depend on them: whether every firmware
accepts `CMsg 0` (a refusal is only logged); what the status block's bytes mean on a P4dragon (the level byte is shown
as reported, 1 to 4; the busy flag is read from the status byte's mode bits as Signum's emulation sets them); the exact
link-status texts of every firmware (Signum also follows the `L` state, so a link is seen up and down without them);
the plain host-mode `JHOST0` fallback (only for a modem another program left in `JHOST1`); `%I` as the host-mode break-in
and the status byte (bit 3 "this station is sending", low bits 3 "idle"), which match Signum's emulation and the
emulated PTC-II firmware (status bytes 0xAA/0xAC while sending, 0xA2 while receiving were seen from it) but not
checked against a P4dragon.

### What was tested with an SCS modem

All without a radio and without real SCS hardware (`tests/scs_transport_test.py` and `tests/scs_modem_test.cpp`):

- **Two Signum modems as the SCS modems**: two Signum programs, each with its host interface (its emulated PTC) on a pty,
  joined by audio over FIFOs in real time, carrying a PACTOR link. A station of the `all` build and one of the `comms`
  build each drove one of them through `--scs-modem PTY,115200,8N1`: a sync each way (each side called once, so each
  modem also answered an incoming call), files both ways, a delta, and a text message each way in each sync.
- **The emulated reference unit as one SCS modem**: the PTC-II firmware running in the emulator (`$GATES_EMU`,
  `ptc2run --pty-link`, its terminal serial port on a pty), joined by audio to a Signum modem; two `comms` stations drove
  the emulated unit and the Signum modem, with the same syncs and messages both ways. The emulated firmware took
  Signum's whole set-up (it answers `VERsion` with `PTC-II ... PACTOR - Level-III`), CRC host mode, the call, the
  `CONNECTED` text, the `L` and status answers, `MYLevel 2`, and answered an incoming call. **The sync in which the
  emulated unit answered a call from the Signum modem passed** (folders identical, a message each way; at P3 twice, at P2 once).
  The sync in which the emulated unit called failed in every run until Signum waited for the end of the P1 set-up
  before giving the modem data (above): the bytes given at once came out of the far Signum modem with a `1D 95 13`
  read as nineteen `0x95`, exactly as a second emulated unit delivers them (`tests/emu_binary_rx_test.py`).
- The serial settings, the framing (CRC, stuffing, answers cut anywhere in the serial reads, noise, a damaged answer,
  the resend request), the options, the refusal of the station's own `--pty`, the address book's `pactor` lines.

Not yet: a real PTC-II, PTC-IIex, PTC-IIusb, PTC-IIIusb or P4dragon; any of them over a radio; PACTOR-4; a real RS-232
port or USB serial adapter (the tests used ptys, which have no modem lines, speed or flow control); Windows.

## KISS modems (modem73, Dire Wolf, KISS TNCs)

```
signum --kiss-modem 127.0.0.1:8001,mtu=510                         # modem73 on this machine (its default KISS port; 512-byte OFDM frames)
signum --kiss-modem 127.0.0.1:8001,call=N0XYZ-5                    # Dire Wolf's KISS-over-TCP port (KISSPORT 8001)
signum --kiss-modem /dev/ttyUSB0,9600,enter=kantronics,txdelay=30  # a Kantronics KPC-3+ in terminal mode: into KISS, and back out at the end
signum --kiss-modem /dev/pts/7                                     # Dire Wolf's KISS pseudo-terminal (direwolf -p), or a TNC already in KISS
```

`--kiss-modem [HOST:]PORT[,KEY=VALUE...]` (KISS over TCP) or `--kiss-modem SERIAL[,SPEED][,FRAME][,FLOW][,dtr=on|off][,rts=on|off][,KEY=VALUE...]`
(a serial port: a device path, `COMn`, `\\.\COMn`, or `serial:NAME`; the serial words are those of
[`--scs-modem`](#an-external-scs-modem-pactor), here with a default of **9600**, 8N1, no flow control). Repeatable (one
adapter per modem); address-book kind `kiss`.

| Key | Meaning | Default |
|---|---|---|
| `call=` | this end's AX.25 call (1-6 letters and digits, SSID 0-15): what the far end addresses, and the source of every frame sent | the station's call |
| `mtu=` | the largest KISS frame payload (the whole AX.25 frame) to send, 64-8192. **modem73: its `payload_size` minus 2** (510 in its default OFDM modes, 170 in the short RDM modes); modem73 cuts a longer frame short, which the link would never get through. The two ends use the smaller of the two | 256 |
| `window=` | frames in flight before an acknowledgement, 1-32 | 8 |
| `rate=` | bytes/s assumed before anything is measured (the first timeouts, and the transport's prior for the Hub) | 150 |
| `kport=` | the TNC's KISS port (the high nibble of the type byte), 0-15 | 0 |
| `txdelay=`, `persist=`, `slottime=`, `txtail=` | KISS parameters sent once when the modem is reached, 0-255 in KISS units (10 ms; persist = p × 256 - 1). Not sent unless given (modem73 ignores them: its own settings rule) | not sent |
| `enter=` | serial only: `kantronics` sends `INTFACE KISS` and `RESET` to a TNC in its terminal mode (`kantronics-old`: `KISS ON` and `RESET`, for older firmware), waits 4 s for the reset, then speaks KISS. **When Signum ends it sends `C0 FF C0`**, which takes a Kantronics back to its terminal mode, but only if Signum put it into KISS: a TNC that was in KISS before is left in KISS | `none` |

**Why Signum's own link.** modem73 (by RFnexus; OFDM modes built on Ahmet Inan's aicodix modem, plus its own ROBUST
and MFSK modes) has **no connected or ARQ mode**: its KISS port (8001) moves single data frames, unconnected, with no
retries, and its control port (8073, JSON) only reports and configures. Its `fragmentation` option splits a long frame
but resends nothing, and its changelog names an "integrated ARQ system" as future work. Dire Wolf's KISS port and
KISS TNCs are the same: frames, no link. So Signum runs a small selective-repeat ARQ of its own inside the frames
(`src/transport/kiss_arq.hpp`), and **the far station must be Signum**: an AX.25 connected-mode program (a BBS, a
packet terminal) does not understand it. For AX.25 connected mode through Dire Wolf use [`--agw`](#ax25-packet-through-dire-wolf).
Nothing of modem73, Dire Wolf or any other code base is copied: they are driven through KISS only.

**Real Kantronics hardware is untested.** No KPC-3, KPC-3+ or KAM was reachable. The `enter=` sequence, the KISS
parameters and the closing `C0 FF C0` were checked byte for byte on a pseudo-terminal, and the serial path carried real
syncs through Dire Wolf's KISS pseudo-terminal (below), but no real TNC, serial line or radio was involved.

### The frame format (version 1)

Each packet is one KISS data frame (`C0`, the type byte `port << 4`, the frame with `C0` and `DB` escaped, `C0`) holding
one **AX.25 UI frame**: destination and source address (6 shifted characters and an SSID each, the C bit set in the
destination), control `03`, PID `F0`, then the info field below. AX.25 so that Dire Wolf and KISS TNCs take it as any
other packet, and so that the source call identifies the station on the air. The info field is 8-bit clean and big-endian:

| Bytes | Field |
|---|---|
| 0-1 | `S` `K`: the magic (anything else is not this protocol and is ignored) |
| 2 | version: 1 (a CONN of another version is answered REJECT 3) |
| 3 | type: 1 CONN, 2 ACCEPT, 3 DATA, 4 ACK, 5 DISC, 6 DISC_ACK, 7 REJECT |
| 4 | flags: bit 0 POLL (answer at once) |
| 5-6 | session id, chosen at random by the caller (a frame of another session is never taken for this one) |
| CONN, ACCEPT: 7; 8-9 | window (frames, 1-32); mtu (the largest KISS frame payload this end takes) |
| DATA: 7-8; 9-10; 11-14; 15- | seq; ack; sack bitmap; the bytes |
| ACK: 7-8; 9-12 | ack; sack bitmap |
| DISC, DISC_ACK, REJECT: 7 | reason (REJECT: 1 busy, 2 not listening, 3 another version; DISC: 0 orderly, 1 aborted, 2 no such link) |

`ack` is the next sequence number expected (everything before it has arrived); bit *i* of the bitmap says `ack + 1 + i`
has arrived too. Sequence numbers are 16 bits and wrap. A DATA frame costs 31 bytes of header (16 AX.25, 15 Signum).

### How the link behaves

- **The call**: the caller sends CONN (POLL), again on its timeout (each time half as long again, 8 tries, 180 s in all).
  The called station answers ACCEPT with the smaller window and mtu of the two ends and is up; the caller is up on the
  ACCEPT (or on the first DATA of the session). A station not listening for sync calls answers REJECT 2, one with a link
  up REJECT 1, so the call fails at once and the Hub tries the next transport. One link at a time per modem.
- **Data**: up to `window` frames in flight, POLL on the frame that fills the window, and then no new frame until the
  far end acknowledges something of that burst. An older answer, delayed in the modem queues, does not count; a window
  refilled frame by frame would make the far end answer every frame or two, and on a half-duplex channel it misses the
  next frame while it transmits. The receiver answers a POLL at once and otherwise acknowledges when the frames stop
  coming (1.5 × the longest recent gap between them: modem73 sends two frames, then listens), one ACK for the whole
  burst; a DATA frame going the other way carries the acknowledgement as well. Its own new frames wait while the far
  end is in the middle of a burst, and go when the burst ends, with the acknowledgement. A frame the bitmap shows
  missing behind a later one that arrived is sent again at once (selective repeat), and so is the POLL frame when the
  rest of its burst is acknowledged without it. When nothing comes back in time, the oldest unacknowledged frame is
  sent again with POLL, the timeout doubled (once), and after 8 such timeouts in a row the link is given up.
- **The timeout** is fitted to the link: a latency plus the bytes that may still wait in the modem over a rate, by least
  squares over the recent round trips (POLL frames sent once, no timeout since), plus four times the fit's error, 2-90 s.
  Before anything is measured: 6 s and `rate=`, or what the last link through the same modem measured. On half-duplex
  HF a timeout too short costs air time, so it errs long. Of a frame sent twice, which copy arrived is not known, so
  it is taken for the first (the frames sent in between are not resent on its account).
- Writes close together (0.5 s) go in one frame; frames are filled up to `mtu`.
- **An idle link** is probed (an ACK with POLL) after 60 s with nothing heard, and given up after 8 unanswered probes.
- **The end**: DISC once everything given has been acknowledged, answered by DISC_ACK (4 tries). A frame for a session
  this end does not have is answered DISC (reason 2), so a far end that restarted is noticed at once; stopping a sync
  sends DISC (reason 1). If the KISS port or the serial port goes away, the link ends with a reason and Signum tries
  the modem again every 5 s.
- The transport's status (Sync tab, `transport_state`) shows the frames in and out, the last station heard, and on a
  link the fitted rate and latency, frames sent, sent again and timeouts.

### What was tested with KISS modems

No radio and no air: two Signum stations, each with its own modem, the modems joined by an ALSA loopback
(`tests/kisslink.py`: keys exchanged, then a first sync of 64.5 kB of files, 60.5 kB A to B of which 50 kB random, 4 kB
B to A; a delta, one line edited and a 2 kB file new; a 50 kB file cut off part way and resumed). Trees compared file
by file after each sync.

| Modem | Settings | First sync | Delta | Resumed (50 kB, cut at ~18 kB) | Trees |
|---|---|---|---|---|---|
| modem73 v2.5.0-8-gaf5babb (KISS over TCP) | `--frame-auto`, OFDM QPSK 1/2 normal frames (512 B), CSMA defaults; `mtu=510` | 773 s (83 B/s) | 87 s | 361 s | identical |
| the same | modem73 `--csma-burst 4` | 630 s (102 B/s) | 79 s | not run | identical |
| Dire Wolf 1.7, 9600 bd G3RUH, KISS pseudo-terminal (`-p`: the serial path) | defaults (`mtu` 256) | 95 s (679 B/s) | 22 s | 45 s | identical |

With modem73 the time is mostly modem73's own: each 512-byte frame is 2.6 s on the air, and by default it sends two
frames per turn and then listens for some 6-7 s (`--csma-burst 4` halves those pauses). No frame was lost on the
loopback; of 129 frames 6 were sent twice and there were no timeouts.

`tests/kiss_arq_test.cpp` (268 checks) runs the link over a simulated half-duplex channel (600 B/s, 0.4 s per frame
of turn-round) with losses, copies and reordering, and always ends with both streams identical:

| Channel | Rate |
|---|---|
| clean (window 8, 256 B frames) | 242 B/s |
| clean, window 16, 510 B frames | 308 B/s |
| 10 % of frames lost | 143 B/s |
| 30 % of frames lost | 24 B/s |
| 10 % duplicated | 242 B/s |
| 20 % reordered (up to 4 s late) | 205 B/s |
| all three, window 4 | 128 B/s |
| window 1 (stop and wait) | 117 B/s |

It also checks: an unanswered call ends (254 s), a far end gone in the middle of a transfer (down after 8 timeouts)
or while idle (after 8 probes), refusals (not listening, busy, a bad call), a lost ACCEPT, the KISS port lost and
reconnected, and, on a pseudo-terminal, the `enter=kantronics` / `kantronics-old` byte sequence, the KISS parameter
frames and the closing `C0 FF C0` (sent only when Signum entered KISS).

**Limits.** Both ends must be Signum. Chat is not carried (chat runs over the radio link only; sync carries messages,
mail and bundles). One link at a time per modem. A KISS modem gives no channel-busy or queue information over KISS, so
the timeout is learned per link (and carried to the next link through the same modem). Dire Wolf tries to decode
every UI frame as APRS and logs that this one is not: harmless, but **do not use an APRS frequency** (an iGate could
pass the frames on). Real Kantronics hardware, Windows serial ports and any real radio channel are untested.

## Training: simulated transports

A [training node](training.md) links only over TCP, and its address book gives each link a simulated kind,
`sim-hf`, `sim-vhf` or `sim-vara-fm` (`CALL sim-hf HOST:PORT [hours=H-H] [fail=P]`): the link is shaped to that
transport's speed, set-up time and latency at the speed dial (`instant`, `fast`, `real`), and the routing and the
displays treat it as that transport (RF, not the internet). A real station refuses `sim-*` lines; a training node
refuses every kind but `internet` and `sim-*`, and its TCP handshake refuses real stations and other training
networks (flag bit 3 of the preamble and the network name, mixed into the prologue).

## Getting through NAT: direct addresses and relays

Most stations sit behind home NAT, often carrier-grade NAT (Starlink, mobile), where no port can be forwarded.
The internet's job here is narrow (a head start for bulk files, never the only link), so the design is simple and
always works rather than fastest. Ideas from Tailscale's DERP relays and from TURN (RFC 8656); nothing copied.

**1. A direct address, said in the node record.** A station that can be called directly says where in its
[node record](nodes.md#what-a-record-holds) (field `r`): the addresses given with `--tcp-public HOST:PORT`
(repeatable, said as given), and by default (`--tcp-public auto`) the global IPv6 addresses it has when an
`internet` listener is on every address (`--tcp-listen internet:PORT`). `--tcp-public none` says nothing. A
private address (RFC 1918, loopback, link-local, 100.64/10, fc00::/7) is never found by itself, and one learnt
from someone else's record is never called: a record must not point a station at its own LAN (the environment
variable `SIGNUM_TCP_LAN_ADDRS=1` lifts that, for tests and for a mesh that is all one LAN; an address book line
is always called). Another station calls those addresses first.

**2. A relay.** A station with a public address can be a relay:

```
signum --relay-offer 7400 --tcp-public relay.example.org:7390     # record: @RELAY, ro relay.example.org:7400
signum --relay-offer 203.0.113.5:7400                              # the advertised address is the bound one
```

Its record carries the anycast label `@RELAY` and its address (`ro`), so relays are named destinations on the map,
and expire with their record like everything else: a relay that goes away drops off the map. A station behind NAT
that listens for internet links and has no public address (`--relay-use auto`, the default) picks a relay from
the map (one whose key is stored here first, then by call), keeps **one outbound connection** to it (TCP
keepalives every 30 s keep the NAT mapping open) and its record says `via` that relay. `--relay-use CALL` names
the relay (its address from the map), `--relay-use CALL@HOST:PORT` gives it outright, `--relay-use off` never
registers. A caller reaches it through the relay: the [hub](#which-transport-is-used) adds, for a peer whose key is
stored here, the record's direct addresses and then `relay:R@HOST:PORT` for each relay it is registered with; an
address book line can name one too:

```
N0AAA internet relay:K0RLY@relay.example.org:7400
```

**The relay is a pipe, never trusted.** The two stations' own Noise session runs **end to end through it**: the
relay passes bytes and sees only ciphertext (the call signs travel inside the encrypted handshake, as on a
direct link), and it cannot impersonate either end, because each end checks the other's key against the one
stored for its call sign exactly as on a direct link (tested: a relay that splices the caller to an impostor
holding its own key is refused, "not the one stored here").

**What the relay checks is who uses it**, so that it is not an open proxy. Every connection to a relay is a Noise
session of its own (the *relay control channel*, preamble flag bit 2: a relay's port and a station's own port never
answer each other's handshake). The client proves the key stored at the relay for its call sign, or the
transport key (`tk`) its valid node record carries; the client checks the relay's key the same way. Inside it:

| From | Line | Meaning |
|---|---|---|
| client | `REG` | register: reachable through this relay while the connection lasts (a second registration of the same call replaces the first) |
| relay | `OK` | registered |
| caller | `CALL TARGET` | connect me to TARGET |
| relay | `IN ID CALLER` | (on the registration) CALLER asks for you |
| target | `ACC ID` / `BUSY ID` | (a new connection) I take it / (on the registration) not now |
| relay | `S` record | on the caller's and the target's connections: from here on the relay passes bytes between them |

A refusal is the channel's `E` with the reason ("TESTB is not registered with this relay", "no key stored here
for ... and no valid node record of ... carries that key"). Limits (`--relay-offer PORT,clients=N,pairs=N,quota=MB`):
64 registered stations, 32 connected pairs, 16 handshakes at a time, 2000 MB a call a UTC day (both ends of a pair
count), 25 s for a target to answer. The relay logs call signs, times and byte counts, nothing else.

**Upgrade to direct.** The hub ranks a relayed way at half a direct one's assumed speed, so a direct address is
always tried first; a direct address that failed more than a day ago is tried again as if new. So when a station
gains a forwarded port or IPv6 (its record then says so), the next sync goes direct, and the relay stays the
fallback. Not done, on purpose: moving a live session from the relay onto a direct path, and TCP hole punching
(simultaneous open). Internet syncs are short sessions, so "next time direct" captures nearly all of the gain;
hole punching needs both ends' observed addresses and tight timing through the relay, and fails on exactly the
NATs that need it most (symmetric and carrier-grade), while the relay always works.

**Not yet:** registering with two relays at once (redundancy) and choosing a relay by measured round-trip time;
UPnP-IGD / NAT-PMP / PCP port mapping.

## WebSocket API

Requests (answer `{"type":"transport","event":"reply","id":..,"ok":..,...}`):

| Request | What it does |
|---|---|
| `transport_state` | adapters (TCP listeners, trust, key fingerprint, links, `relay`: `use`, `registered`, `relay`, `address`, `state` registered / connecting / waiting / idle, `why`, `calls_in`, `calls_out`, and on a relay `offer`: `advert`, `clients`, `pairs`, `connected`, `bytes`, `refused`, `last_refusal`, limits; each AGW port: connected, registered, links; each SCS modem: `phase`, `serial`, `identity`, `level`, `busy`, `links`, `error`), `reach` (what our record says: `direct`, `relay`, `via`; `map_relays`), the address book, the measurements |
| `transport_reload` | read the address book again |
| `transport_key` | this station's public key block and fingerprint |
| `transport_import` `{text, call?}` | store public key block(s) |
| `transport_verify` `{call, fingerprint}` | mark a stored key verified (the fingerprint must match) |
| `transport_bootstrap` `{call, minutes?}` | allow first contact with `call` (default 30 minutes) |

The `transport` stream (subscribe) posts `{"event":"state",...}` when anything above changes, and relay events:
`relay` (`event` registered / lost / refused, `relay`, `why`), on a relay `relay_client` (registered / gone, `call`),
`relay_pair` (connected / ended, `calls`, `bytes`) and `relay_refused` (`call`, `from`, `why`). `sync_state`
carries `via` (the transport of the running sync: `transport`, `detail`, `channel`, `rf`, `encrypted`,
`authenticated`, `signed`, `pq`, `sas`), `trying` (the transport being called) and `last_via`.

## Between stations that do not sync

The hub picks how to reach a peer; the [router](routing.md) picks which peer a [bundle](bundles.md) goes to next,
over every transport, from each sync session's contact history (transport, bytes, seconds, hour, normal end) and
the hub's statistics. An internet link carries only bulk bundles, and only where an RF path exists too.

## Not yet

Chat over transports other than the radio link (an SCS modem and a KISS modem included: their links carry sync, and with it messages, mail and bundles); VARA's own KISS-style broadcast mode; the bundle layer above
all of them ([the mesh plan](sync.md)).
