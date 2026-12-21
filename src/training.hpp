// training.hpp: training mode (docs/md/training.md). `--training NAME` puts the station in a separate training
// network of that name: its own state, settings and keys (under its own directory), no radio at all, links over
// TCP presented as simulated transports ("HF", "VHF packet", "VARA FM") at a chosen speed.
//
// What keeps training and real traffic apart (each on its own would do; together a slip in one is caught by the
// next):
//   1. Separate directories: XDG_STATE_HOME, XDG_CONFIG_HOME and SIGNUM_KEY_DIR are pointed into the training
//      directory before anything reads them, so every default path (sync folders, node key, station key, address
//      book, settings file, logs) is the training one, and the real ones are never opened. An explicit path option
//      outside the training directory is refused.
//   2. The transport handshake: a training station's preamble carries its network name (flag bit 3) and the Noise
//      prologue mixes it in, so a real and a training station, or two training networks, never complete a link.
//   3. Bundles and node records carry the network name, signed: a station refuses anything of another network
//      (a real station refuses everything that carries one), so nothing can cross even by a copied folder.
//   4. No radio: the audio loop is not run, the sound card, PTT, rigctld, CAT, GPS, AGW and VARA modem are never
//      opened, and each of those layers refuses to open in training (no_radio_guard): a slip aborts, it never keys.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace signum::training {

// The process's training network: "" = a real station. Set once at start (main), read everywhere.
struct Mode {
	std::string name;          // the network
	std::string root;          // the training directory (its state, config, keys)
	std::string speed = "fast";// instant | fast | real | a factor
	double factor = 20;        // how much faster than real: 0 = instant (no shaping)
	std::string source;        // "command line" or "settings file" (where --training came from)
	std::string real_config;   // the real settings file (to leave training from the GUI), "" = none
	int restart_code = 0;      // the exit status after the Training switch asked for a restart (75: a service restarts)
};
constexpr int kRestartCode = 75;   // EX_TEMPFAIL: systemd's Restart=on-failure starts Signum again
inline Mode &mode() { static Mode m; return m; }
inline const std::string &net() { return mode().name; }
inline bool on() { return !mode().name.empty(); }

// A network name: 1-32 of A-Z a-z 0-9 _ - (it goes in file names, record fields and the handshake).
inline bool valid_name(const std::string &n)
{
	if (n.empty() || n.size() > 32) return false;
	for (char c : n) if (!(std::isalnum((unsigned char)c) || c == '_' || c == '-')) return false;
	return true;
}

// The speed dial: instant (no delays), fast (20 times real; `fast:N` or a bare N for 2-100), real (1).
inline bool parse_speed(const std::string &s, double &factor)
{
	if (s == "instant") { factor = 0; return true; }
	if (s == "real") { factor = 1; return true; }
	if (s == "fast") { factor = 20; return true; }
	std::string v = s.compare(0, 5, "fast:") == 0 ? s.substr(5) : s;
	char *e = nullptr;
	const double f = std::strtod(v.c_str(), &e);
	if (e == v.c_str() || *e || !(f >= 1 && f <= 100)) return false;
	factor = f;
	return true;
}

// A simulated transport: what a TCP link between training stations pretends to be. Speeds are the measured or
// documented figures (docs/md/transports.md, routing.md): Signum's HF link 120 B/s (the router's prior is 150, a
// GQTor link measured 3.7 kbit/s at its best; a typical HF sync is slower), AX.25 1200 measured 125 B/s through
// Dire Wolf, VARA FM about 800 B/s (VARA's own figures; not measured here). setup_s: the call and link set-up
// (an HF call scans and answers: ~25 s; packet SABM/UA: ~4 s; VARA FM: ~6 s). latency_s: each direction's delay
// per burst (half-duplex turnarounds, key-up, the far end's ACK), applied per chunk.
struct Profile {
	const char *kind;          // the address-book transport word
	const char *label;         // what the displays call it
	double bps;                // bytes/s at real speed
	double setup_s;            // call set-up at real speed
	double latency_s;          // one-way delay per burst at real speed
	double prior_rf_bps;       // what the router assumes before measuring (route.hpp)
};
inline const Profile *profile(const std::string &kind)
{
	static const Profile p[] = {
	    {"sim-hf", "HF (simulated)", 120, 25, 2.0, 120},
	    {"sim-vhf", "VHF packet 1200 (simulated)", 125, 4, 0.6, 125},
	    {"sim-vara-fm", "VARA FM (simulated)", 800, 6, 0.4, 800},
	};
	for (const Profile &x : p) if (kind == x.kind) return &x;
	return nullptr;
}
inline bool sim_kind(const std::string &k) { return profile(k) != nullptr; }

// The shaping at a speed factor (0 = instant: none).
struct Shape {
	double bps = 0;            // 0 = unlimited
	double setup_s = 0, latency_s = 0;
};
inline Shape shape_for(const Profile &p, double factor)
{
	Shape s;
	if (factor <= 0) return s;
	s.bps = p.bps * factor;
	s.setup_s = p.setup_s / factor;
	s.latency_s = p.latency_s / factor;
	return s;
}
// The time `bytes` take on such a link, set-up and one burst's latency included (what a person should expect):
// the unit tests check the shaping layer against this.
inline double expected_s(const Shape &s, double bytes) { return s.setup_s + s.latency_s + (s.bps > 0 ? bytes / s.bps : 0); }

// The channel clock of one direction: bytes are let through at bps; each chunk arrives latency_s after it has been
// "sent". admit(now, n): how many of n waiting bytes may go now (at most `chunk`), and when they arrive (at).
struct Clock {
	double free_t = 0;         // when the channel is free again
	size_t admit(const Shape &s, double now, size_t waiting, double &at, size_t chunk = 256)
	{
		if (waiting == 0) return 0;
		if (s.bps <= 0) { at = now + s.latency_s; return waiting; }
		if (now < free_t) return 0;
		const size_t n = waiting < chunk ? waiting : chunk;
		const double start = free_t > now - 0.05 ? free_t : now;   // (a channel just freed keeps its pace)
		free_t = start + double(n) / s.bps;
		at = free_t + s.latency_s;
		return n;
	}
};

// The good hours of a simulated link (an address-book option `hours=06-18`, UTC, `hours=22-04` wraps midnight,
// several ranges with commas): a call outside them does not connect. Empty = always.
inline bool parse_hours(const std::string &spec, unsigned &mask)
{
	mask = 0;
	if (spec.empty()) { mask = 0xFFFFFFu; return true; }
	size_t p = 0;
	while (p <= spec.size()) {
		size_t c = spec.find(',', p);
		const std::string r = spec.substr(p, c == std::string::npos ? std::string::npos : c - p);
		int a = -1, b = -1;
		if (std::sscanf(r.c_str(), "%d-%d", &a, &b) != 2 || a < 0 || a > 23 || b < 0 || b > 24) return false;
		// a-b: from a:00 to b:00 (b excluded), across midnight when b < a; a == b: the whole day
		int h = a;
		do { mask |= 1u << h; h = (h + 1) % 24; } while (h != b % 24);
		if (c == std::string::npos) break;
		p = c + 1;
	}
	return mask != 0;
}

// The radio layers' guard: true when this process is a training station, which must never open a radio, a sound
// card, a PTT line, rigctld, CAT or GPS. Each of those layers calls it before opening anything and refuses (and the
// audio loop's entry aborts the program): a structural check, so a slip elsewhere cannot key a transmitter.
inline bool no_radio(const char *what)
{
	if (!on()) return false;
	std::fprintf(stderr, "[training] refused: %s (a training station never opens a radio, sound card, PTT, rigctld, CAT or GPS)\n", what);
	return true;
}

}  // namespace signum::training
