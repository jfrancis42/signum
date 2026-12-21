// event_notify.hpp: --on-event CMD — run a command on key events (link up/down, an incoming call, a stuck key,
// CPU starved), so Signum can drive a notifier (a webhook, Signal, MQTT, a light) without any of that living in
// Signum. CMD is run as `CMD <event> [args...]` (execvp, so a bare name is found on PATH), non-blocking.
//
// The fork+exec runs on a worker thread of its own, never the real-time audio loop: the loop only pushes a
// short event onto a queue (a quick lock), and the worker forks and execs. Finished children are reaped.
//
// Events (the first argument to CMD):
//   connected    <remote> <plevel>     a link came up
//   disconnected <remote>              a link (or a call) ended
//   incoming     <remote|?>            a call is being answered (we did not place it)
//   mqtt-collision <host> <instance>   (--mqtt) another Signum publishes under our --mqtt-id
//   stuck-key                          the radio was found keyed after our unkey (a second keying path)
//   cpu-starved                        the audio loop or the decodes are running late
//   sounding <call> <grid> <chan> <snr> <offset>   (SOUNDRx) a sounding was decoded; grid/chan may be empty
//   sync-held <peer> <path> <size> <held|waiting> <cap|type|airtime>   a sync file is first held back (docs/md/sync.md)
//   bundle <id> <status> <src> <dst> <next hop> <name>   a bundle's status changed (docs/md/bundles.md)
//   form <event> <src> <form> <version> <detail>   a form or a form report arrived, was sent, or waits for its form (docs/md/forms.md)
//   mail <event> <src> <dst> <subject>   mail received, sent to the internet, spooled, refused, bounced (docs/md/gateways.md)
//   spacewx <published|received> <source> <text>   a space-weather bulletin (docs/md/gateways.md)
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <sys/wait.h>
#include <unistd.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace signum {

class EventNotify {
public:
	~EventNotify() { stop(); }
	void start(const std::string &cmd)
	{
		cmd_ = cmd;
		if (cmd_.empty()) return;
		run_ = true;
		th_ = std::thread([this] { loop(); });
	}
	void stop()
	{
		if (!run_) return;
		{ std::lock_guard<std::mutex> g(m_); run_ = false; }
		cv_.notify_all();
		if (th_.joinable()) th_.join();
	}
	bool on() const { return !cmd_.empty(); }

	// Push an event (quick: a lock and a notify; the worker thread does the fork/exec).
	void emit(const std::string &event, std::vector<std::string> args = {})
	{
		if (cmd_.empty()) return;
		args.insert(args.begin(), event);
		{ std::lock_guard<std::mutex> g(m_); if (q_.size() < 256) q_.push_back(std::move(args)); }
		cv_.notify_one();
	}

private:
	std::string cmd_;
	std::thread th_;
	std::mutex m_;
	std::condition_variable cv_;
	std::deque<std::vector<std::string>> q_;
	bool run_ = false;

	void loop()
	{
		while (true) {
			std::vector<std::string> ev;
			{
				std::unique_lock<std::mutex> lk(m_);
				cv_.wait(lk, [this] { return !run_ || !q_.empty(); });
				if (q_.empty()) { if (!run_) break; else continue; }
				ev = std::move(q_.front());
				q_.pop_front();
			}
			run_one(ev);
			while (::waitpid(-1, nullptr, WNOHANG) > 0) {}   // reap finished notifiers
		}
		while (::waitpid(-1, nullptr, WNOHANG) > 0) {}
	}
	void run_one(const std::vector<std::string> &ev)
	{
		const pid_t p = ::fork();
		if (p < 0) return;
		if (p == 0) {
			std::vector<char *> av;
			av.push_back(const_cast<char *>(cmd_.c_str()));
			for (const auto &a : ev) av.push_back(const_cast<char *>(a.c_str()));
			av.push_back(nullptr);
			::execvp(cmd_.c_str(), av.data());
			std::_Exit(127);                                 // exec failed
		}
		// parent: do not wait (reaped above / next time)
	}
};

}  // namespace signum
