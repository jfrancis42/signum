// probe.hpp: the connectivity probe over any transport (docs/md/sounding.md "Probes over external modems and IP").
// "Can I connect with this mode on this frequency and get an ACK from the other end?" (owner, 2026-12-27): a link is
// called through the transport layer, a tiny versioned PROBE goes over it, the far Signum answers PROBE-ACK, and the
// link is closed. The result (pass or fail with the reason, the connect time, the round trip of the PROBE/ACK, and
// what the modem reports of the link: S/N, speed level, bit rate, retries) goes into the channel chart (sched/lqa.hpp).
//
// The frame is binary and 8-bit clean (it is the first thing on a link, so no other protocol's bytes can be mistaken
// for it: the magic is not a chat or sync marker). Version 1:
//   magic A5 3C 50 52 | ver | type 'P' (probe) or 'A' (ack) | flags (0) | nonce (4, big-endian) |
//   snr (1, int8, 0x80 = none: an ACK carries the S/N the answering modem reports of the caller) | n | call (n bytes) | crc16 (2)
// crc16 is CRC-16/CCITT-FALSE over every byte before it. An ACK echoes the PROBE's nonce.
//
// Pure: no files, no sockets, no clock (the SyncIface drives it, src/sync/sync_iface.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "modem_panel.hpp"
#include "../util/json_mini.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace signum::transport::probe {

constexpr int kVersion = 1;
constexpr unsigned char kMagic[4] = {0xA5, 0x3C, 0x50, 0x52};
constexpr size_t kMaxCall = 16;
constexpr size_t kFixed = 13;   // magic, ver, type, flags, nonce, snr, n

inline uint16_t crc16(const unsigned char *d, size_t n)
{
	uint16_t c = 0xFFFF;
	for (size_t i = 0; i < n; i++) {
		c ^= uint16_t(d[i]) << 8;
		for (int k = 0; k < 8; k++) c = (c & 0x8000) ? uint16_t((c << 1) ^ 0x1021) : uint16_t(c << 1);
	}
	return c;
}

struct Frame {
	bool ack = false;
	int ver = kVersion;
	uint32_t nonce = 0;
	std::string call;
	bool snr_ok = false;
	int snr = 0;                         // dB, as the answering modem measured the caller (ACK only)
};

inline std::string encode(const Frame &f)
{
	std::string s(reinterpret_cast<const char *>(kMagic), 4);
	s += char(f.ver);
	s += f.ack ? 'A' : 'P';
	s += char(0);
	for (int i = 3; i >= 0; i--) s += char((f.nonce >> (8 * i)) & 0xFF);
	s += char(f.snr_ok ? int8_t(std::max(-127, std::min(127, f.snr))) : int8_t(-128));
	const std::string c = f.call.substr(0, kMaxCall);
	s += char(c.size());
	s += c;
	const uint16_t k = crc16(reinterpret_cast<const unsigned char *>(s.data()), s.size());
	s += char(k >> 8);
	s += char(k & 0xFF);
	return s;
}

// What the first bytes of a link are: probe frames (parsed), and whatever else (handed on to the other protocols
// unchanged, in order). Once a link's first bytes are not a probe frame, everything after passes straight through.
class Reader {
public:
	struct Out {
		std::vector<Frame> frames;
		std::string other;               // bytes that are not (part of) a probe frame
	};
	Out feed(const std::string &data)
	{
		Out o;
		if (through_) { o.other = data; return o; }
		buf_ += data;
		for (;;) {
			if (buf_.empty()) break;
			const size_t m = std::min<size_t>(buf_.size(), 4);
			if (buf_.compare(0, m, std::string(reinterpret_cast<const char *>(kMagic), m)) != 0) {   // not a probe: all of it is another protocol's
				o.other += buf_;
				buf_.clear();
				through_ = frames_ == 0;   // after a probe frame, more may follow (a second probe); else it is another protocol's stream
				break;
			}
			if (buf_.size() < kFixed) break;   // a frame begun
			const size_t n = static_cast<unsigned char>(buf_[12]);
			const size_t total = kFixed + n + 2;
			if (n > kMaxCall) { bad_++; o.other += buf_.substr(0, 1); buf_.erase(0, 1); continue; }
			if (buf_.size() < total) break;
			const unsigned char *p = reinterpret_cast<const unsigned char *>(buf_.data());
			const uint16_t want = uint16_t((p[total - 2] << 8) | p[total - 1]);
			if (crc16(p, total - 2) != want) { bad_++; o.other += buf_.substr(0, 1); buf_.erase(0, 1); continue; }
			Frame f;
			f.ver = p[4];
			f.ack = p[5] == 'A';
			f.nonce = (uint32_t(p[7]) << 24) | (uint32_t(p[8]) << 16) | (uint32_t(p[9]) << 8) | uint32_t(p[10]);
			f.snr_ok = int8_t(p[11]) != -128;
			f.snr = f.snr_ok ? int(int8_t(p[11])) : 0;
			f.call.assign(buf_, kFixed, n);
			if (p[5] == 'P' || p[5] == 'A') { o.frames.push_back(f); frames_++; }
			else bad_++;
			buf_.erase(0, total);
		}
		return o;
	}
	bool holding() const { return !buf_.empty(); }   // bytes held toward a frame not complete yet
	long bad() const { return bad_; }
	void reset() { *this = Reader(); }

private:
	std::string buf_;
	bool through_ = false;
	long frames_ = 0, bad_ = 0;
};

// What a modem reports of the link, from its front panel readouts (modem_panel.hpp ids), every one optional.
struct Extras {
	bool snr_ok = false;
	double snr = 0;                      // dB, the modem's own measure (VARA, XARA, ARDOP, Data2G, Aether)
	int level = 0;                       // the speed level or the PACTOR level
	double bps = 0;                      // the bit rate (0 = not given)
	bool retries_ok = false;
	double retries = 0;                  // frames repeated, rejected or tried again on the link
};

inline Extras extras_from_panel(const ModemPanel &p)
{
	Extras e;
	auto v = [&](const char *k, double &out) { auto it = p.value.find(k); if (it == p.value.end()) return false; out = it->second; return true; };
	double x = 0;
	if (v("snr", x)) { e.snr_ok = true; e.snr = x; }
	if (v("lvl", x) && x > 0) e.level = int(x);
	double tx = 0, rx = 0;
	const bool htx = v("bpstx", tx), hrx = v("bpsrx", rx);
	if (htx || hrx) e.bps = std::max(htx ? tx : 0.0, hrx ? rx : 0.0);
	else if (v("rate", x) && x > 0) e.bps = x * 8.0;   // KISS: bytes a second on the air, as Signum's own link measures it
	double r = 0;
	bool any = false;
	for (const char *k : {"resent", "rej", "rpt", "tries", "tmo"}) if (v(k, x)) { r += x; any = true; }
	if (any) { e.retries_ok = true; e.retries = r; }
	return e;
}

// One probe's outcome, from either end.
struct Result {
	bool ok = false;
	bool inbound = false;                // we answered it (the far station called us); else we called
	std::string peer;                    // the far station
	std::string kind;                    // the transport the link ran on ("vara-fm", "ax25", "kiss", "internet", ...)
	std::string via;                     // where: host:port, CALL-SSID via host:port
	std::string reason;                  // a failure's cause ("" on a pass)
	int64_t t = 0;                       // when (unix s)
	double connect_s = 0;                // calling to connected (a caller's)
	double rtt_s = 0;                    // PROBE sent to ACK in (a caller's pass)
	Extras ex;                           // what our modem reports of the link
	bool peer_snr_ok = false;
	int peer_snr = 0;                    // the S/N the far modem reports of us (its ACK)
	std::string json() const
	{
		char b[400];
		std::snprintf(b, sizeof b, ",\"t\":%lld,\"connect_s\":%.2f,\"rtt_s\":%.2f,\"snr\":%s,\"level\":%d,\"bps\":%.0f,\"retries\":%s,\"peer_snr\":%s}", (long long)t, connect_s, rtt_s,
		              ex.snr_ok ? (std::to_string(std::lround(ex.snr * 10) / 10.0)).c_str() : "null", ex.level, ex.bps, ex.retries_ok ? std::to_string(long(ex.retries)).c_str() : "null",
		              peer_snr_ok ? std::to_string(peer_snr).c_str() : "null");
		return std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"inbound\":" + (inbound ? "true" : "false") + ",\"peer\":" + jsonm::quote(peer) + ",\"transport\":" + jsonm::quote(kind) +
		       ",\"via\":" + jsonm::quote(via) + ",\"reason\":" + jsonm::quote(reason) + b;
	}
	// one line for the log and the history
	std::string text() const
	{
		char b[240];
		if (!ok) { std::snprintf(b, sizeof b, "%s over %s: FAILED: %s", peer.c_str(), kind.c_str(), reason.c_str()); return b; }
		int n = std::snprintf(b, sizeof b, "%s over %s: %s, connect %.1f s", peer.c_str(), kind.c_str(), inbound ? "answered" : "ACK", connect_s);
		if (!inbound) n += std::snprintf(b + n, sizeof b - size_t(n), ", round trip %.2f s", rtt_s);
		if (ex.snr_ok) n += std::snprintf(b + n, sizeof b - size_t(n), ", S/N %.1f dB", ex.snr);
		if (peer_snr_ok) n += std::snprintf(b + n, sizeof b - size_t(n), ", heard us at %d dB", peer_snr);
		if (ex.bps > 0) n += std::snprintf(b + n, sizeof b - size_t(n), ", %.0f bit/s", ex.bps);
		if (ex.level) n += std::snprintf(b + n, sizeof b - size_t(n), ", level %d", ex.level);
		if (ex.retries_ok && ex.retries > 0) n += std::snprintf(b + n, sizeof b - size_t(n), ", %ld retries", long(ex.retries));
		return b;
	}
};

}  // namespace signum::transport::probe
