// Signum: GQTor receive-path speedups (2026-12-12).
// Copyright (C) 2026 Jeff Francis
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The receive path spent most of its CPU in two places (perf, simulator noisy urban 25 dB, two stations, 50 s):
// the M-FSK acquisition spectrogram (Mfsk::grid, 40 %) and the chirp search (21 %). Both computed exactly what they
// need, but slowly: the spectrogram one complex FFT per real row with twiddles by repeated multiplication, the chirp
// search a time-domain dot product at every offset. These do the same arithmetic faster:
//  - fft_t: radix-2 FFT with a cached twiddle table per size (more accurate than the running product, too);
//  - fft_two_real: two real rows through one complex FFT (X_a[k] = (Z[k] + conj(Z[n-k])) / 2,
//    X_b[k] = (Z[k] - conj(Z[n-k])) / 2j);
//  - xcorr_block: the chirp's correlation at a block of offsets by overlap-save, one FFT pair per block.
// Results match the old code to rounding (tests/gqtor_fastdsp_test). GQTOR_FASTDSP=0: the old code paths.
#pragma once
#include "knobs.hpp"
#include <cmath>
#include <complex>
#include <cstdlib>
#include <map>
#include <memory>
#include <vector>

namespace signum { namespace gqtor {

inline bool fastdsp_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_FASTDSP"); return !e || std::atoi(e) != 0; }(); return v; }

using cdd = std::complex<double>;

// Twiddles e^{-2 pi i k / n}, k < n/2, per size; one table per thread (the decoder runs on worker threads).
inline const std::vector<cdd> &fft_twiddles(int n)
{
	thread_local std::map<int, std::vector<cdd>> cache;
	auto it = cache.find(n);
	if (it != cache.end()) return it->second;
	std::vector<cdd> w(size_t(n / 2));
	for (int k = 0; k < n / 2; k++) { const double a = -2.0 * M_PI * double(k) / double(n); w[size_t(k)] = cdd(std::cos(a), std::sin(a)); }
	return cache.emplace(n, std::move(w)).first->second;
}

// In place, n a power of two. sign -1 forward, +1 inverse (unnormalised), as cwdetail::fft.
inline void fft_t(cdd *a, int n, int sign)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) std::swap(a[i], a[j]);
	}
	const std::vector<cdd> &tw = fft_twiddles(n);
	double *d = reinterpret_cast<double *>(a);
	for (int len = 2; len <= n; len <<= 1) {
		const int half = len / 2, step = n / len;
		for (int i = 0; i < n; i += len) {
			for (int k = 0; k < half; k++) {
				const cdd w = tw[size_t(k * step)];
				const double wr = w.real(), wi = sign < 0 ? w.imag() : -w.imag();
				double *u = d + 2 * (i + k), *v = d + 2 * (i + k + half);
				const double vr = v[0] * wr - v[1] * wi, vi = v[0] * wi + v[1] * wr;
				v[0] = u[0] - vr; v[1] = u[1] - vi;
				u[0] += vr; u[1] += vi;
			}
		}
	}
}

// |X_a[k]|^2 and |X_b[k]|^2 for k in [klo, khi) of two real length-n inputs (zero beyond what the caller filled),
// from one complex FFT of z = a + i b (z holds n points, overwritten).
inline void fft_two_real_pow(std::vector<cdd> &z, int n, int klo, int khi, double *pa, double *pb)
{
	fft_t(z.data(), n, -1);
	for (int k = klo; k < khi; k++) {
		if (k < 0 || k >= n / 2) { pa[k - klo] = 0; pb[k - klo] = 0; continue; }
		const cdd zk = z[size_t(k)], zc = std::conj(z[size_t((n - k) % n)]);
		pa[k - klo] = std::norm(0.5 * (zk + zc));
		pb[k - klo] = std::norm(0.5 * (zk - zc));   // |(zk - zc) / 2i|^2
	}
}

// Correlation of buf with tmpl (length pre) at offsets [o0, o0 + cnt): out[j] = sum_i buf[o0 + j + i] tmpl[i].
// Overlap-save with an FFT of size L (a power of two >= 2 pre); the template's spectrum is cached by the caller.
struct XcorrPlan {
	int L = 0; long pre = 0;
	std::vector<cdd> T;   // conj(FFT(tmpl zero-padded to L))
	XcorrPlan(const std::vector<float> &tmpl, long pre_)
	{
		pre = pre_;
		L = 1; while (L < 4 * pre) L <<= 1;
		T.assign(size_t(L), cdd(0, 0));
		for (long i = 0; i < pre; i++) T[size_t(i)] = cdd(double(tmpl[size_t(i)]), 0);
		fft_t(T.data(), L, -1);
		for (auto &v : T) v = std::conj(v);
	}
	long step() const { return long(L) - pre + 1; }   // offsets per block
	// offsets o0 .. o0 + step() - 1 (those whose window fits in buf); returns how many were written
	long block(const std::vector<float> &buf, long o0, std::vector<cdd> &work, std::vector<double> &out) const
	{
		const long n = long(buf.size());
		const long cnt = std::max(0L, std::min(step(), n - pre - o0 + 1));
		if (cnt <= 0) return 0;
		work.assign(size_t(L), cdd(0, 0));
		for (long i = 0; i < long(L) && o0 + i < n; i++) work[size_t(i)] = cdd(double(buf[size_t(o0 + i)]), 0);
		fft_t(work.data(), L, -1);
		for (int k = 0; k < L; k++) work[size_t(k)] *= T[size_t(k)];
		fft_t(work.data(), L, +1);
		out.resize(size_t(cnt));
		const double inv = 1.0 / double(L);
		for (long j = 0; j < cnt; j++) out[size_t(j)] = work[size_t(j)].real() * inv;
		return cnt;
	}
};

}}   // namespace signum::gqtor
