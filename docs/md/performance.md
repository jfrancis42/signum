# Hardware and performance

P1, P2 and P3 are strict about time: every received packet must be decoded,
and our answer sent, within a fixed gap of the other station's packet. If the
computer is late, the packet counts as lost and is sent again, and the link
slows down. This page covers what computer you need and the three things
that keep Signum on time: real-time priority, the CPU clock and the CPU
health indicator.

The audio path's own delay (sound card buffers, a sound server, the radio) counts against the same
gap; how much of it Signum tolerates, and how to read yours from the log, is in
[How long an audio path Signum tolerates](radio-setup.md#how-long-an-audio-path-signum-tolerates).

## Minimum hardware

**The Raspberry Pi 4 is the slowest supported computer.** A Pi 3 or an
ESP32 is not supported.

<!-- Measured results: update this table when new measurements come in
     (e.g. a faster long P3 decode on the Pi 4). Keep "measured" and
     "not measured" apart. -->

| Computer | P1 | P2 | P3 | Measured how |
|---|---|---|---|---|
| **Raspberry Pi 4 Model B** (arm64, Debian 13, real-time priority, CPU clock held) | works | works | as **sender**: every level, long packets up to SL6. As **receiver**: every level, short and long packets up to SL6 (a long SL6 decode is done about 15 ms after the packet's last pulse, about 25 ms with a second station on the same Pi, against an answer due about 50 ms after it) | on the bench against a reference unit: P3 12,000 characters exact both ways, P2 (it sending) 12,000 exact, P1 (we sending) 9,525 exact in the run's time (all with version 0.4.0, when long packets as receiver stopped at SL4). Long SL6 as receiver: measured between two Signums on a second Pi 4 (20,000 characters exact in 40 s, long SL6 throughout), not yet against the reference unit; Signum's test suite passes there |
| **x86-64 laptop** (Intel Core i7-8550U, 4 cores / 8 threads) | all | all | all, short and long packets, SL6 | Signum's full test suite passes |
| Raspberry Pi 5, other x86 | not measured | | | expected to have more headroom than a Pi 4 |

GQTor on a Pi 4: every rung decodes; heavy static is the limit (see [GQTor on a Raspberry Pi 4](#gqtor-on-a-raspberry-pi-4)).

Measured 2026-11-15 (after version 0.4.0). On the Pi 4 the whole test suite passes. A computer slower
than that is handled by the adaptive CPU features (below): if its long decodes come late, Signum asks for
short packets above the level it can keep up with, and the link still reaches SL6 with short packets.
Two stations on ONE core each (a test, not a real set-up) still fall behind on a Pi 4 in P3. P2 keeps
up even then: two Signums on one Pi 4, each held to one core of its own, or both to the same core,
carried 3,000 characters exactly in 52.5 s (measured 2026-11-16).
As P2 sender on one core, every long packet's audio is ready at its start, also with the CPU clock left to
the governor (measured 2026-11-16 on the Pi 4, and at 600 MHz).

**Memory:** Signum itself peaks at about 17 MB resident during a P3 link
with the GUI on (measured on x86; expect 15-30 MB on ARM). A headless system
with Signum and Pat fits in about 150-250 MB, so any Pi 4 is comfortable,
including the 1 GB model. Building needs more: see [Installing](install.md).

**Recommendations:**

- Run headless (no desktop) on a small computer: it leaves the most CPU for
  the modem. Use the GUI from another computer's browser.
- Keep other heavy programs off the computer during links.
- Listen mode (on by default, as on the reference unit) runs a second decoder while idle, at
  normal priority below the modem's real-time work, and pauses during links. On a Raspberry Pi 4
  (2026-11-16, one idle Signum with real-time priority, 5 minutes per case, the CPU at ~0.85-1.5 GHz
  under the `ondemand` governor; figures in % of one core, scaled to 1.5 GHz): hearing noise, the
  station alone ~8.5 %, with Listen on ~28 % (the monitor ~20 %); hearing a recorded P3 link in
  noise, ~9-12 % against ~56-60 % (the monitor ~47 %); digital silence (a muted sound card) cost the
  monitor as much as a link until fix 272 (now no more than noise). `Listen 0` (`--listen off`) saves that, for a
  quieter, cooler computer; it changes nothing on the air.
- Set up real-time priority and the CPU clock unit (below).
- A Pi 4 needs a good power supply and cooling: the GUI shows the CPU
  temperature, amber from 70 °C, red from 80 °C.

## Real-time priority

With real-time priority Linux runs Signum's audio loop (and its decoders)
before ordinary programs, so a busy desktop or a background job cannot delay
an answer. Signum asks for it at start (SCHED_FIFO, and locked memory). It
works without it, but on a radio links are less reliable.

**Turning it on (one of):**

1. **File capabilities** (what `make` does): the program gets
   `cap_sys_nice,cap_ipc_lock+ep`.

   ```
   make rt                                              # the build tree's signum
   sudo setcap cap_sys_nice,cap_ipc_lock+ep /usr/local/bin/signum   # an installed one
   ```

   `make` and `make install` do this by themselves as root or with
   password-less `sudo`. Every rebuild or reinstall clears the capabilities,
   so set them again after one (`make` does when it can). They do not work
   on a filesystem mounted `nosuid` (some home directories and USB disks).

2. **A limit for your user**, without capabilities: create
   `/etc/security/limits.d/signum.conf` with

   ```
   youruser   -   rtprio    95
   youruser   -   memlock   unlimited
   ```

   (or `@audio` for everyone in the `audio` group), then **log out and in
   again** (or reboot): limits apply only to new log-ins. Signum's audio loop
   uses priority 80 and its decoders 20, so the rtprio limit should be at
   least 80. A lower limit still gives real-time priority, at the limit
   (decoders one below it), and the log says
   `[rt] real-time priority 40, not 80: the rtprio limit ...`. Without
   `memlock unlimited` Signum does not lock memory it allocates later (a
   small memlock limit would make that memory fail), and the log says so.
   For a systemd service, set `LimitRTPRIO=95` and `LimitMEMLOCK=infinity`
   in the unit instead.

**Checking it:**

- `getcap $(command -v signum)` (or `getcap build/signum`) shows
  `cap_ipc_lock,cap_sys_nice=ep`.
- Signum's log does **not** contain
  `[rt] no real-time priority (run with CAP_SYS_NICE / rtprio for the best timing)`.
- The GUI's Status tab, **Computer** card, does not list "no real-time
  priority" under **Here**.
- `chrt -p $(pidof signum)` shows `SCHED_FIFO` and priority 80.

Not needed on the loopback (`signum-loopback-default`), where there is no radio's
turnaround to meet.

**Measured (2026-12-16, two stations on the ALSA loopback sharing three
cores with busy loops):** with real-time priority, eight busy loops per
core, or busy loops at real-time priority 50 below the audio loop, left
P3 links clean (no late bursts, no underruns). Without it, four busy loops per
core cut P3's throughput to between 40 % and 100 % of normal (run to run) and
eight broke the link. Real-time priority is
the one thing that keeps a loaded computer on time.

## Late transmissions

A burst must start at its instant: P3 and GQTor answers are timed to the
other station's. What the log says when one is not:

- `TX burst queued 7.0 ms after its start: its first part not sent (a 230 ms burst, state 8)`:
  the decision to send came after the burst's start (usually its decode was
  late), so its leading part is left out. A few ms of a P3 answer's lead-in
  cost nothing.
- `TX audio not ready at its start: waited 15.6 ms`: the burst's audio, made
  on a decode worker, was not finished at its start, and the audio loop
  waited for it. **Since fix 290 it waits at most 25 ms per burst**
  (`TX_WAIT_MS`, 0 = without limit, as before) and then goes on:
  `... waited 25.1 ms, no longer (fix 290: ...)`. What is still not made by
  its time is not sent (the radio stays keyed, silent, fix 292); the rest of
  the burst goes out on time. Before, a
  starved worker held the audio loop for as long as it took (121 ms
  measured): a playback underrun, a capture stall, and the station's timing
  moved for the rest of the link.
- `P3: control-signal look not done by our next burst: the audio loop waited 9.5 ms for it`:
  the look for the other station's answer had to finish before our next
  packet could be chosen.
- `[slow] one sample's work took 38.0 ms on the audio loop (state 7, events 20)`:
  any one sample's work over 10 ms (`SLOW_TICK_MS`, 0 = off), with the
  station state and the events handled in it, to find what held the loop.

**GQTor codes are built before the audio starts (fix 291).** GQTor's error
correction codes take 0.01-0.9 s each to build. They were built in the
background, but the first one a station needed before the background reached
it was built on the audio loop: the Listen scanner's first look, a CALL and
a link's first burst each held the loop 35-530 ms (playback underruns at
start-up and at every first GQTor link, on an idle computer with real-time
priority). Now every code is built at start, on every core, before the audio
starts: about 1.6 s on three cores (`[gqtor] GQTor codes built in 1.6 s`),
longer on a Raspberry Pi. `GQTOR_LAZY_CODES=1` restores building them when
first needed.

## CPU clock

On a Raspberry Pi (and many other computers) the CPU clock drops when the
processor is idle, a Pi 4 down to 600 MHz, and takes time to come back up.
Between packets Signum is idle for a moment, so the clock drops just before
the next decode, and P3 decodes then come late at every level. On the air
this made links fall back to the lowest P3 level and time out, while the same
links with the clock held up were flawless.

So, with a sound card (`--alsa`), **while a link is up** (calling, setting up
or linked) Signum raises each CPU's minimum clock to its maximum, and puts
back the value it found in standby and whenever it stops. Nothing else is
changed.

| `--cpu-clock` | Effect |
|---|---|
| `auto` (default) | the clock at its maximum while a link is up |
| `max` | the clock at its maximum for as long as Signum runs |
| `off` | the clock left to the system |

**It needs permission.** Writing the minimum clock
(`/sys/devices/system/cpu/cpufreq/policy*/scaling_min_freq`) needs root, or a
file your group may write. Without it Signum logs once

```
[cpu] cannot hold the CPU clock up (... is not writable): ...
```

and leaves the clock alone. With it, the log says
`[cpu] CPU clock held at its maximum while a link is up (...)`.

### Installing the CPU clock unit `signum-cpufreq.service`

The example unit makes the minimum-clock files writable for one group at
every boot. It is installed to `/usr/local/share/signum/examples/` (in the
source tree: `dist/`), not enabled.

1. Pick the group Signum runs as. For yourself, your own user group (the
   output of `id -gn`); for the example service, `signum`.
2. Copy the unit and put that group in (the unit uses `signum`):

   ```
   sudo cp /usr/local/share/signum/examples/signum-cpufreq.service /etc/systemd/system/
   sudo sed -i 's/chgrp signum/chgrp YOURGROUP/' /etc/systemd/system/signum-cpufreq.service
   ```

3. Enable and start it:

   ```
   sudo systemctl daemon-reload
   sudo systemctl enable --now signum-cpufreq
   ```

4. Check: `ls -l /sys/devices/system/cpu/cpufreq/policy*/scaling_min_freq`
   shows the group with write permission, and Signum's next start logs
   `[cpu] CPU clock held at its maximum ...`.

Alternatives: set the CPU governor to `performance` yourself (the clock then
stays high all the time), or run with `--cpu-clock off` and accept the risk.

If Signum is killed with `kill -9` it cannot put the clock back: the
minimum stays at the maximum until you write it back or restart the
computer. On a computer without cpufreq (most x86 virtual machines) there is
nothing to do.

## CPU health: OK, BUSY, STARVED

One indicator tells you whether this computer keeps up with the audio and
the decodes, so you can stop other programs or move to a faster computer.
With `CPUadapt` on (the default) Signum also leaves some CPU-bound work out
while it is not OK ([below](#adaptive-cpu-features-cpuadapt)); otherwise it
changes nothing.

| State | Lamp | Meaning |
|---|---|---|
| **OK** | green | nothing late |
| **BUSY** | yellow | some things came late in the last minute: links may slow down |
| **STARVED** | red, blinking | many things came late: links fall back to low speed levels or drop |

**What counts as late:** playback underruns and capture stalls of the audio
loop, decodes not done in time or done with less than 8 ms to spare,
"computer back-off" steps (Signum lowering the P3 level because its decodes
are late), packets rescued from the SL1 decode, and transmit audio not ready
in time (by 15 ms or more). Each counts for about a minute, fading. One
isolated event is never an alarm, the first 20 s after start are ignored, and
the state does not flap.

**Where you see it:**

- the **Computer** lamp in the GUI's title bar (hover for the reason) and the
  Status tab's **Computer** card (State, Why, Here, What to do);
- `CPU OK|BUSY|STARVED` on the TUI's top line, with the reason and the advice
  below while it is not OK;
- the console command `CPULoad`
  (`*** CPU LOAD: STARVED  (3 playback underruns ...)  APPLIES HERE: ...`);
- one log line on every change, for example
  `[cpu] STARVED: 4 playback underruns (...), 2 late decodes in the last minute. ... What to do: ...`,
  and `[cpu] OK again ...` when it has been quiet.

**What to do when it is not OK:** Signum names the causes that apply on
this computer, from:

1. **Other programs** using the CPU ("other load (load average ... )"):
   find them with `top` and stop them.
2. **No real-time priority:** set it up ([above](#real-time-priority)).
3. **A CPU clock that cannot be held up** (or `--cpu-clock off`: Signum then leaves it to the governor and the
   health text says so): install
   [the CPU clock unit](#installing-the-cpu-clock-unit-signum-cpufreqservice)
   or set the governor to `performance`.
4. When none of these applies, the computer itself is too slow for what it
   is asked: use a faster one, or set `CPUadapt` (below) and Listen mode off.

It is measured only with a sound card (`--alsa`).

## Decoding and the back-off

As P3 receiver Signum must finish each packet's decode before its answer is due. When that fails because the
computer is too slow, Signum **backs off**: it caps the receive level it asks for (and the long-packet level, below)
so the decodes get shorter, holds the cap for at least 60 s (then 120, 240, 480 s for further caps of the same
link), and lifts it after it has kept up. The log says `P3: computer back-off: ..., not above SLn`.

A single late decode is not evidence of a slow computer: a scheduling stall (another process, a CPU clock change,
the audio loop woken late) delays one decode while the work itself took a few milliseconds, and a cap for that
makes the sender, which does not follow our level requests the way we hope, send packets we no longer try to decode.
So the back-off waits for **two late or thin decodes (less than 8 ms to spare) within 10 s**, about eight packet
cycles. A computer that is too slow is late on every packet and backs off after the second, within a few seconds.
A late decode within 2 s after an audio stall or a playback underrun (the audio loop lost time, from outside the
decode) is never counted. The first is logged,
`P3: late decode treated as a hiccup (...)`, and changes nothing; the back-off itself says
`P3: second late or thin decode within 10 s (...)` before it caps. The same rule guards the long-packet level
(`P3: long packets: ...` below). `P3_BACKOFF_OLD=1` restores the old rule (every late or thin decode caps at once,
the first hold 120 s). There is no setting for this in the program: the CPU health indicator above still counts a
hiccup as a late decode.

## Adaptive CPU features (`CPUadapt`)

Some features cost more computing than others; on a slow computer their
decodes may not be done in time, and every late decode is a lost packet. One
setting covers them all:

| Setting | Effect |
|---|---|
| `CPUadapt 1` (default; `--cpu-adaptive on`; GUI: **Adaptive**) | the features are used, and switched off level by level when this computer's decodes come late |
| `CPUadapt 0` (`--cpu-adaptive off`; GUI: **Off**) | never used: no retries spent finding the limit, for a computer known to be slow |

Two features follow it.

**Long packets as P3 receiver** (the
sender's 3.75 s cycle: about 5 % more throughput at the higher levels, more
at the lower ones). Signum times every long decode. One that is late at level
n stops long packets above level n - 1; one done with less than 8 ms to spare
stops them above level n. Above that level it asks for short packets, which at
the next level up carry more than long ones a level lower. What it learns
belongs to the computer, not to the link: it is kept from link to link while
Signum runs, and one level higher is tried again only after a link whose
long decodes all had at least 16 ms to spare.

The answer to `CPUadapt` (and the GUI's hint under the setting) shows how far
long packets are used on this computer, e.g.
`P3 LONG PACKETS AS RECEIVER: UP TO LEVEL 4 (THIS COMPUTER)`. The log says
`P3: long packets: ...` whenever it changes. As sender, Signum always sends
long packets when the other station asks for them.

**The CPU fallback: P3 packets tried at the expected level only.** As P3
receiver, Signum decodes each packet at the level it expects and, in case
the sender changed level on its own, at one or two others beside it (on a
Raspberry Pi 4 core each extra level costs 120-250 ms of timing search and
7-26 ms of decode per packet). While the CPU health is BUSY or STARVED, and
for a minute after it is OK again, Signum tries only the expected level as
long as packets decode there (no failure, no level request of its own in
flight). A packet the sender did send at another level then fails once,
and from the next one every level is tried again. Nothing changes while the
computer keeps up.

Measured on a Pi 4 with each of two stations on one core (a P3 link sending
bulk text, 90 s, four runs each way): the receiver's short-packet decodes
took 53-71 ms (mean, from launch) against 126-149 ms without the fallback;
it stepped back for late decodes 4 times a run against 6-7, and ended each
run OK where without the fallback it stayed STARVED. The characters delivered
were the same (the link ran at long SL4 either way).

When a fallback is used, the log says so once,
`[cpu] fallback on (CPUadapt): P3 packets tried at the expected level only`,
and `[cpu] fallback off ...` when it is no longer used; `CPULoad` lists it
after `FALLBACKS:`, and the GUI's Computer card shows it under **Fallback**.

Looked at and left as they are (measured on the Pi 4): the P1 caller's
answer search over the frequency-offset grid (at most 5.7 ms of an audio
period, well inside the playback cushion), the waterfall (0.4 % of a core
at its fastest, 40 rows a second), the P3 re-acquisition search after a
slip (as much work as the normal one, by design), the SL1 decode (it is
what keeps a starved link up, and runs below the other decodes), and
memory ARQ (it runs only on failed packets, not seen behind any late
decode). With `CPUadapt 0` none of this is done.

## GQTor on a Raspberry Pi 4

Measured 2026-12-23 by replaying recorded links (26 deterministic links, 52 stations, 5,831 receive looks: the
M-FSK floor MF1/MF2/MF3/MF5, OFDM clean 2-30 dB, residential 14, polar flutter 18, NVIS 10 and noisy urban
25 dB) through the GQTor receiver on ONE Pi 4 core (1.8 GHz, three cores busy, about 80 °C). The figure is decode
CPU over the link's air time on that core: under 1 keeps up on one core. A Pi 4 core decodes GQTor about as fast
as one core of the build VM under load.

| link | before | now (this release) |
|---|---|---|
| M-FSK floor MF1 / MF2 (either end) | 0.28-0.32 | 0.28-0.30 |
| MF3 | 0.17-0.18 | 0.14-0.15 |
| MF5 sender / receiver | 0.67 / 0.09 | 0.54 / 0.07 |
| OFDM clean 2-30 dB | 0.08-0.37 | 0.06-0.31 |
| polar flutter 18 dB | 0.27-0.34 | 0.23-0.31 |
| residential 14 dB, receiver | 0.69 (max 0.73) | 0.53 (max 0.58) |
| noisy urban 25 dB, receiver | 0.70-1.49 | 0.60-1.28 |
| NVIS 10 dB, receiver | 1.24 (max 1.56) | 0.90 (max 1.14) |

"Now" is without the near-miss second decode (`GQTOR_CPE_FB=2`, below), which adds 10-18 % on OFDM receivers
while the CPU health is OK. Every look decided the same as before on x86-64; on arm64 one look of the 5,831 moved (see below).

**What a Pi 4 does with GQTor:**

- **Every rung decodes on a Pi 4.** The M-FSK floor (MF1-MF5) and the OFDM rungs on clean, fading and moderate
  static use under a third of one core.
- **Heavy static (NVIS crashes, noisy urban) is the limit:** the busiest receiver needs more than one core
  single-threaded (up to 1.1-1.3). GQTor spreads the candidate rungs of a look over up to three threads
  (`GQTOR_PAR`), so one station on a four-core Pi keeps up; a look can still take several seconds there.
- **MF1/MF2 looks take 7-12 s** on a Pi core (looks for a whole 18 s frame); the same on the build VM, so it is
  the rung, not the Pi.
- **Idle**, two stations listening for GQTor calls on noisy-urban static: 273 / 216 % of a core before, 188 /
  171 % now (both stations together; clean channel: about 60 %).

**When the CPU health is not OK** (BUSY or STARVED, and for a minute after), GQTor leaves out its CPU-costly
extras ("GQTor decode extras left out" in `CPULoad` and the log): the near-miss second decodes, and the M-FSK
floor's GF(16) decoder stops at 40 iterations instead of 100 (`GQTOR_LEAN_NBIT`; about -14 % CPU on a floor link,
up to about 0.15 dB at the threshold on fading, 0.02 dB on white noise). The link keeps working; a faster computer
just decodes a little more. `GQTOR_LEAN_FORCE=1` turns that mode on for tests.

**The near-miss second decode** (`GQTOR_CPE_FB=2`, on by default): a block that failed but came near is decoded
again without the common-phase slope. Deterministic links: polar flutter 18 / 25 dB +6.1 / +2.1 %, residential
+2.1 %, clean and NVIS the same links. It costs 10-18 % decode CPU on OFDM receivers, none when the CPU health is
not OK.

**Decodes that cannot succeed are skipped** (2026-12-23, `GQTOR_MI_GATE=0.8` and `GQTOR_ACK_FIRST`, both on by default,
`=0` turns each off). Most of a GQTor link's decodes are of windows that hold no block (another rung, an ack, noise),
and each used to run every channel estimate x every codeword x 50 LDPC iterations to find that out. A codeword whose
soft bits hold under 0.8 code rates of information, and whose soft syndrome (scale-free, half an iteration of work)
is under 0.05, now counts as failed without the decoder; and a station sending data tries the short ACK first while
its peer's last decoded burst was one and no burst has failed since. The information alone was tried first and cost
the polar flutter preset 39 % of its throughput (its soft bits are far too small on blocks that decode), hence the
syndrome. Validated on the simulator: 16 deterministic link cases (clean 2-18 dB, quiet rural, residential, NVIS,
noisy urban, polar flutter) x 6 paired seeds, 14 on the polar flutter 25 dB and NVIS 15 dB cases. Throughput the same
link on 94 % of the runs; on polar flutter 25 dB the gate changed 5 of 14 seeds (-5.0 to +6.6 %, mean +0.3 %) and on
NVIS 15 dB the ack-first change 2 of 14 (+11 %, -14 %, mean -0.2 %): the decoder takes another path, in either
direction, not a loss on any channel. No corrupted delivery. CPU of the whole link (both stations, simulator and
driver): gate -22 %, ack first -15 %, both -27 % (-10 % on the M-FSK floor, -45 % at best on polar flutter 25 dB).

**Codeword feedback** (`GQTOR_CWFB=2`, off by default): the codewords of a block that decoded go back into the
demapper and channel estimate when the others failed; about +0.2 dB at SL8 on white noise, nothing measurable on
fading. It is left out while the CPU health is not OK (counted with the other second decodes), so a faster computer
can turn it on without risking a slow one.

**arm64 builds use -O3** (`./configure`'s default there; -O2 on x86-64, where -O3 gained nothing): GQTor decode
about -5 % CPU on the Pi 4 against -O2. On arm64 the last bits of the floating-point results depend on the build
(the compiler fuses multiply-adds where its inlining allows, and the Pi's maths library is not the PC's): of the
5,831 replayed looks, one decided differently between any two arm64 builds (a block decoded in one and not in the
other), also between two builds of the same code at -O2 and -O3. `-ffp-contract=off` did not make the Pi match
the PC and cost 4 %, so it is not used. On x86-64 every "same decisions" above is exact.
