// bundle.cpp: the bundle layer (bundle.hpp, docs/md/bundles.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "os_compat.hpp"
#include "bundle.hpp"
#include "sha256.hpp"
#include "signing.hpp"
#include "../util/flavors.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>

namespace hfsync {

namespace {

const double KEEP_FINAL_S = 7 * 86400;   // a record with a final status stays listed this long

// A JSON string for the GUI / API: valid UTF-8 as it is, any other byte as \u00XX (always valid text).
std::string q(const std::string &s)
{
	std::string o = "\"";
	for (size_t i = 0; i < s.size();) {
		const unsigned char c = (unsigned char)s[i];
		if (c == '"') { o += "\\\""; i++; continue; }
		if (c == '\\') { o += "\\\\"; i++; continue; }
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
// The same, byte for byte: bytes 0x80-0xFF go as they are (UTF-8 stays UTF-8, and any other byte comes back from
// the parser unchanged); only " \ and control characters are escaped. For the header and the index (8-bit clean:
// jsonm::quote sends 0x80-0xFF as \u00XX, which parses back as a different, 2-byte character). What goes to the
// GUI uses q (escaped: always valid text).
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
std::string i64(int64_t v) { return std::to_string((long long)v); }
std::string up(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
bool slurp(const std::string &p, std::string &out) { return LimitsStore::slurp(p, out); }
bool put_file(const std::string &p, const std::string &d) { return LimitsStore::write_file(p, d); }
bool exists(const std::string &p) { struct stat st; return ::stat(p.c_str(), &st) == 0; }
bool is_dir(const std::string &p) { struct stat st; return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
bool ends_with(const std::string &s, const std::string &e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
std::string base_name(const std::string &p) { const size_t k = p.rfind('/'); return k == std::string::npos ? p : p.substr(k + 1); }
std::string id8(const std::string &id) { return id.substr(0, 8); }

std::vector<std::string> list_dir(const std::string &d, bool dirs)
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

void rm_tree(const std::string &d)
{
	for (const std::string &f : list_dir(d, false)) ::unlink((d + "/" + f).c_str());
	for (const std::string &s : list_dir(d, true)) rm_tree(d + "/" + s);
	::rmdir(d.c_str());
}

std::string fmt_utc(double t)
{
	if (!(t > 0)) return "-";
	const time_t tt = time_t(t);
	struct tm g;
	gmtime_r(&tt, &g);
	char b[40];
	std::strftime(b, sizeof b, "%Y-%m-%d %H:%MZ", &g);
	return b;
}
std::string stamp(double t)
{
	const time_t tt = time_t(t);
	struct tm g;
	gmtime_r(&tt, &g);
	char b[40];
	std::strftime(b, sizeof b, "%Y%m%d-%H%M%S", &g);
	return b;
}

std::string nonce8()
{
	static std::random_device rd;
	char b[16];
	std::snprintf(b, sizeof b, "%08x", unsigned(rd()));
	return b;
}

std::string strarr(const std::vector<std::string> &v)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + qb(v[i]);
	return j + "]";
}

std::vector<std::string> get_strs(const jsonm::Value *v)
{
	std::vector<std::string> o;
	if (v && v->kind == jsonm::Value::ARR)
		for (auto &x : v->a) if (x.kind == jsonm::Value::STR) o.push_back(x.s);
	return o;
}

std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && std::isspace((unsigned char)s[a])) a++;
	while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
	return s.substr(a, b - a);
}

// any bytes as lower-case hex, and back ("" when it is not hex: odd length, another character)
std::string hx(const std::string &b)
{
	static const char *d = "0123456789abcdef";
	std::string o;
	for (unsigned char c : b) { o += d[c >> 4]; o += d[c & 15]; }
	return o;
}
std::string unhx(const std::string &h)
{
	auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
	if (h.size() % 2) return "";
	std::string o;
	for (size_t i = 0; i < h.size(); i += 2) {
		const int a = v(h[i]), b = v(h[i + 1]);
		if (a < 0 || b < 0) return "";
		o += char(a * 16 + b);
	}
	return o;
}
std::string join(const std::vector<std::string> &v, const char *sep = ", ")
{
	std::string o;
	for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i];
	return o;
}

}  // namespace

std::string json_quote_bytes(const std::string &s) { return qb(s); }

// ---------------------------------------------------------------- the format

std::string json_value_text(const jsonm::Value &v)
{
	switch (v.kind) {
	case jsonm::Value::NUL: return "null";
	case jsonm::Value::BOOL: return v.b ? "true" : "false";
	case jsonm::Value::NUM: {
		char b[40];
		if (std::fabs(v.n) < 9.0e15 && v.n == std::floor(v.n)) std::snprintf(b, sizeof b, "%lld", (long long)v.n);
		else std::snprintf(b, sizeof b, "%.17g", v.n);
		return b;
	}
	case jsonm::Value::STR: return qb(v.s);
	case jsonm::Value::ARR: {
		std::string j = "[";
		for (size_t i = 0; i < v.a.size(); i++) j += (i ? "," : "") + json_value_text(v.a[i]);
		return j + "]";
	}
	case jsonm::Value::OBJ: {
		std::string j = "{";
		bool f = true;
		for (auto &kv : v.o) { j += (f ? "" : ",") + qb(kv.first) + ":" + json_value_text(kv.second); f = false; }
		return j + "}";
	}
	}
	return "null";
}

std::string BundleHeader::json() const
{
	std::string j = "{\"v\":" + std::to_string(v) + ",\"id\":" + qb(id) + ",\"src\":" + qb(src) + ",\"dst\":" + strarr(dst) + ",\"type\":" + qb(type) +
	                ",\"prio\":" + std::to_string(prio) + ",\"created\":" + i64(created) + ",\"expires\":" + i64(expires) + ",\"hops\":" + std::to_string(hops) +
	                ",\"path\":" + strarr(path) + ",\"size\":" + i64(size) + ",\"hash\":" + qb(hash) + ",\"name\":" + qb(name) + ",\"key\":" + qb(key) +
	                ",\"nonce\":" + qb(nonce) + ",\"chunk\":[" + std::to_string(chunk) + "," + std::to_string(chunks) + "]";
	if (chunks > 1) j += ",\"whole\":{\"hash\":" + qb(whole_hash) + ",\"size\":" + i64(whole_size) + "}";
	j += ",\"sig\":" + qb(sig);
	if (!dmask.empty()) j += ",\"dm\":" + qb(hx(dmask));            // (a copy of a destination set: which it carries)
	if (!stage_at.empty()) j += ",\"sa\":" + qb(stage_at);          // (staging: routing.md "Portable and mobile destinations")
	if (!stage_set.empty()) j += ",\"ss\":" + strarr(stage_set);
	for (auto &kv : extra) j += "," + qb(kv.first) + ":" + kv.second;
	return j + "}";
}

bool BundleHeader::from_json(const jsonm::Value &v, std::string &err)
{
	if (v.kind != jsonm::Value::OBJ) { err = "the header is not an object"; return false; }
	static const std::set<std::string> known = {"v", "id", "src", "dst", "type", "prio", "created", "expires", "hops", "path", "size", "hash",
	                                            "name", "key", "nonce", "chunk", "whole", "sig", "dm", "sa", "ss"};
	for (const char *k : {"id", "src", "dst", "type", "prio", "created", "expires", "hops", "path", "size", "hash"})
		if (!v.has(k)) { err = std::string("the header has no ") + k; return false; }
	this->v = int(v.num("v", 1));
	id = v.str("id");
	src = v.str("src");
	dst = get_strs(v.get("dst"));
	type = v.str("type");
	prio = int(v.num("prio", 4));
	created = int64_t(v.num("created"));
	expires = int64_t(v.num("expires"));
	hops = int(v.num("hops", 8));
	path = get_strs(v.get("path"));
	size = int64_t(v.num("size", -1));
	hash = v.str("hash");
	name = v.str("name");
	key = v.str("key");
	nonce = v.str("nonce");
	sig = v.str("sig");
	dmask = unhx(v.str("dm"));
	stage_at = v.str("sa");
	stage_set = get_strs(v.get("ss"));
	chunk = 0;
	chunks = 1;
	if (const jsonm::Value *c = v.get("chunk"))
		if (c->kind == jsonm::Value::ARR && c->a.size() == 2) { chunk = int(c->a[0].n); chunks = int(c->a[1].n); }
	if (const jsonm::Value *w = v.get("whole")) { whole_hash = w->str("hash"); whole_size = int64_t(w->num("size")); }
	extra.clear();
	for (auto &kv : v.o) if (!known.count(kv.first)) extra[kv.first] = json_value_text(kv.second);
	if (id.size() != 32 || src.empty() || dst.empty() || type.empty()) { err = "the header's id, source, destination or type is missing"; return false; }
	if (dst.size() > 255) { err = "more than 255 destinations"; return false; }
	if (carried().empty()) { err = "a copy that carries none of its destinations"; return false; }
	if (prio < 0 || prio > 6) { err = "class " + std::to_string(prio) + " is not 0-6"; return false; }
	if (chunks < 1 || chunk < 0 || chunk >= chunks || chunks > 100000) { err = "a bad chunk index"; return false; }
	if (hops < 1 || hops > 64) { err = "a bad hop limit"; return false; }
	return true;
}

// Over what never changes on the way (not the path, not the class: a forwarding station may lower it).
std::string BundleHeader::compute_id() const
{
	Sha256 s;
	std::string d;
	for (size_t i = 0; i < dst.size(); i++) d += (i ? "," : "") + dst[i];
	const std::string t = "SGNB-ID1\n" + src + "\n" + d + "\n" + type + "\n" + i64(created) + "\n" + i64(expires) + "\n" + nonce + "\n" + hash + "\n" +
	                      std::to_string(chunk) + "/" + std::to_string(chunks) + "\n" + key + "\n" + whole_hash + "\n" + name + "\n";
	s.update(t);
	return s.hex().substr(0, 32);
}

std::string BundleHeader::file_name() const { return std::to_string(prio) + "-" + id.substr(0, BUNDLE_NAME_ID) + BUNDLE_EXT; }

// ---------------------------------------------------------------- destination sets (bundles.md "One bundle for many destinations")

namespace {
bool mask_bit(const std::string &m, size_t i) { return i / 8 < m.size() && (((unsigned char)m[i / 8] >> (i % 8)) & 1); }
}  // namespace

std::string BundleHeader::dest() const
{
	if (dst.empty()) return std::string();
	if (!dmask.empty())
		for (size_t i = 0; i < dst.size(); i++) if (mask_bit(dmask, i)) return dst[i];
	return dst[0];
}

std::vector<std::string> BundleHeader::carried() const
{
	if (dmask.empty()) return dst;
	std::vector<std::string> v;
	for (size_t i = 0; i < dst.size(); i++) if (mask_bit(dmask, i)) v.push_back(dst[i]);
	return v;
}

bool BundleHeader::carries(const std::string &d) const
{
	for (size_t i = 0; i < dst.size(); i++) if (dst[i] == d) return dmask.empty() || mask_bit(dmask, i);
	return false;
}

void BundleHeader::carry(const std::vector<std::string> &d)
{
	std::string m((dst.size() + 7) / 8, '\0');
	size_t n = 0;
	for (size_t i = 0; i < dst.size(); i++)
		if (std::find(d.begin(), d.end(), dst[i]) != d.end()) { m[i / 8] = char((unsigned char)m[i / 8] | (1u << (i % 8))); n++; }
	dmask = n == dst.size() ? std::string() : m;
}

std::string BundleHeader::dest_text() const
{
	const std::vector<std::string> v = carried();
	if (v.size() <= 1) return dest();
	if (v.size() == 2) return v[0] + ", " + v[1];
	return v[0] + ", " + v[1] + " and " + std::to_string(v.size() - 2) + " more";
}

std::string bundle_payload_hash(const std::string &p)
{
	Sha256 s;
	s.update(p);
	return s.hex().substr(0, 32);
}

// ---------------------------------------------------------------- format 2 (docs/md/bundles.md, byte by byte)

namespace {

enum : uint32_t { TAG_NAME = 1, TAG_KEY = 2, TAG_SIG = 3, TAG_EXTRA = 4, TAG_INET = 5, TAG_GRP = 6, TAG_GID = 7, TAG_NET = 8, TAG_PO = 9,
                  TAG_DMASK = 10, TAG_STAGE_AT = 11, TAG_STAGE_SET = 12 };
// type codes (0: the type's name follows as a string)
const char *const TYPES[] = {"", "file", "msg", "receipt", "custody", "form", "fill", "formreq", "mail"};
constexpr int NTYPES = int(sizeof TYPES / sizeof TYPES[0]);

void put_var(std::string &o, uint64_t v) { while (v >= 0x80) { o += char(0x80 | (v & 0x7F)); v >>= 7; } o += char(v); }
bool get_var(const std::string &b, size_t &i, size_t end, uint64_t &v)
{
	v = 0;
	for (int s = 0; s < 64; s += 7) {
		if (i >= end) return false;
		const unsigned char c = (unsigned char)b[i++];
		v |= uint64_t(c & 0x7F) << s;
		if (!(c & 0x80)) return true;
	}
	return false;
}
bool put_s8(std::string &o, const std::string &s) { if (s.size() > 255) return false; o += char(s.size()); o += s; return true; }
bool get_s8(const std::string &b, size_t &i, size_t end, std::string &s)
{
	if (i >= end) return false;
	const size_t n = (unsigned char)b[i++];
	if (n > end - i) return false;
	s.assign(b, i, n);
	i += n;
	return true;
}
void put_tag(std::string &o, uint32_t tag, const std::string &v) { put_var(o, tag); put_var(o, v.size()); o += v; }
int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
// lower-case hex of exactly 2n digits -> n bytes ("" when it is not)
std::string unhex(const std::string &h, size_t n)
{
	if (h.size() != 2 * n) return "";
	std::string o;
	for (size_t i = 0; i < n; i++) {
		const int a = hexv(h[2 * i]), b = hexv(h[2 * i + 1]);
		if (a < 0 || b < 0) return "";
		o += char(a * 16 + b);
	}
	return o;
}
std::string tohex(const std::string &b)
{
	static const char *d = "0123456789abcdef";
	std::string o;
	for (unsigned char c : b) { o += d[c >> 4]; o += d[c & 15]; }
	return o;
}
// a JSON string value as format 1 keeps it (qb), or false when it is something else
bool json_str(const std::string &text, std::string &s)
{
	jsonm::Value v;
	if (!jsonm::parse(text, v) || v.kind != jsonm::Value::STR || qb(v.s) != text) return false;
	s = v.s;
	return true;
}

// The header without the magic, the format byte and the length; false when a value does not fit format 2.
bool encode2(const BundleHeader &h, std::string &o)
{
	if (h.v != BUNDLE_HEADER_V || h.prio < 0 || h.prio > 6 || h.hops < 1 || h.hops > 255 || h.dst.empty() || h.dst.size() > 255 || h.path.size() > 127) return false;
	if (h.created < BUNDLE_EPOCH || h.created - BUNDLE_EPOCH > int64_t(0xFFFFFFFF) || h.expires < h.created) return false;
	const std::string idb = unhex(h.id, 16), nonce = unhex(h.nonce, 4);
	if (idb.empty() || nonce.empty() || h.chunks < 1 || h.chunk < 0) return false;
	o.append(idb, 0, 4);                                            // check: the id's first 4 bytes
	int code = 0;
	for (int k = 1; k < NTYPES; k++) if (h.type == TYPES[k]) code = k;
	o += char(h.prio | (code << 3));
	if (!code && !put_s8(o, h.type)) return false;
	o += char(h.hops);
	const uint32_t c = uint32_t(h.created - BUNDLE_EPOCH);
	for (int s = 24; s >= 0; s -= 8) o += char((c >> s) & 0xFF);
	const int64_t life = h.expires - h.created;
	put_var(o, life == bundle_lifetime(h.prio) ? 0 : uint64_t(life) + 1);
	o += nonce;
	if (!put_s8(o, h.src)) return false;
	o += char(h.dst.size());
	for (const std::string &d : h.dst) if (!put_s8(o, d)) return false;
	const bool skip = !h.path.empty() && h.path[0] == h.src;       // the source first: not written twice
	o += char(h.path.size() | (skip ? 0x80 : 0));
	for (size_t i = skip ? 1 : 0; i < h.path.size(); i++) if (!put_s8(o, h.path[i])) return false;
	put_var(o, uint64_t(h.chunks));
	if (h.chunks > 1) {
		const std::string wh = unhex(h.whole_hash, 16);
		if (wh.empty() || h.whole_size < 0) return false;
		put_var(o, uint64_t(h.chunk));
		put_var(o, uint64_t(h.whole_size));
		o += wh;
	} else if (!h.whole_hash.empty() || h.whole_size) return false;
	if (!h.name.empty()) put_tag(o, TAG_NAME, h.name);
	if (!h.key.empty()) put_tag(o, TAG_KEY, h.key);
	if (!h.sig.empty()) put_tag(o, TAG_SIG, h.sig);
	for (auto &kv : h.extra) {
		std::string s;
		if (kv.first == "inet" && kv.second == "true") { put_tag(o, TAG_INET, ""); continue; }
		if (kv.first == "grp" && json_str(kv.second, s)) { put_tag(o, TAG_GRP, s); continue; }
		if (kv.first == "gid" && json_str(kv.second, s) && !unhex(s, 16).empty()) { put_tag(o, TAG_GID, unhex(s, 16)); continue; }
		if (kv.first == "net" && json_str(kv.second, s)) { put_tag(o, TAG_NET, s); continue; }   // (a training network: training.md)
		if (kv.first == "po") {   // (post offices: postoffice.md; one byte of flags)
			const long f = std::strtol(kv.second.c_str(), nullptr, 10);
			if (f > 0 && f < 256) { put_tag(o, TAG_PO, std::string(1, char(f))); continue; }
		}
		std::string v;
		if (!put_s8(v, kv.first)) return false;
		put_tag(o, TAG_EXTRA, v + kv.second);
	}
	// a copy of a destination set: which destinations it carries (format 3 only); staging (any format)
	if (!h.dmask.empty()) { if (h.dst.size() < 2) return false; put_tag(o, TAG_DMASK, h.dmask); }
	if (!h.stage_at.empty()) put_tag(o, TAG_STAGE_AT, h.stage_at);
	if (!h.stage_set.empty()) {
		std::string v;
		put_var(v, h.stage_set.size());
		for (const std::string &s : h.stage_set) if (!put_s8(v, s)) return false;
		put_tag(o, TAG_STAGE_SET, v);
	}
	for (auto &t : h.tags) put_tag(o, t.first, t.second);
	return true;
}

bool decode2(const std::string &b, size_t i, size_t end, BundleHeader &h, std::string &chk, std::string &err)
{
	auto bad = [&](const char *what) { err = std::string("format 2: ") + what; return false; };
	h = BundleHeader();
	h.fmt = 2;
	if (end - i < 4 + 1 + 1 + 4 + 1 + 4) return bad("the header is too short");
	chk.assign(b, i, 4);
	i += 4;
	const int tp = (unsigned char)b[i++];
	h.prio = tp & 7;
	const int code = tp >> 3;
	if (code >= NTYPES) return bad("an unknown type code");
	if (code) h.type = TYPES[code];
	else if (!get_s8(b, i, end, h.type)) return bad("the type");
	if (end - i < 5) return bad("the header is too short");
	h.hops = (unsigned char)b[i++];
	uint32_t c = 0;
	for (int k = 0; k < 4; k++) c = (c << 8) | (unsigned char)b[i++];
	h.created = BUNDLE_EPOCH + int64_t(c);
	uint64_t life = 0;
	if (!get_var(b, i, end, life) || life > (uint64_t(1) << 40)) return bad("the lifetime");
	h.expires = h.created + (life == 0 ? bundle_lifetime(h.prio) : int64_t(life - 1));
	if (end - i < 4) return bad("the nonce");
	h.nonce = tohex(b.substr(i, 4));
	i += 4;
	if (!get_s8(b, i, end, h.src)) return bad("the source");
	if (i >= end) return bad("the destinations");
	const int nd = (unsigned char)b[i++];
	for (int k = 0; k < nd; k++) { std::string d; if (!get_s8(b, i, end, d)) return bad("a destination"); h.dst.push_back(d); }
	if (i >= end) return bad("the path");
	const int pp = (unsigned char)b[i++];
	const int np = pp & 0x7F;
	if (pp & 0x80) { if (np < 1) return bad("the path"); h.path.push_back(h.src); }
	for (int k = (pp & 0x80) ? 1 : 0; k < np; k++) { std::string p; if (!get_s8(b, i, end, p)) return bad("the path"); h.path.push_back(p); }
	uint64_t n = 0;
	if (!get_var(b, i, end, n) || n < 1 || n > 100000) return bad("the chunk count");
	h.chunks = int(n);
	if (h.chunks > 1) {
		uint64_t k = 0, ws = 0;
		if (!get_var(b, i, end, k) || !get_var(b, i, end, ws) || k >= n || end - i < 16) return bad("the chunk");
		h.chunk = int(k);
		h.whole_size = int64_t(ws);
		h.whole_hash = tohex(b.substr(i, 16));
		i += 16;
	}
	while (i < end) {
		uint64_t tag = 0, len = 0;
		if (!get_var(b, i, end, tag) || !get_var(b, i, end, len) || len > end - i || tag > 0xFFFFFFFF) return bad("a tag");
		const std::string v = b.substr(i, size_t(len));
		i += size_t(len);
		switch (tag) {
		case TAG_NAME: h.name = v; break;
		case TAG_KEY: h.key = v; break;
		case TAG_SIG: h.sig = v; break;
		case TAG_INET: h.extra["inet"] = "true"; break;
		case TAG_GRP: h.extra["grp"] = qb(v); break;
		case TAG_GID: if (v.size() != 16) return bad("the group id"); h.extra["gid"] = qb(tohex(v)); break;
		case TAG_NET: h.extra["net"] = qb(v); break;
		case TAG_PO: if (v.size() != 1) return bad("the post office flags"); h.extra["po"] = std::to_string((unsigned char)v[0]); break;
		case TAG_DMASK: if (v.empty() || v.size() > 32) return bad("the destination mask"); h.dmask = v; break;
		case TAG_STAGE_AT: h.stage_at = v; break;
		case TAG_STAGE_SET: {
			size_t j = 0;
			uint64_t n = 0;
			if (!get_var(v, j, v.size(), n) || n > 64) return bad("the staging stations");
			for (uint64_t k = 0; k < n; k++) { std::string s; if (!get_s8(v, j, v.size(), s)) return bad("the staging stations"); h.stage_set.push_back(s); }
			break;
		}
		case TAG_EXTRA: {
			size_t j = 0;
			std::string k;
			jsonm::Value jv;
			if (!get_s8(v, j, v.size(), k) || !jsonm::parse(v.substr(j), jv)) return bad("an extra key");
			h.extra[k] = v.substr(j);
			break;
		}
		default: h.tags.emplace_back(uint32_t(tag), v);   // a newer station's: kept and passed on
		}
	}
	return true;
}

std::string encode1(const BundleHeader &hh, const std::string &payload)
{
	const std::string h = hh.json();
	std::string o = BUNDLE_MAGIC;
	o += char(BUNDLE_FORMAT_JSON);
	const uint32_t n = uint32_t(h.size());
	o += char((n >> 24) & 0xFF);
	o += char((n >> 16) & 0xFF);
	o += char((n >> 8) & 0xFF);
	o += char(n & 0xFF);
	o += h;
	o += payload;
	return o;
}

}  // namespace

// ---------------------------------------------------------------- signatures (docs/md/bundles.md "Signatures")

// Each field as a varint length and its bytes (no separator a name could contain), in a fixed order.
std::string bundle_signed_bytes(const BundleHeader &h, const std::string &payload)
{
	std::string o = "signum-bundle-v1\n";
	auto f = [&o](const std::string &v) { put_var(o, v.size()); o += v; };
	auto x = [&h](const char *k) {
		auto it = h.extra.find(k);
		std::string v;
		return it != h.extra.end() && json_str(it->second, v) ? v : std::string();
	};
	f(h.src);
	put_var(o, h.dst.size());
	for (const std::string &d : h.dst) f(d);
	f(h.type);
	f(i64(h.created));
	f(i64(h.expires));
	f(h.nonce);
	f(h.hash);
	f(std::to_string(h.chunk) + "/" + std::to_string(h.chunks));
	f(h.key);
	f(h.whole_hash);
	f(i64(h.whole_size));
	f(h.name);
	Sha256 s;
	s.update(payload);
	f(s.hex());                         // the payload's whole SHA-256 (the id's hash is its first 128 bits)
	f(h.inet_ok() ? "1" : "");
	f(x("grp"));
	f(x("gid"));
	// a training network's bundle (docs/md/training.md) signs its network too (a real one's bytes are unchanged)
	if (!x("net").empty()) f("net:" + x("net"));
	return o;
}

int bundle_po_flags(const BundleHeader &h)
{
	auto it = h.extra.find("po");
	return it == h.extra.end() ? 0 : int(std::strtol(it->second.c_str(), nullptr, 10)) & 0xFF;
}

void bundle_set_po_flags(BundleHeader &h, int flags)
{
	if (flags & 0xFF) h.extra["po"] = std::to_string(flags & 0xFF);
	else h.extra.erase("po");
}

std::string bundle_net(const BundleHeader &h)
{
	auto it = h.extra.find("net");
	std::string v;
	if (it == h.extra.end()) return "";
	return json_str(it->second, v) ? v : it->second;   // (a value that is not a JSON string: never equal to a name)
}

void bundle_sign(Bundle &b, const ed25519::Seed &seed, const ed25519::Pub &pub)
{
	const ed25519::Sig g = ed25519::sign(seed, pub, bundle_signed_bytes(b.h, b.payload));
	b.h.sig = std::string(1, char(BUNDLE_SIG_ED25519)) + std::string(reinterpret_cast<const char *>(g.data()), g.size());
}

std::string bundle_check(const Bundle &b, const SignerKeys &k, std::string &why)
{
	why.clear();
	const BundleHeader &h = b.h;
	if (h.sig.empty()) { why = h.src + " did not sign it (an older version)"; return "unsigned"; }
	if ((unsigned char)h.sig[0] == BUNDLE_SIG_NONE) {
		if (h.sig.size() != 1) { why = "an unsigned bundle's signature field is " + std::to_string(h.sig.size()) + " bytes, not 1"; return "bad"; }
		why = h.src + " sent it unsigned (it runs without signing)";
		return "unsigned";
	}
	if ((unsigned char)h.sig[0] != BUNDLE_SIG_ED25519) { why = "a signature scheme not known here (" + std::to_string((unsigned char)h.sig[0]) + ")"; return "unknown"; }
	if (h.sig.size() != BUNDLE_SIG_BYTES) { why = "the signature is " + std::to_string(h.sig.size()) + " bytes, not " + std::to_string(BUNDLE_SIG_BYTES); return "bad"; }
	if (!k.known) { why = k.note.empty() ? "no node key for " + h.src + " here yet" : k.note; return "unknown"; }
	ed25519::Sig g;
	std::copy(h.sig.begin() + 1, h.sig.end(), reinterpret_cast<char *>(g.data()));
	const std::string m = bundle_signed_bytes(h, b.payload);
	for (const ed25519::Pub &p : k.keys) if (ed25519::verify(p, m, g)) return "verified";
	if (k.current) { why = "the signature does not match " + h.src + "'s node key"; return "bad"; }
	why = "the signature does not match the key held for " + h.src + (k.note.empty() ? std::string() : ", and " + k.note);
	return "unknown";
}

void bundle_attach_keys(Bundles &b, Nodes &n)
{
	b.sign_key = [&n](ed25519::Seed &s, ed25519::Pub &p) { return n.bundle_key(s, p); };
	b.signer = [&n](const std::string &call) { return n.signer(call); };
	b.call_view = [&n](const std::string &call) { return n.call_view(call); };   // (one call, several nodes)
	b.po_view = [&n](const std::string &dst) { return n.post_office(dst); };       // (post offices: postoffice.md)
	b.stage_view = [&n](const std::string &call) { return n.stage_view(call); };   // (portable/mobile destinations: routing.md)
	b.po_offer = [&n] { return n.po_offer; };
}

std::string bundle_encode(const Bundle &b)
{
	if (b.h.fmt != BUNDLE_FORMAT_JSON) {
		std::string h;
		if (encode2(b.h, h)) {
			std::string o = BUNDLE_MAGIC;
			o += char(b.h.multi() ? BUNDLE_FORMAT : BUNDLE_FORMAT_ONE);   // (3 only for a destination set: everything else stays 2)
			put_var(o, h.size());
			o += h;
			// it must read back as the same header (any value format 2 cannot hold exactly: format 1 instead)
			BundleHeader d;
			std::string chk, err;
			if (decode2(o, o.size() - h.size(), o.size(), d, chk, err)) {
				d.id = b.h.id;
				d.size = b.h.size;
				d.hash = b.h.hash;
				d.v = b.h.v;
				d.fmt = b.h.fmt;
				if (d.json() == b.h.json() && d.tags == b.h.tags) return o + b.payload;
			}
		}
	}
	return encode1(b.h, b.payload);
}

bool bundle_decode(const std::string &bytes, Bundle &b, std::string &err)
{
	if (bytes.size() < 6 || bytes.compare(0, 4, BUNDLE_MAGIC) != 0) { err = "not a bundle"; return false; }
	const int fmt = (unsigned char)bytes[4];
	if (fmt == BUNDLE_FORMAT_ONE || fmt == BUNDLE_FORMAT) {   // (2: one destination; 3: a destination set, the same layout)
		size_t i = 5;
		uint64_t n = 0;
		if (!get_var(bytes, i, bytes.size(), n) || n > 65536 || n > bytes.size() - i) { err = "a bad header length"; return false; }
		std::string chk;
		if (!decode2(bytes, i, i + size_t(n), b.h, chk, err)) return false;
		b.h.fmt = fmt;
		if (fmt == BUNDLE_FORMAT_ONE && (b.h.dst.size() != 1 || !b.h.dmask.empty())) { err = "format 2 carries one destination (a set is format 3)"; return false; }
		if (fmt == BUNDLE_FORMAT && b.h.dst.size() < 2) { err = "format 3 carries a destination set (one destination is format 2)"; return false; }
		if (b.h.dmask.size() > (b.h.dst.size() + 7) / 8 || b.h.carried().empty()) { err = "the destination mask does not fit the destinations"; return false; }
		b.payload = bytes.substr(i + size_t(n));
		b.h.size = int64_t(b.payload.size());
		b.h.hash = bundle_payload_hash(b.payload);
		b.h.id = b.h.compute_id();
		if (b.h.src.empty() || b.h.dst.empty() || b.h.type.empty()) { err = "the header's source, destination or type is missing"; return false; }
		if (b.h.prio > 6 || b.h.hops < 1 || b.h.hops > 64) { err = "a bad class or hop limit"; return false; }
		if (unhex(b.h.id, 16).compare(0, 4, chk) != 0) { err = "the id does not match the header (or the payload is damaged)"; return false; }
		return true;
	}
	if (fmt != BUNDLE_FORMAT_JSON) {   // (the reason names the side to update: docs/md/compatibility.md)
		err = signum::flavor::check(signum::flavor::Fmt::Bundle, fmt);
		if (err.empty()) err = "bundle format " + std::to_string(fmt) + " is not known here (this station reads formats 1 to 3)";
		return false;
	}
	if (bytes.size() < 9) { err = "not a bundle"; return false; }
	const uint32_t n = (uint32_t((unsigned char)bytes[5]) << 24) | (uint32_t((unsigned char)bytes[6]) << 16) | (uint32_t((unsigned char)bytes[7]) << 8) | uint32_t((unsigned char)bytes[8]);
	if (n > 65536 || size_t(n) > bytes.size() - 9) { err = "a bad header length"; return false; }
	jsonm::Value v;
	if (!jsonm::parse(bytes.substr(9, n), v)) { err = "the header is not JSON"; return false; }
	if (!b.h.from_json(v, err)) return false;
	if (b.h.dst.size() != 1 || !b.h.dmask.empty()) { err = "more than one destination (format 1 has one per bundle)"; return false; }
	b.h.fmt = BUNDLE_FORMAT_JSON;
	b.h.tags.clear();
	b.payload = bytes.substr(9 + n);
	if (int64_t(b.payload.size()) != b.h.size) { err = "the payload is " + std::to_string(b.payload.size()) + " bytes, the header says " + i64(b.h.size); return false; }
	if (bundle_payload_hash(b.payload) != b.h.hash) { err = "the payload's hash does not match"; return false; }
	if (b.h.compute_id() != b.h.id) { err = "the id does not match the header"; return false; }
	return true;
}

// ---------------------------------------------------------------- receipts

std::string bundle_receipts_encode(const std::vector<BundleReceipt> &v, int64_t created)
{
	// format 2 only when an entry names members (a destination set): every other receipt is byte for byte format 1
	bool mem = false;
	for (const BundleReceipt &r : v) mem |= !r.m.empty();
	std::string o(1, char(mem ? BUNDLE_RECEIPT_FORMAT : 1));
	put_var(o, v.size());
	for (const BundleReceipt &r : v) {
		std::string id = unhex(r.id.substr(0, 16), 8);
		if (id.size() != 8) id.assign(8, '\0');                   // (never: ids are 32 hex)
		o += id;
		const int s = r.status == "delivered" ? 0 : r.status == "failed" ? 1 : 2;
		o += char(s | (r.why.empty() ? 0 : 0x80) | (r.m.empty() ? 0 : 0x40));
		if (s == 2) put_s8(o, r.status.substr(0, 255));
		if (!r.m.empty()) {   // (format 2) the members it is about: a count, then each a string
			put_var(o, std::min<size_t>(r.m.size(), 255));
			for (size_t k = 0; k < r.m.size() && k < 255; k++) put_s8(o, r.m[k].substr(0, 255));
		}
		const int64_t d = r.t - created;
		put_var(o, d >= 0 ? uint64_t(d) << 1 : (uint64_t(-d) << 1) - 1);   // zigzag: the time against the receipt's
		if (!r.why.empty()) { put_var(o, r.why.size()); o += r.why; }
	}
	return o;
}

bool bundle_receipts_decode(const std::string &p, int64_t created, std::vector<BundleReceipt> &v, std::string &at)
{
	v.clear();
	at.clear();
	if (!p.empty() && p[0] == '{') {   // JSON (an older station)
		jsonm::Value j;
		if (!jsonm::parse(p, j)) return false;
		const jsonm::Value *rs = j.get("r");
		if (!rs || rs->kind != jsonm::Value::ARR) return false;
		at = j.str("at");
		for (const jsonm::Value &e : rs->a) v.push_back(BundleReceipt{e.str("id"), e.str("s"), e.str("why"), int64_t(e.num("t")), {}});
		return true;
	}
	if (p.empty() || (p[0] != 1 && p[0] != BUNDLE_RECEIPT_FORMAT)) return false;   // (a newer form: not read, the source resends)
	const bool v2 = p[0] == BUNDLE_RECEIPT_FORMAT;
	size_t i = 1;
	uint64_t n = 0;
	if (!get_var(p, i, p.size(), n) || n > p.size()) return false;
	for (uint64_t k = 0; k < n; k++) {
		if (p.size() - i < 9) return false;
		BundleReceipt r;
		r.id = tohex(p.substr(i, 8));
		i += 8;
		const int s = (unsigned char)p[i++];
		const int code = s & (v2 ? 0x3F : 0x7F);
		r.status = code == 0 ? "delivered" : code == 1 ? "failed" : "";
		if (code > 1 && !get_s8(p, i, p.size(), r.status)) return false;
		if (v2 && (s & 0x40)) {
			uint64_t nm = 0;
			if (!get_var(p, i, p.size(), nm) || nm > 255) return false;
			for (uint64_t k = 0; k < nm; k++) { std::string x; if (!get_s8(p, i, p.size(), x)) return false; r.m.push_back(x); }
		}
		uint64_t z = 0;
		if (!get_var(p, i, p.size(), z)) return false;
		r.t = created + ((z & 1) ? -int64_t((z + 1) >> 1) : int64_t(z >> 1));
		if (s & 0x80) {
			uint64_t l = 0;
			if (!get_var(p, i, p.size(), l) || l > p.size() - i) return false;
			r.why = p.substr(i, size_t(l));
			i += size_t(l);
		}
		v.push_back(r);
	}
	return true;
}

std::vector<Bundle> bundle_split(const Bundle &whole, int64_t max_payload)
{
	if (max_payload < 1) max_payload = 1;
	const int64_t sz = int64_t(whole.payload.size());
	if (sz <= max_payload) return {whole};
	const int n = int((sz + max_payload - 1) / max_payload);
	const int64_t per = (sz + n - 1) / n;   // even pieces
	std::vector<Bundle> v;
	for (int i = 0; i < n; i++) {
		Bundle c;
		c.h = whole.h;
		c.payload = whole.payload.substr(size_t(int64_t(i) * per), size_t(per));
		c.h.chunk = i;
		c.h.chunks = n;
		c.h.whole_hash = whole.h.hash;
		c.h.whole_size = sz;
		c.h.size = int64_t(c.payload.size());
		c.h.hash = bundle_payload_hash(c.payload);
		c.h.id = c.h.compute_id();
		v.push_back(std::move(c));
	}
	return v;
}

bool bundle_join(std::vector<Bundle> parts, Bundle &whole, std::string &err)
{
	if (parts.empty()) { err = "no chunks"; return false; }
	std::sort(parts.begin(), parts.end(), [](const Bundle &a, const Bundle &b) { return a.h.chunk < b.h.chunk; });
	const int n = parts[0].h.chunks;
	if (int(parts.size()) != n) { err = std::to_string(parts.size()) + " of " + std::to_string(n) + " chunks"; return false; }
	std::string p;
	for (int i = 0; i < n; i++) {
		if (parts[size_t(i)].h.chunk != i || parts[size_t(i)].h.chunks != n || parts[size_t(i)].h.whole_hash != parts[0].h.whole_hash) { err = "the chunks do not belong together"; return false; }
		p += parts[size_t(i)].payload;
	}
	if (int64_t(p.size()) != parts[0].h.whole_size || bundle_payload_hash(p) != parts[0].h.whole_hash) { err = "the whole file's hash does not match: not delivered"; return false; }
	whole.h = parts[0].h;
	whole.h.chunk = 0;
	whole.h.chunks = 1;
	whole.h.whole_hash.clear();
	whole.h.whole_size = 0;
	whole.h.size = int64_t(p.size());
	whole.h.hash = bundle_payload_hash(p);
	whole.h.id = whole.h.compute_id();
	whole.payload = std::move(p);
	return true;
}

std::string bundle_expiry_text(const BundleHeader &h) { return h.never() ? std::string("never") : fmt_utc(double(h.expires)); }

std::string bundle_expire_ttl(const std::string &expire, double now, int64_t &ttl)
{
	ttl = 0;
	std::string v = trim(expire);
	if (v.empty()) return "";
	ExpireSpec e;
	std::string why;
	if (!parse_expire(v, e, why)) return why;
	return expire_ttl(e, now, ttl);
}

int64_t bundle_lifetime(int prio)
{
	static const int64_t d = 86400;
	switch (prio) {
	case 0: return 7 * d;      // emergency
	case 1: return 7 * d;      // network control
	case 2: return 1 * d;      // propagation
	case 3: return 14 * d;     // priority
	default: return 30 * d;    // routine, bulk, background
	}
}

std::string bundle_norm_dest(const std::string &d0, std::string &err)
{
	const std::string d = trim(d0);
	if (d.empty()) { err = "no destination"; return ""; }
	if (d[0] == '@') {
		const std::string l = d.substr(1);
		if (l.empty() || l.size() > 32) { err = "a label is @ and 1-32 letters, digits, - or _"; return ""; }
		for (char c : l) if (!(std::isalnum((unsigned char)c) || c == '-' || c == '_')) { err = "a label is @ and 1-32 letters, digits, - or _"; return ""; }
		return "@" + up(l);
	}
	const std::string c = up(d);
	if (c.size() > 16) { err = d + " is not a call sign (too long)"; return ""; }
	for (char x : c) if (!(std::isalnum((unsigned char)x) || x == '/' || x == '-')) { err = d + " is not a call sign or an @label"; return ""; }
	return c;
}

std::string BundleRec::json() const
{
	char b[64];
	std::snprintf(b, sizeof b, "%.0f", updated);
	std::string j = "{\"id\":" + q(h.id) + ",\"key\":" + q(key.empty() ? h.id : key) + ",\"src\":" + q(h.src) + ",\"dst\":" + q(h.dest_text()) + ",\"type\":" + q(h.type) + ",\"prio\":" + std::to_string(h.prio) +
	                ",\"name\":" + q(h.name) + ",\"size\":" + i64(h.size) + ",\"created\":" + i64(h.created) + ",\"expires\":" + i64(h.expires) +
	                ",\"chunk\":[" + std::to_string(h.chunk) + "," + std::to_string(h.chunks) + "],\"role\":" + q(role) + ",\"status\":" + q(status) +
	                ",\"detail\":" + q(detail) + ",\"hop\":" + q(hop) + ",\"custody\":" + q(custody) + ",\"updated\":" + b + ",\"path\":" + strarr(h.path) +
	                ",\"origin\":" + q(origin) + ",\"original\":" + q(original) + ",\"resends\":" + std::to_string(resends);
	if (!route.empty() || eta > 0) {
		char e[96];
		std::snprintf(e, sizeof e, ",\"eta\":%.0f,\"hop_eta\":%.0f,\"internet\":%s", eta, hop_eta, internet ? "true" : "false");
		j += e + std::string(",\"route\":") + strarr(route);
	}
	if (group) {
		j += ",\"group\":true,\"members\":{";
		bool f = true;
		for (auto &m : members) { j += (f ? "" : ",") + q(m.first) + ":" + q(m.second); f = false; }
		j += "}";
	}
	if (h.multi()) {   // a destination set (bundles.md "One bundle for many destinations"): all of it, this copy's share, each member
		auto arr = [](const std::vector<std::string> &v) { std::string a = "["; for (size_t i = 0; i < v.size(); i++) a += (i ? "," : "") + q(v[i]); return a + "]"; };
		j += ",\"dsts\":" + arr(h.dst) + ",\"carry\":" + arr(h.carried()) + ",\"split\":" + q(split) + ",\"mstat\":{";
		bool f = true;
		for (auto &m : mstat) { j += (f ? "" : ",") + q(m.first) + ":{\"s\":" + q(m.second.first) + ",\"d\":" + q(m.second.second) + "}"; f = false; }
		j += "}";
	}
	if (!h.stage_at.empty() || !h.stage_set.empty()) {
		j += ",\"stage_at\":" + q(h.stage_at) + ",\"stage_set\":[";
		for (size_t i = 0; i < h.stage_set.size(); i++) j += (i ? "," : "") + q(h.stage_set[i]);
		j += "]";
	}
	auto gx = h.extra.find("grp");
	if (gx != h.extra.end()) j += ",\"grp\":" + gx->second;
	j += ",\"signed\":" + std::string(bundle_is_signed(h) ? "true" : "false");
	if (h.never()) j += ",\"never\":true";
	if (!sig.empty()) j += ",\"sig\":" + q(sig) + ",\"sig_why\":" + q(sig_why);
	if (!po.empty()) j += ",\"po\":" + q(po);
	if (!mbox.empty()) {
		std::snprintf(b, sizeof b, ",\"mbox_t\":%.0f", mbox_t);
		j += ",\"mbox\":" + q(mbox) + b + ",\"replica\":" + (replica ? "true" : "false") + ",\"rep\":" + q(rep) + ",\"rep_st\":" + q(rep_st);
	}
	std::snprintf(b, sizeof b, ",\"done\":%.0f,\"placed\":%.0f}", done, placed);
	return j + b;
}

// ---------------------------------------------------------------- the store

Bundles::Bundles(std::string root_, std::string mycall) : root(std::move(root_)), me(up(mycall)), dir(root + "/.hf-sync/bundles")
{
	load();
	load_config();
}

double Bundles::now() const { return clock ? clock() : double(::time(nullptr)); }

std::vector<std::string> Bundles::peers() const
{
	std::vector<std::string> v;
	for (const std::string &n : list_dir(root, true)) if (is_peer_dir_name(n)) v.push_back(n);
	return v;
}

bool Bundles::is_group(const std::string &d) const
{
	if (d.empty() || d[0] != '@') return false;
	return groups.count(d.substr(1)) > 0 || (label_view && label_view(d.substr(1)).group);
}

void Bundles::add_fixed()
{
	for (const std::string &l : fixed_labels) if (!groups.count(l)) labels.insert(l);
	for (const std::string &g : fixed_groups) { groups.insert(g); labels.erase(g); }
}

bool Bundles::for_me(const std::string &d) const
{
	if (call_view && !d.empty() && d[0] != '@' && d.find('-') == std::string::npos) {
		const CallView cv = call_view(d);   // the bare call of a call with several nodes: its mail home's, or any of its nodes'
		if (!cv.members.empty()) return cv.home.empty() ? std::find(cv.members.begin(), cv.members.end(), me) != cv.members.end() : cv.home == me;
	}
	if (d == me) return true;
	return !d.empty() && d[0] == '@' && (labels.count(d.substr(1)) > 0 || groups.count(d.substr(1)) > 0);
}

void Bundles::set_status(BundleRec &r, const std::string &st, const std::string &detail)
{
	if (r.status == st && r.detail == detail) return;
	r.status = st;
	r.detail = detail;
	r.updated = now_;
	if (r.final_() && !(r.done > 0)) r.done = now_;
	changed_.insert(r.key.empty() ? r.h.id : r.key);
	dirty_ = true;
	if (!r.statusf.empty()) status_files_.insert(r.statusf);
}

void Bundles::load_config()
{
	std::string s;
	if (!slurp(dir + "/config.json", s)) return;
	jsonm::Value v;
	if (!jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) return;
	routes.clear();
	if (const jsonm::Value *r = v.get("routes"))
		for (auto &kv : r->o) {
			std::string e;
			const std::string d = kv.first == "*" ? "*" : bundle_norm_dest(kv.first, e);
			const std::string h = kv.second.kind == jsonm::Value::STR ? bundle_norm_dest(kv.second.s, e) : "";
			if (!d.empty() && !h.empty() && h[0] != '@') routes[d] = h;
		}
	labels.clear();
	groups.clear();
	for (const std::string &l : get_strs(v.get("labels"))) {
		std::string e;
		const std::string n = bundle_norm_dest(l[0] == '@' ? l : "@" + l, e);
		if (!n.empty()) labels.insert(n.substr(1));
	}
	for (const std::string &l : get_strs(v.get("groups"))) {
		std::string e;
		const std::string n = bundle_norm_dest(l[0] == '@' ? l : "@" + l, e);
		if (!n.empty()) { groups.insert(n.substr(1)); labels.erase(n.substr(1)); }
	}
	if (v.num("expected_s", 0) > 0) expected_s = v.num("expected_s");
	if (v.num("resend_min_s", 0) > 0) resend_min_s = v.num("resend_min_s");
	if (v.num("resend_max_s", 0) > 0) resend_max_s = v.num("resend_max_s");
	if (v.get("internet_min_class") && v.num("internet_min_class") >= 0 && v.num("internet_min_class") <= 7) internet_min_class = int(v.num("internet_min_class"));
	if (v.num("hop_limit", 0) >= 1 && v.num("hop_limit", 0) <= 64) hop_limit = int(v.num("hop_limit"));
	if (const jsonm::Value *x = v.get("po_smarthost"); x && x->kind == jsonm::Value::BOOL) po_smarthost = x->b;
	if (const jsonm::Value *x = v.get("po_fallback"); x && x->kind == jsonm::Value::BOOL) po_fallback = x->b;
	if (v.num("po_fallback_h", 0) > 0) po_fallback_s = v.num("po_fallback_h") * 3600;
	if (const jsonm::Value *x = v.get("late_drop"); x && x->kind == jsonm::Value::BOOL) late_drop = x->b;
	if (const jsonm::Value *x = v.get("stage_kb"); x && x->kind == jsonm::Value::NUM && x->n >= 0) stage_max = int64_t(x->n * 1024);
	add_fixed();
}

std::string Bundles::config_json() const
{
	std::string j = "{\"routes\":{";
	bool f = true;
	for (auto &kv : routes) { j += (f ? "" : ",") + q(kv.first) + ":" + q(kv.second); f = false; }
	j += "},\"labels\":[";
	f = true;
	for (auto &l : labels) if (!fixed_labels.count(l)) { j += (f ? "" : ",") + q(l); f = false; }
	j += "],\"groups\":[";
	f = true;
	for (auto &l : groups) if (!fixed_groups.count(l)) { j += (f ? "" : ",") + q(l); f = false; }
	char b[400];
	std::snprintf(b, sizeof b, "],\"expected_s\":%.0f,\"resend_min_s\":%.0f,\"resend_max_s\":%.0f,\"internet_min_class\":%d,\"hop_limit\":%d,"
	              "\"po_smarthost\":%s,\"po_fallback\":%s,\"po_fallback_h\":%g,\"late_drop\":%s,\"stage_kb\":%g}", expected_s, resend_min_s, resend_max_s, internet_min_class, hop_limit,
	              po_smarthost ? "true" : "false", po_fallback ? "true" : "false", po_fallback_s / 3600, late_drop ? "true" : "false", double(stage_max) / 1024);
	return j + b;
}

bool Bundles::save_config() const { return put_file(dir + "/config.json", config_json()); }

std::string Bundles::set_route(const std::string &dst, const std::string &hop)
{
	load_config();
	std::string e;
	const std::string d = trim(dst) == "*" ? "*" : bundle_norm_dest(dst, e);
	if (d.empty()) return e;
	if (trim(hop).empty()) routes.erase(d);
	else {
		const std::string h = bundle_norm_dest(hop, e);
		if (h.empty()) return e;
		if (h[0] == '@') return "the next hop is a station, not a label";
		if (h == me) return "the next hop cannot be this station";
		routes[d] = h;
	}
	return save_config() ? "" : "cannot write " + dir + "/config.json";
}

std::string Bundles::set_labels(const std::vector<std::string> &l, const std::vector<std::string> *g)
{
	load_config();
	auto norm = [](const std::vector<std::string> &in, std::set<std::string> &out) -> std::string {
		for (const std::string &x0 : in) {
			const std::string x = trim(x0);
			if (x.empty()) continue;
			std::string e;
			const std::string d = bundle_norm_dest(x[0] == '@' ? x : "@" + x, e);
			if (d.empty()) return e;
			out.insert(d.substr(1));
		}
		return "";
	};
	std::set<std::string> n, ng;
	std::string e = norm(l, n);
	if (e.empty() && g) e = norm(*g, ng);
	if (!e.empty()) return e;
	if (g) {
		groups = ng;
		for (const std::string &x : groups) n.erase(x);   // (a label is one or the other)
	} else for (const std::string &x : n) groups.erase(x);
	labels = n;
	add_fixed();
	return save_config() ? "" : "cannot write " + dir + "/config.json";
}

void Bundles::load()
{
	idx_.clear();
	seen_.clear();
	dest_done_.clear();
	latest_.clear();
	taken_.clear();
	std::string s;
	if (!slurp(dir + "/index.json", s)) return;
	jsonm::Value v;
	if (!jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) return;
	if (const jsonm::Value *bs = v.get("bundles"))
		for (auto &kv : bs->o) {
			BundleRec r;
			std::string err;
			const jsonm::Value *h = kv.second.get("h");
			if (!h || !r.h.from_json(*h, err)) continue;
			const jsonm::Value &x = kv.second;
			r.role = x.str("role");
			r.status = x.str("status");
			r.detail = x.str("detail");
			r.hop = x.str("hop");
			r.tried = get_strs(x.get("tried"));
			r.late = get_strs(x.get("late"));
			r.custody = x.str("custody");
			r.placed = x.num("placed");
			r.done = x.num("done");
			r.updated = x.num("updated");
			r.origin = x.str("origin");
			r.original = x.str("original");
			if (r.original.compare(0, dir.size() + 6, dir + "/sent/") == 0) r.original = layout::sent_dir(root) + r.original.substr(dir.size() + 5);   // (layout.hpp: moved to ROOT/sent/)
			r.statusf = x.str("statusf");
			r.outn = x.str("out");
			r.stored = x.get("stored") && x.get("stored")->b;
			r.resends = int(x.num("resends"));
			r.eta = x.num("eta");
			r.hop_eta = x.num("hop_eta");
			r.back_s = x.num("back_s");
			r.route = get_strs(x.get("route"));
			r.internet = x.get("internet") && x.get("internet")->b;
			r.group = x.get("group") && x.get("group")->b;
			r.sig = x.str("sig");
			r.sig_why = x.str("sig_why");
			r.po = x.str("po");
			r.mbox = x.str("mbox");
			r.mbox_t = x.num("mbox_t");
			r.replica = x.get("replica") && x.get("replica")->b;
			r.rep = x.str("rep");
			r.rep_st = x.str("rep_st");
			r.rep_outn = x.str("rep_out");
			if (const jsonm::Value *m = x.get("members")) for (auto &mv : m->o) if (mv.second.kind == jsonm::Value::STR) r.members[mv.first] = mv.second.s;
			if (const jsonm::Value *m = x.get("mstat")) for (auto &mv : m->o) r.mstat[mv.first] = {mv.second.str("s"), mv.second.str("d")};
			r.split = x.str("split");
			r.key = kv.first;
			idx_[kv.first] = r;
		}
	if (const jsonm::Value *x = v.get("taken")) for (auto &kv : x->o) for (const std::string &d : get_strs(&kv.second)) taken_[kv.first].insert(d);
	if (const jsonm::Value *x = v.get("seen")) for (auto &kv : x->o) seen_[kv.first] = int64_t(kv.second.n);
	if (const jsonm::Value *x = v.get("dest")) for (auto &kv : x->o) dest_done_[kv.first] = kv.second.s;
	if (const jsonm::Value *x = v.get("latest")) for (auto &kv : x->o) latest_[kv.first] = int64_t(kv.second.n);
	if (const jsonm::Value *x = v.get("receipts_out"))
		for (auto &kv : x->o)
			for (auto &e : kv.second.a)
				if (e.kind == jsonm::Value::ARR && e.a.size() >= 4)
					receipts_out_[kv.first].push_back(Receipt{e.a[0].s, e.a[1].s, e.a[2].s, int64_t(e.a[3].n), e.a.size() > 4 ? get_strs(&e.a[4]) : std::vector<std::string>()});
}

void Bundles::save()
{
	std::string j = "{\"format\":1,\"me\":" + qb(me) + ",\"bundles\":{";
	bool f = true;
	char b[160];
	for (auto &kv : idx_) {
		const BundleRec &r = kv.second;
		std::snprintf(b, sizeof b, ",\"placed\":%.0f,\"done\":%.0f,\"updated\":%.0f,\"stored\":%s,\"resends\":%d", r.placed, r.done, r.updated, r.stored ? "true" : "false", r.resends);
		std::string g;
		if (r.eta > 0 || !r.route.empty()) {
			char e[128];
			std::snprintf(e, sizeof e, ",\"eta\":%.0f,\"hop_eta\":%.0f,\"back_s\":%.0f,\"internet\":%s", r.eta, r.hop_eta, r.back_s, r.internet ? "true" : "false");
			g = e + std::string(",\"route\":") + strarr(r.route);
		}
		if (!r.sig.empty()) g += ",\"sig\":" + qb(r.sig) + ",\"sig_why\":" + qb(r.sig_why);
		if (!r.po.empty()) g += ",\"po\":" + qb(r.po);
		if (!r.mbox.empty()) {
			char mt[64];
			std::snprintf(mt, sizeof mt, ",\"mbox_t\":%.0f", r.mbox_t);
			g += ",\"mbox\":" + qb(r.mbox) + mt + ",\"replica\":" + (r.replica ? "true" : "false") + ",\"rep\":" + qb(r.rep) + ",\"rep_st\":" + qb(r.rep_st) +
			     ",\"rep_out\":" + qb(r.rep_outn);
		}
		if (r.group) {
			g += ",\"group\":true,\"members\":{";
			bool mf = true;
			for (auto &m : r.members) { g += (mf ? "" : ",") + qb(m.first) + ":" + qb(m.second); mf = false; }
			g += "}";
		}
		if (!r.mstat.empty()) {
			g += ",\"mstat\":{";
			bool mf = true;
			for (auto &m : r.mstat) { g += (mf ? "" : ",") + qb(m.first) + ":{\"s\":" + qb(m.second.first) + ",\"d\":" + qb(m.second.second) + "}"; mf = false; }
			g += "}";
		}
		if (!r.split.empty()) g += ",\"split\":" + qb(r.split);
		j += (f ? "" : ",") + qb(kv.first) + ":{\"h\":" + r.h.json() + ",\"role\":" + qb(r.role) + ",\"status\":" + qb(r.status) + ",\"detail\":" + qb(r.detail) +
		     ",\"hop\":" + qb(r.hop) + ",\"tried\":" + strarr(r.tried) + ",\"late\":" + strarr(r.late) + ",\"custody\":" + qb(r.custody) + ",\"origin\":" + qb(r.origin) +
		     ",\"original\":" + qb(r.original) + ",\"statusf\":" + qb(r.statusf) + ",\"out\":" + qb(r.outn) + b + g + "}";
		f = false;
	}
	j += "},\"seen\":{";
	f = true;
	for (auto &kv : seen_) { j += (f ? "" : ",") + qb(kv.first) + ":" + i64(kv.second); f = false; }
	j += "},\"dest\":{";
	f = true;
	for (auto &kv : dest_done_) { j += (f ? "" : ",") + qb(kv.first) + ":" + qb(kv.second); f = false; }
	j += "},\"latest\":{";
	f = true;
	for (auto &kv : latest_) { j += (f ? "" : ",") + qb(kv.first) + ":" + i64(kv.second); f = false; }
	j += "},\"taken\":{";
	f = true;
	for (auto &kv : taken_) {
		j += (f ? "" : ",") + qb(kv.first) + ":" + strarr(std::vector<std::string>(kv.second.begin(), kv.second.end()));
		f = false;
	}
	j += "},\"receipts_out\":{";
	f = true;
	for (auto &kv : receipts_out_) {
		j += (f ? "" : ",") + qb(kv.first) + ":[";
		for (size_t i = 0; i < kv.second.size(); i++)
			j += (i ? "," : "") + std::string("[") + qb(kv.second[i].id) + "," + qb(kv.second[i].status) + "," + qb(kv.second[i].why) + "," + i64(kv.second[i].t) +
			     (kv.second[i].m.empty() ? std::string() : "," + strarr(kv.second[i].m)) + "]";
		j += "]";
		f = false;
	}
	j += "}}";
	Folder::mkpath(dir);
	put_file(dir + "/index.json", j);
	dirty_ = false;
}

bool Bundles::store(const Bundle &b)
{
	Folder::mkpath(dir + "/store");
	return put_file(store_path(b.h.id), bundle_encode(b));
}

bool Bundles::load_bundle(const std::string &id, Bundle &b) const
{
	std::string s, err;
	return slurp(store_path(id), s) && bundle_decode(s, b, err);
}

// ---------------------------------------------------------------- routing

std::string Bundles::next_hop(const std::string &dst, const std::vector<std::string> &path) const
{
	BundleHeader h;
	h.src = me;   // (made here: this station's post office as its smart host applies)
	h.dst = {dst};
	h.path = path;
	h.hops = hop_limit;
	h.size = 1024;
	return choose(h, path).hop;
}

Bundles::HopChoice Bundles::choose(const BundleHeader &h, const std::vector<std::string> &path) const
{
	HopChoice c;
	const std::string dst = h.dest();
	auto ok = [&](const std::string &x) { return !x.empty() && x != me && std::find(path.begin(), path.end(), x) == path.end(); };
	// a portable or mobile destination (routing.md "Portable and mobile destinations"): what is not staged for it (too
	// big, or no area) goes toward the node it was last seen at, unless it is a station this one syncs with
	if (stage_view && !for_me(dst) && !routes.count(dst) && !dst.empty() && dst[0] != '@' && h.stage_at.empty() && h.type != "receipt" && h.type != "custody" && !is_dir(root + "/" + dst)) {
		const StageView sv = stage_view(dst);
		const bool small = h.chunks <= 1 && stage_max > 0 && h.size <= stage_max && !bundle_no_receipt(h.type);
		if (sv.roams && !sv.seen_at.empty() && sv.seen_at != dst && (sv.area.empty() || !small) && ok(sv.seen_at)) {
			BundleHeader t = h;
			t.dst = {sv.seen_at};
			t.dmask.clear();
			t.stage_at = sv.seen_at;   // (no following in the recursion)
			HopChoice x = choose(t, path);
			if (ok(x.hop)) {
				x.why = "following " + dst + " (" + sv.kind + "): last seen at " + sv.seen_at + " " + fmt_utc(double(sv.seen_t)) + (x.why.empty() ? std::string() : "; " + x.why);
				x.po.clear();
				x.mbox.clear();
				if (x.route.empty()) x.route = {x.hop};
				return x;
			}
		}
	}
	if (next_hop_fn) { c.hop = next_hop_fn(dst, path); return c; }
	if (for_me(dst)) { c.hop = me; return c; }
	// 1. a static route for this destination: the operator's override wins
	auto it = routes.find(dst);
	if (it != routes.end() && ok(it->second)) { c.hop = it->second; c.why = "by the static route for " + dst; return c; }
	// the destination's post office (a mailbox here, when this station is it), or this station's own as its smart host
	// (docs/md/postoffice.md)
	if (po_choose(h, path, c)) return c;
	if (route_fn) {
		// 2. the router: the earliest expected delivery over the network map (route.hpp)
		c = route_fn(h, path);
		if (ok(c.hop)) return c;
		c.hop.clear();
	} else if (!dst.empty() && dst[0] != '@' && ok(dst) && is_dir(root + "/" + dst)) {
		c.hop = dst;   // (no network map: a station this one syncs with)
		return c;
	} else if (!dst.empty() && dst[0] == '@' && label_view && anycast_fn) {
		const LabelView lv = label_view(dst.substr(1));
		if (!lv.group && !lv.holders.empty()) { c.hop = anycast_fn(dst.substr(1), lv, path); if (ok(c.hop)) return c; c.hop.clear(); }
	}
	// 3. the "*" route (everything the map has no way to)
	it = routes.find("*");
	if (it != routes.end() && ok(it->second)) {
		HopChoice d;
		d.hop = it->second;
		d.why = "by the * route" + (c.why.empty() ? std::string() : " (" + c.why + ")");
		return d;
	}
	if (c.why.empty()) c.why = "no route to " + dst + " yet";
	return c;
}

int64_t Bundles::chunk_limit(const std::string &hop) const
{
	const Limits l = LimitsStore(root + "/.hf-sync/limits.json").get("signum");
	double rate = l.assumed_rate;
	if (!hop.empty() && hop != me) {
		Checks c(root + "/" + hop, root + "/.hf-sync/" + hop, l);
		c.load();
		if (c.peer_rate > 0) rate = c.peer_rate;
	}
	const double by_air = l.airtime_s * rate;
	const double lim = std::min(double(l.hard_cap), by_air) * 0.9 - 1024;   // room for the header, and a margin
	return std::max<int64_t>(512, int64_t(lim));
}

// A file that would need more airtime than the day's budget toward the next hop is refused, with the numbers.
std::string Bundles::refuse(int64_t size, const std::string &hop) const
{
	const Limits l = LimitsStore(root + "/.hf-sync/limits.json").get("signum");
	double rate = l.assumed_rate;
	if (!hop.empty() && hop != me) {
		Checks c(root + "/" + hop, root + "/.hf-sync/" + hop, l);
		c.load();
		if (c.peer_rate > 0) rate = c.peer_rate;
	}
	const double air = double(size) / rate;
	if (air <= l.daily_s) return "";
	return "refused: " + fmt_bytes(double(size)) + " would take about " + fmt_dur(air) + " of airtime toward " + (hop.empty() ? std::string("the next hop") : hop) +
	       " (at " + fmt_bytes(rate) + "/s), more than the daily budget of " + fmt_dur(l.daily_s) +
	       ". Make it smaller, or raise the daily budget (Sync tab, Limits)";
}

double Bundles::rate_toward(const std::string &hop) const
{
	const Limits l = LimitsStore(root + "/.hf-sync/limits.json").get("signum");
	double rate = l.assumed_rate;
	if (!hop.empty() && hop != me) {
		Checks c(root + "/" + hop, root + "/.hf-sync/" + hop, l);
		c.load();
		if (c.peer_rate > 0) rate = c.peer_rate;
	}
	return rate;
}

std::string Bundles::preview_json(const std::string &dst0, int64_t size, int prio, bool inet_ok, int64_t ttl) const
{
	std::string err;
	const std::string dst = bundle_norm_dest(dst0, err);
	if (dst.empty()) return "{\"dst\":" + q(dst0) + ",\"error\":" + q(err) + "}";
	std::string j = "{\"dst\":" + q(dst);
	const bool group = is_group(dst);
	if (for_me(dst) && !group) return j + ",\"error\":" + q(dst + " is this station") + "}";
	if (group) {   // a group: one copy per member, each routed on its own
		const LabelView lv = label_view ? label_view(dst.substr(1)) : LabelView{};
		std::vector<std::string> m;
		for (const std::string &x : lv.holders) if (x != me) m.push_back(x);
		return j + ",\"group\":true,\"members\":" + strarr(m) + ",\"why\":" +
		       q(m.empty() ? "no member of " + dst + " known yet: it waits, and members that appear before it expires get a copy"
		                   : "one copy for each of its " + std::to_string(m.size()) + " member(s), each routed on its own") + "}";
	}
	const double t = now();
	BundleHeader h;
	h.src = me;
	h.dst = {dst};
	h.size = std::max<int64_t>(0, size);
	h.prio = prio;
	h.hops = hop_limit;
	h.path = {me};
	if (inet_ok) h.extra["inet"] = "true";
	const HopChoice c = choose(h, h.path);
	const std::string hop = c.hop == me ? std::string() : c.hop;
	const double rate = rate_toward(hop);
	const int64_t lim = chunk_limit(hop);
	const int64_t chunks = size > lim ? (size + lim - 1) / lim : 1;
	// its lifetime (expiry.hpp): -1 never; and "would arrive too late" when the router expects it after that
	const bool never = ttl == BUNDLE_TTL_NEVER;
	const int64_t life = never ? -1 : ttl > 0 ? ttl : bundle_lifetime(prio);
	std::string late;
	if (!never && late_drop && !hop.empty() && c.eta > 0 && c.mbox.empty() && c.eta > t + double(life))
		late = "would arrive too late: expected in about " + fmt_dur(c.eta - t) + ", and it expires in " + fmt_dur(double(life)) +
		       ": it would be dropped at once, not sent (a later expiry, or never, lets it go)";
	char b[320];
	std::snprintf(b, sizeof b, ",\"eta\":%.0f,\"eta_s\":%.0f,\"rate\":%.1f,\"airtime_s\":%.1f,\"chunks\":%lld,\"size\":%lld,\"internet\":%s,\"expires_s\":%lld,\"never\":%s,\"expires\":%.0f", c.eta,
	              c.eta > 0 ? std::max(0.0, c.eta - t) : -1.0, rate, rate > 0 ? double(size + 512) / rate : -1.0, (long long)chunks, (long long)size,
	              c.internet ? "true" : "false", (long long)life, never ? "true" : "false", never ? 0.0 : t + double(life));
	return j + ",\"hop\":" + q(hop) + b + ",\"po\":" + q(c.po) + ",\"mbox\":" + q(c.mbox) + ",\"route\":" + strarr(c.route) + ",\"why\":" + q(hop.empty() && c.why.empty() ? "no route to " + dst + " yet" : c.why) + ",\"refused\":" + q(refuse(size, hop)) + ",\"late\":" + q(late) + "}";
}

std::string Bundles::cancel(const std::string &id)
{
	now_ = now();
	auto it = idx_.find(id);
	if (it == idx_.end()) return "no bundle " + id + " here";
	if (it->second.role != "source") return "only the sender may cancel a bundle (this station passes it on, or it is for this station)";
	if (it->second.final_()) return "it is " + it->second.status + " already";
	std::set<std::string> ids = {it->second.h.id};
	for (auto &m : it->second.members) ids.insert(m.second);   // (a group: each member's copy too)
	for (auto &kv : idx_) {   // (every copy of each: a destination set split here is several records)
		if (!ids.count(kv.second.h.id) || kv.second.role != "source" || kv.second.final_()) continue;
		BundleRec &y = kv.second;
		const bool out = y.status == "handed" || y.status == "custody";
		const std::string at = !y.custody.empty() ? y.custody : y.hop;
		drop_copies(y);
		set_status(y, "failed", "cancelled by the sender" +
		                            (out && !at.empty() ? ": the copy " + at + " already has cannot be called back, and may still be delivered" : std::string()));
	}
	finish();
	return "";
}

void Bundles::place(BundleRec &r, const std::vector<std::string> &exclude)
{
	// a small bundle for a portable or mobile station, at a backbone node of its area: staged (routing.md "Portable and
	// mobile destinations")
	if (r.h.stage_at.empty() && r.role != "dest" && r.wants_receipt() && !r.h.multi()) {
		std::vector<std::string> set;
		std::string why;
		if (stage_here(r.h, r.h.dest(), set, why)) { stage(r, set, why); return; }
	}
	// a destination set: one copy per next hop (bundles.md "One bundle for many destinations")
	if (r.h.multi() && r.h.stage_at.empty()) { place_multi(r, exclude); return; }
	// staged here: it waits for its destination to sync with this station
	if (r.h.stage_at == me) {
		const std::string d = r.h.dest();
		if (is_peer_dir_name(d) && is_dir(root + "/" + d)) {
			HopChoice c;
			c.hop = d;
			place_with(r, c, "staged here for " + d);
			return;
		}
		if (r.status == "queued") unplace(r);
		r.hop.clear();
		std::vector<std::string> others;
		for (const std::string &x : r.h.stage_set) if (x != me) others.push_back(x);
		set_status(r, "held", "staged here for " + d + " (a portable/mobile destination): handed over when " + d + " syncs with " + me +
		                          (others.empty() ? std::string() : "; also staged at " + join(others)) +
		                          (r.h.never() ? std::string(" (it never expires)") : " (expires " + fmt_utc(double(r.h.expires)) + ")"));
		return;
	}
	std::vector<std::string> path = r.h.path;
	for (const std::string &x : exclude) path.push_back(x);
	const bool to_stage = !r.h.stage_at.empty();   // (a staged copy on its way to its staging station)
	HopChoice c = to_stage ? choose_for(r.h, r.h.stage_at, path) : choose(r.h, path);
	if (c.hop.empty() && !exclude.empty()) c = to_stage ? choose_for(r.h, r.h.stage_at, r.h.path) : choose(r.h, r.h.path);   // nothing else: the same hop again
	if (to_stage) { c.po.clear(); c.mbox.clear(); }
	place_with(r, c, to_stage ? "staged copy on its way to " + r.h.stage_at : std::string());
}

void Bundles::place_with(BundleRec &r, HopChoice c, const std::string &note)
{
	// post offices (postoffice.md): the office it goes toward; at the user's post office, the user's mailbox
	r.po = c.po;
	if (!c.mbox.empty() && r.mbox.empty() && !po_enter(r, c.mbox)) return;
	if (c.mbox.empty() && !r.mbox.empty()) { r.mbox.clear(); r.mbox_t = 0; dirty_ = true; }   // (the user named another office)
	const std::string hop = c.hop;
	if (!hop.empty() && hop != me && too_late(r, c)) return;   // (expected after it expires: dropped, the sender told)
	if (hop.empty() || hop == me) {
		if (r.status == "queued") unplace(r);   // (not handed yet: the route went away)
		r.hop.clear();
		r.route.clear();
		r.eta = r.hop_eta = r.back_s = 0;
		r.internet = false;
		set_status(r, "held", "held: " + (c.why.empty() ? "no route to " + r.h.dest_text() + " yet" : c.why) + " (waits; " + (r.h.never() ? std::string("it never expires: kept until delivered or cancelled") : "expires " + fmt_utc(double(r.h.expires))) + ")");
		return;
	}
	Bundle b;
	if (!load_bundle(r.h.id, b)) {
		r.stored = false;
		set_status(r, "failed", "failed: the stored copy is missing or damaged");
		return;
	}
	if (!r.hop.empty() && r.hop != hop) unplace(r);
	r.outn = new_out_name(r, hop);
	b.h.path = r.h.path;
	b.h.dmask = r.h.dmask;            // (this copy's share of a destination set, and its staging)
	b.h.stage_at = r.h.stage_at;
	b.h.stage_set = r.h.stage_set;
	Folder f(root + "/" + hop);
	const std::string rel = ".signum/out/" + me + "/" + out_name(r);
	if (!f.write_atomic(rel, bundle_encode(b), std::nullopt)) {
		set_status(r, "held", "held: cannot write " + root + "/" + hop + "/" + rel);
		return;
	}
	r.hop = hop;
	if (std::find(r.tried.begin(), r.tried.end(), hop) == r.tried.end()) r.tried.push_back(hop);
	r.placed = now_;
	r.eta = c.eta;
	r.hop_eta = c.hop_eta;
	r.back_s = c.back_s;
	r.route = c.route;
	r.internet = c.internet;
	std::string how;
	if (!c.route.empty()) {
		how = "; route ";
		for (size_t i = 0; i < c.route.size(); i++) how += (i ? " -> " : "") + c.route[i];
		if (c.eta > now_) how += ", expected at " + r.h.dest_text() + " in about " + fmt_dur(c.eta - now_);
		else if (!c.why.empty()) how += " (" + c.why + ")";   // (no estimate to the end: another area, routing.md)
		if (c.internet) how += " (the internet as a head start: an RF path exists too)";
	} else if (!c.why.empty()) how = "; " + c.why;
	if (!c.po.empty() && how.find(c.po) == std::string::npos) how += " (through the post office " + c.po + ")";
	set_status(r, "queued", (note.empty() ? std::string() : note + " via " + hop + ": ") + "queued for " + hop + " (goes with the next sync with " + hop + ")" + how);
}

// The router expects it at the destination after it expires (docs/md/bundles.md "Expiry"): no airtime is spent on it.
// At the source it ends as expired ("expired early, not sent: it would arrive too late ..."); passing through, it is
// dropped here and the source gets a receipt with the status "late" and the same sentence. Not for "never", not with no
// estimate (held: it waits), not at the destination's post office (its mailbox holds it), not with late_drop off.
bool Bundles::too_late(BundleRec &r, const HopChoice &c)
{
	if (!late_drop || r.h.never() || !(c.eta > 0) || c.eta <= double(r.h.expires) || !c.mbox.empty()) return false;
	if (r.role != "source" && r.role != "transit") return false;
	const std::string why = "would arrive too late: expected at " + r.h.dest() + " about " + fmt_utc(c.eta) + " (in about " + fmt_dur(std::max(0.0, c.eta - now_)) +
	                        "), after it expires at " + fmt_utc(double(r.h.expires));
	drop_copies(r);
	r.hop.clear();
	r.route = c.route;
	r.eta = c.eta;
	if (r.role == "source") {
		set_status(r, "expired", "expired early, not sent: it " + why + (r.original.empty() ? std::string() : " (the original is kept at " + r.original + ")"));
	} else {
		set_status(r, "expired", "dropped here, not forwarded: it " + why);
		if (r.wants_receipt()) rcpt(r.h, r.h.src, BUNDLE_LATE, "it " + why + " (dropped at " + me + ")");
		if (emit) emit("info", "{\"text\":" + q("bundle " + id8(r.h.id) + " (" + r.h.src + " to " + r.h.dest() + ") dropped here: it " + why) + "}");
	}
	return true;
}

// "<class>-<first 12 hex of the id>[-rN].sgb": short, because sync names every file in its manifest, its FILE frame
// and the deletion that comes back. Another bundle queued or handed for the same neighbour with that name (48 bits:
// about n^2 / 2^49 for n of them): the whole id instead.
std::string Bundles::new_out_name(const BundleRec &r, const std::string &hop) const
{
	// (a second copy of the same bundle here, "<id>.<n>": -cN, so two copies for one neighbour never share a name)
	const std::string rn = (r.key.size() > r.h.id.size() + 1 ? "-c" + r.key.substr(r.h.id.size() + 1) : std::string()) +
	                       (r.resends ? "-r" + std::to_string(r.resends) : std::string());
	const std::string n = std::to_string(r.h.prio) + "-" + r.h.id.substr(0, BUNDLE_NAME_ID) + rn + BUNDLE_EXT;
	for (auto &kv : idx_) {
		const BundleRec &o = kv.second;
		if (o.h.id != r.h.id && o.hop == hop && !o.final_() && out_name(o) == n) return std::to_string(r.h.prio) + "-" + r.h.id + rn + BUNDLE_EXT;
	}
	return n;
}

// No custody from the next hop (passing through, or queued and never taken) or no receipt (the source) by twice the
// router's expected time (at least resend_min_s, at most resend_max_s), doubled at each resend; with no estimate,
// twice expected_s as before.
double Bundles::resend_after(const BundleRec &r) const
{
	const int k = std::min(r.resends, 4);
	if (r.hop_eta <= 0 || r.eta <= 0) return 2 * expected_s * double(1 << k);
	const double fwd = std::max(0.0, r.eta - r.placed);
	const bool receipt = r.role == "source" && r.status == "custody";
	double t = receipt ? 2 * (fwd + (r.back_s > 0 ? r.back_s : fwd)) : 2 * std::max(0.0, r.hop_eta - r.placed);
	t = std::min(resend_max_s, std::max(resend_min_s, t));
	return t * double(1 << k);
}

void Bundles::unplace(BundleRec &r)
{
	if (!r.hop.empty()) ::unlink(out_path(r).c_str());
}

void Bundles::drop_copies(BundleRec &r)
{
	unplace(r);
	release_store(r);
}

bool Bundles::handed(const BundleRec &r, std::map<std::string, std::set<std::string>> &cache) const
{
	if (r.hop.empty()) return false;
	auto it = cache.find(r.hop);
	if (it == cache.end()) {
		State st(root + "/.hf-sync/" + r.hop, r.hop);
		std::set<std::string> s;
		const std::string pre = ".signum/out/" + me + "/";
		for (auto &kv : st.base) if (kv.first.compare(0, pre.size(), pre) == 0) s.insert(kv.first);
		it = cache.emplace(r.hop, std::move(s)).first;
	}
	return it->second.count(".signum/out/" + me + "/" + out_name(r)) > 0;
}

void Bundles::supersede(const BundleRec &nr)
{
	if (nr.h.key.empty()) return;
	for (auto &kv : idx_) {
		BundleRec &o = kv.second;
		if (o.h.id == nr.h.id || o.h.key != nr.h.key || o.h.src != nr.h.src || o.h.dst != nr.h.dst) continue;
		if (o.h.nonce == nr.h.nonce || o.h.created > nr.h.created) continue;   // (a chunk of the same file; or newer)
		if (o.role != "source" && o.role != "transit") continue;
		if (o.group && nr.group && !o.final_()) {   // a group's parent: no copies for members that appear from now on
			set_status(o, "superseded", "superseded by " + id8(nr.h.id) + ": copies already made go on; new members get the newer one");
			continue;
		}
		if (o.status != "queued" && o.status != "held") continue;   // handed on already: the destination sorts it out
		drop_copies(o);
		set_status(o, "superseded", "superseded: a newer version (" + id8(nr.h.id) + ") replaced it before it was sent");
	}
}

// ---------------------------------------------------------------- destination sets (bundles.md "One bundle for many destinations")

std::string Bundles::new_key(const std::string &id) const
{
	if (!idx_.count(id)) return id;
	for (int n = 1;; n++) {
		const std::string k = id + "." + std::to_string(n);
		if (!idx_.count(k)) return k;
	}
}

BundleRec &Bundles::add_rec(const BundleRec &r)
{
	const std::string k = new_key(r.h.id);
	BundleRec &x = idx_[k] = r;
	x.key = k;
	dirty_ = true;
	return x;
}

void Bundles::rcpt(const BundleHeader &h, const std::string &to, const std::string &st, const std::string &why, const std::vector<std::string> *m)
{
	if (to.empty() || to == me) return;
	Receipt e{h.id, st, why, int64_t(now_), {}};
	if (m) e.m = *m;
	else if (h.multi()) e.m = h.carried();
	receipts_out_[to].push_back(e);
}

void Bundles::release_store(BundleRec &r)
{
	if (!r.stored) return;
	r.stored = false;
	for (auto it = idx_.lower_bound(r.h.id); it != idx_.end() && it->first.compare(0, r.h.id.size(), r.h.id) == 0; ++it)
		if (&it->second != &r && it->second.stored && it->second.h.id == r.h.id) return;   // (another copy here still needs it)
	::unlink(store_path(r.h.id).c_str());
}

Bundles::HopChoice Bundles::choose_for(const BundleHeader &h, const std::string &d, const std::vector<std::string> &path) const
{
	BundleHeader t = h;
	t.dst = {d};
	t.dmask.clear();
	return choose(t, path);
}

bool Bundles::stage_here(const BundleHeader &h, const std::string &d, std::vector<std::string> &set, std::string &why) const
{
	set.clear();
	if (!stage_view || stage_max <= 0 || !h.stage_at.empty() || d.empty() || d[0] == '@' || for_me(d)) return false;
	if (h.chunks > 1 || h.size > stage_max || h.type == "receipt" || h.type == "custody" || bundle_no_receipt(h.type)) return false;
	const StageView sv = stage_view(d);
	if (!sv.roams || sv.area.empty()) return false;   // (no area: no staging; the follow rule only, routing.md)
	if (std::find(sv.backbone.begin(), sv.backbone.end(), me) == sv.backbone.end()) return false;   // (staged by a backbone node of its area)
	for (const std::string &s : sv.backbone) if (s != d && std::find(set.begin(), set.end(), s) == set.end()) set.push_back(s);
	if (!sv.home.empty() && sv.home != d && std::find(set.begin(), set.end(), sv.home) == set.end()) set.push_back(sv.home);
	if (set.size() < 2) { set.clear(); return false; }   // (only here: routed as usual)
	why = sv.kind.empty() ? "portable/mobile" : sv.kind;
	return true;
}

// A copy of r for each staging station (r itself is the first): each routed to its station, where it waits for d.
void Bundles::stage(BundleRec &r, const std::vector<std::string> &set, const std::string &why)
{
	const std::string d = r.h.dest();
	const std::string note = "staged at " + join(set) + " (" + why + " destination " + d + ")";
	if (r.h.multi()) r.h.carry({d});
	if (r.status == "queued") unplace(r);
	r.hop.clear();
	std::vector<BundleRec *> copies = {&r};
	for (size_t i = 1; i < set.size(); i++) {
		BundleRec c = r;
		c.key.clear();
		c.hop.clear();
		c.outn.clear();
		c.tried.clear();
		c.late.clear();
		c.resends = 0;
		copies.push_back(&add_rec(c));
	}
	for (size_t i = 0; i < set.size(); i++) {
		BundleRec &x = *copies[i];
		x.h.stage_at = set[i];
		x.h.stage_set = set;
		x.split = note;
		place(x);
	}
	const std::vector<std::string> m = {d};
	if (r.role == "source") {
		for (BundleRec *x : copies) x->mstat[d] = {BUNDLE_STAGED, note};
	} else if (r.h.src != me) rcpt(r.h, r.h.src, BUNDLE_STAGED, note + " by " + me, &m);
	if (emit) emit("info", "{\"text\":" + q("bundle " + id8(r.h.id) + " for " + d + ": " + note) + "}");
}

void Bundles::on_taken(BundleRec &r, const std::string &by, const std::string &why)
{
	if (r.final_()) return;
	drop_copies(r);
	r.hop.clear();
	set_status(r, "withdrawn", "withdrawn: " + r.h.dest() + " took another staged copy (" + (why.empty() ? "reported by " + by : why) + "): this staged copy deleted");
}

bool Bundles::multi_moved(const BundleRec &r, const std::vector<std::string> &path) const
{
	for (const std::string &d : r.h.carried()) {
		const HopChoice c = choose_for(r.h, d, path);
		if (c.hop != r.hop || !c.mbox.empty() || !c.po.empty()) return true;
		std::vector<std::string> set;
		std::string why;
		if (r.wants_receipt() && stage_here(r.h, d, set, why)) return true;
	}
	return false;
}

namespace {
bool member_answer_final(const std::string &s) { return s == "delivered" || s == "failed" || s == "expired"; }
}  // namespace

std::vector<std::string> Bundles::open_members(const BundleRec &r) const
{
	std::vector<std::string> v;
	for (const std::string &d : r.h.carried()) {
		auto it = r.mstat.find(d);
		if (it == r.mstat.end() || !(member_answer_final(it->second.first) || it->second.first == BUNDLE_HELD || it->second.first == BUNDLE_STAGED)) v.push_back(d);
	}
	return v;
}

void Bundles::member_final(BundleRec &r)
{
	const std::vector<std::string> cs = r.h.carried();
	int del = 0, fail = 0, exp = 0, pend = 0, staged = 0, mbox = 0;
	std::string bad;
	for (const std::string &d : cs) {
		auto it = r.mstat.find(d);
		const std::string st = it == r.mstat.end() ? std::string() : it->second.first;
		if (st == "delivered") del++;
		else if (st == "failed" || st == "expired") { (st == "failed" ? fail : exp)++; bad += (bad.empty() ? "" : "; ") + d + ": " + it->second.second; }
		else { pend++; if (st == BUNDLE_STAGED) staged++; if (st == BUNDLE_HELD) mbox++; }
	}
	const int n = int(cs.size());
	if (pend == 0) {
		drop_copies(r);
		r.done = now_;
		if (n == 1) { set_status(r, r.mstat[cs[0]].first, r.mstat[cs[0]].second); return; }
		if (del == n) set_status(r, "delivered", "delivered to all " + std::to_string(n) + " destinations (" + join(cs) + ")");
		else set_status(r, fail ? "failed" : "expired", "delivered to " + std::to_string(del) + " of " + std::to_string(n) + ": " + bad);
		return;
	}
	if (n == 1 && staged + mbox == 1) {
		auto &m = r.mstat[cs[0]];
		set_status(r, m.first == BUNDLE_HELD ? "mailbox" : BUNDLE_STAGED, m.second);
		return;
	}
	std::string d = std::to_string(del) + " of " + std::to_string(n) + " delivered";
	if (staged) d += ", " + std::to_string(staged) + " staged for a portable/mobile destination";
	if (mbox) d += ", " + std::to_string(mbox) + " in a post office mailbox";
	if (fail + exp) d += ", " + std::to_string(fail + exp) + " not (" + bad + ")";
	const int open = pend - staged - mbox;
	if (open) d += ", " + std::to_string(open) + " waiting for a receipt";
	set_status(r, r.status, d);
}

std::string Bundles::member_state(const std::string &id, const std::string &member) const
{
	std::string st;
	for (auto it = idx_.lower_bound(id); it != idx_.end() && it->first.compare(0, id.size(), id) == 0; ++it) {
		const BundleRec &x = it->second;
		if (x.h.id != id || x.role != "source" || !x.h.carries(member)) continue;
		auto m = x.mstat.find(member);
		const std::string s = m != x.mstat.end() ? m->second.first : x.status;
		if (s == "delivered" || st.empty() || (member_answer_final(st) && !member_answer_final(s))) st = s;   // (any copy delivered: delivered)
	}
	return st.empty() ? std::string("expired") : st;
}

// Each carried destination's next hop; the destinations that share one go as one copy, every other hop gets a copy of
// its own (a sibling record with the same id). Held destinations stay together in one held copy, each with its reason.
void Bundles::place_multi(BundleRec &r, const std::vector<std::string> &exclude)
{
	std::vector<std::string> path = r.h.path;
	for (const std::string &x : exclude) path.push_back(x);
	struct Group { std::string k; HopChoice c; std::vector<std::string> m; std::vector<std::string> stage; std::string why; };
	std::vector<Group> gs;
	auto group = [&](const std::string &k) -> Group & {
		for (Group &g : gs) if (g.k == k) return g;
		gs.push_back(Group{k, {}, {}, {}, {}});
		return gs.back();
	};
	std::string held_why;
	for (const std::string &d : r.h.carried()) {
		std::vector<std::string> set;
		std::string why;
		if (r.wants_receipt() && stage_here(r.h, d, set, why)) {
			Group &g = group("stage:" + d);
			g.m = {d};
			g.stage = set;
			g.why = why;
			continue;
		}
		HopChoice c = choose_for(r.h, d, path);
		if (c.hop.empty() && !exclude.empty()) c = choose_for(r.h, d, r.h.path);
		std::string k;
		if (c.hop.empty() || c.hop == me) {
			k = "hold";
			held_why += (held_why.empty() ? "" : "; ") + d + ": " + (c.why.empty() ? "no route to " + d + " yet" : c.why);
			c.hop.clear();
		} else if (!c.mbox.empty() || !c.po.empty()) k = "po:" + d;   // (a post office: one copy per user, postoffice.md)
		else k = "hop:" + c.hop;
		Group &g = group(k);
		if (g.m.empty()) g.c = c;
		g.m.push_back(d);
	}
	for (Group &g : gs) if (g.k == "hold") g.c.why = held_why;
	if (gs.empty()) return;
	std::string split;
	if (gs.size() > 1) {
		split = "split here: ";
		for (size_t i = 0; i < gs.size(); i++) {
			const Group &g = gs[i];
			split += (i ? ", " : "") + std::to_string(g.m.size()) + " " + (g.k == "hold" ? std::string("held") : !g.stage.empty() ? "staged (" + g.m[0] + ")" : "via " + g.c.hop);
		}
	}
	// the first group keeps r (its queued copy, if the hop is the same); the others are new copies
	std::vector<BundleRec *> recs = {&r};
	for (size_t i = 1; i < gs.size(); i++) {
		BundleRec c = r;
		c.key.clear();
		c.hop.clear();
		c.outn.clear();
		c.tried.clear();
		c.resends = 0;
		c.status = "received";
		std::map<std::string, std::pair<std::string, std::string>> ms;
		for (const std::string &d : gs[i].m) if (r.mstat.count(d)) ms[d] = r.mstat.at(d);
		c.mstat = ms;
		recs.push_back(&add_rec(c));
	}
	for (size_t i = 0; i < gs.size(); i++) {
		BundleRec &x = *recs[i];
		x.h.carry(gs[i].m);
		if (!split.empty()) { x.split = split; dirty_ = true; }
		if (!gs[i].stage.empty()) { stage(x, gs[i].stage, gs[i].why); continue; }
		place_with(x, gs[i].c, gs[i].m.size() > 1 ? "one copy for " + std::to_string(gs[i].m.size()) + " destinations" : std::string());
	}
	if (gs.size() > 1 && emit) emit("info", "{\"text\":" + q("bundle " + id8(r.h.id) + " (" + r.h.src + "): " + split) + "}");
}

std::string Bundles::record_json(const std::string &key) const
{
	auto it = idx_.find(key);
	if (it == idx_.end()) return "";
	std::string j = it->second.json();
	j.pop_back();   // (the closing brace)
	j += ",\"copies\":[";
	bool f = true;
	const std::string &id = it->second.h.id;
	for (auto c = idx_.lower_bound(id); c != idx_.end() && c->first.compare(0, id.size(), id) == 0; ++c) {
		if (c->first == key || c->second.h.id != id) continue;
		j += (f ? "" : ",") + c->second.json();
		f = false;
	}
	return j + "]}";
}

std::string Bundles::submit_multi(const std::vector<std::string> &dsts, const std::string &type, const std::string &name, const std::string &payload, int prio,
                                  const std::string &key, std::string &id_out, int64_t ttl, bool inet_ok, bool software)
{
	now_ = now();
	load_config();
	std::vector<std::string> ds;
	std::string err;
	for (const std::string &d0 : dsts) {
		const std::string d = bundle_norm_dest(d0, err);
		if (d.empty()) return err;
		std::vector<std::string> add = {d};
		if (is_group(d) && label_view) add = label_view(d.substr(1)).holders;   // (a group among several: its members now)
		for (const std::string &x : add)
			if (!(for_me(x) && !is_group(x)) && std::find(ds.begin(), ds.end(), x) == ds.end()) ds.push_back(x);
	}
	if (ds.empty()) return "no destination (only this station)";
	if (ds.size() == 1) return submit(ds[0], type, name, payload, prio, key, id_out, ttl, inet_ok, software);
	if (ds.size() > 255) return "more than 255 destinations";
	if (type != "msg" && type != "file" && !handlers.count(type)) return "type: msg, file or one with a handler here (" + type + ")";
	if (prio != 0 && prio != 3 && prio != 4 && prio != 5 && !(software && prio >= 1 && prio <= 6)) return "class: 0, 3, 4 or 5 (the others are set by the software)";
	if (type == "file" && (name.empty() || !safe_relpath(name))) return "a file needs a plain relative name";
	const std::string r = refuse(int64_t(payload.size()), next_hop(ds[0], {me}));
	if (!r.empty()) return r;
	if ((ttl < 0 && ttl != BUNDLE_TTL_NEVER) || (ttl > 0 && ttl < EXPIRE_MIN_S) || ttl > EXPIRE_MAX_S) return "ttl: 60 s to a year (0: by class; -1: never)";
	const std::map<std::string, std::string> x = {{"inet", "true"}};
	err = make_multi(ds, type, type == "msg" ? "" : name, payload, prio, key, "api", "", id_out, 0, ttl, inet_ok ? &x : nullptr);
	finish();
	return err;
}

std::string Bundles::make_multi(const std::vector<std::string> &dsts, const std::string &type, const std::string &name, const std::string &payload, int prio,
                                const std::string &key, const std::string &origin, const std::string &original, std::string &id_out, int hops, int64_t ttl,
                                const std::map<std::string, std::string> *extra)
{
	if (dsts.size() == 1) return make(dsts[0], type, name, payload, prio, key, origin, original, id_out, hops, ttl, extra);
	Bundle b;
	if (extra) b.h.extra = *extra;
	if (!net.empty()) b.h.extra["net"] = qb(net);
	else b.h.extra.erase("net");
	b.h.src = me;
	b.h.dst = dsts;
	b.h.type = type;
	b.h.prio = prio;
	b.h.created = int64_t(now_);
	b.h.expires = b.h.created + (ttl == BUNDLE_TTL_NEVER ? BUNDLE_NEVER_LIFE : ttl > 0 ? ttl : bundle_lifetime(prio));
	b.h.hops = hops > 0 ? hops : hop_limit;
	b.h.path = {me};
	b.h.size = int64_t(payload.size());
	b.h.hash = bundle_payload_hash(payload);
	b.h.name = name;
	b.h.key = key;
	b.h.nonce = nonce8();
	b.h.fmt = BUNDLE_FORMAT;
	b.payload = payload;
	b.h.id = b.h.compute_id();
	std::string sf;
	if (key.compare(0, 3, "to:") == 0) sf = origin + BUNDLE_STATUS_EXT;
	else if (key.compare(0, 5, "dest:") == 0) {
		const std::string d = key.substr(5);
		sf = d.substr(0, d.find('|')) + "/.signum-dest" + BUNDLE_STATUS_EXT;
	}
	const std::string hop = choose_for(b.h, dsts[0], b.h.path).hop;
	std::vector<Bundle> parts = bundle_split(b, chunk_limit(hop));
	ed25519::Seed sk;
	ed25519::Pub pk;
	if (!bundle_signed_inside(type)) {
		if (signing::built() && sign_key && sign_key(sk, pk))
			for (Bundle &c : parts) bundle_sign(c, sk, pk);
		else
			for (Bundle &c : parts) c.h.sig = std::string(1, char(BUNDLE_SIG_NONE));
	}
	sk.fill(0);
	for (const Bundle &c : parts) {
		if (!store(c)) return "cannot write the store (" + dir + "/store)";
		BundleRec r;
		r.h = c.h;
		r.role = "source";
		r.origin = origin;
		r.original = original;
		r.statusf = sf;
		r.stored = true;
		r.updated = now_;
		BundleRec &x = add_rec(r);
		seen_[c.h.id] = c.h.expires;
		supersede(x);
		place(x);
	}
	id_out = parts[0].h.id;
	return "";
}

// ---------------------------------------------------------------- making bundles

std::string Bundles::make(const std::string &dst, const std::string &type, const std::string &name, const std::string &payload, int prio,
                          const std::string &key, const std::string &origin, const std::string &original, std::string &id_out, int hops, int64_t ttl,
                          const std::map<std::string, std::string> *extra)
{
	const bool group = !(extra && extra->count("grp")) && type != "receipt" && type != "custody" && is_group(dst);
	Bundle b;
	if (extra) b.h.extra = *extra;
	if (!net.empty()) b.h.extra["net"] = qb(net);   // (training: the network, signed; training.md)
	else b.h.extra.erase("net");
	b.h.src = me;
	b.h.dst = {dst};
	b.h.type = type;
	b.h.prio = prio;
	b.h.created = int64_t(now_);
	// (the sender may set it: seconds, or never: expiry.hpp)
	b.h.expires = b.h.created + (ttl == BUNDLE_TTL_NEVER ? BUNDLE_NEVER_LIFE : ttl > 0 ? ttl : bundle_lifetime(prio));
	b.h.hops = hops > 0 ? hops : hop_limit;
	b.h.path = {me};
	b.h.size = int64_t(payload.size());
	b.h.hash = bundle_payload_hash(payload);
	b.h.name = name;
	b.h.key = key;
	b.h.nonce = nonce8();
	b.payload = payload;
	b.h.id = b.h.compute_id();
	std::string sf;
	if (key.compare(0, 3, "to:") == 0) sf = origin + BUNDLE_STATUS_EXT;
	else if (key.compare(0, 5, "dest:") == 0) {
		const std::string d = key.substr(5);   // "PEER/dir|name"
		sf = d.substr(0, d.find('|')) + "/.signum-dest" + BUNDLE_STATUS_EXT;
	}
	if (group) {
		// a group label: this bundle stays here as the parent; each member gets a child bundle of its own (own id,
		// route, receipt), sent again to members that appear later, until it expires
		if (!store(b)) return "cannot write the store (" + dir + "/store)";
		BundleRec r;
		r.h = b.h;
		r.role = "source";
		r.group = true;
		r.origin = origin;
		r.original = original;
		r.statusf = sf;
		r.stored = true;
		r.updated = now_;
		idx_[b.h.id] = r;
		seen_[b.h.id] = b.h.expires;
		dirty_ = true;
		supersede(idx_[b.h.id]);   // an older parent with the same key stops making copies for new members
		expand_group(idx_[b.h.id]);
		id_out = b.h.id;
		return "";
	}
	const std::string hop = choose(b.h, b.h.path).hop;
	std::vector<Bundle> parts = bundle_split(b, chunk_limit(hop));
	// signed by this station's node key, each chunk on its own (a "wx" bulletin signs its payload instead); a build
	// without signing (signing.hpp), or a station with no node key, marks each chunk unsigned (scheme 0)
	ed25519::Seed sk;
	ed25519::Pub pk;
	if (!bundle_signed_inside(type)) {
		if (signing::built() && sign_key && sign_key(sk, pk))
			for (Bundle &c : parts) bundle_sign(c, sk, pk);
		else
			for (Bundle &c : parts) c.h.sig = std::string(1, char(BUNDLE_SIG_NONE));
	}
	sk.fill(0);
	for (const Bundle &c : parts) {
		if (!store(c)) return "cannot write the store (" + dir + "/store)";
		BundleRec r;
		r.h = c.h;
		r.role = "source";
		r.origin = origin;
		r.original = original;
		r.statusf = sf;
		r.stored = true;
		r.updated = now_;
		idx_[c.h.id] = r;
		seen_[c.h.id] = c.h.expires;
		dirty_ = true;
		supersede(idx_[c.h.id]);
		place(idx_[c.h.id]);
	}
	id_out = parts[0].h.id;
	return "";
}

void Bundles::expand_group(BundleRec &p)
{
	if (!label_view || p.h.expires <= int64_t(now_)) return;
	const std::string g = p.h.dest();
	const LabelView lv = label_view(g.substr(1));
	Bundle b;
	// the members not yet sent to: ONE copy for all of them (a destination set: bundles.md "One bundle for many
	// destinations"), another for members that appear later
	std::vector<std::string> nm;
	for (const std::string &m : lv.holders) if (m != me && !p.members.count(m) && nm.size() < 255) nm.push_back(m);
	if (!nm.empty()) {
		if (!load_bundle(p.h.id, b)) { set_status(p, "failed", "failed: the stored copy is missing or damaged"); return; }
		std::map<std::string, std::string> x = {{"grp", qb(g)}, {"gid", qb(p.h.id)}};
		if (p.h.inet_ok()) x["inet"] = "true";
		std::string id;
		const std::string err = make_multi(nm, p.h.type, p.h.name, b.payload, p.h.prio, p.h.key, p.origin, p.original, id, p.h.hops,
		                                   p.h.never() ? BUNDLE_TTL_NEVER : std::max<int64_t>(60, p.h.expires - int64_t(now_)), &x);
		if (err.empty()) { for (const std::string &m : nm) p.members[m] = id; dirty_ = true; }
		else if (emit) emit("info", "{\"text\":" + q("the copy of " + id8(p.h.id) + " for " + join(nm) + " (" + g + ") was not made: " + err) + "}");
	}
	group_status(p);
}

void Bundles::group_status(BundleRec &p)
{
	const std::string g = p.h.dest();
	// broadcast data with no receipts (bundle_no_receipt): a copy the first hop took custody of counts as handed on
	const bool nr = bundle_no_receipt(p.h.type);
	const std::string dw = nr ? "handed on" : "delivered";
	int n = 0, del = 0, fail = 0, exp = 0;
	for (auto &kv : p.members) {
		n++;
		const std::string st = member_state(kv.second, kv.first);
		if (st == "delivered" || (nr && st == "custody")) del++;
		else if (st == "failed") fail++;
		else if (st == "expired" || st == "superseded") exp++;
	}
	if (p.h.expires <= int64_t(now_)) {
		if (n > 0 && del == n) set_status(p, "delivered", dw + " to every member of " + g + " (" + std::to_string(n) + ")" + (nr ? ", no receipts for broadcast data" : ""));
		else set_status(p, "expired", "expired: " + dw + " to " + std::to_string(del) + " of " + std::to_string(n) + " known member(s) of " + g);
		drop_copies(p);
		return;
	}
	if (n == 0) {
		set_status(p, "held", "held: no member of " + g + " known yet (waits; members that appear " +
		                          (p.h.never() ? std::string("get a copy: it never expires") : "before " + fmt_utc(double(p.h.expires)) + " get a copy") + ")");
		return;
	}
	set_status(p, "group", g + ": " + std::to_string(n) + " member(s): " + std::to_string(del) + " " + dw + ", " + std::to_string(n - del - fail - exp) + " on the way" +
	                           (fail ? ", " + std::to_string(fail) + " failed" : "") + (exp ? ", " + std::to_string(exp) + " expired" : "") +
	                           (p.h.never() ? std::string(" (new members get a copy: it never expires)") : " (new members get a copy until " + fmt_utc(double(p.h.expires)) + ")"));
}

std::string Bundles::submit(const std::string &dst0, const std::string &type, const std::string &name, const std::string &payload, int prio,
                            const std::string &key, std::string &id_out, int64_t ttl, bool inet_ok, bool software)
{
	now_ = now();
	load_config();
	std::string err;
	const std::string dst = bundle_norm_dest(dst0, err);
	if (dst.empty()) return err;
	const bool group = is_group(dst);
	if (for_me(dst) && !group) return dst + " is this station";
	if (type != "msg" && type != "file" && !handlers.count(type)) return "type: msg, file or one with a handler here (" + type + ")";   // (forms: form, fill, formreq)
	if (prio != 0 && prio != 3 && prio != 4 && prio != 5 && !(software && prio >= 1 && prio <= 6)) return "class: 0, 3, 4 or 5 (the others are set by the software)";
	if (type == "file" && (name.empty() || !safe_relpath(name))) return "a file needs a plain relative name";
	const std::string r = refuse(int64_t(payload.size()), next_hop(dst, {me}));
	if (!r.empty()) return r;
	if ((ttl < 0 && ttl != BUNDLE_TTL_NEVER) || (ttl > 0 && ttl < EXPIRE_MIN_S) || ttl > EXPIRE_MAX_S) return "ttl: 60 s to a year (0: by class; -1: never)";
	const std::map<std::string, std::string> x = {{"inet", "true"}};
	err = make(dst, type, type == "msg" ? "" : name, payload, prio, key, "api", "", id_out, 0, ttl, inet_ok ? &x : nullptr);
	finish();
	return err;
}

// ---------------------------------------------------------------- taking in

void Bundles::ingest(const std::string &peer)
{
	const std::string d = out_dir(peer, peer);
	for (const std::string &n : list_dir(d, false)) {
		if (n[0] == '.' || !ends_with(n, BUNDLE_EXT)) continue;
		take(peer, d + "/" + n);
	}
}

void Bundles::take(const std::string &peer, const std::string &file)
{
	std::string bytes, err;
	Bundle b;
	if (!slurp(file, bytes)) return;
	if (!bundle_decode(bytes, b, err)) {
		Folder::mkpath(dir + "/bad");
		const std::string to = dir + "/bad/" + peer + "-" + base_name(file);
		os::rename(file.c_str(), to.c_str());
		if (emit) emit("info", "{\"text\":" + q("a bundle from " + peer + " could not be read (" + err + "): moved to " + to) + "}");
		return;
	}
	// training (docs/md/training.md): only bundles of this station's own network, real or training, are taken in
	if (bundle_net(b.h) != net) {
		const std::string theirs = bundle_net(b.h);
		Folder::mkpath(dir + "/bad");
		const std::string to = dir + "/bad/" + peer + "-" + base_name(file);
		os::rename(file.c_str(), to.c_str());
		const std::string why = net.empty() ? "it belongs to TRAINING network " + theirs + " and this is a real station"
		                        : theirs.empty() ? "it is real traffic and this is TRAINING network " + net
		                                         : "it belongs to training network " + theirs + ", not to this one (" + net + ")";
		if (emit) emit("info", "{\"text\":" + q("a bundle from " + peer + " (" + b.h.src + " to " + b.h.dest() + ") was refused: " + why + "; moved to " + to) + "}");
		return;
	}
	const std::string id = b.h.id;
	auto gone = [&]() { ::unlink(file.c_str()); };   // (the deletion goes back to the peer with the next sync)
	if (b.h.type == "custody") {
		if (for_me(b.h.dest())) on_custody(peer, b);
		gone();
		return;
	}
	// whatever happens next, it is off the neighbour's hands: the file is deleted here only once it is stored (or
	// refused for good), and the neighbour takes that deletion as custody
	dirty_ = true;
	if (b.h.multi()) { take_multi(peer, b, gone); return; }   // (a destination set: by destination, not by id)
	// a staged copy whose destination took another one already (routing.md "Portable and mobile destinations")
	if (b.h.stage_at == me && seen_.count("t:" + id.substr(0, 16))) { gone(); seen_[id] = b.h.expires; return; }
	if (seen_.count(id)) {
		gone();
		auto it = idx_.find(id);
		// the source sent it again: the receipt it never got goes again
		if (it != idx_.end() && it->second.role == "dest" && it->second.status == "delivered" && it->second.h.src != me && it->second.wants_receipt())
			receipts_out_[it->second.h.src].push_back(Receipt{id, "delivered", "", int64_t(it->second.done), {}});
		return;
	}
	if (b.h.expires <= int64_t(now_)) {
		gone();
		if (emit) emit("info", "{\"text\":" + q("an expired bundle (" + id8(id) + ", " + b.h.src + " to " + b.h.dest() + ") from " + peer + " was deleted") + "}");
		return;
	}
	seen_[id] = b.h.expires;
	check(b);   // the source's signature against its node key (b.trust)
	if (b.h.type == "receipt" && for_me(b.h.dest())) {
		if (b.trust == "bad") {
			if (emit) emit("info", "{\"text\":" + q("a receipt claiming to be from " + b.h.src + " (by " + peer + ") was ignored: " + last_why_) + "}");
		} else if (b.trust == "unsigned" && signing::refuse_unsigned()) {
			if (emit) emit("info", "{\"text\":" + q("an unsigned receipt from " + b.h.src + " (by " + peer + ") was ignored: this station refuses unsigned objects (--unsigned refuse)") + "}");
		} else on_receipt(b);
		gone();
		return;
	}
	if (for_me(b.h.dest())) {
		BundleRec r;
		r.h = b.h;
		r.h.path.push_back(me);
		r.role = "dest";
		r.updated = now_;
		r.sig = b.trust;
		r.sig_why = last_why_;
		gone();
		if (b.trust == "bad") {   // a forgery (or damage): refused, and the station it claims to be from is told
			idx_[id] = r;
			refuse_bad(idx_[id], b, peer);
			return;
		}
		// (a signing build that refuses unsigned objects: --unsigned refuse, signing.hpp)
		const bool refuse_u = b.trust == "unsigned" && signing::refuse_unsigned();
		if (signer && b.trust != "verified" && (needs_verified(b.h) || refuse_u)) {
			idx_[id] = r;
			BundleRec &x = idx_[id];
			if (b.trust == "unsigned") {
				const std::string why = refuse_u && !needs_verified(b.h) ? "not signed: this station refuses unsigned objects (--unsigned refuse)"
				                        : "not signed: a " + b.h.type + " bundle must be signed by its source here (" + b.h.src + " runs without signing, or an older version?)";
				set_status(x, "failed", "refused: " + why);
				seen_.erase(id);   // (a signed copy with the same id may still come: the signature is not in the id)
				rcpt(r.h, b.h.src, BUNDLE_SIGFAIL, why + " at " + me);
				if (emit) emit("info", "{\"text\":" + q("bundle " + id8(id) + " from " + b.h.src + " refused: " + why) + "}");
				return;
			}
			if (!store(b)) { set_status(x, "failed", "failed: cannot write the store (" + dir + "/store)"); return; }
			x.stored = true;
			set_status(x, "held", "held: waiting for " + b.h.src + "'s node key to check its signature (" + last_why_ + "); checked again every pass" +
			                          (b.h.never() ? std::string(" (it never expires)") : " until " + fmt_utc(double(b.h.expires))));
			return;
		}
		// a group's copy: one delivery per group bundle (gid), however many copies arrive
		auto gx = b.h.extra.find("gid");
		jsonm::Value gv;
		const std::string gid = gx != b.h.extra.end() && jsonm::parse(gx->second, gv) && gv.kind == jsonm::Value::STR ? gv.s : "";
		if (!gid.empty() && b.h.chunks <= 1 && seen_.count("g:" + gid)) {
			idx_[id] = r;
			set_status(idx_[id], "delivered", "a second copy of group bundle " + id8(gid) + ": delivered here already");
			idx_[id].done = now_;
			if (!bundle_no_receipt(b.h.type)) rcpt(r.h, b.h.src, "delivered", "a copy was delivered already");
			return;
		}
		if (!gid.empty()) seen_["g:" + gid] = b.h.expires;
		idx_[id] = r;
		deliver(idx_[id], b, peer);
		return;
	}
	// passing through
	auto fail = [&](const std::string &why) {
		gone();
		if (b.h.type != "receipt" && !bundle_no_receipt(b.h.type)) rcpt(b.h, b.h.src, "failed", why);
		if (emit) emit("info", "{\"text\":" + q("bundle " + id8(id) + " (" + b.h.src + " to " + b.h.dest() + ") from " + peer + " not forwarded: " + why) + "}");
	};
	if (b.trust == "bad") {
		// a forgery is not carried further (it costs every hop airtime). No receipt: the station it claims to be from
		// did not send it, and the destination never sees it
		gone();
		seen_.erase(id);   // (a genuine copy with the same id may still come)
		BundleRec r;
		r.h = b.h;
		r.role = "transit";
		r.updated = now_;
		r.sig = b.trust;
		r.sig_why = last_why_;
		idx_[id] = r;
		set_status(idx_[id], "failed", "dropped here, not forwarded: " + last_why_ + " (from " + peer + ")");
		if (emit) emit("info", "{\"text\":" + q("bundle " + id8(id) + " (" + b.h.src + " to " + b.h.dest() + ") from " + peer + " not forwarded: " + last_why_) + "}");
		return;
	}
	if (auto tc = transit_check.find(b.h.type); tc != transit_check.end() && tc->second) {
		const std::string why = tc->second(b);
		if (!why.empty()) {   // (no receipt: these types ask for none)
			gone();
			seen_.erase(id);   // (a refused id is not remembered as taken)
			BundleRec r;
			r.h = b.h;
			r.role = "transit";
			r.updated = now_;
			r.sig = b.trust;
			r.sig_why = last_why_;
			idx_[id] = r;
			set_status(idx_[id], "failed", "dropped here, not forwarded: " + why + " (from " + peer + ")");
			if (emit) emit("info", "{\"text\":" + q("bundle " + id8(id) + " (" + b.h.type + ", " + b.h.src + " to " + b.h.dest() + ") from " + peer + " not forwarded: " + why) + "}");
			return;
		}
	}
	if (std::find(b.h.path.begin(), b.h.path.end(), me) != b.h.path.end()) { fail("it came back to " + me + " (a loop)"); return; }
	if (int(b.h.path.size()) >= b.h.hops) { fail("hop limit " + std::to_string(b.h.hops) + " reached at " + me); return; }
	b.h.path.push_back(me);
	// a copy the user's other post office made for this one (postoffice.md): no receipt from here, no copy back
	const int pof = bundle_po_flags(b.h);
	if (pof & BUNDLE_PO_REPLICA) bundle_set_po_flags(b.h, pof & ~BUNDLE_PO_REPLICA);
	if (!store(b)) {
		seen_.erase(id);
		if (emit) emit("info", "{\"text\":" + q("cannot store bundle " + id8(id) + " from " + peer + ": left where it is") + "}");
		return;
	}
	BundleRec r;
	r.h = b.h;
	r.role = "transit";
	r.stored = true;
	r.updated = now_;
	r.sig = b.trust;
	r.sig_why = last_why_;
	r.status = "received";
	r.detail = "received from " + peer;
	r.replica = (pof & BUNDLE_PO_REPLICA) != 0;
	idx_[id] = r;
	gone();
	supersede(idx_[id]);
	place(idx_[id]);
}

// A copy of a destination set (bundles.md "One bundle for many destinations"): a station takes each destination once,
// whichever copy brings it. The ones for this station are delivered here (one record), the others go on as one transit
// copy (split again in place if their routes diverge here).
void Bundles::take_multi(const std::string &peer, Bundle &b, const std::function<void()> &gone)
{
	const std::string id = b.h.id;
	std::set<std::string> &tk = taken_[id];
	std::vector<std::string> nw, loc, tr;
	for (const std::string &d : b.h.carried()) if (!tk.count(d)) nw.push_back(d);
	if (nw.empty()) {
		gone();
		// the source sent it again: the receipts it never got go again
		for (auto it = idx_.lower_bound(id); it != idx_.end() && it->first.compare(0, id.size(), id) == 0; ++it) {
			const BundleRec &x = it->second;
			if (x.h.id != id || x.role != "dest" || x.status != "delivered" || !x.wants_receipt() || x.h.src == me) continue;
			std::vector<std::string> m;
			for (const std::string &d : x.h.carried()) if (b.h.carries(d)) m.push_back(d);
			if (!m.empty()) receipts_out_[x.h.src].push_back(Receipt{id, "delivered", "", int64_t(x.done), m});
		}
		return;
	}
	if (b.h.expires <= int64_t(now_)) {
		gone();
		if (emit) emit("info", "{\"text\":" + q("an expired bundle (" + id8(id) + ", " + b.h.src + " to " + b.h.dest_text() + ") from " + peer + " was deleted") + "}");
		return;
	}
	if (b.h.stage_at == me && seen_.count("t:" + id.substr(0, 16))) { gone(); return; }   // (its destination took another staged copy)
	seen_[id] = b.h.expires;
	check(b);
	if (b.trust == "bad") {   // a forgery is not carried further, nor delivered; a genuine copy may still come
		gone();
		if (emit) emit("info", "{\"text\":" + q("bundle " + id8(id) + " (" + b.h.src + " to " + b.h.dest_text() + ") from " + peer + " dropped: " + last_why_) + "}");
		return;
	}
	const std::string why0 = last_why_;
	for (const std::string &d : nw) (for_me(d) ? loc : tr).push_back(d);
	std::string tfail;
	if (!tr.empty()) {
		if (std::find(b.h.path.begin(), b.h.path.end(), me) != b.h.path.end()) tfail = "it came back to " + me + " (a loop)";
		else if (int(b.h.path.size()) >= b.h.hops) tfail = "hop limit " + std::to_string(b.h.hops) + " reached at " + me;
	}
	Bundle t = b;
	t.h.path.push_back(me);
	if (!tr.empty() && tfail.empty() && !store(t)) {
		seen_.erase(id);
		if (emit) emit("info", "{\"text\":" + q("cannot store bundle " + id8(id) + " from " + peer + ": left where it is") + "}");
		return;
	}
	for (const std::string &d : nw) tk.insert(d);
	dirty_ = true;
	if (!loc.empty()) {
		BundleRec r;
		r.h = b.h;
		r.h.carry(loc);
		r.h.path.push_back(me);
		r.role = "dest";
		r.updated = now_;
		r.sig = b.trust;
		r.sig_why = why0;
		const bool refuse_u = b.trust == "unsigned" && signing::refuse_unsigned();
		BundleRec &x = add_rec(r);
		if (signer && b.trust != "verified" && (needs_verified(b.h) || refuse_u)) {
			if (b.trust == "unsigned") {
				const std::string why = refuse_u && !needs_verified(b.h) ? "not signed: this station refuses unsigned objects (--unsigned refuse)"
				                        : "not signed: a " + b.h.type + " bundle must be signed by its source here";
				set_status(x, "failed", "refused: " + why);
				for (const std::string &d : loc) tk.erase(d);   // (a signed copy may still come)
				rcpt(x.h, b.h.src, BUNDLE_SIGFAIL, why + " at " + me);
			} else if (!store(b)) set_status(x, "failed", "failed: cannot write the store (" + dir + "/store)");
			else {
				x.stored = true;
				set_status(x, "held", "held: waiting for " + b.h.src + "'s node key to check its signature (" + why0 + "); checked again every pass");
			}
		} else {
			Bundle bd = b;
			bd.h.carry(loc);
			deliver(x, bd, peer);
		}
	}
	if (!tr.empty()) {
		BundleHeader fh = b.h;
		fh.carry(tr);
		if (!tfail.empty()) {
			if (fh.type != "receipt" && !bundle_no_receipt(fh.type)) rcpt(fh, b.h.src, "failed", tfail);
			if (emit) emit("info", "{\"text\":" + q("bundle " + id8(id) + " (" + b.h.src + " to " + fh.dest_text() + ") from " + peer + " not forwarded: " + tfail) + "}");
		} else {
			BundleRec r;
			r.h = t.h;
			r.h.carry(tr);
			r.role = "transit";
			r.stored = true;
			r.updated = now_;
			r.sig = b.trust;
			r.sig_why = why0;
			r.status = "received";
			r.detail = "received from " + peer;
			BundleRec &x = add_rec(r);
			place(x);
		}
	}
	gone();
}

void Bundles::check(Bundle &b) const
{
	last_why_.clear();
	b.trust.clear();
	if (!signer || bundle_signed_inside(b.h.type)) return;   // (no network map; or signed in its payload: its handler checks)
	if (!signing::built()) {   // (a build without signing checks nothing: every bundle is taken as unsigned, signing.hpp)
		last_why_ = bundle_is_signed(b.h) ? "signed, but this build checks no signatures" : b.h.src + " sent it unsigned";
		b.trust = "unsigned";
		return;
	}
	b.trust = bundle_check(b, signer(b.h.src), last_why_);
}

bool Bundles::needs_verified(const BundleHeader &h) const
{
	if (!signing::built()) return false;   // (a build without signing verifies nothing, so it can require nothing: signing.hpp)
	auto it = must_verify.find(h.type);
	return it != must_verify.end() && it->second && it->second(h);
}

void Bundles::refuse_bad(BundleRec &r, const Bundle &b, const std::string &peer)
{
	const std::string why = last_why_.empty() ? std::string("the signature does not match") : last_why_;
	r.sig = "bad";
	r.sig_why = why;
	set_status(r, "failed", "refused: signature failed: " + why + (peer.empty() ? std::string() : " (from " + peer + ")"));
	// the id leaves the seen list: the signature is not part of the id, so a genuine copy may still come
	seen_.erase(b.h.id);
	if (b.h.src != me && b.h.type != "receipt" && !bundle_no_receipt(b.h.type))
		rcpt(r.h, b.h.src, BUNDLE_SIGFAIL, "signature failed at " + me);
	if (emit) emit("info", "{\"text\":" + q("bundle " + id8(b.h.id) + " claiming to be from " + b.h.src + " refused: signature failed: " + why) + "}");
}

void Bundles::recheck_held(BundleRec &r)
{
	Bundle b;
	if (!load_bundle(r.h.id, b)) { r.stored = false; set_status(r, "failed", "failed: the stored copy is missing or damaged"); return; }
	check(b);
	if (b.trust == "unknown" || b.trust.empty()) {
		if (r.sig_why != last_why_) { r.sig_why = last_why_; dirty_ = true; }
		return;
	}
	release_store(r);
	b.h.dmask = r.h.dmask;   // (a destination set: the share delivered here)
	r.sig = b.trust;
	r.sig_why = last_why_;
	if (b.trust != "verified") { refuse_bad(r, b, ""); return; }   // (bad; "unsigned" never waits)
	deliver(r, b, "the store (its signature checked)");
}

void Bundles::on_custody(const std::string &peer, const Bundle &b)
{
	jsonm::Value v;
	if (!jsonm::parse(b.payload, v)) return;
	for (const std::string &id : get_strs(v.get("ids")))
		for (auto it = idx_.lower_bound(id); it != idx_.end() && it->first.compare(0, id.size(), id) == 0; ++it)
			if (it->second.h.id == id && (it->second.hop == peer || it->first == id)) took_custody(it->second, peer);
}

// The next hop has stored it: it deleted the handed file (or, from an older station, a custody note said so).
void Bundles::took_custody(BundleRec &r, const std::string &peer)
{
	if (r.role != "source" && r.role != "transit") return;
	if (r.status == "delivered" || r.status == "expired" || r.status == "failed") return;
	r.custody = peer;
	if (!r.mbox.empty()) { po_collected(r, peer); return; }   // (a post office: the user took it from its mailbox)
	if (r.role == "source" && r.wants_receipt()) {
		unplace(r);   // (the neighbour deleted its copy; ours goes too)
		set_status(r, "custody", "custody at " + peer + " (waiting for the receipt" + (r.h.carried().size() > 1 ? "s" : "") + " from " + r.h.dest_text() + ")");
		if (r.h.multi() && !r.mstat.empty()) member_final(r);   // (answers that came before the custody: kept, said)
	} else {
		drop_copies(r);
		set_status(r, "custody", peer + " took custody: deleted here");
	}
}

void Bundles::on_receipt(const Bundle &b)
{
	std::vector<BundleReceipt> rs;
	std::string at;
	if (!bundle_receipts_decode(b.payload, b.h.created, rs, at)) return;
	if (at.empty()) at = b.h.src;
	const std::string rwhy = last_why_;
	// a receipt is "verified" when its signature checks and it is signed by the destination itself (or, for a label, a
	// station the map says holds it): anyone else's word that a bundle was delivered is shown as unverified
	auto from_dest = [&](const BundleRec &r) {
		const std::string d = r.h.dest();
		if (b.h.src == d) return true;
		if (call_view && !d.empty() && d[0] != '@') {   // a node of the call (one call, several nodes)
			const CallView cv = call_view(d);
			if (std::find(cv.members.begin(), cv.members.end(), b.h.src) != cv.members.end()) return true;
		}
		if (d.empty() || d[0] != '@' || !label_view) return false;
		const LabelView lv = label_view(d.substr(1));
		return std::find(lv.holders.begin(), lv.holders.end(), b.h.src) != lv.holders.end();
	};
	for (const BundleReceipt &e : rs) {
		if (e.id.size() < 16) continue;
		// a staging station: the destination took another staged copy, this one goes (routing.md "Portable and mobile")
		if (e.status == BUNDLE_TAKEN) {
			seen_["t:" + e.id.substr(0, 16)] = int64_t(now_) + 60 * 86400;   // (a copy still on its way here goes too)
			for (auto it = idx_.lower_bound(e.id.substr(0, 16)); it != idx_.end() && it->first.compare(0, 16, e.id.substr(0, 16)) == 0; ++it)
				if (it->second.h.stage_at == me && it->second.role != "dest") on_taken(it->second, at, e.why);
			continue;
		}
		// a destination set made here: each member's answer, on the copies that carry it
		{
			std::vector<BundleRec *> mine;
			for (auto it = idx_.lower_bound(e.id.substr(0, 16)); it != idx_.end() && it->first.compare(0, 16, e.id.substr(0, 16)) == 0; ++it)
				if (it->second.role == "source" && it->second.h.multi()) mine.push_back(&it->second);
			if (!mine.empty() && e.status != BUNDLE_SIGFAIL && e.status != BUNDLE_COLLECTED) {
				std::set<std::string> ids;
				for (BundleRec *x : mine) ids.insert(x->h.id);
				if (ids.size() != 1) continue;   // (two of this station's bundles share 64 bits: neither is taken)
				std::vector<std::string> mem = e.m;
				if (mem.empty()) mem = {b.h.src};   // (a receipt that names no member: the station that signed it)
				const bool dest_signed = std::find(mem.begin(), mem.end(), b.h.src) != mem.end();
				std::string mark;
				if (!b.trust.empty()) mark = b.trust == "verified" && (dest_signed || e.status != "delivered") ? " (verified)" : " (unverified: " + (b.trust != "verified" ? rwhy : "signed by " + b.h.src) + ")";
				std::string st, d;
				const std::string wh = e.why.empty() ? std::string() : " (" + e.why + ")";
				if (e.status == "delivered") { st = "delivered"; d = "delivered" + mark + " at " + at + " " + fmt_utc(double(e.t)) + wh; }
				else if (e.status == BUNDLE_LATE) { st = "expired"; d = "expired early, not delivered: " + (e.why.empty() ? std::string("it would arrive too late") : e.why) + " (reported by " + at + mark + ")"; }
				else if (e.status == BUNDLE_HELD) { st = BUNDLE_HELD; d = "held at " + at + mark + " for the destination's mailbox " + fmt_utc(double(e.t)) + wh; }
				else if (e.status == BUNDLE_STAGED) { st = BUNDLE_STAGED; d = e.why.empty() ? "staged by " + at : e.why; }
				else { st = "failed"; d = "failed: " + (e.why.empty() ? std::string("not delivered") : e.why) + " (reported by " + at + mark + ")"; }
				for (BundleRec *x : mine) {
					bool touched = false;
					for (const std::string &m : mem) {
						if (!x->h.carries(m) && !x->mstat.count(m)) continue;   // (a record it moved off still shows its answer)
						auto cur = x->mstat.find(m);
						if (cur != x->mstat.end() && cur->second.first == "delivered") continue;   // (delivered stays delivered)
						x->mstat[m] = {st, d};
						touched = true;
					}
					if (!touched) continue;
					if (dest_signed && e.status == "delivered" && !b.trust.empty() && x->h.carried().size() == 1) { x->sig = b.trust == "verified" ? "verified" : "unverified"; x->sig_why = b.trust == "verified" ? std::string() : rwhy; }
					if (!x->final_()) member_final(*x);
					else dirty_ = true;
				}
				continue;
			}
		}
		// a receipt names an id by its first 16 hex digits (64 bits): the one bundle made here that starts so. Another
		// of this station's n bundles sharing them: about n / 2^64 per receipt (1e-15 for 10,000). Two that match:
		// neither is taken (it ends as expired)
		auto it = idx_.lower_bound(e.id);
		BundleRec *m = nullptr;
		int found = 0;
		// (post offices: "collected" names the copy in a mailbox here, every other status a bundle made here)
		const bool coll = e.status == BUNDLE_COLLECTED;
		if (coll) seen_["c:" + e.id.substr(0, 16)] = int64_t(now_) + 60 * 86400;   // (a copy still on its way here goes too)
		// (several records of ONE id: the copies of a bundle staged here, routing.md "Portable and mobile destinations")
		std::vector<BundleRec *> ms;
		std::set<std::string> mids;
		for (; it != idx_.end() && it->first.compare(0, e.id.size(), e.id) == 0; ++it)
			if (coll ? !it->second.mbox.empty() : it->second.role == "source") { ms.push_back(&it->second); mids.insert(it->second.h.id); }
		found = int(mids.size());
		if (!ms.empty()) m = ms[0];
		// "sigfail": a station refused a bundle in this station's name whose signature did not check. Not one made
		// here: someone sends as this station. One made (and signed) here: a copy was damaged or tampered with (its
		// signature stripped or changed, the id the same); not final: the bundle is sent again as usual
		if (e.status == BUNDLE_SIGFAIL && (found != 1 || bundle_is_signed(m->h))) {
			if (emit)
				emit("info", "{\"text\":" + q(found == 1 ? at + " refused a copy of " + id8(m->h.id) + " whose signature did not check (" + e.why +
				                                               "): damaged or tampered with on the way; it is sent again"
				                                         : at + " refused a bundle claiming to be from " + me + " (" + e.why +
				                                               "): another station may be sending in this station's name") + "}");
			continue;
		}
		if (found != 1) continue;
		for (BundleRec *mp : ms) {
			BundleRec &r = *mp;
			if (r.status == "delivered") continue;
			if (e.status == BUNDLE_STAGED) {   // staged for a portable or mobile destination: not final
				if (r.final_()) continue;
				if (r.status == "queued") unplace(r);
				set_status(r, BUNDLE_STAGED, e.why.empty() ? "staged by " + at : e.why);
				continue;
			}
			if (coll) {   // the user collected it from its other post office: this copy goes (postoffice.md)
				if (r.final_()) continue;
				if (r.rep_st == "queued") ::unlink((out_dir(r.rep, me) + "/" + r.rep_outn).c_str());
				r.rep_st = r.rep.empty() ? std::string() : "done";
				drop_copies(r);
				set_status(r, "delivered", "collected by " + r.mbox + " at " + at + " " + fmt_utc(double(e.t)) + " (the other post office): this copy deleted");
				continue;
			}
			if (e.status == BUNDLE_HELD) {   // a post office took custody for the destination's mailbox: not final (postoffice.md)
				if (r.final_() || r.status == "mailbox") continue;
				const PoView pv = po_view ? po_view(r.h.dest()) : PoView{};
				const bool po_ok = std::find(pv.offices.begin(), pv.offices.end(), b.h.src) != pv.offices.end();
				std::string mark;
				if (!b.trust.empty()) {
					r.sig = b.trust == "verified" && po_ok ? "verified" : "unverified";
					r.sig_why = b.trust != "verified" ? rwhy : po_ok ? std::string() : "the receipt is signed by " + b.h.src + ", not a post office of " + r.h.dest() + " here";
					mark = r.sig == "verified" ? " (verified)" : " (unverified: " + r.sig_why + ")";
				}
				if (r.status == "queued") unplace(r);   // (not handed yet: the post office has it already)
				r.custody = at;
				set_status(r, "mailbox", "held at " + at + mark + " for " + r.h.dest() + " " + fmt_utc(double(e.t)) + ": delivered when " + r.h.dest() + " collects it" +
				                             (e.why.empty() ? std::string() : " (" + e.why + ")"));
				continue;
			}
			drop_copies(r);
			const std::string &why = e.why;
			std::string mark;
			if (!b.trust.empty()) {
				const bool dest = from_dest(r);
				r.sig = b.trust == "verified" && (dest || e.status != "delivered") ? "verified" : "unverified";
				r.sig_why = b.trust != "verified" ? rwhy : dest ? std::string() : "the receipt is signed by " + b.h.src + ", not by " + r.h.dest();
				mark = r.sig == "verified" ? " (verified)" : " (unverified: " + r.sig_why + ")";
			}
			if (e.status == "delivered") {
				set_status(r, "delivered", "delivered" + mark + " at " + at + " " + fmt_utc(double(e.t)) + (why.empty() ? "" : " (" + why + ")"));
				r.done = e.t > 0 ? double(e.t) : now_;
			} else if (e.status == BUNDLE_LATE) {   // dropped on the way: the router there expected it after its expiry
				set_status(r, "expired", "expired early, not delivered: " + (why.empty() ? std::string("it would arrive too late") : why) + " (reported by " + at + mark + ")" +
				                             (r.original.empty() ? std::string() : " (the original is kept at " + r.original + ")"));
			} else {
				set_status(r, "failed", "failed: " + (why.empty() ? std::string("not delivered") : why) + " (reported by " + at + mark + ")");
			}
		}   // (each copy)
	}
}

void Bundles::deliver(BundleRec &r, const Bundle &b, const std::string &from)
{
	if (b.h.chunks <= 1) { deliver_whole(b, r, {b.h.id}); return; }
	const std::string cd = dir + "/chunks/" + b.h.whole_hash;
	Folder::mkpath(cd);
	put_file(cd + "/" + std::to_string(b.h.chunk) + BUNDLE_EXT, bundle_encode(b));
	const std::vector<std::string> have = list_dir(cd, false);
	if (int(have.size()) < b.h.chunks) {
		set_status(r, "received", "chunk " + std::to_string(b.h.chunk + 1) + " of " + std::to_string(b.h.chunks) + " from " + from + " (" +
		                              std::to_string(have.size()) + " of " + std::to_string(b.h.chunks) + " here)");
		return;
	}
	std::vector<Bundle> parts;
	std::vector<std::string> ids;
	for (const std::string &n : have) {
		std::string s, err;
		Bundle c;
		if (slurp(cd + "/" + n, s) && bundle_decode(s, c, err)) { parts.push_back(c); ids.push_back(c.h.id); }
	}
	Bundle whole;
	std::string err;
	if (!bundle_join(parts, whole, err)) {
		for (const std::string &id : ids) {
			auto it = idx_.find(id);
			if (it != idx_.end()) set_status(it->second, "failed", "failed: " + err);
			rcpt(it != idx_.end() ? it->second.h : b.h, b.h.src, "failed", err + " at " + me);
		}
		rm_tree(cd);
		return;
	}
	rm_tree(cd);
	// the whole file is as trusted as its least trusted chunk (each was checked as it arrived)
	whole.trust = b.trust;
	for (const std::string &id : ids) {
		auto it = idx_.find(id);
		if (it == idx_.end() || it->second.sig != "verified") { whole.trust = it == idx_.end() ? std::string() : it->second.sig; break; }
	}
	deliver_whole(whole, r, ids);
}

void Bundles::deliver_whole(const Bundle &b, BundleRec &r, std::vector<std::string> ids)
{
	// (the record of each chunk: r for this one; a destination set may have a transit copy here with the same id)
	auto rec_of = [&](const std::string &id) -> BundleRec * {
		if (id == r.h.id) return &r;
		BundleRec *f = nullptr;
		for (auto it = idx_.lower_bound(id); it != idx_.end() && it->first.compare(0, id.size(), id) == 0; ++it)
			if (it->second.h.id == id && (!f || it->second.role == "dest")) f = &it->second;
		return f;
	};
	auto all = [&](const std::string &st, const std::string &detail, const std::string &rst, const std::string &why) {
		for (const std::string &id : ids) {
			BundleRec *x = rec_of(id);
			if (x) set_status(*x, st, detail);
			if (!bundle_no_receipt(b.h.type)) {
				BundleHeader h = x ? x->h : r.h;
				h.id = id;
				rcpt(h, b.h.src, rst, why);
			}
		}
		dirty_ = true;
	};
	if (!b.h.key.empty()) {
		const std::string k = b.h.key + "|" + b.h.src;
		if (latest_.count(k) && latest_[k] > b.h.created) { all("superseded", "not delivered: a newer version arrived first", "delivered", "superseded by a newer version"); return; }
		latest_[k] = b.h.created;
	}
	const std::string ib = layout::inbox_dir(root, b.h.type, b.h.src);   // inbox/<messages|mail|forms|files>/<SRC> (layout.hpp)
	const std::string ib_rel = layout::inbox_rel(b.h.type, b.h.src);
	std::string err, where, note;
	auto h = handlers.find(b.h.type);
	if (h != handlers.end() && h->second) {
		handler_note.clear();
		err = h->second(b, ib);
		note = handler_note;
		handler_note.clear();
		where = "handed to the " + b.h.type + " handler" + (note.empty() ? "" : " (" + note + ")");
	} else if (b.h.type == "msg") {
		const std::string rel = "msg-" + stamp(double(b.h.created)) + "-" + id8(b.h.id) + ".txt";
		// a training network's message is marked so as a file too (it may be printed or passed on: training.md)
		const std::string text = net.empty() ? b.payload : "TRAINING (network " + net + "): not real traffic\n" + b.payload;
		if (!Folder(ib).write_atomic(rel, text, std::nullopt)) err = "cannot write " + ib + "/" + rel;
		where = ib_rel + "/" + rel;
		if (err.empty() && emit)
			emit("message", "{\"id\":" + q(b.h.id) + ",\"src\":" + q(b.h.src) + ",\"dst\":" + q(b.h.dest()) + ",\"created\":" + i64(b.h.created) +
			                    ",\"prio\":" + std::to_string(b.h.prio) + ",\"text\":" + q(b.payload) + ",\"file\":" + q(where) + ",\"sig\":" + q(b.trust) + "}");
	} else {
		std::string rel = !b.h.name.empty() && safe_relpath(b.h.name) ? b.h.name : "bundle-" + id8(b.h.id);
		if (b.h.key.empty()) {   // a name taken by something else: a new one beside it (a newer version of the same file replaces it)
			std::string cur;
			for (int k = 2; exists(ib + "/" + rel) && slurp(ib + "/" + rel, cur) && cur != b.payload && k < 1000; k++) {
				const std::string base = !b.h.name.empty() && safe_relpath(b.h.name) ? b.h.name : "bundle-" + id8(b.h.id);
				const size_t dot = base.rfind('.');
				rel = dot != std::string::npos && dot > base.rfind('/') + 1 ? base.substr(0, dot) + " (" + std::to_string(k) + ")" + base.substr(dot)
				                                                             : base + " (" + std::to_string(k) + ")";
			}
		}
		if (!Folder(ib).write_atomic(rel, b.payload, std::nullopt)) err = "cannot write " + ib + "/" + rel;
		where = ib_rel + "/" + rel;
	}
	if (!err.empty()) { all("failed", "failed here: " + err, "failed", err + " at " + me); return; }
	const std::string mark = b.trust.empty() ? std::string() : b.trust == "verified" ? " (signed by " + b.h.src + ", verified)"
	                                                                                  : " (" + b.trust + ": not verified as from " + b.h.src +
	                                                                                        (signing::built() ? ")" : "; this build checks no signatures)");
	// a staged copy (routing.md "Portable and mobile destinations"): the other staging stations are told to withdraw theirs
	if (!r.h.stage_set.empty()) {
		std::vector<std::string> others;
		for (const std::string &s : r.h.stage_set) if (s != r.h.stage_at && s != me) others.push_back(s);
		const std::string why = "taken at " + (r.h.stage_at.empty() ? std::string("?") : r.h.stage_at) + " by " + me;
		for (const std::string &s : others) rcpt(r.h, s, BUNDLE_TAKEN, why);
		const std::string w = "delivered at " + r.h.stage_at + (others.empty() ? std::string() : "; staged copies at " + join(others) + " withdrawn");
		note = note.empty() ? w : note + "; " + w;
	}
	all("delivered", "delivered here: " + where + mark, "delivered", note);
	for (const std::string &id : ids) { BundleRec *x = rec_of(id); if (x) x->done = now_; }
}

// ---------------------------------------------------------------- to/<CALL>/ and .signum-dest

void Bundles::intake_to(const std::string &peer)
{
	const std::string base = root + "/" + peer + "/to";
	if (!is_dir(base)) return;
	Checks ck(root + "/" + peer, root + "/.hf-sync/" + peer, Limits{});
	ck.load_rules();
	const std::vector<std::string> junk = builtin_ignore();
	for (const std::string &D : list_dir(base, true)) {
		std::string err;
		const std::string dst = bundle_norm_dest(D, err);
		if (dst.empty()) {
			const std::string sf = base + "/" + D + BUNDLE_STATUS_EXT;
			if (!exists(sf)) put_file(sf, "to/" + D + "/: " + err + ". The files in it are not sent (they stay here, and are not synced either).\n");
			continue;
		}
		// every file under to/D/, any depth
		std::vector<std::string> todo = {""};
		while (!todo.empty()) {
			const std::string sub = todo.back();
			todo.pop_back();
			const std::string d = base + "/" + D + (sub.empty() ? "" : "/" + sub);
			for (const std::string &s : list_dir(d, true)) if (s[0] != '.') todo.push_back(sub.empty() ? s : sub + "/" + s);
			for (const std::string &n : list_dir(d, false)) {
				if (n[0] == '.' || ends_with(n, BUNDLE_STATUS_EXT) || ignored(n, junk)) continue;
				const std::string rel = sub.empty() ? n : sub + "/" + n;
				const std::string f = d + "/" + n;
				const std::string origin = peer + "/to/" + D + "/" + rel;
				struct stat st;
				if (::stat(f.c_str(), &st) != 0) continue;
				if (double(st.st_mtime) > now_ - 3) continue;   // still being written, perhaps: the next pass
				const std::string sf = root + "/" + origin + BUNDLE_STATUS_EXT;
				if (for_me(dst) && !is_group(dst)) {
					const std::string to = layout::inbox_dir(root, "file", me) + "/" + rel;
					Folder::mkpath(to.substr(0, to.rfind('/')));
					if (!exists(to) && os::rename(f.c_str(), to.c_str()) == 0) put_file(sf, rel + ": " + dst + " is this station: moved to " + to + "\n");
					continue;
				}
				const std::string why = refuse(int64_t(st.st_size), next_hop(dst, {me}));
				if (!why.empty()) {
					std::string cur;
					const std::string txt = rel + " for " + dst + ": " + why + ".\nThe file stays here (it is not synced as it is either).\n";
					if (!slurp(sf, cur) || cur != txt) {
						put_file(sf, txt);
						if (emit) emit("info", "{\"text\":" + q(origin + ": " + why) + "}");
					}
					continue;
				}
				// its expiry (expiry.hpp): the folder's .signum-priority (expire=, renew=); a date already passed: not sent, said
				const std::string rp = "to/" + D + "/" + rel;
				ExpireSpec ex;
				std::string rule;
				int64_t ttl = 0;
				if (ck.expiry(rp, ex, &rule)) {
					const std::string ee = expire_ttl(ex, now_, ttl);
					if (!ee.empty()) {
						std::string cur;
						const std::string txt = rel + " for " + dst + ": " + ee + " (" + rule + ": " + ex.text + ").\nThe file stays here (it is not synced as it is either).\n";
						if (!slurp(sf, cur) || cur != txt) {
							put_file(sf, txt);
							if (emit) emit("info", "{\"text\":" + q(origin + ": " + ee) + "}");
						}
						continue;
					}
				}
				// renew=N: every file the rule matches supersedes the one before (the next bulletin replaces the last)
				const std::string rpat = ck.renew_pattern(rp);
				const std::string key = rpat.empty() ? "to:" + peer + "/to/" + D + "/" + rel : "to:" + peer + "/renew:" + rpat;
				std::string data;
				if (!slurp(f, data)) continue;
				const std::string original = layout::sent_dir(root) + "/" + (dst[0] == '@' ? "at-" + dst.substr(1) : dst) + "/" + stamp(now_) + "-" + base_name(rel);
				std::string id;
				const std::string e = make(dst, "file", rel, data, ck.klass(rp), key, origin, original, id, 0, ttl);
				if (!e.empty()) { put_file(sf, rel + " for " + dst + ": not sent: " + e + "\n"); continue; }
				Folder::mkpath(original.substr(0, original.rfind('/')));
				if (os::rename(f.c_str(), original.c_str()) != 0) ::unlink(f.c_str());   // (the store has its bytes in any case)
				status_files_.insert(origin + BUNDLE_STATUS_EXT);
			}
		}
	}
}

void Bundles::intake_dest(const std::string &peer)
{
	Checks ck(root + "/" + peer, root + "/.hf-sync/" + peer, Limits{});
	ck.load_rules();
	walk_dest(peer, "", ck);
}

void Bundles::walk_dest(const std::string &peer, const std::string &rel, const Checks &ck)
{
	const std::string d = root + "/" + peer + (rel.empty() ? "" : "/" + rel);
	if (exists(d + "/.signum-dest")) { dest_folder(peer, rel, ck); return; }   // (it covers what is under it)
	for (const std::string &s : list_dir(d, true)) {
		if (s[0] == '.') continue;
		if (rel.empty() && s == "to") continue;
		const std::string r = rel.empty() ? s : rel + "/" + s;
		if (ignored(r, ck.ignore_patterns())) continue;
		walk_dest(peer, r, ck);
	}
}

void Bundles::dest_folder(const std::string &peer, const std::string &rel, const Checks &ck)
{
	const std::string d = root + "/" + peer + (rel.empty() ? "" : "/" + rel);
	const std::string df = d + "/.signum-dest", sf = df + BUNDLE_STATUS_EXT;
	std::string text;
	if (!slurp(df, text)) return;
	std::vector<std::string> dsts, bad;
	std::string mode = "deliver", from;
	int klass = -1;
	ExpireSpec dex;   // expire = / renew = (expiry.hpp): the folder's, over any .signum-priority rule
	size_t s = 0;
	for (size_t i = 0; i <= text.size(); i++) {
		if (i < text.size() && text[i] != '\n') continue;
		std::string l = trim(text.substr(s, i - s));
		s = i + 1;
		if (l.empty() || l[0] == '#') continue;
		const size_t eq = l.find('=');
		if (eq == std::string::npos) { bad.push_back("no '=' in: " + l); continue; }
		const std::string k = trim(l.substr(0, eq)), v = trim(l.substr(eq + 1));
		if (k == "to") {
			size_t a = 0;
			for (size_t j = 0; j <= v.size(); j++) {
				if (j < v.size() && v[j] != ',' && v[j] != ' ') continue;
				const std::string one = trim(v.substr(a, j - a));
				a = j + 1;
				if (one.empty()) continue;
				std::string e;
				const std::string n = bundle_norm_dest(one, e);
				if (n.empty()) bad.push_back(e);
				else if (std::find(dsts.begin(), dsts.end(), n) == dsts.end()) dsts.push_back(n);
			}
		} else if (k == "mode") mode = v;
		else if (k == "from") from = up(v);
		else if (k == "class") { std::string why; if (!Checks::parse_class(v, klass, why)) bad.push_back(why); }
		else if (k == "expire" || k == "renew") {
			std::string why;
			if (k == "expire" && dex.kind != ExpireSpec::NONE) bad.push_back("expire is set twice: the first is used");
			else if (!expire_setting(k, v, dex, why)) bad.push_back(why + ": not used");
		} else bad.push_back("unknown setting " + k);
	}
	// It is a synced folder: the other station has this file too. Only one station acts on it: the one named in
	// `from`; with none, the first one to see it claims it.
	if (from.empty()) {
		from = me;
		put_file(df, text + (text.empty() || text.back() == '\n' ? "" : "\n") + "from = " + me + "\n");
	}
	if (from != me) return;
	const std::string where = peer + (rel.empty() ? "" : "/" + rel);
	auto note = [&](const std::string &t) {
		std::string cur;
		if (slurp(sf, cur) && cur == t) return;
		put_file(sf, t);
		if (emit && !stub_told_.count(where)) { stub_told_.insert(where); emit("info", "{\"text\":" + q(where + "/.signum-dest: " + t) + "}"); }
	};
	if (mode != "deliver") {
		if (mode == "replicate" || mode == "flood") note("mode " + mode + " is not built yet: nothing in this folder is sent (only mode = deliver works today)\n");
		else note("mode " + mode + " is not known (deliver, replicate or flood): nothing in this folder is sent\n");
		return;
	}
	if (dsts.empty()) { note("no destination (to = CALL, @label): nothing in this folder is sent\n"); return; }
	std::string problems;
	for (const std::string &b : bad) problems += "  " + b + "\n";
	// every file in the folder and below (not in a sub-folder with its own .signum-dest)
	std::vector<std::string> todo = {""};
	while (!todo.empty()) {
		const std::string sub = todo.back();
		todo.pop_back();
		const std::string dd = d + (sub.empty() ? "" : "/" + sub);
		for (const std::string &x : list_dir(dd, true)) {
			if (x[0] == '.') continue;
			const std::string r2 = sub.empty() ? x : sub + "/" + x;
			if (!exists(d + "/" + r2 + "/.signum-dest")) todo.push_back(r2);
		}
		for (const std::string &n : list_dir(dd, false)) {
			if (n[0] == '.' || ends_with(n, BUNDLE_STATUS_EXT)) continue;
			const std::string name = sub.empty() ? n : sub + "/" + n;
			const std::string frel = rel.empty() ? name : rel + "/" + name;
			if (ignored(frel, ck.ignore_patterns())) continue;
			const std::string f = d + "/" + name;
			struct stat st;
			if (::stat(f.c_str(), &st) != 0 || double(st.st_mtime) > now_ - 3) continue;
			const std::string h = file_hash(f);
			if (h.empty()) continue;
			// its expiry: the .signum-dest's own, else a .signum-priority rule; renew=N from a rule: its files supersede
			// each other (from .signum-dest: each file its own newer version)
			ExpireSpec ex = dex;
			std::string rule = ".signum-dest";
			if (!ex.set()) ck.expiry(frel, ex, &rule);
			const std::string rpat = dex.set() ? std::string() : ck.renew_pattern(frel);
			int64_t ttl = 0;
			const std::string ee = ex.set() ? expire_ttl(ex, now_, ttl) : std::string();
			std::string data;
			bool read = false;
			for (const std::string &dst : dsts) {
				if (for_me(dst) && !is_group(dst)) continue;
				const std::string k = peer + "/" + frel + "|" + dst;
				auto it = dest_done_.find(k);
				if (it != dest_done_.end() && it->second == h) continue;
				const std::string why = refuse(int64_t(st.st_size), next_hop(dst, {me}));
				if (!why.empty()) { problems += "  " + name + " for " + dst + ": " + why + "\n"; continue; }
				if (!ee.empty()) { problems += "  " + name + " for " + dst + ": " + ee + " (" + rule + ": " + ex.text + ")\n"; continue; }
				if (!read && !slurp(f, data)) break;
				read = true;
				std::string id;
				const std::string base = rel.empty() ? peer : base_name(rel);
				const std::string e = make(dst, "file", base + "/" + name, data, klass >= 0 ? klass : ck.klass(frel), "dest:" + where + "|" + (rpat.empty() ? name : "renew:" + rpat),
				                           peer + "/" + frel, "", id, 0, ttl);
				if (!e.empty()) { problems += "  " + name + " for " + dst + ": " + e + "\n"; continue; }
				dest_done_[k] = h;
				dirty_ = true;
			}
		}
	}
	status_files_.insert(where + "/.signum-dest" + BUNDLE_STATUS_EXT);
	if (!problems.empty()) {
		std::string cur;
		const std::string t = "not sent:\n" + problems;
		if (!slurp(sf + ".problems", cur) || cur != t) { put_file(sf + ".problems", t); if (emit) emit("info", "{\"text\":" + q(where + "/.signum-dest: " + problems) + "}"); }
	}
}

// ---------------------------------------------------------------- the pass

void Bundles::housekeeping()
{
	std::map<std::string, std::set<std::string>> bc;
	for (auto it = idx_.begin(); it != idx_.end();) {
		BundleRec &r = it->second;
		if (r.role == "control") {
			// a custody note: done once the neighbour has it (or has already deleted it)
			const bool h = handed(r, bc);
			if (h || !exists(out_path(r)) || r.h.expires <= int64_t(now_)) { if (exists(out_path(r)) && !h) unplace(r); it = idx_.erase(it); dirty_ = true; continue; }
			++it;
			continue;
		}
		if (r.group && !r.final_()) {   // a group's parent: copies for new members, the members' statuses
			if (r.h.expires <= int64_t(now_)) group_status(r);
			else expand_group(r);
			++it;
			continue;
		}
		if (r.final_()) {
			if (now_ - r.updated > KEEP_FINAL_S) { it = idx_.erase(it); dirty_ = true; continue; }
			++it;
			continue;
		}
		if (r.h.expires <= int64_t(now_)) {
			drop_copies(r);
			if (r.role == "source" && r.h.multi()) {
				for (const std::string &d : open_members(r)) r.mstat[d] = {"expired", "expired, not delivered: no receipt from " + d + " by " + fmt_utc(double(r.h.expires))};
				for (auto &m : r.mstat) if (m.second.first == BUNDLE_STAGED || m.second.first == BUNDLE_HELD) m.second = {"expired", "expired, not delivered (" + m.second.second + ")"};
				member_final(r);
			} else if (r.role == "source")
				set_status(r, "expired", "expired, not delivered: no receipt from " + r.h.dest() + " by " + fmt_utc(double(r.h.expires)) +
				                             (r.original.empty() ? std::string() : " (the original is kept at " + r.original + ")"));
			else if (r.role == "transit") set_status(r, "expired", "expired here before " + (r.hop.empty() ? std::string("a next hop") : r.hop) + " took custody: deleted");
			else if (r.status == "held") set_status(r, "expired", "expired here before " + r.h.src + "'s node key could check its signature: deleted, not delivered");
			else {
				if (r.h.chunks > 1) ::unlink((dir + "/chunks/" + r.h.whole_hash + "/" + std::to_string(r.h.chunk) + BUNDLE_EXT).c_str());
				set_status(r, "expired", "expired before every chunk arrived: deleted");
			}
			++it;
			continue;
		}
		// post offices (postoffice.md): held at the destination's post office (no resends: it has it); a mailbox here
		// (retention, the other post office's copy); no word from a post office in time (the fallback)
		if (r.role == "source" && r.status == "mailbox") { ++it; continue; }
		if (!r.mbox.empty() && po_keep(r)) { ++it; continue; }
		if (r.role == "source" && !r.po.empty() && r.stored) po_fallback_check(r);
		if (r.role == "dest" && r.status == "held" && r.stored) { recheck_held(r); ++it; continue; }   // (its source's key may be here now)
		if (r.role == "dest" || !r.stored) { ++it; continue; }
		if (r.status == "held" || r.hop.empty() || r.status == "received") { place(r); ++it; continue; }
		// handed, and the file is gone from the shared folder: the next hop stored it and deleted it, and the sync
		// brought the deletion back (custody, with no note: this station never deletes a handed file itself, and a
		// station takes one in before it deletes it; a source still waits for the receipt and sends again without one)
		if (r.status == "handed" && !exists(out_path(r))) { took_custody(r, r.hop); ++it; continue; }
		const bool h = handed(r, bc);
		if (r.status == "queued") {
			if (h) set_status(r, "handed", "handed to " + r.hop + " " + fmt_utc(now_) + " (waiting for " + r.hop + " to take custody)");
			else if (!exists(out_path(r))) place(r);   // its copy was removed: queued again
			else {
				// the route changed before it went: moved (with the router's estimates only when clearly better, so
				// two nearly equal routes do not take turns)
				std::vector<std::string> p = r.h.path;
				for (const std::string &x : r.late) p.push_back(x);
				if (r.h.multi() && r.h.stage_at.empty()) {   // (a destination set: its members now go different ways)
					if (multi_moved(r, p)) place(r, r.late);
				} else {
					HopChoice c = r.h.stage_at.empty() || r.h.stage_at == me ? choose(r.h, p) : choose_for(r.h, r.h.stage_at, p);
					if (c.hop.empty() && !r.late.empty()) c = r.h.stage_at.empty() || r.h.stage_at == me ? choose(r.h, r.h.path) : choose_for(r.h, r.h.stage_at, r.h.path);
					const bool better = r.eta <= 0 || c.eta <= 0 || c.hop.empty() || (c.eta - now_) < 0.8 * std::max(0.0, r.eta - now_);
					if (c.hop != r.hop && better && r.h.stage_at != me) place(r);
				}
			}
		}
		// no custody (passing through) or no receipt (the source) in time: again, another way. A bundle still queued
		// for a hop the router expected to meet counts too: that station has not been in touch
		const bool waiting = r.mbox.empty() && (r.status == "handed" || (r.status == "queued" && r.hop_eta > 0) || (r.role == "source" && r.status == "custody" && r.wants_receipt()));
		const double after = resend_after(r);
		// (a destination set at its source: only the members with no answer go again; none: it waits for them)
		std::vector<std::string> open;
		if (waiting && r.role == "source" && r.h.multi() && r.status == "custody") {
			open = open_members(r);
			if (open.empty()) { ++it; continue; }
		}
		if (waiting && now_ - r.placed > after) {
			const std::string was = r.hop;
			const bool receipt = r.role == "source" && r.status == "custody";
			if (!open.empty() && open.size() < r.h.carried().size()) {
				// the answered members stay on a record of their own (no copy: their answers, the final receipts)
				std::vector<std::string> rest;
				for (const std::string &d : r.h.carried()) if (std::find(open.begin(), open.end(), d) == open.end()) rest.push_back(d);
				BundleRec s = r;
				s.key.clear();
				s.hop.clear();
				s.outn.clear();
				s.stored = false;
				s.status = BUNDLE_STAGED;
				s.h.carry(rest);
				member_final(add_rec(s));
				r.h.carry(open);
			}
			unplace(r);       // (the old copy, if still there)
			r.resends++;      // (a new file name)
			r.hop.clear();
			if (std::find(r.late.begin(), r.late.end(), was) == r.late.end()) r.late.push_back(was);
			place(r, r.late);
			if (r.status == "queued") {
				const size_t k = r.detail.find("; route ");
				set_status(r, "queued", "sent again via " + r.hop + ": no " + (receipt ? "receipt" : "custody") + " after " + fmt_dur(after) +
				                            (r.hop == was ? " (no other next hop)" : " (by " + was + " before)") + (k == std::string::npos ? std::string() : r.detail.substr(k)));
			}
		}
		++it;
	}
	for (auto it = seen_.begin(); it != seen_.end();) {
		if (it->second < int64_t(now_) - 86400 && !idx_.count(it->first)) { it = seen_.erase(it); dirty_ = true; }
		else ++it;
	}
}

void Bundles::send_notes()
{
	// (custody needs no note: deleting the handed file says it, and the deletion goes back with the next sync)
	for (auto &kv : receipts_out_) {
		if (kv.second.empty() || kv.first == me) continue;
		std::string id;
		make(kv.first, "receipt", "", bundle_receipts_encode(kv.second, int64_t(now_)), 1, "", "", "", id);   // (make: created = now_)
	}
	receipts_out_.clear();
	dirty_ = true;
}

// Out folders: only what is queued or handed for that neighbour stays.
void Bundles::gc_out()
{
	std::map<std::string, std::set<std::string>> want;   // peer -> the names that stay
	for (auto &kv : idx_) {
		const BundleRec &r = kv.second;
		if (!r.hop.empty() && (r.role == "control" || (!r.final_() && (r.status == "queued" || r.status == "handed")))) want[r.hop].insert(out_name(r));
		if (!r.final_() && r.rep_st == "queued" && !r.rep.empty()) want[r.rep].insert(r.rep_outn);   // (a post office's copy for the other one)
	}
	for (const std::string &p : peers()) {
		const std::string d = out_dir(p, me);
		const std::set<std::string> &w = want[p];
		for (const std::string &n : list_dir(d, false)) {
			if (n[0] == '.' || !ends_with(n, BUNDLE_EXT)) continue;
			if (!w.count(n)) ::unlink((d + "/" + n).c_str());
		}
	}
}

void Bundles::write_status_files()
{
	for (const std::string &sf : status_files_) {
		std::vector<const BundleRec *> rs;
		for (auto &kv : idx_) if (kv.second.statusf == sf && kv.second.role == "source") rs.push_back(&kv.second);
		if (rs.empty()) continue;
		std::sort(rs.begin(), rs.end(), [](const BundleRec *a, const BundleRec *b) { return a->origin != b->origin ? a->origin < b->origin : a->h.chunk < b->h.chunk; });
		std::string t;
		const bool dest = ends_with(sf, std::string("/.signum-dest") + BUNDLE_STATUS_EXT);
		if (dest) t = "What this folder sent (.signum-dest), " + fmt_utc(now_) + ":\n";
		std::string last;
		for (const BundleRec *r : rs) {
			const std::string head = r->h.name + " for " + r->h.dest();
			if (head != last) {
				t += head + " (" + fmt_bytes(double(r->h.chunks > 1 ? r->h.whole_size : r->h.size)) + ", class " + std::to_string(r->h.prio) +
				     (r->h.chunks > 1 ? ", " + std::to_string(r->h.chunks) + " chunks" : "") +
				     (r->h.never() ? std::string(", never expires") : ", expires " + fmt_utc(double(r->h.expires))) + ")\n";
				last = head;
			}
			t += "  " + (r->h.chunks > 1 ? "chunk " + std::to_string(r->h.chunk + 1) + ": " : std::string()) + r->status + ": " + r->detail + "  [" + id8(r->h.id) + ", " + fmt_utc(r->updated) + "]\n";
		}
		if (!dest && !rs[0]->original.empty()) t += "The original is kept at " + rs[0]->original + "\n";
		put_file(root + "/" + sf, t);
	}
	status_files_.clear();
}

void Bundles::finish()
{
	write_status_files();
	if (dirty_) save();
	if (emit) for (const std::string &id : changed_) { auto it = idx_.find(id); if (it != idx_.end()) emit("bundle", it->second.json()); }
	changed_.clear();
}

void Bundles::process()
{
	now_ = now();
	load_config();
	const std::vector<std::string> ps = peers();
	for (const std::string &p : ps) ingest(p);
	for (const std::string &p : ps) { intake_to(p); intake_dest(p); }
	housekeeping();
	send_notes();
	gc_out();
	po_status_files();
	finish();
}

std::string Bundles::list_json() const
{
	std::vector<const BundleRec *> rs;
	for (auto &kv : idx_) if (kv.second.role != "control") rs.push_back(&kv.second);
	std::sort(rs.begin(), rs.end(), [](const BundleRec *a, const BundleRec *b) { return a->updated > b->updated; });
	if (rs.size() > 300) rs.resize(300);
	std::string j = "{\"me\":" + q(me) + ",\"config\":" + config_json() + ",\"bundles\":[";
	for (size_t i = 0; i < rs.size(); i++) j += (i ? "," : "") + rs[i]->json();
	return j + "]}";
}

}  // namespace hfsync
