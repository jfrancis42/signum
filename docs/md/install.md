# Installing Signum

Signum is one C++17 program (`signum`) plus two shell scripts, a browser
GUI, a terminal front panel and a man page. Install a release package, or
build it from source (the rest of this page).

## Release packages

Each [release](https://github.com/jfrancis42/signum/releases) has ready-built
files for 64-bit x86 (`amd64`) and 64-bit ARM (`arm64`, a Raspberry Pi 4 or 5
with the 64-bit OS), in [three packages](#three-packages). Since 3.0.0-pre5 all three have
signing and encryption **built in and switched off** ([Signing](signing.md#the-switch)): out of the box nothing
they send over the air is signed or encrypted, exactly as the unsigned packages before them, until you switch it on
(`--encryption signing|verify|on`, the Configure tab's Encryption card). They carry **OpenSSL 3.5's libcrypto linked
in** (statically), so post-quantum encryption (X25519 + ML-KEM-768) works on every distribution below, Ubuntu
22.04 and Debian 12 (OpenSSL 3.0) included, and no package depends on the system's libssl. `signum --version`
names the OpenSSL it carries (`crypto: OpenSSL 3.5.10 ... (statically linked), post-quantum X25519+ML-KEM-768`).
The other side of linking it in: a distribution's OpenSSL security update does not reach Signum, so **a Signum
release is rebuilt when OpenSSL publishes a security fix**; keep the package up to date.

- **Debian 12 or later, Raspberry Pi OS (64-bit), Ubuntu 22.04 or later,
  Linux Mint 21 or later:** the `.deb`.

  ```
  sudo apt install ./signum-all_*_arm64.deb            # or _amd64; the modems only: ./signum-modem_*_arm64.deb; the network only: ./signum-comms_*_arm64.deb
  ```

  It installs `/usr/bin/signum` with real-time priority already set, the
  GUI, the man page, this documentation in `/usr/share/doc/signum`, and the
  example systemd units in `/usr/share/signum/examples` (not enabled).
- **Any other distribution** (Fedora, Arch, ...): the `.tar.gz`. It needs
  zstd, zlib and liblzma, plus ALSA's library, Opus and, for real-time priority, `setcap`
  (`signum-comms` needs none of the last three: it has no sound card or modem); OpenSSL is linked in. On Fedora:
  `sudo dnf install libzstd zlib xz-libs alsa-lib opus libcap`.

  ```
  tar xzf signum-*-linux-amd64.tar.gz
  sudo signum-*-linux-amd64/install.sh       # under /usr/local; --uninstall removes it
  ```

`SHA256SUMS` lists every file's checksum, and `gh attestation verify FILE
--repo jfrancis42/signum` checks that a file was built by the project's
release workflow. The `.debug` file holds the program's debug symbols, for a
backtrace from a crash. A 32-bit OS, and anything older than the systems
above, builds from source.

### Three packages

One code base, three programs, chosen when it is built (`./configure --profile=modem|all|comms`, [below](#configure-options)).
Pick the one that matches what the computer is for:

| Package | Files | What it is |
|---|---|---|
| `signum-modem` | `signum-modem_VERSION_ARCH.deb`, `signum-modem-VERSION-linux-ARCH.tar.gz` | **the HF modems and nothing else:** PACTOR-1/2/3 and GQTor, the browser GUI, the terminal front panel (TUI) and the LCD panel, rig control (PTT, the IC-7300/FT-891/FT-817 set-up, rigctld), and the host interfaces (the SCS pty, telnet, VARA and ARDOP servers for Pat and Winlink Express). No chat, no file sync, no network |
| `signum-all` | `signum-all_VERSION_ARCH.deb`, `signum-all-VERSION-linux-ARCH.tar.gz` | **everything**, as the `signum` package was: the modems, chat, file sync, messages and mail, forms, post offices, the network map and routing, internet and other transports, the scheduler, soundings and ALE, gateways, training mode |
| `signum-comms` | `signum-comms_VERSION_ARCH.deb`, `signum-comms-VERSION-linux-ARCH.tar.gz`, and for Windows (this package only) `signum-comms-VERSION-windows-x64.zip` ([Windows](#windows-signum-comms-only)) | **everything except the HF modems:** chat, file sync, messages and mail, bundles, forms, post offices, node records and the map, routing, gateways, the scheduler and training mode, over the transports that need no modem of ours: the internet (TCP, encrypted), AX.25 packet through Dire Wolf, and an external VARA FM/HF modem |

What `signum-comms` leaves out, because each of these needs the HF modems or the sound card: PACTOR and GQTor
(and so the Status tab, the Terminal tab, the command interpreter and its `pty`, telnet, VARA and ARDOP servers),
soundings and ALE, the tuning tone, the rig set-up for the IC-7300, FT-891 and FT-817, the terminal and LCD front
panels, the audio calibration, and everything that reads or writes audio. It links neither ALSA nor Opus, needs no
real-time priority and installs no `setcap`. The scheduler stays, but only its frequency-and-sync entries work: an
entry that would sound, tune or call over ALE is refused ("not available"). The Schedule tab hides its ALE card.
Options of the modems (`--alsa`, `--ptt`, `--mylevel`, `--telnet`, `--vara`, ...) are taken and ignored with a line
saying so, so a settings file written for `signum-all` still starts it.

What `signum-modem` leaves out: chat, file sync, bundles, messages, mail, forms, aliases, post offices, node records and
the map, routing, gateways, relays, the TCP, Dire Wolf and VARA-modem transports, soundings and ALE, the scheduler, and
training mode. Their options (`--chat-*`, `--sync-*`, `--sched*`, `--tcp-*`, `--agw`, `--vara-modem`, ...) are taken
and ignored; the API refuses their requests with "not in this build"; the GUI shows only Status, Configure,
Terminal and Log.

The three install `/usr/bin/signum` and the same documentation, so **only one can be installed at a time**: each `.deb`
conflicts with and replaces the other two, and all three replace the old package name **`signum`** (it was the full
suite: `signum-all` is its successor, and also *provides* `signum`). `apt install ./signum-comms_...deb` on a computer
with `signum-all` swaps it, settings and sync folders kept. All three are built with signing and encryption in and
the switch **off** ([Signing](signing.md#the-switch)): nothing they send over the air is signed or encrypted until it is
switched on, and internet links (`signum-all`, `signum-comms`) are always encrypted. In `signum-comms` the switch
stops at `signing` (`--encryption off|signing`): encryption on the air rides inside the HF modem's own links (PACTOR,
GQTor) and comms has none. It still holds the station key, known stations, pre-shared keys, rosters and the
readiness check ([Before the bad day](encryption-keys.md#before-the-bad-day)), and its internet links are
post-quantum. Building `signum-comms` yourself: `--profile=comms --enable-encryption` (as the package) or
`--enable-signing`. `signum-comms` also has no virtual
front panel in the GUI and no terminal or LCD front panel.
`signum --version` says on its second line which package it is (`build: signum-modem ...`, `signum-all`,
`signum-comms`), and the GUI's `hello` message carries `"build":{"profile":"modem|all|comms","modem":bool,"network":bool,...}`;
the GUI hides what the build does not have. Software updates over the network are off in all three ([Software updates](updates.md)).

### Windows (signum-comms only)

A Windows build exists for **`signum-comms` only** (3.0.0-pre3 on): `signum-comms-VERSION-windows-x64.zip` on the
[releases page](https://github.com/jfrancis42/signum/releases). Unzip it anywhere, edit your call sign into
`start-signum-comms.bat`, double-click it, and the browser opens the GUI at `http://127.0.0.1:8770/`. It needs 64-bit
Windows 10 version 1903 or later. `signum-comms.exe` is one statically linked program (no DLLs to install).

**It has no modems, and that is on purpose.** No PACTOR, no GQTor, no soundings or ALE, no sound card, no rig set-up
pages and no serial PTT. PACTOR-1/2/3 run a fixed ARQ cycle whose timing and audio turnaround ordinary Windows does
not guarantee, so a Windows P1/P2/P3 modem that stays reliably compatible with real SCS modems is very unlikely ever
to exist. GQTor sets its own, more forgiving timing, so a Windows GQTor modem is plausible in the future; nothing of it
is started. What the Windows package does is everything `signum-comms` does on Linux over the transports that need no
modem of ours: chat, file sync, messages and mail, bundles, forms, post offices, the map and routing, gateways, the
scheduler's frequency-and-sync entries, over the internet (encrypted TCP), rf-ip, AX.25 packet through Dire Wolf, an
external VARA FM/HF modem, and the external SCS modem transport (a COM port; see its documentation).

**How it was tested.** It is built with MinGW-w64 (UCRT) in MSYS2 by the release workflow on a GitHub Windows machine,
and the same job **starts it there**: `dist/windows/smoke-test.py` checks `--version`, the GUI page, the WebSocket
hello (`build.profile` `comms`) and syncs files between two copies over TCP on 127.0.0.1, including names Windows
cannot hold. No person has run it on a Windows desktop yet; please report what you find. The build was developed
against Wine on Linux, which is not Windows.

| What | Where on Windows |
|---|---|
| settings (`signum.conf`), keys, address book | `%APPDATA%\signum` (the program sets `XDG_CONFIG_HOME` to it, and `HOME` to `%USERPROFILE%`, when they are not set) |
| state: chat, schedules, positions, the node key | `%LOCALAPPDATA%\signum` (`XDG_STATE_HOME`) |
| the sync folders (a folder per station you sync with) | `%USERPROFILE%\signum` (3.0.0-pre5; `--sync-dir` changes it) |
| the synced folders | `--sync-dir` (the `.bat` uses `%USERPROFILE%\Signum-sync`) |

**File names in the sync.** Other stations see the real names; Windows cannot hold some of them. On the disk of a
Windows station, and only there, the name is translated and translated back on reading ([File sync: Windows file
names](sync.md#windows-file-names)): `< > : " / \ | ? *` and control characters become `%XX` (and `%` itself `%25`),
`CON`, `PRN`, `AUX`, `NUL`, `COM1-9`, `LPT1-9` (with any extension) and names ending in a dot or space are written
the same way, two names that differ only in case get a second disk name `name (2).ext`, and every such case is reported
in the sync log and the GUI. Paths longer than 260 characters work, and a file another program has open is retried at
the next sync and reported, never a failed sync.

**Left out.** HF modems and everything in the list above; `--enable-images` (no photo re-sizing); software updates
(off in every build); the IC-7300 set-up; serial PTT; a rigctld, if you want one, you run yourself
(`--sched-rig HOST:PORT`). Signing: from 3.0.0-pre5 the release is built like the Linux `signum-comms`
(`--enable-encryption`: signing, keys, rosters and the readiness check built in, the switch off; MSYS2's OpenSSL linked
statically). That Windows build is made and started only by the release workflow; it was not built by hand for
3.0.0-pre5. On Windows the readiness check does not judge the key folder's permissions (NTFS, not mode bits).

**Building it yourself** (MSYS2 UCRT64 shell: `pacman -S make zip mingw-w64-ucrt-x86_64-{gcc,pkgconf,openssl,zlib,xz,zstd}`):
`./configure --profile=comms --enable-encryption && make windows-zip` writes `out/signum-comms-VERSION-windows-x64.zip`. `./configure`
notices the MinGW compiler by itself. A cross build from Linux works the same with `CXX=x86_64-w64-mingw32-g++` and the
MinGW builds of the libraries.

## Packages by distribution

What Signum needs, for building it on any distribution.

### What each package is for

| What | Needed for | Debian, Raspberry Pi OS | Ubuntu, Linux Mint | Fedora | Arch Linux |
|---|---|---|---|---|---|
| C++17 compiler (g++ 12 or later recommended; `configure` accepts g++ 8+) | building | `g++` | `g++` | `gcc-c++` | `gcc` |
| GNU make | building | `make` | `make` | `make` | `make` |
| pkg-config | building (optional: `configure` finds the libraries without it too) | `pkg-config` | `pkg-config` | `pkgconf-pkg-config` | `pkgconf` |
| ALSA headers and library | building and running (sound; not for `--profile=comms`) | `libasound2-dev` | `libasound2-dev` | `alsa-lib-devel` | `alsa-lib` |
| Opus (libopus) | building and running (RX-audio monitoring; not for `--profile=comms`) | `libopus-dev` | `libopus-dev` | `opus-devel` | `opus` |
| zlib | building and running (the chat framing) | `zlib1g-dev` | `zlib1g-dev` | `zlib-devel` | `zlib` |
| liblzma (xz) | building and running (file sync compression) | `liblzma-dev` | `liblzma-dev` | `xz-devel` | `xz` |
| OpenSSL 3 (libcrypto) | building and running (the encrypted internet transport; also on-air encryption with `--enable-encryption`) | `libssl-dev` | `libssl-dev` | `openssl-devel` | `openssl` |
| zstd | building and running (Signum's compression between two Signums, every build since 3.0.0) | `libzstd-dev` | `libzstd-dev` | `libzstd-devel` | `zstd` |
| libjpeg | sync's radio-sized photo copies (only with `--enable-images`) | `libjpeg-dev` | `libjpeg-dev` | `libjpeg-turbo-devel` | `libjpeg-turbo` |
| libpng, libwebp, libheif | the same, for PNG, WebP and HEIC photos (optional: each is used when found) | `libpng-dev libwebp-dev libheif-dev libheif-plugin-libde265` | the same | `libpng-devel libwebp-devel libheif-devel` | `libpng libwebp libheif` |
| `setcap`, `getcap` | real-time priority (recommended) | `libcap2-bin` | `libcap2-bin` | `libcap` | `libcap` |
| `aplay`, `arecord`, `amixer`, `alsactl` | finding the sound card, checking levels, the mixer (recommended) | `alsa-utils` | `alsa-utils` | `alsa-utils` | `alsa-utils` |
| Python 3 | the terminal front panel, TUI (recommended; standard library only) | `python3` | `python3` | `python3` | `python` |
| Hamlib's `rigctld` | `--ptt rig` and rig control (optional) | `libhamlib-utils` | `libhamlib-utils` | `hamlib` | `hamlib` |
| websocket-client (Python) | the example shell client `ws-shell-example.py` (optional) | `python3-websocket` | `python3-websocket` | `python3-websocket-client` | `python-websocket-client` |

On Arch the headers come with the libraries; elsewhere the `-dev` / `-devel`
package pulls in the library itself. On a computer that only **runs** a
Signum built elsewhere, the libraries are enough (Debian 13:
`libasound2t64 libopus0 zlib1g liblzma5 libzstd1 libssl3t64`; Debian 12 and Ubuntu 22.04: `libasound2 libopus0 zlib1g liblzma5 libzstd1 libssl3`),
plus `libcap2-bin` and `alsa-utils`.

### One command per distribution

**Debian 12 or 13, Raspberry Pi OS (Bookworm, Trixie), Ubuntu 22.04 or
later, Linux Mint 21 or later (and LMDE 6):**

```
sudo apt install g++ make pkg-config libasound2-dev libopus-dev zlib1g-dev liblzma-dev libzstd-dev libssl-dev libcap2-bin alsa-utils python3
sudo apt install libhamlib-utils python3-websocket          # optional
```

**Fedora:**

```
sudo dnf install gcc-c++ make pkgconf-pkg-config alsa-lib-devel opus-devel zlib-devel xz-devel libzstd-devel openssl-devel libcap alsa-utils python3
sudo dnf install hamlib python3-websocket-client             # optional
```

**Arch Linux** (and derivatives such as Omarchy, Manjaro, EndeavourOS):

```
sudo pacman -S --needed gcc make pkgconf alsa-lib opus zlib xz zstd openssl libcap alsa-utils python
sudo pacman -S --needed hamlib python-websocket-client       # optional
```

**Encryption on the air is opt-in.** The commands above build without it: no
`--encryption...` / `--keygen` /
`--show-key` options, no `CRYPTO` subcommands but `STATUS` and `PLAINCOMPRESS`, no encryption settings keys, no Encryption
cards in the GUI and no key files. Everything else, plain links and Signum's compression between two Signums
(zstd, `--plaintext-compression`) included, is the same. OpenSSL is linked all the same: links over the internet ([Transports](transports.md)) are
always encrypted, whatever the build. To build on-air encryption in (off until switched on), as the release packages
are, run `./configure --enable-encryption` ([Encryption](encryption.md#building-with-it)); add
`--with-openssl=DIR` to link an OpenSSL 3.5 of your own in statically ([options](#configure-options)).
Encryption needs OpenSSL 3.5 or later, because post-quantum encryption comes with it
(Debian 13, Fedora 42, Arch; Ubuntu 24.04, Debian 12 and Raspberry Pi OS Bookworm have 3.0:
there, build OpenSSL 3.5 into its own prefix as [Encryption](encryption.md#post-quantum-encryption-pqc)
shows, or add `--no-pqc` for classical encryption only, which needs OpenSSL 3.0 or later). OpenSSL 3 is Apache-2.0, which may be combined
with Signum's GPL-3.0; the older OpenSSL 1.1.1 licence may not.

### Running Signum in a container (Docker, Podman)

The packages give `/usr/bin/signum` two file capabilities, `cap_sys_nice` and `cap_ipc_lock`, for real-time
priority. A container's default capability set does not include them, and the kernel then refuses to start a
program that carries them: Signum fails with "Operation not permitted" before it prints anything. Either allow
the two capabilities when you start the container:

```
docker run --cap-add=SYS_NICE --cap-add=IPC_LOCK ...     # podman run takes the same options
```

or remove them from the binary inside the image (`setcap -r /usr/bin/signum`); Signum then runs without
real-time priority, which is fine for tests but can drop audio on a busy machine. For a radio you also need the
sound card (`--device /dev/snd`) and the serial port (`--device /dev/ttyUSB0`) passed into the container.

### Real-time priority and the serial port on other distributions

The script's steps 2 and 3 are Debian-only; elsewhere do them by hand:
[Real-time priority](performance.md#real-time-priority) (the capabilities
that `make install` sets are enough on their own) and
[the CPU clock unit](performance.md#installing-the-cpu-clock-unit-signum-cpufreqservice).
Two differences to know:

- **Arch:** the serial ports belong to the group **`uucp`**, not `dialout`
  (`sudo usermod -aG uucp,audio $USER`). The package `realtime-privileges`
  creates a group `realtime` with real-time priority up to 98 and unlimited
  locked memory (checked in a container): `sudo pacman -S realtime-privileges && sudo usermod -aG
  realtime $USER`, then log in again.
- **Fedora:** the serial ports belong to `dialout`, as on Debian
  (`sudo usermod -aG dialout,audio $USER`).

### Checked how

| Distribution | How the lists above were checked |
|---|---|
| Debian 13 (Trixie), amd64 | a clean container (November 2026): both commands, `./configure` with and without encryption, a full build with encryption, `signum --version`; and the development build computer |
| Raspberry Pi OS Trixie, arm64 (Pi 4) | a full build on the Pi |
| Ubuntu 24.04, Linux Mint 22.1 | clean containers, as Debian 13 (g++ 13) |
| Fedora 45 | a clean container, as Debian 13 (g++ 16) |
| Arch Linux | a clean container, as Debian 13; and the development workstation (Omarchy) |
| Ubuntu 22.04, Linux Mint 21, LMDE 6, RHEL and its rebuilds, Manjaro, EndeavourOS | **not checked**. Ubuntu 22.04 and Mint 21 ship g++ 11 (`configure` accepts it; not built there) |

### What was installed on the development computers

Everything installed on the computers Signum was developed and tested on,
so that the same set-up can be repeated:

| Computer | Installed for Signum |
|---|---|
| Raspberry Pi 4, Raspberry Pi OS Trixie | `build-essential git libasound2-dev python3-websocket alsa-utils rsync`, plus `python3-numpy` and `chromium` (not used by Signum or its tests there); `linux-perf` (profiling); `libssl-dev libzstd-dev` (every build) and `libbrotli-dev zlib1g-dev` (only for a compression comparison, not needed); `libhamlib-utils`; the realtime group, limits file and CPU clock unit |
| Build computer, Debian 13 | `g++ make pkg-config libasound2-dev libzstd-dev alsa-utils python3-websocket libhamlib-utils`, Pat 1.0.0 (Pat's `.deb`), and for cross builds to the Pi `crossbuild-essential-arm64 libasound2-dev:arm64 libzstd-dev:arm64`. `libssl-dev` (every build); `direwolf` (the packet transport tests, over `snd-aloop`) |
| Workstation, Arch (Omarchy) | `gcc make pkgconf alsa-lib alsa-utils openssl zstd libcap python chromium hamlib python-websocket-client`; Pat (AUR `pat-bin`); Playwright 1.62 for Python (`pip install --user`), using the system Chromium |

### Memory for building

Compiling the modem can take close to 2 GB in one
compiler process. Build on a machine with 2 GB or more (or add swap and
accept a slow build, or cross-compile) and copy the program to a smaller
one. Running it takes far less: see [Hardware and performance](performance.md).

## Build

```
./configure
make
```

`make` builds `build/signum`. You can run everything straight from the
source tree (`./signum-start`, `./signum-loopback`); installing is optional.

Plain `make` works without `./configure` too, with the defaults below.

### configure options

`./configure` is a small hand-written shell script (not autotools). It checks
for a C++17 compiler and ALSA and writes `config.mk`, which the Makefile
reads.

| Option | Default |
|---|---|
| `--prefix=DIR` | `/usr/local` |
| `--bindir=DIR` | `PREFIX/bin` |
| `--datadir=DIR` | `PREFIX/share` (the GUI and TUI go to `DATADIR/signum`) |
| `--sysconfdir=DIR` | `PREFIX/etc` (`/etc` when the prefix is `/usr`) |
| `--mandir=DIR` | `DATADIR/man` |
| `--host=TRIPLET` | none; for a cross build, `CXX` then defaults to `TRIPLET-g++` |
| `--no-encryption` | the configure default: nothing sent over the air (HF, soundings, packet, VARA, rf-ip) can be signed or encrypted, and no signature is checked ([Signing](signing.md)); internet links are encrypted all the same. The switch `--encryption` takes only `off` |
| `--enable-signing` | node records, aliases, bundles, mail, receipts, forms, post-office grants, bulletins and soundings can be signed and checked over the air, once switched on (`--encryption signing`); nothing encrypted ([Signing](signing.md)) |
| `--enable-encryption` | no on-air encryption code, options, commands, settings or GUI controls (Signum's compression between two Signums is in every build); with this, encryption built in (off until switched on), post-quantum included (needs OpenSSL 3.5 or later), plus the keys, rosters and readiness check. Implies `--enable-signing`. The release packages are built so, all three profiles |
| `--with-openssl=DIR` | the system's libcrypto (dynamically linked, found with pkg-config); with this, OpenSSL's `libcrypto.a` from `DIR` (`DIR/include`, `DIR/lib` or `DIR/lib64`) linked in statically, as the release packages: build OpenSSL 3.5 with `./Configure no-shared no-dso no-engine no-docs no-tests no-apps --prefix=DIR --libdir=lib && make build_libs && make install_dev` |
| `--profile=all\|modem\|comms` | `all`: everything (the package `signum-all`). `modem`: the HF modems and their front ends only, no chat, sync or network (`signum-modem`). `comms`: everything except the HF modems, no ALSA or Opus needed (`signum-comms`). [Three packages](#three-packages). `--disable-network` is the old spelling of `--profile=modem`, `--enable-network` of `--profile=all` |
| `--enable-images` | the sync makes no radio-sized photo copies; with this, it does ([File sync](sync.md#radio-copies-of-photos)): needs libjpeg, and adds PNG, WebP and HEIC for each of libpng, libwebp and libheif it finds. Off by default, and in the released packages: one package built with it would not install on both Debian and Ubuntu (their libjpeg packages differ) |
| `--no-pqc` | with `--enable-encryption`: leave out post-quantum encryption, so OpenSSL 3.0 is enough. `--enable-pqc` is the same as `--enable-encryption` |
| `CXX=`, `CXXFLAGS=`, `LDFLAGS=`, `AR=` | `g++`, `-std=c++17 -O2 -g -Wall -Wextra -pthread` (`-O3` when the compiler targets arm64), none, `ar` (`TRIPLET-g++` / `TRIPLET-ar` with `--host`); also read from the environment |

`./configure --help` lists them. Cross-compiling for a Raspberry Pi (64-bit)
from an x86 machine, for example: `./configure --host=aarch64-linux-gnu`
(the ARM ALSA development files must be installed for the cross compiler).

## Install

```
sudo make install            # or: make install DESTDIR=/tmp/pkg  (packagers)
```

What goes where (with the default prefix `/usr/local`):

| What | Where |
|---|---|
| `signum`, `signum-start`, `signum-loopback` (Signum's own modem in the packages with a modem, the external modems in those with the comms layer), `signum-gps-time-setup` | `/usr/local/bin` |
| the browser GUI | `/usr/local/share/signum/www` |
| the TUI `signum-tui`, the LCD front panel `signum-panel` and the example client `ws-shell-example.py` | `/usr/local/share/signum/tui` |
| example systemd units `signum.service`, `signum-cpufreq.service`, `signum-panel.service` and others (not enabled) | `/usr/local/share/signum/examples` |
| a commented sample `calibration.conf` | `/usr/local/etc/signum` |
| the man page `signum.1` | `/usr/local/share/man/man1` |
| `README.md`, the licence (`COPYING`) and this guide (`docs/`) | `/usr/local/share/doc/signum` |

The program has the GUI's installed path built in. It also finds a `www/`
directory beside itself or in the current directory, so the build tree works
without installing; `--gui DIR` names another one.

The `.deb` uses `/usr` instead of `/usr/local`. It also installs and enables
`signum-panel.service` (in `/usr/lib/systemd/system`), with its options in
`/etc/default/signum-panel`. The service stays idle until that file sets
them ([The LCD front panel](lcd.md)).

`sudo make uninstall` removes everything `make install` put there. Your own
files under `~/.config/signum` and `~/.local/state/signum` are left alone.

## Real-time priority (do this once)

On a radio, Signum must answer the other station within a few milliseconds
of the right moment. It asks Linux for real-time scheduling for its audio
loop and its decoders. For that the program needs the file capabilities
`cap_sys_nice,cap_ipc_lock+ep`:

- `make` and `make install` set them by themselves when they run as root or
  can use `sudo` without a password. Otherwise they print the command, for
  example `sudo setcap cap_sys_nice,cap_ipc_lock+ep build/signum`.
- `make rt` sets them on the build tree's program and asks for your `sudo`
  password.
- With `DESTDIR` set, `make install` only prints a reminder: the package must
  set them. `NO_SETCAP=1` skips the step.

Rebuilding the program clears the capabilities; `make` sets them again when
it can. Details, the alternative without capabilities, and how to check that
it worked are in [Hardware and performance](performance.md#real-time-priority).

## An emoji font for the GUI

The Chat tab's [emoji picker](chat.md#emoji), and any emoji in a message received, are drawn with the emoji font of
**the computer whose browser shows the GUI**, which is not always the computer running Signum (a Raspberry Pi in the
shack, the GUI on a laptop). Signum ships no font. Without an emoji font, emoji show as empty boxes or blank squares;
the messages are still sent and received intact.

- **Windows 10 and 11, macOS, iPhone and iPad, Android, ChromeOS:** an emoji font is built in. Nothing to do.
- **Linux:** most desktop installs have one; a minimal or server install often does not. Install the Noto Color
  Emoji font:

| Distribution | Command |
|---|---|
| Debian, Ubuntu, Raspberry Pi OS, Linux Mint | `sudo apt install fonts-noto-color-emoji` |
| Fedora | `sudo dnf install google-noto-color-emoji-fonts` |
| Arch Linux, Manjaro, EndeavourOS, Omarchy | `sudo pacman -S noto-fonts-emoji` |
| openSUSE | `sudo zypper install google-noto-coloremoji-fonts` |

To check that a font is there: `fc-list | grep -i emoji` prints at least one line. After installing, close the
browser completely and start it again (an open browser does not see a new font); a long-running session may also want
`fc-cache -f`. The package names were checked on 2026-12-28 (Fedora 45, openSUSE Tumbleweed, Ubuntu 24.04, Arch).

## Next

[Getting started](getting-started.md): try Signum without a radio, then
with one.
