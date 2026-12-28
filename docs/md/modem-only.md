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
| Beacons | none sent or listed (`--beacon` and the rest ignored); the `BEACON` command answers that they are off |
| Software updates | off |
| Training mode | not available |
| GUI | the Chat, Messages, Sync, Schedule, Soundings, Beacons, Network and Forms tabs are hidden, and so are the Training, Software update and Beacons cards |

The WebSocket API refuses every request for those features with
`modem-only: <request> is off`.

## The `signum-modem` package (`--profile=modem`)

Modem only is a switch in the full program. The **`signum-modem` package** is a different thing: a build made
with `./configure --profile=modem` ([Three packages](install.md#three-packages)) that has no network, no chat and no
sync to switch on. (Until 3.0.0-pre2 it kept chat and direct file sync; it no longer does.)

| | Modem only (switch) | `signum-modem` (`--profile=modem`) |
|---|---|---|
| The modems (PACTOR-1/2/3, GQTor), radio control, host interfaces, encryption (if built) | yes | yes |
| Chat, file sync, messages, mail, bundles, forms, aliases, post offices, node records, routing | off | not in the build |
| Internet and other transports (TCP, Dire Wolf, VARA modem), relays, bootstrap | off | not in the build |
| Scheduler, soundings, ALE, the channel chart, training mode, gateways | off | not in the build |
| Software updates | off | off (off in every build) |
| GUI | Status, Configure, Terminal, Log | the same |
| Can be turned back on | yes, the same switch | no: install `signum-all` |

How "not in the build" is done: the code of chat, sync, the network and the scheduler is not compiled or linked
(`-DSIGNUM_NO_NETWORK`); their command-line options and settings-file lines are taken and ignored (each logged once with
`[network]`); the API refuses their requests with *"not in this build"*; and the GUI hides their tabs and cards.
`signum --version` says `build: signum-modem` on its second line and the `hello` message
`"build":{"profile":"modem","network":false,...}`.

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
