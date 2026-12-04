// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_modes.hpp: the GQTor mode-ID registry and the capability agreement. GQTor (docs/md/gqtor.md) is a
// Signum↔Signum-only mode negotiated via the peer capability record's `g` tag (peer_caps.hpp): each station
// advertises the set of mode-IDs it supports, and both ends take the INTERSECTION (highest-common-denominator)
// as the shared ladder. The GUI/console then label the agreed set SL1…SL<N> ordered by throughput.
//
// HARD RULE — APPEND-ONLY: a mode-ID's meaning is fixed forever; NEW modes get NEW ids appended; ids are
// NEVER reused or redefined. This is how a new Signum and an old one interoperate on the subset they share
// (exactly the compression-dictionary rule). The on-air waveform parameters per id live here too (for the
// PHY, when it is wired); negotiation itself uses only the id list. No OS calls (runs on a small controller).
#pragma once
#include <algorithm>
#include <cstring>
#include <vector>

namespace signum::gqtor {

// ALPHA note: these ids/params are provisional while GQTor is alpha and may change BEFORE first release;
// once shipped, the append-only rule is absolute. Ordered by throughput (the SL ladder ordering).
struct ModeDef {
	int id;            // stable, append-only
	int carriers;      // tone count
	int baud;          // symbol rate per carrier
	int bits;          // bits/symbol (constellation order: 1 BPSK, 2 QPSK, 4 16-QAM, 6 64-QAM)
	double rate;       // LDPC code rate
	const char *profile;   // "weak" / "general" / "fast"
	const char *name;      // human label
};

// The registry (append-only). Matches the ladder in wip docs' gqtor-phy-design §2.
inline const std::vector<ModeDef> &registry()
{
	// Vector order IS the SL ordering (SL1 = slowest/deepest = index 0), so throughput-ascending. ids are the
	// stable append-only keys and need not be in order: ids 11/12 are the newest rungs but, being the deepest,
	// sit at the front. Floors from the 2026-12-03 BPSK/2-carrier/50-baud sweep; rate alone saturates ~-20 dB.
	static const std::vector<ModeDef> r = {
		{12, 2, 50, 1, 1.0 / 24, "weak", "SL1 floor ~-20dB"},
		{11, 2, 50, 1, 1.0 / 12, "weak", "SL2 deep ~-19dB"},
		{1, 2, 50, 1, 1.0 / 6, "weak", "SL3 robust ~-16dB"},
		{2, 4, 100, 1, 1.0 / 4, "weak", "SL4 robust"},
		{3, 8, 100, 1, 1.0 / 2, "general", "SL5"},
		{4, 12, 100, 2, 1.0 / 2, "general", "SL6"},
		{5, 16, 100, 2, 3.0 / 4, "general", "SL7"},
		{6, 18, 100, 4, 1.0 / 2, "general", "SL8 ~P3"},
		{7, 18, 100, 4, 3.0 / 4, "fast", "SL9 ~P4"},
		{8, 18, 100, 6, 2.0 / 3, "fast", "SL10"},
		{9, 20, 100, 6, 0.83, "fast", "SL11 ceiling"},
		{10, 22, 100, 6, 0.85, "fast", "SL12 ceiling+"},
	};
	return r;
}

// The mode-ids this build supports (the whole registry, for now), ascending.
inline std::vector<int> supported_ids()
{
	std::vector<int> v;
	for (const auto &m : registry()) v.push_back(m.id);
	return v;
}

// Highest-common-denominator: the intersection of two advertised id sets, ascending. Empty => no shared
// GQTor mode => stay on P1/P2/P3.
inline std::vector<int> agree(const std::vector<int> &a, const std::vector<int> &b)
{
	std::vector<int> x = a, y = b, out;
	std::sort(x.begin(), x.end());
	std::sort(y.begin(), y.end());
	std::set_intersection(x.begin(), x.end(), y.begin(), y.end(), std::back_inserter(out));
	return out;
}

// Look up a mode by id (nullptr if unknown — e.g. a newer peer advertised an id we don't have).
inline const ModeDef *mode(int id)
{
	for (const auto &m : registry()) if (m.id == id) return &m;
	return nullptr;
}

// The fastest (highest-throughput) id in `ids`, or 0 if none is known. Throughput order IS registry order
// (index 0 = slowest), so the fastest rung is the one at the GREATEST registry index — NOT the greatest id:
// the deep floor rungs were appended with high ids but sit at the slow (front) end, so `ids.back()` is wrong.
inline int fastest(const std::vector<int> &ids)
{
	const auto &r = registry();
	int best = 0; size_t bi = 0;
	for (int id : ids)
		for (size_t i = 0; i < r.size(); i++)
			if (r[i].id == id) { if (best == 0 || i > bi) { best = id; bi = i; } break; }
	return best;
}

// The fastest ROBUST rung in `ids` — the highest-throughput rung whose profile is not "fast" (i.e. a
// "weak"/"general" rung, better sensitivity, lower-order constellation). For the low-latency chat profile,
// which wants good SNR over raw speed. Falls back to the overall fastest if the agreed set is all "fast".
inline int fastest_robust(const std::vector<int> &ids)
{
	const auto &r = registry();
	int best = 0; size_t bi = 0;
	for (int id : ids)
		for (size_t i = 0; i < r.size(); i++)
			if (r[i].id == id) {
				if (std::strcmp(r[i].profile, "fast") != 0 && (best == 0 || i > bi)) { best = id; bi = i; }
				break;
			}
	return best ? best : fastest(ids);
}

// The rung GQTor ENGAGES at when the upgrade fires. Reliability over speed (owner, alpha phase): pick only
// from the agreed WEAK/GENERAL rungs — never a "fast" (>=P4) rung by default, because the robustness sweep
// showed the fast rungs fail on real fading channels even WITH fade tracking. Cap at SL5 (registry index 4),
// a rung proven robust under fading. DETERMINISTIC: a pure function of the NEGOTIATED ladder — NOT of any
// per-station setting — so both ends independently pick the SAME rung with no config to mismatch (a silent
// mode mismatch would be a total failure). The faster rungs are reached later via in-link rung ADAPTATION,
// once a channel proves it can hold them. Falls back to fastest_robust / fastest.
inline int entry_rung(const std::vector<int> &ids)
{
	const auto &r = registry();
	const int cap = 4;                                  // SL5 (index 4): robust entry; adaptation climbs from here
	int best = 0, bi = -1;
	for (int id : ids)
		for (size_t i = 0; i < r.size(); i++)
			if (r[i].id == id) {
				if (std::strcmp(r[i].profile, "fast") != 0 && int(i) <= cap && int(i) > bi) { best = id; bi = int(i); }
				break;
			}
	return best ? best : fastest_robust(ids);
}

}  // namespace signum::gqtor
