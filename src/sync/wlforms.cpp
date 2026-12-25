// wlforms.cpp: the Winlink Standard Forms: the download, the adapter, the message and XML out, the XML in
// (wlforms.hpp, docs/md/forms.md "Winlink Standard Forms"). Format knowledge from Pat (la5nta/pat, MIT,
// internal/forms/: template.go, builder.go, placeholder.go, date.go, position.go): reimplemented, nothing copied.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "os_compat.hpp"
#include "wlforms.hpp"

#include "checks.hpp"
#include "folder.hpp"
#include "forms.hpp"
#include "gateway.hpp"
#include "mail.hpp"
#include "sha256.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <set>

namespace hfsync {

namespace {

// ---------------------------------------------------------------- small pieces
std::string jq(const std::string &s)   // JSON string: valid UTF-8 as it is, other bytes as \u00XX
{
	std::string o = "\"";
	for (size_t i = 0; i < s.size();) {
		const unsigned char c = (unsigned char)s[i];
		if (c == '"') { o += "\\\""; i++; continue; }
		if (c == '\\') { o += "\\\\"; i++; continue; }
		if (c == '\n') { o += "\\n"; i++; continue; }
		if (c == '\t') { o += "\\t"; i++; continue; }
		if (c < 0x80 && c >= 0x20 && c != 0x7F) { o += char(c); i++; continue; }
		const size_t n = c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
		bool ok = n > 0 && i + n <= s.size();
		for (size_t k = 1; ok && k < n; k++) ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
		if (ok) { o.append(s, i, n); i += n; continue; }
		char b[8];
		std::snprintf(b, sizeof b, "\\u%04x", c);
		o += b;
		i++;
	}
	return o + "\"";
}
std::string lower(std::string s) { for (char &c : s) c = char(std::tolower((unsigned char)c)); return s; }
bool ieq(const std::string &a, const std::string &b) { return lower(a) == lower(b); }
std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && std::isspace((unsigned char)s[a])) a++;
	while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
	return s.substr(a, b - a);
}
// Go's strings.TrimSpace (Pat trims each XML value with it): ASCII white space, U+0085 and U+00A0 too
std::string go_trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	for (;;) {
		if (a < b && std::isspace((unsigned char)s[a])) { a++; continue; }
		if (a + 1 < b && (unsigned char)s[a] == 0xC2 && ((unsigned char)s[a + 1] == 0x85 || (unsigned char)s[a + 1] == 0xA0)) { a += 2; continue; }
		break;
	}
	for (;;) {
		if (b > a && std::isspace((unsigned char)s[b - 1])) { b--; continue; }
		if (b >= a + 2 && (unsigned char)s[b - 2] == 0xC2 && ((unsigned char)s[b - 1] == 0x85 || (unsigned char)s[b - 1] == 0xA0)) { b -= 2; continue; }
		break;
	}
	return s.substr(a, b - a);
}
std::string base_name(const std::string &p) { const size_t s = p.rfind('/'); return s == std::string::npos ? p : p.substr(s + 1); }
std::string dir_name(const std::string &p) { const size_t s = p.rfind('/'); return s == std::string::npos ? "" : p.substr(0, s); }
std::string strip_ext(const std::string &n) { const size_t d = n.rfind('.'); return d == std::string::npos || d == 0 ? n : n.substr(0, d); }
std::string sha_hex(const std::string &s) { Sha256 h; h.update(s); return h.hex(); }
// cut to at most n bytes, never inside a UTF-8 sequence
std::string cut_utf8(const std::string &s, size_t n)
{
	if (s.size() <= n) return s;
	size_t k = n;
	while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
	return s.substr(0, k);
}
std::string collapse_ws(const std::string &s)
{
	std::string o;
	bool sp = false;
	for (char c : s) {
		if (std::isspace((unsigned char)c)) { sp = true; continue; }
		if (sp && !o.empty()) o += ' ';
		sp = false;
		o += c;
	}
	return o;
}
bool utf8_valid(const std::string &s) { return mail_utf8_ok(s); }

// HTML character references (the common named ones and numeric), into UTF-8
void put_utf8(std::string &o, uint32_t cp)
{
	if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
	if (cp < 0x80) o += char(cp);
	else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 0x3F)); }
	else if (cp < 0x10000) { o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
	else { o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 0x3F)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
}
std::string entities(const std::string &s)
{
	static const std::map<std::string, uint32_t> named = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", 0xA0},
	                                                      {"deg", 0xB0}, {"copy", 0xA9}, {"reg", 0xAE}, {"ndash", 0x2013}, {"mdash", 0x2014},
	                                                      {"rsquo", 0x2019}, {"lsquo", 0x2018}, {"rdquo", 0x201D}, {"ldquo", 0x201C}, {"bull", 0x2022},
	                                                      {"frac12", 0xBD}, {"plusmn", 0xB1}, {"times", 0xD7}, {"hellip", 0x2026}};
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] != '&') { o += s[i]; continue; }
		const size_t e = s.find(';', i);
		if (e == std::string::npos || e - i > 10) { o += '&'; continue; }
		const std::string n = s.substr(i + 1, e - i - 1);
		uint32_t cp = 0;
		bool ok = false;
		if (n.size() > 1 && n[0] == '#') {
			char *end = nullptr;
			const long v = (n[1] == 'x' || n[1] == 'X') ? std::strtol(n.c_str() + 2, &end, 16) : std::strtol(n.c_str() + 1, &end, 10);
			ok = end && *end == 0 && v > 0;
			cp = uint32_t(v);
		} else {
			auto it = named.find(n);
			if (it != named.end()) { ok = true; cp = it->second; }
		}
		if (!ok) { o += '&'; continue; }
		put_utf8(o, cp);
		i = e;
	}
	return o;
}

// ---------------------------------------------------------------- insertion tags and placeholders
const char *const TAGS[] = {"MsgSender", "Callsign", "ProgramVersion", "DateTime", "UDateTime", "Date", "UDate", "UDTG", "Time", "UTime",
                            "Day", "UDay", "GPS", "GPSValid", "GPS_DECIMAL", "GPS_SIGNED_DECIMAL", "GridSquare", "Latitude", "Longitude",
                            "GPSLatitude", "GPSLongitude", "InternetAvailable", "MsgIsReply", "MsgIsForward", "MsgIsAcknowledgement", "SeqNum",
                            "FormFolder"};
bool is_tag(const std::string &t) { for (const char *x : TAGS) if (ieq(t, x)) return true; return false; }
// the message variables Winlink Express defines by itself (Pat's defaults; never a field)
const char *const DEFAULT_VARS[] = {"msgsender", "msgto", "msgcc", "msgsubject", "msgbody", "msgp2p", "txtstr", "msgisforward",
                                    "msgisacknowledgement", "msgseqnum", "msgisreply", "msgoriginalbody"};
bool is_default_var(const std::string &lc) { for (const char *x : DEFAULT_VARS) if (lc == x) return true; return false; }

bool name_ch(char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '-'; }
// "<var NAME>" at i: '<', "var" (any case), a space, any white space, the name, any white space, '>' (Pat's form)
bool var_at(const std::string &s, size_t i, std::string &name, size_t &end)
{
	if (s[i] != '<' || i + 5 > s.size() || !ieq(s.substr(i + 1, 3), "var") || s[i + 4] != ' ') return false;
	size_t k = i + 5;
	while (k < s.size() && std::isspace((unsigned char)s[k])) k++;
	const size_t a = k;
	while (k < s.size() && name_ch(s[k])) k++;
	if (k == a) return false;
	name = s.substr(a, k - a);
	while (k < s.size() && std::isspace((unsigned char)s[k])) k++;
	if (k >= s.size() || s[k] != '>') return false;
	end = k + 1;
	return true;
}
// "<TAG>" at i, any white space inside the brackets
bool tag_at(const std::string &s, size_t i, std::string &name, size_t &end)
{
	if (s[i] != '<') return false;
	size_t k = i + 1;
	while (k < s.size() && std::isspace((unsigned char)s[k])) k++;
	const size_t a = k;
	while (k < s.size() && (std::isalnum((unsigned char)s[k]) || s[k] == '_')) k++;
	if (k == a) return false;
	name = s.substr(a, k - a);
	while (k < s.size() && std::isspace((unsigned char)s[k])) k++;
	if (k >= s.size() || s[k] != '>' || !is_tag(name)) return false;
	end = k + 1;
	return true;
}
void collect_vars(const std::string &s, std::vector<std::string> &out, std::set<std::string> &seen)
{
	for (size_t i = 0; i < s.size(); i++) {
		std::string n;
		size_t e;
		if (s[i] == '<' && var_at(s, i, n, e)) { if (seen.insert(lower(n)).second) out.push_back(n); i = e - 1; }
	}
}
// a header keyword as Go's textproto.CanonicalMIMEHeaderKey would compare it: a token, any case
bool header_key(const std::string &line, const char *want, std::string &value)
{
	const size_t c = line.find(':');
	const std::string k = c == std::string::npos ? line : line.substr(0, c);
	if (k.empty()) return false;
	for (char ch : k) if (!(std::isalnum((unsigned char)ch) || std::strchr("!#$%&'*+-.^_`|~", ch))) return false;
	if (!ieq(k, want)) return false;
	value = c == std::string::npos ? "" : line.substr(c + 1);
	return true;
}
// Windows-1252 as UTF-8: 0x80-0x9F are its own characters (dashes, quotes, the euro), not ISO-8859-1's controls
std::string cp1252_utf8(const std::string &s)
{
	static const uint16_t hi[32] = {0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
	                                0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};
	std::string o;
	for (unsigned char c : s) {
		const unsigned u = c < 0x80 ? c : c < 0xA0 ? hi[c - 0x80] : c;
		if (u < 0x80) o += char(u);
		else if (u < 0x800) { o += char(0xC0 | u >> 6); o += char(0x80 | (u & 0x3F)); }
		else { o += char(0xE0 | u >> 12); o += char(0x80 | (u >> 6 & 0x3F)); o += char(0x80 | (u & 0x3F)); }
	}
	return o;
}
std::vector<std::string> lines_of(const std::string &t)
{
	std::vector<std::string> v;
	size_t a = 0;
	while (a <= t.size()) {
		size_t e = t.find('\n', a);
		if (e == std::string::npos) { if (a < t.size()) v.push_back(t.substr(a)); break; }
		std::string l = t.substr(a, e - a);
		if (!l.empty() && l.back() == '\r') l.pop_back();
		v.push_back(l);
		a = e + 1;
	}
	if (!v.empty() && !v.back().empty() && v.back().back() == '\r') v.back().pop_back();
	return v;
}

// ---------------------------------------------------------------- times and positions (Pat's formats)
std::string fmt_tm(const struct tm &t, const char *f) { char b[64]; std::strftime(b, sizeof b, f, &t); return b; }
std::string grid6(double lat, double lon)
{
	lon += 180; lat += 90;
	lon = std::max(0.0, std::min(359.999999, lon));
	lat = std::max(0.0, std::min(179.999999, lat));
	std::string g;
	g += char('A' + int(lon / 20)); g += char('A' + int(lat / 10));
	g += char('0' + int(std::fmod(lon, 20) / 2)); g += char('0' + int(std::fmod(lat, 10)));
	g += char('a' + int(std::fmod(lon, 2) * 12)); g += char('a' + int(std::fmod(lat, 1) * 24));
	return g;
}
std::map<std::string, std::string> tag_values(const WlContext &cx)
{
	std::map<std::string, std::string> m;
	const time_t tt = time_t(cx.t);
	struct tm u, l;
	gmtime_r(&tt, &u);
	localtime_r(&tt, &l);
	m["msgsender"] = cx.call;
	m["callsign"] = cx.call;
	m["programversion"] = cx.program;
	m["datetime"] = fmt_tm(l, "%Y-%m-%d %H:%M:%S");
	m["udatetime"] = fmt_tm(u, "%Y-%m-%d %H:%M:%SZ");
	m["date"] = fmt_tm(l, "%Y-%m-%d");
	m["udate"] = fmt_tm(u, "%Y-%m-%dZ");
	{
		static const char *MON[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
		m["udtg"] = fmt_tm(u, "%d%H%MZ ") + MON[u.tm_mon] + fmt_tm(u, " %Y");
	}
	m["time"] = fmt_tm(l, "%H:%M:%S");
	m["utime"] = fmt_tm(u, "%H:%M:%SZ");
	static const char *DAY[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
	m["day"] = DAY[l.tm_wday];
	m["uday"] = DAY[u.tm_wday];
	char b[96];
	const std::string na = "(Not available)";
	if (cx.have_pos) {
		const double alat = std::fabs(cx.lat), alon = std::fabs(cx.lon);
		const int ld = int(alat), od = int(alon);
		std::snprintf(b, sizeof b, "%02d-%05.2f%c %03d-%05.2f%c", ld, (alat - ld) * 60, cx.lat >= 0 ? 'N' : 'S', od, (alon - od) * 60, cx.lon >= 0 ? 'E' : 'W');
		m["gps"] = b;
		std::snprintf(b, sizeof b, "%.4f%c %.4f%c", alat, cx.lat >= 0 ? 'N' : 'S', alon, cx.lon >= 0 ? 'E' : 'W');
		m["gps_decimal"] = b;
		std::snprintf(b, sizeof b, "%.4f %.4f", cx.lat, cx.lon);
		m["gps_signed_decimal"] = b;
		m["gridsquare"] = cx.grid.empty() ? grid6(cx.lat, cx.lon) : cx.grid;
		m["gpsvalid"] = "YES";
	} else {
		m["gps"] = m["gps_decimal"] = m["gps_signed_decimal"] = na;
		m["gridsquare"] = cx.grid.empty() ? na : cx.grid;
		m["gpsvalid"] = "NO";
	}
	std::snprintf(b, sizeof b, "%.4f", cx.have_pos ? cx.lat : 0.0);
	m["latitude"] = m["gpslatitude"] = b;
	std::snprintf(b, sizeof b, "%.4f", cx.have_pos ? cx.lon : 0.0);
	m["longitude"] = m["gpslongitude"] = b;
	m["internetavailable"] = "NO";
	m["msgisreply"] = "False";
	m["msgisforward"] = "False";
	m["msgisacknowledgement"] = "False";
	std::snprintf(b, sizeof b, "%03ld", cx.seq);
	m["seqnum"] = b;
	m["formfolder"] = "";
	return m;
}
// the insertion tags in a line (<TAG>), as Pat replaces them
std::string put_tags(const std::string &s, const std::map<std::string, std::string> &tv)
{
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		std::string n;
		size_t e;
		if (s[i] == '<' && tag_at(s, i, n, e)) {
			auto it = tv.find(lower(n));
			if (it != tv.end()) { o += it->second; i = e - 1; continue; }
		}
		o += s[i];
	}
	return o;
}
// the variables in a line (<var X>): replaced when defined, else left as written (Pat)
std::string put_vars(const std::string &s, const std::map<std::string, std::string> &vals)
{
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		std::string n;
		size_t e;
		if (s[i] == '<' && var_at(s, i, n, e)) {
			auto it = vals.find(lower(n));
			if (it != vals.end()) { o += it->second; i = e - 1; continue; }
		}
		o += s[i];
	}
	return o;
}
// an HTML value with {TAG} and {var X} in it (Winlink Express fills these in before the form is shown)
std::string put_braces(const std::string &s, const std::map<std::string, std::string> &tv, const std::map<std::string, std::string> &vals)
{
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] == '{') {
			const size_t e = s.find('}', i);
			if (e != std::string::npos) {
				std::string in = trim(s.substr(i + 1, e - i - 1));
				if (in.size() > 4 && ieq(in.substr(0, 4), "var ")) {
					auto it = vals.find(lower(trim(in.substr(4))));
					o += it == vals.end() ? "" : it->second;
					i = e;
					continue;
				}
				auto it = tv.find(lower(in));
				o += it == tv.end() ? "" : it->second;   // (an unknown {name}: Winlink Express's own, empty here)
				i = e;
				continue;
			}
		}
		o += s[i];
	}
	return o;
}
bool has_brace(const std::string &s) { const size_t a = s.find('{'); return a != std::string::npos && s.find('}', a) != std::string::npos; }

// ---------------------------------------------------------------- XML out, as Go's encoding/xml writes it
std::string xml_esc(const std::string &s)
{
	std::string o;
	for (size_t i = 0; i < s.size();) {
		const unsigned char c = (unsigned char)s[i];
		if (c < 0x80) {
			switch (c) {
			case '"': o += "&#34;"; break;
			case '\'': o += "&#39;"; break;
			case '&': o += "&amp;"; break;
			case '<': o += "&lt;"; break;
			case '>': o += "&gt;"; break;
			case '\t': o += "&#x9;"; break;
			case '\n': o += "&#xA;"; break;
			case '\r': o += "&#xD;"; break;
			default: if (c < 0x20) o += "\xEF\xBF\xBD"; else o += char(c);
			}
			i++;
			continue;
		}
		const size_t n = c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
		bool ok = n > 0 && i + n <= s.size();
		for (size_t k = 1; ok && k < n; k++) ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
		if (ok) { o.append(s, i, n); i += n; } else { o += "\xEF\xBF\xBD"; i++; }
	}
	return o;
}
bool xml_name_ok(const std::string &n)
{
	if (n.empty() || !(std::isalpha((unsigned char)n[0]) || n[0] == '_')) return false;
	if (n.size() >= 3 && ieq(n.substr(0, 3), "xml")) return false;
	for (char c : n) if (!(std::isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.')) return false;
	return true;
}

// ---------------------------------------------------------------- HTML scanning (text only, never run)
struct Attrs { std::map<std::string, std::string> v; bool has(const char *k) const { return v.count(k) > 0; } std::string get(const char *k) const { auto it = v.find(k); return it == v.end() ? "" : it->second; } };
// the attributes of a tag from just after its name to '>' (end: the index after '>')
Attrs parse_attrs(const std::string &h, size_t i, size_t &end)
{
	Attrs a;
	while (i < h.size()) {
		while (i < h.size() && (std::isspace((unsigned char)h[i]) || h[i] == '/')) i++;
		if (i >= h.size() || h[i] == '>') { if (i < h.size()) i++; break; }
		size_t k = i;
		while (k < h.size() && !std::isspace((unsigned char)h[k]) && h[k] != '=' && h[k] != '>' && h[k] != '/') k++;
		std::string name = lower(h.substr(i, k - i));
		if (k == i) { i++; continue; }
		i = k;
		while (i < h.size() && std::isspace((unsigned char)h[i])) i++;
		std::string val;
		if (i < h.size() && h[i] == '=') {
			i++;
			while (i < h.size() && std::isspace((unsigned char)h[i])) i++;
			if (i < h.size() && (h[i] == '"' || h[i] == '\'')) {
				const char qch = h[i++];
				const size_t e = h.find(qch, i);
				val = h.substr(i, e == std::string::npos ? std::string::npos : e - i);
				i = e == std::string::npos ? h.size() : e + 1;
			} else {
				const size_t s = i;
				while (i < h.size() && !std::isspace((unsigned char)h[i]) && h[i] != '>') i++;
				val = h.substr(s, i - s);
			}
		}
		if (!a.v.count(name)) a.v[name] = entities(val);
	}
	end = i;
	return a;
}
std::string strip_tags(const std::string &s)
{
	std::string o;
	bool in = false;
	for (char c : s) { if (c == '<') in = true; else if (c == '>') { in = false; o += ' '; } else if (!in) o += c; }
	return collapse_ws(entities(o));
}
size_t find_ci(const std::string &h, const std::string &needle, size_t from)
{
	const std::string n = lower(needle);
	for (size_t i = from; i + n.size() <= h.size(); i++) {
		size_t k = 0;
		while (k < n.size() && std::tolower((unsigned char)h[i + k]) == n[k]) k++;
		if (k == n.size()) return i;
	}
	return std::string::npos;
}
bool style_hidden(const std::string &style)
{
	std::string s;
	for (char c : style) if (!std::isspace((unsigned char)c)) s += char(std::tolower((unsigned char)c));
	return s.find("display:none") != std::string::npos || s.find("visibility:hidden") != std::string::npos;
}

// ---------------------------------------------------------------- the zip reader
uint16_t le16(const std::string &b, size_t i) { return uint16_t((unsigned char)b[i] | ((unsigned char)b[i + 1] << 8)); }
uint32_t le32(const std::string &b, size_t i) { return uint32_t(le16(b, i)) | (uint32_t(le16(b, i + 2)) << 16); }
int64_t dos_time(uint16_t t, uint16_t d)
{
	struct tm g{};
	g.tm_year = ((d >> 9) & 0x7F) + 80;
	g.tm_mon = int((d >> 5) & 0x0F) - 1;
	g.tm_mday = d & 0x1F;
	g.tm_hour = (t >> 11) & 0x1F;
	g.tm_min = (t >> 5) & 0x3F;
	g.tm_sec = (t & 0x1F) * 2;
	if (g.tm_mon < 0 || g.tm_mday < 1) return 0;
	return int64_t(timegm(&g));
}
bool inflate_raw(const std::string &in, size_t usize, std::string &out)
{
	out.assign(usize, '\0');
	z_stream z{};
	if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return false;
	z.next_in = (Bytef *)in.data();
	z.avail_in = uInt(in.size());
	z.next_out = (Bytef *)&out[0];
	z.avail_out = uInt(usize);
	const int rc = usize ? inflate(&z, Z_FINISH) : Z_STREAM_END;
	const bool ok = rc == Z_STREAM_END && z.total_out == usize;
	inflateEnd(&z);
	return ok;
}

// ---------------------------------------------------------------- the files of a set
void rm_tree(const std::string &p)
{
	struct stat st;
	if (::lstat(p.c_str(), &st) != 0) return;
	if (S_ISDIR(st.st_mode)) {
		if (DIR *d = ::opendir(p.c_str())) {
			for (dirent *e; (e = ::readdir(d));) {
				if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
				rm_tree(p + "/" + e->d_name);
			}
			::closedir(d);
		}
		::rmdir(p.c_str());
	} else ::unlink(p.c_str());
}
void list_tree(const std::string &base, const std::string &rel, std::vector<std::string> &out, int depth = 0)
{
	if (depth > 8) return;
	DIR *d = ::opendir((base + (rel.empty() ? "" : "/" + rel)).c_str());
	if (!d) return;
	for (dirent *e; (e = ::readdir(d));) {
		if (e->d_name[0] == '.') continue;
		const std::string r = rel.empty() ? e->d_name : rel + "/" + e->d_name;
		struct stat st;
		if (::lstat((base + "/" + r).c_str(), &st) != 0) continue;
		if (S_ISDIR(st.st_mode)) list_tree(base, r, out, depth + 1);
		else if (S_ISREG(st.st_mode)) out.push_back(r);
	}
	::closedir(d);
	std::sort(out.begin(), out.end());
}

// the Changelog's date for a version ("1.1.23.0<TAB>Nov 23, 2026"): UTC midnight, 0 when not found
int64_t changelog_date(const std::string &log, const std::string &ver)
{
	static const char *MON[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
	for (const std::string &l0 : lines_of(log)) {
		const std::string l = trim(l0);
		if (l.compare(0, ver.size(), ver) != 0 || l.size() <= ver.size() || !std::isspace((unsigned char)l[ver.size()])) continue;
		const std::string rest = lower(trim(l.substr(ver.size())));
		int mon = -1;
		for (int k = 0; k < 12; k++) if (rest.compare(0, 3, MON[k]) == 0) mon = k;
		if (mon < 0) return 0;
		int day = 0, year = 0;
		const size_t sp = rest.find(' ');
		if (sp == std::string::npos || std::sscanf(rest.c_str() + sp, " %d, %d", &day, &year) != 2) return 0;
		struct tm g{};
		g.tm_year = year - 1900; g.tm_mon = mon; g.tm_mday = day;
		if (year < 2000 || day < 1 || day > 31) return 0;
		return int64_t(timegm(&g));
	}
	return 0;
}

}  // namespace

// ================================================================ zip

std::string zip_read(const std::string &z, std::vector<ZipEntry> &out, size_t max_total, size_t max_files)
{
	out.clear();
	if (z.size() < 22) return "not a zip archive (too short)";
	size_t eocd = std::string::npos;
	for (size_t i = z.size() - 22 + 1; i-- > 0 && z.size() - i <= 65557;) if (le32(z, i) == 0x06054b50) { eocd = i; break; }
	if (eocd == std::string::npos) return "not a zip archive (no end of central directory)";
	const uint32_t n = le16(z, eocd + 10), cdsize = le32(z, eocd + 12), cdoff = le32(z, eocd + 16);
	if (cdoff == 0xFFFFFFFFu || n == 0xFFFF) return "a ZIP64 archive (not read)";
	if (size_t(cdoff) + cdsize > z.size()) return "a damaged zip archive (central directory out of range)";
	if (n > max_files) return "too many files in the archive (" + std::to_string(n) + ")";
	size_t p = cdoff, total = 0;
	for (uint32_t k = 0; k < n; k++) {
		if (p + 46 > z.size() || le32(z, p) != 0x02014b50) return "a damaged zip archive (central directory entry " + std::to_string(k) + ")";
		const uint16_t flags = le16(z, p + 8), method = le16(z, p + 10), mt = le16(z, p + 12), md = le16(z, p + 14);
		const uint32_t crc = le32(z, p + 16), csize = le32(z, p + 20), usize = le32(z, p + 24);
		const uint16_t nl = le16(z, p + 28), el = le16(z, p + 30), cl = le16(z, p + 32);
		const uint32_t loff = le32(z, p + 42);
		if (p + 46 + nl > z.size()) return "a damaged zip archive (a name)";
		std::string name = z.substr(p + 46, nl);
		p += 46 + size_t(nl) + el + cl;
		for (char &c : name) if (c == '\\') c = '/';
		if (!(flags & 0x800) && !utf8_valid(name)) name = cp1252_utf8(name);
		if (name.empty() || name.back() == '/') continue;   // (a directory)
		bool bad = name[0] == '/' || name.find(':') != std::string::npos || name.find("//") != std::string::npos;
		for (size_t s = 0, e; !bad && s <= name.size(); s = e + 1) {
			e = name.find('/', s);
			if (e == std::string::npos) e = name.size();
			const std::string part = name.substr(s, e - s);
			if (part == ".." || part == "." || part.empty() || part[0] == '.') bad = true;
		}
		for (unsigned char c : name) if (c < 0x20) bad = true;
		if (bad) continue;                                  // (never written: an unsafe or hidden name)
		if (flags & 1) continue;                            // (encrypted)
		if (method != 0 && method != 8) continue;           // (another compression)
		if (usize > (32u << 20) || total + usize > max_total) return "the archive unpacks to more than " + std::to_string(max_total >> 20) + " MB";
		if (size_t(loff) + 30 > z.size() || le32(z, loff) != 0x04034b50) return "a damaged zip archive (local header of " + name + ")";
		const size_t data = size_t(loff) + 30 + le16(z, loff + 26) + le16(z, loff + 28);
		if (data + csize > z.size()) return "a damaged zip archive (" + name + " cut short)";
		ZipEntry e;
		e.name = name;
		e.mtime = dos_time(mt, md);
		if (method == 0) {
			if (csize != usize) return "a damaged zip archive (" + name + ")";
			e.data = z.substr(data, usize);
		} else if (!inflate_raw(z.substr(data, csize), usize, e.data)) return "a damaged zip archive (" + name + " does not inflate)";
		if (uint32_t(crc32(0L, (const Bytef *)e.data.data(), uInt(e.data.size()))) != crc) return "a damaged zip archive (" + name + ": CRC)";
		total += e.data.size();
		out.push_back(std::move(e));
	}
	return "";
}

// ================================================================ the template

std::string wl_text_utf8(const std::string &raw)
{
	std::string t = raw;
	if (t.size() >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) t.erase(0, 3);
	if (!utf8_valid(t)) t = cp1252_utf8(t);   // (Windows-made files: Winlink Express reads them so)
	return t;
}

WlTemplate wl_parse_template(const std::string &text)
{
	WlTemplate t;
	std::set<std::string> seen;
	bool body = false;
	for (const std::string &l : lines_of(text)) {
		if (body) { collect_vars(l, t.vars, seen); continue; }
		std::string v;
		if (header_key(l, "Msg", v)) { t.is_template = true; body = true; collect_vars(v, t.vars, seen); }
		else if (header_key(l, "Form", v)) {
			t.is_template = true;
			const size_t c = v.find(',');
			t.input = trim(v.substr(0, c));
			t.display = c == std::string::npos ? "" : trim(v.substr(c + 1));
		} else if (header_key(l, "ReplyTemplate", v)) t.reply = trim(v);
		else if (header_key(l, "Subject", v) || header_key(l, "Subj", v)) { t.subject = trim(v); collect_vars(v, t.vars, seen); }
		else if (header_key(l, "To", v)) { t.to = trim(v); collect_vars(v, t.vars, seen); }
		else if (header_key(l, "Cc", v)) { t.cc = trim(v); collect_vars(v, t.vars, seen); }
		else if (header_key(l, "Def", v) || header_key(l, "Define", v)) {
			const size_t e = v.find('=');
			if (e != std::string::npos) t.defs.push_back({trim(v.substr(0, e)), trim(v.substr(e + 1))});
			collect_vars(v, t.vars, seen);
		} else if (header_key(l, "SeqInc", v)) t.seqinc = true;
	}
	return t;
}

// ================================================================ the HTML

void wl_scan_html(const std::string &h, std::map<std::string, WlControl> &ctl, std::vector<std::string> &order)
{
	std::map<std::string, std::string> label_for;   // id -> label text
	std::map<std::string, std::string> id_name;     // lower-case name -> id
	auto add = [&](WlControl c, const std::string &id) {
		if (c.name.empty()) return;
		const std::string k = lower(c.name);
		auto it = ctl.find(k);
		if (it == ctl.end()) { order.push_back(k); if (!id.empty()) id_name[k] = id; ctl[k] = std::move(c); return; }
		WlControl &o = it->second;
		if ((o.type == "radio" || o.type == "checkbox") && o.type == c.type) {   // (a group: one value each)
			for (const std::string &x : c.options) if (std::find(o.options.begin(), o.options.end(), x) == o.options.end()) o.options.push_back(x);
			o.required = o.required || c.required;
		}
		// (another element with the same name: the first one counts, as the browser posts the first value)
	};
	size_t i = 0;
	while (i < h.size()) {
		const size_t lt = h.find('<', i);
		if (lt == std::string::npos) break;
		if (h.compare(lt, 4, "<!--") == 0) { const size_t e = h.find("-->", lt + 4); i = e == std::string::npos ? h.size() : e + 3; continue; }
		size_t k = lt + 1;
		while (k < h.size() && (std::isalnum((unsigned char)h[k]) || h[k] == '!' || h[k] == '/')) k++;
		const std::string tag = lower(h.substr(lt + 1, k - lt - 1));
		if (tag.empty()) { i = lt + 1; continue; }
		size_t end = k;
		Attrs a = parse_attrs(h, k, end);
		if (tag == "script" || tag == "style") {
			const size_t e = find_ci(h, "</" + tag, end);
			i = e == std::string::npos ? h.size() : e + 2;
			continue;
		}
		WlControl c;
		c.name = trim(a.get("name"));
		c.title = a.get("title");
		c.placeholder = a.get("placeholder");
		c.required = a.has("required");
		c.readonly = a.has("readonly");
		c.hidden = a.has("hidden") || style_hidden(a.get("style"));
		if (tag == "label") {
			const size_t e = find_ci(h, "</label", end);
			const std::string txt = strip_tags(h.substr(end, e == std::string::npos ? 0 : e - end));
			if (!a.get("for").empty() && !txt.empty()) label_for[a.get("for")] = txt;
			i = end;
			continue;
		}
		if (tag == "input") {
			std::string t = lower(trim(a.get("type")));
			if (t.empty()) t = "text";
			if (t == "button" || t == "submit" || t == "reset" || t == "file" || t == "image") { i = end; continue; }
			c.value = a.get("value");
			if (t == "hidden") { c.type = "hidden"; c.hidden = true; }
			else if (t == "radio" || t == "checkbox") { c.type = t; c.options.push_back(a.has("value") ? c.value : "on"); }
			else c.type = "text";
			c.maxlength = std::atoi(a.get("maxlength").c_str());
			add(c, a.get("id"));
			i = end;
			continue;
		}
		if (tag == "textarea") {
			const size_t e = find_ci(h, "</textarea", end);
			c.type = "textarea";
			c.value = entities(h.substr(end, e == std::string::npos ? 0 : e - end));
			c.rows = std::atoi(a.get("rows").c_str());
			c.maxlength = std::atoi(a.get("maxlength").c_str());
			add(c, a.get("id"));
			i = e == std::string::npos ? h.size() : e + 2;
			continue;
		}
		if (tag == "select") {
			const size_t e = find_ci(h, "</select", end);
			const std::string in = h.substr(end, e == std::string::npos ? std::string::npos : e - end);
			c.type = "select";
			c.multiple = a.has("multiple");
			size_t j = 0;
			while ((j = find_ci(in, "<option", j)) != std::string::npos) {
				size_t oe = j + 7;
				Attrs oa = parse_attrs(in, oe, oe);
				size_t te = find_ci(in, "<", oe);
				const std::string text = trim(strip_tags(in.substr(oe, te == std::string::npos ? std::string::npos : te - oe)));
				const std::string val = oa.has("value") ? oa.get("value") : text;
				if (!val.empty() && std::find(c.options.begin(), c.options.end(), val) == c.options.end()) c.options.push_back(val);
				j = oe;
			}
			c.js_options = c.options.empty();
			add(c, a.get("id"));
			i = e == std::string::npos ? h.size() : e + 2;
			continue;
		}
		i = end > lt ? end : lt + 1;
	}
	for (auto &kv : ctl) {
		auto it = id_name.find(kv.first);
		if (it != id_name.end() && label_for.count(it->second)) kv.second.label = label_for[it->second];
	}
}

// ================================================================ the adapter

int wl_version_cmp(const std::string &a, const std::string &b)
{
	auto parts = [](const std::string &s) { std::vector<long> v; size_t i = 0; while (i < s.size()) { v.push_back(std::strtol(s.c_str() + i, nullptr, 10)); const size_t d = s.find('.', i); if (d == std::string::npos) break; i = d + 1; } return v; };
	const std::vector<long> x = parts(a), y = parts(b);
	for (size_t i = 0; i < std::max(x.size(), y.size()); i++) {
		const long p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
		if (p != q) return p < q ? -1 : 1;
	}
	return 0;
}

int wl_form_version(const std::string &v)
{
	int a = 0, b = 0, c = 0, d = 0;
	if (std::sscanf(v.c_str(), "%d.%d.%d.%d", &a, &b, &c, &d) < 3 || b < 0 || c < 0 || c > 999) return 0;
	const long n = (long(b) * 1000 + c) * 10 + WL_ADAPTER;
	return n >= 1 && n <= 65535 ? int(n) : 0;
}

namespace {

// the label for a variable from the template's text: what precedes it on its line ("1. Incident Name:"), else the
// line before (a body variable on its own line under "7. Message:")
std::string template_label(const std::vector<std::string> &lines, const std::string &lcvar)
{
	// the body only (from Msg: on): a header's text ("Subject:ICS-213: <var X> - <var Y>", "To:") is not a label
	size_t msg = lines.size();
	for (size_t li = 0; li < lines.size() && msg == lines.size(); li++) if (lower(lines[li]).compare(0, 4, "msg:") == 0) msg = li;
	for (size_t li = msg; li < lines.size(); li++) {
		const std::string &l = li == msg ? lines[li].substr(4) : lines[li];
		for (size_t i = 0; i < l.size(); i++) {
			std::string n;
			size_t e;
			if (l[i] != '<' || !var_at(l, i, n, e) || lower(n) != lcvar) continue;
			// the text before it, back to the previous variable
			size_t from = 0;
			for (size_t k = 0; k < i; k++) { std::string n2; size_t e2; if (l[k] == '<' && var_at(l, k, n2, e2)) { from = e2; k = e2 - 1; } }
			std::string pre = collapse_ws(l.substr(from, i - from));
			while (!pre.empty() && (pre.back() == ':' || pre.back() == ' ' || pre.back() == '-' || pre.back() == '[' || pre.back() == '(')) pre.pop_back();
			std::string t;
			{ std::string tmp = pre; for (size_t k = 0; k < tmp.size(); k++) if (tmp[k] == '<') { const size_t g = tmp.find('>', k); if (g != std::string::npos) { tmp.erase(k, g - k + 1); k--; } } t = collapse_ws(tmp); }
			while (!t.empty() && std::strchr(",;:-.)] ", t[0])) t.erase(0, 1);   // (", Lon" after the previous variable)
			if (t.size() >= 2) return t;
			for (size_t b = li; b-- > msg + 1 && li - b <= 2;) {
				std::string p = collapse_ws(lines[b]);
				if (p.empty()) continue;
				std::vector<std::string> vv; std::set<std::string> ss;
				collect_vars(p, vv, ss);
				if (!vv.empty()) break;
				while (!p.empty() && (p.back() == ':' || p.back() == ' ')) p.pop_back();
				if (p.size() >= 2 && p.find('<') == std::string::npos) return p;
				break;
			}
			return "";
		}
	}
	return "";
}

std::string make_id(const std::string &lcvar, std::set<std::string> &used)
{
	std::string id;
	for (char c : lcvar) id += (std::isalnum((unsigned char)c) && (unsigned char)c < 0x80) ? char(std::tolower((unsigned char)c)) : '_';
	if (id.empty()) id = "f";
	if (id.size() <= 16 && !used.count(id)) { used.insert(id); return id; }
	const std::string h = sha_hex(lcvar).substr(0, 4);
	std::string base = id.substr(0, 11);
	for (int k = 0; k < 100; k++) {
		std::string c = base + "_" + (k ? sha_hex(lcvar + std::to_string(k)).substr(0, 4) : h);
		if (!used.count(c)) { used.insert(c); return c; }
	}
	return id.substr(0, 16);
}

}  // namespace

WlAdapted wl_adapt(const std::string &rel, const std::string &raw, const std::string &name,
                   const std::function<bool(const std::string &, std::string &, std::string &)> &find, const std::string &std_version, int64_t issued)
{
	WlAdapted r;
	r.rel = rel;
	r.name = name;
	std::string text = wl_text_utf8(raw);
	{   // line ends as "\n", one "\r" before each dropped as Pat's line reader does (a stored \r costs 6 bytes in JSON)
		std::string t;
		for (size_t i = 0; i < text.size(); i++) if (!(text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n')) t += text[i];
		if (!t.empty() && t.back() == '\r') t.pop_back();   // (the last line's too)
		text.swap(t);
	}
	const WlTemplate tp = wl_parse_template(text);
	if (!tp.is_template) { r.status = "skipped"; r.notes.push_back("not a template (no Form: or Msg:)"); return r; }
	const int version = wl_form_version(std_version);
	if (!version) { r.status = "failed"; r.notes.push_back("the Standard Forms version \"" + std_version + "\" cannot be numbered"); return r; }
	std::vector<std::string> notes;
	bool approx = false;
	// the input form (read, never run) and the names of the display form and reply template, as Pat resolves them
	std::string html, input_name, display_name, reply_name, found;
	if (!tp.input.empty()) {
		if (find(tp.input, html, found)) input_name = base_name(found);
		else { approx = true; notes.push_back("the input form " + tp.input + " is not in the set: every field is plain text"); html.clear(); }
	}
	std::string dummy;
	if (!tp.display.empty()) { if (find(tp.display, dummy, found)) display_name = base_name(found); else notes.push_back("the display form " + tp.display + " is not in the set: no XML attachment"); }
	if (!tp.reply.empty() && find(tp.reply, dummy, found)) reply_name = base_name(found);
	std::map<std::string, WlControl> ctl;
	std::vector<std::string> order;
	if (!html.empty()) wl_scan_html(wl_text_utf8(html), ctl, order);
	const std::vector<std::string> lines = lines_of(text);

	struct F { std::string id, var, kind, label, help, autov; std::vector<std::string> choices; int max = 0, lines = 1; bool required = false, script = false; };
	std::vector<F> fields;
	std::map<std::string, std::string> fixed, autos;   // lower-case name -> value / value with {TAG}s
	std::set<std::string> used, done;
	std::vector<std::string> script_vars;
	auto field_from = [&](const std::string &var, const WlControl *c) {
		const std::string lc = lower(var);
		F f;
		f.var = var;
		f.kind = "text";
		std::string tl = template_label(lines, lc);
		f.label = c && !c->label.empty() ? c->label : !tl.empty() ? tl : var;
		if (c) {
			std::string help = !c->title.empty() ? c->title : c->placeholder;
			f.help = cut_utf8(collapse_ws(help), 300);
			if (c->type == "select" || c->type == "radio" || c->type == "checkbox") {
				std::vector<std::string> ch;
				bool fits = true;
				for (const std::string &o : c->options) { if (o.size() > 64 || o.empty()) fits = false; else ch.push_back(o); }
				const bool many = c->type == "checkbox" || (c->type == "select" && c->multiple) || (c->type == "radio" && ch.size() == 1);
				if (fits && many && !ch.empty() && ch.size() <= 32) { f.kind = "many"; f.choices = ch; }
				else if (fits && !many && ch.size() >= 2 && ch.size() <= 64) { f.kind = "one"; f.choices = ch; }
				else {
					if (c->js_options) { approx = true; notes.push_back(var + ": its choices are made by the form's script: plain text"); }
					else if (!ch.empty() && f.help.empty()) {
						std::string l;
						for (size_t k = 0; k < ch.size() && l.size() < 200; k++) l += (k ? ", " : "") + ch[k];
						f.help = cut_utf8("the form offers: " + l, 300);
					}
				}
			} else {
				if (c->maxlength > 0 && c->maxlength <= FORM_TEXT_MAX) f.max = c->maxlength;
				if (c->type == "textarea") f.lines = std::max(2, std::min(8, c->rows > 0 ? c->rows : 4));
				if (has_brace(c->value)) f.autov = c->value;
			}
			f.required = c->required && f.kind != "many";
		}
		f.label = collapse_ws(f.label);
		while (!f.label.empty() && std::strchr(",;:-.)] ", f.label[0])) f.label.erase(0, 1);
		f.label = cut_utf8(f.label, 120);
		if (f.label.empty()) f.label = cut_utf8(var, 120);
		f.id = make_id(lc, used);
		return f;
	};
	// 1. every variable of the template, in the message's order
	for (const std::string &var : tp.vars) {
		const std::string lc = lower(var);
		if (!done.insert(lc).second) continue;
		auto it = ctl.find(lc);
		const WlControl *c = it == ctl.end() ? nullptr : &it->second;
		const bool hid = c && (c->hidden || (c->readonly && !c->value.empty()));
		if (is_default_var(lc) && (!c || hid)) continue;                       // (a message variable: filled at send time)
		if (c && hid) {
			if (has_brace(c->value)) { autos[lc] = c->value; continue; }     // (an insertion tag: at send time)
			if (!trim(c->value).empty()) { fixed[lc] = c->value; continue; }  // (a fixed value)
			F f = field_from(var, nullptr);
			f.help = "In Winlink Express the form's script fills this in";
			f.script = true;
			script_vars.push_back(var);
			fields.push_back(f);
			continue;
		}
		if (!c && !html.empty()) { approx = true; notes.push_back(var + ": not in the input form: plain text"); }
		fields.push_back(field_from(var, c));
	}
	if (!script_vars.empty()) {
		approx = true;
		std::string l;
		for (size_t k = 0; k < script_vars.size() && k < 12; k++) l += (k ? ", " : "") + script_vars[k];
		if (script_vars.size() > 12) l += ", ...";
		notes.push_back(std::to_string(script_vars.size()) + " field(s) the form's script fills in (plain text here): " + l);
	}
	// 2. the input form's other controls: they go in the XML (its viewer may show them)
	int skipped_names = 0;
	for (const std::string &lc : order) {
		if (done.count(lc)) continue;
		const WlControl &c = ctl.at(lc);
		if (!xml_name_ok(c.name)) { skipped_names++; continue; }
		done.insert(lc);
		if (c.hidden || (c.readonly && !c.value.empty())) {
			if (has_brace(c.value)) autos[lc] = c.value;
			else fixed[lc] = c.type == "textarea" ? "" : c.value;
			continue;
		}
		if (is_default_var(lc)) continue;
		fields.push_back(field_from(c.name, &c));
	}
	if (skipped_names) notes.push_back(std::to_string(skipped_names) + " input name(s) that cannot be an XML name: left out");
	if (fields.empty()) {   // (every value is fixed or automatic: a form with one note to send)
		F f;
		f.id = make_id("note", used); f.var = "note"; f.kind = "text"; f.label = "Note"; f.lines = 2;
		fields.push_back(f);
	}
	if (int(fields.size()) > FORM_MAX_FIELDS) { r.status = "failed"; r.notes.push_back(std::to_string(fields.size()) + " fields (at most " + std::to_string(FORM_MAX_FIELDS) + ")"); return r; }

	// the definition: one compact JSON object, the same bytes at every station for the same set (its hash names it)
	const std::string file = base_name(rel), folder = dir_name(rel);
	const std::string title = cut_utf8(strip_ext(file), 80);
	std::string desc = "Winlink Standard Forms " + std_version + ": " + rel + ". Adapted by Signum" + (approx ? " (approximate: see the notes)." : ".");
	std::string o = "{\"signum_form\":1,\"name\":" + jq(name) + ",\"version\":" + std::to_string(version) + ",\"title\":" + jq(title) +
	                ",\"description\":" + jq(cut_utf8(desc, 1000)) + ",\"issued\":" + std::to_string((long long)issued) + ",\"origin\":" + jq(WL_ORIGIN) +
	                ",\"class\":4,\"fields\":[";
	for (size_t i = 0; i < fields.size(); i++) {
		const F &f = fields[i];
		o += std::string(i ? "," : "") + "{\"id\":" + jq(f.id) + ",\"kind\":" + jq(f.kind) + ",\"label\":" + jq(f.label);
		if (lower(f.var) != f.id) o += ",\"var\":" + jq(f.var);
		if (!f.help.empty()) o += ",\"help\":" + jq(f.help);
		if (f.required) o += ",\"required\":true";
		if (f.kind == "text" && f.max) o += ",\"max\":" + std::to_string(f.max);
		if (f.kind == "text" && f.lines > 1) o += ",\"lines\":" + std::to_string(f.lines);
		if (!f.choices.empty()) { o += ",\"choices\":["; for (size_t k = 0; k < f.choices.size(); k++) o += (k ? "," : "") + jq(f.choices[k]); o += "]"; }
		if (!f.autov.empty()) o += ",\"auto\":" + jq(f.autov);
		if (f.script) o += ",\"script\":true";
		o += "}";
	}
	o += "],\"winlink\":{\"std\":" + jq(std_version) + ",\"adapter\":" + std::to_string(WL_ADAPTER) + ",\"file\":" + jq(rel) + ",\"folder\":" + jq(folder) +
	     ",\"input\":" + jq(input_name) + ",\"display\":" + jq(display_name) + ",\"reply\":" + jq(reply_name) + ",\"to\":" + jq(tp.to) +
	     ",\"approx\":" + (approx ? "true" : "false") + ",\"notes\":[";
	for (size_t k = 0; k < notes.size() && k < 12; k++) o += (k ? "," : "") + jq(cut_utf8(notes[k], 300));
	o += "],\"fixed\":{";
	bool first = true;
	for (auto &kv : fixed) { o += (first ? "" : ",") + jq(kv.first) + ":" + jq(kv.second); first = false; }
	o += "},\"auto\":{";
	first = true;
	for (auto &kv : autos) { o += (first ? "" : ",") + jq(kv.first) + ":" + jq(kv.second); first = false; }
	o += "},\"template\":" + jq(text) + "}}";
	FormDef d;
	const std::string err = form_parse(o, d);
	if (!err.empty()) { r.status = "failed"; r.notes.push_back("the adapted definition does not check: " + err); return r; }
	r.text = o;
	r.fields = int(fields.size());
	r.status = approx ? "approximate" : "full";
	r.notes = notes;
	return r;
}

WlSetResult wl_adapt_set(const std::map<std::string, std::string> &files, const std::string &version_hint)
{
	WlSetResult s;
	// the set's version and date
	for (auto &kv : files)
		if (ieq(base_name(kv.first), "Standard_Forms_Version.dat")) {
			for (char c : kv.second) if (std::isdigit((unsigned char)c) || c == '.') s.version += c;
			break;
		}
	if (s.version.empty()) s.version = version_hint;
	for (auto &kv : files) if (ieq(base_name(kv.first), "Changelog.txt")) { s.issued = changelog_date(wl_text_utf8(kv.second), s.version); break; }
	// files by name, without case (Pat's map: the last one listed wins a duplicate; sorted here, so the same everywhere)
	std::map<std::string, std::string> by_name;
	for (auto &kv : files) by_name[lower(base_name(kv.first))] = kv.first;
	// names: "wl-" and the template's file name; a clash or a long one gets 4 hex of its path's hash
	std::set<std::string> taken;
	for (auto &kv : files) {
		const std::string &rel = kv.first;
		if (lower(rel).size() < 4 || lower(rel).compare(rel.size() - 4, 4, ".txt") != 0 || ieq(base_name(rel), "Changelog.txt")) continue;
		std::string slug = "wl-";
		for (char c : lower(strip_ext(base_name(rel)))) {
			const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
			if (ok) slug += c; else if (slug.back() != '-') slug += '-';
		}
		while (slug.size() > 3 && slug.back() == '-') slug.pop_back();
		std::string name = slug;
		if (name.size() > 32 || taken.count(name)) name = slug.substr(0, 27) + "-" + sha_hex(rel).substr(0, 4);
		while (name.size() > 32) name.pop_back();
		taken.insert(name);
		const std::string here = dir_name(rel);
		auto find = [&](const std::string &ref0, std::string &data, std::string &found) {
			std::string ref = ref0;
			for (char &c : ref) if (c == '\\') c = '/';
			if (ref.empty() || ref.find("..") != std::string::npos || ref[0] == '/') return false;
			const std::string p = here.empty() ? ref : here + "/" + ref;
			for (const char *ext : {"", ".html", ".0", ".txt"}) {
				auto it = files.find(p + ext);
				if (it != files.end()) { data = it->second; found = it->first; return true; }
			}
			for (const char *ext : {"", ".html", ".0", ".txt"}) {
				auto it = by_name.find(lower(base_name(ref)) + ext);
				if (it != by_name.end()) { data = files.at(it->second); found = it->second; return true; }
			}
			return false;
		};
		WlAdapted a = wl_adapt(rel, kv.second, name, find, s.version, s.issued);
		if (a.status == "full") s.full++;
		else if (a.status == "approximate") s.approx++;
		else if (a.status == "skipped") s.skipped++;
		else s.failed++;
		s.forms.push_back(std::move(a));
	}
	return s;
}

// ================================================================ the message out

bool wl_is_winlink(const FormDef &d) { return d.wl_template && d.origin == WL_ORIGIN; }

std::string wl_render(const FormDef &d, const std::map<std::string, std::string> &answers, const WlContext &cx, WlMessage &out)
{
	out = WlMessage{};
	jsonm::Value v;
	if (!jsonm::parse(d.text, v) || v.kind != jsonm::Value::OBJ) return "the definition is not JSON";
	const jsonm::Value *w = v.get("winlink");
	if (!w || w->kind != jsonm::Value::OBJ || w->str("template").empty()) return "not an adapted Winlink form (no template)";
	std::map<std::string, std::string> tv = tag_values(cx);
	std::map<std::string, std::string> &vals = out.values;
	WlContext cs = cx;   // (SeqInc: / SeqSet: change the number for the lines after them, as Pat's builder does)
	// Winlink Express's own message variables (Pat's defaults), then the form's fixed and automatic values, then the
	// answers (an empty answer with an automatic value takes that)
	vals = {{"msgsender", cx.call}, {"msgto", ""}, {"msgcc", ""}, {"msgsubject", ""}, {"msgbody", ""}, {"msgp2p", ""}, {"txtstr", ""},
	        {"msgisforward", "False"}, {"msgisacknowledgement", "False"}, {"msgseqnum", "0"}, {"msgisreply", "False"}};
	if (const jsonm::Value *f = w->get("fixed")) for (auto &kv : f->o) if (kv.second.kind == jsonm::Value::STR) vals[lower(kv.first)] = kv.second.s;
	std::map<std::string, std::string> pending_auto;
	if (const jsonm::Value *a = w->get("auto")) for (auto &kv : a->o) if (kv.second.kind == jsonm::Value::STR) pending_auto[lower(kv.first)] = kv.second.s;
	const jsonm::Value *fs = v.get("fields");
	std::map<std::string, std::string> field_auto;
	if (fs)
		for (const jsonm::Value &f : fs->a) {
			const std::string id = f.str("id"), var = lower(f.str("var", id));
			auto it = answers.find(id);
			const std::string val = it == answers.end() ? "" : it->second;
			if (val.empty() && !f.str("auto").empty()) field_auto[var] = f.str("auto");
			vals[var] = val;
		}
	for (auto &kv : pending_auto) vals[kv.first] = put_braces(kv.second, tv, vals);
	for (auto &kv : field_auto) vals[kv.first] = put_braces(kv.second, tv, vals);
	vals["msgisreply"] = "False";
	// the template, line by line, as Pat builds the message. The stored template's lines already lost one "\r" each
	// (Pat's line reader drops one before each "\n"; a "\r\r\n" keeps the other): split on "\n" alone here
	const std::string tpl = w->str("template");
	std::vector<std::string> tl;
	for (size_t a = 0; a < tpl.size();) {
		const size_t e = tpl.find('\n', a);
		tl.push_back(tpl.substr(a, e == std::string::npos ? std::string::npos : e - a));
		if (e == std::string::npos) break;
		a = e + 1;
	}
	bool body = false;
	for (const std::string &l0 : tl) {
		const std::string l = put_vars(put_tags(l0, tv), vals);
		if (body) { out.body += l + "\n"; continue; }
		std::string val;
		if (header_key(l, "Msg", val)) { out.body += val; body = true; }
		else if (header_key(l, "SeqInc", val) || header_key(l, "SeqSet", val)) {
			const std::string n = trim(val);
			char *end = nullptr;
			const long x = std::strtol(n.c_str(), &end, 10);
			const bool ok = !n.empty() && end && !*end;
			if (ieq(l.substr(0, 6), "seqset")) cs.seq = ok ? x : 0;
			else cs.seq += n.empty() ? 1 : ok ? x : 0;
			tv = tag_values(cs);
		}
		else if (header_key(l, "Form", val) || header_key(l, "ReplyTemplate", val)) {}
		else if (header_key(l, "Def", val) || header_key(l, "Define", val)) {
			const size_t e = val.find('=');
			if (e != std::string::npos) vals[lower(trim(val.substr(0, e)))] = trim(val.substr(e + 1));
		} else if (header_key(l, "Subject", val) || header_key(l, "Subj", val)) out.subject = go_trim(val);
		else if (header_key(l, "To", val)) out.to = go_trim(val);
		else if (header_key(l, "Cc", val)) out.cc = go_trim(val);
	}
	out.seq = cs.seq;
	// text attachments some forms make (attached_textN / attached_fileN), then the XML when there is a display form
	std::vector<std::string> keys;
	for (auto &kv : vals) if (kv.first.compare(0, 13, "attached_text") == 0) keys.push_back(kv.first);
	for (const std::string &k : keys) {
		if (trim(vals[k]).empty()) continue;   // (empty: no attachment, the keys stay: as Pat)
		std::string nk = "attached_file" + k.substr(13);
		std::string name = trim(vals.count(nk) ? vals[nk] : "");
		if (name.empty() || name.find('/') != std::string::npos) name = "FormData.txt";
		out.extra.push_back({name, vals[k]});
		vals.erase(nk);
		vals.erase(k);
	}
	const std::string display = w->str("display");
	if (!display.empty()) {
		out.xml_name = "RMS_Express_Form_" + strip_ext(display) + ".xml";
		if (out.xml_name.size() > 255) out.xml_name = out.xml_name.substr(17);
		const time_t tt = time_t(cx.t);
		struct tm u;
		gmtime_r(&tt, &u);
		const std::string grid = cx.grid.empty() && cx.have_pos ? grid6(cx.lat, cx.lon) : cx.grid;
		std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<RMS_Express_Form>\n    <form_parameters>\n";
		auto el = [&](const char *ind, const std::string &n, const std::string &val) { x += std::string(ind) + "<" + n + ">" + xml_esc(val) + "</" + n + ">\n"; };
		el("        ", "xml_file_version", "1.0");
		el("        ", "rms_express_version", cx.program);
		el("        ", "submission_datetime", fmt_tm(u, "%Y%m%d%H%M%S"));
		el("        ", "senders_callsign", cx.call);
		el("        ", "grid_square", grid);
		el("        ", "display_form", display);
		el("        ", "reply_template", w->str("reply"));
		x += "    </form_parameters>\n    <variables>\n";
		for (auto &kv : vals) if (xml_name_ok(kv.first)) el("        ", kv.first, go_trim(kv.second));
		x += "    </variables>\n</RMS_Express_Form>";
		out.xml = x;
	}
	return "";
}

// ================================================================ the XML in

bool wl_is_form_xml_name(const std::string &n)
{
	const std::string l = lower(base_name(n));
	return l.size() > 21 && l.compare(0, 17, "rms_express_form_") == 0 && l.compare(l.size() - 4, 4, ".xml") == 0;
}

bool wl_xml_parse(const std::string &xml0, WlXml &out, std::string &err)
{
	out = WlXml{};
	std::string x = wl_text_utf8(xml0);
	if (x.size() > (4u << 20)) { err = "larger than 4 MB"; return false; }
	size_t i = 0;
	// a tiny reader: elements, text (entities, CDATA), comments and processing instructions skipped; attributes ignored
	struct Node { std::string name, text; std::vector<Node> kids; };
	std::function<bool(Node &, int)> elem = [&](Node &n, int depth) -> bool {
		if (depth > 16) { err = "nested too deeply"; return false; }
		// at '<' of a start tag
		size_t k = i + 1;
		while (k < x.size() && !std::isspace((unsigned char)x[k]) && x[k] != '>' && x[k] != '/') k++;
		n.name = x.substr(i + 1, k - i - 1);
		const size_t gt = x.find('>', k);
		if (gt == std::string::npos) { err = "cut short in <" + n.name + ">"; return false; }
		if (x[gt - 1] == '/') { i = gt + 1; return true; }   // <empty/>
		i = gt + 1;
		for (;;) {
			const size_t lt = x.find('<', i);
			if (lt == std::string::npos) { err = "</" + n.name + "> missing"; return false; }
			n.text += entities(x.substr(i, lt - i));
			i = lt;
			if (x.compare(i, 4, "<!--") == 0) { const size_t e = x.find("-->", i); if (e == std::string::npos) { err = "an open comment"; return false; } i = e + 3; continue; }
			if (x.compare(i, 9, "<![CDATA[") == 0) { const size_t e = x.find("]]>", i); if (e == std::string::npos) { err = "an open CDATA"; return false; } n.text += x.substr(i + 9, e - i - 9); i = e + 3; continue; }
			if (x.compare(i, 2, "<?") == 0) { const size_t e = x.find("?>", i); if (e == std::string::npos) { err = "an open <?"; return false; } i = e + 2; continue; }
			if (x.compare(i, 2, "</") == 0) {
				const size_t e = x.find('>', i);
				if (e == std::string::npos || trim(x.substr(i + 2, e - i - 2)) != n.name) { err = "</" + n.name + "> expected"; return false; }
				i = e + 1;
				return true;
			}
			Node c;
			if (!elem(c, depth + 1)) return false;
			n.kids.push_back(std::move(c));
		}
	};
	for (;;) {
		const size_t lt = x.find('<', i);
		if (lt == std::string::npos) { err = "no RMS_Express_Form element"; return false; }
		i = lt;
		if (x.compare(i, 2, "<?") == 0) { const size_t e = x.find("?>", i); if (e == std::string::npos) { err = "an open <?"; return false; } i = e + 2; continue; }
		if (x.compare(i, 4, "<!--") == 0) { const size_t e = x.find("-->", i); if (e == std::string::npos) { err = "an open comment"; return false; } i = e + 3; continue; }
		if (x.compare(i, 2, "<!") == 0) { const size_t e = x.find('>', i); if (e == std::string::npos) { err = "an open <!"; return false; } i = e + 1; continue; }
		break;
	}
	Node root;
	if (!elem(root, 0)) return false;
	if (root.name != "RMS_Express_Form") { err = "the root element is <" + root.name + ">, not <RMS_Express_Form>"; return false; }
	for (const Node &c : root.kids) {
		if (c.name == "form_parameters") for (const Node &p : c.kids) out.params[lower(p.name)] = p.text;
		else if (c.name == "variables") for (const Node &p : c.kids) out.vars.push_back({p.name, p.text});
	}
	return true;
}

// ================================================================ Update Forms

struct WlUpdateJob {
	std::mutex m;
	bool done = false, collected = false;
	std::string step = "starting";
	std::string status;                  // the final status (JSON)
	WlSetResult res;
	bool have_res = false;
};

WlUpdater::WlUpdater(std::string d) : dir(std::move(d))
{
	fetch = [](const std::string &url, const std::string &file, size_t max) -> std::string {
		std::string out, err;
		const int rc = run_curl({"curl", "-sS", "-f", "-L", "--proto", "=http,https", "--max-time", "300", "--max-filesize", std::to_string(max),
		                         "-A", "signum-forms", "-o", file, url}, "", out, err, 320);
		if (rc != 0) return trim(err).empty() ? "curl exit " + std::to_string(rc) : trim(err);
		return "";
	};
}
WlUpdater::~WlUpdater()
{
	if (th_.joinable()) th_.detach();   // (the job holds its own state: a download finishing late writes only under dir)
}
bool WlUpdater::running() const
{
	std::lock_guard<std::mutex> g(m_);
	if (!job_) return false;
	std::lock_guard<std::mutex> g2(job_->m);
	return !job_->done;
}
std::string WlUpdater::installed_version() const
{
	std::string s;
	jsonm::Value v;
	if (LimitsStore::slurp(dir + "/state.json", s) && jsonm::parse(s, v)) return v.str("installed");
	return "";
}
void WlUpdater::save_state(const std::string &json) const { LimitsStore::write_file(dir + "/state.json", json + "\n"); }
std::string WlUpdater::status_json() const
{
	{
		std::lock_guard<std::mutex> g(m_);
		if (job_) {
			std::lock_guard<std::mutex> g2(job_->m);
			if (!job_->done) return "{\"state\":\"running\",\"step\":" + jq(job_->step) + ",\"installed\":" + jq(installed_version()) + "}";
		}
	}
	std::string s;
	jsonm::Value v;
	if (LimitsStore::slurp(dir + "/state.json", s) && jsonm::parse(s, v) && v.kind == jsonm::Value::OBJ) { while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back(); return s; }
	return "{\"state\":\"none\",\"installed\":\"\"}";
}
std::vector<std::string> WlUpdater::files() const { std::vector<std::string> v; list_tree(dir + "/files", "", v); return v; }
bool WlUpdater::file(const std::string &rel, std::string &data) const
{
	if (rel.empty() || rel.find("..") != std::string::npos || rel[0] == '/') return false;
	return LimitsStore::slurp(dir + "/files/" + rel, data);
}
long WlUpdater::next_seq(int inc)
{
	std::lock_guard<std::mutex> g(m_);
	std::string s;
	long n = 0;
	if (LimitsStore::slurp(dir + "/seq", s)) n = std::atol(s.c_str());
	if (inc) { n += inc; LimitsStore::write_file(dir + "/seq", std::to_string(n) + "\n"); }
	return n;
}

namespace {
std::string status_of(const std::string &state, const std::string &version, const std::string &previous, const std::string &url, const WlSetResult *r,
                      const std::string &error, int64_t when)
{
	std::string o = "{\"state\":" + jq(state) + ",\"installed\":" + jq(state == "done" || state == "current" ? version : previous) +
	                ",\"latest\":" + jq(version) + ",\"previous\":" + jq(previous) + ",\"url\":" + jq(url) + ",\"last_update\":" + std::to_string((long long)when) +
	                ",\"error\":" + jq(error);
	if (r) {
		o += ",\"issued\":" + std::to_string((long long)r->issued) + ",\"full\":" + std::to_string(r->full) + ",\"approximate\":" + std::to_string(r->approx) +
		     ",\"failed\":" + std::to_string(r->failed) + ",\"skipped\":" + std::to_string(r->skipped) + ",\"problems\":[";
		int n = 0;
		for (const WlAdapted &a : r->forms) {
			if (a.status != "failed" || n >= 30) continue;
			o += (n++ ? "," : "") + jq(a.rel + ": " + (a.notes.empty() ? std::string("failed") : a.notes[0]));
		}
		o += "]";
	}
	return o + "}";
}
std::string read_set(const std::string &base, std::map<std::string, std::string> &files)
{
	std::vector<std::string> v;
	list_tree(base, "", v);
	for (const std::string &r : v) {
		std::string d;
		if (LimitsStore::slurp(base + "/" + r, d)) files[r] = d;
	}
	return files.empty() ? "no Standard Forms installed here (Update Forms first)" : "";
}
}  // namespace

std::string WlUpdater::readapt(WlSetResult &res)
{
	std::map<std::string, std::string> files;
	const std::string e = read_set(dir + "/files", files);
	if (!e.empty()) return e;
	res = wl_adapt_set(files, installed_version());
	return "";
}

std::string WlUpdater::start(const std::string &url0, bool force)
{
	std::lock_guard<std::mutex> g(m_);
	if (job_) {
		std::lock_guard<std::mutex> g2(job_->m);
		if (!job_->done) return "an update is already running";
	}
	if (th_.joinable()) th_.join();
	auto job = std::make_shared<WlUpdateJob>();
	job_ = job;
	const std::string url = url0.empty() ? WL_LATEST_URL : url0, d = dir, previous = installed_version();
	auto fetch_fn = fetch;
	th_ = std::thread([job, url, d, previous, force, fetch_fn] {
		auto step = [&](const std::string &s) { std::lock_guard<std::mutex> g(job->m); job->step = s; };
		auto finish = [&](const std::string &status, WlSetResult *r) {
			std::lock_guard<std::mutex> g(job->m);
			job->status = status;
			if (r) { job->res = std::move(*r); job->have_res = true; }
			job->done = true;
		};
		const int64_t t0 = int64_t(::time(nullptr));
		Folder::mkpath(d);
		step("asking " + url + " for the latest version");
		const std::string lj = d + "/latest.json";
		std::string e = fetch_fn(url, lj, 1 << 16);
		std::string body;
		jsonm::Value v;
		if (e.empty() && (!LimitsStore::slurp(lj, body) || !jsonm::parse(body, v) || v.kind != jsonm::Value::OBJ)) e = "the answer from " + url + " is not JSON";
		::unlink(lj.c_str());
		const std::string ver = e.empty() ? v.str("version") : "", zurl = e.empty() ? v.str("archive_url") : "";
		if (e.empty()) {
			bool ok = !ver.empty() && ver.size() < 32;
			for (char c : ver) ok = ok && (std::isdigit((unsigned char)c) || c == '.');
			if (!ok) e = "the latest version is not a version number: \"" + ver + "\"";
			else if (zurl.compare(0, 8, "https://") != 0 && zurl.compare(0, 7, "http://") != 0) e = "the archive is not an http(s) address: \"" + zurl + "\"";
		}
		if (!e.empty()) { finish(status_of("failed", ver, previous, url, nullptr, e, t0), nullptr); return; }
		if (!force && !previous.empty() && wl_version_cmp(previous, ver) >= 0) {
			finish(status_of("current", previous, previous, zurl, nullptr, "", t0), nullptr);
			return;
		}
		step("downloading Standard Forms " + ver);
		const std::string zf = d + "/download.zip";
		e = fetch_fn(zurl, zf, 40u << 20);
		std::string zip;
		if (e.empty() && !LimitsStore::slurp(zf, zip)) e = "the download is missing";
		::unlink(zf.c_str());
		std::vector<ZipEntry> ents;
		if (e.empty()) { step("unpacking"); e = zip_read(zip, ents); }
		zip.clear();
		std::map<std::string, std::string> files;
		if (e.empty()) {
			// the archive may put everything in one top folder: the set is what is under it
			for (ZipEntry &x : ents) files[x.name] = std::move(x.data);
			if (files.empty()) e = "the archive is empty";
		}
		if (e.empty()) {
			const std::string nd = d + "/files.new";
			rm_tree(nd);
			for (auto &kv : files) {
				const std::string p = nd + "/" + kv.first;
				Folder::mkpath(p.substr(0, p.rfind('/')));
				if (!LimitsStore::write_file(p, kv.second)) { e = "cannot write " + p; break; }
			}
			if (e.empty()) {
				rm_tree(d + "/files.old");
				os::rename((d + "/files").c_str(), (d + "/files.old").c_str());
				if (os::rename(nd.c_str(), (d + "/files").c_str()) != 0) { e = "cannot install " + nd; os::rename((d + "/files.old").c_str(), (d + "/files").c_str()); }
				rm_tree(d + "/files.old");
			}
		}
		if (!e.empty()) { finish(status_of("failed", ver, previous, zurl, nullptr, e, t0), nullptr); return; }
		step("adapting the forms");
		WlSetResult r = wl_adapt_set(files, ver);
		const std::string st = status_of("done", r.version.empty() ? ver : r.version, previous, zurl, &r, "", t0);
		finish(st, &r);
	});
	return "";
}

bool WlUpdater::collect(WlSetResult &res, std::string &status)
{
	std::lock_guard<std::mutex> g(m_);
	if (!job_) return false;
	std::lock_guard<std::mutex> g2(job_->m);
	if (!job_->done || job_->collected) return false;
	job_->collected = true;
	status = job_->status;
	if (job_->have_res) res = std::move(job_->res);
	// the state kept: the last attempt; a failed one keeps the installed version
	save_state(status);
	return true;
}

}  // namespace hfsync
