// reach.hpp: how a station is reached over the internet, as its node record says (docs/md/transports.md "Getting
// through NAT", docs/md/nodes.md field "r"). Shared by the transports (which know this station's addresses, its
// relay and its transport key) and the node records (which carry them through the mesh and bring back everyone
// else's). The two run on different threads: the store below is locked.
//
//   tk     the station's transport key (X25519, base64): what its internet handshake presents. A relay admits a
//          station whose key is this one, in a valid record (or stored by hand); a caller still needs the key stored
//          (the internet rule: records never make a key trusted for data)
//   a      addresses it can be called at directly (HOST:PORT, [V6]:PORT): configured public ones and the global IPv6
//          addresses it listens on; never a private one unless the operator gave it. Their class is `internet`
//   l      LAN addresses (class `lan`: docs/md/transports.md "Signum instances over a LAN, WAN or VPN"): where a
//          station on the same LAN or VPN calls it, set from its `lan` and `internet` listeners (the private addresses
//          of the machine, or the one bound) or given by hand (--tcp-lan). A link to one counts as part of the mesh in
//          routing, like an RF link; the public internet never does
//   ro     this station is a relay, at this address (it also holds the label @RELAY)
//   via    the relays it is registered with (calls): call it through one of them
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cctype>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace signum::transport {

struct NodeReach {
	std::string tk;                          // base64 X25519 key ("" = none said)
	std::vector<std::string> a;              // direct addresses (class internet)
	std::vector<std::string> l;              // LAN addresses (class lan)
	std::string ro;                          // relay offered here ("" = not a relay)
	std::vector<std::string> via;            // relays it is registered with
	bool empty() const { return tk.empty() && a.empty() && l.empty() && ro.empty() && via.empty(); }
	bool operator==(const NodeReach &o) const { return tk == o.tk && a == o.a && l == o.l && ro == o.ro && via == o.via; }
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

// ---- LAN or internet (docs/md/transports.md "Signum instances over a LAN, WAN or VPN") ----
// Every TCP link and address is of one of two classes. `lan`: an operator's own network (a LAN, a VPN he marks), part
// of the mesh in routing like an RF link (it may be the only bridge between two parts of it: two nodes of one station
// joined by a LAN). `internet`: the public internet, an accelerator only, never the only link (docs/md/routing.md).
// An explicit marking (the address book's class=, the listener's lan: or class=) wins; else the address decides:
// a literal address is lan when it is private (10/8, 172.16/12, 192.168/16), loopback (127/8, ::1), link-local
// (169.254/16, fe80::/10) or unique local (fc00::/7); 100.64/10 (carrier-grade NAT, also Tailscale) is internet unless
// marked, because a carrier's NAT is not the operator's network; a name is lan when it is localhost or ends in .local,
// .lan, .home.arpa or .localhost, else internet (names are not looked up for this: the class must not depend on DNS).
// Header-only and without the socket headers, so the node records and the routing can use it.
inline bool v4_parse(const std::string &h, unsigned o[4])
{
	size_t i = 0;
	for (int k = 0; k < 4; k++) {
		if (i >= h.size() || h[i] < '0' || h[i] > '9') return false;
		unsigned v = 0;
		size_t n = 0;
		while (i < h.size() && h[i] >= '0' && h[i] <= '9' && n < 4) { v = v * 10 + unsigned(h[i] - '0'); i++; n++; }
		if (v > 255 || n > 3) return false;
		o[k] = v;
		if (k < 3) { if (i >= h.size() || h[i] != '.') return false; i++; }
	}
	return i == h.size();
}
// host: no port, no brackets
inline bool host_is_lan(std::string h)
{
	for (char &c : h) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
	if (h.size() > 1 && h.front() == '[' && h.back() == ']') h = h.substr(1, h.size() - 2);
	unsigned o[4];
	if (h.compare(0, 7, "::ffff:") == 0 && v4_parse(h.substr(7), o)) h = h.substr(7);   // a v4-mapped v6 address
	if (v4_parse(h, o))
		return o[0] == 10 || o[0] == 127 || (o[0] == 172 && (o[1] & 0xF0) == 16) || (o[0] == 192 && o[1] == 168) || (o[0] == 169 && o[1] == 254);
	if (h.find(':') != std::string::npos) {
		if (h == "::1") return true;
		if (h.compare(0, 2, "::") == 0) return false;
		unsigned v = 0;
		size_t i = 0;
		for (; i < h.size() && i < 4 && std::isxdigit((unsigned char)h[i]); i++) v = v * 16 + unsigned(std::isdigit((unsigned char)h[i]) ? h[i] - '0' : h[i] - 'a' + 10);
		if (i == 0 || i >= h.size() || h[i] != ':') return false;
		return (v & 0xFE00) == 0xFC00 || (v & 0xFFC0) == 0xFE80;
	}
	auto ends = [&](const char *s) { const std::string x = s; return h.size() > x.size() && h.compare(h.size() - x.size(), x.size(), x) == 0; };
	return h == "localhost" || ends(".localhost") || ends(".local") || ends(".lan") || ends(".home.arpa");
}
// HOST:PORT or [V6]:PORT
inline bool addr_is_lan(const std::string &a)
{
	const size_t c = a.rfind(':');
	return c != std::string::npos && c > 0 && host_is_lan(a.substr(0, c));
}
// An explicit marking among the address book's option words ("class=lan" / "class=internet"): 'l', 'i', or 0 (none)
inline char class_marking(const std::string &opts)
{
	size_t i = 0;
	while (i < opts.size()) {
		while (i < opts.size() && opts[i] == ' ') i++;
		size_t j = opts.find(' ', i);
		if (j == std::string::npos) j = opts.size();
		const std::string w = opts.substr(i, j - i);
		if (w == "class=lan") return 'l';
		if (w == "class=internet") return 'i';
		i = j;
	}
	return 0;
}
// The TCP kind an address-book line (kind internet or lan) stands for: "lan" or "internet". A relay is always the internet.
inline std::string tcp_kind(const std::string &kind, const std::string &addr, const std::string &opts)
{
	if (addr.compare(0, 6, "relay:") == 0) return "internet";
	const char m = class_marking(opts);
	if (m) return m == 'l' ? "lan" : "internet";
	if (kind == "lan") return "lan";
	return addr_is_lan(addr) ? "lan" : "internet";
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
