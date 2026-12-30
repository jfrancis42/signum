// position_service.hpp: this station's position (docs/md/position.md): from gpsd (--gps, the GPS lamp's connection)
// or a fixed one (--position LAT,LON or a locator), and what of it the station SENDS (--position-precision). One
// object, owned by the core; the program feeds it GPS fixes, the core asks it what to put in soundings and reports
// it to the front ends, --on-event and MQTT. Rounding to the sending precision happens here, before anything leaves
// the station; it never claims more precision than its source has (a fixed grid4 is never sent as grid6).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "position.hpp"
#include "json_mini.hpp"

#include <cmath>
#include <cstdio>
#include <string>

namespace signum {

class PositionService {
public:
	pos::Prec prec = pos::Prec::GRID4;  // what we send (amateur default: a 4-character locator)
	double gps_stale_s = 30;            // a GPS fix older than this is not used

	// --position: "LAT,LON" (decimal degrees) or a locator; "" clears. false: not a position.
	bool set_fixed(const std::string &s)
	{
		if (s.empty()) { fixed_ = false; fixed_text_.clear(); return true; }
		double la = 0, lo = 0;
		std::string g;
		if (!pos::parse(s, la, lo, g)) return false;
		fixed_ = true; flat_ = la; flon_ = lo; fixed_text_ = s;
		fixed_src_ = g.empty() ? pos::Prec::LL5 : g.size() >= 6 ? pos::Prec::GRID6 : pos::Prec::GRID4;
		fixed_grid_ = g;
		return true;
	}
	// --grid alone (no --position, no GPS): shown as our position (the square's centre) but not a source for
	// sending: the locator in soundings stays exactly the one given (as before positions existed).
	void set_legacy_grid(const std::string &g) { legacy_ = g; }
	void gps_enabled(bool on) { gps_on_ = on && !gps_locked_; }
	// Whether gpsd's fix is this station's position (fix 322, owner 2026-12-29: off by default; --position-from-gps,
	// the settings file's position-from-gps, the Configure tab, position_set from_gps). Off: gpsd feeds the panel only.
	bool set_from_gps(bool on) { if (on && gps_locked_) return false; from_gps_ = on; return true; }
	bool from_gps() const { return from_gps_ && !gps_locked_; }
	// --no-gps-position (command line only): never a position from gpsd; set once at start, never cleared
	void gps_lock() { gps_locked_ = true; gps_on_ = false; gmode_ = 0; }
	bool gps_locked() const { return gps_locked_; }
	// The GPS readouts' units (--gps-units, position_set units): "imperial" (mph, ft) or "metric" (km/h, m)
	bool set_units(const std::string &u) { if (u != "imperial" && u != "metric") return false; units_ = u; return true; }
	const std::string &units() const { return units_; }
	void gps_target(const std::string &t) { gps_target_ = t; }   // "HOST:PORT" or "off" (shown in the API/GUI)
	void clear_fixed() { fixed_ = false; fixed_text_.clear(); fixed_grid_.clear(); }
	// A GPS fix (mode: gpsd's TPV mode, 2 = 2D, 3 = 3D); t: the program's monotonic seconds.
	void gps_fix(double lat, double lon, int mode, double t)
	{
		if (mode >= 2 && pos::valid(lat, lon)) { glat_ = lat; glon_ = lon; gmode_ = mode; gt_ = t; }
		else gmode_ = mode;
	}

	struct Now { bool have = false; double lat = 0, lon = 0; std::string source; pos::Prec src_prec = pos::Prec::NONE; bool sends = false; };
	Now now(double t) const
	{
		Now n;
		if (gps_on_ && from_gps() && gmode_ >= 2 && t - gt_ <= gps_stale_s) { n.have = true; n.lat = glat_; n.lon = glon_; n.source = "gps"; n.src_prec = pos::Prec::LL5; n.sends = true; return n; }
		if (fixed_) { n.have = true; n.lat = flat_; n.lon = flon_; n.source = fixed_grid_.empty() ? "fixed" : "fixed-grid"; n.src_prec = fixed_src_; n.sends = true; return n; }
		if (!legacy_.empty() && pos::grid_centre(legacy_, n.lat, n.lon)) { n.have = true; n.source = "grid"; n.src_prec = legacy_.size() >= 6 ? pos::Prec::GRID6 : pos::Prec::GRID4; n.sends = false; return n; }
		n.source = gps_on_ && from_gps() ? "gps-no-fix" : "none";
		return n;
	}
	// The effective precision: the setting, never finer than the source.
	pos::Prec effective(const Now &n) const { return int(prec) < int(n.src_prec) ? prec : n.src_prec; }
	// What we send now (prec NONE: nothing; sends false: the legacy --grid governs).
	pos::Sent sent(const Now &n) const { return n.have && n.sends ? pos::round_for_sending(n.lat, n.lon, effective(n)) : pos::Sent{}; }

	std::string json(double t) const
	{
		const Now n = now(t);
		const pos::Sent s = sent(n);
		char b[160];
		std::string j = "{\"have\":" + std::string(n.have ? "true" : "false") + ",\"source\":" + jsonm::quote(n.source) + ",\"precision\":\"" + pos::prec_name(prec) +
		                "\",\"gps\":" + (gps_on_ ? "true" : "false") + ",\"gpsd\":" + jsonm::quote(gps_target_.empty() ? std::string("off") : gps_target_) + ",\"gps_mode\":" + std::to_string(gmode_) + ",\"gps_locked\":" + (gps_locked_ ? "true" : "false") + ",\"gps_units\":\"" + units_ + "\"" + ",\"from_gps\":" + (from_gps() ? "true" : "false") + ",\"fixed\":" + jsonm::quote(fixed_text_);
		if (n.have) {
			std::snprintf(b, sizeof b, ",\"lat\":%.6f,\"lon\":%.6f,\"grid\":\"%s\"", n.lat, n.lon, pos::to_grid(n.lat, n.lon, 6).c_str());
			j += b;
		}
		j += ",\"sends\":" + std::string(n.have && n.sends ? "true" : "false") + ",\"sent\":";
		if (!s.any()) j += n.have && !n.sends ? "{\"legacy_grid\":" + jsonm::quote(legacy_) + "}" : "null";
		else {
			std::snprintf(b, sizeof b, "{\"precision\":\"%s\",\"lat\":%.5f,\"lon\":%.5f,\"approx_km\":%.4g", pos::prec_name(s.prec), s.lat, s.lon, pos::approx_km(s.prec));
			j += b;
			j += ",\"grid\":" + jsonm::quote(s.grid) + ",\"lat_s\":" + jsonm::quote(s.lat_s) + ",\"lon_s\":" + jsonm::quote(s.lon_s) + "}";
		}
		return j + "}";
	}

private:
	bool fixed_ = false, gps_on_ = false, gps_locked_ = false, from_gps_ = false;
	std::string gps_target_, units_ = "imperial";
	double flat_ = 0, flon_ = 0;
	pos::Prec fixed_src_ = pos::Prec::LL5;
	std::string fixed_text_, fixed_grid_, legacy_;
	double glat_ = 0, glon_ = 0, gt_ = -1e9;
	int gmode_ = 0;
};

}  // namespace signum
