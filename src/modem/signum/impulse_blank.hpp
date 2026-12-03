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

}  // namespace signum
