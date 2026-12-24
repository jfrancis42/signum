#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
# package.sh: build Signum once (prefix /usr, nothing signed or encrypted on the air) and make the release
# files for this computer's architecture in out/. Two packages (docs/md/install.md "Two packages"), one per run:
#   dist/package.sh [--variant=full]   the full suite, package `signum`:
#     signum_VERSION_ARCH.deb            Debian, Ubuntu, Mint, Raspberry Pi OS (64-bit)
#     signum-VERSION-linux-ARCH.tar.gz   any other distribution: unpack, sudo ./install.sh
#     signum-VERSION-linux-ARCH.debug    the program's debug symbols (gdb, crash reports)
#   dist/package.sh --variant=modem    the modem only, plus chat and file sync (./configure --disable-network),
#                                      package `signum-modem`: signum-modem_VERSION_ARCH.deb,
#                                      signum-modem-VERSION-linux-ARCH.tar.gz and .debug
# Both install /usr/bin/signum, so each .deb conflicts with and replaces the other. A run leaves the other
# variant's files in out/ alone, so the two runs fill one out/.
# Run from the source tree: dist/package.sh [--variant=V] [CXX=g++-12]. Needs dpkg-dev (dpkg-deb, dpkg-shlibdeps) and binutils.
# Cross build: dist/package.sh --host=aarch64-linux-gnu (a Raspberry Pi package from a PC; needs the
# cross compiler and binutils and the :arm64 -dev packages of ALSA, Opus, zlib, liblzma, zstd and OpenSSL; with
# --enable-encryption OpenSSL 3.5 or later).
# The binary finds its GUI next to itself (<bin>/../share/signum/www), so one build serves both.
set -eu
cd "$(dirname "$0")/.."
version=$(cat VERSION)
# a pre-release (2.0.0-pre1: git tags cannot hold "~") is 2.0.0~pre1 to Debian, so it sorts before 2.0.0
debversion=$(printf '%s' "$version" | sed 's/-/~/')
arch=$(dpkg --print-architecture)
objcopy=objcopy
variant=full
for a in "$@"; do
	case $a in
		--variant=*) variant=${a#*=} ;;
		--host=*) host=${a#*=}; objcopy=$host-objcopy
			case $host in aarch64-*) arch=arm64 ;; arm-*-gnueabihf) arch=armhf ;; x86_64-*) arch=amd64 ;; *) echo "package.sh: no Debian architecture known for $host" >&2; exit 1 ;; esac ;;
	esac
done
# --variant is ours, everything else goes to ./configure
cfg=
for a in "$@"; do case $a in --variant=*) ;; *) cfg="$cfg $a" ;; esac; done
case $variant in
	full)  pkg=signum;       other=signum-modem; net=
	       summary="HF data modem in software, with a store-and-forward network" ;;
	modem) pkg=signum-modem; other=signum;       net=--disable-network
	       summary="HF data modem in software (modem, chat and file sync only)" ;;
	*) echo "package.sh: --variant=full or --variant=modem" >&2; exit 1 ;;
esac
out=$PWD/out
stage=$PWD/out/stage
mkdir -p "$out"
rm -rf "$stage" "$out/deb" && mkdir -p "$stage"
rm -f "$out/${pkg}_${version}_"*.deb "$out/$pkg-$version-linux-"*

# --enable-signing / --enable-encryption build signing or encryption in (a private build: the release packages
# are built with neither, so nothing they send over the air is signed or encrypted; internet links always are)
crypto_note=" Nothing sent over the air is signed or encrypted; internet links are encrypted."
case " $cfg " in *" --enable-encryption "*) crypto_note=" Built with encryption." ;; *" --enable-signing "*) crypto_note=" Built with signing (nothing encrypted on the air)." ;; esac
[ "$variant" = modem ] && crypto_note=" Modem only: chat and direct file sync, no store-and-forward network (the full suite is the signum package).$crypto_note"
# shellcheck disable=SC2086
./configure --prefix=/usr $cfg $net
make clean >/dev/null
make -j"$(nproc)"
make install DESTDIR="$stage" prefix=/usr bindir=/usr/bin datadir=/usr/share sysconfdir=/etc mandir=/usr/share/man
# debug symbols in their own file (for crash reports), a stripped program in the packages
"$objcopy" --only-keep-debug --compress-debug-sections=zlib "$stage/usr/bin/signum" "$out/$pkg-$version-linux-$arch.debug"
"$objcopy" --strip-debug --add-gnu-debuglink="$out/$pkg-$version-linux-$arch.debug" "$stage/usr/bin/signum"
# the example units start the installed program
sed -i 's|/usr/local/bin/signum|/usr/bin/signum|; s|/usr/local/share/signum|/usr/share/signum|' "$stage"/usr/share/signum/examples/*.service
gzip -9n "$stage"/usr/share/man/man1/signum.1

# ---- .deb
deb=$out/deb
mkdir -p "$deb/DEBIAN"
cp -a "$stage"/. "$deb"/
mkdir -p "$deb/usr/share/doc/signum"
printf 'Signum, a P1/P2/P3 HF data modem in software.\nCopyright (C) 2026 Jeff Francis, N0GQ\nLicense: GPL-3.0-or-later (/usr/share/common-licenses/GPL-3)\n' > "$deb/usr/share/doc/signum/copyright"
# library dependencies from the binary (dpkg-shlibdeps wants a debian/control to read)
t=$(mktemp -d)
mkdir -p "$t/debian"
printf 'Source: signum\n\nPackage: signum\nArchitecture: any\n' > "$t/debian/control"
shlibs=$(cd "$t" && DEB_HOST_ARCH=$arch dpkg-shlibdeps -O "$deb/usr/bin/signum" | sed -n 's/^shlibs:Depends=//p')
rm -rf "$t"
size=$(du -sk "$deb" --exclude=DEBIAN | cut -f1)
cat > "$deb/DEBIAN/control" <<EOF
Package: $pkg
Version: $debversion
Architecture: $arch
Maintainer: Jeff Francis, N0GQ <https://github.com/jfrancis42/signum>
Installed-Size: $size
Depends: $shlibs, libcap2-bin, passwd
Recommends: python3, alsa-utils, python3-pil, fonts-dejavu-core
Suggests: pat, libhamlib-utils, chrony, gpsd
Conflicts: $other
Replaces: $other
Section: hamradio
Priority: optional
Homepage: https://github.com/jfrancis42/signum
Description: P1/P2/P3 $summary
 Signum turns a Linux computer with a sound card into an HF data modem for
 P1, P2 and P3 links. Host programs such as Pat (Winlink) use it through a
 virtual serial port as they would a hardware modem. Browser GUI, terminal
 front panel, a front panel for a 480x320 SPI LCD, telnet and a WebSocket API.$crypto_note
EOF
# the LCD front panel's service: installed and enabled, idle until /etc/default/signum-panel says where to draw
mkdir -p "$deb/usr/lib/systemd/system" "$deb/etc/default"
cp "$deb/usr/share/signum/examples/signum-panel.service" "$deb/usr/lib/systemd/system/"
cp dist/signum-panel.default "$deb/etc/default/signum-panel"
printf '/etc/signum/calibration.conf\n/etc/default/signum-panel\n' > "$deb/DEBIAN/conffiles"
cat > "$deb/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = configure ]; then
	# real-time priority: dpkg does not keep file capabilities, so set them here
	setcap cap_sys_nice,cap_ipc_lock+ep /usr/bin/signum 2>/dev/null ||
		echo "signum: setcap failed; Signum runs without real-time priority (docs: /usr/share/doc/signum/docs/md/performance.md)" >&2
	# the front panel's user, in the groups that own /dev/spidev* and /dev/gpiochip* where they exist
	getent passwd signum-panel >/dev/null ||
		useradd --system --user-group --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin signum-panel
	for g in spi gpio; do
		getent group $g >/dev/null && usermod -a -G $g signum-panel
	done
fi
if [ "$1" = configure ] || [ "$1" = abort-upgrade ] || [ "$1" = abort-deconfigure ] || [ "$1" = abort-remove ]; then
	if command -v deb-systemd-helper >/dev/null; then
		deb-systemd-helper unmask signum-panel.service >/dev/null || true
		# was-enabled is true on a first install, and keeps an admin's disable on upgrades
		if deb-systemd-helper --quiet was-enabled signum-panel.service; then
			deb-systemd-helper enable signum-panel.service >/dev/null || true
		else
			deb-systemd-helper update-state signum-panel.service >/dev/null || true
		fi
	fi
	if [ -d /run/systemd/system ]; then
		systemctl --system daemon-reload >/dev/null || true
		if command -v deb-systemd-invoke >/dev/null; then
			deb-systemd-invoke restart signum-panel.service >/dev/null || true
		fi
	fi
fi
# Migration: Signum now runs and supervises its OWN Hamlib rigctld (the radio set-up writes
# own-rigctld to radio-NAME.conf). Older set-ups ran a stand-alone rigctld service and/or a
# signum.service drop-in that started one; left in place they fight Signum's rigctld for
# 127.0.0.1:4532 (two processes on one serial port). Retire them. To go back to running
# rigctld yourself, remove own-rigctld from the radio config and re-enable your service.
if [ "$1" = configure ] && [ -d /run/systemd/system ]; then
	for u in rigctld-ft817 rigctld-ft891 rigctld-signum; do
		if systemctl cat "$u.service" >/dev/null 2>&1; then
			systemctl stop "$u.service" >/dev/null 2>&1 || true
			systemctl disable "$u.service" >/dev/null 2>&1 || true
			rm -f "/etc/systemd/system/$u.service"
			echo "signum: retired $u.service (Signum now runs rigctld itself; see /usr/share/doc/signum/docs/md/options.md, --own-rigctld)" >&2
		fi
	done
	for d in /etc/systemd/system/signum.service.d/*rigctld*.conf; do
		[ -e "$d" ] || continue
		rm -f "$d"
		echo "signum: removed obsolete signum.service drop-in $d" >&2
	done
	systemctl --system daemon-reload >/dev/null 2>&1 || true
fi
exit 0
EOF
cat > "$deb/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
if [ -d /run/systemd/system ] && [ "$1" = remove ] && command -v deb-systemd-invoke >/dev/null; then
	deb-systemd-invoke stop signum-panel.service >/dev/null || true
fi
exit 0
EOF
cat > "$deb/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
[ -d /run/systemd/system ] && systemctl --system daemon-reload >/dev/null || true
if [ "$1" = remove ] && command -v deb-systemd-helper >/dev/null; then
	deb-systemd-helper mask signum-panel.service >/dev/null || true
fi
if [ "$1" = purge ] && command -v deb-systemd-helper >/dev/null; then
	deb-systemd-helper purge signum-panel.service >/dev/null || true
	deb-systemd-helper unmask signum-panel.service >/dev/null || true
fi
exit 0
EOF
chmod 755 "$deb/DEBIAN/postinst" "$deb/DEBIAN/prerm" "$deb/DEBIAN/postrm"
dpkg-deb --root-owner-group --build "$deb" "$out/${pkg}_${version}_${arch}.deb"

# ---- tarball
name=$pkg-$version-linux-$arch
tb=$out/$name
mkdir -p "$tb"
cp -a "$stage"/. "$tb"/
cp dist/install.sh "$tb"/install.sh
chmod 755 "$tb"/install.sh
tar -C "$out" --owner=0 --group=0 -czf "$out/$name.tar.gz" "$name"

rm -rf "$stage" "$deb" "$tb"
ls -l "$out"
