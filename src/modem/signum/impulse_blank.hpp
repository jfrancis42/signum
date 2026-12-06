// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// impulse_blank.hpp: conservative time-domain impulse blanker for HF QRN (static crashes, ignition
// noise, power-line clicks). One of the two biggest real-world receive levers found while developing
// GQTor (the other is per-carrier CW cancellation); back-ported here so P2/P3 benefit too.
//
// It zeroes samples whose magnitude exceeds k robust sigmas, where sigma is estimated from the median
// absolute deviation (1.4826*MAD) rather than the RMS, so a handful of large impulses cannot inflate
// their own threshold. A multicarrier P3 signal is Gaussian-like (central limit over its carriers)
// with a crest factor near 4-5x RMS, so k>=6 leaves clean and fading signals untouched while clipping
// only true static. Operate in place; return the number of samples blanked.
// No OS calls (the core may run on a small controller).
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

namespace signum {

inline long blank_impulses(float *x, long n, double k = 6.0)
{
	if (n < 16 || k <= 0) return 0;
	std::vector<float> a(size_t(n), 0.0f);
	for (long i = 0; i < n; i++) a[size_t(i)] = std::fabs(x[i]);
	std::nth_element(a.begin(), a.begin() + a.size() / 2, a.end());
	const double med = double(a[a.size() / 2]);        // median |x|; for zero-mean audio this is the MAD about 0
	const double sigma = 1.4826 * med;                 // robust sigma (not inflated by the impulses themselves)
	if (sigma <= 0.0) return 0;
	const double thr = k * sigma;
	long blanked = 0;
	for (long i = 0; i < n; i++)
		if (double(std::fabs(x[i])) > thr) { x[i] = 0.0f; blanked++; }
	return blanked;
}

// The automatic form: the robust sigma is taken LOCALLY (the median |x| of the ~block-sample block, and of its
// neighbours: the middle of the three), so a fade that brings the signal up out of a quiet stretch is never
// mistaken for an impulse (the whole-window median of a fading signal is low and its strong part would be
// blanked). Blanks only short runs (at most max_run samples over the threshold: a static crash, not a
// signal peak). Returns the number of samples blanked; 0 = the window was left untouched.
// edge_safe: the reference is the LARGEST of the three block levels, not the middle one. At the edge of a burst
// (silence, then signal) two of the three blocks are mostly silence, the middle level falls to almost nothing, and
// the first samples of real signal pass for a crash: on a clean GQTor link it blanked ~100 samples of every burst
// and broke the short acks (2026-12-05). Against a crash inside a steady signal the largest and the middle level
// are alike. P3's automatic mode keeps the middle (its tested behaviour).
inline long blank_impulses_auto(float *x, long n, double k = 8.0, long block = 192, long max_run = 24, bool edge_safe = false)
{
	if (n < 4 * block || k <= 0) return 0;
	const long nb = n / block;
	std::vector<double> med(static_cast<size_t>(nb));
	std::vector<float> a(static_cast<size_t>(block));
	for (long b = 0; b < nb; b++) {
		for (long i = 0; i < block; i++) a[size_t(i)] = std::fabs(x[b * block + i]);
		std::nth_element(a.begin(), a.begin() + block / 2, a.end());
		med[size_t(b)] = double(a[size_t(block / 2)]);
	}
	auto thr_at = [&](long i) {
		const long b = std::min(nb - 1, i / block);
		double m3[3] = {med[size_t(std::max(0L, b - 1))], med[size_t(b)], med[size_t(std::min(nb - 1, b + 1))]};
		std::sort(m3, m3 + 3);
		return k * 1.4826 * m3[edge_safe ? 2 : 1];
	};
	long blanked = 0;
	for (long i = 0; i < n;) {
		const double t = thr_at(i);
		if (t <= 0 || double(std::fabs(x[i])) <= t) { i++; continue; }
		long j = i;
		while (j < n && double(std::fabs(x[j])) > thr_at(j)) j++;
		if (j - i <= max_run) {                           // short: an impulse (and a little either side)
			const long lo = std::max(0L, i - 2), hi = std::min(n, j + 2);
			for (long q = lo; q < hi; q++) x[q] = 0.0f;
			blanked += hi - lo;
		}
		i = j;
	}
	return blanked;
}

}  // namespace signum
