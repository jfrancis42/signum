// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// metrics.hpp: a Prometheus /metrics endpoint, so Signum fits a monitoring estate (LibreNMS, Prometheus,
// a plain scrape). A small, READ-ONLY HTTP server: it answers `GET /metrics` with the Prometheus text
// exposition format and nothing else — it cannot key the radio or change a setting, so it is safe to bind
// to the LAN (unlike the GUI / host interfaces). Off unless `--metrics [ADDR:]PORT` is given.
//
// What it exposes: whether the modem is up, the link (state, role, speed level, SNR, transmitting, channel
// busy, bytes buffered), cumulative throughput and link count (kept here, across links), the CPU-health
// state and its event counters (underruns and the rest — the "xruns"), the stuck-key count, the sound
// card's clock-error warning, and whether real-time priority and the pinned clock are in place.
//
// Plain POSIX sockets, non-blocking, pumped from the core's loop thread (never blocks). Transient clients:
// a scraper connects, we answer the request and close. Modelled on src/vara.hpp / src/ardop.hpp.
#pragma once
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "tnc_core.hpp"
#include "cpu_health.hpp"

namespace signum {

// Station-wide counters that the per-link LinkState does not keep: total bytes and links, across links.
// Shared by the metrics endpoint and the MQTT stats (src/mqtt.hpp). Feed it the LinkState regularly.
struct LinkTotals {
	uint64_t base_rx = 0, base_tx = 0, cur_rx = 0, cur_tx = 0, links = 0;
	bool was_conn = false;
	void update(const Core::LinkState &L)
	{
		if (L.state == Core::LinkState::CONNECTED) {
			cur_rx = L.rx_bytes;
			cur_tx = L.tx_bytes;
			if (!was_conn) { links++; was_conn = true; }
		} else if (was_conn) {
			base_rx += cur_rx;
			base_tx += cur_tx;
			cur_rx = cur_tx = 0;
			was_conn = false;
		}
	}
	uint64_t rx() const { return base_rx + cur_rx; }
	uint64_t tx() const { return base_tx + cur_tx; }
};

class MetricsServer {
public:
	int port = 0;                          // 0 = off
	bool port_given = false;               // an explicit --metrics: a bind failure stops the program
	std::string bind_addr = "127.0.0.1";
	std::function<long()> stuck_keys;      // cumulative stuck keyings (set by the program; may be empty)
	CpuHealth *health = nullptr;           // the CPU-health source (set by the program; may be null)

	bool start(Core &core, std::string &err)
	{
		core_ = &core;
		if (port <= 0) return true;
		lfd_ = ::socket(AF_INET, SOCK_STREAM, 0);
		int one = 1;
		::setsockopt(lfd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(uint16_t(port));
		if (::inet_pton(AF_INET, bind_addr.c_str(), &a.sin_addr) != 1) { err = "--metrics: not an IPv4 address: " + bind_addr; return fail(err); }
		if (::bind(lfd_, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0 || ::listen(lfd_, 8) < 0) {
			err = "metrics: cannot listen on " + bind_addr + ":" + std::to_string(port) + ": " + std::strerror(errno);
			return fail(err);
		}
		::fcntl(lfd_, F_SETFL, O_NONBLOCK);
		std::fprintf(stderr, "[metrics] Prometheus metrics on http://%s:%d/metrics\n", bind_addr.c_str(), port);
		return true;
	}

	void pump()
	{
		if (lfd_ < 0) return;
		accumulate();
		for (;;) {
			const int c = ::accept(lfd_, nullptr, nullptr);
			if (c < 0) break;
			::fcntl(c, F_SETFL, O_NONBLOCK);
			int one = 1;
			::setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
			if (clients_.size() >= 16) { ::close(c); continue; }   // a flood: drop the newcomer
			clients_.push_back({c, "", "", false});
		}
		for (size_t i = 0; i < clients_.size();) {
			if (service(clients_[i])) { ::close(clients_[i].fd); clients_.erase(clients_.begin() + i); }
			else i++;
		}
	}

	void stop()
	{
		for (auto &c : clients_) ::close(c.fd);
		clients_.clear();
		if (lfd_ >= 0) { ::close(lfd_); lfd_ = -1; }
	}

private:
	struct Client { int fd; std::string in, out; bool responded; };

	bool fail(const std::string &err)
	{
		if (lfd_ >= 0) { ::close(lfd_); lfd_ = -1; }
		if (port_given) return false;
		std::fprintf(stderr, "[metrics] %s: metrics off\n", err.c_str());
		return true;
	}

	void accumulate() { totals_.update(core_->link_state()); }

	// true: this client is done (close it)
	bool service(Client &cl)
	{
		char buf[2048];
		for (;;) {
			const ssize_t r = ::recv(cl.fd, buf, sizeof buf, 0);
			if (r == 0) { if (!cl.responded) return true; break; }
			if (r < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) break; if (errno == EINTR) continue; return true; }
			cl.in.append(buf, size_t(r));
			if (cl.in.size() > 16384) return true;          // a client that never ends its request
		}
		if (!cl.responded && cl.in.find("\r\n\r\n") != std::string::npos) {
			const bool ok = cl.in.compare(0, 5, "GET /") == 0 && (cl.in.compare(4, 9, "/metrics ") == 0 || cl.in.compare(4, 9, "/metrics\r") == 0 || cl.in.compare(4, 9, "/metrics?") == 0);
			cl.out = ok ? http_ok(body()) : http_404();
			cl.responded = true;
		}
		if (cl.responded) {
			while (!cl.out.empty()) {
				const ssize_t w = ::send(cl.fd, cl.out.data(), cl.out.size(), MSG_NOSIGNAL);
				if (w < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) break; if (errno == EINTR) continue; return true; }
				cl.out.erase(0, size_t(w));
			}
			if (cl.out.empty()) return true;
		}
		return false;
	}

	static std::string http_ok(const std::string &b)
	{
		return "HTTP/1.1 200 OK\r\nContent-Type: text/plain; version=0.0.4; charset=utf-8\r\nContent-Length: " +
		       std::to_string(b.size()) + "\r\nConnection: close\r\n\r\n" + b;
	}
	static std::string http_404()
	{
		const std::string b = "404 not found: try /metrics\n";
		return "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: " +
		       std::to_string(b.size()) + "\r\nConnection: close\r\n\r\n" + b;
	}

	// the Prometheus exposition text
	std::string body()
	{
		scrapes_++;
		const Core::LinkState L = core_->link_state();
		const int st = int(L.state);                          // 0 standby, 1 calling, 2 connected
		std::string s;
		auto g = [&](const char *name, const char *help, double v) {
			s += "# HELP "; s += name; s += ' '; s += help; s += "\n# TYPE "; s += name; s += " gauge\n";
			s += name; s += ' '; s += num(v); s += '\n';
		};
		auto c = [&](const char *name, const char *help, double v) {
			s += "# HELP "; s += name; s += ' '; s += help; s += "\n# TYPE "; s += name; s += " counter\n";
			s += name; s += ' '; s += num(v); s += '\n';
		};

		g("signum_up", "1 if the Signum modem process is running.", 1);
		s += "# HELP signum_info Build and station identity (constant 1).\n# TYPE signum_info gauge\n";
		s += "signum_info{version=\"" + esc(core_->version()) + "\",mycall=\"" + esc(core_->mycall()) + "\"} 1\n";

		g("signum_link_state", "Link state: 0 standby, 1 calling, 2 connected.", st);
		g("signum_link_connected", "1 while a link is up.", st == 2 ? 1 : 0);
		g("signum_link_caller", "1 if this station placed the current call.", (st != 0 && L.caller) ? 1 : 0);
		g("signum_link_plevel", "The link speed level (1-3) while connected, else 0.", st == 2 ? L.plevel : 0);
		g("signum_transmitting", "1 while the transmitter is keyed.", L.transmitting ? 1 : 0);
		g("signum_channel_busy", "1 when the busy detector sees the channel busy in standby.", L.busy == 1 ? 1 : 0);
		if (L.snr_valid) g("signum_link_snr_db", "Received signal-to-noise ratio on the current link (dB).", L.snr_db);
		g("signum_tx_pending_bytes", "Bytes given to the link and not yet acknowledged.", double(L.tx_pending));

		c("signum_rx_bytes_total", "Total link data received, across links.", double(totals_.rx()));
		c("signum_tx_bytes_total", "Total link data sent, across links.", double(totals_.tx()));
		c("signum_links_total", "Links established since start.", double(totals_.links));

		if (health) {
			g("signum_cpu_health_state", "CPU health: 0 ok, 1 busy, 2 starved.", int(health->state()));
			s += "# HELP signum_cpu_events_total Audio/decoder load events by kind (the \"xruns\").\n# TYPE signum_cpu_events_total counter\n";
			static const char *const kinds[CpuHealth::NKINDS] = {"underrun", "stall", "late", "thin", "backoff", "sl1", "tx_late"};
			for (int k = 0; k < CpuHealth::NKINDS; k++)
				s += "signum_cpu_events_total{kind=\"" + std::string(kinds[k]) + "\"} " + num(double(health->total(CpuHealth::Kind(k)))) + '\n';
			g("signum_sound_card_ppm_off", "Sound-card clock error being warned about (ppm; 0 when within range).", health->card_ppm_warned());
			g("signum_realtime_priority", "1 if the audio loop has real-time priority.", health->no_realtime() ? 0 : 1);
			g("signum_clock_pinned", "1 if the CPU clock is held up during links.", health->clock_unpinned() ? 0 : 1);
		}
		if (stuck_keys) c("signum_stuck_key_total", "Times the radio was found still keyed after an unkey.", double(stuck_keys()));
		c("signum_metrics_scrapes_total", "Number of /metrics scrapes served.", double(scrapes_));
		return s;
	}

	static std::string num(double v)
	{
		if (v == double((long long)v)) return std::to_string((long long)v);   // whole numbers without a decimal
		char b[32];
		std::snprintf(b, sizeof b, "%g", v);
		return b;
	}
	static std::string esc(const std::string &v)   // Prometheus label value: escape \ and "
	{
		std::string o;
		for (char ch : v) { if (ch == '\\' || ch == '"') o += '\\'; if (ch == '\n') { o += "\\n"; continue; } o += ch; }
		return o;
	}

	Core *core_ = nullptr;
	int lfd_ = -1;
	std::vector<Client> clients_;
	LinkTotals totals_;
	uint64_t scrapes_ = 0;
};

}  // namespace signum
