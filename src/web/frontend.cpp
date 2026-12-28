// frontend.cpp: signum's front ends on one port: the web GUI over HTTP
// (www/index.html), the JSON WebSocket API the GUI and the TUI speak (the
// protocol is in src/web/README.md), and the command shell on a WebSocket: /shell, a raw byte
// stream attached to the command interpreter exactly as a pty client is
// (terminal mode and JHOST1/JHOST4 host mode).
//
// Threading (tnc_core.hpp): everything here that touches the Core runs in
// frontend_pump(), on the core's loop thread. The server (ws_server.hpp)
// has its own thread; the two meet only in its try_lock queues, so the
// pump never blocks.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include <dirent.h>
#include "util/state_dir.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <thread>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../tnc_core.hpp"
#include "ws_server.hpp"
#ifndef SIGNUM_NO_NETWORK   // (the modem profile has no chat, sync, scheduler or network transports: docs/md/install.md "Three packages")
#include "../chat/chat_iface.hpp"
#include "../sync/sync_iface.hpp"
#endif
#include "../app_events.hpp"
#ifndef SIGNUM_NO_NETWORK
#include "../sched/sched_iface.hpp"
#include "../transport/station.hpp"
#include "../transport/kbd_link.hpp"
#include "dest_iface.hpp"
#endif
#include "../start_config.hpp"
#include "../sync/signing.hpp"
#include "../util/flavors.hpp"
#include "../crypto/keydesk.hpp"
#include "../util/json_mini.hpp"
#include "../util/waterfall.hpp"
#ifndef SIGNUM_NO_MODEM
#include "../util/opus_tap.hpp"
#else
namespace signum {
// the signum-comms package hears no audio (and links no Opus): the RX-audio stream is never available
struct OpusTap {
	bool ok() const { return false; }
	bool init() { return false; }
	template <class F> void feed(const int16_t *, size_t, F) {}
	static std::string hello_json() { return "{}"; }
};
}  // namespace signum
#endif
#ifndef SIGNUM_NO_RIG   // (the Windows build has no serial rig set-up: src/os_compat.hpp)
#include "../radio/ic7300.hpp"
#include "../radio/ic7300_power.hpp"
#include "../radio/ptt.hpp"
#endif

#include <mutex>
#include "knobs.hpp"

namespace signum {
namespace {

// ---- options -------------------------------------------------------------------
struct Options {
	bool on = true;
	std::string addr = "127.0.0.1";
	int port = 8770;
	std::string web_auth, ws_auth;     // "user:pass", "" = open
	std::string gui;                   // directory served over HTTP ("" = found at start)
	std::string chat_dir;              // --chat-dir: where chat histories live ("" = default state dir)
	bool chat_listen = true;           // --chat-listen [on|off]: accept incoming chat calls at start (on by default)
	std::string sync_dir;              // --sync-dir: where the per-peer sync folders live ("" = ~/signum)
	bool sync_listen = true;           // --sync-listen [on|off]: accept incoming sync calls at start (on by default)
	std::vector<std::string> watch;    // --watch LINE (repeatable): the declared watch plan in our node record (nodes.md)
	std::string station_kind;          // --station-kind fixed,portable,mobile|none: how this station is operated, letters ("" = the saved one, "-" = none)
	std::string area;                  // --area NAME|none: this station's area for the run (routing.md "Areas and the backbone"; "" = the saved one)
	int backbone = -1;                 // --backbone on|off: a backbone node for the run (-1: the saved setting)
	int emergency_power = -1;          // --emergency-power yes|no: backup power in an outage, for the run (-1: the saved setting)
	// the scheduler (docs/md/schedule.md)
	bool rules_us = true;              // --rules us|none
	bool sched_off = false;            // --sched off
	std::string sched_rig;             // --sched-rig HOST:PORT
	std::string dest_tune = "all";     // --dest-tune all|own|off: picking a station in Chat or Sync tunes the radio (dest_iface.hpp)
	int sched_presence = 10;           // --sched-presence MIN
	bool sound_sign = false;           // --sound-sign on|off (docs/md/sounding.md "Signed soundings")
	// gateway services (docs/md/gateways.md)
	std::string gw_spacewx;            // --gw-spacewx on|off|URL: publish SWPC space weather ("" / off: no)
	std::string gw_mail;               // --gw-mail FILE: the mail gateway's settings ("" = no)
	// software updates (docs/md/updates.md): command line only, never a Configure field or an API setting
#ifdef SIGNUM_UPDATES
	std::string updates = "notify";    // --updates off|notify|fetch|install=auto
#else
	std::string updates = "off";       // (turned off in every build: docs/md/updates.md)
#endif
	std::string updates_installer;     // --updates-installer "CMD ARGS" (default: sudo -n <datadir>/signum-update-install)
	std::string updates_pubkey;        // --updates-pubkey FILE: a TEST build only (64 hex)
	// modem-only (docs/md/modem-only.md): Signum is only a modem. No soundings, scheduler, chat or sync listening,
	// network, gateways or updates; the API refuses their requests and the GUI shows only the modem's tabs.
	bool modem_only = false;           // --modem-only [on|off] (settings file: modem-only = on)
} opt;
#ifndef SIGNUM_NO_NETWORK
transport::Station g_transports;   // the transports under sync (its options are read before the front end starts)
#endif

bool read_cred_file(const std::string &path, std::string &out, std::string &err)
{
	FILE *f = std::fopen(path.c_str(), "r");
	if (!f) { err = "cannot read " + path; return false; }
	char b[512];
	out.clear();
	while (std::fgets(b, sizeof b, f)) {
		std::string l = b;
		while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back();
		if (l.empty() || l[0] == '#') continue;
		out = l;
		break;
	}
	std::fclose(f);
	struct stat st{};
	if (::stat(path.c_str(), &st) == 0 && (st.st_mode & 077)) std::fprintf(stderr, "[ws] warning: %s can be read by others\n", path.c_str());
	if (out.find(':') == std::string::npos) { err = path + ": expected USER:PASS"; return false; }
	return true;
}

bool dir_has_index(const std::string &d)
{
	struct stat st{};
	return !d.empty() && ::stat((d + "/index.html").c_str(), &st) == 0;
}

// The GUI directory: --gui, else <binary>/../www, <binary>/www, ./www, then the compiled-in data directory.
std::string find_gui()
{
	if (!opt.gui.empty()) return opt.gui;
	const std::string exe = os::exe_path();
	if (!exe.empty()) {
		std::string d(exe);
		d = d.substr(0, d.rfind('/'));
		for (const std::string &c : {d + "/../www", d + "/www", d + "/../share/signum/www"})
			if (dir_has_index(c)) return c;
	}
	if (dir_has_index("www")) return "www";
#ifdef SIGNUM_DATADIR
	if (dir_has_index(SIGNUM_DATADIR "/www")) return SIGNUM_DATADIR "/www";   // compiled in by ./configure
#endif
	return "";
}

// JSON text from the GUI arrives as UTF-8; the reference unit stream is bytes. Code points
// U+0000-U+00FF become one byte each (the Latin-1 rule of src/web/README.md);
// anything else (not representable) becomes '?'.
std::string utf8_to_latin1(const std::string &s)
{
	std::string o;
	for (size_t i = 0; i < s.size();) {
		const unsigned char c = (unsigned char)s[i];
		uint32_t cp; int n;
		if (c < 0x80) { cp = c; n = 1; }
		else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) { cp = (c & 0x1Fu) << 6 | ((unsigned char)s[i + 1] & 0x3Fu); n = 2; }
		else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) { cp = 0x800; n = 3; }
		else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) { cp = 0x10000; n = 4; }
		else { cp = c; n = 1; }   // not UTF-8 at all: the byte as it is
		o += cp < 0x100 ? char(cp) : '?';
		i += size_t(n);
	}
	return o;
}

double now_s()
{
	static const auto t0 = std::chrono::steady_clock::now();
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// ---- the front end ----------------------------------------------------------------
struct Client {
	bool authed = false;
	bool shell = false;     // a /shell client: raw bytes, attached at once
	int core_id = 0;        // the core's stream client (shell, or the web terminal after term_open)
	bool wf = false;        // asked for the waterfall
	bool rxaudio = false;   // asked for the RX-audio Opus stream
};

struct LinkRec {          // this run's links (the GUI's link list; not kept across runs)
	double start = 0, end = 0;
	long long unix_start = 0, unix_end = 0;
	std::string call, role;
	int plevel = 0, level_max = 0, level_last = 0;
	long rx_bytes = 0, tx_bytes = 0;
};

class Frontend {
public:
	Core *core = nullptr;
	wss::Server ws;
	std::map<int, Client> cl;
	std::string rx_hist;                       // the last 4 KB received (sent to a new client)
	std::deque<std::string> log_ring;          // the last log lines (JSON messages, as sent)
	std::vector<LinkRec> links;
	bool link_open = false;
	std::string panel_last;
	// The CPU temperature (the Pi gets hot: owner, 2026-11-12), read by its own thread every 2 s
	// off the core's loop (a file read may block), in milli-degrees C; INT_MIN: not available.
	// Every panel message carries it as "cpu_temp_c" (null when not available).
	std::atomic<int> temp_mc{INT_MIN};
	std::atomic<bool> temp_stop{false};
	std::thread temp_thr;
	int temp_sent = INT_MIN;
	bool temp_sent_once = false;
	std::string settings_last;
	double settings_t = 0;
	double node_pos_t = -1e9;                 // our position for our node record: last looked at, last sent
	std::string node_pos_last;
	std::string sched_sync_last;            // the schedule's sync entries last sent to the router
	std::string watch_auto_last;            // the schedule's and the modems' watch plan last sent for our node record
	wfall::Waterfall wf{10};
	int wf_n = 0;
	int wf_tx_tail = 0;     // samples of TX rows still to come after our audio ended (audio())
	signum::OpusTap opus;
	int rxaudio_n = 0;
	double tone_lo = 1400, tone_hi = 1600, afc = 0;
	bool ptt = false;
	std::string gui_dir;
	// The IC-7300 set-up (src/radio/ic7300.hpp), run by a thread of its own (CI-V takes seconds): its
	// messages go out through rig_out, taken by pump(); the settings it leaves for the settings file are
	// written by pump() (the core's thread) when it is done.
	std::thread rig_thr;
	std::atomic<bool> rig_busy{false}, rig_done{false};
	bool rig_held = false;
	std::mutex rig_mu;
	std::deque<std::string> rig_out;
	std::vector<std::pair<std::string, std::string>> rig_settings;   // for the settings file, once done
	std::string rig_done_msg;
	double rig_watts = 0;                     // ic7300_power: the wanted P2/P3 peak
	double rig_gain = 0;                      // and the TX gain it chose (rig_gain_set: to apply)
	bool rig_gain_set = false;
#ifndef SIGNUM_NO_RIG
	radio::ic7300::power::Drive rig_drive;    // and the live drive (TX gain, PSKAmpl)
#endif
#ifndef SIGNUM_NO_NETWORK
	signum::ChatIface chat_;                  // native keyboard-to-keyboard chat (the Chat tab), over the link
	signum::SyncIface sync_;                  // Dropbox-like file sync (the Sync tab), over the link
	signum::transport::KbdLink kbd_;          // Link Control's keyboard link over another transport (kbd_link.hpp)
	signum::sched::SchedIface sched_;         // the scheduler, the channel chart, the stations' positions (the Schedule tab)
	signum::DestIface dest_;                  // the station picked in Chat or Sync: its map entry's modem and frequency (dest_iface.hpp)
#endif
	// (the transports under sync besides the radio link: TCP, AX.25 through Dire Wolf; docs/md/transports.md)

	bool start(Core &c, std::string &err)
	{
		core = &c;
		gui_dir = find_gui();
		if (!ws.start(opt.addr, opt.port, opt.web_auth, opt.ws_auth, gui_dir, err)) return false;
		const std::string host = opt.addr == "0.0.0.0" ? "127.0.0.1" : opt.addr;
		std::fprintf(stderr, "[ws] GUI http://%s:%d/  WebSocket ws://%s:%d/  command shell ws://%s:%d/shell\n",
		             host.c_str(), opt.port, host.c_str(), opt.port, host.c_str(), opt.port);
		if (gui_dir.empty()) std::fprintf(stderr, "[ws] no GUI directory found (www/index.html): give --gui DIR; the WebSocket works without it\n");
		if (opt.addr != "127.0.0.1" && opt.addr.compare(0, 4, "127.") != 0) {
			if (opt.ws_auth.empty() || opt.web_auth.empty())
				std::fprintf(stderr, "[ws] NOTE: listening on %s%s: anyone who can reach this machine can control the TNC and key the radio\n",
				             opt.addr.c_str(), opt.ws_auth.empty() ? " without --ws-auth" : " without --web-auth");
		}
		c.on_panel([this](const std::string &j) { panel(j); });
		temp_thr = std::thread([this] { temp_loop(); });
		c.on_rx([this](const std::string &t) { rx(t); });
		c.on_link([this](bool up, const std::string &call) { link(up, call); });
		c.on_log([this](const std::string &l) { log(l); });
		c.on_crypto([this]() { ws.post("crypto", "{\"type\":\"crypto\",\"crypto\":" + core->crypto_status() + "}"); ws.post("config", startup_msg()); });
		c.on_monitor([this](const std::string &who, const std::string &text) {
			ws.post("monitor", "{\"type\":\"monitor\",\"t\":" + num(now_s()) + ",\"who\":" + jsonm::quote(who) + ",\"text\":" + jsonm::quote(text) + "}");
		});
		// a decoded sounding (SOUNDRx): on the monitor stream, {"type":"sounding",...} (src/web/README.md)
		c.on_sounding([this](const std::string &j, const std::vector<std::string> &) { ws.post("monitor", j); });
		c.on_audio([this](const int16_t *rxs, const int16_t *txs, size_t n) { audio(rxs, txs, n); });
		if (opt.modem_only) {   // (docs/md/modem-only.md) whatever the settings say: these stay off
			opt.chat_listen = opt.sync_listen = false;
			opt.sched_off = true;
			opt.gw_spacewx.clear(); opt.gw_mail.clear();
			opt.updates = "off";
#ifndef SIGNUM_NO_NETWORK
			g_transports.modem_only();
#endif
			std::fprintf(stderr, "[modem-only] Signum is only a modem: no soundings, scheduler, chat or sync listening, network, gateways or updates\n");
		}
#ifdef SIGNUM_NO_NETWORK
		std::fprintf(stderr, "[network] not in this build (the signum-modem package: --profile=modem): the HF modems only, no chat, no file sync, no network\n");
#else
		// native chat (the Chat tab): histories under STATE/chat (state_root(): --state-dir).
		{
			chat_.root = opt.chat_dir.empty() ? state_root() + "/chat" : opt.chat_dir;
			chat_.on_event = [this](const std::string &kind, const std::string &json) {
				ws.post("chat", "{\"type\":\"chat\",\"event\":" + jsonm::quote(kind) + ",\"data\":" + json + "}");
			};
			std::string cerr;
			chat_.start(c, cerr);
			if (opt.chat_listen) chat_.set_listen(true);
		}
		// file sync (the Sync tab): folders in ~/signum (state_dir.hpp sync_default_root(): STATE/sync only for a named state folder).
		{
			sync_.root = opt.sync_dir.empty() ? sync_default_root() : opt.sync_dir;
			if (opt.sync_dir.empty() && !sync_default_note().empty()) std::printf("[sync] %s\n", sync_default_note().c_str());
			// the node key (docs/md/nodes.md) beside the soundings' signing chain: it outlives the sync folders
			sync_.node_key = state_root() + "/keys/node.key";
			sync_.on_event = [this](const std::string &kind, const std::string &json) {
				ws.post("sync", "{\"type\":\"sync\",\"event\":" + jsonm::quote(kind) + ",\"data\":" + json + "}");
				// never silent: a file first held or waiting, and what a sync left out, also go to --on-event / MQTT
				// and the station log (src/app_events.hpp)
				const std::string t = std::to_string((long long)std::time(nullptr));
				if (kind == "held") {
					jsonm::Value v;
					if (jsonm::parse(json, v))
						signum::app_event("sync-held", {v.str("peer"), v.str("path"), std::to_string((long long)v.num("size")), v.str("outcome"), v.str("code")},
						                  "{\"type\":\"sync_held\",\"t\":" + t + "," + json.substr(1));
				} else if (kind == "bundle") {
					// a bundle's status changed (docs/md/bundles.md): --on-event / MQTT `bundle`, and the station log
					jsonm::Value v;
					if (jsonm::parse(json, v))
						signum::app_event("bundle", {v.str("id"), v.str("status"), v.str("src"), v.str("dst"), v.str("hop"), v.str("name")},
						                  "{\"type\":\"bundle\",\"t\":" + t + "," + json.substr(1));
				} else if (kind == "node") {
					// a node record event (docs/md/nodes.md): new, changed, expired, refused, key_changed, revoked, ...:
					// --on-event / MQTT `node <event> <call> <detail>`, and the station log
					jsonm::Value v;
					if (jsonm::parse(json, v) && v.str("event") != "renewed" && v.str("event") != "issued")
						signum::app_event("node", {v.str("event"), v.str("call"), v.str("detail")}, "{\"type\":\"node\",\"t\":" + t + "," + json.substr(1));
				} else if (kind == "form") {
					// forms (docs/md/forms.md): a definition or a report arrived, was sent, or waits for its form:
					// --on-event / MQTT `form <event> <src> <form> <version> <detail>`, and the station log
					jsonm::Value v;
					if (jsonm::parse(json, v))
						signum::app_event("form", {v.str("event"), v.str("src"), v.str("form"), std::to_string((int)v.num("version")), v.str("detail")},
						                  "{\"type\":\"form\",\"t\":" + t + "," + json.substr(1));
				} else if (kind == "route") {
					// a destination became reachable, reachable only through the internet, or unreachable (docs/md/routing.md):
					// --on-event / MQTT `route <event> <destination> <detail>`, and the station log
					jsonm::Value v;
					if (jsonm::parse(json, v))
						signum::app_event("route", {v.str("event"), v.str("dst"), v.str("detail")}, "{\"type\":\"route\",\"t\":" + t + "," + json.substr(1));
				} else if (kind == "mail") {
					// mail (docs/md/gateways.md): received here, sent to the internet, refused, bounced, ...: --on-event / MQTT
					// `mail <event> <src> <dst> <subject>`, and the station log
					jsonm::Value v;
					if (jsonm::parse(json, v))
						signum::app_event("mail", {v.str("event"), v.str("src"), v.str("dst").empty() ? v.str("to") : v.str("dst"), v.str("subject")},
						                  "{\"type\":\"mail\",\"t\":" + t + "," + json.substr(1));
				} else if (kind == "spacewx") {
					// a space-weather bulletin published or received: --on-event / MQTT `spacewx <event> <source> <text>`
					jsonm::Value v;
					if (jsonm::parse(json, v) && v.str("event") != "current" && v.str("event") != "older") {
						const jsonm::Value *b = v.get("bulletin");
						signum::app_event("spacewx", {v.str("event"), b ? b->str("src") : "", b ? b->str("text") : ""}, "{\"type\":\"spacewx\",\"t\":" + t + "," + json.substr(1));
					}
				} else if (kind == "updates") {
					// software updates (docs/md/updates.md): a release verified, fetched, installed, refused, ...: --on-event /
					// MQTT `update <event> <version> <detail>`, and the station log (not the API's own answers)
					jsonm::Value v;
					if (jsonm::parse(json, v) && v.str("event") != "result" && v.str("event") != "progress") {
						const jsonm::Value *st = v.get("state");
						const jsonm::Value *rel = st ? st->get("release") : nullptr;
						signum::app_event("update", {v.str("event"), rel ? rel->str("version") : "", v.str("detail")}, "{\"type\":\"update\",\"t\":" + t + "," + json.substr(1));
					}
				} else if (kind == "ended") {
					jsonm::Value v;
					if (jsonm::parse(json, v) && !v.str("not_sent").empty())
						signum::app_event("", {}, "{\"type\":\"sync_not_sent\",\"t\":" + t + ",\"peer\":" + jsonm::quote(v.str("peer")) + ",\"text\":" + jsonm::quote(v.str("not_sent")) + "}");
				}
				sched_.on_sync_event(kind, json);
			};
			// the transports under it (src/transport/): TCP (internet, rf-ip), AX.25 through Dire Wolf
			g_transports.log = [this](const std::string &l) { core->log("[transport] " + l + "\n"); ws.post("sync", "{\"type\":\"sync\",\"event\":\"info\",\"data\":{\"text\":" + jsonm::quote(l) + "}}"); };
			g_transports.changed = [this](const std::string &j) { ws.post("transport", "{\"type\":\"transport\",\"event\":\"state\",\"data\":" + j + "}"); };
			g_transports.event = [this](const std::string &k, const std::string &j) { ws.post("transport", "{\"type\":\"transport\",\"event\":" + jsonm::quote(k) + ",\"data\":" + j + "}"); };
			g_transports.panel_changed = [this](const std::string &j) { ws.post("modem_panel", j); };   // the modems' front panels (src/web/README.md "modem_panel")
			// beacons (docs/md/beacons.md): the "beacon" stream, the console's BEACON command; never in modem-only (no modems then)
			g_transports.beacon_event = [this](const std::string &e, const std::string &j) { ws.post("beacon", "{\"type\":\"beacon\",\"event\":" + jsonm::quote(e) + ",\"data\":" + j + "}"); };
			g_transports.beacons.flags = [this]() { return sync_.node_kd(); };   // (the map entry's letters: the fl field)
			if (!opt.modem_only) c.set_beacon_cmd([](const std::string &a) { return g_transports.beacon_console(a); });
			const std::string terr = g_transports.start(c, state_root());
			if (!terr.empty()) { err = terr; return false; }
			// the readiness check's other lists (src/crypto/keydesk.hpp): the address book and the map's transport keys
			crypto::set_station_source([]() {
				std::vector<crypto::DeskStation> v;
				for (const auto &e : g_transports.hub.book.entries) v.push_back({e.call, "address book", ""});
				for (const auto &kv : g_transports.hub.reach.peers()) if (!kv.second.tk.empty()) v.push_back({kv.first, "map", kv.second.tk});
				return v;
			});
			if (network_built()) sync_.hub = &g_transports.hub;   // (the modem-only package: a sync goes over Signum's radio link only)
			for (const std::string &l : opt.watch) { hfsync::NodeWatch w; if (hfsync::watch_parse(l, w).empty()) sync_.watch.push_back(w); }   // (checked at start)
			sync_.area = opt.area;           // (areas: routing.md "Areas and the backbone")
			sync_.station_kind = opt.station_kind;   // (nodes.md "Fixed, portable, mobile")
			sync_.backbone = opt.backbone;
			sync_.emergency_power = opt.emergency_power;   // (nodes.md "Emergency power")
			if (!opt.gw_spacewx.empty() && opt.gw_spacewx != "off") {
				sync_.gw.spacewx = true;
				if (opt.gw_spacewx != "on") sync_.gw.swpc = opt.gw_spacewx;
				if (const char *fs = SIGNUM_KNOB("SIGNUM_TEST_SPACEWX_FETCH_S"); fs && std::atof(fs) > 0) sync_.gw.fetch_s = std::atof(fs);
				if (const char *ps = SIGNUM_KNOB("SIGNUM_TEST_SPACEWX_REPUBLISH_S"); ps && std::atof(ps) > 0) { sync_.gw.republish_s = std::atof(ps); sync_.gw.change_s = std::atof(ps); }
			}
			sync_.gw.mail = opt.gw_mail;
			// software updates (docs/md/updates.md)
			sync_.upd.mode = opt.updates == "install=auto" ? "auto" : opt.updates;
			for (size_t a = 0, b; a < opt.updates_installer.size(); a = b + 1) {
				b = opt.updates_installer.find(' ', a);
				if (b == std::string::npos) b = opt.updates_installer.size();
				if (b > a) sync_.upd.installer.push_back(opt.updates_installer.substr(a, b - a));
			}
			sync_.upd_test_root = opt.updates_pubkey;
			if (const char *k = SIGNUM_KNOB("SIGNUM_TEST_UPDATES_ARCH"); k && *k) sync_.upd.arch = k;
			if (const char *k = SIGNUM_KNOB("SIGNUM_TEST_UPDATES_FORMAT"); k && *k) sync_.upd.format = k;
			if (const char *k = SIGNUM_KNOB("SIGNUM_TEST_UPDATES_RUNNING"); k && *k) sync_.upd.running = k;
			if (const char *k = SIGNUM_KNOB("SIGNUM_TEST_UPDATES_REREQUEST_S"); k && std::atof(k) > 0) { sync_.upd.rerequest_s = std::atof(k); sync_.upd.resend_s = std::atof(k); }
			std::string serr;
			sync_.start(c, serr);
			if (opt.sync_listen) sync_.set_listen(true);
		}
		// chat and sync can share one link (either started on a link the other has up): each ends only its
		// own session while the other runs, and hands over the PDuplex setting to restore at the end.
		// "busy" = a session on the same link: Signum's radio link, or the other transports' one link (the sync's).
		chat_.others_busy = [this]() { return sync_.active_on(chat_.on_ext()); };
		sync_.others_busy = [this]() { return (chat_.active() && chat_.on_ext() == sync_.on_ext()) || (sync_.on_ext() && kbd_.on(sync_.ext_link().get())); };
		chat_.hand_pduplex = [this](int v) { sync_.adopt_pduplex(v); };
		sync_.hand_pduplex = [this](int v) { chat_.adopt_pduplex(v); };
		// the chat over the other transports (chat_iface.hpp): the sync owns their link; calls are chosen as a sync's
		chat_.ext_link = [this]() { return sync_.ext_link(); };
		chat_.ext_call = [this](const std::string &p, bool &radio) { return sync_.call_for_chat(p, radio); };
		chat_.ext_calling = [this]() { return sync_.chat_calling(); };
		chat_.ext_cancel = [this]() { sync_.cancel_chat_call(); };
		chat_.on_listen = [this](bool on) { sync_.set_chat_listen(on); };
		sync_.on_link_rx = [this](const signum::transport::Link *l, const std::string &b) { chat_.ext_rx(l, b); kbd_.ext_rx(l, b); };
		sync_.set_chat_listen(chat_.listening());
		// the keyboard link (Link Control's Connect) over the other transports, chosen as a chat's or a sync's
		kbd_.ext_link = [this]() { return sync_.ext_link(); };
		sync_.link_taken = [this](const signum::transport::Link *l) { return kbd_.on(l) || (kbd_.busy() && !kbd_.up()); };
		kbd_.ext_call = [this](const std::string &p, bool &radio) { return sync_.call_link(p, "keyboard", radio); };
		kbd_.ext_calling = [this]() { return sync_.calling_for("keyboard"); };
		kbd_.ext_cancel = [this]() { sync_.cancel_link_call("keyboard"); };
		kbd_.radio_busy = [this]() { return core->link_state().state != Core::LinkState::STANDBY; };
		kbd_.on_rx = [this](const std::string &t) { rx(t); };
		kbd_.log = [this](const std::string &l) { core->log(l); };
		kbd_.on_link = [this](bool up, const std::string &call, const std::string &via) {
			ws.post("link", "{\"type\":\"link\",\"up\":" + std::string(up ? "true" : "false") + ",\"call\":" + jsonm::quote(call) + ",\"via\":" + via + "}");
		};
		// the scheduler (docs/md/schedule.md): STATE/schedule, lqa/, positions.json
		{
			sched_.state_root = state_root();
			sched_.shared_why = state_shared_why();
			sched_.rules_us = opt.rules_us;
			sched_.start_off = opt.sched_off || signum::training::on() || opt.modem_only || !network_built();   // (training: the scheduler drives a radio: off, and cannot be turned on)
			sched_.rig_spec = signum::training::on() ? std::string() : opt.sched_rig;
			sched_.presence_min = opt.sched_presence;
			sched_.sign_on = opt.sound_sign;
			sched_.on_event = [this](const std::string &j) { ws.post("sched", j); };
			std::string e2;
			sched_.start(c, sync_, e2);
		}
		// the destination picked in Chat or Sync: its map entry's modem and frequency, or the operator's own
		// (dest_iface.hpp, docs/md/transports.md "Which transport is used")
		if (network_built()) dest_.hub = &g_transports.hub;
		dest_.sync = &sync_;
		dest_.sched = &sched_;
		dest_.tune_policy = opt.dest_tune;
		dest_.post = [this](const std::string &j) { ws.post("transport", j); };
		dest_.log = [this](const std::string &l) { core->log(l + "\n"); };
		dest_.do_call = [this](const std::string &kind, const std::string &peer) {
			if (kbd_.busy()) return std::string("a keyboard link (Link Control) is up or being called over another transport: end it first");
			return kind == "sync" ? sync_.call(peer, "", true) : chat_.call(peer);
		};
		sync_.on_dest_note = [this](const std::string &peer, const std::string &text) { dest_.note(peer, text); };
		dest_.start();
#endif   // SIGNUM_NO_NETWORK
		return true;
	}

	void stop()
	{
		if (core) for (auto &kv : cl) if (kv.second.core_id > 0) core->detach(kv.second.core_id);
		cl.clear();
		ws.stop();
#ifndef SIGNUM_NO_NETWORK
		sched_.stop();                            // its worker and rigctld threads (the chart is saved)
		g_transports.stop();                      // the beacon list's last save
		sync_.stop();                             // its worker thread (a session's state and cache are saved)
#endif
		temp_stop = true;
		if (temp_thr.joinable()) temp_thr.join();
		if (rig_thr.joinable()) rig_thr.join();
		if (rig_held) core->hold_ptt(false);
	}

	void pump()
	{
		std::vector<wss::Inbound> in;
		ws.take(in);
		for (auto &m : in) handle(m);
		if (restart_at_ > 0 && now_s() >= restart_at_) { restart_at_ = 0; std::raise(SIGTERM); }   // (the Training switch: its answer went out first)
#ifndef SIGNUM_NO_NETWORK
		chat_.pump();                              // native chat: feed/tick the session, drive calls/listen
		g_transports.pump(now_s());                // the transports under sync (sockets polled, never blocking)
		sync_.pump();                              // file sync: feed/tick the session, drive calls/listen
		kbd_.pump();                               // the keyboard link over another transport
		sched_.pump();                             // the scheduler: its timetable, the chart, the files
		dest_.pump(now_s());                       // a frequency change for a picked station that does not answer
#endif
		// the stream clients' output: raw (shell) or as term messages (the web terminal)
		for (auto &kv : cl) {
			Client &c = kv.second;
			if (c.core_id <= 0) continue;
			std::string out = core->take_output(c.core_id);
			if (out.empty()) continue;
			if (c.shell) ws.post_bytes(kv.first, out);
			else ws.post("", "{\"type\":\"term\",\"data\":" + jsonm::quote(out) + "}", kv.first);
		}
		// a new CPU temperature: the panel again, with it (0.1 degree steps)
		if (const int tm = temp_mc.load(); !panel_last.empty() && (!temp_sent_once || tm / 100 != temp_sent / 100)) {
			temp_sent = tm; temp_sent_once = true;
			ws.post("panel", "{\"type\":\"panel\",\"panel\":" + with_temp(panel_last) + "}");
		}
		rig_pump();
		// the settings, as the Configure tab shows them: noticed within a second whoever changed them
		const double t = now_s();
		if (t - settings_t >= 1.0) {
			settings_t = t;
			check_settings(false);
		}
#ifndef SIGNUM_NO_NETWORK
		// our position as the soundings send it (position.md), for our node record: when it changes (looked at every 30 s)
		if (t - node_pos_t >= 30.0) {
			node_pos_t = t;
			jsonm::Value p;
			std::string j = "{\"op\":\"pos\",\"have\":false}";
			if (jsonm::parse(core->position_json(), p))
				if (const jsonm::Value *s = p.get("sent"); s && s->kind == jsonm::Value::OBJ && s->get("lat")) {
					char b[96];
					std::snprintf(b, sizeof b, ",\"lat\":%.5f,\"lon\":%.5f", s->num("lat"), s->num("lon"));
					j = "{\"op\":\"pos\",\"have\":true" + std::string(b) + ",\"precision\":" + jsonm::quote(s->str("precision")) + ",\"grid\":" + jsonm::quote(s->str("grid")) + "}";
				}
			if (j != node_pos_last) { node_pos_last = j; sync_.node(j); }
			// the active schedule's sync entries: when this station expects to sync with whom (the router's contact times)
			const std::string se = sched_.sync_entries_json();
			if (se != sched_sync_last) { sched_sync_last = se; sync_.route(se); }
			// the watch plan in our node record (nodes.md "The watch plan"): where the active schedule keeps the station,
			// and the external modems on a radio (their frequency is the modem's radio's: not known here, so 0)
			std::string wm = "[";
			if (network_built())
				for (const auto &ad : g_transports.hub.adapters) {
					jsonm::Value st;
					if (!jsonm::parse(ad->status_json(), st)) continue;
					const jsonm::Value *sv = st.get("serves");
					const std::string kind = sv && sv->kind == jsonm::Value::ARR && !sv->a.empty() ? sv->a[0].s : std::string();
					if (kind.empty() || !ad->rf(kind)) continue;
					const int bw = int(st.num("bw"));
					wm += (wm.size() > 1 ? "," : "") + std::string("{\"t\":") + jsonm::quote(kind) + (bw > 0 ? ",\"bw\":" + std::to_string(bw) : std::string()) + "}";
				}
			const std::string wa = "{\"op\":\"watch_auto\",\"listen\":" + std::string(sync_.listening() ? "true" : "false") + ",\"modems\":" + wm + "],\"sched\":" + sched_.watch_json() + "}";
			if (wa != watch_auto_last) { watch_auto_last = wa; sync_.node(wa); }
		}
#endif
		ws.commit();
	}

private:
	static std::string num(double v) { char b[32]; std::snprintf(b, sizeof b, "%.3f", v); return b; }

	// ---- the CPU temperature (sysfs thermal zones) ----
	// The zone: the first whose type names the CPU package/SoC (x86_pkg_temp, cpu-thermal,
	// cpu_thermal, soc_thermal, acpitz), else the first readable one (a Pi's thermal_zone0 is the SoC).
	static std::string temp_zone()
	{
		static const char *const want[] = {"x86_pkg_temp", "cpu-thermal", "cpu_thermal", "soc_thermal", "acpitz"};
		std::string first;
		for (const char *w : want)
			for (int z = 0; z < 32; z++) {
				const std::string d = "/sys/class/thermal/thermal_zone" + std::to_string(z);
				FILE *f = std::fopen((d + "/type").c_str(), "r");
				if (!f) continue;
				char t[64] = {0};
				const bool ok = std::fgets(t, sizeof t, f) != nullptr;
				std::fclose(f);
				if (first.empty() && read_mc(d + "/temp") != INT_MIN) first = d + "/temp";
				if (ok && std::strncmp(t, w, std::strlen(w)) == 0 && read_mc(d + "/temp") != INT_MIN) return d + "/temp";
			}
		return first;
	}
	static int read_mc(const std::string &path)
	{
		FILE *f = std::fopen(path.c_str(), "r");
		if (!f) return INT_MIN;
		long v = 0;
		const bool ok = std::fscanf(f, "%ld", &v) == 1;
		std::fclose(f);
		return ok && v > -50000 && v < 200000 ? int(v) : INT_MIN;
	}
	// A multi-core package sensor (x86_pkg_temp) reports the hottest core at that instant: on a laptop
	// under bursty load it swings 20 °C within a second (measured 64-85 °C over 10 s). That one is
	// sampled every 0.5 s and shown as the mean of the last 10 s. A single SoC sensor (a Pi's) is
	// steady and shown as read. Published every 2 s.
	void temp_loop()
	{
		std::string path = temp_zone();
		bool smooth = false;
		if (!path.empty()) {
			FILE *f = std::fopen((path.substr(0, path.size() - 4) + "type").c_str(), "r");
			char t[64] = {0};
			if (f) { smooth = std::fgets(t, sizeof t, f) && std::strncmp(t, "x86_pkg_temp", 12) == 0; std::fclose(f); }
		}
		enum { N = 20 };
		int ring[N];
		int n = 0, at = 0;
		for (int k = 0; !temp_stop; k++) {
			if (k % 5 == 0) {
				const int v = path.empty() ? INT_MIN : read_mc(path);
				if (v == INT_MIN) n = 0;
				else {
					ring[at] = v;
					at = smooth ? (at + 1) % N : 0;
					if (n < (smooth ? int(N) : 1)) n++;
				}
				if (k % 20 == 0) {
					long s = 0;
					for (int i = 0; i < n; i++) s += ring[i];
					temp_mc = n ? int(s / n) : INT_MIN;
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}
	std::string with_temp(const std::string &j) const
	{
		if (j.empty() || j.back() != '}') return j;
		const int tm = temp_mc.load();
		char b[48];
		if (tm == INT_MIN) std::snprintf(b, sizeof b, ",\"cpu_temp_c\":null}");
		else std::snprintf(b, sizeof b, ",\"cpu_temp_c\":%.1f}", tm / 1000.0);
		return j.substr(0, j.size() - 1) + b;
	}

	// ---- events from the core ----
	void panel(const std::string &j)
	{
		panel_last = j;
		while (!panel_last.empty() && (panel_last.back() == '\n' || panel_last.back() == '\r')) panel_last.pop_back();
		ws.post("panel", "{\"type\":\"panel\",\"panel\":" + with_temp(panel_last) + "}");
		jsonm::Value v;
		if (jsonm::parse(panel_last, v)) {
			if (const jsonm::Value *d = v.get("detail")) {
				afc = d->num("afc_hz", 0);
				if (const jsonm::Value *p = d->get("ptt")) ptt = p->kind == jsonm::Value::BOOL && p->b;
				if (link_open && !links.empty()) {
					LinkRec &r = links.back();
					const int pac = int(d->num("plevel", 0)), lv = int(d->num("speed", 0));
					if (pac) r.plevel = pac;
					if (lv) { r.level_last = lv; if (lv > r.level_max) r.level_max = lv; }
					r.rx_bytes = long(d->num("rx_bytes", double(r.rx_bytes)));
					r.tx_bytes = long(d->num("tx_text", double(r.tx_bytes)));
					const std::string role = d->str("role");
					if (role == "caller" || role == "callee") r.role = role;
				}
			}
		}
	}
	void rx(const std::string &t)
	{
		rx_hist += t;
		if (rx_hist.size() > 4096) rx_hist.erase(0, rx_hist.size() - 4096);
		ws.post("rx", "{\"type\":\"rx\",\"text\":" + jsonm::quote(t) + "}");
	}
	void link(bool up, const std::string &call)
	{
		// the link's details (role, level, why it ended) beside up/call, when the core gives them
		std::string lj = core->link_json(), extra;
		if (lj.size() > 2) extra = ",\"link\":" + lj;
		ws.post("link", "{\"type\":\"link\",\"up\":" + std::string(up ? "true" : "false") + ",\"call\":" + jsonm::quote(call) + extra + "}");
		const long long unix_now = (long long)std::time(nullptr);
		if (up) {
			LinkRec r; r.start = now_s(); r.unix_start = unix_now; r.call = call;
			links.push_back(r);
			if (links.size() > 1000) links.erase(links.begin());
			link_open = true;
		} else if (link_open && !links.empty()) {
			links.back().end = now_s(); links.back().unix_end = unix_now;
			link_open = false;
			ws.post("link", "{\"type\":\"link_logged\",\"call\":" + jsonm::quote(links.back().call) + "}");
		}
	}
	void log(const std::string &l)
	{
		std::string s = l;
		while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
		const std::string j = "{\"type\":\"log\",\"t\":" + num(now_s()) + ",\"text\":" + jsonm::quote(s) + "}";
		log_ring.push_back(j);
		if (log_ring.size() > 500) log_ring.pop_front();
		ws.post("log", j);
	}
	void audio(const int16_t *rxs, const int16_t *txs, size_t n)
	{
		if ((wf_n <= 0 && rxaudio_n <= 0) || !rxs) return;
		if (rxaudio_n > 0 && opus.ok())
			opus.feed(rxs, n, [this](const unsigned char *pkt, size_t len) {
				const std::string bytes(reinterpret_cast<const char *>(pkt), len);
				for (auto &kv : cl) if (kv.second.rxaudio) ws.post_bytes(kv.first, bytes, true);   // lossy: skipped for a client that is behind
			});
		if (wf_n <= 0) return;
		// While we transmit, the waterfall shows what we send (owner, 2026-12-14: not the black of a receiver the
		// radio mutes while keyed): the TX audio when keyed or when this block carries any (the key state reaches
		// us a little late), else the receive audio. Such rows are marked "tx".
		// After the TX audio ends, TX rows go on for one analysis frame (kN samples, ~0.1 s), so that the rows whose
		// window still holds the end of our burst are scaled as ours, not as receive rows (where they showed white).
		bool txa = false;
		if (txs) { if (ptt) txa = true; else for (size_t i = 0; i < n && !txa; i++) txa = txs[i] != 0; }
		if (txa) wf_tx_tail = wfall::Waterfall::kN;
		else if (txs && wf_tx_tail > 0) { txa = true; wf_tx_tail -= int(n); }
		const int16_t *src = txa ? txs : rxs;
		for (size_t i = 0; i < n; i++) {
			if (!wf.put(src[i])) continue;
			char hd[200];
			std::snprintf(hd, sizeof hd, "{\"type\":\"waterfall\",\"t\":%.2f,\"tx\":%s,\"lo\":%.0f,\"hi\":%.0f,\"afc\":%.1f,\"row\":\"",
			              now_s(), ptt || txa ? "true" : "false", tone_lo, tone_hi, afc);
			const std::string j = hd + wfall::Waterfall::base64(wf.row(), wfall::Waterfall::kBins) + "\"}";
			for (auto &kv : cl) if (kv.second.wf) ws.post("_lossy", j, kv.first);   // skipped for a client that is behind
		}
	}

	// ---- settings ----
	std::string config_msg(const std::string &settings) const
	{
		return "{\"type\":\"config\",\"persist\":false,\"profile\":\"\",\"profiles\":[],\"station\":" + (settings.empty() ? std::string("{}") : settings) + "}";
	}
	void check_settings(bool force)
	{
		const std::string s = core->settings_json();
		if (!force && s == settings_last) return;
		settings_last = s;
		jsonm::Value v;
		if (jsonm::parse(s, v)) { tone_lo = v.num("tone_lo", tone_lo); tone_hi = v.num("tone_hi", tone_hi); }
		ws.post("config", config_msg(s));
	}
	static std::string value_text(const jsonm::Value &v)
	{
		switch (v.kind) {
		case jsonm::Value::STR: return v.s;
		case jsonm::Value::NUM: { char b[32]; std::snprintf(b, sizeof b, "%.10g", v.n); return b; }
		case jsonm::Value::BOOL: return v.b ? "1" : "0";
		default: return "";
		}
	}
	std::string links_json(int lim) const
	{
		std::string j = "[";
		int k = 0;
		for (auto it = links.rbegin(); it != links.rend() && k < lim; ++it, ++k) {
			const LinkRec &r = *it;
			const long long end = r.unix_end ? r.unix_end : (long long)std::time(nullptr);
			char b[512];
			std::snprintf(b, sizeof b, "%s{\"id\":%d,\"start\":%lld,\"end\":%lld,\"open\":%s,\"call\":%s,\"role\":%s,\"modem\":\"signum\",\"plevel\":%d,"
			              "\"level_max\":%d,\"level_last\":%d,\"rx_bytes\":%ld,\"tx_bytes\":%ld}",
			              k ? "," : "", int(links.size()) - k, r.unix_start, end, r.unix_end ? "false" : "true", jsonm::quote(r.call).c_str(),
			              jsonm::quote(r.role).c_str(), r.plevel, r.level_max, r.level_last, r.rx_bytes, r.tx_bytes);
			j += b;
		}
		return j + "]";
	}

#ifndef SIGNUM_NO_RIG
	// ---- the IC-7300 set-up -------------------------------------------------------------------------
	void rig_post(const std::string &j) { std::lock_guard<std::mutex> g(rig_mu); rig_out.push_back(j); }
	static std::string rig_plan_json(const radio::ic7300::Plan &p, const std::string &err, const std::vector<std::string> &users)
	{
		namespace ic = radio::ic7300;
		std::string j = "{\"serial\":" + jsonm::quote(p.radio.serial) + ",\"port\":" + jsonm::quote(p.radio.port) + ",\"dev\":" + jsonm::quote(p.radio.dev) +
		                ",\"alsa\":" + jsonm::quote(p.radio.alsa) + ",\"card\":" + jsonm::quote(p.radio.card) + ",\"answered\":" + (p.probe.answered ? "true" : "false") +
		                ",\"addr\":" + std::to_string(p.probe.addr) + ",\"baud\":" + std::to_string(p.probe.baud) + ",\"how\":" + jsonm::quote(p.probe.how) +
		                ",\"needs_b0_exit\":" + (p.probe.needs_b0_exit && !p.probe.answered ? "true" : "false") + ",\"error\":" + jsonm::quote(err) +
		                ",\"changes\":" + std::to_string(p.changes()) + ",\"profile\":" + jsonm::quote(p.profile == ic::Profile::EXTERNAL ? "external" : "signum") + ",\"users\":[";
		for (size_t k = 0; k < users.size(); k++) j += (k ? "," : "") + jsonm::quote(users[k]);
		j += "],\"warning\":" + jsonm::quote(p.radio.serial.empty() ? "" : ic::warning_text(p, ic::config_dir())) + ",\"settings\":[";
		bool first = true;
		if (p.profile == ic::Profile::SIGNUM) for (const auto &kv : ic::signum_settings(p.radio, p.probe.baud)) { j += std::string(first ? "" : ",") + "[" + jsonm::quote(kv.first) + "," + jsonm::quote(kv.second) + "]"; first = false; }
		j += "],\"rows\":[";
		for (size_t k = 0; k < p.rows.size(); k++) {
			const auto &r = p.rows[k];
			j += std::string(k ? "," : "") + "{\"key\":" + jsonm::quote(r.it->key) + ",\"name\":" + jsonm::quote(r.it->name) + ",\"now\":" + jsonm::quote(r.now_s) +
			     ",\"new\":" + jsonm::quote(r.want.empty() ? std::string(r.it->target.empty() ? "(recorded only)" : "(left as it is)") : r.new_s) + ",\"change\":" + (r.change ? "true" : "false") + "}";
		}
		return j + "]}";
	}
	static std::vector<std::string> port_users(const std::string &dev);
	// One operation: "detect" (every radio, read only), "backup", "setup" or "restore" (one radio).
	void rig_start(const std::string &op, const std::string &serial, const std::string &file, bool allow_b0_exit, bool external = false)
	{
		if (rig_thr.joinable()) rig_thr.join();
		rig_busy = true; rig_done = false;
		radio::ic7300::power::busy() = true;     // the console's ICPower waits too
		rig_settings.clear(); rig_done_msg.clear();
		if (!rig_held) { core->hold_ptt(true); rig_held = true; }   // every operation: opening the port clears RTS/DTR
		rig_thr = std::thread([this, op, serial, file, allow_b0_exit, external]() {
			namespace ic = radio::ic7300;
			const ic::Profile profile = external ? ic::Profile::EXTERNAL : ic::Profile::SIGNUM;
			const ic::Say say = [this](const std::string &stage, const std::string &text, int ok) {
				rig_post("{\"type\":\"ic7300\",\"event\":\"step\",\"stage\":" + jsonm::quote(stage) + ",\"text\":" + jsonm::quote(text) + ",\"ok\":" + std::to_string(ok) + "}");
			};
			auto done = [this, &op, external](bool ok, const std::string &extra) {
				rig_done_msg = "{\"type\":\"ic7300\",\"event\":\"done\",\"op\":" + jsonm::quote(op) + ",\"profile\":" + jsonm::quote(external ? "external" : "signum") + ",\"ok\":" + (ok ? "true" : "false") + extra + "}";
				rig_done = true;
			};
			const char *root = SIGNUM_KNOB("SIGNUM_TEST_IC7300_ROOT");   // tests: a fake /dev + /sys tree
			const auto all = ic::find(root ? root : "");
			if (op == "power") {                         // RF POWER for a wanted P2/P3 peak (the model; never transmits)
				const ic::Radio *r = nullptr;
				for (const auto &x : all) if (serial.empty() ? all.size() == 1 : x.serial == serial) r = &x;
				if (!r) return done(false, ",\"error\":" + jsonm::quote(all.empty() ? "no IC-7300 found" : serial.empty() ? "more than one IC-7300: choose one (serial)" : "no IC-7300 with serial number " + serial + " here"));
				util::SafePort port;
				const ic::power::Result pr = ic::power::set_power(port, *r, rig_watts, rig_drive, nullptr, say);
				if (pr.ok) { rig_gain = pr.gain_after; rig_gain_set = true; }   // applied in rig_pump, on the loop's thread
				std::string ls = ",\"lines\":[";
				for (size_t k = 0; k < pr.lines.size(); k++) ls += (k ? "," : "") + jsonm::quote(pr.lines[k]);
				return done(pr.ok, ls + "],\"before\":" + std::to_string(pr.before) + ",\"after\":" + std::to_string(pr.after) + ",\"backup\":" + jsonm::quote(pr.backup) + ",\"error\":" + jsonm::quote(pr.error));
			}
			if (op == "detect") {
				std::string j = "{\"type\":\"ic7300\",\"event\":\"detect\",\"radios\":[";
				for (size_t k = 0; k < all.size(); k++) {
					util::SafePort port;
					ic::Plan plan; std::string err;
					ic::examine(port, all[k], plan, false, err, say, profile);
					plan.radio = all[k];
					j += (k ? "," : "") + rig_plan_json(plan, err, port_users(all[k].dev));
				}
				rig_post(j + "]}");
				return done(true, ",\"count\":" + std::to_string(all.size()));
			}
			ic::Backup bk;
			std::string err, want = serial;
			if (op == "restore") {
				if (!ic::read_backup(file, bk, err)) return done(false, ",\"error\":" + jsonm::quote(err));
				if (want.empty()) want = bk.serial;
			}
			const ic::Radio *r = nullptr;
			for (const auto &x : all) if (x.serial == want) r = &x;
			if (!r) return done(false, ",\"error\":" + jsonm::quote(all.empty() ? "no IC-7300 found" : "no IC-7300 with serial number " + want + " here"));
			util::SafePort port;
			ic::Plan plan;
			if (!ic::examine(port, *r, plan, allow_b0_exit, err, say, profile)) return done(false, ",\"error\":" + jsonm::quote(err));
			if (op == "backup") {
				const std::string path = ic::backup_path(ic::config_dir(), r->serial);
				const std::string why = ic::write_backup(plan, path, "a backup on request (the GUI)");
				return done(why.empty(), ",\"backup\":" + jsonm::quote(path) + ",\"error\":" + jsonm::quote(why));
			}
			const ic::Result res = op == "setup" ? ic::setup(port, plan, say) : ic::restore(port, plan, bk, say);
			if (op == "setup" && res.ok && !external) rig_settings = ic::signum_settings(*r, plan.probe.baud);
			done(res.ok, ",\"written\":" + std::to_string(res.written) + ",\"verified\":" + std::to_string(res.verified) + ",\"failed\":" + std::to_string(res.failed) +
			             ",\"backup\":" + jsonm::quote(res.backup) + ",\"error\":" + jsonm::quote(res.error));
		});
	}
	void rig_pump()
	{
		std::deque<std::string> q;
		{ std::lock_guard<std::mutex> g(rig_mu); q.swap(rig_out); }
		for (const auto &j : q) ws.post("config", j);
		if (!rig_done) return;
		rig_done = false;
		if (rig_thr.joinable()) rig_thr.join();
		std::string msg = rig_done_msg;
		if (!rig_settings.empty()) {                    // the settings file, on this thread
			std::string w = ",\"settings\":[";
			for (size_t k = 0; k < rig_settings.size(); k++) {
				const std::string why = core->startup_set(rig_settings[k].first, rig_settings[k].second);
				w += std::string(k ? "," : "") + "[" + jsonm::quote(rig_settings[k].first) + "," + jsonm::quote(rig_settings[k].second) + "," + jsonm::quote(why) + "]";
			}
			msg = msg.substr(0, msg.size() - 1) + w + "]}";
			rig_settings.clear();
			ws.post("config", startup_msg());
		}
		if (rig_gain_set) {                             // ic7300_power's drive: live now and in the settings file
			rig_gain_set = false;
			char v[24];
			std::snprintf(v, sizeof v, "%g", rig_gain);
			jsonm::Value sv;
			const double was = jsonm::parse(core->settings_json(), sv) ? sv.num("tx_gain", 0) : 0;
			if (std::fabs(was - rig_gain) > 1e-6) core->set("tx_gain", v);
			const std::string why = core->startup_set("tx-gain", v);
			char t[64];
			std::snprintf(t, sizeof t, ",\"tx_gain_before\":%.1f,\"tx_gain\":%.1f", was, rig_gain);
			msg = msg.substr(0, msg.size() - 1) + t + ",\"tx_gain_saved\":" + jsonm::quote(why) + "}";
			ws.post("config", startup_msg());
			check_settings(true);
		}
		if (rig_held) { core->hold_ptt(false); rig_held = false; }
		rig_busy = false;
		radio::ic7300::power::busy() = false;
		ws.post("config", msg);
	}
	std::string rig_backups_json() const
	{
		std::string j = "{\"type\":\"ic7300\",\"event\":\"backups\",\"dir\":" + jsonm::quote(radio::ic7300::config_dir()) + ",\"files\":[";
		const auto v = radio::ic7300::backups();
		for (size_t k = 0; k < v.size(); k++) {
			radio::ic7300::Backup b; std::string e;
			const bool ok = radio::ic7300::read_backup(v[k], b, e);
			j += std::string(k ? "," : "") + "{\"path\":" + jsonm::quote(v[k]) + ",\"serial\":" + jsonm::quote(ok ? b.serial : "") + ",\"items\":" + std::to_string(b.values.size()) + ",\"rf_power\":" + (b.rf_power ? "true" : "false") + "}";
		}
		return j + "]}";
	}
#else
	// ---- no IC-7300 set-up in this build (the Windows package: no serial rig control) ----
	void rig_pump() {}
#endif

	// ---- one message from a client ----
	void detach_core(Client &c)
	{
		if (c.core_id > 0) core->detach(c.core_id);
		c.core_id = 0;
	}
	void hello(int id)
	{
		auto send = [&](const std::string &j) { ws.post("", j, id); };
		// "crypto": false in a build without encryption (the default): the GUI shows no encryption control at all.
		const bool cr = core->crypto_built();
		// "build": what this build has (docs/md/signing.md, docs/md/install.md "Two packages"): signing on the air, the
		// network (false: the modem-only package), software updates (false: turned off in every build)
		// "flavor": the network flavor this station speaks, "compat": every format's version (docs/md/compatibility.md)
		send("{\"type\":\"hello\",\"proto\":1,\"server\":" + jsonm::quote(core->version()) + ",\"mycall\":" + jsonm::quote(core->mycall()) +
		     ",\"flavor\":" + jsonm::quote(signum::flavor::mine()) + ",\"compat\":" + signum::flavor::status_json() +
		     ",\"build\":{\"tier\":" + jsonm::quote(hfsync::signing::tier()) + ",\"signing\":" + (hfsync::signing::built() ? "true" : "false") +
		     ",\"can_sign\":" + (hfsync::signing::capable() ? "true" : "false") + ",\"level\":" + jsonm::quote(hfsync::signing::level()) +
		     ",\"openssl\":" + jsonm::quote(hfsync::signing::openssl_version()) + ",\"pqc\":" + (hfsync::signing::pqc_built() && hfsync::signing::pqc_works() ? "true" : "false") +
		     ",\"unsigned\":" + jsonm::quote(hfsync::signing::refuse_unsigned() ? "refuse" : "accept") + ",\"network\":" + (network_built() ? "true" : "false") +
		     ",\"modem\":" + (modem_built() ? "true" : "false") + ",\"profile\":" + jsonm::quote(profile_name()) +
		     ",\"updates\":" + (updates_built() ? "true" : "false") + "}" +
		     ",\"modem_only\":" + std::string(opt.modem_only ? "true" : "false") + ",\"streams\":[\"panel\",\"rx\",\"link\",\"log\",\"event\",\"config\",\"monitor\"" + (cr ? ",\"crypto\"" : "") + "],\"subscribed\":[\"panel\",\"rx\",\"link\",\"event\",\"config\",\"monitor\"" + (cr ? ",\"crypto\"" : "") + "],"
		     "\"requests\":[\"command\",\"connect\",\"disconnect\",\"abort\",\"send\",\"changeover\",\"link_status\",\"subscribe\",\"get\",\"ping\",\"auth\",\"config_get\",\"config_set\","
		     "\"startup_get\",\"startup_set\",\"term_open\",\"term\",\"term_close\",\"waterfall\",\"rxaudio\",\"links\",\"log_get\",\"about\",\"ic7300_detect\",\"ic7300_backup\",\"ic7300_setup\",\"ic7300_restore\",\"ic7300_backups\",\"ic7300_power\"" + (cr ? ",\"crypto\"" : "") + "],\"shell\":\"/shell\",\"power\":false,\"crypto\":" + (cr ? "true" : "false") + "}");
		if (!panel_last.empty() || !core->panel_json().empty())
			send("{\"type\":\"panel\",\"panel\":" + with_temp(panel_last.empty() ? core->panel_json() : panel_last) + "}");
		if (!rx_hist.empty()) send("{\"type\":\"rx\",\"backlog\":true,\"text\":" + jsonm::quote(rx_hist) + "}");
		settings_last = core->settings_json();
		send(config_msg(settings_last));
		send(startup_msg());
		send("{\"type\":\"training\",\"training\":" + training_json() + "}");   // (the GUI's TRAINING banner)
		if (cr) send("{\"type\":\"crypto\",\"crypto\":" + core->crypto_status() + "}");
	}
	double restart_at_ = 0;   // the Training switch: when to stop (after its answer has gone out)
	// Training mode, for the GUI's banner and the API (docs/md/training.md)
	std::string training_json() const
	{
		namespace tr = signum::training;
		if (!tr::on()) return "{\"on\":false}";
#ifdef SIGNUM_NO_NETWORK
		return "{\"on\":false}";   // (no training in the modem package: it is a simulated network)
#else
		const tr::Mode &m = tr::mode();
		std::string j = "{\"on\":true,\"name\":" + jsonm::quote(m.name) + ",\"speed\":" + jsonm::quote(m.speed) + ",\"factor\":" + std::to_string(m.factor) +
		                ",\"dir\":" + jsonm::quote(m.root) + ",\"source\":" + jsonm::quote(m.source) +
		                ",\"can_leave\":" + (m.source == "command line" ? "false" : "true") + ",\"polls\":" + sync_.training_json();
		std::string st;
		if (g_transports.request("training_status", jsonm::Value(), st)) j += "," + st;
		return j + "}";
#endif
	}
	// The Training switch: enter (real -> training NAME) or leave (training -> real), each confirmed by typing a
	// word, then Signum stops with status 75 so a service (Restart=on-failure) starts it again in the other mode.
	// The real station's settings file holds the one line `training = NAME`; nothing else of the real station changes.
	template <class R>
	void training_set(const jsonm::Value &v, R &result)
	{
		namespace tr = signum::training;
		const std::string action = v.str("action"), confirm = v.str("confirm");
		std::string cfg = tr::on() ? tr::mode().real_config : signum::StartConfig::default_path();
		if (action == "enter") {
			if (tr::on()) { result("already in training (network " + tr::mode().name + ")", false); return; }
			const std::string name = v.str("name"), speed = v.str("speed").empty() ? "fast" : v.str("speed");
			if (!tr::valid_name(name)) { result("a network name of 1-32 letters, digits, _ or -", false); return; }
			double f;
			if (!tr::parse_speed(speed, f)) { result("speed: instant, fast, real, or a factor 1-100", false); return; }
			if (confirm != "TRAINING") { result("type TRAINING to confirm: this station restarts as a training node (no radio)", false); return; }
			std::string why = core->startup_set("training", name);
			if (why.empty()) why = core->startup_set("training-speed", speed);
			if (!why.empty()) { result(why, false); return; }
		} else if (action == "leave") {
			if (!tr::on()) { result("not in training", false); return; }
			if (tr::mode().source == "command line") { result("this training node was started with --training: restart Signum without it", false); return; }
			if (cfg.empty()) { result("no real settings file to change (--no-config)", false); return; }
			if (confirm != "REAL") { result("type REAL to confirm: this station restarts as the real station, radio and all", false); return; }
			signum::StartConfig c;
			c.path = cfg;
			c.load();
			auto ok = [](const std::string &) { return true; };
			std::string why = c.set("training", "", ok);
			if (why.empty()) why = c.set("training-speed", "", ok);
			if (!why.empty()) { result(why, false); return; }
		} else { result("action: enter or leave", false); return; }
		result(action == "enter" ? "saved: restarting as a training node" : "saved: restarting as the real station");
		tr::mode().restart_code = tr::kRestartCode;
		restart_at_ = now_s() + 1;   // then SIGTERM (pump): the main loop ends, status 75 makes a service start it again
	}
	// The Modem only switch: {"type":"modem_only"} answers the state; with "on": true|false and "confirm": "RESTART" it
	// saves modem-only in the settings file and restarts Signum (75: a service starts it again). Nothing else changes:
	// every other setting is kept, so switching back gives the station it was.
	template <class R>
	void modem_only_set(const jsonm::Value &v, R &result)
	{
		const jsonm::Value *on = v.get("on");
		if (!on) { result(opt.modem_only ? "on" : "off"); return; }
		const bool want = on->kind == jsonm::Value::NUM ? on->n != 0 : on->b;
		if (want == opt.modem_only) { result(std::string("already ") + (want ? "on" : "off")); return; }
		if (signum::training::on()) { result("not in training mode", false); return; }
		if (v.str("confirm") != "RESTART") { result("confirm: RESTART (Signum restarts to apply it)", false); return; }
		const std::string why = core->startup_set("modem-only", want ? "on" : "off");
		if (!why.empty()) { result(why, false); return; }
		result(want ? "saved: restarting as a modem only" : "saved: restarting with every feature");
		signum::training::mode().restart_code = signum::training::kRestartCode;
		restart_at_ = now_s() + 1;
	}
	// Modem-only: the requests a plain modem answers (the link, the terminal, settings, the waterfall and audio, the
	// IC-7300 setup, encryption, logs). Everything else (chat, sync, bundles, messages, mail, forms, nodes, routes,
	// gateways, updates, the scheduler, soundings, transports, training) is refused.
	static bool modem_request(const std::string &t)
	{
		static const char *ok[] = {"command", "connect", "disconnect", "abort", "send", "changeover", "link_status", "subscribe", "get", "ping",
		                           "auth", "config_get", "config_set", "startup_get", "startup_set", "term_open", "term", "term_close", "waterfall",
		                           "rxaudio", "links", "log_get", "about", "crypto", "modem_only", "profiles", "tune", "station_log", "cpu", "temp"};
		for (const char *k : ok) if (t == k) return true;
		return t.compare(0, 7, "ic7300_") == 0 || t.compare(0, 6, "radio_") == 0 || t.compare(0, 4, "rig_") == 0 || t.compare(0, 7, "crypto_") == 0;
	}
	// What this build has (./configure --profile=, docs/md/install.md "Three packages"): the network (chat, file sync,
	// bundles, messages, mail, forms, the scheduler, the transports: not in the modem profile) and the HF modems
	// (PACTOR, GQTor, the sound card: not in the comms profile)
	static bool network_built()
	{
#ifdef SIGNUM_NO_NETWORK
		return false;
#else
		return true;
#endif
	}
	static bool modem_built()
	{
#ifdef SIGNUM_NO_MODEM
		return false;
#else
		return true;
#endif
	}
	static const char *profile_name()
	{
#ifdef SIGNUM_PROFILE
		return SIGNUM_PROFILE;
#else
		return "all";
#endif
	}
	static bool updates_built()
	{
#ifdef SIGNUM_UPDATES
		return true;
#else
		return false;
#endif
	}
	static bool network_request(const std::string &t)
	{
		static const char *pre[] = {"chat_", "sync_", "dest_", "bundle_", "msg_", "spacewx_", "gateway_", "updates_", "mail_", "route_", "node_", "po_", "form_", "sched_",
		                            "keys_", "transport_", "beacon_", "lqa_", "station_", "position_", "training_"};
		if (t == "training_state") return false;   // (answers: off)
		for (const char *p : pre) if (t.compare(0, std::strlen(p), p) == 0) return true;
		return t == "sounding";
	}
	// The settings file: what applies at the next start (src/start_config.hpp).
	std::string startup_msg() const { return "{\"type\":\"startup\",\"startup\":" + core->startup_json() + "}"; }
	// the Sync tab's folder list: scanned on the sync's worker thread (never on this loop), sent when it is ready
#ifndef SIGNUM_NO_NETWORK
	void sync_folders(int client)
	{
		sync_.folders([this, client](const std::string &j) { ws.post("", "{\"type\":\"sync\",\"event\":\"folders\",\"data\":" + j + "}", client); });
	}
#endif

	void handle(const wss::Inbound &m)
	{
		if (m.event == 2) {
			auto it = cl.find(m.client);
			if (it != cl.end()) {
				if (it->second.wf) wf_n--;
				if (it->second.rxaudio) rxaudio_n--;
				detach_core(it->second);
				cl.erase(it);
			}
			return;
		}
		if (m.event == 1) {
			Client &c = cl[m.client];
			c.authed = m.text == "authed";
			c.shell = m.path.compare(0, 6, "/shell") == 0;
			if (c.shell) {
				// The command shell: credentials only in the request (Basic header or ?auth=), there is no
				// JSON to carry an auth message.
				if (!c.authed) {
					ws.post_bytes(m.client, "*** authorization required (--ws-auth): Basic header or ?auth=BASE64(USER:PASS)\r\n");
					ws.close_client(m.client, true);
					return;
				}
				c.core_id = core->attach("ws-shell-" + std::to_string(m.client));
				if (c.core_id <= 0) { ws.post_bytes(m.client, "*** the TNC refused another client\r\n"); ws.close_client(m.client, true); }
				return;
			}
			if (!c.authed) { ws.post("", "{\"type\":\"hello\",\"proto\":1,\"auth\":\"required\"}", m.client); return; }
			hello(m.client);
			return;
		}
		auto it = cl.find(m.client);
		if (it == cl.end()) return;
		Client &c = it->second;
		if (c.shell) {                                  // raw bytes for the interpreter
			if (c.core_id <= 0) return;
			const std::string b = m.binary ? m.text : utf8_to_latin1(m.text);
			core->input(c.core_id, reinterpret_cast<const uint8_t *>(b.data()), b.size());
			return;
		}
		auto send = [&](const std::string &j) { ws.post("", j, m.client); };
		jsonm::Value v;
		if (!jsonm::parse(m.text, v) || v.kind != jsonm::Value::OBJ) { send("{\"type\":\"error\",\"error\":\"not a JSON object\"}"); return; }
		const std::string type = v.str("type");
		std::string id = "null";
		if (const jsonm::Value *iv = v.get("id")) {
			if (iv->kind == jsonm::Value::NUM) id = std::to_string((long long)iv->n);
			else if (iv->kind == jsonm::Value::STR) id = jsonm::quote(iv->s);
		}
		auto result = [&](const std::string &text, bool ok = true) {
			send("{\"type\":\"result\",\"id\":" + id + ",\"ok\":" + (ok ? "true" : "false") + ",\"text\":" + jsonm::quote(text) + "}");
		};
		if (!c.authed) {
			if (type == "auth" && !opt.ws_auth.empty() && v.str("user") + ":" + v.str("pass") == opt.ws_auth) {
				c.authed = true;
				result("ok");
				hello(m.client);
			} else send("{\"type\":\"error\",\"id\":" + id + ",\"error\":\"auth required\"}");
			return;
		}
		// ---- modem-only (docs/md/modem-only.md) ----
		if (type == "modem_only") { modem_only_set(v, result); return; }
		if (opt.modem_only && !modem_request(type)) { result("modem-only: " + type + " is off (Configure: Modem only)", false); return; }
		if (!network_built() && network_request(type)) { result("not in this build: " + type + " is part of chat, sync and the network (this is the signum-modem package)", false); return; }
		if (!updates_built() && type.compare(0, 8, "updates_") == 0) { result("software updates are turned off in this build (docs/md/updates.md)", false); return; }
		// ---- training mode (docs/md/training.md) ----
		if (type == "training_state") { send("{\"type\":\"training\",\"id\":" + id + ",\"training\":" + training_json() + "}"); return; }
		if (type == "training_set") { training_set(v, result); return; }
#ifndef SIGNUM_NO_NETWORK
		if (type == "training_dark" || type == "training_link") {   // the instructor's controls (docs/md/training.md)
			std::string r;
			if (g_transports.request(type, v, r)) send("{\"type\":\"transport\",\"event\":\"reply\",\"id\":" + id + "," + r + "}");
			return;
		}
#endif
		if (signum::training::on()) {
			// what would reach a radio is refused outright (the radio layers are not started either: signum.cpp)
			if (type.compare(0, 7, "ic7300_") == 0 || type == "connect" || type == "chat_call" || type == "sched_on" || type == "sched_run" ||
			    type == "sounding" || type == "tune") {
				result("TRAINING: no radio in training mode (" + type + ")", false);
				return;
			}
			if (type == "sync_call" && (v.str("transport") == "signum" || v.str("transport") == "hf")) { result("TRAINING: no radio in training mode; use a simulated link", false); return; }
			if (type == "startup_set") {
				if (const jsonm::Value *o = v.get("options"))
					for (const auto &kv : o->o) if (kv.first == "training" || kv.first == "training-speed") { result("TRAINING: use the Training switch", false); return; }
			}
		}
		if (type == "startup_set") {
			if (const jsonm::Value *o = v.get("options"))
				for (const auto &kv : o->o) if (kv.first == "training" || kv.first == "training-speed") { result("use the Training switch (training_set): it asks to confirm", false); return; }
		}
		if (type == "term") {
			if (c.core_id > 0) { const std::string b = utf8_to_latin1(v.str("data")); core->input(c.core_id, reinterpret_cast<const uint8_t *>(b.data()), b.size()); }
			return;
		}
		if (type == "term_open") {
			if (c.core_id <= 0) c.core_id = core->attach("ws-term-" + std::to_string(m.client));
			if (c.core_id <= 0) { result("the TNC refused another client", false); return; }
			send("{\"type\":\"term\",\"data\":" + jsonm::quote("\r\n*** " + core->mycall() + " terminal\r\n") + "}");
			core->input(c.core_id, reinterpret_cast<const uint8_t *>("\r"), 1);   // a prompt
			return;
		}
		if (type == "term_close") { detach_core(c); result(""); return; }
		if (type == "command") {
			const std::string line = v.str("line");
#ifndef SIGNUM_NO_NETWORK
			{   // the terminal's C CALL and D over another transport, as the Connect button (kbd_link.hpp); anything
			    // else, and a C with digipeaters, is the modem's command as before
				std::string w[3];
				int n = 0;
				for (size_t i = 0; i < line.size() && n < 3;) {
					while (i < line.size() && line[i] == ' ') ++i;
					size_t j = i;
					while (j < line.size() && line[j] != ' ') ++j;
					if (j > i) w[n++] = line.substr(i, j - i);
					i = j;
				}
				std::string c0 = w[0];
				for (char &ch : c0) ch = char(std::toupper((unsigned char)ch));
				if (kbd_.busy() && n == 1 && (c0 == "D" || c0 == "DD")) {
					if (c0 == "D") kbd_.disconnect(); else kbd_.abort();
					result("disconnecting");
					return;
				}
				if (n == 2 && (c0 == "C" || c0 == "CONNECT") && network_built() && !opt.modem_only && !signum::training::on()) {
					bool radio = true;
					const std::string why = kbd_.call(w[1], radio);
					if (!why.empty()) { core->log("[link] " + w[1] + ": " + why + "\n"); result(why, false); return; }
					if (!radio) { result("calling " + w[1] + " over the station's way to it"); return; }
				}
				if (n >= 3 && (c0 == "C" || c0 == "CONNECT") && g_transports.hub.forced_external()) {   // (a C via digipeaters: never on our own modem while another is forced)
					const std::string why = "not called: a C with digipeaters goes over Signum's own modem only, and Modem (--use-modem) is " + g_transports.hub.use_modem;
					core->log("[link] " + why + "\n");
					result(why, false);
					return;
				}
			}
#endif
			const std::string r = core->command(line);
			result(r, r.find("ERROR") == std::string::npos);   // ok: false on an ERROR answer
			check_settings(false);
			return;
		}
		if (type == "connect") {
			const std::string call = v.str("call");
			if (call.empty()) { result("no call", false); return; }
#ifndef SIGNUM_NO_NETWORK
			if (network_built() && !opt.modem_only && !signum::training::on()) {
				// the way to the station, as for a chat or a sync: another transport's keyboard link (kbd_link.hpp), or
				// Signum's own modem exactly as before
				bool radio = true;
				const std::string why = kbd_.call(call, radio);
				if (!why.empty()) { core->log("[link] " + call + ": " + why + "\n"); result(why, false); return; }
				if (!radio) { result("calling " + call + " over the station's way to it"); return; }
			}
#endif
			core->connect(call);
			result("calling " + call);
			return;
		}
#ifndef SIGNUM_NO_NETWORK
		// ---- native chat (the Chat tab) ----
		if (type == "chat_state") {
			send("{\"type\":\"chat\",\"event\":\"state\",\"data\":" + chat_.state_json() + "}");
			send("{\"type\":\"chat\",\"event\":\"conversations\",\"data\":" + chat_.conversations_json() + "}");
			return;
		}
		if (type == "chat_list") { send("{\"type\":\"chat\",\"event\":\"conversations\",\"data\":" + chat_.conversations_json() + "}"); return; }
		if (type == "chat_history") {
			const std::string peer = v.str("peer");
			send("{\"type\":\"chat\",\"event\":\"history\",\"peer\":" + jsonm::quote(peer) + ",\"data\":" + chat_.history_json(peer, int(v.num("limit", 500))) + "}");
			return;
		}
		if (type == "chat_send") {
			const std::string why = chat_.type(v.str("peer"), v.str("text"));   // UTF-8 end to end
			result(why.empty() ? "" : why, why.empty());
			return;
		}
		if ((type == "chat_call" || type == "sync_call") && kbd_.busy()) { result("a keyboard link (Link Control) is up or being called over another transport: end it first", false); return; }
		// ---- the destination picked in Chat or Sync: its map entry's modem and frequency (dest_iface.hpp) ----
		if (type == "dest_select" || type == "dest_manual" || type == "dest_state") {
			std::string err, j;
			if (type == "dest_state") j = dest_.state_json();
			else j = type == "dest_select" ? dest_.select(v.str("peer"), v.str("tab"), err) : dest_.manual(v, err);
			if (!err.empty()) { result(err, false); return; }
			send("{\"type\":\"dest\",\"event\":\"reply\",\"id\":" + id + ",\"ok\":true,\"data\":" + j + "}");
			return;
		}
		if (type == "chat_call" || type == "sync_call") {   // (a map entry's frequency change still under way: the call waits for it)
			const std::string w = dest_.before_call(type == "chat_call" ? "chat" : "sync", v.str("peer"));
			if (w == "wait") { result("calling " + v.str("peer") + " once the radio is tuned for it"); return; }
			if (!w.empty()) { result(w, false); return; }
		}
		if (type == "chat_call") { const std::string why = chat_.call(v.str("peer")); result(why.empty() ? "calling " + v.str("peer") : why, why.empty()); return; }
		if (type == "chat_listen") { chat_.set_listen(v.get("on") ? v.get("on")->b || v.num("on") != 0 : true); result(""); return; }
		if (type == "chat_hangup") { chat_.hangup(); result("ending the chat"); return; }
		// ---- file sync (the Sync tab) ----
		if (type == "sync_state") {
			send("{\"type\":\"sync\",\"event\":\"state\",\"data\":" + sync_.state_json() + "}");
			sync_folders(m.client);
			return;
		}
		if (type == "sync_list") { sync_folders(m.client); return; }
		if (type == "sync_call") { const std::string why = sync_.call(v.str("peer"), v.str("transport"), true); result(why.empty() ? "calling " + v.str("peer") : why, why.empty()); return; }
		// post offices (docs/md/postoffice.md): collect now = a sync with this station's post office, the first that
		// can be called (the primary, else the backup), over whatever transport reaches it
		if (type == "po_collect") {
			const std::vector<std::string> offs = sync_.post_offices();
			if (offs.empty()) { result("no post office set (Network tab: Post office)", false); return; }
			std::string why;
			for (const std::string &o : offs) {
				const std::string w = sync_.call(o, "");
				if (w.empty()) { result("collecting mail: calling " + o); return; }
				why += (why.empty() ? "" : "; ") + o + ": " + w;
			}
			result(why, false);
			return;
		}
		if (type == "modem_panel") { send("{\"type\":\"modem_panel\",\"event\":\"reply\",\"id\":" + id + "," + g_transports.modem_panel_reply() + "}"); return; }   // the modems' front panels
		if (type.compare(0, 7, "beacon_") == 0) {         // beacons (docs/md/beacons.md): beacon_state, beacon_set, beacon_forget
			std::string r;
			if (g_transports.beacon_request(type, v, r)) { send("{\"type\":\"beacon\",\"event\":\"reply\",\"id\":" + id + "," + r + "}"); return; }
		}
		if (type.compare(0, 10, "transport_") == 0) {    // the transports (docs/md/transports.md): state, keys, bootstrap
			std::string r;
			if (g_transports.request(type, v, r)) { send("{\"type\":\"transport\",\"event\":\"reply\",\"id\":" + id + "," + r + "}"); return; }
		}
		if (type == "sync_listen") { sync_.set_listen(v.get("on") ? v.get("on")->b || v.num("on") != 0 : true); result(""); return; }
		if (type == "sync_stop") { sync_.stop_sync(); result("stopping the sync"); return; }
		// the checks before a sync (src/sync/checks.hpp): answers come as sync events "checks", "action", "limits"
		if (type == "sync_checks") { sync_.checks(v.str("peer")); result(""); return; }
		if (type == "sync_action") {
			std::string j = "{\"action\":" + jsonm::quote(v.str("action")) + ",\"path\":" + jsonm::quote(v.str("path")) + ",\"pattern\":" + jsonm::quote(v.str("pattern")) +
			                ",\"policy\":" + jsonm::quote(v.str("policy")) + ",\"format\":" + jsonm::quote(v.str("format")) +
			                ",\"class\":" + std::to_string(v.get("class") ? int(v.num("class", -1)) : -1) + ",\"px\":" + std::to_string(int(v.num("px", 0))) +
			                ",\"quality\":" + std::to_string(int(v.num("quality", 0))) +
			                ",\"confirm\":" + (v.get("confirm") && (v.get("confirm")->b || v.num("confirm") != 0) ? "true" : "false") + "}";
			sync_.action(v.str("peer"), j);
			result("");
			return;
		}
		if (type == "sync_limits") {
			std::string j;
			if (const jsonm::Value *s = v.get("set")) {
				j = "{\"transport\":" + jsonm::quote(s->str("transport", "signum"));
				for (const char *k : {"airtime_min", "hard_cap", "daily_min", "assumed_bps"})
					if (const jsonm::Value *x = s->get(k)) { char b[64]; std::snprintf(b, sizeof b, "%.10g", x->kind == jsonm::Value::NUM ? x->n : std::atof(x->s.c_str())); j += ",\"" + std::string(k) + "\":" + b; }
				j += "}";
			}
			sync_.limits(j);
			result("");
			return;
		}
		// the bundle layer (docs/md/bundles.md): answers come as sync events "bundles" and "bundle_result". (Text goes
		// on byte for byte: jsonm::quote would turn UTF-8 into other characters on the way.)
		if (type == "bundle_list") { sync_.bundle("{\"op\":\"list\"}"); result(""); return; }
		if (type == "bundle_process") { sync_.bundle("{\"op\":\"process\"}"); result(""); return; }
		if (type == "bundle_send") {
			sync_.bundle("{\"op\":\"send\",\"dst\":" + hfsync::json_quote_bytes(v.str("dst")) + ",\"text\":" + hfsync::json_quote_bytes(v.str("text")) +
			             ",\"class\":" + std::to_string(v.get("class") ? int(v.num("class", 4)) : 4) + ",\"ttl\":" + std::to_string((long long)v.num("ttl", 0)) +
			             (v.get("internet_ok") && v.get("internet_ok")->b ? ",\"internet_ok\":true" : "") + "}");
			result("");
			return;
		}
		if (type == "bundle_cancel") { sync_.bundle("{\"op\":\"cancel\",\"id\":" + jsonm::quote(v.str("id")) + "}"); result(""); return; }
		// the Messages tab (docs/md/gui.md, msgbox.hpp): answers come as sync events "messages", "msg_preview",
		// "msg_result", "msg_unread"; "msg_in" when something arrives (the request passed on byte for byte: UTF-8)
		if (type == "msg_list" || type == "msg_attachment" || type == "msg_send" || type == "msg_preview" || type == "msg_read" || type == "msg_delete" || type == "msg_move" || type == "msg_purge" || type == "msg_empty_trash" || type == "msg_resend" ||
		    type == "msg_cancel") {
			jsonm::Value w = v;
			jsonm::Value op;
			op.kind = jsonm::Value::STR;
			op.s = type;
			w.o["op"] = op;
			w.o.erase("type");
			w.o.erase("id");
			sync_.bundle(hfsync::json_value_text(w));
			result("");
			return;
		}
		if (type == "bundle_route") { sync_.bundle("{\"op\":\"route\",\"dst\":" + hfsync::json_quote_bytes(v.str("dst")) + ",\"hop\":" + hfsync::json_quote_bytes(v.str("hop")) + "}"); result(""); return; }
		if (type == "bundle_labels") {
			std::string l = "[";
			if (const jsonm::Value *a = v.get("labels")) for (size_t i = 0; i < a->a.size(); i++) if (a->a[i].kind == jsonm::Value::STR) l += (l.size() > 1 ? "," : "") + hfsync::json_quote_bytes(a->a[i].s);
			sync_.bundle("{\"op\":\"labels\",\"labels\":" + l + "]}");
			result("");
			return;
		}
		// gateways (docs/md/gateways.md): answers come as sync events "spacewx", "mail_result", "gateway" (text passed on byte
		// for byte: UTF-8)
		if (type == "spacewx_get") { sync_.gateway("{\"op\":\"spacewx\"}"); result(""); return; }
		if (type == "spacewx_subscribe") { sync_.gateway(std::string("{\"op\":\"subscribe\",\"on\":") + (v.get("on") && v.get("on")->b ? "true" : "false") + "}"); result(""); return; }
		if (type == "gateway_status") { sync_.gateway("{\"op\":\"status\"}"); result(""); return; }
		// software updates (docs/md/updates.md): answered by an "updates" sync event. Nothing here changes the mode,
		// the installer or the trust root: those are command-line only
		if (type == "updates_get") { sync_.updates("{\"op\":\"get\"}"); result(""); return; }
		if (type == "updates_fetch") { sync_.updates("{\"op\":\"fetch\"}"); result(""); return; }
		if (type == "updates_install") { sync_.updates("{\"op\":\"install\"}"); result(""); return; }
		if (type == "updates_publish") { sync_.updates("{\"op\":\"publish\",\"dir\":" + hfsync::json_quote_bytes(v.str("dir")) + "}"); result(""); return; }
		if (type == "mail_send") {
			jsonm::Value w = v;
			jsonm::Value op;
			op.kind = jsonm::Value::STR;
			op.s = "mail_send";
			w.o["op"] = op;
			w.o.erase("type");
			w.o.erase("id");
			sync_.gateway(hfsync::json_value_text(w));
			result("");
			return;
		}
		// routing (docs/md/routing.md): answers come as sync events "route_table", "route_partitions", "route_explain"
		if (type == "route_table") { sync_.route("{\"op\":\"table\"}"); result(""); return; }
		if (type == "route_partitions") { sync_.route("{\"op\":\"partitions\"}"); result(""); return; }
		if (type == "route_explain") { sync_.route("{\"op\":\"explain\",\"id\":" + jsonm::quote(v.str("id")) + "}"); result(""); return; }
		// node records and labels (docs/md/nodes.md): answers come as sync events "nodes" and "node_result"
		{
			static const std::map<std::string, std::string> node_ops = {{"node_list", "list"}, {"node_labels_set", "labels"}, {"node_trust", "trust"},
			                                                            {"node_grant", "grant"}, {"node_grant_add", "grant_add"}, {"node_services", "services"},
			                                                            {"node_controlled", "controlled"}, {"node_key", "key"},
			                                                            {"node_alias_set", "alias_set"}, {"node_alias_delete", "alias_delete"},
			                                                            {"node_alias_trust", "alias_trust"}, {"node_home", "home"}, {"node_callkey", "callkey"},
			                                                            {"node_position", "position"}, {"node_watch", "watch"}, {"node_area", "area"}, {"node_kind", "kind"}, {"node_power", "power"}, {"po_status", "po_status"}, {"po_set", "po_set"},
			                                                            {"po_mailboxes", "po_mailboxes"}};
			auto it = node_ops.find(type);
			if (it != node_ops.end()) {
				jsonm::Value w = v;
				jsonm::Value op;
				op.kind = jsonm::Value::STR;
				op.s = it->second;
				w.o["op"] = op;
				w.o.erase("type");
				w.o.erase("id");
				sync_.node(hfsync::json_value_text(w));
				result("");
				return;
			}
		}
		// forms (docs/md/forms.md): answers come as sync events "forms", "form_def", "form_results", "form_csv" and
		// "form_result" (the request passed on byte for byte: answers are UTF-8)
		{
			static const std::map<std::string, std::string> form_ops = {{"form_list", "list"}, {"form_get", "get"}, {"form_save", "save"}, {"form_delete", "delete"},
			                                                            {"form_send", "send"}, {"form_fill", "fill"}, {"form_results", "results"}, {"form_csv", "csv"},
			                                                            {"form_update", "update"}, {"form_update_status", "update_status"},
			                                                            {"form_winlink", "winlink"}, {"form_wl_view", "wl_view"}};
			auto it = form_ops.find(type);
			if (it != form_ops.end()) {
				jsonm::Value w = v;
				jsonm::Value op;
				op.kind = jsonm::Value::STR;
				op.s = it->second;
				w.o["op"] = op;
				w.o.erase("type");
				w.o.erase("id");
				sync_.form(hfsync::json_value_text(w));
				result("");
				return;
			}
		}
		// ---- the scheduler, the channel chart, the stations (the Schedule and Soundings tabs) ----
		if (sched_.handle(type, v, send, result)) return;
#endif   // SIGNUM_NO_NETWORK
#ifndef SIGNUM_NO_NETWORK
		if (type == "link_end") {   // the Disconnect on the panel of another modem: whatever that modem's link carries
			const jsonm::Value *h = v.get("hard");
			const bool hard = h && h->kind == jsonm::Value::BOOL && h->b;
			bool any = false;
			if (kbd_.busy()) { if (hard) kbd_.abort(); else kbd_.disconnect(); any = true; }
			if (sync_.ext_link()) { sync_.stop_sync(hard); any = true; }
			if (chat_.end_ext(hard)) any = true;
			result(any ? (hard ? "link cut" : "ending the link") : "no link is up on another modem", any);
			return;
		}
		if (kbd_.busy() && (type == "disconnect" || type == "abort" || type == "send")) {   // the keyboard link over another transport
			if (type == "disconnect") { kbd_.disconnect(); result("disconnecting"); }
			else if (type == "abort") { kbd_.abort(); result("aborted"); }
			else { kbd_.send(utf8_to_latin1(v.str("text"))); result(""); }
			return;
		}
#endif
		if (type == "disconnect") { core->disconnect(); result("disconnecting"); return; }
		if (type == "abort") { core->abort(); result("aborted"); return; }
		if (type == "send") { core->send(utf8_to_latin1(v.str("text"))); result(""); return; }
		if (type == "ping") { send("{\"type\":\"pong\",\"id\":" + id + "}"); return; }
		if (type == "changeover") {                       // the host's Ctrl-Y (%O), or with break_in_only a break-in (%I)
			const jsonm::Value *b = v.get("break_in_only");
			const bool ok = core->changeover(b && b->kind == jsonm::Value::BOOL && b->b);
			result(ok ? "ok" : "nothing to do now", ok);
			return;
		}
		if (type == "link_status") {                      // the link now: state, counters, why the last one ended
			const std::string lj = core->link_json();
			send("{\"type\":\"link_status\",\"id\":" + id + ",\"link\":" + (lj.empty() ? std::string("null") : lj) + "}");
			return;
		}
		if (type == "crypto") {                           // encryption (docs/md/encryption.md); refused in a build without encryption
			if (!core->crypto_built()) { send("{\"type\":\"error\",\"id\":" + id + ",\"error\":\"not built with encryption (./configure --enable-encryption)\"}"); return; }
			send("{\"type\":\"crypto_result\",\"id\":" + id + "," + core->crypto_request(m.text) + "}");
			ws.post("config", startup_msg());             // the acknowledgement (and encryption = on) live in the settings file
			return;
		}
		if (type == "get") {
			const std::string p = panel_last.empty() ? core->panel_json() : panel_last;
			send("{\"type\":\"panel\",\"id\":" + id + ",\"panel\":" + (p.empty() ? std::string("null") : with_temp(p)) + "}");
			return;
		}
		if (type == "subscribe") {
			std::vector<std::string> s;
			if (const jsonm::Value *a = v.get("streams")) for (const auto &x : a->a) if (x.kind == jsonm::Value::STR) s.push_back(x.s);
			ws.subscribe(m.client, s);
			result("ok");
			return;
		}
		if (type == "config_get" || type == "profiles") { check_settings(false); send(config_msg(settings_last)); return; }
		if (type == "config_set") {
			std::string out;
			bool ok = true;
			if (const jsonm::Value *st = v.get("station")) {
				for (const auto &kv : st->o) {
					const std::string r = core->set(kv.first, value_text(kv.second));
					if (r.find("ERROR") != std::string::npos) ok = false;
					out += r;
					if (!r.empty() && r.back() != '\n') out += "\r\n";
				}
			}
			result(out, ok);
			check_settings(true);
			return;
		}
		if (type == "startup_get") { send(startup_msg()); return; }
		if (type == "startup_set") {                    // {"options": {option: value, or null / "" to remove}}
			std::string out;
			bool ok = true;
			if (const jsonm::Value *o = v.get("options")) {
				for (const auto &kv : o->o) {
					const std::string val = kv.second.kind == jsonm::Value::NUL ? std::string() : value_text(kv.second);
					const std::string r = core->startup_set(kv.first, kv.second.kind == jsonm::Value::BOOL ? (kv.second.b ? "on" : "off") : val);
					if (!r.empty()) { ok = false; out += r + "\r\n"; }
				}
			}
			result(ok ? "saved for the next start" : out, ok);
			ws.post("config", startup_msg());
			return;
		}
#ifdef SIGNUM_NO_RIG
		if (type.compare(0, 7, "ic7300_") == 0) { result("the IC-7300 set-up is not in this build (the Windows package has no serial rig control)", false); return; }
#else
		if (type.compare(0, 7, "ic7300_") == 0) {         // the IC-7300 set-up (src/radio/ic7300.hpp)
			const bool understood = [&] { const jsonm::Value *u = v.get("understood"); return u && u->kind == jsonm::Value::BOOL && u->b; }();
			const bool b0 = [&] { const jsonm::Value *u = v.get("allow_b0_exit"); return u && u->kind == jsonm::Value::BOOL && u->b; }();
			if (type == "ic7300_backups") { send(rig_backups_json()); return; }
			if (type != "ic7300_detect" && type != "ic7300_backup" && type != "ic7300_setup" && type != "ic7300_restore" && type != "ic7300_power") { result("unknown IC-7300 request " + type, false); return; }
			if (rig_busy) { result("the IC-7300 set-up is busy with the radio: wait for it to finish", false); return; }
			if (radio::ic7300::power::busy()) { result("the radio is busy (the console's ICPower): wait for it to finish", false); return; }
			if (type == "ic7300_power") {                 // RF POWER for a wanted P2/P3 peak: the model, never transmits
				const double w = v.num("watts", -1);
				if (!(w > 0)) { result("how many watts? (watts: the wanted P2/P3 peak power)", false); return; }
				if (!core->quiet()) { result("not while a link is up or the station is transmitting: disconnect first", false); return; }
				jsonm::Value sv;
				rig_drive = radio::ic7300::power::Drive();
				if (jsonm::parse(core->settings_json(), sv)) { rig_drive.tx_gain_db = sv.num("tx_gain", 0); rig_drive.pska = int(sv.num("pska", 140)); }
				rig_watts = w;
				radio::ic7300::power::busy() = true;
				rig_start("power", v.str("serial"), "", false);
				result("power started");
				return;
			}
			const std::string op = type.substr(7);
			if ((op == "setup" || op == "restore") && !understood) { result("not confirmed: tick \"I understand my radio's current configuration will be lost\" first (understood: true)", false); return; }
			if ((op == "setup" || op == "restore" || op == "backup") && v.str("serial").empty() && op != "restore") { result("which radio? (serial)", false); return; }
			if (op == "restore" && v.str("file").empty()) { result("which backup file? (file)", false); return; }
			// even a read opens the port with RTS/DTR cleared (the lines are the tty's, shared with our PTT): never during a link
			if (!core->quiet()) { result("not while a link is up or the station is transmitting: disconnect first", false); return; }
			rig_start(op, v.str("serial"), v.str("file"), b0, v.str("profile") == "external");
			result(op == "detect" ? "looking for IC-7300s" : op + " started");
			return;
		}
#endif
		if (type == "waterfall") {
			const jsonm::Value *on = v.get("on");
			const bool want = !(on && on->kind == jsonm::Value::BOOL && !on->b);
			if (want != c.wf) {
				if (want && wf_n == 0) wf.reset();
				c.wf = want;
				wf_n += want ? 1 : -1;
			}
			if (const jsonm::Value *r = v.get("rate")) if (r->kind == jsonm::Value::NUM) wf.set_rate(int(r->n));
			char hb[200];
			std::snprintf(hb, sizeof hb, ",\"on\":%s,\"rate\":%d,\"bin_hz\":%.3f,\"bins\":%d,\"db0\":-127.5,\"db_step\":0.5}",
			              c.wf ? "true" : "false", wf.rate(), wfall::Waterfall::kBinHz, wfall::Waterfall::kBins);
			send("{\"type\":\"waterfall_info\",\"id\":" + id + hb);
			return;
		}
		if (type == "rxaudio") {                        // listen to the received audio (Opus over binary WS frames)
			const jsonm::Value *on = v.get("on");
			const bool want = !(on && on->kind == jsonm::Value::BOOL && !on->b);
			if (want && !opus.ok()) opus.init();
			if (want != c.rxaudio && opus.ok()) { c.rxaudio = want; rxaudio_n += want ? 1 : -1; }
			if (c.rxaudio) send(signum::OpusTap::hello_json());
			send(std::string("{\"type\":\"rxaudio_info\",\"id\":") + id + ",\"on\":" + (c.rxaudio ? "true" : "false") +
			     (opus.ok() ? "" : ",\"error\":\"opus encoder unavailable\"") + "}");
			return;
		}
		if (type == "links") {
			const jsonm::Value *l = v.get("limit");
			const int lim = l && l->kind == jsonm::Value::NUM ? std::max(1, std::min(1000, int(l->n))) : 50;
			send("{\"type\":\"links\",\"id\":" + id + ",\"kept\":true,\"links\":" + links_json(lim) + "}");
			return;
		}
		if (type == "log_get") {                        // the log kept so far (the last 500 lines)
			for (const auto &j : log_ring) send(j);
			result(std::to_string(log_ring.size()) + " lines");
			return;
		}
		if (type == "about") {
			send("{\"type\":\"about\",\"id\":" + id + ",\"version\":" + jsonm::quote(core->version()) + ",\"built\":" + jsonm::quote(__DATE__ " " __TIME__) +
			     ",\"tier\":" + jsonm::quote(hfsync::signing::tier()) + ",\"level\":" + jsonm::quote(hfsync::signing::level()) + ",\"openssl\":" + jsonm::quote(hfsync::signing::openssl_version()) +
			     ",\"pqc\":" + (hfsync::signing::pqc_built() && hfsync::signing::pqc_works() ? "true" : "false") + "}");
			return;
		}
		send("{\"type\":\"error\",\"id\":" + id + ",\"error\":" + jsonm::quote("unknown request type: " + type) + "}");
	}
};

#ifndef SIGNUM_NO_RIG
std::vector<std::string> Frontend::port_users(const std::string &dev)
{
	std::vector<std::string> v;
	const std::string me = std::to_string(::getpid());
	if (DIR *d = ::opendir("/proc")) {
		while (dirent *e = ::readdir(d)) {
			if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
			const std::string fdd = std::string("/proc/") + e->d_name + "/fd";
			if (DIR *f = ::opendir(fdd.c_str())) {
				while (dirent *x = ::readdir(f)) {
					char t[PATH_MAX];
					const ssize_t k = ::readlink((fdd + "/" + x->d_name).c_str(), t, sizeof t - 1);
					if (k > 0 && std::string(t, size_t(k)) == dev) {
						v.push_back(std::string(e->d_name) + (me == e->d_name ? " (this Signum: its PTT)" : " (" + radio::ic7300::detail::slurp(std::string("/proc/") + e->d_name + "/comm") + ")"));
						break;
					}
				}
				::closedir(f);
			}
		}
		::closedir(d);
	}
	return v;
}
#endif

Frontend *g_fe = nullptr;

bool arg_value(int &i, int argc, char **argv, std::string &out)
{
	if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", argv[i]); std::exit(2); }
	out = argv[++i];
	return true;
}

}  // namespace

// ---- the hooks (tnc_core.hpp) ------------------------------------------------------------
bool frontend_arg(int &i, int argc, char **argv)
{
	const std::string a = argv[i];
	std::string v, err;
#ifdef SIGNUM_NO_NETWORK
	{   // The signum-modem package has no chat, sync, scheduler or transports (docs/md/install.md "Three packages"). Their
		// options are taken and ignored, so a settings file written for another package still starts it.
		static const char *valued[] = {"--chat-dir", "--sync-dir", "--rules", "--sched", "--sched-rig", "--dest-tune", "--sound-sign", "--sched-presence",
		                               "--gw-spacewx", "--gw-mail", "--updates-installer", "--updates-pubkey", "--tcp-listen", "--tcp-trust",
		                               "--tcp-sign", "--tcp-public", "--tcp-port", "--tcp-lan", "--lan-sync", "--relay-offer", "--relay-use", "--tcp-bootstrap", "--agw", "--vara-modem", "--ardop-modem", "--scs-modem", "--kiss-modem", "--modem-encryption-ack", "--use-modem",
		                               "--address-book", "--watch", "--area", "--backbone", "--station-kind", "--emergency-power", "--beacon", "--beacon-interval", "--beacon-expire", "--beacon-map-hours"
#if !(defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO))
		                               , "--key-dir"
#endif
		};
		for (const char *o : valued)
			if (a == o) {
				if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", o); std::exit(2); }
				std::fprintf(stderr, "[network] %s %s: ignored, not in this build (the signum-modem package has no chat, sync or network)\n", o, argv[i + 1]);
				i++;
				return true;
			}
		for (const char *o : {"--chat-listen", "--sync-listen"})
			if (a == o) {
				if (i + 1 < argc && (!std::strcmp(argv[i + 1], "on") || !std::strcmp(argv[i + 1], "off"))) i++;
				std::fprintf(stderr, "[network] %s: ignored, not in this build (the signum-modem package has no chat or sync)\n", o);
				return true;
			}
	}
#endif
	if (a == "--no-ws") { opt.on = false; return true; }
	if (a == "--ws") {
		arg_value(i, argc, argv, v);
		const size_t c = v.rfind(':');
		if (c != std::string::npos) { opt.addr = v.substr(0, c); v = v.substr(c + 1); }
		opt.port = std::atoi(v.c_str());
		if (opt.port <= 0 || opt.port > 65535 || opt.addr.empty()) { std::fprintf(stderr, "--ws: expected [ADDR:]PORT\n"); std::exit(2); }
		return true;
	}
	if (a == "--web-auth") { arg_value(i, argc, argv, opt.web_auth); return true; }
	if (a == "--ws-auth") { arg_value(i, argc, argv, opt.ws_auth); return true; }
	if (a == "--web-auth-file" || a == "--ws-auth-file") {
		arg_value(i, argc, argv, v);
		if (!read_cred_file(v, a == "--ws-auth-file" ? opt.ws_auth : opt.web_auth, err)) { std::fprintf(stderr, "%s: %s\n", a.c_str(), err.c_str()); std::exit(2); }
		return true;
	}
	if (a == "--gui") { arg_value(i, argc, argv, opt.gui); return true; }
	if (a == "--chat-dir") { arg_value(i, argc, argv, opt.chat_dir); return true; }
	if (a == "--chat-listen") {
		if (i + 1 < argc && (!std::strcmp(argv[i + 1], "on") || !std::strcmp(argv[i + 1], "off"))) opt.chat_listen = !std::strcmp(argv[++i], "on");
		else opt.chat_listen = true;
		return true;
	}
	if (a == "--sync-dir") { arg_value(i, argc, argv, opt.sync_dir); return true; }
#ifndef SIGNUM_NO_NETWORK   // (the modem profile takes and ignores it, above)
	if (a == "--watch") {   // the declared watch plan (docs/md/nodes.md "The watch plan"): repeatable, and entries split by ';'
		arg_value(i, argc, argv, v);   // (the settings file holds one line per option: watch = A; B)
		for (size_t s = 0, e; s <= v.size(); s = e + 1) {
			e = v.find(';', s);
			if (e == std::string::npos) e = v.size();
			const std::string one = v.substr(s, e - s);
			if (one.find_first_not_of(" \t") == std::string::npos) continue;
			hfsync::NodeWatch w;
			const std::string why = hfsync::watch_parse(one, w);
			if (!why.empty()) { std::fprintf(stderr, "--watch: %s\n", why.c_str()); std::exit(2); }
			if (opt.watch.size() >= hfsync::NODE_WATCH_MAX) { std::fprintf(stderr, "--watch: at most %zu entries\n", hfsync::NODE_WATCH_MAX); std::exit(2); }
			opt.watch.push_back(one);
		}
		return true;
	}
#endif
#ifndef SIGNUM_NO_NETWORK   // (the modem profile takes and ignores them, above)
	if (a == "--area") {   // this station's area (docs/md/routing.md "Areas and the backbone"): fixed for the run
		arg_value(i, argc, argv, v);
		const std::string n = hfsync::area_norm(v);
		if (n.empty() && v != "none" && v != "NONE" && v != "-") { std::fprintf(stderr, "--area: 1-16 letters, digits, - or _, or none\n"); std::exit(2); }
		opt.area = n.empty() ? "-" : n;
		return true;
	}
	if (a == "--station-kind") {   // how this station is operated (docs/md/nodes.md "Fixed, portable, mobile"): fixed for the run
		arg_value(i, argc, argv, v);
		std::string why;
		const std::string k = hfsync::kind_parse(v, why);
		if (!why.empty()) { std::fprintf(stderr, "--station-kind: %s\n", why.c_str()); std::exit(2); }
		opt.station_kind = k.empty() ? "-" : k;
		return true;
	}
	if (a == "--emergency-power") {   // backup power available in an outage (docs/md/nodes.md "Emergency power"): for the run
		arg_value(i, argc, argv, v);
		if (v == "yes" || v == "on") opt.emergency_power = 1;
		else if (v == "no" || v == "off") opt.emergency_power = 0;
		else { std::fprintf(stderr, "--emergency-power: yes or no\n"); std::exit(2); }
		return true;
	}
	if (a == "--backbone") {
		if (i + 1 < argc && (!std::strcmp(argv[i + 1], "on") || !std::strcmp(argv[i + 1], "off"))) opt.backbone = !std::strcmp(argv[++i], "on");
		else opt.backbone = 1;
		return true;
	}
#endif
	if (a == "--state-dir") {   // this station's state folder (src/util/state_dir.hpp): read by everything that keeps state
		std::string d;
		arg_value(i, argc, argv, d);
		if (d.empty()) { std::fprintf(stderr, "--state-dir needs a folder\n"); std::exit(2); }
		if (!os::is_absolute(d)) { char cwd[4096]; if (::getcwd(cwd, sizeof cwd)) d = std::string(cwd) + "/" + d; }
		while (d.size() > 1 && d.back() == '/') d.pop_back();
		setenv("SIGNUM_STATE_DIR", d.c_str(), 1);
		return true;
	}
	if (a == "--modem-only") {
		if (i + 1 < argc && (!std::strcmp(argv[i + 1], "on") || !std::strcmp(argv[i + 1], "off"))) opt.modem_only = !std::strcmp(argv[++i], "on");
		else opt.modem_only = true;
		return true;
	}
	if (a == "--gw-spacewx") {
		arg_value(i, argc, argv, opt.gw_spacewx);
		const std::string &g = opt.gw_spacewx;
		if (g != "on" && g != "off" && g.compare(0, 7, "http://") != 0 && g.compare(0, 8, "https://") != 0) {
			std::fprintf(stderr, "--gw-spacewx: on, off, or the URL SWPC's files are under (default https://services.swpc.noaa.gov)\n");
			std::exit(2);
		}
		while (opt.gw_spacewx.size() > 8 && opt.gw_spacewx.back() == '/') opt.gw_spacewx.pop_back();
		return true;
	}
	if (a == "--updates") {
		arg_value(i, argc, argv, opt.updates);
		if (opt.updates != "off" && opt.updates != "notify" && opt.updates != "fetch" && opt.updates != "install=auto") {
			std::fprintf(stderr, "--updates: off, notify, fetch or install=auto (docs/md/updates.md)\n");
			std::exit(2);
		}
#ifndef SIGNUM_UPDATES
		// (turned off in every build; an old service file or settings line still starts)
		if (opt.updates != "off") std::fprintf(stderr, "--updates %s: ignored: software updates are turned off in this build (docs/md/updates.md)\n", opt.updates.c_str());
		opt.updates = "off";
#endif
		return true;
	}
	if (a == "--unsigned") {   // a signing build's policy for unsigned objects (docs/md/signing.md)
		std::string v;
		arg_value(i, argc, argv, v);
		if (v != "accept" && v != "refuse") { std::fprintf(stderr, "--unsigned: accept or refuse (docs/md/signing.md)\n"); std::exit(2); }
		if (!hfsync::signing::capable() && v == "refuse")   // (a signing build with the switch off: kept, and in force once signing is on)
			std::fprintf(stderr, "--unsigned refuse: ignored: this build signs nothing and checks nothing, so it refuses nothing for want of a signature (docs/md/signing.md)\n");
		hfsync::signing::set_refuse_unsigned(v == "refuse");
		return true;
	}
	if (a == "--updates-installer") { arg_value(i, argc, argv, opt.updates_installer); return true; }
	if (a == "--updates-pubkey") {
		arg_value(i, argc, argv, v);
#ifdef SIGNUM_UPDATES_TEST
		{
			std::string t;
			std::FILE *f = std::fopen(v.c_str(), "r");
			char b[256] = {0};
			if (f) { if (std::fgets(b, sizeof b, f)) t = b; std::fclose(f); }
			while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
			hfsync::release::Key k;
			if (!hfsync::release::key_from_hex(t, k)) { std::fprintf(stderr, "--updates-pubkey: %s must hold a public key (64 hex)\n", v.c_str()); std::exit(2); }
			opt.updates_pubkey = t;
			std::fprintf(stderr, "[updates] TEST TRUST ROOT %s from %s: this is a test build; never use it for a real station\n", hfsync::release::fingerprint(k).c_str(), v.c_str());
		}
#else
		std::fprintf(stderr, "--updates-pubkey: refused: this build verifies software updates only against the release key compiled into it "
		                     "(a test build takes it: make UPDATES_TEST=yes; docs/md/updates.md)\n");
		std::exit(2);
#endif
		return true;
	}
#ifndef SIGNUM_NO_NETWORK
	if (a == "--gw-mail") {
		arg_value(i, argc, argv, opt.gw_mail);
		if (opt.gw_mail == "off") opt.gw_mail.clear();
		else {
			const hfsync::MailGwConfig mc = hfsync::MailGwConfig::load(opt.gw_mail);
			if (!mc.err.empty()) { std::fprintf(stderr, "--gw-mail: %s\n", mc.err.c_str()); std::exit(2); }
		}
		return true;
	}
#endif
	if (a == "--rules") {
		std::string v; arg_value(i, argc, argv, v);
		if (v != "us" && v != "none") { std::fprintf(stderr, "--rules: us or none\n"); std::exit(2); }
		opt.rules_us = v == "us";
		return true;
	}
	if (a == "--sched") {
		std::string v; arg_value(i, argc, argv, v);
		if (v != "on" && v != "off") { std::fprintf(stderr, "--sched: on or off\n"); std::exit(2); }
		opt.sched_off = v == "off";
		return true;
	}
	if (a == "--sched-rig") { arg_value(i, argc, argv, opt.sched_rig); return true; }
	if (a == "--dest-tune") {   // picking a station in Chat or Sync: whose radio is tuned to its map entry (dest_iface.hpp)
		arg_value(i, argc, argv, opt.dest_tune);
		if (opt.dest_tune != "all" && opt.dest_tune != "own" && opt.dest_tune != "off") { std::fprintf(stderr, "--dest-tune: all, own or off\n"); std::exit(2); }
		return true;
	}
	if (a == "--sound-sign") {
		std::string v; arg_value(i, argc, argv, v);
		if (v != "on" && v != "off") { std::fprintf(stderr, "--sound-sign: on or off\n"); std::exit(2); }
		opt.sound_sign = v == "on";
		if (opt.sound_sign && !hfsync::signing::capable()) {   // (a settings line from a signing build still starts; the switch decides at each sounding)
			std::fprintf(stderr, "--sound-sign on: ignored: %s\n", hfsync::signing::needs_signing("signing soundings").c_str());
			opt.sound_sign = false;
		}
		return true;
	}
	if (a == "--sched-presence") {
		std::string v; arg_value(i, argc, argv, v);
		const int m = std::atoi(v.c_str());
		if (m < 1 || m > 120) { std::fprintf(stderr, "--sched-presence: 1-120 minutes\n"); std::exit(2); }
		opt.sched_presence = m;
		return true;
	}
#ifndef SIGNUM_NO_NETWORK
	if (g_transports.arg(i, argc, argv)) return true;
#endif
	if (a == "--sync-listen") {
		if (i + 1 < argc && (!std::strcmp(argv[i + 1], "on") || !std::strcmp(argv[i + 1], "off"))) opt.sync_listen = !std::strcmp(argv[++i], "on");
		else opt.sync_listen = true;
		return true;
	}
	return false;
}

bool frontend_modem_only() { return opt.modem_only; }

void frontend_usage(FILE *f)
{
#ifdef SIGNUM_NO_NETWORK
	// the signum-modem package: the GUI and API, with no chat, sync, scheduler, gateways or transports
	std::fprintf(f,
	             "Front ends (web GUI, WebSocket API, command shell on a WebSocket; src/web/README.md):\n"
	             "  --ws [ADDR:]PORT        listen there (default 127.0.0.1:8770; 0.0.0.0 for every interface)\n"
	             "  --no-ws                 no GUI, no WebSocket\n"
	             "  --web-auth USER:PASS    a login for the GUI pages (HTTP Basic); default open\n"
	             "  --ws-auth USER:PASS     a login for the WebSocket API and /shell; default open\n"
	             "  --web-auth-file F, --ws-auth-file F   the same, from the first non-# line of a file\n"
	             "  --gui DIR               the directory served over HTTP (default: www/ beside the binary)\n"
	             "  --state-dir DIR         this station's state folder: station log, calibration state\n"
	             "                          (default $XDG_STATE_HOME/signum, else ~/.local/state/signum; one running Signum per folder)\n"
	             "This is the signum-modem package (--profile=modem): no chat, file sync, scheduler, soundings, gateways or\n"
	             "network transports or beacons. Their options (--chat-*, --sync-*, --sched*, --tcp-*, --agw, --vara-modem, --ardop-modem, --scs-modem, --kiss-modem, --beacon*, ...) are taken\n"
	             "and ignored, so a settings file written for signum-all still starts.\n");
	return;
#endif
	std::fprintf(f,
	             "Front ends (web GUI, WebSocket API, command shell on a WebSocket; src/web/README.md):\n"
	             "  --ws [ADDR:]PORT        listen there (default 127.0.0.1:8770; 0.0.0.0 for every interface)\n"
	             "  --no-ws                 no GUI, no WebSocket\n"
	             "  --web-auth USER:PASS    a login for the GUI pages (HTTP Basic); default open\n"
	             "  --ws-auth USER:PASS     a login for the WebSocket API and /shell; default open\n"
	             "  --web-auth-file F, --ws-auth-file F   the same, from the first non-# line of a file\n"
	             "  --gui DIR               the directory served over HTTP (default: www/ beside the binary)\n"
	             "  --chat-dir DIR          where native chat keeps its per-callsign histories (default:\n"
	             "                          STATE/chat; STATE = --state-dir)\n"
	             "  --chat-listen [on|off]  accept incoming chat calls (default on; the Chat tab toggles it)\n"
	             "  --sync-dir DIR          where file sync keeps its per-peer folders (default ~/signum;\n"
	             "                          with a named --state-dir: STATE/sync; STATE = --state-dir)\n"
	             "  --state-dir DIR         this station's state folder: chat, schedules, chart, positions, station log, node key\n"
	             "                          (default $XDG_STATE_HOME/signum, else ~/.local/state/signum; one running Signum per folder)\n"
	             "  --sync-listen [on|off]  accept incoming sync calls (default on; the Sync tab toggles it)\n"
	             "  --watch \"TRANSPORT KHZ [HH:MM-HH:MM] [DAYS] [mode=MODE] [bw=HZ] [listen|nolisten]\"   say in our node\n"
	             "                          record where the station listens and when (UTC; repeatable, ; between entries;\n"
	             "                          KHZ 0 = none or not known): e.g. \"vara-fm 145050 00:00-24:00 daily\" (docs/md/nodes.md)\n"
	             "  --area NAME|none        this station's area: records stay in their area, other areas are reached\n"
	             "                          through the backbone (docs/md/routing.md \"Areas and the backbone\"; default: the\n"
	             "                          Network tab's, none = the flat mesh)\n"
	             "  --station-kind LIST     how this station is operated, shown on the map: any of fixed, portable, mobile\n"
	             "                          (comma separated; none = not said): --station-kind fixed,portable\n"
	             "  --emergency-power yes|no  backup power is available in an outage (shown on the map; nodes.md); default:\n"
	             "                          the Network tab's\n"
	             "  --backbone [on|off]     this station is a backbone node of its area (an HF hub; needs an area)\n"
	             "  --modem-only [on|off]   only a modem: no soundings, scheduler, chat/sync listening, network, gateways or\n"
	             "                          updates; the GUI shows the modem's tabs only (docs/md/modem-only.md; default off)\n"
	             "  --rules us|none         the scheduler's U.S. amateur rule checks (default us; docs/md/schedule.md)\n"
	             "  --sched on|off          off: start with the scheduler off whatever was saved\n"
	             "  --dest-tune all|own|off picking a station in Chat or Sync tunes the radio to its map entry's frequency\n"
	             "                          through --sched-rig's rigctld: for every modem on a radio (all, the default; an\n"
	             "                          external modem is taken to share that radio), only Signum's own modem (own), or\n"
	             "                          never (off; the modem is still chosen). docs/md/transports.md\n"
	             "  --sched-rig HOST:PORT   the rigctld the scheduler changes frequency through (default: --rig-freq's,\n"
	             "                          else the PTT's rig: or --own-rigctld's)\n"
	             "  --sched-presence MIN    how long the operator's presence confirmation lasts (default 10)\n"
	             "  --sound-sign on|off     sign our soundings (keys go to peers through sync; default off; a build with\n"
	             "                          signing only)\n"
	             "Signatures (docs/md/signing.md; this build: %s):\n"
	             "  --unsigned accept|refuse  with signing on (--encryption signing or more): what to do with a record, alias,\n"
	             "                          bundle, bulletin or rf-ip link that carries no signature: accept it marked unverified\n"
	             "                          (default), or refuse it\n"
	             "Gateway services (docs/md/gateways.md; off by default):\n"
	             "  --gw-spacewx on|off|URL publish NOAA SWPC space weather (solar flux, Kp, A, X-rays, alerts) to @SPACEWX as a\n"
	             "                          bulletin (fetched at most every 15 minutes; URL: a mirror of SWPC's files)\n"
	             "  --gw-mail FILE|off      be a mail gateway: @INTERNET mail out by SMTP, a Maildir's CALL@domain mail in;\n"
	             "                          FILE: the settings (JSON: domain, smtp, allow, maildir, ...)\n"
	             "Software updates over the network (docs/md/updates.md): turned off in every build; --updates and\n"
	             "  --updates-installer are taken and ignored\n",
	             hfsync::signing::tier());
#ifndef SIGNUM_NO_NETWORK
	transport::Station::usage(f);
#endif
}

bool frontend_start(Core &core, std::string &err)
{
	if (!opt.on) return true;
	g_fe = new Frontend;
	if (!g_fe->start(core, err)) {
		g_fe->stop();   // its threads are joined first (a joinable std::thread in the destructor terminates the program)
		delete g_fe;
		g_fe = nullptr;
		err = "[ws] " + err;
		return false;
	}
	return true;
}

void frontend_pump(Core &)
{
	if (g_fe) g_fe->pump();
}

void frontend_stop()
{
	if (!g_fe) return;
	g_fe->stop();
	delete g_fe;
	g_fe = nullptr;
}

}  // namespace signum
