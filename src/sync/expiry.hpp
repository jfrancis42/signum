// expiry.hpp: a bundle's lifetime as a person writes it (docs/md/bundles.md "Expiry"): `expire = DURATION|DATE|never`
// in a .signum-dest file, `expire=` and `renew=` on a .signum-priority line, the Messages tab's Expires field and the
// API's `expire`. Resolved once, at the source, into the bundle header's `expires`: relays need no rules.
//
//   DURATION  a number and a unit, several in a row: 90s, 30m (or 30min), 23h, 7d, 2w, 1d12h (60 s to a year)
//   DATE      UTC: 2026-12-31, 2026-12-31T18:00, 2026-12-31 18:00:30, optionally ending in Z (a date alone: 00:00Z)
//   never     kept until delivered or cancelled. In the header: the lifetime BUNDLE_NEVER_LIFE (format 2's largest
//             lifetime value, 2^40; a station that does not know "never" reads it as 34,800 years: the same thing)
//   renew=N   the file is replaced every N: it expires after N less a day (less N/7 when N is under a week), and the
//             next one supersedes it (docs/md/bundles.md "Expiry")
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

namespace hfsync {

constexpr int64_t BUNDLE_NEVER_LIFE = (int64_t(1) << 40) - 1;   // expires - created of a bundle that never expires
constexpr int64_t BUNDLE_TTL_NEVER = -1;                         // a ttl (Bundles::submit, make): never
constexpr int64_t EXPIRE_MIN_S = 60, EXPIRE_MAX_S = 366 * 86400; // a duration or what is left to a date: 60 s to a year
inline bool bundle_never(int64_t created, int64_t expires) { return expires - created >= BUNDLE_NEVER_LIFE; }

// A renewed file's lifetime: N less a day, or less N/7 for N under a week (renew=7d: 6 days; renew=1d: 20.6 h).
inline int64_t renew_life(int64_t n) { return n - std::min<int64_t>(86400, n / 7); }

struct ExpireSpec {
	enum Kind { NONE, DURATION, DATE, NEVER } kind = NONE;
	int64_t secs = 0;      // DURATION
	int64_t at = 0;        // DATE: UTC seconds
	int64_t renew = 0;     // renew=N (seconds; 0 = none)
	std::string text;      // as written ("expire=23h renew=7d"), for status lines
	bool set() const { return kind != NONE || renew > 0; }
};

inline std::string expire_lower(std::string s)
{
	for (char &c : s) c = char(std::tolower((unsigned char)c));
	return s;
}

// "1d12h", "90s", "30min", "2w": seconds. A bare number is refused (a unit is always needed: is 30 minutes or days?).
inline bool parse_duration(const std::string &v0, int64_t &secs, std::string &why)
{
	const std::string v = expire_lower(v0);
	secs = 0;
	size_t i = 0;
	if (v.empty()) { why = "an empty duration"; return false; }
	while (i < v.size()) {
		if (!std::isdigit((unsigned char)v[i])) { why = "a duration is a number and a unit (90s, 30m, 23h, 7d, 2w): " + v0; return false; }
		int64_t n = 0;
		while (i < v.size() && std::isdigit((unsigned char)v[i])) {
			n = n * 10 + (v[i++] - '0');
			if (n > 100000000) { why = "a duration too long: " + v0; return false; }
		}
		size_t j = i;
		while (j < v.size() && std::isalpha((unsigned char)v[j])) j++;
		const std::string u = v.substr(i, j - i);
		i = j;
		int64_t k = 0;
		if (u == "s" || u == "sec") k = 1;
		else if (u == "m" || u == "min") k = 60;
		else if (u == "h") k = 3600;
		else if (u == "d") k = 86400;
		else if (u == "w") k = 7 * 86400;
		else { why = u.empty() ? "a duration needs a unit (s, m, h, d or w): " + v0 : "unknown unit " + u + " (s, m, h, d or w): " + v0; return false; }
		secs += n * k;
		if (secs > 100 * 366 * 86400LL) { why = "a duration too long: " + v0; return false; }
	}
	return true;
}

// UTC: YYYY-MM-DD, then optionally T or a space and HH:MM[:SS], then optionally Z.
inline bool parse_date(const std::string &v0, int64_t &at, std::string &why)
{
	std::string v = v0;
	if (!v.empty() && (v.back() == 'Z' || v.back() == 'z')) v.pop_back();
	int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0;
	char sep = 0;
	int n = 0;
	const int k = std::sscanf(v.c_str(), "%4d-%2d-%2d%n", &Y, &M, &D, &n);
	bool ok = k == 3 && n == 10;
	if (ok && size_t(n) < v.size()) {
		sep = v[size_t(n)];
		int n2 = 0, n3 = 0;
		ok = (sep == 'T' || sep == 't' || sep == ' ') && std::sscanf(v.c_str() + n + 1, "%2d:%2d%n", &h, &m, &n2) == 2 && n2 == 5;
		if (ok && size_t(n + 1 + n2) < v.size()) ok = std::sscanf(v.c_str() + n + 1 + n2, ":%2d%n", &s, &n3) == 1 && n3 == 3 && size_t(n + 1 + n2 + n3) == v.size();
	}
	if (!ok || M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || m > 59 || s > 59 || Y < 2026 || Y > 2160) {
		why = "a date is UTC, YYYY-MM-DD or YYYY-MM-DDTHH:MM[:SS][Z]: " + v0;
		return false;
	}
	struct tm t {};
	t.tm_year = Y - 1900;
	t.tm_mon = M - 1;
	t.tm_mday = D;
	t.tm_hour = h;
	t.tm_min = m;
	t.tm_sec = s;
	at = int64_t(timegm(&t));
	struct tm back;
	const time_t tt = time_t(at);
	gmtime_r(&tt, &back);
	if (back.tm_mday != D) { why = "no such date: " + v0; return false; }
	return true;
}

// One value of expire=: never, a duration or a date (a date has a '-' after 4 digits).
inline bool parse_expire(const std::string &v0, ExpireSpec &e, std::string &why)
{
	std::string v = v0;
	while (!v.empty() && std::isspace((unsigned char)v.back())) v.pop_back();
	while (!v.empty() && std::isspace((unsigned char)v.front())) v.erase(0, 1);
	if (expire_lower(v) == "never") { e.kind = ExpireSpec::NEVER; return true; }
	if (v.size() >= 10 && v[4] == '-') {
		if (!parse_date(v, e.at, why)) return false;
		e.kind = ExpireSpec::DATE;
		return true;
	}
	if (!parse_duration(v, e.secs, why)) return false;
	if (e.secs < EXPIRE_MIN_S || e.secs > EXPIRE_MAX_S) { why = "expire: 60 s to a year (" + v0 + "; longer: never)"; return false; }
	e.kind = ExpireSpec::DURATION;
	return true;
}

inline bool parse_renew(const std::string &v, ExpireSpec &e, std::string &why)
{
	int64_t n = 0;
	if (!parse_duration(v, n, why)) return false;
	if (n < 3600 || n > EXPIRE_MAX_S) { why = "renew: 1 h to a year (" + v + ")"; return false; }
	e.renew = n;
	return true;
}

// A setting "expire=X" / "renew=N" (or "expire = X") into e. false + why for a bad value. k: the key.
inline bool expire_setting(const std::string &k, const std::string &v, ExpireSpec &e, std::string &why)
{
	const bool ok = k == "expire" ? parse_expire(v, e, why) : k == "renew" ? parse_renew(v, e, why) : (why = "unknown setting " + k, false);
	if (ok) e.text += (e.text.empty() ? "" : " ") + k + "=" + v;
	return ok;
}

// The ttl for a new bundle made now (Bundles::make): BUNDLE_TTL_NEVER, 0 (the class's lifetime) or seconds. With renew
// and expire both, the earlier end. "" = fine, else why it cannot be sent (a date passed, or under a minute away).
inline std::string expire_ttl(const ExpireSpec &e, double now, int64_t &ttl)
{
	ttl = 0;
	if (e.kind == ExpireSpec::NEVER) ttl = BUNDLE_TTL_NEVER;
	else if (e.kind == ExpireSpec::DURATION) ttl = e.secs;
	else if (e.kind == ExpireSpec::DATE) {
		const int64_t left = e.at - int64_t(now);
		if (left < EXPIRE_MIN_S) {
			char b[40];
			const time_t tt = time_t(e.at);
			struct tm g;
			gmtime_r(&tt, &g);
			std::strftime(b, sizeof b, "%Y-%m-%d %H:%MZ", &g);
			return std::string("its expiry date has passed (") + b + "): not sent";
		}
		if (left > EXPIRE_MAX_S) return "its expiry date is more than a year away (use never)";
		ttl = left;
	}
	if (e.renew > 0) {
		const int64_t r = renew_life(e.renew);
		if (ttl == 0 || ttl == BUNDLE_TTL_NEVER || r < ttl) ttl = r;
	}
	return "";
}

}  // namespace hfsync
