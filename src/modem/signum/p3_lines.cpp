// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of p3_lines.hpp.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "p3_lines.hpp"
#include "p3_levels.hpp"
#include "cw_notch.hpp"
#include "knobs.hpp"

namespace fmodem::p3 {

bool lines_on() { static const bool v = SIGNUM_KNOB("P3_LINES_OLD") == nullptr; return v; }
bool lines_dbg() { static const bool v = SIGNUM_KNOB("P3_LINES_DBG") != nullptr; return v; }

LineStats cancel_lines(std::vector<std::vector<std::complex<double>>> &rows, int p0)
{
	typedef std::complex<double> cd;
	LineStats st;
	static const int max_lines = [] { const char *e = SIGNUM_KNOB("P3_LINES_MAX"); return e ? std::atoi(e) : 6; }();
	// the tones measured: at least 32 pulses after p0
	std::vector<int> use;
	int N = 0;
	for (size_t k = 0; k < rows.size(); k++) {
		const int n = int(rows[k].size()) - p0;
		if (n < 32) continue;
		if (!N) N = n;
		if (n == N) use.push_back(int(k));
	}
	const int K = int(use.size());
	if (K < 1) return st;
	int M = 64; while (M < 4 * N) M <<= 1;
	// Thresholds. A white row's spectrum, over its mean, is exponential in every bin; N of the M bins are independent.
	// Joint: the sum over K tones is Gamma(K); K + 5.6 sqrt(K) + 1 is its 1e-5 point for K = 14..18, and the
	// logarithm moves it with the number of bins. A tone takes part in a joint line from 2.5 (P3_LINES_PART),
	// and the line's share of the fit is what is taken out (below). Single: one bin of K N at 1 in 1000.
	const double t_joint = double(K) + 5.6 * std::sqrt(double(K)) + 1.0 + std::log(double(N) / 73.0);
	static const double t_part = [] { const char *e = SIGNUM_KNOB("P3_LINES_PART"); return e ? std::atof(e) : 2.5; }();
	const double t_single = std::log(double(K) * double(N) / 1e-3);
	std::vector<std::vector<double>> P(static_cast<size_t>(K), std::vector<double>(static_cast<size_t>(M)));
	std::vector<double> p0w(static_cast<size_t>(K), 0.0);
	std::vector<bool> stale(static_cast<size_t>(K), true);
	std::vector<cd> A(static_cast<size_t>(M));
	auto spectrum = [&](int i) {
		const auto &r = rows[size_t(use[size_t(i)])];
		double pw = 0;
		for (int p = 0; p < N; p++) { A[size_t(p)] = r[size_t(p0 + p)]; pw += std::norm(A[size_t(p)]); }
		std::fill(A.begin() + N, A.end(), cd(0, 0));
		p0w[size_t(i)] = pw / N;
		signum::cwdetail::fft(A.data(), M, -1);
		const double sc = pw > 0 ? 1.0 / pw : 0.0;          // |X|^2 / (N x mean power)
		for (int b = 0; b < M; b++) P[size_t(i)][size_t(b)] = std::norm(A[size_t(b)]) * sc;
		stale[size_t(i)] = false;
	};
	// the line at f (turns per pulse) of tone i, fitted on the measured pulses, subtracted from all
	auto fit = [&](int i, double f) {
		const auto &r = rows[size_t(use[size_t(i)])];
		cd a = 0;
		const cd w = std::polar(1.0, -2 * M_PI * f);
		cd e = 1;
		for (int p = 0; p < N; p++) { a += r[size_t(p0 + p)] * e; e *= w; }
		return a / double(N);
	};
	auto subtract = [&](int i, double f, cd a) {
		auto &r = rows[size_t(use[size_t(i)])];
		for (int p = 0; p < int(r.size()); p++) r[size_t(p)] -= a * std::polar(1.0, 2 * M_PI * f * double(p - p0));
		stale[size_t(i)] = true;
	};
	// the peak's place between bins, from the bin and its two neighbours
	auto refine = [&](const std::vector<double> &S, int b) {
		const double l = S[size_t((b + M - 1) % M)], c = S[size_t(b)], r = S[size_t((b + 1) % M)];
		const double den = l - 2 * c + r;
		const double d = den < 0 ? std::clamp(0.5 * (l - r) / den, -0.5, 0.5) : 0.0;
		return (double(b) + d) / double(M);
	};
	std::vector<double> J(static_cast<size_t>(M));
	for (int it = 0; it < max_lines; it++) {
		for (int i = 0; i < K; i++) if (stale[size_t(i)]) spectrum(i);
		std::fill(J.begin(), J.end(), 0.0);
		for (int i = 0; i < K; i++) for (int b = 0; b < M; b++) J[size_t(b)] += P[size_t(i)][size_t(b)];
		const int bj = int(std::max_element(J.begin(), J.end()) - J.begin());
		if (K >= 4 && J[size_t(bj)] > t_joint) {
			const double f = refine(J, bj);
			int took = 0;
			for (int i = 0; i < K; i++) {
				const double s = std::max({P[size_t(i)][size_t(bj)], P[size_t(i)][size_t((bj + 1) % M)], P[size_t(i)][size_t((bj + M - 1) % M)]});
				if (s < t_part) continue;
				// what the fit holds is the line plus the data's own share at that place (1 in the units of s): the
				// line's part of it is 1 - 1/s, and that much is taken out (all of a strong line, none of a doubtful one)
				const cd a = fit(i, f) * (1.0 - 1.0 / s);
				st.worst = std::max(st.worst, p0w[size_t(i)] > 0 ? std::norm(a) / p0w[size_t(i)] : 0.0);
				subtract(i, f, a); took++;
			}
			if (lines_dbg()) std::fprintf(stderr, "[lines] joint line at %.4f turns/pulse (%.1f Hz from the tones), sum %.1f over %d tones (limit %.1f), taken out of %d\n", f, (f > 0.5 ? f - 1 : f) * 100.0, J[size_t(bj)], K, t_joint, took);
			if (took) { st.joint++; continue; }
		}
		int bi = -1, bb = 0; double best = t_single;
		for (int i = 0; i < K; i++) {
			const int b = int(std::max_element(P[size_t(i)].begin(), P[size_t(i)].end()) - P[size_t(i)].begin());
			if (P[size_t(i)][size_t(b)] > best) { best = P[size_t(i)][size_t(b)]; bi = i; bb = b; }
		}
		if (bi < 0) break;
		const double f = refine(P[size_t(bi)], bb);
		const cd a = fit(bi, f);
		st.worst = std::max(st.worst, p0w[size_t(bi)] > 0 ? std::norm(a) / p0w[size_t(bi)] : 0.0);
		if (lines_dbg()) std::fprintf(stderr, "[lines] tone %d: line at %.4f turns/pulse (%.1f Hz off), %.1f (limit %.1f)\n", use[size_t(bi)], f, (f > 0.5 ? f - 1 : f) * 100.0, best, t_single);
		subtract(bi, f, a);
		st.single++;
	}
	return st;
}

LineStats cancel_lines(std::vector<std::array<std::complex<double>, 18>> &zf, const Layout &L)
{
	const int NP = std::min(L.npulses(), int(zf.size()));
	if (NP < 41) return {};
	// the data pulses: the last section's; its tones
	int first = 0;
	const Section &sec = L.section(NP - 1, first);
	const int p0 = std::max(first, 9);
	std::vector<std::vector<std::complex<double>>> rows(18);
	for (int j = 0; j < sec.n; j++) {
		const int k = sec.even[j];
		rows[size_t(k)].resize(size_t(NP));
		for (int p = 0; p < NP; p++) rows[size_t(k)][size_t(p)] = zf[size_t(p)][size_t(k)];
	}
	const LineStats st = cancel_lines(rows, p0);
	if (st.joint || st.single)
		for (int k = 0; k < 18; k++)
			if (!rows[size_t(k)].empty())
				for (int p = 0; p < NP; p++) zf[size_t(p)][size_t(k)] = rows[size_t(k)][size_t(p)];
	return st;
}

}  // namespace fmodem::p3
