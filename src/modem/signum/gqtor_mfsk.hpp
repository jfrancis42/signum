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
#include "knobs.hpp"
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
#include "gqtor_nb16.hpp"
#include <map>
#include <mutex>

namespace gqtor {

struct Mfsk {
	static constexpr double kFs = 9600.0, kLo = 500.0, kHi = 2600.0;
	int N = 256;          // detection window (power of 2): tone spacing kFs / N
	int G = 64;           // guard ahead of each window (multipath, timing): symbol = N + G samples
	int M = 16;           // tones per symbol (power of 2): log2(M) coded bits per symbol
	int nsync = 16;       // known (sync) symbols per block, spread evenly
	int Q = 8;            // receiver: frequency search step = spacing / Q
	double fmax = 150.0;  // receiver: offset search half-range, Hz
	// The band (2026-12-20, the narrow sounding waveform, sounding.hpp): the slots run from lo to hi. With `hopping`
	// (every GQTor rung) each symbol's tone group starts at a pseudo-random slot of the band; without it the group
	// sits fixed in the middle of the band (hop(s) = (slots - M) / 2), and the slots either side of it are only the
	// receiver's noise reference. Defaults: the GQTor floor's 500-2600 Hz, hopping (unchanged).
	double lo = kLo, hi = kHi;
	bool hopping = true;
	// force_nb: this frame always carries the GF(16) code (never the binary one or GF(256), whatever GQTOR_MFSK_NB /
	// GQTOR_MFSK_Q say): the sounding frame, whose format is fixed and publicly documented.
	bool force_nb = false;

	using cd = std::complex<double>;

	double spacing() const { return kFs / double(N); }
	int bps() const { int b = 0; for (int t = M; t > 1; t >>= 1) b++; return b; }
	int S() const { return N + G; }
	int glide() const { return std::max(2, G / 4); }                     // the frequency glide at a symbol's start
	int w0() const { return (G + glide()) / 2; }                          // the window's start inside the symbol
	int b0() const { return int(std::ceil(lo / spacing() - 1e-9)); }     // first slot (bin index)
	int slots() const { return int(std::floor(hi / spacing() + 1e-9)) - b0() + 1; }
	int hop_range() const { return std::max(1, slots() - M + 1); }
	int nsym_data(int ncoded) const { return (ncoded + bps() - 1) / bps(); }
	int nsym(int ncoded) const { return nsym_data(ncoded) + nsync; }
	int block_len(int ncoded) const { return nsym(ncoded) * S(); }

	static uint32_t mix(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
	int hop(int s) const { return hopping ? int(mix(uint32_t(s) * 2654435761U + 12345U) % uint32_t(hop_range())) : std::max(0, (slots() - M) / 2); }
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

	// ---- the nonbinary code (2026-12-13, GQTOR_MFSK_NB, both ends) ----
	// The binary LDPC under BICM throws away the joint structure of a 16-ary symbol (BICM capacity of noncoherent
	// 16-FSK at 1 bit/symbol needs Es/N0 4.2 dB, the symbol-level (CM) capacity 2.6: 1.6 dB; BICM-ID recovers part).
	// A code over GF(16) whose symbols ARE the tones decodes from the tone likelihoods directly (gqtor_nb16.hpp). The
	// frame keeps the binary code's geometry (code.n / 4 data symbols, code.k info bits = k / 4 GF(16) symbols), so
	// the block length, the sync and every link timer are unchanged; only the mapping of info to tones differs.
	// It replaces the binary code on every M-FSK frame (data, ack, call) and makes BICM-ID unnecessary. AN ON-AIR CHANGE:
	// both ends must agree (a 2.2.0 peer cannot decode it). Measured on MF1 (floor-2026-12-13.md), true start, 200 blocks:
	// -20 / -20.5 / -21 dB 38 / 8 / 0 -> 199 / 160 / 79 (the binary code with BICM-ID against this); the whole receiver,
	// 100 blocks: -20 / -20.5 / -21 10 / 0 / 0 -> 91 / 65 / 21, and with the long window (wx_frac) 98 / 94 / 72.
	// On by default; GQTOR_MFSK_NB=0 (both ends): the binary code (2.2.0's waveform).
	static bool nb_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_NB"); return !e || std::atoi(e) != 0; }(); return v; }
	bool nb_use() const { return force_nb || nb_on(); }
	bool nb_ok(const Ldpc &code) const { return M == 16 && code.n % 4 == 0 && code.k % 4 == 0 && code.k > 0; }
	// the GF(16) code for a frame of nbits coded / kbits info bits: PEG graph, fixed coefficients, built once, shared.
	// Variables of degree 2 except one in 6 of degree 4 (GQTOR_MFSK_NBHI = that degree, GQTOR_MFSK_NBFR = their
	// per-mille: test hooks, both ends). MF1 at the true start, 200 blocks a point (floor-2026-12-13.md): all degree 2
	// decoded 87 of 200 at -20.5 with 6 undetected wrong codewords in 1000 blocks; one in 6 of degree 4 160 of 200 and
	// none wrong; all degree 3 only 17 of 200 (the binary code: 8 of 200).
	static const nb::Code &nb_code(int nbits, int kbits)
	{
		static std::mutex mu; static std::map<std::pair<int, int>, nb::Code> cache;
		std::lock_guard<std::mutex> lk(mu);
		auto it = cache.find({nbits, kbits});
		if (it != cache.end()) return it->second;
		static const int dh = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_NBHI"); return e ? std::max(3, std::atoi(e)) : 4; }();
		static const int fr = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_NBFR"); return e ? std::max(0, std::min(1000, std::atoi(e))) : 167; }();
		const int ns = nbits / 4, nh = (ns * fr + 500) / 1000;
		DegSpec sp; if (ns - nh > 0) sp.push_back({2, ns - nh}); if (nh > 0) sp.push_back({dh, nh});
		nb::Code c; c.build(ns, ns - kbits / 4, sp, 7);
		return cache.emplace(std::make_pair(nbits, kbits), std::move(c)).first->second;
	}
	// code symbol of each data symbol: a fixed shuffle (the graph's neighbours spread through the block in time)
	static const std::vector<int> &nb_perm(int ns)
	{
		static std::mutex mu; static std::map<int, std::vector<int>> cache;
		std::lock_guard<std::mutex> lk(mu);
		auto it = cache.find(ns);
		if (it != cache.end()) return it->second;
		std::vector<int> p(static_cast<size_t>(ns)); std::iota(p.begin(), p.end(), 0);
		std::mt19937 r(0x5ea2u); for (int i = ns - 1; i > 0; i--) std::swap(p[size_t(i)], p[size_t(r() % uint32_t(i + 1))]);
		return cache.emplace(ns, std::move(p)).first->second;
	}
	// ---- GF(256) over tone pairs (2026-12-13, GQTOR_MFSK_Q=256, both ends; default 16) ----
	// One code symbol = TWO 16-FSK tones (its high and low nibble, sent on two data symbols the fixed shuffle nb_perm
	// spreads through the block). The waveform, sync, acquisition and block length are unchanged: only the code
	// differs. The likelihood of a GF(256) symbol is the sum of its two tones' metrics (independent tones: exact), so
	// nothing is lost to the pairing, and a code over a larger field is a better SHORT code. Info bits that do not fill
	// the last info symbol (MF1: 180 = 22.5 bytes) are sent as 0 and the decoder knows it. Frames with an odd number
	// of data tones (MF2's 135) keep GF(16). Variable degrees: GQTOR_MFSK_Q8HI / GQTOR_MFSK_Q8FR (test hooks as
	// NBHI / NBFR; default all degree 2, the best measured). Ideas: nonbinary LDPC over large fields at short lengths
	// (Davey and MacKay 1998; Poulliat, Fossorier and Declercq 2008); implementation our own.
	// Measured (MF1 at the true start, 200 blocks a point, seed 21; floor3-2026-12-13.md): -21 / -21.5 / -22 dB
	// GF(16) 178 / 103 / 28, GF(256) all degree 2 188 / 126 / 33 with 2 undetected wrong codewords in 600 (GF(16): 0);
	// with 1 in 6 variables of degree 4 170 / 77 / 13, 1 in 10 of degree 3 178 / 109 / 29. About +0.1 dB for an on-air
	// change, a dearer check node and a weaker distance: NOT adopted, off (test hook; coefficient optimisation of the
	// degree-2 graph, untried, is what could make it worth it).
	static int nb_q() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_Q"); return e && std::atoi(e) == 256 ? 256 : 16; }(); return v; }
	bool nb8_ok(const Ldpc &code) const { return nb_ok(code) && (code.n / 4) % 2 == 0; }
	bool use256(const Ldpc &code) const { return !force_nb && nb_q() == 256 && nb8_ok(code); }
	static const nb::Code256 &nb_code8(int nbits, int kbits)
	{
		static std::mutex mu; static std::map<std::pair<int, int>, nb::Code256> cache;
		std::lock_guard<std::mutex> lk(mu);
		auto it = cache.find({nbits, kbits});
		if (it != cache.end()) return it->second;
		static const int dh = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_Q8HI"); return e ? std::max(3, std::atoi(e)) : 4; }();
		static const int fr = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_Q8FR"); return e ? std::max(0, std::min(1000, std::atoi(e))) : 0; }();
		const int ns = nbits / 8, ks = (kbits + 7) / 8, nh = (ns * fr + 500) / 1000;
		DegSpec sp; if (ns - nh > 0) sp.push_back({2, ns - nh}); if (nh > 0) sp.push_back({dh, nh});
		nb::Code256 c; c.build(ns, ns - ks, sp, 7);
		return cache.emplace(std::make_pair(nbits, kbits), std::move(c)).first->second;
	}
	// info bits (code.k) -> the binary "codeword" whose tones() are the GF(16) codeword's tones (so every user of
	// tones(cw), the decision-directed S/N and the memory's forget, works unchanged)
	std::vector<uint8_t> nb_encode_bits(const Ldpc &code, const std::vector<uint8_t> &info) const
	{
		if (use256(code)) {
			const nb::Code256 &c = nb_code8(code.n, code.k);
			std::vector<int> sy(size_t(c.k), 0);
			for (int i = 0; i < c.k; i++) for (int j = 0; j < 8; j++) if (8 * i + j < code.k && size_t(8 * i + j) < info.size() && (info[size_t(8 * i + j)] & 1)) sy[size_t(i)] |= 1 << j;
			return nb_bits_of(code.n, c.encode(sy), 8);
		}
		const nb::Code &c = nb_code(code.n, code.k);
		std::vector<int> sy(size_t(c.k), 0);
		for (int i = 0; i < c.k; i++) for (int j = 0; j < 4; j++) if (size_t(4 * i + j) < info.size() && (info[size_t(4 * i + j)] & 1)) sy[size_t(i)] |= 1 << j;
		return nb_bits_of(code.n, c.encode(sy));
	}
	// tone of data symbol d: GF(16) code symbol pi[d]; GF(256) (qb = 8): nibble pi[d] of the code symbols (high first)
	static int nb_tone(const std::vector<int> &x, int j, int qb) { if (qb == 4) return x[size_t(j)]; const int v = x[size_t(j >> 1)]; return (j & 1) ? (v & 15) : (v >> 4); }
	std::vector<uint8_t> nb_bits_of(int nbits, const std::vector<int> &x, int qb = 4) const
	{
		const int ns = nbits / 4; const std::vector<int> &pi = nb_perm(ns); const std::vector<int> pm = perm(nbits);
		std::vector<uint8_t> pos(static_cast<size_t>(nbits), 0), cw(static_cast<size_t>(nbits), 0);
		for (int d = 0; d < ns; d++) { const int v = nb_tone(x, pi[size_t(d)], qb); for (int j = 0; j < 4; j++) pos[size_t(d * 4 + j)] = uint8_t((v >> (3 - j)) & 1); }
		for (int i = 0; i < nbits; i++) cw[size_t(i)] = pos[size_t(pm[size_t(i)])];
		return cw;
	}
	// tone metrics (nd x 16) -> GF(16) BP; on success the binary-form codeword and the info bits
	static int lean_nbit() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_LEAN_NBIT"); return e ? std::max(1, std::atoi(e)) : 40; }(); return v; }
	static int nb_iters() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_NBIT"); return e ? std::max(1, std::atoi(e)) : 100; }(); return v; }
	bool nb_decode(const Ldpc &code, const std::vector<double> &tm, std::vector<uint8_t> &cwb, std::vector<uint8_t> &info, int &iters) const
	{
		if (use256(code)) return nb_decode8(code, tm, cwb, info, iters);
		const nb::Code &c = nb_code(code.n, code.k);
		const int ns = code.n / 4; const std::vector<int> &pi = nb_perm(ns);
		if (tm.size() < size_t(ns) * 16) return false;
		std::vector<double> lp(size_t(ns) * 16);
		// each symbol's log-likelihoods relative to its best tone, limited to -25 (as the binary path limits its LLRs to
		// +-25): on a noiseless channel the noise estimate is leakage and the spread ran to 1e5 nats; with no limit MF5
		// and the MF5 call failed 1 block in 15 at digital silence (tests/gqtor_mfsk_silence_test). Near the floor the
		// spread is a few nats, so the limit changes nothing there.
		for (int d = 0; d < ns; d++) {
			double mx = -1e300; for (int a = 0; a < 16; a++) mx = std::max(mx, tm[size_t(d) * 16 + size_t(a)]);
			for (int a = 0; a < 16; a++) lp[size_t(pi[size_t(d)]) * 16 + size_t(a)] = std::max(-25.0, tm[size_t(d) * 16 + size_t(a)] - mx);
		}
		std::vector<int> x; iters = 0;
		// CPU-lean (lean_now(), ldpc.hpp: the host's CPU health not OK, a slow computer): at most GQTOR_LEAN_NBIT
		// iterations. Successful decodes of this code converge within 6 iterations a block above the threshold, and
		// 97-98 % of those near it within 40 (2026-12-23); the failed ones (most decodes: candidate starts that hold
		// noise) ran all 100, so the cap halves the decoder's CPU on a busy computer for a small loss at the threshold.
		const int nit = lean_now() ? std::min(nb_iters(), lean_nbit()) : nb_iters();
		if (!c.decode(lp, x, nit, &iters)) { if (nit < nb_iters()) cpu_lean_skips()++; iters = nit; return false; }
		info.assign(size_t(code.k), 0);
		for (size_t f = 0; f < c.info_pos.size() && int(f) < c.k; f++) for (int j = 0; j < 4; j++) info[f * 4 + size_t(j)] = uint8_t((x[size_t(c.info_pos[f])] >> j) & 1);
		cwb = nb_bits_of(code.n, x);
		return true;
	}

	bool nb_decode8(const Ldpc &code, const std::vector<double> &tm, std::vector<uint8_t> &cwb, std::vector<uint8_t> &info, int &iters) const
	{
		const nb::Code256 &c = nb_code8(code.n, code.k);
		const int ns = code.n / 4; const std::vector<int> &pi = nb_perm(ns);
		if (tm.size() < size_t(ns) * 16) return false;
		std::vector<double> lp(size_t(c.n) * 256, 0.0);
		double rel[16];
		for (int d = 0; d < ns; d++) {
			double mx = -1e300; for (int a = 0; a < 16; a++) mx = std::max(mx, tm[size_t(d) * 16 + size_t(a)]);
			for (int a = 0; a < 16; a++) rel[a] = std::max(-25.0, tm[size_t(d) * 16 + size_t(a)] - mx);   // as nb_decode
			const int j = pi[size_t(d)]; double *o = &lp[size_t(j >> 1) * 256];
			if (j & 1) for (int a = 0; a < 256; a++) o[a] += rel[a & 15];
			else for (int a = 0; a < 256; a++) o[a] += rel[a >> 4];
		}
		// info bits past code.k are 0: a partly filled last info symbol takes only the values with them clear
		for (int f = 0; f < c.k && f < int(c.info_pos.size()); f++) {
			const int nv = std::max(0, std::min(8, code.k - 8 * f));
			if (nv >= 8) continue;
			for (int a = 0; a < 256; a++) if (a >> nv) lp[size_t(c.info_pos[size_t(f)]) * 256 + size_t(a)] = -200.0;
		}
		std::vector<int> x; iters = 0;
		// CPU-lean (lean_now(), ldpc.hpp: the host's CPU health not OK, a slow computer): at most GQTOR_LEAN_NBIT
		// iterations. Successful decodes of this code converge within 6 iterations a block above the threshold, and
		// 97-98 % of those near it within 40 (2026-12-23); the failed ones (most decodes: candidate starts that hold
		// noise) ran all 100, so the cap halves the decoder's CPU on a busy computer for a small loss at the threshold.
		const int nit = lean_now() ? std::min(nb_iters(), lean_nbit()) : nb_iters();
		if (!c.decode(lp, x, nit, &iters)) { if (nit < nb_iters()) cpu_lean_skips()++; iters = nit; return false; }
		info.assign(size_t(code.k), 0);
		for (size_t f = 0; f < c.info_pos.size() && int(f) < c.k; f++) for (int j = 0; j < 8; j++) if (int(f) * 8 + j < code.k) info[f * 8 + size_t(j)] = uint8_t((x[size_t(c.info_pos[f])] >> j) & 1);
		cwb = nb_bits_of(code.n, x, 8);
		return true;
	}

	// encode one codeword (info: code.k bits) -> the block's waveform, unit amplitude, continuous phase. phase0:
	// the starting phase (radians) so consecutive blocks join without a step; updated to the end phase.
	std::vector<float> encode(const Ldpc &code, const std::vector<uint8_t> &info, double *phase0 = nullptr, double *fprev = nullptr) const
	{
		std::vector<uint8_t> in(info); in.resize(size_t(code.k), 0);
		const std::vector<uint8_t> cw = nb_use() && nb_ok(code) ? nb_encode_bits(code, in) : code.encode(in);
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
		std::vector<float> tx;   // with the LLRs: the data symbols' tone energies, nd x M, in units of N0 (memory ARQ at the
		double esn = 0;          // tone level, ChaseMemory) and the Es/N0 the metric used (linear, floored at 0.5)
		std::vector<uint8_t> cw; // with the LLRs, when decoded: the codeword (to clear the memory of this block's copies)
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
		static const double fl = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_SYNCDR"); const double d = e ? std::atof(e) : 70.0; return d > 0 ? std::pow(10.0, -d / 10.0) : 0.0; }();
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
	// Rows kept across looks by where they lie in the receive STREAM (2026-12-13; the idle call listener, GQTOR_SCAN_GRID; the caller sets
	// abs_base(), the stream index of y[0], for the grid it asks for, and aligns `from` to the stream's row grid).
	// At the M-FSK floor a look comes every quarter block and its window holds the whole block before it, and a look
	// at the OFDM rungs keeps a floor ack's worth of audio for the next (find_decode_burst_auto): the same audio's rows
	// were computed look after look, the exact-match reuse above never hit because the window start moved, and the
	// spectrogram was most of the decode time (GQTOR_PROF, simulator, heavy static 25 dB). The audio a row reads is
	// not bit-identical across looks (the line canceller fits each window as a whole), so a row is reused when its N
	// input samples match the earlier look's within GQTOR_GRID_TOL (relative energy of the difference, default 1e-3,
	// -30 dB): the row is then the spectrogram of practically the same audio.
	// Measured (2026-12-13, 176 windows of a noisy urban 25 dB link replayed, GQTOR_OFDM_FIRST on): the same decision on
	// every window, 61 % of rows reused, decode time -5 % only (the spectrogram is no longer the main cost). Off.
	static constexpr long kNoAbs = std::numeric_limits<long>::min();
	static long &abs_base() { static thread_local long v = kNoAbs; return v; }
	static double &grid_reuse_stat() { static thread_local double v = 0; return v; }
	struct GridPrev { int N = 0, nb = 0, klo = 0; long from = 0, ny = 0; double fsrch = 0; std::vector<float> y; std::vector<float> S2; long ab = kNoAbs; };
	// The rows kept are the decoding thread's own, unless the caller hands grid() a cache of its own for the scope (the
	// idle call listener, GQTOR_SCAN_GRID: its looks follow one another but run on whichever pool thread is free).
	static std::vector<GridPrev> *&prev_cache() { static thread_local std::vector<GridPrev> *p = nullptr; return p; }
	bool reuse_row(const std::vector<GridPrev> &prevs, long ab, long w, const float *y, const AcqGrid &gr, double fsrch, long g, int W0, float *out) const
	{
		static const double tol = [] { const char *e = SIGNUM_KNOB("GQTOR_GRID_TOL"); return e ? std::atof(e) : 1e-3; }();
		const long wa = ab + w;                                    // the row's window in the stream
		for (auto it = prevs.rbegin(); it != prevs.rend(); ++it) {
			const GridPrev &p = *it;
			if (p.ab == kNoAbs || p.N != N || p.nb != gr.nb || p.klo != gr.klo || p.fsrch != fsrch) continue;
			const long d = wa - (p.ab + p.from + W0);              // row offset in p's grid
			if (d < 0 || d % g != 0) continue;
			const long rp = d / g, pw = wa - p.ab;
			if (rp >= long(p.S2.size()) / p.nb || pw < 0 || pw + N > p.ny) continue;
			double e = 0, de = 0;
			for (int n = 0; n < N; n++) { const double a = y[w + n], b = p.y[size_t(pw + n)]; e += a * a; de += (a - b) * (a - b); }
			if (de > tol * e) continue;
			std::memcpy(out, &p.S2[size_t(rp) * size_t(p.nb)], size_t(p.nb) * sizeof(float));
			return true;
		}
		return false;
	}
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
		static const double clipv = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_CLIP"); return e ? std::atof(e) : 20.0; }();
		gr.S2.assign(size_t(gr.R) * size_t(gr.nb), 0.0f);
		std::vector<cd> fb(static_cast<size_t>(nf)); std::vector<double> tmp(static_cast<size_t>(L));
		if (signum::gqtor::fastdsp_on()) {               // two rows per complex FFT (gqtor_fastdsp.hpp): same cells
			std::vector<double> pa, pb;
			const int lo = std::min(gr.klo, Qa * b0()), hi = std::max(khi, Qa * (b0() + L - 1) + 1);
			pa.assign(size_t(hi - lo), 0.0); pb.assign(size_t(hi - lo), 0.0);
			// Repeat looks from the same start re-read the same audio: a row whose N input samples are bit-identical to
			// the last grid's (same N, start, search range and bins) is copied, not recomputed (exact: same arithmetic).
			using Prev = GridPrev;
			thread_local std::vector<Prev> prevs_tl;
			std::vector<Prev> &prevs = prev_cache() ? *prev_cache() : prevs_tl;
			Prev *pv = nullptr;
			const long ab = abs_base();
			if (ab == kNoAbs) for (auto &p : prevs) if (p.ab == kNoAbs && p.N == N && p.from == from && p.fsrch == fsrch && p.nb == gr.nb && p.klo == gr.klo) pv = &p;
			const bool pad4 = signum::gqtor::fft_pad_on() && nf >= 4;
			std::vector<cd> x4(pad4 ? size_t(N) : 0);
			std::vector<long> todo; todo.reserve(size_t(gr.R));
			for (long r = 0; r < gr.R; r++) {
				const long w = from + r * g + W0;
				if (pv && w >= 0 && w + N <= std::min(ny, pv->ny) && r < long(pv->S2.size()) / gr.nb
				    && std::memcmp(y + w, pv->y.data() + w, size_t(N) * sizeof(float)) == 0)
					std::memcpy(&gr.S2[size_t(r) * size_t(gr.nb)], &pv->S2[size_t(r) * size_t(gr.nb)], size_t(gr.nb) * sizeof(float));
				else if (ab != kNoAbs && w >= 0 && w + N <= ny && reuse_row(prevs, ab, w, y, gr, fsrch, g, W0, &gr.S2[size_t(r) * size_t(gr.nb)])) {}
				else todo.push_back(r);
			}
			if (ab != kNoAbs) { static thread_local long hit = 0, all = 0; hit += gr.R - long(todo.size()); all += gr.R; grid_reuse_stat() = all ? double(hit) / double(all) : 0.0; }
			for (size_t t = 0; t < todo.size(); t += 2) {
				const long r = todo[t], r2 = t + 1 < todo.size() ? todo[t + 1] : -1;
				const long wa = from + r * g + W0, wb = from + r2 * g + W0;
				const bool two = r2 >= 0;
				if (pad4) {                             // GQTOR_FFT_PAD: the N points only (the rest are zero)
					for (int n = 0; n < N; n++) {
						const long ia = wa + n, ib = wb + n;
						x4[size_t(n)] = cd(ia >= 0 && ia < ny ? double(y[ia]) : 0.0, two && ib >= 0 && ib < ny ? double(y[ib]) : 0.0);
					}
					signum::gqtor::fft_two_real_pow(fb, nf, lo, hi, pa.data(), pb.data(), x4.data());
				} else {
				for (int n = 0; n < nf; n++) {
					const long ia = wa + n, ib = wb + n;
					const double xa = (n < N && ia >= 0 && ia < ny) ? double(y[ia]) : 0.0;
					const double xb = (two && n < N && ib >= 0 && ib < ny) ? double(y[ib]) : 0.0;
					fb[size_t(n)] = cd(xa, xb);
				}
				signum::gqtor::fft_two_real_pow(fb, nf, lo, hi, pa.data(), pb.data());
				}
				for (int q = 0; q < (two ? 2 : 1); q++) {
					const double *pw = q == 0 ? pa.data() : pb.data();
					for (int l = 0; l < L; l++) tmp[size_t(l)] = pw[Qa * (b0() + l) - lo];
					const double n0 = sync_n0(tmp);
					float *row = &gr.S2[size_t(q == 0 ? r : r2) * size_t(gr.nb)];
					for (int k = gr.klo; k < khi; k++) { const double x = pw[k - lo] / n0; row[k - gr.klo] = float(x / (1.0 + x / clipv)); }
				}
			}
			if (!pv) { if (prevs.size() >= (prev_cache() ? 12u : 8u)) prevs.erase(prevs.begin()); prevs.emplace_back(); pv = &prevs.back(); }   // the listener: 6 grids a look, 2 looks
			pv->N = N; pv->nb = gr.nb; pv->klo = gr.klo; pv->from = from; pv->ny = ny; pv->fsrch = fsrch; pv->ab = ab;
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
	// A narrowed search (2026-12-12, GQTOR_MFSK_ANCHOR): offsets within [f_lo, f_hi] Hz and starts within [t_lo, t_hi]
	// (sample index into the buffer) only, for a receiver that already knows the link's offset (and roughly when the
	// peer's burst is due). Fewer hypotheses, fewer noise peaks to beat: the true start ranks higher.
	struct Win { double f_lo = -1e30, f_hi = 1e30; long t_lo = std::numeric_limits<long>::min(), t_hi = std::numeric_limits<long>::max(); };
	std::vector<Cand> acquire(int ncoded, const AcqGrid &gr, int K, const Win *win = nullptr) const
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
		int jlo = -J, jhi = J; long plo = 0, phi = P - 1;
		if (win) {
			jlo = std::max(-J, int(std::ceil(win->f_lo / df - 1e-9))); jhi = std::min(J, int(std::floor(win->f_hi / df + 1e-9)));
			if (win->t_lo > gr.from) plo = std::max(0L, (win->t_lo - gr.from + g - 1) / g);
			if (win->t_hi < gr.from + (P - 1) * g) phi = std::min(P - 1, (win->t_hi - gr.from) / g);
			if (jlo > jhi || plo > phi) return out;
		}
		std::vector<double> best(size_t(P), 0.0); std::vector<int> bj(size_t(P), 0);
		std::vector<double> sc(size_t(2 * J + 1));
		for (long p = plo; p <= phi; p++) {
			std::fill(sc.begin(), sc.end(), 0.0);
			for (size_t i = 0; i < spos.size(); i++) {
				const float *row = &gr.S2[size_t(p + 16L * spos[i]) * size_t(nb)];
				for (int j = jlo; j <= jhi; j++) sc[size_t(j + J)] += row[kt[i] + j];
			}
			for (int j = jlo; j <= jhi; j++) if (sc[size_t(j + J)] > best[size_t(p)]) { best[size_t(p)] = sc[size_t(j + J)]; bj[size_t(p)] = j; }
		}
		std::vector<long> order(static_cast<size_t>(P)); for (long p = 0; p < P; p++) order[size_t(p)] = p;
		std::sort(order.begin(), order.end(), [&](long a, long b) { return best[size_t(a)] > best[size_t(b)]; });
		const int nseed = std::max(K, da_seeds());
		for (long p : order) {
			if (int(out.size()) >= nseed) break;
			if (p < plo || p > phi) continue;
			bool near = false; for (const auto &c : out) if (std::labs(c.start - (gr.from + p * g)) < Sl / 2) near = true;
			if (near) continue;
			Cand c; c.start = gr.from + p * g; c.foff = bj[size_t(p)] * df; c.score = best[size_t(p)] / double(spos.size());
			out.push_back(c);
		}
		if (da_seeds() > 0 && !win) rerank_da(ncoded, gr, out, K);
		return out;
	}

	// ---- The presence test (2026-12-14, GQTOR_SCAN_GATE: the idle call listener's gate ahead of its decodes) ----
	// The acquisition ranks starts by the sync symbols alone (8 of a CALL frame's 136), and under static their score
	// does not tell a frame from a crash: an idle listener decoded its best candidates on every look. Every symbol of a
	// real block puts one tone in its known hop group, so the whole block's noncoherent likelihood ratio against noise,
	//   Lambda(p, j) = sum over sync symbols of phi(cell at the known tone)
	//                + sum over data symbols of log(mean over the M tones of exp(phi(cell))),
	//   phi(x) = log I0(2 sqrt(a x)) - a, a = 1 (0 dB a symbol, where a CALL frame decodes),
	// read from the acquisition's own spectrogram (no new transforms), separates them with all 136 symbols voting.
	// Its level under noise depends on the noise (static, QRN lines, a buzz), so the candidate's value is judged
	// against the same statistic at many other starts of the same look, at the candidate's own offset: a CFAR test,
	// z = (Lambda_cand - median) / (1.4826 MAD), Lambda per symbol. (Cell-averaging CFAR is radar's; the whole-block
	// likelihood is the data-aided acquisition above, rerank_da; this use of it as a detector is our own.)
	// exp(phi(x)) tabulated over the soft-limited cell range [0, 20) at 1/64 steps
	static const std::vector<float> &pres_tab()
	{
		static const std::vector<float> t = [] {
			std::vector<float> v(20 * 64 + 2);
			for (size_t i = 0; i < v.size(); i++) { const double x = double(i) / 64.0; v[i] = float(std::exp(log_i0(2.0 * std::sqrt(x)) - 1.0)); }
			return v;
		}();
		return t;
	}
	struct PresCtx { int total = 0, nb = 0, J = 0; long P = 0; std::vector<int> base, syt, hp; };
	PresCtx pres_ctx(int ncoded, const AcqGrid &gr) const
	{
		PresCtx c;
		const int Qa = 4, nd = nsym_data(ncoded);
		c.total = nd + nsync; c.nb = gr.nb; c.J = gr.J;
		const long g = acq_step(), blen = long(c.total) * S();
		c.P = std::min(gr.R - 16L * (c.total - 1), (gr.ny - blen - gr.from) / g + 1);
		const std::vector<char> sm = sync_map(c.total);
		c.base.resize(size_t(c.total)); c.hp.resize(size_t(c.total)); c.syt.assign(size_t(c.total), -1);
		int si = 0;
		for (int s = 0; s < c.total; s++) { c.hp[size_t(s)] = hop(s); c.base[size_t(s)] = Qa * (b0() + hop(s)) - gr.klo; if (sm[size_t(s)]) c.syt[size_t(s)] = sync_tone(si++); }
		return c;
	}
	// Lambda(p, j) per symbol (p: start row, j: offset in quarter tones, |j| <= J)
	double presence(const PresCtx &c, const AcqGrid &gr, long p, int j) const
	{
		const std::vector<float> &T = pres_tab();
		const int Qa = 4, L = slots();
		auto ex = [&](float x) { const float u = std::max(0.0f, std::min(19.99f, x)) * 64.0f; const int i = int(u); const float f = u - float(i); return T[size_t(i)] + f * (T[size_t(i) + 1] - T[size_t(i)]); };
		double tot = 0; int n = 0;
		for (int s = 0; s < c.total; s++) {
			const float *row = &gr.S2[size_t(p + 16L * s) * size_t(c.nb)];
			const int k0 = c.base[size_t(s)] + j;
			const int hs = c.hp[size_t(s)];                    // the group's first slot
			if (c.syt[size_t(s)] >= 0) {
				if (hs + c.syt[size_t(s)] >= L) continue;
				tot += std::log(double(ex(row[k0 + Qa * c.syt[size_t(s)]])) + 1e-30); n++; continue;
			}
			double e = 0; int m0 = 0;
			for (int m = 0; m < M; m++) { if (hs + m >= L) break; e += ex(row[k0 + Qa * m]); m0++; }
			if (m0 > 0) { tot += std::log(e / m0 + 1e-30); n++; }
		}
		return n ? tot / n : 0.0;
	}
	// The candidate's z against the look's other starts. Candidate: the best of its row +-1 and offset +-2 quarter tones
	// (the acquisition's grid is coarser than the decoder's search). Reference: up to 64 starts spread over the look
	// (GQTOR_SCAN_REF; 128 kept the same calls in replay at twice the cost), none within two symbols of the candidate,
	// each the best of the same five offsets. Returns 1e9 with too few starts to judge (a look shorter than a block and
	// a bit): the candidate then ranks first and is decoded, as before.
	double presence_z(int ncoded, const AcqGrid &gr, const Cand &cd, double *lam = nullptr, double *med = nullptr, double *sc = nullptr) const
	{
		const PresCtx c = pres_ctx(ncoded, gr);
		if (c.P <= 0) return 1e9;
		const long g = acq_step();
		const double df = spacing() / 4.0;
		const long pc = std::max(0L, std::min(c.P - 1, (cd.start - gr.from) / g));
		const int jc = std::max(-c.J, std::min(c.J, int(std::lround(cd.foff / df))));
		const int jlo = std::max(-c.J, jc - 2), jhi = std::min(c.J, jc + 2);
		double lc = -1e300;
		for (long p = std::max(0L, pc - 1); p <= std::min(c.P - 1, pc + 1); p++)
			for (int j = jlo; j <= jhi; j++) lc = std::max(lc, presence(c, gr, p, j));
		std::vector<double> ref;
		const long guard = 32;                                  // two symbols: a start nearer than that still reads the block
		const long avail = c.P - std::min(c.P, std::min(pc + guard + 1, c.P) - std::max(0L, pc - guard));
		if (avail < 24) { if (lam) *lam = lc; return 1e9; }
		static const long nref = [] { const char *e = SIGNUM_KNOB("GQTOR_SCAN_REF"); return e ? std::max(24L, std::atol(e)) : 64L; }();
		const long stp = std::max(1L, avail / nref);
		for (long p = 0; p < c.P; p += stp) {
			if (std::labs(p - pc) <= guard) continue;
			double b = -1e300; for (int j = jlo; j <= jhi; j++) b = std::max(b, presence(c, gr, p, j));
			ref.push_back(b);
		}
		if (ref.size() < 24) { if (lam) *lam = lc; return 1e9; }
		const double md = median(ref);
		std::vector<double> dv(ref.size()); for (size_t i = 0; i < ref.size(); i++) dv[i] = std::fabs(ref[i] - md);
		const double s = 1.4826 * median(dv) + 1e-6;
		if (lam) *lam = lc;
		if (med) *med = md;
		if (sc) *sc = s;
		return (lc - md) / s;
	}

	// Data-aided re-ranking of the acquisition (2026-12-12, GQTOR_MFSK_DA=<seeds>, 0 = off). The sync symbols are 16
	// of a block's symbols (MF1: 16 of 196); at the floor their score alone puts the true start first only about half
	// the time. The data symbols' tones are unknown, but the hop pattern is known, so every symbol can vote: the
	// sync search's best `seeds` starts (each +-1 row, +-2 quarter-tones) are scored by
	//   sum over sync symbols of phi(cell at the known tone) + sum over data symbols of log(mean over the M tones
	//   of exp(phi(cell))),  phi(x) = log I0(2 sqrt(a x)) - a, a = 1 (0 dB per symbol, the floor's operating point),
	// the noncoherent likelihood ratio of "a block starts here" against noise, and the K best are returned in that
	// order (their sync score is kept in Cand::score). Measured on MF1: wip/snr-results/lowsnr-2026-12-12.md.
	// The use of data symbols for timing (non-data-aided / "blind" ML timing of M-FSK) is textbook; this is our own.
	static int da_seeds() { static const int n = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_DA"); return e ? std::max(0, std::atoi(e)) : 0; }(); return n; }
	void rerank_da(int ncoded, const AcqGrid &gr, std::vector<Cand> &cs, int K) const
	{
		const int Qa = 4, nd = nsym_data(ncoded), total = nd + nsync, J = gr.J, nb = gr.nb;
		const long g = acq_step(); const double df = spacing() / Qa, a = 1.0;
		const long blen = long(total) * S();
		const long P = std::min(gr.R - 16L * (total - 1), (gr.ny - blen - gr.from) / g + 1);
		if (P <= 0 || cs.empty()) { if (int(cs.size()) > K) cs.resize(size_t(K)); return; }
		const std::vector<char> sm = sync_map(total);
		std::vector<int> base(static_cast<size_t>(total)), syt(static_cast<size_t>(total), -1);
		{ int si = 0; for (int s = 0; s < total; s++) { base[size_t(s)] = Qa * (b0() + hop(s)) - gr.klo; if (sm[size_t(s)]) syt[size_t(s)] = sync_tone(si++); } }
		auto phi = [&](float x) { return log_i0(2.0 * std::sqrt(a * std::max(0.0f, x))) - a; };
		auto da = [&](long p, int j) {
			double tot = 0;
			for (int s = 0; s < total; s++) {
				const float *row = &gr.S2[size_t(p + 16L * s) * size_t(nb)];
				const int k0 = base[size_t(s)] + j;
				if (syt[size_t(s)] >= 0) { tot += phi(row[k0 + Qa * syt[size_t(s)]]); continue; }
				double e = 0; for (int m = 0; m < M; m++) e += std::exp(std::min(60.0, phi(row[k0 + Qa * m])));
				tot += std::log(e / M + 1e-300);
			}
			return tot;
		};
		std::vector<std::pair<double, Cand>> r;
		for (const Cand &c : cs) {
			const long pc = (c.start - gr.from) / g; const int jc = int(std::lround(c.foff / df));
			double bv = -1e300; long bp = pc; int bjj = jc;
			for (long p = std::max(0L, pc - 1); p <= std::min(P - 1, pc + 1); p++)
				for (int j = std::max(-J, jc - 2); j <= std::min(J, jc + 2); j++) { const double v = da(p, j); if (v > bv) { bv = v; bp = p; bjj = j; } }
			Cand n = c; n.start = gr.from + bp * g; n.foff = bjj * df;
			r.push_back({bv, n});
		}
		std::stable_sort(r.begin(), r.end(), [](const auto &x, const auto &y) { return x.first > y.first; });
		cs.clear();
		for (const auto &x : r) {
			if (int(cs.size()) >= K) break;
			bool near = false; for (const auto &c : cs) if (std::labs(c.start - x.second.start) < S() / 2) near = true;
			if (!near) cs.push_back(x.second);
		}
	}

	// ---- soft decisions (2026-12-12: split out of decode() for memory ARQ at the tone level and BICM-ID) ----
	// Tone metrics: the noncoherent log-likelihood of each tone of each data symbol, from its energy in units of N0
	// (log-I0; GQTOR_MFSK_METRIC=1: square-law).
	// A tone outside the band's slots (X < 0: MF5's 16 tones need more than its 14 slots) was not observed: its metric is
	// the neutral value, the one a tone gets whose likelihood ratio against noise is 1 (log-I0: Es/N0, since the metric
	// drops the common -Es/N0; square-law: log(1 + Es/N0)). Scoring it 0 made the GF(16) decoder prefer a noise slot
	// over an unobserved tone the more the stronger the signal: MF5 decoded 0 of 15 blocks from -30 dB noise to
	// digital silence (tests/gqtor_mfsk_silence_test, 2026-12-13). The binary path keeps X = 0 there (as before).
	static std::vector<double> tone_metrics(const std::vector<float> &X, double esn)
	{
		static const int metric = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_METRIC"); return e ? std::atoi(e) : 0; }();   // 0 log-I0, 1 square-law (Rayleigh)
		std::vector<double> tm(X.size());
		for (size_t i = 0; i < X.size(); i++) {
			const double e = X[i];
			if (e < 0) { tm[i] = metric == 1 ? std::log1p(esn) : esn; continue; }
			tm[i] = metric == 1 ? e * esn / (esn + 1.0) : log_i0(2.0 * std::sqrt(esn * e));
		}
		return tm;
	}
	// Tone metrics -> exact log-sum-exp bit LLRs, de-interleaved to codeword order and limited to +-25 (on a strong clean
	// block the median slot energy, the noise estimate, is only leakage: the soft bits ran to 1e5 and the min-sum
	// decoder failed every block above ~+5 dB, measured 0/50 at +10 and +20). apri (BICM-ID): prior LLRs of each
	// symbol's bits (symbol-position order); a bit's LLR then uses the priors of the symbol's OTHER bits only.
	std::vector<double> bit_llrs(const std::vector<double> &tm, int ncoded, const std::vector<double> *apri = nullptr) const
	{
		const int b = bps(), nd = nsym_data(ncoded);
		std::vector<double> lpos(size_t(nd) * size_t(b), 0.0), ll(static_cast<size_t>(M));
		for (int d = 0; d < nd; d++) {
			for (int j = 0; j < b; j++) {
				const int bit = b - 1 - j;                 // MSB first
				for (int m = 0; m < M; m++) {
					double v = tm[size_t(d) * size_t(M) + size_t(m)];
					if (apri) for (int jj = 0; jj < b; jj++) if (jj != j) { const double La = (*apri)[size_t(d) * size_t(b) + size_t(jj)]; v += ((m >> (b - 1 - jj)) & 1) ? -0.5 * La : 0.5 * La; }
					ll[size_t(m)] = v;
				}
				double m0 = -1e300, m1 = -1e300;
				for (int m = 0; m < M; m++) { double &t = ((m >> bit) & 1) ? m1 : m0; t = std::max(t, ll[size_t(m)]); }
				double s0 = 0, s1 = 0;
				for (int m = 0; m < M; m++) { if ((m >> bit) & 1) s1 += std::exp(ll[size_t(m)] - m1); else s0 += std::exp(ll[size_t(m)] - m0); }
				lpos[size_t(d * b + j)] = (m0 + std::log(s0)) - (m1 + std::log(s1));
			}
		}
		const std::vector<int> pm = perm(ncoded);
		std::vector<double> llr(static_cast<size_t>(ncoded));
		for (int i = 0; i < ncoded; i++) llr[size_t(i)] = std::max(-25.0, std::min(25.0, lpos[size_t(pm[size_t(i)])]));
		return llr;
	}
	// BICM-ID (iterative demapping, 2026-12-12): after a failed decode the decoder's extrinsic bit LLRs (posterior minus
	// channel) go back to the demapper as priors on the other bits of each 16-ary symbol, and the code is decoded again;
	// GQTOR_MFSK_ID=<rounds> rounds of 25 iterations (default 6, 0: off). The bit metric of one-of-M FSK under BICM throws away the
	// symbol's joint structure; feeding the code's view of the other bits back recovers part of it. Measured on MF1
	// (wip/snr-results/lowsnr-2026-12-12.md): -19 dB 60 -> 95 of 100 blocks at the true start, ~0.7 dB.
	// On the whole receiver (acquisition + decode) -19 dB went 34 -> 56 of 60 blocks, about +0.5 dB; +0.2..0.6 dB on
	// MF2/MF3/MF5 and the MF1 ack, never worse. Receiver only (any peer); the CPU is spent only on blocks that failed.
	// The idea is the textbook BICM-ID (Li and Ritcey 1997, ten Brink 1998); this implementation is our own.
	static int id_rounds() { static const int r = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_ID"); return e ? std::max(0, std::atoi(e)) : 6; }(); return r; }
	// post: the a-posteriori totals of the decode of llr that already failed (Ldpc::decode's post).
	Ldpc::DecRes decode_id(const Ldpc &code, const std::vector<double> &tm, const std::vector<double> &llr0, std::vector<double> post) const
	{
		const int n = code.n, b = bps();
		const std::vector<int> pm = perm(n);
		std::vector<double> llr(llr0);
		Ldpc::DecRes r; r.ok = false; r.iters = 0;
		for (int round = 0; round < id_rounds() && post.size() == size_t(n); round++) {
			std::vector<double> apri(size_t(nsym_data(n)) * size_t(b), 0.0);
			for (int i = 0; i < n; i++) apri[size_t(pm[size_t(i)])] = std::max(-20.0, std::min(20.0, post[size_t(i)] - llr[size_t(i)]));
			llr = bit_llrs(tm, n, &apri);
			r = code.decode(llr, 25, 0.75, &post);
			if (r.ok) return r;
		}
		return r;
	}
	// The data symbols' tone energies (units of N0, the same values as decode()'s Out::tx) of a block assumed to start at
	// `start` with offset `foff`, without decoding it: for the memory ARQ's extra candidates (ChaseMemory, GQTOR_CHASE_CANDS).
	// Each symbol's slots come from one N-point FFT of the window mixed down by foff (the direct DFT's values, cheaper).
	std::vector<float> tones_at(int ncoded, const float *y, long ny, long start, double foff, double &esn) const
	{
		const int nd = nsym_data(ncoded), total = nd + nsync, Sl = S(), W0 = w0(), L = slots();
		const std::vector<char> sm = sync_map(total);
		std::vector<cd> mx(static_cast<size_t>(N)), fb(static_cast<size_t>(N));
		{ const cd st = std::polar(1.0, -2.0 * M_PI * foff / kFs); cd w(1, 0); for (int n = 0; n < N; n++) { mx[size_t(n)] = w; w *= st; if ((n & 63) == 63) w /= std::abs(w); } }
		std::vector<std::vector<double>> E(size_t(total), std::vector<double>(size_t(L), 0.0));
		std::vector<double> n0s(size_t(total), 1e-30);
		for (int s = 0; s < total; s++) {
			const long w = start + long(s) * Sl + W0;
			for (int n = 0; n < N; n++) { const long i = w + n; fb[size_t(n)] = (i >= 0 && i < ny) ? double(y[i]) * mx[size_t(n)] : cd(0, 0); }
			signum::cwdetail::fft(fb.data(), N, -1);
			for (int l = 0; l < L; l++) E[size_t(s)][size_t(l)] = std::norm(fb[size_t(b0() + l)]);
			n0s[size_t(s)] = median(E[size_t(s)]) / std::log(2.0) + 1e-30;
		}
		std::vector<double> sf(size_t(L), 1.0);
		if (total >= 16) {
			std::vector<double> med(static_cast<size_t>(L));
			for (int l = 0; l < L; l++) { std::vector<double> v(static_cast<size_t>(total)); for (int s = 0; s < total; s++) v[size_t(s)] = E[size_t(s)][size_t(l)] / n0s[size_t(s)]; med[size_t(l)] = median(v); }
			const double mm = median(med) + 1e-30;
			for (int l = 0; l < L; l++) sf[size_t(l)] = std::max(1.0, med[size_t(l)] / mm / 1.5);
		}
		double acc = 0; int c = 0, si = 0;
		std::vector<float> X(size_t(nd) * size_t(M), 0.0f);
		int d = 0;
		for (int s = 0; s < total; s++) {
			if (sm[size_t(s)]) { const int l = hop(s) + sync_tone(si++); if (l < L) { acc += E[size_t(s)][size_t(l)] / n0s[size_t(s)] - 1.0; c++; } continue; }
			const int h = hop(s);
			for (int m = 0; m < M; m++) { const int l = h + m; X[size_t(d) * size_t(M) + size_t(m)] = float(l < L ? E[size_t(s)][size_t(l)] / (n0s[size_t(s)] * sf[size_t(l)]) : (nb_use() ? -1.0 : 0.0)); }
			d++;
		}
		esn = std::max(c ? acc / c : 0.0, 0.5);
		return X;
	}

	// Memory ARQ at the tone level (2026-12-12): several received copies of one block, each its tone energies and the
	// Es/N0 its metric used (Out::tx / Out::esn), decoded as one: the copies' tone metrics are summed before the bit
	// LLRs are formed (summing the bit LLRs of each copy, the older memory ARQ, loses most of the gain: MF1 two copies
	// at -21 dB decode 25 of 50 summed as tones, 5 of 50 summed as bits; wip/snr-results/lowsnr-2026-12-12.md).
	Out decode_tones(const Ldpc &code, const std::vector<std::pair<const std::vector<float> *, double>> &copies) const
	{
		Out o;
		std::vector<double> tm;
		for (const auto &c : copies) {
			if (!c.first || c.first->size() != size_t(nsym_data(code.n)) * size_t(M)) return o;
			const std::vector<double> t = tone_metrics(*c.first, c.second);
			if (tm.empty()) tm = t; else for (size_t i = 0; i < tm.size(); i++) tm[i] += t[i];
		}
		if (tm.empty()) return o;
		if (nb_use() && nb_ok(code)) {
			std::vector<uint8_t> cwb, inf;
			o.ok = nb_decode(code, tm, cwb, inf, o.iters);
			o.info = o.ok ? inf : std::vector<uint8_t>(size_t(code.k), 0);
			if (o.ok) o.cw = cwb;
			return o;
		}
		const std::vector<double> llr = bit_llrs(tm, code.n);
		std::vector<double> post;
		auto r = code.decode(llr, 50, 0.75, id_rounds() > 0 ? &post : nullptr);
		if (!r.ok && id_rounds() > 0) { auto ri = decode_id(code, tm, llr, post); if (ri.ok) r = ri; }
		o.ok = r.ok; o.iters = r.iters; o.info = code.extract_info(r.hard);
		if (r.ok) o.cw = r.hard;
		return o;
	}
	// ---- the long window (2026-12-13, GQTOR_MFSK_WX) ----
	// A symbol is N + G samples and its tone is steady for all but the glide (G/4) at its start, but the detector
	// integrated only N of them: the other 3G/4 (MF1: 192 of 1280 samples, 15 %) were thrown away. Integrating
	// Nw = N + f (G - glide) samples keeps more of the symbol's energy (f = 1: +0.75 dB of Es) at the price of a
	// little leakage between tones (the spacing stays fs/N, no longer orthogonal over Nw: -16.5 dB into the next tone
	// at f = 1) and of timing: the N-sample window's sync score is flat over +-(G - glide)/2 (its window fits anywhere
	// in the steady part), so the start is re-found with the long window itself (long_timing). Delay spread up to a
	// few ms (tens of samples) only adds the previous symbol's echo to the window's first samples (2 ms at MF1: 1.6 %).
	// Receiver only (any peer). Measured on MF1, the whole receiver, 100 blocks a point, paired seeds
	// (wip/snr-results/floor-2026-12-13.md): white noise -19.5 / -20 / -20.5 dB 42 / 10 / 0 -> 93 / 55 / 20 of 100
	// (50 % point -19.4 -> -20.1, +0.65 dB); Watterson moderate -18 dB 62 -> 84, nvis -18 65 -> 86, poor -17 93 -> 99;
	// f = 0.5 gave less (78 / 40 / 6: its own timing plateau). On by default (f = 1); GQTOR_MFSK_WX=0: off.
	// GQTOR_MFSK_FAST (2026-12-23, CPU for the Raspberry Pi 4; =0 the old loops): bit-identical rewrites of decode()'s
	// slot energies and long_timing()'s prefix sums (below)
	static bool mfsk_fast_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_FAST"); return !e || std::atoi(e) != 0; }(); return v; }
	static double wx_frac() { static const double f = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_WX"); return e ? std::max(0.0, std::min(1.0, std::atof(e))) : 1.0; }(); return f; }
	static int wf_steps() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_WF"); return e ? std::max(0, std::atoi(e)) : 0; }(); return v; }
	static bool wt_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_WT"); return !e || std::atoi(e) != 0; }(); return v; }
	// Fine timing for the long window: the start (relative to `start`) in [-D, D] that maximises the noncoherent
	// likelihood of the whole block, sum over symbols of log mean_m exp(phi(e_m)) (data: unknown tone of the hop
	// group; sync: the known tone), phi(e) = log I0(2 sqrt(a e)), a = 2 (about the floor's operating point), e in
	// units of the symbol's noise (median slot / ln 2, from the hop group's 16 slots and the neighbours). Each tone's
	// sum over a sliding window is a difference of prefix sums of y[i] exp(-j w i), so every shift costs one subtract.
	// Dmax >= 0: search only +-Dmax (0: score the given start alone); best (if given): the best shift's score.
	long long_timing(const float *y, long ny, long start, double foff, int Nw, long Wst, int ncoded, long Dmax = -1, double *best = nullptr) const
	{
		const int Sl = S(), gl = glide(), nd = nsym_data(ncoded), total = nd + nsync, L = slots();
		const long step = std::max(1, Sl / 160), D = Dmax >= 0 ? Dmax / step * step : (G - gl) / 2 + std::max(2, Sl / 160);
		const int nh = int(2 * D / step) + 1;
		const std::vector<char> sm = sync_map(total);
		const double a = 2.0;
		std::vector<double> score(size_t(nh), 0.0);
		std::vector<cd> P(size_t(Nw + 2 * D + 1));
		// GQTOR_MFSK_FAST: each tone's phasor sequence (made on first use) and four tones' prefix sums (below)
		const long np1 = long(P.size());
		thread_local std::vector<double> twr, twi, pr4, pi4; thread_local std::vector<char> tw_have;
		if (mfsk_fast_on()) {
			if (twr.size() < size_t(L) * size_t(np1)) { twr.resize(size_t(L) * size_t(np1)); twi.resize(size_t(L) * size_t(np1)); }
			if (pr4.size() < 4 * size_t(np1)) { pr4.resize(4 * size_t(np1)); pi4.resize(4 * size_t(np1)); }
			tw_have.assign(size_t(L), 0);
		}
		int si = 0;
		for (int s = 0; s < total; s++) {
			const bool sy = sm[size_t(s)] != 0;
			const int h = hop(s), ts = sy ? sync_tone(si++) : -1;
			const long w0l = start + long(s) * Sl + Wst - D;   // the earliest window's first sample
			// tones of the hop group plus 8 slots either side (noise reference: median over these 32)
			const int lo = std::max(0, h - 8), hi = std::min(L, h + M + 8);
			std::vector<std::vector<double>> eh(size_t(nh), std::vector<double>(size_t(hi - lo), 0.0));
			if (mfsk_fast_on()) {
				// GQTOR_MFSK_FAST: the same doubles, computed with less waiting. Each tone's rotating phasor w (w = 1 at the
				// window's first sample, w *= st per sample, renormalised every 64) depends only on the tone and foff, not
				// on the symbol, so it is made once per tone for the whole call (twr/twi, on first use) with the same
				// operations (w *= st is (wr sr - wi si, wr si + wi sr), as the complex product when nothing is NaN), and
				// the symbols' prefix sums (acc += y w, part by part) run four tones side by side: four independent chains
				// instead of one long one. Samples outside y add nothing, as before (the range is found once).
				const long nlo = std::max(0L, -w0l), nhi = std::min(np1 - 1, ny - w0l);
				for (int l0 = lo; l0 < hi; l0 += 4) {
					const int nt = std::min(4, hi - l0);
					const double *tr[4], *ti[4];
					for (int t = 0; t < nt; t++) {
						const int l = l0 + t;
						if (!tw_have[size_t(l)]) {
							const double f = double(b0() + l) * spacing() + foff;
							const cd st = std::polar(1.0, -2.0 * M_PI * f / kFs);
							const double sr = st.real(), sj = st.imag();
							double wr = 1, wi = 0;
							double *r_ = &twr[size_t(l) * size_t(np1)], *i_ = &twi[size_t(l) * size_t(np1)];
							for (long n = 0; n < np1 - 1; n++) {
								r_[n] = wr; i_[n] = wi;
								const double nr = wr * sr - wi * sj, ni = wr * sj + wi * sr; wr = nr; wi = ni;
								if ((n & 63) == 63) { const double am = std::abs(cd(wr, wi)); wr /= am; wi /= am; }
							}
							tw_have[size_t(l)] = 1;
						}
						tr[t] = &twr[size_t(l) * size_t(np1)]; ti[t] = &twi[size_t(l) * size_t(np1)];
					}
					double ar[4] = {0, 0, 0, 0}, ai[4] = {0, 0, 0, 0};
					for (int t = 0; t < 4; t++) { pr4[size_t(t) * size_t(np1)] = 0; pi4[size_t(t) * size_t(np1)] = 0; }
					for (long n = 0; n < nlo && n < np1 - 1; n++) for (int t = 0; t < 4; t++) { pr4[size_t(t) * size_t(np1) + size_t(n + 1)] = 0; pi4[size_t(t) * size_t(np1) + size_t(n + 1)] = 0; }
					if (nt == 4) {
						for (long n = nlo; n < nhi; n++) {
							const double yv = double(y[w0l + n]);
							ar[0] += yv * tr[0][n]; ai[0] += yv * ti[0][n]; ar[1] += yv * tr[1][n]; ai[1] += yv * ti[1][n];
							ar[2] += yv * tr[2][n]; ai[2] += yv * ti[2][n]; ar[3] += yv * tr[3][n]; ai[3] += yv * ti[3][n];
							for (int t = 0; t < 4; t++) { pr4[size_t(t) * size_t(np1) + size_t(n + 1)] = ar[t]; pi4[size_t(t) * size_t(np1) + size_t(n + 1)] = ai[t]; }
						}
					} else {
						for (long n = nlo; n < nhi; n++) {
							const double yv = double(y[w0l + n]);
							for (int t = 0; t < nt; t++) { ar[t] += yv * tr[t][n]; ai[t] += yv * ti[t][n]; pr4[size_t(t) * size_t(np1) + size_t(n + 1)] = ar[t]; pi4[size_t(t) * size_t(np1) + size_t(n + 1)] = ai[t]; }
						}
					}
					for (long n = std::max(nlo, nhi); n < np1 - 1; n++) for (int t = 0; t < 4; t++) { pr4[size_t(t) * size_t(np1) + size_t(n + 1)] = ar[t]; pi4[size_t(t) * size_t(np1) + size_t(n + 1)] = ai[t]; }
					for (int t = 0; t < nt; t++) {
						const double *Pr = &pr4[size_t(t) * size_t(np1)], *Pi = &pi4[size_t(t) * size_t(np1)];
						for (int k = 0; k < nh; k++) { const long o0 = long(k) * step; eh[size_t(k)][size_t(l0 + t - lo)] = std::norm(cd(Pr[o0 + Nw] - Pr[o0], Pi[o0 + Nw] - Pi[o0])); }
					}
				}
			} else
			for (int l = lo; l < hi; l++) {
				const double f = double(b0() + l) * spacing() + foff;
				const cd st = std::polar(1.0, -2.0 * M_PI * f / kFs);
				{
				cd w(1, 0), acc(0, 0);
				P[0] = 0;
				for (long n = 0; n < long(P.size()) - 1; n++) {
					const long i = w0l + n;
					if (i >= 0 && i < ny) acc += double(y[i]) * w;
					P[size_t(n + 1)] = acc; w *= st; if ((n & 63) == 63) w /= std::abs(w);
				}
				}
				for (int k = 0; k < nh; k++) { const long o0 = long(k) * step; eh[size_t(k)][size_t(l - lo)] = std::norm(P[size_t(o0 + Nw)] - P[size_t(o0)]); }
			}
			for (int k = 0; k < nh; k++) {
				const double n0 = median(eh[size_t(k)]) / std::log(2.0) + 1e-30;
				if (sy) { const int l = h + ts; if (l >= lo && l < hi) score[size_t(k)] += log_i0(2.0 * std::sqrt(a * eh[size_t(k)][size_t(l - lo)] / n0)); continue; }
				double mx = -1e300; std::vector<double> v(static_cast<size_t>(M));
				for (int m = 0; m < M; m++) { const int l = h + m; v[size_t(m)] = (l < hi) ? log_i0(2.0 * std::sqrt(a * eh[size_t(k)][size_t(l - lo)] / n0)) : a; mx = std::max(mx, v[size_t(m)]); }
				double sum = 0; for (int m = 0; m < M; m++) sum += std::exp(v[size_t(m)] - mx);
				score[size_t(k)] += mx + std::log(sum);
			}
		}
		int bk = nh / 2; for (int k = 0; k < nh; k++) if (score[size_t(k)] > score[size_t(bk)]) bk = k;
		if (best) *best = score[size_t(bk)];
		return long(bk) * step - D;
	}
	// How strongly two copies' tone energies agree beyond chance: z = rho sqrt(len) of the centred (e - 1) energies,
	// ~N(0, 1) for copies of different blocks or noise, ~rho_s sqrt(len) for two copies of one block (rho_s =
	// a^2 / (M + 2a + a^2) at a per-symbol Es/N0 of a: about 3.9 for MF1 at -23 dB). `a` may be a running sum.
	static double tone_z(const std::vector<double> &a, const std::vector<float> &b)
	{
		if (a.size() != b.size() || a.empty()) return 0;
		double ab = 0, aa = 0, bb = 0;
		for (size_t i = 0; i < a.size(); i++) { const double y = double(b[i]) - 1.0; ab += a[i] * y; aa += a[i] * a[i]; bb += y * y; }
		return ab / std::sqrt(aa * bb + 1e-300) * std::sqrt(double(a.size()));
	}

	// Decode one block whose nominal start is `start` in y[0..ny), searching +-tsearch samples and +-fsrch Hz around
	// f_center (pass the link's known offset with a small fsrch for later blocks of a burst). chase: soft bits of
	// earlier failed copies, tried one at a time added to this one's when it fails alone.
	Out decode(const Ldpc &code, const float *y, long ny, long start, long tsearch = 0, double f_center = 0.0, double fsrch = -1,
	           const std::vector<const std::vector<double> *> *chase = nullptr, bool want_llr = false) const
	{
		Out o;
		if (fsrch < 0) fsrch = fmax;
		const int ncoded = code.n, nd = nsym_data(ncoded), total = nd + nsync, Sl = S(), W0 = w0();
		const double df = spacing() / double(Q);
		const std::vector<char> sm = sync_map(total);
		std::vector<int> spos;                                  // sync symbol indices
		for (int s = 0; s < total; s++) if (sm[size_t(s)]) spos.push_back(s);
		// ---- sync search: timing x frequency, on the sync symbols' spectra ----
		const int jc = int(std::lround(f_center / df)), J = int(std::ceil(fsrch / df));
		const int klo = Q * b0() + jc - J - 2, khi = Q * (b0() + slots()) + jc + J + 2;
		const long tstep = std::max<long>(2, (G - glide()) / 4);
		static const double clipv = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_CLIP"); return e ? std::atof(e) : 20.0; }();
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
		// The long window (GQTOR_MFSK_WX, wx_frac()): integrate each tone over Nw = N + wx_frac() (G - glide) samples,
		// most of the steady tone the guard carries, not N (fine timing first: long_timing()).
		int Nw = N; long Wst = W0;
		if (wx_frac() > 0) {
			const int gl = glide();
			Nw = N + int(std::lround(wx_frac() * double(G - gl)));
			Wst = gl + (Sl - gl - Nw) / 2;
			if (wt_on()) o.start += long_timing(y, ny, o.start, o.foff, Nw, Wst, ncoded);
			// The offset from the whole block (GQTOR_MFSK_WF=<n>, 2026-12-13). The offset above comes from the 16 sync
			// symbols alone, and at the floor it is often 1-2 Hz off at MF1: a 127 ms window loses 0.3-1 dB of the tone to
			// that, and long_timing, run at the wrong offset, drifts off the start too. In the floor harness (MF1, -21 dB,
			// 175 blocks whose true start and offset decoded and whose true start acquisition ranked in its top 3) 146
			// decoded as found, 159 with the true offset given, 153 with the true start given (floor3-2026-12-13.md).
			// So the offset is re-found with the whole-block likelihood (long_timing's score at the found start, every
			// symbol voting, not 16) at +-n steps of spacing / GQTOR_MFSK_WFS (default 16: MF1 0.59 Hz), a parabola through
			// the best, and the start is then re-found at that offset (GQTOR_MFSK_WFT, default 1; 0: not re-found).
			// Default n = 2 (MF1 +-1.2 Hz). MF1, whole receiver, 150 blocks a point, the same blocks in both arms: -21 dB
			// 106 -> 124 and 105 -> 113, -21.5 dB 53 -> 62; Watterson moderate / NVIS -19.5 dB 73 -> 79 / 73 -> 79,
			// poor -18.5 96 -> 97, polar flutter (5 Hz) -15 and -16 dB 271 -> 273 of 300. n = 4 (+-2.3 Hz) gained a
			// little more on white noise but lost on flutter (271 -> 253); without the re-timing about half the gain.
			// CPU: +31 % on an MF1 look that decodes nothing (n = 4: +62 %). GQTOR_MFSK_WF=0: off (the sync offset, as
			// before). GQTOR_MFSK_WFU=1 (test hook): only as a second try of a block that failed at the sync offset
			// (with n = 4: 130 of 150 at -21 dB, no loss on flutter, but +130 % CPU on failing looks).
			if (wf_steps() > 0 && (!wf_union() || wf_force())) {
				static const double wfs = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_WFS"); return e ? std::max(1.0, std::atof(e)) : 16.0; }();
				const int nf = wf_steps(); const double fs32 = spacing() / wfs;
				std::vector<double> v(size_t(2 * nf + 1));
				for (int i = -nf; i <= nf; i++) long_timing(y, ny, o.start, o.foff + i * fs32, Nw, Wst, ncoded, 0, &v[size_t(i + nf)]);
				int bi = nf; for (int i = 0; i <= 2 * nf; i++) if (v[size_t(i)] > v[size_t(bi)]) bi = i;
				double fr = 0;
				if (bi > 0 && bi < 2 * nf) { const double a = v[size_t(bi - 1)], c0 = v[size_t(bi)], d = v[size_t(bi + 1)], den = a - 2 * c0 + d; if (den < 0) fr = std::max(-0.5, std::min(0.5, 0.5 * (a - d) / den)); }
				o.foff += (double(bi - nf) + fr) * fs32;
				static const int wft = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_WFT"); return e ? std::atoi(e) : 1; }();
				if (wft && wt_on()) o.start += long_timing(y, ny, o.start, o.foff, Nw, Wst, ncoded);
			}
		}
		std::vector<std::vector<cd>> tw(size_t(L), std::vector<cd>(static_cast<size_t>(Nw)));
		for (int l = 0; l < L; l++) {
			const double f = double(b0() + l) * spacing() + o.foff;
			const cd st = std::polar(1.0, -2.0 * M_PI * f / kFs);
			cd w(1, 0);
			for (int n = 0; n < Nw; n++) { tw[size_t(l)][size_t(n)] = w; w *= st; if ((n & 63) == 63) w /= std::abs(w); }
		}
		std::vector<std::vector<double>> E(size_t(total), std::vector<double>(size_t(L), 0.0));
		std::vector<double> n0s(size_t(total), 1e-30);
		// GQTOR_MFSK_FAST (2026-12-23): the same sums, the window's in-range samples found once per symbol instead of
		// tested per sample, the real and imaginary parts summed apart (what acc += y * t does, part by part), four
		// slots per pass over the samples: the same doubles in the same order, bit-identical.
		const bool mfast = mfsk_fast_on();
		std::vector<double> twr, twi;
		if (mfast) {
			twr.resize(size_t(L) * size_t(Nw)); twi.resize(size_t(L) * size_t(Nw));
			for (int l = 0; l < L; l++) for (int n = 0; n < Nw; n++) { twr[size_t(l) * size_t(Nw) + size_t(n)] = tw[size_t(l)][size_t(n)].real(); twi[size_t(l) * size_t(Nw) + size_t(n)] = tw[size_t(l)][size_t(n)].imag(); }
		}
		for (int s = 0; s < total; s++) {
			const long w = o.start + at(s) + Wst;
			if (mfast) {
				const long nlo = std::max(0L, -w), nhi = std::min(long(Nw), ny - w);
				int l = 0;
				for (; l + 3 < L; l += 4) {
					double a0 = 0, b0_ = 0, a1 = 0, b1 = 0, a2 = 0, b2 = 0, a3 = 0, b3 = 0;
					const size_t o = size_t(l) * size_t(Nw);
					const double *r0 = &twr[o], *i0 = &twi[o], *r1 = r0 + Nw, *i1 = i0 + Nw, *r2 = r1 + Nw, *i2 = i1 + Nw, *r3 = r2 + Nw, *i3 = i2 + Nw;
					for (long n = nlo; n < nhi; n++) {
						const double yv = double(y[w + n]);
						a0 += yv * r0[n]; b0_ += yv * i0[n]; a1 += yv * r1[n]; b1 += yv * i1[n];
						a2 += yv * r2[n]; b2 += yv * i2[n]; a3 += yv * r3[n]; b3 += yv * i3[n];
					}
					E[size_t(s)][size_t(l)] = std::norm(cd(a0, b0_)); E[size_t(s)][size_t(l + 1)] = std::norm(cd(a1, b1));
					E[size_t(s)][size_t(l + 2)] = std::norm(cd(a2, b2)); E[size_t(s)][size_t(l + 3)] = std::norm(cd(a3, b3));
				}
				for (; l + 1 < L; l += 2) {
					double ar = 0, ai = 0, br = 0, bi = 0;
					const double *tr = &twr[size_t(l) * size_t(Nw)], *ti = &twi[size_t(l) * size_t(Nw)], *ur = tr + Nw, *ui = ti + Nw;
					for (long n = nlo; n < nhi; n++) { const double yv = double(y[w + n]); ar += yv * tr[n]; ai += yv * ti[n]; br += yv * ur[n]; bi += yv * ui[n]; }
					E[size_t(s)][size_t(l)] = std::norm(cd(ar, ai)); E[size_t(s)][size_t(l + 1)] = std::norm(cd(br, bi));
				}
				for (; l < L; l++) {
					double ar = 0, ai = 0;
					const double *tr = &twr[size_t(l) * size_t(Nw)], *ti = &twi[size_t(l) * size_t(Nw)];
					for (long n = nlo; n < nhi; n++) { const double yv = double(y[w + n]); ar += yv * tr[n]; ai += yv * ti[n]; }
					E[size_t(s)][size_t(l)] = std::norm(cd(ar, ai));
				}
			} else
			for (int l = 0; l < L; l++) {
				cd acc(0, 0); const cd *t = tw[size_t(l)].data();
				for (int n = 0; n < Nw; n++) { const long i = w + n; if (i >= 0 && i < ny) acc += double(y[i]) * t[n]; }
				E[size_t(s)][size_t(l)] = std::norm(acc);
			}
			n0s[size_t(s)] = median(E[size_t(s)]) / std::log(2.0) + 1e-30;
		}
		// per-slot noise (a narrowband interferer sits in one slot for the whole block): each slot's median over the
		// block, relative to the block's median; a slot well above the rest has its noise raised.
		std::vector<double> sf(size_t(L), 1.0);
		if (total >= 16) {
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
		const double esn = std::max(es, 0.5);
		o.esn0_db = 10.0 * std::log10(std::max(es, 1e-3));
		// ---- tone energies of the data symbols (e / N0 at each symbol's hop group) -> tone metrics -> soft bits ----
		std::vector<float> X(size_t(nd) * size_t(M), 0.0f);
		{
			int d = 0;
			for (int s = 0; s < total; s++) {
				if (sm[size_t(s)]) continue;
				const int h = hop(s);
				for (int m = 0; m < M; m++) {
					const int l = h + m;
					const double nn = n0s[size_t(s)] * (l < L ? sf[size_t(l)] : 1.0);
					X[size_t(d) * size_t(M) + size_t(m)] = float(l < L ? E[size_t(s)][size_t(l)] / nn : (nb_use() ? -1.0 : 0.0));   // in units of N0; -1: not observed (see tone_metrics)
				}
				d++;
			}
		}
		const std::vector<double> tm = tone_metrics(X, esn);
		std::vector<double> llr = bit_llrs(tm, ncoded);
		const bool nbp = nb_use() && nb_ok(code);
		std::vector<uint8_t> nbinfo;
		std::vector<double> post;
		Ldpc::DecRes r; r.ok = false; r.iters = 0;
		if (nbp) r.ok = nb_decode(code, tm, r.hard, nbinfo, r.iters);
		else r = code.decode(llr, 50, 0.75, id_rounds() > 0 ? &post : nullptr);
		const std::vector<double> post0 = post;
		if (!r.ok && chase && !nbp)
			for (size_t ci = 0; ci < chase->size(); ci++) {
				const std::vector<double> *pr = (*chase)[ci];
				if (!pr || pr->size() != llr.size()) continue;
				std::vector<double> lc(llr);
				for (size_t i = 0; i < lc.size(); i++) lc[i] += (*pr)[i];
				auto rc = code.decode(lc, 50);
				if (rc.ok) { r = rc; o.chase = int(ci); break; }
			}
		if (!r.ok && !nbp && id_rounds() > 0) { auto ri = decode_id(code, tm, llr, post0); if (ri.ok) r = ri; }   // BICM-ID (GQTOR_MFSK_ID)
		o.ok = r.ok; o.iters = r.iters;
		o.info = nbp ? (r.ok ? nbinfo : std::vector<uint8_t>(size_t(code.k), 0)) : code.extract_info(r.hard);
		if (want_llr) { o.llr = std::move(llr); o.tx = std::move(X); o.esn = esn; }
		if (r.ok) {                                             // decision-directed Es/N0 from the decoded tones
			const std::vector<int> t = tones(r.hard);
			double acc = 0; int c = 0;
			for (int s = 0; s < total; s++) { const int l = hop(s) + t[size_t(s)]; if (l < L) { acc += E[size_t(s)][size_t(l)] / n0s[size_t(s)] - 1.0; c++; } }
			const double v = c ? acc / c : 0;
			o.esn0_db = 10.0 * std::log10(std::max(v, 1e-3));
			if (want_llr) o.cw = r.hard;
		}
		o.snr2500_db = o.esn0_db - 10.0 * std::log10(2500.0 * double(N) / kFs);
		// GQTOR_MFSK_WFU=1: the whole-block offset only as a second try of a block that failed at the sync offset
		if (!o.ok && wf_steps() > 0 && wf_union() && !wf_force() && wx_frac() > 0) {
			wf_force() = true;
			Out o2 = decode(code, y, ny, start, tsearch, f_center, fsrch, chase, want_llr);
			wf_force() = false;
			if (o2.ok) return o2;
		}
		return o;
	}
	static bool wf_union() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_WFU"); return e && std::atoi(e) != 0; }(); return v; }
	static bool &wf_force() { static thread_local bool v = false; return v; }
};

}  // namespace gqtor
