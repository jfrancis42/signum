// tcp.cpp: the TCP transports and their Noise session (tcp.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "tcp.hpp"
#include "relay.hpp"
#include "knobs.hpp"
#include "../sync/signing.hpp"

#include "os_compat.hpp"
#include <fcntl.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/sockios.h>
#endif

#include <algorithm>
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
	const sc::Peer *p = ks->peer(call);
	// A key stored only for the bare call (N0GQ) and another one presented by N0GQ-2: not a changed key but maybe
	// another node of the call with its own key (docs/md/nodes.md): checked like an unknown station's.
	const bool other_node = p && p->pub != pub && !ks->peer_exact(call);
	if (other_node) p = nullptr;
	if (p) {
		if (p->pub != pub)
			return "the key " + call + " presented (" + fp + ") is not the one stored here for it (" + sc::fingerprint(p->pub) +
			       "): refused. A changed key is never replaced by itself: compare fingerprints, then replace it by hand";
		if (need_verified && !p->verified) return "the key stored for " + call + " is not verified, and trust is \"verified\"";
		return "";
	}
	if (record_ok) {
		if (record_ok(call, pub)) return "";
		return "no key stored here for " + call + " (" + fp + "), and no valid node record of " + call + " carries that key: refused";
	}
	const std::string b = base_call(call);
	auto it = bootstrap.find(b);
	if (it != bootstrap.end() && it->second > mono_now()) {
		const std::string e = ks->add_peer(other_node ? upper(call) : b, pub, false);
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
	// rf-ip in a build without signing (docs/md/signing.md): 'R', no handshake at all (nothing on the air is signed)
	my_pre_.push_back(mode_ == INTERNET ? 'I' : hfsync::signing::built() ? 'V' : 'R');
	uint8_t flags = 0;
#ifdef SIGNUM_PQC
	flags |= 1;
#endif
	if (sign_want_ && mode_ == RFIP) flags |= 2;
	if (relay_ctl_) flags |= 4;
	if (!net_.empty()) flags |= 8;
	if (mode_ == RFIP && !hfsync::signing::refuse_unsigned()) flags |= 16;   // (takes an unsigned rf-ip link: 'R')
	my_pre_.push_back(char(flags));
	// rf-ip (amateur RF): the call sign goes here, in clear, not in the encrypted handshake payloads (nothing on an
	// amateur link is hidden that need not be: the handshake's own keys and tags only)
	if (mode_ == RFIP) { my_pre_.push_back(char(std::min<size_t>(mycall_.size(), 32))); my_pre_ += mycall_.substr(0, 32); }
	// training (docs/md/training.md): the network's name, so that each end can say why a link between two networks
	// is refused (the prologue below makes the refusal cryptographic too, for a version that does not read this)
	if (!net_.empty()) { my_pre_.push_back(char(std::min<size_t>(net_.size(), 32))); my_pre_ += net_.substr(0, 32); }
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

void SecureChannel::splice()
{
	if (st_ != UP || !relay_ctl_) return;
	std::string body;
	if (seal('S', "", body)) frame('S', body);
	st_ = SPLICED;
}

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
	if (plain_) return true;   // (unsigned rf-ip: nothing added)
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
	if (plain_) { data = body; return true; }   // (unsigned rf-ip: nothing to check)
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
	while (st_ != FAILED && st_ != SPLICED && in_.size() >= 3) {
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
		const char their = body[5], mine = my_pre_[5];
		const bool their_rf = their == 'V' || their == 'R';
		if (mode_ == INTERNET ? their != 'I' : !their_rf) {
			fail(std::string("the two ends disagree on the mode: this side is ") + (mode_ == INTERNET ? "internet (encrypted)" : "rf-ip (data in clear)") +
			     ", the other " + (their == 'I' ? "internet" : their_rf ? "rf-ip" : "unknown"), true);
			return;
		}
		// rf-ip with an end that signs nothing ('R': a build without signing): no handshake, no tags, both ends only
		// say who they are; taken unless the signing end refuses unsigned links (flag bit 4 clear: --unsigned refuse)
		if (mode_ == RFIP && (their == 'R' || mine == 'R')) {
			const bool their_ok = their == 'R' || (uint8_t(body[6]) & 16), mine_ok = mine == 'R' || (uint8_t(my_pre_[6]) & 16);
			if (!mine_ok) { fail("the other station runs without signing (unsigned rf-ip), and this one refuses unsigned links (--unsigned refuse)", true); return; }
			if (!their_ok) { fail("the other station refuses unsigned links (--unsigned refuse), and this one runs without signing", true); return; }
			plain_ = true;
		}
		if (mode_ == RFIP) {
			const size_t n = body.size() > 7 ? uint8_t(body[7]) : 0;
			if (body.size() < 8 + n || n == 0) { fail("rf-ip: the preamble names no call sign", true); return; }
			pre_call_ = upper(body.substr(8, n));
			if (init_ && base_call(pre_call_) != base_call(target_)) { fail("reached " + pre_call_ + ", not " + target_, true); return; }
		}
		const uint8_t fl = uint8_t(body[6]), mf = uint8_t(my_pre_[6]);
		{   // the training network (flag bit 3): both ends in the same one, or both real (docs/md/training.md)
			std::string theirs;
			if (fl & 8) {
				const size_t at = mode_ == RFIP ? 8 + size_t(uint8_t(body[7])) : 7;
				const size_t n = body.size() > at ? uint8_t(body[at]) : 0;
				if (n == 0 || body.size() < at + 1 + n) { fail("a training preamble without its network name", true); return; }
				theirs = body.substr(at + 1, n);
			}
			if (theirs != net_) {
				std::string w;
				if (net_.empty()) w = "the other station is a TRAINING station (network " + theirs + "): a real station never links with training";
				else if (theirs.empty()) w = "TRAINING network " + net_ + ": the other station is a real station, and training never links with real ones";
				else w = "TRAINING network " + net_ + ": the other station is in training network " + theirs + ", not this one";
				fail(w, true);
				return;
			}
		}
		if (bool(fl & 4) != relay_ctl_) {
			fail(relay_ctl_ ? (init_ ? "that address is a station's own port, not a Signum relay" : "a station's own session reached a relay's port (relays carry only their clients' sessions)")
			                : (init_ ? "that address is a Signum relay, not the station itself (call through the relay: relay:CALL@HOST:PORT)" : "a relay client reached this station's own port, not a relay"),
			     true);
			return;
		}
		if (plain_) {   // unsigned rf-ip: up at once, the call each preamble names (nothing proves it)
			peer_call = pre_call_;
			st_ = UP;
			flush_held();
			return;
		}
		pq = (fl & 1) && (mf & 1);
		sign = mode_ == RFIP && ((fl & 2) || (mf & 2));
		sc::Bytes pro(kPrologue, kPrologue + sizeof kPrologue - 1);
		if (!net_.empty()) { const std::string t = "\ntraining:" + net_; pro.insert(pro.end(), t.begin(), t.end()); }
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
		if (type == 'S' && relay_ctl_ && init_) { if (!open('S', body, d)) { fail("a splice record that did not check", false); return; } st_ = SPLICED; return; }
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

void tune_socket(int fd)
{
	const int one = 1;
	os::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	os::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
#ifdef TCP_KEEPIDLE
	const int idle = 30, intvl = 10, cnt = 6;   // a vanished peer is noticed within about 90 s
	os::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
	os::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof intvl);
	os::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
#endif
	os::fcntl(fd, F_SETFL, os::fcntl(fd, F_GETFL) | O_NONBLOCK);
}

static void connect_thread(std::shared_ptr<ConnJob> job, std::string host, std::string port)
{
	addrinfo hints{}, *res = nullptr;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_family = AF_UNSPEC;
	int fd = -1;
	std::string err;
	const int g = os::getaddrinfo(host.c_str(), port.c_str(), &hints, &res);
	if (g != 0) err = "cannot look up " + host + ": " + ::gai_strerror(g);
	for (addrinfo *a = res; a && fd < 0; a = a->ai_next) {
		int s = os::socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
		if (s < 0) continue;
		os::fcntl(s, F_SETFL, os::fcntl(s, F_GETFL) | O_NONBLOCK);
		int r = os::connect(s, a->ai_addr, a->ai_addrlen);
		if (r != 0 && errno == EINPROGRESS) {
			pollfd p{s, POLLOUT, 0};
			r = os::poll(&p, 1, 15000) == 1 ? 0 : -1;
			int e = 0;
			socklen_t el = sizeof e;
			if (r == 0 && (os::getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0)) { r = -1; errno = e; }
			else if (r != 0) errno = ETIMEDOUT;
		}
		if (r == 0) fd = s;
		else { err = "cannot connect to " + host + " port " + port + ": " + std::strerror(errno); os::close(s); }
	}
	if (res) os::freeaddrinfo(res);
	std::lock_guard<std::mutex> lg(job->m);
	if (job->abandoned) { if (fd >= 0) os::close(fd); return; }
	job->fd = fd;
	job->err = err;
	job->done = true;
}

// ---- the link ---------------------------------------------------------------------------------------------------
TcpLink::TcpLink(bool caller, SecureChannel::Mode mode, const std::string &mycall, const std::string &peer, const std::string &where, TrustCfg *trust, bool sign_want,
                 bool relay_ctl)
    : caller_(caller), ch_(caller, mode, mycall, peer, trust, sign_want, relay_ctl), peer_(upper(peer)), where_(where)
{
	t0_ = mono_now();
}

TcpLink::~TcpLink()
{
	if (job_) { std::lock_guard<std::mutex> g(job_->m); job_->abandoned = true; if (job_->done && job_->fd >= 0) os::close(job_->fd); job_->fd = -1; }
	if (fd_ >= 0) os::close(fd_);
}

void TcpLink::dial(const std::string &host, const std::string &port)
{
	job_ = std::make_shared<ConnJob>();
	std::thread(connect_thread, job_, host, port).detach();
}

void TcpLink::via_relay(const std::string &relay_call, const std::string &cmd, TrustCfg *rtrust, const std::string &mycall)
{
	pre_.reset(new SecureChannel(true, SecureChannel::INTERNET, mycall, relay_call, rtrust, false, true));
	pre_cmd_ = cmd;
	relay_ = upper(relay_call);
}

void TcpLink::start_session()
{
	if (pre_) pre_->start();
	else ch_.start();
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
	i.transport = ch_.mode() == SecureChannel::INTERNET ? (lan_ ? "lan" : "internet") : "rf-ip";
	if (ch_.mode() == SecureChannel::INTERNET) i.net_class = lan_ ? "lan" : "internet";
	i.detail = ch_.mode() == SecureChannel::INTERNET ? (relay_.empty() ? (lan_ ? "TCP on a LAN, encrypted" : "TCP, encrypted") : "TCP through relay " + relay_ + ", encrypted end to end")
	                                                 : ch_.plain() ? "TCP over amateur RF, unsigned" : "TCP over amateur RF, verify";
	i.channel = where_;
	i.rf = ch_.mode() != SecureChannel::INTERNET;
	i.encrypted = ch_.mode() == SecureChannel::INTERNET && ch_.up();
	i.authenticated = st_ == State::CONNECTED;
	i.signed_records = ch_.sign;
	i.pq = ch_.pq;
	if (st_ == State::CONNECTED && !ch_.plain()) { i.peer_key = sc::fingerprint(ch_.peer_pub); i.sas = ch_.sas; }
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
		if (!ch_.out.empty()) { const ssize_t n = os::send(fd_, ch_.out.data(), ch_.out.size(), MSG_NOSIGNAL); (void)n; ch_.out.clear(); }
		os::close(fd_);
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
	if (fd_ >= 0) { linger lg{1, 0}; os::setsockopt(fd_, SOL_SOCKET, SO_LINGER, &lg, sizeof lg); }   // a reset, at once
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
		start_session();
	}
	if (fd_ < 0) return;
	// read what is there
	char buf[65536];
	for (int k = 0; k < 8; k++) {
		const ssize_t n = os::recv(fd_, buf, sizeof buf, 0);
		if (n > 0 && pre_) {
			// the relay's control channel: our command once it is up, then the splice, and what follows is our own session
			pre_->feed(buf, size_t(n));
			if (pre_->st() == SecureChannel::FAILED) { end("relay " + relay_ + ": " + pre_->why); return; }
			if (pre_->st() == SecureChannel::SPLICED) {
				const std::string rest = pre_->take_rest();
				pre_.reset();
				ch_.start();
				if (!rest.empty()) ch_.feed(rest.data(), rest.size());
			} else if (pre_->up() && !pre_sent_) { pre_->send(pre_cmd_); pre_sent_ = true; }
			continue;
		}
		if (n > 0) { ch_.feed(buf, size_t(n)); continue; }
		if (n == 0 && pre_) { end("relay " + relay_ + ": " + (pre_->why.empty() ? std::string("the relay closed the connection") : pre_->why)); return; }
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
		if (ch_.plain()) { if (log) log((caller_ ? "linked to " : "link from ") + ch_.peer_call + " over rf-ip (unsigned: nothing proves who it is)"); }
		else if (log) log((caller_ ? "linked to " : "link from ") + ch_.peer_call + " over " + (ch_.mode() == SecureChannel::INTERNET ? (lan_ ? "a LAN (encrypted" : "the internet (encrypted") : "rf-ip (verify") +
		             (ch_.pq ? ", post-quantum" : "") + (ch_.sign ? ", signed" : "") + "), key " + sc::fingerprint(ch_.peer_pub) + ", SAS " + ch_.sas);
	}
	// write what is waiting (the relay's control channel first: nothing of ours goes before the splice)
	if (pre_ && pre_->up() && !pre_sent_) { pre_->send(pre_cmd_); pre_sent_ = true; }
	for (std::string *o : {pre_ ? &pre_->out : nullptr, &ch_.out}) {
		if (!o) continue;
		while (!o->empty()) {
			const ssize_t n = os::send(fd_, o->data(), o->size(), MSG_NOSIGNAL);
			if (n > 0) { o->erase(0, size_t(n)); continue; }
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
			end(std::string("send failed: ") + std::strerror(errno));
			return;
		}
		if (!o->empty()) break;
	}
	if (pre_) {
		if (pre_->st() == SecureChannel::FAILED && pre_->out.empty()) { end("relay " + relay_ + ": " + pre_->why); return; }
		if (st_ == State::CALLING && now - t0_ > 50) end("the relay " + relay_ + " did not connect us in time");
		return;
	}
	if (ch_.st() == SecureChannel::FAILED && ch_.out.empty()) { end(ch_.why); return; }
	if (ch_.peer_closed && !want_close_) { want_close_ = true; close_at_ = now; ch_.close(); }   // answer the far end's 'C' with ours
	if (want_close_ && ch_.out.empty() && !shut_ && ch_.sent_close()) { os::shutdown(fd_, SHUT_WR); shut_ = true; }
	if (shut_ && ch_.peer_closed) { end(""); return; }
	if (want_close_ && now - close_at_ > 60) { end("the far end did not confirm the end"); return; }
	if (st_ == State::CALLING && now - t0_ > (ch_.pq ? 60 : 30) + (relay_.empty() ? 0 : 30)) end("the handshake did not complete");
}

// ---- the adapter -----------------------------------------------------------------------------------------------
TcpAdapter::~TcpAdapter()
{
	for (auto &l : listeners) if (l.fd >= 0) os::close(l.fd);
}

bool TcpAdapter::parse_listen(const std::string &spec0, Listener &l, std::string &err)
{
	// MODE[:[ADDR:]PORT][,class=lan|internet|auto]; MODE internet, lan (internet mode, every link it answers of class
	// lan) or rf-ip; no port: the designated one
	std::string spec = spec0, cls;
	const size_t comma = spec.find(',');
	if (comma != std::string::npos) {
		const std::string o = spec.substr(comma + 1);
		spec = spec.substr(0, comma);
		if (o.compare(0, 6, "class=") != 0) { err = "--tcp-listen " + spec0 + ": the only option is class=lan|internet|auto"; return false; }
		cls = o.substr(6);
		if (cls != "lan" && cls != "internet" && cls != "auto") { err = "--tcp-listen " + spec0 + ": class=lan, class=internet or class=auto"; return false; }
	}
	const size_t c = spec.find(':');
	const std::string m = spec.substr(0, c);
	l.cls = 'a';
	if (m == "internet") l.mode = SecureChannel::INTERNET;
	else if (m == "lan") { l.mode = SecureChannel::INTERNET; l.cls = 'l'; }
	else if (m == "rf-ip") l.mode = SecureChannel::RFIP;
	else { err = "--tcp-listen " + spec0 + ": give internet|lan|rf-ip[:[ADDR:]PORT][,class=lan|internet]"; return false; }
	if (!cls.empty()) {
		if (l.mode != SecureChannel::INTERNET) { err = "--tcp-listen " + spec0 + ": class= is for internet and lan listeners (rf-ip is amateur RF)"; return false; }
		l.cls = cls == "lan" ? 'l' : cls == "internet" ? 'i' : 'a';
	}
	l.host.clear();
	l.port = 0;
	if (c != std::string::npos) {
		const std::string rest = spec.substr(c + 1);
		if (rest.empty()) { err = "--tcp-listen " + spec0 + ": no port after the colon"; return false; }
		size_t k = rest.rfind(':');
		if (rest.back() == ']') k = std::string::npos;   // [V6] alone: the designated port there
		std::string port = k == std::string::npos ? rest : rest.substr(k + 1);
		if (k != std::string::npos) l.host = rest.substr(0, k);
		if (l.host.size() > 1 && l.host.front() == '[' && l.host.back() == ']') l.host = l.host.substr(1, l.host.size() - 2);
		if (port.empty() && !l.host.empty()) { err = "--tcp-listen " + spec0 + ": no port"; return false; }
		bool digits = !port.empty() && port.size() <= 5;
		for (char ch : port) digits = digits && ch >= '0' && ch <= '9';
		if (!digits) {   // MODE:ADDR without a port (an IPv4 address or a name): the designated port at that address
			if (k != std::string::npos) { err = "--tcp-listen " + spec0 + ": " + port + " is not a port"; return false; }
			l.host = rest;
		} else {
			l.port = std::atoi(port.c_str());
			if (l.port < 1 || l.port > 65535) { err = "--tcp-listen " + spec0 + ": " + port + " is not a port"; return false; }
		}
	}
	l.spec = spec0;
	return true;
}

std::string TcpAdapter::Listener::where() const
{
	const std::string h = host.empty() ? std::string("*") : host.find(':') != std::string::npos ? "[" + host + "]" : host;
	return std::string(mode == SecureChannel::RFIP ? "rf-ip " : cls == 'l' ? "lan " : cls == 'i' ? "internet " : "internet/lan ") + h + ":" + std::to_string(bound ? bound : port);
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
		const std::string &host = l.host;
		// the port given, or the designated one; that one taken (another Signum on this machine): the next free one
		const int first = l.port ? l.port : default_port, last = l.port ? l.port : default_port + kPortSpan;
		std::string why;
		for (int p = first; p <= last && l.fd < 0; p++) {
			const std::string port = std::to_string(p);
			addrinfo hints{}, *res = nullptr;
			hints.ai_socktype = SOCK_STREAM;
			hints.ai_flags = AI_PASSIVE;
			hints.ai_family = host.empty() ? AF_INET6 : AF_UNSPEC;
			if (os::getaddrinfo(host.empty() ? nullptr : host.c_str(), port.c_str(), &hints, &res) != 0 || !res) return "--tcp-listen " + l.spec + ": bad address";
			const int fd = os::socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
			const int one = 1, zero = 0;
			if (fd >= 0) {
				os::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
				if (res->ai_family == AF_INET6 && host.empty()) os::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);   // both v4 and v6
			}
			if (fd < 0 || os::bind(fd, res->ai_addr, res->ai_addrlen) != 0 || os::listen(fd, 8) != 0) {
				const int en = errno;
				why = std::strerror(en);
				if (fd >= 0) os::close(fd);
				os::freeaddrinfo(res);
				if (en == EADDRINUSE && p < last) continue;
				return "--tcp-listen " + l.spec + " (port " + port + "): " + why;
			}
			os::freeaddrinfo(res);
			os::fcntl(fd, F_SETFL, os::fcntl(fd, F_GETFL) | O_NONBLOCK);
			l.fd = fd;
			l.bound = p;
			if (p != first && log) log("--tcp-listen " + l.spec + ": port " + std::to_string(first) + " is taken (another Signum on this machine?): using " + port);
		}
		if (l.fd < 0) return "--tcp-listen " + l.spec + ": " + why;
		if (log)
			log("listening on " + l.where() + (l.mode == SecureChannel::INTERNET ? (l.cls == 'l' ? " (lan: encrypted; every link answered here is a LAN link)" : l.cls == 'i' ? " (internet: encrypted)" : " (encrypted; a caller from a private address is a LAN link, else the internet)")
		                                   : hfsync::signing::built() ? " (rf-ip: verify, data in clear)" : " (rf-ip: unsigned, data in clear)"));
	}
	return listeners.empty() ? "" : ensure_key();
}

bool learnt_addr_ok(const std::string &a)
{
	std::string host, port;
	if (!split_hostport(a, host, port)) return false;
	if (SIGNUM_KNOB("SIGNUM_TCP_LAN_ADDRS")) return true;
	in_addr v4{};
	in6_addr v6{};
	if (::inet_pton(AF_INET6, host.c_str(), &v6) == 1) {
		const uint8_t *b = v6.s6_addr;
		if (IN6_IS_ADDR_V4MAPPED(&v6)) std::memcpy(&v4, b + 12, 4);
		else return !(IN6_IS_ADDR_LOOPBACK(&v6) || IN6_IS_ADDR_UNSPECIFIED(&v6) || IN6_IS_ADDR_LINKLOCAL(&v6) || (b[0] & 0xFE) == 0xFC || IN6_IS_ADDR_MULTICAST(&v6));
	} else if (::inet_pton(AF_INET, host.c_str(), &v4) != 1) {
		std::string h = upper(host);
		return h != "LOCALHOST" && !(h.size() > 10 && h.compare(h.size() - 10, 10, ".LOCALHOST") == 0);
	}
	const uint32_t x = ntohl(v4.s_addr);
	const uint8_t o1 = uint8_t(x >> 24), o2 = uint8_t(x >> 16);
	return !(o1 == 0 || o1 == 10 || o1 == 127 || (o1 == 169 && o2 == 254) || (o1 == 172 && (o2 & 0xF0) == 16) || (o1 == 192 && o2 == 168) ||
	         (o1 == 100 && (o2 & 0xC0) == 64) || o1 >= 224);
}

bool split_hostport(const std::string &a, std::string &host, std::string &port)
{
	const size_t c = a.rfind(':');
	if (c == std::string::npos || c == 0 || c + 1 >= a.size()) return false;
	host = a.substr(0, c);
	port = a.substr(c + 1);
	if (host.size() > 1 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
	return !host.empty();
}

std::shared_ptr<Link> TcpAdapter::call(const std::string &peer, const std::string &kind, const std::string &addr, std::string &err)
{
	if (!serves(kind)) { err = "tcp does not carry " + kind; return nullptr; }
	err = ensure_key();
	if (!err.empty()) return nullptr;
	std::string host, port, relay, where = addr;
	if (addr.compare(0, 6, "relay:") == 0) {
		// through a relay: relay:CALL@HOST:PORT (an internet link only: an amateur IP mesh needs no relay)
		const size_t at = addr.find('@');
		if (kind != "internet") { err = "a relay carries internet links only (not " + kind + ")"; return nullptr; }
		if (at == std::string::npos || at <= 6) { err = "address " + addr + ": give relay:CALL@HOST:PORT"; return nullptr; }
		relay = upper(addr.substr(6, at - 6));
		if (!sc::valid_call(relay)) { err = "address " + addr + ": not a call sign before the @"; return nullptr; }
		where = addr.substr(at + 1);
	}
	if (!split_hostport(where, host, port)) { err = "address " + addr + ": give HOST:PORT"; return nullptr; }
	auto l = std::make_shared<TcpLink>(true, kind == "rf-ip" ? SecureChannel::RFIP : SecureChannel::INTERNET, mycall ? mycall() : "", peer,
	                                   relay.empty() ? addr : relay + "@" + where, &trust, sign);
	l->set_lan(kind == "lan" && relay.empty());   // (the Hub's kind is the class: the address book's marking or the address, reach.hpp)
	l->log = log;
	if (!relay.empty()) { l->via_relay(relay, "CALL " + upper(peer) + "\n", &relay_trust, mycall ? mycall() : ""); relayed_out_++; }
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
			const int fd = os::accept4(L.fd, reinterpret_cast<sockaddr *>(&sa), &sl, SOCK_CLOEXEC);
			if (fd < 0) break;
			char host[INET6_ADDRSTRLEN + 8] = "?", serv[16] = "";
			::getnameinfo(reinterpret_cast<sockaddr *>(&sa), sl, host, sizeof host, serv, sizeof serv, NI_NUMERICHOST | NI_NUMERICSERV);
			const std::string from = std::string(host) + ":" + serv;
			if (!listen_ || answering_.size() >= 8) {
				refused_++;
				last_refusal_ = from + ": " + (listen_ ? "too many connections being answered" : "not listening");
				os::close(fd);
				continue;
			}
			auto l = std::make_shared<TcpLink>(false, L.mode, mycall ? mycall() : "", "", from, &trust, sign);
			// its class: the listener's marking, else the caller's address (reach.hpp)
			if (L.mode == SecureChannel::INTERNET) l->set_lan(L.cls == 'l' || (L.cls == 'a' && host_is_lan(host)));
			l->log = log;
			l->adopt(fd);
			live_.push_back(l);
			answering_.push_back(l);
		}
	}
	relay_pump(now);
	if (relay_srv) relay_srv->pump(now);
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
	for (size_t i = 0; i < listeners.size(); i++) {
		const Listener &L = listeners[i];
		ls += (i ? "," : "") + std::string("{\"spec\":") + jsonm::quote(L.spec) + ",\"open\":" + (L.fd >= 0 ? "true" : "false") + ",\"port\":" + std::to_string(L.bound) +
		      ",\"address\":" + jsonm::quote(L.host) + ",\"mode\":" + jsonm::quote(L.mode == SecureChannel::RFIP ? "rf-ip" : "internet") +
		      ",\"class\":" + jsonm::quote(L.mode == SecureChannel::RFIP ? "rf" : L.cls == 'l' ? "lan" : L.cls == 'i' ? "internet" : "auto") + "}";
	}
	ls += "]";
	const bool key = trust.ks && trust.ks->has_key();
	return "{\"name\":\"tcp\",\"serves\":[\"internet\",\"lan\",\"rf-ip\"],\"default_port\":" + std::to_string(default_port) + ",\"listeners\":" + ls + ",\"listening\":" + (listen_ ? "true" : "false") +
	       ",\"trust\":" + (trust.need_verified ? "\"verified\"" : "\"stored\"") + ",\"sign\":" + (sign ? "true" : "false") +
	       ",\"key\":" + jsonm::quote(key ? sc::fingerprint(trust.ks->me().pub) : std::string()) +
	       ",\"pq\":" +
#ifdef SIGNUM_PQC
	       "true"
#else
	       "false"
#endif
	       + ",\"links\":" + std::to_string(live_.size()) + ",\"accepted\":" + std::to_string(accepted_) + ",\"refused\":" + std::to_string(refused_) +
	       ",\"last_refusal\":" + jsonm::quote(last_refusal_) + ",\"relay\":" + relay_json() + "}";
}

// ---- the relay client (relay.hpp) ------------------------------------------------------------------------------
// One control link to one relay, while this station wants to be reachable through one: it registers ("REG"), the
// relay answers "OK", and then tells it of each caller ("IN ID CALLER"); the station dials the relay again for each
// ("ACC ID") and answers the caller's own handshake on that socket, exactly as if the caller had reached its port.
bool TcpAdapter::pick_relay(std::string &call, std::string &addr, std::string &why) const
{
	const double now = mono_now();
	const std::string me = base_call(mycall ? mycall() : "");
	if (relay_use.find('@') != std::string::npos) {
		call = upper(relay_use.substr(0, relay_use.find('@')));
		addr = relay_use.substr(relay_use.find('@') + 1);
		return true;
	}
	if (!reach) { why = "no map"; return false; }
	if (relay_use != "auto") {
		NodeReach r;
		call = upper(relay_use);
		if (!reach->peer(call, r) || r.ro.empty()) { why = "the map has no relay address for " + call; return false; }
		if (!learnt_addr_ok(r.ro)) { why = call + "'s relay address " + r.ro + " is a private one"; return false; }
		addr = r.ro;
		return true;
	}
	// auto: every relay on the map but those that just failed; one whose key is stored here first, then by call
	std::vector<std::pair<int, std::string>> c;
	std::map<std::string, std::string> at;
	for (const auto &kv : reach->peers()) {
		if (kv.second.ro.empty() || base_call(kv.first) == me || !learnt_addr_ok(kv.second.ro)) continue;
		auto b = relay_bad_.find(kv.first);
		if (b != relay_bad_.end() && b->second > now) continue;
		c.push_back({relay_trust.ks && relay_trust.ks->peer(kv.first) ? 0 : 1, kv.first});
		at[kv.first] = kv.second.ro;
	}
	if (c.empty()) { why = relay_bad_.empty() ? "no relay on the map" : "no relay on the map that has not just failed"; return false; }
	std::sort(c.begin(), c.end());
	call = c.front().second;
	addr = at[call];
	return true;
}

void TcpAdapter::relay_lost(const std::string &why, double now)
{
	const bool was = reg_ok_;
	if (!reg_call_.empty()) relay_bad_[reg_call_] = now + (was ? 60 : 600);   // another relay first, if there is one
	reg_why_ = why;
	if (log) log(was ? "relay " + reg_call_ + ": lost (" + why + "); registering again" : "relay " + reg_call_ + ": could not register: " + why);
	if (event) event("relay", "{\"event\":" + jsonm::quote(was ? "lost" : "refused") + ",\"relay\":" + jsonm::quote(reg_call_) + ",\"why\":" + jsonm::quote(why) + "}");
	reg_.reset();
	reg_ok_ = false;
	reg_rx_.clear();
	reg_next_ = now + reg_backoff_;
	reg_backoff_ = std::min(300.0, reg_backoff_ * 2);
	if (was && on_relay_change) on_relay_change("");
}

void TcpAdapter::relay_pump(double now)
{
	const bool want = relay_use != "off" && trust.ks && trust.ks->has_key() &&
	                  (relay_use != "auto" || (internet_listener() && !(have_public && have_public())));
	if (!want) {
		if (reg_) {
			reg_->disconnect();
			const bool was = reg_ok_;
			reg_.reset();
			reg_ok_ = false;
			if (was && on_relay_change) on_relay_change("");
		}
		return;
	}
	if (!reg_) {
		if (now < reg_next_) return;
		std::string call, addr, why, host, port;
		if (!pick_relay(call, addr, why) || !split_hostport(addr, host, port)) {
			if (why.empty()) why = "bad relay address " + addr;
			if (why != reg_why_ && log) log("relay: none to register with: " + why);
			reg_why_ = why;
			reg_next_ = now + 30;
			return;
		}
		reg_call_ = call;
		reg_addr_ = addr;
		reg_ok_ = false;
		reg_rx_.clear();
		reg_ = std::make_shared<TcpLink>(true, SecureChannel::INTERNET, mycall ? mycall() : "", call, call + "@" + addr, &relay_trust, false, true);
		reg_->dial(host, port);
	}
	reg_->pump(now);
	if (reg_->ready() && reg_rx_.empty() && !reg_ok_ && reg_->tx_bytes() == 0) reg_->send("REG\n");
	reg_rx_ += reg_->take_rx();
	for (size_t nl; (nl = reg_rx_.find('\n')) != std::string::npos;) {
		const std::string line = reg_rx_.substr(0, nl);
		reg_rx_.erase(0, nl + 1);
		if (line == "OK") {
			reg_ok_ = true;
			reg_since_ = now;
			reg_backoff_ = 5;
			reg_why_.clear();
			if (log) log("registered with relay " + reg_call_ + " (" + reg_addr_ + "): reachable through it, end to end encrypted");
			if (event) event("relay", "{\"event\":\"registered\",\"relay\":" + jsonm::quote(reg_call_) + ",\"address\":" + jsonm::quote(reg_addr_) + "}");
			if (on_relay_change) on_relay_change(reg_call_);
		} else if (line.compare(0, 3, "IN ") == 0) {
			const size_t sp = line.find(' ', 3);
			const std::string id = line.substr(3, sp == std::string::npos ? std::string::npos : sp - 3), who = sp == std::string::npos ? "" : upper(line.substr(sp + 1));
			std::string host, port;
			if (!listen_ || answering_.size() >= 8 || !split_hostport(reg_addr_, host, port)) { reg_->send("BUSY " + id + "\n"); continue; }
			auto l = std::make_shared<TcpLink>(false, SecureChannel::INTERNET, mycall ? mycall() : "", "", (who.empty() ? std::string("?") : who) + " through relay " + reg_call_, &trust, sign);
			l->log = log;
			l->via_relay(reg_call_, "ACC " + id + "\n", &relay_trust, mycall ? mycall() : "");
			l->dial(host, port);
			live_.push_back(l);
			answering_.push_back(l);
			relayed_in_++;
		}
	}
	if (reg_->finished()) relay_lost(reg_->why().empty() ? "the relay ended the link" : reg_->why(), now);
}

std::string TcpAdapter::relay_json() const
{
	std::string j = "{\"use\":" + jsonm::quote(relay_use) + ",\"registered\":" + jsonm::quote(registered()) + ",\"relay\":" + jsonm::quote(reg_call_) +
	                ",\"address\":" + jsonm::quote(reg_addr_) + ",\"state\":" + jsonm::quote(reg_ok_ ? "registered" : reg_ ? "connecting" : reg_why_.empty() ? "idle" : "waiting") +
	                ",\"since\":" + num(reg_ok_ ? mono_now() - reg_since_ : 0, 0) + ",\"why\":" + jsonm::quote(reg_why_) +
	                ",\"calls_in\":" + std::to_string(relayed_in_) + ",\"calls_out\":" + std::to_string(relayed_out_);
	if (relay_srv) j += ",\"offer\":" + relay_srv->status_json();
	return j + "}";
}

}  // namespace signum::transport
