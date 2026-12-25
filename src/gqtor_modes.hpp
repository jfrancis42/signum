// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_modes.hpp: the GQTor mode-ID registry and the capability agreement. GQTor (docs/md/gqtor.md) is a
// Signum↔Signum-only mode negotiated via the peer capability record's `g` tag (peer_caps.hpp): each station
// advertises the set of mode-IDs it supports, and both ends take the INTERSECTION (highest-common-denominator)
// as the shared ladder. The GUI/console then label the agreed set SL1…SL<N> ordered by throughput.
//
// HARD RULE — APPEND-ONLY: a mode-ID's meaning is fixed forever; NEW modes get NEW ids appended; ids are
// NEVER reused or redefined. This is how a new Signum and an old one interoperate on the subset they share
// (exactly the compression-dictionary rule). The on-air waveform parameters per id live here too (for the
// PHY, when it is wired); negotiation itself uses only the id list. No OS calls (runs on a small controller).
#pragma once
#include "knobs.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace signum::gqtor {

// ALPHA note: these ids/params are provisional while GQTor is alpha and may change BEFORE first release;
// once shipped, the append-only rule is absolute. Ordered by throughput (the SL ladder ordering).
struct ModeDef {
	int id;            // stable, append-only
	int carriers;      // tone count
	int baud;          // symbol rate per carrier
	int bits;          // bits/symbol (constellation order: 1 BPSK, 2 QPSK, 4 16-QAM, 6 64-QAM)
	double rate;       // LDPC code rate
	const char *profile;   // "general" / "fast" (an M-FSK floor rung: its own profile)
	const char *name;      // human label
	int cws = 1;           // LDPC codewords per block, sharing one pilot grid (Phy::encode's K)
	int pilot = 6;         // a pilot symbol after every `pilot` data symbols (fewer = tracks faster fading)
	// M-FSK floor rungs (gqtor_mfsk.hpp, S/N idea 5, 2026-12-07): fsk_n > 0 = one tone at a time, detection window
	// fsk_n samples (tone spacing 9600 / fsk_n Hz), guard fsk_g, fsk_m tones; `code` picks the LDPC (Codec). OFDM: 0.
	int fsk_n = 0, fsk_g = 0, fsk_m = 0, fsk_sync = 16;
	char code = 0;
};
inline bool is_fsk(const ModeDef &m) { return m.fsk_n > 0; }

// GQTOR_MFSK=1 (both ends; off by default until measured): the M-FSK floor rungs MF1-MF5 take the place of the
// OFDM SL1-SL4 at the bottom of the ladder, are advertised and usable by the ARQ, and the direct call
// goes at the floor (compact CALL/ANSWER). Without it every rung, frame and call is as before.
// The M-FSK floor is part of GQTor: on whenever GQTor is (owner, 2026-12-08). GQTOR_MFSK=0: off, a test hook only
// (both ends must agree: the rung ids and the advice tables depend on it).
inline bool mfsk_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK"); return !e || std::atoi(e) != 0; }(); return v; }

// The M-FSK floor rungs, slowest first; profile "floor". Chosen by the single-block sweeps of
// 2026-12-07 (wip/snr-results/idea-5.md); the 90 % points are noise in dB against the transmit peak, white noise,
// 100 blocks a point, each block found by Mfsk::acquire (no preamble). 16 tones a symbol, guard = window / 4.
constexpr int kMfRungs = 5, kMfFirstId = 17;
inline std::vector<ModeDef> mfsk_rungs()
{
	// Block info rates (info bits / block time): MF1 7 bit/s -18.4 dB (rate 1/4 n720, N1024: 9.4 Hz tones, the
	// deepest: JS8-Normal depth, 2026-12-07 owner decision), MF2 18 bit/s -14.6 (rate 1/3 n540), MF3 56 bit/s
	// -10.7, MF4 113 bit/s -7.6, MF5 226 bit/s -3.3 (rate 1/2 n1008). OFDM SL5 (315 bit/s) decodes 90 % at about
	// +1 dB on the same scale through the receiver (-1.9 at perfect timing with its peaks clipped 3.5 dB).
	ModeDef z{17, 1, 7, 4, 1.0 / 4, "floor", "MF1 M-FSK 7 bit/s"};    z.fsk_n = 1024; z.fsk_g = 256; z.fsk_m = 16; z.code = 'f';
	ModeDef a{18, 1, 15, 4, 1.0 / 3, "floor", "MF2 M-FSK 18 bit/s"};  a.fsk_n = 512; a.fsk_g = 128; a.fsk_m = 16; a.code = 't';
	ModeDef b{19, 1, 30, 4, 1.0 / 2, "floor", "MF3 M-FSK 56 bit/s"};  b.fsk_n = 256; b.fsk_g = 64;  b.fsk_m = 16; b.code = 'h';
	ModeDef c{20, 1, 60, 4, 1.0 / 2, "floor", "MF4 M-FSK 113 bit/s"}; c.fsk_n = 128; c.fsk_g = 32;  c.fsk_m = 16; c.code = 'h';
	ModeDef d{21, 1, 120, 4, 1.0 / 2, "floor", "MF5 M-FSK 226 bit/s"}; d.fsk_n = 64; d.fsk_g = 16;  d.fsk_m = 16; d.code = 'h';
	return {z, a, b, c, d};
}
// MF number (1-5) of a floor rung id, 0 for anything else
// GQTOR_STATIC_HOLD=<dB> (default 4, 2026-12-12): neither end goes into the M-FSK floor on a lost burst while the
// peer's last decoded burst (within 30 s) measured at least this SNR: the loss was a static crash or a collision,
// not a weak channel, and at the floor every reply wait grows to ~24 s. GQTOR_STATIC_HOLD=off: the old behaviour.
inline double static_hold_db()
{
	const char *e = SIGNUM_KNOB("GQTOR_STATIC_HOLD");
	if (!e) return 4.0;
	if (std::strcmp(e, "off") == 0) return -1e9;
	return std::atof(e);
}
inline int mf_number(int id) { return mfsk_on() && id >= kMfFirstId && id < kMfFirstId + kMfRungs ? id - kMfFirstId + 1 : 0; }
// Two more frames per M-FSK rung, on the rung's own tones, never on the ladder (implied by their rung):
//  - its ACK (id = rung + 5): 64 info bits (the compact header and CRC, no data), rate 1/5 n320 (MF1: 1/7 n448),
//    8 sync symbols; about 60 % of the old 128-bit short frame's time and as deep (idea-5.md, "the ack frame")
//  - its CALL frame (id = rung + 10): 128 info bits, rate 1/4 n512, 8 sync: the compact CALL/ANSWER
constexpr int kFskAckOff = 5, kFskCallOff = 10;
inline bool is_fsk_ack(int id) { return mfsk_on() && id >= kMfFirstId + kFskAckOff && id < kMfFirstId + kFskAckOff + kMfRungs; }
inline bool is_fsk_call(int id) { return mfsk_on() && id >= kMfFirstId + kFskCallOff && id < kMfFirstId + kFskCallOff + kMfRungs; }
inline bool is_fsk_short(int id) { return is_fsk_ack(id) || is_fsk_call(id); }   // either: not a rung
// the rung an M-FSK ack or call frame belongs to (the id itself for anything else)
inline int fsk_rung_of(int id) { return is_fsk_ack(id) ? id - kFskAckOff : is_fsk_call(id) ? id - kFskCallOff : id; }
inline const ModeDef *fsk_short_mode(int id)
{
	if (!mfsk_on()) return nullptr;
	static const std::vector<ModeDef> v = [] {
		std::vector<ModeDef> o;
		// MF1's ack is rate 1/7 (n448): rate 1/5 left it 0.1 dB short of MF1's data (-18.3 against -18.4)
		for (ModeDef m : mfsk_rungs()) { m.code = m.id == kMfFirstId ? 'C' : 'B'; m.id += kFskAckOff; m.fsk_sync = 8; m.name = "MF ack"; m.profile = "general"; o.push_back(m); }
		for (ModeDef m : mfsk_rungs()) { m.id += kFskCallOff; m.code = 'S'; m.fsk_sync = 8; m.name = "MF call"; m.profile = "general"; o.push_back(m); }
		return o;
	}();
	for (const auto &m : v) if (m.id == id) return &m;
	return nullptr;
}

// GQMin N (2026-12-07 owner decision): the slowest M-FSK rung this station advertises, MF N (1-5; 6 = none, the
// ladder starts at SL5). Default MF3 (56 bit/s): an NMS-style station should not sit on a level that takes half an
// hour for an email; MF1/MF2 are enabled by hand for emergency traffic. Both ends' ranges intersect (agree).
constexpr int kGqMinDefault = 3, kGqMinNone = 6;

// GQTOR_XRUNGS=<mask> (fable3, 2026-12-23; both ends; 0 = off, the default): rungs in the holes of the ladder, each
// from a code the ladder already has. The advice table is a staircase (need, dB below the transmit peak): SL7 6.0,
// SL8 13.0, SL9 17.5, SL10 23.5, so a channel in the upper part of a hole runs 2-3.5 dB below what it could carry.
//   1 = X1 (id 32): rectangular 8-QAM (4 levels on I, 2 on Q: Phy::Qam with 3 bits) rate 1/2, between SL7 and SL8,
//       1.5 bit a symbol with the rate-1/2 code's redundancy (SL7b, QPSK 3/4, is for steady channels only)
//   2 = X2 (id 33): 16-QAM rate 2/3 (SL10's code), between SL8 and SL9
//   4 = X3 (id 34): 16-QAM rate 0.85 (SL12's code), between SL9 and SL10
// An X rung shares the SL number of the rung below it (as SL7b does), so no rung is renumbered. Ids 32-34 are theirs
// for good (append-only). A compact CALL's ladder mask has no bit for them: a peer that offers the rung below is
// taken to have them too when this switch is set (alpha, test only: BOTH ends must set the same mask).
constexpr int kX1 = 32, kX2 = 33, kX3 = 34;
inline int xrungs_mask() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_XRUNGS"); return e ? std::atoi(e) : 0; }(); return v; }
inline bool is_xrung(int id) { return id >= kX1 && id <= kX3; }
inline int xrung_base(int id) { return id == kX1 ? 5 : id == kX2 ? 6 : id == kX3 ? 7 : 0; }   // the rung below it (SL7, SL8, SL9)

// The registry (append-only). Matches the ladder in wip docs' gqtor-phy-design §2.
inline const std::vector<ModeDef> &registry()
{
	// Vector order IS the SL ordering (SL1 = slowest/deepest = index 0), so throughput-ascending. ids are the
	// stable append-only keys and need not be in order: ids 11/12 are the newest rungs but, being the deepest,
	// sit at the front. Floors from the 2026-12-03 BPSK/2-carrier/50-baud sweep; rate alone saturates ~-20 dB.
	static const std::vector<ModeDef> r = [] {
	std::vector<ModeDef> v;
	// ids 1, 2, 11 and 12 were the OFDM SL1-SL4 floor rungs (BPSK, 2-4 carriers), never advertised by default and
	// retired 2026-12-10 now that the M-FSK rungs MF1-MF5 are the floor: those ids must never be reused.
	if (mfsk_on()) v = mfsk_rungs();
	const std::vector<ModeDef> ofdm = {
		// SL5-SL10 use the whole band (22 carriers) since 2026-12-05. Measured through the burst decoder (30 blocks
		// a point, white noise and residential fading): with only 8-18 carriers a fade took out much of a block —
		// the old 8-carrier SL5 was LESS reliable under fading than the faster SL6 — and the narrow rungs left band
		// unused. 22-carrier BPSK 1/4 holds where the old SL5 did in noise (-6 dB) and 2 dB lower under fading,
		// a third faster; QPSK 1/2 is 2-4 dB more robust than the old SL7 at its speed; 16-QAM 1/2 is 21% faster
		// than the old SL8 at the same threshold. (QPSK 2/3 lost to 16-QAM 1/2 under fading and was left out.)
		// SL5/SL6 carry two codewords a block: one 1080-bit codeword at rate 1/4 left 270 bits, of which the 80-bit
		// frame header and CRC took 30%.
		{3, 22, 100, 1, 1.0 / 4, "general", "SL5", 2},
		{4, 22, 100, 1, 1.0 / 2, "general", "SL6", 2},
		{5, 22, 100, 2, 1.0 / 2, "general", "SL7", 2},
		{kX1, 22, 100, 3, 1.0 / 2, "general", "SL7c 8-QAM 1/2", 2},      // GQTOR_XRUNGS bit 0 (taken out below when off)
		{15, 22, 100, 2, 3.0 / 4, "general", "SL7b QPSK 3/4", 2},
		{6, 22, 100, 4, 1.0 / 2, "general", "SL8 ~P3", 2},
		{kX2, 22, 100, 4, 2.0 / 3, "fast", "SL8b 16-QAM 2/3", 2},        // bit 1
		{7, 22, 100, 4, 3.0 / 4, "fast", "SL9 ~P4", 2},
		{kX3, 22, 100, 4, 0.85, "fast", "SL9b 16-QAM 0.85", 2},          // bit 2
		{8, 22, 100, 6, 2.0 / 3, "fast", "SL10", 3},
		{9, 20, 100, 6, 0.83, "fast", "SL11", 3},
		{10, 22, 100, 6, 0.85, "fast", "SL12", 4},
		// The last field: LDPC codewords per block, sharing one pilot grid (Phy::slot interleaves them). Shared
		// pilots and less padding: SL10 +15%, SL12 +20%, SL13/SL14 +29% airtime efficiency, same threshold
		// (2026-12-05); the slow rungs gain under 5% and keep one codeword (shorter blocks).
		// 256-QAM on top (2026-12-05). Through atmos residential fading (2 paths 1 ms, 0.5 Hz) with the
		// half-prefix timing advance: SL13 97% of blocks at 18 dB, SL14 90% at 22 dB, both ~100% above.
		{13, 22, 100, 8, 3.0 / 4, "fast", "SL13 256-QAM", 4},
		{14, 22, 100, 8, 0.85, "fast", "SL14 256-QAM top", 4},
	};
	for (const auto &m : ofdm) if (!is_xrung(m.id) || (xrungs_mask() & (1 << (m.id - kX1)))) v.push_back(m);
	return v;
	}();
	return r;
}

// The mode-ids this build advertises/negotiates, ascending.
//
// The ladder: MF1-MF5 (the M-FSK floor, from GQMin up) then SL5-SL14 (GQTOR_MFSK=0, a test hook: SL5-SL14 only).
//
// max_sl (GQMax): the fastest SL this station will run, 0 = no cap. Applied HERE, to what we advertise, so
// the negotiated intersection (agree) holds it at BOTH ends with no new on-air signalling: the peer never
// sees, and so never climbs to, a rung above our cap.
// Rungs used only while the channel is steady (no fast fading, no multipath notches in the band): SL7b, QPSK
// 3/4, holds ~1.5 dB below 16-QAM 1/2 on a steady channel but has too little redundancy to ride over faded
// carriers: through the simulator it gained ~10 % on clean 10-14 dB (PEP) and lost 5-20 % under rural,
// residential and flutter fading when it was always on (2026-12-06).
inline bool steady_only(int id) { return id == 15; }

// The short ACK frame (2026-12-06): not a speed level. A burst that carries no data (an ack, a keepalive) went
// out as a full data frame at the sender's rung — at SL5 1.46 s plus the chirp for a 10-byte header, a quarter
// of every cycle on the robust rungs. This is BPSK on all 22 carriers, rate 1/6, one 576-bit codeword (96 info
// bits: the header plus 2 spare bytes), ~0.4 s plus the chirp, and a little more robust than SL5. Advertised
// in the supported-id list so both ends know the other decodes it; set_agreed() takes it back out of the ladder.
constexpr int kAckId = 16;
// kBurstRemCap (2026-12-12): not a rung but a capability, advertised in the ladder like the short ACK. Id 12 is the
// retired SL1 rung's, which no default build ever advertised, so its bit in the compact CALL's ladder mask is free.
// Both ends having it: an OFDM data frame's byte 0 carries, in bits 6-4, how many blocks of the burst follow it
// (bits 3-0: the sequence number, only logged), and a receiver that decoded a block holds its reply until the
// burst's end. Under fading and static the burst-end test fired inside the peer's burst (a fade or a crash left its
// last 0.1 s quiet): the reply keyed into the rest of the burst, the peer never heard it and waited out its reply
// timer (simulator, 48 links NVIS + noisy urban: 233 of 312 collisions came right after the replier had decoded
// blocks of that burst). GQTOR_BURST_REM=0: neither advertised nor used.
constexpr int kBurstRemCap = 12;
// kDftsCap (2026-12-24): DFT-spread OFDM (GQTOR_DFTS, Phy::dfts_rows) on the OFDM rungs of at most dfts_bits() bits a
// symbol (SL5-SL7b and the short ACK). A different waveform on the same rung ids, so it is advertised like
// kBurstRemCap, on id 11 (the retired SL3 rung's, never advertised by a default build either: its bit in the compact
// CALL's mask is free). agree() drops those rungs when only one end has it: a mismatched pair links on the M-FSK
// floor and SL8 up, and never sends each other blocks the other cannot read.
constexpr int kDftsCap = 11;
inline int dfts_mode() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_DFTS"); return e ? std::atoi(e) : 1; }(); return v; }   // on since 2026-12-25
inline int dfts_bits() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_DFTS_BITS"); return e ? std::atoi(e) : 2; }(); return v; }
inline bool burst_rem_on() { static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_BURST_REM"); return !e || std::atoi(e) != 0; }(); return on; }
// GQTOR_REM_WIDE (2026-12-19): the count in bits 6-4 saturated at 7, so on an 11-block burst a receiver that decoded
// only its first blocks ended its hold 3-4 blocks early and the ack keyed over the burst's tail (simulator, noisy
// urban: 41 of 176 data bursts had 11 or 17 blocks). With it on, a count of 7 or more puts 7 in bits 6-4 and the
// count above 7 in bits 3-0 (the sequence number there is only logged): up to 22, which is then "22 or more". A peer
// without it reads 7 as before ("7 or more"); a peer with it reading an old sender's 7 takes the sequence number
// for the excess and holds too long, at most to the longest burst (alpha: both ends upgrade together). On by default
// (with GQTOR_REM_SL5): simulator, 16 paired seeds a channel, collisions on static 51 -> 18; GQTOR_REM_WIDE=0: capped at 7.
inline bool burst_rem_wide() { static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_REM_WIDE"); return !e || std::atoi(e) != 0; }(); return on; }
inline int burst_rem_sat() { return burst_rem_wide() ? 22 : 7; }   // the count that means "this many or more"
inline uint8_t burst_rem_put(int seq, int rem)   // byte 0 of a data block: the count of the blocks after it, and seq
{
	if (rem < 7 || !burst_rem_wide()) return uint8_t((seq & 0x0f) | (std::min(7, rem) << 4));
	return uint8_t(0x70 | std::min(15, rem - 7));
}
inline int burst_rem_get(uint8_t b0) { const int r = (b0 >> 4) & 7; return (r == 7 && burst_rem_wide()) ? 7 + (b0 & 0x0f) : r; }
inline const ModeDef &ack_mode() { static const ModeDef a{kAckId, 22, 100, 1, 1.0 / 6, "general", "ACK", 1}; return a; }

// The SL number of registry entry i: its place in the ladder, where a steady_only rung shares the number of
// the rung below it (SL7b is SL7 for GQMax), so adding one did not renumber the rungs above it.
inline int sl_number(size_t i)
{
	const auto &r = registry();
	if (i < r.size() && mf_number(r[i].id)) return mf_number(r[i].id);   // a floor rung: its MF number
	int sl = 0;
	for (size_t j = 0; j <= i && j < r.size(); j++) if (j == 0 || !(steady_only(r[j].id) || is_xrung(r[j].id))) sl++;
	return mfsk_on() ? sl - (kMfRungs - 4) : sl + 4;   // the OFDM rungs keep their SL numbers (SL5 is SL5 above MF1-MF5)
}
// min_mf (GQMin): the slowest M-FSK rung advertised (MF min_mf; 6 = none). Like max_sl, applied to what we advertise.
inline std::vector<int> supported_ids(int max_sl = 0, int min_mf = kGqMinDefault)
{
	const auto &r = registry();
	std::vector<int> v;
	for (size_t i = 0; i < r.size(); i++)
		if ((max_sl <= 0 || sl_number(i) <= max_sl)
		    && !(mf_number(r[i].id) && mf_number(r[i].id) < min_mf)) v.push_back(r[i].id);
	v.push_back(kAckId);
	if (burst_rem_on()) v.push_back(kBurstRemCap);
	if (dfts_mode() > 0) v.push_back(kDftsCap);
	return v;
}

// The slowest SL number the advertised ladder can be capped at and still hold a rung (GQMax's lower bound):
// SL5, the slowest OFDM rung.
inline int min_max_sl()
{
	const auto &r = registry();
	for (size_t i = 0; i < r.size(); i++)
		if (!mf_number(r[i].id)) return sl_number(i);   // GQMax caps the OFDM rungs
	return sl_number(r.size() - 1);
}

inline const ModeDef *mode(int id);
// The rungs GQTOR_DFTS changes (when it is on): OFDM, whole band, at most dfts_bits() bits a symbol; the short ACK too.
inline bool dfts_rung(const ModeDef &m) { return !is_fsk(m) && m.carriers >= 8 && m.bits <= dfts_bits(); }
// Highest-common-denominator: the intersection of two advertised id sets, in THROUGHPUT order (registry order,
// slowest first), not id order: ids are append-only, so a rung added later between two others has a high id
// (SL7b, id 15), and code that walks the ladder as slowest-to-fastest (the receiver's "fastest first" trial
// order, front() as the floor) went wrong in id order. Empty => no shared GQTor mode => stay on P1/P2/P3.
inline std::vector<int> agree(const std::vector<int> &a, const std::vector<int> &b)
{
	std::vector<int> x = a, y = b, out;
	std::sort(x.begin(), x.end());
	std::sort(y.begin(), y.end());
	std::set_intersection(x.begin(), x.end(), y.begin(), y.end(), std::back_inserter(out));
	// kDftsCap: not a rung (never in the result); only one end has it -> the rungs it changes are not shared
	const bool da = std::binary_search(x.begin(), x.end(), kDftsCap), db = std::binary_search(y.begin(), y.end(), kDftsCap);
	out.erase(std::remove(out.begin(), out.end(), kDftsCap), out.end());
	if (da != db) out.erase(std::remove_if(out.begin(), out.end(), [](int id) { const ModeDef *m = mode(id); return m && dfts_rung(*m); }), out.end());
	const auto &r = registry();
	auto rank = [&r](int id) { for (size_t i = 0; i < r.size(); i++) if (r[i].id == id) return int(i); return 1 << 20; };
	std::stable_sort(out.begin(), out.end(), [&rank](int p, int q) { return rank(p) < rank(q); });
	return out;
}


// Look up a mode by id (nullptr if unknown — e.g. a newer peer advertised an id we don't have).
inline const ModeDef *mode(int id)
{
	for (const auto &m : registry()) if (m.id == id) return &m;
	if (id == kAckId) return &ack_mode();
	if (const ModeDef *f = fsk_short_mode(id)) return f;
	return nullptr;
}

// Registry index of a rung id (throughput rank, 0 = slowest/most robust), or -1 if unknown.
inline int rung_index(int id)
{
	const auto &r = registry();
	for (size_t i = 0; i < r.size(); i++) if (r[i].id == id) return int(i);
	return -1;
}

// Rung advice (receiver -> sender). Measured 2026-12-05 (SL8+ re-measured with K codewords) by an AWGN sweep of the station's own transmit (peak
// normalised to 7000) through the full burst decoder, 30 blocks per point. need_db: the channel noise, in dB
// below the transmit peak, at which the rung decodes every block. offset_db: that noise level minus the SNR
// the decoder measures on the rung's own data symbols (Phy::RxOut::snr_db), near its operating point. So a
// block received at rung A with measured SNR s says the channel is at s + offset(A), and rung B will hold if
// that is at least need(B) + a margin. Index = SL - 1; the weak rungs (SL1-4) are never advised.
struct RungSnr { double need_db, offset_db; };
// The rungs whose data rows are clipped (Codec::clip_db): every whole-band rung of at most this many bits per
// symbol. 4 = BPSK, QPSK and 16-QAM (2026-12-05: 64-QAM gained nothing at equal PEP). GQTOR_CLIP=0 -> none
// (A/B), GQTOR_CLIP_BITS=n for others. Both ends must agree: the advice table below depends on it.
inline int clip_top_bits()
{
	static const int t = [] {
		const char *c = SIGNUM_KNOB("GQTOR_CLIP");
		if (c && std::atof(c) <= 0) return 0;
		const char *e = SIGNUM_KNOB("GQTOR_CLIP_BITS");
		return e ? std::atoi(e) : 4;
	}();
	return t;
}
// GQTOR_CLIPHI=<dB> (hiphy, 2026-12-13; 0 = off): clip the 64- and 256-QAM rungs too, at this many dB over the
// RMS. Alone it gained little (2026-12-05); with the receiver cancelling the clipping noise (GQTOR_CNC) the peaks
// come down without the distortion costing the decode. Both ends must agree (the advice below depends on it).
inline double cliphi_db() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_CLIPHI"); return e ? std::atof(e) : 0.0; }(); return v; }
// GQTOR_HPNEED=1 (hiphy, 2026-12-13): the OFDM rungs' "need" lowered by what the hiphy receiver gained at the 90 %
// point on white noise (single blocks, noise against the peak; wip/snr-results/hiphy-2026-12-13.md): the LMMSE
// channel estimate (GQTOR_CE), clipping-noise cancellation on the clipped rungs (GQTOR_CNC) and one long codeword
// a block (GQTOR_LONGCW). Without it the advice would keep the link on the rung below a channel the faster one now
// holds. Index as the tables below (SL1-SL4 slots, then SL5, SL6, SL7, SL7b, SL8 ... SL14). Both ends' advice uses
// its own table, so a mixed pair only advises differently, it does not break.
// GQTOR_HPNEED=2 (hiphy2, 2026-12-14): SL10-SL14 from a calibration of the receiver actually in use instead
// (hp_cal2 below); SL5-SL9 and every rung without GQTOR_CLIPHI as without HPNEED. =1 counted CE's gain into the
// needs, and without CE (or with CE_SNRI, which reads the SNR as before) it over-advised SL10 / SL12 / SL13 by
// 1.0 / 1.1 / 1.8 dB (the reading at the 90 % point against the table's need - offset).
inline int hpneed_mode() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_HPNEED"); return e ? std::atoi(e) : 0; }(); return v; }
inline bool hpneed_on() { return hpneed_mode() == 1; }
inline const RungSnr *hp_cal2(int i)
{
	// Burst decoder (find_decode_burst_auto: chirp, offset, timing), simplex-sim's clean channel (white noise + its mild
	// impulses), 40 bursts x 4 blocks a point, 1 dB steps: need = the PEP S/N where 90 % of blocks decode, offset =
	// need - the SNR the decoder reads there. GQTOR_CLIPHI=7 GQTOR_CNC=2 GQTOR_CNC_MINBITS=6 (no CE). The same
	// calibration of the defaults gave the default table back within 0.15 dB of reading (need - offset).
	// With GQTOR_CE=1 GQTOR_CE_SNRI=1 as well, the second table (CE decodes nearer the edge; the reading is the
	// interpolation's, so the same channel reads the same and only the 90 % point moves).
	static const RungSnr d[] = {/*SL10*/ {21.8, 6.2}, /*SL11*/ {24.9, 6.0}, /*SL12*/ {25.9, 6.6}, /*SL13*/ {30.8, 7.2}, /*SL14*/ {32.0, 7.4}};
	static const RungSnr dce[] = {/*SL10*/ {21.4, 6.8}, /*SL11*/ {23.9, 6.4}, /*SL12*/ {24.6, 6.9}, /*SL13*/ {30.9, 7.5}, /*SL14*/ {30.9, 7.5}};
	static const bool ce = [] { const char *a = SIGNUM_KNOB("GQTOR_CE"), *b = SIGNUM_KNOB("GQTOR_CE_SNRI"); return (!a || std::atoi(a) != 0) && (!b || std::atoi(b) != 0); }();
	return i >= 10 && i < 15 ? (ce ? &dce[i - 10] : &d[i - 10]) : nullptr;
}
inline double hp_need_delta(int i)
{
	// SL10 up: the measured white-noise gain less ~0.2 dB. SL5-SL9 unchanged: lowering them by their white-noise
	// gains (0.6-1.2 dB) over-advised on noisy urban (impulsive static: the median block SNR reads high there, and
	// the better channel estimate raises it again), and the link kept losing bursts at SL7 (2026-12-13, 5 seeds).
	static const double d[] = {0, 0, 0, 0, /*SL5*/ 0.0, /*SL6*/ 0.0, /*SL7*/ 0.0, /*SL7b*/ 0.0, /*SL8*/ 0.0, /*SL9*/ 0.0,
	                           /*SL10*/ 0.8, /*SL11*/ 0.2, /*SL12*/ 0.8, /*SL13*/ 0.7, /*SL14*/ 0.5};
	return i >= 0 && i < int(sizeof d / sizeof d[0]) ? d[i] : 0.0;
}
inline double hp_hi_delta(int i)   // GQTOR_CLIPHI's further gain on SL10..SL14 (on top of hp_need_delta)
{
	// 64-QAM clipped at GQTOR_CLIPHI (7 dB) + CNC: SL10 / SL12 90 % points 3.0 dB lower; 256-QAM at CLIPHI + 1: SL14
	// ~1.7 dB. SL11 and SL13 not measured: set below their neighbours.
	static const double d[] = {/*SL10*/ 2.0, /*SL11*/ 1.5, /*SL12*/ 2.0, /*SL13*/ 1.0, /*SL14*/ 1.0};
	return i >= 10 && i < 15 ? d[i - 10] : 0.0;
}
inline double hp_hi_off(int i)     // and how much nearer the peak it reads its SNR
{
	// peak-to-average fell 2.7 dB (64-QAM at 7 dB) and 2.1 dB (256-QAM at 8 dB): white-noise sweeps, PEP - avg at 90 %
	static const double d[] = {/*SL10*/ 2.7, /*SL11*/ 2.7, /*SL12*/ 2.7, /*SL13*/ 2.1, /*SL14*/ 2.1};
	return i >= 10 && i < 15 ? d[i - 10] : 0.0;
}
// GQTOR_FSK_NEED: the mode (0 off, 1 the new M-FSK needs everywhere, 2 the new needs except for the ANSWER's advice above
// MF3; a list of needs counts as 1), and a scope in which rung_snr gives the old M-FSK needs (this thread only).
inline int fsk_need_mode() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_FSK_NEED"); if (!e) return 0; if (std::strchr(e, ',')) return 1; const int m = std::atoi(e); return m == 1 || m == 2 ? m : 0; }(); return v; }
inline bool &fsk_need_old() { static thread_local bool v = false; return v; }
struct FskNeedOldScope { bool was; FskNeedOldScope() : was(fsk_need_old()) { fsk_need_old() = true; } ~FskNeedOldScope() { fsk_need_old() = was; } };
inline const RungSnr *rung_snr0(int id);
// GQTOR_DFTS: a DFT-spread rung needs less (single blocks at equal peak, white noise, 90 % points, 2026-12-24: SL5
// 0.5 dB, SL6 and SL7 1.0, SL7b 1.8); its S/N reading against the peak is the same (within 0.1 dB at the working point).
inline const RungSnr *rung_snr(int id)
{
	const RungSnr *p = rung_snr0(id);
	const ModeDef *m = p && dfts_mode() > 0 && !is_xrung(id) ? mode(id) : nullptr;
	if (!m || !dfts_rung(*m) || m->bits > 2) return p;
	static thread_local RungSnr v[64];   // one slot a rung id: a caller may hold two rungs' entries at once
	RungSnr &o = v[size_t(id) & 63];
	o = *p; o.need_db -= m->bits == 1 ? (m->rate < 0.3 ? 0.5 : 1.0) : (m->rate > 0.6 ? 1.8 : 1.0);
	return &o;
}
inline const RungSnr *rung_snr0(int id)
{
	static const RungSnr t[] = {
		{99, 0}, {99, 0}, {99, 0}, {99, 0},            // SL1-4: not in the data ladder
		// Re-measured 2026-12-05 (30 blocks a point, rungsweep) after the 22-carrier SL5-SL10 and the Newman
		// pilots: the lower peak-to-average put the data ~4-5 dB closer to the peak, so the old offsets (13-14 dB
		// on the fast rungs) had the advice ~4 dB too cautious.
		{8.0, 8.2},                                     // SL5  (22 carriers, BPSK 1/4)
		{10.0, 9.0},                                    // SL6  (BPSK 1/2)
		{12.0, 9.0},                                    // SL7  (QPSK 1/2, K = 2)
		{15.0, 9.0},                                    // SL7b (estimate: only used with clipping off)
		{18.0, 9.6},                                    // SL8  (16-QAM 1/2, K = 2)
		{22.0, 9.8},                                    // SL9  (16-QAM 3/4, K = 2)
		// SL10-SL14 re-measured 2026-12-06 (rungcal, 30 blocks a point) with the steady transmit level
		// (scale_to_peak): ~1 dB more average power at the same peak, so each needs 0.5-1.5 dB less.
		{23.5, 8.8},                                    // SL10 (64-QAM 2/3, K = 3)
		{26.5, 8.5},                                    // SL11 (K = 3)
		{26.5, 8.2},                                    // SL12 (K = 4)
		{30.5, 9.1},                                    // SL13 (256-QAM r 3/4, K = 4)
		{32.5, 8.5},                                    // SL14 (256-QAM r 0.85, K = 4)
	};
	// The same, measured with the data rows clipped (rungsweep, 30 blocks a point, 2026-12-05): the lower peaks
	// put the data 3-4 dB nearer the peak, so a clipped rung both needs less and reads its SNR nearer the peak.
	// With the unclipped offsets the advice read a clipped rung's channel 4-6 dB too good and over-advised.
	static const RungSnr tc[] = {
		{99, 0}, {99, 0}, {99, 0}, {99, 0},
		// Re-measured 2026-12-06 with the steady transmit level and SL5's designed rate-1/4 code (2 dB better there).
		{2.0, 2.6},                                     // SL5  (clipped 3.5 dB)
		{4.5, 3.2},                                     // SL6
		{6.0, 2.4},                                     // SL7
		{9.5, 2.7},                                     // SL7b (QPSK 3/4)
		{13.0, 5.2},                                    // SL8  (clipped 6 dB)
		{17.5, 5.9},                                    // SL9
	};
	// The M-FSK floor rungs (GQTOR_MFSK): need = about the 90-99 % point of the single-block sweep (noise against the
	// peak); offset = -10 log10(N / 4): the decoder reports the per-symbol Es/N0 of the decoded tones,
	// which is the noise-to-peak ratio plus 10 log10(N / 4) on white noise (measured within 0.2 dB).
	static const RungSnr tf[] = { {-17.5, -24.1}, {-13.5, -21.1}, {-10.0, -18.1}, {-7.0, -15.1}, {-3.0, -12.0} };
	// GQTOR_FSK_NEED (2026-12-22, off until measured): the needs re-measured through the whole receiver (the GF(16) codes,
	// the long window, BICM-ID and the whole-block offset of 2026-12-13): single blocks, white noise, find_decode_burst_auto,
	// the 90 % point in the same units as the reading (snr + offset, which reads ~1.2 dB above --pep-snr on every rung).
	// The old needs were 2.1-2.6 dB high, so with the 2 dB margin the advice wanted ~4.5 dB to spare: clean -11 dB
	// advised MF2 where MF3 decodes every block. =1 these values; =a,b,c,d,e the five needs (MF1..MF5) for A/B; =2 these
	// values, but the ANSWER's advice (one CALL frame's reading) above MF3 still from the old ones (fsk_need_old_scope):
	// on NVIS -6 dB a CALL read in a good fade advised MF4, and the link never got its first frame through.
	static const RungSnr *tfn = [] {
		static RungSnr v[5] = { {-19.5, -24.1}, {-16.0, -21.1}, {-12.0, -18.1}, {-9.5, -15.1}, {-5.5, -12.0} };
		const char *e = SIGNUM_KNOB("GQTOR_FSK_NEED");
		if (!e || (std::atoi(e) == 0 && std::strchr(e, ',') == nullptr)) return static_cast<const RungSnr *>(nullptr);
		if (std::strchr(e, ',')) { const char *p = e; for (int i = 0; i < 5 && p; i++) { v[i].need_db = std::atof(p); p = std::strchr(p, ','); if (p) p++; } }
		return static_cast<const RungSnr *>(v);
	}();
	id = fsk_rung_of(id);                               // a rung's ack/call frame reads its channel like the rung (same tones)
	if (mf_number(id)) return tfn && !fsk_need_old() ? &tfn[mf_number(id) - 1] : &tf[mf_number(id) - 1];
	const int ri = rung_index(id);
	if (is_xrung(id)) {   // GQTOR_XRUNGS: their own needs (GQTOR_XNEED="n1,o1,n2,o2,n3,o3" for calibration runs)
		static RungSnr x[3] = { {9.6, 3.5}, {15.9, 5.6}, {20.6, 6.1} };
		static const bool init = [] { const char *e = SIGNUM_KNOB("GQTOR_XNEED"); const char *p = e;
			for (int j = 0; j < 6 && p; j++) { (j & 1 ? x[j / 2].offset_db : x[j / 2].need_db) = std::atof(p); p = std::strchr(p, ','); if (p) p++; }
			return true; }();
		(void)init;
		return ri >= 0 ? &x[id - kX1] : nullptr;
	}
	int i = ri;
	for (int j = 0; j < ri; j++) if (is_xrung(registry()[size_t(j)].id)) i--;   // the tables below know nothing of the X rungs
	if (mfsk_on() && i >= kMfRungs) i -= kMfRungs - 4;  // the tables below keep the four slots of SL1-SL4
	if (i < 0 || i >= int(sizeof t / sizeof t[0])) return nullptr;
	const bool clipped = i < int(sizeof tc / sizeof tc[0]) && registry()[size_t(ri)].carriers >= 8 && registry()[size_t(ri)].bits <= clip_top_bits();
	if (hpneed_mode() == 2 && cliphi_db() > 0 && !clipped && hp_cal2(i)) return hp_cal2(i);   // GQTOR_HPNEED=2
	if (hpneed_on()) {   // GQTOR_HPNEED: the same tables, each need lowered by hp_need_delta
		static const std::vector<RungSnr> th = [] { std::vector<RungSnr> v(std::begin(t), std::end(t)); for (size_t j = 0; j < v.size(); j++) if (v[j].need_db < 90) v[j].need_db -= hp_need_delta(int(j)); return v; }();
		static const std::vector<RungSnr> tch = [] { std::vector<RungSnr> v(std::begin(tc), std::end(tc)); for (size_t j = 0; j < v.size(); j++) if (v[j].need_db < 90) v[j].need_db -= hp_need_delta(int(j)); return v; }();
		// the 64/256-QAM rungs clipped by GQTOR_CLIPHI: more average power at the same peak, so they read their SNR
		// nearer the peak (offset) and need less again (hp_hi_delta)
		static const std::vector<RungSnr> thc = [] { std::vector<RungSnr> v = th; if (cliphi_db() > 0) for (size_t j = 10; j < v.size(); j++) { v[j].need_db -= hp_hi_delta(int(j)); v[j].offset_db -= hp_hi_off(int(j)); } return v; }();
		return clipped ? &tch[size_t(i)] : &thc[size_t(i)];
	}
	if (clipped) return &tc[i];
	return &t[i];
}
// The fastest rung in `ids` that a block measured at `snr_db` on rung `at` says the channel will hold, with
// `margin_db` to spare. 0 if the measurement says nothing (unknown rung).
// Hysteresis (2026-12-06): the rung measured on keeps itself with GQTOR_HYST (1.5 dB) less margin than a move to
// another rung needs. Two rungs' readings of one channel can differ by ~2 dB (a clipped rung and an unclipped
// one: SL9 read clean 26 dB as 27, SL10 as 25), and without it the advice swapped them on every burst.
inline double advise_hyst() { static const double h = [] { const char *e = SIGNUM_KNOB("GQTOR_HYST"); return e ? std::atof(e) : 1.5; }(); return h; }
// Speed adaptation (a level chosen for every burst from what the receiver measures): on whenever GQTor is
// (owner, 2026-12-06). GQTOR_ADAPT=0 turns it off: the link then stays on its entry level, for testing.
inline bool adapt_on() { static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_ADAPT"); return !e || std::atoi(e) != 0; }(); return on; }

inline int advise_rung(const std::vector<int> &ids, int at, double snr_db, double margin_db = 2.0, bool steady = true)
{
	const RungSnr *a = rung_snr(at);
	if (!a || a->need_db > 90) return 0;
	const double chan = snr_db + a->offset_db;
	// GQTOR_UPX_MARGIN (A/B, 2026-12-08): the margin for advising an OFDM rung from a burst at an M-FSK floor rung.
	// With the full 2 dB, clean +2 dB read ~3 dB on MF5 and never got SL5 (needs 2), though SL5 carries that
	// channel at twice MF5's rate; without the floor the link simply stayed on SL5 (simulator: 2.3k vs 4.4k cpm).
	// Default 0.5 dB on a steady channel (2026-12-08, 6 seeds x 7 channels: +6..+11% on 6 of 7, clean +4 dB -6%
	// within the spread). GQTOR_UPX_MARGIN=-1 turns it off (full margin everywhere); any other value replaces 0.5.
	static const double upx = [] { const char *e = SIGNUM_KNOB("GQTOR_UPX_MARGIN"); return e ? std::atof(e) : 0.5; }();
	// GQTOR_ADV_MARGIN=<dB> (fable audit 2, 2026-12-23; unset = the caller's 2 dB): the margin for every other rung.
	// With a memory ARQ that works (GQTOR_CHASE2) a block lost by a little is not lost air time: its resend
	// decodes with it, so the link can run closer to each rung's threshold.
	static const double advm = [] { const char *e = SIGNUM_KNOB("GQTOR_ADV_MARGIN"); return e ? std::atof(e) : -1.0; }();
	if (advm >= 0) margin_db = advm;
	// GQTOR_ADV_STEADY=<dB> (2026-12-24): taken off the margin of the OFDM rungs while the channel is steady. The
	// needs in the tables are those of the receivers of 2026-12-05 to 12-14; today's (the channel estimate fitted to
	// the block, GQTOR_CE2 and GQTOR_TCE) holds every rung SL7 to SL14 at a reading 1.6 to 2.4 dB lower (pinned
	// links, clean channel, the reading at which 90 % of blocks decode: SL7 1.8 against 3.6, SL8 5.9 / 7.8, SL9
	// 10.0 / 11.6, SL10 12.8 / 14.7, SL11 16.0 / 18.0, SL12 15.9 / 18.3, SL13 19.5 / 21.4, SL14 21.7 / 24.0), so
	// with the 2 dB margin the advice asked for about 4 dB to spare: clean 26 dB advised SL9 while SL11 held 95 %,
	// and the rung controller found the rest with a probe every 30 s x 2^fails. Only on a steady channel: lowering
	// every need by 1.5 dB on all channels lost on the fading ones (quiet rural 20 dB -16.9 %, 0 of 3 pairs better;
	// NVIS 20 dB -7.6 %), where the spare margin is what carries a burst through a fade.
	static const double advs = [] { const char *e = SIGNUM_KNOB("GQTOR_ADV_STEADY"); return e ? std::max(0.0, std::atof(e)) : 0.0; }();
	// The same margin both ways for the lowest OFDM rung (the one the floor competes with): with the small margin only
	// for the step up, a link at clean +2 dB went MF5 -> SL5 -> MF5 every burst or two.
	int low_ofdm = 0;
	for (int id : ids) if (!mf_number(fsk_rung_of(id)) && rung_snr(id) && rung_snr(id)->need_db < 90 && (low_ofdm == 0 || rung_index(id) < rung_index(low_ofdm))) low_ofdm = id;
	const bool floor_on = std::any_of(ids.begin(), ids.end(), [](int id) { return mf_number(fsk_rung_of(id)) != 0; });
	int best = 0;
	for (int id : ids) {
		const RungSnr *b = rung_snr(id);
		// only on a steady channel: under polar flutter the small margin put the link on SL5 bursts it then lost
		// (4 seeds, flutter +4 dB: 1454 -> 989 cpm), so a fading channel keeps the full margin
		const double m = (upx >= 0 && steady && floor_on && id == low_ofdm) ? upx : steady && !mf_number(fsk_rung_of(id)) ? std::max(0.0, margin_db - advs) : margin_db;
		if (!b || b->need_db > 90 || chan < b->need_db + (id == at ? m - advise_hyst() : m)) continue;
		if (best == 0 || rung_index(id) > rung_index(best)) best = id;
	}
	return best;
}

// The N most robust (lowest-index) rungs in `ids`, ascending by throughput — used by a decode-starved receiver
// to widen its trial toward the robust end so it can catch a back-off SWITCH sent at a robust rung.
inline std::vector<int> robust_rungs(const std::vector<int> &ids, int n)
{
	std::vector<std::pair<int,int>> v;                 // (index, id)
	for (int id : ids) { const int i = rung_index(id); if (i >= 0) v.push_back({i, id}); }
	std::sort(v.begin(), v.end());
	std::vector<int> out;
	for (int i = 0; i < int(v.size()) && i < n; i++) out.push_back(v[size_t(i)].second);
	return out;
}

// The rung ADJACENT to `cur` in the agreed set `ids`, by throughput: dir=+1 the next faster, dir=-1 the next
// slower. Returns `cur` if there is none (already at an end, or cur/ids unknown). Throughput order = registry
// index. Used by the in-link adaptation to climb/back off one step at a time.
inline int next_rung(const std::vector<int> &ids, int cur, int dir)
{
	const auto &r = registry();
	auto idx = [&](int id) -> int { for (size_t i = 0; i < r.size(); i++) if (r[i].id == id) return int(i); return -1; };
	const int ci = idx(cur);
	if (ci < 0) return cur;
	int best = cur, bi = dir > 0 ? int(r.size()) : -1;
	for (int id : ids) {
		const int i = idx(id);
		if (i < 0) continue;
		if (dir > 0 && i > ci && i < bi) { bi = i; best = id; }     // smallest index still above cur
		else if (dir < 0 && i < ci && i > bi) { bi = i; best = id; } // largest index still below cur
	}
	return best;
}

// The fastest (highest-throughput) id in `ids`, or 0 if none is known. Throughput order IS registry order
// (index 0 = slowest), so the fastest rung is the one at the GREATEST registry index — NOT the greatest id:
// the deep floor rungs were appended with high ids but sit at the slow (front) end, so `ids.back()` is wrong.
inline int fastest(const std::vector<int> &ids)
{
	const auto &r = registry();
	int best = 0; size_t bi = 0;
	for (int id : ids)
		for (size_t i = 0; i < r.size(); i++)
			if (r[i].id == id) { if (best == 0 || i > bi) { best = id; bi = i; } break; }
	return best;
}

// The fastest ROBUST rung in `ids` — the highest-throughput rung whose profile is not "fast" (i.e. a
// "weak"/"general" rung, better sensitivity, lower-order constellation). For the low-latency chat profile,
// which wants good SNR over raw speed. Falls back to the overall fastest if the agreed set is all "fast".
inline int fastest_robust(const std::vector<int> &ids)
{
	const auto &r = registry();
	int best = 0; size_t bi = 0;
	for (int id : ids)
		for (size_t i = 0; i < r.size(); i++)
			if (r[i].id == id) {
				if (std::strcmp(r[i].profile, "fast") != 0 && (best == 0 || i > bi)) { best = id; bi = i; }
				break;
			}
	return best ? best : fastest(ids);
}

// The rung GQTor ENGAGES at when the upgrade fires. Reliability over speed (owner, alpha phase): pick only
// from the agreed WEAK/GENERAL rungs — never a "fast" (>=P4) rung by default, because the robustness sweep
// showed the fast rungs fail on real fading channels even WITH fade tracking. Cap at SL5 (registry index 4, or kMfRungs with the M-FSK floor),
// a rung proven robust under fading. DETERMINISTIC: a pure function of the NEGOTIATED ladder — NOT of any
// per-station setting — so both ends independently pick the SAME rung with no config to mismatch (a silent
// mode mismatch would be a total failure). The faster rungs are reached later via in-link rung ADAPTATION,
// once a channel proves it can hold them. Falls back to fastest_robust / fastest.
inline int entry_rung(const std::vector<int> &ids)
{
	const auto &r = registry();
	// SL5: robust entry; adaptation climbs from here. Its index is 4 behind SL1-SL4, kMfRungs behind the M-FSK floor
	// rungs: the fixed 4 (from when MF1-MF4 replaced SL1-SL4) became MF5 once MF5 was added (6a424e0, 2026-12-07), and
	// every P3 -> GQTor upgrade then started at MF5 (226 bit/s, ~9 s a burst, below the P3 SL5 it came from); in the
	// in-process test the peer's 15 s switch timeout ran out before it decoded that first burst (2026-12-10).
	const int cap = mfsk_on() ? kMfRungs : 4;
	int best = 0, bi = -1;
	for (int id : ids)
		for (size_t i = 0; i < r.size(); i++)
			if (r[i].id == id) {
				if (std::strcmp(r[i].profile, "fast") != 0 && int(i) <= cap && int(i) > bi) { best = id; bi = int(i); }
				break;
			}
	return best ? best : fastest_robust(ids);
}

}  // namespace signum::gqtor
