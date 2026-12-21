// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// mqtt.hpp: --mqtt HOST[:PORT] — publish the station's state to an MQTT broker, for home-automation
// estates (Home Assistant, Node-RED, mosquitto_sub). PUBLISH-ONLY: Signum never subscribes, and anything the
// broker sends back is read and thrown away, so nothing received over MQTT can change a setting or key the
// transmitter. Off unless --mqtt is given. Plain TCP (MQTT 3.1.1, QoS 0); no TLS (docs/md/connections.md).
//
// Topics, under PREFIX (default signum/<call>, lowercased, SSID kept; --mqtt-topic):
//   PREFIX/status   retained  JSON {"state":"online"|"offline","id","call","host","instance","pid","since"}
//                             (the Last Will is the same with "offline")
//   PREFIX/state    retained  JSON: link state, peer, level, SNR, PTT, frequency (kHz), channel busy, CPU health;
//                             on a change (at most once a second) and at least every 30 s
//   PREFIX/event    -         JSON, one per link event: the very events --on-event runs a command for
//   PREFIX/stats    retained  JSON: throughput counters and CPU events, every 30 s
//
// Several stations may share one broker: PREFIX defaults to signum/<id> (--mqtt-id, default the call sign), every
// payload names its id, call, host and a per-run `instance`, and the client ID is unique per run, so two
// instances never knock each other off. The one thing ever READ from the broker is our own PREFIX/status, for
// two seconds after connecting (a read-only subscription): another live instance there means a misconfigured
// duplicate, which is reported (a warning and an `mqtt-collision` event) and changes nothing else.
//
// Two parts. mqtt::Client is the connection: a thread of its own owns the socket, so the modem's threads only
// ever enqueue (a short lock; a full queue drops the OLDEST message and counts it) and never wait on the
// network; it reconnects with a backoff. mqtt::Telemetry is the glue the main loop pumps, which builds the
// messages from what the GUI and the metrics endpoint already use (Core::link_json(), Core::link_state(),
// the CPU-health object). The packet encoders are free functions so that a test can check them byte for byte.
#pragma once
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "cpu_health.hpp"
#include "metrics.hpp"
#include "tnc_core.hpp"
#include "util/json_mini.hpp"

namespace signum {
namespace mqtt {

// ---- MQTT 3.1.1 packets (only the five a publish-only client needs) ------------------------------------------

inline void put_u16(std::string &o, size_t v) { o += char((v >> 8) & 0xFF); o += char(v & 0xFF); }
inline void put_str(std::string &o, const std::string &s) { put_u16(o, s.size()); o += s; }
// the "remaining length": 7 bits per byte, low group first, the top bit says another byte follows (1 to 4 bytes)
inline void put_varint(std::string &o, size_t v)
{
	do {
		unsigned char b = v & 0x7F;
		v >>= 7;
		if (v) b |= 0x80;
		o += char(b);
	} while (v);
}
// Decode one: the value and the bytes it took; false when incomplete (or malformed: more than 4 bytes).
inline bool get_varint(const std::string &in, size_t at, size_t &v, size_t &len)
{
	v = 0;
	for (size_t i = 0, mul = 1; i < 4; i++, mul *= 128) {
		if (at + i >= in.size()) return false;
		const unsigned char b = (unsigned char)in[at + i];
		v += size_t(b & 0x7F) * mul;
		if (!(b & 0x80)) { len = i + 1; return true; }
	}
	return false;
}

struct ConnectOpts {
	std::string client_id;
	int keepalive_s = 30;
	std::string user, pass;                // pass is sent only with a user (3.1.1 forbids a password alone)
	std::string will_topic, will_payload;  // empty will_topic: no will
	bool will_retain = true;
};

inline std::string connect_packet(const ConnectOpts &c)
{
	std::string body;
	put_str(body, "MQTT");
	body += char(4);                                              // protocol level 4 = 3.1.1
	unsigned flags = 0x02;                                        // clean session
	if (!c.will_topic.empty()) { flags |= 0x04; if (c.will_retain) flags |= 0x20; }   // will (QoS 0), will retain
	if (!c.user.empty()) { flags |= 0x80; if (!c.pass.empty()) flags |= 0x40; }
	body += char(flags);
	put_u16(body, size_t(c.keepalive_s));
	put_str(body, c.client_id);
	if (!c.will_topic.empty()) { put_str(body, c.will_topic); put_str(body, c.will_payload); }
	if (!c.user.empty()) { put_str(body, c.user); if (!c.pass.empty()) put_str(body, c.pass); }
	std::string p(1, char(0x10));
	put_varint(p, body.size());
	return p + body;
}
inline std::string publish_packet(const std::string &topic, const std::string &payload, bool retain)
{
	std::string p(1, char(0x30 | (retain ? 1 : 0)));              // PUBLISH, QoS 0, no DUP
	put_varint(p, 2 + topic.size() + payload.size());             // QoS 0: no packet identifier
	put_str(p, topic);
	return p + payload;
}
// SUBSCRIBE / UNSUBSCRIBE for one topic filter (QoS 0): packet types 8 and 10 carry the reserved flags 0b0010
inline std::string subscribe_packet(unsigned pid, const std::string &topic)
{
	std::string p(1, char(0x82));
	put_varint(p, 2 + 2 + topic.size() + 1);
	put_u16(p, pid);
	put_str(p, topic);
	return p + char(0);
}
inline std::string unsubscribe_packet(unsigned pid, const std::string &topic)
{
	std::string p(1, char(0xA2));
	put_varint(p, 2 + 2 + topic.size());
	put_u16(p, pid);
	put_str(p, topic);
	return p;
}
inline std::string pingreq_packet() { return std::string("\xC0\x00", 2); }
inline std::string disconnect_packet() { return std::string("\xE0\x00", 2); }

// "HOST", "HOST:PORT", "[::1]:PORT"; the port defaults to 1883
inline bool parse_hostport(const std::string &spec, std::string &host, int &port)
{
	port = 1883;
	host = spec;
	if (spec.empty()) return false;
	if (spec[0] == '[') {
		const size_t e = spec.find(']');
		if (e == std::string::npos) return false;
		host = spec.substr(1, e - 1);
		if (e + 1 < spec.size()) { if (spec[e + 1] != ':') return false; port = std::atoi(spec.c_str() + e + 2); }
	} else if (spec.find(':') != std::string::npos && spec.find(':') == spec.rfind(':')) {
		host = spec.substr(0, spec.find(':'));
		port = std::atoi(spec.c_str() + spec.find(':') + 1);
	}
	return !host.empty() && port > 0 && port < 65536;
}
// Valid instance names: letters, digits, - _ . only (no / + # or spaces: it becomes a topic level and part of a client ID)
inline bool valid_id(const std::string &s)
{
	if (s.empty() || s.size() > 64) return false;
	for (unsigned char c : s) if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
	return true;
}
// A client ID of at most 23 bytes (what every 3.1.1 broker must accept): a longer one is cut and a hash of the whole is appended
inline std::string client_id_for(const std::string &full)
{
	if (full.size() <= 23) return full;
	uint32_t h = 2166136261u;                                     // FNV-1a over the full string, so a cut cannot collide
	for (unsigned char c : full) { h ^= c; h *= 16777619u; }
	char b[16];
	std::snprintf(b, sizeof b, "-%08x", h);
	return full.substr(0, 14) + b;
}
// The value of "key" in a flat JSON object (strings lightly unescaped): "" when absent. Enough for our own status payloads.
inline std::string json_field(const std::string &j, const std::string &key)
{
	const size_t k = j.find("\"" + key + "\":");
	if (k == std::string::npos) return "";
	size_t i = k + key.size() + 3;
	while (i < j.size() && j[i] == ' ') i++;
	std::string o;
	if (i < j.size() && j[i] == '"') {
		for (i++; i < j.size() && j[i] != '"'; i++) { if (j[i] == '\\' && i + 1 < j.size()) i++; o += j[i]; }
	} else {
		for (; i < j.size() && j[i] != ',' && j[i] != '}'; i++) o += j[i];
	}
	return o;
}
inline std::string lower(std::string s) { for (auto &c : s) c = char(std::tolower((unsigned char)c)); return s; }
inline std::string default_prefix(const std::string &id) { return "signum/" + id; }

// The first line of a file that is not a # comment (--mqtt-pass-file); a note when others can read it.
inline bool read_secret_file(const std::string &path, std::string &out, std::string &err)
{
	FILE *f = std::fopen(path.c_str(), "r");
	if (!f) { err = "cannot read " + path; return false; }
	char b[512];
	out.clear();
	while (std::fgets(b, sizeof b, f)) {
		std::string l = b;
		while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
		if (l.empty() || l[0] == '#') continue;
		out = l;
		break;
	}
	std::fclose(f);
	struct stat st{};
	if (::stat(path.c_str(), &st) == 0 && (st.st_mode & 077)) std::fprintf(stderr, "[mqtt] warning: %s can be read by others\n", path.c_str());
	if (out.empty()) { err = path + ": no password in it"; return false; }
	return true;
}

// ---- the connection -------------------------------------------------------------------------------------------

class Client {
public:
	struct Config {
		std::string host;
		int port = 1883;
		std::string user, pass, client_id;
		std::string status_topic;                                  // retained: the birth, the Last Will and the last words
		std::string online_payload = "online", offline_payload = "offline";
		std::string own_instance, own_host;                        // for telling a duplicate from ourselves on status_topic
	};
	~Client() { stop(); }

	void start(const Config &c)
	{
		cfg_ = c;
		run_ = true;
		th_ = std::thread([this] { loop(); });
	}
	void stop()
	{
		if (!run_.exchange(false)) return;
		if (th_.joinable()) th_.join();
	}

	// Called from the modem's loop: a short lock, no I/O. When the queue is full the OLDEST message goes.
	void publish(const std::string &topic, const std::string &payload, bool retain)
	{
		if (payload.size() > 60000) return;
		std::string pkt = publish_packet(topic, payload, retain);
		std::lock_guard<std::mutex> g(m_);
		if (q_.size() >= kQueueMax) { q_.pop_front(); dropped_++; }
		q_.push_back(std::move(pkt));
	}
	bool connected() const { return connected_; }
	uint64_t connects() const { return connects_; }                // successful connections so far (a change: send everything again)
	uint64_t dropped() const { return dropped_; }
	uint64_t published() const { return published_; }
	// The retained status of ANOTHER live instance found on our status topic at connect (empty: none). Taken once.
	std::string take_collision() { std::lock_guard<std::mutex> g(m_); std::string r; r.swap(collision_); return r; }

private:
	static constexpr size_t kQueueMax = 256;
	static constexpr int kKeepalive = 30;
	Config cfg_;
	std::thread th_;
	std::atomic<bool> run_{false}, connected_{false};
	std::atomic<uint64_t> connects_{0}, dropped_{0}, published_{0};
	std::mutex m_;
	std::deque<std::string> q_;
	std::string collision_;

	// Our own status topic, as the broker had it before our birth. Another live instance's "online" is a duplicate.
	void judge_status(const std::string &payload)
	{
		if (json_field(payload, "state") != "online") return;               // offline: a previous run's will, not a rival
		const std::string inst = json_field(payload, "instance");
		if (inst.empty() || inst == cfg_.own_instance) return;                // our own birth coming back
		const long pid = std::atol(json_field(payload, "pid").c_str());
		if (json_field(payload, "host") == cfg_.own_host && pid > 0 && ::kill(pid_t(pid), 0) != 0 && errno == ESRCH) return;   // a dead process's stale retained message
		std::lock_guard<std::mutex> g(m_);
		collision_ = payload;
	}

	static double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

	// sleep up to s seconds, but wake when stopped
	void nap(double s) { for (double t = 0; t < s && run_; t += 0.1) ::usleep(100000); }

	int dial()
	{
		addrinfo hints{}, *res = nullptr;
		hints.ai_socktype = SOCK_STREAM;
		if (::getaddrinfo(cfg_.host.c_str(), std::to_string(cfg_.port).c_str(), &hints, &res) != 0 || !res) return -1;
		int fd = -1;
		for (addrinfo *a = res; a && run_; a = a->ai_next) {
			fd = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
			if (fd < 0) continue;
			::fcntl(fd, F_SETFL, O_NONBLOCK);
			bool ok = ::connect(fd, a->ai_addr, a->ai_addrlen) == 0;
			if (!ok && errno == EINPROGRESS) {                    // wait up to 5 s, then see how it went
				pollfd p{fd, POLLOUT, 0};
				int err = 0;
				socklen_t l = sizeof err;
				ok = ::poll(&p, 1, 5000) == 1 && ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l) == 0 && err == 0;
			}
			if (ok) break;
			::close(fd);
			fd = -1;
		}
		::freeaddrinfo(res);
		if (fd < 0) return -1;
		::fcntl(fd, F_SETFL, 0);                                  // blocking from here, with a send timeout
		timeval tv{5, 0};
		::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
		int one = 1;
		::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
		return fd;
	}
	static bool send_all(int fd, const std::string &s)
	{
		for (size_t off = 0; off < s.size();) {
			const ssize_t w = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
			if (w < 0 && errno == EINTR) continue;
			if (w <= 0) return false;
			off += size_t(w);
		}
		return true;
	}

	// One connection, from CONNECT to its end. false: it never got as far as a CONNACK (back off harder).
	bool session(int fd)
	{
		ConnectOpts c;
		c.client_id = cfg_.client_id;
		c.keepalive_s = kKeepalive;
		c.user = cfg_.user;
		c.pass = cfg_.pass;
		c.will_topic = cfg_.status_topic;
		c.will_payload = cfg_.offline_payload;
		if (!send_all(fd, connect_packet(c))) return false;
		std::string in;
		bool acked = false;
		double sub_until = 0;                                     // while set: our status topic is subscribed (to spot a duplicate)
		double last_tx = now_s(), last_rx = now_s(), ping_at = 0;
		while (run_) {
			pollfd p{fd, POLLIN, 0};
			const int pr = ::poll(&p, 1, 100);
			if (pr < 0 && errno != EINTR) break;
			if (pr > 0) {                                         // whatever the broker sends is framed and discarded
				char b[1024];
				const ssize_t r = ::recv(fd, b, sizeof b, 0);
				if (r <= 0) break;
				in.append(b, size_t(r));
				last_rx = now_s();
				ping_at = 0;
				for (;;) {
					size_t rem, vl;
					if (in.size() < 2 || !get_varint(in, 1, rem, vl)) break;
					if (rem > 65536) return acked;                // not a sane broker: drop the connection
					if (in.size() < 1 + vl + rem) break;
					if (((unsigned char)in[0] & 0xF0) == 0x30 && sub_until > 0 && rem >= 2) {   // a PUBLISH (a retained one carries the retain flag, so 0x31): only our status topic is ever looked at
						const size_t tl = (size_t((unsigned char)in[1 + vl]) << 8) | (unsigned char)in[1 + vl + 1];
						if (2 + tl <= rem && in.compare(1 + vl + 2, tl, cfg_.status_topic) == 0) judge_status(in.substr(1 + vl + 2 + tl, rem - 2 - tl));
					}
					if ((unsigned char)in[0] == 0x20 && rem >= 2) {   // CONNACK: byte 2 is the return code
						if (in[1 + vl + 1] != 0) {
							std::fprintf(stderr, "[mqtt] the broker refused the connection (code %d: %s)\n", int(in[1 + vl + 1]),
							             in[1 + vl + 1] == 4 || in[1 + vl + 1] == 5 ? "bad login" : "see MQTT 3.1.1 4.2.1");
							return false;
						}
						if (!acked) {
							acked = true;
							connects_++;
							if (!cfg_.own_instance.empty() && send_all(fd, subscribe_packet(1, cfg_.status_topic))) sub_until = now_s() + 2;   // BEFORE our birth: the retained message is the previous one
							std::lock_guard<std::mutex> g(m_);   // the birth message goes ahead of whatever was queued
							q_.push_front(publish_packet(cfg_.status_topic, cfg_.online_payload, true));
							connected_ = true;
						}
					}
					in.erase(0, 1 + vl + rem);
				}
			}
			if (!acked) { if (now_s() - last_tx > 10) break; continue; }
			if (sub_until > 0 && now_s() > sub_until) { sub_until = 0; if (!send_all(fd, unsubscribe_packet(2, cfg_.status_topic))) break; }   // no CONNACK in 10 s
			std::deque<std::string> out;
			{ std::lock_guard<std::mutex> g(m_); out.swap(q_); }
			bool ok = true;
			for (auto it = out.begin(); it != out.end(); ++it) {
				if (!(ok = send_all(fd, *it))) {                  // keep what did not go out (newest end up preferred if full)
					std::lock_guard<std::mutex> g(m_);
					for (auto j = out.end(); j != it;) { --j; q_.push_front(*j); }
					while (q_.size() > kQueueMax) { q_.pop_front(); dropped_++; }
					break;
				}
				published_++;
				last_tx = now_s();
			}
			if (!ok) break;
			const double t = now_s();
			// a PINGREQ when idle, or when the broker has said nothing for a while: QoS 0 publishes get no
			// answer, so a busy link never went idle and a half-open connection went unseen for ~15 min
			if ((t - last_tx > kKeepalive / 2 || t - last_rx > kKeepalive / 2) && ping_at == 0) {   // the PINGRESP must come back
				if (!send_all(fd, pingreq_packet())) break;
				last_tx = ping_at = t;
			}
			if (ping_at != 0 && t - ping_at > 10 && t - last_rx > 10) break;
		}
		if (acked && !run_) {                                     // an orderly stop: last words, then goodbye
			send_all(fd, publish_packet(cfg_.status_topic, cfg_.offline_payload, true));
			send_all(fd, disconnect_packet());
		}
		connected_ = false;
		return acked;
	}

	void loop()
	{
		double back = 1;
		bool quiet = false;                                       // already said "cannot connect"
		while (run_) {
			const int fd = dial();
			bool acked = false;
			if (fd >= 0) {
				acked = session(fd);
				::shutdown(fd, SHUT_RDWR);
				::close(fd);
			}
			if (acked) {
				if (run_) std::printf("[mqtt] connection to %s:%d lost; reconnecting\n", cfg_.host.c_str(), cfg_.port);
				back = 1;
				quiet = false;
			} else if (!quiet) {
				std::printf("[mqtt] cannot connect to %s:%d; retrying (every few seconds, backing off to 30 s)\n", cfg_.host.c_str(), cfg_.port);
				quiet = true;
			}
			if (!run_) break;
			nap(back);
			back = back * 2 > 30 ? 30 : back * 2;
		}
	}
};

// ---- what to say, and when ------------------------------------------------------------------------------------

class Telemetry {
public:
	Client::Config conn;                    // host, port, user, pass
	std::string prefix;                     // empty: signum/<id>
	std::string training;                   // the training network's name ("" = real): topics go under training/<name>/
	std::string id;                         // --mqtt-id: empty = the call sign
	std::function<void(const std::string &, const std::vector<std::string> &)> on_collision;   // the program's event path (--on-event + the event topic)
	std::function<double()> freq_hz;        // the rig's frequency in Hz (0 unknown); may be empty
	std::function<long()> stuck_keys;       // as the metrics endpoint's
	CpuHealth *health = nullptr;
	bool given = false;                     // --mqtt was given

	bool on() const { return on_; }

	bool start(Core &core)
	{
		if (!given) return true;
		core_ = &core;
		if (id.empty()) {                                     // the call sign, made safe for a topic level
			id = lower(core.mycall());
			for (auto &c : id) if (!(std::isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.')) c = '-';
		}
		if (!valid_id(id)) { std::fprintf(stderr, "--mqtt-id: letters, digits, - _ . only (no / + # or spaces), at most 64 characters\n"); return false; }
		if (prefix.empty()) prefix = default_prefix(id);
		while (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
		// a training node (training.md) never publishes where the real station does: every topic is under
		// training/<network>/, so nothing reading the real topics sees training traffic
		if (!training.empty() && prefix.compare(0, 9 + training.size() + 1, "training/" + training + "/") != 0)
			prefix = "training/" + training + "/" + prefix;
		if (prefix.find_first_of("#+") != std::string::npos || prefix.empty()) { std::fprintf(stderr, "--mqtt-topic: no # or + in a topic to publish to\n"); return false; }
		char hn[256] = "";
		::gethostname(hn, sizeof hn - 1);
		host_ = hn[0] ? hn : "unknown";
		{ std::random_device rd; char b[24]; std::snprintf(b, sizeof b, "%08x%08x", unsigned(rd()), unsigned(rd())); instance_ = b; }
		since_ = (long long)::time(nullptr);
		// the ID is unique per run (the instance), so even two stations given the same --mqtt-id never take each other's session over
		conn.client_id = client_id_for("signum-" + id + "-" + host_ + "-" + instance_);
		conn.status_topic = prefix + "/status";
		conn.online_payload = status_json("online");
		conn.offline_payload = status_json("offline");
		conn.own_instance = instance_;
		conn.own_host = host_;
		client_.start(conn);
		on_ = true;
		boot_ = std::chrono::steady_clock::now();
		last_state_ = last_stats_ = boot_ - std::chrono::hours(1);     // both due at once
		std::printf("[mqtt] publishing to %s:%d under %s/ (status, state, event, stats; publish-only); id %s, host %s, instance %s\n", conn.host.c_str(), conn.port, prefix.c_str(), id.c_str(), host_.c_str(), instance_.c_str());
		return true;
	}
	void stop()
	{
		if (on_) client_.stop();
		on_ = false;
	}

	// A link event, the very ones --on-event runs a command for (connected <call> <plevel>, disconnected <call>,
	// incoming <call>, stuck-key, cpu-starved). Called from the main loop.
	void event(const std::string &name, const std::vector<std::string> &args)
	{
		if (!on_) return;
		std::string j = "{" + ident() + ",\"event\":" + jsonm::quote(name) + ",\"args\":[";
		for (size_t i = 0; i < args.size(); i++) j += (i ? "," : "") + jsonm::quote(args[i]);
		j += "]";
		if (!args.empty() && (name == "connected" || name == "disconnected" || name == "incoming")) j += ",\"peer\":" + jsonm::quote(args[0]);
		if (name == "connected" && args.size() > 1) j += ",\"plevel\":" + args[1];
		client_.publish(prefix + "/event", j + ",\"ts\":" + std::to_string((long long)::time(nullptr)) + "}", false);
		state_due_ = true;                                        // the state follows the event at once
	}

	// From the main loop, every period: cheap until something is due.
	void pump()
	{
		if (!on_) return;
		const std::string rival = client_.take_collision();
		if (!rival.empty()) {
			std::printf("[mqtt] WARNING: another Signum is publishing as '%s' on this broker (host %s, instance %s, since %s): two stations on one topic "
			            "mix their data. Give each its own --mqtt-id.\n", id.c_str(), json_field(rival, "host").c_str(), json_field(rival, "instance").c_str(), json_field(rival, "since").c_str());
			const std::vector<std::string> a = {json_field(rival, "host"), json_field(rival, "instance")};
			if (on_collision) on_collision("mqtt-collision", a); else event("mqtt-collision", a);
		}
		const auto now = std::chrono::steady_clock::now();
		if (now - last_look_ < std::chrono::milliseconds(200)) return;
		last_look_ = now;
		const Core::LinkState L = core_->link_state();
		totals_.update(L);
		const bool reconnected = client_.connects() != seen_connects_;
		seen_connects_ = client_.connects();
		const std::string sig = signature(L);
		const bool changed = sig != last_sig_ || state_due_;
		const bool stale = now - last_state_ >= std::chrono::seconds(30);
		if (reconnected || stale || (changed && now - last_state_ >= std::chrono::seconds(1))) {
			client_.publish(prefix + "/state", state_json(L), true);
			last_sig_ = sig;
			last_state_ = now;
			state_due_ = false;
		}
		if (reconnected || now - last_stats_ >= std::chrono::seconds(30)) {
			client_.publish(prefix + "/stats", stats_json(), true);
			last_stats_ = now;
		}
	}

private:
	Core *core_ = nullptr;
	Client client_;
	LinkTotals totals_;
	bool on_ = false, state_due_ = false;
	uint64_t seen_connects_ = 0;
	std::string last_sig_;
	std::chrono::steady_clock::time_point boot_, last_look_, last_state_, last_stats_;

	std::string host_, instance_;
	long long since_ = 0;
	// who is speaking: in every payload, so two stations (or two runs) on one broker can never be confused
	std::string ident() const
	{
		return "\"id\":" + jsonm::quote(id) + ",\"call\":" + jsonm::quote(core_->mycall()) + ",\"host\":" + jsonm::quote(host_) + ",\"instance\":\"" + instance_ + "\"";
	}
	std::string status_json(const char *state) const
	{
		return "{\"state\":\"" + std::string(state) + "\"," + ident() + ",\"pid\":" + std::to_string((long)::getpid()) + ",\"since\":" + std::to_string(since_) + "}";
	}
	static std::string num1(double v) { char b[32]; std::snprintf(b, sizeof b, "%.1f", v); return b; }
	double freq_khz() const { return freq_hz ? freq_hz() / 1000.0 : 0; }
	const char *cpu_name() const { return !health ? "unknown" : health->state() == CpuHealth::OK ? "ok" : health->state() == CpuHealth::BUSY ? "busy" : "starved"; }

	// What counts as "a change": the things that matter on a dashboard (not the byte counters, which move constantly)
	std::string signature(const Core::LinkState &L) const
	{
		return std::to_string(int(L.state)) + "|" + L.remote + "|" + std::to_string(L.plevel) + "|" + std::to_string(L.busy) + "|" +
		       (L.transmitting ? "1" : "0") + "|" + (L.snr_valid ? std::to_string(int(L.snr_db + 0.5)) : "-") + "|" + std::to_string(long(freq_khz() * 10)) + "|" + cpu_name();
	}
	std::string state_json(const Core::LinkState &L) const
	{
		const char *st = L.state == Core::LinkState::CONNECTED ? "connected" : L.state == Core::LinkState::CALLING ? "calling" : "standby";
		std::string j = "{" + ident() + ",\"state\":\"" + st + "\",\"peer\":" +
		                (L.remote.empty() ? std::string("null") : jsonm::quote(L.remote)) + ",\"plevel\":" + std::to_string(L.plevel) +
		                ",\"snr_db\":" + (L.snr_valid ? num1(L.snr_db) : std::string("null")) + ",\"ptt\":" + (L.transmitting ? "true" : "false") +
		                ",\"freq_khz\":" + (freq_khz() > 0 ? [&] { char b[32]; std::snprintf(b, sizeof b, "%.3f", freq_khz()); return std::string(b); }() : std::string("null")) +
		                ",\"channel_busy\":" + (L.busy < 0 ? "null" : L.busy ? "true" : "false") + ",\"cpu\":\"" + cpu_name() + "\"";
		const std::string lj = core_->link_json();          // the GUI's link_status object: speed level, queue, counters, why the last link ended
		if (!lj.empty()) j += ",\"link\":" + lj;
		return j + ",\"ts\":" + std::to_string((long long)::time(nullptr)) + "}";
	}
	std::string stats_json() const
	{
		std::string j = "{" + ident() + ",\"rx_bytes_total\":" + std::to_string(totals_.rx()) + ",\"tx_bytes_total\":" + std::to_string(totals_.tx()) +
		                ",\"links_total\":" + std::to_string(totals_.links) + ",\"uptime_s\":" +
		                std::to_string((long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - boot_).count());
		if (health) {
			static const char *const kinds[CpuHealth::NKINDS] = {"underrun", "stall", "late", "thin", "backoff", "sl1", "tx_late"};
			j += ",\"cpu_events\":{";
			for (int k = 0; k < CpuHealth::NKINDS; k++) j += (k ? "," : "") + std::string("\"") + kinds[k] + "\":" + std::to_string((long long)health->total(CpuHealth::Kind(k)));
			j += "}";
		}
		if (stuck_keys) j += ",\"stuck_keys\":" + std::to_string(stuck_keys());
		return j + ",\"mqtt_dropped\":" + std::to_string(client_.dropped()) + ",\"mqtt_connects\":" + std::to_string(client_.connects()) +
		       ",\"ts\":" + std::to_string((long long)::time(nullptr)) + "}";
	}
};

}  // namespace mqtt
}  // namespace signum
