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
// guard: samples zeroed either side of a run (2: a crash rings in the receiver's filter). 0 for dense single-sample
// impulses (the simulator's i.i.d. static: at 8 % of samples a guard of 2 zeroes a third of the window).
inline long blank_impulses_auto(float *x, long n, double k = 8.0, long block = 192, long max_run = 24, bool edge_safe = false, long guard = 2)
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
			const long lo = std::max(0L, i - guard), hi = std::min(n, j + guard);
			for (long q = lo; q < hi; q++) x[q] = 0.0f;
			blanked += hi - lo;
		}
		i = j;
	}
	return blanked;
}

// Soft impulse suppression (2026-12-06, experimental). Within each stretch of `seg` samples, the samples are
// modelled as a mixture of two zero-mean Gaussians: the signal plus the background (variance v0) and, with
// probability q, an impulse on top (variance v1 >> v0), fitted by EM; each sample is replaced by its expected
// clean value, x * ((1 - r) + r * v0 / v1), r = the posterior that it carries an impulse. Per stretch, because a
// window holds quiet noise before and after the burst, and a fit over the whole of it took the burst itself
// for the impulses. No threshold: it reaches impulses only a few times the signal, which a threshold cannot
// touch, and a stretch with no second component is left alone. Returns the number of stretches it changed.
// gout (optional, n entries, filled with 1 by the caller): each sample's probability of being free of static (1 - its
// impulse responsibility), for a receiver that demodulates the ORIGINAL samples by weighted least squares
// (cfo_fix weights its prefix products with it). Not the gain: that is scaled to the signal-plus-noise variance.
inline long soften_impulses(float *x, long n, long seg = 2048, int iters = 12, float *gout = nullptr)
{
	long changed = 0;
	std::vector<double> r(static_cast<size_t>(seg));
	for (long s0 = 0; s0 + seg / 2 <= n; s0 += seg) {
		const long len = std::min(seg, n - s0);
		float *y = x + s0;
		{   // A stretch across the edge of a burst (the quiet before it, the chirp, the end) is a step in power, which
			// the fit takes for two components: leave it. 256-sample blocks more than 4x apart in power = a step
			// (under the simulator's heaviest static a block's power varies ~25 %). Changing the chirp's stretch cost
			// ~6 % on a clean link though nothing there was static.
			double bmin = 1e300, bmax = 0;
			for (long b0 = 0; b0 + 256 <= len; b0 += 256) {
				double e = 0; for (long i = b0; i < b0 + 256; i++) e += double(y[i]) * y[i];
				bmin = std::min(bmin, e); bmax = std::max(bmax, e);
			}
			if (bmax > 4.0 * bmin) continue;
		}
		std::vector<float> t(static_cast<size_t>(len));
		for (long i = 0; i < len; i++) t[size_t(i)] = y[i] * y[i];
		std::nth_element(t.begin(), t.begin() + len / 2, t.end());
		double v0 = double(t[size_t(len / 2)]) / 0.4549 + 1e-12;   // median of a chi-square(1) is 0.4549
		double v1 = 30.0 * v0, q = 0.05;
		bool imp = true;
		for (int it = 0; it < iters; it++) {
			double s0e = 0, s1e = 0, w1 = 0;
			const double c0 = 1.0 / std::sqrt(v0), c1 = 1.0 / std::sqrt(v1);
			for (long i = 0; i < len; i++) {
				const double e = double(y[i]) * y[i];
				const double p1 = q * c1 * std::exp(-0.5 * e / v1), p0 = (1.0 - q) * c0 * std::exp(-0.5 * e / v0);
				const double ri = p1 / (p0 + p1 + 1e-300);
				r[size_t(i)] = ri; w1 += ri; s1e += ri * e; s0e += (1.0 - ri) * e;
			}
			q = std::min(0.3, std::max(1e-5, w1 / double(len)));
			v1 = std::max(s1e / std::max(w1, 1e-9), 1.0001 * v0);
			v0 = std::max(s0e / std::max(double(len) - w1, 1e-9), 1e-12);
			if (v1 < 4.0 * v0) { imp = false; break; }       // no second component worth the name
		}
		if (!imp || q < 2e-3 || q * v1 / v0 < 0.05) continue;
		// Impulses are sparse: a 64-sample window that is mostly "impulse" is a step in power (the edge of a burst
		// against the quiet before it), which the fit also takes for two components. Leave such a stretch alone.
		// (Density, not a run: the burst's own samples near zero read as "quiet" and break any run.)
		long cnt = 0, maxcnt = 0;
		for (long i = 0; i < len; i++) {
			cnt += r[size_t(i)] > 0.5;
			if (i >= 64) cnt -= r[size_t(i - 64)] > 0.5;
			maxcnt = std::max(maxcnt, cnt);
		}
		if (maxcnt > 32) continue;
		const double g1 = v0 / v1;
		for (long i = 0; i < len; i++) {
			const double gi = (1.0 - r[size_t(i)]) + r[size_t(i)] * g1;
			y[i] = float(double(y[i]) * gi);
			if (gout) gout[s0 + i] = float(std::max(1e-3, 1.0 - r[size_t(i)]));
		}
		changed++;
	}
	return changed;
}

}  // namespace signum
