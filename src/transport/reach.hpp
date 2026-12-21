// reach.hpp: how a station is reached over the internet, as its node record says (docs/md/transports.md "Getting
// through NAT", docs/md/nodes.md field "r"). Shared by the transports (which know this station's addresses, its
// relay and its transport key) and the node records (which carry them through the mesh and bring back everyone
// else's). The two run on different threads: the store below is locked.
//
//   tk     the station's transport key (X25519, base64): what its internet handshake presents. A relay admits a
//          station whose key is this one, in a valid record (or stored by hand); a caller still needs the key stored
//          (the internet rule: records never make a key trusted for data)
//   a      addresses it can be called at directly (HOST:PORT, [V6]:PORT): configured public ones and the global IPv6
//          addresses it listens on; never a private one unless the operator gave it
//   ro     this station is a relay, at this address (it also holds the label @RELAY)
//   via    the relays it is registered with (calls): call it through one of them
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace signum::transport {

struct NodeReach {
	std::string tk;                          // base64 X25519 key ("" = none said)
	std::vector<std::string> a;              // direct addresses
	std::string ro;                          // relay offered here ("" = not a relay)
	std::vector<std::string> via;            // relays it is registered with
	bool empty() const { return tk.empty() && a.empty() && ro.empty() && via.empty(); }
	bool operator==(const NodeReach &o) const { return tk == o.tk && a == o.a && ro == o.ro && via == o.via; }
	bool operator!=(const NodeReach &o) const { return !(*this == o); }
};

// An address another station may be told to connect to: HOST:PORT or [V6]:PORT, printable, short.
inline bool reach_addr_ok(const std::string &s)
{
	if (s.size() < 3 || s.size() > 80) return false;
	const size_t c = s.rfind(':');
	if (c == std::string::npos || c == 0 || c + 1 >= s.size() || s.size() - c - 1 > 5) return false;
	for (size_t i = c + 1; i < s.size(); i++) if (s[i] < '0' || s[i] > '9') return false;
	for (char ch : s) if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == ':' || ch == '[' || ch == ']')) return false;
	return true;
}

class Reach {
public:
	NodeReach own() const { std::lock_guard<std::mutex> g(m_); return own_; }
	// true when it changed
	bool set_own(const NodeReach &r) { std::lock_guard<std::mutex> g(m_); if (r == own_) return false; own_ = r; gen_++; return true; }
	unsigned own_gen() const { std::lock_guard<std::mutex> g(m_); return gen_; }
	// every other station's, from its valid record (base call -> what it says)
	void set_peers(std::map<std::string, NodeReach> p) { std::lock_guard<std::mutex> g(m_); peers_ = std::move(p); }
	bool peer(const std::string &base, NodeReach &out) const
	{
		std::lock_guard<std::mutex> g(m_);
		auto it = peers_.find(base);
		if (it == peers_.end()) return false;
		out = it->second;
		return true;
	}
	std::map<std::string, NodeReach> peers() const { std::lock_guard<std::mutex> g(m_); return peers_; }

private:
	mutable std::mutex m_;
	NodeReach own_;
	unsigned gen_ = 0;
	std::map<std::string, NodeReach> peers_;
};

}  // namespace signum::transport
