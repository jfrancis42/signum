// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// GQTor PHY module (reusable) — factored from engine_test.cpp's validated chain so the link-layer
// simulator (and later the station) share one encoder/decoder. One LDPC block per frame, laid on a
// multicarrier QPSK/QAM grid (cyclic prefix + pilot pulses), coherent pilot-aided detection. encode and
// decode reconstruct the identical grid layout from (nsym, nc, pilot-period), so no side metadata is
// passed. Channel application is left to the caller (channel.hpp / hfsim). Git-excluded (/wip/).
#pragma once
#include <algorithm>
#include <complex>
#include <vector>
#include <cmath>
#include "ldpc.hpp"

namespace gqtor {
using cd = std::complex<double>;

struct Phy {
	static constexpr double kFs = 9600.0;
	static constexpr int kBody = 96, kCP = 24, kStride = kCP + kBody;
	static constexpr double kF0 = 500.0;
	int nc = 16, pilotP = 6;

	// --- square M-QAM (M=4/16/64), Gray per-axis ---
	// Rectangular QAM with an asymmetric bit split: hi bits on the I (real) axis, hq on Q (imag). For even b
	// this is square QAM (hi==hq==b/2) exactly as before; for b==1 it is BPSK (hi=1, hq=0: a single +/-1 on the
	// real axis, nothing on imag). energy is normalised so the mean symbol energy is 1 for every order.
	struct Qam {
		int M, b, hi, hq; double scale;
		std::vector<double> ampI, ampQ; std::vector<std::vector<uint8_t>> gbI, gbQ;
		static void build_axis(int nbits, double scale, std::vector<double> &amp, std::vector<std::vector<uint8_t>> &gb) {
			const int L = 1 << nbits; amp.assign(size_t(L), 0.0); gb.assign(size_t(L), std::vector<uint8_t>(size_t(nbits), 0));
			for (int n = 0; n < L; n++) { amp[size_t(n)] = double(2 * n - (L - 1)) / scale; int g = n ^ (n >> 1);
				for (int j = 0; j < nbits; j++) gb[size_t(n)][size_t(j)] = (g >> (nbits - 1 - j)) & 1; }
		}
		explicit Qam(int M_) : M(M_) {
			b = 0; for (int t = M; t > 1; t >>= 1) b++;
			hi = (b + 1) / 2; hq = b / 2;                      // b=1 -> 1,0 (BPSK); even b -> b/2,b/2 (square)
			const int Li = 1 << hi, Lq = 1 << hq;
			scale = std::sqrt((double(Li) * Li - 1.0 + double(Lq) * Lq - 1.0) / 3.0);
			if (scale <= 0.0) scale = 1.0;                     // (only if both axes 1 level, which b>=1 precludes)
			build_axis(hi, scale, ampI, gbI);
			build_axis(hq, scale, ampQ, gbQ);                  // hq may be 0 -> one level at 0 -> imag unused
		}
		static double demap_axis(const uint8_t *hb, int nbits, const std::vector<double> &amp) {
			if (nbits == 0) return 0.0; int gv = 0; for (int j = 0; j < nbits; j++) gv = (gv << 1) | hb[j];
			const int L = 1 << nbits; for (int n = 0; n < L; n++) if ((n ^ (n >> 1)) == gv) return amp[size_t(n)]; return 0.0;
		}
		cd map(const uint8_t *bits) const { return cd(demap_axis(bits, hi, ampI), demap_axis(bits + hi, hq, ampQ)); }
		static void axis_llr(double r, double rel, double *out, int nbits, const std::vector<double> &amp,
		                     const std::vector<std::vector<uint8_t>> &gb) {
			const int L = 1 << nbits;
			for (int j = 0; j < nbits; j++) { double m1 = 1e18, m0 = 1e18;
				for (int n = 0; n < L; n++) { double d = r - amp[size_t(n)]; d *= d;
					if (gb[size_t(n)][size_t(j)]) { if (d < m1) m1 = d; } else { if (d < m0) m0 = d; } }
				out[j] = rel * (m1 - m0); }
		}
	};

	std::vector<std::vector<cd>> table(int ns) const {
		std::vector<std::vector<cd>> w(size_t(nc), std::vector<cd>(size_t(ns), cd(0, 0)));
		for (int k = 0; k < nc; k++) { double f = kF0 + 100.0 * k; for (int i = 0; i < ns; i++) w[size_t(k)][size_t(i)] = std::polar(1.0, 2 * M_PI * f * i / kFs); }
		return w;
	}
	// deterministic grid layout: pilot pulse, then data pulses (nc syms) with a pilot every P, trailing pilot
	void layout(int nsym, int &np, std::vector<int> &ppos, std::vector<std::pair<int,int>> &dmap) const {
		ppos.clear(); dmap.clear(); int p = 0, di = 0;
		ppos.push_back(p++);                                   // lead pilot
		int dpulses = (nsym + nc - 1) / nc;
		for (int dp = 0; dp < dpulses; dp++) {
			for (int k = 0; k < nc && di < nsym; k++) { dmap.push_back({p, k}); di++; }
			p++;
			if ((dp + 1) % pilotP == 0) ppos.push_back(p++);
		}
		ppos.push_back(p++);                                   // trailing pilot
		np = p;
	}

	// encode one LDPC codeword of `code` as M-QAM onto the grid -> real waveform
	std::vector<float> encode(const Ldpc &code, const Qam &q, const std::vector<uint8_t> &info) const {
		auto cw = code.encode(info); const int ncoded = code.n, b = q.b;
		const int nsym = (ncoded + b - 1) / b;
		int np; std::vector<int> ppos; std::vector<std::pair<int,int>> dmap; layout(nsym, np, ppos, dmap);
		std::vector<std::vector<cd>> grid(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
		for (int pp : ppos) for (int k = 0; k < nc; k++) grid[size_t(pp)][size_t(k)] = cd(1, 0);
		std::vector<uint8_t> grp(size_t(b), 0);
		for (int s = 0; s < nsym; s++) {
			for (int i = 0; i < b; i++) { int idx = s * b + i; grp[size_t(i)] = (idx < ncoded) ? cw[size_t(idx)] : 0; }
			grid[size_t(dmap[size_t(s)].first)][size_t(dmap[size_t(s)].second)] = q.map(grp.data());
		}
		auto w = table(np * kStride);
		std::vector<float> y(size_t(np * kStride), 0.f);
		for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { cd s = grid[size_t(p)][size_t(k)]; const auto &wk = w[size_t(k)];
			for (int i = 0; i < kStride; i++) { int idx = p * kStride + i; y[size_t(idx)] += float((s * wk[size_t(idx)]).real()); } }
		return y;
	}

	struct RxOut { bool ok = false; int iters = 0; std::vector<uint8_t> info; };
	// decode a received waveform at the given rung.
	//   cw_cancel   = per-carrier CW cancellation (frequency-domain auto-notch) for narrowband QRM.
	//   blank_sigma = impulse blanking (time-domain) for QRN: >0 zeroes samples whose |y| exceeds
	//                 blank_sigma x the robust (MAD) noise estimate; 0 = off. Production gates this on
	//                 detected impulse activity (blanking clean high-PAPR peaks hurts a little).
	RxOut decode(const Ldpc &code, const Qam &q, std::vector<float> y, bool cw_cancel = true, double blank_sigma = 0) const {
		const int ncoded = code.n, b = q.b; const int nsym = (ncoded + b - 1) / b;
		int np; std::vector<int> ppos; std::vector<std::pair<int,int>> dmap; layout(nsym, np, ppos, dmap);
		// time-domain impulse blanking (before demod, where impulses are localized)
		if (blank_sigma > 0 && !y.empty()) {
			std::vector<float> a(y.size()); for (size_t i = 0; i < y.size(); i++) a[i] = std::fabs(y[i]);
			std::nth_element(a.begin(), a.begin() + a.size() / 2, a.end());
			double med = a[a.size() / 2], rs = 1.4826 * med + 1e-12, thr = blank_sigma * rs;
			for (auto &v : y) if (std::fabs(double(v)) > thr) v = 0.f;
		}
		auto w = table(np * kStride);
		// demod over the body (skip CP)
		std::vector<std::vector<cd>> z(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
		for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { const auto &wk = w[size_t(k)]; cd acc = 0;
			for (int i = 0; i < kBody; i++) { int idx = p * kStride + kCP + i; acc += double(y[size_t(idx)]) * std::conj(wk[size_t(idx)]); }
			z[size_t(p)][size_t(k)] = acc * (2.0 / kBody); }
		// per-carrier CW cancellation: a real CW makes a tone's mean (over DATA pulses) an OUTLIER vs the
		// others (random data+noise averages small). Only cancel outlier tones — unconditional subtraction
		// would remove signal from clean tones (the small-sample mean isn't 0), hurting the no-CW case,
		// worst at high-order QAM with few data pulses. Gate at 4x the median |bias| across tones.
		if (cw_cancel) {
			std::vector<cd> bias(size_t(nc), cd(0, 0)); std::vector<int> cnt(size_t(nc), 0);
			std::vector<char> isp(size_t(np), 0); for (int pp : ppos) isp[size_t(pp)] = 1;
			for (int p = 0; p < np; p++) if (!isp[size_t(p)]) for (int k = 0; k < nc; k++) { bias[size_t(k)] += z[size_t(p)][size_t(k)]; cnt[size_t(k)]++; }
			for (int k = 0; k < nc; k++) if (cnt[size_t(k)]) bias[size_t(k)] /= double(cnt[size_t(k)]);
			std::vector<double> mag(size_t(nc), 0.0); for (int k = 0; k < nc; k++) mag[size_t(k)] = std::abs(bias[size_t(k)]);
			std::vector<double> ms = mag; std::nth_element(ms.begin(), ms.begin() + nc / 2, ms.end());
			double gate = 8.0 * ms[nc / 2] + 1e-9;   // conservative: only a strong OUTLIER tone (real CW); under fading, faded-strong tones must not trip it
			for (int k = 0; k < nc; k++) if (mag[size_t(k)] > gate)
				for (int p = 0; p < np; p++) if (!isp[size_t(p)]) z[size_t(p)][size_t(k)] -= bias[size_t(k)];
		}
		// per-carrier channel estimate from pilots (linear interp)
		// Per-carrier channel estimate. Single-pilot interpolation is noise-dominated at the floor's very low
		// SNR (it cost ~6 dB). The GQTor frame is short relative to the channel, so AVERAGE all pilots per
		// carrier — the h-noise drops by sqrt(#pilots). sigma2 from the pilot residuals around that average is
		// then a real noise estimate. (Fast-fading refinement: a windowed estimate — TODO; floor modes are slow.)
		std::vector<cd> havg(size_t(nc), cd(0, 0)); std::vector<int> hcnt(size_t(nc), 0);
		for (int pp : ppos) for (int k = 0; k < nc; k++) { havg[size_t(k)] += z[size_t(pp)][size_t(k)]; hcnt[size_t(k)]++; }
		for (int k = 0; k < nc; k++) if (hcnt[size_t(k)]) havg[size_t(k)] /= double(hcnt[size_t(k)]);
		double npow = 0; int n2 = 0;
		for (int pp : ppos) for (int k = 0; k < nc; k++) { cd e = z[size_t(pp)][size_t(k)] - havg[size_t(k)]; npow += std::norm(e); n2++; }
		double sigma2 = (n2 ? npow / double(n2) : 1e-3) + 1e-9;
		// ADAPTIVE per-carrier channel estimate, decided by which one actually DECODES (no SNR heuristic — an
		// SNR test fails because fading inflates sigma2 and looks like low SNR). Two estimates: havg, the static
		// frame-average of all pilots (cleanest at the floor — averages pilot noise down by sqrt(#pilots)), and
		// a per-symbol linear INTERPOLATION of the pilots (tracks a fade, but is noise-dominated at the floor).
		// Interp is the big fading win (fast-fading 0->100%, quiet-rural intermittency gone) but costs ~4 dB at
		// the low-SNR floor. So DECODE with interp first; if its LDPC does not converge, retry with havg. The
		// fallback fires exactly in the band where interp fails but averaging works (the floor) -> recovers the
		// 4 dB while keeping the fading win; it is a second decode only on a failure. GQTOR_NO_HINTERP = havg only.
		static const bool hinterp = std::getenv("GQTOR_NO_HINTERP") == nullptr;
		std::vector<std::vector<cd>> hgrid;
		if (hinterp) {
			hgrid.assign(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
			for (int p = 0; p < np; p++) {
				int lo = -1, hi = -1;
				for (int pp : ppos) { if (pp <= p) lo = pp; if (pp >= p && hi < 0) hi = pp; }
				for (int k = 0; k < nc; k++) {
					if (lo < 0) hgrid[size_t(p)][size_t(k)] = z[size_t(hi)][size_t(k)];
					else if (hi < 0 || hi == lo) hgrid[size_t(p)][size_t(k)] = z[size_t(lo)][size_t(k)];
					else { double f = double(p - lo) / double(hi - lo); hgrid[size_t(p)][size_t(k)] = z[size_t(lo)][size_t(k)] * (1.0 - f) + z[size_t(hi)][size_t(k)] * f; }
				}
			}
		}
		std::vector<double> ill(size_t(q.hi ? q.hi : 1)), qll(size_t(q.hq ? q.hq : 1));
		auto run = [&](bool use_interp) {
			std::vector<double> llr(size_t(ncoded), 0.0);
			for (int s = 0; s < nsym; s++) {
				int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
				cd h = use_interp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
				cd yk = z[size_t(p)][size_t(k)] * std::conj(h) / (std::norm(h) + 1e-12); double rel = std::norm(h) / sigma2;
				Qam::axis_llr(yk.real(), rel, ill.data(), q.hi, q.ampI, q.gbI);
				Qam::axis_llr(yk.imag(), rel, qll.data(), q.hq, q.ampQ, q.gbQ);
				for (int j = 0; j < q.hi; j++) { int i0 = s * b + j; if (i0 < ncoded) llr[size_t(i0)] = ill[size_t(j)]; }
				for (int j = 0; j < q.hq; j++) { int i1 = s * b + q.hi + j; if (i1 < ncoded) llr[size_t(i1)] = qll[size_t(j)]; }
			}
			return code.decode(llr, 50);
		};
		auto r = run(hinterp);                                   // interp if enabled (fading + clean)
		if (hinterp && !r.ok) { auto r2 = run(false); if (r2.ok) r = r2; }   // interp's LDPC did not converge: fall back to the floor-robust average
		// Report the REAL LDPC convergence (syndrome satisfied), not an unconditional success. find_decode_burst
		// relies on this to stop a multi-block burst at its true end (a non-converged block is noise past the
		// burst, or the next transmission's chirp); forcing ok=true made it grind every block to garbage and
		// leaned entirely on the outer CRC. A satisfied syndrome is a reliable positive; the CRC still guards
		// delivery. extract_info is still returned for the CRC/ARQ layer to judge on its own.
		RxOut o; o.ok = r.ok; o.iters = r.iters; o.info = code.extract_info(r.hard); return o;
	}
};

}  // namespace gqtor
