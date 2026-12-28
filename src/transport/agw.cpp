// agw.cpp: AX.25 through Dire Wolf's AGW port (agw.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "agw.hpp"
#include "kiss_arq.hpp"   // (ax25_parse: the raw frames of beacons heard)

#include <fcntl.h>
#include "os_compat.hpp"
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace signum::transport {

static constexpr size_t kHeader = 36;
static constexpr uint8_t kPidNoL3 = 0xF0;

std::string ax25_call(const std::string &c)
{
	std::string u = upper(c);
	const size_t d = u.find('-');
	const std::string b = u.substr(0, d);
	if (b.empty() || b.size() > 6) return "";
	for (char x : b) if (!std::isalnum((unsigned char)x)) return "";
	if (d == std::string::npos) return b;
	const std::string s = u.substr(d + 1);
	if (s.empty() || s.size() > 2) return "";
	for (char x : s) if (!std::isdigit((unsigned char)x)) return "";
	const int n = std::atoi(s.c_str());
	if (n > 15) return "";
	return n == 0 ? b : b + "-" + std::to_string(n);
}

// ---- the link ---------------------------------------------------------------------------------------------
Link::View AgwLink::view() const
{
	View v;
	v.state = st_;
	v.caller = caller_;
	v.remote = station_.empty() ? far_ : station_;
	v.tx_pending = st_ == State::STANDBY ? 0 : waiting_.size() + held_;
	return v;
}

Info AgwLink::info() const
{
	Info i;
	i.transport = "ax25";
	i.detail = std::to_string(a_ ? a_->modem : 0) + " baud";
	i.channel = far_ + " via " + (a_ ? a_->where() : std::string("?"));
	i.rf = true;
	return i;
}

void AgwLink::ended(const std::string &why)
{
	if (st_ == State::STANDBY) return;
	why_ = why;
	st_ = State::STANDBY;
	if (a_ && a_->log) a_->log((caller_ ? "AX.25 link to " : "AX.25 link from ") + far_ + " ended" + (why.empty() ? "" : ": " + why));
}

void AgwLink::disconnect()
{
	if (st_ == State::STANDBY) return;
	if (st_ == State::CALLING) { abort(); return; }
	if (!want_close_) { want_close_ = true; t_close_ = mono_now(); }   // the 'd' once everything is acknowledged (move_data)
}

void AgwLink::abort()
{
	if (st_ == State::STANDBY && d_sent_) return;
	waiting_.clear();
	unacked_.clear();
	held_ = 0;
	want_close_ = true;
	if (a_ && !d_sent_) { a_->send_msg('d', far_, ""); d_sent_ = true; t_d_ = mono_now(); }
	ended(st_ == State::CALLING ? "the call was stopped" : "aborted");
}

// ---- the adapter -------------------------------------------------------------------------------------------
AgwAdapter::~AgwAdapter()
{
	if (fd_ >= 0) {
		// end our links on the air (Dire Wolf forgets a vanished client's links without a word to the far station)
		for (auto &kv : links_) if (kv.second->st_ != State::STANDBY) send_msg('d', kv.first, "");
		if (!out_.empty()) { const ssize_t n = os::send(fd_, out_.data(), out_.size(), MSG_NOSIGNAL); (void)n; }
		os::close(fd_);
	}
}

std::string AgwAdapter::parse(const std::string &spec, AgwAdapter &a)
{
	std::vector<std::string> parts;
	size_t i = 0;
	while (i <= spec.size()) {
		size_t j = spec.find(',', i);
		if (j == std::string::npos) j = spec.size();
		parts.push_back(spec.substr(i, j - i));
		i = j + 1;
	}
	const std::string hp = parts.empty() ? "" : parts[0];
	if (!hp.empty()) {
		const size_t c = hp.rfind(':');
		if (c == std::string::npos) a.port = hp;
		else { a.host = hp.substr(0, c); a.port = hp.substr(c + 1); }
	}
	for (size_t k = 1; k < parts.size(); k++) {
		const std::string &p = parts[k];
		const size_t e = p.find('=');
		const std::string key = p.substr(0, e), v = e == std::string::npos ? "" : p.substr(e + 1);
		if (key == "call") { if (ax25_call(v).empty()) return "--agw: call=" + v + " is not an AX.25 call (1-6 letters/digits, SSID 0-15)"; a.ax_call = ax25_call(v); }
		else if (key == "modem") a.modem = std::atoi(v.c_str());
		else if (key == "channel") a.channel = std::atoi(v.c_str());
		else if (key == "paclen") a.paclen = size_t(std::atoi(v.c_str()));
		else if (key == "window") a.window = size_t(std::atoi(v.c_str()));
		else if (key == "freq") { a.freq_khz = std::atof(v.c_str()); if (!(a.freq_khz > 0 && a.freq_khz < 1e8)) return "--agw: freq is the radio's frequency in kHz (e.g. 145010)"; }
		else if (key == "beacon") { if (v != "on" && v != "off") return "--agw: beacon=on or beacon=off"; a.beacon_on = v == "on"; }
		else return "--agw: unknown setting " + key + " (call, modem, channel, paclen, window, freq, beacon)";
	}
	if (a.port.empty() || std::atoi(a.port.c_str()) <= 0) return "--agw " + spec + ": no port";
	if (a.paclen < 16 || a.paclen > 2048) return "--agw: paclen is 16-2048 (keep it at most Dire Wolf's PACLEN, 256 by default)";
	if (a.channel < 0 || a.channel > 255) return "--agw: channel is 0-255";
	if (a.modem < 300) return "--agw: modem is the TNC's bit rate (1200, 9600, ...)";
	return "";
}

std::string AgwAdapter::wire_call() const { return ax25_call(ax_call.empty() ? (mycall ? mycall() : std::string()) : ax_call); }

bool AgwAdapter::reaches(const std::string &kind, const std::string &addr) const
{
	if (kind != "ax25") return false;
	const size_t at = addr.find('@');
	if (at == std::string::npos) return true;
	const std::string w = addr.substr(at + 1);
	return w == where() || (w == "localhost:" + port && (host == "127.0.0.1" || host == "localhost"));
}

void AgwAdapter::send_msg(char kind, const std::string &to, const std::string &data, int pid)
{
	if (fd_ < 0 || connecting_) return;
	std::string h(kHeader, '\0');
	h[0] = char(channel & 0xFF);
	h[4] = kind;
	h[6] = char(pid & 0xFF);
	const std::string f = wire_call().substr(0, 9), t = to.substr(0, 9);
	if (kind != 'R' && kind != 'G') { h.replace(8, f.size(), f); h.replace(18, t.size(), t); }
	const uint32_t n = uint32_t(data.size());
	h[28] = char(n & 0xFF); h[29] = char((n >> 8) & 0xFF); h[30] = char((n >> 16) & 0xFF); h[31] = char((n >> 24) & 0xFF);
	out_ += h;
	out_ += data;
}

void AgwAdapter::open_socket(double now)
{
	next_try_ = now + 5;
	if (signum::training::no_radio("Dire Wolf (--agw)")) { err_ = "training: no radio"; return; }
	addrinfo hints{}, *res = nullptr;
	hints.ai_socktype = SOCK_STREAM;
	if (os::getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) { err_ = "cannot look up " + host; return; }
	const int fd = os::socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
	if (fd < 0) { os::freeaddrinfo(res); return; }
	os::fcntl(fd, F_SETFL, os::fcntl(fd, F_GETFL) | O_NONBLOCK);
	const int one = 1;
	os::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	const int r = os::connect(fd, res->ai_addr, res->ai_addrlen);
	os::freeaddrinfo(res);
	if (r != 0 && errno != EINPROGRESS) { err_ = std::string("cannot connect to Dire Wolf's AGW port ") + where() + ": " + std::strerror(errno); os::close(fd); return; }
	fd_ = fd;
	connecting_ = true;
	t_conn_ = now;
}

void AgwAdapter::lost(const std::string &why)
{
	if (fd_ >= 0) os::close(fd_);
	fd_ = -1;
	connecting_ = false;
	registered_ = reg_asked_ = false;
	in_.clear();
	out_.clear();
	if (err_ != why && log) log("Dire Wolf " + where() + ": " + why);
	err_ = why;
	for (auto &kv : links_) kv.second->ended("the connection to Dire Wolf was lost");
	links_.clear();
}

void AgwAdapter::pump(double now)
{
	if (fd_ < 0) { if (now >= next_try_) open_socket(now); if (fd_ < 0) return; }
	if (connecting_) {
		pollfd p{fd_, POLLOUT, 0};
		if (os::poll(&p, 1, 0) != 1) { if (now - t_conn_ > 10) lost("no answer from Dire Wolf's AGW port " + where()); return; }
		int e = 0;
		socklen_t el = sizeof e;
		if (os::getsockopt(fd_, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0) { lost(std::string("cannot connect to Dire Wolf's AGW port ") + where() + ": " + std::strerror(e)); return; }
		connecting_ = false;
		err_.clear();
		send_msg('R', "", "");
		send_msg('m', "", "");   // monitoring on (a toggle, off on every new connection): the front panel's frame lamps
		if (beacon_on) send_msg('k', "", "");   // raw frames on (a toggle too): the beacons heard (beacon.hpp)
		mon_ = Mon();
		if (log) log("connected to Dire Wolf's AGW port " + where() + " as " + wire_call() + " (channel " + std::to_string(channel) + ", " + std::to_string(modem) + " baud)");
	}
	// read
	char buf[16384];
	for (int k = 0; k < 8; k++) {
		const ssize_t n = os::recv(fd_, buf, sizeof buf, 0);
		if (n > 0) { in_.append(buf, size_t(n)); continue; }
		if (n == 0) { lost("Dire Wolf closed the AGW connection"); return; }
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		lost(std::string("AGW connection: ") + std::strerror(errno));
		return;
	}
	while (in_.size() >= kHeader) {
		const unsigned char *h = reinterpret_cast<const unsigned char *>(in_.data());
		const uint32_t n = uint32_t(h[28]) | (uint32_t(h[29]) << 8) | (uint32_t(h[30]) << 16) | (uint32_t(h[31]) << 24);
		if (n > (1u << 16)) { lost("a message of " + std::to_string(n) + " bytes: not an AGW port"); return; }
		if (in_.size() < kHeader + n) break;
		auto field = [&](size_t at) { std::string s(in_.data() + at, 10); s = s.substr(0, s.find('\0')); while (!s.empty() && s.back() == ' ') s.pop_back(); return upper(s); };
		const int prt = h[0];
		const char kind = char(h[4]);
		const std::string frm = field(8), to = field(18), data = in_.substr(kHeader, n);
		in_.erase(0, kHeader + n);
		on_msg(kind, prt, frm, to, data);
		if (fd_ < 0) return;
	}
	// registration follows listening
	const std::string wc = wire_call();
	if (!reg_asked_ && want_listen_ && (!registered_ || reg_call_ != wc) && !wc.empty()) { send_msg('X', "", ""); reg_asked_ = true; reg_call_ = wc; }
	if (!want_listen_ && registered_) { send_msg('x', "", ""); registered_ = false; }
	move_data(now);
	// write
	while (!out_.empty()) {
		const ssize_t n = os::send(fd_, out_.data(), out_.size(), MSG_NOSIGNAL);
		if (n > 0) { out_.erase(0, size_t(n)); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
		lost(std::string("AGW connection: ") + std::strerror(errno));
		return;
	}
	for (auto it = zombies_.begin(); it != zombies_.end();) it = it->second < now ? zombies_.erase(it) : std::next(it);
}

void AgwAdapter::move_data(double now)
{
	const bool poll_due = now - last_poll_ >= 0.5;
	if (poll_due) last_poll_ = now;
	for (auto it = links_.begin(); it != links_.end();) {
		AgwLink &l = *it->second;
		if (l.st_ == State::CALLING && now - l.t_call_ > 180) { send_msg('d', l.far_, ""); l.d_sent_ = true; l.t_d_ = now; l.ended("no answer (gave up after 180 s)"); }
		if (l.st_ == State::CONNECTED) {
			while (!l.waiting_.empty()) {
				const size_t c = std::min(paclen, l.waiting_.size());
				if (l.held_ > 0 && l.held_ + c > win()) break;
				send_msg('D', l.far_, l.waiting_.substr(0, c), kPidNoL3);
				l.waiting_.erase(0, c);
				l.unacked_.push_back(c);
				l.held_ += c;
				l.sent_n_++;
			}
			if (poll_due && l.held_ > 0) {
				if (!l.y_asked_.empty() && now - l.y_asked_.back().second >= 5.0) l.y_asked_.clear();   // an answer lost: ask again
				if (l.y_asked_.empty()) { l.y_asked_.push_back({l.sent_n_, now}); send_msg('Y', l.far_, ""); }
			}
			if (poll_due && now - mon_.t_yport >= 1.0) { send_msg('y', "", ""); mon_.t_yport = now; }   // (the front panel's To air)
			if (l.want_close_ && !l.d_sent_ && ((l.waiting_.empty() && l.held_ == 0) || now - l.t_close_ > 300)) {
				send_msg('d', l.far_, "");
				l.d_sent_ = true;
				l.t_d_ = now;
			}
		}
		// an end we asked for, not confirmed: a second disconnect makes Dire Wolf send DM and end it at once; then give up
		if (l.d_sent_) {
			const double age = now - l.t_d_;
			if (!l.second_d_ && age > 10) { send_msg('d', l.far_, ""); l.second_d_ = true; }
			if (age > 25) {
				l.ended("the far station did not confirm the end");
				zombies_[it->first] = now + 3;
				it = links_.erase(it);
				continue;
			}
		}
		++it;
	}
}

void AgwAdapter::on_msg(char kind, int prt, const std::string &frm, const std::string &to, const std::string &data)
{
	auto text = [&]() { std::string t = data.substr(0, data.find('\0')); std::string o; for (char c : t) o += (c == '\r' || c == '\n') ? ' ' : c; return o; };
	panel_mon(kind, prt, frm, to, data);   // (the front panel: modem_panel.cpp)
	switch (kind) {
	case 'R':
		if (data.size() >= 8) identity_ = "AGW " + std::to_string(uint8_t(data[0]) | (uint8_t(data[1]) << 8)) + "." + std::to_string(uint8_t(data[4]) | (uint8_t(data[5]) << 8));
		return;
	case 'X':
		reg_asked_ = false;
		registered_ = !data.empty() && data[0] == 1;
		if (!registered_) { err_ = "Dire Wolf refused to register " + reg_call_; if (log) log(err_); want_listen_ = false; }
		else if (log) log("listening for AX.25 calls to " + reg_call_ + " on " + where());
		return;
	case 'Y': {
		if (data.size() < 4) return;
		const int32_t count = int32_t(uint32_t(uint8_t(data[0])) | (uint32_t(uint8_t(data[1])) << 8) | (uint32_t(uint8_t(data[2])) << 16) | (uint32_t(uint8_t(data[3])) << 24));
		const std::string wc = wire_call();
		auto it = links_.find(frm == wc ? to : frm);
		if (it == links_.end()) return;
		AgwLink &l = *it->second;
		if (l.y_asked_.empty()) return;
		const long asked = l.y_asked_.front().first;
		l.y_asked_.pop_front();
		const long now_acked = std::max(l.acked_n_, asked - long(std::max(count, 0)));
		while (l.acked_n_ < now_acked && !l.unacked_.empty()) { l.held_ -= l.unacked_.front(); l.unacked_.pop_front(); l.acked_n_++; }
		return;
	}
	case 'K':   // a raw frame Dire Wolf decoded: one byte (the KISS port and command), then the AX.25 frame, no FCS
		if (prt == channel && data.size() > 1 && on_ui) {
			UiFrame u;
			if (kiss::ax25_parse(data.substr(1), u.dst, u.src, u.info)) on_ui(u);
		}
		return;
	default: break;
	}
	if (prt != channel) return;
	const std::string far = frm;
	auto it = links_.find(far);
	if (kind == 'C') {
		const std::string t = upper(text());
		if (it != links_.end() && it->second->st_ == State::CALLING && it->second->caller_) {
			AgwLink &l = *it->second;
			l.st_ = State::CONNECTED;
			l.t_up_ = mono_now();
			if (log) log("AX.25 link to " + far + " up (" + where() + ")");
			return;
		}
		if (zombies_.count(far) || (it != links_.end() && it->second->st_ == State::STANDBY)) { send_msg('d', far, ""); send_msg('d', far, ""); return; }
		if (it != links_.end()) { if (log) log("CONNECTED from " + far + " while a link with it is up: ignored"); return; }
		if (t.find("CONNECTED WITH") != std::string::npos || !want_listen_) {   // ("With": a link we placed; "To": a call to us)
			send_msg('d', far, "");   // an outgoing link nobody asked for, or a call while not listening
			return;
		}
		auto l = std::make_shared<AgwLink>(*this, far, false);
		l->st_ = State::CONNECTED;
		l->t_up_ = mono_now();
		l->station_ = book ? book->station_for("ax25", far) : "";
		if (l->station_.empty()) l->station_ = base_call(far);
		links_[far] = l;
		incoming_.push_back(l);
		incoming_n_++;
		if (log) log("AX.25 call from " + far + " (" + where() + ")");
		return;
	}
	if (kind == 'D') {
		if (it != links_.end() && it->second->st_ == State::CONNECTED) { it->second->rx_ += data; it->second->nrx_ += int64_t(data.size()); }
		return;
	}
	if (kind == 'd') {
		if (it == links_.end()) return;   // the late confirmation of an end, or a link we never had
		AgwLink &l = *it->second;
		const std::string t = upper(text());
		const bool retryout = t.find("RETRYOUT") != std::string::npos;
		if (l.st_ == State::CALLING) l.ended(retryout ? "no answer from " + far : far + " refused the call (busy, or not listening)");
		else if (l.st_ == State::CONNECTED) l.ended(l.want_close_ ? "" : retryout ? "the link was lost (" + far + " stopped answering)" : far + " ended the link");
		zombies_[far] = mono_now() + 3;
		links_.erase(it);
		return;
	}
}

bool AgwAdapter::beacon_idle(double now, std::string &why) const
{
	if (fd_ < 0 || connecting_) { why = "Dire Wolf's AGW port " + where() + " is not connected"; return false; }
	if (!links_.empty()) { why = "an AX.25 link is up through Dire Wolf"; return false; }
	if (!zombies_.empty()) { why = "an AX.25 link is still ending"; return false; }
	if (!out_.empty()) { why = "messages are still going to Dire Wolf"; return false; }
	if (mon_.t_heard > 0 && now - mon_.t_heard < 3) { why = "the channel is busy (a frame heard less than 3 s ago)"; return false; }
	if (t_beacon_ > 0 && now - t_beacon_ < 3) { why = "our own frame went out less than 3 s ago"; return false; }
	return true;
}

bool AgwAdapter::send_beacon(const std::string &dst, const std::string &info, std::string &err)
{
	if (fd_ < 0 || connecting_) { err = "Dire Wolf's AGW port " + where() + " is not connected"; return false; }
	if (wire_call().empty()) { err = "this station's call is not an AX.25 call: give --agw ...,call=CALL-SSID"; return false; }
	const std::string d = ax25_call(dst);
	if (d.empty()) { err = "not an AX.25 destination: " + dst; return false; }
	send_msg('M', d, info, kPidNoL3);   // unproto: one UI frame, PID F0, from the registered call
	t_beacon_ = mono_now();
	return true;
}

std::shared_ptr<Link> AgwAdapter::call(const std::string &peer, const std::string &kind, const std::string &addr, std::string &err)
{
	if (kind != "ax25") { err = "ax25 does not carry " + kind; return nullptr; }
	if (fd_ < 0 || connecting_) { err = "Dire Wolf's AGW port " + where() + " is not connected" + (err_.empty() ? "" : ": " + err_); return nullptr; }
	const std::string far = ax25_call(addr.substr(0, addr.find('@')));
	if (far.empty()) { err = "address " + addr + " is not an AX.25 call (CALL-SSID)"; return nullptr; }
	if (wire_call().empty()) { err = "this station's call is not an AX.25 call: give --agw ...,call=CALL-SSID"; return nullptr; }
	auto it = links_.find(far);
	if (it != links_.end()) { err = "a link with " + far + " is still up or ending"; return nullptr; }
	if (zombies_.count(far)) { err = "the last link with " + far + " is still ending: try again in a few seconds"; return nullptr; }
	auto l = std::make_shared<AgwLink>(*this, far, true);
	l->station_ = upper(peer);
	links_[far] = l;
	send_msg('C', far, "");
	calls_++;
	if (log) log("calling " + far + " through Dire Wolf " + where());
	return l;
}

std::string AgwAdapter::status_json() const
{
	int up = 0;
	for (auto &kv : links_) if (kv.second->st_ == State::CONNECTED) up++;
	return "{\"name\":" + jsonm::quote(name()) + ",\"serves\":[\"ax25\"],\"tnc\":" + jsonm::quote(where()) + ",\"connected\":" + (fd_ >= 0 && !connecting_ ? "true" : "false") +
	       ",\"identity\":" + jsonm::quote(identity_) + ",\"call\":" + jsonm::quote(wire_call()) + ",\"channel\":" + std::to_string(channel) +
	       ",\"modem\":" + std::to_string(modem) + ",\"paclen\":" + std::to_string(paclen) + ",\"window\":" + std::to_string(win()) +
	       ",\"listening\":" + (registered_ ? "true" : "false") + ",\"links\":" + std::to_string(up) + ",\"calls\":" + std::to_string(calls_) +
	       ",\"incoming\":" + std::to_string(incoming_n_) + ",\"error\":" + jsonm::quote(err_) + "}";
}

}  // namespace signum::transport
