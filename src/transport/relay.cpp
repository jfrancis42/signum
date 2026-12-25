// relay.cpp: the relay (relay.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "relay.hpp"

#include <fcntl.h>
#include "os_compat.hpp"
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <ctime>
#include <random>

namespace signum::transport {

static constexpr size_t kPipeBuf = 256 * 1024;   // a side's unsent bytes before the other side is no longer read
static constexpr int kMaxHandshakes = 16;
static constexpr int kMaxWaiting = 4;              // calls one station has waiting for an answer at once

RelayServer::~RelayServer()
{
	for (auto &c : conns_) if (c->fd >= 0) os::close(c->fd);
	if (fd_ >= 0) os::close(fd_);
}

bool RelayServer::parse(const std::string &spec, Opts &o, std::string &err)
{
	o = Opts();
	o.spec = spec;
	std::vector<std::string> parts;
	for (size_t i = 0; i <= spec.size();) {
		const size_t c = spec.find(',', i);
		parts.push_back(spec.substr(i, c == std::string::npos ? std::string::npos : c - i));
		if (c == std::string::npos) break;
		i = c + 1;
	}
	const std::string &first = parts[0];
	const size_t c = first.rfind(':');
	if (c == std::string::npos) o.port = first;
	else { o.host = first.substr(0, c); o.port = first.substr(c + 1); }
	if (o.host.size() > 1 && o.host.front() == '[' && o.host.back() == ']') o.host = o.host.substr(1, o.host.size() - 2);
	const int pn = std::atoi(o.port.c_str());
	if (o.port.empty() || o.port.find_first_not_of("0123456789") != std::string::npos || pn < 1 || pn > 65535) { err = "--relay-offer " + spec + ": give [ADDR:]PORT"; return false; }
	for (size_t i = 1; i < parts.size(); i++) {
		const std::string &p = parts[i];
		const size_t e = p.find('=');
		const std::string k = p.substr(0, e), v = e == std::string::npos ? "" : p.substr(e + 1);
		if (k == "public" && reach_addr_ok(v)) o.advert = v;
		else if (k == "clients" && std::atoi(v.c_str()) > 0) o.clients = std::atoi(v.c_str());
		else if (k == "pairs" && std::atoi(v.c_str()) > 0) o.pairs = std::atoi(v.c_str());
		else if (k == "quota" && std::atof(v.c_str()) > 0) o.quota_mb = std::atof(v.c_str());
		else { err = "--relay-offer " + spec + ": " + p + "? (public=HOST:PORT, clients=N, pairs=N, quota=MB)"; return false; }
	}
	if (o.advert.empty() && !o.host.empty() && o.host != "0.0.0.0" && o.host != "::")
		o.advert = (o.host.find(':') != std::string::npos ? "[" + o.host + "]" : o.host) + ":" + o.port;
	return true;
}

std::string RelayServer::open()
{
	addrinfo hints{}, *res = nullptr;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_PASSIVE;
	hints.ai_family = o.host.empty() ? AF_INET6 : AF_UNSPEC;
	if (os::getaddrinfo(o.host.empty() ? nullptr : o.host.c_str(), o.port.c_str(), &hints, &res) != 0 || !res) return "--relay-offer " + o.spec + ": bad address";
	const int fd = os::socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
	const int one = 1, zero = 0;
	if (fd >= 0) {
		os::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		if (res->ai_family == AF_INET6 && o.host.empty()) os::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);
	}
	if (fd < 0 || os::bind(fd, res->ai_addr, res->ai_addrlen) != 0 || os::listen(fd, 16) != 0) {
		const std::string e = std::strerror(errno);
		if (fd >= 0) os::close(fd);
		os::freeaddrinfo(res);
		return "--relay-offer " + o.spec + ": " + e;
	}
	os::freeaddrinfo(res);
	os::fcntl(fd, F_SETFL, os::fcntl(fd, F_GETFL) | O_NONBLOCK);
	fd_ = fd;
	say("offered on " + o.spec + (o.advert.empty() ? " (no public address given: the node record cannot name it)" : ", advertised as " + o.advert));
	return "";
}

int RelayServer::pairs() const
{
	int n = 0;
	for (auto &c : conns_) if (c->st == Conn::PIPE) n++;
	return n / 2;
}

static int64_t utc_day() { return int64_t(std::time(nullptr) / 86400); }

bool RelayServer::over_quota(const std::string &call) const
{
	auto it = used_.find(base_call(call));
	return it != used_.end() && it->second.first == utc_day() && double(it->second.second) >= o.quota_mb * 1e6;
}

void RelayServer::count(const std::string &call, int64_t n)
{
	auto &u = used_[base_call(call)];
	const int64_t d = utc_day();
	if (u.first != d) u = {d, 0};
	u.second += n;
}

void RelayServer::accept_new(double now)
{
	for (int k = 0; k < 8; k++) {
		sockaddr_storage sa{};
		socklen_t sl = sizeof sa;
		const int fd = os::accept4(fd_, reinterpret_cast<sockaddr *>(&sa), &sl, SOCK_CLOEXEC);
		if (fd < 0) return;
		char host[INET6_ADDRSTRLEN + 8] = "?", serv[16] = "";
		::getnameinfo(reinterpret_cast<sockaddr *>(&sa), sl, host, sizeof host, serv, sizeof serv, NI_NUMERICHOST | NI_NUMERICSERV);
		int hs = 0;
		for (auto &c : conns_) if (c->st == Conn::HS) hs++;
		if (hs >= kMaxHandshakes || int(conns_.size()) >= o.clients + 2 * o.pairs + 2 * kMaxHandshakes) {
			refused_++;
			last_refusal_ = std::string(host) + (hs >= kMaxHandshakes ? ": too many handshakes at once" : ": too many connections");
			os::close(fd);
			continue;
		}
		auto c = std::make_shared<Conn>();
		c->fd = fd;
		c->from = std::string(host) + ":" + serv;
		c->t0 = now;
		tune_socket(fd);
		c->ch.reset(new SecureChannel(false, SecureChannel::INTERNET, mycall ? mycall() : "", "", trust, false, true));
		c->ch->start();
		conns_.push_back(c);
	}
}

void RelayServer::refuse(const std::shared_ptr<Conn> &c, const std::string &why)
{
	refused_++;
	last_refusal_ = (c->call.empty() ? c->from : c->call) + ": " + why;
	say("refused " + (c->call.empty() ? c->from : c->call + " (" + c->from + ")") + ": " + why);
	if (event) event("relay_refused", "{\"call\":" + jsonm::quote(c->call) + ",\"from\":" + jsonm::quote(c->from) + ",\"why\":" + jsonm::quote(why) + "}");
	if (c->ch) {
		c->ch->refuse(why);
		if (!c->ch->out.empty()) { const ssize_t n = os::send(c->fd, c->ch->out.data(), c->ch->out.size(), MSG_NOSIGNAL); (void)n; }
	}
	kill(c, "");
}

void RelayServer::kill(const std::shared_ptr<Conn> &c, const std::string &why)
{
	if (c->st == Conn::DEAD) return;
	if (c->st == Conn::REG) {
		auto it = reg_.find(base_call(c->call));
		if (it != reg_.end() && it->second.lock() == c) {
			reg_.erase(it);
			say(c->call + " is no longer registered" + (why.empty() ? "" : ": " + why));
			if (event) event("relay_client", "{\"event\":\"gone\",\"call\":" + jsonm::quote(c->call) + "}");
		}
	}
	if (c->st == Conn::WAIT) pend_.erase(c->id);
	c->st = Conn::DEAD;
	if (c->fd >= 0) { os::close(c->fd); c->fd = -1; }
	if (auto o = c->other.lock()) {
		c->other.reset();
		if (o->st == Conn::PIPE) {
			say("pair " + c->call + " - " + o->call + " ended: " + std::to_string(c->bytes) + " + " + std::to_string(o->bytes) + " bytes" + (why.empty() ? "" : " (" + why + ")"));
			if (event) event("relay_pair", "{\"event\":\"ended\",\"calls\":[" + jsonm::quote(c->call) + "," + jsonm::quote(o->call) + "],\"bytes\":" + std::to_string(c->bytes + o->bytes) + "}");
			// what this side already sent still goes to the other, then its end
			o->rd_eof = true;
			if (o->out.empty()) kill(o, "");
		}
	}
}

void RelayServer::splice(const std::shared_ptr<Conn> &a, const std::shared_ptr<Conn> &b)
{
	// each side's 'S' goes out first, then whatever the other side has already sent (nothing, by the protocol)
	for (auto *p : {&a, &b}) {
		const std::shared_ptr<Conn> &c = *p;
		c->ch->splice();
		c->out += c->ch->out;
		c->ch->out.clear();
	}
	a->out += b->ch->take_rest();
	b->out += a->ch->take_rest();
	a->ch.reset();
	b->ch.reset();
	a->st = b->st = Conn::PIPE;
	a->other = b;
	b->other = a;
	spliced_++;
	say(a->call + " -> " + b->call + ": connected (end to end encrypted between them)");
	if (event) event("relay_pair", "{\"event\":\"connected\",\"calls\":[" + jsonm::quote(a->call) + "," + jsonm::quote(b->call) + "]}");
}

void RelayServer::command(const std::shared_ptr<Conn> &c, const std::string &line, double now)
{
	const size_t sp = line.find(' ');
	const std::string verb = line.substr(0, sp), arg = sp == std::string::npos ? "" : line.substr(sp + 1);
	if (verb == "REG" && c->st == Conn::CMD) {
		const std::string b = base_call(c->call);
		auto old = reg_.find(b);
		std::shared_ptr<Conn> prev = old != reg_.end() ? old->second.lock() : nullptr;
		if (!prev && int(reg_.size()) >= o.clients) { refuse(c, "this relay has as many clients as it takes (" + std::to_string(o.clients) + ")"); return; }
		if (prev) { reg_.erase(old); kill(prev, "registered again"); }
		reg_[b] = c;
		c->st = Conn::REG;
		c->ch->send("OK\n");
		say(c->call + " registered (" + c->from + ", key " + sc::fingerprint(c->ch->peer_pub) + ")");
		if (event) event("relay_client", "{\"event\":\"registered\",\"call\":" + jsonm::quote(c->call) + ",\"from\":" + jsonm::quote(c->from) + "}");
		return;
	}
	if (verb == "CALL" && c->st == Conn::CMD) {
		const std::string target = upper(arg);
		auto it = reg_.find(base_call(target));
		std::shared_ptr<Conn> t = it != reg_.end() ? it->second.lock() : nullptr;
		if (!t || t->st != Conn::REG) { refuse(c, target + " is not registered with this relay"); return; }
		if (t->call != target && target != base_call(target)) { refuse(c, target + " is not registered with this relay (" + t->call + " is)"); return; }
		if (base_call(t->call) == base_call(c->call)) { refuse(c, "a station cannot call itself through a relay"); return; }
		int waiting = 0;
		for (auto &w : conns_) if (w->st == Conn::WAIT && base_call(w->call) == base_call(c->call)) waiting++;
		if (waiting >= kMaxWaiting) { refuse(c, "too many calls waiting from " + c->call); return; }
		if (pairs() >= o.pairs) { refuse(c, "this relay is busy (" + std::to_string(o.pairs) + " pairs)"); return; }
		if (over_quota(c->call) || over_quota(t->call)) { refuse(c, "today's relay quota (" + num(o.quota_mb, 0) + " MB a call) is used up"); return; }
		std::random_device rd;
		char id[17];
		std::snprintf(id, sizeof id, "%08x%08x", rd(), rd());
		c->id = id;
		c->st = Conn::WAIT;
		pend_[id] = Pending{c, t->call, now};
		t->ch->send("IN " + std::string(id) + " " + c->call + "\n");
		return;
	}
	if (verb == "ACC" && c->st == Conn::CMD) {
		auto it = pend_.find(arg);
		std::shared_ptr<Conn> caller = it != pend_.end() ? it->second.caller.lock() : nullptr;
		if (!caller || caller->st != Conn::WAIT) { refuse(c, "no such call waiting (it gave up)"); return; }
		if (base_call(it->second.target) != base_call(c->call)) { refuse(c, "that call is not for " + c->call); return; }
		pend_.erase(it);
		splice(caller, c);
		return;
	}
	if (verb == "BUSY" && c->st == Conn::REG) {
		auto it = pend_.find(arg);
		std::shared_ptr<Conn> caller = it != pend_.end() ? it->second.caller.lock() : nullptr;
		if (it == pend_.end() || base_call(it->second.target) != base_call(c->call)) return;
		pend_.erase(it);
		if (caller) refuse(caller, c->call + " is not taking calls now");
		return;
	}
	if (verb == "K" || verb.empty()) return;   // a keepalive
	refuse(c, "unknown relay request \"" + verb.substr(0, 16) + "\"");
}

void RelayServer::io(const std::shared_ptr<Conn> &c, double now)
{
	if (c->st == Conn::DEAD) return;
	char buf[65536];
	if (c->st == Conn::PIPE) {
		auto o = c->other.lock();
		// read only while the other side keeps up
		for (int k = 0; k < 8 && !c->rd_eof && o && o->out.size() < kPipeBuf; k++) {
			const ssize_t n = os::recv(c->fd, buf, sizeof buf, 0);
			if (n > 0) {
				o->out.append(buf, size_t(n));
				c->bytes += n;
				total_bytes_ += n;
				count(c->call, n);
				count(o->call, n);
				continue;
			}
			if (n == 0) { c->rd_eof = true; break; }
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
			kill(c, std::string("receive failed: ") + std::strerror(errno));
			return;
		}
		while (!c->out.empty()) {
			const ssize_t n = os::send(c->fd, c->out.data(), c->out.size(), MSG_NOSIGNAL);
			if (n > 0) { c->out.erase(0, size_t(n)); continue; }
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
			kill(c, std::string("send failed: ") + std::strerror(errno));
			return;
		}
		// one side finished sending: pass its end on once its bytes are out
		if (o && c->rd_eof && o->out.empty() && !o->wr_shut && o->fd >= 0) { os::shutdown(o->fd, SHUT_WR); o->wr_shut = true; }
		if (!o && c->out.empty()) { kill(c, ""); return; }
		if (o && c->rd_eof && o->rd_eof && c->out.empty() && o->out.empty()) { kill(c, ""); return; }
		if (over_quota(c->call) || (o && over_quota(o->call))) kill(c, "the day's quota is used up");
		return;
	}
	for (int k = 0; k < 4; k++) {
		const ssize_t n = os::recv(c->fd, buf, sizeof buf, 0);
		if (n > 0) { c->ch->feed(buf, size_t(n)); if (c->line.size() + c->ch->app.size() > 4096) { refuse(c, "a control line too long"); return; } continue; }
		if (n == 0) { kill(c, c->ch->st() == SecureChannel::FAILED ? c->ch->why : "closed"); return; }
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		kill(c, std::string("receive failed: ") + std::strerror(errno));
		return;
	}
	if (c->st == Conn::HS && c->ch->up()) {
		c->call = c->ch->peer_call;
		c->st = Conn::CMD;
		c->t0 = now;
	}
	if (c->ch->st() == SecureChannel::FAILED) {
		if (c->st == Conn::HS) {
			refused_++;
			last_refusal_ = c->from + ": " + c->ch->why;
			say("refused a connection from " + c->from + ": " + c->ch->why);
			if (event) event("relay_refused", "{\"call\":" + jsonm::quote(c->ch->peer_call) + ",\"from\":" + jsonm::quote(c->from) + ",\"why\":" + jsonm::quote(c->ch->why) + "}");
		}
		if (!c->ch->out.empty()) { const ssize_t n = os::send(c->fd, c->ch->out.data(), c->ch->out.size(), MSG_NOSIGNAL); (void)n; }
		kill(c, c->ch->why);
		return;
	}
	c->line += c->ch->app;
	c->ch->app.clear();
	for (size_t nl; c->st != Conn::DEAD && c->st != Conn::PIPE && (nl = c->line.find('\n')) != std::string::npos;) {
		const std::string l = c->line.substr(0, nl);
		c->line.erase(0, nl + 1);
		command(c, l, now);
	}
	if (c->st == Conn::DEAD || c->st == Conn::PIPE) return;   // (PIPE: written by the next pass)
	while (!c->ch->out.empty()) {
		const ssize_t n = os::send(c->fd, c->ch->out.data(), c->ch->out.size(), MSG_NOSIGNAL);
		if (n > 0) { c->ch->out.erase(0, size_t(n)); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
		kill(c, std::string("send failed: ") + std::strerror(errno));
		return;
	}
	if ((c->st == Conn::HS || c->st == Conn::CMD) && now - c->t0 > 30) refuse(c, c->st == Conn::HS ? "the handshake did not complete" : "no request");
}

void RelayServer::pump(double now)
{
	if (fd_ < 0) return;
	accept_new(now);
	for (size_t i = 0; i < conns_.size(); i++) { auto c = conns_[i]; io(c, now); }
	for (auto it = pend_.begin(); it != pend_.end();) {
		auto c = it->second.caller.lock();
		if (!c) { it = pend_.erase(it); continue; }
		if (now - it->second.t > 25) {
			const std::string t = it->second.target;
			it = pend_.erase(it);
			c->st = Conn::CMD;   // (refuse() below must not look for it in pend_)
			refuse(c, t + " did not answer through the relay");
			continue;
		}
		++it;
	}
	for (size_t i = 0; i < conns_.size();) {
		if (conns_[i]->st == Conn::DEAD) { conns_.erase(conns_.begin() + long(i)); continue; }
		i++;
	}
}

std::string RelayServer::status_json() const
{
	std::string cl = "[";
	bool f = true;
	for (auto &kv : reg_) if (auto c = kv.second.lock()) { cl += (f ? "" : ",") + jsonm::quote(c->call); f = false; }
	cl += "]";
	return "{\"spec\":" + jsonm::quote(o.spec) + ",\"advert\":" + jsonm::quote(o.advert) + ",\"open\":" + (fd_ >= 0 ? "true" : "false") + ",\"clients\":" + cl +
	       ",\"pairs\":" + std::to_string(pairs()) + ",\"waiting\":" + std::to_string(pend_.size()) + ",\"connected\":" + std::to_string(spliced_) +
	       ",\"bytes\":" + std::to_string(total_bytes_) + ",\"refused\":" + std::to_string(refused_) + ",\"last_refusal\":" + jsonm::quote(last_refusal_) +
	       ",\"max_clients\":" + std::to_string(o.clients) + ",\"max_pairs\":" + std::to_string(o.pairs) + ",\"quota_mb\":" + num(o.quota_mb, 0) + "}";
}

}  // namespace signum::transport
