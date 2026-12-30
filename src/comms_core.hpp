// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// comms_core.hpp: signum::Core (src/tnc_core.hpp) for the signum-comms package (./configure --profile=comms,
// docs/md/install.md "Three packages"): the station without its HF modems. It has a call sign, a position, a log, the
// settings file and the program's event outputs, and nothing else: no modem, no sound card, no PTT, no command
// interpreter, no radio link. Every question the front ends and the network ask the core about the radio link
// (state, quiet, rig frequency, soundings, ALE, tune) gets the answer of a station that has none. The network
// (chat, file sync, bundles, mail, forms, the scheduler) reaches its neighbours through the transports that need
// no modem of ours (src/transport/): internet TCP, AX.25 through Dire Wolf, an external VARA modem.
//
// service() runs once a second on the main loop's thread (src/comms_main.cpp), as CoreImpl::position_service does for
// the full program.
#pragma once

#include <cctype>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "tnc_core.hpp"
#include "cpu_health.hpp"
#include "crypto/keydesk.hpp"
#include "crypto/legal.hpp"
#include "crypto/payload_channel.hpp"
#include "sync/signing.hpp"
#include "util/json_mini.hpp"
#include "util/position_service.hpp"

namespace signum {

class CommsCore : public Core {
public:
	explicit CommsCore(const std::string &version) : version_(version)
	{
		desk_.mycall = [this]() { return mycall_; };
		desk_.log = [this](const std::string &s) { log("[crypto] " + s + "\n"); };
		desk_.policy = []() { crypto::KeyDesk::Policy p; p.level = hfsync::signing::level(); return p; };
	}
	// The key store (src/crypto/keys.hpp): this package's own, shared with the TCP transports (key_store()). Its
	// directory (--key-dir, else the default), read and locked (when it exists) at start.
	void keys_start(const std::string &dir)
	{
		keys_.set_dir(dir);
		const std::string le = keys_.load();
		if (!le.empty()) log("[crypto] " + le + "\n");
		const std::string lk = keys_.lock(false);
		if (!lk.empty()) log("[crypto] " + lk + ". Keys cannot be changed in this run.\n");
	}
	crypto::KeyDesk &desk() { return desk_; }
	std::string keys_auto() { return keys_.auto_key(); }   // (--encryption on/verify at start: the key pair made if none)
	// The switch's settings for links over the external modems (docs/md/encryption.md "Over every modem"): --encryption on
	// = Signum's payload encryption (or the modem's own, wrol-xara), verify = its identity check. ack: NOT-AMATEUR given.
	crypto::PayloadPolicy payload_opts;
	bool payload_ack = false;
	bool payload_policy(crypto::PayloadPolicy &p) const override
	{
		const std::string l = hfsync::signing::level();
		if (!hfsync::signing::can_encrypt() || (l != "on" && l != "verify")) return false;
		p = payload_opts;
		p.need = l == "on" ? crypto::PayloadPolicy::ENCRYPT : crypto::PayloadPolicy::VERIFY;
		p.ks = const_cast<crypto::KeyStore *>(&keys_);
		p.changed = [this]() { if (on_crypto_) on_crypto_(); };   // (a key stored: the GUI's Known stations refresh)
		return true;
	}

	// ---- the program's side ----
	CpuHealth &health() { return health_; }
	PositionService &position() { return pos_; }
	double mono_s = 0;                                     // the program's monotonic clock (s), for the GPS fix's age
	std::function<void(const std::string &)> log_out;      // to stdout (the program)
	std::function<void(const std::string &, const std::vector<std::string> &)> notify_fn;   // --on-event and --mqtt
	std::function<std::string()> startup_json_fn;
	std::function<std::string(const std::string &, const std::string &)> startup_set_fn;
	void set_mycall(const std::string &c) { mycall_ = upper(c); }
	// every second, on the loop's thread: our position (the node record and the stations list read it)
	void service()
	{
		const PositionService::Now n = pos_.now(mono_s);
		if (!n.have || !n.sends) {
			if (!pos_sent_.empty()) { pos_sent_.clear(); notify("position", {"", "", pos::prec_name(pos_.prec), n.source}); }
			return;
		}
		const pos::Sent s = pos_.sent(n);
		const std::string key = std::string(pos::prec_name(s.prec)) + " " + s.grid + s.lat_s + "," + s.lon_s;
		if (key == pos_sent_) return;
		pos_sent_ = key;
		char a[32], b[32];
		std::snprintf(a, sizeof a, "%.5f", n.lat); std::snprintf(b, sizeof b, "%.5f", n.lon);
		log(std::string("[position] ") + n.source + " " + a + "," + b + ": the node record carries " +
		    (s.any() ? (pos::is_ll(s.prec) ? s.lat_s + "," + s.lon_s : s.grid) + " (" + pos::prec_name(s.prec) + ")" : std::string("no position (precision none)")) + "\n");
		if (!s.any()) notify("position", {"", "", "none", n.source});
		else {
			std::snprintf(a, sizeof a, "%.5f", s.lat); std::snprintf(b, sizeof b, "%.5f", s.lon);
			notify("position", {a, b, pos::prec_name(s.prec), n.source});
		}
	}
	// a gpsd change from the GUI/API (position_set gps): taken by the main loop, which owns the reader
	bool take_gps_request(std::string &spec) { std::lock_guard<std::mutex> l(gps_req_m_); if (gps_req_.empty()) return false; spec.swap(gps_req_); gps_req_.clear(); return true; }

	// ---- Core: what a station without a modem has ----
	std::string version() const override { return "Signum " + version_; }
	std::string mycall() const override { return mycall_; }
	const std::string &panel_json() const override { return panel_; }       // (no front panel: empty)
	void on_panel(std::function<void(const std::string &)>) override {}
	int attach(const std::string &) override { return 0; }                   // no command interpreter: refused
	void detach(int) override {}
	void input(int, const uint8_t *, size_t) override {}
	std::string take_output(int) override { return std::string(); }
	bool host_mode(int) const override { return false; }
	std::string command(const std::string &) override { return "*** this is the signum-comms package: it has no modem and no command interpreter\r\n"; }
	void connect(const std::string &) override {}
	void disconnect() override {}
	void abort() override {}
	void send(const std::string &) override {}
	void on_rx(std::function<void(const std::string &)>) override {}        // (no radio link: nothing is ever received on it)
	void on_link(std::function<void(bool, const std::string &)>) override {}
	void on_log(std::function<void(const std::string &)> f) override { on_log_ = std::move(f); }
	void on_monitor(std::function<void(const std::string &, const std::string &)>) override {}
	void on_audio(std::function<void(const int16_t *, const int16_t *, size_t)>) override {}
	void log(const std::string &line) override
	{
		if (log_out) log_out(line);
		if (on_log_) on_log_(line);
	}
	// the settings the Configure tab shows: the station's call sign (the only station setting this build has)
	std::string settings_json() const override { return "{\"mycall\":" + jsonm::quote(mycall_) + "}"; }
	std::string set(const std::string &key, const std::string &v) override
	{
		if (key != "mycall") return "*** ERROR: " + key + " is not a setting of the signum-comms package\r\n";
		const std::string c = upper(v);
		if (c.empty() || c.size() > 9) return "*** ERROR: a call sign of up to 9 characters\r\n";
		for (char ch : c) if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '-' && ch != '/') return "*** ERROR: a call sign (letters, digits, - and /)\r\n";
		mycall_ = c;
		return "*** MYCALL " + c + "\r\n";
	}
	std::string startup_json() const override { return startup_json_fn ? startup_json_fn() : Core::startup_json(); }
	std::string startup_set(const std::string &k, const std::string &v) override { return startup_set_fn ? startup_set_fn(k, v) : Core::startup_set(k, v); }
	// the scheduler's hooks keep the base class's answers (no tune, sounding, ALE or CW ID here); rig_hz() is 0 and
	// quiet() is true. The rest of what a front end asks:
	void notify(const std::string &e, const std::vector<std::string> &a) override { if (notify_fn) notify_fn(e, a); }
	void set_sched_cmd(std::function<std::string(const std::string &)>) override {}
	std::string position_json() const override { return pos_.json(mono_s); }
	// ---- keys, the switch, rosters and the readiness check (docs/md/encryption-keys.md "Before the bad day"); no
	// encryption on the air here (the modem's), so the switch is off or signing. The GUI's cards: a build with encryption.
	bool crypto_built() const override { return hfsync::signing::can_encrypt(); }
	crypto::KeyStore *key_store() override { return &keys_; }
	void on_crypto(std::function<void()> f) override { on_crypto_ = std::move(f); }
	std::string crypto_status() const override
	{
		namespace sg = hfsync::signing;
		auto q = [](const std::string &s) { return jsonm::quote(s); };
		return "{\"available\":true,\"air\":false,\"level\":" + q(sg::level()) + ",\"levels\":" + q(sg::levels()) + ",\"signing\":" + (sg::built() ? "true" : "false") +
		       ",\"level_text\":" + q(sg::level_text()) + ",\"openssl\":" + q(sg::openssl_version()) + ",\"on\":false,\"protection\":\"off\",\"ack\":" + q(crypto::kAck) +
		       ",\"pq_available\":" + (sg::pqc_built() && sg::pqc_works() ? "true" : "false") + desk_.keys_json() + desk_.extra_json() + ",\"link\":{\"state\":\"idle\"}}";
	}
	std::string crypto_request(const std::string &j) override
	{
		namespace sg = hfsync::signing;
		jsonm::Value v;
		if (!jsonm::parse(j, v) || v.kind != jsonm::Value::OBJ) return "\"ok\":false,\"text\":\"not a JSON object\"";
		const std::string op = v.str("op");
		std::string r;
		if (op == "status" || op.empty()) r = "\"ok\":true,\"text\":\"\",\"crypto\":" + crypto_status();
		else if (op == "set" && v.has("protection")) {
			const std::string m = v.str("protection");
			std::string e = sg::level_refusal(m);
			if (e.empty() && m == "on" && !payload_ack)
				e = std::string("encryption on needs the NOT-AMATEUR acknowledgement (start with --encryption-ack ") + crypto::kAck + ", or encryption-ack = " + crypto::kAck +
				    " in the settings file). ENCRYPTION IS ILLEGAL ON THE AMATEUR RADIO BANDS";
			if (e.empty()) {
				sg::set_level(m); log("[crypto] " + sg::level_text() + "\n");
				if (m == "on" || m == "verify") { const std::string k = keys_.auto_key(); if (!k.empty()) log("[crypto] " + k + "\n"); }
			}
			r = "\"ok\":" + std::string(e.empty() ? "true" : "false") + ",\"text\":" + jsonm::quote(e.empty() ? sg::level_text() : e);
		} else if (!desk_.request(v, true, r)) r = "\"ok\":false,\"text\":" + jsonm::quote("unknown op: " + op);
		if (on_crypto_) on_crypto_();
		return r;
	}
	std::string position_set(const std::string &key, const std::string &value) override
	{
		if (key == "precision") {
			pos::Prec p;
			if (!pos::parse_prec(value, p)) return "precision: none, grid4, grid6, ll2, ll3, ll4 or ll5 (exact)";
			pos_.prec = p;
		} else if (key == "fixed") {
			if (value.empty() || value == "none") pos_.clear_fixed();
			else if (!pos_.set_fixed(value)) return "position: LAT,LON in decimal degrees (south and west negative) or a Maidenhead locator";
		} else if (key == "units") {
		// the GPS readouts' units (docs/md/position.md): imperial (mph, ft) or metric (km/h, m)
		if (!pos_.set_units(value)) return "units: imperial (mph, ft) or metric (km/h, m)";
	} else if (key == "from_gps") {
			// fix 322: gpsd's fix as this station's position (default off)
			if (value != "on" && value != "off") return "from_gps: on or off";
			if (!pos_.set_from_gps(value == "on")) return "the GPS position is locked off (--no-gps-position on the command line): only a restart of Signum without that option allows a GPS";
	} else if (key == "gps") {
			std::string v = value.empty() ? "off" : value;
			if (v == "on") v = "127.0.0.1:2947";
			if (pos_.gps_locked() && v != "off")
				return "the GPS position is locked off (--no-gps-position on the command line): only a restart of Signum without that option allows a GPS";
			if (v != "off") {
				const size_t c = v.rfind(':');
				if (c == std::string::npos || c == 0 || c + 1 >= v.size()) return "gpsd: HOST:PORT (a name, an address or [IPv6]), or off";
				char *e = nullptr;
				const long p = std::strtol(v.c_str() + c + 1, &e, 10);
				if (*e || p <= 0 || p > 65535) return "gpsd: the port must be 1-65535";
			}
			std::lock_guard<std::mutex> l(gps_req_m_);
			gps_req_ = v;
			return "";
		} else return "unknown position setting " + key;
		service();
		return "";
	}

private:
	static std::string upper(std::string s) { for (char &c : s) c = char(std::toupper(static_cast<unsigned char>(c))); return s; }
	std::string version_, mycall_ = "N0CALL", panel_;
	CpuHealth health_;
	PositionService pos_;
	std::string pos_sent_;
	std::function<void(const std::string &)> on_log_;
	std::mutex gps_req_m_;
	std::string gps_req_;
	crypto::KeyStore keys_;
	crypto::KeyDesk desk_{keys_};
	std::function<void()> on_crypto_;
};

}  // namespace signum
