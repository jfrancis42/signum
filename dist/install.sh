#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
# install.sh: install Signum from this release tarball (for a distribution without the .deb).
#   sudo ./install.sh [PREFIX]        install under PREFIX (default /usr/local)
#   sudo ./install.sh --uninstall [PREFIX]
# Needs, for signum-all and signum-modem, ALSA's library (alsa-lib / libasound2), Opus (libopus0 / opus) for RX-audio
# monitoring and setcap (libcap) for real-time priority; for every package zlib, liblzma, zstd (libzstd1 / libzstd: Signum's
# compression) and OpenSSL 3 (libssl3 / openssl-libs, on Fedora 45+ openssl3-libs). signum-comms (no HF modem) needs neither ALSA, Opus nor setcap.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
un=no
[ "${1:-}" = --uninstall ] && { un=yes; shift; }
prefix=${1:-/usr/local}
if [ "$prefix" = /usr ]; then etc=/etc; else etc=$prefix/etc; fi

if [ $un = yes ]; then
	rm -f "$prefix/bin/signum" "$prefix/bin/signum-start" "$prefix/bin/signum-loopback" "$prefix/bin/signum-loopback-default" "$prefix/bin"/signum-loopback-* "$prefix/bin/signum-gps-time-setup" "$prefix/bin/signum-training" "$prefix/bin/signum-release-sign" "$prefix/share/man/man1/signum.1.gz"
	rm -rf "$prefix/share/signum" "$prefix/share/doc/signum"
	rm -f "$etc/signum/calibration.conf"; rmdir "$etc/signum" 2>/dev/null || true
	echo "Signum removed from $prefix"
	exit 0
fi

mkdir -p "$prefix/bin" "$prefix/share/man/man1" "$prefix/share/doc" "$etc/signum"
install -m 755 "$here/usr/bin/signum" "$prefix/bin/signum"
[ -e "$here/usr/bin/signum-training" ] && install -m 755 "$here/usr/bin/signum-training" "$prefix/bin/signum-training"
[ -e "$here/usr/bin/signum-release-sign" ] && install -m 755 "$here/usr/bin/signum-release-sign" "$prefix/bin/signum-release-sign"
for s in signum-start signum-loopback-default signum-gps-time-setup; do
	[ -e "$here/usr/bin/$s" ] || continue          # (signum-comms has no modem to start or loop back)
	sed "s|^datadir=/usr/share/signum|datadir=$prefix/share/signum|" "$here/usr/bin/$s" > "$prefix/bin/$s"
	chmod 755 "$prefix/bin/$s"
done
# the external-modem loopback commands (packages with the comms layer): one engine and a link per modem
if [ -e "$here/usr/bin/signum-loopback-modem" ]; then
	sed "s|^datadir=/usr/share/signum|datadir=$prefix/share/signum|" "$here/usr/bin/signum-loopback-modem" > "$prefix/bin/signum-loopback-modem"
	chmod 755 "$prefix/bin/signum-loopback-modem"
	for l in "$here"/usr/bin/signum-loopback-*; do
		n=$(basename "$l")
		[ "$n" = signum-loopback-modem ] || [ "$n" = signum-loopback-default ] || [ "$n" = signum-loopback ] || ln -sf signum-loopback-modem "$prefix/bin/$n"
	done
fi
[ -e "$prefix/bin/signum-loopback-default" ] && ln -sf signum-loopback-default "$prefix/bin/signum-loopback"   # the old name still works
rm -rf "$prefix/share/signum" "$prefix/share/doc/signum"
cp -R "$here/usr/share/signum" "$prefix/share/signum"
cp -R "$here/usr/share/doc/signum" "$prefix/share/doc/signum"
sed -i "s|/usr/bin/signum|$prefix/bin/signum|; s|/usr/share/signum|$prefix/share/signum|" "$prefix/share/signum/examples/"*.service
# the software-update helper and its sudoers example (docs/md/updates.md) name this prefix's paths
for f in "$prefix/share/signum/signum-update-install" "$prefix/share/signum/examples/signum-updates.sudoers"; do
	if [ -e "$f" ]; then sed -i "s|/usr/bin/signum|$prefix/bin/signum|g; s|/usr/share/signum|$prefix/share/signum|g" "$f"; fi
done
install -m 644 "$here/usr/share/man/man1/signum.1.gz" "$prefix/share/man/man1/signum.1.gz"
if [ -e "$here/etc/signum/calibration.conf" ]; then          # (the packages with a modem: signum-comms has no sound card to calibrate)
	[ -e "$etc/signum/calibration.conf" ] || install -m 644 "$here/etc/signum/calibration.conf" "$etc/signum/calibration.conf"
else
	"$prefix/bin/signum" --version | head -1
	echo "Signum installed in $prefix (no HF modem in this package: no real-time priority needed)"
	exit 0
fi

if PATH="$PATH:/usr/sbin:/sbin" setcap cap_sys_nice,cap_ipc_lock+ep "$prefix/bin/signum" 2>/dev/null; then
	echo "Signum installed in $prefix, with real-time priority"
else
	echo "Signum installed in $prefix, WITHOUT real-time priority: install setcap (libcap) and run"
	echo "  sudo setcap cap_sys_nice,cap_ipc_lock+ep $prefix/bin/signum"
fi
"$prefix/bin/signum" --version | head -1
