// station.hpp: the station's transports (transport.hpp) as the front end sets them up: the command-line options,
// the key store, the address book, the Hub, and the WebSocket requests (src/web/README.md "transport").
// docs/md/transports.md.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "agw.hpp"
#include "beacon.hpp"
#include "crypto_link.hpp"
#include "kiss_modem.hpp"
#include "relay.hpp"
#include "scs_modem.hpp"
#include "sim.hpp"
#include "tcp.hpp"
#include "transport.hpp"
#include "vara_modem.hpp"
#include "ardop_modem.hpp"
#include "../crypto/keys.hpp"
#include "../util/json_mini.hpp"

#include <array>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace signum::transport {

class Station {
public:
	Hub hub;
	std::function<void(const std::string &)> log;       // one line ("[transport] " is added)
	std::function<void(const std::string &)> changed;   // the status JSON, when it changed (at most once a second)
	std::function<void(const std::string &event, const std::string &json)> event;   // "relay", "relay_client", ... (API events)
	// The modems' front panels (modem_panel.hpp): a whole "modem_panel" message, "layout" when a modem's layout changed,
	// "state" when what it shows did (4 times a second while a link is up or being called, once a second otherwise)
	std::function<void(const std::string &json)> panel_changed;
	// Beacons (beacon.hpp, docs/md/beacons.md): the service, and its events ("heard", "sent", "state") for the API
	beacon::Service beacons;
	std::function<void(const std::string &event, const std::string &json)> beacon_event;
	bool beacon_request(const std::string &type, const jsonm::Value &v, std::string &reply) { return beacons.request(type, v, reply, mono_now()); }
	std::string beacon_console(const std::string &arg) { return beacons.console(arg, mono_now()); }
	void stop() { beacons.stop(); }   // (the heard list's last save)
	// The request's answer (src/web/README.md "modem_panel"): every modem's layout and state, the fields after "type"/"id"
	std::string modem_panel_reply();

	// One command-line argument (and its value): true when it was one of ours. Exits on a bad value.
	bool arg(int &i, int argc, char **argv);
	static void usage(FILE *f);

	// After the core is up. state_dir: where the measurements are kept. "" or why the station cannot start.
	std::string start(Core &core, const std::string &state_dir);
	// Modem-only (docs/md/modem-only.md): before start, forget every network transport (no TCP listener, no
	// Direwolf, no external VARA, ARDOP, SCS or KISS modem, no relay, no bootstrap): nothing is opened, nothing listens.
	void modem_only() { beacons.enabled = false; o_.tcp_listen.clear(); o_.agw.clear(); o_.vara_modem.clear(); o_.ardop_modem.clear(); o_.scs_modem.clear(); o_.kiss_modem.clear(); o_.bootstrap.clear(); o_.pub.clear(); o_.pub_auto = false; o_.lan.clear(); o_.lan_auto = false; o_.relay_offer.clear(); o_.relay_use = "off"; o_.use_modem = "auto"; }
	void pump(double now);

	// A WebSocket request of ours ("transport_..."): true when it was one, `reply` the fields after "type"/"id".
	bool request(const std::string &type, const jsonm::Value &v, std::string &reply);
	std::string status_json() const;

private:
	struct Opts {
		std::vector<std::string> tcp_listen, agw, vara_modem, ardop_modem, scs_modem, kiss_modem, bootstrap;
		std::string trust = "stored", book, key_dir;
		bool sign = true;
		std::vector<std::string> pub;            // --tcp-public HOST:PORT (as given)
		bool pub_auto = true;                    // --tcp-public auto (default) / none: the global IPv6 addresses we listen on
		std::vector<std::string> lan;            // --tcp-lan HOST:PORT (as given): LAN addresses our record says (reach "l")
		bool lan_auto = true;                    // --tcp-lan auto (default) / none: the private addresses our lan/internet listeners answer at
		int tcp_port = TcpAdapter::kDefaultPort; // --tcp-port: the designated port (a listener given without one)
		std::string relay_offer, relay_use = "auto";
		bool modem_ack = false;                  // --modem-encryption-ack NOT-AMATEUR: an external modem's encryption (wrol-xara) may be on
		std::string use_modem = "auto";          // --use-modem (Hub::use_modem)
	} o_;
	bool modem_ack_rt_ = false;                  // given through the API this run (transport_modem_crypto "ack":"NOT-AMATEUR")
	bool modem_acked() const { return o_.modem_ack || modem_ack_rt_; }
	std::unique_ptr<RelayServer> relay_;
	std::vector<std::string> pub_now_;           // what our record says we are reachable at (configured + found)
	std::vector<std::string> lan_now_;           // the LAN addresses it says (configured + found)
	double pub_t_ = -1e9;
	bool tk_said_ = false;                       // our record carries our transport key
	void refresh_reach(double now);
	std::vector<Address> learnt(const std::string &peer) const;
	Core *core_ = nullptr;
	std::unique_ptr<sc::KeyStore> own_ks_;
	sc::KeyStore *ks_ = nullptr;
	TcpAdapter *tcp_ = nullptr;
	SimAdapter *sim_ = nullptr;                  // training mode: the simulated transports over TCP (sim.hpp)
	std::string last_status_;
	double last_t_ = 0;
	// the panels: per adapter, the link the readouts count (its samples, for the char/min over the last minute)
	struct Meter {
		const Link *l = nullptr;
		std::deque<std::array<double, 3>> s;   // (t, chars in, chars out)
		int64_t rx = -1, out = -1;
		double t_in = 0, t_out = 0;            // when chars in / out last grew (the In and Out lamps)
	};
	std::vector<Meter> meters_;
	std::string panel_layout_, panel_state_;
	double panel_t_ = 0;
	std::vector<ModemPanel> panels(double now);
	void panel_pump(double now);
	void payload_lamps(ModemPanel &p, const Adapter &a, const Link *l) const;   // Signum's payload encryption on a modem (station_panel.cpp)
	static std::string panels_json(const std::vector<ModemPanel> &v, bool layout, bool state, const std::string &active, const std::string &forced);
	std::string forced_json() const;
	void say(const std::string &l) { if (log) log(l); }
};

}  // namespace signum::transport
