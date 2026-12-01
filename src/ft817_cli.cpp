// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of ft817_cli.hpp.
#include "ft817_cli.hpp"

#include "ic7300_cli.hpp"      // ic7300_port_users()
#include "radio/ft817.hpp"
#include "radio/ic7300.hpp"    // config_dir()
#include "radio/ptt.hpp"
#include "start_config.hpp"

#include <unistd.h>

#include <cstdio>
#include <iostream>

namespace signum {

bool ft817_args(int argc, char **argv, Ft817Args &a, std::string &err)
{
	bool any_opt = false;
	for (int i = 1; i < argc; i++) {
		const std::string s = argv[i];
		auto val = [&](std::string &out) { if (i + 1 >= argc) { err = s + " needs a value"; return false; } out = argv[++i]; return true; };
		if (s == "--detect-ft817") a.detect = true;
		else if (s == "--backup-ft817-settings") a.backup = true;
		else if (s == "--configure-my-ft817-and-overwrite-its-settings") a.configure = true;
		else if (s == "--i-understand-this-overwrites-my-ft817-settings") { a.scripted = true; any_opt = true; }
		else if (s == "--ft817-no-cat") { a.no_cat = true; any_opt = true; }
		else if (s == "--restore-ft817-settings") { if (!val(a.restore)) return false; }
		else if (s == "--ft817-serial") { if (!val(a.serial)) return false; any_opt = true; }
		else if (s == "--config") { if (!val(a.config)) return false; }
		else if (s == "--no-config") a.config = "none";
	}
	const int n = int(a.detect) + int(a.backup) + int(a.configure) + int(!a.restore.empty());
	if (n > 1) { err = "--detect-ft817, --backup-ft817-settings, --configure-my-ft817-and-overwrite-its-settings and --restore-ft817-settings: one at a time"; return false; }
	if (n == 0 && any_opt) { err = "--ft817-serial, --ft817-no-cat and --i-understand-this-overwrites-my-ft817-settings go with an FT-817 action (--configure-my-ft817-and-overwrite-its-settings, ...)"; return false; }
	return true;
}

namespace {
bool confirm(const Ft817Args &a, const char *what)
{
	if (a.scripted) { std::printf("%s: confirmed by --i-understand-this-overwrites-my-ft817-settings\n", what); return true; }
	if (!::isatty(0)) {
		std::printf("Not confirmed: standard input is not a terminal. Run it in a terminal and type YES, or (scripts) add\n"
		            "--i-understand-this-overwrites-my-ft817-settings. Nothing changed.\n");
		return false;
	}
	std::printf("\nType YES (in capitals) and press Enter to go ahead; anything else stops: ");
	std::fflush(stdout);
	std::string line;
	if (!std::getline(std::cin, line)) line.clear();
	while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
	if (line != "YES") { std::printf("Not confirmed: nothing changed.\n"); return false; }
	return true;
}

// radio-ft817.conf (the Digirig's sound card and RTS keying), and radio = auto into the settings file when it
// names no radio (so the radio plugged in is used). An IC-7300's own options already in the settings file are
// copied to radio-ic7300.conf first, so the IC-7300 still works when it is plugged in again.
int write_settings(const Ft817Args &a, const radio::ft817::Digirig &d, const radio::ft817::Plan &plan)
{
	const bool cat = !a.no_cat;
	if (a.config == "none") {
		std::printf("  No settings file (--no-config): start Signum with these options yourself:\n");
		for (const auto &kv : radio::ft817::signum_settings(d, plan.cat_baud, cat)) std::printf("    --%s %s\n", kv.first.c_str(), kv.second.c_str());
		return 0;
	}
	auto ptt_ok = [](const std::string &x) { radio::PttSpec p; return p.parse(x); };
	StartConfig sc;
	sc.path = a.config.empty() ? StartConfig::default_path() : a.config;
	sc.load();
	int rc = 0;
	if (sc.get("radio").empty()) {
		const std::string ic = StartConfig::radio_path(sc.path, "ic7300");
		std::vector<std::pair<std::string, std::string>> own;
		for (const auto &kv : sc.values) if (StartConfig::radio_key(kv.first)) own.push_back(kv);
		if (!own.empty() && !radio::ic7300::backups().empty() && ::access(ic.c_str(), F_OK) != 0) {
			StartConfig icc;
			icc.path = ic;
			std::printf("  The settings file %s held the IC-7300's own options; copied to %s, used when the IC-7300 is plugged in:\n", sc.path.c_str(), ic.c_str());
			for (const auto &kv : own) {
				const std::string why = icc.set(kv.first, kv.second, ptt_ok);
				std::printf("    %s = %s%s\n", kv.first.c_str(), kv.second.c_str(), why.empty() ? "" : ("   (NOT written: " + why + ")").c_str());
				if (!why.empty()) rc = 1;
			}
		}
		const std::string why = sc.set("radio", "auto", ptt_ok);
		if (why.empty()) std::printf("  Settings file %s: radio = auto (each start uses the settings of the radio plugged in)\n", sc.path.c_str());
		else { std::printf("  radio = auto NOT written to %s: %s\n", sc.path.c_str(), why.c_str()); rc = 1; }
	}
	StartConfig fc;
	fc.path = StartConfig::radio_path(sc.path, "ft817");
	fc.load();
	std::printf("  The FT-817's own settings, %s:\n", fc.path.c_str());
	for (const auto &kv : radio::ft817::signum_settings(d, plan.cat_baud, cat)) {
		if (kv.first == "tx-gain" && fc.has("tx-gain")) { std::printf("    tx-gain = %s (kept)\n", fc.get("tx-gain").c_str()); continue; }
		const std::string why = fc.set(kv.first, kv.second, ptt_ok);
		std::printf("    %s = %s%s\n", kv.first.c_str(), kv.second.c_str(), why.empty() ? "" : ("   (NOT written: " + why + ")").c_str());
		if (!why.empty()) rc = 1;
	}
	return rc;
}
}  // namespace

int ft817_main(const Ft817Args &a)
{
	namespace ft = radio::ft817;
	std::setvbuf(stdout, nullptr, _IOLBF, 0);
	const ft::Say say = [](const std::string &stage, const std::string &text, int ok) {
		std::printf("  %-4s [%s] %s\n", ok > 0 ? "ok" : ok == 0 ? "FAIL" : "", stage.c_str(), text.c_str());
	};
	ft::Backup bk;
	std::string err, serial = a.serial;
	if (!a.restore.empty()) {
		if (!ft::read_backup(a.restore, bk, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
		for (const auto &w : bk.warnings) std::fprintf(stderr, "%s\n", w.c_str());
		if (!serial.empty() && serial != bk.serial) { std::fprintf(stderr, "the backup is of radio %s, not %s\n", bk.serial.c_str(), serial.c_str()); return 1; }
		serial = bk.serial;
	}
	// ---- find: the FT-817 is reached through a Digirig on the ACC jack (CAT + RTS keying + audio)
	const auto digs = ft::find_digirigs();
	if (digs.empty()) {
		std::fprintf(stderr, "No Digirig found: the FT-817's CAT, keying and audio are all on a Digirig (a CP2102N with a\n"
		                     "C-Media sound card). Is it plugged in and the radio switched on? (`ls /dev/serial/by-id/`, `lsusb`)\n");
		return 1;
	}
	std::printf("Digirig(s): %zu\n", digs.size());
	for (const auto &d : digs) std::printf("  Digirig %s: CAT + RTS keying on %s, sound card %s\n", d.serial.c_str(), d.port.c_str(), d.alsa.c_str());
	std::vector<ft::Digirig> pick;
	for (const auto &d : digs) if (serial.empty() || d.serial == serial) pick.push_back(d);
	if (pick.empty()) { std::fprintf(stderr, "No Digirig with USB serial %s here.\n", serial.c_str()); return 1; }
	if (pick.size() > 1 && !a.detect) { std::fprintf(stderr, "More than one Digirig: choose one with --ft817-serial N (the USB serial numbers above).\n"); return 1; }
	int rc = 0;
	for (const auto &d : pick) {
		std::printf("\nDigirig %s (FT-817 on the ACC jack):\n", d.serial.c_str());
		for (const auto &u : ic7300_port_users(d.dev)) std::printf("  note: %s also has %s open; its traffic may take some of our answers (we ask again)\n", u.c_str(), d.dev.c_str());
		util::SafePort port;
		ft::Plan plan;
		std::printf("  reading the frequency and mode over CAT (RTS stays low: the radio is not keyed)...\n");
		if (!ft::examine(port, d, plan, err, say)) { std::fprintf(stderr, "  %s\n", err.c_str()); rc = 1; continue; }
		// what CAT can see / what the set-up would do
		std::printf("\n  %-18s %s\n", "Setting", "Now");
		char fbuf[32];
		std::snprintf(fbuf, sizeof fbuf, "%.6f MHz", plan.probe.hz / 1e6);
		std::printf("  %-18s %s\n", "Frequency", fbuf);
		std::printf("  %-18s %s\n", "Mode", ft::mode_name(plan.probe.mode_byte));
		if (a.detect) {
			const bool would = (plan.probe.mode_byte & 0x7F) != plan.want_mode;
			std::printf("\n  The set-up would set the mode to %s%s and write the Signum settings below.\n",
			            ft::mode_name(plan.want_mode), would ? "" : " (already there)");
			std::printf("  Nothing was changed (--detect-ft817 only reads).\n");
			std::printf("  Signum would use: --alsa %s --ptt rts:%s\n", d.alsa.c_str(), d.port.c_str());
			if (!a.no_cat) std::printf("  and would run its own rigctld (model 1020) for the frequency, so Pat can QSY (--ft817-no-cat to skip it).\n");
			std::printf("\n  The FT-817's menu items are not reachable over CAT; set them by hand once\n"
			            "  (docs/md/radio-ft817.md): DIG MODE = USER-U, and the DATA audio levels.\n");
			continue;
		}
		if (a.backup) {
			const std::string path = ft::backup_path(radio::ic7300::config_dir(), d.serial);
			const std::string why = ft::write_backup(d, plan.probe, path, "a backup on request (--backup-ft817-settings)");
			if (!why.empty()) { std::fprintf(stderr, "  %s\n", why.c_str()); rc = 1; continue; }
			std::printf("\n  Saved: %s (nothing changed on the radio)\n"
			            "  Note: over CAT the FT-817 exposes only its frequency and mode, so that is what this holds;\n"
			            "  its menu settings are not in it (docs/md/radio-ft817.md).\n"
			            "  To put the mode back later: signum --restore-ft817-settings %s\n", path.c_str(), path.c_str());
			continue;
		}
		// ---- configure / restore: the warning + confirm
		const std::string bar(76, '=');
		std::printf("\n%s\n  WARNING: THIS CHANGES YOUR RADIO\n%s\n", bar.c_str(), bar.c_str());
		if (a.restore.empty()) {
			std::printf("  Signum will set the FT-817's operating mode to %s (for data on the ACC jack) and write the\n"
			            "  Signum settings for this radio. Your current mode (%s) is saved to a backup first, so\n"
			            "  --restore-ft817-settings can put it back. It does NOT change the frequency and does NOT transmit.\n"
			            "  Keying will be the Digirig's RTS on the ACC-jack PTT pin%s.\n", ft::mode_name(plan.want_mode), ft::mode_name(plan.probe.mode_byte),
			            a.no_cat ? "" : ", and Signum will run its own rigctld for the frequency (Pat's QSY and the panel)");
		} else {
			std::printf("  Signum will set this FT-817's operating mode back to %s, from the backup %s.\n"
			            "  It does not change the frequency and does not transmit.\n", ft::mode_name(bk.mode_byte), a.restore.c_str());
		}
		std::printf("%s\n", bar.c_str());
		if (!confirm(a, a.restore.empty() ? "set-up" : "restore")) { rc = 1; continue; }
		std::printf("\n");
		const ft::Result res = a.restore.empty() ? ft::configure(port, plan, radio::ic7300::config_dir(), say)
		                                         : ft::restore(port, plan, bk, say);
		if (!res.backup.empty()) std::printf("  Backup of the mode before: %s\n  To put it back: signum --restore-ft817-settings %s\n", res.backup.c_str(), res.backup.c_str());
		if (!res.ok) { std::fprintf(stderr, "  %s\n", res.error.c_str()); rc = 1; continue; }
		if (!a.restore.empty()) { std::printf("  The radio's mode is back as the backup had it.\n"); continue; }
		if (write_settings(a, d, plan)) rc = 1;
		std::printf("\n  Set these FT-817 menu items by hand once (they are not reachable over CAT), then start Signum\n"
		            "  and set the transmit level (docs/md/radio-ft817.md):\n"
		            "    - menu DIG MODE = USER-U       (so DIG behaves as USB with the ACC-jack audio)\n"
		            "    - the DATA audio levels so transmit does not overdrive\n");
	}
	return rc;
}

}  // namespace signum
