// otp_mac.hpp: the one-time (information-theoretically secure) authenticator for the OTP mode (1.6.0 WIP).
// Wegman-Carter MAC: a polynomial (GHASH-style) hash over GF(2^128), keyed by a one-time pad hash key, its
// output masked by fresh one-time pad bytes per chunk and truncated to the tag length. Encrypt-then-MAC: the
// MAC is computed over the CIPHERTEXT plus a sequence/length header (so reorder, splice, drop and replay fail).
//
// Design + proofs: wip/otp-mac.md. The hash key (16 B) may be reused across all chunks of a session; each chunk
// MUST get its own fresh mask. Forgery probability per attempt <= L / 2^tau, L = number of 128-bit blocks.
//
// Reduction polynomial x^128 + x^7 + x^2 + x + 1 (low byte 0x87). NOT GCM bit-reflected — deliberately: the same
// code runs on both ends, so interop is with ourselves only.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cstdint>
#include <cstring>

namespace signum {
namespace otp {

struct u128 { uint64_t hi = 0, lo = 0; };

// Carry-less multiply in GF(2^128), constant time (fixed 128 iterations, no data-dependent branches).
inline u128 gf_mul(u128 a, u128 b)
{
	u128 z;
	for (int i = 0; i < 128; i++) {
		const uint64_t bit = (i < 64) ? (b.lo >> i) & 1u : (b.hi >> (i - 64)) & 1u;
		const uint64_t m = 0ull - bit;                 // all ones iff the bit is set
		z.hi ^= a.hi & m;
		z.lo ^= a.lo & m;
		const uint64_t carry = a.hi >> 63;             // a <<= 1, reduce when x^127 overflows
		a.hi = (a.hi << 1) | (a.lo >> 63);
		a.lo = (a.lo << 1) ^ (0x87ull & (0ull - carry));
	}
	return z;
}

inline uint64_t be64(const uint8_t *p)
{
	uint64_t r = 0;
	for (int i = 0; i < 8; i++) r = (r << 8) | p[i];
	return r;
}
inline u128 load_block(const uint8_t *p, size_t n)     // n <= 16, zero-padded
{
	uint8_t b[16] = {0};
	std::memcpy(b, p, n);
	return u128{be64(b), be64(b + 8)};
}

// Horner polynomial hash over: header{seq, clen}, ciphertext blocks (16 B, zero-padded), length{0, clen*8}.
inline u128 poly_hash(uint64_t seq, const uint8_t *ct, size_t clen, u128 k)
{
	u128 acc;
	auto absorb = [&](u128 blk) {
		acc.hi ^= blk.hi;
		acc.lo ^= blk.lo;
		acc = gf_mul(acc, k);
	};
	absorb(u128{seq, uint64_t(clen)});                 // binds the chunk's position and length
	for (size_t off = 0; off < clen; off += 16) absorb(load_block(ct + off, (clen - off < 16) ? clen - off : 16));
	absorb(u128{0, uint64_t(clen) * 8});               // GHASH-style length block
	return acc;
}

// Tag: tau bytes (<= 16), out[i] = hash[i] ^ mask[i]. k16 = the session hash key (16 B); mask = tau FRESH
// one-time pad bytes (never reused). Encrypt-then-MAC: ct is the ciphertext for this chunk.
inline void tag(uint64_t seq, const uint8_t *ct, size_t clen, const uint8_t k16[16],
                const uint8_t *mask, size_t tau, uint8_t *out)
{
	const u128 h = poly_hash(seq, ct, clen, u128{be64(k16), be64(k16 + 8)});
	uint8_t full[16];
	for (int i = 0; i < 8; i++) full[i] = uint8_t(h.hi >> (56 - 8 * i));
	for (int i = 0; i < 8; i++) full[8 + i] = uint8_t(h.lo >> (56 - 8 * i));
	for (size_t i = 0; i < tau; i++) out[i] = full[i] ^ mask[i];
}

// Constant-time verify.
inline bool verify(uint64_t seq, const uint8_t *ct, size_t clen, const uint8_t k16[16],
                   const uint8_t *mask, size_t tau, const uint8_t *tag_in)
{
	uint8_t t[16];
	tag(seq, ct, clen, k16, mask, tau, t);
	uint8_t d = 0;
	for (size_t i = 0; i < tau; i++) d |= uint8_t(t[i] ^ tag_in[i]);
	return d == 0;
}

// Pad (key material) a chunk consumes for a target forgery bound: tau = ceil((security_bits + ceil(log2 L)) / 8),
// capped at 16 (the hash is 128 bits): a 16-byte tag already gives forgery <= L/2^128 (~2^-123 for a 1 KB chunk).
inline size_t tag_bytes(size_t clen, int security_bits)
{
	size_t L = (clen + 15) / 16 + 2;                   // header + ciphertext blocks + length block
	int lg = 0; while ((size_t(1) << lg) < L) lg++;    // ceil(log2 L)
	size_t bits = size_t(security_bits) + size_t(lg);
	size_t bytes = (bits + 7) / 8;
	return bytes > 16 ? 16 : bytes;
}

}  // namespace otp
}  // namespace signum
