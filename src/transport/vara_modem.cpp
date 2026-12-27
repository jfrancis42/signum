// vara_modem.cpp: VARA FM / VARA HF as client transports (vara_modem.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "vara_modem.hpp"

#include <fcntl.h>
#include "os_compat.hpp"
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace signum::transport {

// ---- the command port's lines -------------------------------------------------------------------------------
std::vector<std::string> VaraLineSplitter::feed(const char *p, size_t n)
{
	std::vector<std::string> out;
	for (size_t i = 0; i < n; i++) {
		const char c = p[i];
		if (c == '\r' || c == '\n') {
			if (!buf_.empty()) out.push_back(buf_);
			buf_.clear();
		} else if (buf_.size() < 4096) {
			buf_ += c;
		}   // (a line longer than that is not the modem's: its tail is dropped)
	}
	return out;
}

VaraEvent VaraEvent::parse(const std::string &line)
{
	VaraEvent e;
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
	auto onoff = [&](bool &on) { on = w.size() > 1 && upper(w[1]) == "ON"; return w.size() > 1 && (upper(w[1]) == "ON" || upper(w[1]) == "OFF"); };
	if (k == "OK") e.kind = OK;
	else if (k == "WRONG") e.kind = WRONG;
	else if (k == "PENDING") e.kind = PENDING;
	else if (k == "CANCELPENDING") e.kind = CANCELPENDING;
	else if (k == "DISCONNECTED") e.kind = DISCONNECTED;
	else if (k == "IAMALIVE") e.kind = IAMALIVE;
	else if (k == "CONNECTED") {
		if (w.size() >= 3) { e.kind = CONNECTED; e.a = upper(w[1]); e.b = upper(w[2]); if (w.size() > 3) e.bw = std::atoi(w[3].c_str()); }
		else e.kind = OTHER;
	}
	else if (k == "BUFFER") { if (w.size() >= 2 && std::isdigit((unsigned char)w[1][0])) { e.kind = BUFFER; e.n = std::atol(w[1].c_str()); } else e.kind = OTHER; }
	else if (k == "PTT") e.kind = onoff(e.on) ? PTT : OTHER;
	else if (k == "BUSY") e.kind = onoff(e.on) ? BUSY : OTHER;
	else if (k == "REGISTERED") { e.kind = REGISTERED; e.text = w.size() > 1 ? w[1] : ""; }
	else if (k == "LINK" && w.size() > 1 && upper(w[1]) == "REGISTERED") e.kind = LINK_REGISTERED;
	else if (k == "LINK" && w.size() > 1 && upper(w[1]) == "UNREGISTERED") e.kind = LINK_UNREGISTERED;
	else if (k == "MISSING" && w.size() > 1 && upper(w[1]) == "SOUNDCARD") e.kind = MISSING_SOUNDCARD;
	else if (k == "VARA" || k == "VERSION") e.kind = VERSION;
	else e.kind = OTHER;
	return e;
}

// ---- the modems we know ----------------------------------------------------------------------------------------
// One line per modem; the first line whose needle is in the VERSION reply (upper case) wins, so specific names come first.
// What each says to VERSION (checked against the sources and on the loopback, docs/md/transports.md):
//   Mercury   "VARA version 4.9.0 registered" then "VERSION MERCURY HF v4.9.0 (Mercury ...)"
//   XARA      "VERSION VARA HF v4.9.0" or "VERSION VARA FM v4.4.0"      (the same words as VARA's own)
//   Aether    "VERSION Aether HF 0.3.0-beta.30" / "VERSION Aether FM ..."  (no BW commands on FM)
//   Data2G    "VERSION Data2G 1.0.0"
static const VaraQuirk kVaraQuirks[] = {
	// id           needle        band bw     prior B/s  flags
	{"mercury",     "MERCURY",      1, true,   0,        VQ_NONE},
	{"ion-hf",      "IONHF",        1, true,   0,        VQ_NONE},
	{"vardefm",     "VARDEFM",      0, false,  0,        VQ_NONE},
	{"freedata",    "FREEDATA",    -1, false,  0,        VQ_UNUSABLE},  // its data port appends CR and strips whitespace (0.17.8, 0.18.2)
	{"aether-fm",   "AETHER FM",    0, false,  0,        VQ_NONE},
	{"aether-hf",   "AETHER HF",    1, true,   0,        VQ_NONE},
	{"data2g",      "DATA2G",      -1, true,   0,        VQ_NONE},
	{"vara-fm",     "VARA FM",      0, false,  0,        VQ_NONE},
	{"vara-hf",     "VARA HF",      1, true,   0,        VQ_NONE},
};

const VaraQuirk *vara_identify(const std::string &text)
{
	const std::string t = upper(text);
	for (const VaraQuirk &q : kVaraQuirks) if (t.find(q.needle) != std::string::npos) return &q;
	return nullptr;
}

// ---- the link -------------------------------------------------------------------------------------------------
Link::View VaraLink::view() const
{
	View v;
	v.state = st_;
	v.caller = caller_;
	v.remote = station_.empty() ? far_ : station_;
	v.tx_pending = st_ == State::STANDBY ? 0 : waiting_.size() + (a_ ? a_->outstanding() : 0);
	return v;
}

Info VaraLink::info() const
{
	Info i;
	i.transport = a_ ? a_->kind() : "vara";
	if (a_ && a_->hf) i.detail = std::to_string(bw_ ? bw_ : a_->bw) + " Hz";
	else i.detail = "FM";
	i.channel = far_ + " via " + (a_ ? a_->where() : std::string("?"));
	i.rf = true;
	return i;
}

void VaraLink::ended(const std::string &why)
{
	if (st_ == State::STANDBY) return;
	why_ = why;
	st_ = State::STANDBY;
	if (a_ && a_->log) a_->log(std::string(a_->hf ? "VARA HF link " : "VARA FM link ") + (caller_ ? "to " : "from ") + far_ + " ended" + (why.empty() ? "" : ": " + why));
}

void VaraLink::disconnect()
{
	if (st_ == State::STANDBY) return;
	if (st_ == State::CALLING) { abort(); return; }
	if (!want_close_) { want_close_ = true; t_close_ = mono_now(); }   // DISCONNECT once the modem has sent everything (move_data)
}

void VaraLink::abort()
{
	if (st_ == State::STANDBY) return;
	const bool calling = st_ == State::CALLING;
	waiting_.clear();
	want_close_ = true;
	if (a_ && a_->link_.get() == this) {
		if (a_->cmd_.fd >= 0) a_->send_cmd("ABORT");
		a_->link_.reset();
		a_->ending_until_ = mono_now() + 10;   // the modem confirms with DISCONNECTED; until then it takes no new call
		a_->buffer_ = 0;
		a_->unconf_ = 0;
		a_->dat_.out.clear();
	}
	ended(calling ? "the call was stopped" : "aborted");
}

// ---- the adapter ---------------------------------------------------------------------------------------------
VaraModemAdapter::~VaraModemAdapter()
{
	if (cmd_.fd >= 0 && link_ && link_->st_ != State::STANDBY) {
		const std::string c = "ABORT\r";
		const ssize_t n = os::send(cmd_.fd, c.data(), c.size(), MSG_NOSIGNAL);
		(void)n;
	}
	close_sockets();
}

std::string VaraModemAdapter::parse(const std::string &spec, VaraModemAdapter &a)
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
	bool bw_given = false;
	for (size_t k = 1; k < parts.size(); k++) {
		const std::string &p = parts[k];
		const size_t e = p.find('=');
		const std::string key = p.substr(0, e), v = e == std::string::npos ? "" : p.substr(e + 1);
		if (key == "modem") {
			if (v == "hf") { a.hf = true; a.band_given = true; }
			else if (v == "fm") { a.hf = false; a.band_given = true; }
			else if (v == "auto") a.band_given = false;
			else return "--vara-modem: modem=auto, modem=fm or modem=hf (the modem says which; VARA FM or VARA HF), not \"" + v + "\"";
		}
		else if (key == "bw") {
			a.bw = std::atoi(v.c_str());
			bw_given = true;
			if (a.bw != 500 && a.bw != 2300 && a.bw != 2750) return "--vara-modem: bw=500, 2300 or 2750 (the HF modem's bandwidths), not \"" + v + "\"";
		}
		else if (key == "call") {
			bool ok = v.size() >= 3 && v.size() <= 12;
			for (char c : v) if (!std::isalnum((unsigned char)c) && c != '-' && c != '/') ok = false;
			if (!ok) return "--vara-modem: call=" + v + " is not a call sign";
			a.vara_call = upper(v);
		}
		else if (key == "window") {
			a.window = size_t(std::atoi(v.c_str()));
			if (a.window < 256 || a.window > 65536) return "--vara-modem: window is 256-65536 bytes";
		}
		else return "--vara-modem: unknown setting " + key + " (modem, bw, call, window)";
	}
	if (bw_given && a.band_given && !a.hf) return "--vara-modem: bw= is for modem=hf (VARA FM has no bandwidth command)";
	const int pn = std::atoi(a.port.c_str());
	if (a.port.find_first_not_of("0123456789") != std::string::npos || pn <= 0 || pn > 65534) return "--vara-modem " + spec + ": the command port is 1-65534 (the data port is the next one)";
	return "";
}

std::string VaraModemAdapter::own_server_clash(int own_port, const std::string &own_bind) const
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
	return "--vara-modem " + where() + " is this station's own --vara server (commands on " + std::to_string(own_port) + ", data on " +
	       std::to_string(own_port + 1) + "). --vara is the interface for Pat and Winlink Express to drive Signum; --vara-modem is the opposite "
	       "direction, Signum driving an external VARA modem, and needs that modem's own ports (or move one of the two)";
}

std::string VaraModemAdapter::wire_call() const { return upper(vara_call.empty() ? (mycall ? mycall() : std::string()) : vara_call); }

bool VaraModemAdapter::reaches(const std::string &k, const std::string &addr) const
{
	if (!kind_ok(k)) return false;
	const size_t at = addr.find('@');
	if (at == std::string::npos) return true;
	const std::string w = addr.substr(at + 1);
	return w == where() || (w == "localhost:" + port && (host == "127.0.0.1" || host == "localhost"));
}

static bool connect_one(const std::string &host, const std::string &port, int &fd, bool &connecting, std::string &err)
{
	if (signum::training::no_radio("a VARA modem (--vara-modem)")) { err = "training: no radio"; return false; }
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

bool VaraModemAdapter::open_sockets(double now)
{
	next_try_ = now + 5;
	std::string e;
	const std::string dport = std::to_string(std::atoi(port.c_str()) + 1);
	if (!connect_one(host, port, cmd_.fd, cmd_.connecting, e) || !connect_one(host, dport, dat_.fd, dat_.connecting, e)) {
		err_ = "cannot connect to the " + kind() + " modem " + where() + ": " + e;
		close_sockets();
		return false;
	}
	t_conn_ = now;
	return true;
}

void VaraModemAdapter::close_sockets()
{
	for (Sock *s : {&cmd_, &dat_}) {
		if (s->fd >= 0) os::close(s->fd);
		s->fd = -1;
		s->connecting = false;
		s->out.clear();
	}
}

void VaraModemAdapter::lost(const std::string &why)
{
	close_sockets();
	up_ = false;
	if (err_ != why && log) log(kind() + " modem " + where() + ": " + why);
	err_ = why;
	split_ = VaraLineSplitter();
	early_.clear();
	buffer_ = 0;
	unconf_ = 0;
	ending_until_ = 0;
	ident_done_ = false;
	busy_ = ptt_ = false;
	if (link_) { auto l = link_; link_.reset(); l->ended("the connection to the VARA modem was lost"); }
	for (auto &in : incoming_) if (in->view().state != State::STANDBY) static_cast<VaraLink *>(in.get())->ended("the connection to the VARA modem was lost");
	incoming_.clear();
}

void VaraModemAdapter::finish_ident(double now)
{
	if (ident_done_) return;
	ident_done_ = true;
	quirk_ = vara_identify(identity_);
	if (quirk_ && !band_given && quirk_->band >= 0) hf = quirk_->band == 1;
	(void)now;
	if (log) log(std::string("the modem at ") + where() + (identity_.empty() ? " did not answer VERSION" : " says \"" + identity_ + "\"") +
	             (quirk_ ? std::string(": known as ") + quirk_->id : std::string(": not in the table of known modems, taken as ") + (hf ? "an HF" : "an FM") + " VARA modem") +
	             ", " + (hf ? "HF" : "FM") + (band_given ? " (as set)" : "") +
	             (quirk_ && (quirk_->flags & VQ_UNUSABLE) ? std::string("; it is known not to carry a byte stream intact, so it is never called") : std::string()));
}

void VaraModemAdapter::configure()
{
	if (!up_ || !ident_done_) return;
	const std::string wc = wire_call();
	if (!wc.empty() && wc != mycall_sent_ && !link_) { send_cmd("MYCALL " + wc); mycall_sent_ = wc; }
	if (hf && (!quirk_ || quirk_->bw) && bw_sent_ != bw && !link_) { send_cmd("BW" + std::to_string(bw)); bw_sent_ = bw; }
	const int want = want_listen_ && !mycall_sent_.empty() ? 1 : 0;
	if (want != listen_sent_ && !mycall_sent_.empty()) { send_cmd(want ? "LISTEN ON" : "LISTEN OFF"); listen_sent_ = want; }
}

bool VaraModemAdapter::flush(Sock &s)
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

void VaraModemAdapter::pump(double now)
{
	if (cmd_.fd < 0) { if (now < next_try_) return; if (!open_sockets(now)) return; }
	if (!up_) {
		for (Sock *s : {&cmd_, &dat_}) {
			if (!s->connecting) continue;
			pollfd p{s->fd, POLLOUT, 0};
			if (os::poll(&p, 1, 0) != 1) continue;
			int e = 0;
			socklen_t el = sizeof e;
			if (os::getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0) { lost("cannot connect to the " + kind() + " modem " + where() + ": " + std::strerror(e)); return; }
			s->connecting = false;
		}
		if (cmd_.connecting || dat_.connecting) { if (now - t_conn_ > 10) lost("no answer from the " + kind() + " modem " + where()); return; }
		up_ = true;
		err_.clear();
		mycall_sent_.clear();
		listen_sent_ = -1;
		bw_sent_ = 0;
		identity_.clear();
		quirk_ = nullptr;
		ident_done_ = false;
		t_ident_ = now;
		send_cmd("VERSION");   // every modem of the table answers it; the answer decides what is sent next (finish_ident)
		if (log) log("connected to the " + kind() + " modem " + where() + " as " + wire_call() + (hf ? " (BW" + std::to_string(bw) + ")" : ""));
	}
	char buf[16384];
	for (int k = 0; k < 8; k++) {
		const ssize_t n = os::recv(cmd_.fd, buf, sizeof buf, 0);
		if (n > 0) {
			for (const std::string &l : split_.feed(buf, size_t(n))) {
				if (panel_line(l, now)) continue;   // (the front panel's own SN question answered: modem_panel.cpp)
				on_event(VaraEvent::parse(l), now);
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
			if (link_ && link_->st_ == State::CONNECTED) { link_->rx_.append(buf, size_t(n)); link_->nrx_ += n; }
			else if (ending_until_ <= now) { early_.append(buf, size_t(n)); early_t_ = now; }   // (before CONNECTED: two sockets, no order between them)
			if (early_.size() > 65536) early_.erase(0, early_.size() - 65536);
			continue;
		}
		if (n == 0) { lost("the modem closed its data connection"); return; }
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		lost(std::string("data connection: ") + std::strerror(errno));
		return;
	}
	if (!early_.empty() && now - early_t_ > 5) early_.clear();
	if (!ident_done_ && now - t_ident_ > 2) finish_ident(now);   // a modem that does not answer VERSION: taken as set
	panel_pump(now);   // (the front panel: an SN question to a modem that reports it only when asked, modem_panel.cpp)
	configure();
	move_data(now);
	if (!flush(cmd_)) return;
	flush(dat_);
}

void VaraModemAdapter::on_event(const VaraEvent &e, double now)
{
	switch (e.kind) {
	case VaraEvent::BUFFER:
		buffer_ = e.n;
		last_report_ = now;
		if (now - last_write_ >= 0.3 && dat_.out.empty()) unconf_ = 0;   // reported well after our last write: it counts all of it
		return;
	case VaraEvent::BUSY: busy_ = e.on; return;
	case VaraEvent::PTT: ptt_ = e.on; return;
	case VaraEvent::IAMALIVE: t_alive_ = now; return;
	case VaraEvent::REGISTERED: have_license_ = true; licensed_ = true; return;
	case VaraEvent::LINK_REGISTERED: return;
	case VaraEvent::LINK_UNREGISTERED: if (log && err_ != "VARA link unregistered") log(kind() + " modem " + where() + ": the Winlink link is unregistered"); return;
	case VaraEvent::MISSING_SOUNDCARD:
		if (err_ != "the modem has no sound card") { err_ = "the modem has no sound card"; if (log) log(kind() + " modem " + where() + ": MISSING SOUNDCARD (its sound card is not set up)"); }
		return;
	case VaraEvent::VERSION:
		if (!ident_done_) {
			identity_ += (identity_.empty() ? "" : " | ") + e.text;
			if (upper(e.text).compare(0, 8, "VERSION ") == 0) finish_ident(now);   // the answer proper (Mercury sends a VARA line before it)
		}
		return;
	case VaraEvent::WRONG:
		if (!ident_done_) { finish_ident(now); return; }   // VERSION refused
		if (log) { log(kind() + " modem " + where() + " refused a command (WRONG)"); }
		return;
	case VaraEvent::PENDING: case VaraEvent::CANCELPENDING: case VaraEvent::OK: case VaraEvent::OTHER: case VaraEvent::NONE: return;
	case VaraEvent::CONNECTED: {
		const std::string me = wire_call();
		auto mine = [&](const std::string &c) { return base_call(c) == base_call(me); };
		const std::string remote = mine(e.b) ? e.a : mine(e.a) ? e.b : e.a;
		if (link_ && link_->st_ == State::CALLING && link_->caller_) {
			link_->st_ = State::CONNECTED;
			link_->t_up_ = mono_now();
			link_->bw_ = e.bw;
			if (!early_.empty()) { link_->rx_ += early_; link_->nrx_ += int64_t(early_.size()); early_.clear(); }
			if (log) log(std::string(hf ? "VARA HF" : "VARA FM") + " link to " + link_->far_ + " up (" + where() + (e.bw ? ", " + std::to_string(e.bw) + " Hz" : "") + ")");
			return;
		}
		if (link_ || now < ending_until_ || !want_listen_) {   // a link already, one being ended, or a call while not listening
			if (link_ && link_->st_ == State::CONNECTED) return;
			send_cmd("ABORT");
			return;
		}
		auto l = std::make_shared<VaraLink>(*this, remote, false);
		l->st_ = State::CONNECTED;
		l->t_up_ = mono_now();
		l->bw_ = e.bw;
		l->station_ = book ? book->station_for(kind(), remote) : "";
		if (l->station_.empty()) l->station_ = base_call(remote);
		if (!early_.empty()) { l->rx_ += early_; l->nrx_ += int64_t(early_.size()); early_.clear(); }
		link_ = l;
		incoming_.push_back(l);
		incoming_n_++;
		if (log) log(std::string(hf ? "VARA HF" : "VARA FM") + " call from " + remote + " (" + where() + ")");
		return;
	}
	case VaraEvent::DISCONNECTED: {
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

void VaraModemAdapter::move_data(double now)
{
	if (!link_) {
		if (ending_until_ && now > ending_until_) ending_until_ = 0;   // (no DISCONNECTED came: take the modem as free)
		return;
	}
	VaraLink &l = *link_;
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
		dat_.out += l.waiting_.substr(0, c);
		l.waiting_.erase(0, c);
		unconf_ += c;
		last_write_ = now;
	}
	// What we gave is the modem's (BUFFER says so) once it reported AFTER our last write and 0.4 s on has not contradicted
	// it (the two ports are two sockets: a 0 sent before the modem read our bytes is followed by a BUFFER above 0).
	// A modem that never reports: after 5 s the bytes are taken as sent.
	if (unconf_ > 0 && dat_.out.empty() &&
	    ((buffer_ == 0 && last_report_ > last_write_ && now - last_write_ > 0.4) || now - last_write_ > 5)) unconf_ = 0;
	if (l.want_close_ && !l.d_sent_ && ((l.waiting_.empty() && outstanding() == 0) || now - l.t_close_ > 600)) {
		send_cmd("DISCONNECT");
		l.d_sent_ = true;
		l.t_d_ = now;
	}
	if (l.d_sent_) {
		const double age = now - l.t_d_;
		if (age > 30 && !l.abort_sent_) { send_cmd("ABORT"); l.abort_sent_ = true; }
		if (age > 45) {
			auto k = link_;
			link_.reset();
			ending_until_ = now + 5;
			k->ended("the modem did not confirm the end");
		}
	}
}

std::shared_ptr<Link> VaraModemAdapter::call(const std::string &peer, const std::string &k, const std::string &addr, std::string &err)
{
	if (!kind_ok(k)) { err = kind() + " does not carry " + k; return nullptr; }
	if (up_ && !ident_done_) { err = "the " + kind() + " modem " + where() + " has not said what it is yet (VERSION): try again in a moment"; return nullptr; }
	if (!up_) { err = "the " + kind() + " modem " + where() + " is not connected" + (err_.empty() ? "" : ": " + err_); return nullptr; }
	std::string far = upper(addr.substr(0, addr.find('@')));
	if (far.empty()) far = upper(peer);
	for (char c : far) if (!std::isalnum((unsigned char)c) && c != '-' && c != '/') { err = "address " + addr + " is not a call sign"; return nullptr; }
	const std::string me = wire_call();
	if (me.empty()) { err = "this station has no call sign for the VARA modem (give --vara-modem ...,call=CALL)"; return nullptr; }
	const double now = mono_now();
	if (link_) { err = "the " + kind() + " modem has a link with " + link_->far_ + " up"; return nullptr; }
	if (now < ending_until_) { err = "the " + kind() + " modem is still ending the last link: try again in a few seconds"; return nullptr; }
	if (err_ == "the modem has no sound card") { err = "the " + kind() + " modem " + where() + " has no sound card (MISSING SOUNDCARD)"; return nullptr; }
	if (quirk_ && (quirk_->flags & VQ_UNUSABLE)) { err = std::string("the modem at ") + where() + " is " + quirk_->id + ", which does not carry a byte stream intact (see the transports guide)"; return nullptr; }
	configure();
	auto l = std::make_shared<VaraLink>(*this, far, true);
	l->station_ = upper(peer);
	link_ = l;
	early_.clear();
	send_cmd("CONNECT " + me + " " + far);
	calls_++;
	if (log) log("calling " + far + " through the " + kind() + " modem " + where() + (busy_ ? " (the channel is busy: it will wait)" : ""));
	return l;
}

std::string VaraModemAdapter::status_json() const
{
	const double now = mono_now();
	return "{\"name\":" + jsonm::quote(name()) + ",\"serves\":[" + jsonm::quote(kind()) + "],\"modem\":" + jsonm::quote(hf ? "hf" : "fm") +
	       ",\"tnc\":" + jsonm::quote(where()) + ",\"connected\":" + (up_ ? "true" : "false") + ",\"identity\":" + jsonm::quote(identity_) + ",\"known_as\":" + jsonm::quote(quirk_ ? quirk_->id : "") +
	       ",\"call\":" + jsonm::quote(wire_call()) + ",\"bw\":" + std::to_string(hf ? bw : 0) + ",\"listening\":" + (up_ && listen_sent_ == 1 ? "true" : "false") +
	       ",\"busy\":" + (busy_ ? "true" : "false") + ",\"ptt\":" + (ptt_ ? "true" : "false") + ",\"buffer\":" + std::to_string(buffer_) +
	       ",\"registered\":" + (have_license_ ? (licensed_ ? "true" : "false") : "null") + ",\"alive_s\":" + (t_alive_ > 0 ? num(now - t_alive_, 0) : "null") +
	       ",\"links\":" + std::to_string(link_ && link_->st_ == State::CONNECTED ? 1 : 0) + ",\"calls\":" + std::to_string(calls_) +
	       ",\"incoming\":" + std::to_string(incoming_n_) + ",\"error\":" + jsonm::quote(err_) + "}";
}

}  // namespace signum::transport
