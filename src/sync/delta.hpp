// delta.hpp: edits as deltas (hf_sync/delta.py). A changed file is described as copies from the version the
// receiver already has plus new bytes:
//     'C' offset length   copy from the old file     'L' length bytes   literal new bytes
// with unsigned LEB128 numbers. The receiver verifies the reconstructed file by its hash, so make() only has
// to produce a *correct* delta (it need not match Python's bytes); apply() must decode the encoding exactly.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace hfsync {
namespace delta {

constexpr uint32_t MOD = 1u << 16;

inline void uv(std::string &out, uint64_t n)
{
	for (;;) { unsigned b = n & 0x7F; n >>= 7; if (n) out.push_back(char(b | 0x80)); else { out.push_back(char(b)); return; } }
}
// false on a number that runs past the end (or past 64 bits): a malformed delta
inline bool rv(const std::string &buf, size_t &i, uint64_t &n)
{
	n = 0;
	for (int sh = 0; sh < 64; sh += 7) {
		if (i >= buf.size()) return false;
		const unsigned b = (unsigned char)buf[i++];
		n |= uint64_t(b & 0x7F) << sh;
		if (!(b & 0x80)) return true;
	}
	return false;
}

// Reconstruct new from old + delta. false on a malformed delta.
inline bool apply(const std::string &old, const std::string &delta, std::string &out)
{
	out.clear();
	size_t i = 0;
	while (i < delta.size()) {
		const char k = delta[i++];
		if (k == 'C') {
			uint64_t off, ln;
			if (!rv(delta, i, off) || !rv(delta, i, ln) || off > old.size() || ln > old.size() - off) return false;
			out.append(old, size_t(off), size_t(ln));
		} else if (k == 'L') {
			uint64_t ln;
			if (!rv(delta, i, ln) || ln > delta.size() - i) return false;
			out.append(delta, i, size_t(ln));
			i += size_t(ln);
		} else return false;
	}
	return true;
}

inline int block_size(size_t old_len) { return std::max(32, std::min(4096, int(std::sqrt(double(std::max<size_t>(old_len, 1)))))); }

inline uint32_t weak(const unsigned char *p, int B)
{
	uint32_t a = 0, b = 0;
	for (int j = 0; j < B; j++) { a += p[j]; b += uint32_t(B - j) * p[j]; }
	return (a % MOD) | ((b % MOD) << 16);
}

struct Op { char kind; size_t a; size_t len; };   // C: a=offset in old; L: a=start in new

inline void merge_push(std::vector<Op> &out, const Op &op)
{
	if (op.len == 0) return;
	if (!out.empty() && out.back().kind == op.kind && out.back().a + out.back().len == op.a) out.back().len += op.len;
	else out.push_back(op);
}

inline void middle(const std::string &old, const std::string &nw, size_t o0, size_t o1, size_t n0, size_t n1, std::vector<Op> &ops)
{
	const int B = block_size(o1 - o0);
	if (o1 - o0 < size_t(B) || n1 - n0 < size_t(B)) { ops.push_back({'L', n0, n1 - n0}); return; }
	const unsigned char *O = reinterpret_cast<const unsigned char *>(old.data());
	const unsigned char *N = reinterpret_cast<const unsigned char *>(nw.data());
	std::unordered_map<uint32_t, std::vector<size_t>> index;
	for (size_t off = o0; off + size_t(B) <= o1; off += size_t(B)) index[weak(O + off, B)].push_back(off);
	size_t i = n0, lit = n0;
	uint32_t a = 0, b = 0;
	for (int j = 0; j < B; j++) { a += N[i + j]; b += uint32_t(B - j) * N[i + j]; }
	a %= MOD; b %= MOD;
	while (i + size_t(B) <= n1) {
		const uint32_t w = a | (b << 16);
		long hit = -1;
		auto it = index.find(w);
		if (it != index.end())
			for (size_t off : it->second)
				if (old.compare(off, size_t(B), nw, i, size_t(B)) == 0) { hit = long(off); break; }
		if (hit >= 0) {
			if (lit < i) ops.push_back({'L', lit, i - lit});
			size_t ln = size_t(B);
			while (size_t(hit) + ln < o1 && i + ln < n1 && O[size_t(hit) + ln] == N[i + ln]) ln++;
			ops.push_back({'C', size_t(hit), ln});
			i += ln; lit = i;
			if (i + size_t(B) > n1) break;
			a = b = 0;
			for (int j = 0; j < B; j++) { a += N[i + j]; b += uint32_t(B - j) * N[i + j]; }
			a %= MOD; b %= MOD;
			continue;
		}
		if (i + size_t(B) >= n1) break;
		const uint32_t out_c = N[i], in_c = N[i + B];
		a = (a + MOD - out_c % MOD + in_c) % MOD;
		b = (b + (MOD - (uint32_t(B) * out_c) % MOD) % MOD + a) % MOD;
		i++;
	}
	if (lit < n1) ops.push_back({'L', lit, n1 - lit});
}

inline std::string make(const std::string &old, const std::string &nw)
{
	std::vector<Op> ops;
	const size_t m = std::min(old.size(), nw.size());
	size_t n_pre = 0;
	while (n_pre < m && old[n_pre] == nw[n_pre]) n_pre++;
	size_t n_suf = 0;
	while (n_suf < m - n_pre && old[old.size() - 1 - n_suf] == nw[nw.size() - 1 - n_suf]) n_suf++;
	if (n_pre) ops.push_back({'C', 0, n_pre});
	middle(old, nw, n_pre, old.size() - n_suf, n_pre, nw.size() - n_suf, ops);
	if (n_suf) ops.push_back({'C', old.size() - n_suf, n_suf});
	std::vector<Op> merged;
	for (const Op &op : ops) merge_push(merged, op);
	std::string out;
	for (const Op &op : merged) {
		if (op.kind == 'C') { out.push_back('C'); uv(out, op.a); uv(out, op.len); }
		else { out.push_back('L'); uv(out, op.len); out.append(nw, op.a, op.len); }
	}
	return out;
}

}  // namespace delta
}  // namespace hfsync
