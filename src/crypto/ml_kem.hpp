// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// ml_kem.hpp: ML-KEM-768 (FIPS 203, "Kyber") key encapsulation, on top of OpenSSL's libcrypto
// (EVP_PKEY, provider "ML-KEM-768"; needs OpenSSL 3.5 or later). This is the post-quantum half of
// Signum's HYBRID, confidentiality-only encryption: the 32-byte ML-KEM shared secret is mixed into the
// Noise chaining key ALONGSIDE the classical X25519 output (crypto/noise.hpp mix_key), so the link is
// secure if EITHER primitive holds — the defence against harvest-now-decrypt-later over HF. X25519
// still carries authentication; ML-KEM adds no authentication (no post-quantum signatures).
//
// Built only with --enable-pqc (SIGNUM_PQC, which implies SIGNUM_CRYPTO). A normal build, and a plain
// --enable-encryption build, contain none of this. See wip/pqc-roadmap.md and wip/pqc-noise-wiring.md.
//
// Host layer only (allocates, and uses the OpenSSL provider): never in src/modem.
#pragma once
#ifdef SIGNUM_PQC
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace signum::crypto {

using Bytes = std::vector<uint8_t>;   // as in noise.hpp (which includes this file: no include back)
using Key32 = std::array<uint8_t, 32>;

// Fixed by the ML-KEM-768 parameter set (FIPS 203). The private key is the EXPANDED form OpenSSL
// serialises by default (not the 64-byte seed); decaps re-imports exactly these bytes.
constexpr size_t kMlKemPubLen  = 1184;
constexpr size_t kMlKemPrivLen = 2400;
constexpr size_t kMlKemCtLen   = 1088;
constexpr size_t kMlKemSsLen   = 32;     // == sizeof(Key32), so it drops straight into mix_key

// A fresh ephemeral ML-KEM keypair. pub is kMlKemPubLen bytes, priv is kMlKemPrivLen bytes.
// false: OpenSSL refused or the provider is missing (both wiped). priv is secret: wipe it after use.
bool ml_kem_keygen(Bytes &pub, Bytes &priv);

// Encapsulate to a peer public key: fills ct (kMlKemCtLen) and the shared secret ss (32 B).
// false: pub is the wrong length or OpenSSL refused (ss wiped).
bool ml_kem_encaps(const Bytes &pub, Bytes &ct, Key32 &ss);

// Decapsulate with our private key: fills the shared secret ss (32 B). ML-KEM uses IMPLICIT rejection,
// so a tampered or wrong ct does not error here — it yields a DIFFERENT secret, and the handshake then
// fails at the Noise authentication tag. false only on a malformed input or an OpenSSL failure (ss wiped).
bool ml_kem_decaps(const Bytes &priv, const Bytes &ct, Key32 &ss);

}  // namespace signum::crypto
#endif  // SIGNUM_PQC
