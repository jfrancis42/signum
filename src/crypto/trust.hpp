// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// trust.hpp: the first-contact policy for a station's key, shared by Signum's own link encryption (link_crypto.hpp)
// and the payload encryption over the other modems (payload_channel.hpp).
#pragma once
#include <cctype>
#include <cstdint>
#include <string>

namespace signum::crypto {

// First contact with a station's key (docs/md/encryption-keys.md "Trust"): stored: only a key already stored
// here passes (verified or not); tofu: a key not known yet is stored, unverified, and the link goes on;
// verified: only a stored key marked verified.
enum class Trust { STORED, TOFU, VERIFIED };
inline const char *trust_name(Trust t) { return t == Trust::STORED ? "stored" : t == Trust::TOFU ? "tofu" : "verified"; }
inline bool parse_trust(std::string v, Trust &t)
{
	for (auto &c : v) c = char(std::tolower(uint8_t(c)));
	if (v == "stored") t = Trust::STORED; else if (v == "tofu") t = Trust::TOFU; else if (v == "verified") t = Trust::VERIFIED; else return false;
	return true;
}

}  // namespace signum::crypto
