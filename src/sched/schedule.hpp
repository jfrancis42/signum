// schedule.hpp: the scheduler's schedule (docs/md/schedule.md): entries by UTC time, the time logic (when an
// entry is due), the JSON file format (signum-schedule, version 1) and the structural checks. Pure: no files, no
// clock, no radio (sched_iface.hpp runs it; rules.hpp holds the U.S. rule checks).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../util/json_mini.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace signum {
namespace sched {

constexpr const char *kFormat = "signum-schedule";
constexpr int kVersion = 1;
constexpr int64_t kDay = 86400;

// ---- UTC calendar (no time zone, no libc state) ----
inline int64_t days_from_civil(int y, int m, int d)   // days since 1970-01-01 (H. Hinnant's algorithm)
{
	y -= m <= 2;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const int64_t yoe = y - era * 400;
	const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}
inline void civil_from_days(int64_t z, int &y, int &m, int &d)
{
	z += 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const int64_t doe = z - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const int64_t mp = (5 * doy + 2) / 153;
	d = int(doy - (153 * mp + 2) / 5 + 1);
	m = int(mp < 10 ? mp + 3 : mp - 9);
	y = int(yoe + era * 400 + (m <= 2));
}
inline int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
inline int weekday(int64_t day) { return int(((day % 7) + 11) % 7); }   // 0 = Sunday (day 0, 1970-01-01, was a Thursday)
inline const char *const *weekday_names() { static const char *const n[7] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"}; return n; }

// "HH:MM" or "HH:MM:SS" -> seconds of the day; -1 if not that. "24:00" is allowed (the end of the day) when end_ok.
inline int parse_hms(const std::string &s, bool end_ok = false)
{
	int h = 0, m = 0, sec = 0;
	char x = 0;
	const int k = std::sscanf(s.c_str(), "%d:%d:%d%c", &h, &m, &sec, &x);
	if (k != 2 && k != 3) return -1;
	if (s.size() != (k == 2 ? 5u : 8u) || s[2] != ':' || (k == 3 && s[5] != ':')) return -1;
	if (m < 0 || m > 59 || sec < 0 || sec > 59 || h < 0) return -1;
	if (h == 24 && m == 0 && sec == 0 && end_ok) return 86400;
	if (h > 23) return -1;
	return h * 3600 + m * 60 + sec;
}
inline std::string fmt_hms(int s)
{
	char b[16];
	if (s % 60) std::snprintf(b, sizeof b, "%02d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
	else std::snprintf(b, sizeof b, "%02d:%02d", s / 3600, s / 60 % 60);
	return b;
}
inline std::string fmt_utc(int64_t t)   // "2026-12-20 14:05:00Z"
{
	int y, m, d;
	const int64_t day = floor_div(t, kDay);
	civil_from_days(day, y, m, d);
	const int s = int(t - day * kDay);
	char b[40];
	std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02dZ", y, m, d, s / 3600, s / 60 % 60, s % 60);
	return b;
}

// ---- the days an entry runs on ----
struct Days {
	enum Kind { DAILY, WEEKDAYS, DATE } kind = DAILY;
	unsigned mask = 0x7F;               // WEEKDAYS: bit w = weekday w (0 = Sunday)
	int64_t date = 0;                   // DATE: days since 1970-01-01
	bool matches(int64_t day) const
	{
		if (kind == DAILY) return true;
		if (kind == DATE) return day == date;
		return (mask >> weekday(day)) & 1u;
	}
	static bool parse(std::string s, Days &out)
	{
		for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
		s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
		if (s.empty() || s == "daily") { out = Days{}; return true; }
		int y, m, d;
		char x = 0;
		if (s.size() == 10 && s[4] == '-' && s[7] == '-' && std::sscanf(s.c_str(), "%4d-%2d-%2d%c", &y, &m, &d, &x) == 3) {
			if (y < 2000 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31) return false;
			int yy, mm, dd;
			const int64_t z = days_from_civil(y, m, d);
			civil_from_days(z, yy, mm, dd);
			if (dd != d) return false;   // 2026-02-30
			out = Days{};
			out.kind = DATE;
			out.date = z;
			return true;
		}
		unsigned mask = 0;
		size_t a = 0;
		while (a <= s.size()) {
			size_t b = s.find(',', a);
			if (b == std::string::npos) b = s.size();
			const std::string w = s.substr(a, b - a);
			int k = -1;
			for (int i = 0; i < 7; i++) if (w == weekday_names()[i]) k = i;
			if (w == "weekdays") mask |= 0x3E;
			else if (w == "weekends") mask |= 0x41;
			else if (k < 0) return false;
			else mask |= 1u << k;
			a = b + 1;
		}
		if (!mask) return false;
		out = Days{};
		out.kind = mask == 0x7F ? DAILY : WEEKDAYS;
		out.mask = mask;
		return true;
	}
	std::string text() const
	{
		if (kind == DAILY) return "daily";
		if (kind == DATE) { int y, m, d; civil_from_days(date, y, m, d); char b[16]; std::snprintf(b, sizeof b, "%04d-%02d-%02d", y, m, d); return b; }
		std::string s;
		for (int i = 1; i <= 7; i++) if ((mask >> (i % 7)) & 1u) s += (s.empty() ? "" : ",") + std::string(weekday_names()[i % 7]);   // mon first
		return s;
	}
};

enum class Action { QSY, SOUND, LISTEN, SYNC, PROBE };
inline const char *action_name(Action a) { return a == Action::QSY ? "qsy" : a == Action::SOUND ? "sound" : a == Action::LISTEN ? "listen" : a == Action::PROBE ? "probe" : "sync"; }
inline bool parse_action(const std::string &s, Action &a)
{
	if (s == "qsy") a = Action::QSY; else if (s == "sound") a = Action::SOUND; else if (s == "listen") a = Action::LISTEN; else if (s == "sync") a = Action::SYNC; else if (s == "probe") a = Action::PROBE;
	else return false;
	return true;
}
inline bool transmits(Action a) { return a == Action::SOUND || a == Action::SYNC || a == Action::PROBE; }
// an entry with a frequency of its own that goes back after (a sync or a probe there is an excursion)
inline bool excursion(Action a) { return a == Action::SYNC || a == Action::PROBE; }

// Transports (docs/md/schedule.md "Transports"): the names a schedule may carry. signum-hf is Signum's own modem. The
// others are external modems and TCP, which this build runs for the connectivity probe (`sound` and `probe` entries,
// docs/md/sounding.md "Probes over external modems and IP") and for `qsy`; they stand for these address-book kinds
// (transport.hpp): the probe calls the station over the first of them it has a way for.
inline const std::vector<std::string> &transport_kinds(const std::string &t)
{
	static const std::vector<std::string> none, vfm = {"vara-fm"}, vhf = {"vara-hf"}, ardop = {"ardop"}, pac = {"pactor"}, ax = {"ax25", "kiss"}, kiss = {"kiss"},
	                                      ip = {"lan", "internet", "rf-ip"}, lan = {"lan"}, inet = {"internet"}, rfip = {"rf-ip"};
	if (t == "vara-fm") return vfm;
	if (t == "vara-hf") return vhf;
	if (t == "ardop") return ardop;
	if (t == "robust-packet" || t == "pactor") return pac;
	if (t == "ax25-1200" || t == "ax25-9600" || t == "ax25") return ax;
	if (t == "kiss") return kiss;
	if (t == "tcp") return ip;
	if (t == "lan") return lan;
	if (t == "internet") return inet;
	if (t == "rf-ip") return rfip;
	return none;
}
inline bool transport_external(const std::string &t) { return !transport_kinds(t).empty(); }
inline bool transport_known(const std::string &t) { return t == "signum-hf" || transport_external(t); }
inline bool transport_here(const std::string &t) { return t == "signum-hf"; }
// may an entry of this action run over this transport in this build? (external: the probe, and moving the radio)
inline bool transport_runs(const std::string &t, Action a)
{
	return transport_here(t) || (transport_external(t) && (a == Action::SOUND || a == Action::PROBE || a == Action::QSY));
}
// the stations a `peer` field of a probe or sounding over an external transport names: CALL, @LABEL or * (every station
// the transport has a way for); empty = all of them
inline std::vector<std::string> peer_tokens(const std::string &peer)
{
	std::vector<std::string> v;
	std::string cur;
	for (char c : peer + ",") {
		if (c == ',' || c == ' ' || c == ';') { if (!cur.empty()) v.push_back(cur); cur.clear(); }
		else cur += char(std::toupper(static_cast<unsigned char>(c)));
	}
	return v;
}

struct Entry {
	std::string id;                     // 1-16 of A-Z a-z 0-9 _ -
	bool on = true;
	Days days;
	int at = 0;                         // seconds of the UTC day
	int every_min = 0;                  // 0: once at `at`
	int until = -1;                     // seconds of the day; -1: the end of the day
	double khz = 0;                     // 0: sound/sync on the current scheduled frequency
	std::string mode;                   // Hamlib MODE[:PASSBAND] ("" = leave)
	int power = 0;                      // RF POWER % (0 = leave)
	bool tune = false;
	Action action = Action::QSY;
	std::string peer;                   // sync
	std::string chan;                   // channel id (sounding, chart)
	// the link's transport (docs/md/schedule.md "Transports"): the model is transport-neutral; this build runs
	// only "signum-hf" (the built-in PACTOR/GQTor modem, the default). The other names are reserved for links still
	// to come and are refused at activation until they exist. A sync entry names the station; the system picks
	// how to reach it.
	std::string transport = "signum-hf";
	bool also_current = false;          // sync: try the current scheduled frequency if the call here fails
	bool ale = false;                   // sync: choose the channel by ALE (docs/md/ale.md): khz is ignored
	bool attended = true;               // control: attended (presence needed to transmit) or unattended (automatic)
	int grace_min = 5;                  // how long a due entry may wait for a link to end
	std::string note;

	bool external() const { return transport_external(transport); }   // an external modem or TCP: the probe, not Signum's own modem
	bool lsb() const { std::string m = mode; for (auto &c : m) c = char(std::toupper(static_cast<unsigned char>(c))); return m.find("LSB") != std::string::npos; }

	// The occurrences on UTC day `day` (absolute Unix times), in order. A window past midnight (until <= at) runs
	// into the next day: its later times belong to the day it started.
	void occurrences(int64_t day, std::vector<int64_t> &out) const
	{
		if (!days.matches(day)) return;
		const int64_t base = day * kDay;
		if (every_min <= 0) { out.push_back(base + at); return; }
		int64_t end = until < 0 ? kDay : until;
		if (end <= at) end += kDay;
		for (int64_t s = at; s < end; s += int64_t(every_min) * 60) out.push_back(base + s);
	}
	// The first occurrence strictly after t; -1 if none in the next 8 days (or a one-off already past).
	int64_t next_after(int64_t t) const
	{
		const int64_t d0 = floor_div(t, kDay);
		std::vector<int64_t> v;
		for (int64_t d = d0 - 1; d <= d0 + 8; d++) {
			v.clear();
			occurrences(d, v);
			for (int64_t x : v) if (x > t) return x;
		}
		return -1;
	}
	// Every occurrence in (t0, t1] (bounded: at most 8 days back).
	std::vector<int64_t> due(int64_t t0, int64_t t1) const
	{
		std::vector<int64_t> r, v;
		if (t1 <= t0) return r;
		t0 = std::max(t0, t1 - 8 * kDay);
		for (int64_t d = floor_div(t0, kDay) - 1; d <= floor_div(t1, kDay); d++) {
			v.clear();
			occurrences(d, v);
			for (int64_t x : v) if (x > t0 && x <= t1) r.push_back(x);
		}
		std::sort(r.begin(), r.end());
		return r;
	}
};

struct Schedule {
	std::string name, owner, note;
	long rev = 1;
	int64_t updated = 0;
	std::vector<Entry> entries;
	std::string id() const { return owner + "-" + name; }
	const Entry *find(const std::string &eid) const { for (const auto &e : entries) if (e.id == eid) return &e; return nullptr; }
};

// ---- names ----
inline bool name_ok(const std::string &s, size_t max)
{
	if (s.empty() || s.size() > max) return false;
	for (char c : s) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-')) return false;
	return true;
}
inline bool call_ok(const std::string &c)   // a call sign with an optional -SSID: A-Z 0-9 /, at least one letter (no digit
                                            // needed: tactical and test calls like TESTA are calls everywhere else in Signum)
{
	if (c.empty() || c.size() > 12) return false;
	bool l = false, d = false;
	const size_t dash = c.find('-');
	const std::string base = c.substr(0, dash);
	for (char x : base) {
		if (x >= 'A' && x <= 'Z') l = true;
		else if (x >= '0' && x <= '9') d = true;
		else if (x != '/') return false;
	}
	if (dash != std::string::npos) {
		const std::string ssid = c.substr(dash + 1);
		if (ssid.empty() || ssid.size() > 2) return false;
		for (char x : ssid) if (x < '0' || x > '9') return false;
	}
	(void)d;
	return l;
}
inline bool chan_ok(const std::string &c)
{
	if (c.size() > 4) return false;
	for (char x : c) if (!((x >= 'A' && x <= 'Z') || (x >= '0' && x <= '9') || x == '.' || x == '-')) return false;
	return true;
}
inline bool mode_ok(const std::string &m)   // MODE[:PASSBAND], as --rig-mode
{
	if (m.empty()) return true;
	const size_t c = m.find(':');
	const std::string mo = m.substr(0, c);
	if (mo.empty() || mo.size() > 12) return false;
	for (char x : mo) if (!(std::isalnum(static_cast<unsigned char>(x)) || x == '-')) return false;
	if (c != std::string::npos) {
		const std::string p = m.substr(c + 1);
		if (p.empty() || p.size() > 5) return false;
		for (char x : p) if (x < '0' || x > '9') return false;
		if (std::atoi(p.c_str()) > 20000) return false;
	}
	return true;
}
inline bool ascii_ok(const std::string &s, size_t max)   // plain printable ASCII (amateur default: plain text)
{
	if (s.size() > max) return false;
	for (unsigned char c : s) if (c < 0x20 || c > 0x7E) return false;
	return true;
}
inline std::string upper(std::string s) { for (auto &c : s) c = char(std::toupper(static_cast<unsigned char>(c))); return s; }

// ---- JSON ----
inline std::string num_text(double v) { char b[32]; std::snprintf(b, sizeof b, "%.10g", v); return b; }

inline std::string entry_json(const Entry &e)
{
	std::string j = "{\"id\":" + jsonm::quote(e.id) + ",\"on\":" + (e.on ? "true" : "false") + ",\"days\":" + jsonm::quote(e.days.text()) +
	                ",\"at\":" + jsonm::quote(fmt_hms(e.at)) + ",\"every\":" + std::to_string(e.every_min) +
	                ",\"until\":" + jsonm::quote(e.until < 0 ? std::string() : fmt_hms(e.until)) + ",\"khz\":" + num_text(e.khz) +
	                ",\"mode\":" + jsonm::quote(e.mode) + ",\"power\":" + std::to_string(e.power) + ",\"tune\":" + (e.tune ? "true" : "false") +
	                ",\"action\":\"" + action_name(e.action) + "\",\"peer\":" + jsonm::quote(e.peer) + ",\"chan\":" + jsonm::quote(e.chan) + ",\"transport\":" + jsonm::quote(e.transport) +
	                ",\"also_current\":" + (e.also_current ? "true" : "false") + (e.ale ? ",\"ale\":true" : "") + ",\"control\":\"" + (e.attended ? "attended" : "unattended") +
	                "\",\"grace\":" + std::to_string(e.grace_min);
	if (!e.note.empty()) j += ",\"note\":" + jsonm::quote(e.note);
	return j + "}";
}

inline std::string to_json(const Schedule &s)
{
	std::string j = std::string("{\"format\":\"") + kFormat + "\",\"version\":" + std::to_string(kVersion) + ",\"name\":" + jsonm::quote(s.name) +
	                ",\"owner\":" + jsonm::quote(s.owner) + ",\"rev\":" + std::to_string(s.rev) + ",\"updated\":" + std::to_string((long long)s.updated) +
	                ",\"note\":" + jsonm::quote(s.note) + ",\"entries\":[";
	for (size_t i = 0; i < s.entries.size(); i++) j += std::string(i ? ",\n " : "\n ") + entry_json(s.entries[i]);
	return j + "]}\n";
}

// One entry from JSON; false with `why`.
inline bool entry_from(const jsonm::Value &v, Entry &e, std::string &why)
{
	if (v.kind != jsonm::Value::OBJ) { why = "an entry is not an object"; return false; }
	auto b = [&](const char *k, bool def) { const jsonm::Value *x = v.get(k); return x ? (x->kind == jsonm::Value::BOOL ? x->b : x->kind == jsonm::Value::NUM ? x->n != 0 : def) : def; };
	e = Entry{};
	e.id = v.str("id");
	if (!name_ok(e.id, 16)) { why = "entry id \"" + e.id + "\": 1-16 of A-Z a-z 0-9 _ -"; return false; }
	const std::string pre = "entry " + e.id + ": ";
	e.on = b("on", true);
	if (!Days::parse(v.str("days", "daily"), e.days)) { why = pre + "days \"" + v.str("days") + "\": daily, weekdays (mon,wed,...) or a date YYYY-MM-DD"; return false; }
	e.at = parse_hms(v.str("at"));
	if (e.at < 0) { why = pre + "at \"" + v.str("at") + "\": HH:MM or HH:MM:SS (UTC)"; return false; }
	const double ev = v.num("every", 0);
	if (ev < 0 || ev > 1440 || ev != std::floor(ev)) { why = pre + "every: whole minutes, 0-1440"; return false; }
	e.every_min = int(ev);
	const std::string u = v.str("until");
	if (!u.empty()) { e.until = parse_hms(u, true); if (e.until < 0) { why = pre + "until \"" + u + "\": HH:MM (UTC) or empty"; return false; } }
	e.khz = v.num("khz", 0);
	if (!(e.khz >= 0) || e.khz > 10000000) { why = pre + "khz out of range"; return false; }
	e.mode = v.str("mode");
	if (!mode_ok(e.mode)) { why = pre + "mode \"" + e.mode + "\": a Hamlib mode, MODE[:PASSBAND] (PKTUSB:3000)"; return false; }
	const double p = v.num("power", 0);
	if (p < 0 || p > 100 || p != std::floor(p)) { why = pre + "power: RF POWER %, 1-100 (0 = leave it)"; return false; }
	e.power = int(p);
	e.tune = b("tune", false);
	if (!parse_action(v.str("action", "qsy"), e.action)) { why = pre + "action \"" + v.str("action") + "\": qsy, sound, listen, sync or probe"; return false; }
	e.peer = upper(v.str("peer"));
	e.chan = upper(v.str("chan"));
	if (!chan_ok(e.chan)) { why = pre + "chan \"" + e.chan + "\": up to 4 of A-Z 0-9 . -"; return false; }
	e.transport = v.str("transport", "signum-hf");
	if (e.transport.empty()) e.transport = "signum-hf";
	if (!transport_known(e.transport)) { why = pre + "transport \"" + e.transport + "\": signum-hf, vara-fm, vara-hf, ardop, ax25-1200, ax25-9600, robust-packet (pactor), kiss, tcp (internet, rf-ip)"; return false; }
	e.also_current = b("also_current", false);
	e.ale = b("ale", false);
	const std::string ctl = v.str("control", "attended");
	if (ctl != "attended" && ctl != "unattended") { why = pre + "control: attended or unattended"; return false; }
	e.attended = ctl == "attended";
	const double g = v.num("grace", 5);
	if (g < 0 || g > 120 || g != std::floor(g)) { why = pre + "grace: whole minutes, 0-120"; return false; }
	e.grace_min = int(g);
	e.note = v.str("note");
	if (!ascii_ok(e.note, 200)) { why = pre + "note: up to 200 printable ASCII characters"; return false; }
	if ((e.action == Action::QSY || e.action == Action::LISTEN) && e.khz <= 0) { why = pre + std::string(action_name(e.action)) + " needs a frequency (khz)"; return false; }
	if (e.action == Action::SYNC && !call_ok(e.peer)) { why = pre + "sync needs the call sign of the station to call (peer)"; return false; }
	if (e.external() && (e.action == Action::SOUND || e.action == Action::PROBE)) {
		// over an external modem or TCP: the stations to probe, a list (CALL, @LABEL, *); none = every station the transport has a way for
		for (const std::string &t : peer_tokens(e.peer))
			if (!(t == "*" || (t.size() > 1 && t[0] == '@' && name_ok(t.substr(1), 24)) || call_ok(t))) { why = pre + "peer \"" + t + "\": a call sign, @LABEL or * (a list is separated by commas)"; return false; }
		if (e.peer.size() > 200) { why = pre + "peer: up to 200 characters"; return false; }
	} else if (e.action == Action::PROBE && !call_ok(e.peer)) { why = pre + "probe needs the call sign of the station to probe (peer)"; return false; }
	else if (e.action != Action::SYNC && e.action != Action::PROBE && !e.peer.empty()) { why = pre + "peer is for sync and probe only (and sound over an external transport)"; return false; }
	if (e.also_current && e.action != Action::SYNC) { why = pre + "also_current is for sync only"; return false; }
	if (e.ale && e.action != Action::SYNC) { why = pre + "ale is for sync only"; return false; }
	if (e.ale && e.khz > 0) { why = pre + "ale chooses the frequency: leave khz 0"; return false; }
	if (e.every_min == 0 && e.until >= 0) { why = pre + "until needs every (repeat every N minutes)"; return false; }
	return true;
}

// A schedule from its JSON text; false with `why` (an unknown format or version is refused: never guessed).
inline bool from_json(const std::string &text, Schedule &s, std::string &why)
{
	jsonm::Value v;
	if (text.size() > 256 * 1024) { why = "too large (256 KB at most)"; return false; }
	if (!jsonm::parse(text, v) || v.kind != jsonm::Value::OBJ) { why = "not a JSON object"; return false; }
	if (v.str("format") != kFormat) { why = "not a Signum schedule (format \"" + v.str("format") + "\")"; return false; }
	const double ver = v.num("version", -1);
	if (ver != kVersion) { why = "schedule format version " + num_text(ver) + ": this Signum reads version " + std::to_string(kVersion); return false; }
	s = Schedule{};
	s.name = v.str("name");
	if (!name_ok(s.name, 32)) { why = "name \"" + s.name + "\": 1-32 of A-Z a-z 0-9 _ -"; return false; }
	s.owner = upper(v.str("owner"));
	if (!call_ok(s.owner)) { why = "owner \"" + s.owner + "\": a call sign"; return false; }
	const double r = v.num("rev", 1);
	if (r < 1 || r > 1e12 || r != std::floor(r)) { why = "rev: a whole number from 1"; return false; }
	s.rev = long(r);
	s.updated = int64_t(v.num("updated", 0));
	s.note = v.str("note");
	if (!ascii_ok(s.note, 400)) { why = "note: up to 400 printable ASCII characters"; return false; }
	const jsonm::Value *ea = v.get("entries");
	if (!ea || ea->kind != jsonm::Value::ARR) { why = "no entries list"; return false; }
	if (ea->a.size() > 500) { why = "500 entries at most"; return false; }
	for (const auto &x : ea->a) {
		Entry e;
		if (!entry_from(x, e, why)) return false;
		for (const auto &o : s.entries) if (o.id == e.id) { why = "entry id " + e.id + " is used twice"; return false; }
		s.entries.push_back(std::move(e));
	}
	return true;
}

// The next due occurrence over a whole schedule (enabled entries): its time and entry index, or -1.
inline int64_t next_due(const Schedule &s, int64_t t, int &which)
{
	int64_t best = -1;
	which = -1;
	for (size_t i = 0; i < s.entries.size(); i++) {
		if (!s.entries[i].on) continue;
		const int64_t x = s.entries[i].next_after(t);
		if (x >= 0 && (best < 0 || x < best)) { best = x; which = int(i); }
	}
	return best;
}

// Where the schedule keeps the station, by UTC time of day (docs/md/nodes.md "The watch plan", schedule.md "It feeds
// the map"): from each qsy, listen or sound entry with a frequency of its own until the next one (a sync or probe
// with a frequency is an excursion and goes back: not counted), over the 7 UTC days from the start of `now`'s day.
// One span per entry and time of day, the days it holds on as a weekday mask (or the date, for a one-off entry); a
// span that runs to 24:00 and goes on at 00:00 the next day is one span past midnight (to < from). Bounded: an entry
// gives at most 7 spans.
struct Span {
	size_t entry = 0;                    // index in s.entries
	int from = 0, to = 86400;            // seconds of the UTC day; to < from: past midnight
	Days days;
};
inline std::vector<Span> sit_spans(const Schedule &s, int64_t now)
{
	struct Ev { int64_t t; size_t i; };
	std::vector<Ev> ev;
	const int64_t d0 = floor_div(now, kDay), w0 = d0 * kDay, w1 = w0 + 7 * kDay;
	auto sets = [](const Entry &e) { return e.on && e.khz > 0 && (e.action == Action::QSY || e.action == Action::LISTEN || e.action == Action::SOUND); };
	std::vector<int64_t> v;
	for (size_t i = 0; i < s.entries.size(); i++) {
		if (!sets(s.entries[i])) continue;
		for (int64_t d = d0 - 8; d < d0 + 7; d++) { v.clear(); s.entries[i].occurrences(d, v); for (int64_t t : v) if (t < w1) ev.push_back({t, i}); }
	}
	std::stable_sort(ev.begin(), ev.end(), [](const Ev &a, const Ev &b) { return a.t != b.t ? a.t < b.t : a.i < b.i; });
	// pieces within one day: (day, from, to, entry); entries due at the same time run in order, the last one stays
	struct Piece { int64_t day; int from, to; size_t i; };
	std::vector<Piece> pc;
	long cur = -1;
	int64_t since = w0;
	size_t k = 0;
	for (; k < ev.size() && ev[k].t <= w0; k++) cur = long(ev[k].i);
	auto cut = [&](int64_t a, int64_t b, long i) {   // [a, b) held by entry i, split at midnights
		if (i < 0) return;
		while (a < b) {
			const int64_t day = floor_div(a, kDay), end = std::min(b, (day + 1) * kDay);
			if (!pc.empty() && pc.back().i == size_t(i) && pc.back().day == day && day * kDay + pc.back().to == a) pc.back().to = int(end - day * kDay);
			else pc.push_back({day, int(a - day * kDay), int(end - day * kDay), size_t(i)});
			a = end;
		}
	};
	for (; k < ev.size(); k++) {
		if (long(ev[k].i) == cur) continue;
		cut(since, ev[k].t, cur);
		since = ev[k].t;
		cur = long(ev[k].i);
	}
	cut(since, w1, cur);
	// the same entry and times on several days: one span with those days
	std::vector<Span> out;
	std::vector<bool> used(pc.size(), false);
	for (size_t a = 0; a < pc.size(); a++) {
		if (used[a]) continue;
		const Entry &e = s.entries[pc[a].i];
		Span sp;
		sp.entry = pc[a].i;
		sp.from = pc[a].from;
		sp.to = pc[a].to;
		if (e.days.kind == Days::DATE) { sp.days.kind = Days::DATE; sp.days.date = pc[a].day; used[a] = true; out.push_back(sp); continue; }
		unsigned mask = 0;
		for (size_t b = a; b < pc.size(); b++)
			if (!used[b] && pc[b].i == pc[a].i && pc[b].from == pc[a].from && pc[b].to == pc[a].to) { mask |= 1u << weekday(pc[b].day); used[b] = true; }
		sp.days.kind = mask == 0x7F ? Days::DAILY : Days::WEEKDAYS;
		sp.days.mask = mask;
		out.push_back(sp);
	}
	// a span to 24:00 that goes on at 00:00 the day after (the same entry): one span past midnight
	auto next_days = [](const Days &d) { Days n = d; if (d.kind == Days::DATE) n.date++; else if (d.kind == Days::WEEKDAYS) n.mask = ((d.mask << 1) | (d.mask >> 6)) & 0x7F; return n; };
	for (size_t a = 0; a < out.size(); a++) {
		if (out[a].to != 86400 || out[a].from == 0) continue;
		const Days want = next_days(out[a].days);
		for (size_t b = 0; b < out.size(); b++) {
			if (b == a || out[b].entry != out[a].entry || out[b].from != 0 || out[b].to == 86400 || out[b].to >= out[a].from) continue;
			if (out[b].days.kind != want.kind || (want.kind == Days::DATE ? out[b].days.date != want.date : out[b].days.mask != want.mask)) continue;
			out[a].to = out[b].to;
			out.erase(out.begin() + long(b));
			if (b < a) a--;
			break;
		}
	}
	// in a fixed order (by entry, then time of day), not the order of the week as it falls from today: the node
	// record's body then stays the same from day to day, and its daily renewal is the envelope alone
	std::sort(out.begin(), out.end(), [](const Span &x, const Span &y) {
		if (x.entry != y.entry) return x.entry < y.entry;
		if (x.from != y.from) return x.from < y.from;
		if (x.days.kind != y.days.kind) return x.days.kind < y.days.kind;
		return x.days.kind == Days::DATE ? x.days.date < y.days.date : x.days.mask < y.days.mask;
	});
	return out;
}

}  // namespace sched
}  // namespace signum
