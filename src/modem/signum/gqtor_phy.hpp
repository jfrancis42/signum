// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// GQTor PHY module (reusable) — factored from engine_test.cpp's validated chain so the link-layer
// simulator (and later the station) share one encoder/decoder. One LDPC block per frame, laid on a
// multicarrier QPSK/QAM grid (cyclic prefix + pilot pulses), coherent pilot-aided detection. encode and
// decode reconstruct the identical grid layout from (nsym, nc, pilot-period), so no side metadata is
// passed. Channel application is left to the caller (channel.hpp / hfsim). Git-excluded (/wip/).
#pragma once
#include "knobs.hpp"
#include <algorithm>
#include <atomic>
#include <complex>
#include <map>
#include <memory>
#include <vector>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <cstring>
#include <memory>
#include <mutex>
#include "ldpc.hpp"

namespace gqtor {
using cd = std::complex<double>;

struct Phy {
	static constexpr double kFs = 9600.0;
	static constexpr int kBody = 96, kCP = 24, kStride = kCP + kBody;
	static constexpr double kF0 = 500.0;
	int nc = 16, pilotP = 6;
	// The cyclic prefix of this block, in samples: kCP, or a longer one for a channel whose delay spread overruns it
	// (GQTOR_LONGCP, Codec::kLongCP). A row is cp + kBody samples; the carriers stay 100 Hz apart.
	int cp = kCP;
	int stride() const { return cp + kBody; }
	// DFT-spread OFDM (GQTOR_DFTS, pre3 study 2026-12-24; see dfts_rows): 0 = plain OFDM, 1 = every data row's values
	// DFT-precoded onto the row's carriers, 2 = the same with dfts_e() edge carriers a spectral taper (fewer values a row).
	int dfts = 0;
	static int dfts_e() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_DFTS_E"); int x = e ? std::atoi(e) : 4; x &= ~1; return x < 2 ? 2 : x; }(); return v; }
	int nd() const { return dfts == 2 && nc >= 8 + dfts_e() ? nc - dfts_e() : nc; }   // data values a data row carries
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
		explicit Qam(int M_, int nset = 0) : M(M_) {
			b = 0; for (int t = M; t > 1; t >>= 1) b++;
			hi = (b + 1) / 2; hq = b / 2;                      // b=1 -> 1,0 (BPSK); even b -> b/2,b/2 (square)
			const int Li = 1 << hi, Lq = 1 << hq;
			scale = std::sqrt((double(Li) * Li - 1.0 + double(Lq) * Lq - 1.0) / 3.0);
			if (scale <= 0.0) scale = 1.0;                     // (only if both axes 1 level, which b>=1 precludes)
			build_axis(hi, scale, ampI, gbI);
			build_axis(hq, scale, ampQ, gbQ);                  // hq may be 0 -> one level at 0 -> imag unused
			// GQTOR_NUC=1 (fable3, 2026-12-23; 0 = off): non-uniform levels on each axis of 64- and 256-QAM, chosen to
			// maximise what the max-log soft bits carry (generalised mutual information) at the rung's working S/N:
			// nset 1 = the lower-rate rung of each order (SL10 at 14.6 dB Es/N0, SL13 at 21.4), 2 = the upper (SL11/12
			// at 18, SL14 at 23.65); nuc_set() picks by the rung's code rate. Same mean energy, same Gray labels. (Idea:
			// the non-uniform constellations of DVB-NGH / ATSC 3.0; the levels are our own optimiser's.) BOTH ENDS.
			// White noise, blocks of 300, true timing, dB PEP, uniform -> non-uniform: SL10 21.0: 144 -> 179, 21.5: 200 ->
			// 228; SL12 24.5: 115 -> 138, 25.0: 182 -> 205; SL13 28.0: 159 -> 224, 28.5: 214 -> 255; SL14 29.5: 51 -> 99,
			// 30.0: 121 -> 164 (0.2-0.5 dB, the peak-to-average included).
			if (const int nuc = nset) {
				static const double l8[2][4] = {{0.131920, 0.399668, 0.719039, 1.142736}, {0.141002, 0.430787, 0.745646, 1.112903}};
				static const double l16[2][8] = {{0.065258, 0.195005, 0.330722, 0.472924, 0.629069, 0.804310, 1.007062, 1.252144},
				                                 {0.068682, 0.207116, 0.348847, 0.496227, 0.651970, 0.819492, 1.004000, 1.216470}};
				const int set = nuc == 2 ? 1 : 0;
				auto put = [&](int nbits, std::vector<double> &amp) {
					const int L = 1 << nbits, h = L / 2;
					if (nbits != 3 && nbits != 4) return;
					for (int n = 0; n < h; n++) { const double v = nbits == 3 ? l8[set][n] : l16[set][n]; amp[size_t(h + n)] = v; amp[size_t(h - 1 - n)] = -v; }
				};
				if (hi == hq) { put(hi, ampI); put(hq, ampQ); }
			}
		}
		static int nuc_mode() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_NUC"); return e ? std::atoi(e) : 0; }(); return v; }
		// the level set of a rung of `bits` bits a symbol and code rate `rate` (0 = uniform)
		static int nuc_set(int bits, double rate) { if (!nuc_mode()) return 0; return bits == 6 ? (rate < 0.75 ? 1 : 2) : bits == 8 ? (rate < 0.8 ? 1 : 2) : 0; }
		static double demap_axis(const uint8_t *hb, int nbits, const std::vector<double> &amp) {
			if (nbits == 0) return 0.0;
			int gv = 0;
			for (int j = 0; j < nbits; j++) gv = (gv << 1) | hb[j];
			const int L = 1 << nbits;
			for (int n = 0; n < L; n++)
				if ((n ^ (n >> 1)) == gv) return amp[size_t(n)];
			return 0.0;
		}
		cd map(const uint8_t *bits) const { return cd(demap_axis(bits, hi, ampI), demap_axis(bits + hi, hq, ampQ)); }
		// GQTOR_LOGMAP=1: the exact per-axis bit LLR (log-sum-exp over the axis' levels) instead of max-log
		static int &logmap_ref() { static int v = [] { const char *e = SIGNUM_KNOB("GQTOR_LOGMAP"); return e ? std::atoi(e) : 0; }(); return v; }
		static bool logmap() { return logmap_ref() != 0; }
		static void axis_llr(double r, double rel, double *out, int nbits, const std::vector<double> &amp,
		                     const std::vector<std::vector<uint8_t>> &gb) {
			const int L = 1 << nbits;
			if (logmap() && L > 2) {
				double d2[16]; double dmin = 1e300;
				for (int n = 0; n < L; n++) { const double d = r - amp[size_t(n)]; d2[n] = d * d; dmin = std::min(dmin, d2[n]); }
				for (int j = 0; j < nbits; j++) { double s1 = 0, s0 = 0;
					for (int n = 0; n < L; n++) { const double e = std::exp(-rel * (d2[n] - dmin)); if (gb[size_t(n)][size_t(j)]) s1 += e; else s0 += e; }
					out[j] = std::log(std::max(s0, 1e-300)) - std::log(std::max(s1, 1e-300)); }
				return;
			}
			for (int j = 0; j < nbits; j++) { double m1 = 1e18, m0 = 1e18;
				for (int n = 0; n < L; n++) { double d = r - amp[size_t(n)]; d *= d;
					if (gb[size_t(n)][size_t(j)]) { if (d < m1) m1 = d; } else { if (d < m0) m0 = d; } }
				out[j] = rel * (m1 - m0); }
		}
	};

	// The carriers over ns samples, moved by fo Hz (fo: the receive side's offset, rx_foff; 0 on the transmit side and
	// for every reference the receiver rebuilds of what was sent).
	std::vector<std::vector<cd>> table(int ns, double fo = 0.0) const {
		std::vector<std::vector<cd>> w(size_t(nc), std::vector<cd>(size_t(ns), cd(0, 0)));
		const int L = shp_origin(ns);                       // GQTOR_SHPILOT: the trailing pilot row counts its carriers' phase from its own start
		for (int k = 0; k < nc; k++) { double f = kF0 + 100.0 * k + fo; for (int i = 0; i < ns; i++) w[size_t(k)][size_t(i)] = std::polar(1.0, 2 * M_PI * f * i / kFs);
			if (L > 0) { const double fn = kF0 + 100.0 * k; for (int i = L; i < ns; i++) w[size_t(k)][size_t(i)] = std::polar(1.0, 2 * M_PI * (f * i - fn * L) / kFs); } }
		return w;
	}
	// GQTOR_SHPILOT (2026-12-29; both ends; OFF: clean channels +2 to +4 % on deterministic links, but NVIS 20 dB
	// -11 % over 26 pairs with single blocks decoding the same, cause not found: docs/md/gqtor.md): one pilot row
	// between two blocks of a burst, not two. Every block began
	// with a pilot row and ended with one, so inside a burst each block's trailing pilot row was followed at once by
	// the next block's lead pilot row: the same known row twice (1 row in 28 on SL8-SL11 and SL13, 1 in 31 on SL14,
	// 1 in 40 on SL12, 1 in 55 on SL7). Now a block's trailing pilot row is sent with its carriers' phase counted from
	// the row's own start (shp_origin), which makes it sample for sample the lead pilot row of a block, and in a burst
	// every block but the last is sent without it (Framer::make_tx_multi): the receiver's window for a block ends with
	// the next block's lead row. Each block is still decoded alone from a window of the same length with the same
	// pilots in the same places, so nothing changes in the decoder but the carrier table of that last row; the blocks
	// of a burst are Framer::pitch apart (one row less than a block's length).
	static bool shp_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_SHPILOT"); return e && std::atoi(e) != 0; }(); return v; }
	// the first sample of the trailing pilot row of a block of ns samples, whose carriers count their phase from there (0: off)
	int shp_origin(int ns) const { return shp_on() && ns >= 2 * stride() ? ns - stride() : 0; }
	// The same table, kept (GQTOR_TABCACHE, 2026-12-23, CPU for the Raspberry Pi 4; =0: made at every use): a look
	// decodes the same rung at the same offset many times (each candidate start, each second decode), and every call
	// made nc x ns sines and cosines. On a Pi 4, whose libm sincos is slow, that was 9 % of an NVIS receiver's decode
	// (perf, 2026-12-23). The entries are the same doubles table() makes. Shared by every decoding thread; at most
	// about 48 MB are kept, the least recently used dropped first.
	using Table = std::vector<std::vector<cd>>;
	static bool tabcache_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_TABCACHE"); return !e || std::atoi(e) != 0; }(); return v; }
	std::shared_ptr<const Table> table_sp(int ns, double fo = 0.0) const {
		if (!tabcache_on()) return std::make_shared<const Table>(table(ns, fo));
		struct Ent { int nc, ns, org; double fo; std::shared_ptr<const Table> t; };
		const int org = shp_origin(ns);
		static std::mutex mu; static std::vector<Ent> cache;   // most recently used last
		{
			std::lock_guard<std::mutex> lk(mu);
			for (size_t i = cache.size(); i-- > 0;)
				if (cache[i].nc == nc && cache[i].ns == ns && cache[i].org == org && std::memcmp(&cache[i].fo, &fo, sizeof fo) == 0) {
					Ent e = cache[i]; cache.erase(cache.begin() + long(i)); cache.push_back(e); return e.t;
				}
		}
		auto t = std::make_shared<const Table>(table(ns, fo));
		std::lock_guard<std::mutex> lk(mu);
		cache.push_back(Ent{nc, ns, org, fo, t});
		size_t bytes = 0; for (const auto &e : cache) bytes += size_t(e.nc) * size_t(e.ns) * sizeof(cd);
		while (cache.size() > 1 && bytes > (size_t(48) << 20)) { bytes -= size_t(cache.front().nc) * size_t(cache.front().ns) * sizeof(cd); cache.erase(cache.begin()); }
		return t;
	}
	// GQTOR_CFO_RX (2026-12-17): the frequency offset left in the received audio, which the receive side demodulates at
	// (set per decoding thread by the burst decoder for the decodes of one look; 0 = the audio was turned onto the grid).
	static double &rx_foff() { static thread_local double v = 0.0; return v; }
	struct RxFoff { double old; explicit RxFoff(double f) : old(rx_foff()) { rx_foff() = f; } ~RxFoff() { rx_foff() = old; } };
	// The known symbol carrier k sends in a pilot pulse. With 8+ carriers: Newman phases (pi k^2 / nc), so the
	// carriers do not all peak together. All-ones pilots summed every carrier in phase: the pulse was a spike,
	// peak-to-average 15-16.5 dB on the fast rungs against ~11 dB for the data, and a transmitter limited by its
	// peak power then ran ~5 dB below the average power it could have sent (measured 2026-12-05). The weak
	// rungs (fewer carriers) keep all-ones pilots.
	cd pilot(int k) const
	{
		return nc >= 8 ? std::polar(1.0, M_PI * double(k) * double(k) / double(nc)) : cd(1, 0);
	}
	// deterministic grid layout: pilot pulse, then data pulses (nc syms) with a pilot every P, trailing pilot
	// The length in samples of a block of K codewords of n coded bits at b bits a symbol: encode's output size,
	// from the layout alone (no encoding). Framer::frame_body used to encode a dummy block to learn it, which on
	// the audio thread cost ~300 ms the first time a receiver ran for every agreed rung (2026-12-06).
	int block_len(int n, int b, int K = 1) const {
		const int nsym = (n * (K < 1 ? 1 : K) + b - 1) / b;
		int np; std::vector<int> ppos; std::vector<std::pair<int,int>> dmap; layout(nsym, np, ppos, dmap);
		return np * stride();
	}
	// The pilot coherence (RxOut::rho) of a block of K codewords of n coded bits at b bits a symbol, from the pilot rows
	// alone and the plain demodulation (no static reconstruction, no decode): a cheap look at whether a block at this
	// rung and spacing is there at all (GQTOR_RHO_GATE). -1 when the window is too short or there are no full pairs.
	double pilot_rho(int n, int b, int K, const float *y, size_t ny) const {
		const int nsym = (n * (K < 1 ? 1 : K) + b - 1) / b;
		int np; std::vector<int> ppos; std::vector<std::pair<int,int>> dmap; layout(nsym, np, ppos, dmap);
		if (ny < size_t(np) * size_t(stride())) return -1;
		std::vector<std::vector<cd>> zp(ppos.size(), std::vector<cd>(size_t(nc)));
		for (size_t j = 0; j < ppos.size(); j++) {
			const int i0 = ppos[j] * stride() + cp;
			for (int k = 0; k < nc; k++) {
				const double f = kF0 + 100.0 * k + rx_foff();
				const cd step = std::polar(1.0, -2 * M_PI * f / kFs);
				const int org = ppos[j] == np - 1 ? shp_origin(np * stride()) : 0;   // GQTOR_SHPILOT: the trailing row's own phase origin
				cd ph = org ? std::polar(1.0, -2 * M_PI * (f * i0 - (kF0 + 100.0 * k) * org) / kFs) : std::polar(1.0, -2 * M_PI * f * i0 / kFs), acc = 0;
				for (int i = 0; i < kBody; i++) { acc += double(y[size_t(i0 + i)]) * ph; ph *= step; }
				zp[j][size_t(k)] = acc;
			}
		}
		double num = 0, den = 0;
		for (int k = 0; k < nc; k++) {
			cd acc = 0; double e = 0;
			for (size_t i = 0; i + 1 < ppos.size(); i++) {
				if (ppos[i + 1] - ppos[i] != pilotP + 1) continue;
				const cd za = zp[i][size_t(k)], zb = zp[i + 1][size_t(k)];   // the pilot's own phase is the same at both: it cancels
				acc += za * std::conj(zb); e += 0.5 * (std::norm(za) + std::norm(zb));
			}
			num += std::abs(acc); den += e;
		}
		return den > 0 ? num / den : -1;
	}
	void layout(int nsym, int &np, std::vector<int> &ppos, std::vector<std::pair<int,int>> &dmap) const {
		ppos.clear(); dmap.clear(); int p = 0, di = 0;
		ppos.push_back(p++);                                   // lead pilot
		const int nv = nd();                                   // (nc without DFT-spread's taper)
		int dpulses = (nsym + nv - 1) / nv;
		for (int dp = 0; dp < dpulses; dp++) {
			for (int k = 0; k < nv && di < nsym; k++) { dmap.push_back({p, k}); di++; }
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
	// than 8 carriers), which keep their on-air format.
	bool whiten() const { return nc >= 8; }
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
		dfts_rows(grid, np, ppos);
		return synth(grid, np, ppos);
	}

	// Test hook (harnesses; fable audit 2026-12-23): a block from ncoded bits already coded and placed in grid order
	// (what encode() builds as cw), so a harness can interleave codewords over several blocks of a burst.
	std::vector<float> encode_stream(const Qam &q, const std::vector<uint8_t> &cw) const {
		const int ncoded = int(cw.size()), b = q.b;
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
		dfts_rows(grid, np, ppos);
		return synth(grid, np, ppos);
	}

	// DFT-spread OFDM (GQTOR_DFTS; the idea is SC-FDMA's, LTE's uplink; our own implementation). A data row's M = nd()
	// values (dmap's second index is then the value's place in the row, not a carrier) are sent as their M-point DFT on
	// the row's carriers: the row is a single-carrier signal of M symbols in the body, with a far lower peak than nc
	// independent carriers. dfts 2: the M bins are extended cyclically by E/2 carriers at each band edge and the 2 x E
	// outermost carriers weighted by a root-raised-cosine taper (sin / cos pairs, so each bin's two copies sum to unit
	// energy): a smoother pulse, lower peaks still, for E fewer values a row. Pilot rows are not touched. A short last
	// row is the DFT of its values and zeros. The receiver equalises per carrier (dfts_eq in decode1).
	double dfts_taper(int c) const { const int E = nc - nd(); const int i = c < E ? c : (c >= nc - E ? nc - 1 - c : -1); return (i < 0 ? 1.0 : std::sin(0.5 * M_PI * (double(i) + 0.5) / double(E))) * std::sqrt(double(nc) / double(nd())); }   // (a tapered row keeps a plain row's power)
	int dfts_bin(int c) const { const int M = nd(), E = nc - M; return ((c - E / 2) % M + M) % M; }
	void dfts_rows(std::vector<std::vector<cd>> &g, int np, const std::vector<int> &ppos) const
	{
		if (!dfts) return;
		const int M = nd();
		std::vector<char> isp(size_t(np), 0); for (int pp : ppos) if (pp >= 0 && pp < np) isp[size_t(pp)] = 1;
		std::vector<cd> tw(static_cast<size_t>(M)), D(static_cast<size_t>(M));
		for (int n = 0; n < M; n++) tw[size_t(n)] = std::polar(1.0, -2 * M_PI * n / double(M));
		const double sc = 1.0 / std::sqrt(double(M));
		for (int p = 0; p < np; p++) {
			if (isp[size_t(p)]) continue;
			auto &row = g[size_t(p)];
			for (int j = 0; j < M; j++) { cd a = 0; for (int n = 0; n < M; n++) a += row[size_t(n)] * tw[size_t((j * n) % M)]; D[size_t(j)] = a * sc; }
			for (int c = 0; c < nc; c++) row[size_t(c)] = D[size_t(dfts_bin(c))] * dfts_taper(c);
		}
	}
	// grid -> waveform, with the data rows' crest-factor reduction (deterministic: the receiver repeats it to
	// know exactly what was sent, see decode's SNR)
	std::vector<float> synth(const std::vector<std::vector<cd>> &grid, int np, const std::vector<int> &ppos) const
	{
		const auto wsp = table_sp(np * stride()); const auto &w = *wsp;
		std::vector<float> y(size_t(np * stride()), 0.f);
		for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { cd s = grid[size_t(p)][size_t(k)]; const auto &wk = w[size_t(k)];
			for (int i = 0; i < stride(); i++) { int idx = p * stride() + i; y[size_t(idx)] += float((s * wk[size_t(idx)]).real()); } }
		clip_rows(y, np, ppos);
		return y;
	}
	double clip_level() const
	{
		static const double env = [] { const char *e = SIGNUM_KNOB("GQTOR_CLIP"); return e ? std::atof(e) : -1.0; }();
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
		for (int p = 0; p < np; p++) if (!isp[size_t(p)]) for (int i = cp; i < stride(); i++) { const double v = y[size_t(p * stride() + i)]; pw += v * v; cnt++; }
		if (!cnt || pw <= 0) return;
		const double A = std::sqrt(pw / double(cnt)) * std::pow(10.0, cdb / 20.0);
		// The DFT's factors exp(-2 pi i b j / 96) laid out for both loops (2026-12-29): by bin for the forward sums, by
		// sample for the inverse ones. The same factors in the same order as the one table indexed (b j) mod 96 that
		// this replaced (the bursts come out sample for sample the same), without the division in the inner loops:
		// the clipping was most of the time a burst takes to make.
		struct Tw { std::vector<double> fr, fi, ir, ii; };   // forward [b][j] re, im; inverse [j][b] re, im (im of the conjugate)
		static const Tw T = [] { Tw t; const int nb = kBody / 2;
			std::vector<cd> tw(kBody); for (int n = 0; n < kBody; n++) tw[size_t(n)] = std::polar(1.0, -2 * M_PI * n / kBody);
			t.fr.resize(size_t(nb) * kBody); t.fi.resize(size_t(nb) * kBody); t.ir.resize(size_t(nb) * kBody); t.ii.resize(size_t(nb) * kBody);
			for (int b = 0; b < nb; b++) for (int j = 0; j < kBody; j++) { const cd v = tw[size_t((b * j) % kBody)];
				t.fr[size_t(b) * kBody + size_t(j)] = v.real(); t.fi[size_t(b) * kBody + size_t(j)] = v.imag();
				t.ir[size_t(j) * size_t(nb) + size_t(b)] = v.real(); t.ii[size_t(j) * size_t(nb) + size_t(b)] = -v.imag(); }
			return t; }();
		const int nbin = kBody / 2;
		const int b0 = int(kF0 / 100.0), b1 = b0 + nc - 1;   // in-band DFT bins
		std::vector<double> x(kBody);
		std::vector<cd> X0(static_cast<size_t>(nc)), X(static_cast<size_t>(nc));
		std::vector<double> Xr(static_cast<size_t>(nc)), Xi(static_cast<size_t>(nc));
		for (int p = 0; p < np; p++) {
			if (isp[size_t(p)]) continue;
			float *row = &y[size_t(p * stride())];
			for (int j = 0; j < kBody; j++) x[size_t(j)] = row[cp + j];
			auto dft = [&](std::vector<cd> &out) {   // in-band bins only
				for (int b = b0; b <= b1; b++) {
					const double *fr = &T.fr[size_t(b) * kBody], *fi = &T.fi[size_t(b) * kBody];
					double ar = 0, ai = 0;
					for (int j = 0; j < kBody; j++) { ar += x[size_t(j)] * fr[j]; ai += x[size_t(j)] * fi[j]; }
					out[size_t(b - b0)] = cd(ar, ai);
				}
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
				for (int b = 0; b < nc; b++) { Xr[size_t(b)] = X[size_t(b)].real(); Xi[size_t(b)] = X[size_t(b)].imag(); }
				for (int j = 0; j < kBody; j++) {                      // inverse DFT of the in-band bins (real signal)
					const double *ir = &T.ir[size_t(j) * size_t(nbin) + size_t(b0)], *ii = &T.ii[size_t(j) * size_t(nbin) + size_t(b0)];
					double acc = 0;
					for (int b = 0; b < nc; b++) acc += Xr[size_t(b)] * ir[b] - Xi[size_t(b)] * ii[b];   // Re(X conj(tw))
					x[size_t(j)] = ig * 2.0 * acc / kBody;
				}
			}
			for (int j = 0; j < kBody; j++) row[cp + j] = float(x[size_t(j)]);
			for (int i = 0; i < cp; i++) row[i] = row[kBody + i];       // prefix = copy of the body's end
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
	// Test hook (harnesses only; nullptr in the modem): a genie receiver. h: the true channel per row and carrier
	// (in z's units after the pilot's own phase is taken off), used instead of the pilot estimate; sigma2 > 0: the
	// true noise per cell instead of the pilot residual. Either set skips the CW cancel, CPE and common gain.
	struct Genie { const std::vector<std::vector<cd>> *h = nullptr; double sigma2 = 0; };
	static const Genie *&genie() { static thread_local const Genie *g = nullptr; return g; }
	// Set by the burst decoder while it decodes a burst its impulse suppressor found static in (GQTOR_CE2_SKIP).
	static bool &rx_static() { static thread_local bool v = false; return v; }
	// GQTOR_CHASE2 (fable audit 2, 2026-12-23): the link layer's memory ARQ (ChaseMemory::combine, gqtor_link.hpp), set
	// thread-local around one decode. Given this copy's own soft bits of a block that failed every estimate, and an
	// attempt number from 0, it returns true with the soft bits to decode instead: this copy plus the stored copies it
	// found to be the same frame, each turned to this copy's header. chase_used reads kChaseHook when that decoded.
	using ChaseHook = std::function<bool(const std::vector<double> &, int, std::vector<double> &)>;
	static ChaseHook &chase_hook() { static thread_local ChaseHook f; return f; }
	static constexpr int kChaseHook = 1000;
	// GQTOR_CHASE2_L: which channel estimate's soft bits of a failed block the memory keeps and sums. 0 = the last
	// attempt's (the two-pilot interpolation, as the old memory); 1 = the LMMSE estimate's when it was made; 2 = the
	// block average's.
	static int chase2_l() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE2_L"); return e ? std::atoi(e) : 1; }(); return v; }
	// GQTOR_CPE_FB: the common-phase stage of the next decode1 forced (-1 = as the switches say; 0 = no slope, 1 = the
	// coarse slope, 2 = coarse + the straight-line fit)
	static int &cpe_force() { static thread_local int v = -1; return v; }
	static long &cpe_slopes() { static thread_local long v = 0; return v; }   // decodes that took a slope out (this thread)
	// CPU-bound decode extras (owner 2026-12-23: extra CPU for better decodes is fine if it backs off on slow
	// machines). cpu_lean(): set by the station from the host's CPU health (CPUadapt, set_cpu_health): while the
	// health is not OK, and for kCpuFbHoldS after, the extras are left out (degrade, never fail). Off-line runs
	// (simulators, det links, replays) never set it. lean_skips(): extras left out, for the station's report.
	static std::atomic<bool> &cpu_lean() { return cpu_lean_flag(); }   // (ldpc.hpp: shared with the M-FSK floor; lean_now())
	static std::atomic<long> &lean_skips() { return cpu_lean_skips(); }
	struct RxOut { bool ok = false; int iters = 0; std::vector<uint8_t> info; double snr_db = -99; double snr_rob = -99; double rho = -1; int gap = 0; double sel_db = -1; int lsq_rows = 0; std::vector<float> dd_w; bool near = false; };   // near: failed, every codeword's share of failed checks under 0.35 (GQTOR_CPE_FB)   // sel_db: frequency selectivity (see below); lsq_rows: rows rebuilt (GQTOR_LSQ); dd_w: GQTOR_DDIMP weights for a second decode
	// decode a received waveform at the given rung.
	//   cw_cancel   = per-carrier CW cancellation (frequency-domain auto-notch) for narrowband QRM.
	//   blank_sigma = impulse blanking (time-domain) for QRN: >0 zeroes samples whose |y| exceeds
	//                 blank_sigma x the robust (MAD) noise estimate; 0 = off. Production gates this on
	//                 detected impulse activity (blanking clean high-PAPR peaks hurts a little).
	// chase: soft bits kept from earlier failed copies of (perhaps) this block; tried one at a time, added to this
	// copy's, only when this copy fails alone. llr_out: this copy's own soft bits. chase_used: which one decoded.
	// GQTOR_CFO_RX: the received audio is real, so a carrier at f_k + fo is also at -(f_k + fo), and over a 96-sample
	// body that image is orthogonal to the carriers only when 2 fo is a multiple of 100 Hz (each carrier then leaks
	// into the others up to ~-17 dB at fo = 25 Hz, the low carriers worst). The rows are then solved with the image
	// terms in the model (img_ls). rx_fo: the offset the receive side demodulates at; img_on: whether it has images.
	double rx_fo() const { return genie() ? 0.0 : rx_foff(); }
	bool img_on() const { return std::fabs(std::remainder(2.0 * rx_fo(), 100.0)) > 0.01; }
	// S[k * nc + l] = sum over row p's body of w_k w_l (the carriers' sum frequency; a geometric series)
	void img_sums(int p, int np, std::vector<cd> &S) const
	{
		S.assign(size_t(nc) * size_t(nc), cd(0, 0));
		const double fo = rx_fo(), i0 = double(p * stride() + cp);
		const int org = p == np - 1 ? shp_origin(np * stride()) : 0;   // GQTOR_SHPILOT: the trailing row's own phase origin
		for (int k = 0; k < nc; k++) for (int l = k; l < nc; l++) {
			const double th = 2 * M_PI * (2 * kF0 + 100.0 * (k + l) + 2 * fo) / kFs;
			const double a0 = org ? th * i0 - 2 * M_PI * (2 * kF0 + 100.0 * (k + l)) / kFs * double(org) : th * i0;
			const cd v = std::polar(1.0, a0) * (std::polar(1.0, th * kBody) - 1.0) / (std::polar(1.0, th) - 1.0);
			S[size_t(k) * size_t(nc) + size_t(l)] = S[size_t(l) * size_t(nc) + size_t(k)] = v;
		}
	}
	// A row's least-squares carriers with the image terms, from its plain demodulation zb (B'y / 48): what the plain
	// demodulation would be without images. Unchanged on failure.
	void img_ls(int p, int np, std::vector<cd> &zb) const
	{
		std::vector<double> rhs(static_cast<size_t>(2 * nc)), f;
		for (int k = 0; k < nc; k++) { rhs[size_t(k)] = 0.5 * kBody * zb[size_t(k)].real(); rhs[size_t(nc + k)] = 0.5 * kBody * zb[size_t(k)].imag(); }
		std::vector<cd> out(static_cast<size_t>(nc));
		if (wls_row({}, p, np, {}, {}, rhs, out, f, false)) zb = out;
	}
	// One row's weighted least squares: (B'GB) theta = rhs, with B'GB = 48 I - sum_j rr_j b_j b_j' (R = 1 - G sparse:
	// the samples idxs with weight 1 - rr), b = the carriers' columns at a sample (cos for Re z_k, -sin for Im z_k).
	// rhs = B'Gx (2 nc entries, Re parts then Im parts). zp (out): the carriers; f (out): each carrier's noise factor,
	// diag((B'GB)^-1) x 48 averaged over its two parts (1 = an untouched row). false: singular (left unchanged).
	// p: the row (for the image terms, GQTOR_CFO_RX: B'B = 48 I + 1/2 [[Re S, -Im S], [-Im S, -Re S]], img_sums).
	// base: a weight every sample of the row has in common (GQTOR_LSQ_FLOOR): G = base I - diag(rr), so B'GB =
	// base B'B - sum_j rr_j b_j b_j' and only the samples that differ from it cost a rank-one update. f is then
	// relative to a row of weight base (the common weight scales signal and noise alike).
	// idx0, d0 (GQTOR_LSQ_FLOOR): samples whose weight differs from base by a little, d0 (either sign), left out of
	// the matrix M~ that is factored: the true matrix is M = M~ - D, D = sum_j d0_j b_j b_j', and the solution is
	// taken to first order in D, theta = M~^-1 rhs + M~^-1 D M~^-1 rhs (two more triangular solves and one pass over
	// those samples, no matrix update). rhs must be the exact B'Gx. What is left is second order in d0.
	bool wls_row(const std::vector<std::vector<cd>> &w, int p, int np, const std::vector<int> &idxs, const std::vector<double> &rr,
	             std::vector<double> &rhs, std::vector<cd> &zp, std::vector<double> &f, bool want_f = true, double base = 1.0,
	             const std::vector<int> *idx0 = nullptr, const std::vector<double> *d0 = nullptr) const
	{
		const int n2 = 2 * nc;
		std::vector<double> M(size_t(n2) * size_t(n2), 0.0), col(static_cast<size_t>(n2));
		for (int a = 0; a < n2; a++) M[size_t(a) * size_t(n2) + size_t(a)] = 0.5 * kBody * base;
		if (img_on()) {
			std::vector<cd> S; img_sums(p, np, S);
			for (int k = 0; k < nc; k++) for (int l = 0; l < nc; l++) {
				const cd v = 0.5 * base * S[size_t(k) * size_t(nc) + size_t(l)];
				if (l <= k) M[size_t(k) * size_t(n2) + size_t(l)] += v.real();
				M[size_t(nc + k) * size_t(n2) + size_t(l)] -= v.imag();
				if (l <= k) M[size_t(nc + k) * size_t(n2) + size_t(nc + l)] -= v.real();
			}
		}
		for (size_t j = 0; j < idxs.size(); j++) {
			const int idx = idxs[j];
			for (int k = 0; k < nc; k++) { const cd e = w[size_t(k)][size_t(idx)]; col[size_t(k)] = e.real(); col[size_t(nc + k)] = -e.imag(); }
			for (int a = 0; a < n2; a++) { const double ca = rr[j] * col[size_t(a)]; double *row = &M[size_t(a) * size_t(n2)];
				for (int b2 = 0; b2 <= a; b2++) row[b2] -= ca * col[size_t(b2)]; }
		}
		for (int a = 0; a < n2; a++) {                                  // Cholesky (lower), in place
			for (int b2 = 0; b2 <= a; b2++) {
				double s = M[size_t(a) * size_t(n2) + size_t(b2)];
				for (int c = 0; c < b2; c++) s -= M[size_t(a) * size_t(n2) + size_t(c)] * M[size_t(b2) * size_t(n2) + size_t(c)];
				if (a == b2) { if (s <= 1e-6) return false; M[size_t(a) * size_t(n2) + size_t(a)] = std::sqrt(s); }
				else M[size_t(a) * size_t(n2) + size_t(b2)] = s / M[size_t(b2) * size_t(n2) + size_t(b2)];
			}
		}
		auto solve = [&](std::vector<double> &v) {                      // L L' x = v, in place
			for (int a = 0; a < n2; a++) { double s = v[size_t(a)]; for (int c = 0; c < a; c++) s -= M[size_t(a) * size_t(n2) + size_t(c)] * v[size_t(c)]; v[size_t(a)] = s / M[size_t(a) * size_t(n2) + size_t(a)]; }
			for (int a = n2 - 1; a >= 0; a--) { double s = v[size_t(a)]; for (int c = a + 1; c < n2; c++) s -= M[size_t(c) * size_t(n2) + size_t(a)] * v[size_t(c)]; v[size_t(a)] = s / M[size_t(a) * size_t(n2) + size_t(a)]; }
		};
		solve(rhs);
		if (idx0 && d0 && !idx0->empty()) {                             // + M~^-1 D (M~^-1 rhs)
			std::vector<double> u(static_cast<size_t>(n2), 0.0);
			for (size_t j = 0; j < idx0->size(); j++) {
				const int idx = (*idx0)[j];
				double dot = 0;
				for (int k = 0; k < nc; k++) { const cd e = w[size_t(k)][size_t(idx)]; dot += e.real() * rhs[size_t(k)] - e.imag() * rhs[size_t(nc + k)]; }
				const double g = (*d0)[j] * dot;
				for (int k = 0; k < nc; k++) { const cd e = w[size_t(k)][size_t(idx)]; u[size_t(k)] += g * e.real(); u[size_t(nc + k)] -= g * e.imag(); }
			}
			solve(u);
			for (int a = 0; a < n2; a++) rhs[size_t(a)] += u[size_t(a)];
		}
		for (int k = 0; k < nc; k++) zp[size_t(k)] = cd(rhs[size_t(k)], rhs[size_t(nc + k)]);
		if (!want_f) return true;
		// diag(M^-1)_a = sum_r (L^-1)_{r a}^2; column a of L^-1 by a forward solve L v = e_a
		std::vector<double> dg(static_cast<size_t>(n2), 0.0), v(static_cast<size_t>(n2));
		for (int a = 0; a < n2; a++) {
			std::fill(v.begin(), v.end(), 0.0); v[size_t(a)] = 1.0;
			double s2 = 0;
			for (int r2 = a; r2 < n2; r2++) { double s = v[size_t(r2)]; for (int c = a; c < r2; c++) s -= M[size_t(r2) * size_t(n2) + size_t(c)] * v[size_t(c)]; v[size_t(r2)] = s / M[size_t(r2) * size_t(n2) + size_t(r2)]; s2 += v[size_t(r2)] * v[size_t(r2)]; }
			dg[size_t(a)] = s2;
		}
		for (int k = 0; k < nc; k++) f[size_t(k)] = std::max(1.0, 0.25 * kBody * base * (dg[size_t(k)] + dg[size_t(nc + k)]));
		return true;
	}

	// GQTOR_DDIMP: rounds of the decision-directed static estimate (decode1, the end; 0 = off; 2 by default since
	// 2026-12-20, corpus replay: wip/snr-results/replay2-2026-12-20.md); GQTOR_DDIMP_GATE: how near a failed block must
	// have come (its worst codeword's share of failed checks under it). Default 0.35 with the flooding schedule, 0.30
	// with the layered one (GQTOR_LDPC_LAYER, the default): a failed layered decode ends with fewer failed checks, so
	// at 0.35 far more blocks counted as near. Corpus replay 2026-12-20 (DDIMP + layered against neither): decode
	// time +33-39 % at 0.35, +12-13 % at 0.30 for nearly the same blocks (NVIS +218 against +222), ~0 % at 0.25 but
	// NVIS only +159.
	static int ddimp_rounds() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_DDIMP"); return e ? std::atoi(e) : 2; }(); return v; }
	static double ddimp_gate() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_DDIMP_GATE"); return e ? std::atof(e) : Ldpc::layered() ? 0.30 : 0.35; }(); return v; }
	// Reconstruction demod of the rows the soft impulse suppressor touched (idea 1 of wip/snr-plan, 2026-12-07).
	// soften_impulses scales a sample it thinks carries a crash toward zero. Inside one 96-sample body that is a
	// window on the row, and a window spreads each carrier into the others: with p of the samples taken out every
	// carrier keeps (1-p) of itself and gets ~p of the rest as interference, SIR ~ (1-p)/p, ~10.6 dB at the
	// simulator's NVIS static (8 % of samples) whatever the background. The carriers are the only thing in the band,
	// so the row is over-determined (2 nc real unknowns, 96 samples) and the missing samples can be filled in from
	// the trusted ones:
	//   mode 1 (iterative, Papoulis-Gerchberg): synthesise the row from the carrier estimates, put the synthesis
	//     into each sample in proportion to its static probability (y + (1-g) s), demodulate again; GQTOR_LSQ_IT passes;
	//   mode 2 (direct): the weighted least-squares solution, (B'GB) theta = B'y with G = diag(g), B the carriers'
	//     cos/sin columns over the body. Mode 1 converges to the same point (B'B = 48 I over a body, so the fixed point
	//     of mode 1 is exactly this system); mode 2 also gives each carrier's noise from diag((B'GB)^-1).
	// lsqf[p][k] (out): the factor the row's noise rose by for carrier k (1 = row untouched), for the soft bits.
	// Only rows where the suppressor took out at least half a sample's worth are touched: a clean block is unchanged.
	// Returns the number of rows changed.
	int reconstruct_rows(const std::vector<float> &y, const float *gw, int np, const std::vector<std::vector<cd>> &w,
	                     std::vector<std::vector<cd>> &z, std::vector<std::vector<double>> &lsqf, int mode) const
	{
		static const int iters = [] { const char *e = SIGNUM_KNOB("GQTOR_LSQ_IT"); return e ? std::max(1, std::atoi(e)) : 3; }();
		int changed = 0;
		std::vector<int> idxs; std::vector<double> rr;
		for (int p = 0; p < np; p++) {
			idxs.clear(); rr.clear(); double rsum = 0;
			for (int i = 0; i < kBody; i++) {
				const int idx = p * stride() + cp + i;
				if (size_t(idx) >= y.size()) break;
				const double r = 1.0 - double(gw[idx]);
				if (r > 1e-4) { idxs.push_back(idx); rr.push_back(r); rsum += r; }
			}
			if (rsum < 0.5) continue;
			changed++;
			std::vector<cd> &zp = z[size_t(p)];
			if (mode == 1) {
				const std::vector<cd> zy = zp;                          // the demod of the suppressed samples
				for (int it = 0; it < iters; it++) {
					std::vector<cd> add(size_t(nc), cd(0, 0));
					for (size_t j = 0; j < idxs.size(); j++) {
						const int idx = idxs[j];
						double s = 0;
						for (int k = 0; k < nc; k++) s += (zp[size_t(k)] * w[size_t(k)][size_t(idx)]).real();
						const double v = rr[j] * s;
						for (int k = 0; k < nc; k++) add[size_t(k)] += v * std::conj(w[size_t(k)][size_t(idx)]);
					}
					for (int k = 0; k < nc; k++) zp[size_t(k)] = zy[size_t(k)] + add[size_t(k)] * (2.0 / kBody);
				}
				const double f = double(kBody) / std::max(1.0, double(kBody) - rsum);
				for (int k = 0; k < nc; k++) lsqf[size_t(p)][size_t(k)] = f;
			} else {
				std::vector<double> rhs(static_cast<size_t>(2 * nc));             // B'y = 48 z (the plain demod of y)
				for (int k = 0; k < nc; k++) { rhs[size_t(k)] = 0.5 * kBody * zp[size_t(k)].real(); rhs[size_t(nc + k)] = 0.5 * kBody * zp[size_t(k)].imag(); }
				if (!wls_row(w, p, np, idxs, rr, rhs, zp, lsqf[size_t(p)])) { changed--; continue; }
			}
		}
		return changed;
	}

	// Mode 3 (2026-12-07): find the static from the RESIDUAL, then solve. Modes 1/2 take the suppressor's weights as
	// given, and measured through atmos (wip/snr-results/idea-1.md) that is the weak part: the two-Gaussian fit on the
	// raw samples sees the impulses against signal-plus-noise, missed ~a third of them under NVIS static at 25 dB PEP
	// (post-suppression SINR 9.5 dB, where the same rows with every impulse known and filled in read 21 dB) and found
	// nothing at 35 dB, where the impulses are about as strong as the signal. Take the signal out first and the
	// impulses stand ~30 dB over what is left (the background). So, per block, on the ORIGINAL samples x:
	//   solve every row by weighted least squares (weights: the suppressor's, or 1) -> synthesise the rows -> the
	//   residual x - s holds the background and the static only -> a two-Gaussian fit over the block's residuals
	//   gives each sample's static probability r -> solve again with weights 1 - r; GQTOR_LSQ_IT rounds.
	// No second component in the residual (a clean or fading block): nothing is changed and 0 is returned.
	// lsqf as in reconstruct_rows. Returns the number of rows changed.
	int reconstruct_iter(const float *x, size_t n, const float *gw, int np, const std::vector<std::vector<cd>> &w,
	                     std::vector<std::vector<cd>> &z, std::vector<std::vector<double>> &lsqf) const
	{
		static const int iters = [] { const char *e = SIGNUM_KNOB("GQTOR_LSQ_IT"); return e ? std::max(1, std::atoi(e)) : 3; }();
		if (n < size_t(np) * size_t(stride())) return 0;
		std::vector<std::vector<cd>> zx(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));   // plain demod of x
		for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { const auto &wk = w[size_t(k)]; cd acc = 0;
			for (int i = 0; i < kBody; i++) { const int idx = p * stride() + cp + i; acc += double(x[idx]) * std::conj(wk[size_t(idx)]); }
			zx[size_t(p)][size_t(k)] = acc * (2.0 / kBody); }
		std::vector<std::vector<cd>> zu = zx;                       // ... without the image terms (GQTOR_CFO_RX; = zx else)
		if (img_on()) for (int p = 0; p < np; p++) img_ls(p, np, zu[size_t(p)]);
		const size_t nb = size_t(np) * size_t(kBody);
		std::vector<double> r(nb, 0.0), e(nb, 0.0);                  // per body sample (row p, i): p * kBody + i
		if (gw) for (int p = 0; p < np; p++) for (int i = 0; i < kBody; i++) r[size_t(p) * kBody + size_t(i)] = 1.0 - double(gw[p * stride() + cp + i]);
		std::vector<std::vector<cd>> zs = zu;
		// First flag, hard, the samples whose plain-demod residual (the out-of-band part of the row: background and static
		// only) is over 8 robust sigmas (GQTOR_LSQ_INIT=k; 0 = off). Without it the first fit, on residuals where every
		// crash still leaks into its neighbours, settled on a worse point: NVIS static at 35 dB PEP, 20.6 dB SINR -> 25.5 dB.
		{
			static const double kinit = [] { const char *e2 = SIGNUM_KNOB("GQTOR_LSQ_INIT"); return e2 ? std::atof(e2) : 8.0; }();
			if (kinit > 0) {
				for (int p = 0; p < np; p++) for (int i = 0; i < kBody; i++) {
					const int idx = p * stride() + cp + i; double s = 0;
					for (int k = 0; k < nc; k++) s += (zu[size_t(p)][size_t(k)] * w[size_t(k)][size_t(idx)]).real();
					e[size_t(p) * kBody + size_t(i)] = std::fabs(double(x[idx]) - s);
				}
				std::vector<double> t = e;
				std::nth_element(t.begin(), t.begin() + long(nb / 2), t.end());
				const double thr = kinit * 1.4826 * t[nb / 2];
				for (size_t i = 0; i < nb; i++) if (e[i] > thr) r[i] = 1.0;
			}
		}
		std::vector<std::vector<double>> f(size_t(np), std::vector<double>(size_t(nc), 1.0));
		std::vector<int> idxs, idx0; std::vector<double> rr, d0; std::vector<double> rhs(static_cast<size_t>(2 * nc));
		bool found = false;
		// GQTOR_LSQ_FLOOR (default 0.05; 0 = every sample its own weight, as before 2026-12-29): the two-Gaussian fit
		// gives EVERY sample of a block with static in it a small static probability (~0.01 for a sample with no
		// residual at all), so each row's solve paid a rank-one update of the 2nc x 2nc matrix for all 96 samples (the
		// largest single cost of an OFDM decode: 45 % of a clean SL9 burst's, where the transmitter's own clipping is
		// what the fit finds). The samples under the floor now share one weight in the matrix, their mean r0: B'GB =
		// (1 - r0) B'B less the updates of the samples over the floor only (weight r - r0); what each small weight
		// differs from r0 by is put back to first order in the solution (wls_row, idx0 / d0), so the answer differs
		// from the full solve only in second order of those differences (under 0.05).
		static const double rfloor = [] { const char *e2 = SIGNUM_KNOB("GQTOR_LSQ_FLOOR"); return e2 ? std::atof(e2) : 0.05; }();
		for (int it = 0; it <= iters; it++) {
			bool solved = false;                                  // a row of this round had a sample to weigh down
			for (int p = 0; p < np; p++) {
				idxs.clear(); rr.clear(); idx0.clear(); d0.clear();
				double r0 = 0;
				if (rfloor > 0) {
					// (a weight of 1e-3 or less counts as none, as in the full solve)
					auto rv = [&](int i) { const double ri = r[size_t(p) * kBody + size_t(i)]; return ri > 1e-3 ? ri : 0.0; };
					int n0 = 0; bool any = false;
					for (int i = 0; i < kBody; i++) { const double ri = rv(i); if (ri < rfloor) { r0 += ri; n0++; } any = any || ri > 0; }
					if (!any) n0 = 0;                                 // nothing to weigh down: the plain demod
					r0 = n0 ? r0 / n0 : 0.0;
					if (any) for (int i = 0; i < kBody; i++) { const double ri = rv(i);
						if (ri >= rfloor) { idxs.push_back(p * stride() + cp + i); rr.push_back(ri - r0); }
						else if (ri != r0) { idx0.push_back(p * stride() + cp + i); d0.push_back(ri - r0); } }
				} else
				for (int i = 0; i < kBody; i++) { const double ri = r[size_t(p) * kBody + size_t(i)]; if (ri > 1e-3) { idxs.push_back(p * stride() + cp + i); rr.push_back(ri); } }
				zs[size_t(p)] = zu[size_t(p)];
				std::fill(f[size_t(p)].begin(), f[size_t(p)].end(), 1.0);
				if (idxs.empty() && idx0.empty()) continue;
				solved = true;
				const double base = 1.0 - r0;
				// B'Gx = base B'x - sum_j (r_j - r0) x_j b_j = 48 base zx - ... (every sample, over the floor or under it)
				for (int k = 0; k < nc; k++) { rhs[size_t(k)] = 0.5 * kBody * base * zx[size_t(p)][size_t(k)].real(); rhs[size_t(nc + k)] = 0.5 * kBody * base * zx[size_t(p)][size_t(k)].imag(); }
				for (size_t j = 0; j < idxs.size(); j++) {
					const double v = rr[j] * double(x[idxs[j]]);
					for (int k = 0; k < nc; k++) { const cd ew = w[size_t(k)][size_t(idxs[j])]; rhs[size_t(k)] -= v * ew.real(); rhs[size_t(nc + k)] += v * ew.imag(); }
				}
				for (size_t j = 0; j < idx0.size(); j++) {
					const double v = d0[j] * double(x[idx0[j]]);
					for (int k = 0; k < nc; k++) { const cd ew = w[size_t(k)][size_t(idx0[j])]; rhs[size_t(k)] -= v * ew.real(); rhs[size_t(nc + k)] += v * ew.imag(); }
				}
				if (!wls_row(w, p, np, idxs, rr, rhs, zs[size_t(p)], f[size_t(p)], it == iters, base, &idx0, &d0)) { zs[size_t(p)] = zu[size_t(p)]; std::fill(f[size_t(p)].begin(), f[size_t(p)].end(), 1.0); }
			}
			if (it == iters) break;
			for (int p = 0; p < np; p++) for (int i = 0; i < kBody; i++) {
				const int idx = p * stride() + cp + i; double s = 0;
				for (int k = 0; k < nc; k++) s += (zs[size_t(p)][size_t(k)] * w[size_t(k)][size_t(idx)]).real();
				e[size_t(p) * kBody + size_t(i)] = double(x[idx]) - s;
			}
			// two-Gaussian fit of the residuals (as soften_impulses, on the residual instead of the samples)
			std::vector<double> t(nb); for (size_t i = 0; i < nb; i++) t[i] = e[i] * e[i];
			std::nth_element(t.begin(), t.begin() + long(nb / 2), t.end());
			double v0 = t[nb / 2] / 0.4549 + 1e-12, v1 = 30.0 * v0, q = 0.05;
			bool imp = true;
			std::vector<double> rp(nb, 0.0);
			for (int em = 0; em < 12; em++) {
				double s0e = 0, s1e = 0, w1 = 0;
				const double c0 = 1.0 / std::sqrt(v0), c1 = 1.0 / std::sqrt(v1);
				for (size_t i = 0; i < nb; i++) {
					const double ee = e[i] * e[i];
					const double p1 = q * c1 * std::exp(-0.5 * ee / v1), p0 = (1.0 - q) * c0 * std::exp(-0.5 * ee / v0);
					const double ri = p1 / (p0 + p1 + 1e-300);
					rp[i] = ri; w1 += ri; s1e += ri * ee; s0e += (1.0 - ri) * ee;
				}
				q = std::min(0.3, std::max(1e-5, w1 / double(nb)));
				v1 = std::max(s1e / std::max(w1, 1e-9), 1.0001 * v0);
				v0 = std::max(s0e / std::max(double(nb) - w1, 1e-9), 1e-12);
				if (v1 < 4.0 * v0) { imp = false; break; }
			}
			{ static const bool dbg = SIGNUM_KNOB("GQTOR_LSQ_DBG") != nullptr; if (dbg) std::fprintf(stderr, "[lsq3] it %d imp %d q %.4f v1/v0 %.1f v0 %.4g\n", it, int(imp), q, v1 / v0, v0); }
			static const double kq = [] { const char *e2 = SIGNUM_KNOB("GQTOR_LSQ_Q"); return e2 ? std::atof(e2) : 0.05; }();
			if (!imp || q < 2e-3 || q * v1 / v0 < kq) {
				if (it == 0 && !gw) return 0;                         // no static in this block
				if (!solved) break;                                   // every row was the plain demod already: the rounds left would
				                                                      // fit the same residual and end here too (zs = zu, f = 1)
				std::fill(r.begin(), r.end(), 0.0);                   // the suppressor's find was not static: plain demod
				continue;
			}
			found = true;
			r = rp;
			{ static const double hard = [] { const char *e2 = SIGNUM_KNOB("GQTOR_LSQ_HARD"); return e2 ? std::atof(e2) : 0.0; }();
			  if (hard > 0) for (double &v : r) v = v > hard ? 1.0 : 0.0; }
		}
		if (!found && !gw) return 0;
		int changed = 0;
		for (int p = 0; p < np; p++) {
			bool ch = false; for (int k = 0; k < nc; k++) if (zs[size_t(p)][size_t(k)] != z[size_t(p)][size_t(k)]) ch = true;
			changed += ch;
		}
		z = zs; lsqf = f;
		return changed;
	}

	// The channel's delay window from pilot rows zp (each nc carriers, the pilot's phase taken off): the delay power
	// profile over one period (10 ms at 100 Hz spacing, 0.25 ms grid), and the smallest circular arc that holds every
	// point over dfac x the profile's floor (its 20th percentile), widened by tmarg ms each side, at least tmin ms.
	// tc: the arc's centre, T: its length, both ms; tc is where a path sits in the DFT window, 0..2.5 ms is inside the
	// prefix. Returns the peak over the floor (how clearly there is a channel at all).
	// outside (when not null): the share of the profile's power over its floor that no window of win_ms holds, at the
	// best placement: how much of the channel a prefix that long leaves out (GQTOR_LONGCP; ~0 for paths within it).
	static int arc_win() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_ARC_WIN"); return e ? std::atoi(e) : 2; }(); return v; }
	static double delay_arc(const std::vector<std::vector<cd>> &zp, double &tc, double &T, double dfac = 6.0, double tmin = 1.0, double tmarg = 0.5,
	                        double *outside = nullptr, double win_ms = 2.75)
	{
		constexpr int NG = 40; const double dtau = 10.0 / NG;   // ms
		// GQTOR_ARC_WIN=1 (hiSL, 2026-12-19; off until proven): a Hann taper over the carriers, and the floor never more
		// than 30 dB under the peak. With the plain sum one path's profile is the Dirichlet kernel: sidelobes of -13 dB
		// that stand over 6 x the floor once the noise is low, so on a clean channel the arc took the sidelobes for paths
		// (T 2.5-6 ms for one path on the 22-carrier rungs from ~20 dB, so CE smoothed across far fewer carriers than it
		// could). On SL11's 20 carriers the kernel's zeros fall exactly on the 0.25 ms grid: the floor was ~0, every
		// point counted, T = 9 ms and a random centre, and GQTOR_TCENTER moved the window by a whole prefix. SL11 then
		// decoded LESS as the S/N rose (AWGN: 88 % of blocks at 25.9 dB PEP, 38 % at 27.9, none at 30-60).
		// GQTOR_ARC_WIN=2: the floor rule alone, no taper. Only a profile whose floor reads more than 30 dB under its peak
		// changes: SL11's from ~20 dB S/N, the 22-carrier rungs' only well above their thresholds (SL10 at 40 dB: one
		// path read 4 ms instead of 6).
		// -1 (the default 2026-12-19 to 12-20): the floor rule (=2) on the 20-carrier rows only (SL11), where the zero
		// floor is a bug; every other rung as =0. Default since 2026-12-20: 2 on every rung (corpus replays: SL13/SL14
		// gained, nothing lost on any channel; wip/snr-results/replay2-2026-12-20.md).
		const size_t nc0 = zp.empty() ? 0 : zp[0].size();
		const bool wn = arc_win() == 1, fclamp = arc_win() > 0 || (arc_win() < 0 && nc0 == 20);
		std::vector<double> E(NG, 0.0);
		for (int g = 0; g < NG; g++) {
			const double tau = g * dtau * 1e-3;
			for (const auto &row : zp) { cd a = 0; const double nk = double(row.size());
				for (size_t k = 0; k < row.size(); k++) a += row[k] * std::polar(wn ? 0.5 - 0.5 * std::cos(2 * M_PI * (double(k) + 0.5) / nk) : 1.0, 2 * M_PI * 100.0 * double(k) * tau);
				E[size_t(g)] += std::norm(a); }
		}
		std::vector<double> srt = E; std::sort(srt.begin(), srt.end());
		const double fl = std::max(fclamp ? srt[NG - 1] * 1e-3 : 0.0, std::max(srt[NG / 5], 1e-30));
		if (outside) {
			const int nw = std::max(1, int(std::lround(win_ms / dtau)) + 1);
			double tot = 0, bw = 0;
			for (int g = 0; g < NG; g++) tot += std::max(0.0, E[size_t(g)] - fl);
			for (int g = 0; g < NG; g++) { double w = 0; for (int j = 0; j < nw; j++) w += std::max(0.0, E[size_t((g + j) % NG)] - fl); bw = std::max(bw, w); }
			*outside = tot > 0 ? 1.0 - bw / tot : 0.0;
		}
		std::vector<int> mk; for (int g = 0; g < NG; g++) if (E[size_t(g)] > dfac * fl) mk.push_back(g);
		if (mk.empty()) { int gm = int(std::max_element(E.begin(), E.end()) - E.begin()); tc = gm * dtau; T = tmin; }
		else {
			int best_gap = -1, best_i = 0; const int nm = int(mk.size());
			for (int i = 0; i < nm; i++) { const int a = mk[size_t(i)], b2 = mk[size_t((i + 1) % nm)]; const int gap = nm == 1 ? NG : (b2 - a + NG) % NG; if (gap > best_gap) { best_gap = gap; best_i = i; } }
			const int start = mk[size_t((best_i + 1) % nm)], end = mk[size_t(best_i)];
			const double len = nm == 1 ? 0.0 : double((end - start + NG) % NG) * dtau;
			T = std::max(tmin, len + 2 * tmarg); tc = std::fmod(start * dtau + len / 2, 10.0);
		}
		if (T > 9.0) T = 9.0;
		return srt[NG - 1] / fl;
	}

	// The channel's paths from pilot rows zp, by iterative peak removal (2026-12-25, for GQTOR_TC_VERIFY): the delay with the
	// most power over all rows (0.05 ms grid over the 10 ms period), each row's gain there, that path's exact response
	// taken out of every row, again, until what is left is under 6 x the residual's median or 30 dB under the first
	// path (at most 6 paths). tc / T: the smallest circular arc holding the paths found, widened by tmarg ms each side,
	// at least tmin ms. expl (when not null): the share of the rows' power the paths found take out. Returns the number
	// of paths (0: nothing stood out; tc / T untouched).
	// Why: delay_arc's profile of ONE path is the carriers' Dirichlet kernel, whose sidelobes (-13, -18, -21 dB on 16
	// carriers) stand over its threshold once the S/N is high. One path then read as a 4-6 ms spread whose centre fell
	// wherever the borderline sidelobes did, and GQTOR_TCENTER moved the window by -14 / +20 samples on a clean channel
	// (simulator, clean 35 dB: the first SL13 burst read 19-25 dB where the rest read 26-27, so the advice dropped the
	// link 3 rungs; a later SL13 burst moved 20 samples was lost whole).
	static int delay_paths(const std::vector<std::vector<cd>> &zp, double &tc, double &T, double tmin = 1.0, double tmarg = 0.5, double *expl = nullptr)
	{
		if (zp.empty() || zp[0].empty()) return 0;
		constexpr int NG = 200; const double dtau = 10.0 / NG;   // ms
		const size_t nc0 = zp[0].size();
		std::vector<std::vector<cd>> st(NG, std::vector<cd>(nc0));
		for (int g = 0; g < NG; g++) for (size_t k = 0; k < nc0; k++) st[size_t(g)][k] = std::polar(1.0, 2 * M_PI * 100.0 * double(k) * (g * dtau * 1e-3));
		std::vector<std::vector<cd>> r = zp;
		auto profile = [&](std::vector<double> &P) {
			P.assign(NG, 0.0);
			for (int g = 0; g < NG; g++) for (const auto &row : r) { cd a = 0; const size_t n = std::min(row.size(), nc0); for (size_t k = 0; k < n; k++) a += row[k] * st[size_t(g)][k]; P[size_t(g)] += std::norm(a); }
		};
		std::vector<double> P; std::vector<int> paths; double p0 = 0;
		for (int it = 0; it < 6; it++) {
			profile(P);
			const int gm = int(std::max_element(P.begin(), P.end()) - P.begin());
			std::vector<double> srt = P; std::nth_element(srt.begin(), srt.begin() + NG / 2, srt.end());
			const double med = std::max(srt[NG / 2], 1e-30);
			if (it == 0) p0 = P[size_t(gm)];
			if (P[size_t(gm)] < 6.0 * med || P[size_t(gm)] < 1e-3 * p0) break;
			paths.push_back(gm);
			for (auto &row : r) { cd a = 0; const size_t n = std::min(row.size(), nc0); for (size_t k = 0; k < n; k++) a += row[k] * st[size_t(gm)][k];
				const cd h = a / double(n); for (size_t k = 0; k < n; k++) row[k] -= h * std::conj(st[size_t(gm)][k]); }
		}
		if (expl) { double tot = 0, res = 0; for (const auto &row : zp) for (const cd &v : row) tot += std::norm(v); for (const auto &row : r) for (const cd &v : row) res += std::norm(v); *expl = tot > 0 ? 1.0 - res / tot : 0.0; }
		if (paths.empty()) return 0;
		std::sort(paths.begin(), paths.end()); paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
		const int nm = int(paths.size());
		int best_gap = -1, best_i = 0;
		for (int i = 0; i < nm; i++) { const int gap = nm == 1 ? NG : (paths[size_t((i + 1) % nm)] - paths[size_t(i)] + NG) % NG; if (gap > best_gap) { best_gap = gap; best_i = i; } }
		const int start = paths[size_t((best_i + 1) % nm)], end = paths[size_t(best_i)];
		const double len = nm == 1 ? 0.0 : double((end - start + NG) % NG) * dtau;
		T = std::min(9.0, std::max(tmin, len + 2 * tmarg)); tc = std::fmod(start * dtau + len / 2, 10.0);
		return nm;
	}

	// GQTOR_CE_NFB (hiphy2, 2026-12-14): where CE's per-carrier noise (GQTOR_CE_NOISE) is used besides the CE decode
	// itself. 2 = also in the two-pilot interpolation decode after a failed CE block and when CE declined (a fast
	// fade), as of 63f50d2; 1 = only when CE declined; 0 = only in the CE decode.
	static int ce_nfb() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_NFB"); return e ? std::atoi(e) : 2; }(); return v; }
	// GQTOR_CE_SNRI=1 (hiphy2, 2026-12-14; ON by default since 2026-12-15, =0 off): a block decoded with the CE estimate reports its SNR (the rung advice's
	// input) measured through the two-pilot interpolation estimate, the receiver the advice tables were calibrated
	// with. Measured through CE the readings moved with the estimate, not the channel (burst decoder, 2026-12-14): the
	// BPSK frames (SL5 and the short ACK) read 3-4 dB LOWER on NVIS and noisy urban at the same decode rate, 16-QAM
	// (SL8, SL9) ~0.5 dB higher. The low ack reading kept the static hold (GQTOR_STATIC_HOLD, 4 dB) from holding,
	// and the low SL5 reading advised the link down: the CE links lost 37-49 % on NVIS / noisy urban (hiphy run HR).
	static bool ce_snri() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_SNRI"); return !e || std::atoi(e) != 0; }(); return v; }
	// GQTOR_CE=1 (hiphy, 2026-12-13; ON by default since 2026-12-15, =0 off): a two-dimensional LMMSE channel estimate from the pilot rows, in place of the
	// two-pilot linear interpolation. Frequency: each pilot row is smoothed across the carriers with the correlation of
	// a uniform delay profile over the window that holds the channel's energy (found from the block's pilots: a
	// single path is a short window and averages ~all carriers, a 3 ms NVIS spread a long one). Time: every pilot row
	// of the block is weighted by a Gaussian time correlation whose width comes from how well consecutive pilot rows
	// agree (a steady channel averages them all, like havg; a fast fade interpolates). Each cell gets the estimate's
	// own error variance too (mse, per row), which the soft bits add to the noise. Returns false (and leaves h
	// alone) when there is too little to work with. z: pilot rows already de-rotated; sig2n (out): the noise per cell
	// measured outside the delay window (not inflated by the fade, as the pilot residual around havg is).
	bool ce_lmmse(const std::vector<std::vector<cd>> &z, int np, const std::vector<int> &ppos,
	              std::vector<std::vector<cd>> &h, std::vector<double> &mse, double &sig2n, std::vector<double> *nkv = nullptr, double *r1out = nullptr) const
	{
		const int npl = int(ppos.size());
		if (npl < 2 || nc < 8) return false;
		static const double dfac = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_DT"); return e ? std::atof(e) : 6.0; }();   // delay-window threshold over the floor
		static const double tmin = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_TMIN"); return e ? std::atof(e) : 1.0; }();  // ms
		static const double tmarg = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_TMARG"); return e ? std::atof(e) : 0.5; }(); // ms each side
		double tc, T;
		{ std::vector<std::vector<cd>> zp; for (int pp : ppos) zp.push_back(z[size_t(pp)]); delay_arc(zp, tc, T, dfac, tmin, tmarg); }
		tc *= 1e-3; const double Ts = T * 1e-3;
		// frequency correlation r(dk) = exp(-j 2 pi dk df tc) sinc(dk df T)
		auto rf = [&](int dk) { const double x = 100.0 * dk * Ts; const double sn = std::fabs(x) < 1e-9 ? 1.0 : std::sin(M_PI * x) / (M_PI * x); return sn * std::polar(1.0, -2 * M_PI * 100.0 * dk * tc); };   // (not polar(sn, ..): sn goes negative past the sinc's first null, which polar() does not allow; the same value)
		// pilot power, initial noise: the pilots' residual around their block average (an upper bound under fading)
		double pz = 0; for (int pp : ppos) for (int k = 0; k < nc; k++) pz += std::norm(z[size_t(pp)][size_t(k)]);
		pz /= double(npl * nc);
		std::vector<cd> hm(size_t(nc), cd(0, 0)); for (int pp : ppos) for (int k = 0; k < nc; k++) hm[size_t(k)] += z[size_t(pp)][size_t(k)] / double(npl);
		double s2 = 0; for (int pp : ppos) for (int k = 0; k < nc; k++) s2 += std::norm(z[size_t(pp)][size_t(k)] - hm[size_t(k)]);
		s2 = npl > 1 ? s2 / double((npl - 1) * nc) : 0.1 * pz; s2 = std::max(s2, 1e-6 * pz);
		// W = R (R + s2/P I)^-1, solved by complex Gaussian elimination; two passes re-estimating s2 from the residual
		const int n = nc;
		std::vector<cd> W(size_t(n) * size_t(n));
		std::vector<std::vector<cd>> zs(static_cast<size_t>(npl), std::vector<cd>(static_cast<size_t>(nc)));
		double trw = 0, trr = 0;
		for (int pass = 0; pass < 2; pass++) {
			const double P = std::max(pz - s2, 1e-3 * pz);
			std::vector<cd> A(size_t(n) * size_t(n)), B(size_t(n) * size_t(n));
			for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) { const cd r = rf(i - j); A[size_t(i * n + j)] = r + (i == j ? cd(s2 / P, 0) : cd(0, 0)); B[size_t(i * n + j)] = r; }
			// solve A X = B for X; then W = X^T... W = R A^-1; R and A Hermitian -> W = (A^-1 R)^H = X^H
			for (int c = 0; c < n; c++) {
				int pv = c; for (int r2 = c + 1; r2 < n; r2++) if (std::abs(A[size_t(r2 * n + c)]) > std::abs(A[size_t(pv * n + c)])) pv = r2;
				if (pv != c) for (int j = 0; j < n; j++) { std::swap(A[size_t(c * n + j)], A[size_t(pv * n + j)]); std::swap(B[size_t(c * n + j)], B[size_t(pv * n + j)]); }
				const cd d = A[size_t(c * n + c)]; if (std::abs(d) < 1e-12) return false;
				for (int r2 = 0; r2 < n; r2++) { if (r2 == c) continue; const cd f = A[size_t(r2 * n + c)] / d; if (f == cd(0, 0)) continue;
					for (int j = 0; j < n; j++) { A[size_t(r2 * n + j)] -= f * A[size_t(c * n + j)]; B[size_t(r2 * n + j)] -= f * B[size_t(c * n + j)]; } }
			}
			for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) W[size_t(i * n + j)] = std::conj(B[size_t(j * n + i)] / A[size_t(j * n + j)]);
			trw = 0; trr = 0;
			for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) { const cd wij = W[size_t(i * n + j)]; trw += std::norm(wij); trr += std::norm((i == j ? cd(1, 0) : cd(0, 0)) - wij); }
			for (int i = 0; i < npl; i++) for (int k = 0; k < nc; k++) { cd a = 0; for (int j = 0; j < nc; j++) a += W[size_t(k * n + j)] * z[size_t(ppos[size_t(i)])][size_t(j)]; zs[size_t(i)][size_t(k)] = a; }
			if (pass == 0) {
				double res = 0; for (int i = 0; i < npl; i++) for (int k = 0; k < nc; k++) res += std::norm(z[size_t(ppos[size_t(i)])][size_t(k)] - zs[size_t(i)][size_t(k)]);
				const double s2r = res / double(npl) / std::max(trr, 0.5);   // E|z - Wz|^2 = s2 tr((I-W)(I-W)^H) when the channel is in the window
				s2 = std::max(std::min(s2, s2r), 1e-6 * pz);
			}
		}
		sig2n = s2;
		// Per-carrier noise from the same frequency residual (nkv): z - Wz on carrier k is noise times row k of I - W, so
		// its power over c_k = sum_j |I - W|_kj^2 is that carrier's noise, whatever the fade does over the block. The
		// pilot residual around the block average (sig2k) counts a carrier's own fading as noise, and so on a fast fade
		// the STRONG carriers read noisiest and the decoder discounted exactly the carriers it should trust (polar
		// flutter, SL7: 13 of 60 blocks at 12 dB PEP against 39 with the true noise). Shrunk toward the median and never
		// under it, as sig2k is (a carrier under a comb line still reads high and hands the decoder weak bits).
		if (nkv) {
			nkv->assign(size_t(nc), s2);
			std::vector<double> raw(static_cast<size_t>(nc), 0.0);
			for (int k = 0; k < nc; k++) {
				double ck = 0; for (int j = 0; j < nc; j++) ck += std::norm((k == j ? cd(1, 0) : cd(0, 0)) - W[size_t(k * n + j)]);
				double rr = 0; for (int i = 0; i < npl; i++) rr += std::norm(z[size_t(ppos[size_t(i)])][size_t(k)] - zs[size_t(i)][size_t(k)]);
				raw[size_t(k)] = rr / double(npl) / std::max(ck, 0.05);
			}
			std::vector<double> srt2 = raw; std::nth_element(srt2.begin(), srt2.begin() + nc / 2, srt2.end());
			const double med = srt2[size_t(nc / 2)] + 1e-30;
			for (int k = 0; k < nc; k++) (*nkv)[size_t(k)] = std::max(med, (npl * raw[size_t(k)] + 3.0 * med) / (npl + 3.0));
		}
		const double s2s = s2 * trw / double(n);                       // noise left on a smoothed pilot cell
		// time: how well consecutive smoothed pilot rows agree
		double num = 0, den = 0; const int D = pilotP + 1;
		for (int i = 0; i + 1 < npl; i++) { if (ppos[size_t(i + 1)] - ppos[size_t(i)] != D) continue; cd a = 0; double e = 0;
			for (int k = 0; k < nc; k++) { a += zs[size_t(i)][size_t(k)] * std::conj(zs[size_t(i + 1)][size_t(k)]); e += 0.5 * (std::norm(zs[size_t(i)][size_t(k)]) + std::norm(zs[size_t(i + 1)][size_t(k)])); }
			num += std::abs(a); den += e; }
		double ps = 0; for (int i = 0; i < npl; i++) for (int k = 0; k < nc; k++) ps += std::norm(zs[size_t(i)][size_t(k)]);
		ps /= double(npl * nc);
		const double Ph = std::max(ps - s2s, 1e-3 * ps);
		double r1 = den > 0 ? num / den * ps / Ph : 0.999;
		r1 = std::min(0.99999, std::max(0.02, r1));
		if (r1out) *r1out = r1;
		// a fast fade (pilot rows a pilot spacing apart agree less than GQTOR_CE_RMIN): the two-pilot interpolation
		// does better than the Gaussian time model there (polar flutter, normal pilot spacing), so leave it to that
		static const double rmin = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_RMIN"); return e ? std::atof(e) : 0.6; }();
		if (r1 < rmin) return false;
		const double lr1 = std::log(r1);
		auto rt = [&](double drow) { const double x = drow / D; return std::exp(lr1 * x * x); };
		// one weight vector per row (the same for every carrier)
		std::vector<double> Rt(size_t(npl) * size_t(npl));
		h.assign(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0))); mse.assign(size_t(np), 0.0);
		std::vector<double> A2(size_t(npl) * size_t(npl)), w(static_cast<size_t>(npl));
		for (int p = 0; p < np; p++) {
			for (int i = 0; i < npl; i++) for (int j = 0; j < npl; j++) A2[size_t(i * npl + j)] = rt(double(ppos[size_t(i)] - ppos[size_t(j)])) + (i == j ? s2s / Ph : 0.0);
			for (int i = 0; i < npl; i++) w[size_t(i)] = rt(double(p - ppos[size_t(i)]));
			const std::vector<double> rv = w;
			// solve A2 w = rv (symmetric positive definite: Gaussian elimination without pivoting)
			for (int c = 0; c < npl; c++) { const double d = A2[size_t(c * npl + c)]; if (d <= 1e-12) return false;
				for (int r2 = c + 1; r2 < npl; r2++) { const double f = A2[size_t(r2 * npl + c)] / d; if (f == 0) continue;
					for (int j = c; j < npl; j++) A2[size_t(r2 * npl + j)] -= f * A2[size_t(c * npl + j)];
					w[size_t(r2)] -= f * w[size_t(c)]; } }
			for (int c = npl - 1; c >= 0; c--) { double sacc = w[size_t(c)]; for (int j = c + 1; j < npl; j++) sacc -= A2[size_t(c * npl + j)] * w[size_t(j)]; w[size_t(c)] = sacc / A2[size_t(c * npl + c)]; }
			double rw = 0; for (int i = 0; i < npl; i++) rw += rv[size_t(i)] * w[size_t(i)];
			mse[size_t(p)] = std::max(0.0, Ph * (1.0 - rw));
			for (int k = 0; k < nc; k++) { cd a = 0; for (int i = 0; i < npl; i++) a += w[size_t(i)] * zs[size_t(i)][size_t(k)]; h[size_t(p)][size_t(k)] = a; }
		}
		{ static const bool dbg = SIGNUM_KNOB("GQTOR_CE_DBG") != nullptr; if (dbg) std::fprintf(stderr, "[ce] T %.2f ms tc %.2f ms s2 %.4g s2s %.4g Ph %.4g r1 %.4f mse_mid %.4g\n", T, tc * 1e3, s2, s2s, Ph, r1, mse[size_t(np / 2)]); }
		return true;
	}

	// GQTOR_CE2 (fable3, 2026-12-23; 0 = off): the channel estimate with its model fitted by maximum likelihood on
	// every pilot of the block (ce_ml), in place of ce_lmmse's. ce_lmmse reads the time coherence from neighbouring
	// pilot rows as r1 = (their correlation) x ps / (ps - noise): near a rung's threshold on a fading channel the
	// denominator is small and noisy, r1 reads 1.0000 (measured: CCIR poor, SL5 at 1 dB PEP, 16 blocks of 16), and the
	// estimate then averages every pilot row of a block the channel moves through. With the true channel given, the
	// same blocks decode 2-3.5 dB lower (SL5 poor: 143 of 200 at 0 dB against 21; SL7 poor 118 at 6 dB against 54).
	//   1 = ce_ml in place of ce_lmmse;  2 = ce_ml only where ce_lmmse reads r1 over 0.999 or declines.
	// GQTOR_CE2_SNR=1 (default 0): a block decoded through the ce_ml estimate ON A FAST FADE (the fitted coherence a pilot
	// spacing apart under GQTOR_CE2_SNR_R, default 0.8) reports its S/N measured through that estimate, not through the
	// two-pilot interpolation (GQTOR_CE_SNRI). There the interpolation reads the S/N 15-20 dB low (polar flutter, SL7
	// at 12 / 20 / 28 dB PEP: 2.7 / 5.0 / 5.8 dB; through ce_ml 7.6 / 13.7 / 17.4), and the rung advice works from that
	// number. GQTOR_CE2_SNR_OFF (default 1.8 dB) is taken off: on white noise the ce_ml reading is that much above the
	// interpolation's, which the advice tables were calibrated with (SL7 at 5 / 15 / 25 dB PEP: 3.9 / 13.9 / 23.3
	// against 2.8 / 12.0 / 21.5). Slower channels report as before.
	static double ce2_snr_r() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_CE2_SNR_R"); return e ? std::atof(e) : 0.8; }(); return v; }
	static double ce2_snr_off() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_CE2_SNR_OFF"); return e ? std::atof(e) : 1.8; }(); return v; }
	static bool ce2_snr() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_CE2_SNR"); return !e || std::atoi(e) != 0; }(); return v; }
	static int ce2() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CE2"); return e ? std::atoi(e) : 1; }(); return v; }
	// Eigenvectors (columns of U, row-major n x n) and eigenvalues of a real symmetric matrix: cyclic Jacobi.
	static void sym_eig(std::vector<double> A, int n, std::vector<double> &U, std::vector<double> &lam)
	{
		U.assign(size_t(n) * size_t(n), 0.0); for (int i = 0; i < n; i++) U[size_t(i * n + i)] = 1.0;
		for (int sweep = 0; sweep < 60; sweep++) {
			double off = 0, dg = 0;
			for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) { const double v = A[size_t(i * n + j)]; if (i == j) dg += v * v; else off += v * v; }
			if (off <= 1e-22 * (dg + 1e-300)) break;
			for (int p = 0; p < n - 1; p++) for (int q2 = p + 1; q2 < n; q2++) {
				const double apq = A[size_t(p * n + q2)];
				if (std::fabs(apq) < 1e-300) continue;
				const double th = (A[size_t(q2 * n + q2)] - A[size_t(p * n + p)]) / (2.0 * apq);
				const double t = (th >= 0 ? 1.0 : -1.0) / (std::fabs(th) + std::sqrt(th * th + 1.0));
				const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
				for (int k = 0; k < n; k++) { const double akp = A[size_t(k * n + p)], akq = A[size_t(k * n + q2)]; A[size_t(k * n + p)] = c * akp - s * akq; A[size_t(k * n + q2)] = s * akp + c * akq; }
				for (int k = 0; k < n; k++) { const double apk = A[size_t(p * n + k)], aqk = A[size_t(q2 * n + k)]; A[size_t(p * n + k)] = c * apk - s * aqk; A[size_t(q2 * n + k)] = s * apk + c * aqk; }
				for (int k = 0; k < n; k++) { const double ukp = U[size_t(k * n + p)], ukq = U[size_t(k * n + q2)]; U[size_t(k * n + p)] = c * ukp - s * ukq; U[size_t(k * n + q2)] = s * ukp + c * ukq; }
			}
		}
		lam.assign(size_t(n), 0.0); for (int i = 0; i < n; i++) lam[size_t(i)] = std::max(0.0, A[size_t(i * n + i)]);
	}
	struct Eig { std::vector<double> U, lam; };
	// The model's candidates. Frequency: a uniform delay profile T ms wide (centre tc, a phase ramp taken off first, so
	// the matrix is real): r(dk) = sinc(0.1 T dk). Time: Gaussian, r(d rows) = r1^((d / D)^2), D = a pilot spacing.
	static const std::vector<double> &ce2_T() { static const std::vector<double> v = {1.0, 1.5, 2.25, 3.25, 4.5, 6.5, 9.0}; return v; }
	// Two families in time, and the likelihood picks: Gaussian (v = the coherence a pilot spacing apart), which is
	// what a Watterson channel's Gaussian Doppler spectrum gives, down to 0.45 only (a lower Gaussian coherence
	// fitted to a band-limited fade interpolated worse than 0.45: polar flutter SL7 at 12 dB PEP 131 of 150 blocks
	// against 147); and a flat Doppler spectrum +-v Hz wide (r = sinc(2 v t)), the robust choice for any fade inside
	// that band (idea: Li, Cimini and Sollenberger 1998, robust channel estimation for OFDM), up to just under the
	// pilot rows' Nyquist rate (5.7 Hz at 7 rows of 12.5 ms). GQTOR_CE2_TM: 1 = Gaussian only, 2 = flat only, 3 = both.
	struct TCand { int kind; double v; };
	static const std::vector<TCand> &ce2_tc()
	{
		static const std::vector<TCand> v = {{0, 0.99999}, {0, 0.9995}, {0, 0.998}, {0, 0.993}, {0, 0.98}, {0, 0.95}, {0, 0.9}, {0, 0.8}, {0, 0.65}, {0, 0.45},
		                                     {1, 0.35}, {1, 0.7}, {1, 1.2}, {1, 2.0}, {1, 3.0}, {1, 4.0}, {1, 5.0}, {1, 5.6}};
		return v;
	}
	static int ce2_tm() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CE2_TM"); return e ? std::atoi(e) : 3; }(); return v; }
	// the candidate's correlation at a lag of d rows
	double ce2_corr(int ri, double d) const
	{
		const TCand &c = ce2_tc()[size_t(ri)];
		if (c.kind == 0) { const double x = d / double(pilotP + 1); return std::exp(std::log(c.v) * x * x); }
		const double x = 2.0 * c.v * d * double(stride()) / kFs;
		return std::fabs(x) < 1e-9 ? 1.0 : std::sin(M_PI * x) / (M_PI * x);
	}
	std::shared_ptr<const Eig> ce2_feig(int ti) const
	{
		static std::mutex mu; static std::map<std::pair<int, int>, std::shared_ptr<const Eig>> cache;
		std::lock_guard<std::mutex> lk(mu);
		auto &e = cache[{nc, ti}];
		if (!e) {
			const double T = ce2_T()[size_t(ti)];
			std::vector<double> S(size_t(nc) * size_t(nc));
			for (int i = 0; i < nc; i++) for (int j = 0; j < nc; j++) { const double x = 0.1 * T * double(i - j); S[size_t(i * nc + j)] = std::fabs(x) < 1e-9 ? 1.0 : std::sin(M_PI * x) / (M_PI * x); }
			auto g = std::make_shared<Eig>(); sym_eig(S, nc, g->U, g->lam); e = g;
		}
		return e;
	}
	std::shared_ptr<const Eig> ce2_teig(const std::vector<int> &ppos, int ri) const
	{
		static std::mutex mu; static std::map<std::vector<int>, std::shared_ptr<const Eig>> cache;
		std::vector<int> key = ppos; key.push_back(pilotP); key.push_back(stride()); key.push_back(ri);
		std::lock_guard<std::mutex> lk(mu);
		auto &e = cache[key];
		if (!e) {
			const int n = int(ppos.size());
			std::vector<double> R(size_t(n) * size_t(n));
			for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) R[size_t(i * n + j)] = ce2_corr(ri, double(ppos[size_t(i)] - ppos[size_t(j)]));
			auto g = std::make_shared<Eig>(); sym_eig(R, n, g->U, g->lam);
			if (cache.size() > 4000) { cache.clear(); return g; }   // (layouts x candidates: a few hundred in practice; e is gone after the clear)
			e = g;
		}
		return e;
	}
	// log-likelihood (up to a constant) of independent complex Gaussians pw[i] (their squared sizes) with variances
	// rho * ev[i] + (1 - rho), maximised over rho on a grid; ev: the model's eigenvalues (mean 1). rho (out): the best.
	// near >= 0: only the grid points within 4 of that one (the delay stage's answer). gi (out): the best point.
	static double ce2_ll(const std::vector<double> &pw, const std::vector<double> &ev, double &rho, int near = -1, int *gi_out = nullptr, double mult = 1.0)
	{
		// the grid: Ph / s2 from -3.5 to +9 in steps of 0.5 (natural log); every second point first, then the two
		// beside the best (the likelihood has one peak in rho)
		static const std::vector<double> grid = [] { std::vector<double> g; for (int i = 0; i <= 25; i++) g.push_back(1.0 / (1.0 + std::exp(-(-3.5 + 0.5 * i)))); return g; }();
		const size_t n = pw.size();
		auto at = [&](int gi) {
			const double r = grid[size_t(gi)], c = 1.0 - r;
			double ll = 0, prod = 1.0;
			for (size_t i = 0; i < n; i++) {
				const double v = r * ev[i] + c;
				ll -= pw[i] / v; prod *= v;
				if ((i & 7) == 7) { ll -= mult * std::log(prod); prod = 1.0; }
			}
			return ll - mult * std::log(prod);
		};
		double best = -1e300; int bi = 0;
		if (near >= 0) { for (int gi = std::max(0, near - 4); gi <= std::min(25, near + 4); gi++) { const double ll = at(gi); if (ll > best) { best = ll; bi = gi; } } }
		else {
			for (int gi = 1; gi <= 25; gi += 2) { const double ll = at(gi); if (ll > best) { best = ll; bi = gi; } }
			for (int gi : {bi - 1, bi + 1}) if (gi >= 0 && gi <= 25) { const double ll = at(gi); if (ll > best) { best = ll; bi = gi; } }
		}
		rho = grid[size_t(bi)];
		if (gi_out) *gi_out = bi;
		return best;
	}
	// The estimate. Same contract as ce_lmmse (h per row and carrier, mse per row, sig2n the noise per cell, nkv the
	// per-carrier noise, r1out the time coherence a pilot spacing apart). The pilots Z (npl x nc) are modelled as
	// Ph Rt (x) Rf + s2 I; in the eigenvectors of Rt and Rf the entries are independent with variances
	// Ph lt_i lf_j + s2, so the likelihood of a candidate (delay window, coherence, Ph / s2) costs one pass over the
	// pilots, and the Wiener estimate is a per-entry shrink. Stage 1: the delay window, rows taken as independent in
	// time (no time model can mislead it); stage 2: the coherence, with that window.
	bool ce_ml(const std::vector<std::vector<cd>> &z, int np, const std::vector<int> &ppos,
	           std::vector<std::vector<cd>> &h, std::vector<double> &mse, double &sig2n, std::vector<double> *nkv = nullptr, double *r1out = nullptr) const
	{
		const int npl = int(ppos.size());
		if (npl < 2 || nc < 8) return false;
		double ptot = 0; for (int pp : ppos) for (int k = 0; k < nc; k++) ptot += std::norm(z[size_t(pp)][size_t(k)]);
		ptot /= double(npl * nc);
		if (!(ptot > 0)) return false;
		double tc0, T0;
		{ std::vector<std::vector<cd>> zp; for (int pp : ppos) zp.push_back(z[size_t(pp)]); delay_arc(zp, tc0, T0); }
		// stage 1: (tc, T)
		const auto &Ts = ce2_T();
		static const double dtc[] = {0.0, -0.5, 0.5, -1.0, 1.0};
		double best = -1e300, btc = tc0; int bti = 0, bgi = 12;
		std::vector<double> pw1(static_cast<size_t>(nc));
		std::vector<cd> zf(size_t(npl) * size_t(nc)), zbest;
		std::vector<double> pw(size_t(npl) * size_t(nc)), ev(size_t(npl) * size_t(nc));
		std::vector<cd> ph(static_cast<size_t>(nc));
		for (double d : dtc) {
			const double tc = std::fmod(tc0 + d + 10.0, 10.0) * 1e-3;
			for (int k = 0; k < nc; k++) ph[size_t(k)] = std::polar(1.0, 2 * M_PI * 100.0 * double(k) * tc);   // conj of the ramp
			for (int ti = 0; ti < int(Ts.size()); ti++) {
				const auto fe = ce2_feig(ti);
				for (int i = 0; i < npl; i++) {
					const auto &row = z[size_t(ppos[size_t(i)])];
					for (int j = 0; j < nc; j++) { cd a = 0; for (int k = 0; k < nc; k++) a += row[size_t(k)] * ph[size_t(k)] * fe->U[size_t(k * nc + j)]; zf[size_t(i * nc + j)] = a; }
				}
				for (int j = 0; j < nc; j++) { double a = 0; for (int i = 0; i < npl; i++) a += std::norm(zf[size_t(i * nc + j)]); pw1[size_t(j)] = a / ptot; }
				double rho; int gi = 0; const double ll = ce2_ll(pw1, fe->lam, rho, -1, &gi, double(npl));
				if (ll > best) { best = ll; btc = tc; bti = ti; bgi = gi; zbest = zf; }
			}
		}
		const auto fe = ce2_feig(bti);
		// stage 2: r1
		const auto &Rs = ce2_tc(); const int tm = ce2_tm();
		double best2 = -1e300, rho2 = 0.5; int bri = 0;
		std::vector<cd> g(size_t(npl) * size_t(nc)), gbest;
		for (int ri = 0; ri < int(Rs.size()); ri++) {
			if (!((tm >> Rs[size_t(ri)].kind) & 1)) continue;
			const auto te = ce2_teig(ppos, ri);
			for (int i = 0; i < npl; i++) for (int j = 0; j < nc; j++) { cd a = 0; for (int r = 0; r < npl; r++) a += te->U[size_t(r * npl + i)] * zbest[size_t(r * nc + j)]; g[size_t(i * nc + j)] = a; }
			for (int i = 0; i < npl; i++) for (int j = 0; j < nc; j++) { pw[size_t(i * nc + j)] = std::norm(g[size_t(i * nc + j)]) / ptot; ev[size_t(i * nc + j)] = te->lam[size_t(i)] * fe->lam[size_t(j)]; }
			double rho; const double ll = ce2_ll(pw, ev, rho, bgi);
			if (ll > best2) { best2 = ll; bri = ri; rho2 = rho; gbest = g; }
		}
		const double r1 = std::min(0.99999, std::max(0.05, ce2_corr(bri, double(pilotP + 1))));
		if (r1out) *r1out = r1;
		// GQTOR_CE2_RMIN (default 0: never): the coherence under which ce_ml declines (the two-pilot interpolation then, as
		// ce_lmmse under GQTOR_CE_RMIN 0.6). With the model fitted, the Wiener filter over every pilot row beats the
		// straight line between two at any coherence: polar flutter, SL7 at 12 dB PEP, 147 of 150 blocks against 62 with
		// the floor at 0.6 and 66 with ce_lmmse; SL8 at 22 dB 133 against 43.
		static const double rmin = [] { const char *e = SIGNUM_KNOB("GQTOR_CE2_RMIN"); return e ? std::atof(e) : 0.0; }();
		const double Ph = rho2 * ptot, s2 = std::max((1.0 - rho2) * ptot, 1e-9 * ptot);
		sig2n = s2;
		{ static const bool dbg = SIGNUM_KNOB("GQTOR_CE_DBG") != nullptr; if (dbg) std::fprintf(stderr, "[ce2] T %.2f ms tc %.2f ms (arc %.2f / %.2f) %s %.5g r1 %.5f rho %.4f s2 %.4g Ph %.4g\n", Ts[size_t(bti)], btc * 1e3, T0, tc0, Rs[size_t(bri)].kind ? "flat" : "gauss", Rs[size_t(bri)].v, r1, rho2, s2, Ph); }
		if (r1 < rmin) return false;   // a fast fade: the two-pilot interpolation's job, as with ce_lmmse
		const auto te = ce2_teig(ppos, bri);
		// X = (Ph R + s2 I)^-1 Z in the eigenvectors, times Ph and the frequency eigenvalue: y_ij = Ph lf_j g_ij / (Ph lt_i lf_j + s2)
		std::vector<cd> yv(size_t(npl) * size_t(nc));
		for (int i = 0; i < npl; i++) for (int j = 0; j < nc; j++)
			yv[size_t(i * nc + j)] = gbest[size_t(i * nc + j)] * (Ph * fe->lam[size_t(j)] / (Ph * te->lam[size_t(i)] * fe->lam[size_t(j)] + s2));
		for (int k = 0; k < nc; k++) ph[size_t(k)] = std::polar(1.0, -2 * M_PI * 100.0 * double(k) * btc);          // the ramp back on
		h.assign(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0))); mse.assign(size_t(np), 0.0);
		std::vector<double> rt(static_cast<size_t>(npl)), a(static_cast<size_t>(npl));
		std::vector<cd> gj(static_cast<size_t>(nc));
		for (int p = 0; p < np; p++) {
			for (int i = 0; i < npl; i++) rt[size_t(i)] = ce2_corr(bri, double(p - ppos[size_t(i)]));
			for (int i = 0; i < npl; i++) { double s = 0; for (int r = 0; r < npl; r++) s += te->U[size_t(r * npl + i)] * rt[size_t(r)]; a[size_t(i)] = s; }
			double red = 0;
			for (int j = 0; j < nc; j++) {
				cd s = 0; double q2 = 0; const double lf = fe->lam[size_t(j)];
				for (int i = 0; i < npl; i++) { s += a[size_t(i)] * yv[size_t(i * nc + j)]; q2 += a[size_t(i)] * a[size_t(i)] / (Ph * te->lam[size_t(i)] * lf + s2); }
				gj[size_t(j)] = s; red += lf * lf * q2;
			}
			for (int k = 0; k < nc; k++) { cd s = 0; for (int j = 0; j < nc; j++) s += fe->U[size_t(k * nc + j)] * gj[size_t(j)]; h[size_t(p)][size_t(k)] = s * ph[size_t(k)]; }
			mse[size_t(p)] = std::max(0.0, Ph - Ph * Ph * red / double(nc));
		}
		if (nkv) {   // per-carrier noise: each carrier's pilot residual, scaled so their mean is s2, shrunk toward the median and never under it (as ce_lmmse)
			std::vector<double> raw(static_cast<size_t>(nc), 0.0); double tot = 0;
			for (int k = 0; k < nc; k++) { double rr = 0; for (int pp : ppos) rr += std::norm(z[size_t(pp)][size_t(k)] - h[size_t(pp)][size_t(k)]); raw[size_t(k)] = rr; tot += rr; }
			nkv->assign(size_t(nc), s2);
			if (tot > 0) {
				for (double &v : raw) v *= s2 * double(nc) / tot;
				std::vector<double> srt2 = raw; std::nth_element(srt2.begin(), srt2.begin() + nc / 2, srt2.end());
				const double med = srt2[size_t(nc / 2)] + 1e-30;
				for (int k = 0; k < nc; k++) (*nkv)[size_t(k)] = std::max(med, (npl * raw[size_t(k)] + 3.0 * med) / (npl + 3.0));
			}
		}
		return true;
	}

	// gw (optional, y.size() entries): each sample's probability of being free of static, from the soft impulse
	// suppressor that already scaled y (soften_impulses' gout). With GQTOR_LSQ=1|2 the rows it touched are
	// demodulated again from the samples it trusts (reconstruct_rows), and their noise is raised in the soft bits.
	// xr (optional, y.size() entries): the same window before the suppressor, for GQTOR_LSQ=3 (reconstruct_iter).
	// A block whose rebuilt rows did not decode is decoded again as it was: at a low S/N
	// the residual fit can take signal for static (SL5 under NVIS static at 15 dB PEP: 92 % of blocks -> 72 % without it).
	RxOut decode(const Ldpc &code, const Qam &q, const std::vector<float> &y, bool cw_cancel = true, double blank_sigma = 0, int K = 1,
	             const std::vector<const std::vector<double> *> *chase = nullptr, std::vector<double> *llr_out = nullptr,
	             int *chase_used = nullptr, const float *gw = nullptr, const float *xr = nullptr) const {
		if (LdpcStats::on()) LdpcStats::get().add("phy.decode");
		const long slopes0 = cpe_slopes();
		RxOut o = decode1(code, q, y, cw_cancel, blank_sigma, K, chase, llr_out, chase_used, gw, xr, xr, 0);
		const bool o_sloped = cpe_slopes() != slopes0;
		// GQTOR_DDIMP (static-x, 2026-12-16): a block that failed but came near is decoded again with the static found
		// against its own decisions (decode1, the end): the samples weighted by how free of static they are, each row
		// solved by weighted least squares. Each round may find the static again from the newer decisions.
		for (int round = 1; !o.ok && !o.dd_w.empty() && xr && round <= ddimp_rounds(); round++) {
			if (LdpcStats::on()) LdpcStats::get().add("phy.ddimp_round");
			std::vector<float> g = std::move(o.dd_w), yd(y.size());
			for (size_t i = 0; i < y.size(); i++) yd[i] = xr[i] * g[i];
			std::vector<double> l2; int cu = -1;
			RxOut o2 = decode1(code, q, yd, cw_cancel, blank_sigma, K, chase, llr_out ? &l2 : nullptr, &cu, g.data(), nullptr, xr, round);
			static const bool dbg = SIGNUM_KNOB("GQTOR_DDIMP_DBG") != nullptr;
			if (dbg) std::fprintf(stderr, "[ddimp] round %d -> %s\n", round, o2.ok ? "decoded" : "failed");
			if (o2.ok) { if (llr_out) *llr_out = std::move(l2); if (chase_used) *chase_used = cu; return o2; }
			o.dd_w = std::move(o2.dd_w);
		}
		if (!o.ok && o.lsq_rows > 0) {
			if (LdpcStats::on()) LdpcStats::get().add("phy.lsq_redo");
			std::vector<double> l2; int cu = -1;
			RxOut o2 = decode1(code, q, y, cw_cancel, blank_sigma, K, chase, llr_out ? &l2 : nullptr, &cu, nullptr, nullptr, nullptr, 0);
			if (o2.ok) { if (llr_out) *llr_out = std::move(l2); if (chase_used) *chase_used = cu; return o2; }
		}
		// GQTOR_CPE_FB=m (cpe 2026-12-23; 0 = off): a block that failed but came near (o.near) is decoded once more with
		// the common-phase stage forced: 1 = the coarse slope alone, 2 = no slope at all. The fit that wins on steady
		// channels can turn a fading block's rows the wrong way; the decoder's syndrome says which estimate was right.
		// GQTOR_CPE_FB_SKIP (2026-12-23, on; =0 always): with m = 2, a block whose first decode took no slope out would
		// decode again exactly as it did (the forced stage changes nothing else), so that decode is not made.
		static const bool fb_skip = [] { const char *e = SIGNUM_KNOB("GQTOR_CPE_FB_SKIP"); return !e || std::atoi(e) != 0; }();
		const bool fb_same = fb_skip && cpe_fb() == 2 && !o_sloped;
		if (!o.ok && o.near && cpe_fb() > 0 && cpe_force() < 0 && !fb_same && lean_now()) lean_skips()++;
		else if (!o.ok && o.near && cpe_fb() > 0 && cpe_force() < 0 && !fb_same) {
			std::vector<double> l2; int cu = -1;
			cpe_force() = cpe_fb() == 1 ? 1 : 0;
			RxOut o2 = decode1(code, q, y, cw_cancel, blank_sigma, K, chase, llr_out ? &l2 : nullptr, &cu, gw, xr, xr, 0);
			cpe_force() = -1;
			static const bool dbg = SIGNUM_KNOB("GQTOR_CPE_DBG") != nullptr;
			if (dbg) std::fprintf(stderr, "[cpe] fallback %d -> %s\n", cpe_fb(), o2.ok ? "decoded" : "failed");
			if (o2.ok) { if (llr_out) *llr_out = std::move(l2); if (chase_used) *chase_used = cu; return o2; }
		}
		return o;
	}
	// GQTOR_CWFB (fable audit, 2026-12-23; 0 = off): the K codewords of a block help each other. A block needs all K, and
	// each is decoded alone, up to three times (LMMSE estimate, interpolation, block average, ...); the block counted
	// only when all K converged in the SAME attempt. 1 = a codeword that converged in any attempt is kept (its checks
	// all hold: a reliable positive) and not decoded again, so the block is the union over the attempts. 2 = also,
	// when every attempt has failed and at least one codeword is known, its bits go back into the demapper: a QAM
	// axis is sliced only over the levels the known bits allow (a known LSB of 16-QAM puts the MSB's two points 6
	// apart instead of 2), and on the BPSK rungs every known cell is a pilot: the channel is estimated again from the
	// pilot rows and the known cells together (7x the pilots), which is what a fading block lacks. Repeated while it
	// gains codewords. Receiver only; extra decodes only on a failed block that holds a decoded codeword.
	// GQTOR_MI_GATE=<g> (fable audit, 2026-12-23; ON at 0.8 by default since the validation, 0 = off): a codeword whose soft bits carry less information than
	// g x its code rate is not sent to the LDPC decoder (it counts as failed, 50 iterations, the sign of each soft bit
	// as its decision). The information is read from the soft bits alone: 1 - mean(log2(1 + exp(-|L|))), exact when
	// they are true log-likelihood ratios. Most decodes in a link are of windows that hold no such block (another
	// rung, an ack, noise), and each ran every estimate x K codewords x 50 iterations to find that out.
	static double mi_gate() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_MI_GATE"); return e ? std::atof(e) : 0.8; }(); return v; }
	// ... and only when their soft syndrome (Ldpc::soft_syndrome, free of the soft bits' scale) is under GQTOR_MI_GATE_SS
	// (default 0.05) too: under static and flutter the soft bits of a block that decodes can be far too small (the
	// information read 0.0-0.9 code rates on 87 of 415 decoded codewords of a polar flutter link, and the gate on the
	// information alone cost that link 39 % of its throughput).
	static double mi_gate_ss() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_MI_GATE_SS"); return e ? std::atof(e) : 0.05; }(); return v; }
	static double soft_info(const std::vector<double> &l)
	{
		double s = 0;
		for (double x : l) { const double a = std::fabs(x); s += a > 30 ? 0.0 : std::log2(1.0 + std::exp(-a)); }
		return l.empty() ? 0.0 : 1.0 - s / double(l.size());
	}
	// (GQTOR_LLR_CLIP, 2026-12-23, removed: each codeword's soft bits limited to 3x their median size. Against the decoded
	// bits the soft bits' best single scale is 0.25-0.35 under static (the large ones too sure), but the limit changed no
	// block on polar flutter, residential, noisy urban or NVIS (100 a point) and lost 1-2 of 100 on white-noise 16-QAM.)
	static int cwfb() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CWFB"); return e ? std::atoi(e) : 0; }(); return v; }
	// Default 2 since 2026-12-23 (det links, 8 seeds a fading case; gqtor.md "CPU for the Raspberry Pi 4"): polar
	// flutter 18/25 dB +6.1/+2.1 %, residential 14 +2.1 %, clean and NVIS the same links; it costs decode CPU, so it is
	// left out while the CPU health is not OK (lean_now()).
	static int cpe_fb() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CPE_FB"); return e ? std::atoi(e) : 2; }(); return v; }
	RxOut decode1(const Ldpc &code, const Qam &q, std::vector<float> y, bool cw_cancel, double blank_sigma, int K,
	              const std::vector<const std::vector<double> *> *chase, std::vector<double> *llr_out,
	              int *chase_used, const float *gw, const float *xr, const float *ddraw, int ddpass) const {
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
		const double fo = genie() ? 0.0 : rx_foff();
		const auto wsp = table_sp(np * stride(), fo); const auto &w = *wsp;   // the carriers as received
		std::shared_ptr<const Table> wr_store;              // ... and as sent (to demodulate what the receiver rebuilds of the sent rows)
		auto wref = [&]() -> const std::vector<std::vector<cd>> & { if (fo == 0.0) return w; if (!wr_store) wr_store = table_sp(np * stride()); return *wr_store; };
		// demod over the body (skip CP)
		std::vector<std::vector<cd>> z(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
		for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { const auto &wk = w[size_t(k)]; cd acc = 0;
			for (int i = 0; i < kBody; i++) { int idx = p * stride() + cp + i; acc += double(y[size_t(idx)]) * std::conj(wk[size_t(idx)]); }
			z[size_t(p)][size_t(k)] = acc * (2.0 / kBody); }
		const bool img = img_on();
		const std::vector<std::vector<cd>> zb = img ? z : std::vector<std::vector<cd>>();   // GQTOR_CFO_RX: the plain demod
		// GQTOR_LSQ=1|2: rebuild the rows the static suppressor touched (reconstruct_rows); 3: find the static from the
		// residual and solve (reconstruct_iter, needs xr: the samples before the suppressor); 0 = off. Default 3
		// (2026-12-07), together with the per-row noise below: 6 seeds x 5 impaired channels (quiet rural 20, NVIS and
		// urban crash static 15/25, polar flutter 25), the pair won 23 of 30 paired runs, +8.7 % (t 2.8); clean
		// unchanged. Neither alone was significant (LSQ 3 alone +0.1 %, per-row noise alone +3.4 %). Simulator only.
		std::vector<std::vector<double>> lsqf;
		int lsq_rows = 0;
		{
			static const int lsq = [] { const char *e = SIGNUM_KNOB("GQTOR_LSQ"); return e ? std::atoi(e) : 3; }();
			// GQTOR_LSQ_MINBITS (default 2): only rungs of at least that many bits a symbol. On the BPSK rungs (SL5, SL6)
			// it gained nothing in single bursts under static and cost ~2.5x the decode time (the link lives there).
			static const int minbits = [] { const char *e = SIGNUM_KNOB("GQTOR_LSQ_MINBITS"); return e ? std::atoi(e) : 2; }();
			if (ddpass > 0 ? gw != nullptr : (q.b >= minbits && ((lsq == 1 || lsq == 2) ? gw != nullptr : (lsq == 3 && xr != nullptr)))) {
				std::vector<std::vector<double>> f(size_t(np), std::vector<double>(size_t(nc), 1.0));
				// a GQTOR_DDIMP pass: y is the raw window weighted by gw, solved row by row (mode 2), on every rung
				const int ch = ddpass > 0 ? reconstruct_rows(y, gw, np, w, z, f, 2) : lsq == 3 ? reconstruct_iter(xr, y.size(), gw, np, w, z, f) : reconstruct_rows(y, gw, np, w, z, f, lsq);
				lsq_rows = ch;
				if (ch > 0) {
					// sig2k comes from the pilot rows' residuals, which already carry those rows' factors: make the
					// factors relative to the pilot rows' mean per carrier, so the average noise level is unchanged
					for (int k = 0; k < nc; k++) {
						double m = 0; for (int pp : ppos) m += f[size_t(pp)][size_t(k)];
						m = ppos.empty() ? 1.0 : m / double(ppos.size());
						if (m > 0) for (int p = 0; p < np; p++) f[size_t(p)][size_t(k)] /= m;
					}
					lsqf = std::move(f);
				}
			}
		}
		// GQTOR_CFO_RX: every row the static reconstruction left as demodulated is solved with the image terms
		if (img) for (int p = 0; p < np; p++) if (z[size_t(p)] == zb[size_t(p)]) img_ls(p, np, z[size_t(p)]);
		// pilot pulses: remove the pilot's own phase, so z there is the channel itself (as with all-ones pilots)
		for (int pp : ppos) for (int k = 0; k < nc; k++) z[size_t(pp)][size_t(k)] *= std::conj(pilot(k));
		std::vector<cd> rowT(size_t(np), cd(1, 0));   // what the common phase and gain below did to each row (GQTOR_DDIMP undoes it)
		const Genie *G = genie();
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
		if (cw_cancel && !G) {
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
		{
			if (!G && ppos.size() >= 2) {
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
				static const double sig = [] { const char *e = SIGNUM_KNOB("GQTOR_CPE_SIG"); return e ? std::atof(e) : 0.0; }();   // 0 = off: under study
				// GQTOR_CPE_MAX=r (hiphy 2026-12-13; 0 = off, as before): only a slope of at most r radians per pilot gap.
				// What is left of the radios' offset after cfo_fix is ~0.1 Hz, 0.05 rad a gap; a fast fade (polar flutter,
				// 5 Hz) makes the pilot products point anywhere, and the "slope" then turned rows by up to pi a gap, which
				// the two-pilot interpolation cannot follow: SL7 on flutter at 12 dB PEP decoded 4 of 30 blocks, 22 without
				// the turn (the same as with the true noise).
				static const double cmax = [] { const char *e = SIGNUM_KNOB("GQTOR_CPE_MAX"); return e ? std::atof(e) : 0.0; }();
				// The gaps' agreement (2026-12-22): |sum of the per-gap sums| / the sum of their sizes. A drift (what is left of
				// the radios' offset, a Doppler shift) turns every pilot gap alike: 0.9-1 on clean, moderate, NVIS and
				// residential bursts. Fast fading (flutter, polar flutter: 0.1-0.7) turns each gap its own way, and the
				// slope read from them then turned every row by a random amount: SL5 on flutter decoded 103 of 200 single
				// blocks at 6 dB PEP with it, 197 without; SL7 61 / 200 at 24 dB, 200 without. GQTOR_CPE_C: the agreement
				// below which no slope is taken out. Default 0.7 since 2026-12-23 (0 = always, as before): deterministic links,
				// polar flutter 12/18/25 dB +2.8/+5.4/+5.2 % (16 seeds each, 25 better, 13 worse, 10 identical); every other
				// channel byte-identical (104 links); corpus replay +14 flutter blocks (7 bursts better, 0 worse).
				static const double cmin = [] { const char *e = SIGNUM_KNOB("GQTOR_CPE_C"); return e ? std::atof(e) : 0.7; }();   // 0.7 since 2026-12-23 (cpe-2026-12-23)
				double agree = 1;
				{
					static const bool cdbg = SIGNUM_KNOB("GQTOR_CPE_DBG") != nullptr;
					if (cmin > 0 || cdbg) {
						double sabs = 0; cd sg = 0;
						for (size_t i = 0; i + 1 < ppos.size(); i++) {
							if (ppos[i + 1] - ppos[i] != pilotP + 1) continue;
							cd g = 0; for (int k = 0; k < nc; k++) g += z[size_t(ppos[i + 1])][size_t(k)] * std::conj(z[size_t(ppos[i])][size_t(k)]);
							sg += g; sabs += std::abs(g);
						}
						agree = sabs > 0 ? std::abs(sg) / sabs : 0.0;
						if (cdbg) std::fprintf(stderr, "[cpe] rho %.3f C %.3f walk %.2f step %.4f\n", rho, agree, std::abs(acc) / (std::sqrt(e2) + 1e-30), std::arg(acc));
					}
				}
				// GQTOR_CPE_LS_RHO=x (cpe 2026-12-23; 0 = off): the straight-line fit only on a block whose pilot coherence is at
				// least x (steady channels read 0.9-1, fast fades less); below it the coarse slope alone.
				static const double ls_rho = [] { const char *e = SIGNUM_KNOB("GQTOR_CPE_LS_RHO"); return e ? std::atof(e) : 0.0; }();
				const int cforce = cpe_force();
				if (cforce != 0 && (cforce > 0 || agree >= cmin) && std::abs(acc) > 0 && std::abs(acc) > sig * std::sqrt(e2) && (cmax <= 0 || std::fabs(std::arg(acc)) <= cmax)) {
					cpe_slopes()++;
					double slope = std::arg(acc) / double(pilotP + 1);   // radians per row
					// GQTOR_CPE_LS (hiSL, 2026-12-19; default on since 2026-12-22, =0 the coarse slope alone): refine that slope with a straight-line fit over
					// every pilot row. The neighbour products see one pilot gap each, so near a rung's threshold the slope
					// was off by ~0.01 rad a row (SL5 at -1 dB PEP: +-0.012 where the truth was 0), ~1 rad by the end of a
					// 117-row block, which the per-carrier average then smeared: with the stage simply off, SL5 on white
					// noise decoded 267 / 286 / 290 of 300 blocks at -1.5 / -1 / -0.5 dB PEP instead of 198 / 237 / 266
					// (SL7 177 / 275 vs 155 / 263). The coarse slope is taken out first, so the per-row phases left
					// (each pilot row against the block's mean pilot row) are small and need no unwrapping; their fit over
					// the whole block is ~10x more precise on SL5's 18 pilot rows. The coarse step still catches an offset
					// too big for the fit.
					static const bool ls = [] { const char *e = SIGNUM_KNOB("GQTOR_CPE_LS"); return !e || std::atoi(e) != 0; }();   // default on since 2026-12-22 (cpe-2026-12-22)
					// GQTOR_CPE_LS_MAXB=b (cpe 2026-12-23; 0 = every rung): the fit only on rungs of at most b bits a symbol.
					// It gains where the coarse slope's noise matters, near the BPSK/QPSK thresholds (SL5-SL7); on polar
					// flutter at SL9 the corpus decoded 17 more blocks without it (21 bursts better, 7 worse).
					static const int ls_maxb = [] { const char *e = SIGNUM_KNOB("GQTOR_CPE_LS_MAXB"); return e ? std::atoi(e) : 0; }();
					const bool use_ls = cforce >= 0 ? cforce == 2 : (ls && (ls_rho <= 0 || rho >= ls_rho) && (ls_maxb <= 0 || q.b <= ls_maxb));
					if (use_ls && ppos.size() >= 3) {
						std::vector<cd> hb(size_t(nc), cd(0, 0));
						for (int pp : ppos) { const cd r = std::polar(1.0, -slope * double(pp)); for (int k = 0; k < nc; k++) hb[size_t(k)] += z[size_t(pp)][size_t(k)] * r; }
						double tm = 0; for (int pp : ppos) tm += double(pp); tm /= double(ppos.size());
						double sxy = 0, sxx = 0;
						for (int pp : ppos) {
							const cd r = std::polar(1.0, -slope * double(pp)); cd c = 0;
							for (int k = 0; k < nc; k++) c += z[size_t(pp)][size_t(k)] * r * std::conj(hb[size_t(k)]);
							if (std::abs(c) <= 0) continue;
							sxy += (double(pp) - tm) * std::arg(c); sxx += (double(pp) - tm) * (double(pp) - tm);
						}
						if (sxx > 0) slope += sxy / sxx;
					}
					for (int p = 0; p < np; p++) { const cd r = std::polar(1.0, -slope * double(p)); rowT[size_t(p)] *= r; for (int k = 0; k < nc; k++) z[size_t(p)][size_t(k)] *= r; }
				}
			}
		}
		// Common gain (2026-12-05): a receiver's AGC scales the whole passband at once, and moves with the signal's
		// peaks and with static. In the simulator a slow AGC cut GQTor on a 30 dB channel from ~135k to ~32k
		// characters a minute (P3 untouched): a few % of amplitude error is enough to break 256-QAM. Each pilot row
		// gives one complex gain shared by all carriers (its projection on the block's per-carrier average);
		// smoothed over neighbouring pilot rows, interpolated row by row and divided out — but only when the gains
		// vary more than the pilots' own noise would make them (3x its variance), so a steady block, and the
		// low-SNR floor where that estimate is noisy, are left alone.
		{
			const size_t npl = ppos.size();
			// fast fading (pilot coherence under 0.8: flutter reads 0.06-0.4) is the per-carrier interpolation's job;
			// a smoothed common gain there blurred what it should follow (polar flutter 34k -> 5k)
			if (!G && npl >= 3 && rho >= 0.8) {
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
							rowT[size_t(p)] *= inv;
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
		// On the residential comb the fast rungs went from ~0% to see below.
		std::vector<double> sig2k(size_t(nc), sigma2);
		if (nc > 2) {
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
		// 4 dB while keeping the fading win; it is a second decode only on a failure. (An averaging-only switch,
		// GQTOR_NO_HINTERP, was removed on 2026-12-15: the interpolation is always tried.)
		constexpr bool hinterp = true;
		std::vector<std::vector<cd>> hgrid;
		if (G && G->sigma2 > 0) { sigma2 = G->sigma2; std::fill(sig2k.begin(), sig2k.end(), G->sigma2); }
		if (G && G->h) hgrid = *G->h;
		else if (hinterp) {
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
		// 17k cpm). The returned factor multiplies the noise (1 = unchanged). ON by default since 2026-12-07 with
		// GQTOR_LSQ=3 (see there: the pair +8.7 % over 30 paired impaired runs; alone it was +3.4 %, not significant).
		// GQTOR_CE (hiphy 2026-12-13; default 1 since 2026-12-15): 1 = decode first with the LMMSE estimate (ce_lmmse), then the block average;
		// 2 = LMMSE, then the interpolation, then the average; 0 = interpolation, then the average (as before).
		static const int ce_mode = [] { const char *e = SIGNUM_KNOB("GQTOR_CE"); return e ? std::atoi(e) : 1; }();
		bool use_ce = false; std::vector<double> hmse, sig2k_ce;
		std::vector<std::vector<cd>> hce;
		double ce_r1 = 1.0;      // the CE's time coherence (a pilot spacing apart)
		bool ce_noise = false;   // sig2k_ce holds the frequency-residual noise (GQTOR_CE_NOISE, default on with CE)
		auto do_ce = [&] {
			static const bool cen = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_NOISE"); return !e || std::atoi(e) != 0; }();
			double s2n = 0; std::vector<double> nkv;
			bool ok;
			if (ce2() == 1) ok = ce_ml(z, np, ppos, hce, hmse, s2n, &nkv, &ce_r1);          // GQTOR_CE2: the model fitted on every pilot
			else {
				ok = ce_lmmse(z, np, ppos, hce, hmse, s2n, &nkv, &ce_r1);
				if (ce2() == 2 && (!ok || ce_r1 > 0.999)) { hce.clear(); hmse.clear(); nkv.clear(); ok = ce_ml(z, np, ppos, hce, hmse, s2n, &nkv, &ce_r1); }
			}
			if (cen && nkv.size() == size_t(nc)) { sig2k_ce = nkv; ce_noise = true; }   // also for the interpolation (fast fades)
			if (!ok && ce_nfb() < 1) ce_noise = false;
			if (ok) {
				use_ce = true;
				if (!ce_noise) { const double f = std::min(1.0, s2n / std::max(sigma2, 1e-30)); sig2k_ce = sig2k; for (double &v : sig2k_ce) v *= f; }
			} else hce.clear();
		};
		// GQTOR_CE=3 (hiphy2, 2026-12-15): the interpolation first, exactly as without CE; the LMMSE estimate is computed
		// and decoded only for a block the interpolation failed that came near (every codeword's share of failed checks
		// under GQTOR_CE_GATE, default 0.35). A block that decodes, and a wrong rung candidate in a rung search, cost
		// what they cost without CE.
		const bool ce_late = ce_mode == 3 && !G && hinterp;
		if (ce_mode && !ce_late && !G && hinterp) do_ce();
		auto slice = [](double r, const std::vector<double> &amp) {
			double best = amp.empty() ? 0.0 : amp[0];
			for (double a : amp) if (std::fabs(r - a) < std::fabs(r - best)) best = a;
			return best;
		};
		// GQTOR_DFTS: one data row equalised and despread. Per carrier c the cell is z = h t D + noise (t: the taper, D: the
		// DFT bin it carries); a bin's copies are combined by their S/N, weighted MMSE (gamma / (1 + gamma)), and the M
		// bins inverse-transformed. xo: the M values, unbiased (divided by mu, the mean MMSE gain); rel = mu / (1 - mu),
		// the S/N every value of the row then has (what |h|^2 / noise is to a plain cell).
		auto dfts_eq = [&](int p, bool use_interp, double rfp, std::vector<cd> &xo, double &rel) {
			const int M = nd();
			std::vector<cd> A(static_cast<size_t>(M), cd(0, 0)); std::vector<double> gam(static_cast<size_t>(M), 0.0);
			for (int c = 0; c < nc; c++) {
				const cd h = (use_interp ? hgrid[size_t(p)][size_t(c)] : havg[size_t(c)]) * dfts_taper(c);
				const double nk = (use_interp && (use_ce || ce_noise) ? sig2k_ce[size_t(c)] : sig2k[size_t(c)]) * rfp * (lsqf.empty() ? 1.0 : lsqf[size_t(p)][size_t(c)])
				                  + (use_ce && use_interp ? hmse[size_t(p)] : 0.0) + 1e-30;
				const int j = dfts_bin(c);
				A[size_t(j)] += std::conj(h) * z[size_t(p)][size_t(c)] / nk; gam[size_t(j)] += std::norm(h) / nk;
			}
			double mu = 0;
			for (int j = 0; j < M; j++) { A[size_t(j)] /= 1.0 + gam[size_t(j)]; mu += gam[size_t(j)] / (1.0 + gam[size_t(j)]); }
			mu = std::min(1.0 - 1e-9, std::max(1e-9, mu / double(M)));
			rel = mu / (1.0 - mu);
			xo.assign(size_t(M), cd(0, 0));
			const double sc = 1.0 / (std::sqrt(double(M)) * mu);
			for (int n = 0; n < M; n++) { cd a = 0; for (int j = 0; j < M; j++) a += A[size_t(j)] * std::polar(1.0, 2 * M_PI * double((j * n) % M) / double(M)); xo[size_t(n)] = a * sc; }
		};
		auto row_factor = [&](bool use_interp) {
			std::vector<double> f(size_t(np), 1.0);
			if (G && G->sigma2 > 0) return f;
			std::vector<double> res(size_t(np), 0.0); std::vector<int> cnt(size_t(np), 0);
			if (dfts) {   // the same residual on the despread values (one S/N a row)
				std::vector<cd> xo; double rel = 0; int cur = -1;
				for (int s = 0; s < nsym; s++) {
					const int p = dmap[size_t(s)].first, n = dmap[size_t(s)].second;
					if (p != cur) { dfts_eq(p, use_interp, 1.0, xo, rel); cur = p; }
					const cd yk = xo[size_t(n)];
					const cd d(yk.real() - slice(yk.real(), q.ampI), q.hq ? yk.imag() - slice(yk.imag(), q.ampQ) : yk.imag());
					res[size_t(p)] += std::norm(d) * rel; cnt[size_t(p)]++;
				}
			} else
			for (int s = 0; s < nsym; s++) {
				const int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
				const cd h = use_interp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
				const double hn = std::norm(h); if (hn < 1e-12) continue;
				const cd yk = z[size_t(p)][size_t(k)] * std::conj(h) / hn;
				const double sk = use_interp && (use_ce || ce_noise) ? sig2k_ce[size_t(k)] + (use_ce ? hmse[size_t(p)] : 0.0) : sig2k[size_t(k)];
				const cd d(yk.real() - slice(yk.real(), q.ampI), q.hq ? yk.imag() - slice(yk.imag(), q.ampQ) : yk.imag());
				res[size_t(p)] += std::norm(d) * hn / sk; cnt[size_t(p)]++;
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
		// GQTOR_CWFB: the codewords known so far (kn[m]) and their bits in grid order (kbits, at slot(i, m, K))
		const int fbm = (K > 1 && !G && !dfts) ? cwfb() : 0;   // (per-cell feedback: not with DFT-spread)
		const bool fb_reuse = fbm > 0 && !lean_now();   // a codeword known from an earlier attempt is not decoded again, only while the CPU is healthy (lean: as with GQTOR_CWFB=0)
		std::vector<char> kn(size_t(K), 0); std::vector<uint8_t> kbits; int nkn = 0;
		bool pri = false;   // run(): slice each axis only over the levels the known bits allow
		auto cw_of = [&](int idx) { const int i = idx / K, rr = idx % K; return ((rr - i % K) % K + K) % K; };
		auto axis_pri = [&](double r, double rel, double *out, int nbits, const std::vector<double> &amp, const std::vector<std::vector<uint8_t>> &gb, int idx0) {
			const int L = 1 << nbits; int kmask = 0, kval = 0;
			for (int j = 0; j < nbits; j++) { const int idx = idx0 + j; if (idx < ncoded && kn[size_t(cw_of(idx))]) { kmask |= 1 << j; if (kbits[size_t(idx)] ^ (wh ? pn(idx) : 0)) kval |= 1 << j; } }
			if (!kmask) { Qam::axis_llr(r, rel, out, nbits, amp, gb); return; }
			for (int j = 0; j < nbits; j++) { double m1 = 1e18, m0 = 1e18;
				for (int n = 0; n < L; n++) {
					bool allow = true;
					for (int j2 = 0; j2 < nbits && allow; j2++) if ((kmask >> j2) & 1) allow = gb[size_t(n)][size_t(j2)] == ((kval >> j2) & 1);
					if (!allow) continue;
					double d = r - amp[size_t(n)]; d *= d;
					if (gb[size_t(n)][size_t(j)]) { if (d < m1) m1 = d; } else { if (d < m0) m0 = d; } }
				out[j] = (kmask >> j) & 1 ? (((kval >> j) & 1) ? -1e3 : 1e3) : rel * (m1 - m0); }
		};
		auto run = [&](bool use_interp) {
			std::vector<double> llr(size_t(ncoded), 0.0);
			const std::vector<double> rf = row_factor(use_interp);
			if (dfts) {
				std::vector<cd> xo; double rel = 0; int cur = -1;
				for (int s = 0; s < nsym; s++) {
					const int p = dmap[size_t(s)].first, n = dmap[size_t(s)].second;
					if (p != cur) { dfts_eq(p, use_interp, rf[size_t(p)], xo, rel); cur = p; }
					const cd yk = xo[size_t(n)];
					Qam::axis_llr(yk.real(), rel, ill.data(), q.hi, q.ampI, q.gbI);
					Qam::axis_llr(yk.imag(), rel, qll.data(), q.hq, q.ampQ, q.gbQ);
					for (int j = 0; j < q.hi; j++) { int i0 = s * b + j; if (i0 < ncoded) llr[size_t(i0)] = (wh && pn(i0)) ? -ill[size_t(j)] : ill[size_t(j)]; }
					for (int j = 0; j < q.hq; j++) { int i1 = s * b + q.hi + j; if (i1 < ncoded) llr[size_t(i1)] = (wh && pn(i1)) ? -qll[size_t(j)] : qll[size_t(j)]; }
				}
				return llr;
			}
			for (int s = 0; s < nsym; s++) {
				int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
				cd h = use_interp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
				const double nk = (use_interp && (use_ce || ce_noise) ? sig2k_ce[size_t(k)] : sig2k[size_t(k)]) * rf[size_t(p)] * (lsqf.empty() ? 1.0 : lsqf[size_t(p)][size_t(k)])
				                  + (use_ce && use_interp ? hmse[size_t(p)] : 0.0);
				cd yk = z[size_t(p)][size_t(k)] * std::conj(h) / (std::norm(h) + 1e-12); double rel = std::norm(h) / nk;
				if (pri) { axis_pri(yk.real(), rel, ill.data(), q.hi, q.ampI, q.gbI, s * b); if (q.hq) axis_pri(yk.imag(), rel, qll.data(), q.hq, q.ampQ, q.gbQ, s * b + q.hi); }
				else {
				Qam::axis_llr(yk.real(), rel, ill.data(), q.hi, q.ampI, q.gbI);
				Qam::axis_llr(yk.imag(), rel, qll.data(), q.hq, q.ampQ, q.gbQ);
				}
				for (int j = 0; j < q.hi; j++) { int i0 = s * b + j; if (i0 < ncoded) llr[size_t(i0)] = (wh && pn(i0)) ? -ill[size_t(j)] : ill[size_t(j)]; }
				for (int j = 0; j < q.hq; j++) { int i1 = s * b + q.hi + j; if (i1 < ncoded) llr[size_t(i1)] = (wh && pn(i1)) ? -qll[size_t(j)] : qll[size_t(j)]; }
			}
			return llr;
		};
		// De-interleave and decode each of the K codewords; the block is ok only if all K converge. hard is
		// re-interleaved (grid order) for the SNR measurement below; info is the K codewords' info in order.
		struct Multi { bool ok = true; int iters = 0; std::vector<uint8_t> hard, info; };
		// GQTOR_DDIMP: the failed decision nearest a codeword (the smallest worst-codeword share of failed checks)
		const bool dd_track = ddraw != nullptr && ddpass < ddimp_rounds() && !G;
		std::vector<uint8_t> dd_hard; double dd_share = 1e9;
		auto decode_all = [&](const std::vector<double> &llr) {
			Multi M; M.hard.assign(size_t(ncoded), 0);
			if (LdpcStats::on()) LdpcStats::get().add("decode_all");
			for (int m = 0; m < K; m++) {
				if (fb_reuse && kn[size_t(m)]) {                           // GQTOR_CWFB: known from an earlier attempt
					std::vector<uint8_t> h1(size_t(code.n));
					for (int i = 0; i < code.n; i++) { h1[size_t(i)] = kbits[slot(i, m, K)]; M.hard[slot(i, m, K)] = h1[size_t(i)]; }
					const auto inf = code.extract_info(h1);
					M.info.insert(M.info.end(), inf.begin(), inf.end());
					continue;
				}
				std::vector<double> l1(size_t(code.n));
				for (int i = 0; i < code.n; i++) l1[size_t(i)] = llr[slot(i, m, K)];
				decltype(code.decode(l1, 50)) r1{}; r1.ok = false; r1.iters = 0;
				{
					const double g = mi_gate();
					const bool st = LdpcStats::on();
					const double mi = (g > 0 || st) ? soft_info(l1) / (double(code.k) / double(code.n)) : 9.0;   // in code rates
					if (g > 0 && mi < g && code.soft_syndrome(l1) < mi_gate_ss()) {
						r1.ok = false; r1.iters = 50; r1.hard.resize(size_t(code.n));
						for (int i = 0; i < code.n; i++) r1.hard[size_t(i)] = l1[size_t(i)] < 0 ? 1 : 0;
						if (st) LdpcStats::get().add("mi.gated");
					} else r1 = code.decode(l1, 50);
					if (st && r1.ok) {   // the soft bits' scale against the decoded bits: the information at c x the soft bit (largest at the true scale)
						static const double cs[] = {0.125, 0.18, 0.25, 0.35, 0.5, 0.7, 1.0, 1.4, 2.0};
						for (double c : cs) { double a = 0;
							for (int i = 0; i < code.n; i++) { const double x = c * l1[size_t(i)] * (r1.hard[size_t(i)] ? -1.0 : 1.0); a += x > 30 ? 0.0 : x < -30 ? -x / std::log(2.0) : std::log2(1.0 + std::exp(-x)); }
							char b[48]; std::snprintf(b, sizeof b, "llrcal %5.3f", c); LdpcStats::get().add(b, 1.0 - a / double(code.n)); }
						LdpcStats::get().add("llrcal n");
						{ const double c = code.llr_scale(l1); if (c > 0) { LdpcStats::get().add("llrcal blind log2 sum", std::log2(c)); LdpcStats::get().add("llrcal blind n"); } else LdpcStats::get().add("llrcal blind none"); }
					}
					if (st) { char b[48]; std::snprintf(b, sizeof b, "ss %5.2f %s", std::max(-0.2, std::min(1.0, std::floor(code.soft_syndrome(l1) * 20) / 20)), r1.ok ? "ok" : "fail"); LdpcStats::get().add(b); }
					if (st) { char b[48]; std::snprintf(b, sizeof b, "mi %4.2f %s", std::min(3.0, std::floor(mi * 10) / 10), r1.ok ? "ok" : "fail"); LdpcStats::get().add(b); }
				}
				M.ok = M.ok && r1.ok; M.iters = std::max(M.iters, r1.iters);
				for (int i = 0; i < code.n && i < int(r1.hard.size()); i++) M.hard[slot(i, m, K)] = r1.hard[size_t(i)];
				const auto inf = code.extract_info(r1.hard);
				M.info.insert(M.info.end(), inf.begin(), inf.end());
				if (fbm && r1.ok && int(r1.hard.size()) >= code.n) {
					if (kbits.empty()) kbits.assign(size_t(ncoded), 0);
					for (int i = 0; i < code.n; i++) kbits[slot(i, m, K)] = r1.hard[size_t(i)];
					kn[size_t(m)] = 1; nkn++;
					if (LdpcStats::on()) LdpcStats::get().add("cwfb.codeword_kept");
				}
			}
			if (dd_track && !M.ok) {
				double sh = 0;
				std::vector<uint8_t> cwb(size_t(code.n));
				for (int m = 0; m < K; m++) {
					for (int i = 0; i < code.n; i++) cwb[size_t(i)] = M.hard[slot(i, m, K)];
					sh = std::max(sh, code.fail_share(cwb));
				}
				if (sh < dd_share) { dd_share = sh; dd_hard = M.hard; }
			}
			return M;
		};
		// GQTOR_DDROW=1 (prototype, bench 2026-12-15, wip/bench-rec-20261215/analysis.md): a decision-directed common
		// complex gain for every DATA row. On the two-radio bench the radios' envelope-dependent gain (AGC/ALC acting on
		// the OFDM peaks) moved each 12.5 ms row by ~0.5-2.5 dB, and the data rows sat ~3 dB further off the pilot-row
		// channel than the pilot rows themselves: the pilot interpolation cannot see either. Per data row: slice the
		// equalised cells, g = sum z conj(h x^) / sum |h x^|^2 over its carriers; the spread of g over the rows is shrunk
		// by how much of it the estimation noise alone would make (no real variation: nothing applied), and the block's
		// mean data-row gain is taken out with it. Decoded first with the correction; if LDPC fails, the uncorrected
		// rows are decoded as before (an extra decode only on a failure).
		// ON by default since 2026-12-20 (corpus replay: the bench radio model +0.9 dB; every linear channel unchanged).
		static const int ddrow = [] { const char *e = SIGNUM_KNOB("GQTOR_DDROW"); return e ? std::atoi(e) : 1; }();
		std::vector<std::vector<cd>> z_nodd;
		auto dd_rows = [&]() -> bool {
			if (!ddrow || G || nc < 8 || (hinterp && hgrid.size() != size_t(np))) return false;
			// Only where the hard decisions are reliable: decision errors pull every row's gain toward 0 (BPSK: by 1 - 2 Pe)
			// and the correction then read a weak block's SNR 1-2 dB LOW (replay with added noise, 2026-12-15). The pilot
			// rows' SNR (their residual around the block average, which also carries the row-to-row variation, so it is a
			// lower bound) must clear the constellation's ~1 % symbol-error point plus a margin: 8 dB + 3 dB a bit over 1.
			{
				double hp = 0; for (int k = 0; k < nc; k++) hp += std::norm(havg[size_t(k)]); hp /= double(nc);
				const double psnr = 10.0 * std::log10(hp / sigma2 + 1e-30);
				static const double base = [] { const char *e = SIGNUM_KNOB("GQTOR_DDROW_MIN"); return e ? std::atof(e) : 8.0; }();
				static const double step = [] { const char *e = SIGNUM_KNOB("GQTOR_DDROW_STEP"); return e ? std::atof(e) : 3.0; }();
				if (psnr < base + step * double(q.b - 1)) return false;
			}
			std::vector<char> isp(size_t(np), 0); for (int pp : ppos) isp[size_t(pp)] = 1;
			std::vector<cd> num(size_t(np), cd(0, 0)); std::vector<double> den(size_t(np), 0.0), nv(size_t(np), 0.0);
			if (dfts) {   // the same gain from the row's despread values (a common gain passes through the equaliser)
				std::vector<cd> xo; double rel = 0; int cur = -1;
				for (int s = 0; s < nsym; s++) {
					const int p = dmap[size_t(s)].first, n = dmap[size_t(s)].second;
					if (p != cur) { dfts_eq(p, hinterp, 1.0, xo, rel); cur = p; }
					const cd yk = xo[size_t(n)];
					const cd xh(slice(yk.real(), q.ampI), q.hq ? slice(yk.imag(), q.ampQ) : 0.0);
					num[size_t(p)] += yk * std::conj(xh); den[size_t(p)] += std::norm(xh); nv[size_t(p)] += std::norm(xh) / std::max(rel, 1e-9);
				}
			} else
			for (int s = 0; s < nsym; s++) {
				const int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
				const cd h = hinterp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
				const double hn = std::norm(h); if (hn < 1e-12) continue;
				const cd yk = z[size_t(p)][size_t(k)] * std::conj(h) / hn;
				const cd xh(slice(yk.real(), q.ampI), q.hq ? slice(yk.imag(), q.ampQ) : 0.0);
				const cd m = h * xh;
				num[size_t(p)] += z[size_t(p)][size_t(k)] * std::conj(m); den[size_t(p)] += std::norm(m); nv[size_t(p)] += sig2k[size_t(k)] * std::norm(m);
			}
			std::vector<cd> g(size_t(np), cd(1, 0)); std::vector<double> ve(size_t(np), 0.0);
			int n = 0; cd gm = 0;
			for (int p = 0; p < np; p++) if (!isp[size_t(p)] && den[size_t(p)] > 0) { g[size_t(p)] = num[size_t(p)] / den[size_t(p)]; ve[size_t(p)] = nv[size_t(p)] / (den[size_t(p)] * den[size_t(p)]); gm += g[size_t(p)]; n++; }
			if (n < 3) return false;
			gm /= double(n);
			double vobs = 0, vest = 0;
			for (int p = 0; p < np; p++) if (!isp[size_t(p)] && den[size_t(p)] > 0) { vobs += std::norm(g[size_t(p)] - gm); vest += ve[size_t(p)]; }
			vobs /= double(n - 1); vest /= double(n);
			const double w = vobs > 0 ? std::max(0.0, vobs - vest) / vobs : 0.0;
			{ static const bool dbg = SIGNUM_KNOB("GQTOR_DDROW_DBG") != nullptr; if (dbg) std::fprintf(stderr, "[ddrow] rows %d |gm| %.3f arg %.3f sd %.3f est-sd %.3f w %.2f\n", n, std::abs(gm), std::arg(gm), std::sqrt(vobs), std::sqrt(vest), w); }
			if (w <= 0 || std::abs(gm) < 0.5 || std::abs(gm) > 2.0) return false;
			z_nodd = z;
			for (int p = 0; p < np; p++) {
				if (isp[size_t(p)] || den[size_t(p)] <= 0) continue;
				const cd gs = gm + w * (g[size_t(p)] - gm);
				if (std::abs(gs) < 1e-3) continue;
				const cd inv = 1.0 / gs;
				for (int k = 0; k < nc; k++) z[size_t(p)][size_t(k)] *= inv;
			}
			return true;
		};
		const bool dd_on = dd_rows();
		// GQTOR_DNOISE=1 (radio model, 2026-12-15): each carrier's noise from its DATA cells (decision-directed: the
		// distance of every equalised cell to its nearest point) instead of from the pilot rows alone. On the bench the
		// pilot rows sat ~3 dB nearer the channel than the data rows (the radios' envelope-following gain treats the
		// low-peak pilot rows differently), so the soft bits were overconfident, and unevenly so across carriers. The
		// decoder is normalised min-sum (blind to one common scale), so what this changes is the weighting between
		// carriers. Only where the hard decisions are reliable (the DDROW gate); shrunk toward the median carrier.
		static const int dnoise = [] { const char *e = SIGNUM_KNOB("GQTOR_DNOISE"); return e ? std::atoi(e) : 0; }();
		std::vector<double> sig2k_nodn;
		if (dnoise && !G && !dfts && nc >= 8 && (!hinterp || hgrid.size() == size_t(np))) {
			double hp = 0; for (int k = 0; k < nc; k++) hp += std::norm(havg[size_t(k)]); hp /= double(nc);
			static const double base = [] { const char *e = SIGNUM_KNOB("GQTOR_DDROW_MIN"); return e ? std::atof(e) : 8.0; }();
			static const double step = [] { const char *e = SIGNUM_KNOB("GQTOR_DDROW_STEP"); return e ? std::atof(e) : 3.0; }();
			if (10.0 * std::log10(hp / sigma2 + 1e-30) >= base + step * double(q.b - 1)) {
				std::vector<double> nk(size_t(nc), 0.0); std::vector<int> ck(size_t(nc), 0);
				for (int s = 0; s < nsym; s++) {
					const int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
					const cd h = hinterp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
					const double hn = std::norm(h); if (hn < 1e-12) continue;
					const cd yk = z[size_t(p)][size_t(k)] * std::conj(h) / hn;
					const cd xh(slice(yk.real(), q.ampI), q.hq ? slice(yk.imag(), q.ampQ) : 0.0);
					nk[size_t(k)] += std::norm(z[size_t(p)][size_t(k)] - h * xh); ck[size_t(k)]++;
				}
				std::vector<double> raw(size_t(nc), 0.0), srt;
				for (int k = 0; k < nc; k++) if (ck[size_t(k)] > 0) { raw[size_t(k)] = nk[size_t(k)] / double(ck[size_t(k)]); srt.push_back(raw[size_t(k)]); }
				if (srt.size() >= size_t(nc / 2)) {
					std::nth_element(srt.begin(), srt.begin() + long(srt.size() / 2), srt.end());
					const double med = srt[srt.size() / 2] + 1e-12;
					constexpr double kShrink = 3.0;
					sig2k_nodn = sig2k;
					for (int k = 0; k < nc; k++) {
						const double n = double(ck[size_t(k)]);
						const double v = n > 0 ? (n * raw[size_t(k)] + kShrink * med) / (n + kShrink) : med;
						sig2k[size_t(k)] = std::max(v, 0.5 * med);
					}
					if (dnoise == 2) for (int k = 0; k < nc; k++) sig2k[size_t(k)] = std::max(sig2k[size_t(k)], sig2k_nodn[size_t(k)]);
				}
			}
		}
		bool used_interp = hinterp;
		std::vector<double> l0;
		Multi r;
		// GQTOR_CE_NOAVG=1 (hiphy2, 2026-12-15): after a CE block and the interpolation both failed, skip the block
		// average's decode. CE weighs the pilot rows by their measured coherence, so on a steady channel it already is
		// the block average (with a better frequency fit) and on a fading one the average is no use: a failed block
		// cost three LDPC decodes with CE against two without.
		// =1 skips it always; that also cost blocks at the clean threshold, where the average still rescues a few
		// (SL5 clean -1 dB 77 -> 74 of 240, SL10 clean 22 dB 65 -> 63). =2 skips it when the interpolation's failure
		// was far (a codeword's share of failed checks over GQTOR_CE_GATE, 0.35): it rescued none of those blocks.
		// =3 (the DEFAULT since 2026-12-15, =0 never skips): skips it when the CE attempt's own failure was far (a
		// wrong rung candidate, a block far below its rung): every one of those blocks came back (77, 65).
		static const int ce_noavg = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_NOAVG"); return e ? std::atoi(e) : 3; }();
		static const double ce_gate = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_GATE"); return e ? std::atof(e) : 0.35; }();
		auto came_near = [&](const Multi &mm) {
			if (int(mm.hard.size()) < ncoded) return false;
			std::vector<uint8_t> cwb(size_t(code.n));
			for (int m = 0; m < K; m++) {
				for (int i = 0; i < code.n; i++) cwb[size_t(i)] = mm.hard[slot(i, m, K)];
				if (code.fail_over(cwb, ce_gate)) return false;
			}
			return true;
		};
		bool ce_tried = use_ce, ce_near = false;   // =3: the CE attempt (not the interpolation's) came near
		std::vector<double> lce;
		if (ce_late) {
			l0 = run(true); r = decode_all(l0);
			if (!r.ok && came_near(r)) {
				do_ce();
				if (use_ce) {
					ce_tried = true;
					std::swap(hgrid, hce);
					auto l1 = run(true); auto rc = decode_all(l1);
					if (rc.ok) { r = rc; l0 = l1; }                    // hce holds the interpolation (GQTOR_CE_SNRI)
					else { std::swap(hgrid, hce); use_ce = false; }
				}
				ce_noise = false;   // the block average below, as without CE
			}
		} else if (use_ce) {                                            // GQTOR_CE: the LMMSE estimate first
			std::swap(hgrid, hce);
			l0 = run(true); r = decode_all(l0);
			ce_near = !r.ok && came_near(r);
			if (!r.ok && chase_hook() && chase2_l() == 1) lce = l0;   // GQTOR_CHASE2_L: the memory keeps the LMMSE estimate's soft bits
			if (!r.ok) { std::swap(hgrid, hce); use_ce = false; if (ce_nfb() < 2) ce_noise = false; }
			// then the interpolation, as before CE, whenever the CE block failed: impulsive static with a comb (noisy
			// urban) takes the LMMSE off the channel, and SL5 bursts there decoded 20 % of blocks without this step
			// against 100 % with it (and without CE). GQTOR_CE_IR=<r> keeps the old CE=1 behaviour (the interpolation
			// only when the pilot coherence is under r), for A/B.
			static const double ce_ir = [] { const char *e = SIGNUM_KNOB("GQTOR_CE_IR"); return e ? std::atof(e) : 2.0; }();
			// GQTOR_CE2_SKIP (2026-12-24): with the fitted estimate (GQTOR_CE2) the interpolation's decode after a failed
			// block almost never wins (blocks decoded with / without it, fable-radical-2026-12-23.md 2.9: white, CCIR
			// poor, Jakes flutter, noisy urban, residential the same or one block apart) and costs about half a failed
			// block's time. It still wins under static (SL8 NVIS 70 -> 60 of 160) and fast Gaussian flutter (111 ->
			// 106), so it is kept when the burst's impulse suppressor found static (rx_static) or the pilots' coherence
			// a spacing apart is under GQTOR_CE2_SKIP_R (0.8: failed blocks on CCIR poor read 0.90-0.95, on polar flutter
			// 0.05-0.45). 0 = always tried, as before. Links (2026-12-24, 54 paired, plain and
			// radio model): 53 identical, 1 better. Measured 2026-12-24 (blocks decoded skip off / on; ms a block or
			// burst, one loaded core): SL7 poor 4 / 6 / 8 dB 38 / 100 / 160 of 200 both, 27.6 / 19.1 / 14.1 -> 18.0 / 13.3 /
			// 6.5 ms; SL5 poor -2 / 0 / 2 dB 33 / 103 / 179 -> 33 / 105 / 180, 29.7 / 25.7 / 15.9 -> 14.6 / 12.2 / 9.1 ms; SL5
			// white 23 / 104 / 189 -> 24 / 107 / 189; flutter (both kinds), SL8 NVIS 70 / 127 of 160, SL5 noisy urban,
			// SL8 residential, SL7 urban crashes: the same counts.
			static const int ce2_skip = [] { const char *e = SIGNUM_KNOB("GQTOR_CE2_SKIP"); return e ? std::atoi(e) : 1; }();   // on since 2026-12-24
			static const double ce2_skip_r = [] { const char *e = SIGNUM_KNOB("GQTOR_CE2_SKIP_R"); return e ? std::atof(e) : 0.8; }();
			const bool skip_ir = ce2_skip && ce2() == 1 && !rx_static() && ce_r1 >= ce2_skip_r;
			{ static const bool dbg = SIGNUM_KNOB("GQTOR_CE_DBG") != nullptr; if (dbg && !r.ok) std::fprintf(stderr, "[ce] failed first decode: r1 %.3f static %d skip %d\n", ce_r1, int(rx_static()), int(skip_ir)); }
			if (!r.ok && !skip_ir && (ce_mode == 2 || ce_r1 < ce_ir)) { l0 = run(true); r = decode_all(l0); }
		} else { l0 = run(hinterp); r = decode_all(l0); }       // interp if enabled (fading + clean)
		if (LdpcStats::on()) LdpcStats::get().add(std::string("phy.first ") + (r.ok ? "ok" : came_near(r) ? "near" : "far"));
		if (hinterp && !r.ok && !(G && G->h) && !(ce_tried && (ce_noavg == 1 || (ce_noavg == 2 && !came_near(r)) || (ce_noavg == 3 && !ce_near)))) { auto r2 = decode_all(run(false)); if (r2.ok) { r = r2; used_interp = false; } }   // interp's LDPC did not converge: fall back to the floor-robust average
		if (dd_on && !r.ok) {                                   // GQTOR_DDROW: the corrected rows did not decode: as before
			z = z_nodd;
			l0 = run(hinterp); r = decode_all(l0); used_interp = hinterp;
			if (hinterp && !r.ok) { auto r2 = decode_all(run(false)); if (r2.ok) { r = r2; used_interp = false; } }
		}
		// GQTOR_CNC=N (hiphy, 2026-12-13; 0 = off): clipping-noise cancellation on a clipped rung (SL5-SL9). The
		// transmitter's crest-factor reduction (clip_rows) leaves in-band distortion on every data cell, about 1 dB of
		// Es/N0 at SL7, which the receiver can rebuild exactly from the bits. After every estimate has failed, the
		// first attempt's hard decisions are re-modulated and clipped as the transmitter did, the distortion each cell
		// got (clipped minus ideal point) is taken off the received cell through the channel estimate, and the block is
		// decoded again; N rounds, each from the newest decisions. Decision-aided clipping-noise cancellation is an old
		// idea (Tellado's book; Chen and Haimovich, 2003); the implementation is our own. Receiver only.
		static const int cnc = [] { const char *e = SIGNUM_KNOB("GQTOR_CNC"); return e ? std::atoi(e) : 0; }();
		// Only for a block that came near (GQTOR_CNC_GATE: every codeword's share of failed checks under 0.35; noise, a
		// window past a burst's end or the wrong rung leaves about half): the extra decodes cost CPU only where they can win.
		static const double cnc_gate = [] { const char *e = SIGNUM_KNOB("GQTOR_CNC_GATE"); return e ? std::atof(e) : 0.35; }();
		auto near = [&](const Multi &mm) {
			if (int(mm.hard.size()) < ncoded) return false;
			std::vector<uint8_t> cwb(size_t(code.n));
			for (int m = 0; m < K; m++) {
				for (int i = 0; i < code.n; i++) cwb[size_t(i)] = mm.hard[slot(i, m, K)];
				if (code.fail_over(cwb, cnc_gate)) return false;
			}
			return true;
		};
		// GQTOR_CNC_MINBITS=b (hiphy2, 2026-12-14; default 0 = every clipped rung): only rungs of at least b bits a
		// symbol (6 = the 64/256-QAM rungs that GQTOR_CLIPHI clips), so the high-rung package leaves SL5-SL9 alone.
		static const int cnc_minb = [] { const char *e = SIGNUM_KNOB("GQTOR_CNC_MINBITS"); return e ? std::atoi(e) : 0; }();
		if (!r.ok && cnc > 0 && !dfts && q.b >= cnc_minb && clip_level() > 0 && !G && near(r)) {
			const bool ce_avail = !hce.empty();
			if (ce_avail) { std::swap(hgrid, hce); use_ce = true; }   // the CE estimate when there is one, else the interpolation
			const auto z0 = z;
			Multi rc = r;
			std::vector<uint8_t> grp(size_t(b), 0);
			bool won = false;
			for (int it = 0; it < cnc && !won; it++) {
				std::vector<std::vector<cd>> g(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0))), xi = g;
				for (int pp : ppos) for (int k = 0; k < nc; k++) g[size_t(pp)][size_t(k)] = pilot(k);
				for (int s2 = 0; s2 < nsym; s2++) {
					for (int i = 0; i < b; i++) { const int idx = s2 * b + i; grp[size_t(i)] = uint8_t((idx < ncoded ? rc.hard[size_t(idx)] : 0) ^ (wh ? pn(idx) : 0)); }
					const cd x = q.map(grp.data());
					g[size_t(dmap[size_t(s2)].first)][size_t(dmap[size_t(s2)].second)] = x;
					xi[size_t(dmap[size_t(s2)].first)][size_t(dmap[size_t(s2)].second)] = x;
				}
				const std::vector<float> yt = synth(g, np, ppos);
				for (int s2 = 0; s2 < nsym; s2++) {
					const int p = dmap[size_t(s2)].first, k = dmap[size_t(s2)].second;
					const auto &wk = wref()[size_t(k)]; cd acc = 0;
					for (int i = 0; i < kBody; i++) { const int idx = p * stride() + cp + i; acc += double(yt[size_t(idx)]) * std::conj(wk[size_t(idx)]); }
					const cd d = acc * (2.0 / kBody) - xi[size_t(p)][size_t(k)];
					const cd h = hinterp ? hgrid[size_t(p)][size_t(k)] : havg[size_t(k)];
					z[size_t(p)][size_t(k)] = z0[size_t(p)][size_t(k)] - h * d;
				}
				rc = decode_all(run(hinterp));
				if (rc.ok) won = true;
			}
			z = z0;
			if (won) { r = rc; used_interp = hinterp; }
			else if (ce_avail) { std::swap(hgrid, hce); use_ce = false; }
		}
		// GQTOR_CWFB=2: every attempt failed, but some codewords are known: their bits back into the demapper (see cwfb())
		// ... left out while the host's CPU health is not OK (lean_now(), as GQTOR_CPE_FB's second decode: degrade, never fail; counted in lean_skips())
		if (!r.ok && fbm >= 2 && nkn > 0 && nkn < K && hgrid.size() == size_t(np) && lean_now()) lean_skips()++;
		else if (!r.ok && fbm >= 2 && nkn > 0 && nkn < K && hgrid.size() == size_t(np)) {
			if (LdpcStats::on()) LdpcStats::get().add("cwfb.stage");
			const auto hsave = hgrid; const bool uce0 = use_ce;
			if (!hce.empty() && hce.size() == size_t(np)) { hgrid = hce; use_ce = true; }   // the LMMSE estimate when there is one
			for (int round = 0; round < K && !r.ok; round++) {
				const int before = nkn;
				if (q.b == 1) {
					// BPSK: every cell of a known codeword is a pilot. Per carrier, the kernel-weighted mean of z / x over the
					// pilot rows and the known cells, the kernel the Gaussian time correlation the pilots showed (ce_r1 a
					// pilot spacing apart: a steady channel averages the block, a fast fade its neighbourhood).
					std::vector<std::vector<cd>> ob(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
					std::vector<std::vector<char>> has(size_t(np), std::vector<char>(size_t(nc), 0));
					for (int pp : ppos) for (int k = 0; k < nc; k++) { ob[size_t(pp)][size_t(k)] = z[size_t(pp)][size_t(k)]; has[size_t(pp)][size_t(k)] = 1; }
					for (int s = 0; s < nsym && s < ncoded; s++) {
						if (!kn[size_t(cw_of(s))]) continue;
						const int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
						const uint8_t tb = uint8_t(kbits[size_t(s)] ^ (wh ? pn(s) : 0));
						const double x = q.map(&tb).real();
						if (std::fabs(x) < 1e-9) continue;
						ob[size_t(p)][size_t(k)] = z[size_t(p)][size_t(k)] / x; has[size_t(p)][size_t(k)] = 1;
					}
					const double r1c = std::min(0.99999, std::max(0.05, ce_r1));
					const double lr1 = std::log(r1c), D = double(pilotP + 1);
					int W = np;
					for (int d = 1; d < np; d++) { const double x = d / D; if (std::exp(lr1 * x * x) < 0.05) { W = d; break; } }
					std::vector<double> kw(size_t(W) + 1); for (int d = 0; d <= W; d++) { const double x = d / D; kw[size_t(d)] = std::exp(lr1 * x * x); }
					for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) {
						cd a = 0; double ws = 0;
						for (int p2 = std::max(0, p - W); p2 <= std::min(np - 1, p + W); p2++) if (has[size_t(p2)][size_t(k)]) { const double w2 = kw[size_t(std::abs(p2 - p))]; a += w2 * ob[size_t(p2)][size_t(k)]; ws += w2; }
						if (ws > 0) hgrid[size_t(p)][size_t(k)] = a / ws;
					}
					use_ce = false;
				}
				pri = true;
				auto lf = run(true);
				pri = false;
				auto rc = decode_all(lf);
				if (rc.ok) { r = rc; used_interp = true; if (LdpcStats::on()) LdpcStats::get().add("cwfb.stage_won"); break; }
				if (nkn == before) break;
			}
			if (!r.ok) { hgrid = hsave; use_ce = uce0; }
			else if (use_ce) { hce = hsave; }   // GQTOR_CE_SNRI reads the interpolation from hce
		}
		// (Left out while the CPU health is not OK, lean_now(): a near-miss block costs 2-3x its decode time with N = 2.
		// Rounds, SL7 CCIR poor at 6 dB PEP, blocks of 200: 0: 100, 1: 102, 2: 107, 4: 113; SL9 white noise 15 dB: 140 / 144 / 153 / 162.)
		// GQTOR_TCE=N (fable3, 2026-12-23; 0 = off): decision-aided channel estimate, up to N rounds on a block every attempt
		// above failed. The failed decode's decisions (codewords GQTOR_CWFB knows: their true bits) are mapped back to
		// symbols, every data row whose cells are all data becomes a row of channel observations z conj(x) / |x|^2 beside
		// the pilot rows, and ce_ml fits and filters over all of them (12.5 ms apart instead of a pilot spacing; wrong
		// decisions read as noise, which the fit measures). Only up to GQTOR_TCE_MAXB bits a symbol (default 8 = every rung; an inner
		// QAM point divides the noise by a small |x|^2, yet 64- and 256-QAM gained too: SL14 white noise 30 dB PEP 109 of 200 against 98).
		{
			static const int tce = [] { const char *e = SIGNUM_KNOB("GQTOR_TCE"); return e ? std::atoi(e) : 0; }();
			static const int tce_maxb = [] { const char *e = SIGNUM_KNOB("GQTOR_TCE_MAXB"); return e ? std::atoi(e) : 8; }();
			// GQTOR_TCE_GATE=g (default 0.4; 1 = every failed block): only a block whose failed decode came near, its
			// codewords' mean share of failed checks at most g (a window that holds no such block reads ~0.5).
			static const double tce_gate = [] { const char *e = SIGNUM_KNOB("GQTOR_TCE_GATE"); return e ? std::atof(e) : 0.4; }();
			bool tgo = !r.ok && tce > 0 && !dfts && !lean_now() && !G && q.b <= tce_maxb && int(r.hard.size()) >= ncoded && hgrid.size() == size_t(np);
			if (tgo && tce_gate < 1.0) {
				double sh = 0; std::vector<uint8_t> cwb(size_t(code.n));
				for (int m = 0; m < K; m++) { for (int i = 0; i < code.n; i++) cwb[size_t(i)] = r.hard[slot(i, m, K)]; sh += code.fail_share(cwb); }
				sh /= double(K);
				static const bool tdbg = SIGNUM_KNOB("GQTOR_CE_DBG") != nullptr;
				if (tdbg) std::fprintf(stderr, "[tce] share %.3f\n", sh);
				tgo = sh <= tce_gate;
			}
			if (tgo) {
				const auto hsave = hgrid; const auto mse_save = hmse; const bool uce0 = use_ce; const auto s2save = sig2k_ce; const bool cn0 = ce_noise;
				std::vector<int> cells(size_t(np), 0);
				for (int s2 = 0; s2 < nsym; s2++) cells[size_t(dmap[size_t(s2)].first)]++;
				std::vector<int> pall;
				{ std::vector<char> isp(size_t(np), 0); for (int pp : ppos) isp[size_t(pp)] = 1;
				  for (int p2 = 0; p2 < np; p2++) if (isp[size_t(p2)] || cells[size_t(p2)] == nc) pall.push_back(p2); }
				std::vector<uint8_t> hd = r.hard, grp(size_t(b), 0);
				for (int round = 0; round < tce && !r.ok; round++) {
					if (LdpcStats::on()) LdpcStats::get().add("tce.round");
					auto zz = z;
					for (int s2 = 0; s2 < nsym; s2++) {
						for (int i = 0; i < b; i++) { const int idx = s2 * b + i; const uint8_t bit = idx < ncoded ? ((!kbits.empty() && kn[size_t(cw_of(idx))]) ? kbits[size_t(idx)] : hd[size_t(idx)]) : 0; grp[size_t(i)] = uint8_t(bit ^ (wh ? pn(idx) : 0)); }
						const cd x = q.map(grp.data());
						const int p2 = dmap[size_t(s2)].first, k2 = dmap[size_t(s2)].second;
						zz[size_t(p2)][size_t(k2)] = z[size_t(p2)][size_t(k2)] * std::conj(x) / std::max(std::norm(x), 1e-6);
					}
					std::vector<std::vector<cd>> h2; std::vector<double> mse2, nk2; double s2n2 = 0, r1b = 1;
					if (!ce_ml(zz, np, pall, h2, mse2, s2n2, &nk2, &r1b)) break;
					hgrid = h2; hmse = mse2; use_ce = true;
					if (sig2k_ce.size() != size_t(nc)) { sig2k_ce = sig2k; }
					auto lt = run(true); auto rc = decode_all(lt);
					if (rc.ok) { r = rc; l0 = lt; used_interp = true; if (LdpcStats::on()) LdpcStats::get().add("tce.won"); break; }
					if (int(rc.hard.size()) < ncoded || rc.hard == hd) break;
					hd = rc.hard;
				}
				if (!r.ok) { hgrid = hsave; hmse = mse_save; use_ce = uce0; sig2k_ce = s2save; ce_noise = cn0; }
				else hce = hsave;
			}
		}
		// Memory ARQ: summed with an earlier failed copy of the same frame (a go-back-N resend is the same bits),
		// two copies that each fail can decode together — about 3 dB, and a static crash rarely hits both.
		if (!r.ok && chase)
			for (size_t ci = 0; ci < chase->size(); ci++) {
				const std::vector<double> *pr = (*chase)[ci];
				if (!pr || pr->size() != l0.size()) continue;
				std::vector<double> lc(l0);
				// (GQTOR_CHASE_CAL, 2026-12-23, removed: each copy brought to its true scale, read from the code's checks
				// (Ldpc::llr_scale), before the sum. Never applied in 8 det links: a copy that failed sits within two
				// standard deviations of noise by its check count (rate 1/4, 25 % raw errors: 46.9 % of checks fail), so
				// the scale cannot be read. In those links the plain sum itself won 3 times in ~8000 tries.)
				for (size_t i = 0; i < lc.size(); i++) lc[i] += (*pr)[i];
				auto rc = decode_all(lc);
				if (rc.ok && LdpcStats::on()) LdpcStats::get().add("chase plain won");
				if (rc.ok) { r = rc; used_interp = hinterp; if (chase_used) *chase_used = int(ci); break; }
			}
		if (!r.ok && !G && chase_hook()) {   // GQTOR_CHASE2: the copies the link layer found to be this frame
			if (chase2_l() == 2) l0 = run(false); else if (!lce.empty()) l0 = std::move(lce);
			std::vector<double> lc;
			for (int att = 0; att < 4 && !r.ok && chase_hook()(l0, att, lc) && lc.size() == l0.size(); att++) {
				auto rc = decode_all(lc);
				if (rc.ok) { r = rc; used_interp = hinterp; if (chase_used) *chase_used = kChaseHook; }
			}
		}
		if (llr_out) *llr_out = std::move(l0);
		// Report the REAL LDPC convergence (syndrome satisfied), not an unconditional success. find_decode_burst
		// relies on this to stop a multi-block burst at its true end (a non-converged block is noise past the
		// burst, or the next transmission's chirp); forcing ok=true made it grind every block to garbage and
		// leaned entirely on the outer CRC. A satisfied syndrome is a reliable positive; the CRC still guards
		// delivery. extract_info is still returned for the CRC/ARQ layer to judge on its own.
		RxOut o; o.ok = r.ok; o.iters = r.iters; o.info = r.info; o.rho = rho; o.gap = pilotP + 1; o.lsq_rows = lsq_rows;
		if (!r.ok && cpe_fb() > 0 && !G) o.near = near(r);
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
			if (clip_level() > 0 || dfts) {
				std::vector<std::vector<cd>> g(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
				for (int pp : ppos) for (int k = 0; k < nc; k++) g[size_t(pp)][size_t(k)] = pilot(k);
				for (int s = 0; s < nsym; s++) {
					for (int i = 0; i < b; i++) { const int idx = s * b + i; grp[size_t(i)] = uint8_t((idx < ncoded ? r.hard[size_t(idx)] : 0) ^ (wh ? pn(idx) : 0)); }
					g[size_t(dmap[size_t(s)].first)][size_t(dmap[size_t(s)].second)] = q.map(grp.data());
				}
				dfts_rows(g, np, ppos);
				const std::vector<float> yt = synth(g, np, ppos);
				zref.assign(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
				for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { const auto &wk = wref()[size_t(k)]; cd acc = 0;
					for (int i = 0; i < kBody; i++) { int idx = p * stride() + cp + i; acc += double(yt[size_t(idx)]) * std::conj(wk[size_t(idx)]); }
					zref[size_t(p)][size_t(k)] = acc * (2.0 / kBody); }
			}
			std::vector<double> es; es.reserve(size_t(nsym));
			// GQTOR_DDROW_SNR=0 (radio model, 2026-12-15): with GQTOR_DDROW, read the SNR on the rows as received (the
			// row correction helps the decode only): with it the reading rose ~2 dB on the radio model and the rung
			// advice then sent bursts at a 16-QAM 3/4 rung that the corrected decode could not carry. Default 1 (as before).
			static const int dd_snr = [] { const char *e = SIGNUM_KNOB("GQTOR_DDROW_SNR"); return e ? std::atoi(e) : 1; }();
			const std::vector<std::vector<cd>> &zs = (dd_snr == 0 && dd_on && !z_nodd.empty()) ? z_nodd : z;
			const bool c2s = ce2() && ce2_snr() && use_ce && used_interp && ce_r1 < ce2_snr_r();   // GQTOR_CE2_SNR
			if (dfts) {   // every carrier of every data row carries the row (zref: the rows as sent)
				std::vector<char> isp(size_t(np), 0); for (int pp : ppos) isp[size_t(pp)] = 1;
				const bool hi = use_ce && ce_snri() && !c2s && hce.size() == size_t(np);
				for (int p = 0; p < np; p++) { if (isp[size_t(p)]) continue;
					for (int k = 0; k < nc; k++) {
						const cd h = used_interp ? (hi ? hce[size_t(p)][size_t(k)] : hgrid[size_t(p)][size_t(k)]) : havg[size_t(k)];
						const cd x = h * zref[size_t(p)][size_t(k)];
						ps += std::norm(x); pe += std::norm(zs[size_t(p)][size_t(k)] - x); es.push_back(std::norm(zs[size_t(p)][size_t(k)] - x));
					} }
			} else
			for (int s = 0; s < nsym; s++) {
				for (int i = 0; i < b; i++) { const int idx = s * b + i; grp[size_t(i)] = uint8_t((idx < ncoded ? r.hard[size_t(idx)] : 0) ^ (wh ? pn(idx) : 0)); }
				const int p = dmap[size_t(s)].first, k = dmap[size_t(s)].second;
				const bool hi = use_ce && ce_snri() && !c2s && hce.size() == size_t(np);   // GQTOR_CE_SNRI: hce holds the interpolation here
				const cd h = used_interp ? (hi ? hce[size_t(p)][size_t(k)] : hgrid[size_t(p)][size_t(k)]) : havg[size_t(k)];
				const cd x = h * (zref.empty() ? q.map(grp.data()) : zref[size_t(p)][size_t(k)]);
				ps += std::norm(x); pe += std::norm(zs[size_t(p)][size_t(k)] - x);
				es.push_back(std::norm(zs[size_t(p)][size_t(k)] - x));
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
			if (c2s) { o.snr_db -= ce2_snr_off(); o.snr_rob -= ce2_snr_off(); }
		}
		// GQTOR_DDIMP=<rounds> (static-x, 2026-12-16; 0 = off): the static found against the block's own decisions.
		// The suppressor and GQTOR_LSQ find static in the received samples, where the signal hides any crash smaller
		// than itself: under the simulator's NVIS static at 25 dB PEP, SL7's rows came out at 16 dB SINR after the
		// suppressor and LSQ, against 22 dB with the true static mask. A block that failed but came near (its worst
		// codeword's share of failed checks under GQTOR_DDIMP_GATE) is rebuilt from its decisions: the sent cells (the
		// clipped rows when the rung clips), through the channel estimate and back through the common phase and gain,
		// give each row as received without noise; the window before the suppressor minus that is background plus
		// static, where a crash stands against the background alone. A two-Gaussian fit of that residual gives each
		// sample's chance of being free of static (dd_w); decode() solves every row by weighted least squares on those
		// weights and decodes again. Receive side only. Measured, not adopted (2026-12-16): +2 to +19 points of blocks
		// in the burst test under every static, but whole links moved within noise (NVIS 10 dB -14 %, NVIS 25 +7 %)
		// for up to 23 % more CPU; most blocks it is tried on sit near the gate and are not rescued.
		if (!r.ok && dd_track && !dd_hard.empty() && dd_share < ddimp_gate() && int(dd_hard.size()) >= ncoded) {
			std::vector<uint8_t> grp(size_t(b), 0);
			std::vector<std::vector<cd>> g(size_t(np), std::vector<cd>(size_t(nc), cd(0, 0)));
			for (int pp : ppos) for (int k = 0; k < nc; k++) g[size_t(pp)][size_t(k)] = pilot(k);
			for (int s = 0; s < nsym; s++) {
				for (int i = 0; i < b; i++) { const int idx = s * b + i; grp[size_t(i)] = uint8_t((idx < ncoded ? dd_hard[size_t(idx)] : 0) ^ (wh ? pn(idx) : 0)); }
				g[size_t(dmap[size_t(s)].first)][size_t(dmap[size_t(s)].second)] = q.map(grp.data());
			}
			dfts_rows(g, np, ppos);
			std::vector<std::vector<cd>> zr = g;
			if (clip_level() > 0) {   // the rows as the transmitter clipped them, in band
				const std::vector<float> yt = synth(g, np, ppos);
				for (int p = 0; p < np; p++) for (int k = 0; k < nc; k++) { const auto &wk = wref()[size_t(k)]; cd acc = 0;
					for (int i = 0; i < kBody; i++) { const int idx = p * stride() + cp + i; acc += double(yt[size_t(idx)]) * std::conj(wk[size_t(idx)]); }
					zr[size_t(p)][size_t(k)] = acc * (2.0 / kBody); }
			}
			const std::vector<std::vector<cd>> &hh = hce.size() == size_t(np) ? hce : hgrid;   // CE when there is one
			const size_t nb = size_t(np) * size_t(kBody);
			std::vector<double> e(nb, 0.0);
			std::vector<cd> c(static_cast<size_t>(nc));
			for (int p = 0; p < np; p++) {
				const cd inv = std::abs(rowT[size_t(p)]) > 1e-9 ? 1.0 / rowT[size_t(p)] : cd(1, 0);
				for (int k = 0; k < nc; k++) {
					const cd h = hh.size() == size_t(np) ? hh[size_t(p)][size_t(k)] : havg[size_t(k)];
					c[size_t(k)] = h * zr[size_t(p)][size_t(k)] * inv;
				}
				for (int i = 0; i < kBody; i++) {
					const int idx = p * stride() + cp + i;
					if (size_t(idx) >= y.size()) break;
					double sv = 0; for (int k = 0; k < nc; k++) sv += (c[size_t(k)] * w[size_t(k)][size_t(idx)]).real();
					e[size_t(p) * kBody + size_t(i)] = double(ddraw[idx]) - sv;
				}
			}
			std::vector<double> t(nb); for (size_t i = 0; i < nb; i++) t[i] = e[i] * e[i];
			std::nth_element(t.begin(), t.begin() + long(nb / 2), t.end());
			double v0 = t[nb / 2] / 0.4549 + 1e-12, v1 = 30.0 * v0, qq = 0.05;
			bool imp = true;
			std::vector<double> rp(nb, 0.0);
			for (int em = 0; em < 12; em++) {
				double s0e = 0, s1e = 0, w1 = 0;
				const double c0 = 1.0 / std::sqrt(v0), c1 = 1.0 / std::sqrt(v1);
				for (size_t i = 0; i < nb; i++) {
					const double ee = e[i] * e[i];
					const double p1 = qq * c1 * std::exp(-0.5 * ee / v1), p0 = (1.0 - qq) * c0 * std::exp(-0.5 * ee / v0);
					const double ri = p1 / (p0 + p1 + 1e-300);
					rp[i] = ri; w1 += ri; s1e += ri * ee; s0e += (1.0 - ri) * ee;
				}
				qq = std::min(0.3, std::max(1e-5, w1 / double(nb)));
				v1 = std::max(s1e / std::max(w1, 1e-9), 1.0001 * v0);
				v0 = std::max(s0e / std::max(double(nb) - w1, 1e-9), 1e-12);
				if (v1 < 4.0 * v0) { imp = false; break; }
			}
			static const bool dbg = SIGNUM_KNOB("GQTOR_DDIMP_DBG") != nullptr;
			if (dbg) std::fprintf(stderr, "[ddimp] pass %d b%d share %.3f imp %d q %.4f v1/v0 %.1f\n", ddpass, q.b, dd_share, int(imp), qq, v1 / v0);
			if (imp && qq >= 2e-3) {
				o.dd_w.assign(y.size(), 1.0f);
				for (int p = 0; p < np; p++) for (int i = 0; i < kBody; i++) {
					const int idx = p * stride() + cp + i;
					if (size_t(idx) >= y.size()) break;
					o.dd_w[size_t(idx)] = float(1.0 - rp[size_t(p) * kBody + size_t(i)]);
				}
			}
		}
		return o;
	}
};

}  // namespace gqtor
