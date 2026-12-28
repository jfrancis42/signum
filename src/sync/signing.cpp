// signing.cpp: what the build can do and the run-time switch (signing.hpp, docs/md/signing.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "signing.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <atomic>
#include <mutex>

namespace hfsync {
namespace signing {

namespace {
std::atomic<bool> g_refuse{false};
std::atomic<bool> g_on{false};      // the switch is not off (and the build can sign)
std::mutex g_m;
std::string g_level = "off";
}

bool capable()
{
#ifdef SIGNUM_SIGNING
	return true;
#else
	return false;
#endif
}

bool can_encrypt()
{
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
	return true;
#else
	return false;
#endif
}

bool air_encryption()
{
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO) && !defined(SIGNUM_NO_MODEM)
	return true;
#else
	return false;
#endif
}

bool pqc_built()
{
#ifdef SIGNUM_PQC
	return true;
#else
	return false;
#endif
}

bool pqc_works()
{
	// (asked of the libcrypto actually linked: a build against OpenSSL 3.5 run with an older shared libcrypto has none)
	EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_from_name(nullptr, "ML-KEM-768", nullptr);
	const bool ok = c && EVP_PKEY_keygen_init(c) == 1;
	EVP_PKEY_CTX_free(c);
	return ok;
}

const char *tier()
{
	return can_encrypt() ? "encryption" : capable() ? "signing" : "unsigned";
}

std::string openssl_version()
{
	std::string v = OpenSSL_version(OPENSSL_VERSION);
#ifdef SIGNUM_OPENSSL_STATIC
	v += " (statically linked)";
#endif
	return v;
}

bool built() { return capable() && g_on.load(); }

std::string level()
{
	std::lock_guard<std::mutex> l(g_m);
	return g_level;
}

void set_level(const std::string &v)
{
	const std::string x = v.empty() || !level_refusal(v).empty() ? "off" : v;
	std::lock_guard<std::mutex> l(g_m);
	g_level = x;
	g_on = x != "off";
}

const char *levels()
{
	// (signum-comms with encryption: on and verify protect its links over the external modems, Signum's payload encryption;
	// otp is Signum's own HF link's, which it does not have)
	return air_encryption() ? "off|signing|verify|on|otp" : can_encrypt() ? "off|signing|verify|on" : capable() ? "off|signing" : "off";
}

std::string level_refusal(const std::string &v)
{
	if (v == "off" || v.empty()) return "";
	if (v != "signing" && v != "verify" && v != "on" && v != "otp") return "--encryption: off, signing, verify, on or otp (docs/md/signing.md)";
	if (!capable())
		return "--encryption " + v + ": this build can neither sign nor encrypt (it was made with ./configure --no-encryption); the release "
		       "packages since 3.0.0-pre5 have both built in (docs/md/install.md)";
	if (v == "signing" || air_encryption()) return "";
	if (can_encrypt() && (v == "on" || v == "verify")) return "";   // signum-comms: Signum's payload encryption over the external modems
	if (can_encrypt())
		return "--encryption " + v + ": one-time-pad encryption runs on Signum's own HF link, which signum-comms does not have: this package "
		       "takes off, signing, verify and on (payload encryption over its external modems; docs/md/encryption.md)";
	return "--encryption " + v + ": this build signs but cannot encrypt (./configure --enable-signing); --encryption signing turns signing on";
}

std::string level_text()
{
	const std::string l = level();
	if (!capable()) return "this build signs and encrypts nothing on the air";
	if (l == "off")
		return std::string("the switch is OFF: nothing is signed or encrypted on the air (") +
		       (can_encrypt() ? "signing and encryption are built in" : "signing is built in") + "; --encryption signing" + (can_encrypt() ? "|verify|on" : "") + " turns it on)";
	if (l == "signing") return "signing ON: records, aliases, bundles, bulletins and soundings are signed and checked; nothing on the air is encrypted";
	if (l == "verify") return std::string("signing ON and the identity check (verify) on links to other Signums") + (air_encryption() ? "" : " over the external modems") + "; nothing on the air is encrypted";
	if (l == "otp") return "signing ON and one-time-pad encryption on links to other Signums (Signum's own HF link only: none over an external modem)";
	return std::string("signing ON and encryption ON on links to other Signums") + (air_encryption() ? " (Signum's own link; the external modems: the modem's own or Signum's payload encryption)" : " over the external modems (the modem's own, or Signum's payload encryption)");
}

bool refuse_unsigned() { return built() && g_refuse.load(); }
void set_refuse_unsigned(bool on) { g_refuse = on; }

std::string needs_signing(const std::string &what)
{
	if (capable())
		return what + " needs signing switched on (--encryption signing, console CRYPTO SIGNING, or the GUI's Encryption card): "
		              "signing is off, so this station signs nothing it sends over the air";
	return what + " needs a build with signing (./configure --enable-signing): this build signs nothing it sends over the air";
}

}  // namespace signing
}  // namespace hfsync
