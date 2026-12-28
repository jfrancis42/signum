// ale.hpp: choosing the channel to call a station on (docs/md/ale.md). Pure (no files, no clock): the scheduler
// (sched_iface.hpp) runs the call itself.
//
// Where the station will be: its own schedule when we hold one (it came by sync), else ours (a net that shares one
// plan, adopted by everyone, moves in step). Each frequency its schedule puts it on in the next half hour is a
// candidate, from when it gets there to when it leaves. How good each is, both ways (HF paths are not reciprocal):
// our chart (how we hear the station there) and its chart (how it hears us), for the hour of the call; with no
// sample in that hour, the channel's mean over every hour, 3 dB down. The worse of the two counts; one known, it
// counts 3 dB down; none known, last (-40). The best are tried first; equal ones, the soonest.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include "lqa.hpp"
#include "schedule.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace signum {
namespace sched {

struct AleCand {
	double khz = 0;
	std::string chan;
	int64_t start = 0, end = 0;          // the station is on khz from start to end (UTC s)
	double score = -40;                  // the S/N it is ranked by (dB)
	double ours = 0, theirs = 0;         // how we hear it there / it hears us (dB), when known
	bool ours_known = false, theirs_known = false;
};

// The station's frequencies over [t, t + horizon]: the qsy, listen and sound entries with a frequency of their own
// (a sync with one is an excursion and returns).
inline std::vector<AleCand> ale_segments(const Schedule &s, int64_t t, int64_t horizon)
{
	struct Ev { int64_t at; double khz; std::string chan; };
	std::vector<Ev> ev;
	for (const auto &e : s.entries) {
		if (!e.on || e.khz <= 0 || excursion(e.action)) continue;
		for (int64_t x : e.due(t - kDay, t + horizon)) ev.push_back({x, e.khz, e.chan});
	}
	std::stable_sort(ev.begin(), ev.end(), [](const Ev &a, const Ev &b) { return a.at < b.at; });
	std::vector<AleCand> seg;
	const Ev *cur = nullptr;
	for (const auto &x : ev) if (x.at <= t) cur = &x;
	if (cur) { AleCand c; c.khz = cur->khz; c.chan = cur->chan; c.start = t; seg.push_back(c); }
	for (const auto &x : ev) {
		if (x.at <= t) continue;
		if (!seg.empty() && Chart::kkey(seg.back().khz) == Chart::kkey(x.khz)) { if (!x.chan.empty()) seg.back().chan = x.chan; continue; }
		if (!seg.empty()) seg.back().end = x.at;
		AleCand c; c.khz = x.khz; c.chan = x.chan; c.start = x.at; seg.push_back(c);
	}
	if (!seg.empty() && seg.back().end == 0) seg.back().end = t + horizon;
	return seg;
}

// A chart's S/N for `from` on khz at `hour`: that hour's cell (the best channel id there), else the mean over the
// hours, 3 dB down. known: there was a sample.
inline double chart_snr(const Chart &c, const std::string &from, double khz, int hour, bool &known)
{
	known = false;
	double best = -1e9, sum = 0, w = 0;
	for (const auto &kv : c.cells) {
		const Cell &x = kv.second;
		if (x.from != from || x.transport != "signum-hf" || Chart::kkey(x.khz) != Chart::kkey(khz) || x.n == 0) continue;
		if (x.hour == hour) best = std::max(best, x.snr);
		sum += x.snr * x.w; w += x.w;
	}
	if (best > -1e8) { known = true; return best; }
	if (w > 0) { known = true; return sum / w - 3.0; }
	return 0;
}

// The channels to call `peer` on, best first (at most `max`, each at least min_len s long from when it can start).
// sched: where the station will be (nullptr: it stays on cur_khz, ours as well). theirs: its chart (nullptr: none).
inline std::vector<AleCand> ale_plan(const Schedule *sched, const Chart &ours, const Chart *theirs, const std::string &mycall, const std::string &peer,
                                     int64_t t, double cur_khz, int64_t horizon = 1800, int64_t min_len = 150, size_t max = 4)
{
	std::vector<AleCand> seg;
	if (sched) seg = ale_segments(*sched, t, horizon);
	if (seg.empty() && cur_khz > 0) { AleCand c; c.khz = cur_khz; c.start = t; c.end = t + horizon; seg.push_back(c); }
	std::vector<AleCand> out;
	std::map<long, size_t> seen;   // khz -> index in out (the soonest viable segment)
	for (auto c : seg) {
		const int64_t from = std::max(c.start, t);
		if (c.end - from < min_len) continue;
		const long k = Chart::kkey(c.khz);
		if (seen.count(k)) continue;
		const int hour = int((from % kDay + kDay) % kDay / 3600);
		c.ours = chart_snr(ours, peer, c.khz, hour, c.ours_known);
		if (theirs) c.theirs = chart_snr(*theirs, mycall, c.khz, hour, c.theirs_known);
		if (c.ours_known && c.theirs_known) c.score = std::min(c.ours, c.theirs);
		else if (c.ours_known) c.score = c.ours - 3.0;
		else if (c.theirs_known) c.score = c.theirs - 3.0;
		else c.score = -40;
		seen[k] = out.size();
		out.push_back(c);
	}
	std::stable_sort(out.begin(), out.end(), [](const AleCand &a, const AleCand &b) { return a.score != b.score ? a.score > b.score : a.start < b.start; });
	if (out.size() > max) out.resize(max);
	return out;
}

inline std::string ale_cand_json(const AleCand &c)
{
	char b[320];
	std::snprintf(b, sizeof b, "{\"khz\":%s,\"chan\":%s,\"start\":%lld,\"end\":%lld,\"score\":%.1f,\"ours\":%s,\"theirs\":%s}", num_text(c.khz).c_str(), jsonm::quote(c.chan).c_str(),
	              (long long)c.start, (long long)c.end, c.score, c.ours_known ? num_text(std::round(c.ours * 10) / 10).c_str() : "null",
	              c.theirs_known ? num_text(std::round(c.theirs * 10) / 10).c_str() : "null");
	return b;
}

}  // namespace sched
}  // namespace signum
