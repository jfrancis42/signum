// spacewx.hpp: the space-weather bulletin (docs/md/gateways.md). A gateway with internet reads NOAA SWPC's public
// JSON (solar flux, Kp, the A index, X-rays, the NOAA scales, the solar wind, alerts) and publishes a compact signed
// bulletin as a bundle of type "wx" (class 2) to the group label @SPACEWX: every station that holds the group gets
// it. Here: the bulletin's encoding, SWPC's files into a bulletin, and the text a person reads.
//
// The bulletin, byte by byte (8-bit clean, versioned):
//   1          the format: 1 (signed), or 0x81 (UNSIGNED: no signature at the end; a build without signing, signing.hpp)
//   4          the observation time: seconds since 2026-01-01 00:00 UTC (as bundle format 2), big-endian
//   tags       each a varint tag, a varint length, the value (an unknown tag is skipped):
//                1 SFI (varint, sfu)                    2 Kp now (1 byte, Kp x 3) + its age (varint, minutes)
//                3 Kp max of the last 24 h (Kp x 3)     4 A index of the last whole UTC day (varint)
//                5 X-ray now (2 bytes, the class)       6 the latest flare's peak (2 bytes) + its age (varint, min)
//                7 NOAA scales now (2 bytes: R bits 0-2, S bits 3-5, G bits 6-8)
//                8 solar wind speed (varint, km/s)      9 an alert (repeatable): its SWPC code (length, chars) + age (min)
//   64         Ed25519 signature by the source's node key over "signum-wx-v1\n" + the source call + "\n" + all before it
//              (format 1 only)
// An X-ray class in 2 bytes: the letter (A 0, B 1, C 2, M 3, X 4) in the top 3 bits, the number x 10 in the rest
// (B1.2 = 1<<13 | 12). About 40 bytes before the signature, about 105 with it.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "ed25519.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hfsync {

constexpr int WX_FORMAT = 1;
constexpr int WX_FORMAT_UNSIGNED = 0x81;       // the same bulletin, no signature (docs/md/signing.md)
inline const char *WX_LABEL = "SPACEWX";       // the group label of the stations that want the bulletins
inline const char *WX_TYPE = "wx";             // the bundle type
constexpr int WX_CLASS = 2;                    // propagation (bundles.md: classes)

struct WxAlert {
	std::string code;                          // the SWPC message code: WARK04, ALTK05, ALTXMF, WATA20, ...
	int age_min = 0;                           // minutes before the observation time it was issued
};

struct WxBulletin {
	int64_t t = 0;                             // the observation time (UTC s): the newest data in it
	int sfi = -1;                              // solar flux (sfu); -1 = not known
	int kp3 = -1, kp_age_min = 0;              // Kp x 3 (Kp in thirds: 7 = 2.33), the age of that 3-hour value
	int kpmax3 = -1;                           // the highest Kp x 3 of the last 24 h
	int a = -1;                                // the A index of the last whole UTC day (the mean of its 3-hour ap)
	int xray = -1;                             // X-ray class code (above); -1 = not known
	int flare = -1, flare_age_min = 0;         // the latest flare's peak class, minutes ago
	int r = -1, s = -1, g = -1;                // NOAA scales now (0-5)
	int wind = -1;                             // solar wind speed (km/s)
	std::vector<WxAlert> alerts;               // in the last 24 h (the newest per code; cancelled ones left out)
	// as received
	std::string src;                           // the station that published it
	bool is_signed = true;                     // false: an unsigned bulletin (format 0x81)
	bool verified = false;                     // its signature checked against the source's node key
	std::string sig_note;                      // why not verified, when it is not

	std::string json() const;                  // for the API and the GUI (with the text lines)
	std::string text() const;                  // one line: "SFI 82, Kp 1.0 (max 3.0), A 9, X-ray B1.2, ..."
};

// The X-ray class code from a flux (W/m^2, 0.1-0.8 nm) or from SWPC's text ("B1.2"); -1 when it is not one.
int wx_xray_code(double flux);
int wx_xray_code(const std::string &cls);
std::string wx_xray_text(int code);            // "B1.2"
// What an SWPC alert code means, for a person ("warning: Kp 4 expected"); "" for a code not known here.
std::string wx_alert_text(const std::string &code);

// Encode (signing with the source's key: seed and pub) and decode. Decode checks the shape only; verify the signature
// with wx_verify against the key the source's node record carries.
std::string wx_encode(const WxBulletin &b, const std::string &src, const ed25519::Seed &seed, const ed25519::Pub &pub);
std::string wx_encode_unsigned(const WxBulletin &b);   // format 0x81, no signature (a build without signing)
std::string wx_body(const WxBulletin &b, int format = WX_FORMAT);   // the bytes before the signature
bool wx_decode(const std::string &payload, WxBulletin &b, std::string &err);
bool wx_verify(const std::string &payload, const std::string &src, const ed25519::Pub &pub);

// SWPC's files (as fetched) into a bulletin. Each argument may be "" (that file was not had); what is missing stays
// "not known". now: UTC seconds (the A index's "last whole day", the alerts' 24 hours). "" = good, else what was
// wrong with which file (the others are still used).
struct WxSources {
	std::string flux;      // products/summary/10cm-flux.json
	std::string kp;        // products/noaa-planetary-k-index.json
	std::string flares;    // json/goes/primary/xray-flares-latest.json
	std::string scales;    // products/noaa-scales.json
	std::string wind;      // products/summary/solar-wind-speed.json
	std::string alerts;    // products/alerts.json
};
std::string wx_from_swpc(const WxSources &s, double now, WxBulletin &b);
// Is b different enough from a (published before) to send again before the regular time?
bool wx_material_change(const WxBulletin &a, const WxBulletin &b);
// "2026-12-20T21:00:00" / "2026-12-21T04:12:00Z" / "2026-12-20 23:57:14.543" -> UTC seconds (0 when not one)
int64_t wx_parse_time(const std::string &s);

}  // namespace hfsync
