// rig_hold.hpp: --rig-mode MODE[:PASSBAND] and --rig-power WATTS[:MAX]: keep the radio in the data mode, filter
// and power Signum needs, whatever band it is moved to (by Pat's QSY, the front panel, or another program).
//
// Through Hamlib's rigctld (the one --own-rigctld runs, or --rig-freq's), on a connection of its own, and only in
// standby (no call, no link): a radio is never re-moded while keyed or during a link. It reads the frequency every
// second; when it has moved (or every 30 s regardless, for a mode changed on the panel at the same frequency) it
// reads the mode and RFPOWER and sets whichever differs. Any rig Hamlib knows; the mode is Hamlib's name for it
// (PKTUSB for the IC-7300's USB-D, the FT-891's DATA-U); PASSBAND in Hz picks the filter (0 or none: leave it).
// PERCENT is the radio's RF POWER setting (Hamlib's RFPOWER level × 100), not watts: on an IC-7300 use the one
// --ic7300-power W sets (it prints it: "RF POWER: 104/255 (the radio shows 41 %)"), which goes with its tx-gain.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include "../training.hpp"   // (the no-radio guard: never opened in training)

#include "rigctl.hpp"          // tcp_connect

#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace radio {

class RigHold {
public:
	~RigHold() { stop(); }
	// "MODE[:PASSBAND]"; false: not that form
	bool set_mode(const std::string &spec)
	{
		const size_t c = spec.find(':');
		mode_ = spec.substr(0, c);
		if (mode_.empty() || mode_.find(' ') != std::string::npos) return false;
		passband_ = 0;
		if (c != std::string::npos) {
			char *e = nullptr;
			const long p = std::strtol(spec.c_str() + c + 1, &e, 10);
			if (*e || p < 0 || p > 20000) return false;
			passband_ = int(p);
		}
		return true;
	}
	// "PERCENT": the RF POWER setting, 1-100 % (the radio's own power control; actual watts depend on the drive)
	bool set_power(const std::string &spec)
	{
		char *e = nullptr;
		const double p = std::strtod(spec.c_str(), &e);
		if (spec.empty() || (*e && std::string(e) != "%") || !(p > 0) || p > 100) return false;
		power_ = p / 100.0;
		return true;
	}
	bool wanted() const { return !mode_.empty() || power_ > 0; }
	std::string describe() const
	{
		std::string s;
		if (!mode_.empty()) s += "mode " + mode_ + (passband_ ? " " + std::to_string(passband_) + " Hz" : std::string());
		if (power_ > 0) { char b[48]; std::snprintf(b, sizeof b, "%sRF POWER %g %%", s.empty() ? "" : ", ", power_ * 100); s += b; }
		return s;
	}
	bool start(const std::string &host, int port)
	{
		if (!wanted() || signum::training::no_radio("rigctld (--rig-mode/--rig-power)")) return false;
		host_ = host; port_ = port; run_ = true;
		th_ = std::thread([this] { loop(); });
		return true;
	}
	void stop()
	{
		run_ = false;
		if (th_.joinable()) th_.join();
	}
	void standby(bool on) { standby_ = on; }
	// The scheduler's hold for the frequency it moved to (docs/md/schedule.md): MODE[:PASSBAND] and RF POWER % in place
	// of the options' while set ("" / 0 = the option's). false: no hold runs (the caller sets them itself).
	bool override_hold(const std::string &mode, int power_pct)
	{
		if (!run_) return false;
		std::lock_guard<std::mutex> g(ov_m_);
		ov_mode_.clear(); ov_pb_ = 0;
		if (!mode.empty()) { RigHold t; if (t.set_mode(mode)) { ov_mode_ = t.mode_; ov_pb_ = t.passband_; } }
		ov_power_ = power_pct > 0 && power_pct <= 100 ? power_pct / 100.0 : 0;
		ov_changed_ = true;
		return true;
	}

private:
	std::string host_, mode_;
	int port_ = 0, passband_ = 0;
	double power_ = 0;
	std::atomic<bool> run_{false}, standby_{false};
	std::thread th_;
	std::mutex ov_m_;
	std::string ov_mode_;
	int ov_pb_ = 0;
	double ov_power_ = 0;
	bool ov_changed_ = false;
	int fd_ = -1;
	std::string buf_;

	static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	// one rigctld command; its answer lines (want of them, or up to an "RPRT n"); empty: no answer (connection closed)
	std::vector<std::string> ask(const std::string &cmd, size_t want)
	{
		std::vector<std::string> out;
		if (fd_ < 0) return out;
		const std::string c = cmd + "\n";
		if (::send(fd_, c.data(), c.size(), MSG_NOSIGNAL) != ssize_t(c.size())) { ::close(fd_); fd_ = -1; return out; }
		const double end = now() + 2.0;
		while (run_ && now() < end) {
			size_t k;
			while ((k = buf_.find('\n')) != std::string::npos) {
				std::string line = buf_.substr(0, k);
				buf_.erase(0, k + 1);
				out.push_back(line);
				if (line.compare(0, 5, "RPRT ") == 0 || out.size() >= want) return out;
			}
			char d[256];
			const ssize_t n = ::recv(fd_, d, sizeof d, MSG_DONTWAIT);
			if (n == 0) { ::close(fd_); fd_ = -1; out.clear(); return out; }
			if (n < 0) { std::this_thread::sleep_for(std::chrono::milliseconds(15)); continue; }
			buf_.append(d, size_t(n));
		}
		// no (whole) answer: start clean, so a late one is not read as the next command's
		::close(fd_); fd_ = -1; buf_.clear();
		return {};
	}
	void check(double hz)
	{
		std::string mode_ = this->mode_;               // the scheduler's hold, else the options'
		int passband_ = this->passband_;
		double power_ = this->power_;
		{
			std::lock_guard<std::mutex> g(ov_m_);
			if (!ov_mode_.empty()) { mode_ = ov_mode_; passband_ = ov_pb_; }
			if (ov_power_ > 0) power_ = ov_power_;
		}
		char khz[32];
		std::snprintf(khz, sizeof khz, "%.1f kHz", hz / 1000.0);
		if (!mode_.empty()) {
			const auto m = ask("m", 2);
			if (m.size() == 2 && m[0].compare(0, 5, "RPRT ") != 0) {
				const bool ok = m[0] == mode_ && (passband_ == 0 || std::atoi(m[1].c_str()) == passband_);
				if (!ok && standby_) {
					const auto r = ask("M " + mode_ + " " + std::to_string(passband_ ? passband_ : -1), 1);   // -1: keep the filter
					std::printf("[rig] %s: mode %s %s -> %s%s%s\n", khz, m[0].c_str(), m[1].c_str(), mode_.c_str(), passband_ ? (" " + std::to_string(passband_)).c_str() : "",
					            r.size() == 1 && r[0] == "RPRT 0" ? "" : " (the radio refused it)");
					std::fflush(stdout);
				}
			}
		}
		if (power_ > 0 && standby_) {
			const auto p = ask("l RFPOWER", 1);
			if (p.size() == 1 && p[0].compare(0, 5, "RPRT ") != 0) {
				const double cur = std::atof(p[0].c_str());
				if (std::fabs(cur - power_) > 0.015) {
					char v[32];
					std::snprintf(v, sizeof v, "%.4f", power_);
					const auto r = ask(std::string("L RFPOWER ") + v, 1);
					std::printf("[rig] %s: RF POWER %.0f %% -> %g %%%s\n", khz, cur * 100, power_ * 100,
					            r.size() == 1 && r[0] == "RPRT 0" ? "" : " (the radio refused it)");
					std::fflush(stdout);
				}
			}
		}
	}
	void loop()
	{
		double next_try = 0, last_ask = -1e9, last_check = -1e9, last_hz = -1;
		while (run_) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			if (!standby_) { last_hz = -1; continue; }          // after a link: check again at once
			const double t = now();
			if (fd_ < 0) {
				if (t < next_try) continue;
				fd_ = tcp_connect(host_, port_, 1000);
				next_try = t + 10.0;
				buf_.clear();
				if (fd_ < 0) continue;
				last_hz = -1;
			}
			if (t - last_ask < 1.0) continue;
			last_ask = t;
			const auto f = ask("f", 1);
			if (f.size() != 1 || f[0].empty() || f[0].find_first_not_of("0123456789") != std::string::npos) continue;
			const double hz = std::atof(f[0].c_str());
			bool ovc = false;
			{ std::lock_guard<std::mutex> g(ov_m_); ovc = ov_changed_; ov_changed_ = false; }
			if (hz != last_hz || ovc || t - last_check >= 30.0) {
				last_hz = hz; last_check = t;
				check(hz);
			}
		}
		if (fd_ >= 0) ::close(fd_);
		fd_ = -1;
	}
};

}  // namespace radio
