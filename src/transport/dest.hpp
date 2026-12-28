// dest.hpp: which modem and frequency a destination station is called on, from its map entry (docs/md/transports.md
// "Which transport is used", docs/md/nodes.md "The watch plan"). Picking a station in the Chat or Sync tab looks up its
// watch plan for the current UTC time and day, keeps the entries where it answers calls whose transport this station
// has a modem for, and takes the best: the one the Hub's ranking for that station puts first, else the plan's order.
// The pure part (no state, no I/O) lives here, for the tests; src/web/dest_iface.hpp does the rest (the Hub's pick,
// the frequency change, what the GUI is told).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "transport.hpp"
#include "../sched/schedule.hpp"
#include "../sync/nodes.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace signum::transport::dest {

inline std::string lower(std::string s) { for (char &c : s) c = char(std::tolower((unsigned char)c)); return s; }

// The address-book kinds a watch entry's transport is (Hub::Route::kind): "signum" for Signum's own modem; the
// schedule's names through sched::transport_kinds (ax25-1200: ax25 or kiss); an address-book word as it is.
inline std::vector<std::string> entry_kinds(const std::string &tr)
{
	const std::string t = lower(tr);
	if (t == "signum-hf" || t == "signum") return {"signum"};
	const std::vector<std::string> &k = sched::transport_kinds(t);
	if (!k.empty()) return k;
	return {t};
}

// The end of the span of `w` that holds at UTC time t (UTC s); 0 when it does not hold then.
inline int64_t span_end(const hfsync::NodeWatch &w, int64_t t)
{
	if (!w.active_at(t)) return 0;
	const int64_t day = sched::floor_div(t, 86400);
	const int m = int((t - day * 86400) / 60);
	if (w.from < w.to) return day * 86400 + int64_t(w.to) * 60;
	return (m >= w.from ? day + 1 : day) * 86400 + int64_t(w.to) * 60;   // past midnight
}

// The modem setting (as --use-modem takes it) that carries a watch entry's transport at this station: "own" for
// Signum's own modem (when this build has one), else the first adapter that serves one of its kinds; "" = none here.
inline std::string modem_for_entry(const Hub &hub, const std::string &tr)
{
	const std::vector<std::string> ks = entry_kinds(tr);
	if (ks.size() == 1 && ks[0] == "signum") return hub.have_core ? "own" : "";
	for (const auto &a : hub.adapters)
		for (const std::string &k : ks)
			if (a->serves(k)) { const std::string m = Hub::modem_of(*a); if (!m.empty()) return m; }
	return "";
}

struct Choice {
	int index = -1;                      // the entry chosen (in the plan), -1 = none
	std::string modem;                   // the modem that carries it here
	int64_t until = 0;                   // the end of its span now (UTC s)
	int current = 0;                     // entries that hold now (any)
	int listening = 0;                   // ... where the station answers calls
	std::vector<int> unusable;           // current, answering entries with no modem here (or not the forced one)
};

// plan: the station's watch plan. t: now (UTC s). modem_of: the modem here that carries an entry ("" = none; the
// caller filters by --use-modem here). ranked: the address-book kinds of the Hub's ranking for the station, best
// first ("signum" = Signum's own modem). An entry ranks where its first kind does in `ranked`; entries whose
// kinds are not ranked follow, in the plan's order.
inline Choice choose(const std::vector<hfsync::NodeWatch> &plan, int64_t t, const std::function<std::string(const hfsync::NodeWatch &)> &modem_of,
                     const std::vector<std::string> &ranked)
{
	Choice c;
	struct Cand { int i; size_t rank; std::string modem; };
	std::vector<Cand> cands;
	for (size_t i = 0; i < plan.size(); i++) {
		const hfsync::NodeWatch &w = plan[i];
		if (!w.active_at(t)) continue;
		c.current++;
		if (!w.listen) continue;
		c.listening++;
		const std::string m = modem_of(w);
		if (m.empty()) { c.unusable.push_back(int(i)); continue; }
		size_t rank = ranked.size() + i;   // (not ranked: after every ranked one, in the plan's order)
		for (const std::string &k : entry_kinds(w.tr)) {
			const auto it = std::find(ranked.begin(), ranked.end(), k);
			if (it != ranked.end()) rank = std::min(rank, size_t(it - ranked.begin()));
		}
		cands.push_back({int(i), rank, m});
	}
	if (cands.empty()) return c;
	std::stable_sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) { return a.rank < b.rank; });
	c.index = cands[0].i;
	c.modem = cands[0].modem;
	c.until = span_end(plan[size_t(c.index)], t);
	return c;
}

// Words for the GUI: a watch entry's transport ("VARA FM"), a modem setting ("KISS 127.0.0.1:8001").
inline std::string transport_text(const std::string &tr)
{
	const std::string t = lower(tr);
	if (t == "signum-hf" || t == "signum") return "Signum's own modem";
	if (t == "vara-fm") return "VARA FM";
	if (t == "vara-hf") return "VARA HF";
	if (t == "ardop") return "ARDOP";
	if (t == "kiss") return "KISS";
	if (t == "ax25-1200") return "AX.25 1200";
	if (t == "ax25-9600") return "AX.25 9600";
	if (t == "ax25") return "AX.25";
	if (t == "robust-packet") return "robust packet";
	if (t == "pactor") return "PACTOR";
	if (t == "tcp") return "TCP";
	if (t == "lan") return "LAN";
	if (t == "internet") return "the internet";
	if (t == "rf-ip") return "RF IP";
	return tr;
}
inline std::string adapter_text(const std::string &name)
{
	const size_t sp = name.find(' ');
	const std::string w = name.substr(0, sp), rest = sp == std::string::npos ? "" : name.substr(sp);
	if (w == "ax25") return "AX.25 (AGW)" + rest;
	if (w == "scs") return "SCS PACTOR" + rest;
	if (w == "tcp") return "TCP" + rest;
	if (w == "training") return "training (simulated)";
	return transport_text(w) + rest;
}
inline std::string modem_text(const Hub &hub, const std::string &modem)
{
	if (modem == "own") return "Signum's own modem";
	if (modem == "auto" || modem.empty()) return "the usual route";
	if (const Adapter *a = hub.adapter_named(modem)) return adapter_text(a->name());
	return modem;
}
// the family of a modem setting: own, vara, ardop, kiss, agw, scs, tcp
inline std::string family(const std::string &modem) { return modem.substr(0, modem.find(':')); }

}  // namespace signum::transport::dest
