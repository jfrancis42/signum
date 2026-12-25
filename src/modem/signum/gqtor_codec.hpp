// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_codec.hpp: the rung-aware GQTor codec — the bridge between the negotiated mode-ID ladder
// (gqtor_modes.hpp, namespace signum::gqtor) and the validated PHY engine (gqtor_phy.hpp / ldpc*.hpp,
// namespace ::gqtor). Given an agreed mode-ID it builds the matching constellation + LDPC + carrier count
// and turns one info frame into a transmit waveform, or a received waveform back into the frame. This is the
// primitive the station's GQTor waveform mode will call once the real-time transition is wired; today it lets
// the ladder be exercised end-to-end from the registry (tests/gqtor_ladder_test.cpp).
//
// The LDPC per rung is a regular (dv,dc) code chosen to hit the registry's rate (the designed PEG codes in
// ldpc_designed.hpp are swapped in per rung as they are finalized). Codes are built once and cached by id.
// No OS calls (the core may run on a small controller).
#pragma once
#include "knobs.hpp"
#include <chrono>
#include <string>
#include <cstdlib>
#include <algorithm>
#include <mutex>
#include <cmath>
#include <cstdint>
#include <map>
#include <vector>

#include "gqtor_phy.hpp"        // ::gqtor::Phy, ::gqtor::Ldpc
#include "gqtor_mfsk.hpp"       // ::gqtor::Mfsk (the M-FSK floor rungs)
#include "ldpc.hpp"
#include "ldpc_designed.hpp"    // ::gqtor::construct_peg, ::gqtor::DegSpec
#include "gqtor_modes.hpp"      // signum::gqtor::ModeDef, mode()
#include <atomic>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <set>

namespace signum::gqtor {

// Validated designed (PEG) LDPC codes per rate: the wip-measured irregular distributions (rates 1/2, 2/3,
// 3/4, 5/6 from ldpc_designed_test.cpp: ~1.9/2.5/3.0/4.0 dB) plus the measured rate-1/6 floor spec
// (gqtor_floorcode_test: ~3 dB better than the regular code). A rung whose rate matches one of these uses the
// designed code; the rest fall back to a regular code until designed low-rate codes (1/4, 0.85) are added.
struct DesignedCode { int n, m; ::gqtor::DegSpec spec; };
inline bool designed_spec_for(double rate, DesignedCode &out)
{
	struct E { double r; int n, m; ::gqtor::DegSpec spec; };
	static const std::vector<E> tbl = {
		{1.0 / 6, 1080, 900, {{2, 650}, {3, 380}, {6, 50}}},   // floor, measured +3 dB vs regular
		// deep-weak rungs (2026-12-03 floor sweep, distId=1 degree dist {L2 .70, L3 .18, L6 .09, L20 .03}
		// scaled to n=1080). The sweep measured ~-19 dB (1/12) and ~-20 dB (1/24) at n=6144; at the real-time
		// n=1080 the frame matches the 1/6 floor rung's length and the floors are a touch shallower.
		{1.0 / 12, 1080, 990, {{2, 756}, {3, 194}, {6, 97}, {20, 33}}},  // deep-weak
		{1.0 / 24, 1080, 1035, {{2, 756}, {3, 194}, {6, 97}, {20, 33}}}, // floor
		// rate 1/4 (SL5: the floor of the data ladder, and every CALL and ANSWER), 2026-12-06. Until then a
		// regular (3,4) code. BPSK on white noise, n = 1080, min-sum 50 iterations: 10 % block errors at
		// -1.75 dB Es/N0 against -1.3 dB, 1 % at -1.4 against -0.85 (about 0.5 dB); no errors in 3000 blocks
		// from -1.0 dB up. Chosen over three other mixes ({2,3,8}, {2,3,10}, {2,3,8,24}) measured the same way.
		{1.0 / 4, 1080, 810, {{2, 540}, {3, 430}, {6, 60}, {20, 50}}},
		{1.0 / 2, 1008, 504, {{2, 252}, {3, 630}, {9, 126}}},  // ~1.90 dB
		{2.0 / 3, 1008, 336, {{2, 168}, {3, 672}, {10, 168}}}, // ~2.54 dB
		{3.0 / 4, 1008, 252, {{3, 840}, {10, 168}}},           // ~3.02 dB
		{5.0 / 6, 1008, 168, {{3, 1008}}},                     // ~3.95 dB (regular-3)
	};
	for (const auto &e : tbl)
		if (std::fabs(e.r - rate) < 0.01) { out = {e.n, e.m, e.spec}; return true; }
	return false;
}

// 2026-12-07 (S/N idea 6): the slow rates as a short PEG code whose coded bits are sent `rep` times (the
// same n = 1080). Measured on BPSK/AWGN against the designed codes above: 1/6 +0.8 dB, 1/12 +1.7, 1/24 +3.2
// (4000 blocks, 10 % block errors). GQTOR_LOWREP=1 (both ends) until measured in the burst receiver.
inline bool lowrep_on() { static const bool v = SIGNUM_KNOB("GQTOR_LOWREP") != nullptr; return v; }
inline bool lowrep_for(double rate, ::gqtor::Ldpc &c)
{
	if (std::fabs(rate - 1.0 / 6) < 0.005) { ::gqtor::construct_peg_rep(c, 540, 360, ::gqtor::DegSpec{{2, 270}, {3, 216}, {6, 27}, {20, 27}}, 2, 7); return true; }
	if (std::fabs(rate - 1.0 / 12) < 0.005) { ::gqtor::construct_peg_rep(c, 360, 270, ::gqtor::DegSpec{{2, 180}, {3, 143}, {6, 20}, {20, 17}}, 3, 7); return true; }
	if (std::fabs(rate - 1.0 / 24) < 0.005) { ::gqtor::construct_peg_rep(c, 180, 135, ::gqtor::DegSpec{{2, 100}, {3, 60}, {5, 10}, {12, 10}}, 6, 7); return true; }
	return false;
}

// the regular (dv,dc) whose rate (= 1 - dv/dc) is CLOSEST to the target, searching the usable range. This
// hits the registry rates exactly where a regular code can (1/6=5/6, 1/4=3/4, 1/2=3/6, 2/3=2/6, 3/4=3/12,
// 5/6=2/12) and nearest otherwise. (The designed PEG codes in ldpc_designed.hpp are swapped in per rung as
// finalized; a regular code at the extreme rates is functional but not optimal.)
inline void pick_dvdc(double rate, int &dv, int &dc)
{
	double best = 1e9; dv = 3; dc = 6;
	for (int v = 2; v <= 6; v++)
		for (int c = v + 1; c <= 24; c++) {
			const double e = std::fabs((1.0 - double(v) / double(c)) - rate);
			if (e < best - 1e-12) { best = e; dv = v; dc = c; }
		}
}

// Test only: GQTOR_PILOT=n forces a pilot every n data pulses on every rung.
// GQTOR_LONGCP (2026-12-17): the long cyclic prefix (Codec::kLongCP). 0 = never asked for or sent; 1 = the receiver
// asks for it while the delay spread it reads from the peer's pilots is long (P2Station::gqtor_note_delay); 2 = always
// asked for (testing). Any value but 0 also makes the receiver look for it (cfo_fix reads which prefix a burst has).
inline int long_cp_mode() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_LONGCP"); return e ? std::atoi(e) : 0; }(); return v; }
inline bool long_cp_on() { return long_cp_mode() != 0; }
// GQTOR_LONGCP_LEN: its length in samples at 9600/s (default 36: 3.75 ms against the normal 24, 2.5 ms; a row is then
// 132 samples instead of 120, 9 % longer).
inline int long_cp_len() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_LONGCP_LEN"); return e ? std::max(24, std::min(96, std::atoi(e))) : 36; }(); return v; }
inline int pilot_override(int p) { static const int o = [] { const char *e = SIGNUM_KNOB("GQTOR_PILOT"); return e ? std::atoi(e) : 0; }(); return o > 0 ? o : p; }

// GQTOR_LONGCW=1 (hiphy, 2026-12-13; both ends; off by default until measured): a rung that carried K LDPC codewords
// of ~1000 bits a block carries ONE codeword K times as long instead (same info bits, same block, same airtime). The
// block needed every one of its K codewords, and a longer code's waterfall is steeper: measured on BPSK/AWGN at 10 %
// errors (wip/snr-results/hiphy-2026-12-13.md). The degree mix is the short code's, scaled by K.
inline bool longcw_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_LONGCW"); return e && std::atoi(e) != 0; }(); return v; }
inline int kcw(const ModeDef &m) { return (longcw_on() && m.cws > 1 && !is_fsk(m)) ? 1 : m.cws; }

// GQTOR_PROTO=<mask> (codes, 2026-12-19; both ends; default 7 since 2026-12-20: block-level gains, link-neutral, less decoder CPU; =0 the old codes): the OFDM rungs whose rate
// has an entry below, and whose bit is in the mask, use a protograph code (::gqtor::construct_proto) instead of the PEG
// code built from a variable-degree spec. 1 = rate 1/4 (SL5, and every CALL and ANSWER), 2 = rate 1/2 (SL6-SL8),
// 4 = rate 0.85 (SL12, SL14); 7 = all of them. Every base matrix was found by our own search
// (wip/snr-results/codes-2026-12-19.md): protograph EXIT analysis (Liva and Chiani 2007) to screen a candidate, then
// the production decoder itself (normalised min-sum, 50 iterations) on the same noise for every candidate, so the
// search keeps what decodes best at this length with this decoder, not what has the best asymptotic threshold (the
// threshold-optimised bases, with a punctured high-degree column like AR4JA's, decoded worse here than today's codes
// under min-sum). Code alone, 90 % of blocks: rate 1/4 0.52 dB better (-5.10 against -4.58 dB Es/N0, the bound -6.16)
// in fewer iterations; rate 1/2 and 0.85 0.06-0.17 dB. With GQTOR_LONGCW the same base is lifted K times larger.
inline int proto_mask() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_PROTO"); return e ? std::atoi(e) : 7; }(); return v; }
struct ProtoCode { double rate; int bit, mb, nb, Z; uint64_t seed; std::vector<int> B; };
inline const ProtoCode *proto_for(double rate)
{
	static const std::vector<ProtoCode> tbl = {
		// rate 1/4 (SL5), 6 x 8 base, Z = 135: n = 1080, k = 270
		{1.0 / 4, 1, 6, 8, 135, 1, {3, 0, 0, 0, 1, 0, 0, 0,
		                         0, 0, 0, 1, 0, 0, 2, 1,
		                         3, 1, 0, 1, 0, 0, 0, 0,
		                         3, 0, 1, 1, 0, 0, 0, 0,
		                         2, 0, 0, 0, 0, 1, 1, 0,
		                         2, 0, 0, 1, 0, 0, 1, 2}},
		// rate 1/2 (SL6, SL7, SL8), 4 x 8 base, Z = 126: n = 1008, k = 504
		{1.0 / 2, 2, 4, 8, 126, 1, {3, 2, 1, 0, 0, 0, 1, 0,
		                            3, 1, 0, 0, 0, 1, 1, 1,
		                            2, 0, 0, 2, 1, 1, 0, 1,
		                            3, 0, 1, 1, 2, 1, 0, 0}},
		// rate 0.85 (SL12, SL14), 3 x 20 base, Z = 54: n = 1080, k = 918
		{0.85, 4, 3, 20, 54, 1, {1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 2, 1, 1, 1, 1, 1, 3, 1, 2, 1,
		                      1, 2, 2, 1, 2, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3,
		                      1, 1, 0, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2}},
	};
	for (const auto &e : tbl) if (std::fabs(e.rate - rate) < 0.005 && (proto_mask() & e.bit)) return &e;
	return nullptr;
}

class Codec {
public:
	// Building a rung's code (a PEG construction) takes ~0.1-0.2 s, and every Codec built its own on first use:
	// a link's first burst was searched over every agreed rung, and its decode took 1.5-1.9 s instead of
	// ~0.05 (the simulator, clean 40 dB, 2026-12-06; the peer's reply timer ran out meanwhile). The codes are
	// deterministic and decode/encode are const, so one process-wide set is shared, and the first Codec starts a
	// background thread that builds them all: SL5 (every CALL and ANSWER) and the short ACK first, then the data
	// ladder, the unused weak rungs last. No lock is held while a code is built (below), so the audio thread never
	// waits on this one: holding it stalled the audio loop 268 ms while a weak rung's code was built (suite 1c).
	Codec() { static std::once_flag f; std::call_once(f, [] { std::thread([] {
		for (const ModeDef *m : all_modes()) shared_code(*m);
	}).detach(); }); }
	// Every code a station may use: SL5 (every CALL and ANSWER) and the short ACK first, then the M-FSK call and
	// ack frames (fix 291: the background build above left them out, so the first use built them wherever it came
	// from), then the data ladder.
	static std::vector<const ModeDef *> all_modes()
	{
		std::vector<const ModeDef *> v;
		const auto &r = registry();
		for (const auto &m : r) if (m.id == 3) v.push_back(&m);
		v.push_back(&ack_mode());
		for (int id = 0; id < 256; id++) if (const ModeDef *f = fsk_short_mode(id)) v.push_back(f);
		for (const auto &m : r) if (m.id != 3) v.push_back(&m);
		return v;
	}
	// Fix 291 (bench 2026-12-15, "this period's work 70-80 ms" as a GQTor link came up, every wake-up on time):
	// build every code now, on `threads` threads, and return when all are built. A code not yet built when it is
	// first needed is built by the thread that needs it, and that was the audio loop: the Listen scanner's first
	// look (codes 29-31 and SL5: 260-530 ms), a CALL (SL8: 200 ms) and a link's first burst (the M-FSK ack frames,
	// 24-26: 35-40 ms, 70-80 on the bench's laptop), each a playback underrun (measured on snd-aloop, real-time
	// priority, no other load). The real-time program calls this before its audio starts.
	static void prebuild(int threads)
	{
		const std::vector<const ModeDef *> v = all_modes();
		std::atomic<size_t> next{0};
		auto work = [&] { for (size_t i; (i = next++) < v.size();) shared_code(*v[i]); };
		std::vector<std::thread> th;
		for (int k = 1; k < threads; k++) th.emplace_back(work);
		work();
		for (auto &t : th) t.join();
	}
	// info-bit capacity (k) of a mode-id's frame, 0 if unknown.
	int info_bits(int id) { const ModeDef *m = mode(id); return m ? code_for(*m).k * kcw(*m) : 0; }
	int cws_of(int id) { const ModeDef *m = mode(id); return m ? kcw(*m) : 1; }   // codewords a block really carries (GQTOR_LONGCW)
	int code_n(int id) { const ModeDef *m = mode(id); return m ? code_for(*m).n : 0; }   // coded bits of one codeword

	// one frame of k info bits (each 0/1 in a byte) -> transmit waveform; empty if id unknown.
	// pilotP: data rows between pilot rows; 0 = the rung's own spacing (ModeDef.pilot). A burst may use a denser
	// spacing on a fast-fading channel (kDenseP); both ends must decode with the spacing it was sent with.
	static constexpr int kDenseP = 2;
	// GQTOR_LONGCP (2026-12-17): a burst may also carry a longer cyclic prefix (kLongCP, or'd into pilotP: the block
	// "layout" a burst was sent with is its pilot spacing and its prefix), for a channel whose delay spread overruns the
	// 2.5 ms one (the simulator's NVIS: two paths 3 ms apart). The receiver asks for it (bit 6 of the advice byte, like
	// the dense pilots) when the delay profile it reads from the peer's pilots is that long; see long_cp_on().
	static constexpr int kLongCP = 0x100;
	static int spacing_part(int pilotP) { return pilotP & 0xff; }
	static bool is_long_cp(int pilotP) { return (pilotP & kLongCP) != 0; }
	static int cp_of(int pilotP) { return is_long_cp(pilotP) ? long_cp_len() : ::gqtor::Phy::kCP; }
	int spacing(int id, int pilotP) const { const ModeDef *m = mode(id); const int s = spacing_part(pilotP); return s > 0 ? s : (m ? pilot_override(m->pilot) : 6); }
	std::vector<float> encode(int id, const std::vector<uint8_t> &info, int pilotP = 0)
	{
		const ModeDef *m = mode(id);
		if (!m) return {};
		const ::gqtor::Ldpc &c = code_for(*m);
		if (is_fsk(*m)) return fsk_phy(*m).encode(c, info);
		phy_.nc = m->carriers; phy_.pilotP = spacing(id, pilotP); phy_.cp = cp_of(pilotP);
		phy_.clip_db = clip_db(*m); phy_.dfts = dfts_of(*m);
		return phy_.encode(c, ::gqtor::Phy::Qam(1 << m->bits, ::gqtor::Phy::Qam::nuc_set(m->bits, m->rate)), info, kcw(*m));
	}

	// Crest-factor reduction per rung (Phy::clip_rows), measured 2026-12-05 as the noise a 90 % decode tolerates
	// below the burst's PEAK (20 trials, 1 dB steps): BPSK/QPSK clipped 3.5 dB over the RMS gain 4-5 dB (SL5
	// 7 -> 2, SL7 12 -> 6 dB below peak), 16-QAM at 6 dB 3 dB (SL9 20 -> 17); 64-QAM (8 dB: 1-2 dB in single
	// bursts, nothing end to end) and 256-QAM are not clipped (clip_top_bits). The receiver decodes as ever;
	// its SNR measurement rebuilds the clipped block (Phy::decode). GQTOR_CLIP=<dB> sets every rung (both ends).
	// GQTOR_DFTS (on since 2026-12-25, 1; 2 = the tapered form, study only; 0 = plain OFDM): DFT-spread OFDM on the OFDM rungs of at most
	// GQTOR_DFTS_BITS bits a symbol (default 2: BPSK and QPSK, SL5-SL7b and the short ACK); see Phy::dfts_rows.
	static int dfts_of(const ModeDef &m)
	{
		return dfts_mode() > 0 && dfts_rung(m) ? dfts_mode() : 0;
	}
	static double clip_db(const ModeDef &m)
	{
		if (m.carriers >= 8 && m.bits >= 6 && cliphi_db() > 0 && clip_top_bits() > 0) return m.bits >= 8 ? cliphi_db() + 1.0 : cliphi_db();   // GQTOR_CLIPHI (256-QAM 1 dB higher)
		if (m.carriers < 8 || m.bits > clip_top_bits()) return 0.0;
		// GQTOR_CLIP16=<dB> (radio model, 2026-12-15; both ends): SL8 (16-QAM rate 1/2) clipped at dB instead of 6 (A/B; SL9 lost)
		static const double c16 = [] { const char *e = SIGNUM_KNOB("GQTOR_CLIP16"); return e ? std::atof(e) : 0.0; }();
		// GQTOR_CLIP_LO=<dB> (hiSL 2026-12-19; both ends): the BPSK/QPSK rungs SL5-SL7b clipped at dB instead of 3.5.
		// Single blocks at a fixed peak, 90 % points: at 4.5 dB SL6 0.6 dB lower, SL5/SL7/SL7b 0.15-0.2 dB lower.
		// The short ACK (BPSK, rate 1/6) is not a data rung and keeps 3.5: at its far lower operating S/N the clipping
		// noise is small against the channel's and the higher mean power wins (corpus replay 2026-12-20: ACKs clipped
		// at 4.5 lost blocks on every channel, 0 better / 12 worse bursts over two corpora).
		static const double clo = [] { const char *e = SIGNUM_KNOB("GQTOR_CLIP_LO"); return e ? std::atof(e) : 0.0; }();
		// GQTOR_XRUNGS: each X rung's own clip level (GQTOR_XCLIP="c1,c2,c3" dB for calibration runs; both ends)
		if (is_xrung(m.id)) {
			static double xc[3] = {5.0, 6.0, 6.0};
			static const bool init = [] { const char *e = SIGNUM_KNOB("GQTOR_XCLIP"); const char *p = e;
				for (int j = 0; j < 3 && p; j++) { xc[j] = std::atof(p); p = std::strchr(p, ','); if (p) p++; }
				return true; }();
			(void)init;
			return xc[m.id - kX1];
		}
		return m.bits <= 2 ? (clo > 0 && m.id != kAckId ? clo : 3.5) : m.bits <= 4 ? (c16 > 0 && m.rate <= 0.5 ? c16 : 6.0) : 8.0;
	}

	// A rung's block length in samples, without encoding one (Phy::block_len). Same value as encode(...).size().
	int block_len(int id, int pilotP = 0)
	{
		const ModeDef *m = mode(id);
		if (!m) return 0;
		if (is_fsk(*m)) return fsk_phy(*m).block_len(code_for(*m).n);
		::gqtor::Phy p = phy_; p.nc = m->carriers; p.pilotP = spacing(id, pilotP); p.cp = cp_of(pilotP); p.dfts = dfts_of(*m);
		return p.block_len(code_for(*m).n, m->bits, kcw(*m));
	}
	// The M-FSK PHY of a floor rung (gqtor_mfsk.hpp).
	static ::gqtor::Mfsk fsk_phy(const ModeDef &m)
	{
		::gqtor::Mfsk f; f.N = m.fsk_n; f.G = m.fsk_g; f.M = m.fsk_m; f.nsync = m.fsk_sync;
		static const double fmax = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_FMAX"); return e ? std::atof(e) : 160.0; }();
		f.fmax = fmax;
		return f;
	}


	struct Rx { bool ok = false; int iters = 0; std::vector<uint8_t> info; double snr_db = -99; double snr_rob = -99; double rho = -1; int gap = 0; double sel_db = -1;
	            std::vector<double> llr; int chase = -1;   // snr_db, rho, gap: see Phy::RxOut. llr/chase: memory ARQ (Phy::decode)
	            std::vector<float> tx; double esn = 0; std::vector<uint8_t> cw; };   // M-FSK, with the LLRs: tone energies, Es/N0, codeword (Mfsk::Out)

	// Decode an M-FSK block whose nominal start is `start` in y[0..ny): timing searched +-tsearch samples, frequency
	// +-fsrch Hz around fc (Mfsk::decode). foff/start (out): what was found.
	Rx decode_fsk(int id, const float *y, long ny, long start, long tsearch, double fc, double fsrch, double &foff, long &found,
	              const std::vector<const std::vector<double> *> *chase = nullptr, bool want_llr = false, double *sync = nullptr)
	{
		const ModeDef *m = mode(id);
		if (!m || !is_fsk(*m)) return {};
		const auto o = fsk_phy(*m).decode(code_for(*m), y, ny, start, tsearch, fc, fsrch, chase, want_llr);
		foff = o.foff; found = o.start; if (sync) *sync = o.sync;
		Rx r; r.ok = o.ok; r.iters = o.iters; r.info = o.info; r.snr_db = o.esn0_db; r.snr_rob = o.esn0_db; r.llr = o.llr; r.chase = o.chase; r.tx = o.tx; r.esn = o.esn; r.cw = o.cw;
		return r;
	}
	// Several copies of one M-FSK block decoded as one, from their tone energies (memory ARQ at the tone level,
	// ChaseMemory; Mfsk::decode_tones).
	Rx decode_fsk_tones(int id, const std::vector<std::pair<const std::vector<float> *, double>> &copies)
	{
		const ModeDef *m = mode(id);
		if (!m || !is_fsk(*m)) return {};
		const auto o = fsk_phy(*m).decode_tones(code_for(*m), copies);
		Rx r; r.ok = o.ok; r.iters = o.iters; r.info = o.info; r.cw = o.cw;
		return r;
	}

	// received waveform -> frame at the given rung.
	Rx decode(int id, std::vector<float> y, int pilotP = 0, const std::vector<const std::vector<double> *> *chase = nullptr, bool want_llr = false,
	          const float *gw = nullptr, const float *xr = nullptr)   // gw, xr: static weights and the unsuppressed samples (Phy::decode)
	{
		const ModeDef *m = mode(id);
		if (!m || is_fsk(*m)) return {};   // an M-FSK rung decodes with decode_fsk (it searches timing and frequency)
		const ::gqtor::Ldpc &c = code_for(*m);
		phy_.nc = m->carriers; phy_.pilotP = spacing(id, pilotP); phy_.cp = cp_of(pilotP);
		phy_.clip_db = clip_db(*m);   // the SNR measurement rebuilds the clipped block (Phy::decode)
		phy_.dfts = dfts_of(*m);
		std::vector<double> llr; int used = -1;
		const auto o = phy_.decode(c, ::gqtor::Phy::Qam(1 << m->bits, ::gqtor::Phy::Qam::nuc_set(m->bits, m->rate)), std::move(y), true, 0, kcw(*m), chase, want_llr ? &llr : nullptr, &used, gw, xr);
		if (::gqtor::LdpcStats::on()) ::gqtor::LdpcStats::get().add("codec.decode id " + std::to_string(id) + (o.ok ? " ok" : " fail"));
		return {o.ok, o.iters, o.info, o.snr_db, o.snr_rob, o.rho, o.gap, o.sel_db, std::move(llr), used, {}, 0.0, {}};
	}

	// Rungs with the same key send the same coded bits for the same frame (the same code and codeword count; only the
	// constellation differs: SL6, SL7 and SL8 are one code), so their soft bits add (GQTOR_CHASE2). 0: none.
	long code_key(int id)
	{
		const ModeDef *m = mode(id);
		if (!m || is_fsk(*m)) return 0;
		return long(reinterpret_cast<uintptr_t>(&code_for(*m)) & 0x0fffffffffffffull) * 8 + std::max(1, kcw(*m));
	}
	// The coded bits of a block in the order of its soft bits (Phy::encode's stream before whitening: coded bit i of
	// codeword m at Phy::slot(i, m, K)); GQTOR_CHASE2 turns a stored copy to another header with them.
	std::vector<uint8_t> coded_bits(int id, const std::vector<uint8_t> &info)
	{
		const ModeDef *m = mode(id);
		if (!m || is_fsk(*m)) return {};
		const ::gqtor::Ldpc &c = code_for(*m);
		const int K = std::max(1, kcw(*m));
		std::vector<uint8_t> cw(size_t(c.n) * size_t(K), 0);
		for (int j = 0; j < K; j++) {
			std::vector<uint8_t> part(info.begin() + long(std::min(info.size(), size_t(j) * size_t(c.k))),
			                          info.begin() + long(std::min(info.size(), size_t(j + 1) * size_t(c.k))));
			part.resize(size_t(c.k), 0);
			const auto c1 = c.encode(part);
			for (int i = 0; i < c.n; i++) cw[::gqtor::Phy::slot(i, j, K)] = c1[size_t(i)];
		}
		return cw;
	}

	// The block's pilot coherence without decoding it (Phy::pilot_rho; GQTOR_RHO_GATE). -1: an M-FSK rung or too short.
	double pilot_rho(int id, int pilotP, const float *y, size_t ny) const
	{
		const ModeDef *m = mode(id);
		if (!m || is_fsk(*m)) return -1;
		::gqtor::Phy p = phy_; p.nc = m->carriers; p.pilotP = spacing(id, pilotP); p.cp = cp_of(pilotP); p.dfts = dfts_of(*m);
		// kcw, not m->cws (longcw-cpu, 2026-12-22): with GQTOR_LONGCW the code is already K times as long, and K x K
		// times the bits made the block look longer than the window, so the gate read -1 and let every candidate rung
		// through to a full decode (the sender tried 7-12x as many data rungs on the peer's ACKs; +2.4x LDPC bits).
		return p.pilot_rho(shared_code(*m).n, m->bits, kcw(*m), y, ny);
	}

	const ModeDef *mode_of(int id) const { return mode(id); }
	const ::gqtor::Ldpc &code_of(int id) { const ModeDef *m = mode(id); return code_for(*m); }   // (test harnesses)

private:
	::gqtor::Phy phy_;
	const ::gqtor::Ldpc &code_for(const ModeDef &m) { return shared_code(m); }

	// The process-wide code for a rung (by id: its rate decides the code). std::map never moves a node, so a
	// reference handed out stays valid while others are added. The lock covers only lookup and insertion: a code
	// is built unlocked, and if two threads build the same one the first to insert wins (the codes are identical).
	static const ::gqtor::Ldpc &shared_code(const ModeDef &m, int nblock = 1080)
	{
		// Never destroyed: the builder thread may still be running when a short program exits
		static std::mutex *mu = new std::mutex;
		static std::map<int, ::gqtor::Ldpc> *codes = new std::map<int, ::gqtor::Ldpc>;
		// GQTOR_CODE_WAIT (longcw-cpu, 2026-12-22; default on, =0 the old way): a thread that needs a code another thread
		// is building waits for it instead of building a second copy. Without prebuild (the simulator's stations, every
		// test program), the background builder and the first user built the same code at once, each long code twice:
		// a GQTOR_LONGCW station spent ~10 s of CPU on codes instead of ~5 (a 13 s link: 34.7 s CPU against 15.0 with
		// LONGCW off). It waits only for the code it needs, which it would otherwise build itself for as long.
		static std::set<int> *building = new std::set<int>;
		static std::condition_variable *built = new std::condition_variable;
		static const bool wait_on = [] { const char *e = SIGNUM_KNOB("GQTOR_CODE_WAIT"); return !e || std::atoi(e) != 0; }();
		{
			std::unique_lock<std::mutex> lk(*mu);
			auto it = codes->find(m.id);
			if (it != codes->end()) return it->second;
			if (wait_on) {
				if (building->count(m.id)) {
					built->wait(lk, [&] { return codes->count(m.id) != 0; });
					return codes->find(m.id)->second;
				}
				building->insert(m.id);
			}
		}
		::gqtor::Ldpc c;
		DesignedCode dz;
		const auto tb0 = std::chrono::steady_clock::now();
		if (m.code == 't') {                    // M-FSK: rate 1/3, n = 540 (S/N idea 6's short code, unrepeated)
			::gqtor::construct_peg(c, 540, 360, ::gqtor::DegSpec{{2, 270}, {3, 216}, {6, 27}, {20, 27}}, 7);
		} else if (m.code == 'h') {             // M-FSK MF2-MF4: rate 1/2, n = 1008 (the code the single-block sweep measured)
			::gqtor::construct_peg(c, 1008, 504, ::gqtor::DegSpec{{2, 252}, {3, 630}, {9, 126}}, 7);
		} else if (m.code == 'f') {             // M-FSK MF1: rate 1/4, n = 720, k = 180 (the deepest rung's sweep, idea-5.md)
			::gqtor::construct_peg(c, 720, 540, ::gqtor::DegSpec{{2, 360}, {3, 287}, {6, 39}, {20, 34}}, 7);
		} else if (m.code == 'B') {             // M-FSK ack frame: rate 1/5, n = 320, k = 64 (the compact header + CRC)
			::gqtor::construct_peg(c, 320, 256, ::gqtor::DegSpec{{2, 160}, {3, 128}, {6, 16}, {20, 16}}, 7);
		} else if (m.code == 'C') {             // M-FSK MF1's ack frame: rate 1/7, n = 448, k = 64
			::gqtor::construct_peg(c, 448, 384, ::gqtor::DegSpec{{2, 224}, {3, 180}, {6, 22}, {20, 22}}, 7);
		} else if (m.code == 'S') {             // M-FSK short frame: rate 1/4, n = 512, k = 128 (SL5's degree mix)
			::gqtor::construct_peg(c, 512, 384, ::gqtor::DegSpec{{2, 256}, {3, 204}, {6, 28}, {20, 24}}, 7);
		} else if (m.id == kAckId) {       // the short ACK frame (2026-12-07): a rate-1/3 n = 288 code sent twice (k = 96, n = 576), 0.8 dB better
			::gqtor::construct_peg_rep(c, 288, 192, ::gqtor::DegSpec{{2, 140}, {3, 120}, {6, 14}, {20, 14}}, 2, 7);
		} else if (m.id == kAckId) {            // the old short ACK: the rate-1/6 design scaled to n = 576 (k = 96)
			::gqtor::construct_peg(c, 576, 480, ::gqtor::DegSpec{{2, 347}, {3, 203}, {6, 26}}, 7);
		} else if (proto_for(m.rate)) {   // GQTOR_PROTO: the protograph code (K times larger with GQTOR_LONGCW)
			const ProtoCode &p = *proto_for(m.rate);
			::gqtor::construct_proto(c, p.B, p.mb, p.nb, p.Z * (kcw(m) != m.cws ? m.cws : 1), p.seed);
		} else if (kcw(m) != m.cws && m.cws > 1) {   // GQTOR_LONGCW: one codeword K times the short one
			const int K = m.cws;
			if (designed_spec_for(m.rate, dz)) {
				::gqtor::DegSpec sp; for (auto &e : dz.spec) sp.push_back({e.first, e.second * K});
				::gqtor::construct_peg(c, dz.n * K, dz.m * K, sp, 7);
			} else {                                // rate 0.85 (no designed spec): n = 1080 K, the {2,3,6} mix
				const int n = 1080 * K, mm = int(std::lround(n * (1.0 - m.rate)));
				const int d2 = mm - 1, d6 = n / 16, d3 = n - d2 - d6;
				::gqtor::construct_peg(c, n, mm, ::gqtor::DegSpec{{2, d2}, {3, d3}, {6, d6}}, 7);
			}
		} else if (lowrep_on() && lowrep_for(m.rate, c)) {   // GQTOR_LOWREP=1: a short code repeated (S/N idea 6)
		} else if (designed_spec_for(m.rate, dz)) {    // use the validated designed code for this rate
			::gqtor::construct_peg(c, dz.n, dz.m, dz.spec, 7);
		} else {                                // fall back to a regular code (rates with no designed spec yet)
			int dv, dc;
			pick_dvdc(m.rate, dv, dc);
			int n = (nblock / dc) * dc;         // construct_regular wants n a multiple of dc
			if (n < dc * 8) n = dc * 8;
			c.construct_regular(n, dv, dc, 1);
		}
		if (kcw(m) != m.cws && m.cws > 1) c.split = m.cws;   // GQTOR_LONGCW: the K short codewords it replaces (GQTOR_LCW_SPLIT)
		if (::gqtor::LdpcStats::on())
			::gqtor::LdpcStats::get().add("build ms id " + std::to_string(m.id) + " n " + std::to_string(c.n),
			                              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tb0).count());
		std::lock_guard<std::mutex> lk(*mu);
		const ::gqtor::Ldpc &r = codes->emplace(m.id, std::move(c)).first->second;   // already there: the other thread's copy
		if (wait_on) { building->erase(m.id); built->notify_all(); }
		return r;
	}
};

}  // namespace signum::gqtor
