// gps.hpp: the GPS status lamp's data source. A gpsd client on a thread of its own (the rig_freq.hpp pattern:
// non-blocking to the audio loop), feeding the red/yellow/green logic of GpsStatus. The front panel's lamp
// (LCD and web GUI) reads the colour from the panel JSON.
//
//   red    = no GPS        (can't reach gpsd, or gpsd reports no receiver)
//   yellow = GPS, no lock  (a receiver is present but no 2D/3D fix, or the last fix is stale)
//   green  = locked        (TPV mode >= 2, fresh)
//
// gpsd: connect to HOST:PORT (default 127.0.0.1:2947), send ?WATCH={"enable":true,"json":true}, read the
// line-delimited JSON (DEVICES/DEVICE/TPV/SKY). Reconnect every ~5 s while gpsd is down (red meanwhile). The
// status is recomputed on a ~1 s timer too, so a stale fix downgrades green->yellow without a new line.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include "../training.hpp"   // (the no-radio guard: never opened in training)

#include "rigctl.hpp"          // tcp_connect

#include "os_compat.hpp"
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace signum {

// ---- the red/yellow/green logic (pure, unit-tested) ----
class GpsStatus {
public:
	double fix_stale_s = 5.0;

	void on_connect() { connected_ = true; }
	void on_disconnect() { connected_ = false; device_ = false; mode_ = 0; tpv_t_ = -1e9; sats_t_ = -1e9; }

	void on_json(const std::string &s, double now)
	{
		const std::string cls = str_field(s, "class");
		if (cls == "TPV") {
			device_ = true;
			const int m = int_field(s, "mode", -1);
			if (m >= 0) mode_ = m;
			tpv_t_ = now;
			double la, lo;   // the position (docs/md/position.md), with a 2D/3D fix
			if (mode_ >= 2 && num_field(s, "lat", la) && num_field(s, "lon", lo) && la >= -90 && la <= 90 && lo >= -180 && lo <= 180) {
				lat_ = la; lon_ = lo; pos_t_ = now;
				// the display's extras (the GUI's GPS readouts): speed (m/s), track (degrees true), altitude (m, 3D only);
				// each from this report alone, so a field gpsd leaves out is not shown stale
				double v;
				d_.speed_ok = num_field(s, "speed", v) && v >= 0; d_.speed_ms = d_.speed_ok ? v : 0;
				d_.track_ok = num_field(s, "track", v) && v >= 0 && v < 361; d_.track_deg = d_.track_ok ? v : 0;
				d_.alt_ok = mode_ >= 3 && (num_field(s, "altMSL", v) || num_field(s, "altHAE", v) || num_field(s, "alt", v)); d_.alt_m = d_.alt_ok ? v : 0;
				// TPV status: 2 DGPS, 3 RTK fixed, 4 RTK float (all differential); absent or 1: a plain fix
				const int st = int_field(s, "status", 1);
				d_.dgps = st == 2 || st == 3 || st == 4;
			}
		} else if (cls == "SKY") {
			// the satellites used in the fix: uSat (gpsd 3.20+), else the "used":true entries of the satellites list
			int u = int_field(s, "uSat", -1);
			if (u < 0 && s.find("\"satellites\"") != std::string::npos) {
				u = 0;
				for (size_t k = s.find("\"used\":true"); k != std::string::npos; k = s.find("\"used\":true", k + 1)) u++;
			}
			if (u >= 0) { sats_ = u; sats_t_ = now; }
		} else if (cls == "DEVICES") {
			const size_t k = s.find("\"devices\"");
			const size_t b = k == std::string::npos ? std::string::npos : s.find('[', k);
			device_ = b != std::string::npos && s.find('{', b) != std::string::npos && s.find('{', b) < s.find(']', b);
			if (!device_) { mode_ = 0; tpv_t_ = -1e9; }
		} else if (cls == "DEVICE") {
			device_ = true;
		}
	}

	const char *status(double now) const
	{
		if (!connected_ || !device_) return "red";
		if (mode_ >= 2 && now - tpv_t_ < fix_stale_s) return "green";
		return "yellow";
	}
	int mode() const { return mode_; }
	// What the GPS readouts show besides the position (from the last TPV with a fix)
	struct Extras { bool speed_ok = false, track_ok = false, alt_ok = false, dgps = false; double speed_ms = 0, track_deg = 0, alt_m = 0; };
	const Extras &extras() const { return d_; }
	// The satellites used in the fix (gpsd's SKY reports): -1 when not known or the last report is over 10 s old
	int sats(double now) const { return connected_ && device_ && now - sats_t_ < 10.0 ? sats_ : -1; }
	// The last position with a fix: false if none (or older than max_age_s).
	bool position(double now, double max_age_s, double &lat, double &lon) const { if (now - pos_t_ > max_age_s) return false; lat = lat_; lon = lon_; return true; }

private:
	bool connected_ = false, device_ = false;
	int mode_ = 0;
	double tpv_t_ = -1e9, pos_t_ = -1e9, lat_ = 0, lon_ = 0, sats_t_ = -1e9;
	int sats_ = -1;
	Extras d_;
	static bool num_field(const std::string &s, const char *name, double &v)
	{
		const std::string key = std::string("\"") + name + "\"";
		size_t k = s.find(key);
		if (k == std::string::npos) return false;
		k = s.find(':', k + key.size());
		if (k == std::string::npos) return false;
		char *e = nullptr;
		v = std::strtod(s.c_str() + k + 1, &e);
		return e != s.c_str() + k + 1;
	}

	static std::string str_field(const std::string &s, const char *name)
	{
		const std::string key = std::string("\"") + name + "\"";
		size_t k = s.find(key);
		if (k == std::string::npos) return "";
		k = s.find(':', k + key.size());
		if (k == std::string::npos) return "";
		k = s.find('"', k);
		if (k == std::string::npos) return "";
		const size_t e = s.find('"', k + 1);
		return e == std::string::npos ? "" : s.substr(k + 1, e - k - 1);
	}
	static int int_field(const std::string &s, const char *name, int dflt)
	{
		const std::string key = std::string("\"") + name + "\"";
		size_t k = s.find(key);
		if (k == std::string::npos) return dflt;
		k = s.find(':', k + key.size());
		if (k == std::string::npos) return dflt;
		k++;
		while (k < s.size() && (s[k] == ' ' || s[k] == '\t')) k++;
		if (k >= s.size() || (s[k] != '-' && (s[k] < '0' || s[k] > '9'))) return dflt;
		return std::atoi(s.c_str() + k);
	}
};

// ---- the gpsd client thread ----
class GpsReader {
public:
	~GpsReader() { stop(); }
	// "HOST:PORT", ":PORT" or "PORT" (127.0.0.1); false if it cannot be parsed.
	// HOST may be a name (resolved in the reader's own thread, never on the audio loop).
	static bool parse(const std::string &spec, std::string &host, int &port)
	{
		host = "127.0.0.1";
		std::string ps = spec;
		const size_t c = spec.rfind(':');
		if (c != std::string::npos) { if (c > 0) host = spec.substr(0, c); ps = spec.substr(c + 1); }
		if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);   // [IPv6]
		char *e = nullptr;
		const long p = std::strtol(ps.c_str(), &e, 10);
		if (ps.empty() || *e || p <= 0 || p > 65535 || host.empty()) return false;
		port = int(p);
		return true;
	}
	bool start(const std::string &spec)
	{
		if (signum::training::no_radio("gpsd (--gps)")) return false;
		std::string host; int port;
		if (!parse(spec, host, port)) return false;
		host_ = host; port_ = port;
		run_ = true;
		th_ = std::thread([this] { loop(); });
		return true;
	}
	// Change gpsd at run time ("off" stops reading). Never blocks: the reader thread picks it up within ~1 s.
	// false if SPEC is neither "off" nor HOST:PORT.
	bool retarget(const std::string &spec)
	{
		if (spec == "off") { std::lock_guard<std::mutex> l(tm_); want_off_ = true; retarget_ = true; return true; }
		std::string host; int port;
		if (!parse(spec, host, port)) return false;
		{ std::lock_guard<std::mutex> l(tm_); want_host_ = host; want_port_ = port; want_off_ = false; retarget_ = true; }
		if (!run_) { run_ = true; if (th_.joinable()) th_.join(); th_ = std::thread([this] { loop(); }); }
		return true;
	}
	bool running() const { return run_ && !off_; }
	std::string target() const { std::lock_guard<std::mutex> l(tm_); return off_ ? std::string("off") : host_ + ":" + std::to_string(port_); }
	void stop() { run_ = false; if (th_.joinable()) th_.join(); }

	// "red" | "yellow" | "green"
	const char *color() const { const int s = status_.load(); return s == 2 ? "green" : s == 1 ? "yellow" : "red"; }
	// The last fix's position (the position service, docs/md/position.md): mode 0 = none; age: seconds since it.
	int fix(double &lat, double &lon, double &age) const
	{
		std::lock_guard<std::mutex> g(pm_);
		lat = plat_; lon = plon_; age = now() - pt_;
		return pmode_;
	}

	// The GPS readouts' data (one gpsd connection serves them and the position): the last fix as above plus speed,
	// track and altitude. mode 0 = no fix; age: seconds since the fix.
	struct Data {
		int mode = 0, sats = -1; double lat = 0, lon = 0, age = 0; GpsStatus::Extras x;
		// the panel's "gps_fix" object, SI units: always the mode (0/1 = no fix) and the satellites used (null: not
		// known); with a 2D/3D fix also the position, dgps, and speed, track and altitude (null when gpsd gave none:
		// a 2D fix has no altitude)
		std::string json() const
		{
			char b[300], v[3][32], sv[16];
			if (sats >= 0) std::snprintf(sv, sizeof sv, "%d", sats); else std::snprintf(sv, sizeof sv, "null");
			if (mode < 2) { std::snprintf(b, sizeof b, "{\"mode\":%d,\"sats\":%s}", mode, sv); return b; }
			auto f = [&](int k, bool ok, double x, const char *fmt) { if (ok) std::snprintf(v[k], sizeof v[k], fmt, x); else std::snprintf(v[k], sizeof v[k], "null"); };
			f(0, x.speed_ok, x.speed_ms, "%.2f"); f(1, x.track_ok, x.track_deg, "%.1f"); f(2, x.alt_ok, x.alt_m, "%.1f");
			std::snprintf(b, sizeof b, "{\"mode\":%d,\"sats\":%s,\"dgps\":%s,\"lat\":%.6f,\"lon\":%.6f,\"speed_ms\":%s,\"track\":%s,\"alt_m\":%s}",
			              mode, sv, x.dgps ? "true" : "false", lat, lon, v[0], v[1], v[2]);
			return b;
		}
	};
	Data data() const { std::lock_guard<std::mutex> g(pm_); Data d; d.mode = pmode_; d.sats = psats_; d.lat = plat_; d.lon = plon_; d.age = now() - pt_; d.x = px_; return d; }

private:
	std::string host_;
	int port_ = 0;
	mutable std::mutex tm_;                 // the target and a pending change (retarget)
	std::string want_host_;
	int want_port_ = 0;
	bool want_off_ = false;
	std::atomic<bool> retarget_{false}, off_{false};
	std::atomic<bool> run_{false};
	std::atomic<int> status_{0};   // 0 red, 1 yellow, 2 green
	std::thread th_;
	mutable std::mutex pm_;
	double plat_ = 0, plon_ = 0, pt_ = -1e9;
	int pmode_ = 0, psats_ = -1;
	GpsStatus::Extras px_;

	static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	void publish(const GpsStatus &g)
	{
		const char *c = g.status(now());
		status_ = c[0] == 'g' ? 2 : c[0] == 'y' ? 1 : 0;
		double la, lo;
		std::lock_guard<std::mutex> l(pm_);
		psats_ = g.sats(now());
		if (status_ == 2 && g.position(now(), 5.0, la, lo)) { plat_ = la; plon_ = lo; pt_ = now(); pmode_ = g.mode(); px_ = g.extras(); }
		else if (status_ != 2) pmode_ = 0;
	}

	void loop()
	{
		int fd = -1;
		double next_try = 0;
		std::string buf;
		GpsStatus g;
		while (run_) {
			if (retarget_) {   // a new gpsd (or off), from the GUI/API: drop the old connection, start again
				{
					std::lock_guard<std::mutex> l(tm_);
					if (want_off_) off_ = true;
					else { off_ = false; host_ = want_host_; port_ = want_port_; }
					retarget_ = false;
				}
				if (fd >= 0) { os::close(fd); fd = -1; }
				g = GpsStatus{}; next_try = 0; buf.clear();
				{ std::lock_guard<std::mutex> l(pm_); pmode_ = 0; }
				status_ = 0;
			}
			if (off_) { std::this_thread::sleep_for(std::chrono::milliseconds(200)); continue; }
			if (fd < 0) {
				if (now() < next_try) { std::this_thread::sleep_for(std::chrono::milliseconds(200)); continue; }
				next_try = now() + 5.0;
				fd = radio::tcp_connect(host_, port_, 1000);
				if (fd < 0) { g.on_disconnect(); publish(g); continue; }
				const char *watch = "?WATCH={\"enable\":true,\"json\":true}\n";
				if (os::send(fd, watch, std::strlen(watch), MSG_NOSIGNAL) < 0) { os::close(fd); fd = -1; continue; }
				g.on_connect(); publish(g); buf.clear();
			}
			pollfd pf{fd, POLLIN, 0};
			const int r = os::poll(&pf, 1, 1000);   // 1 s: also recompute status for staleness
			if (r > 0 && (pf.revents & POLLIN)) {
				char d[1024];
				const ssize_t n = os::recv(fd, d, sizeof d, MSG_DONTWAIT);
				if (n <= 0) { if (n == 0) { os::close(fd); fd = -1; g.on_disconnect(); } }
				else {
					buf.append(d, size_t(n));
					size_t k;
					while ((k = buf.find('\n')) != std::string::npos) { g.on_json(buf.substr(0, k), now()); buf.erase(0, k + 1); }
				}
			} else if (r < 0) { os::close(fd); fd = -1; g.on_disconnect(); }
			publish(g);
		}
		if (fd >= 0) os::close(fd);
	}
};

}  // namespace signum
