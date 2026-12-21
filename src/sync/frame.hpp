// frame.hpp: the sync protocol's framing, wire-compatible with hf-tools/sync (hf_sync/frames.py). Same
// hftools.framing as chat (reuses chat::crc16/pack_json/unpack_json, byte-verified against Python) with the
// sync marker and sync frame types; DATA frames carry binary op/offset, not JSON. Spec: research/sync-interop.md.
// Type 15 (PACK) is Signum's compact mode (compact.hpp), sent only to a station that offered it.
//
//   SYNC(4) TYPE(1) SEQ(2 BE) LEN(2 BE) HCRC(2 BE) PAYLOAD(LEN) CRC32(4 BE)      (15 bytes overhead)
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../chat/frame.hpp"             // chat::crc16, chat::pack_json, chat::unpack_json (generic hftools framing)

#include <zlib.h>

#include <cstdint>
#include <string>
#include <vector>

namespace hfsync {

inline const unsigned char MARKER[4] = {0xf3, 0x5a, 0xc6, 0x9e};
constexpr size_t MARKER_LEN = 4, HEADER_LEN = 5, OVERHEAD = 15;

enum FrameType : uint8_t {
	HELLO = 1, MANIFEST = 2, NEEDFULL = 3, PLANCHK = 4, FILE = 5, DATA = 6, FEND = 7,
	ACK = 8, NAK = 9, SKIP = 10, RESEND = 11, BYE = 12, ERROR = 13, HAVE = 14,
	PACK = 15          // Signum only, compact mode (compact.hpp): several messages in compact form; hf-sync never gets one
};
inline bool known_type(uint8_t t) { return t >= HELLO && t <= PACK; }
inline bool out_of_band(uint8_t t) { return t == RESEND || t == ERROR; }

using chat::crc16;
using chat::pack_json;
using chat::unpack_json;

inline std::string encode(uint8_t type, uint16_t seq, const std::string &payload)
{
	unsigned char head[HEADER_LEN] = {type, (unsigned char)(seq >> 8), (unsigned char)(seq & 0xFF),
	                                  (unsigned char)(payload.size() >> 8), (unsigned char)(payload.size() & 0xFF)};
	const uint16_t hcrc = crc16(head, HEADER_LEN);
	std::string frame;
	frame.reserve(OVERHEAD + payload.size());
	frame.append(reinterpret_cast<const char *>(MARKER), MARKER_LEN);
	frame.append(reinterpret_cast<const char *>(head), HEADER_LEN);
	frame.push_back(char(hcrc >> 8));
	frame.push_back(char(hcrc & 0xFF));
	frame.append(payload);
	uLong c = ::crc32(0L, Z_NULL, 0);
	c = ::crc32(c, head, HEADER_LEN);
	c = ::crc32(c, reinterpret_cast<const Bytef *>(payload.data()), uInt(payload.size()));
	frame.push_back(char((c >> 24) & 0xFF));
	frame.push_back(char((c >> 16) & 0xFF));
	frame.push_back(char((c >> 8) & 0xFF));
	frame.push_back(char(c & 0xFF));
	return frame;
}

// DATA payload: op(4 BE) offset(4 BE) + bytes.
inline std::string pack_data(uint32_t op, uint32_t offset, const std::string &data)
{
	std::string p;
	p.reserve(8 + data.size());
	for (int s = 24; s >= 0; s -= 8) p.push_back(char((op >> s) & 0xFF));
	for (int s = 24; s >= 0; s -= 8) p.push_back(char((offset >> s) & 0xFF));
	p.append(data);
	return p;
}
inline bool unpack_data(const std::string &payload, uint32_t &op, uint32_t &offset, std::string &data)
{
	if (payload.size() < 8) return false;
	const unsigned char *p = reinterpret_cast<const unsigned char *>(payload.data());
	op = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
	offset = (uint32_t(p[4]) << 24) | (uint32_t(p[5]) << 16) | (uint32_t(p[6]) << 8) | p[7];
	data.assign(payload, 8, std::string::npos);
	return true;
}

struct Frame {
	uint8_t type = 0;
	uint16_t seq = 0;
	std::string payload;
	bool cx = false;   // a message out of a PACK whose payload is the compact body (compact.hpp), not JSON
};

// Scanner: the sync marker; otherwise identical to chat's (resync one byte later after any mismatch).
class Scanner {
public:
	long skipped = 0, bad = 0;

	std::vector<Frame> feed(const std::string &data)
	{
		buf_.append(data);
		std::vector<Frame> out;
		for (Frame f; one(f);) out.push_back(std::move(f));
		return out;
	}
	std::vector<Frame> feed(const char *p, size_t n) { return feed(std::string(p, n)); }
	size_t buffered() const { return buf_.size(); }   // bytes held toward a frame not complete yet

private:
	std::string buf_;
	void drop(size_t n) { buf_.erase(0, n); skipped += long(n); }

	bool one(Frame &f)
	{
		for (;;) {
			const size_t i = buf_.find(reinterpret_cast<const char *>(MARKER), 0, MARKER_LEN);
			if (i == std::string::npos) {
				const size_t keep = MARKER_LEN - 1;
				if (buf_.size() > keep) drop(buf_.size() - keep);
				return false;
			}
			if (i) drop(i);
			const size_t need = MARKER_LEN + HEADER_LEN + 2;
			if (buf_.size() < need) return false;
			const unsigned char *h = reinterpret_cast<const unsigned char *>(buf_.data()) + MARKER_LEN;
			const uint8_t type = h[0];
			const uint16_t seq = uint16_t((h[1] << 8) | h[2]);
			const uint16_t len = uint16_t((h[3] << 8) | h[4]);
			const uint16_t hcrc = uint16_t((h[5] << 8) | h[6]);
			if (crc16(h, HEADER_LEN) != hcrc || !known_type(type)) { bad++; drop(1); continue; }
			const size_t total = need + len + 4;
			if (buf_.size() < total) return false;
			const unsigned char *pay = h + HEADER_LEN + 2;
			uLong c = ::crc32(0L, Z_NULL, 0);
			c = ::crc32(c, h, HEADER_LEN);
			c = ::crc32(c, pay, len);
			const unsigned char *tail = pay + len;
			const uint32_t got = (uint32_t(tail[0]) << 24) | (uint32_t(tail[1]) << 16) | (uint32_t(tail[2]) << 8) | tail[3];
			if ((c & 0xFFFFFFFFu) != got) { bad++; drop(1); continue; }
			f.type = type;
			f.seq = seq;
			f.payload.assign(reinterpret_cast<const char *>(pay), len);
			buf_.erase(0, total);
			return true;
		}
	}
};

inline std::string pad() { return std::string(12, '\r'); }

}  // namespace hfsync
