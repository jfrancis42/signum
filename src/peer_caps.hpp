// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// peer_caps.hpp: the Signum peer capability record. It
// travels as a system-information sequence of the P1/P2/P3 byte stream with the unassigned function
// code 'X' (0x1C 'X' body 0x20): the reference unit skips such a sequence silently, our SI layer hands
// it to the host layer (compress.hpp SiFilter, P2Station::take_si/send_si). Sent on P2/P3 links only.
// The peer marker (peer_id.hpp) is this record with the product and version only; the protection
// layer (built without SIGNUM_NO_CRYPTO) adds its fields. This file is in every build.
//
// Body (after the 'X'): "FE" + the record format version (one digit, now 1) + fields, each ';' + a tag
// letter + its value. Characters 0x21-0x7E only, never ';' inside a value, never a space, 0x1C-0x1E or
// 0x7F+; at most kCapsMaxBody characters. Unknown tags are skipped; a record with a higher format digit
// is read the same way (a new format keeps the tags it does not change). Tags of format 1:
//   p  product ("Signum")
//   v  software version ("0.5.0"): for the log, never a switch
//   e  encryption: the protocol versions this station will run, comma-separated ("1"); present only
//      while encryption is on
//   a  identity verification without encryption ("verify"): the protocol versions this station will
//      run ("1"); present only while verify is on (0.5.2 and later; older Signums skip it)
//   o  one-time-pad encryption ("otp"): the protocol versions this station will run ("1"); present only
//      while OTP is on (1.6.0 and later). The pad itself is agreed in the handshake, not advertised here
//   s  "1": this station asks for an authentication tag on every record (verify mode only)
//   Q  "1": this station REQUIRES post-quantum encryption (hybrid ML-KEM-768 mixed with X25519,
//      confidentiality only). The link ENDS unless the peer also sends Q and both run encryption; it is
//      never weakened to non-PQC (1.8.0 and later; older Signums skip the tag, so a PQC-required station
//      ends the link with them)
//   k  "s" when this station has a static key pair (for IK / XX)
//   q  the id of the pre-shared key it would use for this peer, when it has one
//   c  compression for the encryption layer's records, in this station's order of preference,
//      comma-separated: "zen1" = zstd with the dictionary en1; "none" is always possible. On a plain
//      (unencrypted) link the method is "zen2" (2.10.0): the same zstd + en1, but the link starts plain and
//      each direction switches at an 'FZ1' system sequence sent once the other's record has arrived
//   g  GQTor: the GQTor mode-IDs this station supports, comma-separated (Signum-to-Signum only; present
//      only while GQTor is enabled). Absent/empty = no GQTor; the agreed mode set is the intersection.
//      (2.0.0 and later; older Signums skip it.)
//   t  timing class: "r" = relaxed turnaround (VOX-tolerant), "t" (or absent) = tight (hardware/CAT
//      keying). The link uses the looser of the two ends. (2.0.0 and later; older Signums skip it.)
//   d  the master's (caller's) reading of how much later the callee's P1 answers to its call came than both
//      stations' own timing expects, in whole ms (1-80; absent: none or earlier): the callee answers that much (less 6 ms)
//      earlier for the rest of the link (P2Station::set_path_late, fix 315). Sent by the caller only.
//      (3.0.0 and later; older Signums skip it and keep their timing.)
// The meaning of e/a/s/k/q/c and the agreement on them: crypto/caps.hpp. GQTor (g/t) agreement is done
// where the mode is negotiated at link setup, not here.
// No OS calls (the core may run on a small controller).
#pragma once
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace signum {

constexpr size_t kCapsMaxBody = 120;

struct Caps {
	int format = 1;
	std::string product, version;
	std::vector<int> enc;                 // e
	std::vector<int> ver;                 // a
	std::vector<int> otp;                 // o
	bool sign = false;                    // s
	bool pq = false;                      // Q: requires post-quantum (hybrid ML-KEM) — never weakened
	bool has_static = false;              // k contains 's'
	std::string psk_id;                   // q
	std::vector<std::string> comp;        // c
	std::vector<int> gqtor;               // g: supported GQTor mode-IDs (Signum↔Signum only)
	std::string timing;                   // t: "r" relaxed (VOX) / "t" or empty = tight
	int late_ms = 0;                      // d: the caller's reading of the callee's answers, ms late (fix 315); 0: none
	bool heard = false;                   // h1: the sender has already received OUR record on this link (stop re-sending ours)
	bool valid = false;
};

inline std::string caps_list(const std::vector<int> &v)
{
	std::string s;
	for (size_t i = 0; i < v.size(); i++) s += (i ? "," : "") + std::to_string(v[i]);
	return s;
}

std::string caps_body(const Caps &c);

inline std::vector<std::string> split_list(const std::string &v)
{
	std::vector<std::string> r;
	size_t a = 0;
	while (a <= v.size()) { size_t b = v.find(',', a); if (b == std::string::npos) b = v.size(); if (b > a) r.push_back(v.substr(a, b - a)); a = b + 1; }
	return r;
}

// The body of an 'X' SI as the SI layer kept it (after the 'X'). valid=false: not ours or garbled.
Caps parse_caps(const std::string &b);

}  // namespace signum
