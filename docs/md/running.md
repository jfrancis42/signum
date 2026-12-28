# Running Signum

## In a terminal

- `signum-start [options]`: Signum with the TUI; quitting the TUI stops
  Signum. Its log: `~/.local/state/signum/tnc.log`.
- `signum-start --no-tui [options]` or `signum [options]`: Signum in the
  foreground, its log on the terminal. Ctrl-C stops it.
- `--quiet`: no modem log on standard output.

Signum needs `--alsa DEV` (a sound card) to start; for a station that only
listens use `--ptt none`, the default.

## In the background

**A station that can key the radio stops when the program that started it
exits.** This is on purpose: no orphaned Signum is left holding a radio. It
applies to every `--ptt` but `none`. A line like

```
nohup setsid signum ... &         # the last line of a script that then exits
```

therefore stops Signum at once, and its log says
`[signum] SIGTERM (the parent process exited ...): unkeyed, exiting`.

To run it in the background, either keep a parent that stays:

```
nohup setsid bash -c 'signum --call N0CALL --alsa plughw:CARD=CODEC --ptt rts:/dev/ttyUSB0; echo "signum exited $?"' > signum.log 2>&1 &
```

(stopping that shell stops Signum), or run it as a systemd service (below).
`signum-loopback` stations (`--ptt none`) are not affected.

## As a systemd service

An example unit, `signum.service`, is installed to
`/usr/local/share/signum/examples/` (in the source tree: `dist/`). It is not
enabled. It runs Signum as the user `signum` with the groups `audio` and
`dialout`, the GUI on `127.0.0.1:8770`, and restarts it after a failure.

1. Create the user (once):

   ```
   sudo useradd --system --create-home --groups audio,dialout signum
   ```

   Signum keeps its self-calibration in that user's
   `~/.config/signum/`, so the user needs a home directory.

2. Copy and edit the unit:

   ```
   sudo cp /usr/local/share/signum/examples/signum.service /etc/systemd/system/
   sudo nano /etc/systemd/system/signum.service
   ```

   Change `ExecStart=` (or put the options in the `signum` user's
   `~/.config/signum/signum.conf`, which the command line overrides) to your call sign, sound card and PTT (the example has
   `--ptt none`, so it never keys), e.g.
   `ExecStart=/usr/local/bin/signum --call N0CALL --alsa plughw:CARD=CODEC --ptt rts:/dev/serial/by-id/... --ws 127.0.0.1:8770 --quiet`.

3. Real-time priority: the installed binary needs its capabilities
   (`sudo setcap cap_sys_nice,cap_ipc_lock+ep /usr/local/bin/signum`; `make
   install` sets them when it can). Instead, you can add `LimitRTPRIO=95` and
   `LimitMEMLOCK=infinity` under `[Service]`.

4. The CPU clock: install `signum-cpufreq.service` with the group `signum`
   ([CPU clock](performance.md#installing-the-cpu-clock-unit-signum-cpufreqservice)).
   It is ordered to run before `signum.service`.

5. Enable and start:

   ```
   sudo systemctl daemon-reload
   sudo systemctl enable --now signum
   journalctl -u signum -f          # the log (drop --quiet to see the modem's lines)
   ```

The GUI is then at http://127.0.0.1:8770/ on that computer (an SSH tunnel
from elsewhere), the pty at `/tmp/ttysignum0`. Note that systemd may give
the service a private `/tmp` if you add `PrivateTmp=yes`; then use
`--pty` with a path other programs can reach.

### The self-healing watchdog

The example unit has `Type=notify` and `WatchdogSec=15`, so Signum **heals a
wedged sound card**. Signum sends systemd a heartbeat from its audio loop; if
that loop stalls — the process is still alive but no longer processing audio, as
a wedged USB sound card can leave it — the heartbeats stop and systemd restarts
the service. (A sound card that *disappears* already makes Signum exit, which
systemd also restarts, and Signum restarts [its own
`rigctld`](connections.md#pat-changing-the-frequency-qsy) by itself.) The
heartbeat is a no-op when Signum is not run under a `Type=notify` service, so it
changes nothing when you run it by hand. Remove the two lines (or set
`Type=simple`) to turn the watchdog off.

## Signum, rigctld and Pat as services

A station where Pat changes the radio's frequency runs three services, in
this order: `rigctld` (owns the radio's serial port and keys it), Signum
(keys through `rigctld`, [Pat changing the
frequency](connections.md#pat-changing-the-frequency-qsy)) and Pat. Examples
are installed to `/usr/local/share/signum/examples/`: `rigctld-signum.service`
and `pat-signum.service`, besides `signum.service`.

1. `rigctld-signum.service`: set the radio's port, Hamlib model, CI-V
   address and baud rate in `ExecStart=`. It listens on `127.0.0.1` only.
2. `signum.service`: as above, with `--ptt rig:127.0.0.1:4532`, and
   `After=`/`Wants=rigctld-signum.service` under `[Unit]`.
3. `pat-signum.service`: runs `pat --config FILE http` as your user, after
   Signum. Pat's web page listens where Pat's `"http_addr"` says
   (`0.0.0.0:8080` for every interface).

```
sudo cp /usr/local/share/signum/examples/{rigctld-signum,pat-signum}.service /etc/systemd/system/
sudo nano /etc/systemd/system/rigctld-signum.service /etc/systemd/system/pat-signum.service
sudo systemctl daemon-reload
sudo systemctl enable --now rigctld-signum signum pat-signum
```

**Reaching it from other computers on the LAN:** give Signum `--ws
0.0.0.0:8770` (GUI and WebSocket API) and `--telnet-bind 0.0.0.0` (the
command interpreter on port 3000), and Pat `"http_addr": "0.0.0.0:8080"`.
Anyone who can reach those ports can key your transmitter: on a network you
do not fully trust, set logins (`--web-auth`, `--ws-auth`, `--telnet-auth`,
[Logins and security](connections.md#logins-and-security)). Keep `rigctld` on
`127.0.0.1`.

### Two radios: the right one at every start

With more than one radio (an IC-7300 and an FT-891, say), let the services follow the radio that is plugged
in, at boot and when you swap them:

- **Signum:** `radio = auto` in the settings file, each radio's own options in `radio-NAME.conf`
  ([More than one radio](options.md#more-than-one-radio)), and **no** `--ptt` or `--alsa` on the unit's command
  line (they would win for every radio). If Signum starts before the radio's USB devices are there, `auto`
  finds none, Signum stops for want of a sound card, and the unit's `Restart=on-failure` starts it again 5 s
  later. After swapping radios, `systemctl restart signum`.
- **rigctld:** one unit per radio, each bound to its radio's USB serial port with `BindsTo=`, `After=` and
  `WantedBy=` the port's device unit (`systemd-escape --path --suffix=device /dev/serial/by-id/...`): systemd
  starts it when the port appears and stops it when it goes. Both listen on `127.0.0.1:4532`, so Pat's one rig
  entry works with either. The example `rigctld-ft891.service` is written this way; `rigctld-signum.service`
  (the IC-7300's) can be changed the same way. Do not list them in `signum.service`'s `Wants=` (only in
  `After=`): Signum would then try to start the absent radio's rigctld too.
- **Pat:** unchanged.

## The clock: network first, GPS when there is none

### Why the time matters, and how accurate it must be

The modem itself does not need the clock. **Everything built on top of it does.** Signum does not need the
sub-second accuracy of FT8 or JS8Call, but a clock that is off by minutes breaks things quietly, and nothing on
the air corrects it. Every station on the network should run NTP, and NTP fed by a GPS wherever it can lose the
internet (below).

| What | What it uses the clock for | How close to UTC |
|---|---|---|
| P1/P2/P3 and GQTor links | nothing: their timing comes from the signals | (any) |
| Schedules, ALE calls, probes | when to change frequency, listen and call | **a second or two** |
| The network map ([node records](nodes.md)) | each entry is timestamped: its sequence number is its issue time, and a station keeps the newer of two copies. An entry issued more than **10 minutes ahead** of a station's clock is refused. A slow clock makes a station's new entries look older than the ones it issued before (after a rebuild, say), so the network ignores them until its clock catches up. Entries expire after 7 days | well under a minute; **never 10 minutes fast** |
| Soundings ([soundings](sounding.md)) | the time in each sounding is checked; signed soundings' keys change every 15 minutes | within a few minutes |
| Bundles: messages, mail, files ([bundles](bundles.md)) | lifetimes and expiry, receipts' times, a post office's holding time | within a few minutes |
| Winlink | message dates | within a few minutes |

A wrong clock shows itself as entries refused "ahead of this station's clock" (the Network tab lists every refusal
and why), soundings that do not decode, and calls near a frequency change that fail at random.

### Setting it up

Run NTP on every station, and NTP with a GPS wherever it can lose the internet
([Schedule: clocks](schedule.md#every-stations-clock-must-be-right)). A Raspberry Pi has no clock battery, and in the field with no
internet it starts with the time it last saw. A USB GPS fixes that, and `signum-gps-time-setup` sets it up (opt-in:
the package only suggests chrony and gpsd):

```
sudo signum-gps-time-setup                 # USB GPS receivers that gpsd's own rules know
sudo signum-gps-time-setup --device /dev/serial/by-id/usb-u-blox_...-if00   # a given port
signum-gps-time-setup --check              # where the time comes from now
sudo signum-gps-time-setup --undo          # remove its configuration (the packages stay)
```

It installs **chrony** (the time daemon; it replaces systemd-timesyncd) and **gpsd** if they are missing, and adds
the GPS to chrony beside the distribution's network servers (`/etc/chrony/conf.d/signum-gps.conf`): the GPS's
NMEA time (good to about 0.1 s) and its PPS pulse (to the microsecond, when the receiver and its wiring give one).
chrony uses the network servers while they answer and the GPS when they do not, and steps a clock that is far off
at the first good source. gpsd is set to start at boot and read the GPS with no client attached (`-n`, which
chrony needs). A GPS reference clock configured already is left as it is.

It refuses a `--device` that is a radio's or a Digirig's serial port (an IC-7300's, a CP2105, or a serial chip with
a C-Media sound card beside it): gpsd opening such a port raises RTS and could key the radio. gpsd's own udev rules
in Debian leave Silicon Labs CP210x chips alone for the same reason; do not enable those lines.

Pat can read the station's position from the same gpsd (Pat's `"gpsd"` setting), and so can Signum, for its
position (`--gps`, [Positions](position.md)).

Use your own `pat@.service` instead only if nothing else is attached to it:
Pat's packaged template runs `pat http` with Pat's default `config.json`.

## Stopping

Ctrl-C, `kill PID`, `systemctl stop signum`, or quitting the TUI under
`signum-start`. Signum unkeys at once and logs
`[signum] SIGTERM: unkeyed, exiting` (or SIGINT, SIGHUP). On the way out it
puts the CPU clock back.

### Exit status

| Status | Meaning |
|---|---|
| 0 | stopped by a signal (SIGTERM, SIGINT, SIGHUP) |
| 1 | an error at start-up (a port in use, a sound card, PTT or pty that cannot be opened), or a stop that took more than 3 s |
| 2 | a bad command-line option |
| 3 | the sound card was lost while running |

## Two Signums on one machine

One account can run two Signums at once (two radios, or a test pair like `signum-loopback`). Each needs:

- its own **settings file** (`--config`), **ports** (`--ws`, `--telnet`, `--vara`, `--ardop`, `--pty`) and **sound card**;
- its own **encryption keys** (`--key-dir`), if the build has encryption;
- its own **state folder** (`--state-dir DIR`): chat, schedules, the channel chart, positions, the station
  log and the node key are kept there, and the sync folders too (`DIR/sync`). Without it both use `~/.local/state/signum`
  and, as sync folders, `~/signum`: give each its own `--state-dir` (or `--sync-dir`).

Signum takes its state folder for itself while it runs. A second Signum that finds it taken starts anyway, but
logs `[state] WARNING: another Signum (pid N) is using the state folder ...`, keeps its scheduler off (it would
otherwise run the other station's schedule) and writes no scheduler state; its chat, sync and station log still
share the folder until it is given its own. `signum-loopback` gives each of its stations `STATE/loopback/A/state`
and `.../B/state`.

```
signum --config ~/.config/signum/radio2.conf --key-dir ~/.config/signum/radio2-keys \
       --state-dir ~/.local/state/signum-radio2 --ws 127.0.0.1:8771 --telnet 3001 --vara 8310 --pty /tmp/ttysignum1 ...
```

## Files

| Path | What |
|---|---|
| `/tmp/ttysignum0` | the host-mode serial port (`--pty`) |
| `~/.config/signum/signum.conf` | the settings file: options read at start, written by the GUI's Configure tab ([Command-line options](options.md#the-settings-file)) |
| `~/.config/signum/calibration.conf` | your timing calibration, if any (`--cal`) |
| `~/.config/signum/autocal-DEV.conf` | what self-calibration measured, one per sound card (`--autocal-state`) |
| `~/.local/state/signum/tnc.log` | the log while `signum-start` runs the TUI |
| `~/.local/state/signum/loopback-A.log`, `-B.log` | `signum-loopback`'s logs |
| `~/.local/state/signum/` | the state folder (`--state-dir`): `chat/`, `schedule/`, `lqa/`, `positions.json`, `stationlog.jsonl`, `keys/node.key`, and `.lock`, held by the Signum using it |
| `~/.local/state/signum/loopback/A/`, `.../B/` | each `signum-loopback` station's own settings file (`signum.conf`), encryption keys (`keys/`), chat and state folder (`state/`); its sync folder is `~/signum-loopback/default/A/` (`.../B/`) |

`$XDG_CONFIG_HOME` and `$XDG_STATE_HOME` replace `~/.config` and
`~/.local/state` when set. Station settings changed with commands are not
saved: each start begins from the defaults, the settings file and the command
line. The GUI's **Keep live settings at next start** writes the live ones that
have a start-up option into the settings file.
