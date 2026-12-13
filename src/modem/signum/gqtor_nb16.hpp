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

// GF(2^P): P = 4 (x^4 + x + 1) or 8 (x^8 + x^4 + x^3 + x^2 + 1)
template <int P> struct GFq {
	static constexpr int q = 1 << P, poly = P == 4 ? 0x13 : 0x11D;
	uint8_t ex[2 * q], lg[q];
	GFq() { int x = 1; for (int i = 0; i < q - 1; i++) { ex[i] = uint8_t(x); lg[x] = uint8_t(i); x <<= 1; if (x & q) x ^= poly; } for (int i = q - 1; i < 2 * q; i++) ex[i] = ex[i - (q - 1)]; lg[0] = 0; }
	uint8_t mul(int a, int b) const { return (a && b) ? ex[lg[a] + lg[b]] : 0; }
	uint8_t inv(int a) const { return ex[(q - 1 - lg[a]) % (q - 1)]; }
};
template <int P> inline const GFq<P> &gfq() { static GFq<P> g; return g; }
using GF16 = GFq<4>;
inline const GF16 &gf() { return gfq<4>(); }

using P16 = std::array<double, 16>;

template <size_t Q> inline void wht(std::array<double, Q> &a)
{
	for (size_t h = 1; h < Q; h <<= 1)
		for (size_t i = 0; i < Q; i += h << 1)
			for (size_t j = i; j < i + h; j++) { const double x = a[j], y = a[j + h]; a[j] = x + y; a[j + h] = x - y; }
}

template <int P> struct CodeT {
	static constexpr int q = 1 << P;
	using PV = std::array<double, size_t(1 << P)>;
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
			Edge x{c, v, uint8_t(1 + r() % uint64_t(q - 1))};
			ce[size_t(c)].push_back(int(e.size())); ve[size_t(v)].push_back(int(e.size())); e.push_back(x);
		}
		// dense H, eliminate
		const GFq<P> &g = gfq<P>();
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
	// info: k symbols (0..q-1) -> n symbols
	std::vector<int> encode(const std::vector<int> &info) const
	{
		const GFq<P> &g = gfq<P>();
		std::vector<int> x(size_t(n), 0);
		for (size_t f = 0; f < info_pos.size(); f++) x[size_t(info_pos[f])] = info[f];
		for (size_t i = 0; i < piv.size(); i++) { int s = 0; for (size_t f = 0; f < info_pos.size(); f++) s ^= g.mul(R[i][f], info[f]); x[size_t(piv[i])] = s; }
		return x;
	}
	bool syndrome_ok(const std::vector<int> &x) const
	{
		const GFq<P> &g = gfq<P>();
		for (int c = 0; c < m; c++) { int s = 0; for (int ei : ce[size_t(c)]) s ^= g.mul(e[size_t(ei)].h, x[size_t(e[size_t(ei)].v)]); if (s) return false; }
		return true;
	}
	// lp: n x q log-likelihoods (any offset). Returns true and the codeword in x when the syndrome checks.
	bool decode(const std::vector<double> &lp, std::vector<int> &x, int iters = 100, int *used = nullptr) const
	{
		const GFq<P> &g = gfq<P>();
		std::vector<PV> pr(static_cast<size_t>(n)), qm(e.size()), r(e.size());
		for (int v = 0; v < n; v++) {
			double mx = -1e300; for (int a = 0; a < q; a++) mx = std::max(mx, lp[size_t(v) * size_t(q) + size_t(a)]);
			double s = 0; for (int a = 0; a < q; a++) { pr[size_t(v)][size_t(a)] = std::exp(std::max(-60.0, lp[size_t(v) * size_t(q) + size_t(a)] - mx)); s += pr[size_t(v)][size_t(a)]; }
			for (int a = 0; a < q; a++) pr[size_t(v)][size_t(a)] /= s;
		}
		for (int f : fixed0) { pr[size_t(f)].fill(1e-30); pr[size_t(f)][0] = 1.0; }
		for (size_t i = 0; i < e.size(); i++) qm[i] = pr[size_t(e[i].v)];
		x.assign(size_t(n), 0);
		std::vector<PV> W;
		for (int it = 0; it < iters; it++) {
			// checks
			for (int c = 0; c < m; c++) {
				const auto &E = ce[size_t(c)]; const size_t d = E.size();
				W.assign(d, PV{});
				for (size_t j = 0; j < d; j++) {
					const auto &ed = e[size_t(E[j])];
					for (int a = 0; a < q; a++) W[j][g.mul(ed.h, a)] = qm[size_t(E[j])][size_t(a)];   // z = h x
					wht(W[j]);
				}
				for (size_t j = 0; j < d; j++) {
					PV p; p.fill(1.0);
					for (size_t jj = 0; jj < d; jj++) if (jj != j) for (int a = 0; a < q; a++) p[size_t(a)] *= W[jj][size_t(a)];
					wht(p);   // inverse up to 1/q
					const auto &ed = e[size_t(E[j])];
					double s = 0;
					for (int a = 0; a < q; a++) { const double v = std::max(1e-30, p[g.mul(ed.h, a)]); r[size_t(E[j])][size_t(a)] = v; s += v; }
					for (int a = 0; a < q; a++) r[size_t(E[j])][size_t(a)] /= s;
				}
			}
			// variables
			for (int v = 0; v < n; v++) {
				const auto &E = ve[size_t(v)];
				PV post = pr[size_t(v)];
				for (int ei : E) for (int a = 0; a < q; a++) post[size_t(a)] *= r[size_t(ei)][size_t(a)];
				int ba = 0; for (int a = 1; a < q; a++) if (post[size_t(a)] > post[size_t(ba)]) ba = a;
				x[size_t(v)] = ba;
				for (int ei : E) {
					PV o = pr[size_t(v)];
					for (int ej : E) if (ej != ei) for (int a = 0; a < q; a++) o[size_t(a)] *= r[size_t(ej)][size_t(a)];
					double s = 0; for (int a = 0; a < q; a++) { o[size_t(a)] = std::max(1e-30, o[size_t(a)]); s += o[size_t(a)]; }
					for (int a = 0; a < q; a++) o[size_t(a)] /= s;
					qm[size_t(ei)] = o;
				}
			}
			if (syndrome_ok(x)) { if (used) *used = it + 1; return true; }
		}
		return false;
	}
};

using Code = CodeT<4>;     // GF(16): one code symbol = one 16-FSK tone
using Code256 = CodeT<8>;  // GF(256): one code symbol = two 16-FSK tones (GQTOR_MFSK_Q=256)

}  // namespace gqtor::nb
