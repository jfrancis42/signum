// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// vara.hpp: a VARA-style TCP host interface, so programs written for the VARA HF modem (Pat's
// varahf, Winlink Express, ...) drive Signum's P1/P2/P3 links. Over the air nothing changes:
// the other station is a P1/P2/P3 station, never a VARA one (docs/md/connections.md "VARA").
//
// Two TCP ports, as VARA's: commands on PORT (default 8300), CR-terminated ASCII lines both ways,
// and the link's data, raw bytes both ways, on PORT + 1. One client on each; a new connection
// replaces the old (a host program restarted after a crash gets in at once).
//
// Commands (the VARA HF ones that mean something for these modes): MYCALL, LISTEN ON/OFF,
// CONNECT, DISCONNECT, ABORT, BW500/BW2300/BW2750, CHAT ON/OFF, VERSION; COMPRESSION, PUBLIC,
// CWID, WINLINK SESSION and P2P SESSION are accepted and change nothing (compression is the
// protocol's own). Anything else: WRONG (CQFRAME, ENCRYPTION, ...: no counterpart here).
// Sent: OK/WRONG, CONNECTED src dst bw, DISCONNECTED, PENDING/CANCELPENDING (a call being
// answered), BUFFER n (bytes given and not yet acknowledged), BUSY ON/OFF, IAMALIVE every 60 s,
// SN with CHAT ON, PTT ON/OFF only with --vara-ptt (Signum keys the radio itself; a host program
// that keyed it too, slower, would hold it keyed into the far station's answer).
//
// While a command client is attached the station works as VARA does, and is put back when it
// leaves: calls answered only after LISTEN ON (VARA's default is off), automatic changeover on
// (PDuplex 1: a VARA host never hands over itself), no connect text (CMsg 0: the host program
// speaks first), MYCALL as the client sets it, BW500 = P2 at most. A link still up when the
// client leaves is ended (orderly; a call being placed is aborted).
//
// Plain POSIX sockets, non-blocking, pumped from the core's loop thread (never blocks).
#pragma once
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "tnc_core.hpp"
#include "json_mini.hpp"

namespace signum {

// Default TCP command port: 8300, VARA's (data on the next port). The only place it is defined.
constexpr int kVaraDefaultPort = 8300;

class VaraServer {
public:
	int port = kVaraDefaultPort;        // the command port (data: port + 1); 0 = off
	bool port_given = false;            // an explicit --vara: a bind failure stops the program
	std::string bind_addr = "127.0.0.1";
	bool ptt_notify = false;            // --vara-ptt on: send PTT ON/OFF

	// false (with err) only when the port was given explicitly and cannot be opened
	bool start(Core &core, std::string &err)
	{
		core_ = &core;
		if (port <= 0) return true;
		if (port > 65534) { err = "--vara: the data port (PORT + 1) must be 65535 or below"; return fail(err); }
		if (!listen_on(cmd_lfd_, port, err) || !listen_on(data_lfd_, port + 1, err)) return fail(err);
		core.on_rx([this](const std::string &t) { if (data_fd_ >= 0) data_out_ += t; rx_new_ = true; });
		std::fprintf(stderr, "[vara] VARA-style interface on tcp %s:%d (commands) and :%d (data)\n", bind_addr.c_str(), port, port + 1);
		if (bind_addr.rfind("127.", 0) != 0)
			std::fprintf(stderr, "[vara] WARNING: the VARA interface has no password and listens on %s: anyone who can reach it can key your radio\n", bind_addr.c_str());
		return true;
	}

	void pump()
	{
		if (cmd_lfd_ < 0) return;
		accept_new(cmd_lfd_, cmd_fd_, true);
		accept_new(data_lfd_, data_fd_, false);
		if (cmd_fd_ >= 0 && !read_cmds()) drop_cmd();
		if (data_fd_ >= 0 && !read_data()) drop_data();
		events();
		if (cmd_fd_ >= 0 && !flush(cmd_fd_, cmd_out_)) drop_cmd();
		if (data_fd_ >= 0 && !flush(data_fd_, data_out_)) drop_data();
		if (restore_pending_ && core_->link_state().state == Core::LinkState::STANDBY) restore();
	}

	void stop()
	{
		if (cmd_fd_ >= 0) drop_cmd();
		if (data_fd_ >= 0) drop_data();
		for (int *fd : {&cmd_lfd_, &data_lfd_}) if (*fd >= 0) { ::close(*fd); *fd = -1; }
	}

private:
	using Clock = std::chrono::steady_clock;
	static double secs(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }

	bool listen_on(int &fd, int p, std::string &err)
	{
		fd = ::socket(AF_INET, SOCK_STREAM, 0);
		int one = 1;
		::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(uint16_t(p));
		if (::inet_pton(AF_INET, bind_addr.c_str(), &a.sin_addr) != 1) { err = "--vara-bind: not an IPv4 address: " + bind_addr; return false; }
		if (::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0 || ::listen(fd, 4) < 0) {
			err = "vara: cannot listen on " + bind_addr + ":" + std::to_string(p) + ": " + std::strerror(errno);
			return false;
		}
		::fcntl(fd, F_SETFL, O_NONBLOCK);
		return true;
	}

	bool fail(const std::string &err)
	{
		for (int *fd : {&cmd_lfd_, &data_lfd_}) if (*fd >= 0) { ::close(*fd); *fd = -1; }
		if (port_given) return false;
		std::fprintf(stderr, "[vara] %s: VARA interface off (default port; give --vara PORT or --vara 0)\n", err.c_str());
		return true;
	}

	void accept_new(int lfd, int &fd, bool cmd)
	{
		for (;;) {
			const int c = ::accept(lfd, nullptr, nullptr);
			if (c < 0) return;
			::fcntl(c, F_SETFL, O_NONBLOCK);
			int one = 1;
			::setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
			if (cmd) {
				if (cmd_fd_ >= 0) { core_->log("[vara] a new command connection replaces the old one\n"); drop_cmd(); }
				cmd_fd_ = c;
				begin_session();
			} else {
				if (fd >= 0) { core_->log("[vara] a new data connection replaces the old one\n"); drop_data(); }
				fd = c;
				core_->log("[vara] data client connected\n");
			}
		}
	}

	// ---- the session: what a VARA host expects of the station, put back when it leaves ------------
	void begin_session()
	{
		if (restore_pending_) restore();            // (the last session's settings, before saving new ones)
		jsonm::Value v;
		jsonm::parse(core_->settings_json(), v);
		saved_call_ = v.str("mycall");
		saved_level_ = int(v.num("mylevel", 3));
		saved_pduplex_ = int(v.num("pduplex", 0));
		saved_cmsg_ = int(v.num("cmsg", 1));
		mycall_ = saved_call_;
		bw_ = 2300;
		chat_ = false;
		listen_ = false;
		outgoing_ = pending_ = false;
		const Core::LinkState L = core_->link_state();
		state_ = L.state;
		busy_ = -1;
		ptt_ = L.transmitting;
		last_buffer_ = 0;
		buf_t_ = alive_t_ = Clock::now();
		cmd_in_.clear(); cmd_out_.clear(); pre_.clear();
		core_->set_answer_calls(false);
		if (saved_pduplex_ != 1) core_->set("pduplex", "1");
		if (saved_cmsg_ != 0) core_->set("cmsg", "0");
		in_session_ = true;
		core_->log("[vara] command client connected: calls answered after LISTEN ON, automatic changeover on, no connect text\n");
	}

	void drop_cmd()
	{
		::close(cmd_fd_);
		cmd_fd_ = -1;
		cmd_out_.clear();
		if (!in_session_) return;
		in_session_ = false;
		const Core::LinkState L = core_->link_state();
		if (L.state == Core::LinkState::CONNECTED) { core_->log("[vara] command client left during a link: disconnecting\n"); core_->disconnect(); }
		else if (L.state == Core::LinkState::CALLING && outgoing_) core_->abort();
		restore_pending_ = true;                    // once the link has ended (MYcall cannot change during one)
		core_->log("[vara] command client disconnected\n");
	}

	void drop_data()
	{
		::close(data_fd_);
		data_fd_ = -1;
		data_out_.clear();
		core_->log("[vara] data client disconnected\n");
	}

	void restore()
	{
		restore_pending_ = false;
		core_->set_answer_calls(true);
		if (!saved_call_.empty() && core_->mycall() != saved_call_) core_->set("mycall", saved_call_);
		set_level(saved_level_);
		if (saved_pduplex_ != 1) core_->set("pduplex", std::to_string(saved_pduplex_));
		if (saved_cmsg_ != 0) core_->set("cmsg", std::to_string(saved_cmsg_));
		core_->log("[vara] station settings put back (MYcall " + saved_call_ + ", MYLevel " + std::to_string(saved_level_) +
		           ", PDuplex " + std::to_string(saved_pduplex_) + ", CMsg " + std::to_string(saved_cmsg_) + ", calls answered)\n");
	}

	void set_level(int want)
	{
		jsonm::Value v;
		jsonm::parse(core_->settings_json(), v);
		if (int(v.num("mylevel", 3)) != want) core_->set("mylevel", std::to_string(want));
	}
	void apply_bw() { set_level(bw_ == 500 ? std::min(saved_level_, 2) : saved_level_); }

	// ---- commands ---------------------------------------------------------------------------------
	void say(const std::string &line) { cmd_out_ += line; cmd_out_ += '\r'; }

	// 3 to 7 letters and digits, an optional -1..-15, -T or -R (VARA's rule)
	static bool valid_call(const std::string &c)
	{
		const size_t d = c.find('-');
		const std::string base = c.substr(0, d);
		if (base.size() < 3 || base.size() > 7) return false;
		for (char x : base) if (!std::isalnum(uint8_t(x))) return false;
		if (d == std::string::npos) return true;
		const std::string s = c.substr(d + 1);
		if (s == "T" || s == "R") return true;
		if (s.empty() || s.size() > 2 || !std::all_of(s.begin(), s.end(), [](char x) { return std::isdigit(uint8_t(x)); })) return false;
		const int n = std::atoi(s.c_str());
		return n >= 1 && n <= 15 && s[0] != '0';
	}

	bool read_cmds()
	{
		char buf[2048];
		for (;;) {
			const ssize_t r = ::recv(cmd_fd_, buf, sizeof buf, 0);
			if (r == 0) return false;
			if (r < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) break; if (errno == EINTR) continue; return false; }
			cmd_in_.append(buf, size_t(r));
		}
		size_t k;
		while ((k = cmd_in_.find_first_of("\r\n")) != std::string::npos) {
			const std::string line = cmd_in_.substr(0, k);
			cmd_in_.erase(0, k + 1);
			if (!line.empty()) command(line);
		}
		return cmd_in_.size() < 4096;               // (a client sending no line ends)
	}

	void command(const std::string &raw)
	{
		std::string line = raw;
		for (auto &c : line) c = char(std::toupper(uint8_t(c)));
		std::istringstream is(line);
		std::vector<std::string> w;
		for (std::string x; is >> x;) w.push_back(x);
		if (w.empty()) return;
		const std::string &c = w[0];
		auto arg = [&](size_t i) { return i < w.size() ? w[i] : std::string(); };
		const Core::LinkState L = core_->link_state();
		if (c == "MYCALL") {
			if (w.size() < 2 || w.size() > 6) return say("WRONG");
			for (size_t i = 1; i < w.size(); i++) if (!valid_call(w[i])) return say("WRONG");
			if (L.state != Core::LinkState::STANDBY && w[1] != core_->mycall()) return say("WRONG");   // not during a link
			if (w[1] != core_->mycall()) core_->set("mycall", w[1]);
			if (core_->mycall() != w[1]) return say("WRONG");
			mycall_ = w[1];                             // (calls 2-5: accepted, not answered to: one call per station here)
			return say("OK");
		}
		if (c == "LISTEN" && (arg(1) == "ON" || arg(1) == "OFF") && w.size() == 2) {
			listen_ = arg(1) == "ON";
			core_->set_answer_calls(listen_);
			return say("OK");
		}
		if (c == "CHAT" && (arg(1) == "ON" || arg(1) == "OFF") && w.size() == 2) {
			chat_ = arg(1) == "ON";
			if (chat_) { listen_ = true; core_->set_answer_calls(true); }   // (VARA: CHAT ON includes LISTEN ON)
			return say("OK");
		}
		if (c == "CONNECT") {
			// CONNECT src dst; "via" digipeaters are VARA FM's
			if (w.size() != 3 || !valid_call(w[1]) || !valid_call(w[2])) return say("WRONG");
			if (L.state != Core::LinkState::STANDBY) return say("WRONG");
			if (w[1] != core_->mycall()) {
				core_->set("mycall", w[1]);
				if (core_->mycall() != w[1]) return say("WRONG");
				mycall_ = w[1];
			}
			conn_src_ = w[1]; conn_dst_ = w[2];
			outgoing_ = true;
			connect_t_ = Clock::now();
			say("OK");
			core_->log("[vara] CONNECT " + conn_src_ + " " + conn_dst_ + "\n");
			core_->connect(conn_dst_);
			return;
		}
		if ((c == "DISCONNECT" || c == "ABORT") && w.size() == 1) {
			say("OK");
			if (L.state == Core::LinkState::CONNECTED) { if (c == "ABORT") core_->abort(); else core_->disconnect(); }
			else if (L.state == Core::LinkState::CALLING) core_->abort();
			else { pre_.clear(); say("DISCONNECTED"); }
			return;
		}
		if ((c == "BW500" || c == "BW2300" || c == "BW2750") && w.size() == 1) {
			bw_ = std::atoi(c.c_str() + 2);
			apply_bw();
			return say("OK");
		}
		if (c == "VERSION" && w.size() == 1) return say("VERSION " + core_->version());
		if ((c == "COMPRESSION" && (arg(1) == "OFF" || arg(1) == "TEXT" || arg(1) == "FILES") && w.size() == 2) ||
		    ((c == "PUBLIC" || c == "CWID") && (arg(1) == "ON" || arg(1) == "OFF") && w.size() == 2) ||
		    ((c == "WINLINK" || c == "P2P") && arg(1) == "SESSION" && w.size() == 2))
			return say("OK");
		core_->log("[vara] command not supported: " + raw + "\n");
		say("WRONG");
	}

	// ---- data -------------------------------------------------------------------------------------
	bool read_data()
	{
		char buf[4096];
		for (;;) {
			const ssize_t r = ::recv(data_fd_, buf, sizeof buf, 0);
			if (r == 0) return false;
			if (r < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) break; if (errno == EINTR) continue; return false; }
			const Core::LinkState::State s = core_->link_state().state;
			if (s == Core::LinkState::CONNECTED) core_->send(std::string(buf, size_t(r)));
			else if (s == Core::LinkState::CALLING && outgoing_) pre_.append(buf, size_t(r));   // sent once the link is up
			else if (!dropped_note_) { dropped_note_ = true; core_->log("[vara] data with no link: dropped\n"); }
		}
		return true;
	}

	// ---- what the host hears: link events, BUFFER, BUSY, PTT, IAMALIVE ------------------------------
	void events()
	{
		const Core::LinkState L = core_->link_state();
		const auto now = Clock::now();
		const bool up = L.state == Core::LinkState::CONNECTED, was_up = state_ == Core::LinkState::CONNECTED;
		if (in_session_) {
			if (up && !was_up) {
				std::string src, dst;
				if (L.caller) { src = outgoing_ ? conn_src_ : core_->mycall(); dst = outgoing_ ? conn_dst_ : L.remote; }
				else { src = L.remote; dst = mycall_.empty() ? core_->mycall() : mycall_; }
				say("CONNECTED " + src + " " + dst + " " + (L.plevel >= 3 ? "2300" : "500"));
				pending_ = false;
				dropped_note_ = false;
				if (!pre_.empty()) { core_->send(pre_); pre_.clear(); }
			}
			if (L.state == Core::LinkState::CALLING && state_ == Core::LinkState::STANDBY && !L.caller && !outgoing_) { pending_ = true; say("PENDING"); }
		}
		// received data went to data_out_ (on_rx) before this, in service(): it goes out ahead of a DISCONNECTED
		if (in_session_ && rx_new_ && chat_ && L.snr_valid) {
			char b[32];
			std::snprintf(b, sizeof b, "SN %.1f", L.snr_db);
			say(b);
		}
		rx_new_ = false;
		if (in_session_ && L.state == Core::LinkState::STANDBY && state_ != Core::LinkState::STANDBY) {
			if (was_up || outgoing_) say("DISCONNECTED");
			if (pending_ && !was_up) say("CANCELPENDING");
			pending_ = outgoing_ = false;
			pre_.clear();
		}
		// a CONNECT the station did not take up (the PTT held for the radio's set-up, ...): the call's end
		if (in_session_ && outgoing_ && L.state == Core::LinkState::STANDBY && state_ == Core::LinkState::STANDBY && secs(connect_t_, now) > 2) {
			core_->log("[vara] the call did not start\n");
			say("DISCONNECTED");
			outgoing_ = false;
			pre_.clear();
		}
		state_ = L.state;
		if (!in_session_) return;
		const size_t buffered = L.tx_pending + pre_.size();
		if (buffered != last_buffer_ && (buffered == 0 || secs(buf_t_, now) >= 0.1)) {
			say("BUFFER " + std::to_string(buffered));
			last_buffer_ = buffered;
			buf_t_ = now;
		}
		if (L.busy >= 0 && L.busy != busy_) { if (busy_ >= 0 || L.busy) say(L.busy ? "BUSY ON" : "BUSY OFF"); busy_ = L.busy; }
		if (ptt_notify && L.transmitting != ptt_) say(L.transmitting ? "PTT ON" : "PTT OFF");
		ptt_ = L.transmitting;
		if (secs(alive_t_, now) >= 60) { say("IAMALIVE"); alive_t_ = now; }
	}

	bool flush(int fd, std::string &out)
	{
		while (!out.empty()) {
			const ssize_t w = ::send(fd, out.data(), out.size(), MSG_NOSIGNAL);
			if (w < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) break; if (errno == EINTR) continue; return false; }
			out.erase(0, size_t(w));
		}
		return out.size() < (1u << 20);             // a client that never reads
	}

	Core *core_ = nullptr;
	int cmd_lfd_ = -1, data_lfd_ = -1, cmd_fd_ = -1, data_fd_ = -1;
	std::string cmd_in_, cmd_out_, data_out_, pre_;
	bool in_session_ = false, restore_pending_ = false;
	std::string saved_call_, mycall_, conn_src_, conn_dst_;
	int saved_level_ = 3, saved_pduplex_ = 0, saved_cmsg_ = 1;
	int bw_ = 2300;
	bool chat_ = false, listen_ = false, outgoing_ = false, pending_ = false, rx_new_ = false, dropped_note_ = false;
	Core::LinkState::State state_ = Core::LinkState::STANDBY;
	int busy_ = -1;
	bool ptt_ = false;
	size_t last_buffer_ = 0;
	Clock::time_point buf_t_, alive_t_, connect_t_;
};

}  // namespace signum
