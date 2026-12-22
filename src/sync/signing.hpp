// signing.hpp: the build's tier for what goes out over the air (docs/md/signing.md). Three tiers, chosen at build time:
//
//   ./configure                      (the default, --no-encryption) nothing sent over a radio transport is signed or
//                                    encrypted: node records, aliases, bundles (mail, messages, files, receipts, forms),
//                                    the space-weather bulletin and soundings go out UNSIGNED, explicitly marked so,
//                                    and whatever arrives is taken without checking a signature
//   ./configure --enable-signing     SIGNUM_SIGNING: all of those are signed (Ed25519 by the node key) and checked, as
//                                    before; nothing on the air is encrypted
//   ./configure --enable-encryption  SIGNUM_SIGNING and SIGNUM_CRYPTO: signing as above, plus encryption on the air
//                                    (docs/md/encryption.md)
//
// Every tier encrypts its INTERNET links (the TCP transport's `internet` mode, Noise, src/transport/tcp.hpp): what
// crosses the internet is not governed by the amateur rules, and it is never in clear.
//
// What is defined here is compiled in the program's objects (signing.cpp, with the build's defines), so a header that
// includes this file behaves the same in every object and in the test programs.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <string>

namespace hfsync {
namespace signing {

// This build signs what it sends and checks what it receives (SIGNUM_SIGNING: --enable-signing, --enable-encryption)
bool built();
// "unsigned", "signing" or "encryption": the build's tier, for --version, the API's hello and the GUI
const char *tier();

// A SIGNING build's policy for an object that arrives with no signature (an unsigned build's, or an older version's):
// accepted and marked unverified (the default), or refused (--unsigned refuse; settings file `unsigned = refuse`).
// An unsigned build has no policy: it checks nothing, so it refuses nothing for want of a signature.
// Whatever the policy, an unsigned object never replaces what a signed one established (a node record of a station
// whose key was pinned from a signed record, docs/md/signing.md "Mixed networks").
bool refuse_unsigned();
void set_refuse_unsigned(bool on);

// The sentence for a refusal or a feature this build does not have: "... needs a build with signing (./configure
// --enable-signing): this build signs nothing it sends over the air"
std::string needs_signing(const std::string &what);

}  // namespace signing
}  // namespace hfsync
