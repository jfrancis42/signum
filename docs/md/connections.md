# Connecting programs

Signum offers its command interpreter in four ways, and VARA's host
interface for programs written for VARA. Each connection gets its own
interpreter (its own terminal or host mode), and all of them act on the one
modem, so a program on the serial port and a person on telnet see the same
link.

| Connection | Default | For |
|---|---|---|
| host-mode serial port (pty) | `/tmp/ttysignum0` | Pat and other host programs; serial terminal programs |
| telnet / raw TCP | `127.0.0.1:3000` | a person with `telnet` or `nc`; programs with a plain socket |
| VARA-style interface | `127.0.0.1:8300` (data 8301) | programs written for VARA HF: Pat's `varahf`, Winlink Express, ... |
| ARDOP interface | `127.0.0.1:8515` (data 8516) | programs written for an ARDOP TNC: Pat's `ardop`, and others |
| Prometheus metrics | `ADDR:PORT/metrics` (off by default) | monitoring: LibreNMS, Prometheus, a plain scrape |
| MQTT telemetry (publish-only) | `--mqtt HOST[:PORT]` (off by default) | home automation: Home Assistant, Node-RED, `mosquitto_sub` |
| WebSocket command shell | `ws://127.0.0.1:8770/shell` | programs that prefer WebSockets |
| JSON WebSocket API | `ws://127.0.0.1:8770/` | the GUI, the TUI, your own front ends |

For your own programs in Python, the Python SDK (a separate project, hf-tools) drives Signum through the
host-mode port and the JSON API together (links, exact binary data, parameters, status, encryption).
| browser GUI | `http://127.0.0.1:8770/` | people ([The GUI and the TUI](gui.md)) |

Everything listens on `127.0.0.1` (this computer only) unless you say
otherwise.

## The host-mode serial port (pty)

Signum creates a pseudo-terminal and links it at `/tmp/ttysignum0`
(`--pty PATH` for another name, `--pty none` for none). To a host program it
looks like the serial port of a hardware modem of the classic class: the
terminal-mode command set with the `cmd:` prompt, and WA8DED host mode, plain
(`JHOST1`) or with CRC (`JHOST4`). The baud rate a program sets is ignored.

A person can use it too: `picocom /tmp/ttysignum0` (or `minicom`, `screen`),
then Enter for the `cmd:` prompt. See [Console commands](commands.md).

### Pat (Winlink)

In Pat's `config.json` (the `"pactor"` key and the `pactor:///` scheme are
Pat's own names for this class of modem):

```json
"pactor": {"path": "/tmp/ttysignum0", "baudrate": 57600, "rig": "", "custom_init_script": ""}
```

Then:

```
pat connect pactor:///CALL
```

- Signum answers everything Pat's driver sends: its set-up commands in
  terminal mode (`MYcall`, `PTCH 31`, `MAXE 35`, `TONES 4`, `MODE 0` and
  others), then CRC host mode (`JHOST4`) for the connection itself.
- Pat sets the host-mode channel to 31 (`PTCH 31`); Signum's default is 4.
- Pat may log an occasional "Wrong checksum in package!" warning; it comes
  from how Pat's driver polls and recovers on its next poll.
- Pat's `"rig"` setting is for frequency control through Hamlib, which Pat
  does itself; Signum does not control the radio's frequency. For Pat to
  change the frequency (QSY) see [Pat changing the frequency](#pat-changing-the-frequency-qsy).
- Signum's own tests run a full Winlink exchange between two Pats over two
  Signums (one message each way).

### Pat changing the frequency (QSY)

Pat changes the radio's frequency through Hamlib's `rigctld`. If Pat logs
`Unable to get frequency from rig ...` or reports a QSY failure, no `rigctld`
is answering at the address in Pat's `hamlib_rigs`.

**A radio with one USB serial port (the IC-7300 and most Icom radios) must
have ONE program on that port.** Do not start `rigctld` on the port Signum
keys with `rts:`: a second program opening the port, and setting its speed,
raises RTS for an instant, and a radio with USB SEND = RTS transmits. Let
`rigctld` own the port, keying with the RTS line exactly as Signum would,
and give Signum `--ptt rig` so it keys through `rigctld`:

1. `rigctld` on the radio's port, localhost only (anything that can reach it
   can key the radio). IC-7300 (Hamlib model 3073, CI-V address 94h; use the
   radio's CI-V USB Baud Rate):

   ```
   rigctld -m 3073 -r /dev/serial/by-id/usb-Silicon_Labs_CP2102_USB_to_UART_Bridge_Controller_IC-7300_<serial>-if00-port0 \
           -s 115200 -c 0x94 -P RTS -p /dev/serial/by-id/...same port... \
           -T 127.0.0.1 -t 4532 --set-conf=dtr_state=OFF
   ```

   `-P RTS -p` keys with the port's RTS line (the radio keeps USB SEND = RTS);
   `dtr_state=OFF` keeps DTR low (USB Keying (CW) may be DTR on some radios).

2. Signum keys through it: `--ptt rig:127.0.0.1:4532` (or `ptt =
   rig:127.0.0.1:4532` in `signum.conf`). Signum sends only `T 1` / `T 0`.

3. Pat's `config.json`, the rig named in `"pactor"`:

   ```json
   "hamlib_rigs": {"radio": {"network": "tcp", "address": "127.0.0.1:4532", "VFO": ""}},
   "pactor": {"path": "/tmp/ttysignum0", "baudrate": 57600, "rig": "radio", "custom_init_script": ""}
   ```

   Give the address as `127.0.0.1`, not `localhost`: Pat tries `::1` first,
   where a `rigctld` bound to `127.0.0.1` does not answer.

Start `rigctld` before Signum (Signum's keying needs it) and Pat after
both. As systemd services: [Signum, rigctld and Pat as
services](running.md#signum-rigctld-and-pat-as-services). The first open of
the port after the radio is switched on still raises the lines once, before
`rigctld` can clear them (see [PTT](radio-setup.md#ptt)).

Keying through `rigctld` adds a localhost round trip (about a millisecond on
a Pi 4) to each key-up and key-down. It has not been measured yet with
PACTOR links on the bench; `rts:` straight from Signum stays the recommended
keying when nothing else needs the port.

### Other host programs

Any program written for a hardware modem with the classic terminal-mode
commands and WA8DED/CRC host mode should work on the pty, the telnet port or
`/shell`. Only Pat is tested. Differences from the reference firmware that a
program might notice are listed in [Console commands](commands.md#differences-from-the-reference-firmware).

### Running a gateway or peer-to-peer listener: set `PDuplex 1`

If your station **answers calls** unattended (a Winlink gateway, a mailbox,
a peer-to-peer listener), turn on automatic changeover: **`PDuplex 1`**
(`PD 1` for short).

- **Off by default**, as on the reference unit. With `PD 0` Signum breaks
  in only when the sending station hands over, or when someone presses
  Ctrl-Y (host mode `%I`), and hands over only on Ctrl-Y (`%O`). An
  unattended station presses nothing, so after a call it never takes the
  link to send its greeting, and the caller waits until the link times out,
  unless the calling operator presses **Ctrl-Y** to hand over.
- **With `PD 1`** Signum breaks in by itself whenever text is waiting and
  hands over by itself whenever its text has run out, in every mode.
  `PDTimer` (2-30 s, default 12) is how long it holds back from breaking in
  after the other station broke in.
- **Real gateways do this on the reference unit too:** gateway software sends
  `PD 1` at start-up (LinBPQ, for example, sets `PDUPLEX 1` and `PDTIMER 5`).
  A program that sends `PD 1` itself, or drives `%I` / `%O` itself, needs
  nothing in Signum.
- **For a program that does not**, set it in Signum: GUI **Configure »
  Link parameters » Auto break-in** (and **Keep live settings at next
  start**), `pduplex = on` in the [settings file](options.md#the-settings-file)
  (with `pdtimer = 5` if you want the gateways' value), or `--pduplex on`.
  `PD` alone shows the setting.
- **The calling side does not need it:** Pat as a calling client works with
  Signum at `PD 0`, because the gateway it calls hands over and breaks in.
  Pat's `pactor` driver cannot answer calls (it has no listener); its
  `varahf` driver can, through the [VARA-style interface](#the-vara-style-interface-ports-8300-and-8301),
  which turns automatic changeover on by itself.
  Leave it off for keyboard QSOs too, where each operator ends a turn with
  Ctrl-Y.

More: [Modes, how a link works](modes.md#how-a-link-works-arq),
[Troubleshooting](troubleshooting.md#a-program-answering-calls-hangs-at-the-start-gateway-peer-to-peer).

### The peer marker: is the other station a Signum?

On every P2 and P3 link Signum sends a short **peer marker**, so that two
Signums recognise each other. The front panel's **Peer** lamps show the
result ([The GUI](gui.md#the-front-panel)): **Signum** (green) or **Other**
(amber).

- **What goes on the air:** one system-information sequence of the P1/P2/P3
  byte stream, `0x1C` `X` `FE1;pSignum;v0.5.1` and a space (the version is
  this Signum's). The protocol defines such sequences for exactly this: a
  receiver skips one it does not know. The reference unit skips it silently:
  it shows nothing, gives nothing to its host program and changes nothing in
  the link. It is plain ASCII, carries no message and hides nothing: any
  monitor that decodes the link can read it, and this page documents it.
- **When:** once per link, P2 and P3 only, never on P1 (other P1 equipment
  may print it). Signum sends it only while it holds the sending direction
  anyway: as the caller at once, otherwise at its first turn, or just before
  its first text. So it never causes a changeover or a break-in and never
  delays a disconnect you ask for while receiving. It costs about 22
  characters per link.
- **With encryption on,** the encryption's capability record does the same
  job ([Encryption](encryption.md#how-it-works-briefly)), and no separate
  marker is sent.
- **On by default** (the owner's decision): the reference unit has no such
  marker, so this is a deliberate difference from it. **Turn it off** with
  `PEERmark 0` (console, `/shell`, telnet), `--peer-marker off` or
  `peer-marker = off` in the [settings file](options.md#the-settings-file),
  or the GUI's **Configure » Peer marker**. It takes effect at the next
  link. Off, Signum sends nothing extra; it still shows **Signum** when the
  other station identifies itself (its own marker, or an encrypted link),
  and never shows **Other**.
- **"Other" is an inference, not a proof:** with the marker on, a Signum
  sends it before its own text, so when the other station has sent 64
  characters with no marker, it is not a Signum with its marker on. That is
  most likely the reference unit or another P1/P2/P3 modem, but an older
  Signum (before the marker existed) or a Signum with its marker off looks
  the same. If a marker arrives later after all, the lamp turns to Signum.
  Until 64 characters have come both lamps stay dark, so a link where the
  other station sends nothing stays unknown.
- **Not tested:** other manufacturers' modems whose firmware is not
  published. The protocol's rule says they skip the sequence too. If a
  station ever shows text like `FE1;pSignum` after a link with you, turn
  the marker off.

## Telnet / raw TCP (port 3000)

```
telnet 127.0.0.1 3000
nc 127.0.0.1 3000
```

Each TCP client gets its own attachment to the command interpreter, exactly
as the pty: terminal mode and `JHOST1`/`JHOST4` host mode.

| Option | Effect |
|---|---|
| `--telnet PORT` | listen on PORT (default 3000); `0` turns it off |
| `--telnet-bind ADDR` | the address (default `127.0.0.1`; `0.0.0.0` for every interface) |
| `--telnet-auth PASS` | a `Password:` prompt before the interpreter attaches (3 tries) |

- If the default port 3000 is taken, Signum says so and runs without
  telnet. A port you give with `--telnet` that cannot be opened stops it.
- A plain socket gets exactly the bytes a serial port would. A real telnet
  client (one that negotiates) gets its typed characters echoed by Signum,
  since the interpreter itself does not echo.
- Host mode is binary-clean: from `JHOST1`/`JHOST4` until `JHOST0` the
  connection carries raw frames with no telnet processing either way. Type
  the password (if any) before entering host mode.

## The VARA-style interface (ports 8300 and 8301)

Programs written for the VARA HF modem can drive Signum: Pat's `varahf`
transport, Winlink Express's VARA HF sessions, and other programs that speak
VARA's TCP protocol. Signum offers VARA's two ports: commands on **8300**
(CR-terminated text lines) and the link's data on **8301** (raw bytes).

**What it is and what it is not.** This is VARA's *host interface*, not
VARA's radio protocol. Over the air nothing changes: Signum still makes
P1, P2 and P3 links, so the station at the other end must be a P1/P2/P3
station (a gateway listed for those modes, another Signum, or a hardware
modem). A VARA gateway or a VarAC user running VARA will not hear you. What
the interface gives you is a second way for programs to use Signum, and one
new ability: a VARA client can **answer calls**. Pat's `pactor` driver
cannot listen, but its `varahf` driver can, so Pat can now be a
peer-to-peer listener on these modes.

### Pat

In Pat's `config.json`:

```json
"varahf": {"addr": "127.0.0.1:8300", "bandwidth": 2300, "rig": "", "ptt_ctrl": false}
```

then `pat connect varahf:///CALL` (a gateway) or
`pat connect 'varahf:///CALL?p2p=true'` (a peer). To answer calls:
`pat --listen varahf http` (or add `"varahf"` to `"listen"` in the config).

- Leave `"rig"` empty and `"ptt_ctrl": false`. **Signum keys the radio
  itself**; Pat keying it as well, through Hamlib, would be too slow for
  these modes' turnaround and would hold the transmitter on into the other
  station's answer. A rig in Pat for frequency control alone is fine, as
  long as `ptt_ctrl` stays false.
- `"bandwidth": 500` limits the links to P2 (500 Hz). 2300 and 2750
  allow P3 when the station's own `MYLevel` allows it.
- Pat's `pactor` transport (the pty) still works as before. Use one or the
  other, not both at once: they drive the same modem.

### Winlink Express and other programs

Point the program's VARA HF TNC settings at the computer running Signum,
port 8300 (data port 8301). Signum runs on Linux. A Windows program on
another computer reaches it over the network: start Signum with
`--vara-bind 0.0.0.0` (see [Security](#logins-and-security) below), or
better, use an SSH tunnel. Programs other than Pat are not tested yet.
VARA-only extras (VarAC's CQ frames, VARA's encryption) have no counterpart
here and are refused with `WRONG`.

### What a VARA client changes, and what it gets back

While a VARA program is connected to the command port, Signum behaves as
VARA does. **Everything is put back when it disconnects** (after any link
has ended):

| While a VARA client is connected | Why |
|---|---|
| calls are answered only after `LISTEN ON` | VARA's default is `LISTEN OFF` |
| automatic changeover on (`PDuplex 1`) | a VARA program never hands over itself; VARA changes direction by itself |
| no connect text (`CMsg 0`) | the host program speaks first, as on VARA |
| `MYCALL` sets the station's call | the first call given; calls 2-5 are accepted but not answered to |
| `BW500` limits links to P2 | VARA's narrow mode; `BW2300`/`BW2750` allow P3 again |

If the command connection drops during a link, Signum ends the link
(orderly; a call still being placed is aborted). A new connection to a port
replaces the old one, so a program restarted after a crash gets in straight
away.

**Commands Signum takes:** `MYCALL`, `LISTEN ON|OFF`, `CONNECT src dst`,
`DISCONNECT` (after everything sent has been acknowledged), `ABORT`
(at once), `BW500|BW2300|BW2750`, `CHAT ON|OFF` (`ON` includes `LISTEN ON`
and turns on `SN` reports), and `VERSION` (answers `VERSION Signum x.y.z`).
`COMPRESSION`, `PUBLIC`, `CWID`, `WINLINK SESSION` and `P2P SESSION` are
answered `OK` and change nothing: compression is the protocol's own, and
the call timing is fixed by these modes. Anything else gets `WRONG`.

**What Signum sends:**

| Message | When |
|---|---|
| `OK`, `WRONG` | the answer to each command |
| `CONNECTED src dst bw` | a link is up; `bw` is 2300 for a P3 link, 500 for P1 and P2 |
| `DISCONNECTED` | a link ended, a call was not answered, or nothing was connected when `DISCONNECT` came |
| `PENDING`, `CANCELPENDING` | a call to us is being answered, and the answer failed |
| `BUFFER n` | bytes given to the link and not yet acknowledged by the other station (on every change, at most 10 times a second; 0 always at once) |
| `BUSY ON`, `BUSY OFF` | the channel, from the busy detector (the GUI's [Free / Busy lamp](gui.md#the-front-panel)), while no link is up. Pat waits for `BUSY OFF` before it calls |
| `SN x` | the received signal-to-noise ratio with each block of data, only with `CHAT ON` |
| `IAMALIVE` | every 60 s |
| `PTT ON`, `PTT OFF` | only with `--vara-ptt on`: for a program that shows it; never let it key the radio |

### Options

| Option | Effect |
|---|---|
| `--vara PORT` | commands on PORT, data on PORT + 1 (default 8300); `0` turns it off |
| `--vara-bind ADDR` | the address (default `127.0.0.1`; `0.0.0.0` for every interface) |
| `--vara-ptt on\|off` | send `PTT ON`/`PTT OFF` (default off) |

- If the default port is taken (VARA itself running under Wine, say),
  Signum says so and runs without the interface. A port you give with
  `--vara` that cannot be opened stops it.
- The same options are in the [settings file](options.md#the-settings-file)
  (`vara = 8300`, ...) and on the GUI's **Configure** tab.
- `signum-loopback-default` gives station A ports 8300/8301 and station B
  8302/8303, so two VARA programs on one computer can call each other
  without a radio.

## The ARDOP interface (ports 8515 and 8516)

Programs written for an [ARDOP](https://github.com/pflarue/ardop) TNC can
drive Signum too: Pat's `ardop` transport and anything that speaks an ARDOP
TNC's host protocol. ARDOP is an **open** connected-mode ARQ host protocol,
so this is the open counterpart of the VARA-style interface above. Signum
offers an ARDOP TNC's two ports: a command channel on **8515**
(CR-terminated ASCII) and the link's data on **8516** (framed).

(This section is Signum as the ARDOP *server*. The opposite direction, Signum as a *client* of a real ARDOP modem
(ardopcf) for file sync, mail and bundles, is `--ardop-modem`: [Transports](transports.md#ardop-ardopcf).)

**What it is and what it is not.** This is ARDOP's *host interface*, not
ARDOP's radio protocol. Over the air nothing changes: Signum still makes
P1, P2 and P3 links, so the station at the other end must be a P1/P2/P3
station (a gateway listed for those modes, another Signum, or a hardware
modem). A real ARDOP TNC on the air will not hear you, and Signum will not
hear it. What the interface gives you is one more way for programs to use
Signum — an open one — and, as with the VARA-style interface, an ARDOP
client can **answer calls**, so Pat can be a peer-to-peer listener on these
modes.

### Pat

In Pat's `config.json`:

```json
"ardop": {"addr": "localhost:8515", "arq_bandwidth": {"Max": 2000}, "rig": "", "ptt_ctrl": false, "cwid_enabled": false}
```

then `pat connect ardop:///CALL` (a gateway) or
`pat connect 'ardop:///CALL?p2p=true'` (a peer). To answer calls:
`pat --listen ardop http` (or add `"ardop"` to `"listen"` in the config).

- Leave `"rig"` empty and `"ptt_ctrl": false`. **Signum keys the radio
  itself**; Pat keying it as well, through Hamlib, would be too slow for
  these modes' turnaround and would hold the transmitter on into the other
  station's answer. A rig in Pat for frequency control alone is fine, as
  long as `ptt_ctrl` stays false.
- `"arq_bandwidth": {"Max": 500}` limits the links to P2 (500 Hz). `1000`
  and `2000` allow P3 when the station's own `MYLevel` allows it. ARDOP's
  bandwidths are 200, 500, 1000 and 2000 Hz; Signum treats `Max` and
  `Forced` the same — a cap, never widening a narrow link.
- Pat's `pactor` transport (the pty) and the `varahf` transport still work
  as before. Use one at a time: they all drive the same modem.

### What an ARDOP client changes, and what it gets back

While an ARDOP program is connected to the command port, Signum behaves as
a host-driven ARQ TNC. **Everything is put back when it disconnects** (after
any link has ended):

| While an ARDOP client is connected | Why |
|---|---|
| calls are answered only after `LISTEN TRUE` | an ARDOP host turns listening on itself |
| automatic changeover on (`PDuplex 1`) | an ARDOP host never hands over itself; ARDOP changes direction by itself |
| no connect text (`CMsg 0`) | the host program speaks first |
| `MYCALL` sets the station's call | |
| `ARQBW` ≤ 500 limits links to P2 | `1000MAX`/`2000MAX` allow P3 again |

If the command connection drops during a link, Signum ends the link
(orderly; a call still being placed is aborted). A new connection to a port
replaces the old one, so a program restarted after a crash gets in straight
away.

**Commands Signum takes** (case-insensitive; a *set* is echoed back as
`CMD now VALUE`, a *query* as `CMD VALUE`, and an error as `FAULT <text>` —
there is no generic `OK`): `MYCALL`, `GRIDSQUARE`, `MYAUX`, `ARQBW`
(`200|500|1000|2000` `MAX|FORCED`), `ARQTIMEOUT`, `PROTOCOLMODE ARQ|FEC`,
`LISTEN TRUE|FALSE`, `ARQCALL <target> <repeat>`, `DISCONNECT`, `ABORT`,
`PURGEBUFFER`, `BUFFER`, `STATE`, `INITIALIZE`, `SENDID`, and `VERSION`.
`AUTOBREAK`, `CODEC`, `FSKONLY`, `CWID`, `DRIVELEVEL`, `FECMODE` and
`FECREPEATS` are accepted and change nothing (the call timing and
compression are the protocol's own). Anything else gets `FAULT`.

**What Signum sends:**

| Message | When |
|---|---|
| `CMD now VALUE` / `CMD VALUE` | the echo to a set / a query |
| `FAULT <text>` | a command could not be done |
| `NEWSTATE <state>` | the protocol state changed: `IDLE` (ready), `ISS` (sending), `IRS` (receiving), `DISC` (disconnected) |
| `CONNECTED <call> <bw>` | a link is up; `bw` is the agreed 2000 for a P3 link, 500 for P1 and P2 |
| `DISCONNECTED` | a link ended, a call was not answered, or nothing was connected when `DISCONNECT` came |
| `TARGET <call>`, `PENDING`, `CANCELPENDING` | a call to us is being decoded and answered, and the answer failed |
| `STATUS <text>` | a human-readable note (e.g. `STATUS CONNECT TO CALL FAILED!`) |
| `BUFFER <n>` | bytes given to the link and not yet acknowledged by the other station (on every change, 0 always at once) — Pat waits for `BUFFER 0` to finish sending |
| `BUSY TRUE`, `BUSY FALSE` | the channel, from the busy detector, while no link is up |
| `PTT TRUE`, `PTT FALSE` | only with `--ardop-ptt on`: for a program that shows it; never let it key the radio |

The **data channel** (port + 1) carries the link's bytes: a host writes
`[2-byte length][data]` to send, and Signum delivers received data as
`[2-byte length]["ARQ"][data]`, as an ARDOP TNC does.

### Options

| Option | Effect |
|---|---|
| `--ardop PORT` | commands on PORT, data on PORT + 1 (default 8515); `0` turns it off |
| `--ardop-bind ADDR` | the address (default `127.0.0.1`; `0.0.0.0` for every interface) |
| `--ardop-ptt on\|off` | send `PTT TRUE`/`PTT FALSE` (default off) |

- If the default port is taken, Signum says so and runs without the
  interface. A port you give with `--ardop` that cannot be opened stops it.
- The same options are in the [settings file](options.md#the-settings-file)
  (`ardop = 8515`, ...) and on the GUI's **Configure** tab.
- The ARDOP and VARA-style interfaces can both be on at once (different
  ports); a program uses whichever it is written for.

## The metrics endpoint (Prometheus): `--metrics [ADDR:]PORT`

`--metrics PORT` turns on a small **read-only** HTTP endpoint that answers
`GET /metrics` with the [Prometheus](https://prometheus.io/) text format, so
a monitoring system — [LibreNMS](monitoring.md), Prometheus, or a plain
`curl` — can watch the modem. It is **off by default**. Unlike the GUI and
the host interfaces, it cannot key the radio or change a setting, so it is
safe to bind to the LAN: `--metrics 0.0.0.0:9839` (or an address,
`--metrics 10.1.1.5:9839`); a bare `--metrics 9839` binds `127.0.0.1`.
The option is also in the [settings file](options.md#the-settings-file)
(`metrics = 0.0.0.0:9839`) and on the GUI's **Configure** tab.

What it exposes (each with `# HELP`/`# TYPE`):

| Metric | What |
|---|---|
| `signum_up` | `1` while the modem is running |
| `signum_info{version,mycall}` | build and station identity |
| `signum_link_state` | 0 standby, 1 calling, 2 connected |
| `signum_link_connected`, `signum_link_caller` | a link is up; we placed the call |
| `signum_link_plevel` | speed level 1-3 while connected |
| `signum_transmitting`, `signum_channel_busy` | the transmitter is keyed; the channel is busy |
| `signum_link_snr_db` | received SNR on the link (only while it is valid) |
| `signum_tx_pending_bytes` | bytes given to the link, not yet acknowledged |
| `signum_rx_bytes_total`, `signum_tx_bytes_total` | cumulative throughput, across links (counters) |
| `signum_links_total` | links established since start (counter) |
| `signum_cpu_health_state` | 0 ok, 1 busy, 2 starved |
| `signum_cpu_events_total{kind}` | audio/decoder load events — the "xruns" — by kind (counter) |
| `signum_stuck_key_total` | times the radio was found still keyed after an unkey (with `--ptt rig:`) |
| `signum_sound_card_ppm_off` | the sound-card clock error being warned about (0 when within range) |
| `signum_realtime_priority`, `signum_clock_pinned` | real-time priority is on; the CPU clock is held up |
| `signum_metrics_scrapes_total` | scrapes served (counter) |

A scrape is cheap and does not touch the audio loop's timing. See
[Monitoring with LibreNMS](monitoring.md) for a ready-made application.

## MQTT telemetry: `--mqtt HOST[:PORT]`

`--mqtt HOST` makes Signum publish its state to an [MQTT](https://mqtt.org/) broker (Mosquitto, Home Assistant,
Node-RED, ...), the same things the GUI and the [metrics endpoint](#the-metrics-endpoint-prometheus---metrics-addrport)
show. **Off by default**; the port is 1883. It is **publish-only**: Signum never subscribes to a topic that could
carry a command, so nothing received over MQTT can change a setting or key the transmitter. (The one thing it
reads from the broker, for two seconds after connecting, is its own `status` topic, to notice a duplicate; see
"Two stations on one broker".) MQTT 3.1.1, QoS 0, plain TCP: **no TLS** in this version, so use a broker on the
LAN or `localhost` (a TLS-terminating proxy or a broker bridge works if you need more). Also in the
[settings file](options.md#the-settings-file) (`mqtt = broker.lan`) and on the GUI's **Configure** tab.

| Option | What |
|---|---|
| `--mqtt HOST[:PORT]` | the broker; `[::1]:1883` for an IPv6 address |
| `--mqtt-id NAME` | this station's name on the broker (default the call sign, lowercased, SSID kept: `n0gq-1`) |
| `--mqtt-topic PREFIX` | the whole topic prefix (default `signum/<id>`) |
| `--mqtt-user U`, `--mqtt-pass P` | a broker login, if it needs one |
| `--mqtt-pass-file F` | the password from the first non-`#` line of a file, so it is not on the command line (a warning if others can read the file) |

Topics under `PREFIX` (R = retained):

| Topic | What |
|---|---|
| `PREFIX/status` (R) | JSON `{"state":"online"\|"offline","id","call","host","instance","pid","since"}`. The broker publishes the `offline` form as the Last Will if Signum dies (`kill -9`, power cut, network gone) |
| `PREFIX/state` (R) | JSON: `state` (`standby`/`calling`/`connected`), `peer`, `plevel`, `snr_db`, `ptt`, `freq_khz` (when the rig is read), `channel_busy`, `cpu` (`ok`/`busy`/`starved`) and the GUI's `link` object (speed level, queue, byte counters, why the last link ended). On every change (at most once a second) and at least every 30 s |
| `PREFIX/event` | JSON, one message per link event, not retained: the events `--on-event` runs a command for (`connected`, `disconnected`, `incoming`, `stuck-key`, `cpu-starved`, `sounding`, `sync-held`, `bundle`) with `args`, plus `mqtt-collision` (below) |
| `PREFIX/stats` (R) | JSON, every 30 s: `rx_bytes_total`, `tx_bytes_total`, `links_total`, `uptime_s`, `cpu_events` (the "xruns", counted by kind), `stuck_keys`, `mqtt_dropped`, `mqtt_connects` |

```
$ mosquitto_sub -h broker.lan -t 'signum/#' -v
signum/n0gq-1/status {"state":"online","id":"n0gq-1","call":"N0GQ-1","host":"shack","instance":"38eb3faeadb826d5","pid":2931,"since":1797327999}
signum/n0gq-1/event {"id":"n0gq-1","call":"N0GQ-1","host":"shack","instance":"38eb3faeadb826d5","event":"connected","args":["N0BBB","3"],"peer":"N0BBB","plevel":3,"ts":1797328007}
signum/n0gq-1/state {"id":"n0gq-1","call":"N0GQ-1",...,"state":"connected","peer":"N0BBB","plevel":3,"snr_db":14.0,"ptt":false,...}
```

The connection runs in a thread of its own: the modem only drops messages on a queue (when the broker is away the
queue keeps the newest 256 and counts what it drops, `mqtt_dropped`), never waits for the network, and reconnects
with a backoff (1 s up to 30 s). On every (re)connect the retained `status`, `state` and `stats` are published
again at once.

### Two stations on one broker

Several Signum stations (even one call sign on two radios, or test instances on one computer) can share a broker
without their data mixing:

- **Name each station** with `--mqtt-id`: letters, digits, `-`, `_` and `.` only (no `/`, `+`, `#` or spaces; at most 64
  characters). The default is the call sign, so two stations with different calls need nothing. The topic prefix is
  `signum/<id>`; `--mqtt-topic` replaces the whole prefix.
- **Every payload says who sent it:** `id`, `call`, `host`, and `instance`, a random value new at every start, so
  even two runs misconfigured onto one topic can be told apart.
- **The MQTT client ID is unique per run** (`signum-<id>-<host>-<instance>`, cut to 23 bytes with a hash of the whole
  when longer), so two instances never knock each other off the broker.
- **A duplicate is reported.** Right after connecting, Signum subscribes read-only to its own `PREFIX/status` for two
  seconds. If a retained `online` from a different `instance` is there and that process looks alive (another host,
  or a pid that still exists), Signum logs `[mqtt] WARNING: another Signum is publishing as ...` and emits an
  `mqtt-collision` event (to `--on-event` and to `PREFIX/event`). It changes nothing else. A retained `offline`
  (a previous run's Last Will) or a dead pid on this host is not a collision.

```
signum --call N0GQ-1 --mqtt broker.lan --mqtt-id ic7300 ...      # publishes signum/ic7300/...
signum --call N0GQ-1 --mqtt broker.lan --mqtt-id ft817  ...      # publishes signum/ft817/...
mosquitto_sub -h broker.lan -t 'signum/+/state' -v               # both at once
```

## The WebSocket command shell: `ws://127.0.0.1:8770/shell`

A raw byte stream to the command interpreter over a WebSocket, exactly as a
program on the pty gets it: terminal mode and `JHOST1`/`JHOST4` host mode.

- Signum sends binary frames holding exactly the bytes a serial port would
  carry. Send binary frames (text frames are accepted too). Frame boundaries
  mean nothing; end command lines with CR.
- Closing the WebSocket is like unplugging a serial cable.

```python
import websocket                                   # pip install websocket-client
ws = websocket.create_connection("ws://127.0.0.1:8770/shell")
ws.send_binary(b"MYcall\r")
print(ws.recv())                                   # b'MYcall\r\nMycall: >N0CALL<\r\ncmd: ' (in one or more frames)
```

`ws-shell-example.py` (in `tui/` of the source tree, installed beside the
TUI) is a complete client: interactive, one-shot commands
(`-c "MYcall" -c "MYLevel 2"`), and a CRC host-mode demo (`--host`).

## The JSON WebSocket API: `ws://127.0.0.1:8770/`

The GUI and the TUI use this API; your own programs can too. Every frame is
one JSON object with a `"type"`: Signum pushes the front panel, received
text, link events, the log, Listen-mode text, the settings and the waterfall;
clients send commands, connect / disconnect, text, and settings changes.

```
→ {"type":"command","id":1,"line":"MYcall"}
← {"type":"result","id":1,"ok":true,"text":"Mycall: >N0AAA<\r\n"}
→ {"type":"connect","id":2,"call":"N0BBB"}
← {"type":"link","up":true,"call":"N0BBB"}
→ {"type":"send","id":3,"text":"HELLO\r"}
→ {"type":"disconnect","id":4}
```

The full protocol (every message and field) is in
[src/web/README.md](../../src/web/README.md) in the source tree.

| Option | Effect |
|---|---|
| `--ws [ADDR:]PORT` | where the GUI, the API and `/shell` listen (default `127.0.0.1:8770`; `0.0.0.0:8770` for every interface) |
| `--no-ws` | none of them |
| `--gui DIR` | serve the GUI from another directory |

## Logins and security

Signum is open by default, but only to programs on the same computer.
Anyone who can reach its ports can control it **and key your radio**.

| Option | Protects |
|---|---|
| `--web-auth USER:PASS` | the GUI pages (HTTP Basic login in the browser) |
| `--ws-auth USER:PASS` | the JSON API and `/shell` |
| `--web-auth-file F`, `--ws-auth-file F` | the same, read from the first line of file F that is not a `#` comment (Signum warns if others can read the file) |
| `--telnet-auth PASS` | the telnet port (a password prompt) |
| (none) | the VARA interface: VARA's protocol has no login, so keep it on `127.0.0.1` or behind an SSH tunnel |

- Listening on another address than 127.0.0.1 without both web logins makes
  Signum print a warning at start.
- There is no encryption (no TLS). Across a network you do not trust, use an
  SSH tunnel instead of opening the ports:
  `ssh -L 8770:127.0.0.1:8770 -L 3000:127.0.0.1:3000 radio-pi`
  (add `-L 8300:127.0.0.1:8300 -L 8301:127.0.0.1:8301` for the VARA interface).
- `--vara-bind` on another address than 127.0.0.1 makes Signum print a
  warning at start: anyone who can reach the port can key your radio.
- With `--ws-auth`, programs log in with an `Authorization: Basic` header,
  `?auth=BASE64(USER:PASS)` on the URL, or (JSON API only) an
  `{"type":"auth","user":...,"pass":...}` message first. The TUI takes
  `--auth USER:PASS`.

## Two Signums on one computer

Give each its own pty, WebSocket port, telnet port and VARA port, e.g.
`--pty /tmp/ttysignum1 --ws 127.0.0.1:8771 --telnet 3001 --vara 8302`. A WebSocket port
in use stops the second one. `signum-loopback-default` does this for you.
