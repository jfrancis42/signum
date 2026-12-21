// station.cpp: the station's transports, set up by the front end (station.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "station.hpp"
#include "knobs.hpp"
#include "own_vara.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace signum::transport {

static bool value(int &i, int argc, char **argv, std::string &v)
{
	if (i + 1 >= argc) { std::fprintf(stderr, "%s: needs a value\n", argv[i]); std::exit(2); }
	v = argv[++i];
	return true;
}

bool Station::arg(int &i, int argc, char **argv)
{
	const std::string a = argv[i];
	std::string v;
	if (a == "--tcp-listen") {
		value(i, argc, argv, v);
		TcpAdapter::Listener l;
		std::string err;
		if (!TcpAdapter::parse_listen(v, l, err)) { std::fprintf(stderr, "%s\n", err.c_str()); std::exit(2); }
		o_.tcp_listen.push_back(v);
		return true;
	}
	if (a == "--tcp-trust") {
		value(i, argc, argv, v);
		if (v != "stored" && v != "verified") { std::fprintf(stderr, "--tcp-trust: stored or verified (first contact only by --tcp-bootstrap CALL)\n"); std::exit(2); }
		o_.trust = v;
		return true;
	}
	if (a == "--tcp-sign") {
		value(i, argc, argv, v);
		if (v != "on" && v != "off") { std::fprintf(stderr, "--tcp-sign: on or off\n"); std::exit(2); }
		o_.sign = v == "on";
		return true;
	}
	if (a == "--tcp-bootstrap") { value(i, argc, argv, v); if (!sc::valid_call(v)) { std::fprintf(stderr, "--tcp-bootstrap: a call sign\n"); std::exit(2); } o_.bootstrap.push_back(upper(v)); return true; }
	if (a == "--agw") {
		value(i, argc, argv, v);
		AgwAdapter t;
		const std::string e = AgwAdapter::parse(v, t);
		if (!e.empty()) { std::fprintf(stderr, "%s\n", e.c_str()); std::exit(2); }
		o_.agw.push_back(v);
		return true;
	}
	if (a == "--vara-modem") {   // Signum as the CLIENT of an external VARA modem (--vara is the opposite: Signum's own server)
		value(i, argc, argv, v);
		VaraModemAdapter t;
		const std::string e = VaraModemAdapter::parse(v, t);
		if (!e.empty()) { std::fprintf(stderr, "%s\n", e.c_str()); std::exit(2); }
		o_.vara_modem.push_back(v);
		return true;
	}
	if (a == "--address-book") { value(i, argc, argv, o_.book); return true; }
#if !(defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO))
	if (a == "--key-dir") { value(i, argc, argv, o_.key_dir); return true; }   // (an encryption build: the core's option)
#endif
	return false;
}

void Station::usage(FILE *f)
{
	std::fprintf(f,
	             "Transports for sync besides Signum's radio link (docs/md/transports.md; the station picks one, never the user):\n"
	             "  --address-book FILE     which transports reach which station (default $XDG_CONFIG_HOME/signum/address-book):\n"
	             "                          lines CALL internet HOST:PORT | CALL rf-ip HOST:PORT | CALL ax25 CALL-SSID[@HOST:PORT]\n                          | CALL vara-fm|vara-hf [CALL][@HOST:PORT]\n"
	             "  --tcp-listen MODE:[ADDR:]PORT  accept TCP links: MODE internet (encrypted) or rf-ip (an amateur IP mesh:\n"
	             "                          verify, data in clear); repeatable. Calling out needs no listener\n"
	             "  --tcp-trust stored|verified  a TCP link needs the far station's key stored here (default), or stored and verified\n"
	             "  --tcp-bootstrap CALL    allow first contact with CALL over TCP for 30 minutes (its key is then stored)\n"
	             "  --tcp-sign on|off       rf-ip: a tag on every record (default on)\n"
	             "  --agw [HOST:]PORT[,call=CALL-SSID][,modem=1200|9600][,channel=N][,paclen=N][,window=N]\n"
	             "                          AX.25 packet through Dire Wolf's AGW port (default 127.0.0.1:8000); repeatable\n"
	             "  --vara-modem [HOST:]PORT[,modem=fm|hf][,bw=500|2300|2750][,call=CALL][,window=N]\n"
	             "                          drive an external VARA FM / VARA HF modem (its command port, data port = PORT+1; default\n"
	             "                          127.0.0.1:8300, modem=hf, bw=2300); repeatable. NOT --vara, which is Signum's own server\n"
	             "                          for Pat and Winlink Express; address-book kinds vara-fm, vara-hf\n"
#if !(defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO))
	             "  --key-dir DIR           the station key and known stations (default ~/.config/signum/keys)\n"
#endif
	);
}

std::string Station::start(Core &core, const std::string &state_dir)
{
	core_ = &core;
	ks_ = core.key_store();
	if (!ks_) {   // a build without encryption: the TCP transports keep their own (the same directory and files)
		own_ks_.reset(new sc::KeyStore);
		own_ks_->set_dir(o_.key_dir);
		const std::string le = own_ks_->load();
		if (!le.empty()) say("key store: " + le);
		ks_ = own_ks_.get();
		if (!o_.tcp_listen.empty() || !o_.bootstrap.empty()) {
			const std::string lk = ks_->lock(true);
			if (!lk.empty()) say(lk);
		}
	}
	for (const std::string &s : o_.vara_modem) {   // (before anything is opened: a refusal leaves nothing half started)
		VaraModemAdapter t;
		VaraModemAdapter::parse(s, t);
		const std::string e = t.own_server_clash(own_vara_port, own_vara_bind);
		if (!e.empty()) return e;
	}
	auto tcp = std::make_unique<TcpAdapter>();
	tcp_ = tcp.get();
	tcp->mycall = [this]() { return core_->mycall(); };
	tcp->log = [this](const std::string &l) { say(l); };
	tcp->trust.ks = ks_;
	tcp->trust.need_verified = o_.trust == "verified";
	tcp->trust.log = tcp->log;
	tcp->sign = o_.sign;
	for (const std::string &b : o_.bootstrap) tcp->trust.bootstrap[base_call(b)] = mono_now() + 1800;
	for (const std::string &s : o_.tcp_listen) { TcpAdapter::Listener l; std::string e; TcpAdapter::parse_listen(s, l, e); tcp->listeners.push_back(l); }
	const std::string le = tcp->open_listeners();
	if (!le.empty()) return le;
	hub.adapters.push_back(std::move(tcp));
	for (const std::string &s : o_.agw) {
		auto a = std::make_unique<AgwAdapter>();
		AgwAdapter::parse(s, *a);
		a->mycall = [this]() { return core_->mycall(); };
		a->log = [this](const std::string &l) { say(l); };
		a->book = &hub.book;
		hub.adapters.push_back(std::move(a));
	}
	for (const std::string &s : o_.vara_modem) {
		auto a = std::make_unique<VaraModemAdapter>();
		VaraModemAdapter::parse(s, *a);
		a->mycall = [this]() { return core_->mycall(); };
		a->log = [this](const std::string &l) { say(l); };
		a->book = &hub.book;
		hub.adapters.push_back(std::move(a));
	}
	if (o_.book.empty()) {
		const char *x = SIGNUM_KNOB("XDG_CONFIG_HOME"), *h = SIGNUM_KNOB("HOME");
		o_.book = x && *x ? std::string(x) + "/signum/address-book" : std::string(h ? h : ".") + "/.config/signum/address-book";
	}
	hub.book.path = o_.book;
	const std::string be = hub.book.load();
	if (!be.empty()) say("address book: " + be);
	if (!hub.book.entries.empty()) say("address book " + hub.book.path + ": " + std::to_string(hub.book.entries.size()) + " way(s) to other stations");
	hub.stats_path = state_dir.empty() ? "" : state_dir + "/transport-stats";
	hub.load_stats();
	return "";
}

void Station::pump(double)
{
	// one clock for everything under the transports: mono_now(), as the links and adapters stamp their own times
	// (the caller's clock may start at zero with the program: mixing the two kept an AX.25 link "still ending" for ever)
	const double now = mono_now();
	hub.pump(now);
	if (changed && now - last_t_ >= 1.0) {
		last_t_ = now;
		const std::string s = status_json();
		if (s != last_status_) { last_status_ = s; changed(s); }
	}
}

std::string Station::status_json() const { return hub.status_json(); }

bool Station::request(const std::string &type, const jsonm::Value &v, std::string &reply)
{
	auto ok = [&](const std::string &text, const std::string &more = "") { reply = "\"ok\":true,\"text\":" + jsonm::quote(text) + more; };
	auto bad = [&](const std::string &text) { reply = "\"ok\":false,\"text\":" + jsonm::quote(text); };
	if (type == "transport_state") { ok("", ",\"transport\":" + status_json()); return true; }
	if (type == "transport_reload") {
		const std::string e = hub.book.load();
		ok("address book " + hub.book.path + ": " + std::to_string(hub.book.entries.size()) + " entries" + (e.empty() ? "" : "; " + e), ",\"transport\":" + status_json());
		return true;
	}
	if (type == "transport_bootstrap") {
		const std::string call = upper(v.str("call"));
		if (!sc::valid_call(call) || !tcp_) { bad("give a call sign"); return true; }
		const double mins = v.num("minutes", 30);
		tcp_->trust.bootstrap[base_call(call)] = mono_now() + 60 * std::max(1.0, std::min(mins, 1440.0));
		ok("first contact with " + base_call(call) + " over TCP allowed for " + num(mins, 0) + " minutes (its key is stored, not verified, on the first link)");
		say("bootstrap for " + base_call(call) + " started by hand (" + num(mins, 0) + " min)");
		return true;
	}
	if (type == "transport_key") {
		if (!ks_) { bad("no key store"); return true; }
		if (tcp_) { const std::string e = tcp_->ensure_key(); if (!e.empty()) { bad(e); return true; } }
		ok(sc::fingerprint(ks_->me().pub), ",\"fingerprint\":" + jsonm::quote(sc::fingerprint(ks_->me().pub)) + ",\"block\":" + jsonm::quote(ks_->public_block(core_ ? core_->mycall() : "")));
		return true;
	}
	if (type == "transport_import") {
		if (!ks_) { bad("no key store"); return true; }
		std::string err;
		const auto bl = sc::parse_blocks(v.str("text"), &err);
		int n = 0;
		std::string msg;
		for (const auto &b : bl) {
			if (b.kind != "PUBLIC KEY") continue;
			const std::string call = upper(b.name.empty() ? v.str("call") : b.name);
			if (!sc::valid_call(call)) { msg += "a key block with no call sign; "; continue; }
			const sc::Peer *p = ks_->peer(call);
			if (p && p->pub != b.key) { msg += call + ": a different key is stored (" + sc::fingerprint(p->pub) + "): not replaced; "; continue; }
			if (p) { msg += call + ": already stored; "; continue; }
			const std::string e = ks_->add_peer(call, b.key, false);
			if (!e.empty()) { msg += call + ": " + e + "; "; continue; }
			msg += call + ": stored (" + sc::fingerprint(b.key) + "), not verified; ";
			n++;
		}
		if (bl.empty()) { bad(err.empty() ? "no key block found" : err); return true; }
		ok(msg, ",\"stored\":" + std::to_string(n));
		return true;
	}
	if (type == "transport_verify") {
		if (!ks_) { bad("no key store"); return true; }
		const std::string call = upper(v.str("call"));
		const sc::Peer *p = ks_->peer(call);
		if (!p) { bad("no key stored for " + call); return true; }
		std::string want, have = sc::fingerprint(p->pub);
		for (char c : v.str("fingerprint")) if (!std::isspace((unsigned char)c)) want += char(std::toupper((unsigned char)c));
		std::string hv;
		for (char c : have) if (c != ' ') hv += c;
		if (want.size() < 8 || hv.compare(0, want.size(), want) != 0) { bad("the fingerprint does not match the key stored for " + call + " (" + have + ")"); return true; }
		const sc::Key32 k = p->pub;
		const std::string e = ks_->verify_peer(call, true, &k);
		if (!e.empty()) { bad(e); return true; }
		ok(call + ": key " + have + " marked verified");
		return true;
	}
	return false;
}

}  // namespace signum::transport
