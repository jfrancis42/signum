// tcp.cpp: the TCP transports and their Noise session (tcp.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "tcp.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/sockios.h>
#endif

#include <cerrno>
#include <cstring>
#include <thread>

namespace signum::transport {

static const char kPrologue[] = "Signum transport v1";

// ---- trust -----------------------------------------------------------------------------------------------
std::string TrustCfg::check(const std::string &call, const sc::Key32 &pub)
{
	if (!ks) return "no key store";
	if (!sc::valid_call(call)) return "the other side gave no valid call sign";
	const std::string fp = sc::fingerprint(pub);
	if (const sc::Peer *p = ks->peer(call)) {
		if (p->pub != pub)
			return "the key " + call + " presented (" + fp + ") is not the one stored here for it (" + sc::fingerprint(p->pub) +
			       "): refused. A changed key is never replaced by itself: compare fingerprints, then replace it by hand";
		if (need_verified && !p->verified) return "the key stored for " + call + " is not verified, and trust is \"verified\"";
		return "";
	}
	const std::string b = base_call(call);
	auto it = bootstrap.find(b);
	if (it != bootstrap.end() && it->second > mono_now()) {
		const std::string e = ks->add_peer(b, pub, false);
		if (!e.empty()) return "first contact with " + call + ": cannot store its key: " + e;
		bootstrap.erase(it);   // one first contact per bootstrap
		if (log) log("first contact with " + b + " (bootstrap started by hand): its key " + fp + " is now stored, not verified");
		return "";
	}
	return "no key stored here for " + call + " (" + fp + "): refused. Import its public key, or start a bootstrap for " + b + " by hand";
}

// ---- the channel ---------------------------------------------------------------------------------------------
void SecureChannel::frame(uint8_t type, const std::string &body)
{
	out.push_back(char(type));
	out.push_back(char((body.size() >> 8) & 0xFF));
	out.push_back(char(body.size() & 0xFF));
	out += body;
}

void SecureChannel::start()
{
	my_pre_ = "SGNT";
	my_pre_.push_back(char(1));
	my_pre_.push_back(mode_ == INTERNET ? 'I' : 'V');
	uint8_t flags = 0;
#ifdef SIGNUM_PQC
	flags |= 1;
#endif
	if (sign_want_ && mode_ == RFIP) flags |= 2;
	my_pre_.push_back(char(flags));
	// rf-ip (amateur RF): the call sign goes here, in clear, not in the encrypted handshake payloads (nothing on an
	// amateur link is hidden that need not be: the handshake's own keys and tags only)
	if (mode_ == RFIP) { my_pre_.push_back(char(std::min<size_t>(mycall_.size(), 32))); my_pre_ += mycall_.substr(0, 32); }
	frame('P', my_pre_);
}

void SecureChannel::fail(const std::string &w, bool tell)
{
	if (st_ == FAILED) return;
	if (tell) {
		std::string body;
		if ((st_ == UP || st_ == WAIT_ACCEPT || (st_ == HS && hs_.done())) && seal('E', w, body)) frame('E', body);
		else frame('E', w.substr(0, 1000));
	}
	why = w;
	st_ = FAILED;
}

void SecureChannel::refuse(const std::string &w) { fail(w, true); }

bool SecureChannel::seal(uint8_t type, const std::string &data, std::string &body)
{
	const uint8_t ad1 = type;
	sc::Bytes o;
	if (mode_ == INTERNET) {
		if (!tx_.encrypt(&ad1, 1, reinterpret_cast<const uint8_t *>(data.data()), data.size(), o)) return false;
		body.assign(o.begin(), o.end());
		return true;
	}
	body = data;
	if (type == 'A' || sign) {
		std::string ad(1, char(type));
		ad += data;
		if (!tx_.encrypt(reinterpret_cast<const uint8_t *>(ad.data()), ad.size(), nullptr, 0, o) || o.size() != 16) return false;
		body.append(o.begin(), o.end());
	}
	return true;
}

bool SecureChannel::open(uint8_t type, const std::string &body, std::string &data)
{
	const uint8_t ad1 = type;
	sc::Bytes o;
	if (mode_ == INTERNET) {
		if (!rx_.decrypt(&ad1, 1, reinterpret_cast<const uint8_t *>(body.data()), body.size(), o)) return false;
		data.assign(o.begin(), o.end());
		return true;
	}
	if (type == 'A' || sign) {
		if (body.size() < 16) return false;
		data = body.substr(0, body.size() - 16);
		std::string ad(1, char(type));
		ad += data;
		return rx_.decrypt(reinterpret_cast<const uint8_t *>(ad.data()), ad.size(), reinterpret_cast<const uint8_t *>(body.data()) + body.size() - 16, 16, o) && o.empty();
	}
	data = body;
	return true;
}

void SecureChannel::keys_ready()
{
	// Split(): the CipherStates move out of the handshake (copied: the handshake is not used again)
	tx_ = hs_.tx();
	rx_ = hs_.rx();
	sas = sc::sas(hs_.hash());
}

void SecureChannel::flush_held()
{
	while (!held_.empty()) { send(held_.front()); held_.pop_front(); }
	if (closed_sent_) { closed_sent_ = false; close(); }
}

void SecureChannel::send(const std::string &data)
{
	if (sent_close_) return;
	if (st_ != UP) { if (st_ != FAILED && st_ != CLOSED) held_.push_back(data); return; }
	for (size_t i = 0; i < data.size(); i += kRec) {
		std::string body;
		if (!seal('D', data.substr(i, kRec), body)) { fail("sealing a record failed", false); return; }
		frame('D', body);
	}
}

void SecureChannel::close()
{
	if (st_ != UP) { if (st_ == PRE || st_ == HS || st_ == WAIT_ACCEPT) closed_sent_ = true; return; }
	if (sent_close_) return;
	std::string body;
	if (seal('C', "", body)) frame('C', body);
	sent_close_ = true;
}

void SecureChannel::feed(const char *p, size_t n)
{
	in_.append(p, n);
	while (st_ != FAILED && in_.size() >= 3) {
		const uint8_t type = uint8_t(in_[0]);
		const size_t len = (size_t(uint8_t(in_[1])) << 8) | uint8_t(in_[2]);
		if (in_.size() < 3 + len) break;
		const std::string body = in_.substr(3, len);
		in_.erase(0, 3 + len);
		handle(type, body);
	}
}

void SecureChannel::handle(uint8_t type, const std::string &body)
{
	if (type == 'E') {
		std::string w = body;
		if (st_ == UP || st_ == WAIT_ACCEPT || (st_ == HS && hs_.done())) { if (!open('E', body, w)) w = "(an error record that did not check)"; }
		std::string clean;
		for (char c : w) clean += (c >= 32 && c < 127) ? c : '?';
		why = "the other side ended the link, saying: " + clean;
		st_ = FAILED;
		return;
	}
	switch (st_) {
	case PRE: {
		if (type != 'P') { fail("not a Signum transport (no preamble)", false); return; }
		if (body.size() < 7 || body.compare(0, 4, "SGNT") != 0) { fail("not a Signum transport (bad preamble)", false); return; }
		if (uint8_t(body[4]) != 1) { fail("the other side speaks transport version " + std::to_string(int(uint8_t(body[4]))) + ", this one 1", true); return; }
		const char their = body[5], mine = mode_ == INTERNET ? 'I' : 'V';
		if (their != mine) {
			fail(std::string("the two ends disagree on the mode: this side is ") + (mode_ == INTERNET ? "internet (encrypted)" : "rf-ip (verify, data in clear)") +
			     ", the other " + (their == 'I' ? "internet" : their == 'V' ? "rf-ip" : "unknown"), true);
			return;
		}
		if (mode_ == RFIP) {
			const size_t n = body.size() > 7 ? uint8_t(body[7]) : 0;
			if (body.size() < 8 + n || n == 0) { fail("rf-ip: the preamble names no call sign", true); return; }
			pre_call_ = upper(body.substr(8, n));
			if (init_ && base_call(pre_call_) != base_call(target_)) { fail("reached " + pre_call_ + ", not " + target_, true); return; }
		}
		const uint8_t fl = uint8_t(body[6]), mf = uint8_t(my_pre_[6]);
		pq = (fl & 1) && (mf & 1);
		sign = mode_ == RFIP && ((fl & 2) || (mf & 2));
		sc::Bytes pro(kPrologue, kPrologue + sizeof kPrologue - 1);
		const std::string &a = init_ ? my_pre_ : body, &b = init_ ? body : my_pre_;
		pro.insert(pro.end(), a.begin(), a.end());
		pro.insert(pro.end(), b.begin(), b.end());
		if (!trust_ || !trust_->ks || !trust_->ks->has_key()) { fail("this station has no key", true); return; }
		hs_.init(sc::Pattern::XX, init_, pro, &trust_->ks->me(), nullptr, nullptr, pq);
		if (!hs_.ok()) { fail("the handshake cannot start in this build", true); return; }
		st_ = HS;
		if (init_) {
			sc::Bytes m;
			if (!hs_.write({}, m)) { fail("handshake: cannot write the first message", false); return; }
			frame('H', std::string(m.begin(), m.end()));
		}
		return;
	}
	case HS: {
		if (type != 'H') { fail("expected the handshake", true); return; }
		sc::Bytes pay;
		if (!hs_.read(sc::Bytes(body.begin(), body.end()), pay)) { fail("the handshake failed (a damaged message, or not the same protocol)", true); return; }
		const std::string pl(pay.begin(), pay.end());
		if (init_) {
			// message 2: the responder's key and call sign
			if (!hs_.has_remote_static()) { fail("handshake: no key from the other side", true); return; }
			peer_call = mode_ == RFIP ? pre_call_ : upper(pl);
			peer_pub = hs_.remote_static();
			if (base_call(peer_call) != base_call(target_)) { fail("reached " + (peer_call.empty() ? std::string("a station with no call sign") : peer_call) + ", not " + target_, true); return; }
			const std::string e = trust_->check(peer_call, peer_pub);
			if (!e.empty()) { fail(e, true); return; }
			sc::Bytes m;
			if (!hs_.write(payload_call(), m)) { fail("handshake: cannot write the last message", false); return; }
			frame('H', std::string(m.begin(), m.end()));
			keys_ready();
			st_ = WAIT_ACCEPT;
		} else if (!hs_.done()) {
			// message 1: answer with our key and call sign
			sc::Bytes m;
			if (!hs_.write(payload_call(), m)) { fail("handshake: cannot write the second message", false); return; }
			frame('H', std::string(m.begin(), m.end()));
		} else {
			// message 3: the initiator's key and call sign; accept or refuse
			keys_ready();
			peer_call = mode_ == RFIP ? pre_call_ : upper(pl);
			peer_pub = hs_.remote_static();
			const std::string e = trust_->check(peer_call, peer_pub);
			if (!e.empty()) { fail(e, true); return; }
			std::string a;
			if (!seal('A', "", a)) { fail("sealing the accept failed", false); return; }
			frame('A', a);
			st_ = UP;
			flush_held();
		}
		return;
	}
	case WAIT_ACCEPT: {
		std::string d;
		if (type != 'A' || !open('A', body, d)) { fail("the other side's accept did not check (keys differ)", false); return; }
		st_ = UP;
		flush_held();
		return;
	}
	case UP:
	case CLOSED: {
		std::string d;
		if (type == 'D') { if (!open('D', body, d)) { fail(mode_ == INTERNET ? "a record failed to decrypt: the link is ended" : "a record's tag did not check: the link is ended", true); return; } app += d; return; }
		if (type == 'C') { if (!open('C', body, d)) { fail("an end record that did not check", false); return; } peer_closed = true; return; }
		fail("an unexpected frame", true);
		return;
	}
	default: return;
	}
}

// ---- connecting -----------------------------------------------------------------------------------------------
struct ConnJob {
	std::mutex m;
	bool done = false, abandoned = false;
	int fd = -1;
	std::string err;
};

static void tune_socket(int fd)
{
	const int one = 1;
	::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
#ifdef TCP_KEEPIDLE
	const int idle = 30, intvl = 10, cnt = 6;   // a vanished peer is noticed within about 90 s
	::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
	::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof intvl);
	::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
#endif
	::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
}

static void connect_thread(std::shared_ptr<ConnJob> job, std::string host, std::string port)
{
	addrinfo hints{}, *res = nullptr;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_family = AF_UNSPEC;
	int fd = -1;
	std::string err;
	const int g = ::getaddrinfo(host.c_str(), port.c_str(), &hints, &res);
	if (g != 0) err = "cannot look up " + host + ": " + ::gai_strerror(g);
	for (addrinfo *a = res; a && fd < 0; a = a->ai_next) {
		int s = ::socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
		if (s < 0) continue;
		::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL) | O_NONBLOCK);
		int r = ::connect(s, a->ai_addr, a->ai_addrlen);
		if (r != 0 && errno == EINPROGRESS) {
			pollfd p{s, POLLOUT, 0};
			r = ::poll(&p, 1, 15000) == 1 ? 0 : -1;
			int e = 0;
			socklen_t el = sizeof e;
			if (r == 0 && (::getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0)) { r = -1; errno = e; }
			else if (r != 0) errno = ETIMEDOUT;
		}
		if (r == 0) fd = s;
		else { err = "cannot connect to " + host + " port " + port + ": " + std::strerror(errno); ::close(s); }
	}
	if (res) ::freeaddrinfo(res);
	std::lock_guard<std::mutex> lg(job->m);
	if (job->abandoned) { if (fd >= 0) ::close(fd); return; }
	job->fd = fd;
	job->err = err;
	job->done = true;
}

// ---- the link ---------------------------------------------------------------------------------------------------
TcpLink::TcpLink(bool caller, SecureChannel::Mode mode, const std::string &mycall, const std::string &peer, const std::string &where, TrustCfg *trust, bool sign_want)
    : caller_(caller), ch_(caller, mode, mycall, peer, trust, sign_want), peer_(upper(peer)), where_(where)
{
	t0_ = mono_now();
}

TcpLink::~TcpLink()
{
	if (job_) { std::lock_guard<std::mutex> g(job_->m); job_->abandoned = true; if (job_->done && job_->fd >= 0) ::close(job_->fd); job_->fd = -1; }
	if (fd_ >= 0) ::close(fd_);
}

void TcpLink::dial(const std::string &host, const std::string &port)
{
	job_ = std::make_shared<ConnJob>();
	std::thread(connect_thread, job_, host, port).detach();
}

void TcpLink::adopt(int fd)
{
	fd_ = fd;
	tune_socket(fd_);
	ch_.start();
}

Link::View TcpLink::view() const
{
	View v;
	v.state = st_;
	v.caller = caller_;
	v.remote = ch_.peer_call.empty() ? peer_ : ch_.peer_call;
	v.tx_pending = st_ == State::STANDBY ? 0 : ch_.out.size() + ch_.held() + kernel_unacked();
	return v;
}

size_t TcpLink::kernel_unacked() const
{
#ifdef SIOCOUTQ
	int n = 0;
	if (fd_ >= 0 && ::ioctl(fd_, SIOCOUTQ, &n) == 0 && n > 0) return size_t(n);
#endif
	return 0;
}

Info TcpLink::info() const
{
	Info i;
	i.transport = ch_.mode() == SecureChannel::INTERNET ? "internet" : "rf-ip";
	i.detail = ch_.mode() == SecureChannel::INTERNET ? "TCP, encrypted" : "TCP over amateur RF, verify";
	i.channel = where_;
	i.rf = ch_.mode() != SecureChannel::INTERNET;
	i.encrypted = ch_.mode() == SecureChannel::INTERNET && ch_.up();
	i.authenticated = st_ == State::CONNECTED;
	i.signed_records = ch_.sign;
	i.pq = ch_.pq;
	if (st_ == State::CONNECTED) { i.peer_key = sc::fingerprint(ch_.peer_pub); i.sas = ch_.sas; }
	return i;
}

void TcpLink::end(const std::string &why)
{
	if (st_ == State::STANDBY) return;
	why_ = why;
	st_ = State::STANDBY;
	if (!ch_.app.empty()) { nrx_ += int64_t(ch_.app.size()); rx_ += ch_.app; ch_.app.clear(); }   // what came with the end is delivered
	if (fd_ >= 0) {
		// an orderly end: our own end record (or a refusal) still waiting goes out first (best effort, never blocking)
		if (!ch_.out.empty()) { const ssize_t n = ::send(fd_, ch_.out.data(), ch_.out.size(), MSG_NOSIGNAL); (void)n; ch_.out.clear(); }
		::close(fd_);
		fd_ = -1;
	}
	const std::string who = !ch_.peer_call.empty() ? ch_.peer_call : !peer_.empty() ? peer_ : std::string("a station not yet identified");
	if (log) log((caller_ ? "link to " : "link from ") + who + " (" + where_ + ") ended" + (why.empty() ? "" : ": " + why));
}

void TcpLink::disconnect()
{
	if (st_ == State::STANDBY) return;
	if (st_ == State::CALLING) { end("stopped"); return; }
	if (!want_close_) { want_close_ = true; close_at_ = mono_now(); ch_.close(); }
}

void TcpLink::abort()
{
	if (st_ == State::STANDBY) return;
	if (fd_ >= 0) { linger lg{1, 0}; ::setsockopt(fd_, SOL_SOCKET, SO_LINGER, &lg, sizeof lg); }   // a reset, at once
	end("aborted");
}

void TcpLink::pump(double now)
{
	if (st_ == State::STANDBY) return;
	if (job_) {
		std::lock_guard<std::mutex> g(job_->m);
		if (!job_->done) {
			if (now - t0_ > 30) { job_->abandoned = true; job_.reset(); end("no answer from " + where_); }
			return;
		}
		const int fd = job_->fd;
		const std::string err = job_->err;
		job_->fd = -1;
		job_.reset();
		if (fd < 0) { end(err.empty() ? "cannot connect to " + where_ : err); return; }
		fd_ = fd;
		tune_socket(fd_);
		ch_.start();
	}
	if (fd_ < 0) return;
	// read what is there
	char buf[65536];
	for (int k = 0; k < 8; k++) {
		const ssize_t n = ::recv(fd_, buf, sizeof buf, 0);
		if (n > 0) { ch_.feed(buf, size_t(n)); continue; }
		if (n == 0) {
			if (ch_.st() == SecureChannel::FAILED) { end(ch_.why); return; }
			if (ch_.peer_closed) { if (!want_close_) { want_close_ = true; ch_.close(); } end(""); return; }
			end(st_ == State::CONNECTED ? "the connection closed without an end record (cut, or someone in the middle)" : "the other side closed the connection");
			return;
		}
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		end(std::string("receive failed: ") + std::strerror(errno));
		return;
	}
	if (!ch_.app.empty()) { nrx_ += int64_t(ch_.app.size()); rx_ += ch_.app; ch_.app.clear(); }
	if (st_ == State::CALLING && ch_.up()) {
		st_ = State::CONNECTED;
		t_up_ = now;
		if (log) log((caller_ ? "linked to " : "link from ") + ch_.peer_call + " over " + (ch_.mode() == SecureChannel::INTERNET ? "the internet (encrypted" : "rf-ip (verify") +
		             (ch_.pq ? ", post-quantum" : "") + (ch_.sign ? ", signed" : "") + "), key " + sc::fingerprint(ch_.peer_pub) + ", SAS " + ch_.sas);
	}
	// write what is waiting
	while (!ch_.out.empty()) {
		const ssize_t n = ::send(fd_, ch_.out.data(), ch_.out.size(), MSG_NOSIGNAL);
		if (n > 0) { ch_.out.erase(0, size_t(n)); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
		end(std::string("send failed: ") + std::strerror(errno));
		return;
	}
	if (ch_.st() == SecureChannel::FAILED && ch_.out.empty()) { end(ch_.why); return; }
	if (ch_.peer_closed && !want_close_) { want_close_ = true; close_at_ = now; ch_.close(); }   // answer the far end's 'C' with ours
	if (want_close_ && ch_.out.empty() && !shut_ && ch_.sent_close()) { ::shutdown(fd_, SHUT_WR); shut_ = true; }
	if (shut_ && ch_.peer_closed) { end(""); return; }
	if (want_close_ && now - close_at_ > 60) { end("the far end did not confirm the end"); return; }
	if (st_ == State::CALLING && now - t0_ > (ch_.pq ? 60 : 30)) end("the handshake did not complete");
}

// ---- the adapter -----------------------------------------------------------------------------------------------
TcpAdapter::~TcpAdapter()
{
	for (auto &l : listeners) if (l.fd >= 0) ::close(l.fd);
}

bool TcpAdapter::parse_listen(const std::string &spec, Listener &l, std::string &err)
{
	const size_t c = spec.find(':');
	const std::string m = spec.substr(0, c);
	if (m == "internet") l.mode = SecureChannel::INTERNET;
	else if (m == "rf-ip") l.mode = SecureChannel::RFIP;
	else { err = "--tcp-listen " + spec + ": give internet:[ADDR:]PORT or rf-ip:[ADDR:]PORT"; return false; }
	if (c == std::string::npos || c + 1 >= spec.size()) { err = "--tcp-listen " + spec + ": no port"; return false; }
	l.spec = spec;
	return true;
}

std::string TcpAdapter::ensure_key()
{
	if (!trust.ks) return "no key store";
	if (trust.ks->has_key()) return "";
	const std::string e = trust.ks->generate(false);
	if (!e.empty()) return "cannot make this station's key: " + e;
	if (log) log("made this station's key (" + sc::fingerprint(trust.ks->me().pub) + ") in " + trust.ks->dir());
	return "";
}

std::string TcpAdapter::open_listeners()
{
	for (auto &l : listeners) {
		std::string rest = l.spec.substr(l.spec.find(':') + 1), host, port;
		const size_t c = rest.rfind(':');
		if (c == std::string::npos) port = rest;
		else { host = rest.substr(0, c); port = rest.substr(c + 1); }
		if (host.size() > 1 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
		addrinfo hints{}, *res = nullptr;
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_flags = AI_PASSIVE;
		hints.ai_family = host.empty() ? AF_INET6 : AF_UNSPEC;
		if (::getaddrinfo(host.empty() ? nullptr : host.c_str(), port.c_str(), &hints, &res) != 0 || !res) return "--tcp-listen " + l.spec + ": bad address";
		const int fd = ::socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
		const int one = 1, zero = 0;
		if (fd >= 0) {
			::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
			if (res->ai_family == AF_INET6 && host.empty()) ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);   // both v4 and v6
		}
		if (fd < 0 || ::bind(fd, res->ai_addr, res->ai_addrlen) != 0 || ::listen(fd, 8) != 0) {
			const std::string e = std::strerror(errno);
			if (fd >= 0) ::close(fd);
			::freeaddrinfo(res);
			return "--tcp-listen " + l.spec + ": " + e;
		}
		::freeaddrinfo(res);
		::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
		l.fd = fd;
		if (log) log("listening on " + l.spec + (l.mode == SecureChannel::INTERNET ? " (internet: encrypted)" : " (rf-ip: verify, data in clear)"));
	}
	return listeners.empty() ? "" : ensure_key();
}

std::shared_ptr<Link> TcpAdapter::call(const std::string &peer, const std::string &kind, const std::string &addr, std::string &err)
{
	if (!serves(kind)) { err = "tcp does not carry " + kind; return nullptr; }
	err = ensure_key();
	if (!err.empty()) return nullptr;
	std::string host, port;
	const size_t c = addr.rfind(':');
	if (c == std::string::npos || c + 1 >= addr.size()) { err = "address " + addr + ": give HOST:PORT"; return nullptr; }
	host = addr.substr(0, c);
	port = addr.substr(c + 1);
	if (host.size() > 1 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
	auto l = std::make_shared<TcpLink>(true, kind == "internet" ? SecureChannel::INTERNET : SecureChannel::RFIP, mycall ? mycall() : "", peer, addr, &trust, sign);
	l->log = log;
	l->dial(host, port);
	live_.push_back(l);
	return l;
}

void TcpAdapter::pump(double now)
{
	for (auto &L : listeners) {
		if (L.fd < 0) continue;
		for (int k = 0; k < 4; k++) {
			sockaddr_storage sa{};
			socklen_t sl = sizeof sa;
			const int fd = ::accept4(L.fd, reinterpret_cast<sockaddr *>(&sa), &sl, SOCK_CLOEXEC);
			if (fd < 0) break;
			char host[INET6_ADDRSTRLEN + 8] = "?", serv[16] = "";
			::getnameinfo(reinterpret_cast<sockaddr *>(&sa), sl, host, sizeof host, serv, sizeof serv, NI_NUMERICHOST | NI_NUMERICSERV);
			const std::string from = std::string(host) + ":" + serv;
			if (!listen_ || answering_.size() >= 8) {
				refused_++;
				last_refusal_ = from + ": " + (listen_ ? "too many connections being answered" : "not listening");
				::close(fd);
				continue;
			}
			auto l = std::make_shared<TcpLink>(false, L.mode, mycall ? mycall() : "", "", from, &trust, sign);
			l->log = log;
			l->adopt(fd);
			live_.push_back(l);
			answering_.push_back(l);
		}
	}
	for (auto &l : live_) l->pump(now);
	for (size_t i = 0; i < answering_.size();) {
		auto &l = answering_[i];
		if (l->ready()) { accepted_++; incoming_.push_back(l); answering_.erase(answering_.begin() + long(i)); continue; }
		if (l->finished()) {
			refused_++;
			last_refusal_ = l->info().channel + ": " + l->why();
			if (log) log("a connection from " + l->info().channel + " was refused: " + l->why());
			answering_.erase(answering_.begin() + long(i));
			continue;
		}
		i++;
	}
	// forget the links that are over and that nobody holds any more
	for (size_t i = 0; i < live_.size();) {
		if (live_[i]->finished() && live_[i].use_count() == 1) { live_.erase(live_.begin() + long(i)); continue; }
		i++;
	}
}

std::string TcpAdapter::status_json() const
{
	std::string ls = "[";
	for (size_t i = 0; i < listeners.size(); i++) ls += (i ? "," : "") + std::string("{\"spec\":") + jsonm::quote(listeners[i].spec) + ",\"open\":" + (listeners[i].fd >= 0 ? "true" : "false") + "}";
	ls += "]";
	const bool key = trust.ks && trust.ks->has_key();
	return "{\"name\":\"tcp\",\"serves\":[\"internet\",\"rf-ip\"],\"listeners\":" + ls + ",\"listening\":" + (listen_ ? "true" : "false") +
	       ",\"trust\":" + (trust.need_verified ? "\"verified\"" : "\"stored\"") + ",\"sign\":" + (sign ? "true" : "false") +
	       ",\"key\":" + jsonm::quote(key ? sc::fingerprint(trust.ks->me().pub) : std::string()) +
	       ",\"pq\":" +
#ifdef SIGNUM_PQC
	       "true"
#else
	       "false"
#endif
	       + ",\"links\":" + std::to_string(live_.size()) + ",\"accepted\":" + std::to_string(accepted_) + ",\"refused\":" + std::to_string(refused_) +
	       ",\"last_refusal\":" + jsonm::quote(last_refusal_) + "}";
}

}  // namespace signum::transport
