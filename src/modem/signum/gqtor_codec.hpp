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
#include <cstdlib>
#include <algorithm>
#include <mutex>
#include <cmath>
#include <cstdint>
#include <map>
#include <vector>

#include "gqtor_phy.hpp"        // ::gqtor::Phy, ::gqtor::Ldpc
#include "ldpc.hpp"
#include "ldpc_designed.hpp"    // ::gqtor::construct_peg, ::gqtor::DegSpec
#include "gqtor_modes.hpp"      // signum::gqtor::ModeDef, mode()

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
		{1.0 / 2, 1008, 504, {{2, 252}, {3, 630}, {9, 126}}},  // ~1.90 dB
		{2.0 / 3, 1008, 336, {{2, 168}, {3, 672}, {10, 168}}}, // ~2.54 dB
		{3.0 / 4, 1008, 252, {{3, 840}, {10, 168}}},           // ~3.02 dB
		{5.0 / 6, 1008, 168, {{3, 1008}}},                     // ~3.95 dB (regular-3)
	};
	for (const auto &e : tbl)
		if (std::fabs(e.r - rate) < 0.01) { out = {e.n, e.m, e.spec}; return true; }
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
inline int pilot_override(int p) { static const int o = [] { const char *e = std::getenv("GQTOR_PILOT"); return e ? std::atoi(e) : 0; }(); return o > 0 ? o : p; }

class Codec {
public:
	// info-bit capacity (k) of a mode-id's frame, 0 if unknown.
	int info_bits(int id) { const ModeDef *m = mode(id); return m ? code_for(*m).k * m->cws : 0; }

	// one frame of k info bits (each 0/1 in a byte) -> transmit waveform; empty if id unknown.
	// pilotP: data rows between pilot rows; 0 = the rung's own spacing (ModeDef.pilot). A burst may use a denser
	// spacing on a fast-fading channel (kDenseP); both ends must decode with the spacing it was sent with.
	static constexpr int kDenseP = 2;
	int spacing(int id, int pilotP) const { const ModeDef *m = mode(id); return pilotP > 0 ? pilotP : (m ? pilot_override(m->pilot) : 6); }
	std::vector<float> encode(int id, const std::vector<uint8_t> &info, int pilotP = 0)
	{
		const ModeDef *m = mode(id);
		if (!m) return {};
		const ::gqtor::Ldpc &c = code_for(*m);
		phy_.nc = m->carriers; phy_.pilotP = spacing(id, pilotP);
		phy_.clip_db = clip_db(*m);
		return phy_.encode(c, ::gqtor::Phy::Qam(1 << m->bits), info, m->cws);
	}

	// Crest-factor reduction per rung (Phy::clip_rows), measured 2026-12-05 as the noise a 90 % decode tolerates
	// below the burst's PEAK (20 trials, 1 dB steps): BPSK/QPSK clipped 3.5 dB over the RMS gain 4-5 dB (SL5
	// 7 -> 2, SL7 12 -> 6 dB below peak), 16-QAM at 6 dB 3 dB (SL9 20 -> 17); 64-QAM (8 dB: 1-2 dB in single
	// bursts, nothing end to end) and 256-QAM are not clipped (clip_top_bits). The receiver decodes as ever;
	// its SNR measurement rebuilds the clipped block (Phy::decode). GQTOR_CLIP=<dB> sets every rung (both ends).
	static double clip_db(const ModeDef &m)
	{
		if (m.carriers < 8 || m.bits > clip_top_bits()) return 0.0;
		return m.bits <= 2 ? 3.5 : m.bits <= 4 ? 6.0 : 8.0;
	}

	struct Rx { bool ok = false; int iters = 0; std::vector<uint8_t> info; double snr_db = -99; double snr_rob = -99; double rho = -1; int gap = 0; double sel_db = -1; };   // snr_db, rho, gap: see Phy::RxOut

	// received waveform -> frame at the given rung.
	Rx decode(int id, std::vector<float> y, int pilotP = 0)
	{
		const ModeDef *m = mode(id);
		if (!m) return {};
		const ::gqtor::Ldpc &c = code_for(*m);
		phy_.nc = m->carriers; phy_.pilotP = spacing(id, pilotP);
		phy_.clip_db = clip_db(*m);   // the SNR measurement rebuilds the clipped block (Phy::decode)
		const auto o = phy_.decode(c, ::gqtor::Phy::Qam(1 << m->bits), std::move(y), true, 0, m->cws);
		return {o.ok, o.iters, o.info, o.snr_db, o.snr_rob, o.rho, o.gap, o.sel_db};
	}

	const ModeDef *mode_of(int id) const { return mode(id); }

private:
	::gqtor::Phy phy_;
	std::map<int, ::gqtor::Ldpc> code_;        // per-id LDPC (depends on the rung's rate)

	const ::gqtor::Ldpc &code_for(const ModeDef &m, int nblock = 1080)
	{
		auto it = code_.find(m.id);
		if (it != code_.end()) return it->second;
		::gqtor::Ldpc c;
		DesignedCode dz;
		if (designed_spec_for(m.rate, dz)) {    // use the validated designed code for this rate
			::gqtor::construct_peg(c, dz.n, dz.m, dz.spec, 7);
		} else {                                // fall back to a regular code (rates with no designed spec yet)
			int dv, dc;
			pick_dvdc(m.rate, dv, dc);
			int n = (nblock / dc) * dc;         // construct_regular wants n a multiple of dc
			if (n < dc * 8) n = dc * 8;
			c.construct_regular(n, dv, dc, 1);
		}
		return code_.emplace(m.id, std::move(c)).first->second;
	}
};

}  // namespace signum::gqtor
