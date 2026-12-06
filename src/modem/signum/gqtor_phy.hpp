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
#include <cstdlib>
#include "ldpc.hpp"

namespace gqtor {
using cd = std::complex<double>;

struct Phy {
	static constexpr double kFs = 9600.0;
	static constexpr int kBody = 96, kCP = 24, kStride = kCP + kBody;
	static constexpr double kF0 = 500.0;
	int nc = 16, pilotP = 6;
	double clip_db = 0;   // crest-factor reduction of the data rows: clip level above their RMS, dB (0 = off); see clip_rows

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
	// The known symbol carrier k sends in a pilot pulse. With 8+ carriers: Newman phases (pi k^2 / nc), so the
	// carriers do not all peak together. All-ones pilots summed every carrier in phase: the pulse was a spike,
	// peak-to-average 15-16.5 dB on the fast rungs against ~11 dB for the data, and a transmitter limited by its
	// peak power then ran ~5 dB below the average power it could have sent (measured 2026-12-05). The weak
	// rungs (fewer carriers) keep all-ones pilots.
	cd pilot(int k) const
	{
		static const bool ones = std::getenv("GQTOR_ONES_PILOT") != nullptr;   // A/B: the old all-ones pilots
		return (nc >= 8 && !ones) ? std::polar(1.0, M_PI * double(k) * double(k) / double(nc)) : cd(1, 0);
	}
	// deterministic grid layout: pilot pulse, then data pulses (nc syms) with a pilot every P, trailing pilot
	// The length in samples of a block of K codewords of n coded bits at b bits a symbol: encode's output size,
	// from the layout alone (no encoding). Framer::frame_body used to encode a dummy block to learn it, which on
	// the audio thread cost ~300 ms the first time a receiver ran for every agreed rung (2026-12-06).
	int block_len(int n, int b, int K = 1) const {
		const int nsym = (n * (K < 1 ? 1 : K) + b - 1) / b;
		int np; std::vector<int> ppos; std::vector<std::pair<int,int>> dmap; layout(nsym, np, ppos, dmap);
		return np * kStride;
	}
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

	// Where coded bit i of codeword m sits in the K-codeword stream. Rotated by i: a plain i*K + m puts every
	// codeword on the SAME bit positions of the QAM symbol, and at 256-QAM codeword 0 then got the two MSBs and
	// codeword 3 the two LSBs (measured 2026-12-05: codeword 0 decoded 6 dB below codeword 3, so the block, which
	// needs all four, lost ~4 dB to K = 1). Rotating gives every codeword every bit position equally.
	static size_t slot(int i, int m, int K) { return size_t(i) * size_t(K) + size_t((m + i) % K); }

	// Whitening (2026-12-05): coded bit at grid position idx is XORed with a fixed PN bit before mapping. Without
	// it a zero-padded block (every short burst, every ack) put the same point on every carrier, the OFDM symbol
	// summed in phase into a spike, and a transmitter limited by its peak sent the block ~half as loud: SL14 with a
	// mostly-zero payload decoded 5/10 at 40 dB where random data decodes at 34. Not for the weak rungs (fewer
	// than 8 carriers), which keep their on-air format. GQTOR_NO_WHITEN=1 (both ends!) turns it off.
	bool whiten() const { static const bool off = std::getenv("GQTOR_NO_WHITEN") != nullptr; return nc >= 8 && !off; }
	static uint8_t pn(int idx)
	{
		static const std::vector<uint8_t> t = [] {
			std::vector<uint8_t> v(size_t(1) << 15); uint32_t r = 0x4A5Bu;   // x^15 + x^14 + 1
			for (auto &b : v) { const uint32_t bit = ((r >> 14) ^ (r >> 13)) & 1u; r = ((r << 1) | bit) & 0x7FFFu; b = uint8_t(bit); }
			return v;
		}();
		return t[size_t(idx) & (t.size() - 1)];
	}

	// encode K LDPC codewords of `code` (info = K x code.k bits, in codeword order) as M-QAM onto ONE grid ->
	// real waveform. The K codewords share the grid's pilots and are bit-interleaved (coded bit i of codeword m
	// at slot(i, m, K)), so every codeword is spread over the whole grid: less pilot and padding overhead per
	// codeword than K separate grids, and more time/frequency diversity against a fade. K = 1 is the old layout.
	std::vector<float> encode(const Ldpc &code, const Qam &q, const std::vector<uint8_t> &info, int K = 1) const {
		if (K < 1) K = 1;
		std::vector<uint8_t> cw(size_t(code.n) * size_t(K));
		for (int m = 0; m < K; m++) {
			std::vector<uint8_t> part(info.begin() + std::min(info.size(), size_t(m) * size_t(code.k)),
			                          info.begin() + std::min(info.size(), size_t(m + 1) * size_t(code.k)));
			part.resize(size_t(code.k), 0);
			const auto c1 = code.encode(part);
			for (int i = 0; i < code.n; i++) cw[slot(i, m, K)] = c1[size_t(i)];
		}
		const int ncoded = code.n * K, b = q.b;
		const int nsym = (ncoded + b - 1) / b;
		int np; std::vector<int> ppos; std::vector<std::pair<int,int>> dmap; layout(nsym, np, ppos, dmap);
		const bool wh = whiten();
		std::vector<std::vector<cd>> grid(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
		for (int pp : ppos) for (int k = 0; k < nc; k++) grid[size_t(pp)][size_t(k)] = pilot(k);
		std::vector<uint8_t> grp(size_t(b), 0);
		for (int s = 0; s < nsym; s++) {
			for (int i = 0; i < b; i++) { int idx = s * b + i; grp[size_t(i)] = uint8_t(((idx < ncoded) ? cw[size_t(idx)] : 0) ^ (wh ? pn(idx) : 0)); }
			grid[size_t(dmap[size_t(s)].first)][size_t(dmap[size_t(s)].second)] = q.map(grp.data());
		}
		return synth(grid, np, ppos);
	}

	// grid -> waveform, with the data rows' crest-factor reduction (deterministic: the receiver repeats it to
	// know exactly what was sent, see decode's SNR)
	std::vector<float> synth(const std::vector<std::vector<cd>> &grid, int np, const std::vector<int> &ppos) const
	{
		auto w = table(np * kStride);
		std::vector<float> y(size_t(np * kStride), 0.f);
		for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { cd s = grid[size_t(p)][size_t(k)]; const auto &wk = w[size_t(k)];
			for (int i = 0; i < kStride; i++) { int idx = p * kStride + i; y[size_t(idx)] += float((s * wk[size_t(idx)]).real()); } }
		clip_rows(y, np, ppos);
		return y;
	}
	double clip_level() const
	{
		static const double env = [] { const char *e = std::getenv("GQTOR_CLIP"); return e ? std::atof(e) : -1.0; }();
		return nc < 8 ? 0.0 : env >= 0 ? env : clip_db;
	}

	// Crest-factor reduction (2026-12-05). A rig is limited by its PEAK power, and an OFDM row of 22 carriers
	// peaks 11-14 dB over its average where P3 peaks ~9-10 dB: at equal PEP GQTor sent ~5 dB less average power
	// than the simulator assumed. Each data row is clipped to clip_db over the data rows' RMS and filtered back
	// into the carriers' band, 3 times (clip-and-filter): the peaks come down, the distortion stays in band as a
	// little noise on each carrier, nothing spreads outside the band. A row's 96-sample body is exactly one cycle
	// of every carrier (multiples of 100 Hz at 9600 Hz) and its 24-sample prefix is a copy of the body's end, so
	// the filter is a 96-point DFT of the body with the out-of-band bins zeroed, and the prefix is re-copied.
	// The in-band gain the clip takes off (Bussgang) is put back, so data rows stay at the pilots' scale. Pilot
	// rows are left exact (the channel estimate is made from them; Newman phases already keep them low).
	void clip_rows(std::vector<float> &y, int np, const std::vector<int> &ppos) const
	{
		const double cdb = clip_level();
		if (cdb <= 0) return;
		std::vector<char> isp(size_t(np), 0); for (int pp : ppos) if (pp >= 0 && pp < np) isp[size_t(pp)] = 1;
		double pw = 0; long cnt = 0;
		for (int p = 0; p < np; p++) if (!isp[size_t(p)]) for (int i = kCP; i < kStride; i++) { const double v = y[size_t(p * kStride + i)]; pw += v * v; cnt++; }
		if (!cnt || pw <= 0) return;
		const double A = std::sqrt(pw / double(cnt)) * std::pow(10.0, cdb / 20.0);
		static const std::vector<cd> tw = [] { std::vector<cd> t(kBody); for (int n = 0; n < kBody; n++) t[size_t(n)] = std::polar(1.0, -2 * M_PI * n / kBody); return t; }();
		const int b0 = int(kF0 / 100.0), b1 = b0 + nc - 1;   // in-band DFT bins
		std::vector<double> x(kBody);
		std::vector<cd> X0(static_cast<size_t>(nc)), X(static_cast<size_t>(nc));
		for (int p = 0; p < np; p++) {
			if (isp[size_t(p)]) continue;
			float *row = &y[size_t(p * kStride)];
			for (int j = 0; j < kBody; j++) x[size_t(j)] = row[kCP + j];
			auto dft = [&](std::vector<cd> &out) {   // in-band bins only
				for (int b = b0; b <= b1; b++) { cd acc = 0; for (int j = 0; j < kBody; j++) acc += x[size_t(j)] * tw[size_t((b * j) % kBody)]; out[size_t(b - b0)] = acc; }
			};
			dft(X0);
			// 3 passes, more (up to 10) while the filtered row still peaks 2 dB over the clip level: with 3 a rare
			// row regrew to 12 dB over the RMS (SL5, 1 row in ~1000) and set the PEAK of a whole session
			for (int it = 0; it < 10; it++) {
				if (it >= 3) { double mx = 0; for (double v : x) mx = std::max(mx, std::fabs(v)); if (mx <= 1.26 * A) break; }
				for (auto &v : x) v = std::max(-A, std::min(A, v));
				dft(X);
				cd num = 0; double den = 0;
				for (int b = 0; b < nc; b++) { num += X[size_t(b)] * std::conj(X0[size_t(b)]); den += std::norm(X0[size_t(b)]); }
				const double g = den > 0 ? num.real() / den : 1.0;     // Bussgang gain of this pass
				const double ig = g > 0.2 ? 1.0 / g : 1.0;
				for (int j = 0; j < kBody; j++) {                      // inverse DFT of the in-band bins (real signal)
					double acc = 0;
					for (int b = b0; b <= b1; b++) acc += (X[size_t(b - b0)] * std::conj(tw[size_t((b * j) % kBody)])).real();
					x[size_t(j)] = ig * 2.0 * acc / kBody;
				}
			}
			for (int j = 0; j < kBody; j++) row[kCP + j] = float(x[size_t(j)]);
			for (int i = 0; i < kCP; i++) row[i] = row[kBody + i];       // prefix = copy of the body's end
		}
	}

	// snr_db: on a decoded block (ok), the measured SNR of its data symbols — decision-directed from the
	// codeword itself (the decoded bits re-mapped to the symbols that were sent), so it is exact, not a guess
	// from the pilots, and it includes everything that hurts the decode (noise, fading the estimate missed,
	// distortion). The rung adaptation uses it to pick the rung the channel can hold. -99 when not decoded.
	// rho: how well consecutive pilot rows agree, per carrier, pooled — |sum z_a conj(z_b)| over (|z_a|^2+|z_b|^2)/2.
	// 1 on a steady channel; noise lowers it to about snr/(1+snr), and fading faster than the pilot spacing lowers it
	// toward 0. A common frequency offset rotates every pair alike and does not lower it. Measured from the pilots
	// alone, so it is there on a block that did not decode too (the case it matters most). gap: rows between pilots.
	struct RxOut { bool ok = false; int iters = 0; std::vector<uint8_t> info; double snr_db = -99; double snr_rob = -99; double rho = -1; int gap = 0; double sel_db = -1; };   // sel_db: frequency selectivity (see below)
	// decode a received waveform at the given rung.
	//   cw_cancel   = per-carrier CW cancellation (frequency-domain auto-notch) for narrowband QRM.
	//   blank_sigma = impulse blanking (time-domain) for QRN: >0 zeroes samples whose |y| exceeds
	//                 blank_sigma x the robust (MAD) noise estimate; 0 = off. Production gates this on
	//                 detected impulse activity (blanking clean high-PAPR peaks hurts a little).
	// chase: soft bits kept from earlier failed copies of (perhaps) this block; tried one at a time, added to this
	// copy's, only when this copy fails alone. llr_out: this copy's own soft bits. chase_used: which one decoded.
	RxOut decode(const Ldpc &code, const Qam &q, std::vector<float> y, bool cw_cancel = true, double blank_sigma = 0, int K = 1,
	             const std::vector<const std::vector<double> *> *chase = nullptr, std::vector<double> *llr_out = nullptr,
	             int *chase_used = nullptr) const {
		if (K < 1) K = 1;
		const int ncoded = code.n * K, b = q.b; const int nsym = (ncoded + b - 1) / b;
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
		// pilot pulses: remove the pilot's own phase, so z there is the channel itself (as with all-ones pilots)
		for (int pp : ppos) for (int k = 0; k < nc; k++) z[size_t(pp)][size_t(k)] *= std::conj(pilot(k));
		double rho = -1;
		{
			double num = 0, den = 0;
			for (int k = 0; k < nc; k++) {
				cd acc = 0; double e = 0;
				for (size_t i = 0; i + 1 < ppos.size(); i++) {
					if (ppos[i + 1] - ppos[i] != pilotP + 1) continue;          // full spacing only (the trailing pilot may be closer)
					const cd za = z[size_t(ppos[i])][size_t(k)], zb = z[size_t(ppos[i + 1])][size_t(k)];
					acc += za * std::conj(zb); e += 0.5 * (std::norm(za) + std::norm(zb));
				}
				num += std::abs(acc); den += e;
			}
			if (den > 0) rho = num / den;
		}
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
		// Common phase drift (2026-12-05): what is left of the radios' frequency offset after the burst-level
		// correction (cfo_fix, ~0.1 Hz at the floor), or a steady Doppler shift, turns every carrier alike, row by
		// row: 0.1 Hz is ~1 rad over an SL5 block, and the static per-carrier average below (the floor's estimate)
		// then smeared. One slope from the pilots — the mean phase step between full-spaced pilot rows, summed over
		// every carrier — is taken out of every row. A straight line cannot follow a fade, so fading is untouched.
		// GQTOR_CPE=0 turns it off.
		{
			static const bool cpe = [] { const char *e = std::getenv("GQTOR_CPE"); return !e || std::atoi(e) != 0; }();
			if (cpe && ppos.size() >= 2) {
				cd acc = 0; double e2 = 0;
				for (size_t i = 0; i + 1 < ppos.size(); i++) {
					if (ppos[i + 1] - ppos[i] != pilotP + 1) continue;
					for (int k = 0; k < nc; k++) { const cd t = z[size_t(ppos[i + 1])][size_t(k)] * std::conj(z[size_t(ppos[i])][size_t(k)]); acc += t; e2 += std::norm(t); }
				}
				// Only a slope the pilots actually show (2026-12-06): at the floor the sum is mostly noise, and a noisy
				// slope applied row by row turned a 300-row block by radians at its end (BPSK 1/12 at -7 dB: 40 % of
				// blocks with it, 85 % without). Pure noise sums like a random walk, |acc| ~ sqrt(e2); a real drift
				// sums coherently, ~30x that on a clean fast rung. GQTOR_CPE_SIG=x: applied only above x times the random walk
				// (default 0 = always, as before: a 3x gate did not help, the burst offset estimate is the bigger error).
				static const double sig = [] { const char *e = std::getenv("GQTOR_CPE_SIG"); return e ? std::atof(e) : 0.0; }();   // 0 = off: under study
				if (std::abs(acc) > 0 && std::abs(acc) > sig * std::sqrt(e2)) {
					const double slope = std::arg(acc) / double(pilotP + 1);   // radians per row
					for (int p = 0; p < np; p++) { const cd r = std::polar(1.0, -slope * double(p)); for (int k = 0; k < nc; k++) z[size_t(p)][size_t(k)] *= r; }
				}
			}
		}
		// Common gain (2026-12-05): a receiver's AGC scales the whole passband at once, and moves with the signal's
		// peaks and with static. In the simulator a slow AGC cut GQTor on a 30 dB channel from ~135k to ~32k
		// characters a minute (P3 untouched): a few % of amplitude error is enough to break 256-QAM. Each pilot row
		// gives one complex gain shared by all carriers (its projection on the block's per-carrier average);
		// smoothed over neighbouring pilot rows, interpolated row by row and divided out — but only when the gains
		// vary more than the pilots' own noise would make them (3x its variance), so a steady block, and the
		// low-SNR floor where that estimate is noisy, are left alone. GQTOR_CGT=0 turns it off.
		{
			static const bool cgt = [] { const char *e = std::getenv("GQTOR_CGT"); return !e || std::atoi(e) != 0; }();
			const size_t npl = ppos.size();
			// fast fading (pilot coherence under 0.8: flutter reads 0.06-0.4) is the per-carrier interpolation's job;
			// a smoothed common gain there blurred what it should follow (polar flutter 34k -> 5k)
			if (cgt && npl >= 3 && rho >= 0.8) {
				std::vector<cd> href(size_t(nc), cd(0, 0));
				for (int pp : ppos) for (int k = 0; k < nc; k++) href[size_t(k)] += z[size_t(pp)][size_t(k)];
				double hp = 0;
				for (int k = 0; k < nc; k++) { href[size_t(k)] /= double(npl); hp += std::norm(href[size_t(k)]); }
				if (hp > 0) {
					std::vector<cd> g(npl);
					double res = 0;
					for (size_t i = 0; i < npl; i++) {
						cd acc = 0;
						for (int k = 0; k < nc; k++) acc += z[size_t(ppos[i])][size_t(k)] * std::conj(href[size_t(k)]);
						g[i] = acc / hp;
					}
					for (size_t i = 0; i < npl; i++) for (int k = 0; k < nc; k++) res += std::norm(z[size_t(ppos[i])][size_t(k)] - g[i] * href[size_t(k)]);
					const double s2 = res / double(npl * size_t(nc) > 1 ? npl * size_t(nc) - 1 : 1);   // per-pilot noise
					const double vnoise = s2 / hp;                                                        // variance of one g
					cd gm = 0; for (const cd &v : g) gm += v; gm /= double(npl);
					double vobs = 0; for (const cd &v : g) vobs += std::norm(v - gm); vobs /= double(npl - 1);
					// ...and only when ONE gain explains most of how the pilots move: true of an AGC (all carriers
					// together), false under frequency-selective fading, where dividing by a "common" gain wrecked
					// polar flutter (30k -> 4 % of the text). tot: the pilots' spread around their average.
					double tot = 0;
					for (size_t i = 0; i < npl; i++) for (int k = 0; k < nc; k++) tot += std::norm(z[size_t(ppos[i])][size_t(k)] - href[size_t(k)]);
					if (vobs > 3.0 * vnoise && tot > 0 && res < 0.25 * tot) {
						std::vector<cd> gs(npl);
						for (size_t i = 0; i < npl; i++) {
							const cd a = g[i > 0 ? i - 1 : i], c = g[i + 1 < npl ? i + 1 : i];
							gs[i] = (a + 2.0 * g[i] + c) / 4.0;
						}
						for (int p = 0; p < np; p++) {
							size_t lo = 0; while (lo + 1 < npl && ppos[lo + 1] <= p) lo++;
							cd gp;
							if (p <= ppos[0]) gp = gs[0];
							else if (lo + 1 >= npl) gp = gs[npl - 1];
							else { const double f = double(p - ppos[lo]) / double(ppos[lo + 1] - ppos[lo]); gp = gs[lo] * (1.0 - f) + gs[lo + 1] * f; }
							if (std::abs(gp) < 1e-6) continue;
							const cd inv = 1.0 / gp;
							for (int k = 0; k < nc; k++) z[size_t(p)][size_t(k)] *= inv;
						}
					}
				}
			}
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
		// Per-carrier noise: a carrier under a narrowband interferer (a power-line comb line, a carrier) must hand
		// the decoder WEAK soft bits, not confident wrong ones. Each carrier's pilot residual, shrunk toward the
		// MEDIAN carrier (a block has few pilots per carrier; the median is not inflated by the jammed ones) with
		// kShrink pseudo-observations. Never below the median: a lucky-quiet carrier must not be over-trusted.
		// On the residential comb the fast rungs went from ~0% to see below. GQTOR_GLOBAL_SIGMA=1: one sigma.
		static const bool global_sigma = std::getenv("GQTOR_GLOBAL_SIGMA") != nullptr;
		std::vector<double> sig2k(size_t(nc), sigma2);
		if (!global_sigma && nc > 2) {
			std::vector<double> nk(size_t(nc), 0.0); std::vector<int> ck(size_t(nc), 0);
			for (int pp : ppos) for (int k = 0; k < nc; k++) { nk[size_t(k)] += std::norm(z[size_t(pp)][size_t(k)] - havg[size_t(k)]); ck[size_t(k)]++; }
			std::vector<double> raw(size_t(nc), 0.0);
			for (int k = 0; k < nc; k++) raw[size_t(k)] = ck[size_t(k)] > 1 ? nk[size_t(k)] / double(ck[size_t(k)] - 1) : sigma2;
			std::vector<double> srt = raw; std::nth_element(srt.begin(), srt.begin() + nc / 2, srt.end());
			const double med = srt[size_t(nc / 2)] + 1e-9;
			constexpr double kShrink = 3.0;
			for (int k = 0; k < nc; k++) {
				const double n = std::max(0, ck[size_t(k)] - 1);
				sig2k[size_t(k)] = std::max(med, (n * raw[size_t(k)] + kShrink * med) / (n + kShrink));
			}
		}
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
		// Per-ROW noise (2026-12-05): a static crash lands in one or two OFDM symbols and spreads over every carrier
		// of them; the decoder trusted those symbols like any other and read confident wrong bits. Each data row's
		// RESIDUAL — the equalised symbol's distance to the nearest constellation point, per carrier in units of
		// that carrier's noise — is compared with the median row; a row well above it has its noise scaled up by
		// the ratio, so its bits come out weak instead of wrong. The residual, not the row's energy: a padded
		// block's rows all carry the same (low-energy) point, and an energy test took every real data row for a
		// crash, the LLRs collapsed and LDPC "converged" on the all-zero codeword (measured: clean link 64k ->
		// 17k cpm). The returned factor multiplies the noise (1 = unchanged). OPT-IN (GQTOR_ROWNOISE=1): measured
		// neutral on clean, rural, residential, nvis, noisy-urban and flutter links (within run-to-run spread).
		static const bool rownoise = std::getenv("GQTOR_ROWNOISE") != nullptr;
		auto slice = [](double r, const std::vector<double> &amp) {
			double best = amp.empty() ? 0.0 : amp[0];
			for (double a : amp) if (std::fabs(r - a) < std::fabs(r - best)) best = a;
			return best;
		};
		auto row_factor = [&](bool use_interp) {
			std::vector<double> f(size_t(np), 1.0);
			if (!rownoise) return f;
			std::vector<double> res(size_t(np), 0.0); std::vector<int> cnt(size_t(np), 0);
			for (int s = 0; s < nsym; s++) {
				const int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
				const cd h = use_interp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
				const double hn = std::norm(h); if (hn < 1e-12) continue;
				const cd yk = z[size_t(p)][size_t(k)] * std::conj(h) / hn;
				const cd d(yk.real() - slice(yk.real(), q.ampI), q.hq ? yk.imag() - slice(yk.imag(), q.ampQ) : yk.imag());
				res[size_t(p)] += std::norm(d) * hn / sig2k[size_t(k)]; cnt[size_t(p)]++;
			}
			std::vector<double> v;
			for (int p = 0; p < np; p++) if (cnt[size_t(p)] >= 4) { res[size_t(p)] /= cnt[size_t(p)]; v.push_back(res[size_t(p)]); }
			if (v.size() < 4) return f;
			std::nth_element(v.begin(), v.begin() + long(v.size() / 2), v.end());
			const double med = std::max(v[v.size() / 2], 1e-9);
			for (int p = 0; p < np; p++) if (cnt[size_t(p)] >= 4 && res[size_t(p)] > 3.0 * med) f[size_t(p)] = res[size_t(p)] / med;
			return f;
		};
		const bool wh = whiten();
		std::vector<double> ill(size_t(q.hi ? q.hi : 1)), qll(size_t(q.hq ? q.hq : 1));
		auto run = [&](bool use_interp) {
			std::vector<double> llr(size_t(ncoded), 0.0);
			const std::vector<double> rf = row_factor(use_interp);
			for (int s = 0; s < nsym; s++) {
				int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
				cd h = use_interp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
				const double nk = sig2k[size_t(k)] * rf[size_t(p)];
				cd yk = z[size_t(p)][size_t(k)] * std::conj(h) / (std::norm(h) + 1e-12); double rel = std::norm(h) / nk;
				Qam::axis_llr(yk.real(), rel, ill.data(), q.hi, q.ampI, q.gbI);
				Qam::axis_llr(yk.imag(), rel, qll.data(), q.hq, q.ampQ, q.gbQ);
				for (int j = 0; j < q.hi; j++) { int i0 = s * b + j; if (i0 < ncoded) llr[size_t(i0)] = (wh && pn(i0)) ? -ill[size_t(j)] : ill[size_t(j)]; }
				for (int j = 0; j < q.hq; j++) { int i1 = s * b + q.hi + j; if (i1 < ncoded) llr[size_t(i1)] = (wh && pn(i1)) ? -qll[size_t(j)] : qll[size_t(j)]; }
			}
			return llr;
		};
		// De-interleave and decode each of the K codewords; the block is ok only if all K converge. hard is
		// re-interleaved (grid order) for the SNR measurement below; info is the K codewords' info in order.
		struct Multi { bool ok = true; int iters = 0; std::vector<uint8_t> hard, info; };
		auto decode_all = [&](const std::vector<double> &llr) {
			Multi M; M.hard.assign(size_t(ncoded), 0);
			for (int m = 0; m < K; m++) {
				std::vector<double> l1(size_t(code.n));
				for (int i = 0; i < code.n; i++) l1[size_t(i)] = llr[slot(i, m, K)];
				const auto r1 = code.decode(l1, 50);
				M.ok = M.ok && r1.ok; M.iters = std::max(M.iters, r1.iters);
				for (int i = 0; i < code.n && i < int(r1.hard.size()); i++) M.hard[slot(i, m, K)] = r1.hard[size_t(i)];
				const auto inf = code.extract_info(r1.hard);
				M.info.insert(M.info.end(), inf.begin(), inf.end());
			}
			return M;
		};
		bool used_interp = hinterp;
		std::vector<double> l0 = run(hinterp);
		auto r = decode_all(l0);                                 // interp if enabled (fading + clean)
		if (hinterp && !r.ok) { auto r2 = decode_all(run(false)); if (r2.ok) { r = r2; used_interp = false; } }   // interp's LDPC did not converge: fall back to the floor-robust average
		// Memory ARQ: summed with an earlier failed copy of the same frame (a go-back-N resend is the same bits),
		// two copies that each fail can decode together — about 3 dB, and a static crash rarely hits both.
		if (!r.ok && chase)
			for (size_t ci = 0; ci < chase->size(); ci++) {
				const std::vector<double> *pr = (*chase)[ci];
				if (!pr || pr->size() != l0.size()) continue;
				std::vector<double> lc(l0);
				for (size_t i = 0; i < lc.size(); i++) lc[i] += (*pr)[i];
				auto rc = decode_all(lc);
				if (rc.ok) { r = rc; used_interp = hinterp; if (chase_used) *chase_used = int(ci); break; }
			}
		if (llr_out) *llr_out = std::move(l0);
		// Report the REAL LDPC convergence (syndrome satisfied), not an unconditional success. find_decode_burst
		// relies on this to stop a multi-block burst at its true end (a non-converged block is noise past the
		// burst, or the next transmission's chirp); forcing ok=true made it grind every block to garbage and
		// leaned entirely on the outer CRC. A satisfied syndrome is a reliable positive; the CRC still guards
		// delivery. extract_info is still returned for the CRC/ARQ layer to judge on its own.
		RxOut o; o.ok = r.ok; o.iters = r.iters; o.info = r.info; o.rho = rho; o.gap = pilotP + 1;
		{   // Frequency selectivity: how far the carriers' channel gains spread (multipath notches), as the spectral
			// flatness of |h|^2 from the pilot average, noise bias taken off: 10 log10(arithmetic / geometric mean).
			// 0 dB = flat; a two-path channel with a notch in the band reads several dB. A fast, high-rate rung
			// (SL7b, QPSK 3/4) has too little redundancy to ride over faded carriers, so it is offered only while
			// this is small (P2Station::gqtor_steady_).
			double am = 0, lg = 0; int nk = 0;
			for (int k = 0; k < nc; k++) {
				if (!hcnt[size_t(k)]) continue;
				const double p = std::max(std::norm(havg[size_t(k)]) - sigma2 / double(hcnt[size_t(k)]), 1e-12);
				am += p; lg += std::log(p); nk++;
			}
			if (nk > 1 && am > 0) o.sel_db = 10.0 * std::log10((am / nk) / std::exp(lg / nk));
		}
		if (r.ok && int(r.hard.size()) >= ncoded) {
			double ps = 0, pe = 0;
			std::vector<uint8_t> grp(size_t(b), 0);
			// What was SENT on each data symbol. Unclipped: the constellation point. Clipped (clip_rows): the point
			// plus that row's clipping noise, which the decoded bits determine exactly — so the block is rebuilt
			// and clipped as the transmitter did and demodulated noiselessly. Measuring against the bare points
			// counted the transmitter's own clipping as channel noise (a clipped rung read 9-15 dB on a 40 dB
			// channel and the link climbed one rung per burst); a fixed allowance for it read fading as clipping.
			std::vector<std::vector<cd>> zref;
			if (clip_level() > 0) {
				std::vector<std::vector<cd>> g(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
				for (int pp : ppos) for (int k = 0; k < nc; k++) g[size_t(pp)][size_t(k)] = pilot(k);
				for (int s = 0; s < nsym; s++) {
					for (int i = 0; i < b; i++) { const int idx = s * b + i; grp[size_t(i)] = uint8_t((idx < ncoded ? r.hard[size_t(idx)] : 0) ^ (wh ? pn(idx) : 0)); }
					g[size_t(dmap[size_t(s)].first)][size_t(dmap[size_t(s)].second)] = q.map(grp.data());
				}
				const std::vector<float> yt = synth(g, np, ppos);
				zref.assign(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
				for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { const auto &wk = w[size_t(k)]; cd acc = 0;
					for (int i = 0; i < kBody; i++) { int idx = p * kStride + kCP + i; acc += double(yt[size_t(idx)]) * std::conj(wk[size_t(idx)]); }
					zref[size_t(p)][size_t(k)] = acc * (2.0 / kBody); }
			}
			std::vector<double> es; es.reserve(size_t(nsym));
			for (int s = 0; s < nsym; s++) {
				for (int i = 0; i < b; i++) { const int idx = s * b + i; grp[size_t(i)] = uint8_t((idx < ncoded ? r.hard[size_t(idx)] : 0) ^ (wh ? pn(idx) : 0)); }
				const int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
				const cd h = used_interp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
				const cd x = h * (zref.empty() ? q.map(grp.data()) : zref[size_t(p)][size_t(k)]);
				ps += std::norm(x); pe += std::norm(z[size_t(p)][size_t(k)] - x);
				es.push_back(std::norm(z[size_t(p)][size_t(k)] - x));
			}
			o.snr_db = 10.0 * std::log10((ps + 1e-30) / (pe + 1e-30));
			// Robust noise (2026-12-05): the MEAN error above is dominated by a few symbols — a static crash the
			// blanker zeroed, a carrier the notch took out, a powerline comb line — which the decoder hardly
			// notices (blanked symbols reach it as near-zero LLRs, in effect erasures). Under heavy static that
			// mean read ~1 dB on a 20 dB channel and pinned the link at SL5. For Gaussian noise the error power
			// per symbol is exponential, so median/ln2 is the mean: on white noise this reads the same (the
			// advice table stays calibrated) while outliers no longer drag it down. On a FADING channel the big
			// errors are deep fades, which do cost decodes (the median there read rural 15 dB too high: -9 %), so
			// the station uses this only on a burst the blanker found static crashes in. snr_rob = snr_db otherwise.
			o.snr_rob = o.snr_db;
			if (es.size() >= 16) {
				std::nth_element(es.begin(), es.begin() + long(es.size() / 2), es.end());
				const double nmed = es[es.size() / 2] / 0.6931471805599453;
				const double rob = 10.0 * std::log10((ps / double(es.size()) + 1e-30) / (nmed + 1e-30));
				if (rob > o.snr_rob) o.snr_rob = rob;
			}
		}
		return o;
	}
};

}  // namespace gqtor
