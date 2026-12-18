// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_compact.hpp: the compact frame header of the M-FSK floor rungs (S/N floor redesign F1, 2026-12-07).
//
// The GQTor frame header is 8 bytes plus a 2-byte CRC (p2_station.hpp, kGqHdr). On a floor block of 128-504
// info bits that is 16-60 % of the block. The floor rungs carry the same fields in 6 bytes plus the CRC:
//   [0-1] stream offset of the data (low 16 bits)   [2-3] ack: stream bytes delivered (low 16 bits)
//   [4]   bit 7 estab | bits 6-5 kind | bit 4 held-range report follows | bit 3 dense pilots asked | bits 2-0 advice >> 2
//         (an M-FSK ack frame is too short for the held-range report: its bit 4 is the long cyclic prefix asked,
//         GQTOR_LONGCP, bit 6 of the full header's advice byte)
//   [5]   bits 7-6 advice & 3 | bits 5-0 data length (<= 63)
//   data (or the held-range report)   [last 2] crc16
// The 7-bit sequence number of the full header is dropped (it is only logged). The stream offsets stay 16 bits:
// truncating them further would let a frame resent from far behind be placed wrongly; 16 bits are what the full
// header carries. The station keeps building and parsing FULL frames: gq_pack turns one into the compact bits
// for the codec, gq_unpack turns decoded compact bits back into a full frame with a valid full CRC (or one with a
// broken CRC when the compact CRC fails), so the ARQ code is unchanged. A floor frame is 2 bytes longer in its
// full form than its block (gq_frame_bytes).
#pragma once
#include <cstdint>
#include <vector>

#include "crc16.hpp"
#include "gqtor_modes.hpp"

namespace fmodem {

inline bool gq_compact(int id) { const auto *m = signum::gqtor::mode(id); return m && signum::gqtor::is_fsk(*m); }
// the station's (full-format) frame size in bytes for a rung, given its codec info bits
inline int gq_frame_bytes(int id, int info_bits) { return info_bits / 8 + (gq_compact(id) ? 2 : 0); }

inline std::vector<uint8_t> gq_to_bits(const std::vector<uint8_t> &b, int nbits)
{
	std::vector<uint8_t> bits(size_t(nbits > 0 ? nbits : 0), 0);
	for (int i = 0; i < nbits; i++) { const int by = i / 8, bit = 7 - (i % 8); if (by < int(b.size())) bits[size_t(i)] = (b[size_t(by)] >> bit) & 1; }
	return bits;
}
inline std::vector<uint8_t> gq_to_bytes(const std::vector<uint8_t> &bits)
{
	std::vector<uint8_t> b((bits.size() + 7) / 8, 0);
	for (size_t i = 0; i < bits.size(); i++) if (bits[i]) b[i / 8] |= uint8_t(1 << (7 - (i % 8)));
	return b;
}

// full frame (gq_frame_bytes bytes, full CRC already in place or not: it is not used) -> the codec's info bits
inline std::vector<uint8_t> gq_pack(int id, const std::vector<uint8_t> &full, int info_bits)
{
	if (!gq_compact(id)) return gq_to_bits(full, info_bits);
	const int nb = info_bits / 8, F = nb + 2;
	std::vector<uint8_t> c(size_t(nb), 0);
	if (int(full.size()) < F || nb < 8) return gq_to_bits(c, info_bits);
	const int kind = (full[5] >> 5) & 3, len = ((full[5] & 0x1f) << 8) | full[7];
	const int adv = full[6] & 0x1f, dense = (full[6] >> 7) & 1, sack = signum::gqtor::is_fsk_ack(id) ? (full[6] >> 6) & 1 : (full[0] >> 7) & 1;
	c[0] = full[1]; c[1] = full[2]; c[2] = full[3]; c[3] = full[4];
	c[4] = uint8_t((full[5] & 0x80) | (kind << 5) | (sack << 4) | (dense << 3) | ((adv >> 2) & 7));
	c[5] = uint8_t(((adv & 3) << 6) | (len & 0x3f));
	for (int i = 0; i < nb - 8; i++) c[size_t(6 + i)] = full[size_t(8 + i)];
	const uint16_t crc = crc16_ccitt_reflected(c.data(), size_t(nb - 2));
	c[size_t(nb - 2)] = uint8_t(crc >> 8); c[size_t(nb - 1)] = uint8_t(crc & 0xff);
	return gq_to_bits(c, info_bits);
}

// decoded info bits -> the full frame (gq_frame_bytes bytes) with its full CRC; a compact CRC failure gives a frame
// whose full CRC fails too
inline std::vector<uint8_t> gq_unpack(int id, const std::vector<uint8_t> &bits)
{
	std::vector<uint8_t> c = gq_to_bytes(bits);
	if (!gq_compact(id)) return c;
	const int nb = int(bits.size()) / 8, F = nb + 2;
	std::vector<uint8_t> f(size_t(F > 0 ? F : 0), 0);
	if (nb < 8) return f;
	const uint16_t got = uint16_t((uint16_t(c[size_t(nb - 2)]) << 8) | c[size_t(nb - 1)]);
	const bool ok = got == crc16_ccitt_reflected(c.data(), size_t(nb - 2));
	const int kind = (c[4] >> 5) & 3, sack = (c[4] >> 4) & 1, dense = (c[4] >> 3) & 1;
	const int adv = ((c[4] & 7) << 2) | (c[5] >> 6), len = c[5] & 0x3f;
	const bool fack = signum::gqtor::is_fsk_ack(id);   // bit 4: the long prefix asked, not a report
	f[0] = uint8_t(fack ? 0 : sack << 7);
	f[1] = c[0]; f[2] = c[1]; f[3] = c[2]; f[4] = c[3];
	f[5] = uint8_t((c[4] & 0x80) | (kind << 5));
	f[6] = uint8_t(adv | (dense << 7) | (fack && sack ? 0x40 : 0));
	f[7] = uint8_t(len);
	for (int i = 0; i < nb - 8; i++) f[size_t(8 + i)] = c[size_t(6 + i)];
	uint16_t crc = crc16_ccitt_reflected(f.data(), size_t(F - 2));
	if (!ok) crc = uint16_t(~crc);
	f[size_t(F - 2)] = uint8_t(crc >> 8); f[size_t(F - 1)] = uint8_t(crc & 0xff);
	return f;
}

}  // namespace fmodem
