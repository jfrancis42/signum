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

The sync protocol is the same on all of them (wire-compatible with `hf-sync`): a sync interrupted on one
transport resumes on any other.

## Which transport is used

The address book (below) lists the ways each station can be reached. When a sync is called, Signum ranks them:

- **score = throughput × reliability.** Throughput is the last measured rate with that station over that
  transport (bytes moved / seconds linked); before anything is measured, a prior: TCP 200 kB/s, AX.25 9600
  700 B/s, 1200 90 B/s, the radio link 150 B/s. Reliability is (calls that connected + 1) / (calls + 2)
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
```

The call is the station's call sign (an SSID-less base call matches the station). An `ax25` address is the
call-SSID its AGW client listens on; `@HOST:PORT` picks one of this station's `--agw` ports (otherwise the
first). The same table maps an incoming AX.25 call (`N0XYZ-7`) back to the station (`N0XYZ`), so its sync
folder is the same whichever transport it came by. It is read at start and on `transport_reload`.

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

Wire format, version 1: `type(1) length(2, big-endian) body`. `P` preamble (`SGNT`, version, mode, flags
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

## WebSocket API

Requests (answer `{"type":"transport","event":"reply","id":..,"ok":..,...}`):

| Request | What it does |
|---|---|
| `transport_state` | adapters (TCP listeners, trust, key fingerprint, links; each AGW port: connected, registered, links), the address book, the measurements |
| `transport_reload` | read the address book again |
| `transport_key` | this station's public key block and fingerprint |
| `transport_import` `{text, call?}` | store public key block(s) |
| `transport_verify` `{call, fingerprint}` | mark a stored key verified (the fingerprint must match) |
| `transport_bootstrap` `{call, minutes?}` | allow first contact with `call` (default 30 minutes) |

The `transport` stream (subscribe) posts `{"event":"state",...}` when anything above changes. `sync_state`
carries `via` (the transport of the running sync: `transport`, `detail`, `channel`, `rf`, `encrypted`,
`authenticated`, `signed`, `pq`, `sas`), `trying` (the transport being called) and `last_via`.

## Between stations that do not sync

The hub picks how to reach a peer; the [router](routing.md) picks which peer a [bundle](bundles.md) goes to next,
over every transport, from each sync session's contact history (transport, bytes, seconds, hour, normal end) and
the hub's statistics. An internet link carries only bulk bundles, and only where an RF path exists too.

## Not yet

Chat over transports other than the radio link; KISS with Signum's own AX.25; VARA.
