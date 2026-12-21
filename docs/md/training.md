# Training mode

A training node is a Signum station that does everything a real one does (forms, messages, files, the network
map, routing, the Sync, Forms and Messages screens) on a **separate network**, over the internet, with **no
radio at all**. Students learn the software without waiting for propagation, without a licence and without a
chance of putting anything on the air; an instructor runs a whole class network on one computer.

| | Real station | Training node |
|---|---|---|
| Radio, sound card, PTT, rigctld, CAT, GPS | used | **never opened** |
| Links | HF, AX.25, VARA, TCP | TCP between training nodes, **shown as** simulated HF, VHF packet or VARA FM |
| Keys, folders, settings | `~/.config/signum`, `~/.local/state/signum` | its own, under the training directory |
| Traffic | real | marked `TRAINING`, refused by every real station and every other training network |
| GUI | normal | a striped **TRAINING: NAME** banner on every screen and in print, a purple colour scheme |

## Starting a training node

```
signum --training class1 --call TRN1 --tcp-listen internet:127.0.0.1:8900
```

or, from the GUI, **Configure → Training → Enter training…**: type the network name, choose the speed, and type
`TRAINING` to confirm. Signum writes `training = class1` (and `training-speed`) into the real settings file and
restarts as a training node (exit status 75: the systemd service starts it again; from a terminal, start it
again by hand). **Leave training…** asks for `REAL`, removes those two lines and restarts as the real station.
A node started with `--training` on the command line can only leave by being started without it.

| Option | Default | |
|---|---|---|
| `--training NAME\|off` | off | the training network: 1-32 letters, digits, `_` or `-`. Also `training = NAME` in the settings file (the Training switch writes it); `off` on the command line overrides the file |
| `--training-dir DIR` | `~/.local/state/signum-training/NAME` | where the node keeps everything (refused if it is, or is inside, or holds, the real station's `~/.config/signum` or `~/.local/state/signum`) |
| `--training-speed S` | `fast` | the speed dial: `instant`, `fast` (20 times real), `real`, or a factor 1-100 |

The API reports it: the WebSocket `hello` is followed by `{"type":"training","training":{"on":true,"name":...,
"speed":...,"factor":...,"dir":...,"source":...,"can_leave":...,"dark":...,"down":[...],"polls":[...]}}`
(`{"on":false}` on a real station), and `training_state` asks for it again.

## How the networks are kept apart

Separation does not rest on any one thing; each layer refuses on its own, so a mistake in one cannot leak
traffic.

1. **Separate directories, separate keys.** Before anything reads a path, Signum points `XDG_STATE_HOME`,
   `XDG_CONFIG_HOME`, `SIGNUM_KEY_DIR` and `SIGNUM_PAD_DIR` into the training directory (`state/`, `config/`).
   Every default path (the settings file, the transport key, the node key, the sync folders, the chat, the
   schedule, the station log) is then the training node's own; its keys are made fresh there. An explicit path
   option (`--sync-dir`, `--chat-dir`, `--key-dir`, `--pad-dir`, `--address-book`, `--station-log`, `--cal`,
   `--autocal-state`) must point inside the training directory or Signum refuses to start. The real station's
   files are never opened for writing; the only thing the switch changes is the `training` line of its settings
   file.
2. **The link handshake.** A training node's TCP preamble carries flag bit 3 and the network name, and the
   name is mixed into the Noise prologue. A real station and a training node, or two training networks, refuse
   each other at the preamble with the reason in both logs ("the other station is a TRAINING station (network
   class1): a real station never links with training"); a Signum that predates training mode fails the
   handshake anyway, because the prologues differ.
3. **Signed network tags.** Every bundle a training node makes carries tag 8, `net` = the network name, inside
   its signature; every node record carries `"net"` in both its signed envelope and its body. A station takes in
   only bundles and records of its own network (a real station: those with none): anything else is moved to
   `bad/` with an event saying why. Removing or changing the tag breaks the signature. A real station's bundles
   and records are byte for byte what they were before training mode existed.
4. **No radio, structurally.** In training the audio loop is never entered (the modem is not run at all:
   Signum runs only its GUI, sync, bundles, transports, MQTT and metrics), and the radio options (`--alsa`,
   `--audio-in/--audio-out`, `--ptt`, `--rig-freq`, `--own-rigctld`, `--rig-mode/--rig-power`, `--gps`,
   `--sound-once`, `--tune-tone`, `--det-ctl`) are ignored with a line in the log. Underneath that, each layer
   that could reach a radio refuses by itself in training: the sound card (`open_pcm` aborts the program), the
   PTT, rigctld (own, `--rig-freq`, `--rig-mode`), gpsd, Dire Wolf (`--agw`) and VARA (`--vara-modem`). The
   IC-7300/FT-891/FT-817 set-up commands, the GUI's IC-7300 requests, `connect`, `chat_call`, the scheduler and
   a sync over the radio link are refused. The pty, telnet, VARA-host and ARDOP-host interfaces (which let a
   program key the radio) are off. `--gw-mail` is refused (it would send real mail).
5. **Marked output.** A delivered training message starts with `TRAINING (network NAME): not real traffic`; a
   form CSV export starts with the same line (and the `form_csv` event says `"training"`); the GUI's banner is
   printed with every page.
6. **MQTT under its own topic.** A training node with `--mqtt` publishes everything under
   `training/NAME/` (for example `training/class1/signum/trn1/state`), never under the real station's topics, so
   dashboards and rules reading the real topics never see training traffic.

## Links: simulated transports

Training nodes link over TCP (`--tcp-listen internet:...`, encrypted, exactly as `internet` links), and the
address book says what each link **pretends to be**:

```
# ~/.local/state/signum-training/class1/config/signum/address-book
TRN2 sim-hf 127.0.0.1:8901
TRN3 sim-vara-fm 10.0.0.7:8900 hours=06-22
TRN4 sim-vhf 127.0.0.1:8903 fail=0.2
```

| Kind | Shown as | Speed (real) | Call set-up | Latency per burst |
|---|---|---|---|---|
| `sim-hf` | HF (simulated) | 120 B/s | 25 s | 2 s |
| `sim-vhf` | VHF packet 1200 (simulated) | 125 B/s (Dire Wolf, measured) | 4 s | 0.6 s |
| `sim-vara-fm` | VARA FM (simulated) | 800 B/s (VARA's figure, not measured here) | 6 s | 0.4 s |

The shaping layer (`src/transport/sim.hpp`) sits on the sending side of each link: a call takes the set-up
time before the caller sees it connected, data goes at the speed, each 256-byte burst arrives after the
latency. The speed dial divides all three: `real` is the table, `fast` 20 times faster (a 12 kB form library
over HF: 127 s real, 6 s fast), `instant` no shaping at all. The routing, the ETAs, the contact history and the
node records all see the simulated kind, which counts as RF (never as the internet), with the router's prior
speed and set-up time scaled the same way.

Options per address-book line: `hours=H-H[,H-H]` (UTC; `22-04` wraps midnight): outside them a call finds "no
answer", like a band that is closed; `fail=P`: that share of calls fail (poor conditions). Only `internet` and
the `sim-*` kinds are allowed in training; a real station refuses `sim-*` lines.

**Moving traffic by itself.** A training node has no scheduler (it drives a radio), so it syncs on its own: a
neighbour with something queued for it is called within seconds; every neighbour is called every 15 minutes
at real speed (45 s at fast, 20 s at instant) to collect what it holds; a failed call is retried after 5-15 s
(random, so two nodes calling each other at once do not repeat it in step). A sync can still be started by hand
from the Sync tab. The network's own clocks follow the dial too: a node reissues its record after a change at
most every 600 s divided by the factor (30 s at fast, 5 s at instant), and a bundle with no custody or receipt
is sent again after at least the same.

Relays (`--relay-offer`, `--relay-use`) work between training nodes as between real stations; a relay serving a
training network must itself be a node of that network (the handshake refuses anything else).

## Many nodes on one computer: `signum-training`

```
signum-training start --dir ~/class --nodes 6 --topology ring --speed fast
signum-training start --dir ~/class --scenario exercise.json
signum-training status --dir ~/class
signum-training dark   --dir ~/class TRN3 on        # TRN3 goes dark (no calls in or out); "off" brings it back
signum-training link   --dir ~/class TRN1 TRN2 down # that link fails (both ends); "up" restores it
signum-training send   --dir ~/class TRN1 TRN4 "meet at 1400"
signum-training stop   --dir ~/class
```

`start` runs N nodes (`TRN1` ... `TRNn`, TRN1 labelled `@HQ`) on 127.0.0.1, node i with its GUI on
`--base-port`+i (default 8800) and its TCP listener on `--base-port`+100+i, each in `DIR/CALL/` (its training
directory and `signum.log`). It writes each node's address book for the topology (`chain`, `star`, `ring`,
`mesh`; links of `--kind`, default `sim-hf`), creates the sync folders, stores each node's transport key at its
neighbours (as if exchanged in person), sets labels and positions, and sends the scenario's forms and messages.
The state (ports, PIDs) is in `DIR/training.json`.

A scenario file:

```json
{"name": "class1", "speed": "fast",
 "nodes": [{"call": "TRN1", "labels": ["HQ"], "pos": "39.7392,-104.9903"},
           {"call": "TRN2", "pos": "35.0844,-106.6504"},
           {"call": "TRN3"}, {"call": "TRN4"}],
 "links": [{"a": "TRN1", "b": "TRN2", "kind": "sim-hf", "hours": "12-02"},
           {"a": "TRN2", "b": "TRN4", "kind": "sim-vhf"},
           {"a": "TRN1", "b": "TRN3", "kind": "sim-vara-fm", "fail": 0.1},
           {"a": "TRN3", "b": "TRN4", "kind": "sim-hf"}],
 "forms": [{"from": "TRN1", "file": "status-form.json", "to": ["TRN2", "TRN3", "TRN4"]}],
 "messages": [{"from": "TRN1", "to": "TRN4", "text": "exercise begins"}]}
```

A node may also have `"args": [...]` (more `signum` options) and `"precision"` (default `ll2`). A form is given
inline (`"form"`) or as a file beside the scenario (`"file"`).

## The instructor (`@instructor`)

**Built:** the instructor's controls are WebSocket requests on any training node, and the launcher wraps them:

| Request | What it does |
|---|---|
| `training_dark` `{"on": true\|false}` | the node goes dark: no call goes out, none is answered, links up are cut |
| `training_link` `{"peer": CALL, "up": true\|false}` | the simulated link to CALL fails (calls refused both ways, a link up is cut) or comes back |
| `training_state` | the training state, the dark flag, the links down, the next automatic syncs |
| `training_set` `{"action":"enter","name":N,"speed":S,"confirm":"TRAINING"}` / `{"action":"leave","confirm":"REAL"}` | the Training switch |

**Designed, not built:**

- An **instructor console**: one page that shows every node of the class (the launcher's `training.json`),
  their queues, the map, and buttons for the controls above; it would be a web page served by the launcher,
  talking to each node's WebSocket. The label `@instructor` would be a controlled label (nodes.md) granted to
  the instructor's node, so instructor commands could also travel as signed bundles of a new type
  (`train-ctl`) to nodes not on the same computer, each node obeying only a signature from the holder of the
  label in its own network.
- **Injects**: timed messages and forms from the scenario file (`"at": "+10m"`), and scripted failures (a node
  dark from minute 20 to 35, a link's `hours` changed), driven by the launcher's clock.
- **Scoring**: the times each form report and message took, read from the nodes' `bundle_list` and
  `form_results`, as a report for the debrief.
- **Changing a link's quality live** (`hours`, `fail`, the kind): today it is the address book, read at start
  (`transport_reload` re-reads it).

## atmos (documented only)

[atmos](https://github.com/jfrancis42/atmos) simulates an HF band (propagation per station pair from CCIR maps
and live ionosondes, fading, noise). Training mode does not use it. The way it would fit: a `sim-hf` link's
`hours` and `fail` would come from atmos's propagation between the two nodes' positions at the current (or a
scenario's) time, instead of fixed numbers, and the speed would follow its predicted SNR through the GQTor
speed ladder. That needs only a query per link pair every few minutes; the audio path of atmos (a real modem
over a simulated band) is the opposite of training mode's purpose (no modem at all) and is what
[signum-simplex --enable-hfsim](simulators.md) is for.

## What training mode does not do

- **No modem, so no radio-only features**: native chat (it runs over the radio link), soundings, the scheduler,
  the front panel's link lamps and the waterfall stay idle. The Chat tab is refused rather than simulated.
- **Not real speeds of everything**: only the three simulated kinds are shaped; the link's own TCP overhead and
  the sync protocol's turnarounds are the internet's, not HF's.
- **One topology per address book**: links are symmetric only if both ends list each other (the launcher does).
- **The GUI's Training switch restarts Signum**; under a service that is automatic, from a terminal it is not.
