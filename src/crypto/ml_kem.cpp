// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of ml_kem.hpp (out of the header, so that they build in parallel), on OpenSSL's
// EVP_PKEY ML-KEM-768 provider. Compiles to nothing unless SIGNUM_PQC is defined.
#ifdef SIGNUM_PQC
#include "noise.hpp"   // wipe(); includes ml_kem.hpp

#include <openssl/core_names.h>
#include <openssl/evp.h>

#include <memory>

namespace signum::crypto {

namespace {
constexpr const char *kAlg = "ML-KEM-768";
struct PkeyDel { void operator()(EVP_PKEY *p) const { EVP_PKEY_free(p); } };
struct CtxDel { void operator()(EVP_PKEY_CTX *c) const { EVP_PKEY_CTX_free(c); } };
using Pkey = std::unique_ptr<EVP_PKEY, PkeyDel>;
using Ctx = std::unique_ptr<EVP_PKEY_CTX, CtxDel>;

// Import a raw ML-KEM key (public-only, or an expanded keypair) into an EVP_PKEY.
Pkey import_key(const char *param, const uint8_t *data, size_t len, int selection)
{
	Ctx c(EVP_PKEY_CTX_new_from_name(nullptr, kAlg, nullptr));
	if (!c || EVP_PKEY_fromdata_init(c.get()) <= 0) return nullptr;
	OSSL_PARAM params[2] = {
	    OSSL_PARAM_construct_octet_string(const_cast<char *>(param), const_cast<uint8_t *>(data), len),
	    OSSL_PARAM_construct_end()};
	EVP_PKEY *k = nullptr;
	if (EVP_PKEY_fromdata(c.get(), &k, selection, params) <= 0) return nullptr;
	return Pkey(k);
}
}  // namespace

bool ml_kem_keygen(Bytes &pub, Bytes &priv)
{
	pub.clear();
	priv.clear();
	Ctx g(EVP_PKEY_CTX_new_from_name(nullptr, kAlg, nullptr));
	if (!g || EVP_PKEY_keygen_init(g.get()) <= 0) return false;
	EVP_PKEY *raw = nullptr;
	if (EVP_PKEY_keygen(g.get(), &raw) <= 0) return false;
	Pkey kp(raw);

	size_t pl = 0, ql = 0;
	if (EVP_PKEY_get_octet_string_param(kp.get(), OSSL_PKEY_PARAM_PRIV_KEY, nullptr, 0, &pl) <= 0 ||
	    EVP_PKEY_get_octet_string_param(kp.get(), OSSL_PKEY_PARAM_PUB_KEY, nullptr, 0, &ql) <= 0 ||
	    pl != kMlKemPrivLen || ql != kMlKemPubLen)
		return false;
	priv.resize(kMlKemPrivLen);
	pub.resize(kMlKemPubLen);
	if (EVP_PKEY_get_octet_string_param(kp.get(), OSSL_PKEY_PARAM_PRIV_KEY, priv.data(), priv.size(), &pl) <= 0 ||
	    EVP_PKEY_get_octet_string_param(kp.get(), OSSL_PKEY_PARAM_PUB_KEY, pub.data(), pub.size(), &ql) <= 0 ||
	    pl != kMlKemPrivLen || ql != kMlKemPubLen) {
		wipe(priv.data(), priv.size());
		priv.clear();
		pub.clear();
		return false;
	}
	return true;
}

bool ml_kem_encaps(const Bytes &pub, Bytes &ct, Key32 &ss)
{
	ct.clear();
	ss.fill(0);
	if (pub.size() != kMlKemPubLen) return false;
	Pkey pk = import_key(OSSL_PKEY_PARAM_PUB_KEY, pub.data(), pub.size(), EVP_PKEY_PUBLIC_KEY);
	if (!pk) return false;
	Ctx c(EVP_PKEY_CTX_new_from_pkey(nullptr, pk.get(), nullptr));
	if (!c || EVP_PKEY_encapsulate_init(c.get(), nullptr) <= 0) return false;
	size_t ctl = 0, ssl = 0;
	if (EVP_PKEY_encapsulate(c.get(), nullptr, &ctl, nullptr, &ssl) <= 0 ||
	    ctl != kMlKemCtLen || ssl != kMlKemSsLen)
		return false;
	ct.resize(kMlKemCtLen);
	if (EVP_PKEY_encapsulate(c.get(), ct.data(), &ctl, ss.data(), &ssl) <= 0 ||
	    ctl != kMlKemCtLen || ssl != kMlKemSsLen) {
		wipe(ss.data(), ss.size());
		ss.fill(0);
		ct.clear();
		return false;
	}
	return true;
}

bool ml_kem_decaps(const Bytes &priv, const Bytes &ct, Key32 &ss)
{
	ss.fill(0);
	if (priv.size() != kMlKemPrivLen || ct.size() != kMlKemCtLen) return false;
	Pkey pk = import_key(OSSL_PKEY_PARAM_PRIV_KEY, priv.data(), priv.size(), EVP_PKEY_KEYPAIR);
	if (!pk) return false;
	Ctx c(EVP_PKEY_CTX_new_from_pkey(nullptr, pk.get(), nullptr));
	if (!c || EVP_PKEY_decapsulate_init(c.get(), nullptr) <= 0) return false;
	size_t ssl = ss.size();
	if (EVP_PKEY_decapsulate(c.get(), ss.data(), &ssl, ct.data(), ct.size()) <= 0 || ssl != kMlKemSsLen) {
		wipe(ss.data(), ss.size());
		ss.fill(0);
		return false;
	}
	return true;
}

}  // namespace signum::crypto
#endif  // SIGNUM_PQC
