// station_log.hpp: a persistent log of links (feature 2). One JSON line per link to an append-only file
// (~/.local/state/signum/stationlog.jsonl by default). Self-contained: it is driven by snapshots of the data
// it needs, not by the Core type, so it unit-tests without the modem. Integration (later) calls on_state()
// each pump with a Snap built from Core::link_state(), and add_rx()/add_tx() with byte counts.
//
// Integrated 2026-11-30 (feature 2). Driven by snapshots so it unit-tests without the modem.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "os_compat.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace signum {

class StationLog {
public:
	// what the log needs each pump (built from Core::link_state() at integration)
	enum State { STANDBY = 0, CALLING = 1, CONNECTED = 2 };
	struct Snap {
		State state = STANDBY;
		bool caller = false;       // we placed the call
		int plevel = 0;            // 1-3 while connected
		std::string remote;        // the other station
		bool snr_valid = false;
		double snr_db = 0;
	};

	explicit StationLog(std::string path) : path_(std::move(path)) {}
	// Every record queued is on disk when this returns (the writer thread drains its queue, then ends).
	~StationLog()
	{
		{ std::lock_guard<std::mutex> g(mu_); stop_ = true; }
		cv_.notify_one();
		if (wr_.joinable()) wr_.join();
	}
	StationLog(const StationLog &) = delete;
	StationLog &operator=(const StationLog &) = delete;

	// now_unix: seconds since the epoch (UTC). freq_khz: 0 if unknown.
	void on_state(const Snap &s, double now_unix, double freq_khz)
	{
		const bool was_active = cur_.state != STANDBY;
		const bool now_active = s.state != STANDBY;
		if (!was_active && now_active) begin(s, now_unix, freq_khz);   // STANDBY -> CALLING/CONNECTED
		if (now_active) track(s, freq_khz);
		if (was_active && !now_active) finish(now_unix);              // back to STANDBY: write the record
		cur_ = s;
	}
	void add_rx(size_t n) { if (open_) rx_ += n; }
	void add_tx(size_t n) { if (open_) tx_ += n; }
	// the integration may set a human reason for the end (e.g. "QRT received", "no answer", "aborted")
	void set_reason(const std::string &r) { if (open_) reason_ = r; }

	// for tests: the last record written (the JSON line, without the trailing newline)
	const std::string &last_line() const { return last_; }
	bool record_open() const { return open_; }

	// Any other record (a decoded sounding: {"type":"sounding",...}), appended as given, one line.
	void note(const std::string &json_line) { append(json_line); }
private:
	Snap cur_;               // the last snapshot seen (for edge detection)
	std::string path_, remote_, reason_, last_;
	bool open_ = false, connected_ = false, caller_ = false;
	double start_ = 0, freq_ = 0;
	int lmin_ = 0, lmax_ = 0;
	double snr_best_ = 0, snr_worst_ = 0;
	bool snr_any_ = false;
	size_t rx_ = 0, tx_ = 0;

	void begin(const Snap &s, double now, double freq)
	{
		open_ = true; connected_ = false; caller_ = s.caller;
		remote_ = s.remote; reason_.clear();
		start_ = now; freq_ = freq;
		lmin_ = lmax_ = 0; snr_any_ = false; snr_best_ = snr_worst_ = 0; rx_ = tx_ = 0;
	}
	void track(const Snap &s, double freq)
	{
		if (s.state == CONNECTED) connected_ = true;
		if (!s.remote.empty()) remote_ = s.remote;           // the callee learns the caller's call on connect
		if (freq > 0) freq_ = freq;
		if (s.plevel > 0) { if (lmin_ == 0 || s.plevel < lmin_) lmin_ = s.plevel; if (s.plevel > lmax_) lmax_ = s.plevel; }
		if (s.snr_valid) {
			if (!snr_any_) { snr_best_ = snr_worst_ = s.snr_db; snr_any_ = true; }
			else { if (s.snr_db > snr_best_) snr_best_ = s.snr_db; if (s.snr_db < snr_worst_) snr_worst_ = s.snr_db; }
		}
	}
	void finish(double now)
	{
		if (!open_) return;
		last_ = record(now);
		append(last_);
		open_ = false;
	}

	static std::string utc(double t)
	{
		const time_t tt = time_t(t);
		tm g{};
		gmtime_r(&tt, &g);
		char b[32];
		std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &g);
		return b;
	}
	static std::string esc(const std::string &s)
	{
		std::string o;
		for (char c : s) {
			if (c == '"' || c == '\\') { o.push_back('\\'); o.push_back(c); }
			else if (c == '\n') o += "\\n";
			else if (uint8_t(c) < 0x20) { char x[8]; std::snprintf(x, sizeof x, "\\u%04x", c); o += x; }
			else o.push_back(c);
		}
		return o;
	}
	std::string record(double now) const
	{
		char b[640];
		std::string j = "{";
		j += "\"start\":\"" + utc(start_) + "\",\"end\":\"" + utc(now) + "\"";
		std::snprintf(b, sizeof b, ",\"seconds\":%.0f", now - start_); j += b;
		j += ",\"remote\":\"" + esc(remote_) + "\"";
		j += ",\"role\":\"" + std::string(caller_ ? "caller" : "callee") + "\"";
		j += std::string(",\"connected\":") + (connected_ ? "true" : "false");
		if (lmax_ > 0) { std::snprintf(b, sizeof b, ",\"level_min\":%d,\"level_max\":%d", lmin_, lmax_); j += b; }
		if (freq_ > 0) { std::snprintf(b, sizeof b, ",\"freq_khz\":%.2f", freq_); j += b; }
		if (snr_any_) { std::snprintf(b, sizeof b, ",\"snr_best\":%.1f,\"snr_worst\":%.1f", snr_best_, snr_worst_); j += b; }
		std::snprintf(b, sizeof b, ",\"rx_bytes\":%zu,\"tx_bytes\":%zu", rx_, tx_); j += b;
		if (!reason_.empty()) j += ",\"reason\":\"" + esc(reason_) + "\"";
		j += "}";
		return j;
	}
	// The file is written (and fsync'd) by a thread of its own, in order. on_state() runs in the audio loop, and an
	// fsync there took 48-382 ms on the build machine (2026-12-06; far longer on an SD card): the playback queue
	// (~40 ms) ran dry at the end of every link and the restart played a few ms of stale audio (suite 1m).
	std::mutex mu_;
	std::condition_variable cv_;
	std::deque<std::string> q_;
	bool stop_ = false;
	std::thread wr_;
	void append(const std::string &line)
	{
		if (path_.empty()) return;
		{
			std::lock_guard<std::mutex> g(mu_);
			q_.push_back(line);
			if (!wr_.joinable()) wr_ = std::thread([this] { writer(); });
		}
		cv_.notify_one();
	}
	void writer()
	{
		std::unique_lock<std::mutex> lk(mu_);
		for (;;) {
			cv_.wait(lk, [this] { return stop_ || !q_.empty(); });
			while (!q_.empty()) {
				const std::string l = std::move(q_.front());
				q_.pop_front();
				lk.unlock();
				write_line(l);
				lk.lock();
			}
			if (stop_) return;
		}
	}
	void write_line(const std::string &line) const
	{
		for (size_t k = 1; (k = path_.find('/', k)) != std::string::npos; k++) ::mkdir(path_.substr(0, k).c_str(), 0755);
		const int fd = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
		if (fd < 0) return;
		const std::string out = line + "\n";
		if (os::write(fd, out.data(), out.size()) < 0) { /* best effort */ }
		::fsync(fd);
		os::close(fd);
	}
};

}  // namespace signum
