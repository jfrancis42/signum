# The LCD front panel

![The LCD front panel on a 3.5" ILI9488 screen, during a P3 link to a Winlink gateway](../images/lcd.jpg)

`signum-panel` shows Signum's front panel on a 3.5" 480x320 LCD with an
ILI9488 controller on SPI, the kind sold for the Raspberry Pi. It draws the
GUI's panel cut down to that size, with the same look: glowing lamps, the
dot-matrix display in the GUI's own font, seven-segment readouts behind glass.
It can also show the same pixels in a browser page, so you can try it before
the screen arrives:

![The simulated screen during an encrypted P3 link (shown at twice its size)](../images/lcd.png)

It is a separate program, a client of Signum's WebSocket like the GUI and the
TUI. It cannot slow down the modem's audio, and if it stops, the modem goes on.
The panel needs the WebSocket on (`--ws`, the default `127.0.0.1:8770`).

## What it shows

| Where | What |
|---|---|
| top bar | your call, the **UTC** and **local** clocks (bright blue, a vintage VFD look, so they read at a glance), a **GPS** lamp when `--gps` is on (red: no GPS, yellow: a receiver but no lock, green: locked), the **CPU** lamp (green: keeping up, amber: busy, red blinking: starved; [the CPU health lamp](performance.md)), the **TNC** lamp (green: connected to Signum's WebSocket, red: not) |
| display | the GUI's two-line display: the link state (`---STBY---`, `CALL N0BBB`, `P3 N0BBB`) and `OUTGOING` / `INCOMING` during a call or link, your call in standby; `NO CONNECTION TO THE TNC` while Signum cannot be reached |
| Channel, Link | Free/Busy, Connect/Call, Send/Chg-over, Traffic/Error, TX: the GUI's lamps, lit by the same rules ([The front panel](gui.md#the-front-panel)) |
| RX audio | Low, OK, High/Clip ([Receive audio level](gui.md#receive-audio-level)) |
| Mode, level | the P1, P2, P3 and GQ lamps and the speed level each way: TX (what this station sends at) and RX (what the other station sends at); P1 shows 100 or 200. GQ lights while GQTor carries the link (P1-P3 go dark then), and TX/RX show the GQTor level: F1-F5 for the M-FSK floor (MF1-MF5), 5-14 for SL5-SL14 |
| Encryption | a build with encryption only: OFF, ON (no link), VERIFY, NO KEY (links refused), SETTING UP, NOT ENCRYPTED, ENCRYPTED with the SAS, VERIFIED (identity checked, data in clear), FAILED ([Encryption](encryption.md)) |
| readouts | link quality (%) and the frequency offset (Hz) during a link, and the CPU temperature (°C) with its lamp: amber from 70 °C, red from 80 °C (`--.-`: the computer has no sensor) |

Left out for the small screen: the link time, character counts and rates,
bytes to send, the received S/N, the radio's frequency, the tuning row, the
far-end and peer lamps, and every tab. The panel only shows: it has no
buttons yet.

## Trying it without the screen

```
tui/signum-panel --sim 8790                # then open http://127.0.0.1:8790/
tui/signum-panel --demo --sim 8790         # made-up states, one every 4 s, no Signum needed
```

The page shows the screen pixel for pixel, in the colours the ILI9488 can show
(6 bits a colour). Buttons scale it 1x, 2x, 3x or to **true size**: set the
slider so the bar measures 50 mm on your monitor, and the picture is the
real screen's size (73 x 49 mm), which is the honest test of whether the
text is big enough at your distance. Under the picture: how many bytes the
last update sent to the screen and how long that takes at 32 MHz.

`--sim 0.0.0.0:8790` serves the page to other computers, for a Pi with no
screen yet. Add Signum's address when it is not on the same computer:
`signum-panel --sim 8790 ws://10.1.1.5:8770/`. `--png FILE` writes one frame
as a picture and exits.

## Wiring

The pins, the checks to make on the board before powering it, the pins kept
free for touch and the first start: [The LCD: wiring and first start](display.md).

## Setting it up

1. Wire the screen and turn SPI on ([wiring and first start](display.md)).
2. Install Pillow and the fonts: `sudo apt install python3-pil fonts-dejavu-core`
   (the Signum `.deb` recommends both, so apt normally installs them).
3. Try it by hand:

   ```
   /usr/share/signum/tui/signum-panel --spi /dev/spidev0.0 --dc 24 --rst 25 --bl 18
   ```

   (`/usr/local/share/...` after `make install`.) The user needs to be in the
   `spi` and `gpio` groups (Raspberry Pi OS puts the first user in both).
4. Run it as a service. The `.deb` installs `signum-panel.service`, enabled
   but idle: it starts once `/etc/default/signum-panel` says where to draw.
   Set the options there, then restart it:

   ```
   PANEL_OPTS="--spi /dev/spidev0.0 --dc 24 --rst 25 --bl 18"
   ```

   ```
   sudo systemctl restart signum-panel
   ```

   It runs as the system user `signum-panel`, which the `.deb` creates and
   adds to the `spi` and `gpio` groups. systemd restarts it 2 s after it
   stops for any reason. When Signum stops, the panel shows NO CONNECTION
   and reconnects by itself. `--sim 0.0.0.0:8790` in the same line also
   serves the simulated screen to browsers on other computers, with or
   without `--spi`. After `make install` or the tarball, the unit is in
   `examples/`: copy it to `/etc/systemd/system/`, create the user, and write
   `/etc/default/signum-panel` yourself.

If the picture is wrong, see the table at the end of
[the first start](display.md#the-first-start).

## Options

| Option | Does |
|---|---|
| `URL` | Signum's WebSocket (default `ws://127.0.0.1:8770/`) |
| `--auth USER:PASS` | Signum's `--ws-auth` login |
| `--spi DEV` | drive the screen on this spidev (`/dev/spidev0.0`) |
| `--dc N`, `--rst N`, `--bl N` | the D/C, reset and backlight GPIOs (`--dc` is needed with `--spi`) |
| `--gpiochip DEV` | the GPIO chip (default: the one with the header's pins) |
| `--spi-hz HZ` | the SPI clock (default 32000000) |
| `--rotate 180`, `--rgb`, `--invert` | for modules that need them |
| `--sim [ADDR:]PORT` | serve the simulated screen (address default `127.0.0.1`) |
| `--png FILE` | write one frame and exit |
| `--demo [--step N]` | made-up states instead of Signum (one of them, 0-5) |
| `--fps N` | at most N frames a second (default 10) |

Only the parts of the screen that changed are sent: a clock tick is about
100 bytes, a whole screen 460,800 (115 ms at 32 MHz). Drawing a frame takes
about 8 ms on a Raspberry Pi 4 (about 2 s once, at the start).
