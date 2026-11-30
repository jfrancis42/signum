# The LCD: wiring and first start

How to connect a 3.5" 480x320 ILI9488 SPI screen to a Raspberry Pi for
[the LCD front panel](lcd.md), and how to bring it up the first time. The
program, its options and the service are on that page; this one is the
hardware.

## The module

These modules are sold under many names, often with a resistive touch screen
(an XPT2046 controller) and an SD card slot on the same board. The panel uses
only the screen. Its pins, without the touch and SD pins:

| Pin | Is |
|---|---|
| VCC | power, 3.3 V or 5 V (see below) |
| GND | ground |
| CS | chip select: the screen listens while it is low |
| RESET | hardware reset, active low |
| DC/RS | data or command: tells the screen whether a byte is a command or pixels |
| SDI (MOSI) | data from the Pi |
| SCK | the SPI clock |
| LED | the backlight |
| SDO (MISO) | data from the screen; not used |

## Wiring

The screen goes on the Pi's SPI0 bus (`/dev/spidev0.0`). The other three
pins can be any free GPIOs. The ones below keep almost everything on header
pins 17 to 24, and they are the ones the examples and the service's
comments use.

| Display pin | Pi | Header pin |
|---|---|---|
| VCC | 5 V (3.3 V without a regulator, below) | 2 or 4 (3.3 V: 17) |
| GND | GND | 20 (or 6, 25) |
| CS | GPIO 8 (CE0) | 24 |
| RESET | GPIO 25 | 22 |
| DC/RS | GPIO 24 | 18 |
| SDI (MOSI) | GPIO 10 | 19 |
| SCK | GPIO 11 | 23 |
| LED | GPIO 18 (or 3.3 V, below) | 12 (3.3 V: 1) |
| SDO (MISO) | not connected | |

With these pins, the panel's options are
`--spi /dev/spidev0.0 --dc 24 --rst 25 --bl 18`. `--dc`, `--rst` and `--bl`
take GPIO numbers, not header pin numbers.

Two pins can be left out. RESET can be tied to 3.3 V instead of a GPIO:
leave out `--rst` and the panel resets the screen with a command. LED can be
tied to 3.3 V instead: the backlight is always on, and you leave out `--bl`.

Tested on a Raspberry Pi 4 with a red 3.5" module marked `HSD035577B3`,
wired as above with LED tied to 3.3 V. It needed none of `--rotate`, `--rgb`
or `--invert`, and runs at the default clock of 32 MHz.

## Look at the board before powering it

These points describe these modules in general. Check them on your board.

- **VCC.** Most boards have a small 3.3 V regulator near the VCC pin (a
  three-pin part, often marked `662K`). With one, use 5 V, which spares the
  Pi's 3.3 V supply. Without one, use 3.3 V. The signal pins take 3.3 V logic
  either way, which is what the Pi's pins give.
- **LED.** On most boards the LED pin drives a small transistor (three pins,
  often marked `J3Y`) that switches the backlight. Then a GPIO can drive it,
  and GPIO 18 can dim it later with PWM. If the LED pin goes straight to the
  backlight through a resistor, it draws more current than a GPIO should
  supply. Wire it to 3.3 V instead. If you cannot tell, use 3.3 V for the
  first start.
- **SDO.** Leave it unconnected, even with touch planned. The ILI9488 keeps
  driving that line when it is not selected, so a touch controller sharing
  MISO could not answer. Touch gets its own MISO wire (below).
- **Wire length.** Keep the wires short, 15 cm or less. 32 MHz SPI on long
  jumper wires gives a noisy or striped picture. `--spi-hz 16000000` cures it
  at half the speed.

## Pins kept free for touch

A touch Disconnect button is planned. The touch controller shares the bus
with the screen, so keep these free:

| Touch pin | Pi | Header pin |
|---|---|---|
| T_CLK | GPIO 11 (shared with SCK) | 23 |
| T_DIN | GPIO 10 (shared with SDI) | 19 |
| T_DO | GPIO 9 (MISO) | 21 |
| T_CS | GPIO 7 (CE1) | 26 |
| T_IRQ | a free GPIO, probably GPIO 23 | 16 |

## The first start

1. Turn SPI on. Uncomment `dtparam=spi=on` in `/boot/firmware/config.txt`
   (or use `raspi-config`, Interface Options, SPI), then reboot. Rebooting
   stops Signum and Pat until the Pi is back up. Afterwards `/dev/spidev0.0`
   exists.
2. Set the panel's options in `/etc/default/signum-panel`. Keep the
   simulated screen as well, to compare the two:

   ```
   PANEL_OPTS="--spi /dev/spidev0.0 --dc 24 --rst 25 --bl 18 --sim 0.0.0.0:8790 ws://127.0.0.1:8770/"
   ```

3. `sudo systemctl restart signum-panel`, then
   `journalctl -u signum-panel -n 20` for errors.
4. Compare the screen with `http://PI:8790/`.

| You see | Do |
|---|---|
| upside down | add `--rotate 180` |
| red and blue swapped | add `--rgb` |
| colours inverted (a white panel) | add `--invert` |
| noise, stripes, a frozen picture | a lower clock, `--spi-hz 16000000`; shorter wires |
| nothing, backlight on | check DC/RS and CS; without `--rst`, RESET must be tied to 3.3 V |
| nothing, backlight off | check VCC and GND; with `--bl`, check LED; try LED on 3.3 V |
| `Permission denied` on `/dev/spidev0.0` or `/dev/gpiochip0` in the log | the user is not in the `spi` and `gpio` groups (the `.deb` adds `signum-panel` to both; after `make install`, add your user) |
| `No such file` for `/dev/spidev0.0` | SPI is off: step 1 |
