// nodes.cpp: node records and labels (nodes.hpp, docs/md/nodes.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "nodes.hpp"
#include "route.hpp"
#include "checks.hpp"
#include "folder.hpp"
#include "sha256.hpp"
#include "signing.hpp"
#include "../sched/lqa.hpp"
#include "../sched/schedule.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "os_compat.hpp"
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hfsync {

namespace {

// JSON strings: byte for byte (what is signed or stored: 0x80-0xFF as they are), or escaped for the GUI (always valid text)
std::string qb(const std::string &s)
{
	std::string o = "\"";
	for (char ch : s) {
		const unsigned char c = (unsigned char)ch;
		if (c == '"') o += "\\\"";
		else if (c == '\\') o += "\\\\";
		else if (c < 0x20 || c == 0x7F) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
		else o += char(c);
	}
	return o + "\"";
}
std::string q(const std::string &s) { return jsonm::quote(s); }
std::string i64(int64_t v) { return std::to_string((long long)v); }
std::string up(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
bool slurp(const std::string &p, std::string &out) { return LimitsStore::slurp(p, out); }
bool put_file(const std::string &p, const std::string &d) { return LimitsStore::write_file(p, d); }
bool exists(const std::string &p) { struct stat st; return ::stat(p.c_str(), &st) == 0; }
bool ends_with(const std::string &s, const std::string &e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
std::string sha_hex(const std::string &d) { Sha256 s; s.update(d); return s.hex(); }
std::vector<std::string> ls(const std::string &d, bool dirs)
{
	std::vector<std::string> v;
	DIR *dd = ::opendir(d.c_str());
	if (!dd) return v;
	for (dirent *e; (e = ::readdir(dd));) {
		const std::string n = e->d_name;
		if (n == "." || n == "..") continue;
		struct stat st;
		if (::lstat((d + "/" + n).c_str(), &st) != 0) continue;
		if (dirs ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)) v.push_back(n);
	}
	::closedir(dd);
	std::sort(v.begin(), v.end());
	return v;
}
std::string fmt_utc(double t)
{
	char b[40];
	const time_t tt = time_t(t);
	struct tm g;
	gmtime_r(&tt, &g);
	std::strftime(b, sizeof b, "%Y-%m-%d %H:%M UTC", &g);
	return b;
}
std::string strs_json(const std::vector<std::string> &v, bool bytes)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + (bytes ? qb(v[i]) : q(v[i]));
	return j + "]";
}
std::vector<std::string> strs(const jsonm::Value *v)
{
	std::vector<std::string> o;
	if (v && v->kind == jsonm::Value::ARR) for (auto &x : v->a) if (x.kind == jsonm::Value::STR) o.push_back(x.s);
	return o;
}
bool call_ok(const std::string &c)
{
	if (c.empty() || c.size() > 16) return false;
	for (char x : c) if (!(std::isupper((unsigned char)x) || std::isdigit((unsigned char)x) || x == '/' || x == '-')) return false;
	return true;
}
bool label_ok(const std::string &l)
{
	if (l.empty() || l.size() > 32) return false;
	for (char c : l) if (!(std::isupper((unsigned char)c) || std::isdigit((unsigned char)c) || c == '-' || c == '_')) return false;
	return true;
}
std::string norm_label(std::string l)
{
	while (!l.empty() && std::isspace((unsigned char)l.back())) l.pop_back();
	size_t a = 0;
	while (a < l.size() && std::isspace((unsigned char)l[a])) a++;
	l = up(l.substr(a));
	if (!l.empty() && l[0] == '@') l = l.substr(1);
	return label_ok(l) ? l : std::string();
}
bool sig_from_b64(const std::string &s, ed25519::Sig &g)
{
	std::string b;
	if (!b64_decode(s, b) || b.size() != 64) return false;
	std::memcpy(g.data(), b.data(), 64);
	return true;
}
std::string sig_b64(const ed25519::Sig &g) { return b64_encode(g.data(), g.size()); }
bool random_seed(ed25519::Seed &s) { return os::random_bytes(s.data(), s.size()); }
constexpr double kSkew = 600;                  // a record issued further ahead of our clock than this is refused
constexpr double kMaxLife = 400 * 86400.0;     // and one valid longer than this
constexpr double kRevokeLife = 365 * 86400.0;  // a revocation floods this long
const char *kKeyHeader = "signum-node-key 1";

}  // namespace

// ---------------------------------------------------------------- small formats

std::string b64_encode(const uint8_t *p, size_t n)
{
	static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string o;
	for (size_t i = 0; i < n; i += 3) {
		const uint32_t v = (uint32_t(p[i]) << 16) | (i + 1 < n ? uint32_t(p[i + 1]) << 8 : 0) | (i + 2 < n ? uint32_t(p[i + 2]) : 0);
		o += t[(v >> 18) & 63];
		o += t[(v >> 12) & 63];
		o += i + 1 < n ? t[(v >> 6) & 63] : '=';
		o += i + 2 < n ? t[v & 63] : '=';
	}
	return o;
}
bool b64_decode(const std::string &s, std::string &out)
{
	auto val = [](char c) { return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1; };
	out.clear();
	if (s.size() % 4) return false;
	for (size_t i = 0; i < s.size(); i += 4) {
		int v[4];
		int pad = 0;
		for (int k = 0; k < 4; k++) {
			const char c = s[i + size_t(k)];
			if (c == '=' && i + 4 == s.size() && k >= 2) { v[k] = 0; pad++; continue; }
			if (pad) return false;
			v[k] = val(c);
			if (v[k] < 0) return false;
		}
		const uint32_t x = (uint32_t(v[0]) << 18) | (uint32_t(v[1]) << 12) | (uint32_t(v[2]) << 6) | uint32_t(v[3]);
		out += char((x >> 16) & 0xFF);
		if (pad < 2) out += char((x >> 8) & 0xFF);
		if (pad < 1) out += char(x & 0xFF);
	}
	return true;
}
std::string key_b64(const ed25519::Pub &k) { return b64_encode(k.data(), k.size()); }
bool key_from_b64(const std::string &s, ed25519::Pub &k)
{
	std::string b;
	if (!b64_decode(s, b) || b.size() != 32) return false;
	std::memcpy(k.data(), b.data(), 32);
	return true;
}
std::string key_fingerprint(const ed25519::Pub &k)
{
	const std::string h = sha_hex(std::string(reinterpret_cast<const char *>(k.data()), k.size()));
	std::string o;
	for (int i = 0; i < 16; i += 4) { if (i) o += ' '; o += up(h.substr(size_t(i), 4)); }
	return o;
}
std::string node_file_name(const std::string &call)
{
	std::string n = call;
	for (char &c : n) if (c == '/') c = '_';
	return n;
}

// ---------------------------------------------------------------- grants

std::string NodeGrant::covered() const
{
	return "signum-grant-v1\n" + label + "\n" + call + "\n" + holder + "\n" + (group ? "group" : "anycast") + "\n" + i64(exp);
}
std::string NodeGrant::json() const
{
	return "{\"l\":" + qb(label) + ",\"c\":" + qb(call) + ",\"k\":" + qb(holder) + ",\"by\":" + qb(by) + (group ? ",\"g\":1" : "") + ",\"e\":" + i64(exp) +
	       ",\"sig\":" + qb(sig) + "}";
}
bool NodeGrant::from_json(const jsonm::Value &v)
{
	if (v.kind != jsonm::Value::OBJ) return false;
	label = v.str("l");
	call = v.str("c");
	holder = v.str("k");
	by = v.str("by");
	group = v.num("g") != 0;
	exp = int64_t(v.num("e"));
	sig = v.str("sig");
	return label_ok(label) && call_ok(call) && !holder.empty() && !by.empty() && !sig.empty();
}
bool NodeGrant::valid(int64_t now) const
{
	if (exp <= now) return false;
	ed25519::Pub k;
	ed25519::Sig g;
	return key_from_b64(by, k) && sig_from_b64(sig, g) && ed25519::verify(k, covered(), g);
}

// ---------------------------------------------------------------- the watch plan (nodes.md "The watch plan")

namespace {
std::string khz_text(double k) { char b[32]; std::snprintf(b, sizeof b, "%.10g", k); return b; }
std::string hhmm(int m) { char b[16]; std::snprintf(b, sizeof b, "%02d:%02d", m / 60, m % 60); return b; }
bool watch_word_ok(const std::string &s, size_t max)   // a transport or mode as typed: plain, no spaces
{
	if (s.empty() || s.size() > max) return false;
	for (unsigned char c : s) if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
	return true;
}
}  // namespace

std::string NodeWatch::days_text() const
{
	signum::sched::Days d;
	if (date >= 0) { d.kind = signum::sched::Days::DATE; d.date = date; }
	else if ((mask & 0x7F) != 0x7F) { d.kind = signum::sched::Days::WEEKDAYS; d.mask = mask & 0x7F; }
	return d.text();
}

std::string NodeWatch::json() const
{
	std::string j = "{\"t\":" + qb(tr);
	if (khz > 0) j += ",\"f\":" + khz_text(khz);
	if (!mode.empty()) j += ",\"m\":" + qb(mode);
	if (bw > 0) j += ",\"bw\":" + std::to_string(bw);
	if (from) j += ",\"s\":" + std::to_string(from);
	if (to != 1440) j += ",\"e\":" + std::to_string(to);
	if (date >= 0) j += ",\"d\":" + qb(days_text());
	else if ((mask & 0x7F) != 0x7F) j += ",\"d\":" + std::to_string(mask & 0x7F);
	if (!listen) j += ",\"l\":0";
	if (src) j += ",\"o\":\"" + std::string(1, src) + "\"";
	return j + "}";
}

bool NodeWatch::from_json(const jsonm::Value &v)
{
	*this = NodeWatch();
	if (v.kind != jsonm::Value::OBJ) return false;
	tr = v.str("t");
	if (tr.empty() || tr.size() > 32) return false;
	khz = v.num("f");
	if (!(khz >= 0 && khz < 1e9)) return false;
	mode = v.str("m");
	if (mode.size() > 32) return false;
	const double b = v.num("bw");
	if (!(b >= 0 && b <= 1e6)) return false;
	bw = int(b);
	const double s = v.has("s") ? v.num("s") : 0, e = v.has("e") ? v.num("e") : 1440;
	if (!(s >= 0 && s < 1440 && e > 0 && e <= 1440) || s == e) return false;
	from = int(s);
	to = int(e);
	if (const jsonm::Value *d = v.get("d")) {
		if (d->kind == jsonm::Value::NUM) {
			if (!(d->n >= 1 && d->n <= 127)) return false;
			mask = unsigned(d->n);
		} else if (d->kind == jsonm::Value::STR) {
			signum::sched::Days x;
			if (!signum::sched::Days::parse(d->s, x) || x.kind != signum::sched::Days::DATE) return false;
			date = x.date;
		} else return false;   // (a form of days this build does not know: the entry is skipped, the record kept)
	}
	if (const jsonm::Value *l = v.get("l")) listen = l->kind == jsonm::Value::BOOL ? l->b : l->n != 0;
	const std::string o = v.str("o");
	if (o == "s" || o == "x" || o == "m") src = o[0];
	return true;
}

std::string NodeWatch::text() const
{
	std::string t = tr + " " + khz_text(khz) + " " + hhmm(from) + "-" + hhmm(to) + " " + days_text();
	if (!mode.empty()) t += " mode=" + mode;
	if (bw > 0) t += " bw=" + std::to_string(bw);
	if (!listen) t += " nolisten";
	return t;
}

std::string NodeWatch::key() const { NodeWatch w = *this; w.src = 0; return w.json(); }

bool NodeWatch::active_at(int64_t t) const
{
	const int64_t day = signum::sched::floor_div(t, 86400);
	const int m = int((t - day * 86400) / 60);
	auto on = [&](int64_t d) { return date >= 0 ? d == date : ((mask >> signum::sched::weekday(d)) & 1u) != 0; };
	if (from < to) return on(day) && m >= from && m < to;
	return (on(day) && m >= from) || (on(day - 1) && m < to);   // past midnight: it began the day before
}

std::string watch_parse(const std::string &line, NodeWatch &w)
{
	w = NodeWatch();
	w.src = 'm';
	std::vector<std::string> t;
	for (size_t a = 0; a < line.size();) {
		while (a < line.size() && std::isspace((unsigned char)line[a])) a++;
		size_t b = a;
		while (b < line.size() && !std::isspace((unsigned char)line[b])) b++;
		if (b > a) t.push_back(line.substr(a, b - a));
		a = b;
	}
	if (t.size() < 2) return "\"" + line + "\": TRANSPORT KHZ [HH:MM-HH:MM] [DAYS] [mode=MODE] [bw=HZ] [listen|nolisten]";
	for (char &c : t[0]) c = char(std::tolower((unsigned char)c));
	if (!watch_word_ok(t[0], 24)) return "\"" + t[0] + "\" is not a transport name (signum-hf, vara-hf, vara-fm, ardop, ax25-1200, ...)";
	w.tr = t[0];
	char *end = nullptr;
	w.khz = std::strtod(t[1].c_str(), &end);
	if (end == t[1].c_str() || *end || !(w.khz >= 0 && w.khz < 1e9)) return "\"" + t[1] + "\" is not a frequency in kHz (0: none, or not known)";
	bool have_t = false, have_d = false, have_l = false;
	for (size_t i = 2; i < t.size(); i++) {
		const std::string &x = t[i];
		std::string lx = x;
		for (char &c : lx) c = char(std::tolower((unsigned char)c));
		const size_t dash = x.find('-');
		if (lx == "listen" || lx == "nolisten") {
			if (have_l) return "listen or nolisten twice";
			have_l = true;
			w.listen = lx == "listen";
		} else if (lx.compare(0, 5, "mode=") == 0) {
			std::string m = x.substr(5);
			const size_t c = m.find(':');
			if (c != std::string::npos) {
				const std::string p = m.substr(c + 1);
				m = m.substr(0, c);
				w.bw = std::atoi(p.c_str());
				if (p.empty() || p.find_first_not_of("0123456789") != std::string::npos || w.bw <= 0 || w.bw > 200000) return "\"" + x + "\": the passband after : is in Hz";
			}
			if (!watch_word_ok(m, 16)) return "\"" + x + "\": mode=MODE, a Hamlib mode (PKTUSB, FM, USB)";
			w.mode = signum::sched::upper(m);
		} else if (lx.compare(0, 3, "bw=") == 0) {
			const std::string p = x.substr(3);
			w.bw = std::atoi(p.c_str());
			if (p.empty() || p.find_first_not_of("0123456789") != std::string::npos || w.bw <= 0 || w.bw > 200000) return "\"" + x + "\": bw=HZ (1-200000)";
		} else if (dash != std::string::npos && x.find(':') != std::string::npos && x.find(':') < dash) {
			if (have_t) return "two times of day";
			have_t = true;
			const int a = signum::sched::parse_hms(x.substr(0, dash)), b = signum::sched::parse_hms(x.substr(dash + 1), true);
			if (a < 0 || b < 0 || a % 60 || b % 60) return "\"" + x + "\": HH:MM-HH:MM, UTC (24:00 = the end of the day; the end before the start: past midnight)";
			if (a == b) return "\"" + x + "\": the start and the end are the same (00:00-24:00 is all day)";
			w.from = a / 60;
			w.to = b / 60;
		} else {
			signum::sched::Days d;
			if (have_d || !signum::sched::Days::parse(lx, d)) return "\"" + x + "\": not a time (HH:MM-HH:MM), days (daily, mon,wed, weekdays, YYYY-MM-DD), mode=, bw= or listen/nolisten";
			have_d = true;
			if (d.kind == signum::sched::Days::DATE) w.date = d.date;
			else if (d.kind == signum::sched::Days::WEEKDAYS) w.mask = d.mask;
		}
	}
	return "";
}

// ---------------------------------------------------------------- the body and the envelope

std::string NodeBody::rotation_covered(const std::string &call, const ed25519::Pub &new_key)
{
	return "signum-node-rotate-v1\n" + call + "\n" + key_b64(new_key);
}

std::string NodeBody::json() const
{
	std::string j = "{\"v\":" + std::to_string(v) + ",\"c\":" + qb(call) + ",\"k\":" + qb(key_b64(key));
	if (!net.empty()) j += ",\"net\":" + qb(net);   // (training only: a real record's bytes are unchanged)
	if (!fl_json.empty()) j += ",\"fl\":" + fl_json;   // (the network flavor: compatibility.md)
	if (revoked) return j + ",\"rev\":1" + (why.empty() ? std::string() : ",\"why\":" + qb(why)) + "}";
	char b[160];
	if (has_pos) {
		std::snprintf(b, sizeof b, ",\"pos\":{\"lat\":%.5f,\"lon\":%.5f", lat, lon);
		j += b;
		if (!prec.empty()) j += ",\"p\":" + qb(prec);
		if (!grid.empty()) j += ",\"g\":" + qb(grid);
		j += "}";
	}
	if (!labels.empty()) {
		j += ",\"l\":[";
		for (size_t i = 0; i < labels.size(); i++) j += (i ? "," : "") + std::string("{\"n\":") + qb(labels[i].name) + (labels[i].group ? ",\"g\":1" : "") + "}";
		j += "]";
	}
	if (!grants.empty()) {
		j += ",\"gr\":[";
		for (size_t i = 0; i < grants.size(); i++) j += (i ? "," : "") + grants[i].json();
		j += "]";
	}
	if (!links.empty()) {
		j += ",\"n\":[";
		for (size_t i = 0; i < links.size(); i++) {
			const NodeLink &l = links[i];
			j += (i ? "," : "") + std::string("{\"p\":") + qb(l.peer) + ",\"t\":" + qb(l.tr);
			if (!l.ch.empty()) j += ",\"ch\":" + qb(l.ch);
			if (l.bps > 0) { std::snprintf(b, sizeof b, ",\"bps\":%.0f,\"at\":%lld", l.bps, (long long)l.at); j += b; }
			if (l.hours) j += ",\"h\":" + std::to_string(l.hours);
			if (l.last > 0) j += ",\"ls\":" + std::to_string((long long)l.last);
			if (l.q >= 0) j += ",\"q\":" + std::to_string(int(std::lround(l.q * 100)));
			j += "}";
		}
		j += "]";
	}
	if (!services.empty()) j += ",\"svc\":" + strs_json(services, true);
	if (store >= 0) j += ",\"st\":" + std::to_string(store);
	if (has_prev) j += ",\"prev\":" + qb(key_b64(prev)) + ",\"psig\":" + qb(sig_b64(prev_sig));
	if (!reach.empty()) {
		j += ",\"r\":{";
		bool f = true;
		auto add = [&](const char *k, const std::string &v) { j += (f ? "\"" : ",\"") + std::string(k) + "\":" + v; f = false; };
		if (!reach.tk.empty()) add("tk", qb(reach.tk));
		if (!reach.a.empty()) add("a", strs_json(reach.a, true));
		if (!reach.l.empty()) add("l", strs_json(reach.l, true));
		if (!reach.ro.empty()) add("ro", qb(reach.ro));
		if (!reach.via.empty()) add("via", strs_json(reach.via, true));
		j += "}";
	}
	if (has_op && op_signed) j += ",\"op\":{\"c\":" + qb(op_call) + ",\"k\":" + qb(key_b64(op_key)) + ",\"s\":" + qb(sig_b64(op_sig)) + "}";
	else if (has_op) j += ",\"op\":{\"c\":" + qb(op_call) + "}";   // (unsigned: the claim alone, signing.hpp)
	if (!home.empty()) j += ",\"home\":" + qb(home) + ",\"hs\":" + i64(home_t);
	if (!po.empty()) j += ",\"po\":" + strs_json(po, true) + ",\"pot\":" + i64(po_t);   // (post offices: postoffice.md)
	if (has_pof) j += ",\"pof\":" + pof.json();
	if (!watch.empty()) {   // (the watch plan: left out when empty, so a record without one is byte for byte as before)
		j += ",\"w\":[";
		for (size_t i = 0; i < watch.size() && i < NODE_WATCH_MAX; i++) j += (i ? "," : "") + watch[i].json();
		j += "]";
	}
	// areas (routing.md "Areas and the backbone"): left out when none, so a record without an area is as before
	if (!area.empty()) j += ",\"ar\":" + qb(area) + (bb ? ",\"bb\":1" : "");
	if (!kd.empty()) j += ",\"kd\":" + qb(kd);   // (fixed/portable/mobile: left out when not said, so a record without it is as before)
	return j + "}";
}

std::string NodeBody::op_covered(const std::string &node, const ed25519::Pub &node_key)
{
	return "signum-node-op-v1\n" + node + "\n" + key_b64(node_key);
}

bool NodeBody::from_json(const std::string &bytes, std::string &err)
{
	jsonm::Value v;
	if (!jsonm::parse(bytes, v) || v.kind != jsonm::Value::OBJ) { err = "the body is not JSON"; return false; }
	*this = NodeBody();
	this->v = int(v.num("v", 1));
	call = v.str("c");
	if (!call_ok(call)) { err = "the body's call sign is missing or not valid"; return false; }
	if (!key_from_b64(v.str("k"), key)) { err = "the body has no node key"; return false; }
	revoked = v.num("rev") != 0;
	why = v.str("why");
	net = v.str("net");
	// the network flavor (compatibility.md): absent = the baseline (a build before it was carried). Only read here;
	// Nodes::take() judges it (a record of another flavor is refused there, and listed). The bytes are kept as they came.
	flavor = signum::flavor::parse(v.get("fl"));
	if (const jsonm::Value *p = v.get("pos")) {
		if (p->kind == jsonm::Value::OBJ && p->get("lat") && p->get("lon")) {
			has_pos = true;
			lat = p->num("lat");
			lon = p->num("lon");
			prec = p->str("p");
			grid = p->str("g");
			if (!(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180)) has_pos = false;
		}
	}
	if (const jsonm::Value *a = v.get("l"); a && a->kind == jsonm::Value::ARR) {
		if (a->a.size() > 32) { err = "more than 32 labels"; return false; }
		for (const auto &x : a->a) {
			NodeLabel l;
			l.name = x.kind == jsonm::Value::STR ? x.s : x.str("n");
			l.group = x.kind == jsonm::Value::OBJ && x.num("g") != 0;
			if (label_ok(l.name)) labels.push_back(l);
		}
	}
	if (const jsonm::Value *a = v.get("gr"); a && a->kind == jsonm::Value::ARR) {
		if (a->a.size() > 16) { err = "more than 16 grants"; return false; }
		for (const auto &x : a->a) { NodeGrant g; if (g.from_json(x)) grants.push_back(g); }
	}
	if (const jsonm::Value *a = v.get("n"); a && a->kind == jsonm::Value::ARR) {
		if (a->a.size() > 64) { err = "more than 64 links"; return false; }
		for (const auto &x : a->a) {
			NodeLink l;
			l.peer = x.str("p");
			l.tr = x.str("t", "signum");
			l.ch = x.str("ch");
			l.bps = x.num("bps");
			l.at = int64_t(x.num("at"));
			l.hours = uint32_t(x.num("h")) & 0xFFFFFFu;
			l.last = int64_t(x.num("ls"));
			l.q = x.get("q") ? std::min(1.0, std::max(0.0, x.num("q") / 100.0)) : -1;
			if (call_ok(l.peer)) links.push_back(l);
		}
	}
	services = strs(v.get("svc"));
	if (services.size() > 32) { err = "more than 32 services"; return false; }
	store = int(v.num("st", -1));
	if (v.has("prev")) {
		has_prev = key_from_b64(v.str("prev"), prev) && sig_from_b64(v.str("psig"), prev_sig);
		if (!has_prev) { err = "a key rotation that cannot be read"; return false; }
	}
	if (const jsonm::Value *r = v.get("r"); r && r->kind == jsonm::Value::OBJ) {
		// what does not check is left out (never the whole record: the rest of it is still good)
		std::string kb;
		const std::string tk = r->str("tk");
		if (b64_decode(tk, kb) && kb.size() == 32) reach.tk = tk;
		for (const std::string &a : strs(r->get("a"))) if (reach.a.size() < 8 && signum::transport::reach_addr_ok(a)) reach.a.push_back(a);
		// (LAN addresses: an addition of 3.0.0-pre5; a build before it ignores the key and passes the record on as it came)
		for (const std::string &a : strs(r->get("l"))) if (reach.l.size() < 8 && signum::transport::reach_addr_ok(a)) reach.l.push_back(a);
		if (signum::transport::reach_addr_ok(r->str("ro"))) reach.ro = r->str("ro");
		for (const std::string &c : strs(r->get("via"))) if (reach.via.size() < 4 && call_ok(c)) reach.via.push_back(c);
	}
	if (const jsonm::Value *o = v.get("op"); o && o->kind == jsonm::Value::OBJ) {
		// (one that does not read is left out: the node is then simply not proven to be its call's)
		// (an unsigned statement, from a build without signing: the call alone, a claim nothing proves)
		op_call = o->str("c");
		op_signed = o->has("k") || o->has("s");
		has_op = call_ok(op_call) && (!op_signed || (key_from_b64(o->str("k"), op_key) && sig_from_b64(o->str("s"), op_sig)));
		if (!has_op) { op_call.clear(); op_signed = false; }
	}
	home = v.str("home");
	if (!call_ok(home)) home.clear();
	home_t = int64_t(v.num("hs"));
	// post offices (postoffice.md): a name that does not read is left out, never the record
	for (const std::string &x : strs(v.get("po"))) if (call_ok(x) && po.size() < size_t(PO_MAX) && std::find(po.begin(), po.end(), x) == po.end()) po.push_back(x);
	po_t = int64_t(v.num("pot"));
	if (const jsonm::Value *o = v.get("pof"); o && o->kind == jsonm::Value::OBJ) has_pof = pof.from_json(*o);
	// the watch plan: an entry that does not read is skipped, and what is past NODE_WATCH_MAX is not read; never the
	// record (its bytes, every entry and unknown key in them, are kept and passed on as they came)
	if (const jsonm::Value *a = v.get("w"); a && a->kind == jsonm::Value::ARR)
		for (const auto &x : a->a) {
			if (watch.size() >= NODE_WATCH_MAX) break;
			NodeWatch w;
			if (w.from_json(x)) watch.push_back(w);
		}
	// areas: a name that does not read is no area (the record is kept, and floods as a record without one would)
	area = area_norm(v.str("ar"));
	bb = !area.empty() && v.num("bb") != 0;
	// how it is operated: lower-case letters, each once; one this build does not know is kept (never the record)
	for (const char c : v.str("kd")) if (c >= 'a' && c <= 'z' && kd.find(c) == std::string::npos && kd.size() < 8) kd += c;
	return true;
}

std::string NodeEnv::json() const
{
	return "{\"v\":" + std::to_string(v) + ",\"c\":" + qb(call) + ",\"s\":" + i64(seq) + ",\"i\":" + i64(iss) + ",\"e\":" + i64(exp) + ",\"b\":" + qb(body) +
	       (net.empty() ? std::string() : ",\"net\":" + qb(net)) + "}";
}

bool NodeEnv::from_json(const std::string &bytes, std::string &err)
{
	jsonm::Value v;
	if (!jsonm::parse(bytes, v) || v.kind != jsonm::Value::OBJ) { err = "the envelope is not JSON"; return false; }
	this->v = int(v.num("v", 1));
	call = v.str("c");
	seq = int64_t(v.num("s", -1));
	iss = int64_t(v.num("i"));
	exp = int64_t(v.num("e"));
	body = v.str("b");
	net = v.str("net");
	if (!call_ok(call)) { err = "the envelope's call sign is missing or not valid"; return false; }
	if (seq < 0 || body.size() != 32) { err = "the envelope has no sequence number or body hash"; return false; }
	return true;
}

std::string NodeRecord::encode(bool whole) const
{
	std::string o = NODE_MAGIC;
	o += char(NODE_FORMAT);
	o += char((whole ? NODE_FULL : NODE_RENEWAL) | (is_signed ? 0 : NODE_UNSIGNED));
	o += char((env_bytes.size() >> 8) & 0xFF);
	o += char(env_bytes.size() & 0xFF);
	o += env_bytes;
	if (whole) {
		const uint32_t n = uint32_t(body_bytes.size());
		o += char((n >> 24) & 0xFF); o += char((n >> 16) & 0xFF); o += char((n >> 8) & 0xFF); o += char(n & 0xFF);
		o += body_bytes;
	}
	if (is_signed) o.append(reinterpret_cast<const char *>(sig.data()), sig.size());
	return o;
}

bool NodeRecord::decode(const std::string &b, NodeRecord &r, std::string &err)
{
	r = NodeRecord();
	if (b.size() > NODE_MAX_BYTES) { err = "larger than " + std::to_string(NODE_MAX_BYTES) + " bytes"; return false; }
	if (b.size() < 8 || b.compare(0, 4, NODE_MAGIC) != 0) { err = "not a node record"; return false; }
	if (const std::string w = signum::flavor::check(signum::flavor::Fmt::NodeFile, (unsigned char)b[4]); !w.empty()) { err = w; return false; }
	const int kind = (unsigned char)b[5] & ~NODE_UNSIGNED;
	r.is_signed = !((unsigned char)b[5] & NODE_UNSIGNED);
	if (kind != NODE_FULL && kind != NODE_RENEWAL) { err = "an unknown record kind"; return false; }
	const size_t sn = r.is_signed ? 64 : 0;   // the signature's bytes (none in an unsigned record)
	size_t i = 6;
	const size_t en = (size_t((unsigned char)b[i]) << 8) | size_t((unsigned char)b[i + 1]);
	i += 2;
	if (i + en + sn > b.size()) { err = "a bad envelope length"; return false; }
	r.env_bytes = b.substr(i, en);
	i += en;
	if (kind == NODE_FULL) {
		if (i + 4 + sn > b.size()) { err = "a bad body length"; return false; }
		const size_t bn = (size_t((unsigned char)b[i]) << 24) | (size_t((unsigned char)b[i + 1]) << 16) | (size_t((unsigned char)b[i + 2]) << 8) | size_t((unsigned char)b[i + 3]);
		i += 4;
		if (i + bn + sn != b.size()) { err = "a bad body length"; return false; }
		r.body_bytes = b.substr(i, bn);
		i += bn;
		r.has_body = true;
	} else if (i + sn != b.size()) { err = "a bad renewal length"; return false; }
	if (sn) std::memcpy(r.sig.data(), b.data() + i, 64);
	if (!r.env.from_json(r.env_bytes, err)) return false;
	if (r.has_body && !r.body.from_json(r.body_bytes, err)) return false;
	return true;
}

bool NodeRecord::verify(std::string &err) const
{
	if (!has_body) { err = "no body"; return false; }
	if (sha_hex(body_bytes).substr(0, 32) != env.body) { err = "the body does not match its hash"; return false; }
	if (body.call != env.call) { err = "the body is " + body.call + "'s, the envelope " + env.call + "'s"; return false; }
	if (env.exp <= env.iss) { err = "it expires before it was issued"; return false; }
	// (an unsigned record has nothing to check; a build without signing checks nothing: signing.hpp)
	if (is_signed && signing::built() && !ed25519::verify(body.key, signed_bytes(env_bytes), sig)) { err = "the signature does not verify"; return false; }
	return true;
}

// ---------------------------------------------------------------- the store

Nodes::Nodes(std::string root_, std::string mycall, std::string key_path) : root(std::move(root_)), me(up(mycall)), dir(root + "/.hf-sync/nodes"), key_file(std::move(key_path))
{
	if (key_file.empty()) key_file = dir + "/node.key";
	call_key_file = key_file.substr(0, key_file.rfind('/') + 1) + "call.key";
	load();
	load_key();
	load_call_key();
}

double Nodes::now() const { return clock ? clock() : double(::time(nullptr)); }

std::vector<std::string> Nodes::peers() const
{
	std::vector<std::string> v;
	for (const std::string &n : ls(root, true)) if (is_peer_dir_name(n)) v.push_back(n);   // (not inbox/, sent/, maps/: layout.hpp)
	return v;
}

bool Nodes::save_key(const std::string &path, const ed25519::Seed &s) const
{
	Folder::mkpath(path.substr(0, path.rfind('/')));
	const std::string tmp = path + ".tmp";
	const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) return false;
	const std::string t = std::string(kKeyHeader) + "\n" + b64_encode(s.data(), s.size()) + "\n";
	const bool ok = os::write(fd, t.data(), t.size()) == ssize_t(t.size()) && ::fsync(fd) == 0;
	os::close(fd);
	if (!ok || os::rename(tmp.c_str(), path.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
	return true;
}

static bool key_text(const std::string &t, ed25519::Seed &s)
{
	const size_t nl = t.find('\n');
	std::string b, line = nl == std::string::npos ? "" : t.substr(nl + 1);
	while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
	if (t.compare(0, std::strlen(kKeyHeader), kKeyHeader) != 0 || !b64_decode(line, b) || b.size() != 32) return false;
	std::memcpy(s.data(), b.data(), 32);
	return true;
}

bool Nodes::bundle_key(ed25519::Seed &seed, ed25519::Pub &pub) const
{
	if (!have_key_) return false;
	// the hand-over after a rotation: while our records still carry the rotation statement, bundles are signed with
	// the old key, which every station accepts (one with our old record pins it; one with the new record accepts it
	// as rotated, for key_grace_s), so no bundle overtakes the record that announces the new key
	std::string t;
	ed25519::Seed o;
	if (rot_until_ > now() && !rot_prev_.empty() && slurp(key_file + ".old", t) && key_text(t, o) && key_b64(ed25519::public_key(o)) == rot_prev_) {
		seed = o;
		pub = ed25519::public_key(o);
		o.fill(0);
		return true;
	}
	seed = seed_;
	pub = pub_;
	return true;
}

bool Nodes::load_key()
{
	std::string t;
	if (slurp(key_file, t)) {
		if (key_text(t, seed_)) {
			pub_ = ed25519::public_key(seed_);
			have_key_ = true;
			return true;
		}
		if (emit) emit("info", "{\"text\":" + q("the node key " + key_file + " cannot be read: records are not issued until it is fixed or removed") + "}");
		return false;
	}
	if (!random_seed(seed_) || !save_key(key_file, seed_)) return false;
	pub_ = ed25519::public_key(seed_);
	have_key_ = true;
	return true;
}

void Nodes::load_config()
{
	std::string c;
	jsonm::Value v;
	if (!slurp(dir + "/config.json", c) || !jsonm::parse(c, v) || v.kind != jsonm::Value::OBJ) return;
	if (v.num("valid_days") > 0) valid_s = v.num("valid_days") * 86400;
	if (v.num("renew_hours") > 0) renew_s = v.num("renew_hours") * 3600;
	if (v.has("min_interval_s") && v.num("min_interval_s") >= 0) min_interval_s = v.num("min_interval_s");
	if (v.num("grace_days") > 0) grace_s = v.num("grace_days") * 86400;
	if (v.has("key_grace_days") && v.num("key_grace_days") >= 0) key_grace_s = v.num("key_grace_days") * 86400;
	if (const jsonm::Value *x = v.get("share_position")) share_position = x->kind != jsonm::Value::BOOL || x->b;
	services = strs(v.get("services"));
	controlled.clear();
	if (const jsonm::Value *cc = v.get("controlled"))
		for (auto &kv : cc->o) { const std::string l = norm_label(kv.first); if (!l.empty()) controlled[l] = strs(&kv.second); }
	grants.clear();
	if (const jsonm::Value *g = v.get("grants"); g && g->kind == jsonm::Value::ARR) for (auto &x : g->a) { NodeGrant n; if (n.from_json(x)) grants.push_back(n); }
	home = up(v.str("home"));
	if (!call_ok(home)) home.clear();
	home_t = v.num("home_t");
	po.clear();
	for (const std::string &x : strs(v.get("post_offices"))) if (call_ok(up(x)) && po.size() < size_t(PO_MAX)) po.push_back(up(x));
	po_t = v.num("post_offices_t");
	po_offer = PoOffer();
	if (const jsonm::Value *o = v.get("post_office"); o && o->kind == jsonm::Value::OBJ) po_offer.from_json(*o);
	watch_lines.clear();   // (a line edited by hand that does not read is left out of the record, and kept in the file)
	for (const std::string &x : strs(v.get("watch"))) watch_lines.push_back(x);
	area = area_norm(v.str("area"));   // (areas: routing.md "Areas and the backbone"; a name that does not read is none)
	backbone = v.get("backbone") && v.get("backbone")->kind == jsonm::Value::BOOL && v.get("backbone")->b;
	{ std::string e; kind = kind_parse(v.str("kind"), e); if (!e.empty()) kind.clear(); }   // (a hand-edited word that does not read: none)
	emergency_power = v.get("emergency_power") && v.get("emergency_power")->kind == jsonm::Value::BOOL && v.get("emergency_power")->b;
	if (v.num("active_hours") > 0) active_s = v.num("active_hours") * 3600;
	if (v.num("area_valid_days") > 0) area_valid_s = v.num("area_valid_days") * 86400;
}

void Nodes::load()
{
	held_.clear();
	revs_.clear();
	pins_.clear();
	refused_.clear();
	load_config();
	std::string s;
	jsonm::Value v;
	if (slurp(dir + "/pins.json", s) && jsonm::parse(s, v) && v.kind == jsonm::Value::OBJ)
		for (auto &kv : v.o) {
			Pin p;
			p.key = kv.second.str("key");
			p.how = kv.second.str("how");
			p.since = kv.second.num("since");
			p.revoked = kv.second.get("revoked") && kv.second.get("revoked")->b;
			p.old = strs(kv.second.get("old"));
			if (const jsonm::Value *r = kv.second.get("rotated"))
				for (auto &e : r->o) if (e.second.kind == jsonm::Value::NUM) p.rotated[e.first] = e.second.n;
			if (!p.key.empty()) pins_[kv.first] = p;
		}
	jsonm::Value ix;
	const bool have_ix = slurp(dir + "/index.json", s) && jsonm::parse(s, ix) && ix.kind == jsonm::Value::OBJ;
	auto read_dir = [&](const std::string &sub, std::map<std::string, Held> &into, const char *ixkey) {
		for (const std::string &n : ls(dir + "/" + sub, false)) {
			std::string b, err;
			NodeRecord r;
			if (!slurp(dir + "/" + sub + "/" + n, b) || !NodeRecord::decode(b, r, err) || !r.verify(err)) continue;
			Held h;
			h.rec = r;
			if (have_ix) if (const jsonm::Value *m = ix.get(ixkey)) if (const jsonm::Value *e = m->get(r.env.call)) {
				h.from = e->str("from");
				h.recv = e->num("recv");
				h.told_expired = e->get("told") && e->get("told")->b;
			}
			into[r.env.call] = h;
		}
	};
	read_dir("records", held_, "held");
	read_dir("revoked", revs_, "revs");
	load_aliases();
	load_areas();
	if (have_ix) {
		if (const jsonm::Value *m = ix.get("refused"))
			for (auto &kv : m->o) refused_[kv.first] = Refused{kv.second.str("why"), kv.second.str("key"), kv.second.num("t")};
		if (const jsonm::Value *o = ix.get("own")) { rot_prev_ = o->str("rot_prev"); rot_sig_ = o->str("rot_sig"); rot_until_ = o->num("rot_until"); }
	}
}

std::string Nodes::config_json() const
{
	std::string j = "{\"valid_days\":" + std::to_string(valid_s / 86400) + ",\"renew_hours\":" + std::to_string(renew_s / 3600) +
	                ",\"min_interval_s\":" + std::to_string(min_interval_s) + ",\"grace_days\":" + std::to_string(grace_s / 86400) +
	                ",\"key_grace_days\":" + std::to_string(key_grace_s / 86400) +
	                ",\"share_position\":" + (share_position ? "true" : "false") + ",\"services\":" + strs_json(services, true) + ",\"controlled\":{";
	bool f = true;
	for (auto &kv : controlled) { j += (f ? "" : ",") + qb(kv.first) + ":" + strs_json(kv.second, true); f = false; }
	j += "},\"grants\":[";
	for (size_t i = 0; i < grants.size(); i++) j += (i ? "," : "") + grants[i].json();
	char ht[40], pt[40];
	std::snprintf(ht, sizeof ht, "%.0f", home_t);
	std::snprintf(pt, sizeof pt, "%.0f", po_t);
	return j + "],\"home\":" + qb(home) + ",\"home_t\":" + ht + ",\"post_offices\":" + strs_json(po, true) + ",\"post_offices_t\":" + pt +
	       ",\"post_office\":" + po_offer.json() + ",\"watch\":" + strs_json(watch_lines, true) + ",\"area\":" + qb(area) + ",\"backbone\":" + (backbone ? "true" : "false") +
	       ",\"kind\":" + qb(kind) + ",\"emergency_power\":" + (emergency_power ? "true" : "false") + ",\"active_hours\":" + std::to_string(active_s / 3600) + ",\"area_valid_days\":" + std::to_string(area_valid_s / 86400) + "}";
}

void Nodes::save()
{
	Folder::mkpath(dir);
	std::string j = "{";
	bool f = true;
	for (auto &kv : pins_) {
		const Pin &p = kv.second;
		char b[64];
		std::snprintf(b, sizeof b, "%.0f", p.since);
		std::string rot;
		for (auto &r : p.rotated) {
			char t[64];
			std::snprintf(t, sizeof t, "%.0f", r.second);
			rot += (rot.empty() ? "" : ",") + qb(r.first) + ":" + t;
		}
		j += (f ? "" : ",") + qb(kv.first) + ":{\"key\":" + qb(p.key) + ",\"how\":" + qb(p.how) + ",\"since\":" + b + ",\"revoked\":" + (p.revoked ? "true" : "false") +
		     ",\"old\":" + strs_json(p.old, true) + (rot.empty() ? std::string() : ",\"rotated\":{" + rot + "}") + "}";
		f = false;
	}
	put_file(dir + "/pins.json", j + "}");
	auto held_map = [](const std::map<std::string, Held> &m) {
		std::string o = "{";
		bool first = true;
		char b[64];
		for (auto &kv : m) {
			std::snprintf(b, sizeof b, "%.0f", kv.second.recv);
			o += (first ? "" : ",") + qb(kv.first) + ":{\"from\":" + qb(kv.second.from) + ",\"recv\":" + b + ",\"told\":" + (kv.second.told_expired ? "true" : "false") + "}";
			first = false;
		}
		return o + "}";
	};
	j = "{\"format\":1,\"held\":" + held_map(held_) + ",\"revs\":" + held_map(revs_) + ",\"refused\":{";
	f = true;
	for (auto &kv : refused_) {
		char b[64];
		std::snprintf(b, sizeof b, "%.0f", kv.second.t);
		j += (f ? "" : ",") + qb(kv.first) + ":{\"why\":" + qb(kv.second.why) + ",\"key\":" + qb(kv.second.key) + ",\"t\":" + b + "}";
		f = false;
	}
	char b[64];
	std::snprintf(b, sizeof b, "%.0f", rot_until_);
	j += "},\"own\":{\"rot_prev\":" + qb(rot_prev_) + ",\"rot_sig\":" + qb(rot_sig_) + ",\"rot_until\":" + b + "}}";
	put_file(dir + "/index.json", j);
	dirty_ = false;
}

static bool save_config_file(const std::string &dir, const std::string &json) { return put_file(dir + "/config.json", json); }

void Nodes::store_rec(const std::string &sub, const std::string &call, const NodeRecord &r)
{
	put_file(dir + "/" + sub + "/" + node_file_name(call) + ".rec", r.encode(true));
	dirty_ = true;
}

void Nodes::ev(const std::string &event, const std::string &call, const std::string &detail, const std::string &extra)
{
	if (emit) emit("node", "{\"event\":" + q(event) + ",\"call\":" + q(call) + ",\"detail\":" + q(detail) + extra + "}");
}

// ---------------------------------------------------------------- what we hold

bool Nodes::key_retired(const std::string &call, const std::string &key) const
{
	auto it = pins_.find(call);
	if (it == pins_.end()) return false;
	if (it->second.key == key && it->second.revoked) return true;
	return std::find(it->second.old.begin(), it->second.old.end(), key) != it->second.old.end();
}

SignerKeys Nodes::signer(const std::string &call) const
{
	SignerKeys s;
	auto p = pins_.find(call);
	if (p == pins_.end()) { s.note = "no node record for " + call + " here yet"; return s; }
	const Pin &pin = p->second;
	// (a build with signing: a key only an unsigned record claims proves nothing, so nothing is checked against it)
	if (!signing::built()) { s.note = "this build checks no signatures"; return s; }
	if (pin.how == "unsigned") { s.note = call + "'s node record is unsigned (it runs without signing): nothing it signs can be checked"; return s; }
	if (pin.revoked) { s.note = call + "'s node key was revoked; its new key waits for acceptance here"; return s; }
	ed25519::Pub k;
	if (!key_from_b64(pin.key, k)) { s.note = "the key pinned for " + call + " cannot be read"; return s; }
	s.known = true;
	s.keys.push_back(k);
	const double t = now();
	for (auto &r : pin.rotated)   // a key rotated away: still good for key_grace_s (the source signs with it for a while)
		if (t <= r.second + key_grace_s && key_from_b64(r.first, k)) s.keys.push_back(k);
	// a valid record with the pinned key: the source signs only with keys listed here, so a failure is a forgery
	auto h = held_.find(call);
	s.current = h != held_.end() && double(h->second.rec.env.exp) > t && key_b64(h->second.rec.body.key) == pin.key;
	if (!s.current) s.note = "the node record held for " + call + " has expired (its key may have changed since)";
	return s;
}

bool Nodes::routable(const std::string &call) const
{
	auto it = held_.find(call);
	if (it == held_.end()) return false;
	const NodeRecord &r = it->second.rec;
	if (double(r.env.exp) <= now_ || r.body.revoked) return false;
	// a newer record of it was refused for its flavor: it runs another release now (compatibility.md), not routed to
	if (auto o = other_.find(call); o != other_.end() && o->second.seq > r.env.seq) return false;
	auto p = pins_.find(call);
	return p != pins_.end() && !p->second.revoked && p->second.key == key_b64(r.body.key);
}

bool Nodes::forwardable(const Held &h) const
{
	if (double(h.rec.env.exp) <= now_) return false;
	if (h.rec.body.revoked) return true;   // (a revocation: always, while it lasts)
	return !key_retired(h.rec.env.call, key_b64(h.rec.body.key));
}

const NodeRecord *Nodes::record(const std::string &call) const
{
	auto it = held_.find(call);
	return it == held_.end() ? nullptr : &it->second.rec;
}

std::string Nodes::state(const std::string &call) const
{
	auto it = held_.find(call);
	if (it == held_.end()) return refused_.count(call) ? "refused" : other_.count(call) ? "other_flavor" : "";
	if (key_retired(call, key_b64(it->second.rec.body.key))) return "revoked";
	if (auto o = other_.find(call); o != other_.end() && o->second.seq > it->second.rec.env.seq) return "other_flavor";
	if (double(it->second.rec.env.exp) <= now_) return "expired";
	return "valid";
}

std::vector<std::string> Nodes::calls() const
{
	std::vector<std::string> v;
	for (auto &kv : held_) v.push_back(kv.first);
	return v;
}

std::vector<std::string> Nodes::neighbours(const std::string &call) const
{
	std::vector<std::string> v;
	if (!routable(call)) return v;
	for (const NodeLink &l : held_.at(call).rec.body.links) v.push_back(l.peer);
	return v;
}

std::string Nodes::authority_key(const std::string &a) const
{
	ed25519::Pub k;
	if (a.size() == 44 && key_from_b64(a, k)) return a;
	const std::string c = up(a);
	if (c == me) return have_key_ ? key_b64(pub_) : std::string();
	auto p = pins_.find(c);
	return p != pins_.end() && !p->second.revoked ? p->second.key : std::string();
}

bool Nodes::label_granted(const NodeRecord &r, const std::string &label, bool &group) const
{
	if (!signing::built()) return true;   // (a grant is a signature: a build without signing controls no label)
	auto c = controlled.find(label);
	if (c == controlled.end()) return true;
	if (!r.is_signed) return false;       // (an unsigned record could carry anyone's grant: its key proves nothing)
	std::set<std::string> auth;
	for (const std::string &a : c->second) { const std::string k = authority_key(a); if (!k.empty()) auth.insert(k); }
	const std::string holder = key_b64(r.body.key);
	for (const NodeGrant &g : r.body.grants) {
		if (g.label != label || g.call != r.env.call || g.holder != holder || !auth.count(g.by) || !g.valid(int64_t(now_))) continue;
		group = g.group;
		return true;
	}
	return false;
}

LabelView Nodes::label(const std::string &name0) const
{
	LabelView lv;
	const std::string name = norm_label(name0);
	if (name.empty()) return lv;
	if (alias_valid(name)) {   // an alias: a group of its members, expanded here (at the source)
		const AliasExpansion x = expand(name);
		lv.alias = true;
		lv.group = true;
		for (const AliasMember &m : x.members) {
			if (m.kind == "inet") lv.inet.push_back(m.dst);
			else if (m.dst != me) lv.holders.push_back(m.dst);
		}
		for (const std::string &n : x.notes) lv.note += (lv.note.empty() ? "" : "; ") + n;
		if (!lv.inet.empty())
			lv.note += (lv.note.empty() ? "" : "; ") + std::to_string(lv.inet.size()) + " internet address(es) of @" + name + " are reached only by mail (the Messages tab)";
		return lv;
	}
	int ng = 0, na = 0;
	for (auto &kv : held_) {
		if (kv.first == me || !routable(kv.first)) continue;
		for (const NodeLabel &l : kv.second.rec.body.labels) {
			if (l.name != name) continue;
			bool g = l.group;
			if (!label_granted(kv.second.rec, name, g)) continue;
			lv.holders.push_back(kv.first);
			(g ? ng : na)++;
			break;
		}
	}
	// areas (routing.md "Areas and the backbone"): holders in other areas, from the active list (the backbone node that
	// summarised each one checked its grant, under its own settings); routed through the backbone
	if (!my_area().empty())
		for (const auto &kv : active()) {
			if (kv.first == me || held_.count(kv.first)) continue;   // (a record held here: judged above)
			for (const NodeLabel &l : kv.second.labels)
				if (l.name == name) { lv.holders.push_back(kv.first); (l.group ? ng : na)++; break; }
		}
	lv.group = ng > 0 && ng >= na;
	if (ng && na) lv.note = "@" + name + " is claimed as a group by " + std::to_string(ng) + " and as anycast by " + std::to_string(na) + ": treated as " + (lv.group ? "a group" : "anycast");
	return lv;
}

// ---------------------------------------------------------------- taking records in

void Nodes::ingest(const std::string &peer)
{
	const std::string d = root + "/" + peer + "/.signum/nodes/" + node_file_name(peer);
	for (const std::string &n : ls(d, false)) {
		if (!(ends_with(n, ".rec") || ends_with(n, ".ren") || ends_with(n, ".rev"))) continue;
		const std::string p = d + "/" + n;
		std::string b;
		struct stat st;
		if (::stat(p.c_str(), &st) != 0) continue;
		if (st.st_size > off_t(NODE_MAX_BYTES)) {
			if (seen_files_[p] != "big") { seen_files_[p] = "big"; ev("refused", "", "a record file from " + peer + " (" + n + ") is larger than " + std::to_string(NODE_MAX_BYTES) + " bytes: not read"); }
			continue;
		}
		if (!slurp(p, b)) continue;
		const std::string h = sha_hex(b);
		if (seen_files_[p] == h) continue;
		seen_files_[p] = h;
		take(peer, b, n);
	}
}

void Nodes::refuse(const NodeRecord &r, const std::string &peer, const std::string &why, bool key_change)
{
	const std::string call = r.env.call;
	if (key_change) {
		const std::string k = key_b64(r.body.key);
		auto it = refused_.find(call);
		const bool again = it != refused_.end() && it->second.key == k;
		refused_[call] = Refused{why, k, now_};
		store_rec("refused", call, r);
		if (!again)
			ev("key_changed", call, why + " (from " + peer + "; new key " + key_fingerprint(r.body.key) + "): refused. Accept it by hand only if you know the station changed its key",
			   ",\"key\":" + q(key_fingerprint(r.body.key)) + ",\"from\":" + q(peer));
	} else {
		ev("refused", call, why + " (from " + peer + ")", ",\"from\":" + q(peer));
		put_file(dir + "/bad/" + node_file_name(peer) + "-" + node_file_name(call) + "-" + i64(int64_t(now_)) + ".rec", r.has_body ? r.encode(true) : r.encode(false));
	}
}

void Nodes::accept(const NodeRecord &r, const std::string &peer, const std::string &how)
{
	const std::string call = r.env.call;
	auto it = held_.find(call);
	const bool fresh = it == held_.end();
	const bool same_body = !fresh && it->second.rec.env.body == r.env.body;
	Held h;
	h.rec = r;
	h.from = peer;
	h.recv = now_;
	held_[call] = h;
	store_rec("records", call, r);
	op_check(r, peer);
	const std::string extra = ",\"seq\":" + i64(r.env.seq) + ",\"expires\":" + i64(r.env.exp) + ",\"from\":" + q(peer);
	if (!how.empty()) return;   // (the caller tells)
	if (fresh && (!r.is_signed || !signing::built()))
		ev("new", call, "first record from " + call + " (by " + peer + "), " + (r.is_signed ? "not checked (this build checks no signatures)" : "unsigned") + ": key " +
		                    key_fingerprint(r.body.key) + " as claimed; valid until " + fmt_utc(double(r.env.exp)), extra);
	else if (fresh) ev("new", call, "first record from " + call + " (by " + peer + "), key " + key_fingerprint(r.body.key) + " pinned (trusted on first use); valid until " + fmt_utc(double(r.env.exp)), extra);
	else if (same_body) ev("renewed", call, "renewed (nothing changed), valid until " + fmt_utc(double(r.env.exp)), extra);
	else ev("changed", call, "a new record (by " + peer + "), valid until " + fmt_utc(double(r.env.exp)), extra);
}

void Nodes::on_revocation(const NodeRecord &r, const std::string &peer)
{
	const std::string call = r.env.call, k = key_b64(r.body.key);
	auto have = revs_.find(call);
	if (have != revs_.end() && have->second.rec.env.seq >= r.env.seq) return;   // (have it, or a newer one)
	Held h;
	h.rec = r;
	h.from = peer;
	h.recv = now_;
	revs_[call] = h;
	store_rec("revoked", call, r);
	Pin &p = pins_[call];
	bool told = false;
	if (p.key.empty()) { p.key = k; p.how = "revoked"; p.since = now_; p.revoked = true; }
	else if (p.key == k) { if (!p.revoked) { p.revoked = true; told = true; } }
	else if (std::find(p.old.begin(), p.old.end(), k) == p.old.end()) p.old.push_back(k);
	p.rotated.erase(k);   // (a revoked key never verifies a bundle again, grace or not)
	dirty_ = true;
	if (told || call == me)
		ev("revoked", call, call + " withdrew its key " + key_fingerprint(r.body.key) + (r.body.why.empty() ? std::string() : " (" + r.body.why + ")") +
		                        ": its records are no longer trusted; a new key needs your acceptance (by " + peer + ")");
	else ev("revoked", call, "a revocation of " + call + "'s key " + key_fingerprint(r.body.key) + " (not the one pinned here) is passed on (by " + peer + ")");
}

void Nodes::take(const std::string &peer, const std::string &bytes, const std::string &file)
{
	NodeRecord r;
	std::string err;
	if (!NodeRecord::decode(bytes, r, err)) {
		ev("refused", "", "a record file from " + peer + " (" + file + ") cannot be read: " + err, ",\"from\":" + q(peer));
		put_file(dir + "/bad/" + node_file_name(peer) + "-" + file, bytes);
		return;
	}
	// training (docs/md/training.md): only records of this station's own network, real or training (the envelope and
	// the body both say it, and both are signed)
	if (r.env.net != net || (r.has_body && r.body.net != net)) {
		const std::string theirs = r.env.net != net ? r.env.net : r.body.net;
		const std::string why = net.empty() ? "it belongs to TRAINING network " + theirs + " and this is a real station"
		                        : theirs.empty() ? "it is a real station's record and this is TRAINING network " + net
		                                         : "it belongs to training network " + theirs + ", not to this one (" + net + ")";
		ev("refused", r.env.call, "the record of " + r.env.call + " from " + peer + " was refused: " + why, ",\"from\":" + q(peer));
		put_file(dir + "/bad/" + node_file_name(peer) + "-" + file, bytes);
		return;
	}
	const std::string call = r.env.call;
	auto it = held_.find(call);
	if (!r.has_body) {   // a renewal: the body we hold, with the new envelope
		if (it == held_.end() || it->second.rec.env.body != r.env.body) {
			if (it != held_.end() && it->second.rec.env.seq >= r.env.seq) return;
			if (emit) emit("info", "{\"text\":" + q("a renewal of " + call + "'s record came from " + peer + " for a version not held here: the whole record comes with a later sync") + "}");
			return;
		}
		r.body_bytes = it->second.rec.body_bytes;
		r.body = it->second.rec.body;
		r.has_body = true;
	}
	// the network flavor (docs/md/compatibility.md): alpha builds of different flavors refuse each other's records
	// (force update), with the reason shown on the Network tab (other_flavor) and as an event once per change (after a
	// renewal took its body: a renewal of a body held here is of our flavor, and clears the mark). Not a
	// revocation: a withdrawn key is honoured whatever the flavor. Not our own call (that is refused below anyway).
	if (r.has_body && !r.body.revoked && call != me) {
		const std::string why = signum::flavor::judge(r.body.flavor, call);
		if (!why.empty()) {
			Other &o = other_[call];
			const bool again = o.flavor == r.body.flavor.flavor && o.why == why;
			if (r.env.seq >= o.seq) { o.flavor = r.body.flavor.flavor; o.why = why; o.from = peer; o.seq = r.env.seq; o.t = now_; }
			if (!again)
				ev("refused", call, "the record of " + call + " from " + peer + " was refused: " + why,
				   ",\"from\":" + q(peer) + ",\"flavor\":" + q(r.body.flavor.flavor) + ",\"reason\":\"flavor\"");
			return;
		}
		if (auto o = other_.find(call); o != other_.end() && r.env.seq > o->second.seq) other_.erase(o);   // (it speaks ours again)
	}
	if (!r.verify(err)) { refuse(r, peer, "refused: " + err, false); return; }
	if (double(r.env.iss) > now_ + kSkew) { refuse(r, peer, "refused: issued " + fmt_utc(double(r.env.iss)) + ", ahead of this station's clock", false); return; }
	if (double(r.env.exp - r.env.iss) > kMaxLife) { refuse(r, peer, "refused: valid for more than 400 days", false); return; }
	// Unsigned (signing.hpp): an unsigned record, or any record in a build without signing: nothing proves its key
	const bool unsig = !r.is_signed || !signing::built();
	if (!r.is_signed && signing::refuse_unsigned()) { refuse(r, peer, "refused: an unsigned record (this station refuses unsigned objects: --unsigned refuse)", false); return; }
	const std::string k = key_b64(r.body.key);
	if (call == me) {
		if (k == key_b64(pub_)) return;   // our own, come back
		if (r.body.revoked && key_retired(me, k) && !unsig) { on_revocation(r, peer); return; }   // (our own old key's revocation)
		if (have_ck_ && r.body.has_op && r.body.op_signed && !unsig && r.body.op_key == ck_pub_ && ed25519::verify(r.body.op_key, NodeBody::op_covered(call, r.body.key), r.body.op_sig))
			refuse(r, peer, "refused: another node of " + node_base_call(me) + " (it holds the call key) publishes as " + me +
			                    ", this station's own node id: give each node its own SSID or name (" + node_base_call(me) + "-2, " + node_base_call(me) + "-HOME, ...)", false);
		else refuse(r, peer, "refused: a record signed by another key claims to be this station (" + me + ")", false);
		return;
	}
	if (double(r.env.exp) <= now_) return;   // expired on the way: not taken in (nothing to route on)
	if (r.body.revoked) {
		if (unsig) {   // a revocation is a signature: an unsigned one, or one this build cannot check, means nothing
			if (!drop_told_.count("!" + call)) {
				drop_told_["!" + call] = now_;
				ev("refused", call, std::string("a revocation of ") + call + "'s key (from " + peer + ") is not taken: " +
				                        (r.is_signed ? "this build checks no signatures, so it cannot tell whether it is genuine" : "it is unsigned, so it proves nothing"));
			}
			return;
		}
		on_revocation(r, peer);
		return;
	}
	if (it != held_.end() && it->second.rec.env.seq >= r.env.seq) {
		// older or the same (normal in a flood). One signed by another key and not newer: a key change waiting? report once
		return;
	}
	auto p = pins_.find(call);
	if (unsig) {
		// The key is a claim. A key a signing build pinned from a signed record is never replaced by an unsigned record
		// (a person may: trust()); otherwise the pin follows the newest record, and the call stays "unsigned".
		if (signing::built() && p != pins_.end() && p->second.how != "unsigned") {
			refuse(r, peer, "an unsigned record for " + call + ", whose key is pinned here from a signed record: refused. Accept it by hand only if you know " + call +
			                    " now runs without signing", true);
			return;
		}
		Pin &pin = pins_[call];
		if (pin.key != k || pin.how != "unsigned" || pin.revoked) {
			const bool other = !pin.key.empty() && pin.key != k;
			pin.key = k;
			pin.how = "unsigned";
			pin.since = now_;
			pin.revoked = false;
			pin.rotated.clear();
			refused_.erase(call);
			dirty_ = true;
			if (other) {
				accept(r, peer, "unsigned");
				ev("changed", call, call + "'s record (by " + peer + ") carries another key, " + key_fingerprint(r.body.key) + ": taken (unsigned: nothing proves either key)",
				   ",\"seq\":" + i64(r.env.seq) + ",\"expires\":" + i64(r.env.exp) + ",\"from\":" + q(peer));
				return;
			}
		}
		p = pins_.find(call);
	} else if (p != pins_.end() && p->second.how == "unsigned") {   // a signing build: the station signs now; its key pinned
		Pin &pin = p->second;
		pin.key = k;
		pin.how = "tofu";
		pin.since = now_;
		pin.revoked = false;
		refused_.erase(call);
		dirty_ = true;
		accept(r, peer, "signed");
		ev("changed", call, call + " signs its record now (by " + peer + "): its key " + key_fingerprint(r.body.key) + " pinned (trusted on first use)",
		   ",\"seq\":" + i64(r.env.seq) + ",\"expires\":" + i64(r.env.exp) + ",\"from\":" + q(peer));
		return;
	}
	if (p == pins_.end()) {   // first use: pinned
		Pin n;
		n.key = k;
		n.how = "tofu";
		n.since = now_;
		pins_[call] = n;
		dirty_ = true;
		accept(r, peer, "");
		return;
	}
	Pin &pin = p->second;
	if (pin.key != k) {
		if (std::find(pin.old.begin(), pin.old.end(), k) != pin.old.end()) { refuse(r, peer, "refused: signed by a key " + call + " no longer uses", false); return; }
		if (r.body.has_prev && key_b64(r.body.prev) == pin.key && !pin.revoked &&
		    ed25519::verify(r.body.prev, NodeBody::rotation_covered(call, r.body.key), r.body.prev_sig)) {
			pin.old.push_back(pin.key);
			// the old key verifies bundles signed before the rotation (the new record's issue time) for key_grace_s
			for (auto it = pin.rotated.begin(); it != pin.rotated.end();) it = it->second + key_grace_s < now_ ? pin.rotated.erase(it) : std::next(it);
			pin.rotated[pin.key] = std::min(now_, double(r.env.iss));
			pin.key = k;
			pin.how = "rotated";
			pin.since = now_;
			refused_.erase(call);
			dirty_ = true;
			accept(r, peer, "rotated");
			ev("rotated", call, call + " changed its key to " + key_fingerprint(r.body.key) + ", signed by the old key: taken (by " + peer + ")", ",\"key\":" + q(key_fingerprint(r.body.key)));
			return;
		}
		{
			// two machines of one call under one node id: both proven by the same call key, so not a forgery but a set-up
			// mistake; said as such (the first stays in use)
			auto cp = pins_.find("=" + node_base_call(call));
			if (!pin.revoked && r.body.has_op && r.body.op_signed && cp != pins_.end() && cp->second.key == key_b64(r.body.op_key) &&
			    ed25519::verify(r.body.op_key, NodeBody::op_covered(call, r.body.key), r.body.op_sig)) {
				refuse(r, peer, "two nodes of " + node_base_call(call) + " publish as " + call + " (each signed for by the call key): give each node its own SSID or name", true);
				return;
			}
		}
		refuse(r, peer, pin.revoked ? call + "'s key was revoked; this record has a new key" : "the key changed without the old key's signature", true);
		return;
	}
	if (pin.revoked) { refuse(r, peer, "refused: signed by a revoked key", false); return; }
	// rate limit: one new record per origin per half the minimum interval (the sender offers it again later)
	if (it != held_.end() && double(it->second.rec.env.exp) > now_ && now_ - it->second.recv < min_interval_s / 2 && !r.body.has_prev) {
		seen_files_.erase(root + "/" + peer + "/.signum/nodes/" + node_file_name(peer) + "/" + file);   // (looked at again next pass)
		auto t = drop_told_.find(call);
		if (t == drop_told_.end() || now_ - t->second > 3600) {
			drop_told_[call] = now_;
			if (emit) emit("info", "{\"text\":" + q("a newer record from " + call + " came within " + std::to_string(int(min_interval_s / 2)) + " s of the last: taken at a later pass") + "}");
		}
		return;
	}
	accept(r, peer, "");
}

// ---------------------------------------------------------------- our own record

NodeBody Nodes::own_body(const std::set<std::string> &labels, const std::set<std::string> &groups) const
{
	NodeBody b;
	b.call = me;
	b.net = net;
	b.fl_json = signum::flavor::advert_json();   // (the network flavor: compatibility.md)
	b.key = pub_;
	if (share_position && pos.have) { b.has_pos = true; b.lat = pos.lat; b.lon = pos.lon; b.prec = pos.prec; b.grid = pos.grid; }
	std::set<std::string> all;
	for (const std::string &l : labels) { const std::string n = norm_label(l); if (!n.empty() && !groups.count(n) && all.insert(n).second) b.labels.push_back(NodeLabel{n, false}); }
	for (const std::string &l : groups) { const std::string n = norm_label(l); if (!n.empty() && all.insert(n).second) b.labels.push_back(NodeLabel{n, true}); }
	std::sort(b.labels.begin(), b.labels.end(), [](const NodeLabel &x, const NodeLabel &y) { return x.name < y.name; });
	const std::string mine = key_b64(pub_);
	for (const NodeGrant &g : grants) if (all.count(g.label) && g.call == me && g.holder == mine && g.exp > int64_t(now_)) b.grants.push_back(g);
	// its links: one per (peer, transport) that something proved (route.hpp own_links: contacts, the transports'
	// measurements, the radio link's speed, the channel chart's heard hours)
	LinkSources src;
	src.stats_path = stats_path;
	src.book_path = book_path;
	b.links = own_links(root, me, src, now_, true);
	// a link that changed only a little (the last contact by under 3 days, the reliability by under 0.25, the same
	// hours and speed) keeps what the record already says: the body stays the same, so the daily renewal is the
	// envelope alone (175 bytes, not the whole record) and the mesh is not flooded with near-copies
	auto held = held_.find(me);
	if (held != held_.end() && held->second.rec.body.key == pub_)
		for (NodeLink &l : b.links)
			for (const NodeLink &o : held->second.rec.body.links)
				if (o.peer == l.peer && o.tr == l.tr && o.hours == l.hours && o.bps == l.bps && o.ch == l.ch && std::llabs(o.last - l.last) < 3 * 86400 &&
				    (o.q < 0) == (l.q < 0) && std::fabs(o.q - l.q) < 0.25)
					l = o;
	b.services = services;
	for (const std::string &x : fixed_services) if (std::find(b.services.begin(), b.services.end(), x) == b.services.end()) b.services.push_back(x);
	const double free_b = os::free_bytes(root);
	if (free_b >= 0) {
		const double mb = free_b / 1e6;
		b.store = mb >= 1 ? int(std::floor(std::log10(mb))) : 0;
	}
	if (rot_until_ > now_ && !rot_prev_.empty() && signing::built()) b.has_prev = key_from_b64(rot_prev_, b.prev) && sig_from_b64(rot_sig_, b.prev_sig);
	if (!signing::built()) b.grants.clear();   // (signatures: a build without signing carries none)
	if (have_ck_) {   // one call, several nodes: the call key vouches for this node id and its key (Ed25519: the same bytes each time)
		b.has_op = true;
		b.op_call = node_base_call(me);
		// (a build without signing: the claim alone, unsigned; the call key file only says this node is one of the call's)
		b.op_signed = signing::built();
		if (b.op_signed) {
			b.op_key = ck_pub_;
			b.op_sig = ed25519::sign(ck_seed_, ck_pub_, NodeBody::op_covered(me, pub_));
		}
		if (!home.empty() && node_base_call(home) == b.op_call) { b.home = home; b.home_t = int64_t(home_t); }
	}
	// post offices (postoffice.md): the ones we name, and what we offer as one
	if (!po.empty()) { b.po = po; b.po_t = int64_t(po_t); }
	if (po_offer.on) {
		b.has_pof = true;
		b.pof = po_offer;
		if (std::find(b.services.begin(), b.services.end(), "postoffice") == b.services.end()) b.services.push_back("postoffice");
	}
	size_t dropped = 0;
	b.watch = own_watch(dropped);   // the watch plan (nodes.md "The watch plan")
	b.area = my_area();             // areas (routing.md "Areas and the backbone")
	b.bb = !b.area.empty() && my_backbone();
	b.kd = record_kd();             // fixed / portable / mobile, and e: emergency power (nodes.md)
	if (own_reach) {
		b.reach = own_reach();
		// a relay is a named destination on the map: the anycast label @RELAY, beside its address
		if (!b.reach.ro.empty() && !all.count("RELAY")) {
			b.labels.push_back(NodeLabel{"RELAY", false});
			std::sort(b.labels.begin(), b.labels.end(), [](const NodeLabel &x, const NodeLabel &y) { return x.name < y.name; });
		}
	}
	return b;
}

void Nodes::issue(const NodeBody &b)
{
	const std::string bytes = b.json();
	const std::string h = sha_hex(bytes).substr(0, 32);
	auto it = held_.find(me);
	// (ours: also signed as this build signs, so a build that changed tier reissues at once)
	const bool ours = it != held_.end() && it->second.rec.body.key == pub_ && it->second.rec.is_signed == signing::built();
	if (ours && !force_) {
		const NodeEnv &e = it->second.rec.env;
		const double age = now_ - double(e.iss);
		const bool changed = e.body != h;
		const bool due = (changed && age >= min_interval_s) || age >= renew_s || double(e.exp) - now_ < valid_s / 2;
		if (!due) return;
	}
	NodeRecord r;
	r.body = b;
	r.body_bytes = bytes;
	r.has_body = true;
	r.env.call = me;
	r.env.net = net;
	r.env.seq = std::max<int64_t>(it != held_.end() ? it->second.rec.env.seq + 1 : 1, int64_t(now_));
	r.env.iss = int64_t(now_);
	r.env.exp = int64_t(now_ + valid_s);
	r.env.body = h;
	r.env_bytes = r.env.json();
	r.is_signed = signing::built();   // (a build without signing: an unsigned record, signing.hpp)
	if (r.is_signed) r.sig = ed25519::sign(seed_, pub_, NodeRecord::signed_bytes(r.env_bytes));
	const bool same = ours && it->second.rec.env.body == h;
	Held n;
	n.rec = r;
	n.recv = now_;
	held_[me] = n;
	store_rec("records", me, r);
	Pin &p = pins_[me];
	if (p.key != key_b64(pub_)) { if (!p.key.empty()) p.old.push_back(p.key); p.key = key_b64(pub_); p.how = "own"; p.since = now_; p.revoked = false; }
	if (have_ck_) {
		Pin &c = pins_["=" + node_base_call(me)];
		if (c.key != key_b64(ck_pub_)) { if (!c.key.empty()) c.old.push_back(c.key); c.key = key_b64(ck_pub_); c.how = "own"; c.since = now_; }
	}
	force_ = false;
	ev("issued", me, std::string(same ? "renewed (nothing changed)" : "a new record") + ", sequence " + i64(r.env.seq) + ", valid until " + fmt_utc(double(r.env.exp)),
	   ",\"seq\":" + i64(r.env.seq) + ",\"expires\":" + i64(r.env.exp) + ",\"bytes\":" + std::to_string(r.encode(true).size()));
}

std::string Nodes::rotate_key()
{
	if (!signing::built()) return signing::needs_signing("rotating the node key");
	if (!have_key_) return "no node key";
	ed25519::Seed ns;
	if (!random_seed(ns)) return "no random numbers (/dev/urandom)";
	const ed25519::Pub np = ed25519::public_key(ns);
	const ed25519::Sig s = ed25519::sign(seed_, pub_, NodeBody::rotation_covered(me, np));
	save_key(key_file + ".old", seed_);
	if (!save_key(key_file, ns)) return "cannot write " + key_file;
	rot_prev_ = key_b64(pub_);
	rot_sig_ = sig_b64(s);
	rot_until_ = now() + valid_s;
	seed_ = ns;
	pub_ = np;
	force_ = true;
	dirty_ = true;
	ev("rotated", me, "this station's node key is now " + key_fingerprint(pub_) + "; the next record carries the old key's signature, so others take it at once");
	return "";
}

std::string Nodes::revoke(const std::string &why)
{
	if (!signing::built()) return signing::needs_signing("revoking the node key");
	if (!have_key_) return "no node key";
	now_ = now();
	NodeRecord r;
	r.body.call = me;
	r.body.key = pub_;
	r.body.revoked = true;
	r.body.why = why.substr(0, 200);
	r.body.net = net;
	r.body_bytes = r.body.json();
	r.has_body = true;
	r.env.call = me;
	r.env.net = net;
	auto it = held_.find(me);
	r.env.seq = std::max<int64_t>(it != held_.end() ? it->second.rec.env.seq + 1 : 1, int64_t(now_));
	r.env.iss = int64_t(now_);
	r.env.exp = int64_t(now_ + kRevokeLife);
	r.env.body = sha_hex(r.body_bytes).substr(0, 32);
	r.env_bytes = r.env.json();
	r.sig = ed25519::sign(seed_, pub_, NodeRecord::signed_bytes(r.env_bytes));
	Held h;
	h.rec = r;
	h.recv = now_;
	revs_[me] = h;
	store_rec("revoked", me, r);
	ed25519::Seed ns;
	if (!random_seed(ns)) return "no random numbers (/dev/urandom)";
	save_key(key_file + ".revoked", seed_);
	if (!save_key(key_file, ns)) return "cannot write " + key_file;
	Pin &p = pins_[me];
	p.old.push_back(key_b64(pub_));
	seed_ = ns;
	pub_ = ed25519::public_key(ns);
	p.key = key_b64(pub_);
	p.how = "own";
	p.since = now_;
	p.revoked = false;
	rot_prev_.clear();
	rot_sig_.clear();
	rot_until_ = 0;
	force_ = true;
	dirty_ = true;
	ev("revoked", me, "this station's node key " + key_fingerprint(r.body.key) + " is revoked (the revocation floods on its own); the new key is " + key_fingerprint(pub_) +
	                      ": other stations must accept it by hand");
	return "";
}

// ---------------------------------------------------------------- expiry, the API

void Nodes::housekeeping()
{
	for (auto it = held_.begin(); it != held_.end();) {
		Held &h = it->second;
		const double exp = double(h.rec.env.exp);
		if (it->first != me && exp + grace_s <= now_) {
			::unlink((dir + "/records/" + node_file_name(it->first) + ".rec").c_str());
			ev("removed", it->first, "expired " + fmt_utc(exp) + " and not renewed since: removed");
			it = held_.erase(it);
			dirty_ = true;
			continue;
		}
		if (it->first != me && exp <= now_ && !h.told_expired) {
			h.told_expired = true;
			dirty_ = true;
			ev("expired", it->first, "expired " + fmt_utc(exp) + " (not renewed): no longer routed to; removed after " + fmt_utc(exp + grace_s));
		}
		if (exp > now_ && h.told_expired) { h.told_expired = false; dirty_ = true; }
		++it;
	}
	for (auto it = revs_.begin(); it != revs_.end();) {
		if (double(it->second.rec.env.exp) <= now_) {
			::unlink((dir + "/revoked/" + node_file_name(it->first) + ".rec").c_str());
			it = revs_.erase(it);   // (the pin keeps the key's revocation for good)
			dirty_ = true;
			continue;
		}
		++it;
	}
}

std::string Nodes::trust(const std::string &call0)
{
	const std::string call = up(call0);
	if (!call.empty() && call[0] == '=') {   // a call key that differs from the one pinned (one call, several nodes)
		const std::string c = call.substr(1);
		std::string k;
		for (auto &kv : op_told_) if (node_base_call(kv.first) == c && !kv.second.empty()) k = kv.second;
		if (k.empty()) return "no other call key for " + c + " is waiting";
		Pin &p = pins_[call];
		if (!p.key.empty() && p.key != k) p.old.push_back(p.key);
		p.key = k;
		p.how = "manual";
		p.since = now();
		for (auto it = op_told_.begin(); it != op_told_.end();) it = node_base_call(it->first) == c ? op_told_.erase(it) : std::next(it);
		dirty_ = true;
		ed25519::Pub pk;
		ev("trusted", c, c + "'s call key " + (key_from_b64(k, pk) ? key_fingerprint(pk) : std::string("?")) + " accepted by hand: its nodes count as " + c + "'s");
		save();
		return "";
	}
	auto it = refused_.find(call);
	if (it == refused_.end()) return "no refused key from " + call;
	std::string b, err;
	NodeRecord r;
	if (!slurp(dir + "/refused/" + node_file_name(call) + ".rec", b) || !NodeRecord::decode(b, r, err) || !r.verify(err)) return "the refused record cannot be read: " + err;
	now_ = now();
	Pin &p = pins_[call];
	if (!p.key.empty() && p.key != key_b64(r.body.key)) p.old.push_back(p.key);
	p.key = key_b64(r.body.key);
	p.how = r.is_signed && signing::built() ? "manual" : "unsigned";   // (an unsigned record accepted: still only a claim)
	p.since = now_;
	p.revoked = false;
	refused_.erase(it);
	::unlink((dir + "/refused/" + node_file_name(call) + ".rec").c_str());
	auto h = held_.find(call);
	if (h == held_.end() || h->second.rec.env.seq < r.env.seq || h->second.rec.body.key != r.body.key) accept(r, "", "manual");
	dirty_ = true;
	ev("trusted", call, call + "'s key " + key_fingerprint(r.body.key) + " accepted by hand");
	save();
	return "";
}

std::string Nodes::make_grant(const std::string &label0, const std::string &call0, const std::string &holder0, double days, bool group, std::string &out)
{
	if (!signing::built()) return signing::needs_signing("a label grant");
	if (!have_key_) return "no node key";
	const std::string label = norm_label(label0), call = up(call0);
	if (label.empty()) return "a label is 1-32 letters, digits, - or _";
	if (!call_ok(call)) return call0 + " is not a call sign";
	std::string holder = holder0;
	ed25519::Pub k;
	if (holder.empty()) {
		auto p = pins_.find(call);
		if (call == me) holder = key_b64(pub_);
		else if (p != pins_.end() && !p->second.revoked) holder = p->second.key;
		else return "no key known for " + call + ": give its node key (base64)";
	} else if (!key_from_b64(holder, k)) return "the holder's key is not a base64 Ed25519 key";
	if (!(days > 0 && days <= 400)) return "days: 1 to 400";
	NodeGrant g;
	g.label = label;
	g.call = call;
	g.holder = holder;
	g.by = key_b64(pub_);
	g.group = group;
	g.exp = int64_t(now() + days * 86400);
	g.sig = sig_b64(ed25519::sign(seed_, pub_, g.covered()));
	out = g.json();
	return "";
}

std::string Nodes::add_grant(const std::string &text)
{
	jsonm::Value v;
	NodeGrant g;
	if (!signing::built()) return signing::needs_signing("a label grant");
	if (!jsonm::parse(text, v) || !g.from_json(v)) return "not a grant";
	if (g.call != me) return "the grant is for " + g.call + ", not this station";
	if (g.holder != key_b64(pub_)) return "the grant is for another node key (this station's is " + key_fingerprint(pub_) + ")";
	if (!g.valid(int64_t(now()))) return "the grant's signature does not verify, or it has expired";
	grants.erase(std::remove_if(grants.begin(), grants.end(), [&](const NodeGrant &x) { return x.label == g.label; }), grants.end());
	grants.push_back(g);
	force_ = true;
	return save_config_file(dir, config_json()) ? "" : "cannot write " + dir + "/config.json";
}

std::string Nodes::set_services(const std::vector<std::string> &s)
{
	std::vector<std::string> n;
	for (const std::string &x : s) {
		const std::string l = norm_label(x);
		if (x.find_first_not_of(" \t") == std::string::npos) continue;
		if (l.empty()) return "a service name is 1-32 letters, digits, - or _";
		if (std::find(n.begin(), n.end(), l) == n.end()) n.push_back(l);
	}
	services = n;
	force_ = true;
	return save_config_file(dir, config_json()) ? "" : "cannot write " + dir + "/config.json";
}

std::string Nodes::set_controlled(const std::string &label0, const std::vector<std::string> &auth)
{
	const std::string label = norm_label(label0);
	if (label.empty()) return "a label is 1-32 letters, digits, - or _";
	if (!auth.empty() && !signing::built()) return signing::needs_signing("a controlled label");
	if (auth.empty()) controlled.erase(label);
	else {
		std::vector<std::string> a;
		for (const std::string &x : auth) {
			ed25519::Pub k;
			if (x.size() == 44 && key_from_b64(x, k)) a.push_back(x);
			else if (call_ok(up(x))) a.push_back(up(x));
			else return x + " is neither a call sign nor a base64 node key";
		}
		controlled[label] = a;
	}
	return save_config_file(dir, config_json()) ? "" : "cannot write " + dir + "/config.json";
}

// ---------------------------------------------------------------- flooding

std::string Nodes::summary() const
{
	std::string s = "signum-nodes 1\n";
	for (auto &kv : held_) if (forwardable(kv.second)) s += kv.first + " " + i64(kv.second.rec.env.seq) + " " + kv.second.rec.hash8() + "\n";
	for (auto &kv : revs_) if (forwardable(kv.second)) s += kv.first + "! " + i64(kv.second.rec.env.seq) + " " + kv.second.rec.hash8() + "\n";
	for (auto &kv : aliases_) if (double(kv.second.rec.env.exp) > now_) s += "@" + kv.first + " " + i64(kv.second.rec.env.seq) + " " + kv.second.rec.hash8() + "\n";
	// areas (routing.md "Areas and the backbone"): "+areas" says this station takes area summaries (a line of one word,
	// which a build before areas does not read), then one line per summary held. A station that uses no area writes
	// neither, so its summary is as before
	if (areas_on()) {
		s += "+areas\n";
		for (auto &kv : sums_) if (double(kv.second.s.exp) > now_) s += "%" + kv.first + " " + i64(kv.second.s.seq) + " " + kv.second.s.hash8() + "\n";
	}
	return s;
}

bool Nodes::speaks(const std::string &peer, bool &handed_ours) const
{
	handed_ours = false;
	if (exists(root + "/" + peer + "/.signum/nodes/" + node_file_name(peer) + ".sum")) return true;
	State st(root + "/.hf-sync/" + peer, peer);
	const std::string pre = ".signum/nodes/" + node_file_name(me) + "/";
	for (auto &kv : st.base) if (kv.first.compare(0, pre.size(), pre) == 0 && kv.second.first) { handed_ours = true; break; }
	return false;
}

void Nodes::flood()
{
	const std::string sum = summary();
	for (const std::string &peer : peers()) {
		const std::string P = up(peer);
		Folder f(root + "/" + peer);
		const std::string nd = ".signum/nodes/";
		std::string have;
		if (!f.read_rel(nd + node_file_name(me) + ".sum", have) || have != sum) f.write_atomic(nd + node_file_name(me) + ".sum", sum, std::nullopt);
		// the peer's summary: what it holds
		std::map<std::string, std::pair<int64_t, std::string>> ps;
		std::string t;
		bool p_areas = false;   // the peer takes area summaries ("+areas" in its summary)
		if (f.read_rel(nd + node_file_name(peer) + ".sum", t)) {
			size_t a = 0;
			while (a < t.size()) {
				size_t e = t.find('\n', a);
				if (e == std::string::npos) e = t.size();
				char c[64] = {0}, h[16] = {0};
				long long s = 0;
				if (t.compare(a, e - a, "+areas") == 0) p_areas = true;
				else if (std::sscanf(t.substr(a, e - a).c_str(), "%40s %lld %9s", c, &s, h) == 3) ps[c] = {int64_t(s), h};
				a = e + 1;
			}
		}
		bool handed = false;
		const bool sp = speaks(peer, handed);
		std::map<std::string, std::string> want;   // file name -> bytes
		auto consider = [&](const std::string &call, const Held &h, bool rev) {
			if (!forwardable(h) || call == P || h.from == P) return;
			if (!sp && handed && call != me) return;   // the peer does not act on records (hf-sync, an older Signum): ours only
			if (!rev && !in_scope(h.rec.body, call, P)) return;   // (areas: another area's record stays in its area)
			const std::string key = rev ? call + "!" : call;
			auto it = ps.find(key);
			const std::string base = node_file_name(call);
			if (it != ps.end() && it->second.first >= h.rec.env.seq) return;
			if (rev) want[base + ".rev"] = h.rec.encode(true);
			else if (it != ps.end() && it->second.second == h.rec.hash8()) want[base + ".ren"] = h.rec.encode(false);
			else want[base + ".rec"] = h.rec.encode(true);
		};
		for (auto &kv : held_) consider(kv.first, kv.second, false);
		for (auto &kv : revs_) consider(kv.first, kv.second, true);
		// aliases: the same rule (NAME.ali whole, NAME.aln a renewal; "@NAME" in the summaries). A peer that does not act
		// on records gets them once (with the first records), then none
		for (auto &kv : aliases_) {
			const AHeld &h = kv.second;
			if (double(h.rec.env.exp) <= now_ || h.from == P || (!sp && handed)) continue;
			auto it = ps.find("@" + kv.first);
			if (it != ps.end() && it->second.first >= h.rec.env.seq) continue;
			if (it != ps.end() && it->second.second == h.rec.hash8()) want[kv.first + ".aln"] = h.rec.encode(false);
			else want[kv.first + ".ali"] = h.rec.encode(true);
		}
		// area summaries (routing.md "Areas and the backbone"): to every peer that takes them, whatever its area (the
		// active list floods everywhere areas are used); never back to the peer that sent one
		if (p_areas && areas_on())
			for (auto &kv : sums_) {
				const SHeld &h = kv.second;
				if (double(h.s.exp) <= now_ || h.from == P || kv.first == P) continue;
				auto it = ps.find("%" + kv.first);
				if (it != ps.end() && it->second.first >= h.s.seq) continue;
				want[node_file_name(kv.first) + ".ars"] = h.s.encode();
			}
		const std::string od = nd + node_file_name(me) + "/";
		for (const std::string &n : ls(root + "/" + peer + "/" + od, false))
			if (!want.count(n) && n[0] != '.') ::unlink((root + "/" + peer + "/" + od + n).c_str());
		for (auto &kv : want) {
			std::string cur;
			if (f.read_rel(od + kv.first, cur) && cur == kv.second) continue;
			f.write_atomic(od + kv.first, kv.second, std::nullopt);
		}
	}
}

void Nodes::process(const std::set<std::string> &labels, const std::set<std::string> &groups)
{
	now_ = now();
	load_config();   // (a person may have edited it by hand)
	for (const std::string &p : peers()) ingest(p);
	for (const std::string &p : peers()) ingest_aliases(p);   // (after the records: an alias is checked against its owner's)
	for (const std::string &p : peers()) ingest_areas(p);     // (after the records: a summary's key against its origin's)
	if (have_key_) {
		const NodeBody b = own_body(labels, groups);
		for (const NodeLabel &l : b.labels) {
			auto c = controlled.find(l.name);
			if (c == controlled.end()) continue;
			bool granted = false;
			for (const NodeGrant &x : b.grants) if (x.label == l.name) granted = true;
			if (!granted && !drop_told_.count("@" + l.name)) {
				drop_told_["@" + l.name] = now_;
				if (emit) emit("info", "{\"text\":" + q("this station offers @" + l.name + ", a controlled label, with no grant: other stations ignore the claim until a grant from its authority is added") + "}");
			}
		}
		size_t dropped = 0;
		own_watch(dropped);
		if (dropped != watch_told_) {   // (said once per change: the record carries the first NODE_WATCH_MAX)
			watch_told_ = dropped;
			if (dropped && emit)
				emit("info", "{\"text\":" + q("the watch plan has " + std::to_string(NODE_WATCH_MAX + dropped) + " entries; our node record carries " + std::to_string(NODE_WATCH_MAX) +
				                               ": the last " + std::to_string(dropped) + " (the schedule's first, then the modems') are left out") + "}");
		}
		issue(b);
	}
	housekeeping();
	area_housekeeping();
	if (have_key_) issue_area();   // (a backbone node: the summary of its area, from the records just taken in)
	if (have_key_) renew_aliases();
	alias_housekeeping();
	flood();
	if (dirty_) save();
	if (on_reach) {
		std::map<std::string, signum::transport::NodeReach> m;
		for (const auto &kv : held_)
			if (kv.first != me && routable(kv.first) && !kv.second.rec.body.reach.empty()) m[kv.first] = kv.second.rec.body.reach;
		on_reach(std::move(m));
	}
	if (on_positions) {
		std::vector<NodePos> v;
		for (const auto &kv : held_)
			if (kv.first != me && routable(kv.first) && kv.second.rec.body.has_pos) {
				const NodeBody &b = kv.second.rec.body;
				v.push_back({kv.first, b.lat, b.lon, b.prec, b.grid, kv.second.rec.env.iss});
			}
		on_positions(std::move(v));
	}
}

// ---------------------------------------------------------------- our watch plan

std::string Nodes::set_watch(const std::vector<std::string> &lines)
{
	std::vector<std::string> keep;
	for (const std::string &l : lines) {
		if (l.find_first_not_of(" \t\r\n") == std::string::npos) continue;   // (a blank line)
		NodeWatch w;
		const std::string e = watch_parse(l, w);
		if (!e.empty()) return "watch: " + e;
		keep.push_back(w.text());
	}
	if (keep.size() > NODE_WATCH_MAX) return "watch: at most " + std::to_string(NODE_WATCH_MAX) + " entries";
	watch_lines = keep;
	return save_config();
}

std::string Nodes::set_auto_watch(const std::string &json)
{
	jsonm::Value v;
	if (!jsonm::parse(json, v) || v.kind != jsonm::Value::OBJ) return "bad watch";
	const jsonm::Value *l = v.get("listen");
	const bool listen = !l || (l->kind == jsonm::Value::BOOL ? l->b : l->n != 0);
	std::vector<NodeWatch> a;
	for (const char *k : {"modems", "sched"})   // (the order they are carried in: the modems before the schedule)
		if (const jsonm::Value *x = v.get(k); x && x->kind == jsonm::Value::ARR)
			for (const auto &e : x->a) {
				NodeWatch w;
				if (!w.from_json(e)) continue;
				w.src = k[0] == 'm' ? 'x' : 's';
				w.listen = w.listen && listen;   // (nothing is answered while sync does not listen)
				a.push_back(w);
			}
	auto_watch = a;
	return "";
}

std::vector<NodeWatch> Nodes::own_watch(size_t &dropped) const
{
	std::vector<NodeWatch> out;
	std::set<std::string> seen;
	dropped = 0;
	auto add = [&](const NodeWatch &w) {
		if (!seen.insert(w.key()).second) return;   // (the same entry from two sources: the first, the person's, wins)
		if (out.size() >= NODE_WATCH_MAX) { dropped++; return; }
		out.push_back(w);
	};
	for (const std::string &l : watch_lines) { NodeWatch w; if (watch_parse(l, w).empty()) add(w); }
	for (const NodeWatch &w : fixed_watch) add(w);
	for (const NodeWatch &w : auto_watch) add(w);
	return out;
}

std::string Nodes::watch_json() const
{
	size_t dropped = 0;
	const std::vector<NodeWatch> c = own_watch(dropped);
	auto texts = [](const std::vector<NodeWatch> &v) { std::vector<std::string> t; for (const NodeWatch &w : v) t.push_back(w.text()); return t; };
	std::vector<NodeWatch> x, s;
	for (const NodeWatch &w : auto_watch) (w.src == 'x' ? x : s).push_back(w);
	return "{\"declared\":" + strs_json(watch_lines, false) + ",\"fixed\":" + strs_json(texts(fixed_watch), false) + ",\"modems\":" + strs_json(texts(x), false) +
	       ",\"schedule\":" + strs_json(texts(s), false) + ",\"carried\":" + strs_json(texts(c), false) + ",\"dropped\":" + std::to_string(dropped) +
	       ",\"max\":" + std::to_string(NODE_WATCH_MAX) + "}";
}

std::string Nodes::held_json(const std::string &call, const Held &h) const
{
	const NodeRecord &r = h.rec;
	const NodeBody &b = r.body;
	auto p = pins_.find(call);
	char nb[200];
	std::snprintf(nb, sizeof nb, ",\"recv\":%.0f,\"age\":%.0f", h.recv, now_ - h.recv);
	std::string j = "{\"call\":" + q(call) + ",\"state\":" + q(state(call)) + ",\"seq\":" + i64(r.env.seq) + ",\"issued\":" + i64(r.env.iss) + ",\"expires\":" + i64(r.env.exp) +
	                ",\"from\":" + q(h.from) + nb + ",\"key\":" + q(key_fingerprint(b.key)) + ",\"key_b64\":" + q(key_b64(b.key)) +
	                ",\"signed\":" + (r.is_signed ? "true" : "false") + ",\"verified\":" + (r.is_signed && signing::built() ? "true" : "false") +
	                ",\"trust\":" + q(p == pins_.end() ? std::string() : call == me ? std::string("own") : p->second.how) + ",\"bytes\":" + std::to_string(r.encode(true).size());
	// the flavor its record names (compatibility.md), and why a newer record of it was refused, if one was
	auto o = other_.find(call);
	j += ",\"area\":" + q(b.area) + ",\"backbone\":" + (b.bb ? "true" : "false");   // (areas: routing.md)
	j += ",\"kind\":" + q(b.kd) + ",\"kind_words\":" + strs_json(kind_words(b.kd), false);   // (fixed, portable, mobile: nodes.md)
	j += std::string(",\"emergency_power\":") + (kd_power(b.kd) ? "true" : "false");   // (nodes.md "Emergency power")
	j += ",\"flavor\":" + q(b.flavor.flavor) + ",\"flavor_said\":" + (b.flavor.said ? "true" : "false") +
	     ",\"flavor_note\":" + q(o != other_.end() && o->second.seq > r.env.seq ? o->second.why : std::string());
	if (b.has_pos) {
		std::snprintf(nb, sizeof nb, ",\"pos\":{\"lat\":%.5f,\"lon\":%.5f,\"precision\":%s,\"grid\":%s}", b.lat, b.lon, q(b.prec).c_str(), q(b.grid).c_str());
		j += nb;
	}
	j += ",\"labels\":[";
	for (size_t i = 0; i < b.labels.size(); i++) {
		bool g = b.labels[i].group;
		const bool ok = label_granted(r, b.labels[i].name, g);
		j += (i ? "," : "") + std::string("{\"name\":") + q(b.labels[i].name) + ",\"group\":" + (g ? "true" : "false") + ",\"controlled\":" +
		     (controlled.count(b.labels[i].name) ? "true" : "false") + ",\"proven\":" + (ok ? "true" : "false") + "}";
	}
	j += "],\"links\":[";
	for (size_t i = 0; i < b.links.size(); i++) {
		const NodeLink &l = b.links[i];
		std::snprintf(nb, sizeof nb, ",\"bps\":%.0f,\"at\":%lld,\"hours\":%u,\"last\":%lld,\"q\":%.2f,\"rf\":%s,\"mesh\":%s}", l.bps, (long long)l.at, l.hours, (long long)l.last, l.q,
		              transport_rf(l.tr) ? "true" : "false", transport_mesh(l.tr) ? "true" : "false");
		j += (i ? "," : "") + std::string("{\"peer\":") + q(l.peer) + ",\"transport\":" + q(l.tr) + ",\"channel\":" + q(l.ch) + nb;
	}
	j += "],\"services\":" + strs_json(b.services, false) + ",\"store\":" + std::to_string(b.store) + ",\"revoked\":" + (b.revoked ? "true" : "false");
	j += ",\"reach\":{\"tk\":" + q(b.reach.tk) + ",\"direct\":" + strs_json(b.reach.a, false) + ",\"lan\":" + strs_json(b.reach.l, false) + ",\"relay\":" + q(b.reach.ro) + ",\"via\":" + strs_json(b.reach.via, false) + "}";
	// one call, several nodes: the call it proves it is a node of (op), and its setting of the call's mail home
	const bool opok = b.has_op && op_proven(r);
	j += ",\"base\":" + q(node_base_call(call)) + ",\"op_call\":" + q(b.op_call) + ",\"op_proven\":" + (opok ? "true" : "false") +
	     ",\"op_key\":" + q(b.has_op && b.op_signed ? key_fingerprint(b.op_key) : std::string()) + ",\"home\":" + q(b.home) + ",\"home_t\":" + i64(b.home_t);
	// post offices (postoffice.md): the ones it names, and what it offers
	j += ",\"po\":" + strs_json(b.po, false) + ",\"pof\":" + (b.has_pof ? b.pof.json() : std::string("null"));
	if (!b.po.empty()) {
		const PoView pv = post_office(call);
		j += ",\"po_ok\":" + strs_json(pv.offices, false) + ",\"po_note\":" + q(pv.note);
	}
	// the watch plan (nodes.md "The watch plan"): which transports and frequencies, at what UTC times of day
	j += ",\"watch\":[";
	for (size_t i = 0; i < b.watch.size(); i++) {
		const NodeWatch &w = b.watch[i];
		std::snprintf(nb, sizeof nb, ",\"khz\":%s,\"bw\":%d,\"from\":\"%02d:%02d\",\"to\":\"%02d:%02d\",\"listen\":%s,\"now\":%s", khz_text(w.khz).c_str(), w.bw,
		              w.from / 60, w.from % 60, w.to / 60, w.to % 60, w.listen ? "true" : "false", w.active_at(int64_t(now_)) ? "true" : "false");
		j += (i ? "," : "") + std::string("{\"transport\":") + q(w.tr) + nb + ",\"mode\":" + q(w.mode) + ",\"days\":" + q(w.days_text()) +
		     ",\"source\":" + q(w.src == 's' ? "schedule" : w.src == 'x' ? "modem" : w.src == 'm' ? "declared" : "") + ",\"text\":" + q(w.text()) + "}";
	}
	j += "]";
	// the record as it travels, for the expert's read-only view (the envelope and the body as signed)
	j += ",\"raw_env\":" + q(r.env_bytes) + ",\"raw_body\":" + q(r.body_bytes) + "}";
	return j;
}

std::string Nodes::list_json() const
{
	now_ = now();
	std::string j = "{\"me\":" + q(me) + ",\"key\":" + q(have_key_ ? key_fingerprint(pub_) : std::string()) + ",\"key_b64\":" + q(have_key_ ? key_b64(pub_) : std::string()) +
	                ",\"config\":" + config_json() + ",\"kind\":{\"saved\":" + q(kind) + ",\"run\":" + q(my_kind()) + ",\"fixed\":" + (fixed_kind.empty() ? "false" : "true") +
	                "},\"power\":{\"saved\":" + (emergency_power ? "true" : "false") + ",\"run\":" + (my_power() ? "true" : "false") +
	                ",\"fixed\":" + (fixed_power >= 0 ? "true" : "false") + "},\"nodes\":[";
	bool f = true;
	for (auto &kv : held_) { j += (f ? "" : ",") + held_json(kv.first, kv.second); f = false; }
	j += "],\"refused\":[";
	f = true;
	for (auto &kv : refused_) {
		char b[64];
		std::snprintf(b, sizeof b, "%.0f", kv.second.t);
		ed25519::Pub k;
		j += (f ? "" : ",") + std::string("{\"call\":") + q(kv.first) + ",\"why\":" + q(kv.second.why) + ",\"key\":" + q(key_from_b64(kv.second.key, k) ? key_fingerprint(k) : std::string()) + ",\"t\":" + b + "}";
		f = false;
	}
	j += "],\"revocations\":[";
	f = true;
	for (auto &kv : revs_) {
		j += (f ? "" : ",") + std::string("{\"call\":") + q(kv.first) + ",\"key\":" + q(key_fingerprint(kv.second.rec.body.key)) + ",\"why\":" + q(kv.second.rec.body.why) +
		     ",\"issued\":" + i64(kv.second.rec.env.iss) + ",\"expires\":" + i64(kv.second.rec.env.exp) + "}";
		f = false;
	}
	j += "],\"labels\":{";
	std::set<std::string> names;
	for (auto &kv : held_) for (const NodeLabel &l : kv.second.rec.body.labels) names.insert(l.name);
	f = true;
	for (const std::string &n : names) {
		const LabelView lv = label(n);
		j += (f ? "" : ",") + q(n) + ":{\"holders\":" + strs_json(lv.holders, false) + ",\"group\":" + (lv.group ? "true" : "false") + ",\"controlled\":" +
		     (controlled.count(n) ? "true" : "false") + ",\"note\":" + q(lv.note) + "}";
		f = false;
	}
	// calls with more than one node: their proven nodes and mail home
	j += "},\"calls\":{";
	std::set<std::string> bases;
	for (auto &kv : held_) if (kv.second.rec.body.has_op) bases.insert(node_base_call(kv.first));
	f = true;
	for (const std::string &c : bases) {
		const CallView cv = call_view(c);
		if (cv.members.empty()) continue;
		j += (f ? "" : ",") + q(c) + ":{\"members\":" + strs_json(cv.members, false) + ",\"home\":" + q(cv.home) + ",\"note\":" + q(cv.note) + "}";
		f = false;
	}
	j += "},\"op_refused\":[";
	f = true;
	for (auto &kv : op_told_) {
		if (kv.second.empty()) continue;
		ed25519::Pub k;
		j += (f ? "" : ",") + std::string("{\"node\":") + q(kv.first) + ",\"call\":" + q(node_base_call(kv.first)) + ",\"key\":" + q(key_from_b64(kv.second, k) ? key_fingerprint(k) : std::string()) + "}";
		f = false;
	}
	j += "],\"operator\":" + q(my_operator()) + ",\"call_key\":" + q(call_key_fp()) + ",\"home\":" + q(home) + ",\"post_office\":" + po_json() + ",\"aliases\":" + aliases_json() + ",\"watch\":" + watch_json();
	// the network flavor (compatibility.md): ours with every format's version, and the stations on another one
	j += ",\"compat\":" + signum::flavor::status_json() + ",\"other_flavor\":" + other_flavor_json();
	j += ",\"areas\":" + areas_json();   // (areas: routing.md "Areas and the backbone")
	return j + "}";
}

std::string Nodes::other_flavor_json() const
{
	std::string j = "[";
	bool f = true;
	for (auto &kv : other_) {
		char b[64];
		std::snprintf(b, sizeof b, "%.0f", kv.second.t);
		j += (f ? "" : ",") + std::string("{\"call\":") + q(kv.first) + ",\"flavor\":" + q(kv.second.flavor) + ",\"mine\":" + q(signum::flavor::mine()) +
		     ",\"why\":" + q(kv.second.why) + ",\"from\":" + q(kv.second.from) + ",\"seq\":" + i64(kv.second.seq) + ",\"t\":" + b + "}";
		f = false;
	}
	return j + "]";
}

}  // namespace hfsync
