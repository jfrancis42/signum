// position.hpp: positions in decimal degrees and Maidenhead locators, and the precision a station SENDS its own
// position at (docs/md/position.md): none, grid4, grid6, ll2, ll3, ll4, ll5 (exact = ll5). Rounding happens here,
// before anything leaves the station. Decimal degrees everywhere (never degrees-minutes-seconds). Pure.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace signum {
namespace pos {

enum class Prec { NONE, GRID4, GRID6, LL2, LL3, LL4, LL5 };
inline const char *prec_name(Prec p)
{
	switch (p) {
	case Prec::NONE: return "none";
	case Prec::GRID4: return "grid4";
	case Prec::GRID6: return "grid6";
	case Prec::LL2: return "ll2";
	case Prec::LL3: return "ll3";
	case Prec::LL4: return "ll4";
	default: return "ll5";
	}
}
inline bool parse_prec(const std::string &s, Prec &p)
{
	if (s == "none") p = Prec::NONE; else if (s == "grid4") p = Prec::GRID4; else if (s == "grid6") p = Prec::GRID6; else if (s == "ll2") p = Prec::LL2;
	else if (s == "ll3") p = Prec::LL3; else if (s == "ll4") p = Prec::LL4; else if (s == "ll5" || s == "exact") p = Prec::LL5;
	else return false;
	return true;
}
inline bool is_grid(Prec p) { return p == Prec::GRID4 || p == Prec::GRID6; }
inline bool is_ll(Prec p) { return p == Prec::LL2 || p == Prec::LL3 || p == Prec::LL4 || p == Prec::LL5; }
inline int ll_decimals(Prec p) { return p == Prec::LL2 ? 2 : p == Prec::LL3 ? 3 : p == Prec::LL4 ? 4 : 5; }

inline bool valid(double lat, double lon) { return std::isfinite(lat) && std::isfinite(lon) && lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180; }

// The Maidenhead locator of a position, 2, 4, 6 or 8 characters.
inline std::string to_grid(double lat, double lon, int chars)
{
	if (!valid(lat, lon)) return "";
	double x = lon + 180.0, y = lat + 90.0;
	if (x >= 360.0) x = 359.999999;
	if (y >= 180.0) y = 179.999999;
	std::string g;
	g += char('A' + int(x / 20)); g += char('A' + int(y / 10));
	if (chars >= 4) { x = std::fmod(x, 20.0); y = std::fmod(y, 10.0); g += char('0' + int(x / 2)); g += char('0' + int(y / 1)); }
	if (chars >= 6) { x = std::fmod(x, 2.0); y = std::fmod(y, 1.0); g += char('A' + int(x * 12)); g += char('A' + int(y * 24)); }
	if (chars >= 8) { x = std::fmod(x, 2.0 / 12); y = std::fmod(y, 1.0 / 24); g += char('0' + int(x * 120)); g += char('0' + int(y * 240)); }
	return g;
}
// A locator (2/4/6/8 characters, any case) -> its square's south-west corner and size, degrees. false: not a locator.
inline bool grid_box(std::string g, double &lat0, double &lon0, double &dlat, double &dlon)
{
	for (auto &c : g) c = char(std::toupper(static_cast<unsigned char>(c)));
	const size_t n = g.size();
	if (n != 2 && n != 4 && n != 6 && n != 8) return false;
	if (g[0] < 'A' || g[0] > 'R' || g[1] < 'A' || g[1] > 'R') return false;
	lon0 = (g[0] - 'A') * 20.0 - 180.0; lat0 = (g[1] - 'A') * 10.0 - 90.0; dlon = 20; dlat = 10;
	if (n >= 4) { if (g[2] < '0' || g[2] > '9' || g[3] < '0' || g[3] > '9') return false; lon0 += (g[2] - '0') * 2.0; lat0 += (g[3] - '0') * 1.0; dlon = 2; dlat = 1; }
	if (n >= 6) { if (g[4] < 'A' || g[4] > 'X' || g[5] < 'A' || g[5] > 'X') return false; lon0 += (g[4] - 'A') * (2.0 / 24); lat0 += (g[5] - 'A') * (1.0 / 24); dlon = 2.0 / 24; dlat = 1.0 / 24; }
	if (n >= 8) { if (g[6] < '0' || g[6] > '9' || g[7] < '0' || g[7] > '9') return false; lon0 += (g[6] - '0') * (2.0 / 240); lat0 += (g[7] - '0') * (1.0 / 240); dlon = 2.0 / 240; dlat = 1.0 / 240; }
	return true;
}
inline bool grid_centre(const std::string &g, double &lat, double &lon)
{
	double a, b, da, db;
	if (!grid_box(g, a, b, da, db)) return false;
	lat = a + da / 2; lon = b + db / 2;
	return true;
}

// A position as the user writes it: "LAT,LON" (decimal degrees, south and west negative) or a locator.
// grid: set when it was a locator (the position is then its centre, approximate).
inline bool parse(const std::string &s0, double &lat, double &lon, std::string &grid)
{
	std::string s;
	for (char c : s0) if (c != ' ') s += c;
	grid.clear();
	const size_t c = s.find(',');
	if (c == std::string::npos) {
		if (!grid_centre(s, lat, lon)) return false;
		grid = s;
		for (auto &x : grid) x = char(std::toupper(static_cast<unsigned char>(x)));
		return true;
	}
	char *e1 = nullptr, *e2 = nullptr;
	const std::string a = s.substr(0, c), b = s.substr(c + 1);
	lat = std::strtod(a.c_str(), &e1);
	lon = std::strtod(b.c_str(), &e2);
	if (a.empty() || b.empty() || *e1 || *e2) return false;
	return valid(lat, lon);
}

// What a station sends of its position at precision p: the rounded values and how they read.
struct Sent {
	Prec prec = Prec::NONE;
	std::string grid;                 // grid4/grid6: the locator
	double lat = 0, lon = 0;          // ll*: rounded; grid*: the square's centre
	std::string lat_s, lon_s;         // ll*: as sent ("+39.53", "-104.77")
	bool any() const { return prec != Prec::NONE; }
};
inline std::string fixed(double v, int dec, bool plus)
{
	char b[32];
	std::snprintf(b, sizeof b, plus ? "%+.*f" : "%.*f", dec, v);
	std::string s = b;
	if (s == "-0" || s.compare(0, 3, "-0.") == 0) { bool zero = true; for (char c : s.substr(1)) if (c != '0' && c != '.') zero = false; if (zero) s[0] = '+'; }
	return s;
}
inline Sent round_for_sending(double lat, double lon, Prec p)
{
	Sent o;
	if (!valid(lat, lon) || p == Prec::NONE) return o;
	o.prec = p;
	if (is_grid(p)) {
		o.grid = to_grid(lat, lon, p == Prec::GRID4 ? 4 : 6);
		grid_centre(o.grid, o.lat, o.lon);
		return o;
	}
	const int d = ll_decimals(p);
	const double m = std::pow(10.0, d);
	o.lat = std::round(lat * m) / m;
	o.lon = std::round(lon * m) / m;
	o.lat_s = fixed(o.lat, d, true);
	o.lon_s = fixed(o.lon, d, true);
	return o;
}
// The uncertainty of a sent position, roughly, in km (for the map and the API).
inline double approx_km(Prec p)
{
	switch (p) {
	case Prec::GRID4: return 110;
	case Prec::GRID6: return 5;
	case Prec::LL2: return 1.1;
	case Prec::LL3: return 0.11;
	case Prec::LL4: return 0.011;
	case Prec::LL5: return 0.0011;
	default: return -1;
	}
}

}  // namespace pos
}  // namespace signum
