// signing.hpp: what this station signs and encrypts on the air (docs/md/signing.md). Two layers:
//
// WHAT THE BUILD CAN DO (chosen at build time, the tier):
//   ./configure                      (--no-encryption) nothing can be signed or encrypted on the air
//   ./configure --enable-signing     SIGNUM_SIGNING: records, aliases, bundles, bulletins and soundings can be signed
//                                    (Ed25519 by the node key) and checked; nothing on the air can be encrypted
//   ./configure --enable-encryption  SIGNUM_SIGNING and SIGNUM_CRYPTO: signing as above, plus encryption on the air
//                                    (docs/md/encryption.md). The release packages are built so since 3.0.0-pre5
//
// WHAT THE STATION DOES (chosen at run time, THE SWITCH): --encryption off|signing|verify|on|otp (settings file
// `encryption = ...`, console CRYPTO OFF|SIGNING|VERIFY|ON|OTP, the GUI's Encryption card). The default is OFF in every
// build: a station with the switch off sends everything UNSIGNED, explicitly marked so, and takes whatever arrives
// without checking a signature, exactly as a build without signing does. Any other value signs and checks; verify, on
// and otp also protect the link (docs/md/encryption.md). A build takes only the values it can do (levels()).
//
// Every build encrypts its INTERNET links (the TCP transport's `internet` mode, Noise, src/transport/tcp.hpp): what
// crosses the internet is not governed by the amateur rules, and it is never in clear. The switch does not change that.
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

// ---- what the build can do --------------------------------------------------------------------------------------
// The build can sign (SIGNUM_SIGNING: --enable-signing, --enable-encryption)
bool capable();
// The build has Signum's encryption (SIGNUM_CRYPTO: --enable-encryption). In the comms profile (no HF modem) that is the
// keys, rosters and the readiness check; encryption on the air is the modem's, so the comms switch stops at signing.
bool can_encrypt();
// Encryption on the air between two Signums can be switched on (an encryption build with the HF modem)
bool air_encryption();
// Post-quantum (hybrid X25519 + ML-KEM-768) compiled in (SIGNUM_PQC), and the linked libcrypto really has ML-KEM-768
bool pqc_built();
bool pqc_works();
// "unsigned", "signing" or "encryption": the build's tier (what it CAN do), for --version, the API's hello and the GUI
const char *tier();
// "OpenSSL 3.5.10 1 Dec 2026 (statically linked)": the libcrypto this program runs with
std::string openssl_version();

// ---- what the station does: the switch --------------------------------------------------------------------------
// This station signs what it sends and checks what it receives NOW: the build can sign and the switch is not off. (The
// historic name: before 3.0.0-pre5 this was decided at build time. Every caller means "signing is in force".)
bool built();
inline bool on() { return built(); }
// The switch: "off" (the default), "signing", "verify", "on" or "otp"
std::string level();
// Set it ("" = off). The caller checked level_refusal() first; an unknown value is taken as off.
void set_level(const std::string &v);
// The values this build takes, "off|signing|verify|on|otp" (an encryption build with a modem), "off|signing" (signing,
// or the comms profile), "off" (a build without signing)
const char *levels();
// "" when this build can take `v`, else the sentence why not
std::string level_refusal(const std::string &v);
// The one-line description of the switch now, for the log, CRYPTO STATUS and --version
std::string level_text();

// A SIGNING station's policy for an object that arrives with no signature (an unsigned station's, an older version's):
// accepted and marked unverified (the default), or refused (--unsigned refuse; settings file `unsigned = refuse`).
// A station with signing off has no policy: it checks nothing, so it refuses nothing for want of a signature.
// Whatever the policy, an unsigned object never replaces what a signed one established (a node record of a station
// whose key was pinned from a signed record, docs/md/signing.md "Mixed networks").
bool refuse_unsigned();
void set_refuse_unsigned(bool on);

// The sentence for a refusal of something only a signature can do: "... needs signing switched on (--encryption
// signing, ...)" when the build can sign, else "... needs a build with signing (./configure --enable-signing) ..."
std::string needs_signing(const std::string &what);

}  // namespace signing
}  // namespace hfsync
