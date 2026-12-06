// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// cw_notch.hpp: conservative frequency-domain canceller for steady narrowband QRM (a tuner birdie, a
// heterodyne, an unmodulated carrier sitting in the passband). The second of the two biggest real-world
// receive levers found while developing GQTor (the first is time-domain impulse blanking, impulse_blank.hpp);
// back-ported so P2/P3 benefit too.
//
// The safety problem: the modem's OWN carriers are constant-envelope tones, so a magnitude-steadiness test
// would notch them. The discriminator is SPECTRAL SHARPNESS. A true CW advances in phase at a fixed rate, so
// in a high-resolution FFT of the whole window its energy collapses into one (or two) bins — a sharp spike far
// above its neighbors. A DPSK/QAM data carrier changes phase every symbol, spreading its energy across roughly
// the symbol-rate bandwidth (tens to ~a hundred bins here), so it forms a broad lump, never a sharp isolated
// spike. We notch only bins that are both globally huge AND a sharp local outlier, so the modem's own spread
// carriers are left alone. Conservative gates (k_global, k_local) keep clean and fading signals untouched
// (verified: no change to the station decode suite when enabled).
//
// Operates in place on real audio; returns the number of spectral bins notched. No OS calls, no deps.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <vector>

namespace signum {

namespace cwdetail {
// Iterative radix-2 Cooley-Tukey FFT, in place; n must be a power of two. sign=-1 forward, +1 inverse
// (inverse is unnormalized; the caller divides by n).
inline void fft(std::complex<double> *a, int n, int sign)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) std::swap(a[i], a[j]);
	}
	for (int len = 2; len <= n; len <<= 1) {
		const double ang = double(sign) * 2.0 * M_PI / double(len);
		const std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (int i = 0; i < n; i += len) {
			std::complex<double> w(1.0, 0.0);
			for (int k = 0; k < len / 2; k++) {
				const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * w;
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
				w *= wl;
			}
		}
	}
}
}  // namespace cwdetail

// k_global: a candidate bin must exceed k_global * (global median magnitude). k_local: and exceed k_local *
// (median of a nearby band, offset from the bin so a broad carrier lump does not raise its own local floor).
// Both deliberately high so only an unmistakable birdie is removed. half_band is the local-median half-width
// in bins; guard bins immediately around the candidate are skipped so a 1-2 bin spike does not measure itself.
// keep_bin (optional): called with each candidate's frequency in Hz (needs fs > 0); a bin is notched only
// when it returns true. The station's automatic mode uses it to require that the tone was also there while
// the other station was silent (see cw_present_in).
inline long blank_cw(float *x, long n, double fs = 0.0, double k_global = 12.0, double k_local = 6.0,
                     int half_band = 64, int guard = 3, const std::function<bool(double)> &keep_bin = nullptr)
{
	if (n < 256 || k_global <= 0 || k_local <= 0) return 0;
	int nf = 1;
	while (nf < n) nf <<= 1;                                  // zero-pad up to a power of two
	std::vector<std::complex<double>> A(size_t(nf), std::complex<double>(0.0, 0.0));
	for (long i = 0; i < n; i++) A[size_t(i)] = std::complex<double>(double(x[i]), 0.0);
	cwdetail::fft(A.data(), nf, -1);

	const int half = nf / 2;                                  // real input: analyse bins 0..nf/2 (conjugate symmetric)
	std::vector<double> mag(size_t(half + 1), 0.0);
	for (int i = 0; i <= half; i++) mag[size_t(i)] = std::abs(A[size_t(i)]);

	std::vector<double> sorted(mag.begin(), mag.end());
	std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
	const double gmed = sorted[sorted.size() / 2];
	if (gmed <= 0.0) return 0;
	const double gthr = k_global * gmed;

	// scratch for the local-band median
	std::vector<double> band;
	band.reserve(size_t(2 * half_band));
	std::vector<char> notch(size_t(half + 1), 0);
	for (int i = 1; i <= half; i++) {                         // skip DC
		if (mag[size_t(i)] < gthr) continue;                 // not globally huge -> not a birdie
		band.clear();
		for (int d = guard + 1; d <= half_band; d++) {
			if (i - d >= 1) band.push_back(mag[size_t(i - d)]);
			if (i + d <= half) band.push_back(mag[size_t(i + d)]);
		}
		if (band.empty()) continue;
		std::nth_element(band.begin(), band.begin() + band.size() / 2, band.end());
		const double lmed = band[band.size() / 2];
		if (mag[size_t(i)] > k_local * lmed && (!keep_bin || (fs > 0 && keep_bin(double(i) * fs / double(nf)))))
			notch[size_t(i)] = 1;                             // sharp local outlier -> a real CW
	}

	long bins = 0;
	for (int i = 1; i <= half; i++) {
		if (!notch[size_t(i)]) continue;
		bins++;
		A[size_t(i)] = std::complex<double>(0.0, 0.0);
		if (i != half) A[size_t(nf - i)] = std::complex<double>(0.0, 0.0);   // mirror bin (keep real)
	}
	if (bins == 0) return 0;

	cwdetail::fft(A.data(), nf, +1);
	const double inv = 1.0 / double(nf);
	for (long i = 0; i < n; i++) x[i] = float(A[size_t(i)].real() * inv);
	return bins;
}

// Is a steady tone at hz present in x[0..n) (a stretch where the other station is silent)? Goertzel power at
// hz against the median of the same measurement at offsets 40..200 Hz either side. A data carrier whose
// phase happened to stay still for one window looks exactly like a CW inside that window (and the notch
// would remove the whole carrier); only a real interferer is also there in the gap before the packet.
inline bool cw_present_in(const float *x, long n, double fs, double hz, double ratio = 10.0)
{
	if (n < 64 || fs <= 0) return false;
	auto pw = [&](double f) {
		const double w = 2.0 * M_PI * f / fs, c = 2.0 * std::cos(w);
		double s1 = 0, s2 = 0;
		for (long i = 0; i < n; i++) { const double s0 = double(x[i]) + c * s1 - s2; s2 = s1; s1 = s0; }
		return s1 * s1 + s2 * s2 - c * s1 * s2;
	};
	const double p = pw(hz);
	std::vector<double> ref;
	for (double d = 40; d <= 200; d += 40) { if (hz - d > 50) ref.push_back(pw(hz - d)); if (hz + d < fs / 2 - 50) ref.push_back(pw(hz + d)); }
	if (ref.empty()) return false;
	std::nth_element(ref.begin(), ref.begin() + ref.size() / 2, ref.end());
	const double r = ref[ref.size() / 2];
	return p > ratio * std::max(r, 1e-20);
}

// Steady-line canceller (2026-12-05): subtracts powerline-comb lines, birdies and idle carriers from a whole
// receive buffer, by least squares, before anything else looks at it. x[0..gap_n) must hold no wanted signal
// (the other station's turnaround before its chirp): lines are FOUND there, so the modem's own pilots — which
// make spectral lines of their own inside a burst — are never taken for interference, and a clean channel costs
// one short FFT. Each line found is then pinned over the WHOLE buffer (a steady tone keeps its phase; the data
// averages out: over 4 s its projection is ~45 dB below a line of the carrier's own strength) by phase
// differences of adjacent segments, coarse to fine (0.5 s, 2 s, then halves: a few mHz), fitted (amplitude and
// phase) and subtracted. Under the simulator's urban comb (lines every 120 Hz, the strongest as strong as a
// GQTor carrier) the comb summed to a spike every 8.3 ms that the impulse blanker then mistook for static.
// Returns the number of lines removed. k: a line must stand k times (power) above the gap's median bin.
inline int cancel_lines(float *x, long n, long gap_n, double fs, double k = 10.0, int maxlines = 24,
                        double f_lo = 300.0, double f_hi = 2900.0)
{
	if (gap_n < 1024 || n < 4 * gap_n || fs <= 0) return 0;
	int nf = 1024;
	while (nf * 2 <= gap_n && nf < 4096) nf <<= 1;
	std::vector<std::complex<double>> A(static_cast<size_t>(nf));
	const long g0 = gap_n - nf;                               // the end of the gap, next to the burst
	for (int i = 0; i < nf; i++) {
		const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * double(i) / double(nf));   // Hann: detection only
		A[size_t(i)] = std::complex<double>(double(x[g0 + i]) * w, 0.0);
	}
	cwdetail::fft(A.data(), nf, -1);
	const double bin = fs / double(nf);
	const int b_lo = std::max(2, int(f_lo / bin)), b_hi = std::min(nf / 2 - 2, int(f_hi / bin));
	if (b_hi <= b_lo + 8) return 0;
	std::vector<double> P(size_t(nf / 2), 0.0);
	for (int i = 0; i < nf / 2; i++) P[size_t(i)] = std::norm(A[size_t(i)]);
	std::vector<double> srt(P.begin() + b_lo, P.begin() + b_hi);
	std::nth_element(srt.begin(), srt.begin() + long(srt.size() / 2), srt.end());
	const double thr = k * std::max(srt[srt.size() / 2], 1e-30);
	std::vector<std::pair<double, double>> pk;                // (power, frequency)
	for (int i = b_lo; i < b_hi; i++) {
		const double p0 = P[size_t(i)];
		if (p0 < thr || p0 < P[size_t(i - 1)] || p0 < P[size_t(i + 1)]) continue;
		const double a = std::log(P[size_t(i - 1)] + 1e-30), b = std::log(p0 + 1e-30), c = std::log(P[size_t(i + 1)] + 1e-30);
		const double den = a - 2.0 * b + c;
		const double d = den != 0.0 ? 0.5 * (a - c) / den : 0.0;     // parabolic peak on the log spectrum
		pk.push_back({p0, (double(i) + std::max(-0.5, std::min(0.5, d))) * bin});
	}
	if (pk.empty()) return 0;
	std::sort(pk.begin(), pk.end(), [](const auto &u, const auto &v) { return u.first > v.first; });
	if (int(pk.size()) > maxlines) pk.resize(size_t(maxlines));
	// Sum of x[i] e^{-j 2 pi f i / fs} over [s, s+len), phase referenced to i = 0.
	auto proj = [&](long s, long len, double f) {
		const double w = -2.0 * M_PI * f / fs;
		std::complex<double> ph = std::polar(1.0, w * double(s)), rot = std::polar(1.0, w), acc = 0.0;
		for (long i = 0; i < len; i++) {
			acc += double(x[s + i]) * ph; ph *= rot;
			if ((i & 4095) == 4095) ph /= std::abs(ph);
		}
		return acc;
	};
	int removed = 0;
	for (const auto &l : pk) {
		double f = l.second;
		for (double secs : {0.5, 2.0, 1e9}) {                // coarse to fine: unambiguous to fs / (2 L)
			const long L = std::min(long(secs * fs), n / 2), m = n / 2;
			if (L < 256) break;
			const auto z1 = proj(m - L, L, f), z2 = proj(m, L, f);
			const double dphi = std::arg(z2 * std::conj(z1));
			f += dphi * fs / (2.0 * M_PI * double(L));
			if (L == n / 2) break;
		}
		if (f < f_lo - bin || f > f_hi + bin) continue;
		const std::complex<double> z = proj(0, n, f) * (2.0 / double(n));   // x ~ Re(z e^{j w i}) for the line
		const double w = 2.0 * M_PI * f / fs;
		std::complex<double> ph = 1.0, rot = std::polar(1.0, w);
		for (long i = 0; i < n; i++) {
			x[i] -= float((z * ph).real()); ph *= rot;
			if ((i & 4095) == 4095) ph /= std::abs(ph);
		}
		removed++;
	}
	return removed;
}

}  // namespace signum
