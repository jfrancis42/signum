// kiss_modem.cpp: a KISS modem (TCP or serial) as a transport (kiss_modem.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "kiss_modem.hpp"
#include "agw.hpp"   // (ax25_call)
#include "../knobs.hpp"

#include <fcntl.h>
#include "os_compat.hpp"
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <chrono>
#include <random>
#include <thread>

namespace signum::transport {

// ---- the link -------------------------------------------------------------------------------------------------
Link::View KissLink::view() const
{
	View v;
	const kiss::Arq::St s = arq.state();
	v.state = s == kiss::Arq::DOWN ? State::STANDBY : s == kiss::Arq::CALLING ? State::CALLING : State::CONNECTED;
	v.caller = arq.caller();
	v.remote = station_.empty() ? arq.far : station_;
	v.tx_pending = arq.tx_pending();
	return v;
}

void KissLink::send(const std::string &b)
{
	if (arq.state() != kiss::Arq::UP) return;
	arq.send(b);
	ntx_ += int64_t(b.size());
}

std::string KissLink::take_rx()
{
	std::string r = arq.take_rx();
	nrx_ += int64_t(r.size());
	return r;
}

Info KissLink::info() const
{
	Info i;
	i.transport = "kiss";
	i.detail = "window " + std::to_string(arq.cfg.window) + ", " + std::to_string(arq.cfg.mtu) + " B frames";
	i.channel = arq.far + " via " + (a_ ? a_->where() : std::string("?"));
	i.rf = true;
	return i;
}

// ---- options ---------------------------------------------------------------------------------------------------
static bool looks_serial(const std::string &s)
{
	if (s.empty()) return false;
	if (s[0] == '/' || s.compare(0, 4, "\\\\.\\") == 0 || s.compare(0, 7, "serial:") == 0) return true;
	return s.size() > 3 && (s[0] == 'C' || s[0] == 'c') && (s[1] == 'O' || s[1] == 'o') && (s[2] == 'M' || s[2] == 'm') && std::isdigit((unsigned char)s[3]);
}

std::string KissModemAdapter::parse(const std::string &spec0, KissModemAdapter &a)
{
	const std::string E = "--kiss-modem " + spec0 + ": ";
	std::string spec = spec0;
	std::vector<std::string> rest;
	if (looks_serial(spec)) {
		if (spec.compare(0, 7, "serial:") == 0) spec.erase(0, 7);
		a.serial = true;
		a.ser.baud = 9600;   // (a TNC's usual speed, unless given)
		const std::string e = signum::serial::parse(spec, a.ser, &rest);
		if (!e.empty()) return E + e;
		if (a.ser.data_bits != 8) return E + "KISS is binary and needs 8 data bits (8N1, 8E1, ...)";
	} else {
		size_t i = 0;
		std::vector<std::string> w;
		while (i <= spec.size()) {
			size_t j = spec.find(',', i);
			if (j == std::string::npos) j = spec.size();
			w.push_back(spec.substr(i, j - i));
			i = j + 1;
		}
		const std::string hp = w[0];
		const size_t c = hp.rfind(':');
		if (c != std::string::npos) { a.host = hp.substr(0, c); a.port = hp.substr(c + 1); }
		else if (!hp.empty() && hp.find_first_not_of("0123456789") == std::string::npos) a.port = hp;
		else if (!hp.empty()) a.host = hp;
		if (a.host.empty()) a.host = "127.0.0.1";
		const int pn = std::atoi(a.port.c_str());
		if (a.port.empty() || a.port.find_first_not_of("0123456789") != std::string::npos || pn <= 0 || pn > 65535) return E + "the TCP port is 1-65535";
		rest.assign(w.begin() + 1, w.end());
	}
	auto number = [](const std::string &v, long lo, long hi, long &out) {
		if (v.empty() || v.size() > 9 || v.find_first_not_of("0123456789") != std::string::npos) return false;
		out = std::atol(v.c_str());
		return out >= lo && out <= hi;
	};
	for (const std::string &p : rest) {
		const size_t q = p.find('=');
		const std::string key = p.substr(0, q), v = q == std::string::npos ? "" : p.substr(q + 1);
		long n = 0;
		if (key == "call") {
			a.kiss_call = ax25_call(v);
			if (a.kiss_call.empty()) return E + "call=" + v + " is not an AX.25 call (1-6 letters and digits, an SSID 0-15)";
		} else if (key == "mtu") {
			if (!number(v, 64, 8192, n)) return E + "mtu is 64-8192 bytes (the largest KISS frame the modem takes)";
			a.cfg.mtu = size_t(n);
		} else if (key == "window") {
			if (!number(v, 1, 32, n)) return E + "window is 1-32 frames";
			a.cfg.window = int(n);
		} else if (key == "rate") {
			if (!number(v, 5, 1000000, n)) return E + "rate is 5-1000000 bytes/s";
			a.cfg.rate = double(n);
		} else if (key == "kport") {
			if (!number(v, 0, 15, n)) return E + "kport is 0-15 (the TNC's KISS port)";
			a.kport = int(n);
		} else if (key == "txdelay" || key == "persist" || key == "slottime" || key == "txtail") {
			if (!number(v, 0, 255, n)) return E + key + " is 0-255 (KISS units: 10 ms, or p*256-1 for persist)";
			(key == "txdelay" ? a.txdelay : key == "persist" ? a.persist : key == "slottime" ? a.slottime : a.txtail) = int(n);
		} else if (key == "freq") {
			const double f = std::atof(v.c_str());
			if (!(f > 0 && f < 1e8)) return E + "freq is the radio's frequency in kHz (e.g. 145010)";
			a.freq_khz = f;
		} else if (key == "beacon") {
			if (v != "on" && v != "off") return E + "beacon=on or beacon=off";
			a.beacon_on = v == "on";
		} else if (key == "enter") {
			if (v == "none") a.enter = ENTER_NONE;
			else if (v == "kantronics") a.enter = ENTER_KANTRONICS;
			else if (v == "kantronics-old") a.enter = ENTER_KANTRONICS_OLD;
			else return E + "enter=none, kantronics (INTFACE KISS) or kantronics-old (KISS ON)";
		} else {
			return E + "unknown setting " + key + " (call, mtu, window, rate, kport, txdelay, persist, slottime, txtail, freq, beacon, enter" +
			       (a.serial ? "; the port's: speed, frame, flow, dtr, rts)" : ")");
		}
	}
	if (a.enter != ENTER_NONE && !a.serial) return E + "enter= is for a TNC on a serial port";
	return "";
}

std::string KissModemAdapter::wire_call() const { return ax25_call(kiss_call.empty() ? (mycall ? mycall() : std::string()) : kiss_call); }

bool KissModemAdapter::reaches(const std::string &k, const std::string &addr) const
{
	if (k != "kiss") return false;
	const size_t at = addr.find('@');
	if (at == std::string::npos) return true;
	const std::string w = addr.substr(at + 1);
	if (serial) return w == ser.port || signum::serial::same_device(w, ser.port);
	return w == where() || (w == "localhost:" + port && (host == "127.0.0.1" || host == "localhost"));
}

// ---- the modem ---------------------------------------------------------------------------------------------------
KissModemAdapter::~KissModemAdapter()
{
	// nothing logged from here: the station's log may be gone already (Station destroys its log before its Hub)
	log = nullptr;
	if (link_) link_->arq.trace = nullptr;
	if (phase_ == READY && link_ && link_->arq.state() != kiss::Arq::DOWN) link_->arq.abort(mono_now());
	if (phase_ != CLOSED && phase_ != CONNECTING && entered_) out_ += kiss::return_frame();   // back to the TNC's command mode
	for (int k = 0; k < 50 && !out_.empty() && phase_ != CLOSED; k++) { if (!flush()) break; if (!out_.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
	close_io();
}

void KissModemAdapter::close_io()
{
	if (fd_ >= 0) os::close(fd_);
	fd_ = -1;
	port_.close();
	connecting_ = false;
	phase_ = CLOSED;
	out_.clear();
	dec_.reset();
}

void KissModemAdapter::lost(const std::string &why, double now)
{
	close_io();
	next_try_ = now + 5;
	entered_ = false;
	if (err_ != why) say("KISS modem " + where() + ": " + why);
	err_ = why;
	if (link_) { auto l = link_; link_.reset(); l->arq.abort(now); l->why_ = "the connection to the KISS modem was lost"; }
	incoming_.clear();
}

void KissModemAdapter::open(double now)
{
	next_try_ = now + 5;
	if (signum::training::no_radio("a KISS modem (--kiss-modem)")) { err_ = "training: no radio"; return; }
	if (serial) {
		const std::string e = port_.open(ser);
		if (!e.empty()) { if (err_ != e) say("KISS modem " + where() + ": " + e); err_ = e; return; }
		phase_ = enter == ENTER_NONE ? READY : ENTERING;
		t_phase_ = now;
		enter_step_ = 0;
		if (phase_ == READY) ready(now);
		return;
	}
	addrinfo hints{}, *res = nullptr;
	hints.ai_socktype = SOCK_STREAM;
	if (os::getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) { err_ = "cannot look up " + host; return; }
	const int s = os::socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
	if (s < 0) { os::freeaddrinfo(res); err_ = "no socket"; return; }
	os::fcntl(s, F_SETFL, os::fcntl(s, F_GETFL) | O_NONBLOCK);
	const int one = 1;
	os::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	const int r = os::connect(s, res->ai_addr, res->ai_addrlen);
	os::freeaddrinfo(res);
	if (r != 0 && errno != EINPROGRESS) {
		const std::string e = "cannot connect to " + where() + ": " + std::strerror(errno);
		if (err_ != e) say("KISS modem " + e);
		err_ = e;
		os::close(s);
		return;
	}
	fd_ = s;
	connecting_ = true;
	phase_ = CONNECTING;
	t_phase_ = now;
}

void KissModemAdapter::ready(double now)
{
	(void)now;
	phase_ = READY;
	err_.clear();
	auto param = [&](int cmd, int v) { if (v >= 0) out_ += kiss::encode(uint8_t(kport << 4 | cmd), std::string(1, char(v))); };
	param(kiss::TXDELAY, txdelay);
	param(kiss::PERSIST, persist);
	param(kiss::SLOTTIME, slottime);
	param(kiss::TXTAIL, txtail);
	say("KISS modem " + where() + " ready as " + wire_call() + (entered_ ? " (put into KISS mode)" : ""));
}

bool KissModemAdapter::flush()
{
	while (!out_.empty()) {
		long n;
		if (serial) n = port_.write(out_.data(), out_.size());
		else {
			n = long(os::send(fd_, out_.data(), out_.size(), MSG_NOSIGNAL));
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
		}
		if (n < 0) { lost(serial ? "the serial port: " + port_.err() : std::string("connection: ") + std::strerror(errno), mono_now()); return false; }
		if (n == 0) break;
		out_.erase(0, size_t(n));
	}
	return true;
}

void KissModemAdapter::write_frame(const std::string &ax25)
{
	if (phase_ != READY) return;
	out_ += kiss::encode_data(ax25, kport);
	frames_out_++;
	t_out_ = mono_now();
}

void KissModemAdapter::reply(const std::string &to, const kiss::Pkt &p)
{
	const std::string f = kiss::ax25_ui(to, wire_call(), p.encode());
	if (!f.empty()) write_frame(f);
}

void KissModemAdapter::pump(double now)
{
	if (phase_ == CLOSED) { if (now >= next_try_) open(now); if (phase_ == CLOSED) return; }
	if (phase_ == CONNECTING) {
		pollfd p{fd_, POLLOUT, 0};
		if (os::poll(&p, 1, 0) != 1) { if (now - t_phase_ > 10) lost("no answer from the KISS port " + where(), now); return; }
		int e = 0;
		socklen_t el = sizeof e;
		if (os::getsockopt(fd_, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0) { lost("cannot connect to " + where() + ": " + std::strerror(e), now); return; }
		connecting_ = false;
		ready(now);
	}
	if (phase_ == ENTERING) {   // a TNC in its terminal mode: into KISS, then a moment for its reset
		const char *cmd = enter == ENTER_KANTRONICS ? "INTFACE KISS\r" : "KISS ON\r";
		const double t = now - t_phase_;
		if (enter_step_ == 0) { out_ += "\r\r\r"; enter_step_ = 1; }
		else if (enter_step_ == 1 && t > 0.5) { out_ += cmd; entered_ = true; enter_step_ = 2; }
		else if (enter_step_ == 2 && t > 1.0) { out_ += "RESET\r"; enter_step_ = 3; }
		else if (enter_step_ == 3 && t > 4.0) { dec_.reset(); ready(now); }
	}
	char buf[16384];
	for (int k = 0; k < 16; k++) {
		long n;
		if (serial) n = port_.read(buf, sizeof buf);
		else {
			n = long(os::recv(fd_, buf, sizeof buf, 0));
			if (n == 0) { lost("the KISS port closed the connection", now); return; }
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
		}
		if (n < 0) { lost(serial ? "the serial port: " + port_.err() : std::string("connection: ") + std::strerror(errno), now); return; }
		if (n == 0) break;
		if (phase_ != READY) continue;   // (the TNC's answers to the commands that put it into KISS)
		for (const kiss::Decoder::Frame &f : dec_.feed(buf, size_t(n))) {
			if ((f.type & 0x0F) != kiss::DATA || (f.type >> 4) != kport) continue;
			frames_in_++;
			t_heard_ = now;
			on_frame(f.data, now);
			if (phase_ == CLOSED) return;
		}
	}
	if (phase_ == READY && link_) {
		link_->arq.pump(now);
		if (link_->arq.resent_frames() > seen_resent_) t_resent_ = now;   // (the front panel's Resent and Timeout lamps)
		if (link_->arq.timeouts() > seen_tmo_) t_tmo_ = now;
		seen_resent_ = link_->arq.resent_frames();
		seen_tmo_ = link_->arq.timeouts();
		if (link_->t_up_ == 0 && link_->arq.up_at() > 0) { link_->t_up_ = now; say("KISS link to " + link_->arq.far + " up (" + where() + ")"); }
		if (link_->arq.state() == kiss::Arq::DOWN) {
			auto l = link_;
			link_.reset();
			if (l->arq.rtt_samples() >= 3) { seen_rate_ = l->arq.rate(); seen_lat_ = l->arq.latency(); }
			const std::string &w = l->arq.why();
			l->why_ = w;
			say("KISS link " + std::string(l->arq.caller() ? "to " : "from ") + l->arq.far + " ended" + (w.empty() ? "" : ": " + w) +
			    " (" + std::to_string(l->arq.sent_frames()) + " frames sent, " + std::to_string(l->arq.resent_frames()) + " again)");
		}
	}
	flush();
}

bool KissModemAdapter::beacon_idle(double now, std::string &why) const
{
	if (phase_ != READY) { why = "the KISS modem " + where() + " is not connected"; return false; }
	if (link_) { why = "a link is up through the KISS modem"; return false; }
	if (!out_.empty()) { why = "frames are still going to the modem"; return false; }
	if (t_heard_ > 0 && now - t_heard_ < 3) { why = "the channel is busy (a frame heard less than 3 s ago)"; return false; }
	if (t_out_ > 0 && now - t_out_ < 3) { why = "our own frame went out less than 3 s ago"; return false; }
	return true;
}

bool KissModemAdapter::send_beacon(const std::string &dst, const std::string &info, std::string &err)
{
	if (phase_ != READY) { err = "the KISS modem " + where() + " is not connected"; return false; }
	const std::string f = kiss::ax25_ui(dst, wire_call(), info);
	if (f.empty()) { err = "this station's call is not an AX.25 call: give --kiss-modem ...,call=CALL-SSID"; return false; }
	write_frame(f);
	return flush();
}

void KissModemAdapter::on_frame(const std::string &ax25, double now)
{
	std::string dst, src, info;
	if (!kiss::ax25_parse(ax25, dst, src, info)) return;
	last_heard_ = src;
	kiss::Pkt p;
	const bool ours = kiss::Pkt::parse(info, p);
	if (!ours && on_ui) { UiFrame u; u.dst = dst; u.src = src; u.info = info; on_ui(u); }   // (a beacon, another UI frame: beacon.hpp decides)
	if (dst != wire_call() || !ours) return;   // (another station's packet, or not this protocol)
	ours_in_++;
	t_ours_ = now;
	if (link_ && link_->arq.sid == p.sid && link_->arq.far == src) {
		if (p.version == kiss::VERSION) link_->arq.on_pkt(p, now);
		return;
	}
	kiss::Pkt r;
	r.sid = p.sid;
	if (p.type == kiss::CONN) {
		r.type = kiss::REJECT;
		if (p.version != kiss::VERSION) r.reason = 3;
		else if (link_) r.reason = 1;
		else if (!want_listen_) r.reason = 2;
		else {
			std::string st = book ? book->station_for("kiss", src) : "";
			if (st.empty()) st = base_call(src);
			auto l = std::make_shared<KissLink>(*this, st);
			l->arq.cfg = link_cfg();
			l->arq.me = wire_call();
			l->arq.far = src;
			l->arq.out = [this](const std::string &f) { write_frame(f); };
			if (SIGNUM_KNOB("SIGNUM_KISS_TRACE")) l->arq.trace = [this](const std::string &t) { say("kiss " + t); };
			l->arq.accept(p, now);
			l->t_up_ = now;
			link_ = l;
			seen_resent_ = seen_tmo_ = 0;
			incoming_.push_back(l);
			incoming_n_++;
			say("KISS call from " + src + " (" + where() + ")");
			return;
		}
		say("KISS call from " + src + " refused (" + (r.reason == 3 ? "another protocol version" : r.reason == 1 ? "busy" : "not listening") + ")");
		reply(src, r);
	} else if (p.type == kiss::DAT || p.type == kiss::ACK) {
		r.type = kiss::DISC;   // a link this end does not have (it ended, or this program restarted): tell the far end
		r.reason = 2;
		reply(src, r);
	} else if (p.type == kiss::DISC) {
		r.type = kiss::DISC_ACK;   // (our DISC_ACK was lost and the far end asks again)
		reply(src, r);
	}
}

std::shared_ptr<Link> KissModemAdapter::call(const std::string &peer, const std::string &k, const std::string &addr, std::string &err)
{
	if (k != "kiss") { err = "a KISS modem does not carry " + k; return nullptr; }
	if (phase_ != READY) { err = "the KISS modem " + where() + " is not connected" + (err_.empty() ? "" : ": " + err_); return nullptr; }
	const std::string far = ax25_call(addr.empty() || addr[0] == '@' ? peer : addr.substr(0, addr.find('@')));
	if (far.empty()) { err = "address " + (addr.empty() ? peer : addr) + " is not an AX.25 call (1-6 letters and digits, an SSID 0-15)"; return nullptr; }
	const std::string me = wire_call();
	if (me.empty()) { err = "this station's call is not an AX.25 call: give --kiss-modem ...,call=CALL-SSID"; return nullptr; }
	if (link_) { err = "the KISS modem has a link with " + link_->arq.far + " up"; return nullptr; }
	auto l = std::make_shared<KissLink>(*this, upper(peer));
	l->arq.cfg = link_cfg();
	l->arq.me = me;
	l->arq.far = far;
	static std::mt19937 rng{std::random_device{}()};
	l->arq.sid = uint16_t(rng());
	l->arq.out = [this](const std::string &f) { write_frame(f); };
	if (SIGNUM_KNOB("SIGNUM_KISS_TRACE")) l->arq.trace = [this](const std::string &t) { say("kiss " + t); };
	const double now = mono_now();
	l->arq.call(now);
	link_ = l;
	seen_resent_ = seen_tmo_ = 0;
	calls_++;
	say("calling " + far + " through the KISS modem " + where());
	l->arq.pump(now);
	flush();
	return l;
}

std::string KissModemAdapter::status_json() const
{
	const kiss::Arq *a = link_ ? &link_->arq : nullptr;
	return "{\"name\":" + jsonm::quote(name()) + ",\"serves\":[\"kiss\"],\"tnc\":" + jsonm::quote(where()) +
	       ",\"connected\":" + (phase_ == READY ? "true" : "false") + ",\"call\":" + jsonm::quote(wire_call()) +
	       ",\"mtu\":" + std::to_string(cfg.mtu) + ",\"window\":" + std::to_string(cfg.window) + ",\"listening\":" + (want_listen_ ? "true" : "false") +
	       ",\"links\":" + std::to_string(a && a->state() == kiss::Arq::UP ? 1 : 0) + ",\"calls\":" + std::to_string(calls_) +
	       ",\"incoming\":" + std::to_string(incoming_n_) + ",\"frames_in\":" + std::to_string(frames_in_) + ",\"frames_out\":" + std::to_string(frames_out_) +
	       ",\"ours_in\":" + std::to_string(ours_in_) + ",\"last_heard\":" + jsonm::quote(last_heard_) +
	       (a ? ",\"rate\":" + num(a->rate(), 0) + ",\"latency\":" + num(a->latency(), 1) + ",\"sent\":" + std::to_string(a->sent_frames()) +
	            ",\"resent\":" + std::to_string(a->resent_frames()) + ",\"timeouts\":" + std::to_string(a->timeouts()) : std::string()) +
	       ",\"error\":" + jsonm::quote(err_) + "}";
}

}  // namespace signum::transport
