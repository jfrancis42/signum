# Signum front ends: web GUI, WebSocket API, command shell, TUI

One port (default `127.0.0.1:8770`) serves three things:

| URL | What |
|---|---|
| `http://HOST:PORT/` | the browser GUI (`www/index.html`; its tab icon is the front panel's lit green lamp: `www/favicon.svg`, PNG fallbacks `favicon-32.png` and `apple-touch-icon.png`) |
| `ws://HOST:PORT/` | the JSON WebSocket API (the GUI and the TUI use it) |
| `ws://HOST:PORT/shell` | the command shell: a raw byte stream to the command interpreter |

Code: `src/web/frontend.cpp` (the `frontend_*` hooks of `src/tnc_core.hpp`),
`src/web/ws_server.hpp` (the server: HTTP, the WebSocket upgrade, binary
frames and close), `www/index.html`, `tui/signum-tui`,
`tui/ws-shell-example.py`, `signum-start`.

## Running

```
signum-start --call N0CALL --alsa plughw:CARD=CODEC --ptt rts:/dev/ttyUSB0
```

starts the TNC and the terminal front panel, and prints the GUI's URL; the
TNC's own output goes to `~/.local/state/signum/tnc.log`. `--no-tui`
runs the TNC alone in the foreground. Every other option goes to
`signum`. The TUI on its own: `tui/signum-tui [ws://HOST:PORT/]`.

| Option | Meaning |
|---|---|
| (none) | on, `127.0.0.1:8770`: this machine only |
| `--ws [ADDR:]PORT` | another address or port (`0.0.0.0:8770`: every interface) |
| `--no-ws` | no GUI, no WebSocket |
| `--web-auth USER:PASS` | a login for the GUI pages (HTTP Basic) |
| `--ws-auth USER:PASS` | a login for the WebSocket API and `/shell` |
| `--web-auth-file F`, `--ws-auth-file F` | the same from a file (its first line that is not a `#` comment; a warning if others can read it) |
| `--gui DIR` | the directory served over HTTP (default: `www/` beside the binary's directory) |

**Security.** Open by default, but only on 127.0.0.1. On another address
anyone who can reach the port can control the TNC and key the radio, and the
TNC says so at start unless both logins are set. There is no TLS: across an
untrusted network use an SSH tunnel (`ssh -L 8770:127.0.0.1:8770 host`).
With `--ws-auth`, a client logs in with an `Authorization: Basic` header on
the upgrade request, `?auth=BASE64(USER:PASS)` on the URL, or (JSON API
only) an `auth` message first. `/shell` takes only the header or `?auth=`;
without them it writes one line and closes (code 1008).

## The command shell: `ws://HOST:PORT/shell`

A WebSocket client on `/shell` is attached to the TNC's command interpreter
exactly as a program on the pty is: its own interpreter state, terminal mode
with the `cmd:` prompt, `JHOST1`/`JHOST4` host mode (the CRC frames of the
classic host-mode interface, as Pat's driver sends them), `C CALL`, `D`, converse mode, received
text and link messages. It acts on the one modem the pty also uses.

- **TNC to client:** binary frames, the bytes exactly as the TNC would send
  them on its serial port.
- **Client to TNC:** binary frames, the bytes as typed or framed. Text frames
  are accepted too: their UTF-8 is mapped back to bytes (U+0000-U+00FF to one
  byte each), so plain ASCII commands can be sent either way.
- Frame boundaries mean nothing: a command may arrive in pieces, and one
  frame may hold several answers. End lines with CR.
- Closing the WebSocket detaches the client (as unplugging a serial cable).

```python
import websocket                                   # pip install websocket-client
ws = websocket.create_connection("ws://127.0.0.1:8770/shell")
ws.send_binary(b"MYcall\r")
print(ws.recv())                                   # b'MYcall\r\nMycall: >N0CALL<\r\ncmd: ' (in one or more frames)
```

`tui/ws-shell-example.py` is a complete client: interactive (`ws-shell-example.py
[URL]`: lines typed go out with CR, everything the TNC writes is printed),
one-shot commands (`-c "MYcall" -c "MYLevel 2"`), and a CRC host-mode demo
(`--host`: `JHOST4`, three `L` polls on channel 31 decoded, `JHOST0`), with
the frame encoder and decoder (CRC-16/X.25, low byte first, `AA` stuffed as
`AA 00`).

The web GUI's Terminal tab is the same kind of client, over the JSON API
(`term_open`, below).

## The JSON API: `ws://HOST:PORT/`

Every frame is one JSON object with a `"type"`;
requests may carry an `"id"`, echoed in the answer. Link text is 8-bit:
bytes 0x80-0xFF and control characters travel as `\u00XX` escapes (map code
points U+0000-U+00FF to one byte each; send text the same way).

### From the TNC

| type | fields | when |
|---|---|---|
| `hello` | `proto` (1), `server` (the version), `mycall`, `flavor` (the network flavor this station speaks, `alpha-1`), `compat` (`flavor`, `build_flavor`, `policy` `force-update`, and `formats`: each format's `cur` and `oldest` version; docs/md/compatibility.md), `streams`, `subscribed`, `requests`, `shell` (`"/shell"`), `crypto` (true when built with encryption: see Encryption below), `build` {`tier` (`unsigned` / `signing` / `encryption`: what the build can do), `signing` (records, bundles and soundings signed and checked on the air NOW: the switch, docs/md/signing.md "The switch"; at `hello` time, then `crypto.signing`), `can_sign` (the build can sign), `level` (the switch at `hello`: `off`, `signing`, `verify`, `on`, `otp`), `openssl` (the libcrypto version, "(statically linked)" in the release packages), `pqc` (post-quantum works with it), `unsigned` (a signing build's policy for unsigned objects: `accept` / `refuse`), `network` (false: the modem-only package, `./configure --disable-network`), `updates` (false: software updates turned off, every build)} (docs/md/signing.md), `modem_only`; or only `"auth": "required"` | on connect |
| `panel` | `panel`: the front panel: `text` (the TNC's display text), `leds` {name: off/green/red/yellow}: the reference unit's nine LEDs, all still sent although the GUI and TUI draw only Traffic/Error, Send/CHO and Connected/Mail (as Connect/Call); Send/CHO is green on a P1 link too while we send, `busy` (the channel busy detector: `busy` / `free` in standby, Listen mode too; `-` while a link is up or being set up. The reference unit's own indication is Traffic/Error green in standby with Listen off, and status 0xF7 on channel 254; green = free, red = busy is the intended lamp), `mode` {plevel 0-3 (P1/P2/P3), level (the TX level, kept for older front ends), levels, `tx` / `rx` (the speed level each way: this station's sending level, the other station's; P1: 1 = 100 Bd, 2 = 200 Bd; 0 none; P2 has one level, so its `tx` is the level last sent at or now expected), `tx_long` / `rx_long` (long packets that way; false in standby and on P1)}, `audio` (the receive audio level, standby too: {`state`: `low` (RMS under -60 dBFS) / `ok` / `high` (a peak above -3 dBFS) / `clip` (a sample at 32000 or more in the last 2 s) / `none` (not measured yet), `peak_dbfs` (the peak of the last 2 s), `rms_dbfs` (the RMS of the last second); full scale 32768 = 0 dBFS; samples while we transmit not counted; src/modem/signum/rx_meter.hpp, docs/md/gui.md "Receive audio level"}), `freq_khz` (the radio's frequency in kHz from the PTT's rig control, `--ptt rig:`: read every 2 s in standby, never during a call or a link, the last reading kept then; null with no rig control or no answer for 10 s), `tune_led` (0-14, 7 = no offset, -1 none), `freq_led` (`red` past 10 Hz), `bar`, `detail` {mycall, remote, role, state (standby/calling/connected), afc_hz, unsent, unacked, rx_bytes, tx_text, link_s, plevel, speed, ptt, `qrt` (true while a `D`/`disconnect` is in progress: the link or call not yet ended), `pk_ok` / `pk_err` / `pk_rep` (this link's packet checks on P2/P3: good, nothing decoded, a repeat), `quality` (% good among the last 16 checks; -1 none yet, and on P1), cs_*, margin_*, `snr_db` (the received S/N in dB in 3 kHz over the last 10 s of a link, -9 to 99: 99 when the gaps are digital silence; null when not measurable, and in standby; docs/md/gui.md "Received S/N"), `snr_src` (where the S/N reading comes from: `gaps` = the window's own gaps, `ref` = the held noise reference, used while we send; null with no reading), `snr_ref_s` (the age in seconds of the held noise reference; null when there is none; used up to 900 s) and `snr_ref_kind` (`idle` = measured idle in standby, `gaps` = in this link's gaps; null with none; docs/md/gui.md "Received S/N"), `far` (how the far end hears us: the meaning of the other station's last control signal while we send, a list of `ok`, `repeat`, `faster`, `slower`, `length` (switch long/short packets); empty while we receive, in standby, when no answer was heard or the last is older than two long cycles (P1: 1 s)), `rx_cpm` / `tx_cpm` (characters a minute received / sent and acknowledged, over the last 60 s of the link, from its start while shorter; 0 in standby)}, `cpu` (CPU health, information only: {`state`: `ok` / `busy` / `starved`, `level` 0-2, `reason` (what was late in the last minute, empty when ok), `applies` (list: the standing causes here: no real-time priority, a CPU clock that cannot be held up, a load average above the core count), `advice` (empty when ok), `counts` {underrun, stall, late, thin, backoff, sl1, tx_late: events in the last minute}}; sent whenever the state changes and, while not ok, when the reason changes (at most once a second); always `ok` without real-time audio (FIFO link); the same text is in the log as `[cpu] ...` lines and the `CPULoad` command; see docs/md/performance.md "CPU health"), `cpu_temp_c` (the CPU temperature in °C, from the system's thermal zone (the CPU package / SoC zone, else the first): a multi-core package sensor (the hottest core) sampled every 0.5 s and averaged over the last 10 s, a single SoC sensor (a Pi) as read; published every 2 s; null when not available; a new panel message when it changes by 0.1), `peer` (the Peer lamps, src/peer_id.hpp: {`lamp`: `signum` (the other station sent Signum's peer marker or encryption record on this link) / `other` (the marker on here, and 64 characters from the other station with no marker: an inference) / `off`, `version` (the other Signum's, from its record; empty otherwise), `marker` (1/0: the switch now, `PEERmark`), `link` (0 standby, 1 P1, 2 P2, 3 P3)}), `alc` (the ALC warning, src/alc_warn.hpp: {`state` `off` / `n/a` (no rigctld PTT, or the radio gives no ALC reading) / `ok` / `warn`, `max` (highest ALC of this link's bursts, 0-1), `bursts`, `over` (bursts at or above `limit`, 0.50), `on_link`, and for `warn` the `mode` (2/3), `level` and `gain` (TX gain, dB) it was given at}; not drawn on the front panel, the Status tab's Drive (ALC) card shows it), `t` | on every change (at most 20 a second), and after `hello` |
| `rx` | `text`: received link text; `backlog: true` on the first after `hello` (the last 4 KB) | as it arrives |
| `link` | `up`, `call`, `link` (the link's details, as `link_status` gives them: `role` caller/callee, `plevel`, and on the end `reason`, e.g. `QRT received`, `QRT acknowledged`, `timeout`) | link up / down |
| `link_logged` | `call` | stream `link`: a link ended (ask `links` again) |
| `log` | `t` (s), `text`: the modem's log | stream `log` (subscribe to it), and per `log_get` |
| `monitor` | `t`, `who`, `text` | listen mode: other stations' QSOs |
| `sounding` (on the `monitor` stream) | `t`, `frame`, `call`, `grid`, `channel`, `utc`, `snr_db`, `offset_hz`, `drift_hz_min`, `fading_hz`, `s4`, `esn0_db`, `iterations` | a decoded sounding (`SOUNDRx 1`; [soundings](../../docs/md/sounding.md)) |
| `config` | `station`: the TNC's settings {mycall, mylevel (1-4; 4 = P3 + GQTor), tone_lo, tone_hi, mode, listen, maxerr, txdelay, pska, fska, cpu_adaptive (1 adaptive, the default / 0 never: the `CPUadapt` command), p3_long_ceiling (read only: the highest level long packets are asked for as P3 receiver on this computer, 6 = all, 0 = none, as measured), tune_s, tune_hz, tune_db, tune_method (the tuning before a new call: seconds 0-10 with 0 = off, the default, the tone's length or the longest wait for the radio's own tune cycle; the tone's 300-2700 Hz and -30 to 0 dB; `"auto"` (default) / `"tone"` / `"radio"`: the radio's own tune through rigctld when possible, else the tone: the `TUnetone` command), maxup, maxdown, maxtry, maxsum, hostch (`PTChn`), tx_gain (dB on top of PSKAmpl, -40 to 20: `--tx-gain`, no command), max_key (the key-down watchdog, 1-600 s: `--max-key`, no command), pduplex (0 the default / 1: break-in on waiting text and changeover on an empty queue, every mode, the `PDuplex` command), pdtimer (2-30 s, default 12: `PDTimer`), peer_marker (1 the default / 0: the Signum peer marker on P2/P3 links, from the next link: `PEERmark`, `--peer-marker`), compress_plain (1 the default / 0: Signum's compression on a plain link between two Signums, from the next link; every build: `CRYPTO PLAINCOMPRESS`, `--plaintext-compression`), gqtor (0 the default / 1: GQTor on, the same switch as mylevel 4: `GQTor`), gqchat (`GQChat`), gqwindow (`GQWindow`), gqmax (`GQMax`), gqmin (1-6, default 3: `GQMIn`, `--gqtor-min`), gqcall (0 off, 1 known the default, 2 always, 3 only: `GQCall`, `--gqtor-call`), alc_warn (1 the default / 0: warn when the radio's ALC acts while we send P2/P3: `ALCwarn`, `--alc-warn`), cmsg (`CMsg`), status (`STatus`), escchr, qrtchr, bkchr, chochr (the converse-mode keys), urep (the unproto repetitions, 1-5: `U *n`), alsa, ptt, pty (read only: this run's)} | after `hello`, on `config_get`, and within a second of any change from anywhere (pty, shell, GUI) |
| `startup` | `startup`: the settings file ({`file` (its path; "" with `--no-config`), `read` (it was read at this start), `values` {option: value, as the file holds them now}, `running` {option: value, what this run was started with, from the file and the command line}, `options` [every option the file takes]}; logins as `USER:***`, `***`) | after `hello`, per `startup_get`, and after every `startup_set` (stream `config`) |
| `term` | `data`: output for the web terminal | after `term_open` |
| `result` | `id`, `ok` (false on an `ERROR` answer), `text` (the answer as the terminal shows it, no prompt) | per request |
| `error` | `id`, `error` | a request not understood, or not logged in |
| `pong` | `id` | per `ping` |
| `waterfall_info` | `id`, `on`, `rate`, `bin_hz` (9.375), `bins` (427), `db0` (-127.5), `db_step` (0.5) | per `waterfall` |
| `waterfall` | `t`, `tx` (true: the row is our own transmit audio, sent while we are keyed), `lo`, `hi`, `afc`, `row` (base64, one byte per bin from 0 Hz; level `db0 + byte * db_step` dBFS) | to clients that asked, `rate` rows a second |
| `rxaudio_info` | `id`, `on`, `codec` (`opus`), `rate` (48000), `channels` (1), `frame_ms` (20); `error` when no Opus encoder is available | per `rxaudio` (and once more when listening starts); the audio itself follows as binary frames, one Opus packet each |
| `chat` | `event` (`state`, `conversations`, `history` with `peer`), `data` | the native chat: after `chat_state`, `chat_list`, `chat_history`, and whenever it changes ([chat](../../docs/md/chat.md)) |
| `sync` | `event` (`state`, `folders`), `data` | file sync: after `sync_state`, `sync_list`, and whenever it changes ([sync](../../docs/md/sync.md)) |
| `sched` | `event`, `data` | the scheduler, the channel chart, the stations (see "Schedule" below) |
| `links` | `id`, `kept` (true), `links`: [{id, start, end (unix s), open, call, role, modem, plevel, level_max, level_last, rx_bytes, tx_bytes}] | per `links`: this run's links, newest first (not kept across runs) |
| `about` | `id`, `version`, `built` | per `about` |
| `link_status` | `id`, `link` (see the request) | per `link_status` |
| `ic7300` | `event`: `detect` (`radios`: [{serial, port, dev, alsa, card, answered, addr, baud (0 = not measured), how, needs_b0_exit, error, changes, users (other programs with the port open), warning (the warning's text), settings [[option, value]] (what the settings file would get), rows [{key, name, now, new, change}]}]), `step` (`stage`, `text`, `ok`: 1 good, 0 failed, -1 information), `done` (`op`, `ok`, `written`, `verified`, `failed`, `backup`, `error`, and after a set-up `settings` [[option, value, why not written or ""]]), `backups` (`dir`, `files` [{path, serial, items, rf_power (a backup of `ic7300_power`: its restore writes RF POWER too)}], newest first) | the IC-7300 set-up (src/radio/ic7300.hpp; docs/md/radio-ic7300.md "Zero-effort set-up"): `detect`, `step`, `done` on stream `config` to every client; `backups` per `ic7300_backups` |

### To the TNC

| type | fields | does |
|---|---|---|
| `command` | `line` | one terminal command line (`MYcall`, `MYLevel 2`, `MAXUp 5`, `TONES 4`); the answer in `result`. `JHOST` is refused (host mode belongs to a stream client: `/shell` or `term_open`) |
| `connect` | `call` | as `C CALL` |
| `disconnect` | | as `D` |
| `changeover` | `break_in_only` (optional) | the host's Ctrl-Y (host mode `%O`): break in while receiving, change over while sending; with `break_in_only` only a break-in (`%I`). `result` ok false: nothing to do now (no link) |
| `link_status` | | a `link_status` message: `link` {`state` standby/calling/connected, `call` (the last one in standby), `role`, `plevel`, `level` (the speed level), `unsent` (bytes not yet sent, with those the encryption layer holds), `unacked`, `held` (bytes the encryption layer holds), `rx_bytes`, `tx_bytes` (this link), `link_s`, `reason` (why the last link ended; empty while one is up)} |
| `abort` | | as `DD` |
| `send` | `text` | text for the link (CR = new line) |
| `config_get`, `profiles` | | a `config` message |
| `config_set` | `station`: {key: value, ...}, keys from `config.station` | each applied as its terminal command; the answers in `result` |
| `startup_get` | | a `startup` message |
| `startup_set` | `options`: {option: value, or null / "" to remove it} | writes those options to the settings file (src/start_config.hpp: checked as the command line would take them; other lines kept; 0600); `result` is ok, or names what was refused (nothing of a refused option is written). They apply at the next start |
| `term_open` | | a stream client of the interpreter for this connection (as `/shell`, carried in `term` messages) |
| `term` | `data` | bytes typed into it |
| `term_close` | | detaches it (closing the connection does too) |
| `subscribe` | `streams`: any of `panel`, `rx`, `link`, `log`, `event`, `config`, `monitor`, `chat`, `sync`, `sched` (and `crypto` in a build with encryption) | replaces this client's subscriptions (default: `panel`, `rx`, `link`, `event`, `config`, `monitor`, and `crypto` with encryption: **not** `chat`, `sync` or `sched`. `chat_state`/`chat_list`/`chat_history`, `sync_state`/`sync_list` and the `sched_*` requests answer the asker directly, but every other answer that is a `sync` event (bundles, messages, forms, nodes, gateways, routing, post offices, `sync_call`'s progress), each chat change, and the scheduler's changes (and `position_set`'s new `stations`) come only on the `sync`, `chat` and `sched` streams: a client that uses them must subscribe to them. The GUI subscribes to all) |
| `get` | | the current `panel` at once |
| `log_get` | | the log kept so far (the last 500 lines), as `log` messages |
| `links` | `limit` (default 50) | the `links` message |
| `waterfall` | `on` (default true), `rate` (1-40 rows/s, default 10) | starts or stops the receive waterfall for this client |
| `rxaudio` | `on` (default true) | starts or stops the received audio (Opus, 48 kHz mono, 20 ms packets in binary frames) for this client |
| `chat_state`, `chat_list`, `chat_history` (`peer`, `limit` 500), `chat_send` (`peer`, `text`), `chat_call` (`peer`), `chat_listen` (`on`), `chat_hangup` | | the native chat (the Chat tab; [chat](../../docs/md/chat.md)). `chat_call` goes the way a sync would (the address book, the measurements, `--use-modem`): another transport or Signum's radio link. The `state` event's `via` is the link the chat runs on (the same object as the sync's `via`: `transport`, `detail`, `channel`, ...; null while none) and `last_via` the last one; `link` is that link's state (0 standby, 1 calling, 2 connected) |
| `sync_state`, `sync_list`, `sync_call` (`peer`, `transport` to pin one for tests), `sync_listen` (`on`), `sync_stop` | | file sync (the Sync tab; [sync](../../docs/md/sync.md)); `sync_state` carries `via`, `trying`, `last_via` |
| `dest_select` (`peer`, `tab`), `dest_manual` (`peer`, `modem`, `khz`, `mode`, `tab`; or `peer`, `clear: true`), `dest_state` | `dest`, `transport` | the station picked in the Chat or Sync tab: the modem and frequency from its map entry, or the operator's own (see "Destination: modem and frequency" below) |
| `bundle_list`, `bundle_send` (`dst`, `text`, `class`, `ttl` (seconds; -1 or `"never"`: never), `expire` (`"2d"`, `"2026-12-31T18:00Z"`, `"never"`: wins over `ttl`; [expiry](../../docs/md/bundles.md#expiry)), `internet_ok`), `bundle_route` (`dst`, `hop`: a static route, wins over the router), `bundle_labels` (`labels`), `bundle_process` | | bundles: messages and files to stations beyond the ones synced with (the Sync tab's Messages and outbox; [bundles](../../docs/md/bundles.md)); answers and status changes as `sync` events `bundles`, `bundle_result`, `bundle` (with `route`, `eta`, `hop_eta`, `internet`, `created`, `expires`, `never` (true when it never expires), `sig`: verified, unsigned, unknown, bad, or at the source the receipt's verified / unverified; `key`: the record's key, the id or, for a second copy of the same bundle here, `<id>.<n>`; a destination set ([bundles](../../docs/md/bundles.md#one-bundle-for-many-destinations)) adds `dsts` (the whole set), `carry` (this copy's share), `split` ("split here: 2 via A, 3 via B" or "staged at HB1, HB2 (mobile destination X)"), `mstat` {member: {`s`: delivered, failed, expired, staged, held; `d`: the sentence}} (at the source); a staged copy adds `stage_at`, `stage_set` ([routing](../../docs/md/routing.md#portable-and-mobile-destinations)); `dst` is then "A, B and 3 more"; statuses `staged` (source: waiting at the staging stations) and `withdrawn` (a staging station: the destination took another copy)), `bundle_message` (`sig`). Config (`bundle_list` `config`) carries `stage_kb` (default 32: the largest bundle staged for a portable or mobile station; 0 never) |
| `form_list`, `form_get` (`name`, `version`), `form_save` (`text`), `form_delete` (`name`, `version`), `form_send` (`name`, `version`, `dst`), `form_fill` (`name`, `version`, `answers` by field id, `dst`, `class`), `form_results` (`form`, `fields`, `since`, `latest`, `tag`), `form_csv` (`form`), `form_update` (`url`, `force`, `local`), `form_update_status`, `form_winlink` (`fill`, or `name`, `version`, `answers`), `form_wl_view` (`xml`, `tag`) | | forms: definitions sent once, compact reports back (the Forms tab, and form results on the Soundings map; [forms](../../docs/md/forms.md)); answers as `sync` events `forms`, `form_def`, `form_results`, `form_csv`, `form_result` (`ok`, `error`, `id`, `bytes`); Winlink Standard Forms ([forms](../../docs/md/forms.md#winlink-standard-forms)): `form_update` (Update Forms' status: `state`, `installed`, `latest`, `last_update`, counts `full`/`approximate`/`failed`, `problems`, `error`; at the start and when it ends, then `forms`), `form_winlink` (`subject`, `body`, `xml_name`, `xml`, `extra`: the Winlink message for a report), `form_wl_view` (an `RMS_Express_Form` XML read back: `form`, `fields` with labels and values, `answers`); a `form_fill` to an internet address goes as mail (Winlink's text and XML for an adapted form); what arrives as `form` (`event`: definition, definition_sent, definition_refused, definition_conflict, fill, fill_sent, fill_refused, needs_form, request; `src`, `form`, `version`, `detail`, `fill`) |
| `spacewx_get`, `spacewx_subscribe` (`on`), `mail_send` (`to`, `cc`, `bcc`: lists; `subject`, `body`, `class`), `gateway_status` | | gateway services ([gateways](../../docs/md/gateways.md)): the newest space-weather bulletin and whether this station receives them (`sync` event `spacewx`, `event` current); mail to stations and the internet (`mail_result`: `ok`, `error`, `ids`); what this station offers as a gateway (`gateway`). What arrives by itself: `spacewx` (`event` published, received; `bulletin`), `mail` (`event` received, sent, spooled, refused, refused_in, inbound, bounced) |
| `updates_get`, `updates_fetch`, `updates_install`, `updates_publish` (`dir`) | | [software updates](../../docs/md/updates.md): answered by a `sync` event `updates` with `event` result (`op`, `ok`, `detail`, `state`). `state`: `mode`, `running`, `arch`, `format`, `training`, `test_root`, `root_installed`, `release` (the newest verified manifest, `newer`), `package` (this computer's: `state` not fetched\|fetching\|ready\|installing, `have`/`pieces`, `holders`, `airtime`), `installed`, `installing`, `held`. What arrives by itself: `updates` (`event` available, manifest, refused, published, fetching, progress, fetched, installing, installed, install_failed, install_refused). Nothing here changes the mode or the installer |
| `msg_list`, `msg_send` (`to`: a list or a comma-separated string of calls, `@labels`, internet addresses; `subject`, `text`, `class` 0/3/4/5, `expire` (when it expires: `"12h"`, `"2026-12-31T18:00Z"`, `"never"`; `""` or none: by class; [expiry](../../docs/md/bundles.md#expiry)), `attach` {`name`, `data`: base64, up to the 1 MB WebSocket message}, `in_reply_to`, `tag`), `msg_preview` (`to`, `size` in bytes, `class`, `attach`: bool, `subject`, `expire`, `tag`), `msg_read` (`ids` or `all`; `read`, default true), `msg_cancel` (`sid`), `msg_resend` (`sid`), `msg_delete` (`item`: a received item's id or a sent item's sid; the list entry only), `msg_attachment` (`item`: a received item's id, `n`: the attachment's index, a file item 0; answer: a `msg_attachment` event {`item`, `n`, `name`, `type`, `size`, `data` base64}, up to 3 MB), `msg_move` (`in`: received ids, `out`: sent sids, `to`: `""` back to Inbox/Sent, `archive` or `trash`), `msg_purge` (`in`, `out`: deleted for good, a received item's kept file under `inbox/` too), `msg_empty_trash` (answer `msg_result` with `purged`), `bundle_cancel` (`id`). Items carry `box` (`""`, `archive`, `trash`) and `moved`; the Trash empties itself after 30 days | | the Messages tab ([gui](../../docs/md/gui.md#messages-tab)): a sent item to several calls and anycast `@labels` goes as ONE `msg` bundle with the destination set (to one: a `msg` bundle; as mail, one per station, with a subject or an attachment), to a group `@label` as its own `msg` (+ a `file` bundle for the attachment), to internet addresses as mail through `@INTERNET`; the router picks every hop. Answers as `sync` events: `messages` (`me`, `net`, `directory` {`calls`, `labels` [{`name`, `group`}], `mail_gateways`, `gateway_here`}, `inbox` [{`id`, `kind` msg/mail/file, `src`, `from`, `to`, `cc`, `subject`, `text`, `file`, `sig`, `net`, `attachments`, `notes`, `t`, `got`, `prio`, `read`}], `sent` [{`sid`, `kind`, `to`, `subject`, `text`, `attach`, `attach_size`, `prio`, `expire` (as sent), `t`, `ids`, `recs`: the bundles' records (each with `created`, `expires`, `never`), `resent_as`, `net`}], `unread`), `msg_preview` (`tag`, `to` [{`to`, `kind`, `dst`, `hop`, `route`, `eta_s`, `why`, `airtime_s`, `rate`, `chunks`, `refused`, `expires_s` (its lifetime; -1 never), `expires` (UTC; 0 never), `never`, `late` (non-empty: "would arrive too late": the router expects it after it expires, so it would be dropped at once), `error`, `group`, `members`, `here`}]), `msg_result` (`ok`, `error`, `op`, `sid`, `ids`, `tag`), `msg_unread` (`unread`); `msg_in` (one new inbox item) by itself. Kept in the sync root's `.hf-sync/bundles/messages.json` |
| `po_status`, `po_set` (`offices`, `smarthost`, `fallback`, `fallback_h`, `offer` {`on`, `open`, `users`, `days`, `quota_mb`}), `po_mailboxes`, `po_collect` | | post offices ([postoffice](../../docs/md/postoffice.md)): the offices this station names and offers, its mailboxes, what waits for it; answers as `sync` events `po` (and `node_result`, `nodes` after `po_set`); `po_collect` (a sync with the office now) answers with a `result` |
| `route_table`, `route_partitions`, `route_explain` (`id`) | | the router ([routing](../../docs/md/routing.md)): per destination the next hop, expected delivery and class (`rf`, `internet_only`, `unreachable`); the RF-only graph's islands and the stations reachable only through the internet; why a bundle goes where it goes. Answers as `sync` events of the same names; `route` events when a destination becomes reachable, internet-only or unreachable |
| `node_list`, `node_kind` (`kind`: how this station is operated: `fixed,portable,mobile`, any of them, or `none`; nodes.md), `node_labels_set` (`labels`, `groups`, `services`, `grants`), `node_trust` (`call`), `node_grant` (`label`, `call`/`key`, `days`, `group`), `node_grant_add` (`grant`), `node_services` (`services`), `node_controlled` (`label`, `authorities`), `node_key` (`action` rotate/revoke, `why`, `confirm: true`), `node_watch` (`watch`: a list of lines as `--watch` takes them, `[]` = none: the declared watch plan; each node in `nodes` has `watch`, and `nodes` has this station's `watch` by source), `node_area` (`area`: a name or empty/`none`, `backbone`: bool: this station's area and whether it is a backbone node; `nodes` has `areas`: this station's area, the backbone nodes of its area, the area summaries held and the active list; each node has `area` and `backbone`; [areas](../../docs/md/routing.md#areas-and-the-backbone)); `nodes` also has `compat` (this station's network flavor and every format's version, as in `hello`) and `other_flavor` (the stations whose records were refused for their flavor: `call`, `flavor`, `mine`, `why`, `from`, `seq`, `t`; [compatibility](../../docs/md/compatibility.md)) | | signed node records and labels (the Soundings tab's Nodes; [nodes](../../docs/md/nodes.md)); answers as `sync` events `node_result` and `nodes`, changes as `node` (`event`: new, changed, renewed, expired, removed, refused, key_changed, rotated, revoked, trusted) |
| `sched_*`, `lqa_get`, `station_*`, `position_set`, `keys_*` | | the scheduler, the chart, the stations (see "Schedule" below; a schedule is named by `sched`, never `id`, which is the request's) |
| `training_state`, `training_set` (`action` enter\|leave, `name`, `speed`, `confirm` TRAINING\|REAL), `training_dark` (`on`), `training_link` (`peer`, `up`) | `training`, `result`, `transport` | [training mode](../../docs/md/training.md): the state (also sent after `hello`: `{"type":"training","training":{"on":..}}`), the Training switch (Signum restarts, exit status 75), the instructor's controls. In training, `ic7300_*`, `connect`, `chat_call`, `sched_on`, `sched_run` and a sync over the radio link are refused |
| `transport_state`, `transport_reload`, `transport_key`, `transport_import` (`text`), `transport_verify` (`call`, `fingerprint`), `transport_bootstrap` (`call`, `minutes`) | `transport` | the transports under sync ([transports](../../docs/md/transports.md)); replies are `{"type":"transport","event":"reply","id":..}`. LAN links ([LAN, WAN, VPN](../../docs/md/transports.md#signum-instances-over-a-lan-wan-or-vpn)): the TCP adapter's `listeners` each have `spec` (as given), `mode` (the wire: internet or rf-ip; a `lan` listener is internet with class lan), `address`, `port` (the one bound) and `class` (`auto`, `lan`, `internet`), and the adapter `default_port` and `serves` (with `lan`); `reach` has `lan` (the LAN addresses the record says) beside `direct`; each address book peer has `class` (lan, internet) and `given` (the kind as written); a link's `via` (Info) has `class`. In `node_list`, each node's `reach` has `lan`, and each link `mesh` (true for RF and LAN links) |
| `connect` over another transport | `rx`, `link` | `connect` (and `command` `C CALL`, `D`, `DD`) goes the way a chat or a sync would ([the keyboard link](../../docs/md/transports.md#the-keyboard-link-over-the-transports)): over another transport the reply is "calling CALL over the station's way to it", the terminal text comes on `rx` as usual, and `link` gains `via`; `send`, `disconnect` and `abort` act on that link while it is up |
| `transport_use_modem` (`modem` auto\|own\|vara\|ardop\|kiss\|agw\|scs\|tcp[:WHERE]) | `transport` | the modem every outgoing chat and sync link uses, at once, this run ([forcing a modem](../../docs/md/transports.md#forcing-a-modem---use-modem)); the settings file's `use-modem` is `startup_set`'s. The reply's text says when that modem is not set up; `transport_state` and `modem_panel` carry `use_modem`, `use_modem_why` |
| `link_end` (`hard` bool) | `chat`, `sync`, `link` | the **Disconnect** on the panel of another modem: ends whatever link an external modem or TCP carries (the keyboard link, the chat, the sync). Without `hard`, in order (each one's own end, then the modem's disconnect); with `hard: true`, at once. Refused ("no link is up on another modem") when there is none. Signum's own modem: `disconnect` / `abort` |
| `transport_modem_crypto` (`modem`, `action` status\|peers\|peer\|verify\|unverify\|replace\|mode, `call`, `fingerprint`, `verified`, `mode` off\|aes\|pqc, `ack` NOT-AMATEUR) | `transport` | a wrol-xara modem's own encryption, in every build ([transports](../../docs/md/transports.md#wrol-xara-the-modems-own-encryption)): relayed to the modem. Turning it on needs `"ack":"NOT-AMATEUR"` (illegal on the amateur bands). The modem's `crypto` object is in `transport_state` (each VARA-protocol adapter: `crypto`, `crypto_setting`, `require_crypto`), and the sync's `via` has `modem_crypto`, `crypto_state`, `encrypted`, `verified`, `sas`, `peer_key`. Every `via` (sync and chat) also has `protection` (`payload`, `payload-verify`, `native`, `link`, `link-verify`, `link-otp`, `internet`, `rf-ip`, `none`: which kind protects the link, [Over every modem](../../docs/md/encryption.md#over-every-modem-native-or-payload)) and `protection_text` (the same in words); on a Signum payload link `crypto_state` is `handshake`, `secure` or `failed` |
| `auth` | `user`, `pass` | logs in (`--ws-auth`) |
| `ping` | | `pong` |
| `about` | | the `about` message |
| `ic7300_detect` | `profile` (optional: `external`) | finds every IC-7300 and reads its settings (no change): `ic7300` `detect`, then `done`. With `profile: "external"` the rows' `new` and `changes` are those of the external-modem set-up (and `settings` is empty); the same `profile` goes with `ic7300_backup` and `ic7300_setup`, and `done` and each radio carry `profile` (`signum`/`external`). Like every `ic7300_*` operation: refused while a link is up or the station is transmitting (opening the radio's port clears RTS/DTR, which our PTT shares) or while another one runs; the station's PTT is held unkeyed until `done` |
| `ic7300_backup` | `serial` | saves that radio's settings to a backup file (no change) |
| `ic7300_setup` | `serial`, `understood` (must be `true`), `allow_b0_exit` (optional), `profile` (optional: `external`) | the set-up: backup, writes, each read back, then the settings file (`alsa`, `ptt`, ...; **not** with `profile: "external"`, the set-up for a hardware modem on the radio's ACC socket: DATA MOD ACC, USB SEND and USB Keying OFF, Signum's settings file untouched); `step` messages, then `done`. Refused without `understood: true` |
| `ic7300_restore` | `file`, `understood` (must be `true`) | writes a backup file back to its radio (found by the serial number in the file) |
| `ic7300_backups` | | the `ic7300` `backups` message |
| `ic7300_power` | `watts` (1-100, the wanted P2/P3 peak), `serial` (optional with one radio) | The drive and RF POWER for that peak: the model's TX gain for that peak, chosen so that the ALC stays at rest on a hot radio too (20 W: -7 dB, 25 W: -7.5 dB), USB MOD Level 255 (written when it differs), RF POWER just above the peaks, using the live PSKAmpl (src/radio/ic7300_power.hpp; the model, never transmits; not during a link): `step` messages, then `done` with `op` `power`, `ok`, `lines` (the report), `before`, `after` (RF POWER /255), `backup`, `error`, and when OK `tx_gain_before`, `tx_gain` (the TX gain it chose, applied at once) and `tx_gain_saved` ("" or why the settings file was not written) |

```
→ {"type":"command","id":1,"line":"MYcall"}
← {"type":"result","id":1,"ok":true,"text":"Mycall: >N0AAA<\r\n"}
→ {"type":"connect","id":2,"call":"N0BBB"}
← {"type":"link","up":true,"call":"N0BBB"}
→ {"type":"send","id":3,"text":"HELLO\r"}
→ {"type":"disconnect","id":4}
← {"type":"link","up":false,"call":"N0BBB"}
```

## Destination: modem and frequency

Picking a station in the Chat or Sync tab ([transports](../../docs/md/transports.md#which-transport-is-used), the map
entry step) chooses the modem the calls to it go over and tunes the radio to the frequency its map entry (its node
record's watch plan) gives for the current UTC time, or to the operator's own choice. Rig control only: nothing is
keyed. The choice counts only for the operator's calls from the Chat and Sync tabs (`chat_call`, `sync_call`): an
automatic one until the map entry's span ends, the operator's own until it is cleared or Signum restarts. Scheduled and
LAN syncs, bundles, probes and `connect` keep the usual choice. A map entry's modem goes first and the call falls back to
the usual ranking when it is not set up here or does not connect (a `fallback` event says so); the operator's own choice
is the only way (no fallback).

| Request | Fields | Answer |
|---|---|---|
| `dest_select` | `peer`, `tab` (`chat` or `sync`, echoed) | the map entry's choice for now: `{"type":"dest","event":"reply","id":..,"ok":true,"data":STATION}`. With an operator's own choice in place for that station, that choice is applied again instead |
| `dest_manual` | `peer`, `modem` (`own` or one of `dest_state`'s `modems`, as `--use-modem` names them: `kiss:127.0.0.1:8001`), `khz` (0: leave the radio where it is), `mode` (optional, a Hamlib mode, `PKTUSB` or `USB:2400`), `tab` | the operator's own choice for that station, this run: answered as `dest_select` |
| `dest_manual` | `peer`, `clear: true` | back to the map entry (a `dest_select` follows by itself) |
| `dest_state` | | `data`: `modems` (each `modem`, `text`), `tune_policy` (`--dest-tune`), `use_modem`, `rig` (the rigctld it tunes through, "" = none) and `stations` (each a STATION) |

STATION: `peer`, `tab`, `choice` (`auto` or `manual`), `node` (the record used, "" = none held), `record`, `plan`
(entries in it), `entry` (the entry chosen: `transport`, `khz`, `mode`, `bw`, `utc` `HH:MM-HH:MM`, `days`, `text`; null:
none), `modem` (what the next call goes over: `own`, `FAMILY:WHERE`, `auto` = the usual route, or the forced
`--use-modem`), `from` (`map`, `manual`, `use-modem`, `auto`), `khz`, `mode`, `bw`, `until` (UTC s; 0 = no end),
`tune` (`tuning`, `tuned`, `not_controlled`, `busy`, `failed`, `none`), `text` (what the GUI shows: "TESTB listens now
on KISS, 145050 kHz (map entry, 00:00-24:00 UTC): radio tuned (rigctld reads 145050 kHz)"), `call_note` (the last
call's fallback, "" = none) and `manual` (`modem`,
`khz`, `mode`: the operator's own choice, empty when none).

On the `transport` stream: `{"type":"dest","event":"choice","data":STATION}` after each request (to every client),
`{"type":"dest","event":"tuned","data":STATION}` when rigctld has answered (`tune` `tuned` or `failed`), and
`{"type":"dest","event":"call","data":{"peer","kind","ok","text"}}` for a call that waited for the radio,
`{"type":"dest","event":"fallback","data":STATION}` when a call left the map entry's modem for the usual ranking
(STATION's `call_note`: "TESTB's map entry says KISS, it did not connect (...): calling over Signum's own modem
instead"; also in `text`). A
`chat_call` or `sync_call` that arrives while the radio is being tuned for that station waits for it (answered
"calling N0XYZ once the radio is tuned for it"), and is not placed if the tuning fails; while it is tuned for
another station the call is refused (call again in a moment).

```
→ {"type":"dest_select","id":5,"peer":"TESTB","tab":"chat"}
← {"type":"dest","event":"reply","id":5,"ok":true,"data":{"peer":"TESTB","choice":"auto","modem":"kiss:127.0.0.1:8001","from":"map","khz":145050,"tune":"tuning",...}}
← {"type":"dest","event":"tuned","data":{"peer":"TESTB","tune":"tuned","text":"TESTB listens now on KISS, 145050 kHz (map entry, 00:00-24:00 UTC): radio tuned (rigctld reads 145050 kHz)",...}}
→ {"type":"dest_manual","id":6,"peer":"TESTB","modem":"tcp","khz":0}
```

## Schedule

The scheduler, the channel chart and the stations' positions ([schedule](../../docs/md/schedule.md),
[positions](../../docs/md/position.md)); the GUI's Schedule and Soundings tabs. Answers come as `result` (ok,
text) and as `{"type":"sched","event":...,"data":...}` messages, which also go to every client subscribed to the
`sched` stream when they change.

| Request | Fields | Answer / does |
|---|---|---|
| `sched_state` | | `state` {`on`, `active`, `rules`, `rig`, `present_until` (unix s, 0 none), `presence_min`, `mycall`, `scheduled_khz`, `radio_khz`, `next` {`entry`, `action`, `t`, `khz`} or null, `running` {`entry`, `action`, `phase`, `by_hand`} or null, `waiting`} and `list` |
| `sched_list` | | `list` {`mine`: [{`id`, `name`, `owner`, `rev`, `active`, `findings`, `schedule`}], `received`: [{`peer`, `id`, `rev`, `have_rev`, `entries`, `trusted`, `findings`, `schedule`}], `trust`} |
| `sched_get` | `sched` (the schedule id, `OWNER-name`) | `schedule` {`id`, `text` (the file), `findings`} |
| `sched_check` | `text` | `check` {`findings`}: the rule check without saving |
| `sched_put` | `text` (a `signum-schedule` file) | saves it (rev raised past the one held); refused if it is the active one and fails the check |
| `sched_import` | `text` | saves a file as it is (not active; an older rev than held is refused) |
| `sched_delete`, `sched_activate` | `sched` (`-` = no active schedule) | `sched_activate` is refused with every error's rule when the check fails |
| `sched_on` | `on` | the scheduler on or off |
| `sched_present`, `sched_absent` | | confirm (for `--sched-presence` minutes) or withdraw the operator's presence |
| `sched_enable` | `sched`, `entry`, `on` | one entry in use or not |
| `sched_run`, `sched_cancel` | `entry` | run an entry of the active schedule now (the operator's act), or stop the one running |
| `sched_ale_plan` | `peer` | `ale_plan` {`peer`, `where` (the schedule it is placed by, "" none), `their_chart`, `channels` [{`khz`, `chan`, `start`, `end` (unix s), `score`, `ours`, `theirs` (dB or null)}]}: the channels an ALE call would try, best first ([ALE](../../docs/md/ale.md)) |
| `sched_ale_call` | `peer` | an ALE call by hand: the best channel, CALL, ACK, then a sync there; no answer, the next channel |
| `sched_probe` | `peer`, `khz` (0: here), `transport` (default `signum-hf`) | `signum-hf`: ALE PROBE, ACK, REPORT, the path both ways, no link. Any other transport (`vara-fm`, `vara-hf`, `ardop`, `ax25-1200`, `ax25-9600`, `robust-packet`, `kiss`, `tcp`): the connectivity probe ([sounding.md](../../docs/md/sounding.md#probes-over-external-modems-and-ip)): a connect, PROBE, ACK, disconnect; `peer` is a call, a list, `@LABEL` or `*`; the result arrives as the `probe` event |
| `sched_export` | `sched`, `peer` | writes it to that peer's sync folder (`.signum/schedule/`) |
| `sched_download` | `sched` | `download` {`name`, `text`} |
| `sched_received` | | looks at the sync folders again; `list` |
| `sched_adopt` | `peer`, `sched` | adopts a received schedule (rule-checked) and makes it active |
| `sched_trust` | `peer` (or `PEER/name`), `on` | adopt that peer's own newer revisions after each sync |
| `sched_history` | | `history`: the last 200 `run` records |
| `lqa_get` | `station` (default: ours) | `lqa` {`station`, `stations` (charts held), `chart` (a `signum-lqa` file)} |
| `station_list` | | `stations` {`mycall`, `own`, `prefer_sent`, `stations`, `sig` {CALL: {`v` (verdict), `t`}}} ([positions](../../docs/md/position.md#api)) |
| `keys_get` | | `keys` {`sign`, `own` [{`id`, `start`, `end`, `fingerprint`}], `peers` [{`call`, `first_on_trust`, `chains` [{`id`, `start`, `fingerprint`, `disclosed_to`}]}], `pending`} ([signed soundings](../../docs/md/sounding.md#signed-soundings)) |
| `keys_sign` | `on` | sign our soundings or not (this run) |
| `keys_forget` | `call` | drop a station's keys: its next key file is taken on first use again |
| `station_set` | `call`, `at` (LAT,LON or a locator, "" none), `label` | a position and label typed in for a station |
| `station_prefer` | `sent` | whether a station's sent position wins over the typed one |
| `position_set` | `key` (`precision`, `fixed`, `gps` or `units`), `value` (`units`: `imperial` or `metric`, the front panel's GPS readouts: mph and ft, or km/h and m; the panel carries `gps_units` and, with a fix, `gps_fix` {mode, lat, lon, speed_ms, track, alt_m}, SI units, null where gpsd gave none) | this station's sent precision, fixed position or gpsd (and the settings file). Under `--no-gps-position` a `gps` value other than `off` is refused, and `station_list`'s `own` carries `"gps_locked": true` |

Unprompted: `run` {`t`, `entry`, `action`, `khz`, `result` (`ok`, `waiting`, `skipped`, `missed`, `failed`,
`refused`, `cancelled`, for a probe also `no answer`), `text`} for each entry; `ale` {`what` (`call`, `probe`,
`report`), `from`, `khz`, `text`} for an ALE frame to us (answered or why not; a probe's result both ways); `heard` {`call`, `khz`} for a sounding put in the chart; `probe` {`peer`, `transport` (the link's kind), `via`, `ok`, `inbound` (we answered it), `reason` (a fail), `t`, `connect_s`, `rtt_s`, `snr`, `peer_snr` (how it heard us, from the ACK), `level`, `bps`, `retries`; absent data is null or 0} for each connectivity probe made or answered, with the `lqa` cell's probe keys (`pn` probes, `pk` answered, `rtt`, `ct`, `bps`, `rt`, `lvl`, `pt`, `pok`, `psnr`, `why`) and `stations` rows' `transport`, `probe` (true, false or -1), `probes`, `probes_ok`; a chart cell has `transport`; the chart file is `signum-lqa` version 2 once it holds a probe; `state`
and `stations` when they change.

## Beacons

Beacons on packet and VARA FM / XARA FM ([beacons](../../docs/md/beacons.md)); the GUI's Beacons tab and card.
Replies are `{"type":"beacon","event":"reply","id":ID,"ok":BOOL,"text":"...","beacon":STATE}`; subscribe to the
`beacon` stream for `{"type":"beacon","event":E,"data":...}` with E `heard` (one station's entry, at each frame
listed), `sent` ({`modem`, `medium`, `t`, `payload`, `waited_s`, `next_in_s`}) and `state` (STATE, after a change).
Refused in modem only and absent from `signum-modem`.

| Request | Fields | Answer / does |
|---|---|---|
| `beacon_state` | | STATE |
| `beacon_set` | any of `on` (bool), `interval_min` (integer 15-60), `expire_days` (1-3650), `map_hours` (0.1 or more) | all checked first, then applied at once (not saved: the GUI also sends `startup_set`) |
| `beacon_forget` | `call`, or `all: true` | removes it from the heard list (saved at once) |

STATE: {`on`, `interval_min`, `dither_min` (3), `interval_s`, `dither_s`, `test_interval` (true under
`SIGNUM_TEST_BEACON_INTERVAL_S`), `expire_days`, `map_hours`, `flags` (the map entry's letters sent as `fl`),
`payload` (what the next beacon says), `now` (unix s), `senders` [{`modem`, `medium` (`kiss`, `ax25`, `vara-fm`),
`call` (the AX.25 source), `khz` (or null), `sent`, `last_sent` (unix s or null), `next_in_s` (null when off),
`dither_s` (the current draw), `waiting` (why a due beacon waits, or null), `waiting_s`}], `stations` [ENTRY, the
last heard first]}.

ENTRY: {`call`, `signum` (false: a foreign frame to BEACON/ID/CQ), `version`, `first`, `last` (unix s), `age_s`,
`count`, `dst`, `medium`, `via` (the modem), `khz` (or null), `snr` (null: no modem gives one), `flags` (the `fl`
field), `fields` [[key, value], ...] (every field of the latest beacon, unknown keys too, in order), `text` (the info
field as received, printable: other bytes as `\xHH`), `times` [unix s heard in the last 24 h]}.

## Encryption

Between two Signums only, off by default; **illegal on the amateur bands** (docs/md/encryption.md).
A build made without `./configure --enable-encryption` (the configure default; the release packages have it since
3.0.0-pre5, off until switched on) has no encryption: `hello` carries `"crypto": false`,
and the GUI must show no encryption control at all. Since 3.0.0 every build has Signum's plaintext compression
(`--plaintext-compression`, docs/md/encryption.md "How it works, briefly"); it is set through the `config`
message's station setting `compress_plain` in every build. A build without encryption has no `crypto` stream or
request (a `crypto` request is answered with an `error`). An encryption build: `"crypto": true`, the stream
`crypto` (subscribed by default) and the request `crypto` (its `compress_plain` is the same setting). signum-comms
built with encryption has them too, with `"air": false`: the switch (`off` / `signing`), the key store, rosters,
signers and the readiness check, no link protection (no modem of its own; `link.state` is always `idle`).

**From the TNC:** `{"type":"crypto","crypto":STATUS}` after `hello` and whenever anything changes
(a key added, a link's state, a setting; at most once per audio period). `STATUS`:

| Field | What |
|---|---|
| `available` | true |
| `air` | true: encryption on the air can be switched on here (a build with an HF modem); false: signum-comms |
| `level`, `levels`, `level_text` | the switch now (`off`, `signing`, `verify`, `on`, `otp`), what this build takes (`"off\|signing\|verify\|on\|otp"`, signum-comms `"off\|signing"`), and a sentence saying what it means |
| `signing` | records, bundles, bulletins and soundings are signed and checked now (the switch is not `off`) |
| `openssl` | the libcrypto this program runs with |
| `rosters` | `[{name, serial, issued, stations, signed, signer (its fingerprint), trusted_by (the trusted signer's name, or empty), fingerprint}]` |
| `signers` | `[{name, fingerprint, since}]`: trusted roster signers |
| `signer_key` | this station's roster-signing key's fingerprint (empty: none yet) |
| `backup` | when the keys were last backed up (unix s; 0: never recorded) |
| `on` | encryption on (applies to the next link; refused while one is up) |
| `ack` | the acknowledgement string the user must type to turn it on: `"NOT-AMATEUR"` |
| `ack_stored` | the acknowledgement is stored in the settings file: `set` with `on` then needs no `ack` |
| `warning` | the legal warning, to show whenever the user turns it on (and on the card) |
| `not_compatible` | the text saying it is not compatible with the AES of SCS modems |
| `no_plain` | the text saying it never falls back to clear text |
| `trust` | encryption's first-contact policy: `"tofu"` (default), `"stored"` or `"verified"` |
| `protection` | `"off"`, `"verify"` (identity check, data in clear) or `"on"` (encryption); `"off"` with `level` `signing` is signing alone |
| `sign` | verify: a tag on every record asked for (default false) |
| `verify_trust` | verify's first-contact policy: `"stored"` (default), `"tofu"` or `"verified"` |
| `compress` | compression before encryption offered (default true; `--encryption-compression`) |
| `compress_plain` | a plain (unencrypted) Signum-to-Signum link compressed too (default true; `--plaintext-compression`; every build) |
| `pq_available` | this build has post-quantum encryption (`./configure --enable-pqc`) |
| `pq` | post-quantum (hybrid X25519 + ML-KEM-768) required on encrypted links (default false; `--encryption-pq`); both stations must, or the link ends |
| `wait_s` | the capability record and handshake timeout, s |
| `key_dir` | where the keys are |
| `key_dir_locked`, `key_dir_error` | whether this Signum holds the key directory's lock (one Signum per directory); if not, why (another Signum uses it: encryption cannot be turned on and the keys cannot be changed) |
| `have_key`, `fingerprint`, `public_block` | this station's key pair: exists, its fingerprint (`"1A2B 3C4D ..."`), its public key block (to show, copy, export) |
| `peers` | `[{call, fingerprint, verified, since (unix s)}]`: known stations |
| `received` | `[{call, fingerprint, when}]`: public keys received over the air, waiting to be accepted or rejected |
| `psks` | `[{name, id}]`: pre-shared keys (name: a call or `*`; id: 4 hex digits, equal at both ends for equal keys); never the keys |
| `link` | this link: `state` (`idle`, `plain` (encryption off), `waiting` (for the peer's capability record), `handshake`, `secure` (encrypted), `verified` (verify: the identity checked, the data in clear; never `secure`), `failed`), `protection` (`encrypt`, `verify`, or empty), `signed` (verify: every record carries a tag), `trust_level` (once up: `verified`, `stored`, `new` (stored at this first contact), `psk` (a pre-shared key set for that station), `psk-any` (the `*` pre-shared key)), `peer_kind` (`signum` once its record came, `other` after 64 characters with none, else empty), `reason` (why it failed), `call`, `role`, `held` (bytes waiting for the session), `record_ours`, `record_peer` (the capability records), `peer` ({product, version} or null), `features` ([{name: `encryption`/`compression` (verify: `verify`/`sign`), ours, theirs, agreed, ok, why}]), `pattern` (`IK`, `XX`, `NNpsk0`, `IKpsk2`, `XXpsk3`), `pq` (true: the hybrid post-quantum handshake, ML-KEM-768 beside X25519), `mode` (`pre-shared key`, `station keys`, `station keys + pre-shared key`), `sas` (8 digits to compare by voice), `peer_fingerprint`, `peer_verified`, `peer_key` (`known, verified` / `known, NOT verified` / `new: stored, NOT verified (trust on first use)`; `peer_verified` follows a verify or unverify made during the link), `psk` (the pre-shared key used: the station's own name, `*`, or empty), `last_failed` (`{call, reason}` of the last link's failure while `idle`, until the next link starts or encryption is turned on or off; else null), `changed_key` (`{call, old, new}`: a station presented a key other than the stored one and the link failed; the fingerprints; kept until the stored key is replaced or deleted or a later link with it succeeds; else null), counters `tx_records`, `rx_records`, `tx_bytes`, `tx_compressed`, `tx_chars` (characters handed to the modem), `rx_bytes` |

**To the TNC:** `{"type":"crypto","id":..,"op":OP, ...}`, answered by
`{"type":"crypto_result","id":..,"ok":bool,"text":"...", ...}` (`text`: what was done, or why not):

| op | fields | reply extras / effect |
|---|---|---|
| `status` | | `crypto`: STATUS |
| `set` | `on` (bool) with `ack` (must be `"NOT-AMATEUR"` to turn on), `protection` (the switch: `off`/`signing`/`verify`/`on`/`otp`; `on` and `otp` with `ack` as `on`; signum-comms `off`/`signing`, with encryption also `verify`/`on`, `on` with `--encryption-ack NOT-AMATEUR` given at start), `sign` (bool), `trust`, `verify_trust` (`stored`/`tofu`/`verified`), `wait_s` (10-600), `compress` (bool), `compress_plain` (bool), `pq` (bool; refused as true in a build without post-quantum) | `on` refused while a link is up (`ack` not needed once `ack_stored`; a valid `ack` is stored in the settings file); this run only (the settings file: `startup_set` with `encryption` (`signing`/`verify`/`on`/`otp`), `encryption-ack`, `encryption-trust`, `verify-trust`, `sign`, `encryption-wait`, `encryption-compression`, `plaintext-compression`, `encryption-pq`, `key-dir`, `pad-dir`) |
| `ack_withdraw` | | removes `encryption-ack` and `encryption` from the settings file and turns encryption off (refused while a link is up) |
| `keygen` | `force` (replace an existing pair) | `fingerprint` |
| `export` | `what`: `public`, `private`, `peer` (+`call`), `psk` (+`name`) | `block`: the text block (show `private`/`psk` only after a warning: they are secret); `private` also records a backup |
| `import` | `text` (one or more blocks, pasted), `call` (for a public block without a Call line), `force` (replace this station's key with an imported private key), `verified` (pre-approve: the user compared the fingerprint with the owner out of band), `fingerprint` (optional, with `verified`: must match the one public key in `text`) | public keys become known stations (unverified; verified with `verified`, never replacing a different stored key), a private key this station's key, PSK blocks pre-shared keys |
| `check` | | `check`: the readiness check {`overall` (`green`/`amber`/`red`), `level`, `trust`, `items` [{`id` (`build`, `pqc`, `switch`, `ack`, `key`, `perms`, `lock`, `backup`, `rosters`, `stations`), `state`, `what`, `text`, `todo`}], `stations` [{`call`, `sources` (`known`, `received`, `psk`, `roster NAME`, `address book`, `map`), `fingerprint`, `verified`, `received`, `psk`, `roster` (`same`/`differs`/`only in roster`), `map` (`same`/`differs`/`only on the map`), `would` (`work`/`ask`/`refused`, if encryption were switched on now), `why`, `state`}]} (docs/md/encryption-keys.md "The readiness check") |
| `backup_done` | | records that the keys were backed up now |
| `roster_import` | `text` (a roster block), `verified` + `fingerprint` (the roster's, at least 8 characters, compared with its issuer) | its stations become known stations: verified when signed by a trusted signer or confirmed so, else not; never replacing a different stored key (reported in `text`) |
| `roster_export` | `name`, `sign` (with this station's signer key, made on demand), `all` (unverified stations too), `serial` (default: one more than the last) | `roster`: the block |
| `roster_show`, `roster_delete` | `name` | `roster`: the block |
| `signer_keygen`, `signer_show` | | `fingerprint`, `block` (this station's signer public key, to give to the members) |
| `signer_trust` | `text` (a signer key block), `fingerprint` (at least 8 characters, required) | the signer's rosters are pre-approved from now on |
| `signer_delete` | `name` | |
| `peer_add` | `call`, `key` (44 base64 characters), `verified` | |
| `peer_verify` | `call`, `verified` (default true), `fingerprint` (optional: mark verified only if the stored key has this fingerprint; the GUI always sends the one it showed) | after the user compared the fingerprint or the SAS by another channel; refused (nothing marked) when the stored key is another one |
| `peer_replace` | `call`, `fingerprint` (the new key's, or at least its first 4 digits), `verified` | only after a link failed because `call` presented a key other than the stored one (`link.changed_key`): the stored key becomes the presented one |
| `peer_delete` | `call` | |
| `received_accept` | `call`, `verified` | a key received over the air becomes a known station |
| `received_reject` | `call` | |
| `send_key` | | sends this station's public key block on the current link (in clear on a plain link) |
| `psk_gen` | `name` | `psk_id` (the key's id; `id` is the request's) |
| `psk_set` | `name`, `key` | `psk_id` |
| `psk_phrase` | `name`, `phrase` (20+ characters) | `psk_id` |
| `psk_delete` | `name` | |

The console command `CRYPTO ...` does the same on every stream client (docs/md/encryption.md).

```
→ {"type":"crypto","id":7,"op":"set","on":true,"ack":"NOT-AMATEUR"}
← {"type":"crypto_result","id":7,"ok":true,"text":"ok"}
← {"type":"crypto","crypto":{"available":true,"on":true,...,"link":{"state":"idle",...}}}
```

## Modem panels (`modem_panel`)

The front panel of every external modem (docs/md/gui.md "The panel for other modems"), in builds with the network
(`signum-all`, `signum-comms`; not in modem-only mode). Subscribe to the stream `modem_panel`; ask
`{"type":"modem_panel","id":N}` for everything at once (answer `{"type":"modem_panel","event":"reply","id":N,"data":...}`
with layout and state). The stream sends `event` `"layout"` (each modem's `id`, `key` and `layout`) when a modem's
layout changes, then `"state"` (each modem's `id`, `key` and `state`) when anything shown changes: at most 4 times a
second while a link is up or being called, else once a second. A `key` that differs from the layout's is a layout
not yet seen: ask again. `data.active` is the modem carrying the link ("" for none); `data.forced` the panel
`--use-modem` names (a modem's `id`, `"own"`, or "" for auto), which the GUI shows while no link is up;
`data.use_modem` the setting and `data.use_modem_why` why it cannot be used ("" when it can).

- `layout`: `modem` (`vara`, `ardop`, `kiss`, `ax25`, `pactor`, `internet`, `sim`, `other`), `radio`, `title`,
  `where`, `note` (what it cannot report), `groups` (`id`, `label`, `slot` (`"crypto"` for the encryption group),
  `lamps`: `id`, `labels` (`[colour, text]` pairs, colour `g` `r` `y`), `tip`), `readouts` (`id`, `label`, `cells`,
  `fmt` `int` `dec1` `time`, `tip`).
- `state`: `link` (`""`, `"calling"`, `"connected"`), `lines` (the display's two lines), `lamps` (lit lamp id ->
  `green` `red` `yellow`; absent = dark), `values` (readout id -> number; absent during a link = no value, dashes),
  `now` (lamp or readout id -> a text on what it shows now, for the tooltip).

Every modem has the readouts `time`, `in`, `out`, `rin`, `rout`, `queue` (Signum's own link counters) and the lamps
`din`, `dout`; the rest are the modem's own (the tables in docs/md/gui.md).

## The GUI

`http://HOST:PORT/`, any browser, no external files. The CPU temperature is
in the title bar, and beside it the Computer lamp shows the `cpu` field (green
OK, yellow busy, red starved and blinking; the reason and the advice in its
tooltip and the Status tab's Computer card). Two seven-segment clocks (UTC and the browser's local time,
HH:MM:SS, 24-hour, drawn from the browser's clock, not from the WebSocket)
sit beside the Disconnect button. The front panel stays at the top: a fixed hardware-style
panel (docs/md/gui.md "The front panel") with the two-line display, the seven-segment
readouts, the lamps at fixed places and the Disconnect button
(`disconnect`; pressed again while `detail.qrt` is true or within 2 s, `abort`).
Tabs:

- **Status:** connect (disconnect is the panel's button); the decoding card (always shown, five rows, a dash while there is no link, so nothing below it moves); the receive waterfall; this run's links; received
  text and a terminal command line (or text to send).
- **Configure:** every user option (docs/md/gui.md "Configure tab"). Live settings: a key the
  TNC reports in `config` is set with `config_set`, any other with its command.
  Next-start settings (cards marked "applies at next start") are written with
  `startup_set` and show this run's value ("now: ..."). **Keep live settings at
  next start** writes the live ones that have a start-up option. Every field
  carries `data-opt`: the options and commands it stands for. Standing rule: a
  new user option gets a field here and an entry in `CONFIG_OPTIONS` in the
  same change.
- **Encryption** (only when `hello.crypto` is true; docs/md/encryption.md "In the GUI"): the
  Status tab's Encryption card (this link: state, method, SAS, the other key, the failure reason) and
  the Configure tab's Encryption cards (on/off now and at next start, both behind the warning dialog
  and the typed `NOT-AMATEUR`, Signing without; compression, trust, timeout, key directory; key pair, import with
  the pre-approve tick, known stations, received keys, pre-shared keys, Readiness (`op` `check`, asked for at the
  first status and on **Check again**), Rosters and trusted signers). With the switch off the card says "Available,
  but OFF". `crypto.air` false (signum-comms) sets the body class `cr-noair`, which hides every `.air-only` element
  (the link-protection controls, the Status tab's Encryption card); `crypto.signing` re-applies the signing fields
  (`signingShow`) when the switch changes. The GUI subscribes to `crypto` and uses `crypto`
  requests; a failed link is only shown, never continued in clear. The front panel's **Crypto** lamps
  (Armed, Key / Fail, Secure, Verified; docs/md/gui.md "The front panel") are drawn from the same status
  (`crLampStates`); each lamp's tooltip has the detail, and a tap, click or Enter shows it in a box
  (`[data-tip]`, also the Computer lamp).
- **IC-7300 set-up:** the Radio & audio card has **Set up my IC-7300…**,
  **Set up my IC-7300 for an external modem…** and **Restore IC-7300 settings…**: a dialog driven by the `ic7300_*` requests
  (the warning, the checkbox that enables Reconfigure, each step as it comes).
- **Terminal:** the command interpreter as on the serial port (`term_open`); the
  interpreter does not echo typed characters, so the page echoes them locally
  (a "Local echo" switch, on by default, remembered per browser; Enter shows a
  new line only if the interpreter's answer does not start with one). Esc, Ctrl-D
  and Ctrl-Y buttons.
- **Log:** the modem's log.
- **Forms** (docs/md/forms.md): the form library (a **due** badge for a repeating form, and the tab's badge counts
  due forms and reports waiting for their form), filling in a form (fields drawn from its definition, the last
  answers filled in, the destination and class from the form, editable; **Send report** is `form_fill`), **Send
  this form to** (`form_send`), a simple editor (`form_save`; the server's reason for a refusal is shown),
  **Import…**, **Download**, the **Results** table (latest per station or every report, silent stations, **Export
  CSV**) and the reports sent and received with their bundle status. **On the map** opens the Soundings tab's
  *form results* row: a form, its fields and a window; markers coloured by answer (dots for several fields), a
  legend with counts, fading with age, silent stations greyed, a click shows the report (`form_results` with
  `tag: "map"`).
- **Messages** (docs/md/gui.md "Messages tab"): Inbox and Sent (`msg_list`; live by `msg_in` and the `bundle`
  events of the sent items' bundles), New message with suggestions from the map (`messages.directory`), the route
  preview (`msg_preview`, debounced, answers matched by `tag`), Send (`msg_send`), Cancel / Send again
  (`msg_cancel`, `msg_resend`), read marks (`msg_read`), Remove (`msg_delete`); the tab's badge counts unread.

`#status`, `#config`, `#terminal`, `#log`, `#msgs` on the URL open that tab.

## The TUI

`tui/signum-tui [ws://HOST:PORT/] [--auth USER:PASS]`: the same panel in
a terminal (curses): the same lamps, labels, readouts and fixed layout, the
CPU temperature and the CPU health (`CPU OK|BUSY|STARVED`, with the reason and the advice on two lines below while it is not OK) on the top line, and the received text, with a command line (and, in a build with encryption, a `CRYPTO` lamp line, as the GUI's Crypto lamps, and an `ENCRYPTION` line: off, on,
setting up, ENCRYPTED with the SAS, or FAILED with the reason, also the last link's failure until the next link):
a terminal command and Enter (settings too, e.g. `CPUadapt 0`), `>text` sends link text, `/c CALL`, Ctrl-D the
Disconnect button (`D`; again while in progress, `DD`), `/d`, `/dd`, `/q`. `--once` prints one plain frame and exits. Python standard library
only.
