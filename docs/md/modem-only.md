# Modem only

Signum does far more than a modem: chat, file sync, messages and mail, forms,
soundings and a scheduler, a network of stations, gateways and software updates.
**Modem only** switches all of that off, so Signum is nothing but a PACTOR and
GQTor modem for whatever program drives it (Pat, Winlink Express, a terminal).

Turn it on with the **Modem only** card on the Configure tab (it asks you to type
RESTART, then Signum restarts), with `modem-only = on` in the settings file, or with
`--modem-only` on the command line. It is off by default.

## What stays

- PACTOR 1, 2 and 3 and GQTor, ARQ, the waterfall, the front panel.
- Radio control: rigctld, PTT, `--rig-freq`, `--rig-mode`/`--rig-power`, the IC-7300 setup.
- The host interfaces programs use: the VARA and ARDOP emulation, telnet and the pty, so
  Winlink through Pat works as before.
- Link encryption (in a build with it), MQTT and metrics if configured, the station log.
- The GUI's **Status**, **Configure**, **Terminal** and **Log** tabs.
- The TUI, which is only ever the front panel and the terminal.

## What is off

| Feature | In modem only |
|---|---|
| Soundings | none sent (`--sound-once`) or decoded (`--sound-rx`) |
| The scheduler | off and cannot be turned on: no automatic frequency changes, no scheduled syncs |
| Chat and sync | no listening for calls; no calls out |
| The network | no TCP listener, Direwolf, external VARA modem, relay or bootstrap (`--tcp-listen` and the rest are ignored) |
| Gateways | `--gw-spacewx` and `--gw-mail` ignored |
| Software updates | off |
| Training mode | not available |
| GUI | the Chat, Messages, Sync, Schedule, Soundings, Network and Forms tabs are hidden, and so are the Training and Software update cards |

The WebSocket API refuses every request for those features with
`modem-only: <request> is off`.

## The modem-only package (`--disable-network`)

Modem only is a switch in the full program. The **`signum-modem` package** is a different thing: a build made
with `./configure --disable-network` ([Two packages](install.md#two-packages)) that has no network to switch on.
It keeps more than Modem only does: **chat and direct file sync** with another station over the radio link stay.

| | Modem only (switch) | `signum-modem` (`--disable-network`) |
|---|---|---|
| The modem, radio control, host interfaces, encryption (if built) | yes | yes |
| Chat (calls in and out) | off | yes, over the radio link |
| File sync with one station (the per-call folder) | off | yes, over the radio link; only the files, nothing of the network travels in it |
| Messages, mail, bundles, receipts, forms, aliases, post offices, node records and the map, routing | off | not in the build |
| Internet and other transports (TCP, Dire Wolf, VARA modem), relays, bootstrap | off | not in the build |
| Scheduler, soundings, ALE, the channel chart, training mode, gateways | off | not in the build |
| Software updates | off | off (off in every build) |
| GUI | Status, Configure, Terminal, Log | also Chat and Sync (the Sync tab without Messages and outbox) |
| Can be turned back on | yes, the same switch | no: install the `signum` package |

How "not in the build" is done: the bundle layer and everything above it (node records, routing, messages, mail,
forms, gateways, post offices) are never created, so nothing of them runs or is read from the sync folders; the
scheduler, soundings, training and the transports are forced off at start whatever the settings or the command
line say (each ignored option is logged once with `[network]`); the API refuses their requests with *"not in this
build"*; and the GUI hides their tabs and cards. The code is compiled in but unreachable, which kept the change
small; `signum --version` says `modem only (no network)` on its second line and the `hello` message
`"build":{"network":false,...}`.

## Switching back

Every other setting is kept. Turning Modem only off (the same card, or
`modem-only = off`) restarts Signum with exactly the station it was before.

A restart exits with status 75, which makes a systemd service start Signum again
(`Restart=on-failure`). Started by hand from a terminal, start it again yourself.

## The API

`{"type":"modem_only"}` answers `on` or `off`. `{"type":"modem_only","on":true,"confirm":"RESTART"}`
saves the setting and restarts. The `hello` message carries `"modem_only": true|false`.

## Typed commands

Host commands typed in the terminal (`SOUND`, `SOUNDRx` and the rest) still work:
they are what you asked for by hand. Modem only stops Signum doing anything by itself.
