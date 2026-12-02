// frame.hpp: the chat protocol's framing, wire-compatible with hf-tools/chat (hftools.framing.FrameCodec)
// and hf_chat/frames.py, so Signum's native chat (#18) and hf-chat interoperate over the air.
// Spec: research/chat-interop.md.
//
//   MARKER(4) TYPE(1) SEQ(2 BE) LEN(2 BE) HCRC(2 BE) PAYLOAD(LEN) CRC32(4 BE)      (15 bytes overhead)
//
// HCRC = CRC-16/CCITT-FALSE over TYPE,SEQ,LEN. CRC32 = zlib/IEEE CRC-32 over TYPE..PAYLOAD. The payload of a
// control frame is pack_json: compact JSON, deflated when that is shorter (first byte 'z'), else as is ('j').
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <zlib.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace chat {

// chat's 4-byte marker (so a chat program never mistakes another application's frames, or a connect text)
inline const unsigned char MARKER[4] = {0x7e, 0xc3, 0x1a, 0xe5};
constexpr size_t MARKER_LEN = 4;
constexpr size_t HEADER_LEN = 5;         // TYPE(1) SEQ(2) LEN(2)
constexpr size_t OVERHEAD = MARKER_LEN + HEADER_LEN + 2 /*HCRC*/ + 4 /*CRC32*/;   // 15

enum FrameType : uint8_t { HELLO = 1, MSG = 2, ACK = 3, RESEND = 4, BYE = 5, ERROR = 6, PING = 7 };
inline bool known_type(uint8_t t) { return t >= HELLO && t <= PING; }
inline bool out_of_band(uint8_t t) { return t == RESEND || t == ERROR || t == PING; }

// CRC-16/CCITT-FALSE: init 0xFFFF, poly 0x1021, no reflection, no final xor.
inline uint16_t crc16(const unsigned char *d, size_t n, uint16_t crc = 0xFFFF)
{
	for (size_t i = 0; i < n; i++) {
		crc ^= uint16_t(d[i]) << 8;
		for (int k = 0; k < 8; k++) crc = (crc & 0x8000) ? uint16_t((crc << 1) ^ 0x1021) : uint16_t(crc << 1);
	}
	return crc;
}

// pack_json: a control message's JSON text -> payload bytes. 'z' + zlib-deflated when shorter, else 'j' + raw
// (matches Python's pack_json, whose compare is len(deflated) < len(raw)).
inline std::string pack_json(const std::string &json)
{
	uLongf bound = ::compressBound(uLong(json.size()));
	std::string z(bound, '\0');
	if (::compress2(reinterpret_cast<Bytef *>(&z[0]), &bound,
	                reinterpret_cast<const Bytef *>(json.data()), uLong(json.size()), 9) == Z_OK && bound < json.size()) {
		z.resize(bound);
		return "z" + z;
	}
	return "j" + json;
}

// unpack_json: payload bytes -> JSON text. false if it is not a control message or inflation fails.
inline bool unpack_json(const std::string &payload, std::string &json_out)
{
	if (payload.empty()) return false;
	if (payload[0] == 'j') { json_out.assign(payload, 1, std::string::npos); return true; }
	if (payload[0] != 'z') return false;
	z_stream zs;
	std::memset(&zs, 0, sizeof zs);
	if (::inflateInit(&zs) != Z_OK) return false;
	zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(payload.data() + 1));
	zs.avail_in = uInt(payload.size() - 1);
	std::string out;
	unsigned char buf[4096];
	int rc;
	do {
		zs.next_out = buf;
		zs.avail_out = sizeof buf;
		rc = ::inflate(&zs, Z_NO_FLUSH);
		if (rc != Z_OK && rc != Z_STREAM_END) { ::inflateEnd(&zs); return false; }
		out.append(reinterpret_cast<char *>(buf), sizeof buf - zs.avail_out);
		if (out.size() > (1u << 20)) { ::inflateEnd(&zs); return false; }     // a bomb guard
	} while (rc != Z_STREAM_END);
	::inflateEnd(&zs);
	json_out.swap(out);
	return true;
}

// Encode one frame.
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

struct Frame {
	uint8_t type = 0;
	uint16_t seq = 0;
	std::string payload;
};

// Turns received bytes into frames; skips anything that is not a valid frame (a connect text, lost/garbled
// bytes), re-synchronising one byte later after any mismatch.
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

private:
	std::string buf_;

	void drop(size_t n) { buf_.erase(0, n); skipped += long(n); }

	bool one(Frame &f)
	{
		for (;;) {
			const size_t i = buf_.find(reinterpret_cast<const char *>(MARKER), 0, MARKER_LEN);
			if (i == std::string::npos) {
				const size_t keep = MARKER_LEN - 1;                      // a marker may split across reads
				if (buf_.size() > keep) drop(buf_.size() - keep);
				return false;
			}
			if (i) drop(i);
			const size_t need = MARKER_LEN + HEADER_LEN + 2;             // through HCRC
			if (buf_.size() < need) return false;
			const unsigned char *h = reinterpret_cast<const unsigned char *>(buf_.data()) + MARKER_LEN;
			const uint8_t type = h[0];
			const uint16_t seq = uint16_t((h[1] << 8) | h[2]);
			const uint16_t len = uint16_t((h[3] << 8) | h[4]);
			const uint16_t hcrc = uint16_t((h[5] << 8) | h[6]);
			if (crc16(h, HEADER_LEN) != hcrc || !known_type(type)) { bad++; drop(1); continue; }   // resync 1 byte later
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

// PAD before the first frame of a link: absorbs lost leading bytes.
inline std::string pad() { return std::string(12, '\r'); }

}  // namespace chat
