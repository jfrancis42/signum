# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Jeff Francis, N0GQ
# signum: the P1/P2/P3 modem behind the classic host-mode interface (README.md)
# ./configure writes config.mk; without it these defaults apply
-include config.mk
CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -g -Wall -Wextra -pthread
# CXXFLAGS_EXTRA: appended to the flags (e.g. make CXXFLAGS_EXTRA=-g0 for a build without debug info, as on the
# build VM, whose /build is a small tmpfs)
CXXFLAGS += $(CXXFLAGS_EXTRA)
CRYPTO   ?= no
SIGNING  ?= no
# The profile (./configure --profile=, docs/md/install.md "Three packages"): one code base, three programs.
#   all   (default) the HF modems and the whole network: the package signum-all
#   modem the HF modems with their front ends and host interfaces, and no chat, no file sync, no network
#         (SIGNUM_NO_NETWORK: src/sync, src/transport are not built, the front end has no chat, sync or scheduler):
#         the package signum-modem
#   comms everything but the HF modems (SIGNUM_NO_MODEM: src/modem/signum/*.cpp, the modem's station core and its
#         host interfaces are not built; src/comms_main.cpp and src/comms_core.hpp stand in for them): the package
#         signum-comms
PROFILE  ?= all
PQC      ?= no
# Windows (docs/md/install.md "Windows (signum-comms only)"): ./configure with a MinGW-w64 compiler (an MSYS2 UCRT64
# shell, or a cross compiler) sets WINDOWS = yes. Only the comms profile builds there: no HF modem, no sound card, no
# serial rig set-up (SIGNUM_NO_RIG), and the operating system's calls go through src/os_compat.hpp (forced in with -include).
WINDOWS  ?= no
ifeq ($(WINDOWS),yes)
ifneq ($(PROFILE),comms)
$(error the Windows build is signum-comms only: ./configure --profile=comms)
endif
EXE      := .exe
WIN_DEFS := -DSIGNUM_NO_RIG -DNOMINMAX -D_WIN32_WINNT=0x0A00 -include src/os_compat.hpp
WINDRES  ?= $(if $(findstring -g++,$(CXX)),$(subst -g++,-windres,$(CXX)),windres)
WIN_RES  := build/obj/signum-comms.res.o
endif
# What goes out over the air (docs/md/signing.md, src/sync/signing.hpp): the default build (SIGNING = no) signs nothing
# it sends over a radio transport and checks no signature it receives; ./configure --enable-signing (SIGNING = yes)
# signs and checks (SIGNUM_SIGNING, in DEFS); --enable-encryption (CRYPTO = yes) implies it.
# Software updates over the network (docs/md/updates.md) are turned off in every build: the code is kept, and only
# `make UPDATES=yes` (a developer's build, never a release) compiles it back in (SIGNUM_UPDATES).
UPDATES  ?= no
# Encryption (docs/md/encryption.md): ./configure --enable-encryption (CRYPTO = yes; the release packages since
# 3.0.0-pre5, with the run-time switch --encryption off by default: src/sync/signing.hpp); a plain ./configure
# (CRYPTO = no) builds with no on-air encryption code at all (SIGNUM_NO_CRYPTO). The code is compiled in with
# SIGNUM_CRYPTO (in DEFS). ./configure --with-openssl=DIR links libcrypto.a statically (SIGNUM_OPENSSL_STATIC).
# Signum's own compression between two Signums (zstd + an English dictionary: src/crypto/link_crypto.cpp, caps.cpp,
# crypto_control.cpp, crypto_cli.cpp) is in EVERY build since 3.0.0, so libzstd is always linked.
# Post-quantum (hybrid ML-KEM, wip/pqc-roadmap.md), opt-in: ./configure --enable-pqc (PQC = yes, which forces
# CRYPTO = yes) needs OpenSSL 3.5+; the code is compiled in with SIGNUM_PQC (in DEFS) on top of SIGNUM_CRYPTO.
# The TCP transports under sync (src/transport/, docs/md/transports.md) are built in EVERY build: an internet link is
# always encrypted (Noise, src/crypto/noise.cpp + keys.cpp), amateur build or not, so OpenSSL's libcrypto is always
# linked. What --enable-encryption adds is encryption ON THE AIR (link_crypto's encryption, verify and OTP, the
# CRYPTO command's encryption and key subcommands).
CRYPTO_LIBS ?= -lcrypto -lzstd
LIBS     ?= -lasound -lopus -lz -llzma $(CRYPTO_LIBS)
prefix     ?= /usr/local
bindir     ?= $(prefix)/bin
datadir    ?= $(prefix)/share
sysconfdir ?= $(prefix)/etc
mandir     ?= $(datadir)/man
VERSION  := $(shell cat VERSION 2>/dev/null || echo dev)
INC      := -Isrc -Isrc/modem -Isrc/radio -Isrc/util
# Software updates (docs/md/updates.md): make UPDATES_TEST=yes builds a TEST build that takes --updates-pubkey (a test
# trust root). Never for a release: a normal build verifies only against the key compiled in (src/sync/release_key.hpp).
UPDATES_TEST ?= no
UPD_DEFS := $(if $(filter yes,$(UPDATES_TEST)),-DSIGNUM_UPDATES_TEST -DSIGNUM_UPDATES,$(if $(filter yes,$(UPDATES)),-DSIGNUM_UPDATES))
ifeq ($(filter all modem comms,$(PROFILE)),)
$(error PROFILE must be all, modem or comms (./configure --profile=...))
endif
PROFILE_DEFS := -DSIGNUM_PROFILE='"$(PROFILE)"' $(if $(filter modem,$(PROFILE)),-DSIGNUM_NO_NETWORK) $(if $(filter comms,$(PROFILE)),-DSIGNUM_NO_MODEM)
TIER_DEFS := $(if $(filter yes,$(SIGNING) $(CRYPTO)),-DSIGNUM_SIGNING) $(PROFILE_DEFS)

DEFS     := $(WIN_DEFS) -DSIGNUM_VERSION='"$(VERSION)"' -DSIGNUM_DATADIR='"$(datadir)/signum"' $(if $(filter yes,$(CRYPTO)),-DSIGNUM_CRYPTO,-DSIGNUM_NO_CRYPTO) $(if $(filter yes,$(PQC)),-DSIGNUM_PQC) $(UPD_DEFS) $(TIER_DEFS)
# The front ends (src/web/, the front-end side's): every .cpp there, else the stub.
WEB      := $(wildcard src/web/*.cpp)
FRONT    := $(if $(WEB),$(WEB),src/frontend_none.cpp)
# Objects (make -j builds them in parallel): the modem's own .cpp files (no DEFS, so a version change
# does not rebuild them), and the program's (with DEFS). Each object records the headers it read (-MMD -MP: build/**/*.d), so a header change rebuilds
# only what includes it; a change of compiler, flags or DEFS rebuilds everything (the .flags files).
DEP       = -MMD -MP
# the modem's DSP (every profile but comms) and the radio's own code (rig control: every profile)
MODEM_OBJ  := $(patsubst src/%.cpp,build/obj/modem/%.o,$(if $(filter comms,$(PROFILE)),,$(wildcard src/modem/signum/*.cpp)) $(if $(filter yes,$(WINDOWS)),src/radio/rigctl.cpp,$(wildcard src/radio/*.cpp)))
CRYPTO_OBJ := $(patsubst src/%.cpp,build/obj/%.o,$(wildcard src/crypto/*.cpp))
# Noise + keys (the internet links) and the on-air layer for the modem's plaintext compression (compiled
# without SIGNUM_CRYPTO it has no encryption, verify or OTP code). The on-air layer is the modem's: not in comms
# (keydesk: pre-approve at import, rosters, signers, the readiness check, in every profile; ml_kem: the post-quantum
# internet links of a comms build with encryption; payload_channel: the payload encryption over the external modems,
# empty without SIGNUM_CRYPTO)
NET_CRYPTO := build/obj/crypto/noise.o build/obj/crypto/keys.o build/obj/crypto/keydesk.o build/obj/crypto/payload_channel.o $(if $(filter yes,$(PQC)),build/obj/crypto/ml_kem.o)
AIR_CRYPTO := build/obj/crypto/caps.o build/obj/crypto/link_crypto.o build/obj/crypto/crypto_control.o build/obj/crypto/crypto_cli.o
NOISE_OBJ  := $(NET_CRYPTO) $(AIR_CRYPTO)
# what each profile leaves out of src/*.cpp, src/sync, src/transport
MODEM_SRC  := src/signum.cpp src/core_impl.cpp src/host_iface.cpp src/peer_caps.cpp src/ic7300_cli.cpp src/ft891_cli.cpp src/ft817_cli.cpp
COMMS_SRC  := src/comms_main.cpp
TOP_SRC    := $(filter-out src/frontend_none.cpp $(if $(filter comms,$(PROFILE)),$(MODEM_SRC),$(COMMS_SRC)),$(wildcard src/*.cpp))
NET_SRC    := $(if $(filter modem,$(PROFILE)),src/sync/signing.cpp,$(wildcard src/sync/*.cpp) $(if $(WEB),$(wildcard src/transport/*.cpp)))   # (signing.cpp: the build's tier, --version and hello)
APP_OBJ    := $(patsubst src/%.cpp,build/obj/%.o,$(TOP_SRC) $(NET_SRC) $(FRONT)) \
              $(if $(filter comms,$(PROFILE)),$(NET_CRYPTO),$(if $(filter yes,$(CRYPTO)),$(CRYPTO_OBJ),$(NOISE_OBJ)))
# Real-time priority for whoever runs the binary: the file capabilities CAP_SYS_NICE (SCHED_FIFO for the
# audio loop and decoders) and CAP_IPC_LOCK (mlockall). Set as root, else through sudo when it needs no
# password; otherwise one line says how. NO_SETCAP=1 skips it (packaging, or not wanted).
CAPS     := cap_sys_nice,cap_ipc_lock+ep
define setcap
	@if [ -n "$(NO_SETCAP)" ]; then :; \
	elif ! command -v setcap >/dev/null 2>&1 && [ ! -x /usr/sbin/setcap ] && [ ! -x /sbin/setcap ]; then \
	  echo "note: setcap not found (libcap tools): $(1) runs without real-time priority"; \
	elif [ "$$(id -u)" = 0 ]; then PATH="$$PATH:/usr/sbin:/sbin" setcap $(CAPS) $(1); \
	elif sudo -n true 2>/dev/null; then sudo -n env PATH="$$PATH:/usr/sbin:/sbin" setcap $(CAPS) $(1); \
	else echo "note: for real-time priority run: sudo setcap $(CAPS) $(1)  (or: make rt)"; fi
endef

all: build/signum$(EXE) $(if $(filter yes,$(WINDOWS)),,caps)

# the release key's tool (docs/md/updates.md): signs releases (offline), verifies them (the root install helper uses it).
# Software updates are turned off, so it is neither built by `all` nor installed: `make release-tools` builds it.
release-tools: build/signum-release-sign
build/signum-release-sign: tools/signum-release-sign.cpp src/sync/release.cpp src/sync/release.hpp src/sync/release_key.hpp src/sync/ed25519.cpp src/sync/ed25519.hpp build/obj/app.flags
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INC) -DSIGNUM_VERSION='"$(VERSION)"' $(UPD_DEFS) tools/signum-release-sign.cpp src/sync/release.cpp src/sync/ed25519.cpp $(LDFLAGS) -o $@ -lcrypto

# The capabilities, whenever the binary lacks them (a fresh link clears them)
caps: build/signum
	@if PATH="$$PATH:/usr/sbin:/sbin" getcap build/signum 2>/dev/null | grep -q cap_sys_nice; then :; else $(MAKE) -s --no-print-directory setcap-build; fi
setcap-build:
	$(call setcap,build/signum)

build/signum$(EXE): $(APP_OBJ) $(MODEM_OBJ) $(WIN_RES)
	$(CXX) $(CXXFLAGS) $(APP_OBJ) $(MODEM_OBJ) $(WIN_RES) $(LDFLAGS) -o $@ $(LIBS)

# Windows: the manifest (UTF-8 code page, long paths) and the version, as a resource linked into signum-comms.exe
RC_VERSION := $(shell echo '$(VERSION)' | sed 's/[^0-9.].*//' | awk -F. '{printf "%d,%d,%d,0", $$1, $$2, $$3}')
$(WIN_RES): dist/windows/signum-comms.rc dist/windows/signum-comms.manifest VERSION
	@mkdir -p $(@D)
	sed -e 's|@VERSION@|$(VERSION)|' -e 's|@RC_VERSION@|$(RC_VERSION)|' -e 's|@MANIFEST@|dist/windows/signum-comms.manifest|' dist/windows/signum-comms.rc > build/obj/signum-comms.rc
	$(WINDRES) -I. -O coff build/obj/signum-comms.rc -o $@

# The Windows package (make windows-zip): signum-comms.exe (statically linked: no DLLs), the GUI, the guide, a start
# script and a Windows README, in out/signum-comms-VERSION-windows-x64.zip
WIN_DIR := signum-comms-$(VERSION)-windows-x64
windows-zip: build/signum$(EXE)
	rm -rf out/$(WIN_DIR) && mkdir -p out/$(WIN_DIR)/docs
	cp build/signum$(EXE) out/$(WIN_DIR)/signum-comms.exe
	-$(STRIP) out/$(WIN_DIR)/signum-comms.exe
	cp -R www out/$(WIN_DIR)/www
	cp dist/windows/start-signum-comms.bat dist/windows/README-windows.txt COPYING out/$(WIN_DIR)/
	cp -R docs/md out/$(WIN_DIR)/docs/md && cp -R docs/images out/$(WIN_DIR)/docs/images
	cp docs/signum-user-guide.pdf out/$(WIN_DIR)/docs/ 2>/dev/null || true
	cd out && rm -f $(WIN_DIR).zip && zip -qr $(WIN_DIR).zip $(WIN_DIR)
	@echo "wrote out/$(WIN_DIR).zip"
STRIP ?= $(if $(findstring -g++,$(CXX)),$(subst -g++,-strip,$(CXX)),strip)

build/obj/modem/%.o: src/%.cpp build/obj/modem.flags
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INC) $(DEP) -c $< -o $@
build/obj/%.o: src/%.cpp build/obj/app.flags
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INC) $(DEFS) $(DEP) -c $< -o $@

# The flags each set of objects was built with: rewritten (so its objects rebuild) only when they change
MODEM_FLAGS := $(CXX) $(CXXFLAGS) $(INC)
APP_FLAGS   := $(CXX) $(CXXFLAGS) $(INC) $(DEFS)
build/obj/modem.flags: FORCE
	@mkdir -p $(@D); [ "$$(cat $@ 2>/dev/null)" = '$(subst ','\'',$(MODEM_FLAGS))' ] || echo '$(subst ','\'',$(MODEM_FLAGS))' > $@
build/obj/app.flags: FORCE
	@mkdir -p $(@D); [ "$$(cat $@ 2>/dev/null)" = '$(subst ','\'',$(APP_FLAGS))' ] || echo '$(subst ','\'',$(APP_FLAGS))' > $@
-include $(shell find build -name '*.d' 2>/dev/null)

# The capabilities on the build tree's binary, asking for the sudo password if needed
rt: build/signum
	sudo env PATH="$$PATH:/usr/sbin:/sbin" setcap $(CAPS) build/signum
	@getcap build/signum 2>/dev/null || /usr/sbin/getcap build/signum

# Documentation in docs/, checked in (needs pandoc, LuaLaTeX and groff: docs/pdf/README.md): the user guide
# (every page in docs/md/, in the order of its index) and the front ends' WebSocket API as PDF, the man page
# as PDF and text
GUIDE_PAGES := docs/md/README.md $(shell sed -n 's/^| \[[^]]*\](\([a-z0-9-]*\.md\)).*/docs\/md\/\1/p' docs/md/README.md)
DOC_DEPS    := $(wildcard docs/pdf/*) $(wildcard docs/images/*) VERSION
docs: docs/signum-user-guide.pdf docs/signum-websocket-api.pdf docs/signum.1.pdf docs/signum.1.txt
docs/signum-user-guide.pdf: $(GUIDE_PAGES) $(DOC_DEPS)
	docs/pdf/build-pdf.sh -o $@ --title "Signum user guide" $(GUIDE_PAGES)
docs/signum-websocket-api.pdf: src/web/README.md $(DOC_DEPS)
	docs/pdf/build-pdf.sh -o $@ --title "Signum front ends and WebSocket API" src/web/README.md
docs/signum.1.pdf: dist/signum.1
	@mkdir -p $(@D)
	groff -man -Tpdf $< > $@.tmp && mv $@.tmp $@
docs/signum.1.txt: dist/signum.1
	@mkdir -p $(@D)
	groff -man -Tutf8 -P-cbou $< > $@.tmp && mv $@.tmp $@

# Developer tools (not built by `all`, not needed to run signum): the audio-channel simulators that join
# two signum FIFO-link instances without radios. simplex-sim is the SIMPLEX (half-duplex) channel behind
# signum-simplex -- one frequency, keyed stations muted, collisions -- the radios-replacement for anything
# that turns on turn-taking (ARQ, the GQTor upgrade, break-in). hfsim-bridge is the older full-duplex
# two-channel path behind signum-hfsim-loopback. The realistic atmosphere (fading, Doppler, QRM, QRN) is an
# OPTIONAL feature: ./configure --enable-hfsim (HFSIM=yes) builds them against atmos (HFSIM_INC) so
# the --preset conditions work; otherwise simplex-sim builds clean (+ --snr white noise) with no extra dep.
HFSIM     ?= no
HFSIM_INC ?= $(HOME)/Dropbox/build/atmos/include
HFSIM_DEFS := $(if $(filter yes,$(HFSIM)),-DSIGNUM_HFSIM -I$(HFSIM_INC))
tools: build/simplex-sim build/gqtor-replay build/gqtor-corpus $(if $(filter yes,$(HFSIM)),build/hfsim-bridge)
# gqtor-replay: a station's recording (SIGNUM_REC_AUDIO) through the GQTor receiver, off the air
build/gqtor-replay: tools/gqtor-replay.cpp $(wildcard src/modem/signum/gqtor_*.hpp) src/gqtor_modes.hpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INC) $< -o $@
# gqtor-corpus: a GQTOR_CORPUS recording's link-receiver decodes replayed under any GQTOR_* environment (A/B)
build/gqtor-corpus: tools/gqtor-corpus.cpp $(wildcard src/modem/signum/gqtor_*.hpp) src/gqtor_modes.hpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(INC) $< -o $@
# the atmosphere's headers are prerequisites too: a change there must rebuild the simulators (2026-12-06: it did
# not, and runs went on with a binary built against the old channel)
HFSIM_HDRS = $(if $(filter yes,$(HFSIM)),$(wildcard $(HFSIM_INC)/hfsim/*.hpp))
build/simplex-sim: tools/simplex-sim.cpp tools/radio_model.hpp $(HFSIM_HDRS)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $(HFSIM_DEFS) $< -o $@
build/hfsim-bridge: tools/hfsim-bridge.cpp $(HFSIM_HDRS)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -DSIGNUM_HFSIM -I$(HFSIM_INC) $< -o $@

clean:
	rm -rf build

# What `make install` puts in for each profile (docs/md/install.md "Three packages"): the comms profile has no HF modem,
# so none of the modem's front panels, calibration, radio helper units or loopback script; the modem profile has no
# network, so no training launcher
HAS_MODEM := $(if $(filter comms,$(PROFILE)),,yes)
HAS_NET   := $(if $(filter modem,$(PROFILE)),,yes)
# one engine, one command per external modem (signum-loopback-modem; the command's name picks the modem) in the profiles with the
# comms layer; signum-loopback-unlicensed is the owner's name for signum-loopback-xara-unlicensed
LOOPBACK_MODES := 1200-direwolf 9600-direwolf agw-direwolf xara-licensed xara-unlicensed xara-fm wrol-xara mercury data2g-hf data2g-fm aether-hf aether-fm ionhf vardefm ardop modem73 unlicensed
install: build/signum $(if $(UPD_DEFS),build/signum-release-sign)
	install -d $(DESTDIR)$(bindir) $(DESTDIR)$(datadir)/signum/www $(DESTDIR)$(datadir)/signum/examples $(DESTDIR)$(mandir)/man1 \
	  $(DESTDIR)$(datadir)/doc/signum/docs/md $(DESTDIR)$(datadir)/doc/signum/docs/images \
	  $(if $(HAS_MODEM),$(DESTDIR)$(datadir)/signum/tui $(DESTDIR)$(sysconfdir)/signum)
	install -m 755 build/signum $(DESTDIR)$(bindir)/signum
	$(if $(DESTDIR),@echo "note: DESTDIR set: the package should run setcap $(CAPS) on $(bindir)/signum",$(call setcap,$(DESTDIR)$(bindir)/signum))
	for s in $(if $(HAS_MODEM),signum-start signum-loopback-default) signum-gps-time-setup; do \
	  sed 's|^datadir=@DATADIR@|datadir=$(datadir)/signum|' $$s > $(DESTDIR)$(bindir)/$$s && chmod 755 $(DESTDIR)$(bindir)/$$s; done
	$(if $(HAS_MODEM),ln -sf signum-loopback-default $(DESTDIR)$(bindir)/signum-loopback)
	if [ -n "$(HAS_NET)" ]; then \
	  sed 's|^datadir=@DATADIR@|datadir=$(datadir)/signum|' signum-loopback-modem > $(DESTDIR)$(bindir)/signum-loopback-modem && chmod 755 $(DESTDIR)$(bindir)/signum-loopback-modem && \
	  for m in $(LOOPBACK_MODES); do ln -sf signum-loopback-modem $(DESTDIR)$(bindir)/signum-loopback-$$m; done; fi
	install -m 755 dist/signum-snmp-extend $(DESTDIR)$(bindir)/signum-snmp-extend
	install -m 755 dist/signum-pad-watch $(DESTDIR)$(bindir)/signum-pad-watch
	$(if $(HAS_NET),install -m 755 signum-training $(DESTDIR)$(bindir)/signum-training)
	@# software updates (docs/md/updates.md): their installer and tool only in a developer's build with them (make UPDATES=yes)
	if [ -n "$(UPD_DEFS)" ]; then \
	  install -m 755 build/signum-release-sign $(DESTDIR)$(bindir)/signum-release-sign && \
	  sed 's|@BINDIR@|$(bindir)|' dist/signum-update-install > $(DESTDIR)$(datadir)/signum/signum-update-install && chmod 755 $(DESTDIR)$(datadir)/signum/signum-update-install && \
	  sed 's|@DATADIR@|$(datadir)/signum|' dist/signum-updates.sudoers > $(DESTDIR)$(datadir)/signum/examples/signum-updates.sudoers; fi
	cp -R www/. $(DESTDIR)$(datadir)/signum/www/
	$(if $(HAS_MODEM),install -m 755 tui/signum-tui tui/signum-panel tui/ws-shell-example.py $(DESTDIR)$(datadir)/signum/tui/)
	$(if $(HAS_MODEM),install -m 644 dist/calibration.conf $(DESTDIR)$(sysconfdir)/signum/calibration.conf)
	install -m 644 dist/$(if $(HAS_MODEM),signum.service,signum-comms.service) $(DESTDIR)$(datadir)/signum/examples/signum.service
	@# every example (examples/NAME/: docs/md/example-NAME.md) under examples/NAME/; its scripts stay executable
	for d in examples/*/; do n=$$(basename "$$d"); install -d $(DESTDIR)$(datadir)/signum/examples/$$n && \
	  for f in "$$d"*; do [ -f "$$f" ] || continue; if [ -x "$$f" ]; then m=755; else m=644; fi; \
	    install -m $$m "$$f" $(DESTDIR)$(datadir)/signum/examples/$$n/ || exit 1; done; done
	$(if $(HAS_MODEM),install -m 644 dist/signum-cpufreq.service $(DESTDIR)$(datadir)/signum/examples/signum-cpufreq.service)
	$(if $(HAS_MODEM),install -m 644 dist/rigctld-signum.service dist/rigctld-ft891.service dist/pat-signum.service dist/signum-panel.service dist/signum-panel.default $(DESTDIR)$(datadir)/signum/examples/)
	install -m 644 dist/signum.1 $(DESTDIR)$(mandir)/man1/signum.1
	install -m 644 COPYING README.md $(DESTDIR)$(datadir)/doc/signum/
	install -m 644 docs/*.pdf docs/signum.1.txt $(DESTDIR)$(datadir)/doc/signum/docs/
	install -m 644 docs/md/*.md $(DESTDIR)$(datadir)/doc/signum/docs/md/
	install -m 644 docs/images/*.png $(DESTDIR)$(datadir)/doc/signum/docs/images/

uninstall:
	rm -f $(DESTDIR)$(bindir)/signum $(DESTDIR)$(bindir)/signum-start $(DESTDIR)$(bindir)/signum-loopback $(DESTDIR)$(bindir)/signum-loopback-default $(DESTDIR)$(bindir)/signum-loopback-modem $(foreach m,$(LOOPBACK_MODES),$(DESTDIR)$(bindir)/signum-loopback-$(m)) $(DESTDIR)$(bindir)/signum-gps-time-setup $(DESTDIR)$(bindir)/signum-snmp-extend $(DESTDIR)$(bindir)/signum-training $(DESTDIR)$(bindir)/signum-release-sign
	rm -rf $(DESTDIR)$(datadir)/signum $(DESTDIR)$(datadir)/doc/signum
	rm -f $(DESTDIR)$(sysconfdir)/signum/calibration.conf $(DESTDIR)$(mandir)/man1/signum.1
	-rmdir $(DESTDIR)$(sysconfdir)/signum $(DESTDIR)$(mandir)/man1 $(DESTDIR)$(mandir) 2>/dev/null
	-rmdir -p $(DESTDIR)$(bindir) $(DESTDIR)$(datadir) $(DESTDIR)$(sysconfdir) 2>/dev/null; true

distclean: clean
	rm -f config.mk

.PHONY: windows-zip all caps setcap-build rt docs tools release-tools clean install uninstall distclean FORCE
FORCE:
