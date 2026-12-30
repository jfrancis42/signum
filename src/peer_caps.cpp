// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of peer_caps.hpp (out of the header, so that they build in parallel).
#include "peer_caps.hpp"

#include <cstdlib>

namespace signum {

std::string caps_body(const Caps &c)
{
	std::string b = "FE1";
	b += ";p" + c.product + ";v" + c.version;
	if (!c.enc.empty()) b += ";e" + caps_list(c.enc);
	if (!c.ver.empty()) b += ";a" + caps_list(c.ver);
	if (!c.otp.empty()) b += ";o" + caps_list(c.otp);
	if (c.sign) b += ";s1";
	if (c.pq) b += ";Q1";
	if (c.has_static) b += ";ks";
	if (!c.psk_id.empty()) b += ";q" + c.psk_id;
	if (!c.comp.empty()) {
		b += ";c";
		for (size_t i = 0; i < c.comp.size(); i++) b += (i ? "," : "") + c.comp[i];
	}
	// The GQTor tag changes letter whenever the waveform or frame format does, so two alpha builds that cannot
	// decode each other never agree on GQTor: g (original), G (2026-12-05, 13-bit length + offset ARQ),
	// N (2026-12-05, Newman-phase pilots), O (2026-12-06, scrambled bits, short ACK), R (2026-12-06, selective
	// repeat: a held-range report in ack-only frames), S (2026-12-07, the short ACK's new code: a short rate-1/3
	// code sent twice). An older build skips the unknown tag.
	if (!c.gqtor.empty()) b += ";S" + caps_list(c.gqtor);
	if (!c.timing.empty()) b += ";t" + c.timing;
	if (c.late_ms > 0) b += ";d" + std::to_string(c.late_ms);
	if (c.heard) b += ";h1";
	return b.substr(0, kCapsMaxBody);
}

Caps parse_caps(const std::string &b)
{
	Caps c;
	c.valid = false;
	if (b.size() < 3 || b.size() > kCapsMaxBody || b.compare(0, 2, "FE") != 0 || !std::isdigit(uint8_t(b[2])) || b[2] == '0') return c;
	for (char x : b) if (uint8_t(x) < 0x21 || uint8_t(x) > 0x7E) return c;
	c.format = b[2] - '0';
	size_t a = 3;
	if (a < b.size() && b[a] != ';') return c;
	auto nums = [](const std::string &v, std::vector<int> &out) {
		for (auto &s : split_list(v)) {
			if (s.empty() || s.size() > 4) return false;
			for (char d : s) if (!std::isdigit(uint8_t(d))) return false;
			out.push_back(std::stoi(s));
		}
		return true;
	};
	while (a < b.size()) {
		size_t e = b.find(';', a + 1);
		if (e == std::string::npos) e = b.size();
		const std::string f = b.substr(a + 1, e - a - 1);
		a = e;
		if (f.empty()) continue;
		const char t = f[0];
		const std::string v = f.substr(1);
		if (t == 'p') c.product = v;
		else if (t == 'v') c.version = v;
		else if (t == 'e') { if (!nums(v, c.enc)) return c; }
		else if (t == 'a') { if (!nums(v, c.ver)) return c; }
		else if (t == 'o') { if (!nums(v, c.otp)) return c; }
		else if (t == 's') c.sign = v == "1";
		else if (t == 'Q') c.pq = v == "1";
		else if (t == 'k') c.has_static = v.find('s') != std::string::npos;
		else if (t == 'q') c.psk_id = v;
		else if (t == 'c') c.comp = split_list(v);
		else if (t == 'S') { if (!nums(v, c.gqtor)) return c; }   // `g` / `G` / `N` / `O` / `R` (older GQTor waveforms and link formats) are skipped
		else if (t == 't') c.timing = v;
		else if (t == 'h') c.heard = v == "1";
		else if (t == 'd') { if (!v.empty() && v.size() <= 3 && std::isdigit(uint8_t(v[0])) && std::isdigit(uint8_t(v.back()))) c.late_ms = std::atoi(v.c_str()); }   // (a bad value: ignored, never a link failure)
		// other tags: a newer station's; skipped
	}
	c.valid = !c.product.empty();
	return c;
}

}  // namespace signum
