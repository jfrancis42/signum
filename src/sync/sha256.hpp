// sha256.hpp: a small, self-contained SHA-256 (public-domain algorithm). Signum links OpenSSL only in an
// encryption build, but the sync file hashes (folder.py file_hash/data_hash: SHA-256, the first 128 bits as
// 32 hex digits) are needed in every build, so this provides it with no dependency. Verified against
// hashlib.sha256 (interop with hf-tools/sync).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cstdint>
#include <cstring>
#include <string>

namespace hfsync {

class Sha256 {
public:
	Sha256() { reset(); }
	void reset()
	{
		len_ = 0;
		n_ = 0;
		h_[0] = 0x6a09e667; h_[1] = 0xbb67ae85; h_[2] = 0x3c6ef372; h_[3] = 0xa54ff53a;
		h_[4] = 0x510e527f; h_[5] = 0x9b05688c; h_[6] = 0x1f83d9ab; h_[7] = 0x5be0cd19;
	}
	void update(const void *data, size_t n)
	{
		const unsigned char *p = static_cast<const unsigned char *>(data);
		len_ += uint64_t(n) * 8;
		while (n--) {
			buf_[n_++] = *p++;
			if (n_ == 64) { block(buf_); n_ = 0; }
		}
	}
	void update(const std::string &s) { update(s.data(), s.size()); }

	// The digest as 64 lowercase hex characters.
	std::string hex()
	{
		unsigned char len[8];
		for (int i = 0; i < 8; i++) len[i] = (unsigned char)(len_ >> (56 - 8 * i));
		const unsigned char pad = 0x80;
		update(&pad, 1);
		const unsigned char zero = 0;
		while (n_ != 56) update(&zero, 1);
		update(len, 8);
		static const char *hx = "0123456789abcdef";
		std::string out(64, '0');
		for (int i = 0; i < 8; i++)
			for (int j = 0; j < 4; j++) {
				const unsigned char b = (unsigned char)(h_[i] >> (24 - 8 * j));
				out[(i * 4 + j) * 2] = hx[b >> 4];
				out[(i * 4 + j) * 2 + 1] = hx[b & 0xF];
			}
		return out;
	}

private:
	uint32_t h_[8];
	unsigned char buf_[64];
	size_t n_;
	uint64_t len_;

	static uint32_t ror(uint32_t x, int c) { return (x >> c) | (x << (32 - c)); }

	void block(const unsigned char *p)
	{
		static const uint32_t K[64] = {
		    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
		    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
		    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
		    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
		    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
		    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
		    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
		uint32_t w[64];
		for (int i = 0; i < 16; i++)
			w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) | (uint32_t(p[i * 4 + 2]) << 8) | p[i * 4 + 3];
		for (int i = 16; i < 64; i++) {
			const uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
			const uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], hh = h_[7];
		for (int i = 0; i < 64; i++) {
			const uint32_t S1 = ror(e, 6) ^ ror(e, 11) ^ ror(e, 25);
			const uint32_t ch = (e & f) ^ (~e & g);
			const uint32_t t1 = hh + S1 + ch + K[i] + w[i];
			const uint32_t S0 = ror(a, 2) ^ ror(a, 13) ^ ror(a, 22);
			const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
			const uint32_t t2 = S0 + maj;
			hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
		}
		h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += hh;
	}
};

// The sync content hash: SHA-256, the first 128 bits (32 hex digits).
inline std::string data_hash(const std::string &data)
{
	Sha256 s;
	s.update(data);
	return s.hex().substr(0, 32);
}

// base_digest (folder.py): SHA-256[:32] over the sorted "path\0hash\n" lines of the live base (deletions
// excluded). `live` must be iterated in ascending path order by the caller (std::map does this).
template <class Map>
inline std::string base_digest(const Map &live)
{
	Sha256 s;
	for (const auto &kv : live) {
		s.update(kv.first);
		s.update("\x00", 1);
		s.update(kv.second);
		s.update("\n", 1);
	}
	return s.hex().substr(0, 32);
}

}  // namespace hfsync
