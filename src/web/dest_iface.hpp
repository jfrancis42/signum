// dest_iface.hpp: picking a destination in the Chat or Sync tab selects the modem and tunes the radio from that
// station's map entry (its node record's watch plan) for the current UTC time, or from the operator's own choice
// (docs/md/transports.md "Which transport is used", docs/md/chat.md, docs/md/sync.md). Rig control only: the
// frequency (and the mode) is set through the scheduler's rigctld path (SchedIface::user_tune); nothing is keyed and
// nothing goes on the air until the operator presses Call.
//
//   dest_select {peer, tab}                    the map entry's choice for that station now (auto)
//   dest_manual {peer, modem, khz, mode}       the operator's own modem and frequency for it (this run)
//   dest_manual {peer, clear: true}            back to the map entry
//   dest_state                                 the modems to choose from, and every station's choice
//
// The choice is the Hub's pick for the station (Hub::picks), used by Hub::routes only for the calls the operator
// starts from the Chat and Sync tabs (chat_call, sync_call): scheduled and LAN syncs, bundles, probes and the keyboard
// link keep the usual choice. A map entry's modem goes first and the call falls back to the usual routes when it is
// not set up or does not connect (the tab is told: note); the operator's own choice is the only way (no fallback).
// --use-modem forced wins over a map entry's choice; the operator's own choice wins over both.
// A link already up is never retuned. Lives on the audio loop's thread (the front end's pump), never blocks.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../transport/dest.hpp"
#include "../sched/sched_iface.hpp"
#include "../sync/sync_iface.hpp"
#include "../training.hpp"
#include "../util/json_mini.hpp"

#include <cmath>
#include <ctime>
#include <functional>
#include <map>
#include <string>

namespace signum {

class DestIface {
public:
	transport::Hub *hub = nullptr;
	SyncIface *sync = nullptr;
	sched::SchedIface *sched = nullptr;
	std::string tune_policy = "all";     // --dest-tune all|own|off: which modems' frequency is set through the rig
	// {"type":"dest","event":"choice"|"tuned",...} to every client (the transport stream)
	std::function<void(const std::string &json)> post;
	// a call held back until the radio is tuned (kind "chat" or "sync"): "" = placed, else why not
	std::function<std::string(const std::string &kind, const std::string &peer)> do_call;
	std::function<void(const std::string &line)> log;

	static bool policy_ok(const std::string &p) { return p == "all" || p == "own" || p == "off"; }

	void start()
	{
		if (sched) sched->on_user_tune = [this](bool ok, double khz, const std::string &text) { tuned(ok, khz, text); };
	}

	// ---- the requests (src/web/README.md "Destination: modem and frequency") ----
	std::string select(const std::string &peer, const std::string &tab, std::string &err)
	{
		const std::string P = up(peer);
		if (P.empty() || !hub || !sync) { err = !hub ? "no transports in this build" : "no call sign"; return ""; }
		St &s = st_[P];
		s.peer = P;
		if (!tab.empty()) s.tab = tab;
		const auto pk = hub->picks.find(P);
		if (pk != hub->picks.end() && pk->second.manual) { apply_manual(s); return emit(s, "choice"); }
		s.manual = false;
		automatic(s, std::time(nullptr));
		return emit(s, "choice");
	}
	std::string manual(const jsonm::Value &v, std::string &err)
	{
		const std::string P = up(v.str("peer"));
		if (P.empty() || !hub) { err = !hub ? "no transports in this build" : "no call sign"; return ""; }
		const jsonm::Value *cl = v.get("clear");
		if (cl && (cl->b || cl->n != 0)) {   // back to the map entry
			hub->picks.erase(P);
			return select(P, v.str("tab"), err);
		}
		std::string m = v.str("modem");
		if (m.empty() || m == "auto") { err = "modem: own or one of this station's modems (dest_state lists them)"; return ""; }
		if (m == "own" ? !hub->have_core : !hub->adapter_named(m)) { err = "no such modem here: " + m + " (dest_state lists them)"; return ""; }
		if (m != "own") m = transport::Hub::modem_of(*hub->adapter_named(m));   // (its full name)
		const double khz = v.num("khz", 0);
		if (!(khz >= 0 && khz < 1e8)) { err = "khz: the dial frequency in kHz (0: leave the radio where it is)"; return ""; }
		std::string mode = v.str("mode");
		for (char &c : mode) c = char(std::toupper((unsigned char)c));
		for (char c : mode) if (!std::isalnum((unsigned char)c) && c != ':') { err = "mode: a Hamlib mode, optionally :PASSBAND (PKTUSB, FM, USB:2400)"; return ""; }
		St &s = st_[P];
		s.peer = P;
		if (!v.str("tab").empty()) s.tab = v.str("tab");
		s.manual = true;
		s.m_modem = m;
		s.m_khz = khz;
		s.m_mode = mode;
		transport::Hub::Pick p;
		p.modem = m;
		p.manual = true;
		hub->picks[P] = p;
		apply_manual(s);
		return emit(s, "choice");
	}
	std::string state_json() const
	{
		std::string j = "{\"modems\":[";
		bool first = true;
		if (hub && hub->have_core) { j += "{\"modem\":\"own\",\"text\":\"Signum's own modem\"}"; first = false; }
		if (hub)
			for (const auto &a : hub->adapters) {
				const std::string m = transport::Hub::modem_of(*a);
				if (m.empty()) continue;
				j += (first ? "{" : ",{") + std::string("\"modem\":") + jsonm::quote(m) + ",\"text\":" + jsonm::quote(transport::dest::adapter_text(a->name())) + "}";
				first = false;
			}
		j += "],\"tune_policy\":" + jsonm::quote(tune_policy) + ",\"use_modem\":" + jsonm::quote(hub ? hub->use_modem : std::string("auto")) +
		     ",\"rig\":" + jsonm::quote(sched ? sched->rig_endpoint() : std::string()) + ",\"stations\":[";
		first = true;
		for (const auto &kv : st_) { j += (first ? "" : ",") + kv.second.json(); first = false; }
		return j + "]}";
	}

	// Before a chat or sync call to `peer` (the API's chat_call / sync_call): "" = call now; "wait" = held until the
	// radio is tuned for it (do_call places it then); else why not now.
	std::string before_call(const std::string &kind, const std::string &peer)
	{
		const std::string P = up(peer);
		if (!hub || P.empty()) return "";
		if (tj_.on && tj_.peer != P) return "the radio is being tuned for " + tj_.peer + ": call again in a moment";
		auto it = st_.find(P);
		const auto pk = hub->picks.find(P);
		// the map entry's span ended since it was picked: look again (it may tune the radio)
		if (it != st_.end() && !it->second.manual && it->second.chosen && pk != hub->picks.end() && !pk->second.manual && pk->second.until > 0 && pk->second.until <= int64_t(std::time(nullptr))) {
			automatic(it->second, std::time(nullptr));
			emit(it->second, "choice");
		}
		if (tj_.on && tj_.peer == P) { held_kind_ = kind; held_peer_ = P; return "wait"; }
		return "";
	}

	// The call to `peer` left its map entry's modem for the usual routes (SyncIface::on_dest_note): shown in the tab.
	void note(const std::string &peer, const std::string &text)
	{
		auto it = st_.find(up(peer));
		if (it == st_.end()) return;
		it->second.call_note = text;
		say(text);
		emit(it->second, "fallback");
	}

	void pump(double now)
	{
		if (tj_.on && now - tj_.t0 > 30) tuned(false, 0, "no answer from rigctld in 30 s");
	}

	// for the tests: the choice for a station as JSON ("" = none made)
	std::string station_json(const std::string &peer) const { auto it = st_.find(up(peer)); return it == st_.end() ? std::string() : it->second.json(); }

private:
	struct St {
		std::string peer, tab, node;
		bool manual = false, record = false, chosen = false;
		int plan = 0;
		hfsync::NodeWatch entry;             // the entry chosen (chosen)
		std::string modem, from;             // the modem the next call goes over, and why (manual, map, use-modem, auto)
		double khz = 0;                      // the frequency for it (0: none)
		std::string mode;
		int bw = 0;
		int64_t until = 0;
		std::string tune;                    // none, tuning, tuned, already, not_controlled, busy, failed, off
		std::string head, tune_text, note;   // what the GUI shows: head + ": " + tune_text (+ note)
		std::string call_note;               // the last call's fallback from the map entry's modem (note())
		// the operator's own choice
		std::string m_modem, m_mode;
		double m_khz = 0;
		std::string text() const { return head + (tune_text.empty() ? "" : ": " + tune_text) + (note.empty() ? "" : "; " + note) + (call_note.empty() ? "" : ". " + call_note); }
		std::string json() const
		{
			std::string j = "{\"peer\":" + jsonm::quote(peer) + ",\"tab\":" + jsonm::quote(tab) + ",\"choice\":\"" + (manual ? "manual" : "auto") + "\",\"node\":" + jsonm::quote(node) +
			                ",\"record\":" + (record ? "true" : "false") + ",\"plan\":" + std::to_string(plan) + ",\"entry\":";
			if (chosen) {
				char t[48];
				std::snprintf(t, sizeof t, "%02d:%02d-%02d:%02d", entry.from / 60, entry.from % 60, entry.to / 60, entry.to % 60);
				j += "{\"transport\":" + jsonm::quote(entry.tr) + ",\"khz\":" + sched::khz_text(entry.khz) + ",\"mode\":" + jsonm::quote(entry.mode) + ",\"bw\":" + std::to_string(entry.bw) +
				     ",\"utc\":\"" + t + "\",\"days\":" + jsonm::quote(entry.days_text()) + ",\"text\":" + jsonm::quote(entry.text()) + "}";
			} else j += "null";
			j += ",\"modem\":" + jsonm::quote(modem) + ",\"from\":" + jsonm::quote(from) + ",\"khz\":" + sched::khz_text(khz) + ",\"mode\":" + jsonm::quote(mode) + ",\"bw\":" + std::to_string(bw) +
			     ",\"until\":" + std::to_string((long long)until) + ",\"tune\":" + jsonm::quote(tune) + ",\"text\":" + jsonm::quote(text()) + ",\"call_note\":" + jsonm::quote(call_note) +
			     ",\"manual\":{\"modem\":" + jsonm::quote(m_modem) + ",\"khz\":" + sched::khz_text(m_khz) + ",\"mode\":" + jsonm::quote(m_mode) + "}}";
			return j;
		}
	};
	std::map<std::string, St> st_;
	struct TuneJob { bool on = false; std::string peer; double t0 = 0, khz = 0; } tj_;
	std::string held_kind_, held_peer_;

	static std::string up(std::string s)
	{
		while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
		size_t a = 0;
		while (a < s.size() && std::isspace((unsigned char)s[a])) a++;
		s = s.substr(a);
		for (char &c : s) c = char(std::toupper((unsigned char)c));
		return s;
	}
	static double mono() { return transport::mono_now(); }
	void say(const std::string &l) { if (log) log("[dest] " + l); }
	std::string emit(const St &s, const char *event)
	{
		const std::string j = s.json();
		if (post) post("{\"type\":\"dest\",\"event\":\"" + std::string(event) + "\",\"data\":" + j + "}");
		return j;
	}
	static std::string utc_hhmm(int64_t t) { char b[16]; std::time_t tt = std::time_t(t); std::tm g{}; gmtime_r(&tt, &g); std::snprintf(b, sizeof b, "%02d:%02d", g.tm_hour, g.tm_min); return b; }
	// the modem the forced setting names, compared with an entry's (the same adapter, or both Signum's own)
	bool same_modem(const std::string &a, const std::string &b) const
	{
		if (a == "own" || b == "own") return a == b;
		const transport::Adapter *x = hub->adapter_named(a), *y = hub->adapter_named(b);
		return x && x == y;
	}

	// The map entry's choice now: the pick for the Hub, the radio tuned, the words for the GUI.
	void automatic(St &s, int64_t t)
	{
		s.chosen = false;
		s.modem.clear(); s.khz = 0; s.mode.clear(); s.bw = 0; s.until = 0; s.tune = "none"; s.tune_text.clear(); s.note.clear(); s.call_note.clear();
		hub->picks.erase(s.peer);   // (the ranking below is the Hub's own, without a pick)
		const std::vector<hfsync::NodeWatch> plan = sync->watch_of(s.peer, s.node);
		s.record = !s.node.empty();
		s.plan = int(plan.size());
		const bool forced = hub->use_modem != "auto";
		std::vector<std::string> ranked;
		std::string first;   // the usual route's first way, in words (what the call goes over without a pick)
		for (const auto &r : hub->routes(s.peer, "")) {
			if (ranked.empty()) first = r.ad ? transport::dest::transport_text(r.kind) + " (" + (r.addr.empty() ? r.ad->name() : r.addr) + ")" : std::string("Signum's own modem");
			ranked.push_back(r.kind);
		}
		const transport::dest::Choice c = transport::dest::choose(plan, t, [&](const hfsync::NodeWatch &w) {
			const std::string m = transport::dest::modem_for_entry(*hub, w.tr);
			return forced && !m.empty() && !same_modem(m, hub->use_modem) ? std::string() : m;
		}, ranked);
		s.from = hub->use_modem != "auto" ? "use-modem" : "auto";
		s.modem = hub->use_modem;
		const std::string usual = forced ? "the call goes over " + transport::dest::modem_text(*hub, hub->use_modem) + " (Modem, --use-modem " + hub->use_modem + ", on the Configure tab)"
		                                 : "Signum will use the usual route";
		if (!s.record) { s.head = "no map entry for " + s.peer; s.tune_text = usual; return; }
		if (plan.empty()) { s.head = s.peer + "'s map entry has no watch plan"; s.tune_text = usual; return; }
		if (c.index < 0) {
			if (!c.unusable.empty()) {
				const hfsync::NodeWatch &w = plan[size_t(c.unusable[0])];
				s.head = s.peer + " listens now on " + entry_words(w) + " (map entry, " + span_words(w) + ")";
				const std::string m = transport::dest::modem_for_entry(*hub, w.tr);
				s.tune_text = m.empty() ? transport::dest::transport_text(w.tr) + " is not set up here: " +
				                              (forced ? usual : first.empty() ? "and there is no other way to reach " + s.peer : "the call goes over " + first + " instead")
				                        : "Modem (--use-modem " + hub->use_modem + ", Configure tab) wins over the map entry: the call goes over " +
				                              transport::dest::modem_text(*hub, hub->use_modem) + " and the radio is not tuned";
			} else {
				s.head = s.peer + "'s map entry lists nothing for now" + (c.current > c.listening ? " where it answers calls" : "");
				s.tune_text = usual;
			}
			return;
		}
		const hfsync::NodeWatch &w = plan[size_t(c.index)];
		s.chosen = true;
		s.entry = w;
		s.modem = c.modem;
		s.from = forced ? "use-modem" : "map";
		s.until = c.until;
		s.khz = w.khz;
		s.mode = w.mode;
		s.bw = w.bw;
		if (!forced) { transport::Hub::Pick p; p.modem = c.modem; p.until = c.until; p.what = transport::dest::transport_text(w.tr); hub->picks[s.peer] = p; }
		s.head = s.peer + " listens now on " + entry_words(w) + " (map entry, " + span_words(w) + ")";
		if (forced) s.note = "Modem (--use-modem " + hub->use_modem + ", Configure tab) is set to the same modem";
		tune(s);
	}
	// The operator's own modem and frequency for the station (dest_manual), applied again when it is picked again.
	void apply_manual(St &s)
	{
		s.manual = true;
		s.chosen = false;
		s.modem = s.m_modem;
		s.from = "manual";
		s.khz = s.m_khz;
		const size_t c = s.m_mode.find(':');
		s.mode = s.m_mode.substr(0, c);
		s.bw = c == std::string::npos ? 0 : std::atoi(s.m_mode.c_str() + c + 1);
		s.until = 0;
		s.tune = "none"; s.tune_text.clear(); s.note.clear(); s.call_note.clear();
		s.head = "your own choice for " + s.peer + ": " + transport::dest::modem_text(*hub, s.modem) + (s.khz > 0 ? ", " + sched::khz_text(s.khz) + " kHz" : "") + (s.mode.empty() ? "" : " " + s.m_mode);
		if (hub->use_modem != "auto" && !same_modem(s.modem, hub->use_modem)) s.note = "it wins over Modem (--use-modem " + hub->use_modem + ") for " + s.peer;
		tune(s);
	}
	std::string entry_words(const hfsync::NodeWatch &w) const
	{
		return transport::dest::transport_text(w.tr) + (w.khz > 0 ? ", " + sched::khz_text(w.khz) + " kHz" : "") + (w.mode.empty() ? "" : " " + w.mode);
	}
	static std::string span_words(const hfsync::NodeWatch &w)
	{
		char t[48];
		std::snprintf(t, sizeof t, "%02d:%02d-%02d:%02d UTC", w.from / 60, w.from % 60, w.to / 60, w.to % 60);
		const std::string d = w.days_text();
		return std::string(t) + (d == "daily" ? "" : ", " + d);
	}

	// Set the frequency for the choice, when this station's radio is under Signum's rig control for that modem and
	// nothing is going on. Never keys anything.
	void tune(St &s)
	{
		const std::string f = transport::dest::family(s.modem);
		const std::string k = sched::khz_text(s.khz) + " kHz";
		auto yourself = [&](const std::string &why) { s.tune = "not_controlled"; s.tune_text = "the modem's radio is not under Signum's control (" + why + "), tune it to " + k + " yourself"; };
		if (s.khz <= 0) { s.tune = "none"; s.tune_text = "no frequency given: the radio stays where it is"; return; }
		if (f == "tcp" || f == "auto" || f.empty()) { s.tune = "none"; s.tune_text = f == "tcp" ? "a TCP link: no radio to tune" : "the radio stays where it is"; return; }
		if (training::on()) { s.tune = "none"; s.tune_text = "training mode: no radio"; return; }
		if (tune_policy == "off") { yourself("--dest-tune off"); return; }
		if (tune_policy == "own" && f != "own") { yourself("--dest-tune own: only Signum's own modem's radio is tuned"); return; }
		if (!sched || !sched->rig_configured()) { yourself("no rigctld: --rig-freq, --ptt rig:, --own-rigctld or --sched-rig"); return; }
		if (!sched->standby()) { s.tune = "busy"; s.tune_text = "a link, a transmission or a sync is in progress: the radio is not retuned (tune it to " + k + " after it)"; return; }
		if (sched->entry_running()) { s.tune = "busy"; s.tune_text = "the scheduler is running an entry: the radio is not retuned"; return; }
		if (tj_.on) { s.tune = "busy"; s.tune_text = "the radio is being tuned for " + tj_.peer + ": pick " + s.peer + " again in a moment"; return; }
		const std::string why = sched->user_tune(s.khz, s.mode, s.bw);
		if (!why.empty()) { s.tune = "busy"; s.tune_text = "not tuned: " + why; return; }
		tj_.on = true;
		tj_.peer = s.peer;
		tj_.t0 = mono();
		tj_.khz = s.khz;
		s.tune = "tuning";
		s.tune_text = "tuning the radio to " + k + (s.mode.empty() ? "" : " " + s.mode) + " (" + sched->rig_endpoint() + ")";
		sched_note(s);
		say(s.text());
	}
	void sched_note(St &s)
	{
		const int64_t nx = sched ? sched->next_entry_t() : 0;
		if (nx > 0) s.note = std::string(s.note.empty() ? "" : s.note + "; ") + "the scheduler is on: it moves the radio again at its next entry (" + utc_hhmm(nx) + " UTC)";
	}
	void tuned(bool ok, double khz, const std::string &text)
	{
		if (!tj_.on) return;
		const std::string P = tj_.peer;
		tj_.on = false;
		auto it = st_.find(P);
		if (it != st_.end()) {
			St &s = it->second;
			if (ok) { s.tune = "tuned"; s.tune_text = "radio tuned (rigctld reads " + sched::khz_text(khz) + " kHz" + (text.empty() ? "" : "; " + text) + ")"; }
			else { s.tune = "failed"; s.tune_text = "tuning failed: " + text + " (tune it to " + sched::khz_text(s.khz) + " kHz yourself)"; }
			say(s.text());
			emit(s, "tuned");
		}
		if (held_peer_ == P) {   // the call that waited for it
			const std::string kind = held_kind_;
			held_kind_.clear(); held_peer_.clear();
			std::string why = ok ? (do_call ? do_call(kind, P) : std::string("no call path")) : "not called: tuning the radio failed (" + text + ")";
			if (post) post("{\"type\":\"dest\",\"event\":\"call\",\"data\":{\"peer\":" + jsonm::quote(P) + ",\"kind\":" + jsonm::quote(kind) + ",\"ok\":" + (why.empty() ? "true" : "false") +
			               ",\"text\":" + jsonm::quote(why.empty() ? "calling " + P + " (the radio is tuned)" : why) + "}}");
		}
	}
};

}  // namespace signum
