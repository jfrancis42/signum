// rig_freq.hpp: --rig-freq HOST:PORT: the radio's frequency for the front panel, read from Hamlib's rigctld when
// the radio is keyed some other way (RTS through an interface: an FT-891 with a Digirig). With --ptt rig: the PTT's
// own connection reads it already (src/radio/ptt.hpp, freq_poll); this does the same on a connection of its own.
//
// Read only ("f", every 2 s), and only in standby (no call, no link): none during a link, where it would add CAT
// traffic for nothing. A thread of its own does the connecting and reading, so nothing here blocks the audio loop;
// the loop sets standby() and reads hz(). rigctld gone: tried again every 10 s.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include "../training.hpp"   // (the no-radio guard: never opened in training)

#include "rigctl.hpp"          // tcp_connect

#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace radio {

class RigFreq {
public:
	~RigFreq() { stop(); }
	// "HOST:PORT" or ":PORT" / "PORT" (127.0.0.1); false if it cannot be read
	bool start(const std::string &spec)
	{
		if (signum::training::no_radio("rigctld (--rig-freq)")) return false;
		std::string host = "127.0.0.1", port = spec;
		const size_t c = spec.rfind(':');
		if (c != std::string::npos) { if (c > 0) host = spec.substr(0, c); port = spec.substr(c + 1); }
		char *e = nullptr;
		const long p = std::strtol(port.c_str(), &e, 10);
		if (port.empty() || *e || p <= 0 || p > 65535) return false;
		host_ = host; port_ = int(p);
		run_ = true;
		th_ = std::thread([this] { loop(); });
		return true;
	}
	void stop()
	{
		run_ = false;
		if (th_.joinable()) th_.join();
	}
	void standby(bool on) { standby_ = on; }
	// The frequency in Hz; 0: not known (none read yet, or none for 10 s in standby). During a link the last one stands.
	double hz() const
	{
		const double h = hz_.load();
		if (h <= 0) return 0;
		return !standby_ || now() - t_.load() < 10.0 ? h : 0.0;
	}

private:
	std::string host_;
	int port_ = 0;
	std::atomic<bool> run_{false}, standby_{false};
	std::atomic<double> hz_{0}, t_{-1e9};
	std::thread th_;

	static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	void loop()
	{
		int fd = -1;
		double next_try = 0;
		std::string buf;
		double last_ask = -1e9;
		while (run_) {
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			if (!standby_) continue;
			const double t = now();
			if (fd < 0) {
				if (t < next_try) continue;
				fd = tcp_connect(host_, port_, 1000);
				next_try = t + 10.0;
				if (fd < 0) continue;
				buf.clear();
			}
			if (t - last_ask < 2.0) continue;
			last_ask = t;
			if (::send(fd, "f\n", 2, MSG_NOSIGNAL) != 2) { ::close(fd); fd = -1; continue; }
			// the answer: the frequency in Hz on a line (rigctld's plain protocol); "RPRT -n" when the radio did not answer
			const double end = t + 1.5;
			bool got = false;
			while (!got && run_ && now() < end) {
				char d[128];
				const ssize_t n = ::recv(fd, d, sizeof d, MSG_DONTWAIT);
				if (n == 0) { ::close(fd); fd = -1; break; }
				if (n < 0) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
				buf.append(d, size_t(n));
				size_t k;
				while ((k = buf.find('\n')) != std::string::npos) {
					const std::string line = buf.substr(0, k);
					buf.erase(0, k + 1);
					if (line.size() >= 4 && line.find_first_not_of("0123456789") == std::string::npos) { hz_ = std::atof(line.c_str()); t_ = now(); got = true; }
					else if (line.compare(0, 5, "RPRT ") == 0) got = true;
				}
			}
		}
		if (fd >= 0) ::close(fd);
	}
};

}  // namespace radio
