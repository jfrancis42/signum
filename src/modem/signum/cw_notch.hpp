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
inline long blank_cw(float *x, long n, double /*fs*/ = 0.0, double k_global = 12.0, double k_local = 6.0,
                     int half_band = 64, int guard = 3)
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
		if (mag[size_t(i)] > k_local * lmed) notch[size_t(i)] = 1;   // sharp local outlier -> a real CW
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

}  // namespace signum
