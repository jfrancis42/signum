// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// hfsim-bridge: a realistic HF channel between two signum FIFO-link instances, for simulated on-air
// testing without a radio. signum's FIFO link is per-sample lockstep S16LE @ 9600 Hz (--audio-in/out):
// each sample it ticks, writes its TX sample, then BLOCKING-reads one RX sample. This bridge sits in the
// middle: it forwards A's TX stream through an hfsim channel (A->B) to B's RX, and B's TX through a
// SECOND channel (B->A) to A's RX — two independent instances, because the real forward/return paths are
// not reciprocal (the README's point, and it matters for honest ARQ testing).
//
// Lockstep deadlock avoidance: each station blocks reading its RX FIFO, so if the bridge buffered a block
// before producing any output both stations would block forever. We PRE-FILL each RX FIFO with `latency`
// silence samples at startup, which lets each station produce its first `latency` TX samples; the bridge
// then runs one thread per direction, reading a block of TX and writing the degraded block to the peer's
// RX. Standing latency ~= `latency` samples each way.
//
// Build: g++ -std=c++17 -O2 -I ~/Dropbox/build/atmos/include tools/hfsim-bridge.cpp -o hfsim-bridge -pthread
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>
#include "hfsim/hfchan.hpp"
#include "hfsim/hfstream.hpp"

static hfsim::Channel preset(const std::string &name, double fs) {
	if (name == "quiet_rural") return hfsim::Channel::quiet_rural(fs);
	if (name == "residential") return hfsim::Channel::residential(fs);
	if (name == "noisy_urban") return hfsim::Channel::noisy_urban(fs);
	if (name == "polar_flutter") return hfsim::Channel::polar_flutter(fs);
	if (name == "nvis") return hfsim::Channel::nvis_nearby_storm(fs);
	if (name == "clean") { hfsim::Channel c; c.fs = fs; c.prop.fs = fs; c.snr_db = 99; return c; }   // passthrough (sanity)
	std::fprintf(stderr, "hfsim-bridge: unknown preset '%s' (quiet_rural|residential|noisy_urban|polar_flutter|nvis|clean)\n", name.c_str());
	std::exit(2);
}

static std::atomic<bool> g_stop{false};

// one direction: read 16-bit samples from `in`, degrade through `st`, write to `out`
static void pump(int in, int out, hfsim::Stream st, int blk, double scale, const char *tag) {
	const size_t B = size_t(blk);
	std::vector<int16_t> ibuf(B), obuf(B);
	std::vector<float> f(B);
	while (!g_stop.load()) {
		size_t got = 0;
		while (got < size_t(blk) * 2) {
			ssize_t r = ::read(in, reinterpret_cast<char *>(ibuf.data()) + got, size_t(blk) * 2 - got);
			if (r <= 0) { std::fprintf(stderr, "[hfsim-bridge] %s: peer gone\n", tag); g_stop.store(true); return; }
			got += size_t(r);
		}
		for (int i = 0; i < blk; i++) f[size_t(i)] = float(ibuf[size_t(i)]) / float(scale);
		st.process(f.data(), f.data(), size_t(blk));
		for (int i = 0; i < blk; i++) { double v = double(f[size_t(i)]) * scale; obuf[size_t(i)] = int16_t(std::max(-32767.0, std::min(32767.0, v))); }
		size_t put = 0;
		while (put < size_t(blk) * 2) {
			ssize_t w = ::write(out, reinterpret_cast<char *>(obuf.data()) + put, size_t(blk) * 2 - put);
			if (w <= 0) { std::fprintf(stderr, "[hfsim-bridge] %s: write gone\n", tag); g_stop.store(true); return; }
			put += size_t(w);
		}
	}
}

int main(int argc, char **argv) {
	std::string aout, ain, bout, bin, pname = "residential";
	double snr = -1, scale = 8000.0, fs = 9600;
	int blk = 64, latency = -1;
	uint64_t seed = 0xC0FFEE;
	auto need = [&](int &i) -> const char * { if (i + 1 >= argc) { std::fprintf(stderr, "missing value after %s\n", argv[i]); std::exit(2); } return argv[++i]; };
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a == "--a-out") aout = need(i);
		else if (a == "--a-in") ain = need(i);
		else if (a == "--b-out") bout = need(i);
		else if (a == "--b-in") bin = need(i);
		else if (a == "--preset") pname = need(i);
		else if (a == "--snr") snr = std::atof(need(i));
		else if (a == "--scale") scale = std::atof(need(i));
		else if (a == "--block") blk = std::atoi(need(i));
		else if (a == "--latency") latency = std::atoi(need(i));
		else if (a == "--seed") seed = std::strtoull(need(i), nullptr, 0);
		else { std::fprintf(stderr, "hfsim-bridge: unknown arg %s\n", a.c_str()); return 2; }
	}
	if (aout.empty() || ain.empty() || bout.empty() || bin.empty()) {
		std::fprintf(stderr, "usage: hfsim-bridge --a-out F --a-in F --b-out F --b-in F [--preset P] [--snr dB] [--block N] [--latency N] [--scale S] [--seed H]\n");
		return 2;
	}
	if (latency < 0) latency = 2 * blk;
	hfsim::Channel chAB = preset(pname, fs), chBA = preset(pname, fs);
	if (snr >= 0) { chAB.snr_db = snr; chBA.snr_db = snr; }

	// Open order mirrors signum's: it opens its --audio-in O_RDONLY (blocks until a writer), then --audio-out.
	// The bridge is the writer of each station's in-FIFO and the reader of each station's out-FIFO.
	const int a_out_fd = ::open(aout.c_str(), O_RDONLY);   // read A's TX
	const int b_out_fd = ::open(bout.c_str(), O_RDONLY);   // read B's TX
	const int a_in_fd = ::open(ain.c_str(), O_WRONLY);     // write A's RX
	const int b_in_fd = ::open(bin.c_str(), O_WRONLY);     // write B's RX
	if (a_out_fd < 0 || b_out_fd < 0 || a_in_fd < 0 || b_in_fd < 0) { std::perror("hfsim-bridge open"); return 1; }

	// pre-fill each RX FIFO with `latency` silence so neither station blocks on its first read (deadlock break)
	std::vector<int16_t> zero(size_t(latency), 0);
	(void)!::write(a_in_fd, zero.data(), zero.size() * 2);
	(void)!::write(b_in_fd, zero.data(), zero.size() * 2);

	std::fprintf(stderr, "[hfsim-bridge] preset=%s snr=%s block=%d latency=%d scale=%.0f — A<->B through two channels\n",
	             pname.c_str(), snr >= 0 ? std::to_string(snr).c_str() : "preset", blk, latency, scale);

	hfsim::Stream sAB(chAB, seed), sBA(chBA, seed ^ 0x9E3779B97F4A7C15ull);
	sAB.lookahead = sBA.lookahead = 128;   // the fading needs the quadrature part, which needs signal after each sample (simulators.md)
	std::thread tAB(pump, a_out_fd, b_in_fd, std::move(sAB), blk, scale, "A->B");
	std::thread tBA(pump, b_out_fd, a_in_fd, std::move(sBA), blk, scale, "B->A");
	tAB.join();
	tBA.join();
	std::fprintf(stderr, "[hfsim-bridge] done\n");
	return 0;
}
