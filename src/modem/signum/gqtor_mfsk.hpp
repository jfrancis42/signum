// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_mfsk.hpp: GQTor's constant-envelope M-FSK floor PHY (S/N plan idea 5 / floor redesign F3, 2026-12-07).
//
// The OFDM rungs (gqtor_phy.hpp) are coherent and pilot-aided; at the floor that costs the pilots, the channel
// estimate (a noisy estimate at -9 dB per carrier symbol) and 3-7 dB of peak-to-average at a rig limited by its
// peak. This PHY sends ONE tone at a time at full peak (0 dB envelope crest), detected NONCOHERENTLY (energy per
// tone, no phase, no channel estimate), with soft bit LLRs into the existing binary LDPC (BICM). The ideas are the
// common design of five open HF modems; reimplemented here, nothing copied:
//   - ion-hf (Jesse Forkum N0JLF, crates/ion/src/phy_mfsk): a pseudo-random hop of the tone group per symbol for
//     frequency diversity, local median noise per symbol, sync cell ratios clipped (rx/detect.rs);
//   - aether-hf (KK4ODA and contributors, core/aether-phy/src/tone.rs): continuous-phase FSK with a raised-cosine
//     frequency glide inside the guard (constant envelope, narrow spectrum), log-I0 tone metric with exact
//     log-sum-exp bit LLRs into a binary LDPC, known sync symbols spread through the frame, clipped cell ratios;
//   - Mercury (Rhizomatica/HERMES, Fadi Jerji's v1 MFSK, modem/mfsk/mfsk.c): per-symbol noise from the bins that
//     carry no signal, a frequency-hypothesis search for the sync, a guard ahead of each symbol's window;
//   - Data2G (Andrew Rodland, data2g/cpm.py): constant-envelope CPM-style glide, PEP-fair thresholds.
// (Data2G's code was read for ideas only; its licence is unconfirmed, nothing of it is used.)
//
// Layout of one block: nsym symbols of S = N + G samples. N (a power of two) is the detection window, so the tone
// spacing is fs/N and the tones are orthogonal over it whatever their phase; G is a guard (multipath, timing).
// nsync of the symbols, spread evenly through the block (the first is one), are known tones (sync); the rest
// carry log2(M) coded bits each. Symbol s's tone group (M adjacent slots) starts at slot hop(s) of the band's
// slots (500-2600 Hz). The receiver searches timing (+-tsearch samples) and frequency (+-fmax Hz, in 1/Q of a
// tone spacing) on the sync symbols, reads every data symbol's tone energies at the found offset with a direct
// DFT, and decodes.
//
// No OS calls (the core may run on a small controller).
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <numeric>
#include <random>
#include <vector>

#include "cw_notch.hpp"   // signum::cwdetail::fft
#include "gqtor_fastdsp.hpp"
#include "ldpc.hpp"

namespace gqtor {

struct Mfsk {
	static constexpr double kFs = 9600.0, kLo = 500.0, kHi = 2600.0;
	int N = 256;          // detection window (power of 2): tone spacing kFs / N
	int G = 64;           // guard ahead of each window (multipath, timing): symbol = N + G samples
	int M = 16;           // tones per symbol (power of 2): log2(M) coded bits per symbol
	int nsync = 16;       // known (sync) symbols per block, spread evenly
	int Q = 8;            // receiver: frequency search step = spacing / Q
	double fmax = 150.0;  // receiver: offset search half-range, Hz

	using cd = std::complex<double>;

	double spacing() const { return kFs / double(N); }
	int bps() const { int b = 0; for (int t = M; t > 1; t >>= 1) b++; return b; }
	int S() const { return N + G; }
	int glide() const { return std::max(2, G / 4); }                     // the frequency glide at a symbol's start
	int w0() const { return (G + glide()) / 2; }                          // the window's start inside the symbol
	int b0() const { return int(std::ceil(kLo / spacing() - 1e-9)); }    // first slot (bin index)
	int slots() const { return int(std::floor(kHi / spacing() + 1e-9)) - b0() + 1; }
	int hop_range() const { return std::max(1, slots() - M + 1); }
	int nsym_data(int ncoded) const { return (ncoded + bps() - 1) / bps(); }
	int nsym(int ncoded) const { return nsym_data(ncoded) + nsync; }
	int block_len(int ncoded) const { return nsym(ncoded) * S(); }

	static uint32_t mix(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
	int hop(int s) const { return int(mix(uint32_t(s) * 2654435761U + 12345U) % uint32_t(hop_range())); }
	int sync_tone(int i) const { return int(mix(uint32_t(i) * 40503U + 777U) % uint32_t(M)); }
	// sync positions: evenly spread, the first symbol is one
	std::vector<char> sync_map(int total) const
	{
		std::vector<char> v(size_t(total), 0);
		for (int i = 0; i < nsync && total > 0; i++) v[size_t(std::min(total - 1, int((long(i) * total) / std::max(1, nsync))))] = 1;
		return v;
	}
	// a fixed bit interleaver over the data symbols' bit positions: coded bit i -> position perm[i]
	static std::vector<int> perm(int n)
	{
		std::vector<int> p(static_cast<size_t>(n));
		std::iota(p.begin(), p.end(), 0);
		std::mt19937 r(0x5ea1u + uint32_t(n));
		for (int i = n - 1; i > 0; i--) std::swap(p[size_t(i)], p[size_t(r() % uint32_t(i + 1))]);
		return p;
	}

	// the tone index (0..M-1) each symbol carries, from the codeword
	std::vector<int> tones(const std::vector<uint8_t> &cw) const
	{
		const int nd = nsym_data(int(cw.size())), b = bps(), total = nd + nsync;
		const std::vector<int> pm = perm(int(cw.size()));
		std::vector<uint8_t> pos(size_t(nd * b), 0);
		for (size_t i = 0; i < cw.size(); i++) pos[size_t(pm[i])] = cw[i] & 1;
		const std::vector<char> sm = sync_map(total);
		std::vector<int> t(size_t(total), 0);
		int d = 0, si = 0;
		for (int s = 0; s < total; s++) {
			if (sm[size_t(s)]) { t[size_t(s)] = sync_tone(si++); continue; }
			int v = 0; for (int j = 0; j < b; j++) v = (v << 1) | pos[size_t(d * b + j)];
			t[size_t(s)] = v; d++;
		}
		return t;
	}

	// encode one codeword (info: code.k bits) -> the block's waveform, unit amplitude, continuous phase. phase0:
	// the starting phase (radians) so consecutive blocks join without a step; updated to the end phase.
	std::vector<float> encode(const Ldpc &code, const std::vector<uint8_t> &info, double *phase0 = nullptr, double *fprev = nullptr) const
	{
		std::vector<uint8_t> in(info); in.resize(size_t(code.k), 0);
		const std::vector<uint8_t> cw = code.encode(in);
		const std::vector<int> t = tones(cw);
		const int total = int(t.size()), Sl = S(), gl = glide();
		std::vector<float> y(size_t(total) * size_t(Sl));
		double ph = phase0 ? *phase0 : 0.0;
		double fp = fprev && *fprev > 0 ? *fprev : -1.0;
		for (int s = 0; s < total; s++) {
			const double f = double(b0() + hop(s) + t[size_t(s)]) * spacing();
			for (int j = 0; j < Sl; j++) {
				double fj = f;
				if (fp > 0 && j < gl) fj = fp + (f - fp) * 0.5 * (1.0 - std::cos(M_PI * (j + 0.5) / gl));   // raised-cosine glide
				ph += 2.0 * M_PI * fj / kFs;
				if (ph > 2.0 * M_PI) ph -= 2.0 * M_PI;
				y[size_t(s) * size_t(Sl) + size_t(j)] = float(std::cos(ph));
			}
			fp = f;
		}
		if (phase0) *phase0 = ph;
		if (fprev) *fprev = fp;
		return y;
	}

	static double log_i0(double x)
	{
		x = std::fabs(x);
		if (x < 3.75) {
			double t = x / 3.75; t *= t;
			return std::log(1.0 + t * (3.5156229 + t * (3.0899424 + t * (1.2067492 + t * (0.2659732 + t * (0.0360768 + t * 0.0045813))))));
		}
		const double t = 3.75 / x;
		return x - 0.5 * std::log(x) + std::log(0.39894228 + t * (0.01328592 + t * (0.00225319 + t * (-0.00157565 + t * (0.00916281 + t * (-0.02057706 + t * (0.02635537 + t * (-0.01647633 + t * 0.00392377))))))));
	}

	struct Out {
		bool ok = false; int iters = 0; std::vector<uint8_t> info;
		double esn0_db = -99;    // per-symbol Es/N0 (decision-directed when decoded, from the sync otherwise)
		double snr2500_db = -99; // the same as S/N in 2500 Hz (Es/N0 - 10 log10(2500 N / fs))
		double foff = 0;         // the frequency offset found (Hz)
		long start = -1;         // where the block was found to start (sample index into the buffer)
		double sync = 0;         // the sync score (mean clipped cell ratio over the sync symbols; ~1 for noise)
		std::vector<double> llr; // this copy's channel LLRs (memory ARQ)
		int chase = -1;          // which earlier copy decoded it with this one (-1: none / alone)
	};

	// Power spectrum (|X|^2) of the N-sample window at y[w..w+N), zero-padded to N*Q, fine bins [klo, khi).
	void spectrum(const float *y, long ny, long w, int klo, int khi, std::vector<double> &out, std::vector<cd> &buf) const
	{
		const int nf = N * Q;
		buf.assign(size_t(nf), cd(0, 0));
		for (int n = 0; n < N; n++) { const long i = w + n; buf[size_t(n)] = (i >= 0 && i < ny) ? cd(double(y[i]), 0) : cd(0, 0); }
		signum::cwdetail::fft(buf.data(), nf, -1);
		out.assign(size_t(std::max(0, khi - klo)), 0.0);
		for (int k = klo; k < khi; k++) out[size_t(k - klo)] = (k >= 0 && k < nf / 2) ? std::norm(buf[size_t(k)]) : 0.0;
	}

	static double median(std::vector<double> v)
	{
		if (v.empty()) return 0;
		std::nth_element(v.begin(), v.begin() + long(v.size() / 2), v.end());
		return v[v.size() / 2];
	}

	// The noise reference the sync search divides a window's cells by: the median slot energy (most slots hold only
	// noise), but never below 70 dB under the window's strongest slot. Without that floor a NOISELESS channel
	// (digital silence: snd-aloop, signum-netloop, a simulator run without --snr) left only the tone's own leakage
	// in the median, every cell near the tone in time and frequency then sat at the soft limit, the search was a
	// plateau and the acquisition picked starts and offsets that do not decode: an MF3 block or CALL frame decoded
	// 0 of 15 times with no noise, or with noise 90 dB under the transmit peak (under 1 LSB: rounds to silence), and
	// 15 of 15 from 70 dB under it; with the floor at 40, 60, 70 or 80 dB every case decodes (2026-12-10,
	// tests/gqtor_mfsk_silence_test). It only acts where the median slot is over 70 dB under the strongest: even a
	// full-scale carrier over a radio's ~60 LSB rms noise is ~60 dB over it in a slot, so on the air it changes
	// nothing. GQTOR_MFSK_SYNCDR=<dB> sets it, 0: no floor (as before).
	static double sync_n0(const std::vector<double> &slots_e)
	{
		static const double fl = [] { const char *e = std::getenv("GQTOR_MFSK_SYNCDR"); const double d = e ? std::atof(e) : 70.0; return d > 0 ? std::pow(10.0, -d / 10.0) : 0.0; }();
		double pk = 0; for (double v : slots_e) pk = std::max(pk, v);
		return std::max(median(slots_e) / std::log(2.0), pk * fl) + 1e-30;
	}

	// Acquisition without a preamble (2026-12-07): find where a block starts in y[from..to) from its own sync symbols.
	// A spectrogram of the whole span is computed once, one N-sample window every g = S/16 samples (S is a multiple
	// of 16 on every rung, so symbol s of a block starting at row p is row p + 16 s), at a quarter-tone frequency
	// step; every row is normalised by its median slot energy. Each start row p is scored at every offset j by the
	// sum of the clipped cells at the sync symbols' known tones, exactly the decoder's own sync metric, and the K
	// best starts at least half a symbol apart are returned (the LDPC and the frame CRC judge which, if any, is a
	// block: Mercury's "a false sync is survivable", see gqtor_link.hpp chirp_topk). The idea of synchronising an
	// M-FSK signal on known tones spread through the transmission, without a separate preamble, is the FT8/JT65
	// family's (Joe Taylor K1JT, WSJT-X: Costas arrays inside the transmission); the implementation is our own.
	struct Cand { long start = -1; double foff = 0; double score = 0; };
	long acq_step() const { return std::max(1, S() / 16); }
	// The spectrogram acquire() scores (one per window length N: a rung and its short frame share it, so a receiver
	// trying both computes it once): row r = the N-sample window at from + r g + w0(), quarter-tone bins, each row
	// divided by its median slot energy and clipped.
	struct AcqGrid { long from = 0, ny = 0, R = 0; int N = 0, nb = 0, klo = 0, J = 0; std::vector<float> S2; };
	AcqGrid grid(const float *y, long ny, long from, double fsrch) const
	{
		AcqGrid gr;
		const int Qa = 4, nf = N * Qa, W0 = w0(), L = slots();
		const long g = acq_step();
		gr.from = from; gr.ny = ny; gr.N = N;
		if (S() % 16 != 0) return gr;
		const double df = spacing() / Qa;
		gr.J = int(std::ceil(fsrch / df));
		gr.klo = Qa * b0() - gr.J - 1; const int khi = Qa * (b0() + L) + gr.J + 1; gr.nb = khi - gr.klo;
		gr.R = std::max(0L, (ny - from - W0 - N) / g + 1);
		static const double clipv = [] { const char *e = std::getenv("GQTOR_MFSK_CLIP"); return e ? std::atof(e) : 20.0; }();
		gr.S2.assign(size_t(gr.R) * size_t(gr.nb), 0.0f);
		std::vector<cd> fb(static_cast<size_t>(nf)); std::vector<double> tmp(static_cast<size_t>(L));
		if (signum::gqtor::fastdsp_on()) {               // two rows per complex FFT (gqtor_fastdsp.hpp): same cells
			std::vector<double> pa, pb;
			const int lo = std::min(gr.klo, Qa * b0()), hi = std::max(khi, Qa * (b0() + L - 1) + 1);
			pa.assign(size_t(hi - lo), 0.0); pb.assign(size_t(hi - lo), 0.0);
			// Repeat looks from the same start re-read the same audio: a row whose N input samples are bit-identical to
			// the last grid's (same N, start, search range and bins) is copied, not recomputed (exact: same arithmetic).
			struct Prev { int N = 0, nb = 0, klo = 0; long from = 0, ny = 0; double fsrch = 0; std::vector<float> y; std::vector<float> S2; };
			thread_local std::vector<Prev> prevs;
			Prev *pv = nullptr;
			for (auto &p : prevs) if (p.N == N && p.from == from && p.fsrch == fsrch && p.nb == gr.nb && p.klo == gr.klo) pv = &p;
			std::vector<long> todo; todo.reserve(size_t(gr.R));
			for (long r = 0; r < gr.R; r++) {
				const long w = from + r * g + W0;
				if (pv && w >= 0 && w + N <= std::min(ny, pv->ny) && r < long(pv->S2.size()) / gr.nb
				    && std::memcmp(y + w, pv->y.data() + w, size_t(N) * sizeof(float)) == 0)
					std::memcpy(&gr.S2[size_t(r) * size_t(gr.nb)], &pv->S2[size_t(r) * size_t(gr.nb)], size_t(gr.nb) * sizeof(float));
				else todo.push_back(r);
			}
			for (size_t t = 0; t < todo.size(); t += 2) {
				const long r = todo[t], r2 = t + 1 < todo.size() ? todo[t + 1] : -1;
				const long wa = from + r * g + W0, wb = from + r2 * g + W0;
				const bool two = r2 >= 0;
				for (int n = 0; n < nf; n++) {
					const long ia = wa + n, ib = wb + n;
					const double xa = (n < N && ia >= 0 && ia < ny) ? double(y[ia]) : 0.0;
					const double xb = (two && n < N && ib >= 0 && ib < ny) ? double(y[ib]) : 0.0;
					fb[size_t(n)] = cd(xa, xb);
				}
				signum::gqtor::fft_two_real_pow(fb, nf, lo, hi, pa.data(), pb.data());
				for (int q = 0; q < (two ? 2 : 1); q++) {
					const double *pw = q == 0 ? pa.data() : pb.data();
					for (int l = 0; l < L; l++) tmp[size_t(l)] = pw[Qa * (b0() + l) - lo];
					const double n0 = sync_n0(tmp);
					float *row = &gr.S2[size_t(q == 0 ? r : r2) * size_t(gr.nb)];
					for (int k = gr.klo; k < khi; k++) { const double x = pw[k - lo] / n0; row[k - gr.klo] = float(x / (1.0 + x / clipv)); }
				}
			}
			if (!pv) { if (prevs.size() >= 8) prevs.erase(prevs.begin()); prevs.emplace_back(); pv = &prevs.back(); }
			pv->N = N; pv->nb = gr.nb; pv->klo = gr.klo; pv->from = from; pv->ny = ny; pv->fsrch = fsrch;
			pv->y.assign(y, y + ny); pv->S2 = gr.S2;
			return gr;
		}
		for (long r = 0; r < gr.R; r++) {
			const long w = from + r * g + W0;
			for (int n = 0; n < nf; n++) { const long i = w + n; fb[size_t(n)] = (n < N && i >= 0 && i < ny) ? cd(double(y[i]), 0) : cd(0, 0); }
			signum::cwdetail::fft(fb.data(), nf, -1);
			for (int l = 0; l < L; l++) { const int k = Qa * (b0() + l); tmp[size_t(l)] = std::norm(fb[size_t(k)]); }
			const double n0 = sync_n0(tmp);
			float *row = &gr.S2[size_t(r) * size_t(gr.nb)];
			// soft-limited, not clipped: x / (1 + x/clip) caps a crash's cells near `clip` like a hard clip, but stays
			// rising, so a strong block's timing peak is not a plateau (a hard clip made every start within a symbol
			// of a +2 dB block score the same, and the top-K picked starts hundreds of samples off: no decode)
			for (int k = gr.klo; k < khi; k++) { const double x = (k >= 0 && k < nf / 2 ? std::norm(fb[size_t(k)]) : 0.0) / n0; row[k - gr.klo] = float(x / (1.0 + x / clipv)); }
		}
		return gr;
	}
	std::vector<Cand> acquire(int ncoded, const float *y, long ny, long from, long to, double fsrch, int K) const
	{
		(void)to;
		return acquire(ncoded, grid(y, ny, from, fsrch), K);
	}
	std::vector<Cand> acquire(int ncoded, const AcqGrid &gr, int K) const
	{
		std::vector<Cand> out;
		if (gr.N != N || gr.R <= 0) return out;
		const int Qa = 4, Sl = S();
		const long g = acq_step();
		const double df = spacing() / Qa;
		const int nd = nsym_data(ncoded), total = nd + nsync, J = gr.J, nb = gr.nb;
		const std::vector<char> sm = sync_map(total);
		std::vector<int> spos; for (int s = 0; s < total; s++) if (sm[size_t(s)]) spos.push_back(s);
		const long blen = long(total) * Sl;
		const long P = std::min(gr.R - 16L * spos.back(), (gr.ny - blen - gr.from) / g + 1);   // candidate start rows
		if (P <= 0) return out;
		std::vector<int> kt(spos.size());
		for (size_t i = 0; i < spos.size(); i++) kt[i] = Qa * (b0() + hop(spos[i]) + sync_tone(int(i))) - gr.klo;
		std::vector<double> best(size_t(P), 0.0); std::vector<int> bj(size_t(P), 0);
		std::vector<double> sc(size_t(2 * J + 1));
		for (long p = 0; p < P; p++) {
			std::fill(sc.begin(), sc.end(), 0.0);
			for (size_t i = 0; i < spos.size(); i++) {
				const float *row = &gr.S2[size_t(p + 16L * spos[i]) * size_t(nb)];
				for (int j = -J; j <= J; j++) sc[size_t(j + J)] += row[kt[i] + j];
			}
			for (int j = -J; j <= J; j++) if (sc[size_t(j + J)] > best[size_t(p)]) { best[size_t(p)] = sc[size_t(j + J)]; bj[size_t(p)] = j; }
		}
		std::vector<long> order(static_cast<size_t>(P)); for (long p = 0; p < P; p++) order[size_t(p)] = p;
		std::sort(order.begin(), order.end(), [&](long a, long b) { return best[size_t(a)] > best[size_t(b)]; });
		for (long p : order) {
			if (int(out.size()) >= K) break;
			bool near = false; for (const auto &c : out) if (std::labs(c.start - (gr.from + p * g)) < Sl / 2) near = true;
			if (near) continue;
			Cand c; c.start = gr.from + p * g; c.foff = bj[size_t(p)] * df; c.score = best[size_t(p)] / double(spos.size());
			out.push_back(c);
		}
		return out;
	}

	// Decode one block whose nominal start is `start` in y[0..ny), searching +-tsearch samples and +-fsrch Hz around
	// f_center (pass the link's known offset with a small fsrch for later blocks of a burst). chase: soft bits of
	// earlier failed copies, tried one at a time added to this one's when it fails alone.
	Out decode(const Ldpc &code, const float *y, long ny, long start, long tsearch = 0, double f_center = 0.0, double fsrch = -1,
	           const std::vector<const std::vector<double> *> *chase = nullptr, bool want_llr = false) const
	{
		Out o;
		if (fsrch < 0) fsrch = fmax;
		const int ncoded = code.n, b = bps(), nd = nsym_data(ncoded), total = nd + nsync, Sl = S(), W0 = w0();
		const double df = spacing() / double(Q);
		const std::vector<char> sm = sync_map(total);
		std::vector<int> spos;                                  // sync symbol indices
		for (int s = 0; s < total; s++) if (sm[size_t(s)]) spos.push_back(s);
		// ---- sync search: timing x frequency, on the sync symbols' spectra ----
		const int jc = int(std::lround(f_center / df)), J = int(std::ceil(fsrch / df));
		const int klo = Q * b0() + jc - J - 2, khi = Q * (b0() + slots()) + jc + J + 2;
		const long tstep = std::max<long>(2, (G - glide()) / 4);
		static const double clipv = [] { const char *e = std::getenv("GQTOR_MFSK_CLIP"); return e ? std::atof(e) : 20.0; }();
		std::vector<double> P, tmp; std::vector<cd> fb;
		double best = -1; long bt = 0; int bj = 0;
		// (Clock drift needs no search: 50 ppm moves a 10 s block's last symbol under 5 samples against its first.)
		auto at = [&](int s) { return long(s) * Sl; };
		auto score_at = [&](long t, std::vector<double> &sc) {   // sc[j + J] for j in [-J, J]
			sc.assign(size_t(2 * J + 1), 0.0);
			for (size_t i = 0; i < spos.size(); i++) {
				const int s = spos[i];
				spectrum(y, ny, start + t + at(s) + W0, klo, khi, P, fb);
				tmp.clear();
				for (int l = 0; l < slots(); l++) { const int k = Q * (b0() + l) + jc - klo; if (k >= 0 && k < int(P.size())) tmp.push_back(P[size_t(k)]); }
				const double n0 = sync_n0(tmp);
				const int kt = Q * (b0() + hop(s) + sync_tone(int(i))) + jc - klo;
				for (int j = -J; j <= J; j++) {
					const int k = kt + j;
					const double r = (k >= 0 && k < int(P.size())) ? P[size_t(k)] / n0 : 0.0;
					sc[size_t(j + J)] += r / (1.0 + r / clipv);   // soft limit (see grid()): a hard clip made the search a plateau on a strong block
				}
			}
		};
		std::vector<double> sc;
		for (long t = -tsearch; t <= tsearch; t += tstep) {
			score_at(t, sc);
			for (int j = -J; j <= J; j++) if (sc[size_t(j + J)] > best) { best = sc[size_t(j + J)]; bt = t; bj = j; }
			if (tsearch == 0) break;
		}
		// refine timing at a finer step around the best
		if (tsearch > 0) {
			for (long t = bt - tstep + 2; t <= bt + tstep - 2; t += 2) {
				if (t == bt) continue;
				score_at(t, sc);
				const double v = sc[size_t(bj + J)];
				for (int j = std::max(-J, bj - 1); j <= std::min(J, bj + 1); j++) if (sc[size_t(j + J)] > best) { best = sc[size_t(j + J)]; bt = t; bj = j; }
				(void)v;
			}
		}
		// fractional frequency: a parabola through the best fine bin and its neighbours
		score_at(bt, sc);
		double frac = 0;
		if (bj > -J && bj < J) {
			const double a = sc[size_t(bj - 1 + J)], c0 = sc[size_t(bj + J)], d = sc[size_t(bj + 1 + J)];
			const double den = a - 2 * c0 + d;
			if (den < 0) frac = std::max(-0.5, std::min(0.5, 0.5 * (a - d) / den));
		}
		o.foff = (double(jc + bj) + frac) * df;
		o.start = start + bt;
		o.sync = best / double(std::max<size_t>(1, spos.size()));
		// ---- every symbol's energy at all band slots, at the found offset (direct DFT) ----
		const int L = slots();
		std::vector<std::vector<cd>> tw(size_t(L), std::vector<cd>(static_cast<size_t>(N)));
		for (int l = 0; l < L; l++) {
			const double f = double(b0() + l) * spacing() + o.foff;
			const cd st = std::polar(1.0, -2.0 * M_PI * f / kFs);
			cd w(1, 0);
			for (int n = 0; n < N; n++) { tw[size_t(l)][size_t(n)] = w; w *= st; if ((n & 63) == 63) w /= std::abs(w); }
		}
		std::vector<std::vector<double>> E(size_t(total), std::vector<double>(size_t(L), 0.0));
		std::vector<double> n0s(size_t(total), 1e-30);
		for (int s = 0; s < total; s++) {
			const long w = o.start + at(s) + W0;
			for (int l = 0; l < L; l++) {
				cd acc(0, 0); const cd *t = tw[size_t(l)].data();
				for (int n = 0; n < N; n++) { const long i = w + n; if (i >= 0 && i < ny) acc += double(y[i]) * t[n]; }
				E[size_t(s)][size_t(l)] = std::norm(acc);
			}
			n0s[size_t(s)] = median(E[size_t(s)]) / std::log(2.0) + 1e-30;
		}
		// per-slot noise (a narrowband interferer sits in one slot for the whole block): each slot's median over the
		// block, relative to the block's median; a slot well above the rest has its noise raised. GQTOR_MFSK_SLOTN=0: off.
		static const bool slotn = [] { const char *e = std::getenv("GQTOR_MFSK_SLOTN"); return !e || std::atoi(e) != 0; }();
		std::vector<double> sf(size_t(L), 1.0);
		if (slotn && total >= 16) {
			std::vector<double> med(static_cast<size_t>(L));
			for (int l = 0; l < L; l++) { std::vector<double> v(static_cast<size_t>(total)); for (int s = 0; s < total; s++) v[size_t(s)] = E[size_t(s)][size_t(l)] / n0s[size_t(s)]; med[size_t(l)] = median(v); }
			const double mm = median(med) + 1e-30;
			for (int l = 0; l < L; l++) sf[size_t(l)] = std::max(1.0, med[size_t(l)] / mm / 1.5);
		}
		// signal energy from the sync symbols (known tones)
		double es = 0;
		{
			double acc = 0; int c = 0;
			for (size_t i = 0; i < spos.size(); i++) {
				const int s = spos[i], l = hop(s) + sync_tone(int(i));
				if (l < L) { acc += E[size_t(s)][size_t(l)] / n0s[size_t(s)] - 1.0; c++; }
			}
			es = c ? acc / c : 0;                               // Es/N0, linear, per symbol
		}
		static const int metric = [] { const char *e = std::getenv("GQTOR_MFSK_METRIC"); return e ? std::atoi(e) : 0; }();   // 0 log-I0, 1 square-law (Rayleigh)
		const double esn = std::max(es, 0.5);
		o.esn0_db = 10.0 * std::log10(std::max(es, 1e-3));
		// ---- soft bits ----
		std::vector<double> lpos(size_t(nd * b), 0.0), ll(static_cast<size_t>(M));
		{
			int d = 0;
			for (int s = 0; s < total; s++) {
				if (sm[size_t(s)]) continue;
				const int h = hop(s);
				for (int m = 0; m < M; m++) {
					const int l = h + m;
					const double nn = n0s[size_t(s)] * (l < L ? sf[size_t(l)] : 1.0);
					const double e = l < L ? E[size_t(s)][size_t(l)] / nn : 0.0;   // in units of N0
					ll[size_t(m)] = metric == 1 ? e * esn / (esn + 1.0) : log_i0(2.0 * std::sqrt(esn * e));
				}
				for (int j = 0; j < b; j++) {
					const int bit = b - 1 - j;                 // MSB first
					double m0 = -1e300, m1 = -1e300;
					for (int m = 0; m < M; m++) { double &t = ((m >> bit) & 1) ? m1 : m0; t = std::max(t, ll[size_t(m)]); }
					double s0 = 0, s1 = 0;
					for (int m = 0; m < M; m++) { if ((m >> bit) & 1) s1 += std::exp(ll[size_t(m)] - m1); else s0 += std::exp(ll[size_t(m)] - m0); }
					lpos[size_t(d * b + j)] = (m0 + std::log(s0)) - (m1 + std::log(s1));
				}
				d++;
			}
		}
		const std::vector<int> pm = perm(ncoded);
		std::vector<double> llr(static_cast<size_t>(ncoded));
		// limited to +-25: on a strong clean block the median slot energy (the noise estimate) is only leakage, the
		// soft bits run to 1e5 and the min-sum decoder failed every block above ~+5 dB (measured: 0/50 at +10 and +20)
		for (int i = 0; i < ncoded; i++) llr[size_t(i)] = std::max(-25.0, std::min(25.0, lpos[size_t(pm[size_t(i)])]));
		auto r = code.decode(llr, 50);
		if (!r.ok && chase)
			for (size_t ci = 0; ci < chase->size(); ci++) {
				const std::vector<double> *pr = (*chase)[ci];
				if (!pr || pr->size() != llr.size()) continue;
				std::vector<double> lc(llr);
				for (size_t i = 0; i < lc.size(); i++) lc[i] += (*pr)[i];
				auto rc = code.decode(lc, 50);
				if (rc.ok) { r = rc; o.chase = int(ci); break; }
			}
		o.ok = r.ok; o.iters = r.iters;
		o.info = code.extract_info(r.hard);
		if (want_llr) o.llr = std::move(llr);
		if (r.ok) {                                             // decision-directed Es/N0 from the decoded tones
			const std::vector<int> t = tones(r.hard);
			double acc = 0; int c = 0;
			for (int s = 0; s < total; s++) { const int l = hop(s) + t[size_t(s)]; if (l < L) { acc += E[size_t(s)][size_t(l)] / n0s[size_t(s)] - 1.0; c++; } }
			const double v = c ? acc / c : 0;
			o.esn0_db = 10.0 * std::log10(std::max(v, 1e-3));
		}
		o.snr2500_db = o.esn0_db - 10.0 * std::log10(2500.0 * double(N) / kFs);
		return o;
	}
};

}  // namespace gqtor
