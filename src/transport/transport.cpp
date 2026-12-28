// transport.cpp: the address book, the measurements and the Hub's choice of transport (transport.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "os_compat.hpp"
#include "transport.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>

namespace signum::transport {

double mono_now()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string num(double v, int prec)
{
	char b[48];
	std::snprintf(b, sizeof b, "%.*f", prec, v);
	return b;
}

std::string Info::json() const
{
	return "{\"transport\":" + jsonm::quote(transport) + ",\"detail\":" + jsonm::quote(detail) + ",\"channel\":" + jsonm::quote(channel) +
	       ",\"rf\":" + (rf ? "true" : "false") + ",\"encrypted\":" + (encrypted ? "true" : "false") +
	       ",\"authenticated\":" + (authenticated ? "true" : "false") + ",\"signed\":" + (signed_records ? "true" : "false") +
	       ",\"pq\":" + (pq ? "true" : "false") + ",\"peer_key\":" + jsonm::quote(peer_key) + ",\"sas\":" + jsonm::quote(sas) +
	       (net_class.empty() ? std::string() : ",\"class\":" + jsonm::quote(net_class)) +
	       (modem_crypto.empty() ? std::string() : ",\"modem_crypto\":" + jsonm::quote(modem_crypto) + ",\"crypto_state\":" + jsonm::quote(crypto_state) +
	                                                ",\"verified\":" + (verified ? "true" : "false")) +
	       ",\"protection\":" + jsonm::quote(protection_word()) + ",\"protection_text\":" + jsonm::quote(protection_text()) + "}";   // (crypto_link.cpp)
}

// ---- the address book --------------------------------------------------------------------------------
std::string AddressBook::load()
{
	entries.clear();
	if (path.empty()) return "";
	FILE *f = std::fopen(path.c_str(), "r");
	if (!f) return "";
	std::string err;
	char b[1024];
	int ln = 0;
	while (std::fgets(b, sizeof b, f)) {
		ln++;
		std::string l = b;
		const size_t h = l.find('#');
		if (h != std::string::npos) l.erase(h);
		std::vector<std::string> w;
		size_t i = 0;
		while (i < l.size()) {
			while (i < l.size() && std::isspace((unsigned char)l[i])) i++;
			size_t j = i;
			while (j < l.size() && !std::isspace((unsigned char)l[j])) j++;
			if (j > i) w.push_back(l.substr(i, j - i));
			i = j;
		}
		if (w.empty()) continue;
		const std::string kind = w.size() > 1 ? w[1] : "";
		if (w.size() >= 2 && training::sim_kind(kind) && !training::on()) {
			err += path + ":" + std::to_string(ln) + ": " + kind + " is a simulated transport: training mode only (docs/md/training.md); ";
			continue;
		}
		if (w.size() >= 2 && training::on() && kind != "internet" && !training::sim_kind(kind)) {
			err += path + ":" + std::to_string(ln) + ": " + kind + ": a training station has no radio (only internet and the simulated sim-hf, sim-vhf, sim-vara-fm); ";
			continue;
		}
		if (w.size() < 2 || !valid_kind(kind) || (kind != "signum" && kind.compare(0, 5, "vara-") != 0 && kind != "ardop" && kind != "pactor" && kind != "kiss" && w.size() < 3)) {
			err += path + ":" + std::to_string(ln) + ": expected CALL internet|lan|rf-ip|ax25|vara-fm|vara-hf|ardop|pactor|kiss|signum ADDRESS; ";
			continue;
		}
		const bool modem_call = kind.compare(0, 5, "vara-") == 0 || kind == "ardop" || kind == "pactor" || kind == "kiss";   // (an external modem's: CALL[@WHICH])
		if (modem_call && w.size() >= 3 && w[2].find('=') != std::string::npos) w.insert(w.begin() + 2, upper(w[0]));   // options, no address: its own call
		std::string opts;
		for (size_t k = 3; k < w.size(); k++) opts += (opts.empty() ? "" : " ") + w[k];
		if (modem_call && w.size() < 3) w.push_back(upper(w[0]));   // the modem calls the station by its own call
		if (modem_call && w[2][0] == '@') w[2] = upper(w[0]) + w[2];
		Address e{upper(w[0]), kind, kind == "signum" ? std::string() : (kind == "ax25" || modem_call ? upper(w[2].substr(0, w[2].find('@'))) + (w[2].find('@') == std::string::npos ? "" : w[2].substr(w[2].find('@'))) : w[2]), opts, ""};
		// a TCP line's class (reach.hpp): lan or internet, by its marking or its address (never in training: its
		// links are internet on 127.0.0.1, presented as simulated transports)
		if ((kind == "internet" || kind == "lan") && !training::on()) {
			e.kind = tcp_kind(kind, e.addr, opts);
			if (e.kind != kind) e.given = kind;
		}
		entries.push_back(e);
	}
	std::fclose(f);
	return err;
}

std::vector<Address> AddressBook::for_call(const std::string &call) const
{
	std::vector<Address> r;
	const std::string u = upper(call), b = base_call(call);
	for (const auto &e : entries) if (e.call == u) r.push_back(e);
	if (r.empty() && b != u) for (const auto &e : entries) if (e.call == b) r.push_back(e);
	return r;
}

std::string AddressBook::station_for(const std::string &kind, const std::string &far_call) const
{
	const std::string u = upper(far_call);
	for (const auto &e : entries) {
		if (e.kind != kind) continue;
		const std::string a = upper(e.addr.substr(0, e.addr.find('@')));
		if (a == u) return e.call;
	}
	return "";
}

std::string AddressBook::json() const
{
	std::string j = "[";
	for (size_t i = 0; i < entries.size(); i++)
		j += (i ? "," : "") + std::string("{\"call\":") + jsonm::quote(entries[i].call) + ",\"transport\":" + jsonm::quote(entries[i].kind) +
		     ",\"address\":" + jsonm::quote(entries[i].addr) + (entries[i].opts.empty() ? "" : ",\"opts\":" + jsonm::quote(entries[i].opts)) +
		     (entries[i].kind == "lan" || (entries[i].kind == "internet" && !training::on()) ? ",\"class\":" + jsonm::quote(entries[i].kind) : std::string()) +
		     (entries[i].given.empty() ? "" : ",\"given\":" + jsonm::quote(entries[i].given)) + "}";
	return j + "]";
}

// ---- the choice ----------------------------------------------------------------------------------------
Adapter *Hub::adapter_for(const std::string &kind, const std::string &addr) const
{
	for (auto &a : adapters) if (a->serves(kind) && a->reaches(kind, addr)) return a.get();
	return nullptr;
}

// ---- --use-modem ---------------------------------------------------------------------------------------
static const char *const kFamilies[] = {"vara", "ardop", "kiss", "agw", "scs", "tcp"};

bool Hub::use_modem_ok(const std::string &v)
{
	if (v == "auto" || v == "own") return true;
	const std::string f = v.substr(0, v.find(':'));
	bool fam = false;
	for (const char *x : kFamilies) fam = fam || f == x;
	return fam && (v.find(':') == std::string::npos || v.size() > f.size() + 1);
}

std::string Hub::family_of(const Adapter &a)
{
	const std::string n = a.name(), w = n.substr(0, n.find(' '));
	if (w == "vara-fm" || w == "vara-hf") return "vara";
	if (w == "ax25") return "agw";
	if (w == "tcp" || w == "training") return "tcp";
	if (w == "ardop" || w == "kiss" || w == "scs") return w;
	return "";
}

Adapter *Hub::adapter_named(const std::string &modem) const
{
	const std::string f = modem.substr(0, modem.find(':'));
	if (f == "auto" || f == "own") return nullptr;
	const size_t c = modem.find(':');
	const std::string inst = c == std::string::npos ? "" : modem.substr(c + 1);
	for (auto &a : adapters) {
		if (family_of(*a) != f) continue;
		if (inst.empty()) return a.get();
		const std::string n = a->name(), where = n.find(' ') == std::string::npos ? "" : n.substr(n.find(' ') + 1);
		// the whole place (127.0.0.1:8300, /dev/ttyUSB0), or only its port (8300)
		if (where == inst) return a.get();
		if (where.size() > inst.size() && where.compare(where.size() - inst.size(), inst.size(), inst) == 0 && where[where.size() - inst.size() - 1] == ':') return a.get();
	}
	return nullptr;
}

std::string Hub::modem_of(const Adapter &a)
{
	const std::string n = a.name(), f = family_of(a);
	const size_t sp = n.find(' ');
	return sp == std::string::npos || f.empty() ? f : f + ":" + n.substr(sp + 1);
}

const Hub::Pick *Hub::pick_of(const std::string &peer) const
{
	const auto it = picks.find(upper(peer));
	return it == picks.end() || it->second.modem.empty() ? nullptr : &it->second;
}

std::string Hub::modem_for(const std::string &peer, std::string *from, bool user) const
{
	auto say = [&](const char *w) { if (from) *from = w; };
	const Pick *pk = user ? pick_of(peer) : nullptr;
	if (pk && pk->manual) { say("manual"); return pk->modem; }
	if (use_modem != "auto") { say("use-modem"); return use_modem; }
	if (pk && (pk->until <= 0 || pk->until > int64_t(std::time(nullptr)))) { say("map"); return pk->modem; }
	say("auto");
	return "auto";
}

std::string Hub::forced_why() const
{
	if (use_modem == "own") return have_core ? "" : "--use-modem own: this build has no modem of its own (signum-comms)";
	if (!forced_external() || forced_adapter()) return "";
	static const std::map<std::string, std::string> opt = {{"vara", "--vara-modem"}, {"ardop", "--ardop-modem"}, {"kiss", "--kiss-modem"},
	                                                        {"agw", "--agw"}, {"scs", "--scs-modem"}, {"tcp", "the TCP transport"}};
	const auto it = opt.find(use_family());
	return "--use-modem " + use_modem + ": no such modem is set up" + (it != opt.end() ? " (" + it->second + ")" : std::string()) +
	       ", so nothing is called (Modem on the Configure tab: auto, or set that modem up)";
}

std::string Hub::forced_panel() const
{
	if (use_modem == "own") return have_core ? "own" : "";
	if (Adapter *a = forced_adapter()) return a->name();
	return "";
}

std::vector<Hub::Route> Hub::routes(const std::string &peer, const std::string &pin, bool user) const
{
	std::string from;
	const std::string um = modem_for(peer, &from, user);   // --use-modem, or (user) this station's pick for the peer
	if (from != "map") return routes_over(um, peer, pin);
	// the map entry's modem first, then the usual ranking (without what is tried already): the call falls back
	std::vector<Route> r = routes_over(um, peer, pin);
	for (Route &x : r) x.picked = true;
	for (const Route &x : routes_over("auto", peer, pin)) {
		bool dup = false;
		for (const Route &e : r) dup = dup || (e.kind == x.kind && e.addr == x.addr && e.ad == x.ad);
		if (!dup) r.push_back(x);
	}
	return r;
}

std::vector<Hub::Route> Hub::routes_over(const std::string &um, const std::string &peer, const std::string &pin) const
{
	std::vector<Route> r;
	if (um == "own") {   // Signum's radio link only
		if (have_core && (pin.empty() || pin == "signum")) { Route x; x.kind = "signum"; r.push_back(x); }
		return r;
	}
	if (um != "auto") {
		// that modem only: the ways to the peer it can carry (address book, node records), else one of its own kind
		Adapter *F = adapter_named(um);
		if (!F) return r;
		std::vector<Address> ways = book.for_call(peer);
		if (learnt) for (const Address &a : learnt(peer)) ways.push_back(a);
		auto add = [&](const std::string &kind, const std::string &addr) {
			if (!pin.empty() && kind != pin) return;
			for (const Route &e : r) if (e.kind == kind && e.addr == addr) return;
			Route x;
			x.kind = kind;
			x.addr = addr;
			x.ad = F;
			x.rate = F->prior_rate(kind);
			x.score = x.rate;
			r.push_back(x);
		};
		for (const Address &e : ways) {
			if (e.kind == "signum" || !F->serves(e.kind)) continue;
			if (F->reaches(e.kind, e.addr)) add(e.kind, e.addr);
			else if (e.addr.find('@') != std::string::npos && e.addr[0] != '@') add(e.kind, e.addr.substr(0, e.addr.find('@')));   // (another instance named: the call, through this one)
		}
		if (r.empty())   // nothing listed that this modem carries: call the peer by its own call through it
			for (const char *k : {"vara-hf", "vara-fm", "ardop", "pactor", "kiss", "ax25"})
				if (F->serves(k)) { add(k, std::string(k) == "ax25" ? upper(peer) : std::string()); break; }
		return r;
	}
	bool core_listed = false;
	std::vector<Address> ways = book.for_call(peer);
	if (learnt)
		for (const Address &a : learnt(peer)) {
			bool dup = false;
			for (const Address &e : ways) dup = dup || (e.kind == a.kind && e.addr == a.addr);
			if (!dup) ways.push_back(a);
		}
	const double unix_now = double(std::time(nullptr));
	for (const auto &e : ways) {
		if (!pin.empty() && e.kind != pin) continue;
		Route x;
		x.kind = e.kind;
		x.addr = e.addr;
		if (e.kind == "signum") { if (!have_core || core_listed) continue; core_listed = true; }
		else if (!(x.ad = adapter_for(e.kind, e.addr))) continue;   // this station has no such transport
		r.push_back(x);
	}
	const size_t listed = r.size();
	if (have_core && !core_listed && (pin.empty() || pin == "signum")) { Route x; x.kind = "signum"; r.push_back(x); }
	for (Route &x : r) {
		const double prior = x.ad ? x.ad->prior_rate(x.kind) : 150.0;
		auto it = m_.find(mkey(peer, x.kind, x.addr));
		const bool relayed = x.addr.compare(0, 6, "relay:") == 0;
		// a direct internet address that failed more than a day ago is tried again as if new (it may have become
		// reachable: a forwarded port, IPv6): that is the upgrade from a relay back to a direct link
		if (it == m_.end() && upper(peer) != base_call(peer)) it = m_.find(mkey(base_call(peer), x.kind, x.addr));   // (a line from before: per call)
		if (it != m_.end() && x.kind == "internet" && !relayed && it->second.failed > 0 && unix_now - it->second.last > 86400) it = m_.end();
		x.rate = relayed ? prior / 2 : prior;   // a relay's extra hop: a direct way first, until measured
		x.p_ok = 1;
		if (it != m_.end()) {
			const Measure &m = it->second;
			if (m.rate > 0) x.rate = m.rate;
			// failed calls and lost links, with one success and one failure assumed (Laplace): a transport that keeps
			// failing sinks below a slower one that works, and a single failure does not bury a fast one
			x.p_ok = double(m.calls - m.failed + 1) / double(m.calls + 2) * double(m.syncs - m.lost + 1) / double(m.syncs + 2);
		}
		x.score = x.rate * x.p_ok;
		// the radio link nobody listed for this peer, never measured with it: after every transport the address book
		// names (those are how the operator says the peer is reached; once measured, the numbers decide)
		if (&x - r.data() >= ptrdiff_t(listed) && it == m_.end()) x.score = 0;
	}
	std::stable_sort(r.begin(), r.end(), [](const Route &a, const Route &b) { return a.score > b.score; });
	return r;
}

void Hub::note_call(const std::string &peer, const Route &r, bool ok)
{
	Measure &m = m_[mkey(peer, r.kind, r.addr)];
	m.calls++;
	if (!ok) m.failed++;
	m.last = double(std::time(nullptr));
	save_stats();
}

void Hub::note_link(const std::string &peer, const std::string &kind, const std::string &addr, int64_t bytes, double secs, bool lost)
{
	Measure &m = m_[mkey(peer, kind, addr)];
	m.syncs++;
	if (lost) m.lost++;
	if (bytes >= 4096 && secs > 0.5) {
		const double r = double(bytes) / secs;
		m.rate = m.rate > 0 ? 0.7 * m.rate + 0.3 * r : r;
	}
	m.last = double(std::time(nullptr));
	save_stats();
}

void Hub::load_stats()
{
	m_.clear();
	if (stats_path.empty()) return;
	FILE *f = std::fopen(stats_path.c_str(), "r");
	if (!f) return;
	char b[512];
	while (std::fgets(b, sizeof b, f)) {
		if (b[0] == '#') continue;
		char peer[64], kind[16], addr[256];
		Measure m;
		if (std::sscanf(b, "%63s %15s %255s %d %d %d %d %lf %lf", peer, kind, addr, &m.calls, &m.failed, &m.syncs, &m.lost, &m.rate, &m.last) == 9)
			m_[std::string(peer) + " " + kind + " " + (std::strcmp(addr, "-") ? addr : "")] = m;
	}
	std::fclose(f);
}

void Hub::save_stats() const
{
	if (stats_path.empty()) return;
	const std::string tmp = stats_path + ".new";
	FILE *f = std::fopen(tmp.c_str(), "w");
	if (!f) return;
	std::fprintf(f, "# Signum transports: what each (peer, transport, address) has done. PEER KIND ADDR CALLS FAILED LINKS LOST RATE(B/s) LAST(unix)\n");
	for (const auto &kv : m_) {
		std::string k = kv.first;
		std::string p = k.substr(0, k.find(' '));
		k.erase(0, p.size() + 1);
		std::string kind = k.substr(0, k.find(' '));
		std::string addr = k.size() > kind.size() ? k.substr(kind.size() + 1) : "";
		const Measure &m = kv.second;
		std::fprintf(f, "%s %s %s %d %d %d %d %.1f %.0f\n", p.c_str(), kind.c_str(), addr.empty() ? "-" : addr.c_str(), m.calls, m.failed, m.syncs, m.lost, m.rate, m.last);
	}
	std::fclose(f);
	os::rename(tmp.c_str(), stats_path.c_str());
}

std::string Hub::status_json() const
{
	std::string j = "{\"adapters\":[";
	for (size_t i = 0; i < adapters.size(); i++) j += (i ? "," : "") + adapters[i]->status_json();
	const NodeReach me = reach.own();
	auto strs = [](const std::vector<std::string> &v) { std::string s = "["; for (size_t i = 0; i < v.size(); i++) s += (i ? "," : "") + jsonm::quote(v[i]); return s + "]"; };
	j += "],\"reach\":{\"direct\":" + strs(me.a) + ",\"lan\":" + strs(me.l) + ",\"relay\":" + jsonm::quote(me.ro) + ",\"via\":" + strs(me.via) + ",\"map_relays\":[";
	bool fr = true;
	for (const auto &kv : reach.peers()) if (!kv.second.ro.empty()) { j += (fr ? "" : ",") + std::string("{\"call\":") + jsonm::quote(kv.first) + ",\"address\":" + jsonm::quote(kv.second.ro) + "}"; fr = false; }
	j += "]";
	j += "},\"use_modem\":" + jsonm::quote(use_modem) + ",\"use_modem_panel\":" + jsonm::quote(forced_panel()) + ",\"use_modem_why\":" + jsonm::quote(forced_why()) +
	     ",\"core\":" + std::string(have_core ? "true" : "false") + ",\"address_book\":" + jsonm::quote(book.path) + ",\"peers\":" + book.json() + ",\"measured\":[";
	bool first = true;
	for (const auto &kv : m_) {
		const Measure &m = kv.second;
		j += (first ? "" : ",") + std::string("{\"key\":") + jsonm::quote(kv.first) + ",\"calls\":" + std::to_string(m.calls) + ",\"failed\":" + std::to_string(m.failed) +
		     ",\"links\":" + std::to_string(m.syncs) + ",\"lost\":" + std::to_string(m.lost) + ",\"rate\":" + num(m.rate) + "}";
		first = false;
	}
	return j + "]}";
}

}  // namespace signum::transport
