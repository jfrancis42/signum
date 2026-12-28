// stations.hpp: the other stations' positions and how we hear them (docs/md/position.md): positions their soundings
// carried, positions the operator entered by hand (with a label), and the map's list of stations with a status from
// the channel chart (src/sched/lqa.hpp). Kept in $XDG_STATE_HOME/signum/positions.json (format signum-positions v1).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "lqa.hpp"
#include "schedule.hpp"
#include "../util/position.hpp"
#include "../util/json_mini.hpp"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace signum {
namespace sched {

constexpr const char *kPosFormat = "signum-positions";
constexpr int kPosVersion = 1;

// A position: decimal degrees, and how precise (a locator's square, or lat/lon to N decimals).
struct Place {
	double lat = 0, lon = 0;
	std::string prec;                   // "grid4", "grid6", "ll2".."ll5", "exact" (typed by hand)
	std::string grid;                   // the locator when given as one
	bool have = false;
};

struct Manual { std::string call, label; Place at; };
struct HeardAt { std::string call; Place at; int64_t t = 0; };

// The map's status of a station (the GUI's marker colour).
inline const char *status_of(int64_t now, int64_t last_t, double last_snr)
{
	if (last_t <= 0) return "never";
	if (now - last_t > 3600) return "stale";
	return last_snr >= -12.0 ? "good" : "weak";
}

class Stations {
public:
	std::map<std::string, Manual> manual;   // by call (upper case, with SSID as entered)
	std::map<std::string, HeardAt> heard;   // by call: the last position a sounding of theirs carried
	std::map<std::string, HeardAt> recorded;   // by call: the position its node record carries (nodes.md; via sync;
	                                           // not saved: rebuilt from the records held)
	bool prefer_sent = true;                // a station's own (sent) position wins over the one typed here

	// "LAT,LON" or a locator (or "" to clear the position but keep the label). "" or why not.
	static std::string parse_place(const std::string &s, Place &p)
	{
		p = Place{};
		if (s.empty()) return "";
		double la, lo;
		std::string g;
		if (!pos::parse(s, la, lo, g)) return "position: LAT,LON in decimal degrees (south and west negative) or a Maidenhead locator";
		p.have = true; p.lat = la; p.lon = lo; p.grid = g;
		p.prec = g.empty() ? "exact" : g.size() >= 6 ? "grid6" : "grid4";
		return "";
	}
	std::string set_manual(const std::string &call_in, const std::string &where, const std::string &label)
	{
		const std::string call = upper(call_in);
		if (!call_ok(call)) return "not a call sign";
		if (!ascii_ok(label, 40)) return "label: up to 40 printable ASCII characters";
		Place p;
		const std::string why = parse_place(where, p);
		if (!why.empty()) return why;
		if (!p.have && label.empty()) { manual.erase(call); return ""; }
		manual[call] = Manual{call, label, p};
		return "";
	}
	// A sounding's position (the core's sounding JSON: lat/lon for version 2, else the locator).
	void heard_sounding(const jsonm::Value &v, int64_t t)
	{
		const std::string call = upper(v.str("call"));
		if (!call_ok(call)) return;
		Place p;
		const jsonm::Value *la = v.get("lat"), *lo = v.get("lon");
		if (la && lo && la->kind == jsonm::Value::NUM && lo->kind == jsonm::Value::NUM && pos::valid(la->n, lo->n)) {
			p.have = true; p.lat = la->n; p.lon = lo->n; p.prec = v.str("precision", "ll2");
		} else if (!v.str("grid").empty()) {
			const std::string g = v.str("grid");
			if (pos::grid_centre(g, p.lat, p.lon)) { p.have = true; p.grid = g; p.prec = g.size() >= 6 ? "grid6" : "grid4"; }
		}
		if (!p.have) return;   // a sounding without a position: keep the last one it sent
		heard[call] = HeardAt{call, p, t};
	}

	static std::string place_json(const Place &p)
	{
		if (!p.have) return "null";
		char b[160];
		std::snprintf(b, sizeof b, "{\"lat\":%.5f,\"lon\":%.5f,\"precision\":\"%s\",\"grid\":\"%s\"", p.lat, p.lon, p.prec.c_str(), p.grid.c_str());
		std::string j = b;
		if (!p.grid.empty()) {   // the square: the map draws a box, not a point
			double la0, lo0, dla, dlo;   // [south, west, north, east]
			if (pos::grid_box(p.grid, la0, lo0, dla, dlo)) { std::snprintf(b, sizeof b, ",\"box\":[%.4f,%.4f,%.4f,%.4f]", la0, lo0, la0 + dla, lo0 + dlo); j += b; }
		}
		return j + "}";
	}

	// The map's list: every station we hold a position or a chart cell for. Our chart gives the status (the last
	// time and S/N we heard them, a sounding or a link).
	std::string map_json(const Chart &chart, int64_t now) const
	{
		struct Row { std::string call, label, src; const Place *p = nullptr; int64_t last_t = 0; double last_snr = 0; double khz = 0; std::string chan; long n = 0;
		             std::string transport = "signum-hf"; int probe = -1; /* the last evidence is a probe: 1 passed, 0 failed */ long pn = 0, pk = 0; };
		std::map<std::string, Row> rows;
		for (const auto &kv : chart.cells) {
			const Cell &c = kv.second;
			Row &r = rows[c.from];
			r.call = c.from;
			r.n += c.n;
			r.pn += c.pn; r.pk += c.pk;
			if (c.last_t > r.last_t) { r.last_t = c.last_t; r.last_snr = c.last_snr; r.khz = c.khz; r.chan = c.chan; r.transport = c.transport; r.probe = -1; }
			// a probe is the newest evidence: a pass counts as good (its S/N when the modem gave one), a fail as weak
			if (c.p_t > r.last_t) { r.last_t = c.p_t; r.last_snr = c.p_ok ? (c.p_snr_ok ? c.p_snr : 0.0) : -99.0; r.khz = c.khz; r.chan = c.chan; r.transport = c.transport; r.probe = c.p_ok ? 1 : 0; }
		}
		for (const auto &kv : manual) rows[kv.first].call = kv.first;
		for (const auto &kv : heard) rows[kv.first].call = kv.first;
		for (const auto &kv : recorded) rows[kv.first].call = kv.first;
		std::string j = "[";
		bool first = true;
		char b[200];
		for (auto &kv : rows) {
			Row &r = kv.second;
			const auto m = manual.find(r.call);
			const auto h = heard.find(r.call);
			const Place *ms = m != manual.end() && m->second.at.have ? &m->second.at : nullptr;
			const auto rc = recorded.find(r.call);
			// the station's own position: the newer of what its soundings and its node record carry
			const HeardAt *own = h != heard.end() ? &h->second : nullptr;
			const char *own_src = "sent";
			if (rc != recorded.end() && (!own || rc->second.t > own->t)) { own = &rc->second; own_src = "record"; }
			const Place *hs = own ? &own->at : nullptr;
			if (hs && (prefer_sent || !ms)) { r.p = hs; r.src = own_src; }
			else if (ms) { r.p = ms; r.src = "manual"; }
			else r.src = "none";
			if (m != manual.end()) r.label = m->second.label;
			std::snprintf(b, sizeof b, ",\"last_t\":%lld,\"last_snr\":%.1f,\"khz\":%.1f,\"samples\":%ld", (long long)r.last_t, r.last_snr, r.khz, r.n);
			j += std::string(first ? "" : ",") + "{\"call\":" + jsonm::quote(r.call) + ",\"label\":" + jsonm::quote(r.label) + ",\"source\":\"" + r.src +
			     "\",\"pos\":" + (r.p ? place_json(*r.p) : std::string("null")) + ",\"sent\":" + (hs ? place_json(*hs) : std::string("null")) +
			     ",\"manual\":" + (ms ? place_json(*ms) : std::string("null")) + ",\"status\":\"" + status_of(now, r.last_t, r.last_snr) + "\",\"chan\":" + jsonm::quote(r.chan) + b + ",\"transport\":" + jsonm::quote(r.transport) + ",\"probe\":" + (r.probe < 0 ? std::string("null") : r.probe ? "true" : "false") + ",\"probes\":" + std::to_string(r.pn) + ",\"probes_ok\":" + std::to_string(r.pk) + "}";
			first = false;
		}
		return j + "]";
	}

	// ---- the file ----
	std::string file_json() const
	{
		std::string j = std::string("{\"format\":\"") + kPosFormat + "\",\"version\":" + std::to_string(kPosVersion) + ",\"prefer_sent\":" + (prefer_sent ? "true" : "false") + ",\"manual\":[";
		bool first = true;
		for (const auto &kv : manual) {
			const Manual &m = kv.second;
			char b[80] = "";
			if (m.at.have && m.at.grid.empty()) std::snprintf(b, sizeof b, "%.6f,%.6f", m.at.lat, m.at.lon);
			j += std::string(first ? "\n " : ",\n ") + "{\"call\":" + jsonm::quote(m.call) + ",\"at\":" + jsonm::quote(m.at.have ? (m.at.grid.empty() ? std::string(b) : m.at.grid) : std::string()) +
			     ",\"label\":" + jsonm::quote(m.label) + "}";
			first = false;
		}
		j += "],\"heard\":[";
		first = true;
		for (const auto &kv : heard) {
			const HeardAt &h = kv.second;
			char b[200];
			std::snprintf(b, sizeof b, ",\"lat\":%.6f,\"lon\":%.6f,\"precision\":\"%s\",\"grid\":\"%s\",\"t\":%lld}", h.at.lat, h.at.lon, h.at.prec.c_str(), h.at.grid.c_str(), (long long)h.t);
			j += std::string(first ? "\n " : ",\n ") + "{\"call\":" + jsonm::quote(h.call) + b;
			first = false;
		}
		return j + "]}\n";
	}
	static bool from_file(const std::string &text, Stations &out, std::string &why)
	{
		jsonm::Value v;
		if (!jsonm::parse(text, v) || v.kind != jsonm::Value::OBJ) { why = "not a JSON object"; return false; }
		if (v.str("format") != kPosFormat || v.num("version", -1) != kPosVersion) { why = "not a signum-positions version 1 file"; return false; }
		Stations s;
		const jsonm::Value *ps = v.get("prefer_sent");
		s.prefer_sent = !ps || ps->kind != jsonm::Value::BOOL || ps->b;
		if (const jsonm::Value *a = v.get("manual"))
			if (a->kind == jsonm::Value::ARR)
				for (const auto &x : a->a) (void)s.set_manual(x.str("call"), x.str("at"), x.str("label"));
		if (const jsonm::Value *a = v.get("heard"))
			if (a->kind == jsonm::Value::ARR)
				for (const auto &x : a->a) {
					HeardAt h;
					h.call = upper(x.str("call"));
					if (!call_ok(h.call)) continue;
					h.at.have = true; h.at.lat = x.num("lat"); h.at.lon = x.num("lon"); h.at.prec = x.str("precision"); h.at.grid = x.str("grid");
					h.t = int64_t(x.num("t"));
					if (!pos::valid(h.at.lat, h.at.lon)) continue;
					s.heard[h.call] = h;
				}
		out = std::move(s);
		return true;
	}
};

}  // namespace sched
}  // namespace signum
