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

inline bool fft_pad_on();
inline void fft_stages(cdd *a, int n, int sign, int from);
// In place, n a power of two. sign -1 forward, +1 inverse (unnormalised), as cwdetail::fft.
inline void fft_t(cdd *a, int n, int sign)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) std::swap(a[i], a[j]);
	}
	if (fft_pad_on()) { fft_stages(a, n, sign, 2); return; }   // the same butterflies, twiddles read in order (below)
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

// ---- GQTOR_FFT_PAD (2026-12-23, CPU for the Raspberry Pi 4): the same FFT, bit for bit, with less work ----
// The M-FSK acquisition spectrogram (Mfsk::grid) was 47 % of a floor station's decode CPU (perf, build VM, MF3 link
// replayed), most of it the radix-2 butterflies of fft_t on a 4N-point row whose last 3N inputs are zero (quarter-tone
// bins). Two exact savings:
//  - the twiddles each stage reads, copied out of fft_twiddles(n) into one contiguous run per stage (the same doubles:
//    tw[k * step] of size n is tw[k] of the stage's own length), so a stage reads its twiddles in order, not with a
//    stride of n / len (cache);
//  - the zero padding: with only the first n/4 inputs nonzero, every butterfly of the first two stages has a zero
//    partner, so after them each group of four (in bit-reversed order) holds one input combined with zeros. Those two
//    stages are done here on the group's one value with the same arithmetic (the same butterfly on a literal zero, so
//    the results are the same doubles, signed zeros included), and the bit reversal is read from a table: no swap pass
//    over the 4N points, no filling of 3N zeros.
// Same arithmetic in the same order: the spectrogram's cells are bit-identical (tests/gqtor_fastdsp_test, and replays
// of recorded links decide every look the same). GQTOR_FFT_PAD=0: the old path.
inline bool fft_pad_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_FFT_PAD"); return !e || std::atoi(e) != 0; }(); return v; }
// per-stage twiddles for size n: stage len (2, 4, ..., n) at offset len/2 - 1, len/2 values (n - 1 in all)
inline const std::vector<cdd> &fft_stage_twiddles(int n)
{
	thread_local std::map<int, std::vector<cdd>> cache;
	auto it = cache.find(n);
	if (it != cache.end()) return it->second;
	const std::vector<cdd> &tw = fft_twiddles(n);
	std::vector<cdd> s(size_t(std::max(1, n - 1)));
	for (int len = 2; len <= n; len <<= 1) { const int half = len / 2, step = n / len; for (int k = 0; k < half; k++) s[size_t(half - 1 + k)] = tw[size_t(k * step)]; }
	return cache.emplace(n, std::move(s)).first->second;
}
// the bit reversal of every index < n (n a power of two)
inline const std::vector<int> &fft_bitrev(int n)
{
	thread_local std::map<int, std::vector<int>> cache;
	auto it = cache.find(n);
	if (it != cache.end()) return it->second;
	std::vector<int> r(size_t(n), 0);
	for (int i = 1, j = 0; i < n; i++) { int bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; r[size_t(i)] = j; }
	return cache.emplace(n, std::move(r)).first->second;
}
// fft_t's butterfly, on (ur, ui) and (vr0, vi0) with the twiddle (wr, wi): the same operations in the same order
struct FftBf { double ar, ai, br, bi; };
inline FftBf fft_bf(double ur, double ui, double vr0, double vi0, double wr, double wi)
{
	const double vr = vr0 * wr - vi0 * wi, vi = vr0 * wi + vi0 * wr;
	return {ur + vr, ui + vi, ur - vr, ui - vi};
}
// fft_t's stages from length `from` on (in place, sign -1 or +1), the twiddles read per stage
inline void fft_stages(cdd *a, int n, int sign, int from)
{
	const std::vector<cdd> &st = fft_stage_twiddles(n);
	double *d = reinterpret_cast<double *>(a);
	for (int len = from; len <= n; len <<= 1) {
		const int half = len / 2;
		const cdd *tw = st.data() + (half - 1);
		for (int i = 0; i < n; i += len) {
			for (int k = 0; k < half; k++) {
				const double wr = tw[k].real(), wi = sign < 0 ? tw[k].imag() : -tw[k].imag();
				double *u = d + 2 * (i + k), *v = d + 2 * (i + k + half);
				const double vr = v[0] * wr - v[1] * wi, vi = v[0] * wi + v[1] * wr;
				v[0] = u[0] - vr; v[1] = u[1] - vi;
				u[0] += vr; u[1] += vi;
			}
		}
	}
}
// fft_t(a, n, -1) of a 4m-point input whose points from m on are zero, given only its first m points x[0..m) (n = 4m,
// n >= 4): the same doubles in a[0..n), the first two stages done on each group's one nonzero value
inline void fft_pad4(const cdd *x, cdd *a, int n)
{
	const std::vector<int> &br = fft_bitrev(n);
	const std::vector<cdd> &st = fft_stage_twiddles(n);
	const double w1r = st[0].real(), w1i = st[0].imag();             // stage 2's k = 0 (forward: the imaginary part as is)
	const double w2r = st[1].real(), w2i = st[1].imag(), w3r = st[2].real(), w3i = st[2].imag();   // stage 4's k = 0, 1
	for (int g = 0; g < n; g += 4) {
		const cdd xv = x[size_t(br[size_t(g)])];                      // bit-reversed position g holds input br[g] < n/4
		// stage 2: (g, g+1) = (x, 0) and (g+2, g+3) = (0, 0)
		const FftBf s0 = fft_bf(xv.real(), xv.imag(), 0.0, 0.0, w1r, w1i);
		const FftBf s1 = fft_bf(0.0, 0.0, 0.0, 0.0, w1r, w1i);
		// stage 4: (g, g+2) at k = 0, (g+1, g+3) at k = 1
		const FftBf t0 = fft_bf(s0.ar, s0.ai, s1.ar, s1.ai, w2r, w2i);
		const FftBf t1 = fft_bf(s0.br, s0.bi, s1.br, s1.bi, w3r, w3i);
		a[size_t(g)] = cdd(t0.ar, t0.ai); a[size_t(g + 2)] = cdd(t0.br, t0.bi);
		a[size_t(g + 1)] = cdd(t1.ar, t1.ai); a[size_t(g + 3)] = cdd(t1.br, t1.bi);
	}
	fft_stages(a, n, -1, 8);
}

// |X_a[k]|^2 and |X_b[k]|^2 for k in [klo, khi) of two real length-n inputs (zero beyond what the caller filled),
// from one complex FFT of z = a + i b (z holds n points, overwritten). x4 (GQTOR_FFT_PAD): z is computed from the
// n/4 points x4[0..n/4) (the rest zero) by fft_pad4 instead.
inline void fft_two_real_pow(std::vector<cdd> &z, int n, int klo, int khi, double *pa, double *pb, const cdd *x4 = nullptr)
{
	if (x4) fft_pad4(x4, z.data(), n); else fft_t(z.data(), n, -1);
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
