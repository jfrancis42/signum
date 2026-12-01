// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// ardop.hpp: an ARDOP-compatible TCP host interface, so programs written for an ARDOP TNC (Pat's
// `ardop` transport, and anything that speaks ardopcf's host protocol) drive Signum's P1/P2/P3
// links. ARDOP is an *open* connected-mode ARQ host protocol, so this is the open counterpart of
// the VARA-style interface (src/vara.hpp); over the air nothing changes — the far station is still
// a P1/P2/P3 station, never an ARDOP one (docs/md/connections.md "ARDOP").
//
// Two TCP ports, as an ARDOP TNC's: a command channel on PORT (default 8515), CR-terminated ASCII
// both ways, and the link's data on PORT + 1, framed. One client on each; a new connection replaces
// the old. The wire protocol follows ardopcf and Pat/wl2k-go (the interop ground truth):
//
//   * Command channel: CR (0x0D) terminated lines, case-insensitive in, UPPERCASE tokens out. There
//     is NO generic "OK": a set echoes "CMD now VALUE", a query echoes "CMD VALUE", and an error is
//     "FAULT <text>". Async indications: NEWSTATE <state>, CONNECTED <call> <bw>, DISCONNECTED,
//     PENDING/CANCELPENDING, TARGET <call>, BUFFER <n>, BUSY TRUE/FALSE, STATUS <text>, and
//     PTT TRUE/FALSE only with --ardop-ptt (Signum keys the radio itself).
//   * Data channel: host -> TNC is [u16 big-endian length][payload] (no tag); TNC -> host is
//     [u16 big-endian length][3-byte tag][payload] with the tag counted in the length. Received
//     link data carries the "ARQ" tag (what Pat delivers to the connection).
//   * Commands handled: INITIALIZE, MYCALL, GRIDSQUARE, MYAUX, ARQBW (200/500/1000/2000 MAX|FORCED),
//     ARQTIMEOUT, PROTOCOLMODE ARQ|FEC, LISTEN TRUE|FALSE, AUTOBREAK/CODEC/FSKONLY/CWID (accepted),
//     DRIVELEVEL/FECMODE/FECREPEATS (accepted), ARQCALL <target> <repeat>, DISCONNECT, ABORT,
//     PURGEBUFFER, BUFFER, STATE, SENDID, VERSION. Anything else: FAULT.
//
// While a command client is attached the station works as a host-driven ARQ TNC and is put back
// when it leaves: calls answered only after LISTEN TRUE, automatic changeover on (PDuplex 1: an
// ARDOP host never hands over itself), no connect text (CMsg 0), MYcall as the client sets it,
// ARQBW <= 500 limits links to P2. A link still up when the client leaves is ended.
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
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "tnc_core.hpp"
#include "json_mini.hpp"

namespace signum {

// Default TCP command port: 8515, an ARDOP TNC's (data on the next port). The only place it is defined.
constexpr int kArdopDefaultPort = 8515;

class ArdopServer {
public:
	int port = kArdopDefaultPort;        // the command port (data: port + 1); 0 = off
	bool port_given = false;             // an explicit --ardop: a bind failure stops the program
	std::string bind_addr = "127.0.0.1";
	bool ptt_notify = false;             // --ardop-ptt on: send PTT TRUE/FALSE

	// false (with err) only when the port was given explicitly and cannot be opened
	bool start(Core &core, std::string &err)
	{
		core_ = &core;
		if (port <= 0) return true;
		if (port > 65534) { err = "--ardop: the data port (PORT + 1) must be 65535 or below"; return fail(err); }
		if (!listen_on(cmd_lfd_, port, err) || !listen_on(data_lfd_, port + 1, err)) return fail(err);
		core.on_rx([this](const std::string &t) { if (data_fd_ >= 0 && !t.empty()) frame_out("ARQ", t); rx_new_ = true; });
		std::fprintf(stderr, "[ardop] ARDOP host interface on tcp %s:%d (commands) and :%d (data)\n", bind_addr.c_str(), port, port + 1);
		if (bind_addr.rfind("127.", 0) != 0)
			std::fprintf(stderr, "[ardop] WARNING: the ARDOP interface has no password and listens on %s: anyone who can reach it can key your radio\n", bind_addr.c_str());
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
		if (::inet_pton(AF_INET, bind_addr.c_str(), &a.sin_addr) != 1) { err = "--ardop-bind: not an IPv4 address: " + bind_addr; return false; }
		if (::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0 || ::listen(fd, 4) < 0) {
			err = "ardop: cannot listen on " + bind_addr + ":" + std::to_string(p) + ": " + std::strerror(errno);
			return false;
		}
		::fcntl(fd, F_SETFL, O_NONBLOCK);
		return true;
	}

	bool fail(const std::string &err)
	{
		for (int *fd : {&cmd_lfd_, &data_lfd_}) if (*fd >= 0) { ::close(*fd); *fd = -1; }
		if (port_given) return false;
		std::fprintf(stderr, "[ardop] %s: ARDOP interface off (default port; give --ardop PORT or --ardop 0)\n", err.c_str());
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
				if (cmd_fd_ >= 0) { core_->log("[ardop] a new command connection replaces the old one\n"); drop_cmd(); }
				cmd_fd_ = c;
				begin_session();
			} else {
				if (fd >= 0) { core_->log("[ardop] a new data connection replaces the old one\n"); drop_data(); }
				fd = c;
				data_in_.clear();
				core_->log("[ardop] data client connected\n");
			}
		}
	}

	// ---- the session: what an ARDOP host expects of the station, put back when it leaves ----------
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
		arqbw_ = 2000;
		listen_ = false;
		outgoing_ = pending_ = false;
		const Core::LinkState L = core_->link_state();
		state_ = L.state;
		busy_ = -1;
		ptt_ = L.transmitting;
		last_buffer_ = 0;
		ardop_state_.clear();                       // force the first NEWSTATE (IDLE: ready to call)
		buf_t_ = Clock::now();
		cmd_in_.clear(); cmd_out_.clear(); data_in_.clear(); pre_.clear();
		core_->set_answer_calls(false);
		if (saved_pduplex_ != 1) core_->set("pduplex", "1");
		if (saved_cmsg_ != 0) core_->set("cmsg", "0");
		in_session_ = true;
		core_->log("[ardop] command client connected: calls answered after LISTEN TRUE, automatic changeover on, no connect text\n");
	}

	void drop_cmd()
	{
		::close(cmd_fd_);
		cmd_fd_ = -1;
		cmd_out_.clear();
		if (!in_session_) return;
		in_session_ = false;
		const Core::LinkState L = core_->link_state();
		if (L.state == Core::LinkState::CONNECTED) { core_->log("[ardop] command client left during a link: disconnecting\n"); core_->disconnect(); }
		else if (L.state == Core::LinkState::CALLING && outgoing_) core_->abort();
		restore_pending_ = true;                    // once the link has ended (MYcall cannot change during one)
		core_->log("[ardop] command client disconnected\n");
	}

	void drop_data()
	{
		::close(data_fd_);
		data_fd_ = -1;
		data_out_.clear();
		data_in_.clear();
		core_->log("[ardop] data client disconnected\n");
	}

	void restore()
	{
		restore_pending_ = false;
		core_->set_answer_calls(true);
		if (!saved_call_.empty() && core_->mycall() != saved_call_) core_->set("mycall", saved_call_);
		set_level(saved_level_);
		if (saved_pduplex_ != 1) core_->set("pduplex", std::to_string(saved_pduplex_));
		if (saved_cmsg_ != 0) core_->set("cmsg", std::to_string(saved_cmsg_));
		core_->log("[ardop] station settings put back (MYcall " + saved_call_ + ", MYLevel " + std::to_string(saved_level_) +
		           ", PDuplex " + std::to_string(saved_pduplex_) + ", CMsg " + std::to_string(saved_cmsg_) + ", calls answered)\n");
	}

	void set_level(int want)
	{
		jsonm::Value v;
		jsonm::parse(core_->settings_json(), v);
		if (int(v.num("mylevel", 3)) != want) core_->set("mylevel", std::to_string(want));
	}
	void apply_bw() { set_level(arqbw_ <= 500 ? std::min(saved_level_, 2) : saved_level_); }

	// ---- commands ---------------------------------------------------------------------------------
	void say(const std::string &line) { cmd_out_ += line; cmd_out_ += '\r'; }
	void fault(const std::string &why) { say("FAULT " + why); }

	// 3 to 7 letters and digits, an optional -0..-15 (an ARDOP/Winlink SSID)
	static bool valid_call(const std::string &c)
	{
		const size_t d = c.find('-');
		const std::string base = c.substr(0, d);
		if (base.size() < 3 || base.size() > 7) return false;
		for (char x : base) if (!std::isalnum(uint8_t(x))) return false;
		if (d == std::string::npos) return true;
		const std::string s = c.substr(d + 1);
		if (s.empty() || s.size() > 2 || !std::all_of(s.begin(), s.end(), [](char x) { return std::isdigit(uint8_t(x)); })) return false;
		const int n = std::atoi(s.c_str());
		return n >= 0 && n <= 15 && !(s.size() == 2 && s[0] == '0');
	}

	static bool valid_bw(const std::string &b)
	{
		for (const char *v : {"200MAX", "500MAX", "1000MAX", "2000MAX", "200FORCED", "500FORCED", "1000FORCED", "2000FORCED"})
			if (b == v) return true;
		return false;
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

	// an ARDOP command's success echo: "CMD now VALUE" (a set) that Pat recognises by the "now " prefix
	void now(const std::string &cmd, const std::string &value) { say(cmd + " now " + value); }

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
		auto rest = [&](size_t from) { std::string s; for (size_t i = from; i < w.size(); i++) { if (i > from) s += ' '; s += w[i]; } return s; };
		const Core::LinkState L = core_->link_state();

		if (c == "INITIALIZE") { pre_.clear(); data_in_.clear(); return say("INITIALIZE"); }
		if (c == "MYCALL") {
			if (w.size() == 1) return say("MYCALL " + (mycall_.empty() ? core_->mycall() : mycall_));   // query
			if (w.size() != 2 || !valid_call(w[1])) return fault("bad callsign");
			if (L.state != Core::LinkState::STANDBY && w[1] != core_->mycall()) return fault("not while connected");
			if (w[1] != core_->mycall()) core_->set("mycall", w[1]);
			if (core_->mycall() != w[1]) return fault("callsign refused");
			mycall_ = w[1];
			return now("MYCALL", w[1]);
		}
		if (c == "GRIDSQUARE") {
			if (w.size() == 1) return say("GRIDSQUARE " + grid_);
			grid_ = w[1];
			return now("GRIDSQUARE", grid_);
		}
		if (c == "MYAUX") { myaux_ = rest(1); return now("MYAUX", myaux_); }
		if (c == "ARQBW") {
			if (w.size() == 1) return say("ARQBW " + bw_str());
			if (w.size() != 2 || !valid_bw(w[1])) return fault("bad ARQBW");
			arqbw_ = std::atoi(w[1].c_str());       // 200/500/1000/2000 (MAX|FORCED: Signum caps, never forces narrower up)
			apply_bw();
			return now("ARQBW", w[1]);
		}
		if (c == "ARQTIMEOUT") {
			if (w.size() == 1) return say("ARQTIMEOUT " + std::to_string(arqtimeout_));
			const int n = std::atoi(arg(1).c_str());
			if (n < 30 || n > 600) return fault("ARQTIMEOUT 30-600");
			arqtimeout_ = n;
			return now("ARQTIMEOUT", std::to_string(n));
		}
		if (c == "PROTOCOLMODE") {
			if (arg(1) != "ARQ" && arg(1) != "FEC" && arg(1) != "RXO") return fault("PROTOCOLMODE ARQ|FEC");
			protomode_ = arg(1);
			return now("PROTOCOLMODE", protomode_);
		}
		if (c == "LISTEN") {
			if (arg(1) != "TRUE" && arg(1) != "FALSE") return fault("LISTEN TRUE|FALSE");
			listen_ = arg(1) == "TRUE";
			core_->set_answer_calls(listen_);
			return now("LISTEN", listen_ ? "True" : "False");
		}
		// accepted switches that change nothing material here (the protocol is Signum's own)
		if ((c == "AUTOBREAK" || c == "CODEC" || c == "FSKONLY" || c == "CWID") && (arg(1) == "TRUE" || arg(1) == "FALSE"))
			return now(c, arg(1) == "TRUE" ? "True" : "False");
		if ((c == "DRIVELEVEL" || c == "FECREPEATS") && w.size() == 2) return now(c, w[1]);
		if (c == "FECMODE" && w.size() == 2) return now(c, w[1]);
		if (c == "ARQCALL") {
			if (w.size() != 3 || !valid_call(w[1])) return fault("bad ARQCALL");
			if (L.state != Core::LinkState::STANDBY) return fault("not while connected");
			conn_dst_ = w[1];                        // (w[2]: the repeat count; Signum runs its own call retries)
			outgoing_ = true;
			connect_t_ = Clock::now();
			say("ARQCALL");
			core_->log("[ardop] ARQCALL " + conn_dst_ + "\n");
			core_->connect(conn_dst_);
			return;
		}
		if (c == "DISCONNECT") {
			if (L.state == Core::LinkState::CONNECTED) core_->disconnect();
			else if (L.state == Core::LinkState::CALLING) core_->abort();
			else { pre_.clear(); say("DISCONNECTED"); }
			return;
		}
		if (c == "ABORT") {
			if (L.state == Core::LinkState::CONNECTED) core_->abort();
			else if (L.state == Core::LinkState::CALLING) core_->abort();
			else { pre_.clear(); say("DISCONNECTED"); }
			return;
		}
		if (c == "PURGEBUFFER") { pre_.clear(); return say("BUFFER 0"); }
		if (c == "BUFFER") return say("BUFFER " + std::to_string(L.tx_pending + pre_.size()));
		if (c == "STATE") return say("STATE " + (ardop_state_.empty() ? std::string("IDLE") : ardop_state_));
		if (c == "SENDID") return;                   // an ID transmission: accepted, nothing to reply
		if (c == "VERSION") return say("VERSION " + core_->version());
		core_->log("[ardop] command not supported: " + raw + "\n");
		fault("unknown command " + c);
	}

	std::string bw_str() const { return std::to_string(arqbw_) + "MAX"; }

	// ---- data -------------------------------------------------------------------------------------
	// Host -> TNC: [u16 big-endian length][payload], no tag. Deliver each whole frame to the link.
	bool read_data()
	{
		char buf[4096];
		for (;;) {
			const ssize_t r = ::recv(data_fd_, buf, sizeof buf, 0);
			if (r == 0) return false;
			if (r < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) break; if (errno == EINTR) continue; return false; }
			data_in_.append(buf, size_t(r));
		}
		for (;;) {
			if (data_in_.size() < 2) break;
			const size_t len = (uint8_t(data_in_[0]) << 8) | uint8_t(data_in_[1]);
			if (data_in_.size() < 2 + len) break;
			const std::string payload = data_in_.substr(2, len);
			data_in_.erase(0, 2 + len);
			const Core::LinkState::State s = core_->link_state().state;
			if (s == Core::LinkState::CONNECTED) core_->send(payload);
			else if (s == Core::LinkState::CALLING && outgoing_) pre_ += payload;   // sent once the link is up
			else if (!dropped_note_) { dropped_note_ = true; core_->log("[ardop] data with no link: dropped\n"); }
		}
		return data_in_.size() < (1u << 20);        // a client sending a length it never completes
	}

	// TNC -> host: [u16 big-endian length][3-byte tag][payload], the tag counted in the length.
	void frame_out(const char *tag, const std::string &payload)
	{
		for (size_t off = 0; off < payload.size();) {
			const size_t chunk = std::min(payload.size() - off, size_t(65535 - 3));
			const size_t len = chunk + 3;
			char h[2] = {char((len >> 8) & 0xff), char(len & 0xff)};
			data_out_.append(h, 2);
			data_out_.append(tag, 3);
			data_out_.append(payload, off, chunk);
			off += chunk;
		}
	}

	// ---- what the host hears: NEWSTATE, CONNECTED/DISCONNECTED, PENDING, BUFFER, BUSY, PTT ----------
	const char *target_state(const Core::LinkState &L) const
	{
		switch (L.state) {
		case Core::LinkState::CONNECTED: return L.transmitting ? "ISS" : "IDLE";
		case Core::LinkState::CALLING: return L.caller ? "ISS" : "IRS";
		default: return "IDLE";                      // STANDBY: ready to call (what Pat requires to place one)
		}
	}

	void events()
	{
		const Core::LinkState L = core_->link_state();
		const auto now_t = Clock::now();
		const bool up = L.state == Core::LinkState::CONNECTED, was_up = state_ == Core::LinkState::CONNECTED;
		if (in_session_) {
			if (up && !was_up) {
				const std::string remote = L.remote.empty() ? (outgoing_ ? conn_dst_ : std::string()) : L.remote;
				say("CONNECTED " + remote + " " + std::to_string(L.plevel >= 3 ? arqbw_ : 500));
				pending_ = false;
				dropped_note_ = false;
				if (!pre_.empty()) { core_->send(pre_); pre_.clear(); }
			}
			if (L.state == Core::LinkState::CALLING && state_ == Core::LinkState::STANDBY && !L.caller && !outgoing_) {
				pending_ = true;
				if (!L.remote.empty()) say("TARGET " + L.remote);
				say("PENDING");
			}
		}
		// received data was framed into data_out_ (on_rx) before this: it goes out ahead of a DISCONNECTED
		rx_new_ = false;
		if (in_session_ && L.state == Core::LinkState::STANDBY && state_ != Core::LinkState::STANDBY) {
			if (was_up) { say("NEWSTATE DISC"); ardop_state_ = "DISC"; say("DISCONNECTED"); }
			else if (outgoing_) { say("STATUS CONNECT TO " + conn_dst_ + " FAILED!"); say("NEWSTATE DISC"); ardop_state_ = "DISC"; say("DISCONNECTED"); }
			else if (pending_) say("CANCELPENDING");
			pending_ = outgoing_ = false;
			pre_.clear();
		}
		// a call the station did not take up (the PTT held for the radio's set-up, ...): the call's end
		if (in_session_ && outgoing_ && L.state == Core::LinkState::STANDBY && state_ == Core::LinkState::STANDBY && secs(connect_t_, now_t) > 2) {
			core_->log("[ardop] the call did not start\n");
			say("STATUS CONNECT TO " + conn_dst_ + " FAILED!");
			say("NEWSTATE DISC"); ardop_state_ = "DISC"; say("DISCONNECTED");
			outgoing_ = false;
			pre_.clear();
		}
		state_ = L.state;
		if (!in_session_) return;
		const char *ts = target_state(L);
		if (ardop_state_ != ts) { say(std::string("NEWSTATE ") + ts); ardop_state_ = ts; }
		const size_t buffered = L.tx_pending + pre_.size();
		if (buffered != last_buffer_ && (buffered == 0 || secs(buf_t_, now_t) >= 0.1)) {
			say("BUFFER " + std::to_string(buffered));
			last_buffer_ = buffered;
			buf_t_ = now_t;
		}
		if (L.busy >= 0 && L.busy != busy_) { if (busy_ >= 0 || L.busy) say(L.busy ? "BUSY TRUE" : "BUSY FALSE"); busy_ = L.busy; }
		if (ptt_notify && L.transmitting != ptt_) say(L.transmitting ? "PTT TRUE" : "PTT FALSE");
		ptt_ = L.transmitting;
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
	std::string cmd_in_, cmd_out_, data_out_, data_in_, pre_;
	bool in_session_ = false, restore_pending_ = false;
	std::string saved_call_, mycall_, conn_dst_, grid_, myaux_, protomode_ = "ARQ", ardop_state_;
	int saved_level_ = 3, saved_pduplex_ = 0, saved_cmsg_ = 1;
	int arqbw_ = 2000, arqtimeout_ = 120;
	bool listen_ = false, outgoing_ = false, pending_ = false, rx_new_ = false, dropped_note_ = false;
	Core::LinkState::State state_ = Core::LinkState::STANDBY;
	int busy_ = -1;
	bool ptt_ = false;
	size_t last_buffer_ = 0;
	Clock::time_point buf_t_, connect_t_;
};

}  // namespace signum
