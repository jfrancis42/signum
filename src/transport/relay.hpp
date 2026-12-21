// relay.hpp: a relay, for stations behind NAT (docs/md/transports.md "Getting through NAT: relays"). A station with
// a public address offers one (--relay-offer); a station that cannot be called directly keeps one connection out to
// it (every NAT allows that) and is called through it. Ideas from Tailscale's DERP and from TURN (RFC 8656); nothing
// copied.
//
// THE RULE: the relay is a pipe, never trusted. Each station's own Noise session (tcp.hpp) runs end to end THROUGH
// it: the relay sees ciphertext only, and cannot read, change or impersonate either side, because each end checks
// the other's key against the one stored for its call sign, as on a direct link. What the relay does check is who
// uses it, so that it is not an open proxy for the internet: every connection to it is a Noise session of its own
// (the "relay control channel", preamble flag bit 2), in which the client proves the key stored at the relay for its
// call, or the key ("tk") its valid node record carries; the client checks the relay's key the same way.
//
// The control channel's messages (lines, inside the encrypted channel):
//   client -> relay  REG            register: reachable through this relay while the connection lasts
//                    CALL TARGET    connect me to TARGET (registered here)
//                    ACC ID         (the target, on a new connection) I take call ID
//                    BUSY ID        (the target, on its registration) I do not take call ID
//   relay -> client  OK             registered
//                    IN ID CALLER   (on the registration) CALLER asks for you: dial in with ACC ID
//   then 'S' (tcp.hpp) on the caller's and the target's connections, and the relay passes bytes between them.
//   A refusal is the channel's 'E' with the reason.
//
// Limits: registered clients, spliced pairs and handshakes at a time, a daily byte quota per call (both ends of a
// pair count), 25 s for a target to answer. It logs call signs, times and byte counts, nothing else.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "tcp.hpp"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace signum::transport {

class RelayServer {
public:
	struct Opts {
		std::string spec;                        // as given
		std::string host, port;                  // where to listen ("" host: every address)
		std::string advert;                      // what the node record says (HOST:PORT)
		int clients = 64, pairs = 32;
		double quota_mb = 2000;                  // per call per UTC day
	};
	Opts o;
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	std::function<void(const std::string &event, const std::string &json)> event;
	TrustCfg *trust = nullptr;                   // the adapter's relay_trust

	~RelayServer();
	// --relay-offer [ADDR:]PORT[,public=HOST:PORT][,clients=N][,pairs=N][,quota=MB]
	static bool parse(const std::string &spec, Opts &o, std::string &err);
	std::string open();                          // "" or why not
	void pump(double now);
	std::string status_json() const;
	bool is_open() const { return fd_ >= 0; }

private:
	struct Conn {
		enum St { HS, CMD, REG, WAIT, PIPE, DEAD };
		int fd = -1;
		std::string from;                        // address:port
		std::unique_ptr<SecureChannel> ch;
		St st = HS;
		std::string call;                        // authenticated
		std::string line;                        // control input not yet a whole line
		std::string out;                         // PIPE: raw bytes for this socket
		std::weak_ptr<Conn> other;
		double t0 = 0;
		bool rd_eof = false, wr_shut = false;
		int64_t bytes = 0;                       // PIPE: received from this side
		std::string id;                          // WAIT: the call id
	};
	struct Pending {
		std::weak_ptr<Conn> caller;
		std::string target;                      // as registered
		double t = 0;
	};
	int fd_ = -1;
	std::vector<std::shared_ptr<Conn>> conns_;
	std::map<std::string, std::weak_ptr<Conn>> reg_;   // base call -> its registration
	std::map<std::string, Pending> pend_;
	std::map<std::string, std::pair<int64_t, int64_t>> used_;   // base call -> (UTC day, bytes)
	int64_t spliced_ = 0, refused_ = 0, total_bytes_ = 0;
	std::string last_refusal_;

	void accept_new(double now);
	void io(const std::shared_ptr<Conn> &c, double now);
	void command(const std::shared_ptr<Conn> &c, const std::string &line, double now);
	void refuse(const std::shared_ptr<Conn> &c, const std::string &why);
	void kill(const std::shared_ptr<Conn> &c, const std::string &why);
	void splice(const std::shared_ptr<Conn> &a, const std::shared_ptr<Conn> &b);
	bool over_quota(const std::string &call) const;
	void count(const std::string &call, int64_t n);
	int pairs() const;
	void say(const std::string &l) const { if (log) log("relay: " + l); }
};

}  // namespace signum::transport
