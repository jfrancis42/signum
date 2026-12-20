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
#include "knobs.hpp"
#include <cstdint>
#include <cmath>
#include <random>
#include <vector>
#include <string>
#include <cstdlib>
#include <algorithm>

namespace gqtor {

struct Ldpc {
	int n = 0, m = 0, k = 0;                    // codeword / parity / info bits (k = n - rank(H))
	std::vector<std::vector<int>> chk;          // chk[c] = var indices in check c (row of H)
	std::vector<std::vector<std::pair<int,int>>> vedge;  // vedge[v] = (check c, index j within chk[c])
	// the same graph flattened (build_vedge): check c's edges are [cofs[c], cofs[c+1]) with variables cvar[],
	// variable v's edges vflat[vofs[v] .. vofs[v+1]) index those edges in vedge's order (decode's fast path)
	std::vector<int> cofs, cvar, vofs, vflat;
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
		cofs.assign(size_t(m) + 1, 0); cvar.clear();
		for (int c = 0; c < m; c++) { cofs[size_t(c) + 1] = cofs[size_t(c)] + int(chk[c].size()); for (int v : chk[c]) cvar.push_back(v); }
		vofs.assign(size_t(n) + 1, 0); vflat.clear();
		for (int v = 0; v < n; v++) { vofs[size_t(v) + 1] = vofs[size_t(v)] + int(vedge[v].size()); for (auto &e : vedge[v]) vflat.push_back(cofs[size_t(e.first)] + e.second); }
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
		if (int(cofs.size()) == m + 1) {
			for (int c = 0; c < m; c++) { uint8_t s = 0; for (int i = cofs[size_t(c)]; i < cofs[size_t(c) + 1]; i++) s ^= cw[size_t(cvar[size_t(i)])]; if (s) return false; }
			return true;
		}
		for (int c = 0; c < m; c++) { uint8_t s = 0; for (int v : chk[c]) s ^= cw[v]; if (s) return false; }
		return true;
	}

	// ---- normalized min-sum BP decode. llr[v] = channel LLR (positive => bit 0). Returns hard bits. ----
	// result.ok = all checks satisfied; result.iters = iterations used.
	struct DecRes { std::vector<uint8_t> hard; bool ok; int iters; };
	// 2026-12-07 (S/N idea 6): GQTOR_LDPC=spa decodes with sum-product (tanh rule) instead of normalised
	// min-sum (off by default), GQTOR_LDPC_IT=N iterations (default 50). Measured on BPSK/AWGN, 3000 blocks:
	// SL5's rate-1/4 code 0.22 dB better at 50 iterations, 0.4 dB at 200; ~0.4-0.5 dB on the 1/12 and 1/24
	// codes. Through the whole burst receiver (300 blocks per point, SL5-SL14) only ~0.1 dB, at 1.5-2.6x the
	// decoder CPU: not adopted on the current ladder; to be re-measured on the floor rungs. The decoder stops as soon as every check holds, so the extra iterations cost
	// CPU only on blocks that are struggling. Needs true LLRs (Phy's are: 4 a y |h|^2 / sigma^2).
	static int ldpc_mode() { static const int m = [] { const char *e = SIGNUM_KNOB("GQTOR_LDPC"); return e && std::string(e) == "spa" ? 1 : 0; }(); return m; }
	// (A give-up rule for decodes that stop improving was measured on 2026-12-07 and not adopted: ~10 % less CPU, but
	// it lost blocks that converge late.)
	int failed_checks(const std::vector<uint8_t> &hard) const
	{
		int f = 0;
		for (int c = 0; c < m; c++) { int x = 0; for (int v : chk[c]) x ^= hard[size_t(v)]; f += x; }
		return f;
	}
	static int ldpc_iters(int dflt) { static const int it = [] { const char *e = SIGNUM_KNOB("GQTOR_LDPC_IT"); return e ? std::atoi(e) : 0; }(); return it > 0 ? it : dflt; }
	// post (optional): the a-posteriori totals of the last iteration (channel + every check), for iterative
	// demapping (BICM-ID, gqtor_mfsk.hpp); nothing else changes when it is given.
	DecRes decode(const std::vector<double> &llr, int max_iter = 50, double alpha = 0.75, std::vector<double> *post = nullptr) const
	{
		if (ldpc_mode() == 1) return decode_spa(llr, ldpc_iters(max_iter), post);
		max_iter = ldpc_iters(max_iter);
		static const bool flat = [] { const char *e = SIGNUM_KNOB("GQTOR_FASTDSP"); return !e || std::atoi(e) != 0; }();
		if (layered() && !post && int(cofs.size()) == m + 1) return decode_layered(llr, max_iter, layer_alpha(alpha));
		if (flat && int(cofs.size()) == m + 1 && int(vofs.size()) == n + 1) return decode_flat(llr, max_iter, alpha, post);
		std::vector<std::vector<double>> Mvc(m), Mcv(m);
		for (int c = 0; c < m; c++) { Mvc[c].assign(chk[c].size(), 0); Mcv[c].assign(chk[c].size(), 0); }
		for (int c = 0; c < m; c++) for (int j = 0; j < int(chk[c].size()); j++) Mvc[c][j] = llr[chk[c][j]];
		std::vector<uint8_t> hard(n, 0);
		if (post) post->assign(size_t(n), 0.0);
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
					Mcv[c][j] = (deg == 2 ? 1.0 : alpha) * double(s) * mag;   // a 2-variable check is exact unscaled
				}
			}
			// var update + totals + hard decision
			for (int v = 0; v < n; v++) {
				double tot = llr[v];
				for (auto &e : vedge[v]) tot += Mcv[e.first][e.second];
				hard[v] = (tot < 0) ? 1 : 0;
				if (post) (*post)[size_t(v)] = tot;
				for (auto &e : vedge[v]) Mvc[e.first][e.second] = tot - Mcv[e.first][e.second];
			}
			if (syndrome_ok(hard)) { res.ok = true; break; }
		}
		res.hard = std::move(hard);
		return res;
	}
	// decode() on the flattened graph (2026-12-12): the same arithmetic in the same order, contiguous arrays and no
	// per-check allocations (the LDPC was ~20 % of the GQTor receiver's CPU). GQTOR_FASTDSP=0: the nested version.
	DecRes decode_flat(const std::vector<double> &llr, int max_iter, double alpha, std::vector<double> *post = nullptr) const
	{
		const size_t E = cvar.size();
		thread_local std::vector<double> Mvc, Mcv;
		Mvc.resize(E); Mcv.resize(E);
		for (size_t e = 0; e < E; e++) Mvc[e] = llr[size_t(cvar[e])];
		std::vector<uint8_t> hard(n, 0);
		if (post) post->assign(size_t(n), 0.0);
		DecRes res; res.ok = false; res.iters = 0;
		for (int it = 0; it < max_iter; it++) {
			res.iters = it + 1;
			for (int c = 0; c < m; c++) {
				const int b = cofs[size_t(c)], deg = cofs[size_t(c) + 1] - b;
				const double *mv = &Mvc[size_t(b)]; double *mc = &Mcv[size_t(b)];
				double min1 = 1e18, min2 = 1e18; int argmin = -1; int sgn = 1;
				for (int j = 0; j < deg; j++) {
					double a = std::fabs(mv[j]);
					if (mv[j] < 0) sgn = -sgn;
					if (a < min1) { min2 = min1; min1 = a; argmin = j; }
					else if (a < min2) min2 = a;
				}
				const double sc = deg == 2 ? 1.0 : alpha;
				for (int j = 0; j < deg; j++) {
					int s = (mv[j] < 0) ? -sgn : sgn;
					double mag = (j == argmin) ? min2 : min1;
					mc[j] = sc * double(s) * mag;
				}
			}
			for (int v = 0; v < n; v++) {
				double tot = llr[size_t(v)];
				const int a = vofs[size_t(v)], z = vofs[size_t(v) + 1];
				for (int i = a; i < z; i++) tot += Mcv[size_t(vflat[size_t(i)])];
				hard[size_t(v)] = (tot < 0) ? 1 : 0;
				if (post) (*post)[size_t(v)] = tot;
				for (int i = a; i < z; i++) Mvc[size_t(vflat[size_t(i)])] = tot - Mcv[size_t(vflat[size_t(i)])];
			}
			if (syndrome_ok(hard)) { res.ok = true; break; }
		}
		res.hard = std::move(hard);
		return res;
	}
	// GQTOR_LDPC_LAYER (hiSL, 2026-12-19; ON by default since 2026-12-20, =0 = the flooding schedule): the same normalised min-sum, but with a
	// layered (row-by-row, "serial") schedule: each check reads the variables' totals as the checks before it in the
	// same iteration have just left them, instead of as the previous iteration left them (the flooding schedule).
	// Information crosses the graph about twice as fast, so a block that will decode needs about half the iterations
	// (less CPU), and a block that needs more than the cap at flooding (the high-rate codes near their threshold)
	// gets them. The layered schedule is a textbook decoder (e.g. Hocevar 2004, Mansour and Shanbhag 2003); the
	// implementation is our own. Receiver only. GQTOR_LDPC_LAYER_A=<alpha>: its normalisation (default: the caller's).
	static bool layered() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_LDPC_LAYER"); return !e || std::atoi(e) != 0; }(); return v; }
	static double layer_alpha(double dflt) { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_LDPC_LAYER_A"); return e ? std::atof(e) : 0.0; }(); return v > 0 ? v : dflt; }
	DecRes decode_layered(const std::vector<double> &llr, int max_iter, double alpha) const
	{
		const size_t E = cvar.size();
		thread_local std::vector<double> R, Q, T;
		R.assign(E, 0.0); Q.assign(size_t(n), 0.0);
		for (int v = 0; v < n; v++) Q[size_t(v)] = llr[size_t(v)];
		std::vector<uint8_t> hard(size_t(n), 0);
		DecRes res; res.ok = false; res.iters = 0;
		for (int it = 0; it < max_iter; it++) {
			res.iters = it + 1;
			for (int c = 0; c < m; c++) {
				const int b = cofs[size_t(c)], deg = cofs[size_t(c) + 1] - b;
				if (T.size() < size_t(deg)) T.resize(size_t(deg));
				double min1 = 1e18, min2 = 1e18; int argmin = -1; int sgn = 1;
				for (int j = 0; j < deg; j++) {
					const double t = Q[size_t(cvar[size_t(b + j)])] - R[size_t(b + j)];
					T[size_t(j)] = t;
					const double a = std::fabs(t);
					if (t < 0) sgn = -sgn;
					if (a < min1) { min2 = min1; min1 = a; argmin = j; }
					else if (a < min2) min2 = a;
				}
				const double sc = deg == 2 ? 1.0 : alpha;
				for (int j = 0; j < deg; j++) {
					const double t = T[size_t(j)];
					const int s = (t < 0) ? -sgn : sgn;
					const double r = sc * double(s) * ((j == argmin) ? min2 : min1);
					R[size_t(b + j)] = r;
					Q[size_t(cvar[size_t(b + j)])] = t + r;
				}
			}
			for (int v = 0; v < n; v++) hard[size_t(v)] = Q[size_t(v)] < 0 ? 1 : 0;
			if (syndrome_ok(hard)) { res.ok = true; break; }
		}
		res.hard = std::move(hard);
		return res;
	}
	// Sum-product with the phi(x) = -ln tanh(x/2) form (self-inverse), messages clamped for stability.
	static double spa_phi(double x) { x = std::min(std::max(x, 1e-9), 40.0); return -std::log(std::tanh(0.5 * x)); }
	DecRes decode_spa(const std::vector<double> &llr, int max_iter, std::vector<double> *post = nullptr) const
	{
		if (post) post->assign(size_t(n), 0.0);
		std::vector<std::vector<double>> Mvc(m), Mcv(m);
		for (int c = 0; c < m; c++) { Mvc[c].assign(chk[c].size(), 0); Mcv[c].assign(chk[c].size(), 0); }
		for (int c = 0; c < m; c++) for (int j = 0; j < int(chk[c].size()); j++) Mvc[c][j] = llr[chk[c][j]];
		std::vector<uint8_t> hard(n, 0);
		std::vector<double> ph;
		DecRes res; res.ok = false; res.iters = 0;
		for (int it = 0; it < max_iter; it++) {
			res.iters = it + 1;
			for (int c = 0; c < m; c++) {
				const int deg = int(chk[c].size());
				ph.resize(size_t(deg));
				double S = 0; int sgn = 1;
				for (int j = 0; j < deg; j++) { const double v = Mvc[c][j]; if (v < 0) sgn = -sgn; ph[size_t(j)] = spa_phi(std::fabs(v)); S += ph[size_t(j)]; }
				for (int j = 0; j < deg; j++) {
					const int s = (Mvc[c][j] < 0) ? -sgn : sgn;
					Mcv[c][j] = double(s) * std::min(spa_phi(std::max(S - ph[size_t(j)], 1e-12)), 40.0);
				}
			}
			for (int v = 0; v < n; v++) {
				double tot = llr[v];
				for (auto &e : vedge[v]) tot += Mcv[e.first][e.second];
				hard[v] = (tot < 0) ? 1 : 0;
				if (post) (*post)[size_t(v)] = tot;
				for (auto &e : vedge[v]) Mvc[e.first][e.second] = tot - Mcv[e.first][e.second];
			}
			if (syndrome_ok(hard)) { res.ok = true; break; }
		}
		res.hard = std::move(hard);
		return res;
	}
};

}  // namespace gqtor
