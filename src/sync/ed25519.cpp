// ed25519.cpp: SHA-512 and Ed25519 (ed25519.hpp). Field arithmetic mod p = 2^255 - 19 on sixteen 16-bit limbs held in
// 64-bit integers (room for the products without care), points in extended coordinates (X:Y:Z:T), scalars reduced
// mod L by plain binary long division (slow, simple, obviously right).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "ed25519.hpp"

#include <algorithm>
#include <cstring>

namespace hfsync {

// ---------------------------------------------------------------- SHA-512 (FIPS 180-4)

namespace {
// the first 64 bits of the fractional parts of the cube roots of the first 80 primes (K), of the square roots of
// the first 8 (H0); computed, not typed
const uint64_t K[80] = {
	0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
	0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
	0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
	0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
	0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
	0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
	0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
	0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
	0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
	0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
	0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
	0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
	0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
	0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
	0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
	0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
	0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
	0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
	0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
	0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL};
const uint64_t H0[8] = {
	0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
	0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};

inline uint64_t ror(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }
inline uint64_t be64(const uint8_t *p) { uint64_t v = 0; for (int i = 0; i < 8; i++) v = (v << 8) | p[i]; return v; }
}  // namespace

Sha512::Sha512() { std::memcpy(h_, H0, sizeof h_); }

void Sha512::block(const uint8_t *p)
{
	uint64_t w[80];
	for (int i = 0; i < 16; i++) w[i] = be64(p + 8 * i);
	for (int i = 16; i < 80; i++) {
		const uint64_t s0 = ror(w[i - 15], 1) ^ ror(w[i - 15], 8) ^ (w[i - 15] >> 7);
		const uint64_t s1 = ror(w[i - 2], 19) ^ ror(w[i - 2], 61) ^ (w[i - 2] >> 6);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint64_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
	for (int i = 0; i < 80; i++) {
		const uint64_t S1 = ror(e, 14) ^ ror(e, 18) ^ ror(e, 41);
		const uint64_t ch = (e & f) ^ (~e & g);
		const uint64_t t1 = h + S1 + ch + K[i] + w[i];
		const uint64_t S0 = ror(a, 28) ^ ror(a, 34) ^ ror(a, 39);
		const uint64_t mj = (a & b) ^ (a & c) ^ (b & c);
		const uint64_t t2 = S0 + mj;
		h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
	}
	h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
}

void Sha512::update(const uint8_t *p, size_t n)
{
	total_ += n;
	while (n > 0) {
		const size_t k = std::min(n, size_t(128) - fill_);
		std::memcpy(buf_ + fill_, p, k);
		fill_ += k; p += k; n -= k;
		if (fill_ == 128) { block(buf_); fill_ = 0; }
	}
}

std::array<uint8_t, 64> Sha512::digest()
{
	const uint64_t bits = total_ * 8;
	uint8_t pad[128] = {0x80};
	update(pad, fill_ < 112 ? 112 - fill_ : 240 - fill_);
	uint8_t len[16] = {0};
	for (int i = 0; i < 8; i++) len[15 - i] = uint8_t(bits >> (8 * i));
	update(len, 16);
	std::array<uint8_t, 64> out;
	for (int i = 0; i < 8; i++) for (int j = 0; j < 8; j++) out[size_t(8 * i + j)] = uint8_t(h_[i] >> (56 - 8 * j));
	return out;
}

// ---------------------------------------------------------------- Ed25519 (RFC 8032)

namespace ed25519 {
namespace {

typedef int64_t fe[16];

// d = -121665/121666, 2d, the base point's x and y, sqrt(-1) (all mod p, computed, not typed)
const int64_t D[16] = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070, 0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203};
const int64_t D2[16] = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0, 0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406};
const int64_t BX[16] = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c, 0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169};
const int64_t BY[16] = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666};
const int64_t SQRTM1[16] = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};
// L = 2^252 + 27742317777372353535851937790883648493, 32-bit limbs, least significant first
const uint32_t L32[8] = {0x5cf5d3edu, 0x5812631au, 0xa2f79cd6u, 0x14def9deu, 0x00000000u, 0x00000000u, 0x00000000u, 0x10000000u};

void set(fe o, const int64_t *a) { for (int i = 0; i < 16; i++) o[i] = a[i]; }
void set1(fe o, int64_t v) { for (int i = 0; i < 16; i++) o[i] = 0; o[0] = v; }

// One carry pass (floor division by 2^16; 2^256 = 38 mod p folds the top carry back into limb 0). Returns that carry.
int64_t carry(fe o)
{
	int64_t c = 0;
	for (int i = 0; i < 16; i++) {
		c = o[i] >> 16;   // (an arithmetic shift: the floor, also for a negative limb)
		o[i] -= c * 65536;
		if (i < 15) o[i + 1] += c;
		else o[0] += 38 * c;
	}
	return c;
}
void add(fe o, const fe a, const fe b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
void sub(fe o, const fe a, const fe b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }
void mul(fe o, const fe a, const fe b)
{
	int64_t t[31] = {0};
	for (int i = 0; i < 16; i++) for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
	for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
	for (int i = 0; i < 16; i++) o[i] = t[i];
	carry(o);
	carry(o);
}
void sq(fe o, const fe a) { mul(o, a, a); }
// a^(p-2) = 1/a. p-2 = 2^255 - 21: every bit from 254 down to 0 is set except bits 4 and 2.
void inv(fe o, const fe a)
{
	fe c;
	set(c, a);
	for (int k = 253; k >= 0; k--) { sq(c, c); if (k != 2 && k != 4) mul(c, c, a); }
	set(o, c);
}
// a^((p-5)/8) = a^(2^252 - 3): bits 251..0 set except bit 1.
void pow2523(fe o, const fe a)
{
	fe c;
	set(c, a);
	for (int k = 250; k >= 0; k--) { sq(c, c); if (k != 1) mul(c, c, a); }
	set(o, c);
}
// The canonical 32 bytes (little-endian, fully reduced).
void pack(uint8_t out[32], const fe a)
{
	fe t;
	set(t, a);
	for (int pass = 0; pass < 8; pass++) if (carry(t) == 0 && t[0] >= 0 && t[0] < 65536) break;   // every limb in [0, 2^16): [0, 2^256)
	for (int k = 0; k < 2; k++) {   // below 2^256 = 2p + 38: subtract p at most twice
		int64_t m[16], borrow = 0;
		for (int i = 0; i < 16; i++) {
			const int64_t pi = i == 0 ? 0xffed : i == 15 ? 0x7fff : 0xffff;
			const int64_t v = t[i] - pi - borrow;
			borrow = v < 0 ? 1 : 0;
			m[i] = v + borrow * 65536;
		}
		if (!borrow) set(t, m);
	}
	for (int i = 0; i < 16; i++) { out[2 * i] = uint8_t(t[i] & 0xff); out[2 * i + 1] = uint8_t((t[i] >> 8) & 0xff); }
}
void unpack(fe o, const uint8_t in[32])
{
	for (int i = 0; i < 16; i++) o[i] = int64_t(in[2 * i]) + (int64_t(in[2 * i + 1]) << 8);
	o[15] &= 0x7fff;
}
bool feq(const fe a, const fe b)
{
	uint8_t x[32], y[32];
	pack(x, a);
	pack(y, b);
	return std::memcmp(x, y, 32) == 0;
}
int parity(const fe a) { uint8_t x[32]; pack(x, a); return x[0] & 1; }
// Constant-time conditional swap (b = 0 or 1).
void cswap(fe p, fe q, int b)
{
	const int64_t m = ~(int64_t(b) - 1);
	for (int i = 0; i < 16; i++) { const int64_t t = m & (p[i] ^ q[i]); p[i] ^= t; q[i] ^= t; }
}

struct Pt { fe X, Y, Z, T; };

// p += q (extended coordinates, a = -1: "add-2008-hwcd-3", complete: it also doubles, p += p)
void padd(Pt &p, const Pt &q)
{
	fe a, b, c, d, e, f, g, h, t;
	sub(a, p.Y, p.X); sub(t, q.Y, q.X); mul(a, a, t);
	add(b, p.X, p.Y); add(t, q.X, q.Y); mul(b, b, t);
	mul(c, p.T, q.T); mul(c, c, D2);
	mul(d, p.Z, q.Z); add(d, d, d);
	sub(e, b, a); sub(f, d, c); add(g, d, c); add(h, b, a);
	mul(p.X, e, f); mul(p.Y, h, g); mul(p.Z, g, f); mul(p.T, e, h);
}
void pswap(Pt &p, Pt &q, int b) { cswap(p.X, q.X, b); cswap(p.Y, q.Y, b); cswap(p.Z, q.Z, b); cswap(p.T, q.T, b); }
// p = [s]q (s: 32 bytes little-endian). A ladder: (p, q) = (kQ, (k+1)Q) after each bit, the same work whatever the bit.
void smul(Pt &p, Pt q, const uint8_t s[32])
{
	set1(p.X, 0); set1(p.Y, 1); set1(p.Z, 1); set1(p.T, 0);
	for (int i = 255; i >= 0; i--) {
		const int b = (s[i / 8] >> (i & 7)) & 1;
		pswap(p, q, b);
		padd(q, p);
		Pt p2 = p;
		padd(p, p2);
		pswap(p, q, b);
	}
}
void sbase(Pt &p, const uint8_t s[32])
{
	Pt q;
	set(q.X, BX); set(q.Y, BY); set1(q.Z, 1); mul(q.T, BX, BY);
	smul(p, q, s);
}
void ppack(uint8_t out[32], const Pt &p)
{
	fe zi, x, y;
	inv(zi, p.Z);
	mul(x, p.X, zi);
	mul(y, p.Y, zi);
	pack(out, y);
	out[31] ^= uint8_t(parity(x) << 7);
}
// -A from A's encoding (RFC 8032 5.1.3, then negated); false: not a point, or not canonical
bool unpack_neg(Pt &r, const uint8_t in[32])
{
	fe num, den, den2, den4, den6, t, chk, one, zero;
	set1(one, 1);
	set1(zero, 0);
	set1(r.Z, 1);
	unpack(r.Y, in);
	{
		uint8_t c[32], y[32];
		pack(c, r.Y);
		std::memcpy(y, in, 32);
		y[31] &= 0x7f;
		if (std::memcmp(c, y, 32) != 0) return false;   // y >= p
	}
	sq(num, r.Y);
	mul(den, num, D);
	sub(num, num, one);     // u = y^2 - 1
	add(den, one, den);     // v = d y^2 + 1
	sq(den2, den); sq(den4, den2); mul(den6, den4, den2);
	mul(t, den6, num); mul(t, t, den);   // u v^7
	pow2523(t, t);
	mul(t, t, num); mul(t, t, den); mul(t, t, den); mul(r.X, t, den);   // x = u v^3 (u v^7)^((p-5)/8)
	sq(chk, r.X); mul(chk, chk, den);
	if (!feq(chk, num)) mul(r.X, r.X, SQRTM1);
	sq(chk, r.X); mul(chk, chk, den);
	if (!feq(chk, num)) return false;
	const int sign = in[31] >> 7;
	if (feq(r.X, zero) && sign) return false;
	if (parity(r.X) == sign) sub(r.X, zero, r.X);   // the encoded point's negation
	mul(r.T, r.X, r.Y);
	return true;
}

// ---- scalars mod L

// r = x mod L, x: n bytes little-endian (binary long division: shift in one bit, subtract L when it fits)
void mod_l(uint8_t r[32], const uint8_t *x, size_t n)
{
	uint32_t a[9] = {0};
	auto ge = [&]() {
		if (a[8]) return true;
		for (int i = 7; i >= 0; i--) if (a[i] != L32[i]) return a[i] > L32[i];
		return true;
	};
	for (int bit = int(8 * n) - 1; bit >= 0; bit--) {
		uint32_t c = (x[bit / 8] >> (bit & 7)) & 1;
		for (int i = 0; i < 9; i++) { const uint32_t nc = a[i] >> 31; a[i] = (a[i] << 1) | c; c = nc; }
		if (ge()) {
			int64_t br = 0;
			for (int i = 0; i < 9; i++) {
				const int64_t v = int64_t(a[i]) - (i < 8 ? int64_t(L32[i]) : 0) - br;
				br = v < 0 ? 1 : 0;
				a[i] = uint32_t(v + br * 4294967296LL);
			}
		}
	}
	for (int i = 0; i < 32; i++) r[i] = uint8_t(a[i / 4] >> (8 * (i % 4)));
}
// (r + k * a) mod L; every argument 32 bytes little-endian
void muladd_l(uint8_t out[32], const uint8_t r[32], const uint8_t k[32], const uint8_t a[32])
{
	uint32_t kk[8], aa[8], rr[8];
	for (int i = 0; i < 8; i++) {
		kk[i] = aa[i] = rr[i] = 0;
		for (int j = 0; j < 4; j++) { kk[i] |= uint32_t(k[4 * i + j]) << (8 * j); aa[i] |= uint32_t(a[4 * i + j]) << (8 * j); rr[i] |= uint32_t(r[4 * i + j]) << (8 * j); }
	}
	uint64_t p[17] = {0};
	for (int i = 0; i < 8; i++) {
		uint64_t c = 0;
		for (int j = 0; j < 8; j++) {
			const uint64_t t = uint64_t(kk[i]) * aa[j] + p[i + j] + c;
			p[i + j] = t & 0xffffffffu;
			c = t >> 32;
		}
		p[i + 8] += c;
	}
	uint64_t c = 0;
	for (int i = 0; i < 17; i++) {
		const uint64_t t = p[i] + (i < 8 ? rr[i] : 0) + c;
		p[i] = t & 0xffffffffu;
		c = t >> 32;
	}
	uint8_t x[68];
	for (int i = 0; i < 68; i++) x[i] = uint8_t(p[i / 4] >> (8 * (i % 4)));
	mod_l(out, x, sizeof x);
}
bool lt_l(const uint8_t s[32])
{
	for (int i = 7; i >= 0; i--) {
		uint32_t v = 0;
		for (int j = 0; j < 4; j++) v |= uint32_t(s[4 * i + j]) << (8 * j);
		if (v != L32[i]) return v < L32[i];
	}
	return false;
}

std::array<uint8_t, 64> h512(const uint8_t *a, size_t an, const uint8_t *b, size_t bn, const uint8_t *c = nullptr, size_t cn = 0)
{
	Sha512 s;
	s.update(a, an);
	s.update(b, bn);
	if (c) s.update(c, cn);
	return s.digest();
}
std::array<uint8_t, 64> expand(const Seed &seed)
{
	Sha512 s;
	s.update(seed.data(), seed.size());
	std::array<uint8_t, 64> h = s.digest();
	h[0] &= 248; h[31] &= 127; h[31] |= 64;
	return h;
}

}  // namespace

Pub public_key(const Seed &seed)
{
	std::array<uint8_t, 64> h = expand(seed);
	Pt p;
	sbase(p, h.data());
	Pub out;
	ppack(out.data(), p);
	std::memset(h.data(), 0, h.size());
	return out;
}

Sig sign(const Seed &seed, const Pub &pub, const uint8_t *msg, size_t n)
{
	std::array<uint8_t, 64> h = expand(seed);
	const std::array<uint8_t, 64> rh = h512(h.data() + 32, 32, msg, n);
	uint8_t r[32];
	mod_l(r, rh.data(), 64);
	Pt R;
	sbase(R, r);
	Sig sig;
	ppack(sig.data(), R);
	const std::array<uint8_t, 64> kh = h512(sig.data(), 32, pub.data(), 32, msg, n);
	uint8_t k[32];
	mod_l(k, kh.data(), 64);
	muladd_l(sig.data() + 32, r, k, h.data());
	std::memset(h.data(), 0, h.size());
	std::memset(r, 0, sizeof r);
	return sig;
}

bool verify(const Pub &pub, const uint8_t *msg, size_t n, const Sig &sig)
{
	if (!lt_l(sig.data() + 32)) return false;
	Pt A;
	if (!unpack_neg(A, pub.data())) return false;
	const std::array<uint8_t, 64> kh = h512(sig.data(), 32, pub.data(), 32, msg, n);
	uint8_t k[32];
	mod_l(k, kh.data(), 64);
	Pt P, Q;
	smul(P, A, k);               // [k](-A)
	sbase(Q, sig.data() + 32);   // [S]B
	padd(P, Q);
	uint8_t chk[32];
	ppack(chk, P);
	return std::memcmp(chk, sig.data(), 32) == 0;
}

}  // namespace ed25519
}  // namespace hfsync
