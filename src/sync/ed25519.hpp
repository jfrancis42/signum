// ed25519.hpp: SHA-512 (FIPS 180-4) and Ed25519 signatures (RFC 8032), self-contained: the default build has no
// OpenSSL (Makefile: CRYPTO = no), and node records (nodes.hpp) are signed in every build. Written from the two
// specifications; checked against RFC 8032's test vectors and against OpenSSL / Python's `cryptography` in
// tests/nodes_test.cpp. Signing is not meant to be fast (a node signs a record a day); it is constant-time in the
// secret scalar (a conditional-swap ladder), verification need not be.
//
// A signature is public and hides nothing: legal over amateur radio (it proves who wrote a record; it does not
// obscure what the record says).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace hfsync {

class Sha512 {
public:
	Sha512();
	void update(const uint8_t *p, size_t n);
	void update(const std::string &s) { update(reinterpret_cast<const uint8_t *>(s.data()), s.size()); }
	std::array<uint8_t, 64> digest();     // (once)
private:
	uint64_t h_[8];
	uint8_t buf_[128];
	size_t fill_ = 0;
	uint64_t total_ = 0;                   // bytes (a message under 2^61 bytes)
	void block(const uint8_t *p);
};

namespace ed25519 {

using Seed = std::array<uint8_t, 32>;      // the private key (RFC 8032's 32-byte secret)
using Pub = std::array<uint8_t, 32>;
using Sig = std::array<uint8_t, 64>;

Pub public_key(const Seed &seed);
Sig sign(const Seed &seed, const Pub &pub, const uint8_t *msg, size_t n);
bool verify(const Pub &pub, const uint8_t *msg, size_t n, const Sig &sig);

inline Sig sign(const Seed &seed, const Pub &pub, const std::string &m) { return sign(seed, pub, reinterpret_cast<const uint8_t *>(m.data()), m.size()); }
inline bool verify(const Pub &pub, const std::string &m, const Sig &sig) { return verify(pub, reinterpret_cast<const uint8_t *>(m.data()), m.size(), sig); }

}  // namespace ed25519
}  // namespace hfsync
