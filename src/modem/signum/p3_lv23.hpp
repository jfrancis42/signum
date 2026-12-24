// P3 speed levels 2 and 3: packet coding (C++17, measured
// black-box; the protocol description section 4.2). Waveforms: p3_levels.hpp.
//
//   info  = data (23 / 59 bytes, 0x1e fill) ^ scrambler, status ^ kStx,
//           CRC-16 X.25 over (plain data, status as sent) ^ kCrcx, LE
//   coded = K=7 conv code (0x6D / 0x4F), 8 zero tail bits, rate 1/2
//   words = per-counter template; data symbol j's bit 1 = coded[kMap[j]]
//           (bit 0 is a fixed quarter-turn offset per position: DBPSK)
// Plain status = 0x20 (more data follows) | counter (first data packet 0).
// The firmware strips a leading space from a packet's text (we never send
// one; on receive the text is taken as decoded).
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "crc16.hpp"
#include "knobs.hpp"
#include "p3_lv23_tables.hpp"
#include "p3_lv4_tables.hpp"
#include "viterbi64.hpp"

namespace fmodem::p3 {

struct Lv23 {
	int level, ndata, hdr, ndat, nwords;
	uint8_t stx; uint16_t crcx;
	const uint8_t *scr; const uint16_t *map; const uint8_t *tmpl[4];
};
const Lv23 &lv23_cfg(int level);

inline int lv23_parity(unsigned v) { return __builtin_popcount(v) & 1; }

// data (ndata bytes, already padded) + plain status -> packet words.
std::vector<uint8_t> lv23_encode(int level, const uint8_t *data, uint8_t status);

struct Lv23Rx { bool ok = false; std::vector<uint8_t> data; uint8_t status = 0; int metric = 0; double agree = 1; };   // agree: as p3::RxResult

// The last decode's best guess on this thread, CRC good or not (P3_VFB: a failed packet's Viterbi output is fed back
// as the phase reference of a second detection, p3_rx.cpp). Set by lv23_decode, lv4_decode and sl6_decode.
inline Lv23Rx &last_try() { static thread_local Lv23Rx r; return r; }

// P3_VFB_HDR (2026-12-24): the second detection (P3_VFB) runs only on a failed packet whose header is there: the
// known header words of its level, read against the nearest of the level's templates with the common rotation
// removed, score at least this (1: a clean packet; noise: about 1/sqrt(words), 0.26 the most in 3,600 noise windows
// and 4 exp(-words x^2) above x; packets the second detection rescued: 0.42-0.96 on white noise, 0.15-0.99 on a fading
// path). So P3_VFB adds no frame check, and no chance pass, on noise or static alone
// (wip/snr-results/fable-bugs-ctrl-2026-12-24.md: 6,000 noise windows counted with the check cut to 8 bits).
// Unset: 0.4 at every level. One number: that at every level; four, comma separated: SL3,SL4,SL5,SL6; 0: no gate.
inline double vfb_hdr(int level)
{
	static const struct T { double v[4] = {0.4, 0.4, 0.4, 0.4}; T() {
		const char *e = SIGNUM_KNOB("P3_VFB_HDR");
		if (!e) return;
		for (int i = 0; i < 4; i++) { v[i] = std::atof(e); const char *c = std::strchr(e, ','); if (c) e = c + 1; }
	} } t;
	return level >= 3 && level <= 6 ? t.v[level - 3] : 0.0;
}
inline bool vfb_dbg() { static const bool v = SIGNUM_KNOB("P3_VFB_DBG") != nullptr; return v; }

// steps[j] = received phase step (1/16 turn, real) for every word position.
// Soft decision per data symbol between its two allowed values.
Lv23Rx lv23_decode(int level, const double *steps, int counter_hint = -1, const double *wt = nullptr);   // wt: optional per-word reliability


// ---- speed level 4 ------------------------------------------------------------
std::vector<uint8_t> lv4_encode(const uint8_t *data, uint8_t status);
Lv23Rx lv4_decode(const double *steps, const double *wt = nullptr);   // wt: optional per-word reliability

}  // namespace fmodem::p3
