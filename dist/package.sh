#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
# package.sh: build Signum once (prefix /usr; signing and encryption built in and OFF at run time until the user
# switches them on: --encryption, docs/md/signing.md) and make the release files for this computer's architecture in out/. Three packages (docs/md/install.md "Three packages"), one per run:
#   dist/package.sh --variant=all     (the default) everything, package `signum-all` (./configure --profile=all):
#     signum-all_VERSION_ARCH.deb            Debian, Ubuntu, Mint, Raspberry Pi OS (64-bit)
#     signum-all-VERSION-linux-ARCH.tar.gz   any other distribution: unpack, sudo ./install.sh
#     signum-all-VERSION-linux-ARCH.debug    the program's debug symbols (gdb, crash reports)
#   dist/package.sh --variant=modem   the HF modems only: no chat, no sync, no network (--profile=modem), package
#                                     `signum-modem`: signum-modem_VERSION_ARCH.deb, signum-modem-VERSION-linux-ARCH.tar.gz and .debug
#   dist/package.sh --variant=comms   everything but the HF modems (--profile=comms), package `signum-comms`:
#                                     signum-comms_VERSION_ARCH.deb, signum-comms-VERSION-linux-ARCH.tar.gz and .debug
# (--variant=full is the old name of all.) All three install /usr/bin/signum, so each .deb conflicts with and replaces
# the other two and the old package `signum` (which signum-all also provides). A run leaves the other variants' files
# in out/ alone, so three runs fill one out/.
# Run from the source tree: dist/package.sh [--variant=V] [CXX=g++-12]. Needs dpkg-dev (dpkg-deb, dpkg-shlibdeps) and binutils.
# Cross build: dist/package.sh --host=aarch64-linux-gnu (a Raspberry Pi package from a PC; needs the
# cross compiler and binutils and the :arm64 -dev packages of ALSA, Opus, zlib, liblzma, zstd and OpenSSL; with
# --enable-encryption OpenSSL 3.5 or later).
# The release (.github/workflows/release.yml): dist/package.sh --variant=V --with-openssl=DIR CXX=g++-12, DIR an OpenSSL
# 3.5 built with no-shared, so libcrypto is linked in statically: post-quantum on every distribution, no libssl in
# Depends. Without --with-openssl the system's libcrypto is used (3.5 or later for post-quantum, else add --no-pqc).
# --no-encryption (or --enable-signing) makes the old unsigned (or signing-only) package.
# The binary finds its GUI next to itself (<bin>/../share/signum/www), so one build serves both.
set -eu
cd "$(dirname "$0")/.."
version=$(cat VERSION)
# a pre-release (2.0.0-pre1: git tags cannot hold "~") is 2.0.0~pre1 to Debian, so it sorts before 2.0.0
debversion=$(printf '%s' "$version" | sed 's/-/~/')
arch=$(dpkg --print-architecture)
objcopy=objcopy
variant=all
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
[ "$variant" = full ] && variant=all
case $variant in
	all)   pkg=signum-all;   others="signum-modem, signum-comms"
	       summary="HF data modem in software, with a store-and-forward network and chat" ;;
	modem) pkg=signum-modem; others="signum-all, signum-comms"
	       summary="HF data modem in software (the modems only: no chat, file sync or network)" ;;
	comms) pkg=signum-comms; others="signum-all, signum-modem"
	       summary="store-and-forward network and chat over the internet and packet (no HF modem)" ;;
	*) echo "package.sh: --variant=all, modem or comms" >&2; exit 1 ;;
esac
out=$PWD/out
stage=$PWD/out/stage
mkdir -p "$out"
rm -rf "$stage" "$out/deb" && mkdir -p "$stage"
rm -f "$out/${pkg}_${version}_"*.deb "$out/$pkg-$version-linux-"*

# The tier (docs/md/signing.md): --enable-encryption unless the command line names one (since 3.0.0-pre5 the release
# packages have signing and encryption built in, OFF at run time until switched on; internet links always encrypted)
case " $cfg " in *" --enable-encryption "*|*" --enable-signing "*|*" --no-encryption "*|*" --disable-encryption "*) ;; *) cfg="$cfg --enable-encryption" ;; esac
crypto_note=" Nothing sent over the air is signed or encrypted; internet links are encrypted."
case " $cfg " in
	*" --no-encryption "*|*" --disable-encryption "*) ;;
	*" --enable-encryption "*) crypto_note=" Signing and encryption are built in and OFF until switched on (--encryption, the GUI's Encryption card): until then nothing sent over the air is signed or encrypted. Internet links are always encrypted." ;;
	*" --enable-signing "*) crypto_note=" Signing is built in and OFF until switched on (--encryption signing); nothing is encrypted on the air. Internet links are always encrypted." ;;
esac
case " $cfg " in *" --with-openssl="*) crypto_note="$crypto_note OpenSSL's libcrypto is linked in (post-quantum on every distribution); a release is rebuilt when OpenSSL publishes a security fix." ;; esac
case $variant in
	modem) crypto_note=" The modems only: no chat, file sync or network (everything is signum-all, the network without the modems is signum-comms).$crypto_note" ;;
	comms) crypto_note=" No HF modem: PACTOR, GQTor and the sound card are in signum-all and signum-modem.$crypto_note" ;;
esac
# shellcheck disable=SC2086
./configure --prefix=/usr $cfg --profile=$variant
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
printf 'Signum (%s).\nCopyright (C) 2026 Jeff Francis, N0GQ\nLicense: GPL-3.0-or-later (/usr/share/common-licenses/GPL-3)\n' "$pkg" > "$deb/usr/share/doc/signum/copyright"
# library dependencies from the binary (dpkg-shlibdeps wants a debian/control to read)
t=$(mktemp -d)
mkdir -p "$t/debian"
printf 'Source: signum\n\nPackage: signum\nArchitecture: any\n' > "$t/debian/control"
shlibs=$(cd "$t" && DEB_HOST_ARCH=$arch dpkg-shlibdeps -O "$deb/usr/bin/signum" | sed -n 's/^shlibs:Depends=//p')
rm -rf "$t"
size=$(du -sk "$deb" --exclude=DEBIAN | cut -f1)
case $variant in
	comms) depends_extra=""; recommends="gpsd, chrony"; suggests="direwolf, gpsd" ;;
	*) depends_extra=", libcap2-bin, passwd"; recommends="python3, alsa-utils, python3-pil, fonts-dejavu-core"; suggests="pat, libhamlib-utils, chrony, gpsd" ;;
esac
case $variant in
	comms) desc=" Signum without its HF modems: chat, file sync, messages and mail, forms, post offices, the network
 map and routing and the scheduler, over the internet (encrypted), AX.25 packet through Dire Wolf and an external VARA
 modem. Browser GUI and a WebSocket API. No sound card, no radio, no PACTOR or GQTor." ;;
	modem) desc=" Signum turns a Linux computer with a sound card into an HF data modem for P1, P2, P3 and GQTor
 links. Host programs such as Pat (Winlink) use it through a virtual serial port as they would a hardware modem.
 Browser GUI, terminal front panel, a front panel for a 480x320 SPI LCD, telnet and a WebSocket API. Nothing else:
 no chat, no file sync, no network." ;;
	*) desc=" Signum turns a Linux computer with a sound card into an HF data modem for P1, P2, P3 and GQTor
 links, and adds chat, file sync and a store-and-forward network (messages, mail, forms) over HF, the internet and
 packet. Host programs such as Pat (Winlink) use it through a virtual serial port as they would a hardware modem.
 Browser GUI, terminal front panel, a front panel for a 480x320 SPI LCD, telnet and a WebSocket API." ;;
esac
cat > "$deb/DEBIAN/control" <<EOF
Package: $pkg
Version: $debversion
Architecture: $arch
Maintainer: Jeff Francis, N0GQ <https://github.com/jfrancis42/signum>
Installed-Size: $size
Depends: $shlibs$depends_extra
Recommends: $recommends
Suggests: $suggests
Conflicts: $others, signum
Replaces: $others, signum
Section: hamradio
Priority: optional
Homepage: https://github.com/jfrancis42/signum
Description: Signum, $summary
$desc$crypto_note
EOF
# signum-all is the successor of the old package `signum`, so it also provides it
[ "$variant" = all ] && sed -i '/^Replaces:/a Provides: signum' "$deb/DEBIAN/control"
# the LCD front panel's service (the packages with a modem): installed and enabled, idle until /etc/default/signum-panel says where to draw
if [ "$variant" != comms ]; then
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
fi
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
