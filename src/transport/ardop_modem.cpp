// ardop_modem.cpp: ardopcf as a client transport (ardop_modem.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "ardop_modem.hpp"

#include <fcntl.h>
#include "os_compat.hpp"
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace signum::transport {

// ---- the command port's lines -------------------------------------------------------------------------------
ArdopEvent ArdopEvent::parse(const std::string &line)
{
	ArdopEvent e;
	e.text = line;
	std::vector<std::string> w;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && std::isspace((unsigned char)line[i])) i++;
		size_t j = i;
		while (j < line.size() && !std::isspace((unsigned char)line[j])) j++;
		if (j > i) w.push_back(line.substr(i, j - i));
		i = j;
	}
	if (w.empty()) return e;
	const std::string k = upper(w[0]);
	auto tf = [&](bool &on) { on = w.size() > 1 && upper(w[1]) == "TRUE"; return w.size() > 1 && (upper(w[1]) == "TRUE" || upper(w[1]) == "FALSE"); };
	if (k == "VERSION") { e.kind = VERSION; e.text = w.size() > 1 ? w[1] : ""; }
	else if (k == "CONNECTED") {
		if (w.size() >= 2) { e.kind = CONNECTED; e.a = upper(w[1]); if (w.size() > 2) e.bw = std::atoi(w[2].c_str()); }
		else e.kind = OTHER;
	}
	else if (k == "DISCONNECTED") e.kind = DISCONNECTED;
	else if (k == "BUFFER") {
		if (w.size() >= 2 && w[1].find_first_not_of("0123456789") == std::string::npos) { e.kind = BUFFER; e.n = std::atol(w[1].c_str()); }
		else e.kind = OTHER;
	}
	else if (k == "NEWSTATE") { e.kind = NEWSTATE; e.a = w.size() > 1 ? upper(w[1]) : ""; }
	else if (k == "PENDING") e.kind = PENDING;
	else if (k == "CANCELPENDING") e.kind = CANCELPENDING;
	else if (k == "TARGET") { e.kind = TARGET; e.a = w.size() > 1 ? upper(w[1]) : ""; }
	else if (k == "BUSY") e.kind = tf(e.on) ? BUSY : OTHER;
	else if (k == "PTT") e.kind = tf(e.on) ? PTT : OTHER;
	else if (k == "STATUS") e.kind = STATUS;
	else if (k == "FAULT") e.kind = FAULT;
	else if (k == "REJECTEDBW" || k == "REJECTEDBUSY") { e.kind = REJECTED; e.by_bw = k == "REJECTEDBW"; e.a = w.size() > 1 ? upper(w[1]) : ""; }
	else if (k == "ABORT" && w.size() == 1) e.kind = ABORTED;
	else if (k == "WRONG") e.kind = WRONG;
	else e.kind = OTHER;
	return e;
}

std::vector<ArdopFrameSplitter::Frame> ArdopFrameSplitter::feed(const char *p, size_t n)
{
	std::vector<Frame> out;
	buf_.append(p, n);
	size_t pos = 0;
	while (buf_.size() - pos >= 2) {
		const size_t len = (size_t(uint8_t(buf_[pos])) << 8) | uint8_t(buf_[pos + 1]);
		if (buf_.size() - pos < 2 + len) break;
		if (len >= 3) out.push_back({buf_.substr(pos + 2, 3), buf_.substr(pos + 5, len - 3)});
		pos += 2 + len;
	}
	buf_.erase(0, pos);
	if (buf_.size() > (1u << 20)) buf_.clear();   // (not a data port's stream)
	return out;
}

std::string ardop_frame(const std::string &payload)
{
	std::string f;
	f += char((payload.size() >> 8) & 0xff);
	f += char(payload.size() & 0xff);
	return f + payload;
}

// ---- the link -------------------------------------------------------------------------------------------------
Link::View ArdopLink::view() const
{
	View v;
	v.state = st_;
	v.caller = caller_;
	v.remote = station_.empty() ? far_ : station_;
	v.tx_pending = st_ == State::STANDBY ? 0 : waiting_.size() + (a_ ? a_->outstanding() : 0);
	return v;
}

Info ArdopLink::info() const
{
	Info i;
	i.transport = "ardop";
	i.detail = std::to_string(bw_ ? bw_ : (a_ ? a_->bw : 0)) + " Hz";
	i.channel = far_ + " via " + (a_ ? a_->where() : std::string("?"));
	i.rf = true;
	return i;
}

void ArdopLink::ended(const std::string &why)
{
	if (st_ == State::STANDBY) return;
	why_ = why;
	st_ = State::STANDBY;
	if (a_ && a_->log) a_->log(std::string("ARDOP link ") + (caller_ ? "to " : "from ") + far_ + " ended" + (why.empty() ? "" : ": " + why));
}

void ArdopLink::disconnect()
{
	if (st_ == State::STANDBY) return;
	if (st_ == State::CALLING) { abort(); return; }
	if (!want_close_) { want_close_ = true; t_close_ = mono_now(); }   // DISCONNECT once the modem has sent everything (move_data)
}

void ArdopLink::abort()
{
	if (st_ == State::STANDBY) return;
	const bool calling = st_ == State::CALLING;
	waiting_.clear();
	want_close_ = true;
	if (a_ && a_->link_.get() == this) {
		if (a_->cmd_.fd >= 0) a_->send_cmd("ABORT");
		a_->link_.reset();
		a_->ending_until_ = mono_now() + 10;   // the modem confirms (ABORT, DISCONNECTED); until then it takes no new call
		a_->buffer_ = 0;
		a_->unconf_ = 0;
		a_->dat_.out.clear();
	}
	ended(calling ? "the call was stopped" : "aborted");
}

// ---- the adapter ---------------------------------------------------------------------------------------------
ArdopModemAdapter::~ArdopModemAdapter()
{
	if (cmd_.fd >= 0 && link_ && link_->st_ != State::STANDBY) {
		const std::string c = "ABORT\r";
		const ssize_t n = os::send(cmd_.fd, c.data(), c.size(), MSG_NOSIGNAL);
		(void)n;
	}
	close_sockets();
}

std::string ArdopModemAdapter::parse(const std::string &spec, ArdopModemAdapter &a)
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
		if (c != std::string::npos) { a.host = hp.substr(0, c); a.port = hp.substr(c + 1); }
		else if (hp.find_first_not_of("0123456789") == std::string::npos) a.port = hp;
		else a.host = hp;
		if (a.host.empty()) a.host = "127.0.0.1";
	}
	for (size_t k = 1; k < parts.size(); k++) {
		const std::string &p = parts[k];
		const size_t e = p.find('=');
		const std::string key = p.substr(0, e), v = e == std::string::npos ? "" : p.substr(e + 1);
		if (key == "bw") {
			a.bw = std::atoi(v.c_str());
			if (a.bw != 200 && a.bw != 500 && a.bw != 1000 && a.bw != 2000) return "--ardop-modem: bw=200, 500, 1000 or 2000 (ARDOP's bandwidths), not \"" + v + "\"";
		}
		else if (key == "call") {
			bool ok = v.size() >= 3 && v.size() <= 10;
			for (char c : v) if (!std::isalnum((unsigned char)c) && c != '-') ok = false;
			if (!ok) return "--ardop-modem: call=" + v + " is not a call sign (ARDOP: 3-7 letters and digits, an optional -SSID)";
			a.ardop_call = upper(v);
		}
		else if (key == "window") {
			a.window = size_t(std::atoi(v.c_str()));
			if (a.window < 256 || a.window > 65536) return "--ardop-modem: window is 256-65536 bytes";
		}
		else return "--ardop-modem: unknown setting " + key + " (bw, call, window)";
	}
	const int pn = std::atoi(a.port.c_str());
	if (a.port.find_first_not_of("0123456789") != std::string::npos || pn <= 0 || pn > 65534) return "--ardop-modem " + spec + ": the command port is 1-65534 (the data port is the next one)";
	return "";
}

std::string ArdopModemAdapter::own_server_clash(int own_port, const std::string &own_bind) const
{
	if (own_port <= 0) return "";
	char hn[256] = "";
	::gethostname(hn, sizeof hn - 1);
	const std::string h = upper(host);
	const bool local = h == "127.0.0.1" || h == "LOCALHOST" || h == "::1" || h == "0.0.0.0" || h == "::" || h == upper(own_bind) || (hn[0] && h == upper(hn)) ||
	                   h.compare(0, 4, "127.") == 0;
	if (!local) return "";
	const int p = std::atoi(port.c_str());
	if (p != own_port && p != own_port + 1 && p + 1 != own_port) return "";
	return "--ardop-modem " + where() + " is this station's own --ardop server (commands on " + std::to_string(own_port) + ", data on " +
	       std::to_string(own_port + 1) + "). --ardop is the interface for Pat to drive Signum; --ardop-modem is the opposite "
	       "direction, Signum driving an external ARDOP modem (ardopcf), and needs that modem's own ports (or move one of the two)";
}

std::string ArdopModemAdapter::wire_call() const { return upper(ardop_call.empty() ? (mycall ? mycall() : std::string()) : ardop_call); }

bool ArdopModemAdapter::reaches(const std::string &k, const std::string &addr) const
{
	if (k != "ardop") return false;
	const size_t at = addr.find('@');
	if (at == std::string::npos) return true;
	const std::string w = addr.substr(at + 1);
	return w == where() || (w == "localhost:" + port && (host == "127.0.0.1" || host == "localhost"));
}

static bool connect_one(const std::string &host, const std::string &port, int &fd, bool &connecting, std::string &err)
{
	if (signum::training::no_radio("an ARDOP modem (--ardop-modem)")) { err = "training: no radio"; return false; }
	addrinfo hints{}, *res = nullptr;
	hints.ai_socktype = SOCK_STREAM;
	if (os::getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) { err = "cannot look up " + host; return false; }
	const int s = os::socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
	if (s < 0) { os::freeaddrinfo(res); err = "no socket"; return false; }
	os::fcntl(s, F_SETFL, os::fcntl(s, F_GETFL) | O_NONBLOCK);
	const int one = 1;
	os::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	const int r = os::connect(s, res->ai_addr, res->ai_addrlen);
	os::freeaddrinfo(res);
	if (r != 0 && errno != EINPROGRESS) { err = host + ":" + port + ": " + std::strerror(errno); os::close(s); return false; }
	fd = s;
	connecting = true;
	return true;
}

bool ArdopModemAdapter::open_sockets(double now)
{
	next_try_ = now + 5;
	std::string e;
	const std::string dport = std::to_string(std::atoi(port.c_str()) + 1);
	if (!connect_one(host, port, cmd_.fd, cmd_.connecting, e) || !connect_one(host, dport, dat_.fd, dat_.connecting, e)) {
		err_ = "cannot connect to the ARDOP modem " + where() + ": " + e;
		close_sockets();
		return false;
	}
	t_conn_ = now;
	return true;
}

void ArdopModemAdapter::close_sockets()
{
	for (Sock *s : {&cmd_, &dat_}) {
		if (s->fd >= 0) os::close(s->fd);
		s->fd = -1;
		s->connecting = false;
		s->out.clear();
	}
}

void ArdopModemAdapter::lost(const std::string &why)
{
	close_sockets();
	up_ = verified_ = false;
	if (err_ != why && log) log("ardop modem " + where() + ": " + why);
	err_ = why;
	split_ = VaraLineSplitter();
	dsplit_ = ArdopFrameSplitter();
	early_.clear();
	buffer_ = 0;
	unconf_ = 0;
	ending_until_ = 0;
	busy_ = ptt_ = false;
	state_.clear();
	if (link_) { auto l = link_; link_.reset(); l->ended("the connection to the ARDOP modem was lost"); }
	for (auto &in : incoming_) if (in->view().state != State::STANDBY) static_cast<ArdopLink *>(in.get())->ended("the connection to the ARDOP modem was lost");
	incoming_.clear();
}

void ArdopModemAdapter::configure()
{
	if (!up_ || !verified_) return;
	const std::string wc = wire_call();
	if (!wc.empty() && wc != mycall_sent_ && !link_) { send_cmd("MYCALL " + wc); mycall_sent_ = wc; }
	if (bw_sent_ != bw && !link_) { send_cmd("ARQBW " + std::to_string(bw) + "MAX"); bw_sent_ = bw; }
	const int want = want_listen_ && !mycall_sent_.empty() ? 1 : 0;
	if (want != listen_sent_ && !mycall_sent_.empty()) { send_cmd(want ? "LISTEN TRUE" : "LISTEN FALSE"); listen_sent_ = want; }
}

bool ArdopModemAdapter::flush(Sock &s)
{
	while (!s.out.empty()) {
		const ssize_t n = os::send(s.fd, s.out.data(), s.out.size(), MSG_NOSIGNAL);
		if (n > 0) { s.out.erase(0, size_t(n)); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
		lost(std::string("connection: ") + std::strerror(errno));
		return false;
	}
	return true;
}

void ArdopModemAdapter::pump(double now)
{
	if (cmd_.fd < 0) { if (now < next_try_) return; if (!open_sockets(now)) return; }
	if (!up_) {
		for (Sock *s : {&cmd_, &dat_}) {
			if (!s->connecting) continue;
			pollfd p{s->fd, POLLOUT, 0};
			if (os::poll(&p, 1, 0) != 1) continue;
			int e = 0;
			socklen_t el = sizeof e;
			if (os::getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0) { lost("cannot connect to the ARDOP modem " + where() + ": " + std::strerror(e)); return; }
			s->connecting = false;
		}
		if (cmd_.connecting || dat_.connecting) { if (now - t_conn_ > 10) lost("no answer from the ARDOP modem " + where()); return; }
		up_ = true;
		verified_ = false;
		err_.clear();
		mycall_sent_.clear();
		listen_sent_ = -1;
		bw_sent_ = 0;
		identity_.clear();
		t_ver_ = now;
		send_cmd("VERSION");   // (nothing else until it has said it is ardopcf)
	}
	char buf[16384];
	for (int k = 0; k < 8; k++) {
		const ssize_t n = os::recv(cmd_.fd, buf, sizeof buf, 0);
		if (n > 0) {
			for (const std::string &l : split_.feed(buf, size_t(n))) {
				on_event(ArdopEvent::parse(l), now);
				if (!up_) return;
			}
			continue;
		}
		if (n == 0) { lost("the modem closed its command connection"); return; }
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		lost(std::string("command connection: ") + std::strerror(errno));
		return;
	}
	for (int k = 0; k < 8; k++) {
		const ssize_t n = os::recv(dat_.fd, buf, sizeof buf, 0);
		if (n > 0) {
			if (!verified_) continue;
			for (const auto &f : dsplit_.feed(buf, size_t(n))) {
				if (f.tag != "ARQ") continue;   // (FEC, ERR, IDF: not the link's)
				if (link_ && link_->st_ == State::CONNECTED) { link_->rx_ += f.payload; link_->nrx_ += int64_t(f.payload.size()); }
				else if (ending_until_ <= now) { early_ += f.payload; early_t_ = now; }   // (before CONNECTED: two sockets, no order between them)
			}
			if (early_.size() > 65536) early_.erase(0, early_.size() - 65536);
			continue;
		}
		if (n == 0) { lost("the modem closed its data connection"); return; }
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		lost(std::string("data connection: ") + std::strerror(errno));
		return;
	}
	if (!verified_ && now - t_ver_ > 6) {
		lost("the modem " + where() + " does not answer VERSION: it is not ardopcf (check the port: ardopcf's command port, data port next)");
		next_try_ = now + 30;
		return;
	}
	if (!early_.empty() && now - early_t_ > 5) early_.clear();
	configure();
	move_data(now);
	if (!flush(cmd_)) return;
	flush(dat_);
}

void ArdopModemAdapter::on_event(const ArdopEvent &e, double now)
{
	if (!verified_) {
		if (e.kind == ArdopEvent::VERSION) {
			identity_ = e.text;
			std::string w = e.text;
			for (char &c : w) c = char(std::tolower((unsigned char)c));
			if (w.compare(0, 7, "ardopcf") != 0) {
				lost("the program at " + where() + " answers VERSION " + e.text + ", not ardopcf (is this Signum's own --ardop server or another TNC?)");
				next_try_ = now + 30;
				return;
			}
			verified_ = true;
			if (log) log("connected to the ardopcf modem " + where() + " (" + identity_ + ") as " + wire_call() + " (ARQBW " + std::to_string(bw) + "MAX)");
			send_cmd("PROTOCOLMODE ARQ");
			return;
		}
		if (e.kind == ArdopEvent::WRONG) {
			lost("the program at " + where() + " answers WRONG to VERSION: this looks like a VARA modem (use --vara-modem), not ardopcf");
			next_try_ = now + 30;
			return;
		}
		if (e.kind == ArdopEvent::FAULT) {
			lost("the program at " + where() + " says \"" + e.text + "\" to VERSION: it is not ardopcf");
			next_try_ = now + 30;
		}
		return;
	}
	switch (e.kind) {
	case ArdopEvent::BUFFER:
		buffer_ = e.n;
		last_report_ = now;
		if (now - last_write_ >= 0.3 && dat_.out.empty()) unconf_ = 0;   // reported well after our last write: it counts all of it
		return;
	case ArdopEvent::BUSY: busy_ = e.on; seen_busy_ = true; return;
	case ArdopEvent::PTT: ptt_ = e.on; return;
	case ArdopEvent::NEWSTATE: {
		state_ = e.a;
		const int side = e.a == "ISS" || e.a == "IRSTOISS" ? 1 : e.a == "IRS" ? -1 : 0;   // (the front panel's Turns)
		if (side && side_ && side != side_) turns_++;
		if (side) side_ = side;
		if (e.a == "DISC" && link_ && link_->st_ == State::CALLING && now - link_->t_call_ > 2) {   // the call ended unanswered
			auto l = link_;
			link_.reset();
			l->ended("no answer from " + l->far_ + " (or it refused the call)");
		}
		return;
	}
	case ArdopEvent::REJECTED:
		if (link_ && link_->st_ == State::CALLING) {
			auto l = link_;
			link_.reset();
			l->ended(e.by_bw ? e.a + " refused the call: bandwidth mismatch (both stations need a common bw=)" : "the channel is busy (call to " + e.a + " refused)");
		}
		return;
	case ArdopEvent::STATUS:
		if (link_ && link_->st_ == State::CALLING && e.text.find("FAILED") != std::string::npos) {
			auto l = link_;
			link_.reset();
			l->ended("no answer from " + l->far_);
		}
		return;
	case ArdopEvent::FAULT: if (log) log("ardop modem " + where() + " refused a command: " + e.text); return;
	case ArdopEvent::ABORTED: if (!link_) ending_until_ = 0; return;
	case ArdopEvent::PENDING: t_pending_ = now; return;
	case ArdopEvent::CANCELPENDING: t_pending_ = 0; return;
	case ArdopEvent::VERSION: case ArdopEvent::WRONG: case ArdopEvent::TARGET:
	case ArdopEvent::OTHER: case ArdopEvent::NONE: return;
	case ArdopEvent::CONNECTED: {
		const std::string &remote = e.a;
		t_pending_ = 0;
		turns_ = 0;
		side_ = 0;
		if (link_ && link_->st_ == State::CALLING && link_->caller_) {
			link_->st_ = State::CONNECTED;
			link_->t_up_ = mono_now();
			link_->bw_ = e.bw;
			if (!early_.empty()) { link_->rx_ += early_; link_->nrx_ += int64_t(early_.size()); early_.clear(); }
			if (log) log("ARDOP link to " + link_->far_ + " up (" + where() + (e.bw ? ", " + std::to_string(e.bw) + " Hz" : "") + ")");
			return;
		}
		if (link_ || now < ending_until_ || !want_listen_) {   // a link already, one being ended, or a call while not listening
			if (link_ && link_->st_ == State::CONNECTED) return;
			send_cmd("ABORT");
			return;
		}
		auto l = std::make_shared<ArdopLink>(*this, remote, false);
		l->st_ = State::CONNECTED;
		l->t_up_ = mono_now();
		l->bw_ = e.bw;
		l->station_ = book ? book->station_for("ardop", remote) : "";
		if (l->station_.empty()) l->station_ = base_call(remote);
		if (!early_.empty()) { l->rx_ += early_; l->nrx_ += int64_t(early_.size()); early_.clear(); }
		link_ = l;
		incoming_.push_back(l);
		incoming_n_++;
		if (log) log("ARDOP call from " + remote + " (" + where() + ")");
		return;
	}
	case ArdopEvent::DISCONNECTED: {
		ending_until_ = 0;
		buffer_ = 0;
		unconf_ = 0;
		early_.clear();
		if (!link_) return;   // the confirmation of an end already reported
		auto l = link_;
		link_.reset();
		if (l->st_ == State::CALLING) l->ended("no answer from " + l->far_ + " (or it refused the call)");
		else if (l->st_ == State::CONNECTED) l->ended(l->want_close_ ? "" : l->far_ + " ended the link, or it was lost");
		return;
	}
	}
}

void ArdopModemAdapter::move_data(double now)
{
	if (!link_) {
		if (ending_until_ && now > ending_until_) ending_until_ = 0;   // (no confirmation came: take the modem as free)
		return;
	}
	ArdopLink &l = *link_;
	if (l.st_ == State::CALLING && now - l.t_call_ > 180) {
		send_cmd("ABORT");
		auto k = link_;
		link_.reset();
		ending_until_ = now + 10;
		k->ended("no answer (gave up after 180 s)");
		return;
	}
	if (l.st_ != State::CONNECTED) return;
	while (!l.waiting_.empty()) {
		const size_t c = std::min<size_t>(1024, l.waiting_.size());
		if (outstanding() > 0 && outstanding() + c > window) break;
		dat_.out += ardop_frame(l.waiting_.substr(0, c));
		l.waiting_.erase(0, c);
		unconf_ += c;
		last_write_ = now;
	}
	// BUFFER reports come as ardopcf's buffer changes; poll as well while anything is outstanding, so a missed report cannot stall us
	if (outstanding() > 0 && now - last_poll_ > 2) { send_cmd("BUFFER"); last_poll_ = now; }
	// What we gave is the modem's (BUFFER says so) once it reported AFTER our last write and 0.4 s on has not contradicted it
	// (the two ports are two sockets). A modem that never reports: after 5 s the bytes are taken as sent.
	if (unconf_ > 0 && dat_.out.empty() &&
	    ((buffer_ == 0 && last_report_ > last_write_ && now - last_write_ > 0.4) || now - last_write_ > 5)) unconf_ = 0;
	if (l.want_close_ && !l.d_sent_ && ((l.waiting_.empty() && outstanding() == 0) || now - l.t_close_ > 600)) {
		send_cmd("DISCONNECT");
		l.d_sent_ = true;
		l.t_d_ = now;
	}
	if (l.d_sent_) {
		const double age = now - l.t_d_;
		if (age > 40 && !l.abort_sent_) { send_cmd("ABORT"); l.abort_sent_ = true; }
		if (age > 60) {
			auto k = link_;
			link_.reset();
			ending_until_ = now + 5;
			k->ended("the modem did not confirm the end");
		}
	}
}

std::shared_ptr<Link> ArdopModemAdapter::call(const std::string &peer, const std::string &k, const std::string &addr, std::string &err)
{
	if (k != "ardop") { err = "ardop does not carry " + k; return nullptr; }
	if (!up_ || !verified_) { err = "the ARDOP modem " + where() + " is not connected" + (err_.empty() ? "" : ": " + err_); return nullptr; }
	std::string far = upper(addr.substr(0, addr.find('@')));
	if (far.empty()) far = upper(peer);
	for (char c : far) if (!std::isalnum((unsigned char)c) && c != '-') { err = "address " + addr + " is not a call sign"; return nullptr; }
	const std::string me = wire_call();
	if (me.empty()) { err = "this station has no call sign for the ARDOP modem (give --ardop-modem ...,call=CALL)"; return nullptr; }
	const double now = mono_now();
	if (link_) { err = "the ARDOP modem has a link with " + link_->far_ + " up"; return nullptr; }
	if (now < ending_until_) { err = "the ARDOP modem is still ending the last link: try again in a few seconds"; return nullptr; }
	configure();
	auto l = std::make_shared<ArdopLink>(*this, far, true);
	l->station_ = upper(peer);
	link_ = l;
	early_.clear();
	send_cmd("ARQCALL " + far + " 10");
	calls_++;
	if (log) log("calling " + far + " through the ARDOP modem " + where() + (busy_ ? " (the channel is busy: it will wait)" : ""));
	return l;
}

std::string ArdopModemAdapter::status_json() const
{
	return "{\"name\":" + jsonm::quote(name()) + ",\"serves\":[\"ardop\"],\"modem\":\"ardopcf\",\"tnc\":" + jsonm::quote(where()) +
	       ",\"connected\":" + (up_ && verified_ ? "true" : "false") + ",\"identity\":" + jsonm::quote(identity_) + ",\"state\":" + jsonm::quote(state_) +
	       ",\"call\":" + jsonm::quote(wire_call()) + ",\"bw\":" + std::to_string(bw) + ",\"listening\":" + (up_ && listen_sent_ == 1 ? "true" : "false") +
	       ",\"busy\":" + (busy_ ? "true" : "false") + ",\"ptt\":" + (ptt_ ? "true" : "false") + ",\"buffer\":" + std::to_string(buffer_) +
	       ",\"links\":" + std::to_string(link_ && link_->st_ == State::CONNECTED ? 1 : 0) + ",\"calls\":" + std::to_string(calls_) +
	       ",\"incoming\":" + std::to_string(incoming_n_) + ",\"error\":" + jsonm::quote(err_) + "}";
}

}  // namespace signum::transport
