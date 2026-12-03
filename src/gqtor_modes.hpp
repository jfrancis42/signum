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
	static const std::vector<ModeDef> r = {
		{1, 2, 50, 1, 1.0 / 6, "weak", "floor/get-through"},
		{2, 4, 100, 1, 1.0 / 4, "weak", "robust"},
		{3, 8, 100, 1, 1.0 / 2, "general", "SL3"},
		{4, 12, 100, 2, 1.0 / 2, "general", "SL4"},
		{5, 16, 100, 2, 3.0 / 4, "general", "SL5"},
		{6, 18, 100, 4, 1.0 / 2, "general", "SL6 ~P3"},
		{7, 18, 100, 4, 3.0 / 4, "fast", "SL7 ~P4"},
		{8, 18, 100, 6, 2.0 / 3, "fast", "SL8"},
		{9, 20, 100, 6, 0.83, "fast", "SL9 ceiling"},
		{10, 22, 100, 6, 0.85, "fast", "SL10 ceiling+"},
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

}  // namespace signum::gqtor
