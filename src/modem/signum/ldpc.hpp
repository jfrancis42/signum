// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// GQTor LDPC coding module (implementation, Phase-1 "long pole"). Self-contained C++17, no external deps.
// Regular Gallager LDPC construction, normalized min-sum belief-propagation decoder, and a systematic
// GF(2) encoder. This is the validated engine (the Python `ldpc` sim measured +1.5-2 dB AWGN / +2.4-6 dB
// fading over the K=7 conv code); this C++ port is built + tested in isolation before it goes anywhere
// near the live modem. Later it moves to src/modem/signum/ and replaces viterbi64.hpp on GQTor links,
// extended to a rate-compatible family (puncturing) for the ladder + IR-HARQ.
//
// Development lives in the git-excluded /wip/ tree (out of GitHub, shipping modem untouched) until the
// owner says integrate-and-ship. No modem files are modified.
#pragma once
#include <cstdint>
#include <cmath>
#include <random>
#include <vector>
#include <algorithm>

namespace gqtor {

struct Ldpc {
	int n = 0, m = 0, k = 0;                    // codeword / parity / info bits (k = n - rank(H))
	std::vector<std::vector<int>> chk;          // chk[c] = var indices in check c (row of H)
	std::vector<std::vector<std::pair<int,int>>> vedge;  // vedge[v] = (check c, index j within chk[c])
	// systematic encoder (filled by build_encoder): pivot (parity) columns + reduced rows
	std::vector<int> pivot_col;                 // size = rank; parity bit position for each reduced row
	std::vector<int> info_pos;                  // size k; codeword columns carrying info bits
	std::vector<std::vector<uint8_t>> red;      // reduced H rows (dense, row-echelon on pivot cols)
	bool enc_ready = false;

	// ---- regular (dv,dc) Gallager construction; m = n*dv/dc, rate = 1 - dv/dc ----
	void construct_regular(int n_, int dv, int dc, uint64_t seed = 1)
	{
		n = n_; m = n * dv / dc;
		std::mt19937_64 rng(seed);
		// socket model: dc*m check sockets, dv*n var sockets, paired by a random permutation; retry edges
		// that duplicate a (check,var) pair. A few global retries if a column/row ends up short.
		for (int attempt = 0; attempt < 200; attempt++) {
			chk.assign(m, {});
			std::vector<int> vs; vs.reserve(size_t(dv) * n);
			for (int v = 0; v < n; v++) for (int d = 0; d < dv; d++) vs.push_back(v);
			std::shuffle(vs.begin(), vs.end(), rng);
			bool ok = true;
			std::vector<std::vector<char>> used(m);        // dup guard per check
			size_t p = 0;
			for (int c = 0; c < m && ok; c++) {
				for (int d = 0; d < dc; d++) {
					// find next socket that isn't a duplicate in this check
					bool placed = false;
					for (size_t t = p; t < vs.size(); t++) {
						int v = vs[t];
						bool dup = false;
						for (int u : chk[c]) if (u == v) { dup = true; break; }
						if (!dup) { std::swap(vs[p], vs[t]); chk[c].push_back(v); p++; placed = true; break; }
					}
					if (!placed) { ok = false; break; }
				}
			}
			if (ok && p == vs.size()) break;
			if (attempt == 199) { /* accept last attempt */ }
		}
		build_vedge();
		build_encoder();
	}

	void build_vedge()
	{
		vedge.assign(n, {});
		for (int c = 0; c < m; c++)
			for (int j = 0; j < int(chk[c].size()); j++)
				vedge[chk[c][j]].push_back({c, j});
	}

	// ---- systematic encoder via GF(2) Gauss-Jordan; handles rank deficiency (k = n - rank) ----
	void build_encoder()
	{
		red.assign(m, std::vector<uint8_t>(n, 0));
		for (int c = 0; c < m; c++) for (int v : chk[c]) red[c][v] = 1;
		std::vector<char> is_pivot_col(n, 0);
		pivot_col.clear();
		int r = 0;
		for (int c = 0; c < m; c++) {
			// find a pivot column for row r among columns not yet pivots with a 1 in row r
			int pc = -1;
			for (int col = 0; col < n; col++) if (!is_pivot_col[col] && red[r][col]) { pc = col; break; }
			if (pc < 0) {                               // row r is dependent -> drop it (swap to bottom)
				std::swap(red[r], red[m - 1 - (m - 1 - r)]);  // no-op safeguard; handle by compaction below
			}
			if (pc < 0) continue;
			is_pivot_col[pc] = 1; pivot_col.push_back(pc);
			for (int rr = 0; rr < m; rr++) if (rr != r && red[rr][pc])
				for (int col = 0; col < n; col++) red[rr][col] ^= red[r][col];
			r++;
			if (r >= m) break;
		}
		// compact reduced rows to the first `rank` rows (rows that produced a pivot)
		red.resize(pivot_col.size());
		int rank = int(pivot_col.size());
		m_rank = rank; k = n - rank;
		info_pos.clear();
		for (int col = 0; col < n; col++) if (!is_pivot_col[col]) info_pos.push_back(col);
		enc_ready = true;
	}
	int m_rank = 0;

	// encode k info bits -> n codeword bits (systematic over info_pos; parity on pivot_col). H*c = 0.
	std::vector<uint8_t> encode(const std::vector<uint8_t> &info) const
	{
		std::vector<uint8_t> c(n, 0);
		for (int i = 0; i < k; i++) c[info_pos[size_t(i)]] = info[size_t(i)] & 1;
		for (int r = 0; r < m_rank; r++) {
			uint8_t par = 0;
			for (int col : info_pos) if (red[size_t(r)][col]) par ^= c[col];
			c[pivot_col[size_t(r)]] = par;
		}
		return c;
	}
	std::vector<uint8_t> extract_info(const std::vector<uint8_t> &cw) const
	{
		std::vector<uint8_t> info(size_t(k), 0);
		for (int i = 0; i < k; i++) info[size_t(i)] = cw[info_pos[size_t(i)]];
		return info;
	}

	bool syndrome_ok(const std::vector<uint8_t> &cw) const
	{
		for (int c = 0; c < m; c++) { uint8_t s = 0; for (int v : chk[c]) s ^= cw[v]; if (s) return false; }
		return true;
	}

	// ---- normalized min-sum BP decode. llr[v] = channel LLR (positive => bit 0). Returns hard bits. ----
	// result.ok = all checks satisfied; result.iters = iterations used.
	struct DecRes { std::vector<uint8_t> hard; bool ok; int iters; };
	DecRes decode(const std::vector<double> &llr, int max_iter = 50, double alpha = 0.75) const
	{
		std::vector<std::vector<double>> Mvc(m), Mcv(m);
		for (int c = 0; c < m; c++) { Mvc[c].assign(chk[c].size(), 0); Mcv[c].assign(chk[c].size(), 0); }
		for (int c = 0; c < m; c++) for (int j = 0; j < int(chk[c].size()); j++) Mvc[c][j] = llr[chk[c][j]];
		std::vector<uint8_t> hard(n, 0);
		DecRes res; res.ok = false; res.iters = 0;
		for (int it = 0; it < max_iter; it++) {
			res.iters = it + 1;
			// check update: normalized min-sum (sign product x min-magnitude, excluding self)
			for (int c = 0; c < m; c++) {
				int deg = int(chk[c].size());
				double min1 = 1e18, min2 = 1e18; int argmin = -1; int sgn = 1;
				for (int j = 0; j < deg; j++) {
					double a = std::fabs(Mvc[c][j]);
					if (Mvc[c][j] < 0) sgn = -sgn;
					if (a < min1) { min2 = min1; min1 = a; argmin = j; }
					else if (a < min2) min2 = a;
				}
				for (int j = 0; j < deg; j++) {
					int s = (Mvc[c][j] < 0) ? -sgn : sgn;   // overall sign excluding j
					double mag = (j == argmin) ? min2 : min1;
					Mcv[c][j] = alpha * double(s) * mag;
				}
			}
			// var update + totals + hard decision
			for (int v = 0; v < n; v++) {
				double tot = llr[v];
				for (auto &e : vedge[v]) tot += Mcv[e.first][e.second];
				hard[v] = (tot < 0) ? 1 : 0;
				for (auto &e : vedge[v]) Mvc[e.first][e.second] = tot - Mcv[e.first][e.second];
			}
			if (syndrome_ok(hard)) { res.ok = true; break; }
		}
		res.hard = std::move(hard);
		return res;
	}
};

}  // namespace gqtor
