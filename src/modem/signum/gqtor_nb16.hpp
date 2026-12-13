// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_nb16.hpp: a nonbinary LDPC code over GF(16) for the M-FSK floor (2026-12-13): one code symbol = one tone.
// Construction: the Tanner graph from construct_peg (binary PEG, ldpc_designed.hpp), each edge given a nonzero
// GF(16) coefficient from a fixed generator. Encoding: Gaussian elimination over GF(16) to a systematic form.
// Decoding: belief propagation in the probability domain with the check nodes in the Walsh-Hadamard domain
// (FFT-BP; Davey and MacKay 1998, Barnault and Declercq 2003): ideas only, our own implementation.
#pragma once
#include "ldpc_designed.hpp"
#include <array>
#include <cmath>
#include <vector>

namespace gqtor::nb {

struct GF16 {
	uint8_t ex[32], lg[16];
	GF16() { int x = 1; for (int i = 0; i < 15; i++) { ex[i] = uint8_t(x); lg[x] = uint8_t(i); x <<= 1; if (x & 16) x ^= 0x13; } for (int i = 15; i < 32; i++) ex[i] = ex[i - 15]; lg[0] = 0; }
	uint8_t mul(int a, int b) const { return (a && b) ? ex[lg[a] + lg[b]] : 0; }
	uint8_t inv(int a) const { return ex[(15 - lg[a]) % 15]; }
};
inline const GF16 &gf() { static GF16 g; return g; }

using P16 = std::array<double, 16>;

inline void wht(P16 &a)
{
	for (int h = 1; h < 16; h <<= 1)
		for (int i = 0; i < 16; i += h << 1)
			for (int j = i; j < i + h; j++) { const double x = a[j], y = a[j + h]; a[j] = x + y; a[j + h] = x - y; }
}

struct Code {
	int n = 0, m = 0, k = 0;
	struct Edge { int c, v; uint8_t h; };
	std::vector<Edge> e;
	std::vector<std::vector<int>> ce, ve;          // edges of each check / variable
	std::vector<int> info_pos, piv;                 // systematic encoder
	std::vector<std::vector<uint8_t>> R;            // piv[i] = sum_f R[i][f] x[info_pos[f]]
	std::vector<int> fixed0;                        // free columns beyond k (rank deficiency): sent as 0

	void build(int n_, int m_, const gqtor::DegSpec &spec, uint64_t seed)
	{
		n = n_; m = m_;
		gqtor::Ldpc b; gqtor::construct_peg(b, n, m, gqtor::expand_degspec(spec, n), seed);
		std::mt19937_64 r(seed * 7919 + 1);
		ce.assign(size_t(m), {}); ve.assign(size_t(n), {}); e.clear();
		for (int c = 0; c < m; c++) for (int v : b.chk[size_t(c)]) {
			Edge x{c, v, uint8_t(1 + r() % 15)};
			ce[size_t(c)].push_back(int(e.size())); ve[size_t(v)].push_back(int(e.size())); e.push_back(x);
		}
		// dense H, eliminate
		const GF16 &g = gf();
		std::vector<std::vector<uint8_t>> H(size_t(m), std::vector<uint8_t>(size_t(n), 0));
		for (const auto &x : e) H[size_t(x.c)][size_t(x.v)] = x.h;
		std::vector<int> pivc; int row = 0;
		std::vector<char> isp(size_t(n), 0);
		for (int col = n - 1; col >= 0 && row < m; col--) {   // parity at the high columns first
			int pr = -1; for (int i = row; i < m; i++) if (H[size_t(i)][size_t(col)]) { pr = i; break; }
			if (pr < 0) continue;
			std::swap(H[size_t(pr)], H[size_t(row)]);
			const uint8_t iv = g.inv(H[size_t(row)][size_t(col)]);
			for (int j = 0; j < n; j++) H[size_t(row)][size_t(j)] = g.mul(H[size_t(row)][size_t(j)], iv);
			for (int i = 0; i < m; i++) if (i != row && H[size_t(i)][size_t(col)]) {
				const uint8_t f = H[size_t(i)][size_t(col)];
				for (int j = 0; j < n; j++) H[size_t(i)][size_t(j)] ^= g.mul(f, H[size_t(row)][size_t(j)]);
			}
			pivc.push_back(col); isp[size_t(col)] = 1; row++;
		}
		const int rank = row;
		std::vector<int> fr; for (int j = 0; j < n; j++) if (!isp[size_t(j)]) fr.push_back(j);
		k = n - m;                                       // the design k; extra free columns are fixed to 0
		info_pos.assign(fr.begin(), fr.begin() + std::min<long>(long(fr.size()), k));
		fixed0.assign(fr.begin() + long(info_pos.size()), fr.end());
		piv = pivc;
		R.assign(size_t(rank), std::vector<uint8_t>(info_pos.size(), 0));
		for (int i = 0; i < rank; i++) for (size_t f = 0; f < info_pos.size(); f++) R[size_t(i)][f] = H[size_t(i)][size_t(info_pos[f])];
	}
	// info: k symbols (0..15) -> n symbols
	std::vector<int> encode(const std::vector<int> &info) const
	{
		const GF16 &g = gf();
		std::vector<int> x(size_t(n), 0);
		for (size_t f = 0; f < info_pos.size(); f++) x[size_t(info_pos[f])] = info[f];
		for (size_t i = 0; i < piv.size(); i++) { int s = 0; for (size_t f = 0; f < info_pos.size(); f++) s ^= g.mul(R[i][f], info[f]); x[size_t(piv[i])] = s; }
		return x;
	}
	bool syndrome_ok(const std::vector<int> &x) const
	{
		const GF16 &g = gf();
		for (int c = 0; c < m; c++) { int s = 0; for (int ei : ce[size_t(c)]) s ^= g.mul(e[size_t(ei)].h, x[size_t(e[size_t(ei)].v)]); if (s) return false; }
		return true;
	}
	// lp: n x 16 log-likelihoods (any offset). Returns true and the codeword in x when the syndrome checks.
	bool decode(const std::vector<double> &lp, std::vector<int> &x, int iters = 100, int *used = nullptr) const
	{
		const GF16 &g = gf();
		std::vector<P16> pr(static_cast<size_t>(n)), q(e.size()), r(e.size());
		for (int v = 0; v < n; v++) {
			double mx = -1e300; for (int a = 0; a < 16; a++) mx = std::max(mx, lp[size_t(v) * 16 + size_t(a)]);
			double s = 0; for (int a = 0; a < 16; a++) { pr[size_t(v)][size_t(a)] = std::exp(std::max(-60.0, lp[size_t(v) * 16 + size_t(a)] - mx)); s += pr[size_t(v)][size_t(a)]; }
			for (int a = 0; a < 16; a++) pr[size_t(v)][size_t(a)] /= s;
		}
		for (int f : fixed0) { pr[size_t(f)].fill(1e-30); pr[size_t(f)][0] = 1.0; }
		for (size_t i = 0; i < e.size(); i++) q[i] = pr[size_t(e[i].v)];
		x.assign(size_t(n), 0);
		std::vector<P16> W;
		for (int it = 0; it < iters; it++) {
			// checks
			for (int c = 0; c < m; c++) {
				const auto &E = ce[size_t(c)]; const size_t d = E.size();
				W.assign(d, P16{});
				for (size_t j = 0; j < d; j++) {
					const auto &ed = e[size_t(E[j])];
					for (int a = 0; a < 16; a++) W[j][g.mul(ed.h, a)] = q[size_t(E[j])][size_t(a)];   // z = h x
					wht(W[j]);
				}
				for (size_t j = 0; j < d; j++) {
					P16 p; p.fill(1.0);
					for (size_t jj = 0; jj < d; jj++) if (jj != j) for (int a = 0; a < 16; a++) p[size_t(a)] *= W[jj][size_t(a)];
					wht(p);   // inverse up to 1/16
					const auto &ed = e[size_t(E[j])];
					double s = 0;
					for (int a = 0; a < 16; a++) { const double v = std::max(1e-30, p[g.mul(ed.h, a)]); r[size_t(E[j])][size_t(a)] = v; s += v; }
					for (int a = 0; a < 16; a++) r[size_t(E[j])][size_t(a)] /= s;
				}
			}
			// variables
			for (int v = 0; v < n; v++) {
				const auto &E = ve[size_t(v)];
				P16 post = pr[size_t(v)];
				for (int ei : E) for (int a = 0; a < 16; a++) post[size_t(a)] *= r[size_t(ei)][size_t(a)];
				int ba = 0; for (int a = 1; a < 16; a++) if (post[size_t(a)] > post[size_t(ba)]) ba = a;
				x[size_t(v)] = ba;
				for (int ei : E) {
					P16 o = pr[size_t(v)];
					for (int ej : E) if (ej != ei) for (int a = 0; a < 16; a++) o[size_t(a)] *= r[size_t(ej)][size_t(a)];
					double s = 0; for (int a = 0; a < 16; a++) { o[size_t(a)] = std::max(1e-30, o[size_t(a)]); s += o[size_t(a)]; }
					for (int a = 0; a < 16; a++) o[size_t(a)] /= s;
					q[size_t(ei)] = o;
				}
			}
			if (syndrome_ok(x)) { if (used) *used = it + 1; return true; }
		}
		return false;
	}
};

}  // namespace gqtor::nb
