// lqa.hpp: the channel chart (docs/md/schedule.md "The channel chart"): what this station received, by station heard,
// channel (kHz + channel id) and UTC hour. One writer per chart (the station whose chart it is); charts travel by sync
// in .signum/lqa/ and merge by "newest wins". The JSON format is signum-lqa: version 1 (S/N samples), version 2 adds the
// connectivity probes of external modems and IP (docs/md/sounding.md "Probes over external modems and IP"): a cell that
// holds probes carries pass counts, the means of the connect time, the PROBE/ACK round trip and what the modem reports.
// A chart with no probe cell is written as version 1 (an older build still reads it); both versions are read. Pure
// (no files, no clock).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "schedule.hpp"

#include <cmath>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace signum {
namespace sched {

constexpr const char *kLqaFormat = "signum-lqa";
constexpr int kLqaVersion = 2;       // what this build writes when a probe is in the chart
constexpr int kLqaVersionBase = 1;   // ... and otherwise
constexpr double kHalfLifeS = 7 * 86400.0;   // a sample's weight halves every 7 days

struct Cell {
	std::string from, chan, src;        // src: "sound" or "link" (the last sample's)
	std::string transport = "signum-hf";   // the cells are per transport + channel (docs/md/schedule.md "Transports")
	double khz = 0;
	int hour = 0;                       // UTC
	double w = 0;                       // the aged weight of the samples
	double snr = 0;                     // their aged mean S/N (dB, in 2500 Hz)
	long n = 0;                         // samples ever
	int64_t last_t = 0;
	double last_snr = 0, offset = 0;
	// probes (src "probe"): the connectivity check over an external modem or TCP. The samples above count only those
	// that carried an S/N (the modem reported one); these count every probe.
	long pn = 0, pk = 0;                // probes ever, and the passes among them
	double pw = 0, pp = 0;              // the aged weight of the probes, and of the passes
	double rtt = 0, ct = 0, bps = 0, rt = 0;   // aged means over the passes: PROBE/ACK round trip (s), connect time (s), bit/s, retries
	int lvl = 0;                        // the last speed level the modem reported
	int64_t p_t = 0;                    // the last probe's time
	bool p_ok = false, p_snr_ok = false;   // the last probe passed; it had an S/N
	double p_snr = 0;
	std::string p_why;                  // why the last failed one failed ("" after a pass)
};

// one probe's outcome as the chart takes it
struct ProbeSample {
	bool ok = false;
	bool snr_ok = false;
	double snr = 0;                     // dB, the modem's own measure of the far station
	double connect_s = 0, rtt_s = 0, bps = 0, retries = 0;
	bool retries_ok = false;
	int level = 0;
	std::string why;
};

class Chart {
public:
	std::string station;
	int64_t updated = 0;
	using Key = std::tuple<std::string, std::string, long, std::string, int>;   // from, transport, khz x 10, chan, hour
	std::map<Key, Cell> cells;

	static long kkey(double khz) { return long(std::lround(khz * 10.0)); }
	void add(const std::string &from, double khz, const std::string &chan, int64_t t, double snr, double offset, const std::string &src,
	         const std::string &transport = "signum-hf")
	{
		const int hour = int((t % kDay + kDay) % kDay / 3600);
		Cell &c = cells[Key{from, transport, kkey(khz), chan, hour}];
		if (c.n == 0) { c.from = from; c.transport = transport; c.khz = std::round(khz * 10.0) / 10.0; c.chan = chan; c.hour = hour; }
		const double age = c.n ? std::max(0.0, double(t - c.last_t)) : 0.0;
		const double w = c.w * std::pow(0.5, age / kHalfLifeS);
		c.snr = (c.snr * w + snr) / (w + 1.0);
		c.w = w + 1.0;
		c.n++;
		c.last_t = t;
		c.last_snr = snr;
		c.offset = offset;
		c.src = src;
		if (t > updated) updated = t;
	}
	// A probe over `transport` to/from `from` at khz (0 = not known: an external modem on its own radio), by UTC hour.
	void add_probe(const std::string &from, double khz, const std::string &chan, int64_t t, const std::string &transport, const ProbeSample &p)
	{
		const int hour = int((t % kDay + kDay) % kDay / 3600);
		Cell &c = cells[Key{from, transport, kkey(khz), chan, hour}];
		if (c.n == 0 && c.pn == 0) { c.from = from; c.transport = transport; c.khz = std::round(khz * 10.0) / 10.0; c.chan = chan; c.hour = hour; }
		const double age = c.pn ? std::max(0.0, double(t - c.p_t)) : 0.0;
		const double f = std::pow(0.5, age / kHalfLifeS);
		c.pw = c.pw * f + 1.0;
		c.pp *= f;
		c.pn++;
		c.p_t = t;
		c.p_ok = p.ok;
		c.p_snr_ok = p.snr_ok;
		c.p_snr = p.snr;
		if (c.src.empty()) c.src = "probe";
		if (p.ok) {
			const double w = c.pp;   // the passes' aged weight before this one
			c.rtt = (c.rtt * w + p.rtt_s) / (w + 1.0);
			c.ct = (c.ct * w + p.connect_s) / (w + 1.0);
			c.bps = p.bps > 0 ? (c.bps > 0 ? (c.bps * w + p.bps) / (w + 1.0) : p.bps) : c.bps;
			if (p.retries_ok) c.rt = (c.rt * w + p.retries) / (w + 1.0);
			c.pp = w + 1.0;
			c.pk++;
			c.p_why.clear();
			if (p.level > 0) c.lvl = p.level;
		} else c.p_why = p.why.substr(0, 120);
		if (p.snr_ok) {   // the S/N the modem reported joins the cell's S/N samples (what this station receives from `from`)
			const double age2 = c.n ? std::max(0.0, double(t - c.last_t)) : 0.0;
			const double w2 = c.w * std::pow(0.5, age2 / kHalfLifeS);
			c.snr = (c.snr * w2 + p.snr) / (w2 + 1.0);
			c.w = w2 + 1.0;
			c.n++;
			c.last_t = t;
			c.last_snr = p.snr;
			c.src = "probe";
		}
		if (t > updated) updated = t;
	}
	bool has_probes() const { for (const auto &kv : cells) if (kv.second.pn > 0) return true; return false; }
	std::string json() const
	{
		std::string j = std::string("{\"format\":\"") + kLqaFormat + "\",\"version\":" + std::to_string(has_probes() ? kLqaVersion : kLqaVersionBase) + ",\"station\":" + jsonm::quote(station) +
		                ",\"updated\":" + std::to_string((long long)updated) + ",\"cells\":[";
		bool first = true;
		char b[256];
		for (const auto &kv : cells) {
			const Cell &c = kv.second;
			std::snprintf(b, sizeof b, ",\"khz\":%.1f,\"chan\":%s,\"hour\":%d,\"w\":%.3f,\"snr\":%.1f,\"n\":%ld,\"last_t\":%lld,\"last_snr\":%.1f,\"offset\":%.1f,\"src\":%s}",
			              c.khz, jsonm::quote(c.chan).c_str(), c.hour, c.w, c.snr, c.n, (long long)c.last_t, c.last_snr, c.offset, jsonm::quote(c.src).c_str());
			std::string pj;
			if (c.pn > 0) {
				char q[360];
				std::snprintf(q, sizeof q, ",\"pn\":%ld,\"pk\":%ld,\"pw\":%.3f,\"pp\":%.3f,\"rtt\":%.2f,\"ct\":%.2f,\"bps\":%.0f,\"rt\":%.1f,\"lvl\":%d,\"pt\":%lld,\"pok\":%s,\"psnr\":%s",
				              c.pn, c.pk, c.pw, c.pp, c.rtt, c.ct, c.bps, c.rt, c.lvl, (long long)c.p_t, c.p_ok ? "true" : "false", c.p_snr_ok ? num_text(std::round(c.p_snr * 10) / 10).c_str() : "null");
				pj = q;
				if (!c.p_why.empty()) pj += ",\"why\":" + jsonm::quote(c.p_why);
			}
			j += std::string(first ? "\n " : ",\n ") + "{\"from\":" + jsonm::quote(c.from) + ",\"transport\":" + jsonm::quote(c.transport) + b;
			if (!pj.empty()) { j.pop_back(); j += pj + "}"; }
			first = false;
		}
		return j + "]}\n";
	}
	static bool from_json(const std::string &text, Chart &out, std::string &why)
	{
		jsonm::Value v;
		if (text.size() > 4 * 1024 * 1024) { why = "too large"; return false; }
		if (!jsonm::parse(text, v) || v.kind != jsonm::Value::OBJ) { why = "not a JSON object"; return false; }
		if (v.str("format") != kLqaFormat) { why = "not a Signum channel chart"; return false; }
		if (v.num("version", -1) < kLqaVersionBase || v.num("version", -1) > kLqaVersion) { why = "chart version " + num_text(v.num("version", -1)) + " not known"; return false; }
		Chart c;
		c.station = upper(v.str("station"));
		if (!call_ok(c.station)) { why = "station: not a call sign"; return false; }
		c.updated = int64_t(v.num("updated", 0));
		if (const jsonm::Value *a = v.get("cells")) {
			if (a->kind != jsonm::Value::ARR) { why = "cells: not a list"; return false; }
			for (const auto &x : a->a) {
				Cell k;
				k.from = upper(x.str("from"));
				if (!call_ok(k.from)) continue;
				k.khz = x.num("khz", 0);
				k.chan = upper(x.str("chan"));
				if (!chan_ok(k.chan)) k.chan.clear();
				k.hour = int(x.num("hour", 0));
				if (k.hour < 0 || k.hour > 23) continue;
				k.w = x.num("w", 0); k.snr = x.num("snr", 0); k.n = long(x.num("n", 0));
				k.last_t = int64_t(x.num("last_t", 0)); k.last_snr = x.num("last_snr", 0); k.offset = x.num("offset", 0); k.src = x.str("src");
				k.pn = long(x.num("pn", 0)); k.pk = long(x.num("pk", 0)); k.pw = x.num("pw", 0); k.pp = x.num("pp", 0);
				k.rtt = x.num("rtt", 0); k.ct = x.num("ct", 0); k.bps = x.num("bps", 0); k.rt = x.num("rt", 0); k.lvl = int(x.num("lvl", 0));
				k.p_t = int64_t(x.num("pt", 0)); k.p_why = x.str("why");
				if (const jsonm::Value *o = x.get("pok")) k.p_ok = o->kind == jsonm::Value::BOOL && o->b;
				if (const jsonm::Value *o = x.get("psnr")) if (o->kind == jsonm::Value::NUM) { k.p_snr_ok = true; k.p_snr = o->n; }
				k.transport = x.str("transport", "signum-hf");
				if (!transport_known(k.transport)) continue;
				c.cells[Key{k.from, k.transport, kkey(k.khz), k.chan, k.hour}] = k;
			}
		}
		out = std::move(c);
		return true;
	}
};

// Newest wins: should `incoming` replace `have` (the same station's chart)?
inline bool newer(const Chart &incoming, const Chart &have) { return incoming.station == have.station && incoming.updated > have.updated; }

}  // namespace sched
}  // namespace signum
