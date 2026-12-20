// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// GQTor DESIGNED LDPC construction (sibling to ldpc.hpp). Replaces the random regular-Gallager
// construction with Progressive Edge Growth (PEG), which greedily maximizes the local girth of the
// Tanner graph as each edge is placed (Hu, Eleftheriou & Arnold, "Regular and Irregular Progressive
// Edge-Growth Tanner Graphs", IEEE Trans. IT 2005). PEG gives girth > 4 by construction here and a
// measurably steeper waterfall than the socket-permutation random code, and it lets us use an irregular
// variable-degree distribution for extra coding gain.
//
// This header ONLY adds a construction path. It fills the SAME Ldpc structures as construct_regular
// (`chk`, then build_vedge() + build_encoder()), so the existing systematic encoder and normalized
// min-sum decode() in ldpc.hpp work unchanged. ldpc.hpp itself is not modified.
//
// Self-contained C++17, no external deps. Git-excluded /wip/ tree.
#pragma once
#include <cstdint>
#include <vector>
#include <random>
#include <algorithm>
#include <numeric>
#include "ldpc.hpp"

namespace gqtor {

// A variable-node degree specification: pairs of (degree, count-of-variable-nodes-with-that-degree).
// The counts must sum to n. Example rate-1/2 irregular spec at n=1008 lives in build_peg_* below.
using DegSpec = std::vector<std::pair<int,int>>;

// Expand a DegSpec (degree, count) into a per-variable-node target-degree vector of length n.
inline std::vector<int> expand_degspec(const DegSpec &spec, int n)
{
	std::vector<int> vardeg;
	vardeg.reserve(n);
	for (auto &pc : spec) for (int i = 0; i < pc.second; i++) vardeg.push_back(pc.first);
	// pad/truncate defensively to exactly n (callers should already sum to n)
	while (int(vardeg.size()) < n) vardeg.push_back(spec.empty() ? 3 : spec.back().first);
	vardeg.resize(n);
	return vardeg;
}

// Core PEG: build an m x n parity-check matrix with the given per-variable target degrees.
// Variable nodes are processed in ascending target-degree order (standard PEG heuristic: place the
// hard-to-route low-degree nodes first). For each new edge of a variable node we BFS the current graph
// from that node and connect to the lowest-degree check that is either unreachable (no cycle at all) or,
// if the graph is already connected, at the greatest depth (largest possible girth). The first edge of a
// node goes to the globally lowest-degree check. Ties are broken at random with the supplied seed.
inline void construct_peg(Ldpc &code, int n, int m, const std::vector<int> &vardeg, uint64_t seed = 1)
{
	code.n = n;
	code.m = m;
	code.chk.assign(m, {});
	std::vector<int> chkdeg(m, 0);              // current degree of each check
	std::vector<std::vector<int>> var_checks(n); // checks adjacent to each variable (built incrementally)

	std::mt19937_64 rng(seed);

	// Process variable nodes in ascending target degree.
	std::vector<int> order(n);
	std::iota(order.begin(), order.end(), 0);
	std::stable_sort(order.begin(), order.end(),
	                 [&](int a, int b) { return vardeg[a] < vardeg[b]; });

	// Scratch buffers reused across BFS calls (reset per edge).
	std::vector<char> chk_reached(m, 0);
	std::vector<char> var_reached(n, 0);
	std::vector<int> touched_chk, touched_var;  // for cheap reset

	auto pick_min_degree = [&](const std::vector<int> &cands) -> int {
		int best = -1, bestdeg = 0;
		for (int c : cands) {
			if (best < 0 || chkdeg[c] < bestdeg) { best = c; bestdeg = chkdeg[c]; }
		}
		if (best < 0) return -1;
		// collect all checks at the min degree, pick one at random
		std::vector<int> tie;
		for (int c : cands) if (chkdeg[c] == bestdeg) tie.push_back(c);
		return tie[rng() % tie.size()];
	};

	for (int oi = 0; oi < n; oi++) {
		int v = order[oi];
		int target = vardeg[v];
		for (int e = 0; e < target; e++) {
			int chosen = -1;
			if (e == 0) {
				// first edge: globally lowest-degree check
				std::vector<int> all(m);
				std::iota(all.begin(), all.end(), 0);
				chosen = pick_min_degree(all);
			} else {
				// BFS from v across the current graph, alternating var->check->var levels.
				for (int c : touched_chk) chk_reached[c] = 0;
				for (int u : touched_var) var_reached[u] = 0;
				touched_chk.clear();
				touched_var.clear();

				var_reached[v] = 1; touched_var.push_back(v);
				std::vector<int> cur;             // checks reached at the current level
				for (int c : var_checks[v]) if (!chk_reached[c]) {
					chk_reached[c] = 1; touched_chk.push_back(c); cur.push_back(c);
				}
				int reached = int(cur.size());
				std::vector<int> last_level = cur;
				while (!cur.empty() && reached < m) {
					std::vector<int> next;
					for (int c : cur)
						for (int u : code.chk[c]) if (!var_reached[u]) {
							var_reached[u] = 1; touched_var.push_back(u);
							for (int cc : var_checks[u]) if (!chk_reached[cc]) {
								chk_reached[cc] = 1; touched_chk.push_back(cc); next.push_back(cc);
							}
						}
					if (next.empty()) break;      // graph stopped growing
					last_level = next;
					reached += int(next.size());
					cur.swap(next);
				}

				std::vector<int> cands;
				if (reached < m) {
					// some checks unreachable from v: connecting there creates NO cycle. Prefer them.
					for (int c = 0; c < m; c++) if (!chk_reached[c]) cands.push_back(c);
				} else {
					// all checks reachable: connect at the greatest depth -> largest achievable girth.
					for (int c : last_level) cands.push_back(c);
				}
				// never a check already adjacent to v (would be a multi-edge)
				cands.erase(std::remove_if(cands.begin(), cands.end(), [&](int c) {
					for (int x : var_checks[v]) if (x == c) return true;
					return false;
				}), cands.end());
				if (cands.empty()) {
					// pathological fallback: any non-adjacent check, lowest degree
					for (int c = 0; c < m; c++) {
						bool adj = false; for (int x : var_checks[v]) if (x == c) { adj = true; break; }
						if (!adj) cands.push_back(c);
					}
				}
				chosen = pick_min_degree(cands);
			}
			if (chosen < 0) continue;             // no room (should not happen with sane params)
			code.chk[chosen].push_back(v);
			var_checks[v].push_back(chosen);
			chkdeg[chosen]++;
		}
	}

	code.build_vedge();
	code.build_encoder();
}

// Convenience overload taking a DegSpec (degree, count) distribution.
inline void construct_peg(Ldpc &code, int n, int m, const DegSpec &spec, uint64_t seed = 1)
{
	construct_peg(code, n, m, expand_degspec(spec, n), seed);
}

// A short PEG code (nb bits, mb checks, degree spec) with every coded bit sent `rep` times, as one longer
// code: n = nb*rep, and each repeat is tied to its original by a 2-variable "equal" check. The generic
// encoder then emits the repeats, and the decoder adds their evidence exactly (a degree-2 check passes its
// other input through; Ldpc::decode does not scale those). Measured on BPSK/AWGN (S/N idea 6, 2026-12-07,
// 4000 blocks): a rate-1/3 n=288 code sent twice beats the PEG n=576 rate-1/6 design by 0.8 dB at 10 %
// block errors (1.0 dB at 1 %); short rate-1/4..1/3 codes repeated 3x / 6x beat the 1/12 and 1/24 designs
// by 1.7 and 3.2 dB.
inline void construct_peg_rep(Ldpc &code, int nb, int mb, const DegSpec &spec, int rep, uint64_t seed = 1)
{
	Ldpc base;
	construct_peg(base, nb, mb, spec, seed);
	code.n = nb * rep;
	code.chk = base.chk;
	for (int r = 1; r < rep; r++)
		for (int i = 0; i < nb; i++) code.chk.push_back({i, r * nb + i});
	code.m = int(code.chk.size());
	code.build_vedge();
	code.build_encoder();
}

// A protograph code (2026-12-19, GQTOR_PROTO): a small base matrix B (mb x nb, row-major; an entry is the number of
// parallel edges between base check i and base variable j) lifted Z times. Each base edge is one "edge type", a
// permutation: every one of the Z copies of check i gets exactly one edge of each type in its row, every copy of
// variable j one of each type in its column, so the lifted graph keeps the protograph's degrees and its structure
// (which is what density evolution / protograph EXIT analysis designs; protograph codes: J. Thorpe, JPL IPN report
// 42-154, 2003; protograph EXIT: G. Liva and M. Chiani, Globecom 2007). The permutations are chosen edge by edge by
// progressive edge growth (Hu, Eleftheriou & Arnold, above), restricted to the checks of the right block that still
// lack an edge of that type: columns of low degree first, the copies of a column in a random order. Variable j*Z+t
// is copy t of base column j; check i*Z+u copy u of base row i. Deterministic for a seed on every platform (its own
// shuffle and tie-breaking, no std::shuffle, whose order differs between standard libraries): both ends build the
// same code. Our own implementation.
inline std::vector<std::vector<int>> lift_proto_peg(const std::vector<int> &B, int mb, int nb, int Z, uint64_t seed)
{
	std::mt19937_64 rng(seed);
	auto shuffle = [&](auto &v) { for (size_t i = v.size(); i > 1; i--) std::swap(v[i - 1], v[size_t(rng() % i)]); };
	const int n = nb * Z, m = mb * Z;
	std::vector<std::vector<int>> chk, vch;
	chk.assign(size_t(m), {}); vch.assign(size_t(n), {});
	std::vector<std::vector<std::pair<int, int>>> ctypes; ctypes.assign(size_t(nb), {});   // per column: (row, type)
	int T = 0;
	for (int j = 0; j < nb; j++) for (int i = 0; i < mb; i++) for (int e = 0; e < B[size_t(i * nb + j)]; e++) ctypes[size_t(j)].push_back({i, T++});
	std::vector<std::vector<char>> used; used.assign(size_t(T), std::vector<char>(size_t(Z), 0));
	std::vector<int> cols(static_cast<size_t>(nb)); std::iota(cols.begin(), cols.end(), 0);
	std::stable_sort(cols.begin(), cols.end(), [&](int a, int b) { return ctypes[size_t(a)].size() < ctypes[size_t(b)].size(); });
	std::vector<int> depth, vstamp, cstamp; depth.assign(size_t(m), -1); vstamp.assign(size_t(n), 0); cstamp.assign(size_t(m), 0);
	int stamp = 0;
	std::vector<int> cur, nxt, cand, c2;
	for (int j : cols) {
		std::vector<int> copies(static_cast<size_t>(Z)); std::iota(copies.begin(), copies.end(), 0); shuffle(copies);
		for (int t : copies) {
			const int v = j * Z + t;
			auto ty = ctypes[size_t(j)]; shuffle(ty);
			for (auto [i, tid] : ty) {
				// breadth-first from v: the depth of every check it reaches
				stamp++;
				cur.clear(); vstamp[size_t(v)] = stamp;
				for (int c : vch[size_t(v)]) { cstamp[size_t(c)] = stamp; depth[size_t(c)] = 0; cur.push_back(c); }
				int d = 0;
				while (!cur.empty()) {
					nxt.clear(); d++;
					for (int c : cur) for (int u : chk[size_t(c)]) if (vstamp[size_t(u)] != stamp) { vstamp[size_t(u)] = stamp;
						for (int cc : vch[size_t(u)]) if (cstamp[size_t(cc)] != stamp) { cstamp[size_t(cc)] = stamp; depth[size_t(cc)] = d; nxt.push_back(cc); } }
					cur.swap(nxt);
				}
				// candidates: copies of check i still lacking this type, not already v's; unreachable (no cycle) best, else deepest
				int bestd = -2; cand.clear();
				for (int u = 0; u < Z; u++) {
					if (used[size_t(tid)][size_t(u)]) continue;
					const int c = i * Z + u;
					bool adj = false; for (int x : vch[size_t(v)]) if (x == c) { adj = true; break; }
					if (adj) continue;
					const int dd = cstamp[size_t(c)] == stamp ? depth[size_t(c)] : 1 << 20;
					if (dd > bestd) { bestd = dd; cand.clear(); }
					if (dd == bestd) cand.push_back(u);
				}
				if (cand.empty()) for (int u = 0; u < Z; u++) if (!used[size_t(tid)][size_t(u)]) cand.push_back(u);   // (cannot happen with B <= Z)
				int mind = 1 << 30; for (int u : cand) mind = std::min(mind, int(chk[size_t(i * Z + u)].size()));
				c2.clear(); for (int u : cand) if (int(chk[size_t(i * Z + u)].size()) == mind) c2.push_back(u);
				const int u = c2[size_t(rng() % c2.size())];
				used[size_t(tid)][size_t(u)] = 1;
				chk[size_t(i * Z + u)].push_back(v); vch[size_t(v)].push_back(i * Z + u);
			}
		}
	}
	return chk;
}
// The codeword's bit order is the order in time and over the carriers (Phy::encode maps coded bits in order). The lift
// numbers copy t of base column j as j*Z + t, which would put each base column in one contiguous 1/nb of the block: a
// fade, a burst of static or the phase drift at a block's end would then hit one kind of variable (e.g. all the
// degree-1 ones) at once. construct_proto renumbers it t*nb + (j + t) % nb: every base column spread evenly over the
// block, and (the rotation) over the bit positions of a QAM symbol too.
inline void construct_proto(Ldpc &code, const std::vector<int> &B, int mb, int nb, int Z, uint64_t seed)
{
	code.n = nb * Z; code.m = mb * Z;
	code.chk = lift_proto_peg(B, mb, nb, Z, seed);
	for (auto &row : code.chk) for (int &v : row) { const int j = v / Z, t = v % Z; v = t * nb + (j + t) % nb; }
	code.build_vedge();
	code.build_encoder();
}

// Girth helper: returns true iff the Tanner graph has NO 4-cycle (girth > 4). A 4-cycle exists iff two
// distinct checks share two or more common variable neighbours. O(sum over checks of deg^2) worst case.
inline bool has_no_4cycle(const Ldpc &code)
{
	// For each variable, for each unordered pair of its checks, that pair shares this variable. If any
	// pair shares two variables, there is a 4-cycle. Count shared variables per check-pair via a map.
	// Cheaper per-check approach: for each check, mark its vars; for every other check compare — too slow.
	// Use: for each variable v with checks {c_i}, record pairs; a repeated pair => 4-cycle.
	std::vector<std::pair<long,int>> pairs; // (encoded check-pair key, dummy)
	pairs.reserve(1 << 16);
	for (int v = 0; v < code.n; v++) {
		std::vector<int> cs;
		for (auto &e : code.vedge[v]) cs.push_back(e.first);
		std::sort(cs.begin(), cs.end());
		for (size_t i = 0; i < cs.size(); i++)
			for (size_t j = i + 1; j < cs.size(); j++)
				pairs.push_back({ long(cs[i]) * long(code.m) + cs[j], v });
	}
	std::sort(pairs.begin(), pairs.end());
	for (size_t i = 1; i < pairs.size(); i++)
		if (pairs[i].first == pairs[i - 1].first) return false; // same check-pair shared by 2 vars
	return true;
}

} // namespace gqtor
