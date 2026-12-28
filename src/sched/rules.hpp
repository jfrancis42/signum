// rules.hpp: the scheduler's U.S. amateur rule checks (docs/md/schedule.md "The U.S. rule checks"; --rules us, the
// default; --rules none turns them off). My reading of 47 CFR Part 97 as of 2026-12-20, not legal advice. A schedule
// with an error is refused when it is made active; a transmission the check refuses at the moment it is due is
// skipped and logged. Pure: tables and arithmetic only.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "schedule.hpp"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace signum {
namespace sched {

struct Finding {
	std::string entry;                  // the entry's id ("" = the whole schedule)
	std::string level;                  // "error" (refused), "warn", "note"
	std::string rule;                   // "97.221(b)", ...
	std::string text;
};

// What the checks need to know of the station (it may change at run time: checked again when an entry is due).
struct StationParams {
	double sound_hz = 1500;             // SOUNDHz: the sounding's audio centre
	int tune_hz = 1500;                 // TUnetone's tone
	int tune_method = 0;                // 0 auto, 1 tone, 2 radio (TuneTone::Method)
	bool answering = true;              // the station answers calls
};

struct Seg { double lo, hi; };          // kHz
constexpr int kProbeMinEveryMin = 5;    // a probe over an external modem repeats at most this often (per entry)

// RTTY/data band segments (97.305(c)), widest licence class; 902 MHz and up: all of it.
inline const std::vector<Seg> &data_segments()
{
	static const std::vector<Seg> v = {{1800, 2000},     {3500, 3600},     {7000, 7125},     {10100, 10150},   {14000, 14150},
	                                   {18068, 18110},   {21000, 21200},   {24890, 24930},   {28000, 28300},   {50100, 54000},
	                                   {144100, 148000}, {219000, 220000}, {222000, 225000}, {420000, 450000}, {902000, 1e9}};
	return v;
}
// Automatic control of RTTY/data (97.221(b)): the HF segments, and 6 m and up (inside the data segments).
inline const std::vector<Seg> &auto_segments()
{
	static const std::vector<Seg> v = {{3585, 3600},     {7100, 7105},     {10140, 10150},   {14095, 14099.5}, {14100.5, 14112},
	                                   {18105, 18110},   {21090, 21100},   {24925, 24930},   {28120, 28189},   {50100, 54000},
	                                   {144100, 148000}, {219000, 220000}, {222000, 225000}, {420000, 450000}, {902000, 1e9}};
	return v;
}
inline bool inside(const std::vector<Seg> &v, double lo, double hi) { for (const auto &s : v) if (lo >= s.lo && hi <= s.hi) return true; return false; }
inline bool in_60m(double lo, double hi) { return hi >= 5330 && lo <= 5410; }
inline bool any_band(double lo, double hi)   // touches a U.S. amateur allocation at all (for the message)
{
	static const std::vector<Seg> b = {{135.7, 137.8}, {472, 479}, {1800, 2000}, {3500, 4000}, {5330, 5410}, {7000, 7300}, {10100, 10150}, {14000, 14350},
	                                   {18068, 18168}, {21000, 21450}, {24890, 24990}, {28000, 29700}, {50000, 54000}, {144000, 148000}, {219000, 225000},
	                                   {420000, 450000}, {902000, 1e9}};
	for (const auto &s : b) if (hi >= s.lo && lo <= s.hi) return true;
	return false;
}

// The audio an emission occupies, Hz (lo, hi), and its name.
struct Emission { std::string what; double alo, ahi; };
inline Emission emission_sound(const StationParams &p) { return {"the sounding", p.sound_hz - 100, p.sound_hz + 100}; }
inline Emission emission_probe(const StationParams &p) { return {"the ALE probe", p.sound_hz - 100, p.sound_hz + 100}; }   // narrow, as a sounding
inline Emission emission_link() { return {"a link (the sync call and the link after it)", 200, 2800}; }
inline Emission emission_tune(const StationParams &p)
{
	if (p.tune_method == 1) return {"the tuning tone", double(p.tune_hz) - 10, double(p.tune_hz) + 10};
	return {"the tune (the radio's own cycle or the tone)", 0, 3000};   // where a radio puts its tune carrier is not known here
}
// The RF edges (kHz) of an emission at dial `khz`.
inline void rf_edges(double khz, bool lsb, const Emission &e, double &lo, double &hi)
{
	if (lsb) { lo = khz - e.ahi / 1000.0; hi = khz - e.alo / 1000.0; }
	else { lo = khz + e.alo / 1000.0; hi = khz + e.ahi / 1000.0; }
}
inline std::string khz_text(double k) { char b[32]; std::snprintf(b, sizeof b, "%.3f", k); std::string s = b; while (s.back() == '0') s.pop_back(); if (s.back() == '.') s.pop_back(); return s; }

// One emission at one frequency: "" if allowed, else the error (rule, text).
inline bool check_emission(double khz, bool lsb, bool unattended, const Emission &e, bool is_tune, bool is_sound, std::string &rule, std::string &text)
{
	double lo, hi;
	rf_edges(khz, lsb, e, lo, hi);
	const std::string span = khz_text(lo) + "-" + khz_text(hi) + " kHz";
	if (in_60m(lo, hi)) { rule = "97.303(h)"; text = e.what + " at " + span + ": 60 m is channelised with rules of its own; the scheduler does not transmit there"; return false; }
	if (!inside(data_segments(), lo, hi)) {
		rule = any_band(lo, hi) ? "97.305(c)" : "97.301";
		text = e.what + " at " + span + (any_band(lo, hi) ? ": not inside a segment where data emissions are allowed" : ": not inside a U.S. amateur band");
		return false;
	}
	if (!unattended) return true;
	if (is_tune) { rule = "97.221(b)"; text = "an unattended tune: automatic control is for RTTY and data emissions only, and a tune is a carrier"; return false; }
	if (!inside(auto_segments(), lo, hi)) {
		rule = is_sound ? "97.221(b), 97.203(d)" : "97.221(b)";
		text = e.what + " at " + span + ", unattended: automatic control only inside the 97.221(b) segments (e.g. 7100-7105, 14095-14099.5 kHz)" +
		       (is_sound ? std::string("; an HF beacon needs a control operator") : std::string());
		return false;
	}
	return true;
}

// The frequencies a schedule can be on (its entries' own, > 0).
inline std::vector<double> schedule_freqs(const Schedule &s)
{
	std::set<double> f;
	for (const auto &e : s.entries) if (e.on && e.khz > 0 && !excursion(e.action) && !e.external()) f.insert(e.khz);
	return std::vector<double>(f.begin(), f.end());
}

// Every finding for a schedule (rules_us false: only the structural ones, none today).
inline std::vector<Finding> check(const Schedule &s, bool rules_us, const StationParams &p)
{
	std::vector<Finding> out;
	for (const auto &e : s.entries) {   // not a rule: what this build can run (with --rules none too)
		if (!e.on) continue;
		if (!transport_runs(e.transport, e.action)) {
			out.push_back(Finding{e.id, "error", "transport", transport_external(e.transport)
			                          ? "transport " + e.transport + " carries the probe (probe, sound) and qsy in this build, not " + action_name(e.action)
			                          : "transport " + e.transport + " is not in this build"});
			continue;
		}
		if (!e.external()) continue;
		// an external modem or TCP: Signum keys nothing itself; the modem's own connect is the transmission (and its ID the modem's
		// concern), so the band-plan checks below do not apply. What is limited here is the airtime the probes take.
		if (e.tune || e.also_current || e.ale) out.push_back(Finding{e.id, "error", "transport", "tune, also_current and ale are for transport signum-hf; " + e.transport + " is an external modem"});
		if (e.action != Action::QSY) {
			if (e.every_min > 0 && e.every_min < kProbeMinEveryMin) out.push_back(Finding{e.id, "error", "Signum rule", "a probe over " + e.transport + " repeating every " + std::to_string(e.every_min) + " min: at least " + std::to_string(kProbeMinEveryMin) + " min apart (each one is a connect, and its airtime is the modem's)"});
			if (transport_kinds(e.transport).front() != "internet" && transport_kinds(e.transport).front() != "rf-ip" && transport_kinds(e.transport).front() != "lan" && e.transport != "tcp")
				out.push_back(Finding{e.id, "note", "97.119", "a probe over " + e.transport + " is that modem's own connect: the station identification is the modem's (VARA, ARDOP, AX.25 and PACTOR identify themselves); Signum sends nothing else"});
		}
	}
	if (!rules_us) return out;
	const std::vector<double> freqs = schedule_freqs(s);
	auto add = [&](const std::string &id, const char *lvl, const std::string &rule, const std::string &text) { out.push_back(Finding{id, lvl, rule, text}); };
	for (const auto &e : s.entries) {
		if (!e.on || e.external()) continue;
		const bool un = !e.attended;
		std::vector<std::pair<std::string, std::string>> errs;   // (rule, text)
		auto at = [&](double khz, bool also_fixed) {
			std::string r, t;
			if (e.tune && khz > 0 && !check_emission(khz, e.lsb(), un, emission_tune(p), true, false, r, t)) errs.push_back({r, t});
			if (e.action == Action::SOUND && !check_emission(khz, e.lsb(), un, emission_sound(p), false, true, r, t)) errs.push_back({r, t});
			if (e.action == Action::SYNC && !check_emission(khz, e.lsb(), un, emission_link(), false, false, r, t)) errs.push_back({r, t});
			if (e.action == Action::PROBE && !check_emission(khz, e.lsb(), un, emission_probe(p), false, false, r, t)) errs.push_back({r, t});
			(void)also_fixed;
		};
		if (e.khz > 0) {
			at(e.khz, true);
			for (const auto &x : errs) add(e.id, "error", x.first, x.second);
		} else if (transmits(e.action)) {
			// on the current scheduled frequency: every frequency the schedule can be on
			if (freqs.empty()) {
				if (rules_us) add(e.id, "warn", "97.305(c)", std::string("no frequency of its own and none in the schedule: checked against the radio's frequency when it runs"));
			} else {
				std::vector<std::string> bad;
				size_t okn = 0;
				std::string rule1, text1;
				for (double f : freqs) {
					errs.clear();
					at(f, false);
					if (errs.empty()) okn++;
					else { bad.push_back(khz_text(f)); if (rule1.empty()) { rule1 = errs[0].first; text1 = errs[0].second; } }
				}
				if (okn == 0) add(e.id, "error", rule1, text1 + " (on every frequency this schedule uses)");
				else if (!bad.empty()) {
					std::string l;
					for (auto &b : bad) l += (l.empty() ? "" : ", ") + b;
					add(e.id, "warn", rule1, "on the current scheduled frequency: not allowed when that is " + l + " kHz (" + text1 + "); skipped then");
				}
			}
			if (e.also_current) {}
		}
		if (e.action == Action::SYNC && e.also_current && e.khz > 0 && un) {
			for (double f : freqs) {
				std::string r, t;
				if (!check_emission(f, e.lsb(), un, emission_link(), false, false, r, t)) { add(e.id, "warn", r, "also_current: the call on the current scheduled frequency is skipped when that is " + khz_text(f) + " kHz"); break; }
			}
		}
		// unattended soundings: the station must answer calls (checked when due) and soundings are sparse
		if (e.action == Action::SOUND && un) add(e.id, "note", "97.221(b)", "unattended sounding: sent only while the station answers calls (it invites a call)");
		if ((e.action == Action::QSY || e.action == Action::LISTEN) && un && p.answering && e.khz > 0) {
			Emission ans = emission_link();
			double lo, hi;
			rf_edges(e.khz, e.lsb(), ans, lo, hi);
			if (!inside(auto_segments(), lo, hi))
				add(e.id, "warn", "97.221(c)", "unattended listening at " + khz_text(e.khz) + " kHz while the station answers calls: an automatic station may answer outside the 97.221(b) segments only at 500 Hz or less, and Signum's links are wider");
		}
		if (e.action == Action::SOUND && e.khz > 0 && e.khz < 28200) add(e.id, "note", "97.203(c)", "a sounding is a beacon: 100 W PEP at most (the scheduler cannot measure watts)");
		if (e.tune && (e.action == Action::QSY || e.action == Action::LISTEN)) add(e.id, "note", "97.119", "the tune is followed by the CW ID");
	}
	// unattended soundings: at most one per channel per 15 minutes (Signum's rule), over the whole schedule
	std::map<double, std::vector<int64_t>> per;
	for (const auto &e : s.entries) {
		if (!e.on || e.attended || e.action != Action::SOUND || e.external()) continue;
		std::vector<int64_t> v;
		for (int64_t d = 0; d < 14; d++) e.occurrences(20000 + d, v);   // two weeks from a Monday-free fixed day: every weekday pattern seen
		auto &w = per[e.khz];
		w.insert(w.end(), v.begin(), v.end());
	}
	for (auto &kv : per) {
		auto &v = kv.second;
		std::sort(v.begin(), v.end());
		for (size_t i = 1; i < v.size(); i++)
			if (v[i] - v[i - 1] < 15 * 60) {
				std::string ids;
				for (const auto &e : s.entries) if (e.on && !e.attended && e.action == Action::SOUND && !e.external() && e.khz == kv.first) ids += (ids.empty() ? "" : ",") + e.id;
				add(ids, "error", "Signum rule", "unattended soundings on " + (kv.first > 0 ? khz_text(kv.first) + " kHz" : std::string("the current frequency")) +
				                                 " less than 15 minutes apart (at most one per channel per 15 minutes)");
				break;
			}
	}
	return out;
}
inline bool has_error(const std::vector<Finding> &f) { for (const auto &x : f) if (x.level == "error") return true; return false; }

// At the moment an entry is due: may its transmission (and tune) go out at `khz` (the frequency actually set)?
// present: the operator's presence is confirmed (attended), or the operator ran it by hand. "" = yes, else why not
// (rule: the rule).
inline std::string check_now(const Entry &e, double khz, bool rules_us, bool present, bool by_hand, const StationParams &p, std::string &rule)
{
	rule.clear();
	const bool tx = transmits(e.action) || e.tune;
	if (!tx) return "";
	if (e.attended && !present && !by_hand) { rule = "97.109(b), 97.203(d)"; return "attended entry and no operator presence confirmed: nothing sent (press I am here, or SCHED PRESENT)"; }
	if (e.external()) return "";   // an external modem's own connect: its identification and its band are the modem's and the operator's (docs/md/sounding.md)
	if (!rules_us) return "";   // --rules none: the operator answers for it (also on a frequency not known here)
	if (khz <= 0) { rule = "97.305(c)"; return "the radio's frequency is not known (no rigctld): nothing is sent on an unknown frequency"; }
	const bool un = !e.attended && !by_hand;
	std::string t;
	if (e.tune && !check_emission(khz, e.lsb(), un, emission_tune(p), true, false, rule, t)) return t;
	if (e.action == Action::SOUND && !check_emission(khz, e.lsb(), un, emission_sound(p), false, true, rule, t)) return t;
	if (e.action == Action::SYNC && !check_emission(khz, e.lsb(), un, emission_link(), false, false, rule, t)) return t;
	if (e.action == Action::PROBE && !check_emission(khz, e.lsb(), un, emission_probe(p), false, false, rule, t)) return t;
	if (e.action == Action::SOUND && un && !p.answering) { rule = "97.221(b)"; return "unattended sounding while the station does not answer calls: a sounding invites a call"; }
	return "";
}

inline std::string findings_json(const std::vector<Finding> &v)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++)
		j += std::string(i ? "," : "") + "{\"entry\":" + jsonm::quote(v[i].entry) + ",\"level\":" + jsonm::quote(v[i].level) + ",\"rule\":" + jsonm::quote(v[i].rule) +
		     ",\"text\":" + jsonm::quote(v[i].text) + "}";
	return j + "]";
}
inline std::string findings_text(const std::vector<Finding> &v, bool errors_only)
{
	std::string s;
	for (const auto &f : v)
		if (!errors_only || f.level == "error") s += (s.empty() ? "" : "; ") + (f.entry.empty() ? std::string() : f.entry + ": ") + f.text + (f.rule.empty() ? "" : " [" + f.rule + "]");
	return s;
}

}  // namespace sched
}  // namespace signum
