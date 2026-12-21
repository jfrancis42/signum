// sched_rig.hpp: the scheduler's frequency changes through rigctld (docs/md/schedule.md). One job at a time on a
// thread of its own (a rigctld can take seconds to answer), so nothing here blocks the audio loop: put() a job,
// take() its result later. A job connects, sets the frequency (F), the mode and filter (M) and the RF POWER
// (L RFPOWER) when given, reads the frequency back (f) and closes. Never used to key the radio.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace signum {
namespace sched {

class SchedRig {
public:
	struct Job { long id = 0; double hz = 0; std::string mode; int passband = 0; int power_pct = 0; };
	struct Result { long id = 0; bool ok = false; double hz = 0; std::string text; };

	~SchedRig() { stop(); }
	// "HOST:PORT", ":PORT" or "PORT" (127.0.0.1); false: not an address
	bool set_endpoint(const std::string &spec)
	{
		std::string host = "127.0.0.1", port = spec;
		const size_t c = spec.rfind(':');
		if (c != std::string::npos) { if (c > 0) host = spec.substr(0, c); port = spec.substr(c + 1); }
		char *e = nullptr;
		const long p = std::strtol(port.c_str(), &e, 10);
		if (port.empty() || *e || p <= 0 || p > 65535) return false;
		std::lock_guard<std::mutex> g(m_);
		host_ = host; port_ = int(p);
		if (!th_.joinable()) { run_ = true; th_ = std::thread([this] { loop(); }); }
		return true;
	}
	bool configured() const { std::lock_guard<std::mutex> g(m_); return port_ > 0; }
	std::string endpoint() const { std::lock_guard<std::mutex> g(m_); return port_ > 0 ? host_ + ":" + std::to_string(port_) : std::string(); }
	void stop()
	{
		{ std::lock_guard<std::mutex> g(m_); run_ = false; }
		cv_.notify_all();
		if (th_.joinable()) th_.join();
	}
	// non-blocking for the loop: false if the lock is busy (try again next time)
	bool put(const Job &j)
	{
		std::unique_lock<std::mutex> g(m_, std::try_to_lock);
		if (!g.owns_lock()) return false;
		jobs_.push_back(j);
		cv_.notify_all();
		return true;
	}
	bool take(Result &r)
	{
		std::unique_lock<std::mutex> g(m_, std::try_to_lock);
		if (!g.owns_lock() || res_.empty()) return false;
		r = res_.front();
		res_.erase(res_.begin());
		return true;
	}

private:
	mutable std::mutex m_;
	std::condition_variable cv_;
	std::thread th_;
	bool run_ = false;
	std::string host_;
	int port_ = 0;
	std::vector<Job> jobs_;
	std::vector<Result> res_;

	static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	// one command; its answer lines (up to `want`, or an "RPRT n"); empty: no answer
	static std::vector<std::string> ask(int fd, std::string &buf, const std::string &cmd, size_t want)
	{
		std::vector<std::string> out;
		const std::string c = cmd + "\n";
		if (::send(fd, c.data(), c.size(), MSG_NOSIGNAL) != ssize_t(c.size())) return out;
		const double end = now() + 5.0;
		while (now() < end) {
			size_t k;
			while ((k = buf.find('\n')) != std::string::npos) {
				out.push_back(buf.substr(0, k));
				buf.erase(0, k + 1);
				if (out.back().compare(0, 5, "RPRT ") == 0 || out.size() >= want) return out;
			}
			char d[256];
			const ssize_t n = ::recv(fd, d, sizeof d, MSG_DONTWAIT);
			if (n == 0) return {};
			if (n < 0) { std::this_thread::sleep_for(std::chrono::milliseconds(15)); continue; }
			buf.append(d, size_t(n));
		}
		return {};
	}
	// a TCP connection within timeout_ms; -1 if none (its own, so this header needs no other object file)
	static int connect_to(const std::string &host, int port, int timeout_ms)
	{
		addrinfo hints{}, *res = nullptr;
		hints.ai_socktype = SOCK_STREAM;
		if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return -1;
		int fd = -1;
		for (addrinfo *a = res; a && fd < 0; a = a->ai_next) {
			fd = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
			if (fd < 0) continue;
			const int fl = ::fcntl(fd, F_GETFL, 0);
			::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
			int r = ::connect(fd, a->ai_addr, a->ai_addrlen);
			if (r != 0) {
				pollfd p{fd, POLLOUT, 0};
				int err = 0;
				socklen_t el = sizeof err;
				if (::poll(&p, 1, timeout_ms) != 1 || ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err != 0) { ::close(fd); fd = -1; continue; }
			}
			::fcntl(fd, F_SETFL, fl);
		}
		::freeaddrinfo(res);
		return fd;
	}
	static bool rprt_ok(const std::vector<std::string> &a) { return !a.empty() && a.back() == "RPRT 0"; }

	Result run_job(const Job &j, const std::string &host, int port)
	{
		Result r;
		r.id = j.id;
		const int fd = connect_to(host, port, 2000);
		if (fd < 0) { r.text = "rigctld at " + host + ":" + std::to_string(port) + " not reachable"; return r; }
		std::string buf;
		char b[64];
		if (j.hz > 0) {
			std::snprintf(b, sizeof b, "F %.0f", j.hz);
			if (!rprt_ok(ask(fd, buf, b, 1))) { r.text = std::string("rigctld refused ") + b; ::close(fd); return r; }
		}
		if (!j.mode.empty()) {
			std::snprintf(b, sizeof b, "M %s %d", j.mode.c_str(), j.passband);
			if (!rprt_ok(ask(fd, buf, b, 1))) r.text += std::string(r.text.empty() ? "" : "; ") + "rigctld refused " + b;
		}
		if (j.power_pct > 0) {
			std::snprintf(b, sizeof b, "L RFPOWER %.2f", j.power_pct / 100.0);
			if (!rprt_ok(ask(fd, buf, b, 1))) r.text += std::string(r.text.empty() ? "" : "; ") + "rigctld refused " + b;
		}
		const auto f = ask(fd, buf, "f", 1);
		::close(fd);
		if (f.empty() || f[0].compare(0, 5, "RPRT ") == 0) { r.text = "no frequency read back" + (r.text.empty() ? std::string() : "; " + r.text); return r; }
		r.hz = std::atof(f[0].c_str());
		r.ok = r.hz > 0;
		if (!r.ok) r.text = "frequency read back as " + f[0];
		return r;
	}
	void loop()
	{
		std::unique_lock<std::mutex> g(m_);
		while (run_) {
			if (jobs_.empty()) { cv_.wait_for(g, std::chrono::milliseconds(500)); continue; }
			const Job j = jobs_.front();
			jobs_.erase(jobs_.begin());
			const std::string host = host_;
			const int port = port_;
			g.unlock();
			const Result r = run_job(j, host, port);
			g.lock();
			res_.push_back(r);
		}
	}
};

}  // namespace sched
}  // namespace signum
