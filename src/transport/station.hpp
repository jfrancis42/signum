// station.hpp: the station's transports (transport.hpp) as the front end sets them up: the command-line options,
// the key store, the address book, the Hub, and the WebSocket requests (src/web/README.md "transport").
// docs/md/transports.md.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "agw.hpp"
#include "tcp.hpp"
#include "transport.hpp"
#include "vara_modem.hpp"
#include "../crypto/keys.hpp"
#include "../util/json_mini.hpp"

#include <cstdio>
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

	// One command-line argument (and its value): true when it was one of ours. Exits on a bad value.
	bool arg(int &i, int argc, char **argv);
	static void usage(FILE *f);

	// After the core is up. state_dir: where the measurements are kept. "" or why the station cannot start.
	std::string start(Core &core, const std::string &state_dir);
	void pump(double now);

	// A WebSocket request of ours ("transport_..."): true when it was one, `reply` the fields after "type"/"id".
	bool request(const std::string &type, const jsonm::Value &v, std::string &reply);
	std::string status_json() const;

private:
	struct Opts {
		std::vector<std::string> tcp_listen, agw, vara_modem, bootstrap;
		std::string trust = "stored", book, key_dir;
		bool sign = true;
	} o_;
	Core *core_ = nullptr;
	std::unique_ptr<sc::KeyStore> own_ks_;
	sc::KeyStore *ks_ = nullptr;
	TcpAdapter *tcp_ = nullptr;
	std::string last_status_;
	double last_t_ = 0;
	void say(const std::string &l) { if (log) log(l); }
};

}  // namespace signum::transport
