// lqa.hpp: the channel chart (docs/md/schedule.md "The channel chart"): what this station received, by station heard,
// channel (kHz + channel id) and UTC hour. One writer per chart (the station whose chart it is); charts travel by sync
// in .signum/lqa/ and merge by "newest wins". The JSON format is signum-lqa, version 1. Pure (no files, no clock).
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
constexpr int kLqaVersion = 1;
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
	std::string json() const
	{
		std::string j = std::string("{\"format\":\"") + kLqaFormat + "\",\"version\":" + std::to_string(kLqaVersion) + ",\"station\":" + jsonm::quote(station) +
		                ",\"updated\":" + std::to_string((long long)updated) + ",\"cells\":[";
		bool first = true;
		char b[256];
		for (const auto &kv : cells) {
			const Cell &c = kv.second;
			std::snprintf(b, sizeof b, ",\"khz\":%.1f,\"chan\":%s,\"hour\":%d,\"w\":%.3f,\"snr\":%.1f,\"n\":%ld,\"last_t\":%lld,\"last_snr\":%.1f,\"offset\":%.1f,\"src\":%s}",
			              c.khz, jsonm::quote(c.chan).c_str(), c.hour, c.w, c.snr, c.n, (long long)c.last_t, c.last_snr, c.offset, jsonm::quote(c.src).c_str());
			j += std::string(first ? "\n " : ",\n ") + "{\"from\":" + jsonm::quote(c.from) + ",\"transport\":" + jsonm::quote(c.transport) + b;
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
		if (v.num("version", -1) != kLqaVersion) { why = "chart version " + num_text(v.num("version", -1)) + " not known"; return false; }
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
