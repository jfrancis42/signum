// ed25519.hpp: Ed25519 signatures (RFC 8032) for node records (nodes.hpp), through OpenSSL 3's EVP interface. Every
// build links libcrypto (the TCP transports, src/transport/), so the self-written Ed25519 and SHA-512 that stood here
// while the default build had no OpenSSL are gone. Same algorithm, same bytes: records signed before still verify.
// Checked against RFC 8032's test vectors and against Python's `cryptography` in tests/nodes_test.cpp.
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
namespace ed25519 {

using Seed = std::array<uint8_t, 32>;      // the private key (RFC 8032's 32-byte secret)
using Pub = std::array<uint8_t, 32>;
using Sig = std::array<uint8_t, 64>;

// (A failure inside OpenSSL, which does not happen with well-formed 32-byte keys, gives an all-zero key or
// signature: neither verifies.)
Pub public_key(const Seed &seed);
Sig sign(const Seed &seed, const Pub &pub, const uint8_t *msg, size_t n);   // (pub: kept for the callers; derived again)
bool verify(const Pub &pub, const uint8_t *msg, size_t n, const Sig &sig);

inline Sig sign(const Seed &seed, const Pub &pub, const std::string &m) { return sign(seed, pub, reinterpret_cast<const uint8_t *>(m.data()), m.size()); }
inline bool verify(const Pub &pub, const std::string &m, const Sig &sig) { return verify(pub, reinterpret_cast<const uint8_t *>(m.data()), m.size(), sig); }

}  // namespace ed25519
}  // namespace hfsync
