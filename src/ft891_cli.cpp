// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of ft891_cli.hpp.
#include "ft891_cli.hpp"

#include "ic7300_cli.hpp"      // ic7300_port_users()
#include "radio/ft891.hpp"
#include "radio/ptt.hpp"
#include "start_config.hpp"

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <iostream>

namespace signum {

bool ft891_args(int argc, char **argv, Ft891Args &a, std::string &err)
{
	bool any_opt = false;
	for (int i = 1; i < argc; i++) {
		const std::string s = argv[i];
		auto val = [&](std::string &out) { if (i + 1 >= argc) { err = s + " needs a value"; return false; } out = argv[++i]; return true; };
		if (s == "--detect-ft891") a.detect = true;
		else if (s == "--backup-ft891-settings") a.backup = true;
		else if (s == "--configure-my-ft891-and-overwrite-its-settings") a.configure = true;
		else if (s == "--i-understand-this-overwrites-my-ft891-settings") { a.scripted = true; any_opt = true; }
		else if (s == "--restore-ft891-settings") { if (!val(a.restore)) return false; }
		else if (s == "--ft891-serial") { if (!val(a.serial)) return false; any_opt = true; }
		else if (s == "--ft891-ptt") {
			if (!val(a.ptt)) return false;
			if (a.ptt != "digirig" && a.ptt != "usb") { err = "--ft891-ptt: digirig (the Digirig's RTS, SSB PTT SELECT = DAKY) or usb (the radio's own USB port's RTS)"; return false; }
			any_opt = true;
		}
		else if (s == "--ft891-power") {
			std::string v;
			if (!val(v)) return false;
			char *e = nullptr;
			const long w = std::strtol(v.c_str(), &e, 10);
			if (e == v.c_str() || *e || w < 5 || w > 100) { err = "--ft891-power: whole watts, 5 to 100"; return false; }
			a.power = int(w);
			any_opt = true;
		}
		else if (s == "--config") { if (!val(a.config)) return false; }
		else if (s == "--no-config") a.config = "none";
	}
	const int n = int(a.detect) + int(a.backup) + int(a.configure) + int(!a.restore.empty());
	if (n > 1) { err = "--detect-ft891, --backup-ft891-settings, --configure-my-ft891-and-overwrite-its-settings and --restore-ft891-settings: one at a time"; return false; }
	if (n == 0 && any_opt) { err = "--ft891-serial, --ft891-ptt, --ft891-power and --i-understand-this-overwrites-my-ft891-settings go with an FT-891 action (--configure-my-ft891-and-overwrite-its-settings, ...)"; return false; }
	if (a.power && !a.configure) { err = "--ft891-power goes with --configure-my-ft891-and-overwrite-its-settings"; return false; }
	return true;
}

namespace {
bool confirm(const Ft891Args &a, const char *what)
{
	if (a.scripted) { std::printf("%s: confirmed by --i-understand-this-overwrites-my-ft891-settings\n", what); return true; }
	if (!::isatty(0)) {
		std::printf("Not confirmed: standard input is not a terminal. Run it in a terminal and type YES, or (scripts) add\n"
		            "--i-understand-this-overwrites-my-ft891-settings. Nothing changed.\n");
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

// The radio's own options into radio-ft891.conf, and radio = auto into the settings file when it names no radio. A settings
// file that holds an IC-7300's options from before (its set-up wrote them there) gets them copied to radio-ic7300.conf
// first, so that the IC-7300 still works when it is plugged in again.
int write_settings(const Ft891Args &a, const radio::ft891::Radio &r, const radio::ft891::Digirig *d, radio::ft891::Ptt ptt)
{
	if (a.config == "none") {
		std::printf("  No settings file (--no-config): start Signum with these options yourself:\n");
		for (const auto &kv : radio::ft891::signum_settings(r, d, ptt)) std::printf("    --%s %s\n", kv.first.c_str(), kv.second.c_str());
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
	fc.path = StartConfig::radio_path(sc.path, "ft891");
	fc.load();
	std::printf("  The FT-891's own settings, %s:\n", fc.path.c_str());
	for (const auto &kv : radio::ft891::signum_settings(r, d, ptt)) {
		if (kv.first == "tx-gain" && fc.has("tx-gain")) { std::printf("    tx-gain = %s (kept)\n", fc.get("tx-gain").c_str()); continue; }
		const std::string why = fc.set(kv.first, kv.second, ptt_ok);
		std::printf("    %s = %s%s\n", kv.first.c_str(), kv.second.c_str(), why.empty() ? "" : ("   (NOT written: " + why + ")").c_str());
		if (!why.empty()) rc = 1;
	}
	if (!d) std::printf("    (no Digirig found: set alsa = ... and ptt = ... in that file yourself)\n");
	return rc;
}
}  // namespace

int ft891_main(const Ft891Args &a)
{
	namespace ft = radio::ft891;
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
	const ft::Ptt ptt = a.ptt == "usb" ? ft::Ptt::USB : ft::Ptt::DIGIRIG;
	// ---- 1. find
	const auto all = ft::find();
	const auto digs = ft::find_digirigs();
	if (all.empty()) {
		std::fprintf(stderr, "No FT-891 found: no CP2105 USB serial chip (the radio's own USB port, 10c4:ea70).\n"
		                     "Is the radio switched on and its USB cable plugged in? (`ls /dev/serial/by-id/`, `lsusb`)\n");
		return 1;
	}
	std::printf("CP2105 (possible FT-891): %zu; Digirig: %zu\n", all.size(), digs.size());
	for (const auto &r : all) std::printf("  USB serial %s: CAT %s (%s)%s\n", r.serial.c_str(), r.cat_port.c_str(), r.cat_dev.c_str(), r.std_port.empty() ? "" : (", keying port " + r.std_port).c_str());
	for (const auto &d : digs) std::printf("  Digirig %s: PTT (RTS) %s, sound card %s\n", d.serial.c_str(), d.port.c_str(), d.alsa.c_str());
	std::vector<ft::Radio> pick;
	for (const auto &r : all) if (serial.empty() || r.serial == serial) pick.push_back(r);
	if (pick.empty()) { std::fprintf(stderr, "No FT-891 with USB serial %s here.\n", serial.c_str()); return 1; }
	if (pick.size() > 1 && !a.detect) { std::fprintf(stderr, "More than one CP2105: choose the radio with --ft891-serial N (the USB serial numbers above).\n"); return 1; }
	const ft::Digirig *dig = digs.size() == 1 ? &digs[0] : nullptr;
	if (digs.size() > 1) std::printf("  More than one Digirig: Signum's settings will not name one (set alsa and ptt yourself).\n");
	if (!dig && ptt == ft::Ptt::DIGIRIG && (a.configure)) std::printf("  No single Digirig: the set-up still sets the radio, but cannot fill in the sound card and PTT.\n");
	int rc = 0;
	for (const auto &r : pick) {
		std::printf("\nRadio %s:\n", r.serial.c_str());
		for (const auto &u : ic7300_port_users(r.cat_dev)) std::printf("  note: %s also has %s open; its traffic may take some of our answers (we ask again)\n", u.c_str(), r.cat_dev.c_str());
		util::SafePort port;
		ft::Plan plan;
		plan.ptt = ptt;
		plan.power_w = a.power;
		std::printf("  reading every setting (about 300 questions; under a minute)...\n");
		if (!ft::examine(port, r, plan, err, say)) { std::fprintf(stderr, "  %s\n", err.c_str()); rc = 1; continue; }
		// the table: only what matters (the full list is the backup file)
		std::printf("\n  %-28s %-22s %s\n", "Setting", "Now", !a.restore.empty() ? "Backup" : "Signum sets");
		for (const auto &row : plan.rows) {
			std::string nw;
			if (!a.restore.empty()) {
				bool in = false;
				for (const auto &kv : bk.values) if (kv.first == row.it->key) { in = true; if (!(row.read && row.now == kv.second)) nw = ft::shown(*row.it, kv.second); }
				if (!in || nw.empty()) continue;            // only what the restore changes
			} else {
				if (row.want.empty()) continue;              // only what the set-up looks at
				nw = row.new_s;
			}
			std::printf("  %-28s %-22s %s\n", row.it->name.c_str(), row.now_s.c_str(), nw.c_str());
		}
		if (a.backup || a.detect) {
			if (a.detect) {
				std::printf("\n  %d setting(s) would change. Nothing was changed (--detect-ft891 only reads).\n", plan.changes());
				if (dig) std::printf("  Signum would use: --alsa %s --ptt rts:%s\n", dig->alsa.c_str(), ptt == ft::Ptt::USB ? r.std_port.c_str() : dig->port.c_str());
				continue;
			}
			const std::string path = ft::backup_path(radio::ic7300::config_dir(), r.serial);
			const std::string why = ft::write_backup(plan, path, "a backup on request (--backup-ft891-settings)");
			if (!why.empty()) { std::fprintf(stderr, "  %s\n", why.c_str()); rc = 1; continue; }
			std::printf("\n  Saved: %s (nothing changed on the radio)\n  To put these settings back later: signum --restore-ft891-settings %s\n", path.c_str(), path.c_str());
			continue;
		}
		// ---- the warning
		const std::string bar(76, '=');
		std::printf("\n%s\n  WARNING: THIS RECONFIGURES YOUR RADIO\n%s\n", bar.c_str(), bar.c_str());
		if (a.restore.empty()) {
			const std::string w = ft::warning_text(plan, radio::ic7300::config_dir());
			for (size_t k = 0, e; k < w.size(); k = e + 1) { e = w.find('\n', k); if (e == std::string::npos) e = w.size(); std::printf("  %s\n", w.substr(k, e - k).c_str()); }
			std::printf("  %d setting(s) change (the list above). Keying: %s.\n", plan.changes(),
			            ptt == ft::Ptt::USB ? "RTS of the radio's own USB port (SSB PTT SELECT = RTS)" : "the Digirig's RTS through the rear DATA jack (SSB PTT SELECT = DAKY)");
		} else {
			std::printf("  Signum is about to write the settings in %s back to this FT-891\n"
			            "  (USB serial %s). The radio's present values of those settings will be LOST from the radio.\n"
			            "  It does not change the frequency or the memory channels, and it does not transmit.\n", a.restore.c_str(), r.serial.c_str());
		}
		std::printf("%s\n", bar.c_str());
		if (!confirm(a, a.restore.empty() ? "set-up" : "restore")) { rc = 1; continue; }
		std::printf("\n");
		const ft::Result res = a.restore.empty() ? ft::setup(port, plan, say) : ft::restore(port, plan, bk, say);
		std::printf("\n  %d written, %d read back as wanted, %d failed.\n", res.written, res.verified, res.failed);
		if (!res.backup.empty()) std::printf("  Backup of all the radio's settings before: %s\n  To put them back: signum --restore-ft891-settings %s\n", res.backup.c_str(), res.backup.c_str());
		if (!res.ok) { std::fprintf(stderr, "  %s\n", res.error.c_str()); rc = 1; continue; }
		if (!a.restore.empty()) { std::printf("  The radio is back as the backup had it.\n"); continue; }
		if (write_settings(a, r, dig, ptt)) rc = 1;
		std::printf("  Next: start Signum, then set the transmit level (docs/md/radio-ft891.md \"Transmit level\").\n");
	}
	return rc;
}

}  // namespace signum
