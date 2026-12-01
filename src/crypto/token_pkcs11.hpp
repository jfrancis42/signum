// token_pkcs11.hpp: the real hardware-token backend for crypto/token.hpp — the station's X25519 static key held
// in a device (a YubiKey) reached through a PKCS#11 module (opensc's opensc-pkcs11.so, or scute for an OpenPGP
// applet). The module is dlopen'd at RUNTIME, so Signum needs no PKCS#11 library to build (only the vendored
// header pkcs11.h) and no module to run without a token. The private scalar never leaves the device: only the
// public key and the ECDH result cross the boundary (CKM_ECDH1_DERIVE on a CKK_EC_MONTGOMERY key).
//
// HARDWARE-UNVERIFIED as shipped (built and reviewed, not yet run against a device — see the 1.7.0 sign-off
// checklist). The exact encoding of the peer public value for CKM_ECDH1_DERIVE and of CKA_EC_POINT can vary by
// module; both are handled here with the common forms and are the first things to confirm on real hardware.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include <memory>
#include <string>

#include "token.hpp"

namespace signum::crypto {

// spec forms (what --key-token takes after "pkcs11:"):
//   pkcs11:/path/to/module.so
//   pkcs11:/path/to/module.so?serial=<token serial>&id=<key id hex>&label=<key label>
// serial picks one token among several readers; id/label pick one key among several on the token. All optional.
struct Pkcs11Spec {
	std::string module;                  // the .so path (required)
	std::string serial, id_hex, label;   // optional selectors
	static Pkcs11Spec parse(const std::string &after_pkcs11);   // the text after "pkcs11:"
};

// Open a PKCS#11 token for the static key. On success *out holds a ready-to-unlock Token; else "" stays in err.
// present()/ready() reflect the live device; unlock(pin) logs in (CKU_USER); is_duress() is always false (the
// duress phrase is a Signum-level secret handled above this layer, not a device feature).
std::string make_pkcs11_token(const Pkcs11Spec &spec, std::unique_ptr<Token> &out);

}  // namespace signum::crypto
