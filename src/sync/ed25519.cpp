// ed25519.cpp: Ed25519 through OpenSSL's EVP (ed25519.hpp). One-shot EVP_DigestSign / EVP_DigestVerify with no digest
// (Ed25519 hashes internally, "PureEdDSA"); OpenSSL refuses a non-canonical S (S >= L) and small-order keys.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "ed25519.hpp"

#include <openssl/evp.h>

#include <memory>

namespace hfsync {
namespace ed25519 {

namespace {
struct PkeyFree { void operator()(EVP_PKEY *k) const { EVP_PKEY_free(k); } };
struct MdFree { void operator()(EVP_MD_CTX *c) const { EVP_MD_CTX_free(c); } };
using Pkey = std::unique_ptr<EVP_PKEY, PkeyFree>;
using MdCtx = std::unique_ptr<EVP_MD_CTX, MdFree>;

Pkey secret(const Seed &s) { return Pkey(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, s.data(), s.size())); }
}  // namespace

Pub public_key(const Seed &seed)
{
	Pub p{};
	Pkey k = secret(seed);
	size_t n = p.size();
	if (!k || EVP_PKEY_get_raw_public_key(k.get(), p.data(), &n) != 1 || n != p.size()) p.fill(0);
	return p;
}

Sig sign(const Seed &seed, const Pub &pub, const uint8_t *msg, size_t n)
{
	(void)pub;
	Sig g{};
	Pkey k = secret(seed);
	MdCtx c(EVP_MD_CTX_new());
	size_t len = g.size();
	if (!k || !c || EVP_DigestSignInit(c.get(), nullptr, nullptr, nullptr, k.get()) != 1 || EVP_DigestSign(c.get(), g.data(), &len, msg, n) != 1 || len != g.size())
		g.fill(0);
	return g;
}

bool verify(const Pub &pub, const uint8_t *msg, size_t n, const Sig &sig)
{
	Pkey k(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pub.data(), pub.size()));
	MdCtx c(EVP_MD_CTX_new());
	return k && c && EVP_DigestVerifyInit(c.get(), nullptr, nullptr, nullptr, k.get()) == 1 && EVP_DigestVerify(c.get(), sig.data(), sig.size(), msg, n) == 1;
}

}  // namespace ed25519
}  // namespace hfsync
