// bundle.cpp: the bundle layer (bundle.hpp, docs/md/bundles.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "bundle.hpp"
#include "sha256.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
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
	for (auto &kv : extra) j += "," + qb(kv.first) + ":" + kv.second;
	return j + "}";
}

bool BundleHeader::from_json(const jsonm::Value &v, std::string &err)
{
	if (v.kind != jsonm::Value::OBJ) { err = "the header is not an object"; return false; }
	static const std::set<std::string> known = {"v", "id", "src", "dst", "type", "prio", "created", "expires", "hops", "path", "size", "hash",
	                                            "name", "key", "nonce", "chunk", "whole", "sig"};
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
	chunk = 0;
	chunks = 1;
	if (const jsonm::Value *c = v.get("chunk"))
		if (c->kind == jsonm::Value::ARR && c->a.size() == 2) { chunk = int(c->a[0].n); chunks = int(c->a[1].n); }
	if (const jsonm::Value *w = v.get("whole")) { whole_hash = w->str("hash"); whole_size = int64_t(w->num("size")); }
	extra.clear();
	for (auto &kv : v.o) if (!known.count(kv.first)) extra[kv.first] = json_value_text(kv.second);
	if (id.size() != 32 || src.empty() || dst.empty() || type.empty()) { err = "the header's id, source, destination or type is missing"; return false; }
	if (dst.size() != 1) { err = "more than one destination (format 1 has one per bundle)"; return false; }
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

std::string BundleHeader::file_name() const { return std::to_string(prio) + "-" + id + BUNDLE_EXT; }

std::string bundle_payload_hash(const std::string &p)
{
	Sha256 s;
	s.update(p);
	return s.hex().substr(0, 32);
}

std::string bundle_encode(const Bundle &b)
{
	const std::string h = b.h.json();
	std::string o = BUNDLE_MAGIC;
	o += char(BUNDLE_FORMAT);
	const uint32_t n = uint32_t(h.size());
	o += char((n >> 24) & 0xFF);
	o += char((n >> 16) & 0xFF);
	o += char((n >> 8) & 0xFF);
	o += char(n & 0xFF);
	o += h;
	o += b.payload;
	return o;
}

bool bundle_decode(const std::string &bytes, Bundle &b, std::string &err)
{
	if (bytes.size() < 9 || bytes.compare(0, 4, BUNDLE_MAGIC) != 0) { err = "not a bundle"; return false; }
	const int fmt = (unsigned char)bytes[4];
	if (fmt != BUNDLE_FORMAT) { err = "bundle format " + std::to_string(fmt) + " is not known here (this station reads format " + std::to_string(BUNDLE_FORMAT) + ")"; return false; }
	const uint32_t n = (uint32_t((unsigned char)bytes[5]) << 24) | (uint32_t((unsigned char)bytes[6]) << 16) | (uint32_t((unsigned char)bytes[7]) << 8) | uint32_t((unsigned char)bytes[8]);
	if (n > 65536 || size_t(n) > bytes.size() - 9) { err = "a bad header length"; return false; }
	jsonm::Value v;
	if (!jsonm::parse(bytes.substr(9, n), v)) { err = "the header is not JSON"; return false; }
	if (!b.h.from_json(v, err)) return false;
	b.payload = bytes.substr(9 + n);
	if (int64_t(b.payload.size()) != b.h.size) { err = "the payload is " + std::to_string(b.payload.size()) + " bytes, the header says " + i64(b.h.size); return false; }
	if (bundle_payload_hash(b.payload) != b.h.hash) { err = "the payload's hash does not match"; return false; }
	if (b.h.compute_id() != b.h.id) { err = "the id does not match the header"; return false; }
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
	std::string j = "{\"id\":" + q(h.id) + ",\"src\":" + q(h.src) + ",\"dst\":" + q(h.dest()) + ",\"type\":" + q(h.type) + ",\"prio\":" + std::to_string(h.prio) +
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
	auto gx = h.extra.find("grp");
	if (gx != h.extra.end()) j += ",\"grp\":" + gx->second;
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

bool Bundles::for_me(const std::string &d) const
{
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
	changed_.insert(r.h.id);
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
}

std::string Bundles::config_json() const
{
	std::string j = "{\"routes\":{";
	bool f = true;
	for (auto &kv : routes) { j += (f ? "" : ",") + q(kv.first) + ":" + q(kv.second); f = false; }
	j += "},\"labels\":[";
	f = true;
	for (auto &l : labels) { j += (f ? "" : ",") + q(l); f = false; }
	j += "],\"groups\":[";
	f = true;
	for (auto &l : groups) { j += (f ? "" : ",") + q(l); f = false; }
	char b[200];
	std::snprintf(b, sizeof b, "],\"expected_s\":%.0f,\"resend_min_s\":%.0f,\"resend_max_s\":%.0f,\"internet_min_class\":%d,\"hop_limit\":%d}", expected_s, resend_min_s,
	              resend_max_s, internet_min_class, hop_limit);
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
	return save_config() ? "" : "cannot write " + dir + "/config.json";
}

void Bundles::load()
{
	idx_.clear();
	seen_.clear();
	dest_done_.clear();
	latest_.clear();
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
			r.statusf = x.str("statusf");
			r.stored = x.get("stored") && x.get("stored")->b;
			r.resends = int(x.num("resends"));
			r.eta = x.num("eta");
			r.hop_eta = x.num("hop_eta");
			r.back_s = x.num("back_s");
			r.route = get_strs(x.get("route"));
			r.internet = x.get("internet") && x.get("internet")->b;
			r.group = x.get("group") && x.get("group")->b;
			if (const jsonm::Value *m = x.get("members")) for (auto &mv : m->o) if (mv.second.kind == jsonm::Value::STR) r.members[mv.first] = mv.second.s;
			idx_[r.h.id] = r;
		}
	if (const jsonm::Value *x = v.get("seen")) for (auto &kv : x->o) seen_[kv.first] = int64_t(kv.second.n);
	if (const jsonm::Value *x = v.get("dest")) for (auto &kv : x->o) dest_done_[kv.first] = kv.second.s;
	if (const jsonm::Value *x = v.get("latest")) for (auto &kv : x->o) latest_[kv.first] = int64_t(kv.second.n);
	if (const jsonm::Value *x = v.get("custody_out")) for (auto &kv : x->o) custody_out_[kv.first] = get_strs(&kv.second);
	if (const jsonm::Value *x = v.get("receipts_out"))
		for (auto &kv : x->o)
			for (auto &e : kv.second.a)
				if (e.kind == jsonm::Value::ARR && e.a.size() == 4) receipts_out_[kv.first].push_back(Receipt{e.a[0].s, e.a[1].s, e.a[2].s, int64_t(e.a[3].n)});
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
		if (r.group) {
			g += ",\"group\":true,\"members\":{";
			bool mf = true;
			for (auto &m : r.members) { g += (mf ? "" : ",") + qb(m.first) + ":" + qb(m.second); mf = false; }
			g += "}";
		}
		j += (f ? "" : ",") + qb(kv.first) + ":{\"h\":" + r.h.json() + ",\"role\":" + qb(r.role) + ",\"status\":" + qb(r.status) + ",\"detail\":" + qb(r.detail) +
		     ",\"hop\":" + qb(r.hop) + ",\"tried\":" + strarr(r.tried) + ",\"late\":" + strarr(r.late) + ",\"custody\":" + qb(r.custody) + ",\"origin\":" + qb(r.origin) +
		     ",\"original\":" + qb(r.original) + ",\"statusf\":" + qb(r.statusf) + b + g + "}";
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
	j += "},\"custody_out\":{";
	f = true;
	for (auto &kv : custody_out_) { j += (f ? "" : ",") + qb(kv.first) + ":" + strarr(kv.second); f = false; }
	j += "},\"receipts_out\":{";
	f = true;
	for (auto &kv : receipts_out_) {
		j += (f ? "" : ",") + qb(kv.first) + ":[";
		for (size_t i = 0; i < kv.second.size(); i++)
			j += (i ? "," : "") + std::string("[") + qb(kv.second[i].id) + "," + qb(kv.second[i].status) + "," + qb(kv.second[i].why) + "," + i64(kv.second[i].t) + "]";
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
	if (next_hop_fn) { c.hop = next_hop_fn(dst, path); return c; }
	if (for_me(dst)) { c.hop = me; return c; }
	auto ok = [&](const std::string &x) { return !x.empty() && x != me && std::find(path.begin(), path.end(), x) == path.end(); };
	// 1. a static route for this destination: the operator's override wins
	auto it = routes.find(dst);
	if (it != routes.end() && ok(it->second)) { c.hop = it->second; c.why = "by the static route for " + dst; return c; }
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

void Bundles::place(BundleRec &r, const std::vector<std::string> &exclude)
{
	std::vector<std::string> path = r.h.path;
	for (const std::string &x : exclude) path.push_back(x);
	HopChoice c = choose(r.h, path);
	if (c.hop.empty() && !exclude.empty()) c = choose(r.h, r.h.path);   // nothing else: the same hop again
	const std::string hop = c.hop;
	if (hop.empty() || hop == me) {
		if (r.status == "queued") unplace(r);   // (not handed yet: the route went away)
		r.hop.clear();
		r.route.clear();
		r.eta = r.hop_eta = r.back_s = 0;
		r.internet = false;
		set_status(r, "held", "held: " + (c.why.empty() ? "no route to " + r.h.dest() + " yet" : c.why) + " (waits; expires " + fmt_utc(double(r.h.expires)) + ")");
		return;
	}
	Bundle b;
	if (!load_bundle(r.h.id, b)) {
		r.stored = false;
		set_status(r, "failed", "failed: the stored copy is missing or damaged");
		return;
	}
	if (!r.hop.empty() && r.hop != hop) unplace(r);
	b.h.path = r.h.path;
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
		if (c.eta > now_) how += ", expected at " + r.h.dest() + " in about " + fmt_dur(c.eta - now_);
		if (c.internet) how += " (the internet as a head start: an RF path exists too)";
	} else if (!c.why.empty()) how = "; " + c.why;
	set_status(r, "queued", "queued for " + hop + " (goes with the next sync with " + hop + ")" + how);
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
	if (r.stored) ::unlink(store_path(r.h.id).c_str());
	r.stored = false;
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
		if (o.h.id == nr.h.id || o.h.key != nr.h.key || o.h.src != nr.h.src || o.h.dest() != nr.h.dest()) continue;
		if (o.h.nonce == nr.h.nonce || o.h.created > nr.h.created) continue;   // (a chunk of the same file; or newer)
		if (o.role != "source" && o.role != "transit") continue;
		if (o.status != "queued" && o.status != "held") continue;   // handed on already: the destination sorts it out
		drop_copies(o);
		set_status(o, "superseded", "superseded: a newer version (" + id8(nr.h.id) + ") replaced it before it was sent");
	}
}

// ---------------------------------------------------------------- making bundles

std::string Bundles::make(const std::string &dst, const std::string &type, const std::string &name, const std::string &payload, int prio,
                          const std::string &key, const std::string &origin, const std::string &original, std::string &id_out, int hops, int64_t ttl,
                          const std::map<std::string, std::string> *extra)
{
	const bool group = !(extra && extra->count("grp")) && !dst.empty() && dst[0] == '@' && label_view && type != "receipt" && type != "custody" &&
	                   label_view(dst.substr(1)).group;
	Bundle b;
	if (extra) b.h.extra = *extra;
	b.h.src = me;
	b.h.dst = {dst};
	b.h.type = type;
	b.h.prio = prio;
	b.h.created = int64_t(now_);
	b.h.expires = b.h.created + (ttl > 0 ? ttl : bundle_lifetime(prio));   // (the sender may set it)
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
		expand_group(idx_[b.h.id]);
		id_out = b.h.id;
		return "";
	}
	const std::string hop = choose(b.h, b.h.path).hop;
	const std::vector<Bundle> parts = bundle_split(b, chunk_limit(hop));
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
	bool loaded = false;
	for (const std::string &m : lv.holders) {
		if (m == me || p.members.count(m)) continue;
		if (!loaded && !(loaded = load_bundle(p.h.id, b))) { set_status(p, "failed", "failed: the stored copy is missing or damaged"); return; }
		std::map<std::string, std::string> x = {{"grp", qb(g)}, {"gid", qb(p.h.id)}};
		if (p.h.inet_ok()) x["inet"] = "true";
		std::string id;
		const std::string err = make(m, p.h.type, p.h.name, b.payload, p.h.prio, p.h.key, p.origin, p.original, id, p.h.hops,
		                             std::max<int64_t>(60, p.h.expires - int64_t(now_)), &x);
		if (err.empty()) { p.members[m] = id; dirty_ = true; }
		else if (emit) emit("info", "{\"text\":" + q("the copy of " + id8(p.h.id) + " for " + m + " (" + g + ") was not made: " + err) + "}");
	}
	group_status(p);
}

void Bundles::group_status(BundleRec &p)
{
	const std::string g = p.h.dest();
	int n = 0, del = 0, fail = 0, exp = 0;
	for (auto &kv : p.members) {
		n++;
		auto it = idx_.find(kv.second);
		const std::string st = it == idx_.end() ? std::string("expired") : it->second.status;
		if (st == "delivered") del++;
		else if (st == "failed") fail++;
		else if (st == "expired" || st == "superseded") exp++;
	}
	if (p.h.expires <= int64_t(now_)) {
		if (n > 0 && del == n) set_status(p, "delivered", "delivered to every member of " + g + " (" + std::to_string(n) + ")");
		else set_status(p, "expired", "expired: delivered to " + std::to_string(del) + " of " + std::to_string(n) + " known member(s) of " + g);
		drop_copies(p);
		return;
	}
	if (n == 0) { set_status(p, "held", "held: no member of " + g + " known yet (waits; members that appear before " + fmt_utc(double(p.h.expires)) + " get a copy)"); return; }
	set_status(p, "group", g + ": " + std::to_string(n) + " member(s): " + std::to_string(del) + " delivered, " + std::to_string(n - del - fail - exp) + " on the way" +
	                           (fail ? ", " + std::to_string(fail) + " failed" : "") + (exp ? ", " + std::to_string(exp) + " expired" : "") +
	                           " (new members get a copy until " + fmt_utc(double(p.h.expires)) + ")");
}

// A hop-local note (custody) straight into that neighbour's out folder: never routed, never stored.
std::string Bundles::control(const std::string &dst, const std::string &type, const std::string &payload)
{
	Bundle b;
	b.h.src = me;
	b.h.dst = {dst};
	b.h.type = type;
	b.h.prio = 1;
	b.h.created = int64_t(now_);
	b.h.expires = b.h.created + bundle_lifetime(1);
	b.h.hops = 1;
	b.h.path = {me};
	b.h.size = int64_t(payload.size());
	b.h.hash = bundle_payload_hash(payload);
	b.h.nonce = nonce8();
	b.payload = payload;
	b.h.id = b.h.compute_id();
	Folder f(root + "/" + dst);
	if (!f.write_atomic(".signum/out/" + me + "/" + b.h.file_name(), bundle_encode(b), std::nullopt)) return "cannot write";
	BundleRec r;
	r.h = b.h;
	r.role = "control";
	r.hop = dst;
	r.placed = now_;
	r.updated = now_;
	r.status = "queued";
	r.detail = type + " note for " + dst;
	idx_[b.h.id] = r;
	dirty_ = true;
	return "";
}

std::string Bundles::submit(const std::string &dst0, const std::string &type, const std::string &name, const std::string &payload, int prio,
                            const std::string &key, std::string &id_out, int64_t ttl, bool inet_ok)
{
	now_ = now();
	load_config();
	std::string err;
	const std::string dst = bundle_norm_dest(dst0, err);
	if (dst.empty()) return err;
	const bool group = dst[0] == '@' && label_view && label_view(dst.substr(1)).group;
	if (for_me(dst) && !group) return dst + " is this station";
	if (type != "msg" && type != "file" && !handlers.count(type)) return "type: msg, file or one with a handler here (" + type + ")";   // (forms: form, fill, formreq)
	if (prio != 0 && prio != 3 && prio != 4 && prio != 5) return "class: 0, 3, 4 or 5 (the others are set by the software)";
	if (type == "file" && (name.empty() || !safe_relpath(name))) return "a file needs a plain relative name";
	const std::string r = refuse(int64_t(payload.size()), next_hop(dst, {me}));
	if (!r.empty()) return r;
	if (ttl < 0 || (ttl > 0 && ttl < 60) || ttl > 365 * 86400) return "ttl: 60 s to a year (0: by class)";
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
		std::rename(file.c_str(), to.c_str());
		if (emit) emit("info", "{\"text\":" + q("a bundle from " + peer + " could not be read (" + err + "): moved to " + to) + "}");
		return;
	}
	const std::string id = b.h.id;
	auto gone = [&]() { ::unlink(file.c_str()); };   // (the deletion goes back to the peer with the next sync)
	if (b.h.type == "custody") {
		if (for_me(b.h.dest())) on_custody(peer, b);
		gone();
		return;
	}
	custody_out_[peer].push_back(id);                // whatever happens next, it is off the neighbour's hands
	dirty_ = true;
	if (seen_.count(id)) {
		gone();
		auto it = idx_.find(id);
		// the source sent it again: the receipt it never got goes again
		if (it != idx_.end() && it->second.role == "dest" && it->second.status == "delivered" && it->second.h.src != me)
			receipts_out_[it->second.h.src].push_back(Receipt{id, "delivered", "", int64_t(it->second.done)});
		return;
	}
	if (b.h.expires <= int64_t(now_)) {
		gone();
		if (emit) emit("info", "{\"text\":" + q("an expired bundle (" + id8(id) + ", " + b.h.src + " to " + b.h.dest() + ") from " + peer + " was deleted") + "}");
		return;
	}
	seen_[id] = b.h.expires;
	if (b.h.type == "receipt" && for_me(b.h.dest())) {
		on_receipt(b);
		gone();
		return;
	}
	if (for_me(b.h.dest())) {
		BundleRec r;
		r.h = b.h;
		r.h.path.push_back(me);
		r.role = "dest";
		r.updated = now_;
		gone();
		// a group's copy: one delivery per group bundle (gid), however many copies arrive
		auto gx = b.h.extra.find("gid");
		jsonm::Value gv;
		const std::string gid = gx != b.h.extra.end() && jsonm::parse(gx->second, gv) && gv.kind == jsonm::Value::STR ? gv.s : "";
		if (!gid.empty() && b.h.chunks <= 1 && seen_.count("g:" + gid)) {
			idx_[id] = r;
			set_status(idx_[id], "delivered", "a second copy of group bundle " + id8(gid) + ": delivered here already");
			idx_[id].done = now_;
			if (b.h.src != me) receipts_out_[b.h.src].push_back(Receipt{id, "delivered", "a copy was delivered already", int64_t(now_)});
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
		if (b.h.src != me && b.h.type != "receipt") receipts_out_[b.h.src].push_back(Receipt{id, "failed", why, int64_t(now_)});
		if (emit) emit("info", "{\"text\":" + q("bundle " + id8(id) + " (" + b.h.src + " to " + b.h.dest() + ") from " + peer + " not forwarded: " + why) + "}");
	};
	if (std::find(b.h.path.begin(), b.h.path.end(), me) != b.h.path.end()) { fail("it came back to " + me + " (a loop)"); return; }
	if (int(b.h.path.size()) >= b.h.hops) { fail("hop limit " + std::to_string(b.h.hops) + " reached at " + me); return; }
	b.h.path.push_back(me);
	if (!store(b)) {
		seen_.erase(id);
		custody_out_[peer].pop_back();
		if (emit) emit("info", "{\"text\":" + q("cannot store bundle " + id8(id) + " from " + peer + ": left where it is") + "}");
		return;
	}
	BundleRec r;
	r.h = b.h;
	r.role = "transit";
	r.stored = true;
	r.updated = now_;
	r.status = "received";
	r.detail = "received from " + peer;
	idx_[id] = r;
	gone();
	supersede(idx_[id]);
	place(idx_[id]);
}

void Bundles::on_custody(const std::string &peer, const Bundle &b)
{
	jsonm::Value v;
	if (!jsonm::parse(b.payload, v)) return;
	for (const std::string &id : get_strs(v.get("ids"))) {
		auto it = idx_.find(id);
		if (it == idx_.end()) continue;
		BundleRec &r = it->second;
		if (r.role != "source" && r.role != "transit") continue;
		if (r.status == "delivered" || r.status == "expired" || r.status == "failed") continue;
		r.custody = peer;
		if (r.role == "source" && r.wants_receipt()) {
			unplace(r);   // (the neighbour deleted its copy; ours goes too)
			set_status(r, "custody", "custody at " + peer + " (waiting for the receipt from " + r.h.dest() + ")");
		} else {
			drop_copies(r);
			set_status(r, "custody", peer + " took custody: deleted here");
		}
	}
}

void Bundles::on_receipt(const Bundle &b)
{
	jsonm::Value v;
	if (!jsonm::parse(b.payload, v)) return;
	const jsonm::Value *rs = v.get("r");
	if (!rs || rs->kind != jsonm::Value::ARR) return;
	const std::string at = v.str("at", b.h.src);
	for (const jsonm::Value &e : rs->a) {
		auto it = idx_.find(e.str("id"));
		if (it == idx_.end() || it->second.role != "source") continue;
		BundleRec &r = it->second;
		if (r.status == "delivered") continue;
		drop_copies(r);
		const std::string why = e.str("why");
		if (e.str("s") == "delivered") {
			set_status(r, "delivered", "delivered at " + at + " " + fmt_utc(e.num("t")) + (why.empty() ? "" : " (" + why + ")"));
			r.done = e.num("t") > 0 ? e.num("t") : now_;
		} else {
			set_status(r, "failed", "failed: " + (why.empty() ? std::string("not delivered") : why) + " (reported by " + at + ")");
		}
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
			receipts_out_[b.h.src].push_back(Receipt{id, "failed", err + " at " + me, int64_t(now_)});
		}
		rm_tree(cd);
		return;
	}
	rm_tree(cd);
	deliver_whole(whole, r, ids);
}

void Bundles::deliver_whole(const Bundle &b, BundleRec &r, std::vector<std::string> ids)
{
	auto all = [&](const std::string &st, const std::string &detail, const std::string &rst, const std::string &why) {
		for (const std::string &id : ids) {
			auto it = idx_.find(id);
			if (it != idx_.end()) set_status(it->second, st, detail);
			if (b.h.src != me) receipts_out_[b.h.src].push_back(Receipt{id, rst, why, int64_t(now_)});
		}
		dirty_ = true;
	};
	(void)r;
	if (!b.h.key.empty()) {
		const std::string k = b.h.key + "|" + b.h.src;
		if (latest_.count(k) && latest_[k] > b.h.created) { all("superseded", "not delivered: a newer version arrived first", "delivered", "superseded by a newer version"); return; }
		latest_[k] = b.h.created;
	}
	const std::string ib = root + "/" + BUNDLE_INBOX + "/" + b.h.src;
	std::string err, where;
	auto h = handlers.find(b.h.type);
	if (h != handlers.end() && h->second) {
		err = h->second(b, ib);
		where = "handed to the " + b.h.type + " handler";
	} else if (b.h.type == "msg") {
		const std::string rel = "msg-" + stamp(double(b.h.created)) + "-" + id8(b.h.id) + ".txt";
		if (!Folder(ib).write_atomic(rel, b.payload, std::nullopt)) err = "cannot write " + ib + "/" + rel;
		where = BUNDLE_INBOX + std::string("/") + b.h.src + "/" + rel;
		if (err.empty() && emit)
			emit("message", "{\"id\":" + q(b.h.id) + ",\"src\":" + q(b.h.src) + ",\"dst\":" + q(b.h.dest()) + ",\"created\":" + i64(b.h.created) +
			                    ",\"prio\":" + std::to_string(b.h.prio) + ",\"text\":" + q(b.payload) + ",\"file\":" + q(where) + "}");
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
		where = BUNDLE_INBOX + std::string("/") + b.h.src + "/" + rel;
	}
	if (!err.empty()) { all("failed", "failed here: " + err, "failed", err + " at " + me); return; }
	all("delivered", "delivered here: " + where, "delivered", "");
	for (const std::string &id : ids) { auto it = idx_.find(id); if (it != idx_.end()) it->second.done = now_; }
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
				if (for_me(dst) && !(dst[0] == '@' && label_view && label_view(dst.substr(1)).group)) {
					const std::string to = root + "/" + BUNDLE_INBOX + "/" + me + "/" + rel;
					Folder::mkpath(to.substr(0, to.rfind('/')));
					if (!exists(to) && std::rename(f.c_str(), to.c_str()) == 0) put_file(sf, rel + ": " + dst + " is this station: moved to " + to + "\n");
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
				std::string data;
				if (!slurp(f, data)) continue;
				const std::string original = dir + "/sent/" + (dst[0] == '@' ? "at-" + dst.substr(1) : dst) + "/" + stamp(now_) + "-" + base_name(rel);
				std::string id;
				const std::string e = make(dst, "file", rel, data, ck.klass("to/" + D + "/" + rel), "to:" + peer + "/to/" + D + "/" + rel, origin, original, id);
				if (!e.empty()) { put_file(sf, rel + " for " + dst + ": not sent: " + e + "\n"); continue; }
				Folder::mkpath(original.substr(0, original.rfind('/')));
				if (std::rename(f.c_str(), original.c_str()) != 0) ::unlink(f.c_str());   // (the store has its bytes in any case)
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
		else bad.push_back("unknown setting " + k);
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
			std::string data;
			bool read = false;
			for (const std::string &dst : dsts) {
				if (for_me(dst) && !(dst[0] == '@' && label_view && label_view(dst.substr(1)).group)) continue;
				const std::string k = peer + "/" + frel + "|" + dst;
				auto it = dest_done_.find(k);
				if (it != dest_done_.end() && it->second == h) continue;
				const std::string why = refuse(int64_t(st.st_size), next_hop(dst, {me}));
				if (!why.empty()) { problems += "  " + name + " for " + dst + ": " + why + "\n"; continue; }
				if (!read && !slurp(f, data)) break;
				read = true;
				std::string id;
				const std::string base = rel.empty() ? peer : base_name(rel);
				const std::string e = make(dst, "file", base + "/" + name, data, klass >= 0 ? klass : ck.klass(frel), "dest:" + where + "|" + name, peer + "/" + frel, "", id);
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
			if (r.role == "source")
				set_status(r, "expired", "expired, not delivered: no receipt from " + r.h.dest() + " by " + fmt_utc(double(r.h.expires)) +
				                             (r.original.empty() ? std::string() : " (the original is kept at " + r.original + ")"));
			else if (r.role == "transit") set_status(r, "expired", "expired here before " + (r.hop.empty() ? std::string("a next hop") : r.hop) + " took custody: deleted");
			else {
				if (r.h.chunks > 1) ::unlink((dir + "/chunks/" + r.h.whole_hash + "/" + std::to_string(r.h.chunk) + BUNDLE_EXT).c_str());
				set_status(r, "expired", "expired before every chunk arrived: deleted");
			}
			++it;
			continue;
		}
		if (r.role == "dest" || !r.stored) { ++it; continue; }
		if (r.status == "held" || r.hop.empty() || r.status == "received") { place(r); ++it; continue; }
		const bool h = handed(r, bc);
		if (r.status == "queued") {
			if (h) set_status(r, "handed", "handed to " + r.hop + " " + fmt_utc(now_) + " (waiting for " + r.hop + " to take custody)");
			else if (!exists(out_path(r))) place(r);   // its copy was removed: queued again
			else {
				// the route changed before it went: moved (with the router's estimates only when clearly better, so
				// two nearly equal routes do not take turns)
				std::vector<std::string> p = r.h.path;
				for (const std::string &x : r.late) p.push_back(x);
				HopChoice c = choose(r.h, p);
				if (c.hop.empty() && !r.late.empty()) c = choose(r.h, r.h.path);
				const bool better = r.eta <= 0 || c.eta <= 0 || c.hop.empty() || (c.eta - now_) < 0.8 * std::max(0.0, r.eta - now_);
				if (c.hop != r.hop && better) place(r);
			}
		}
		// no custody (passing through) or no receipt (the source) in time: again, another way. A bundle still queued
		// for a hop the router expected to meet counts too: that station has not been in touch
		const bool waiting = r.status == "handed" || (r.status == "queued" && r.hop_eta > 0) || (r.role == "source" && r.status == "custody" && r.wants_receipt());
		const double after = resend_after(r);
		if (waiting && now_ - r.placed > after) {
			const std::string was = r.hop;
			const bool receipt = r.role == "source" && r.status == "custody";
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
	for (auto &kv : custody_out_) {
		if (kv.second.empty()) continue;
		std::string p = "{\"ids\":" + strarr(kv.second) + ",\"at\":" + q(me) + ",\"t\":" + i64(int64_t(now_)) + "}";
		control(kv.first, "custody", p);
	}
	custody_out_.clear();
	for (auto &kv : receipts_out_) {
		if (kv.second.empty() || kv.first == me) continue;
		std::string p = "{\"at\":" + q(me) + ",\"r\":[";
		for (size_t i = 0; i < kv.second.size(); i++) {
			const Receipt &r = kv.second[i];
			p += (i ? "," : "") + std::string("{\"id\":") + q(r.id) + ",\"s\":" + q(r.status) + ",\"t\":" + i64(r.t) + (r.why.empty() ? "" : ",\"why\":" + q(r.why)) + "}";
		}
		p += "]}";
		std::string id;
		make(kv.first, "receipt", "", p, 1, "", "", "", id);
	}
	receipts_out_.clear();
	dirty_ = true;
}

// Out folders: only what is queued or handed for that neighbour stays.
void Bundles::gc_out()
{
	for (const std::string &p : peers()) {
		const std::string d = out_dir(p, me);
		for (const std::string &n : list_dir(d, false)) {
			if (n[0] == '.' || !ends_with(n, BUNDLE_EXT)) continue;
			const std::string id = n.size() >= 34 && n[1] == '-' ? n.substr(2, 32) : "";   // "<class>-<id>[-rN].sgb"
			auto it = idx_.find(id);
			const bool keep = it != idx_.end() && it->second.hop == p && out_name(it->second) == n &&
			                  (it->second.role == "control" || (!it->second.final_() && (it->second.status == "queued" || it->second.status == "handed")));
			if (!keep) ::unlink((d + "/" + n).c_str());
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
				     (r->h.chunks > 1 ? ", " + std::to_string(r->h.chunks) + " chunks" : "") + ")\n";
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
