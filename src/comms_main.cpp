// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// comms_main.cpp: the program of the signum-comms package (./configure --profile=comms, docs/md/install.md "Three
// packages"): Signum without its HF modems. The same front end as the full program (src/web/frontend.cpp: the GUI
// and API, chat, file sync, bundles, mail, forms, the scheduler) over the transports that need no modem of ours
// (internet TCP, AX.25 through Dire Wolf, an external VARA modem, an external SCS PACTOR modem on a serial port), on a CommsCore (src/comms_core.hpp) instead of the
// modem's station core. There is no sound card, no PTT, no pty, no command interpreter and no audio loop: the main
// loop below is the one a training station runs (src/signum.cpp), ten times a second more often than it needs.
//
// Options of the HF modems (--alsa, --ptt, --mylevel, --telnet, ...) are taken and ignored with a line saying so, so
// a settings file written for signum-all still starts this program.
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "os_compat.hpp"

#include "app_events.hpp"
#include "comms_core.hpp"
#include "event_notify.hpp"
#include "knobs.hpp"
#include "metrics.hpp"
#include "mqtt.hpp"
#include "radio/gps.hpp"
#include "start_config.hpp"
#include "sync/signing.hpp"
#include "tnc_core.hpp"
#include "training_setup.hpp"
#include "transport/own_vara.hpp"
#include "util/json_mini.hpp"
#include "util/sd_notify.hpp"
#include "util/state_dir.hpp"
#include "util/station_log.hpp"

#ifndef SIGNUM_VERSION
#define SIGNUM_VERSION "dev"
#endif

static volatile std::sig_atomic_t g_stop = 0;
static double mono_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static void on_stop_signal(int sig) { g_stop = sig; }

static void usage(FILE *f)
{
	std::fprintf(f,
	    "signum %s: Signum without its HF modems (the signum-comms package, --profile=comms)\n\n"
	    "  --call CALL            this station's call sign (default N0CALL)\n"
	    "  --position LAT,LON|LOC this station's position (decimal degrees, or a Maidenhead locator), for its node record\n"
	    "  --position-precision P what a node record carries of it: none, grid4 (default), grid6, ll2, ll3, ll4, ll5 (exact)\n"
	    "  --grid LOC             a locator for the position, when nothing else gives one\n"
	    "  --gps [on|off|HOST:PORT]  this station's position from gpsd (default 127.0.0.1:2947); --no-gps-position: never\n"
	    "  --gps-units imperial|metric  the units of the GPS readouts (this build has no front panel; the API reports it)\n"
	    "  --position-from-gps on|off  gpsd's fix (--gps) is this station's position; default off\n"
	    "  --config FILE          the settings file (default ~/.config/signum/signum.conf); --no-config: none\n"
	    "  --on-event CMD         run a command on key events (docs/md/monitoring.md)\n"
	    "  --station-log [off|PATH]  one JSON line per event (default STATE/stationlog.jsonl)\n"
	    "  --metrics [ADDR:]PORT  Prometheus metrics (docs/md/monitoring.md)\n"
	    "  --mqtt HOST[:PORT]     publish state and events to an MQTT broker; --mqtt-id, --mqtt-topic, --mqtt-user,\n"
	    "                         --mqtt-pass, --mqtt-pass-file\n"
	    "  --quiet                no log lines on the console\n"
	    "  --list-knobs           every environment variable Signum reads (src/knobs.hpp), then exit\n"
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
	    "  --encryption off|signing|verify|on  THE SWITCH (docs/md/signing.md): off (default) signs nothing on the air and\n"
	    "                         checks no signature; signing signs node records, aliases, bundles and bulletins and\n"
	    "                         checks what arrives; verify also checks the other Signum's key on every link over an\n"
	    "                         external modem (data in clear); on ENCRYPTS those links (the modem's own encryption,\n"
	    "                         wrol-xara, where it has it, else Signum's payload encryption; never in clear). on is\n"
	    "                         ILLEGAL ON THE AMATEUR BANDS and needs --encryption-ack NOT-AMATEUR (docs/md/encryption.md)\n"
	    "  --encryption-ack NOT-AMATEUR  the acknowledgement that this station is not on the amateur bands\n"
	    "  --encryption-trust stored|tofu|verified  first contact with a station's key (default tofu); --verify-trust: the\n"
	    "                         same for verify (default stored)\n"
	    "  --sign on|off          verify: an authentication tag on every record (default off)\n"
	    "  --encryption-wait S    the handshake at most S s (10-600, default 60; post-quantum at least 180)\n"
	    "  --encryption-compression on|off  compress before encrypting (zstd, Signum to Signum; default on)\n"
	    "  --encryption-pq on|off  require the post-quantum hybrid (X25519 + ML-KEM-768; both stations must; default off)\n"
#else
	    "  --encryption off|signing  THE SWITCH (docs/md/signing.md): off (default) signs nothing on the air and checks no\n"
	    "                         signature; signing signs node records, aliases, bundles and bulletins and checks what\n"
	    "                         arrives. (Encryption over the modems needs a build with encryption: the release packages)\n"
#endif
	    "  --crypto-check         the readiness check (keys, backup, rosters, every known station), print it, exit\n"
#ifndef SIGNUM_NO_NETWORK
	    "Training mode (docs/md/training.md): a separate network for learning, no radio at all\n"
	    "  --training NAME|off    start as a node of training network NAME: its own keys, folders and settings (under\n"
	    "                         --training-dir), links are TCP, shown as simulated transports. Also training = NAME in\n"
	    "                         the settings file (the Configure tab's Training switch); off: real\n"
	    "  --training-dir DIR     where the training node keeps everything (default ~/.local/state/signum-training/NAME)\n"
	    "  --training-speed S     instant | fast (20x, the default) | real | a factor 1-100: how fast the simulated links are\n"
#endif
	    "  --version, --help\n"
	    "\nThis is the signum-comms package: the network, chat and file sync, with no HF modem (no PACTOR, no GQTor, no\n"
	    "sound card, soundings, ALE, tune tone, rig keying or host interfaces). The options of those (--alsa, --ptt, --mylevel,\n"
	    "--telnet, --vara, ...) are taken and ignored, so a settings file written for signum-all still starts.\n\n",
	    SIGNUM_VERSION);
	signum::frontend_usage(f);
}

// The options of the HF modems: taken and ignored here (docs/md/install.md "Three packages").
static bool modem_option(const std::string &a, int &i, int argc, char **argv)
{
	static const char *valued[] = {"--pty", "--alsa", "--alsa-mixer", "--rig-freq", "--own-rigctld", "--rig-mode", "--rig-power", "--allow-calls",
	                               "--audio-in", "--audio-out", "--det-ctl", "--det-decode-ms", "--duration", "--ptt", "--rts", "--max-key", "--tx-gain",
	                               "--tones", "--mylevel", "--gqtor-call", "--gqtor-min", "--sound-hz", "--sound-chan", "--peer-marker", "--alc-warn",
	                               "--tune-tone", "--tune-hz", "--tune-db", "--tune-method", "--cal", "--rt-latency", "--audio-ppm", "--prime-ms",
	                               "--cpu-clock", "--autocal-state", "--autocal-max-ms", "--pduplex", "--pdtimer", "--cpu-adaptive", "--rx-noise",
	                               "--telnet", "--telnet-bind", "--telnet-auth", "--vara", "--vara-bind", "--vara-ptt", "--ardop", "--ardop-bind",
	                               "--ardop-ptt", "--radio", "--plaintext-compression"};
	static const char *flags[] = {"--pace", "--gqtor-only", "--sound-rx", "--p3-unproto-rx", "--no-autocal"};
	static const char *optional[] = {"--sound-once", "--listen"};   // an optional value
	for (const char *o : valued)
		if (a == o) {
			if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", o); std::exit(2); }
			std::fprintf(stderr, "[modem] %s %s: ignored, not in this build (the signum-comms package has no HF modem)\n", o, argv[i + 1]);
			i++;
			return true;
		}
	for (const char *o : flags)
		if (a == o) { std::fprintf(stderr, "[modem] %s: ignored, not in this build (the signum-comms package has no HF modem)\n", o); return true; }
	for (const char *o : optional)
		if (a == o) {
			if (i + 1 < argc && argv[i + 1][0] != '-') i++;
			std::fprintf(stderr, "[modem] %s: ignored, not in this build (the signum-comms package has no HF modem)\n", o);
			return true;
		}
	return false;
}

// The settings file's options that make no sense here, left out of the Configure tab's list
static bool modem_key(const std::string &k)
{
	static const char *keys[] = {"mylevel", "gqtor-call", "gqtor-only", "gqtor-min", "tones", "listen", "allow-calls", "p3-unproto-rx", "peer-marker",
	                             "alc-warn", "cpu-adaptive", "pduplex", "pdtimer", "tune-tone", "tune-method", "tune-hz", "tune-db", "alsa", "alsa-mixer",
	                             "ptt", "rig-freq", "own-rigctld", "rig-mode", "rig-power", "sound-rx", "sound-hz", "sound-chan", "sound-sign",
	                             "max-key", "tx-gain", "cpu-clock", "cal", "no-autocal", "autocal-state", "autocal-max-ms", "audio-ppm", "rt-latency",
	                             "prime-ms", "pty", "telnet", "telnet-bind", "telnet-auth", "vara", "vara-bind", "vara-ptt", "ardop", "ardop-bind",
	                             "ardop-ptt", "radio", "modem-only", "plaintext-compression"};
	for (const char *x : keys) if (k == x) return true;
	return false;
}

int main(int argc, char **argv)
{
	os::init_environment();
	os::line_buffered_stdout();
	for (int i = 1; i < argc; i++)
		if (!std::strcmp(argv[i], "--list-knobs")) { signum::knobs::list(stdout); return 0; }
	if (const int rc = training_setup(argc, argv)) return rc;   // (before anything reads a path: training.hpp)
	std::string position_spec, position_prec, grid, gps_spec, gps_units, pos_from_gps, on_event_cmd, station_log_spec = "on", call = "N0CALL";
	std::string key_dir, level = "off";   // --key-dir, --encryption (the switch; docs/md/signing.md)
	// the switch's settings for the links over the external modems (an encryption build: payload_channel.hpp)
	std::string enc_ack, enc_trust = "tofu", enc_vtrust = "stored", enc_sign = "off", enc_comp = "on", enc_pq = "off";
	double enc_wait = 60;
	(void)enc_wait;   // (read only in a build with encryption)
	bool quiet = false, crypto_check = false;
	signum::MetricsServer metrics;
	signum::mqtt::Telemetry mqtt;
	// The settings file first (src/start_config.hpp), then the command line, which wins.
	signum::StartConfig scfg;
	scfg.path = signum::StartConfig::default_path();
	for (int i = 1; i < argc; i++) {
		const std::string a = argv[i];
		if (a == "--no-config") scfg.path.clear();
		else if (a == "--config" && i + 1 < argc) { ++i; if (!signum::training::on()) scfg.path = argv[i]; }
		else if (a == "--help" || a == "-h" || a == "--version") { scfg.path.clear(); break; }
	}
	scfg.load();
	for (const auto &w : scfg.warnings) std::fprintf(stderr, "[config] %s\n", w.c_str());
	std::vector<std::string> args_s = scfg.args();
	const size_t n_file_args = args_s.size();
	for (int i = 1; i < argc; i++) args_s.push_back(argv[i]);
	std::vector<char *> av{argv[0]};
	for (auto &x : args_s) av.push_back(&x[0]);
	av.push_back(nullptr);
	argc = int(av.size()) - 1;
	argv = av.data();
	for (int i = 1; i < argc; i++) {
		const std::string a = argv[i];
		auto val = [&]() -> const char * { if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", a.c_str()); std::exit(2); } return argv[++i]; };
		if (a == "--key-dir") { key_dir = val(); continue; }   // (this package's key store, shared with the transports: comms_core.hpp)
		if (a == "--encryption") {
			level = val();
			const std::string e = hfsync::signing::level_refusal(level);
			if (!e.empty()) { std::fprintf(stderr, "%s\n", e.c_str()); return 2; }
			continue;
		}
		if (a == "--crypto-check") { crypto_check = true; continue; }
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
		{
			auto bad = [&](const char *why) { std::fprintf(stderr, "bad %s (%s)\n", a.c_str(), why); std::exit(2); };
			signum::crypto::Trust t;
			if (a == "--encryption-ack") { enc_ack = val(); continue; }
			if (a == "--encryption-trust") { enc_trust = val(); if (!signum::crypto::parse_trust(enc_trust, t)) bad("stored, tofu or verified"); continue; }
			if (a == "--verify-trust") { enc_vtrust = val(); if (!signum::crypto::parse_trust(enc_vtrust, t)) bad("stored, tofu or verified"); continue; }
			if (a == "--sign") { enc_sign = val(); if (enc_sign != "on" && enc_sign != "off") bad("on or off"); continue; }
			if (a == "--encryption-compression") { enc_comp = val(); if (enc_comp != "on" && enc_comp != "off") bad("on or off"); continue; }
			if (a == "--encryption-pq") {
				enc_pq = val();
				if (enc_pq != "on" && enc_pq != "off") bad("on or off");
				if (enc_pq == "on" && !hfsync::signing::pqc_built()) bad("this Signum was built without post-quantum encryption: ./configure --enable-pqc");
				continue;
			}
			if (a == "--encryption-wait") { const char *v = val(); char *e = nullptr; enc_wait = std::strtod(v, &e); if (e == v || *e || enc_wait < 10 || enc_wait > 600) bad("10-600 s"); continue; }
		}
#endif
		if (signum::frontend_arg(i, argc, argv)) continue;
		if (a == "--no-config") continue;
		if (a == "--config") { val(); continue; }
		if (a == "--training" || a == "--training-dir" || a == "--training-speed") { val(); continue; }   // (training_setup read them)
		if (a == "--call") call = val();
		else if (a == "--position") position_spec = val();
		else if (a == "--position-precision") position_prec = val();
		else if (a == "--grid") { grid = val(); for (auto &c : grid) c = char(std::toupper(uint8_t(c))); }
		else if (a == "--no-gps-position") {}   // (read from the real command line only, below)
		else if (a == "--position-from-gps") { pos_from_gps = val(); if (pos_from_gps != "on" && pos_from_gps != "off") { std::fprintf(stderr, "bad --position-from-gps %s (on or off)\n", pos_from_gps.c_str()); return 2; } }
		else if (a == "--gps-units") { gps_units = val(); if (gps_units != "imperial" && gps_units != "metric") { std::fprintf(stderr, "bad --gps-units %s (imperial or metric)\n", gps_units.c_str()); return 2; } }
		else if (a == "--gps") gps_spec = (i + 1 < argc && argv[i + 1][0] != '-') ? std::string(argv[++i]) : std::string("on");
		else if (a == "--on-event") on_event_cmd = val();
		else if (a == "--station-log") station_log_spec = (i + 1 < argc && argv[i + 1][0] != '-') ? std::string(argv[++i]) : std::string("on");
		else if (a == "--mqtt") { if (!signum::mqtt::parse_hostport(val(), mqtt.conn.host, mqtt.conn.port)) { std::fprintf(stderr, "bad --mqtt (HOST[:PORT])\n"); return 2; } mqtt.given = true; }
		else if (a == "--mqtt-id") mqtt.id = val();
		else if (a == "--mqtt-topic") mqtt.prefix = val();
		else if (a == "--mqtt-user") mqtt.conn.user = val();
		else if (a == "--mqtt-pass") mqtt.conn.pass = val();
		else if (a == "--mqtt-pass-file") { std::string e; if (!signum::mqtt::read_secret_file(val(), mqtt.conn.pass, e)) { std::fprintf(stderr, "--mqtt-pass-file: %s\n", e.c_str()); return 2; } }
		else if (a == "--metrics") {
			std::string v = val();
			const size_t colon = v.rfind(':');
			if (colon != std::string::npos) { metrics.bind_addr = v.substr(0, colon); v = v.substr(colon + 1); }
			metrics.port = std::atoi(v.c_str());
			metrics.port_given = true;
			if (metrics.port < 0 || metrics.port > 65535) { std::fprintf(stderr, "bad --metrics ([ADDR:]PORT)\n"); return 2; }
		}
		else if (a == "--quiet") quiet = true;
		else if (a == "--version") {
			// the second line says what this build is (docs/md/signing.md, docs/md/install.md "Three packages")
			namespace sg = hfsync::signing;
			std::printf("Signum %s\nbuild: signum-comms (comms profile: the network and chat, no HF modems), %s, internet links encrypted, software updates off\n"
			            "crypto: %s, post-quantum %s\n"
			            "Copyright (C) 2026 Jeff Francis, N0GQ\n"
			            "License GPLv3+: GNU GPL version 3 or later <https://www.gnu.org/licenses/gpl-3.0.html>.\n"
			            "This is free software: you are free to change and redistribute it.\n"
			            "There is NO WARRANTY, to the extent permitted by law.\n", SIGNUM_VERSION,
			            !sg::capable() ? "nothing signed or encrypted on the air" : sg::can_encrypt() ? "signing, keys and rosters built in (off until switched on: --encryption signing)" : "signing built in (off until switched on: --encryption signing)",
			            sg::openssl_version().c_str(), sg::pqc_built() ? (sg::pqc_works() ? "X25519+ML-KEM-768 (internet links)" : "built, but this libcrypto has no ML-KEM-768") : "not built");
			return 0;
		}
		else if (a == "--help" || a == "-h") { usage(stdout); return 0; }
		else if (modem_option(a, i, argc, argv)) {}
		else { std::fprintf(stderr, "unknown argument %s (--help)\n", a.c_str()); return 2; }
	}
	if (scfg.read) {
		std::string shown;
		for (size_t k = 0; k < n_file_args; k++) {
			const std::string &x = args_s[k];
			const bool secret = k > 0 && (args_s[k - 1] == "--mqtt-pass" || args_s[k - 1] == "--web-auth" || args_s[k - 1] == "--ws-auth");
			shown += " " + (secret ? std::string("***") : x);
		}
		std::printf("[config] settings file %s:%s\n", scfg.path.c_str(), shown.empty() ? " (no options)" : shown.c_str());
	}
	if (signum::training::on()) { gps_spec.clear(); }   // (training: no GPS is read)
	{
		std::string why;
		if (!signum::state_lock(why)) std::printf("[state] WARNING: %s. Until then the scheduler stays off, and chat, sync and the station log share it.\n", why.c_str());
		else if (!why.empty()) std::printf("[state] %s (not locked)\n", why.c_str());
		std::printf("[state] state folder %s\n", signum::state_root().c_str());
	}
	for (auto &c : call) c = char(std::toupper(uint8_t(c)));
	std::printf("signum %s: %s, no HF modem (the signum-comms package)\n", SIGNUM_VERSION, call.c_str());

	signum::CommsCore core(SIGNUM_VERSION);
	core.set_mycall(call);
	core.log_out = [&](const std::string &s) { if (!quiet) std::fputs(s.c_str(), stdout); };
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
	{   // the switch over the external modems (payload_channel.hpp): on needs the acknowledgement, as in signum-all
		namespace sc = signum::crypto;
		std::string ackw = enc_ack;
		for (auto &c : ackw) c = char(std::toupper(uint8_t(c)));
		core.payload_ack = ackw == sc::kAck;
		if (level == "on" && !core.payload_ack) {
			std::fprintf(stderr, "%s\nRefusing to start: --encryption on needs --encryption-ack %s (or encryption-ack = %s in the settings file).\n", sc::kLegalWarning, sc::kAck, sc::kAck);
			return 2;
		}
		sc::PayloadPolicy &po = core.payload_opts;
		sc::parse_trust(level == "verify" ? enc_vtrust : enc_trust, po.trust);
		po.sign = enc_sign == "on";
		po.compress = enc_comp == "on";
		po.pq = enc_pq == "on";
		po.wait_s = enc_wait;
		if (level == "on") std::printf("[crypto] ENCRYPTION ON over the external modems. %s\n[crypto] %s\n", sc::kLegalWarning, sc::kNoPlainFallback);
	}
#endif
	hfsync::signing::set_level(level);
	if (hfsync::signing::capable()) std::printf("[crypto] %s\n", hfsync::signing::level_text().c_str());
	core.keys_start(key_dir);
	if (level == "on" || level == "verify") { const std::string k = core.keys_auto(); if (!k.empty()) std::printf("[crypto] %s\n", k.c_str()); }
	if (crypto_check) {   // the readiness check (keydesk.hpp): print, exit
		std::fputs(core.desk().check_text(false).c_str(), stdout);
		return 0;
	}
	if (!position_spec.empty() && !core.position().set_fixed(position_spec)) { std::fprintf(stderr, "bad --position %s: LAT,LON (decimal degrees) or a locator\n", position_spec.c_str()); return 2; }
	if (!position_prec.empty()) { signum::pos::Prec pp; if (!signum::pos::parse_prec(position_prec, pp)) { std::fprintf(stderr, "bad --position-precision %s: none, grid4, grid6, ll2, ll3, ll4, ll5 (exact)\n", position_prec.c_str()); return 2; } core.position().prec = pp; }
	if (!grid.empty()) core.position().set_legacy_grid(grid);
	{
		// What this run was started with (the settings file's and the command line's options, the last of each), for
		// the Configure tab's "now" beside each next-start setting.
		std::vector<std::pair<std::string, std::string>> running;
		auto put = [&](const std::string &k, const std::string &v) {
			for (auto &kv : running) if (kv.first == k) { kv.second = v; return; }
			running.emplace_back(k, v);
		};
		for (size_t k = 0; k < args_s.size(); k++) {
			const std::string &x = args_s[k];
			if (x.size() < 3 || x[0] != '-' || x[1] != '-') continue;
			const std::string key = x.substr(2);
			if ((key == "web-auth-file" || key == "ws-auth-file") && k + 1 < args_s.size()) { put(key.substr(0, key.size() - 5), "(from " + args_s[++k] + ")"); continue; }
			const signum::StartOpt *o = signum::StartConfig::find(key);
			if (!o || modem_key(key)) continue;
			if (o->kind == signum::StartOpt::FLAG) { put(key, "on"); continue; }
			if (k + 1 < args_s.size()) put(key, args_s[++k]);
		}
		auto mask = [](const std::string &k, const std::string &v) {
			if (k == "mqtt-pass") return std::string("***");
			if ((k == "web-auth" || k == "ws-auth") && v.rfind("(from ", 0) != 0) return v.substr(0, v.find(':')) + ":***";
			return v;
		};
		auto obj = [mask](const std::vector<std::pair<std::string, std::string>> &m) {
			std::string j = "{";
			for (const auto &kv : m) j += (j.size() > 1 ? "," : "") + jsonm::quote(kv.first) + ":" + jsonm::quote(mask(kv.first, kv.second));
			return j + "}";
		};
		core.startup_json_fn = [&scfg, running, obj]() {
			std::string opts;
			for (const auto &o : signum::start_opts()) if (!modem_key(o.key)) opts += (opts.empty() ? "" : ",") + jsonm::quote(o.key);
			std::vector<std::pair<std::string, std::string>> vals;
			for (const auto &kv : scfg.values) if (!modem_key(kv.first)) vals.push_back(kv);
			return "{\"file\":" + jsonm::quote(scfg.path) + ",\"radio_file\":\"\",\"read\":" + (scfg.read ? "true" : "false") + ",\"values\":" + obj(vals) +
			       ",\"running\":" + obj(running) + ",\"options\":[" + opts + "]}";
		};
		core.startup_set_fn = [&scfg](const std::string &k, const std::string &v) {
			return scfg.set(k, v, [](const std::string &x) { return x == "none"; });
		};
	}
	{
		std::string err;
		signum::own_ardop_port = 0;
		signum::own_vara_port = 0;   // (no VARA-style server of ours: --vara-modem may use any port)
		if (!signum::frontend_start(core, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
		metrics.health = &core.health();
		if (!metrics.start(core, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
		mqtt.health = &core.health();
		mqtt.training = signum::training::net();
		if (!mqtt.start(core)) return 2;
	}
	os::install_stop_signals(on_stop_signal);

	signum::GpsReader gps_reader;                     // --gps: this station's position from gpsd (src/radio/gps.hpp)
	if (!gps_units.empty()) core.position().set_units(gps_units);
	if (pos_from_gps == "on") core.position().set_from_gps(true);
	bool gps_on = false;
	// --no-gps-position (docs/md/position.md): from the real command line only; with --gps: refuse to start
	bool no_gps_position = false, gps_cmdline = false;
	for (int i = 1 + int(n_file_args); i < argc; i++) {
		if (!std::strcmp(argv[i], "--no-gps-position")) no_gps_position = true;
		if (!std::strcmp(argv[i], "--gps")) gps_cmdline = !(i + 1 < argc && !std::strcmp(argv[i + 1], "off"));
	}
	if (no_gps_position) {
		if (gps_cmdline) { std::fprintf(stderr, "signum: --gps and --no-gps-position together: give one or the other\n"); return 2; }
		if (!gps_spec.empty() && gps_spec != "off") std::printf("[gps] the settings file's gps = %s is ignored: --no-gps-position\n", gps_spec.c_str());
		gps_spec.clear();
		core.position().gps_lock();
		std::printf("[gps] GPS position locked off (--no-gps-position): no gpsd is read, and none can be set until a restart without it\n");
	}
	if (!gps_spec.empty() && gps_spec != "off") {
		const std::string g = gps_spec == "on" ? "127.0.0.1:2947" : gps_spec;
		if (gps_reader.start(g)) { gps_on = true; core.position().gps_enabled(true); core.position().gps_target(g); std::printf("[gps] this station's position from gpsd at %s\n", g.c_str()); }
		else std::printf("[gps] --gps %s: not HOST:PORT (ignored)\n", gps_spec.c_str());
	}
	signum::EventNotify notifier;                     // --on-event: run a command on key events (src/event_notify.hpp)
	if (!on_event_cmd.empty()) { notifier.start(on_event_cmd); std::printf("[event] --on-event %s\n", on_event_cmd.c_str()); }
	auto emit_ev = [&](const std::string &e, std::vector<std::string> a = {}) { notifier.emit(e, a); mqtt.event(e, a); };   // --on-event and --mqtt say the same things
	core.notify_fn = [&emit_ev](const std::string &e, const std::vector<std::string> &a) { emit_ev(e, a); };
	mqtt.on_collision = emit_ev;
	mqtt.freq_hz = []() { return 0.0; };
	std::string slog_path;                            // --station-log [off|PATH]: one JSON line per event (src/util/station_log.hpp)
	if (station_log_spec == "on") slog_path = signum::state_root() + "/stationlog.jsonl";
	else if (station_log_spec != "off") slog_path = station_log_spec;
	signum::StationLog station_log(slog_path);
	const bool slog_on = !slog_path.empty();
	if (slog_on) std::printf("[log] --station-log: a line per event appended to %s\n", slog_path.c_str());
	// A front-end application's events (the sync's "sync-held"): --on-event, --mqtt and the station log
	signum::app_event_hook() = [&](const std::string &e, const std::vector<std::string> &a, const std::string &j) {
		if (!e.empty()) emit_ev(e, a);
		if (slog_on && !j.empty()) station_log.note(j);
	};

	std::printf("[comms] running without a modem: the GUI on its port, the network over TCP, Dire Wolf, VARA modems and SCS modems\n");
	const double t0 = mono_s();
	uint64_t k = 0;
	while (!g_stop) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
		k++;
		core.mono_s = mono_s();
		signum::frontend_pump(core);
		metrics.pump();
		mqtt.pump();
		if (k % 100 == 0) {   // once a second
			std::string gq;
			if (core.take_gps_request(gq)) {
				if (gps_reader.retarget(gq)) { gps_on = gq != "off"; core.position().gps_enabled(gps_on); core.position().gps_target(gq); }
			}
			if (gps_on) { double la, lo, age; const int m = gps_reader.fix(la, lo, age); core.position().gps_fix(la, lo, m, core.mono_s - age); }
			core.service();
			signum::sd_notify("WATCHDOG=1");
		}
	}
	std::printf("[signum] %s: exiting\n", g_stop == SIGINT ? "SIGINT" : g_stop == SIGHUP ? "SIGHUP" : "SIGTERM");
	signum::frontend_stop();
	metrics.stop();
	mqtt.stop();
	(void)t0;
	return signum::training::mode().restart_code;   // (75 after the Training switch: a service starts it again)
}
