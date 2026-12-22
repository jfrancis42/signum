// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// sounding.hpp: the narrow sounding waveform and frame (2026-12-20; ALE phase 5, the waveform only).
//
// A sounding is a short transmission that says "this station, at this grid square, is on this channel and can be
// called here", sent so that other stations can measure the path (S/N, frequency offset, fading). Under the US
// amateur rules (47 CFR Part 97, docs/md/sounding.md "The rules") it must be in a publicly documented format, carry
// plain ASCII, never be compressed or encrypted, identify by CW at 20 wpm or slower, and, to be usable by an unattended
// station outside the automatic-control segments (97.221(c)), occupy no more than 500 Hz. The GQTor M-FSK floor hops
// 16 tones over 500-2600 Hz (about 2.1 kHz) and does not qualify; this waveform is the same 16-tone continuous-phase
// M-FSK at MF1's geometry (9.375 Hz tones, 133 ms symbols, the GF(16) LDPC code, sync tones spread through the block),
// but the tone group never moves: 16 tones = 150 Hz around a fixed centre (1500 Hz by default).
//
// One transmission (make_tx): a 10 ms raised-cosine ramp up, the M-FSK frame (240 symbols, 32.0 s), a 10 ms ramp
// down, 0.3 s of silence (the transmitter stays keyed), then the station's call sign in CW at the same centre
// frequency (20 wpm unless slower is asked for, 5 ms raised-cosine keying edges). Constant envelope throughout.
//
// The frame is 8-bit clean: 28 bytes, each sent MSB first (224 bits), documented for the public in docs/md/sounding.md:
//   byte 0      frame type ('S' = 0x53: SOUND, "available on this channel, call me"; others reserved)
//   byte 1      frame version (1)
//   bytes 2-25  the payload, 24 bytes: any bytes at the frame layer. A SOUND (type 'S', version 1) carries plain ASCII:
//     2-11      call sign, left-aligned, space-padded (A-Z, 0-9, '/', one '-' before an SSID)
//     12-17     Maidenhead locator: 6 characters (DM79LJ), 4 and two spaces (DM79), or six spaces (none given)
//     18-21     channel id, left-aligned, space-padded (A-Z, 0-9, '.', '-'); four spaces: none given
//     22-25     UTC time of the sounding's start, HHMM
//   bytes 26-27 CRC-16/CCITT (reflected, preset 0xFFFF, inverted: crc16.hpp) of bytes 0-25, XOR 0x5D0D, high byte first
// A later frame type (any payload bytes) needs no change to the waveform. The receiver takes a SOUND only if the code
// converged, the CRC matches, and every field is well formed (the call sign has a letter (no digit needed: tactical and
// test calls like TESTA, as sync and the scheduler accept), the locator is a
// real one, the time is a time): a false decode must pass all three. Other types and versions are not reported.
//
// No OS calls (the core may run on a small controller).
#pragma once
#include "crc16.hpp"
#include "gqtor_mfsk.hpp"
#include "ldpc.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace signum::sound {

constexpr double kFs = 9600.0;
constexpr int kChars = 25;                                      // a version-1 SOUND as text: the type letter + the 24 payload bytes
constexpr int kChars2 = 38;                                     // a version-2 SOUND (with a position): the letter + 37 payload bytes
constexpr int kPayload = 24, kFrameBytes = kPayload + 4;         // version 1: type, version, payload, CRC-16
constexpr int kPayload2 = 37, kFrameBytes2 = kPayload2 + 4;      // version 2
constexpr int kInfoBits = 8 * kFrameBytes, kCodeBits = 4 * kInfoBits;   // 224 / 896: GF(16), rate 1/4
constexpr int kSigBytes = 9;                                    // a signed SOUND's trailer: key id (1) + tag (8) (docs/md/sounding.md "Signed soundings")
constexpr int kPayload3 = kPayload + kSigBytes, kFrameBytes3 = kPayload3 + 4;   // version 3: version 1 + the trailer (37 bytes)
constexpr int kChars3 = kChars + kSigBytes;                     // as text: version 1's 25 characters + the 9 trailer bytes (any values)
constexpr uint8_t kSoundType = 'S', kSoundVersion = 1, kSoundVersion2 = 2, kSoundVersion3 = 3;
// ALE (docs/md/sounding.md "ALE calls"): CALL ("TO, this is FROM, on channel CHAN: answer") and ACK ("TO, this is
// FROM: heard your call at S/N N dB"), version 1, the same 24-byte payload (so the same code length as a SOUND)
constexpr uint8_t kCallType = 'C', kAckType = 'A', kProbeType = 'P', kReportType = 'R';   // PROBE: a CALL for an ACK only (no link follows); REPORT: the prober's S/N of the ACK (as an ACK)
constexpr uint16_t kCrcXor = 0x5D0D;

// The frame sizes on the air (bytes, type + version + payload + CRC): each is one code length the receiver searches
// for. A (type, version) has one payload length (payload_len); a new one either reuses a size or adds one here.
inline const std::vector<int> &frame_sizes() { static const std::vector<int> v = {kFrameBytes, kFrameBytes2}; return v; }
inline int payload_len(uint8_t type, uint8_t version)
{
	if (type == kSoundType && version == kSoundVersion) return kPayload;
	if (type == kSoundType && version == kSoundVersion2) return kPayload2;
	if (type == kSoundType && version == kSoundVersion3) return kPayload3;
	if ((type == kCallType || type == kAckType || type == kProbeType || type == kReportType) && version == 1) return kPayload;
	return -1;
}
// The sizes a receiver looks for: the plain ones, and the signed one (version 3) when it holds a station's key.
inline std::vector<int> rx_sizes(bool with_signed) { std::vector<int> v = frame_sizes(); if (with_signed) v.push_back(kFrameBytes3); return v; }

// ---- the frame ----
struct Frame {
	char type = 'S';
	int version = 1;                // 1: grid locator; 2: decimal latitude and longitude instead; 3: version 1 signed
	std::string sig;                // version 3: the trailer, key id + 8-byte tag (any byte values)
	std::string call, grid, chan;   // grid, chan: may be empty (grid: version 1 only)
	std::string lat, lon;           // version 2: decimal degrees as sent, sign first, 2-5 decimals ("+39.53", "-104.77")
	int hh = 0, mm = 0;             // UTC
	std::string to;                 // CALL, ACK: the station called / answered (call is the sender)
	int snr = 0;                    // ACK: the S/N the CALL was heard at (dB, -99..99)
};

inline std::string upper(std::string s) { for (auto &c : s) c = char(std::toupper(static_cast<unsigned char>(c))); return s; }

// The call sign as it may appear in a frame: 3-10 of A-Z 0-9 '/', at most one '-' (an SSID, 1-2 digits after it),
// at least one letter (no digit needed: TESTA).
inline bool call_ok(const std::string &c)
{
	if (c.size() < 3 || c.size() > 10) return false;
	bool letter = false; int dash = -1;
	for (size_t i = 0; i < c.size(); i++) {
		const char x = c[i];
		if (x >= 'A' && x <= 'Z') letter = true;
		else if (x >= '0' && x <= '9') {}
		else if (x == '/') {}
		else if (x == '-') { if (dash >= 0 || i == 0) return false; dash = int(i); }
		else return false;
	}
	if (dash >= 0) { const size_t n = c.size() - size_t(dash) - 1; if (n < 1 || n > 2) return false; for (size_t i = size_t(dash) + 1; i < c.size(); i++) if (c[i] < '0' || c[i] > '9') return false; }
	if (c.front() == '/' || c.back() == '/') return false;
	return letter;
}
// A Maidenhead locator of 4 or 6 characters (empty: none)
inline bool grid_ok(const std::string &g)
{
	if (g.empty()) return true;
	if (g.size() != 4 && g.size() != 6) return false;
	if (g[0] < 'A' || g[0] > 'R' || g[1] < 'A' || g[1] > 'R' || g[2] < '0' || g[2] > '9' || g[3] < '0' || g[3] > '9') return false;
	if (g.size() == 6 && (g[4] < 'A' || g[4] > 'X' || g[5] < 'A' || g[5] > 'X')) return false;
	return true;
}
inline bool chan_ok(const std::string &c)
{
	if (c.size() > 4) return false;
	for (char x : c) if (!((x >= 'A' && x <= 'Z') || (x >= '0' && x <= '9') || x == '.' || x == '-')) return false;
	return true;
}
// A decimal degree as a version-2 frame carries it: a sign, 1-3 digits, a point, 2-5 decimals, within +-lim.
inline bool deg_ok(const std::string &s, double lim)
{
	if (s.size() < 5 || (s[0] != '+' && s[0] != '-')) return false;
	const size_t p = s.find('.');
	if (p == std::string::npos || p < 2 || p > 4) return false;
	const size_t dec = s.size() - p - 1;
	if (dec < 2 || dec > 5) return false;
	for (size_t i = 1; i < s.size(); i++) if (i != p && (s[i] < '0' || s[i] > '9')) return false;
	return std::fabs(std::atof(s.c_str())) <= lim;
}
inline bool type_ok(char t) { return t == 'S' || t == 'C' || t == 'A' || t == 'P' || t == 'R'; }
inline bool ale_type(char t) { return t == 'C' || t == 'A' || t == 'P' || t == 'R'; }
inline bool snr_type(char t) { return t == 'A' || t == 'R'; }   // the 4th field is an S/N, not a channel id

inline std::string pad(const std::string &s, size_t n) { std::string r = s.substr(0, n); r.resize(n, ' '); return r; }

// The frame's characters (25 for version 1, 38 for version 2); empty if a field does not fit (why: which).
inline std::string frame_text(const Frame &f, std::string *why = nullptr)
{
	auto no = [&](const char *w) { if (why) *why = w; return std::string(); };
	const std::string call = upper(f.call), grid = upper(f.grid), chan = upper(f.chan);
	if (!type_ok(f.type)) return no("frame type");
	if (!call_ok(call)) return no("call sign (3-10 of A-Z 0-9 /, an SSID as -N; at least one letter)");
	if (!chan_ok(chan)) return no("channel id (up to 4 of A-Z 0-9 . -)");
	if (ale_type(f.type)) {   // ALE: TO (10), FROM (10), then the channel id (CALL) or the S/N (ACK)
		const std::string to = upper(f.to);
		if (!call_ok(to)) return no("the station called (a call sign)");
		std::string s; s += f.type; s += pad(to, 10); s += pad(call, 10);
		if (!snr_type(f.type)) { s += pad(chan, 4); return s; }
		if (f.snr < -99 || f.snr > 99) return no("S/N");
		char b[8]; std::snprintf(b, sizeof b, "%+d", f.snr);
		s += pad(b, 4);
		return s;
	}
	if (f.hh < 0 || f.hh > 23 || f.mm < 0 || f.mm > 59) return no("time");
	char t[8]; std::snprintf(t, sizeof t, "%02d%02d", f.hh, f.mm);
	std::string s; s += f.type; s += pad(call, 10);
	if (f.version == 2) {
		if (!deg_ok(f.lat, 90) || !deg_ok(f.lon, 180) || f.lat.size() > 9 || f.lon.size() > 10) return no("position (decimal degrees, a sign, 2-5 decimals)");
		s += pad(chan, 4); s += t; s += pad(f.lat, 9); s += pad(f.lon, 10);
		return s;
	}
	if (f.version != 1 && f.version != 3) return no("frame version");
	if (!grid_ok(grid)) return no("locator (4 or 6 characters, e.g. DM79 or DM79LJ)");
	s += pad(grid, 6); s += pad(chan, 4); s += t;
	if (f.version == 3) {
		if (f.sig.size() != size_t(kSigBytes)) return no("signature trailer");
		s += f.sig;
	}
	return s;
}
// Parse the characters back (false: not a well-formed frame); the version is the length (25: 1, 38: 2).
inline bool parse_text(const std::string &s, Frame &f)
{
	if (s.size() == size_t(kChars3) && !s.empty() && s[0] == 'S') {   // version 3: version 1's characters, then the trailer
		if (!parse_text(s.substr(0, size_t(kChars)), f)) return false;
		f.version = 3;
		f.sig = s.substr(size_t(kChars));
		return true;
	}
	if (s.size() != size_t(kChars) && s.size() != size_t(kChars2)) return false;
	for (char c : s) if (c < 0x20 || c > 0x7e) return false;
	auto field = [&](size_t a, size_t n, std::string &out) {   // left-aligned, space padded, no inner spaces
		std::string v = s.substr(a, n);
		const size_t e = v.find_last_not_of(' ');
		v = e == std::string::npos ? std::string() : v.substr(0, e + 1);
		if (v.find(' ') != std::string::npos) return false;
		out = v; return true;
	};
	f = Frame{};
	f.type = s[0];
	if (!type_ok(f.type)) return false;
	if (ale_type(f.type)) {
		if (s.size() != size_t(kChars)) return false;
		if (!field(1, 10, f.to) || !call_ok(f.to) || !field(11, 10, f.call) || !call_ok(f.call)) return false;
		if (!snr_type(f.type)) return field(21, 4, f.chan) && chan_ok(f.chan);
		std::string n;
		if (!field(21, 4, n) || n.size() < 2 || (n[0] != '+' && n[0] != '-')) return false;
		for (size_t i = 1; i < n.size(); i++) if (n[i] < '0' || n[i] > '9') return false;
		f.snr = std::atoi(n.c_str());
		return f.snr >= -99 && f.snr <= 99;
	}
	if (!field(1, 10, f.call) || !call_ok(f.call)) return false;
	size_t t0;
	if (s.size() == size_t(kChars2)) {
		f.version = 2;
		if (!field(11, 4, f.chan) || !chan_ok(f.chan)) return false;
		t0 = 15;
		if (!field(19, 9, f.lat) || !deg_ok(f.lat, 90) || !field(28, 10, f.lon) || !deg_ok(f.lon, 180)) return false;
	} else {
		if (!field(11, 6, f.grid) || !grid_ok(f.grid)) return false;
		if (!field(17, 4, f.chan) || !chan_ok(f.chan)) return false;
		t0 = 21;
	}
	for (size_t i = t0; i < t0 + 4; i++) if (s[i] < '0' || s[i] > '9') return false;
	f.hh = (s[t0] - '0') * 10 + (s[t0 + 1] - '0'); f.mm = (s[t0 + 2] - '0') * 10 + (s[t0 + 3] - '0');
	return f.hh <= 23 && f.mm <= 59;
}
// The UTC HHMM of a frame's text (either version).
inline std::string text_utc(const std::string &s) { if (s.empty() || s[0] != 'S') return std::string(); return s.size() == size_t(kChars2) ? s.substr(15, 4) : s.size() == size_t(kChars) || s.size() == size_t(kChars3) ? s.substr(21, 4) : std::string(); }
// The printable part of a frame's text (a signed one without its trailer): what logs and the API show as "frame".
inline std::string base_text(const std::string &s) { return s.size() == size_t(kChars3) ? s.substr(0, size_t(kChars)) : s; }
// ---- the frame layer: type, version, payload, CRC (8-bit clean) ----
struct RawFrame {
	uint8_t type = kSoundType, version = kSoundVersion;
	std::vector<uint8_t> payload;   // payload_len(type, version) bytes (shorter: zero-filled; longer: cut)
};
inline uint16_t frame_crc(const uint8_t *b, size_t n) { return uint16_t(fmodem::crc16_ccitt_reflected(b, n) ^ kCrcXor); }
// The frame's bytes (its size from the type and version; an unknown pair: the version-1 size).
inline std::vector<uint8_t> raw_bytes(const RawFrame &r)
{
	const int pl = payload_len(r.type, r.version);
	const int n = (pl < 0 ? kPayload : pl) + 4;
	std::vector<uint8_t> b(size_t(n), 0);
	b[0] = r.type; b[1] = r.version;
	for (size_t i = 0; i < r.payload.size() && i < size_t(n - 4); i++) b[2 + i] = r.payload[i];
	const uint16_t crc = frame_crc(b.data(), size_t(n - 2));
	b[size_t(n - 2)] = uint8_t(crc >> 8); b[size_t(n - 1)] = uint8_t(crc & 0xff);
	return b;
}
// the info bits, each byte MSB first
inline std::vector<uint8_t> raw_bits(const RawFrame &r)
{
	std::vector<uint8_t> b;
	for (uint8_t c : raw_bytes(r)) for (int j = 7; j >= 0; j--) b.push_back(uint8_t((c >> j) & 1));
	return b;
}
// the info bits (a whole number of bytes: the frame's size) back to a frame, if the CRC checks (any type, any bytes)
inline bool bits_raw(const std::vector<uint8_t> &b, RawFrame &r)
{
	const int n = int(b.size() / 8);
	if (n < 4) return false;
	std::vector<uint8_t> by(size_t(n), 0);
	for (int i = 0; i < n; i++) { int v = 0; for (int j = 0; j < 8; j++) v = (v << 1) | (b[size_t(8 * i + j)] & 1); by[size_t(i)] = uint8_t(v); }
	const uint16_t crc = uint16_t((by[size_t(n - 2)] << 8) | by[size_t(n - 1)]);
	if (crc != frame_crc(by.data(), size_t(n - 2))) return false;
	r.type = by[0]; r.version = by[1];
	r.payload.assign(by.begin() + 2, by.end() - 2);
	return true;
}
// A SOUND's text (the type letter and the ASCII payload) -> the info bits (version from the length).
inline std::vector<uint8_t> text_bits(const std::string &s)
{
	RawFrame r; r.type = uint8_t(s.empty() ? 0 : s[0]);
	r.version = s.size() == size_t(kChars2) ? kSoundVersion2 : s.size() == size_t(kChars3) ? kSoundVersion3 : kSoundVersion;
	r.payload.assign(s.begin() + (s.empty() ? 0 : 1), s.end());
	return raw_bits(r);
}
// The info bits back to a SOUND's text, if the CRC checks and it is a SOUND of a version known here whose payload
// length matches the frame's size (the fields are checked by parse_text).
inline bool bits_text(const std::vector<uint8_t> &b, std::string &s)
{
	RawFrame r;
	if (!bits_raw(b, r) || (r.type != kSoundType && r.type != kCallType && r.type != kAckType && r.type != kProbeType && r.type != kReportType)) return false;
	if (payload_len(r.type, r.version) != int(r.payload.size())) return false;
	s.assign(1, char(r.type));
	for (uint8_t c : r.payload) s += char(c);
	return true;
}

// ---- the waveform ----
struct Params {
	double centre = 1500.0;   // Hz: the middle of the 16-tone group (rounded to the tone grid) and the CW ID's tone
	int ref_slots = 8;        // receiver: noise-reference slots either side of the group (not sent)
	double fmax = 160.0;      // receiver: offset search, +-Hz (GQTor's)
	double ramp_s = 0.010;    // the raised-cosine ramp at each end of the M-FSK frame
	double gap_s = 0.3;       // silence (keyed) between the frame and the CW ID
	int cw_wpm = 20;          // the CW ID's speed (97.119(b)(1): 20 wpm at most); clamped to 5-20
	double cw_edge_s = 0.005; // the CW ID's raised-cosine keying edges
};
// The PHY: MF1's geometry (window 1024 = 9.375 Hz tones, guard 256: 133.3 ms symbols, 16 tones, 16 sync), one fixed
// group; the band [lo, hi] = the group plus ref_slots either side (the receiver's noise reference).
inline ::gqtor::Mfsk phy(const Params &p)
{
	::gqtor::Mfsk f; f.N = 1024; f.G = 256; f.M = 16; f.nsync = 16; f.hopping = false; f.force_nb = true; f.fmax = p.fmax;
	const double sp = f.spacing();
	const long g0 = std::lround(p.centre / sp - 7.5);           // the group's first tone (bin)
	f.lo = double(g0 - p.ref_slots) * sp; f.hi = double(g0 + 15 + p.ref_slots) * sp;
	return f;
}
// the code's geometry for Mfsk (the GF(16) code itself is Mfsk::nb_code(896, 224): PEG, seed 7, 1 in 6 variables of degree 4)
inline ::gqtor::Ldpc code_geom(int frame_bytes = kFrameBytes) { ::gqtor::Ldpc l; l.k = 8 * frame_bytes; l.n = 4 * l.k; return l; }
inline int text_frame_bytes(const std::string &text) { return text.size() == size_t(kChars2) ? kFrameBytes2 : text.size() == size_t(kChars3) ? kFrameBytes3 : kFrameBytes; }
inline double group_lo_hz(const Params &p) { const ::gqtor::Mfsk f = phy(p); return double(f.b0() + f.hop(0)) * f.spacing(); }
inline double group_centre_hz(const Params &p) { const ::gqtor::Mfsk f = phy(p); return group_lo_hz(p) + 7.5 * f.spacing(); }
inline long frame_len(const Params &p, int frame_bytes = kFrameBytes) { const ::gqtor::Mfsk f = phy(p); return long(f.block_len(32 * frame_bytes)); }
inline long frame_len_max(const Params &p) { long m = 0; for (int b : frame_sizes()) m = std::max(m, frame_len(p, b)); return m; }

// The tones of a frame (one per symbol, 0..15; sync symbols included).
inline std::vector<int> frame_tones(const std::string &text, const Params &p)
{
	const ::gqtor::Mfsk f = phy(p);
	return f.tones(f.nb_encode_bits(code_geom(text_frame_bytes(text)), text_bits(text)));
}
// Phase-continuous 16-FSK with MF1's raised-cosine frequency glide in each symbol's guard (Mfsk::encode), unit
// amplitude; foff: shifts every tone (the receiver's model of a found frame). ph: the starting phase.
inline std::vector<double> tone_freqs(const std::vector<int> &t, const ::gqtor::Mfsk &f, double foff = 0)
{
	std::vector<double> v(t.size());
	for (size_t s = 0; s < t.size(); s++) v[s] = double(f.b0() + f.hop(int(s)) + t[s]) * f.spacing() + foff;
	return v;
}
inline void fsk_phase(const std::vector<double> &fr, const ::gqtor::Mfsk &f, std::vector<double> &phase, double ph0 = 0)
{
	const int Sl = f.S(), gl = f.glide();
	phase.assign(fr.size() * size_t(Sl), 0.0);
	double ph = ph0, fp = -1;
	for (size_t s = 0; s < fr.size(); s++) {
		for (int j = 0; j < Sl; j++) {
			double fj = fr[s];
			if (fp > 0 && j < gl) fj = fp + (fr[s] - fp) * 0.5 * (1.0 - std::cos(M_PI * (j + 0.5) / gl));
			ph += 2.0 * M_PI * fj / kFs;
			if (ph > 2.0 * M_PI) ph -= 2.0 * M_PI;
			phase[s * size_t(Sl) + size_t(j)] = ph;
		}
		fp = fr[s];
	}
}
// The M-FSK frame alone, unit amplitude, ramped at both ends.
inline std::vector<float> make_frame(const std::string &text, const Params &p)
{
	const ::gqtor::Mfsk f = phy(p);
	std::vector<double> ph; fsk_phase(tone_freqs(frame_tones(text, p), f), f, ph);
	std::vector<float> y(ph.size());
	for (size_t i = 0; i < ph.size(); i++) y[i] = float(std::cos(ph[i]));
	const size_t r = size_t(std::lround(p.ramp_s * kFs));
	for (size_t i = 0; i < r && 2 * i < y.size(); i++) { const float a = float(0.5 * (1.0 - std::cos(M_PI * (double(i) + 0.5) / double(r)))); y[i] *= a; y[y.size() - 1 - i] *= a; }
	return y;
}

// ---- the CW ID ----
// International Morse (ITU-R M.1677-1) for A-Z, 0-9 and '/'.
inline const char *morse(char c)
{
	static const char *L[26] = {".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--", "-.", "---", ".--.", "--.-", ".-.", "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--.."};
	static const char *D[10] = {"-----", ".----", "..---", "...--", "....-", ".....", "-....", "--...", "---..", "----."};
	if (c >= 'A' && c <= 'Z') return L[c - 'A'];
	if (c >= '0' && c <= '9') return D[c - '0'];
	if (c == '/') return "-..-.";
	return "";
}
// The call sign the CW ID sends: the station's call without an SSID (N0GQ-1 -> N0GQ; the SSID is not part of a call
// sign), upper case, only characters Morse has.
inline std::string id_call(const std::string &call)
{
	std::string c = upper(call.substr(0, call.find('-'))), o;
	for (char x : c) if (*morse(x)) o += x;
	return o;
}
// The CW ID at hz: PARIS timing (a dot = 1.2 / wpm s), raised-cosine edges inside each element, unit amplitude.
inline std::vector<float> make_cwid(const std::string &call, double hz, int wpm, double edge_s = 0.005)
{
	wpm = std::max(5, std::min(20, wpm));
	const long dot = std::lround(1.2 / wpm * kFs), e = std::max(1L, std::lround(edge_s * kFs));
	std::vector<char> key;                      // one entry per dot time: 1 on, 0 off
	const std::string c = id_call(call);
	for (size_t i = 0; i < c.size(); i++) {
		const char *m = morse(c[i]);
		for (size_t j = 0; m[j]; j++) { const int n = m[j] == '-' ? 3 : 1; for (int k = 0; k < n; k++) key.push_back(1); if (m[j + 1]) key.push_back(0); }
		if (i + 1 < c.size()) for (int k = 0; k < 3; k++) key.push_back(0);
	}
	std::vector<float> y(key.size() * size_t(dot), 0.0f);
	double ph = 0;
	for (size_t i = 0; i < y.size(); i++) {
		ph += 2.0 * M_PI * hz / kFs; if (ph > 2.0 * M_PI) ph -= 2.0 * M_PI;
		const size_t el = i / size_t(dot);
		if (!key[el]) continue;
		// distance to the start and end of this run of "on"
		size_t a = el; while (a > 0 && key[a - 1]) a--;
		size_t b = el; while (b + 1 < key.size() && key[b + 1]) b++;
		const long from = long(i) - long(a * size_t(dot)), to = long((b + 1) * size_t(dot)) - 1 - long(i);
		double g = 1.0;
		if (from < e) g = 0.5 * (1.0 - std::cos(M_PI * (double(from) + 0.5) / double(e)));
		if (to < e) g = std::min(g, 0.5 * (1.0 - std::cos(M_PI * (double(to) + 0.5) / double(e))));
		y[i] = float(g * std::cos(ph));
	}
	return y;
}
// The whole transmission: the frame, a gap, the CW ID (unit amplitude; the caller scales it to the transmit peak).
inline std::vector<float> make_tx(const std::string &text, const std::string &call, const Params &p)
{
	std::vector<float> y = make_frame(text, p);
	y.resize(y.size() + size_t(std::lround(p.gap_s * kFs)), 0.0f);
	const std::vector<float> cw = make_cwid(call, group_centre_hz(p), p.cw_wpm, p.cw_edge_s);
	y.insert(y.end(), cw.begin(), cw.end());
	return y;
}

// ---- the receiver ----
struct Heard {
	Frame f; std::string text;
	long start = -1;           // the frame's first sample in the buffer
	double snr_db = -99;       // S/N in 2500 Hz (signal power against the noise density at the group, x 2500 Hz)
	double foff_hz = 0;        // the frequency offset found (Hz, positive: received high)
	double drift_hz_min = 0;   // the change of the offset over the frame, Hz a minute (from the channel phase)
	double rho = -1;           // correlation of the channel gain one symbol (133 ms) apart: 1 steady, 0 decorrelated
	double doppler_hz = -1;    // the fading rate as the simulator's Doppler (Clarke spectrum, J0(2 pi fd T) = rho): -1 not
	                           // measurable (too weak); 99: decorrelated within a symbol (more than ~2.9 Hz)
	double s4 = -1;            // scintillation index: std / mean of the signal's power over the frame (noise removed)
	double esn0_db = -99;      // per-symbol Es/N0 (decision-directed)
	double sync = 0;           // the acquisition's sync score (~1 for noise)
	int iters = 0;             // LDPC iterations to converge (of 100): a decode margin, low = easy
	double spill = -1;         // the share of the signal power found one tone spacing either side (fading within a symbol)
	double delay_ms = -1;      // the delay spread as two equal paths' delay, ms, from the gain's decorrelation across the
	                           // 150 Hz group (-1: not measured); resolves about 1 to 5 ms
};

// J0 by series/asymptotic (|x| <= 2.5 used)
inline double bessel_j0(double x)
{
	double s = 1, t = 1; const double q = -x * x / 4.0;
	for (int k = 1; k < 30; k++) { t *= q / double(k * k); s += t; }
	return s;
}

// Measurements on a decoded frame (its tones t, found near start / foff). The frame is known once decoded, so it is
// re-made and used as the reference (data-aided): each symbol's complex channel gain is the received steady part of
// the symbol against the re-made transmit phase. The start is re-found to a sample (the energy of every symbol's gain,
// +-half a symbol: the decoder's sync score is flat on a strong frame and its start can be ~2 ms off) and the offset
// from the phase turn of the gain from one symbol to the next (twice); the noise density from the slots that carry no
// tone. Then: S/N, offset, drift over the frame, the gain's correlation one symbol apart (fading rate) and S4.
inline void measure(const float *y, long ny, const Params &p, const std::vector<int> &t, long start, double foff, Heard &h)
{
	const ::gqtor::Mfsk f = phy(p);
	const int Sl = f.S(), gl = f.glide(), L = f.slots(), total = int(t.size());
	const int Nw = f.N + (f.G - gl), W0 = gl;                     // MF1's long window: the steady part of each symbol
	using cd = std::complex<double>;
	std::vector<cd> ref;                                          // exp(-j phase) of the re-made frame at the offset
	auto make_ref = [&](double fo) {
		std::vector<double> ph; fsk_phase(tone_freqs(t, f, fo), f, ph);
		ref.resize(ph.size()); for (size_t i = 0; i < ph.size(); i++) ref[i] = std::polar(1.0, -ph[i]);
	};
	std::vector<cd> hs(static_cast<size_t>(total));
	auto gains = [&](long st, int step = 1) {                     // every step-th symbol's gain; returns sum |h|^2
		double e = 0;
		for (int s = 0; s < total; s += step) {
			const long w = st + long(s) * Sl + W0; const cd *r = &ref[size_t(s) * size_t(Sl) + size_t(W0)];
			cd acc(0, 0);
			for (int n = 0; n < Nw; n++) { const long i = w + n; if (i >= 0 && i < ny) acc += double(y[i]) * r[n]; }
			hs[size_t(s)] = acc * (2.0 / Nw); e += std::norm(hs[size_t(s)]);
		}
		return e;
	};
	// The start: the one where the gains of consecutive symbols agree best in phase (|sum of h_s+1 h_s*|; a residual
	// offset turns every step alike and does not lower it). A start d samples late turns symbol s's gain by
	// 2 pi f_s d / fs, a different turn for each tone. The energy (sum |h|^2) alone is nearly flat over tens of samples
	// (a glide begins at the old tone): at -20 dB it put the start up to 110 samples out, and 15 samples out read as
	// 1 Hz of fading on a steady channel.
	auto coherence = [&](long st) { gains(st); cd r1(0, 0); for (int s = 0; s + 1 < total; s++) r1 += hs[size_t(s + 1)] * std::conj(hs[size_t(s)]); return std::abs(r1); };
	auto retime = [&](long st, long span, long step) {
		long best = st; double be = -1;
		for (long d = -span; d <= span; d += step) { const double e = coherence(st + d); if (e > be) { be = e; best = st + d; } }
		return best;
	};
	auto residual = [&]() {                                       // the mean phase turn between symbols, Hz
		cd r1(0, 0); for (int s = 0; s + 1 < total; s++) r1 += hs[size_t(s + 1)] * std::conj(hs[size_t(s)]);
		return std::arg(r1) / (2.0 * M_PI * double(Sl) / kFs);
	};
	// The last sample of the start: the steps rotated by each candidate shift (the gains are not re-measured).
	const std::vector<double> fq = tone_freqs(t, f, 0.0);
	auto fine = [&](long span) {
		std::vector<cd> c(static_cast<size_t>(total > 1 ? total - 1 : 0));
		for (int s = 0; s + 1 < total; s++) c[size_t(s)] = hs[size_t(s + 1)] * std::conj(hs[size_t(s)]);
		long bd = 0; double bv = -1;
		for (long d = -span; d <= span; d++) {
			cd a(0, 0);
			for (int s = 0; s + 1 < total; s++) a += c[size_t(s)] * std::polar(1.0, -2.0 * M_PI * (fq[size_t(s + 1)] - fq[size_t(s)]) * double(d) / kFs);
			if (std::abs(a) > bv) { bv = std::abs(a); bd = d; }
		}
		return bd;
	};
	make_ref(foff);
	start = retime(start, Sl / 2, 16); start = retime(start, 12, 2);
	for (int it = 0; it < 3; it++) { gains(start); start -= fine(4); gains(start); foff += residual(); make_ref(foff); }
	gains(start);
	h.start = start;
	// The noise: every slot of the band, on what is left of the symbol once its re-made tone (at the measured gain) is
	// taken away. On the received audio itself the long window (not orthogonal to the 9.375 Hz grid) leaks the tone into
	// the other slots about 30 dB down, which capped the S/N reading near +8 dB.
	std::vector<double> n0(size_t(total), 0.0);
	std::vector<double> r(static_cast<size_t>(Nw));
	for (int s = 0; s < total; s++) {
		const long w = start + long(s) * Sl + W0;
		const cd *rf = &ref[size_t(s) * size_t(Sl) + size_t(W0)];
		for (int n = 0; n < Nw; n++) { const long i = w + n; r[size_t(n)] = (i >= 0 && i < ny ? double(y[i]) : 0.0) - (hs[size_t(s)] * std::conj(rf[n])).real(); }
		std::vector<double> v;
		for (int l = 0; l < L; l++) {
			const double fr = double(f.b0() + l) * f.spacing() + foff;
			const cd st = std::polar(1.0, -2.0 * M_PI * fr / kFs);
			cd z(1, 0), a(0, 0);
			for (int n = 0; n < Nw; n++) { a += r[size_t(n)] * z; z *= st; }
			v.push_back(std::norm(a));
		}
		std::nth_element(v.begin(), v.begin() + long(v.size() / 2), v.end());
		n0[size_t(s)] = v[v.size() / 2] / std::log(2.0) / double(Nw);   // sigma^2 of the real noise samples
	}
	double sig2 = 0; for (double v : n0) sig2 += v; sig2 /= std::max(1, total);
	const double nh = 4.0 * sig2 / double(Nw);                       // the noise power in each gain
	double r0 = 0, r4 = 0; cd r1(0, 0), r1a(0, 0), r1b(0, 0);
	for (int s = 0; s < total; s++) { const double a = std::norm(hs[size_t(s)]); r0 += a; r4 += a * a; }
	for (int s = 0; s + 1 < total; s++) { const cd c = hs[size_t(s + 1)] * std::conj(hs[size_t(s)]); r1 += c; (s < total / 2 ? r1a : r1b) += c; }
	r0 /= total; r4 /= total; r1 /= double(total - 1);
	const double pa = std::max(r0 - nh, 1e-12 * r0 + 1e-30);         // |A g|^2, mean
	// The S/N counts the energy one tone spacing either side too: a path fading within a symbol (flutter, ~5 Hz)
	// spreads its tone over the neighbouring slots, and the matched gain alone read 3-5 dB low there. A steady tone
	// leaks lk of its power into each neighbour (the window is not the tone grid's), taken out again.
	double wsum = 0;
	{
		const double sp = f.spacing();
		cd a(0, 0); for (int n = 0; n < Nw; n++) a += std::polar(1.0, 2.0 * M_PI * sp * n / kFs);
		const double lk = std::norm(a) / (double(Nw) * double(Nw));
		const cd up = std::polar(1.0, -2.0 * M_PI * sp / kFs);
		for (int s = 0; s < total; s++) {
			const long w = start + long(s) * Sl + W0; const cd *rf = &ref[size_t(s) * size_t(Sl) + size_t(W0)];
			cd am(0, 0), ap(0, 0), z(1, 0);
			for (int n = 0; n < Nw; n++) { const long i = w + n; if (i >= 0 && i < ny) { const cd v = double(y[i]) * rf[n]; ap += v * z; am += v * std::conj(z); } z *= up; }
			wsum += std::norm(am * (2.0 / Nw)) + std::norm(ap * (2.0 / Nw));
		}
		wsum = (wsum / total + r0 - 3.0 * nh) / (1.0 + 2.0 * lk);
	}
	const double ps = std::max(wsum, 1e-12 * r0 + 1e-30) / 2.0;      // signal power (a real tone of amplitude |A g|)
	if (wsum > 0 && pa > 0.5 * nh) h.spill = std::max(0.0, 1.0 - pa / wsum);
	h.snr_db = 10.0 * std::log10(std::max(ps, 1e-30) / (sig2 * 2500.0 / (kFs / 2.0)));
	h.esn0_db = 10.0 * std::log10(std::max(pa, 1e-30) / nh);
	const double T = double(Sl) / kFs;
	h.foff_hz = foff + std::arg(r1) / (2.0 * M_PI * T);
	h.drift_hz_min = (std::arg(r1b * std::conj(r1a))) / (2.0 * M_PI * T) / (double(total) * T / 2.0) * 60.0;
	// fading: only where the gain is measured well enough (its own S/N above about -3 dB)
	if (pa > 0.5 * nh) {
		// Two symbols' gains differ by the fading over T and, when their tones differ, by the path's frequency
		// response (two paths 3 ms apart decorrelate 150 Hz apart). So the fading rate comes from the pairs whose
		// tones are at most 2 slots (19 Hz) apart, and the pairs 8 or more slots (75-140 Hz) apart against them give
		// the delay spread as two equal paths' delay: |R(df)| = |cos(pi df tau)|. (The fine timing has already taken
		// out the mean delay's phase slope.) A path fading within a symbol (spill: its energy found in the
		// neighbouring slots) is "faster than ~2.9 Hz": J0 has passed its first zero and the correlation is ambiguous.
		cd cs(0, 0), cb(0, 0); int ns = 0, nb = 0; double dfb = 0;
		for (int s = 0; s + 1 < total; s++) {
			const int d = std::abs(t[size_t(s + 1)] - t[size_t(s)]);
			const cd c = hs[size_t(s + 1)] * std::conj(hs[size_t(s)]);
			if (d <= 2) { cs += c; ns++; } else if (d >= 8) { cb += c; nb++; dfb += d * f.spacing(); }
		}
		const double rs = ns > 0 ? std::abs(cs) / ns / pa : std::abs(r1) / pa;
		h.rho = std::min(1.0, rs);
		if (h.rho < 0.02 || h.spill > 0.1) h.doppler_hz = 99;
		else { double lo = 0, hi = 2.4048; for (int k = 0; k < 50; k++) { const double m = 0.5 * (lo + hi); if (bessel_j0(m) > h.rho) lo = m; else hi = m; } h.doppler_hz = 0.5 * (lo + hi) / (2.0 * M_PI * T); }
		if (nb > 0 && ns > 0 && h.doppler_hz < 99 && rs > 0.3) {
			const double ratio = std::min(1.0, std::abs(cb) / nb / pa / rs), dfm = dfb / nb;
			h.delay_ms = 1e3 * std::acos(ratio) / (M_PI * dfm);
		}
		// S4: Var|h|^2 = Var|a|^2 + 2 P nh + nh^2 (complex Gaussian noise)
		const double var = r4 - r0 * r0 - 2.0 * pa * nh - nh * nh;
		h.s4 = std::sqrt(std::max(0.0, var)) / pa;
	}
}

// Every sounding in y[0, ny): the acquisition's K best starts (Mfsk::acquire, from the frame's own sync tones), each
// decoded (timing and offset refined, Mfsk::decode), checked (code, CRC, fields) and measured.
inline std::vector<Heard> scan(const float *y, long ny, const Params &p, int K = 3, double min_score = 1.0, int only_fb = 0, bool with_signed = false)
{
	std::vector<Heard> out;
	const ::gqtor::Mfsk f = phy(p);
	bool have_grid = false;
	decltype(f.grid(y, ny, 0, f.fmax)) gr;
	// every frame size on the air (frame_sizes()): each its own code length, sync pattern and acquisition
	for (int fb : rx_sizes(with_signed || only_fb == kFrameBytes3)) {
		if (only_fb && fb != only_fb) continue;
		const ::gqtor::Ldpc code = code_geom(fb);
		if (ny < f.block_len(code.n)) continue;
		if (!have_grid) { gr = f.grid(y, ny, 0, f.fmax); have_grid = true; }
		const auto cs = f.acquire(code.n, gr, K);
		for (const auto &c : cs) {
			if (c.score < min_score) continue;
			bool near = false; for (const auto &h : out) if (std::labs(h.start - c.start) < f.block_len(code.n) / 2) near = true;
			if (near) continue;
			const auto o = f.decode(code, y, ny, c.start, f.acq_step() + 2, c.foff, f.spacing() / 4 * 1.5, nullptr, false);
			if (!o.ok) continue;
			Heard h;
			if (!bits_text(o.info, h.text) || !parse_text(h.text, h.f) || text_frame_bytes(h.text) != fb) continue;
			h.sync = o.sync; h.iters = o.iters;
			measure(y, ny, p, frame_tones(h.text, p), o.start, o.foff, h);
			out.push_back(h);
		}
	}
	return out;
}

// One line for a log: call, locator, channel, time, and the measurements.
inline std::string describe(const Heard &h)
{
	char fd[24], s4[16], dl[24], b[360];
	if (h.doppler_hz < 0) std::snprintf(fd, sizeof fd, "n/a"); else if (h.doppler_hz >= 99) std::snprintf(fd, sizeof fd, ">2.9 Hz"); else std::snprintf(fd, sizeof fd, "%.2f Hz", h.doppler_hz);
	if (h.s4 < 0) std::snprintf(s4, sizeof s4, "n/a"); else std::snprintf(s4, sizeof s4, "%.2f", h.s4);
	if (h.delay_ms < 0) std::snprintf(dl, sizeof dl, "n/a"); else std::snprintf(dl, sizeof dl, "%.1f ms", h.delay_ms);
	if (ale_type(h.f.type)) {
		std::snprintf(b, sizeof b, "%s %s de %s%s%s: S/N %.1f dB, offset %+.1f Hz, fading %s, %d iterations", h.f.type == 'C' ? "CALL" : h.f.type == 'P' ? "PROBE" : h.f.type == 'R' ? "REPORT" : "ACK", h.f.to.c_str(), h.f.call.c_str(),
		              !snr_type(h.f.type) ? (h.f.chan.empty() ? "" : " ch ") : " heard at ", !snr_type(h.f.type) ? h.f.chan.c_str() : (std::to_string(h.f.snr) + " dB").c_str(), h.snr_db, h.foff_hz, fd, h.iters);
		return b;
	}
	std::snprintf(b, sizeof b, "SOUND %s%s%s%s%s at %02d%02dZ: S/N %.1f dB, offset %+.1f Hz, drift %+.2f Hz/min, fading %s, S4 %s, delay %s, %d iterations%s",
	              h.f.call.c_str(), (h.f.grid.empty() && h.f.lat.empty()) ? "" : " ", (h.f.version == 2 ? h.f.lat + "," + h.f.lon : h.f.grid).c_str(), h.f.chan.empty() ? "" : " ch ", h.f.chan.c_str(), h.f.hh, h.f.mm,
	              h.snr_db, h.foff_hz, h.drift_hz_min, fd, s4, dl, h.iters, h.f.version == 3 ? ", signed" : "");
	return b;
}

}  // namespace signum::sound
