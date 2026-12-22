// forms.cpp: form definitions, compact fill-ins, the library and the results (forms.hpp, docs/md/forms.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "forms.hpp"

#include "bundle.hpp"
#include "checks.hpp"
#include "folder.hpp"
#include "sha256.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hfsync {

namespace {

// A JSON string for the GUI / API: valid UTF-8 as it is, any other byte as \u00XX (always valid text).
std::string q(const std::string &s)
{
	std::string o = "\"";
	for (size_t i = 0; i < s.size();) {
		const unsigned char c = (unsigned char)s[i];
		if (c == '"') { o += "\\\""; i++; continue; }
		if (c == '\\') { o += "\\\\"; i++; continue; }
		if (c == '\n') { o += "\\n"; i++; continue; }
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
std::string i64(int64_t v) { return std::to_string((long long)v); }
std::string up(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
std::string numtxt(double v, int dec = 6)
{
	char b[48];
	std::snprintf(b, sizeof b, "%.*f", dec, v);
	std::string s = b;
	if (s.find('.') != std::string::npos) { while (s.back() == '0') s.pop_back(); if (s.back() == '.') s.pop_back(); }
	return s == "-0" ? "0" : s;
}
std::string hexs(const std::string &b)
{
	static const char *H = "0123456789abcdef";
	std::string o;
	for (unsigned char c : b) { o += H[c >> 4]; o += H[c & 15]; }
	return o;
}
bool unhex(const std::string &h, std::string &out)
{
	if (h.size() % 2) return false;
	out.clear();
	for (size_t i = 0; i < h.size(); i += 2) {
		int v = 0;
		for (int k = 0; k < 2; k++) {
			const char c = h[i + k];
			v = v * 16 + (c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1000);
		}
		if (v < 0) return false;
		out += char(v);
	}
	return true;
}
bool utf8_ok(const std::string &s)
{
	for (size_t i = 0; i < s.size();) {
		const unsigned char c = (unsigned char)s[i];
		if (c < 0x80) { i++; continue; }
		const size_t n = c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
		if (!n || i + n > s.size()) return false;
		for (size_t k = 1; k < n; k++) if (((unsigned char)s[i + k] & 0xC0) != 0x80) return false;
		i += n;
	}
	return true;
}
bool name_ok(const std::string &n)
{
	if (n.empty() || n.size() > 32) return false;
	for (size_t i = 0; i < n.size(); i++) {
		const char c = n[i];
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (i > 0 && (c == '_' || c == '-')))) return false;
	}
	return true;
}
bool id_ok(const std::string &n)
{
	if (n.empty() || n.size() > 16) return false;
	for (char c : n) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
	return true;
}
bool color_ok(const std::string &c)
{
	if (!(c.size() == 7 || c.size() == 4) || c[0] != '#') return false;
	for (size_t i = 1; i < c.size(); i++) if (!std::isxdigit((unsigned char)c[i])) return false;
	return true;
}
bool is_int(const jsonm::Value *v) { return v && v->kind == jsonm::Value::NUM && v->n == std::floor(v->n) && std::fabs(v->n) < 9e15; }

// ---- the byte layer
void put_varint(std::string &o, uint64_t v) { while (v >= 0x80) { o += char(0x80 | (v & 0x7F)); v >>= 7; } o += char(v); }
bool get_varint(const std::string &b, size_t &i, uint64_t &v)
{
	v = 0;
	for (int s = 0; s < 64; s += 7) {
		if (i >= b.size()) return false;
		const unsigned char c = (unsigned char)b[i++];
		v |= uint64_t(c & 0x7F) << s;
		if (!(c & 0x80)) return true;
	}
	return false;
}
uint64_t zz(int64_t v) { return (uint64_t(v) << 1) ^ uint64_t(v >> 63); }
int64_t unzz(uint64_t v) { return int64_t(v >> 1) ^ -int64_t(v & 1); }
void put_i24(std::string &o, int32_t v) { o += char((v >> 16) & 0xFF); o += char((v >> 8) & 0xFF); o += char(v & 0xFF); }
bool get_i24(const std::string &b, size_t &i, int32_t &v)
{
	if (i + 3 > b.size()) return false;
	uint32_t u = (uint32_t((unsigned char)b[i]) << 16) | (uint32_t((unsigned char)b[i + 1]) << 8) | uint32_t((unsigned char)b[i + 2]);
	i += 3;
	if (u & 0x800000) u |= 0xFF000000u;
	v = int32_t(u);
	return true;
}
bool put_str8(std::string &o, const std::string &s) { if (s.size() > 255) return false; o += char(s.size()); o += s; return true; }
bool get_str8(const std::string &b, size_t &i, std::string &s)
{
	if (i >= b.size()) return false;
	const size_t n = (unsigned char)b[i++];
	if (i + n > b.size()) return false;
	s = b.substr(i, n);
	i += n;
	return true;
}

// a position: one byte (low 3 bits: 0 none, 1 lat/lon, 2 locator; high 4 bits: the precision), then 3+3 bytes or a
// length-prefixed locator
const char *PRECS[] = {"", "", "ll2", "ll3", "ll4", "ll5", "grid4", "grid6"};
int prec_code(const std::string &p) { for (int i = 2; i < 8; i++) if (p == PRECS[i]) return i; return 0; }
std::string grid_norm(const std::string &g0)
{
	std::string g = g0;
	if (!(g.size() == 4 || g.size() == 6 || g.size() == 8)) return "";
	for (size_t i = 0; i < g.size(); i++) {
		char c = g[i];
		if (i < 2) { c = char(std::toupper((unsigned char)c)); if (c < 'A' || c > 'R') return ""; }
		else if (i < 4 || i >= 6) { if (c < '0' || c > '9') return ""; }
		else { c = char(std::tolower((unsigned char)c)); if (c < 'a' || c > 'x') return ""; }
		g[i] = c;
	}
	return g;
}
bool grid_center(const std::string &g, double &lat, double &lon)
{
	if (grid_norm(g).empty()) return false;
	double lo = (g[0] - 'A') * 20.0 - 180, la = (g[1] - 'A') * 10.0 - 90, w = 20, h = 10;
	lo += (g[2] - '0') * 2.0; la += (g[3] - '0') * 1.0; w = 2; h = 1;
	if (g.size() >= 6) { lo += (std::tolower(g[4]) - 'a') * (2.0 / 24); la += (std::tolower(g[5]) - 'a') * (1.0 / 24); w = 2.0 / 24; h = 1.0 / 24; }
	if (g.size() >= 8) { lo += (g[6] - '0') * (w / 10); la += (g[7] - '0') * (h / 10); w /= 10; h /= 10; }
	lat = la + h / 2;
	lon = lo + w / 2;
	return true;
}
void put_pos(std::string &o, const FillPos &p)
{
	if (!p.have) { o += char(0); return; }
	const int pc = prec_code(p.prec);
	if (!p.grid.empty()) { o += char(2 | (pc << 4)); put_str8(o, p.grid); return; }
	o += char(1 | (pc << 4));
	put_i24(o, int32_t(std::lround(std::max(-90.0, std::min(90.0, p.lat)) / 90.0 * 8388607.0)));
	double lon = p.lon;
	while (lon > 180) lon -= 360;
	while (lon < -180) lon += 360;
	put_i24(o, int32_t(std::lround(lon / 180.0 * 8388607.0)));
}
bool get_pos(const std::string &b, size_t &i, FillPos &p, std::string &err)
{
	if (i >= b.size()) { err = "cut short in a position"; return false; }
	const int k = (unsigned char)b[i++];
	p = FillPos{};
	const int pc = k >> 4;
	p.prec = pc < 8 ? PRECS[pc] : "";
	if ((k & 7) == 0) return true;
	if ((k & 7) == 1) {
		int32_t a, o;
		if (!get_i24(b, i, a) || !get_i24(b, i, o)) { err = "cut short in a position"; return false; }
		p.have = true;
		p.lat = a / 8388607.0 * 90.0;
		p.lon = o / 8388607.0 * 180.0;
		// shown at the precision it was sent with
		const int dec = pc >= 2 && pc <= 5 ? pc : 5;
		const double m = std::pow(10.0, dec);
		p.lat = std::round(p.lat * m) / m;
		p.lon = std::round(p.lon * m) / m;
		return true;
	}
	if ((k & 7) == 2) {
		std::string g;
		if (!get_str8(b, i, g)) { err = "cut short in a locator"; return false; }
		p.grid = grid_norm(g);
		if (p.grid.empty()) { err = "a bad locator"; return false; }
		p.have = true;
		grid_center(p.grid, p.lat, p.lon);
		return true;
	}
	err = "an unknown kind of position (" + std::to_string(k & 7) + ")";
	return false;
}
std::string pos_json(const FillPos &p)
{
	if (!p.have) return "null";
	return "{\"lat\":" + numtxt(p.lat, 5) + ",\"lon\":" + numtxt(p.lon, 5) + (p.grid.empty() ? "" : ",\"grid\":" + q(p.grid)) +
	       ",\"precision\":" + q(p.prec.empty() ? (p.grid.empty() ? "exact" : "grid" + std::to_string(p.grid.size())) : p.prec) + "}";
}
// "39.40,-104.62", "DM79nj", {"lat":..,"lon":..} or {"grid":..}
bool pos_from(const jsonm::Value &v, FillPos &p, std::string &err)
{
	p = FillPos{};
	if (v.kind == jsonm::Value::OBJ) {
		if (!v.str("grid").empty()) { p.grid = grid_norm(v.str("grid")); if (p.grid.empty()) { err = "not a locator: " + v.str("grid"); return false; } p.have = true; grid_center(p.grid, p.lat, p.lon); return true; }
		const jsonm::Value *a = v.get("lat"), *o = v.get("lon");
		if (!a || !o || a->kind != jsonm::Value::NUM || o->kind != jsonm::Value::NUM) { err = "a position needs lat and lon (or grid)"; return false; }
		p.lat = a->n; p.lon = o->n;
	} else if (v.kind == jsonm::Value::STR) {
		std::string s = v.s;
		while (!s.empty() && s.back() == ' ') s.pop_back();
		while (!s.empty() && s[0] == ' ') s.erase(0, 1);
		const std::string g = grid_norm(s);
		if (!g.empty()) { p.grid = g; p.have = true; grid_center(g, p.lat, p.lon); return true; }
		char *e = nullptr;
		p.lat = std::strtod(s.c_str(), &e);
		if (e == s.c_str() || (*e != ',' && *e != ' ')) { err = "not a position (LAT,LON or a locator): " + s; return false; }
		while (*e == ',' || *e == ' ') e++;
		char *e2 = nullptr;
		p.lon = std::strtod(e, &e2);
		if (e2 == e || *e2) { err = "not a position (LAT,LON or a locator): " + s; return false; }
	} else { err = "a position: LAT,LON or a locator"; return false; }
	if (!(p.lat >= -90 && p.lat <= 90 && p.lon >= -180 && p.lon <= 180)) { err = "a position out of range"; return false; }
	p.have = true;
	return true;
}

const char *PALETTE[] = {"#35c46a", "#e5484d", "#f5a524", "#4aa8ff", "#b78cff", "#2ec4c4", "#ff7ab6", "#a3b33a", "#c98a5a", "#8fa3b8"};

std::string list_strs(const std::vector<std::string> &v)
{
	std::string o = "[";
	for (size_t i = 0; i < v.size(); i++) o += (i ? "," : "") + q(v[i]);
	return o + "]";
}

}  // namespace

std::string choice_color(const FormField &fd, int i)
{
	if (i >= 0 && size_t(i) < fd.colors.size() && !fd.colors[i].empty()) {
		const std::string &c = fd.colors[i];
		if (c.size() == 4) return std::string("#") + c[1] + c[1] + c[2] + c[2] + c[3] + c[3];
		return c;
	}
	return i < 0 ? "#59606a" : PALETTE[size_t(i) % (sizeof PALETTE / sizeof *PALETTE)];
}

// ---------------------------------------------------------------- the definition

std::string FormDef::tag() const
{
	std::string raw;
	unhex(hash.substr(0, 8), raw);
	return raw;
}
int FormDef::field_index(const std::string &id) const
{
	for (size_t i = 0; i < fields.size(); i++) if (fields[i].id == id) return int(i);
	return -1;
}
std::string FormDef::summary_json() const
{
	std::string f = "[";
	for (size_t i = 0; i < fields.size(); i++) {
		const FormField &x = fields[i];
		f += std::string(i ? "," : "") + "{\"id\":" + q(x.id) + ",\"kind\":" + q(x.kind) + ",\"label\":" + q(x.label) + "}";
	}
	f += "]";
	const bool wl = origin == WL_ORIGIN;
	std::string rep = repeat_h > 0 ? "{\"every_h\":" + numtxt(repeat_h, 3) + "}" : on_change ? "{\"on_change\":true}" : "null";
	return "{\"name\":" + q(name) + ",\"version\":" + std::to_string(version) + ",\"title\":" + q(title) + ",\"publisher\":" + q(publisher) +
	       ",\"dest\":" + q(dest) + ",\"class\":" + std::to_string(prio) + ",\"repeat\":" + rep + ",\"supersede\":" + (supersede ? "true" : "false") +
	       ",\"hash\":" + q(hash.substr(0, 16)) + ",\"bytes\":" + std::to_string(text.size()) + ",\"issued\":" + i64(issued) + ",\"origin\":" + q(origin) +
	       ",\"winlink\":" + (wl ? "true" : "false") + ",\"fields\":" + f + "}";
}

std::string form_parse(const std::string &text, FormDef &d)
{
	d = FormDef{};
	if (text.size() > FORM_MAX_BYTES) return "a form definition may be at most " + std::to_string(FORM_MAX_BYTES) + " bytes (this one is " + std::to_string(text.size()) + ")";
	if (!utf8_ok(text)) return "a form definition must be UTF-8 text";
	jsonm::Value v;
	if (!jsonm::parse(text, v) || v.kind != jsonm::Value::OBJ) return "not JSON (a form definition is one JSON object)";
	const jsonm::Value *sch = v.get("signum_form");
	if (!is_int(sch)) return "not a Signum form: it needs \"signum_form\": 1";
	if (int(sch->n) > FORM_SCHEMA) return "a form of a newer schema (" + std::to_string(int(sch->n)) + "): this Signum reads " + std::to_string(FORM_SCHEMA);
	if (int(sch->n) < 1) return "\"signum_form\" must be 1";
	d.name = v.str("name");
	if (!name_ok(d.name)) return "name: 1-32 characters, lower-case letters, digits, - and _ (starting with a letter or digit): \"" + d.name + "\"";
	const jsonm::Value *ver = v.get("version");
	if (!is_int(ver) || ver->n < 1 || ver->n > 65535) return "version: a whole number, 1 to 65535";
	d.version = int(ver->n);
	d.title = v.str("title", d.name);
	if (d.title.size() > 80) return "title: at most 80 bytes";
	d.description = v.str("description");
	if (d.description.size() > 1000) return "description: at most 1000 bytes";
	d.publisher = up(v.str("publisher"));
	if (d.publisher.size() > 16) return "publisher: a call sign";
	if (const jsonm::Value *is = v.get("issued")) {
		if (!is_int(is) || is->n < 0 || is->n > 1e11) return "issued: when it was made, in UTC seconds";
		d.issued = int64_t(is->n);
	}
	d.origin = v.str("origin");
	if (d.origin.size() > 32) return "origin: at most 32 bytes";
	if (const jsonm::Value *w = v.get("winlink"); w && w->kind == jsonm::Value::OBJ) {   // (an adapted Winlink form: wlforms.hpp)
		d.wl_folder = w->str("folder");
		d.wl_display = w->str("display");
		d.wl_approx = w->get("approx") && w->get("approx")->kind == jsonm::Value::BOOL && w->get("approx")->b;
		d.wl_template = !w->str("template").empty();
	}
	if (!v.str("dest").empty()) {
		std::string e;
		d.dest = bundle_norm_dest(v.str("dest"), e);
		if (d.dest.empty()) return "dest: " + e;
	}
	if (const jsonm::Value *c = v.get("class")) {
		if (!is_int(c) || !(c->n == 0 || c->n == 3 || c->n == 4 || c->n == 5)) return "class: 0, 3, 4 or 5";
		d.prio = int(c->n);
	}
	if (const jsonm::Value *t = v.get("ttl")) {
		if (!is_int(t) || t->n < 60 || t->n > 365 * 86400.0) return "ttl: seconds, 60 to a year";
		d.ttl = int64_t(t->n);
	}
	if (const jsonm::Value *r = v.get("repeat"); r && r->kind != jsonm::Value::NUL) {
		if (r->kind != jsonm::Value::OBJ) return "repeat: {\"every_h\": N} or {\"on_change\": true}";
		if (const jsonm::Value *e = r->get("every_h")) {
			if (e->kind != jsonm::Value::NUM || e->n < 0.25 || e->n > 720) return "repeat.every_h: hours, 0.25 to 720";
			d.repeat_h = e->n;
		}
		if (const jsonm::Value *c = r->get("on_change")) d.on_change = c->kind == jsonm::Value::BOOL && c->b;
		if (d.repeat_h <= 0 && !d.on_change) return "repeat: {\"every_h\": N} or {\"on_change\": true}";
	}
	if (const jsonm::Value *s = v.get("supersede")) d.supersede = s->kind == jsonm::Value::BOOL && s->b;
	const jsonm::Value *fs = v.get("fields");
	if (!fs || fs->kind != jsonm::Value::ARR || fs->a.empty()) return "fields: a list of at least one field";
	if (fs->a.size() > size_t(FORM_MAX_FIELDS)) return "fields: at most " + std::to_string(FORM_MAX_FIELDS);
	std::set<std::string> ids;
	for (size_t i = 0; i < fs->a.size(); i++) {
		const jsonm::Value &x = fs->a[i];
		FormField f;
		const std::string where = "field " + std::to_string(i + 1);
		if (x.kind != jsonm::Value::OBJ) return where + ": not an object";
		f.id = x.str("id");
		if (!id_ok(f.id)) return where + ": id: 1-16 characters, lower-case letters, digits and _ (\"" + f.id + "\")";
		const std::string W = where + " (" + f.id + ")";
		if (!ids.insert(f.id).second) return W + ": the id is used twice";
		std::string k = x.str("kind");
		if (k == "pick-one" || k == "choice" || k == "radio") k = "one";
		else if (k == "multiple-choice" || k == "multiple" || k == "checkboxes") k = "many";
		if (k != "text" && k != "one" && k != "many" && k != "number" && k != "position") return W + ": kind: text, one (pick only one), many (pick any), number or position (\"" + k + "\")";
		f.kind = k;
		f.label = x.str("label", f.id);
		if (f.label.size() > 120) return W + ": label: at most 120 bytes";
		f.help = x.str("help");
		if (f.help.size() > 300) return W + ": help: at most 300 bytes";
		if (const jsonm::Value *r = x.get("required")) f.required = r->kind == jsonm::Value::BOOL && r->b;
		if (k == "text") {
			if (const jsonm::Value *m = x.get("max")) {
				if (!is_int(m) || m->n < 1 || m->n > FORM_TEXT_MAX) return W + ": max: 1 to " + std::to_string(FORM_TEXT_MAX) + " bytes";
				f.max = int(m->n);
			}
			if (const jsonm::Value *l = x.get("lines")) {
				if (!is_int(l) || l->n < 1 || l->n > 20) return W + ": lines: 1 to 20";
				f.lines = int(l->n);
			}
		} else if (k == "one" || k == "many") {
			const jsonm::Value *c = x.get("choices");
			const size_t most = k == "one" ? 64 : 32;
			if (!c || c->kind != jsonm::Value::ARR || c->a.size() < (k == "one" ? 2u : 1u) || c->a.size() > most)
				return W + ": choices: a list of " + (k == "one" ? "2" : "1") + " to " + std::to_string(most) + " texts";
			std::set<std::string> seen;
			for (const jsonm::Value &ch : c->a) {
				if (ch.kind != jsonm::Value::STR || ch.s.empty() || ch.s.size() > 64) return W + ": each choice is a text of 1 to 64 bytes";
				if (!seen.insert(ch.s).second) return W + ": the choice \"" + ch.s + "\" is listed twice";
				f.choices.push_back(ch.s);
			}
			if (const jsonm::Value *cl = x.get("colors")) {
				if (cl->kind != jsonm::Value::ARR || cl->a.size() > f.choices.size()) return W + ": colors: a list, one per choice at most";
				for (const jsonm::Value &ch : cl->a) {
					if (ch.kind != jsonm::Value::STR || (!ch.s.empty() && !color_ok(ch.s))) return W + ": colors: \"#rgb\" or \"#rrggbb\" (or \"\" for the default)";
					f.colors.push_back(ch.s);
				}
			}
		} else if (k == "number") {
			if (const jsonm::Value *m = x.get("min")) { if (m->kind != jsonm::Value::NUM) return W + ": min: a number"; f.has_min = true; f.min = m->n; }
			if (const jsonm::Value *m = x.get("max")) { if (m->kind != jsonm::Value::NUM) return W + ": max: a number"; f.has_max = true; f.maxv = m->n; }
			if (f.has_min && f.has_max && f.min > f.maxv) return W + ": min is above max";
			if (const jsonm::Value *dd = x.get("decimals")) {
				if (!is_int(dd) || dd->n < 0 || dd->n > 6) return W + ": decimals: 0 to 6";
				f.decimals = int(dd->n);
			}
			f.unit = x.str("unit");
			if (f.unit.size() > 16) return W + ": unit: at most 16 bytes";
		} else {   // position
			f.about = x.str("about", "place");
			if (f.about != "place" && f.about != "station") return W + ": about: place (somewhere else) or station (where the filler is)";
		}
		d.fields.push_back(f);
	}
	d.text = text;
	Sha256 s;
	s.update(text);
	d.hash = s.hex();
	return "";
}

// ---------------------------------------------------------------- the fill-in

std::string fill_encode(const FillIn &f, const FormDef &d, std::string &out)
{
	out.clear();
	out += char(FILL_FORMAT);
	put_str8(out, d.name);
	put_varint(out, uint64_t(d.version));
	out += d.tag();
	if (f.sender.empty() || !put_str8(out, up(f.sender))) return "no sender";
	const uint32_t t = uint32_t(f.t);
	out += char(t >> 24); out += char(t >> 16); out += char(t >> 8); out += char(t);
	put_pos(out, f.pos);
	for (const auto &kv : f.answers) {
		if (kv.first < 0 || size_t(kv.first) >= d.fields.size()) return "an answer for field " + std::to_string(kv.first + 1) + ", which the form does not have";
	}
	for (size_t i = 0; i < d.fields.size(); i++) {
		const FormField &fd = d.fields[i];
		auto it = f.answers.find(int(i));
		const bool set = it != f.answers.end() && it->second.set;
		const std::string W = fd.label + " (" + fd.id + ")";
		if (!set) {
			if (fd.required) return W + ": an answer is required";
			continue;
		}
		const FillAnswer &a = it->second;
		put_varint(out, i);
		if (fd.kind == "one") {
			if (a.choice < 0 || size_t(a.choice) >= fd.choices.size()) return W + ": not one of the choices";
			put_varint(out, uint64_t(a.choice));
		} else if (fd.kind == "many") {
			if (fd.choices.size() < 64 && (a.mask >> fd.choices.size())) return W + ": not one of the choices";
			if (fd.required && !a.mask) return W + ": pick at least one";
			put_varint(out, a.mask);
		} else if (fd.kind == "text") {
			const int most = fd.max > 0 ? fd.max : FORM_TEXT_MAX;
			if (!utf8_ok(a.text)) return W + ": not UTF-8 text";
			if (a.text.size() > size_t(most)) return W + ": at most " + std::to_string(most) + " bytes (this is " + std::to_string(a.text.size()) + ")";
			if (fd.required && a.text.empty()) return W + ": an answer is required";
			put_varint(out, a.text.size());
			out += a.text;
		} else if (fd.kind == "number") {
			if (!std::isfinite(a.num)) return W + ": not a number";
			if (fd.has_min && a.num < fd.min) return W + ": at least " + numtxt(fd.min);
			if (fd.has_max && a.num > fd.maxv) return W + ": at most " + numtxt(fd.maxv);
			const double s = a.num * std::pow(10.0, fd.decimals);
			if (std::fabs(s) > 4.0e18) return W + ": too large";
			put_varint(out, zz(std::llround(s)));
		} else {
			if (!a.pos.have) { if (fd.required) return W + ": a position is required"; out.resize(out.size() - 1); continue; }
			put_pos(out, a.pos);
		}
	}
	return "";
}

bool fill_decode_head(const std::string &b, FillIn &f, std::string &err)
{
	f = FillIn{};
	size_t i = 0;
	if (b.empty()) { err = "empty"; return false; }
	if ((unsigned char)b[0] != FILL_FORMAT) { err = "a fill-in of format " + std::to_string((unsigned char)b[0]) + " (this Signum reads " + std::to_string(FILL_FORMAT) + ")"; return false; }
	i = 1;
	uint64_t ver;
	if (!get_str8(b, i, f.form) || !name_ok(f.form)) { err = "a bad form name"; return false; }
	if (!get_varint(b, i, ver) || ver < 1 || ver > 65535) { err = "a bad form version"; return false; }
	f.version = int(ver);
	if (i + 4 > b.size()) { err = "cut short"; return false; }
	f.tag = b.substr(i, 4);
	i += 4;
	if (!get_str8(b, i, f.sender) || f.sender.empty()) { err = "no sender"; return false; }
	if (i + 4 > b.size()) { err = "cut short"; return false; }
	f.t = int64_t((uint32_t((unsigned char)b[i]) << 24) | (uint32_t((unsigned char)b[i + 1]) << 16) | (uint32_t((unsigned char)b[i + 2]) << 8) | uint32_t((unsigned char)b[i + 3]));
	i += 4;
	if (!get_pos(b, i, f.pos, err)) return false;
	f.rest = b.substr(i);
	return true;
}

bool fill_decode(const std::string &b, const FormDef &d, FillIn &f, std::string &err)
{
	if (!fill_decode_head(b, f, err)) return false;
	if (f.form != d.name || f.version != d.version) { err = "for " + f.form + " v" + std::to_string(f.version) + ", not " + d.name + " v" + std::to_string(d.version); return false; }
	if (f.tag != d.tag()) { err = "for another definition of " + d.name + " v" + std::to_string(d.version) + " (the tag differs)"; return false; }
	const std::string &r = f.rest;
	size_t i = 0;
	int last = -1;
	while (i < r.size()) {
		uint64_t k;
		if (!get_varint(r, i, k) || k >= d.fields.size()) { err = "an answer for a field the form does not have"; return false; }
		if (int(k) <= last) { err = "answers out of order"; return false; }
		last = int(k);
		const FormField &fd = d.fields[k];
		FillAnswer a;
		a.set = true;
		uint64_t v;
		if (fd.kind == "one") {
			if (!get_varint(r, i, v) || v >= fd.choices.size()) { err = fd.id + ": not one of the choices"; return false; }
			a.choice = int(v);
		} else if (fd.kind == "many") {
			if (!get_varint(r, i, v)) { err = fd.id + ": cut short"; return false; }
			if (fd.choices.size() < 64 && (v >> fd.choices.size())) { err = fd.id + ": not one of the choices"; return false; }
			a.mask = v;
		} else if (fd.kind == "text") {
			if (!get_varint(r, i, v) || v > size_t(FORM_TEXT_MAX) || i + v > r.size()) { err = fd.id + ": cut short"; return false; }
			a.text = r.substr(i, size_t(v));
			i += size_t(v);
			if (!utf8_ok(a.text)) { err = fd.id + ": not UTF-8 text"; return false; }
		} else if (fd.kind == "number") {
			if (!get_varint(r, i, v)) { err = fd.id + ": cut short"; return false; }
			a.num = double(unzz(v)) / std::pow(10.0, fd.decimals);
		} else {
			if (!get_pos(r, i, a.pos, err)) { err = fd.id + ": " + err; return false; }
		}
		f.answers[int(k)] = a;
	}
	return true;
}

std::string fill_from_json(const jsonm::Value &v, const FormDef &d, FillIn &f)
{
	if (v.kind != jsonm::Value::OBJ) return "answers: an object, by field id";
	for (const auto &kv : v.o) {
		const int i = d.field_index(kv.first);
		if (i < 0) return "the form has no field \"" + kv.first + "\"";
		const FormField &fd = d.fields[i];
		const jsonm::Value &x = kv.second;
		const std::string W = fd.label + " (" + fd.id + ")";
		FillAnswer a;
		if (x.kind == jsonm::Value::NUL || (x.kind == jsonm::Value::STR && x.s.empty() && fd.kind != "text")) continue;   // unanswered
		a.set = true;
		auto choice = [&](const jsonm::Value &c, int &out) {
			if (c.kind == jsonm::Value::NUM && c.n == std::floor(c.n) && c.n >= 0 && c.n < fd.choices.size()) { out = int(c.n); return true; }
			if (c.kind == jsonm::Value::STR) for (size_t k = 0; k < fd.choices.size(); k++) if (fd.choices[k] == c.s) { out = int(k); return true; }
			return false;
		};
		if (fd.kind == "one") {
			if (!choice(x, a.choice)) return W + ": not one of the choices (" + (x.kind == jsonm::Value::STR ? x.s : json_value_text(x)) + ")";
		} else if (fd.kind == "many") {
			if (x.kind != jsonm::Value::ARR) return W + ": a list of choices";
			for (const jsonm::Value &c : x.a) {
				int k;
				if (!choice(c, k)) return W + ": not one of the choices (" + (c.kind == jsonm::Value::STR ? c.s : json_value_text(c)) + ")";
				a.mask |= uint64_t(1) << k;
			}
		} else if (fd.kind == "text") {
			if (x.kind != jsonm::Value::STR) return W + ": text";
			a.text = x.s;
			if (a.text.empty()) continue;
		} else if (fd.kind == "number") {
			if (x.kind == jsonm::Value::NUM) a.num = x.n;
			else if (x.kind == jsonm::Value::STR) {
				char *e = nullptr;
				a.num = std::strtod(x.s.c_str(), &e);
				if (e == x.s.c_str() || *e) return W + ": not a number (" + x.s + ")";
			} else return W + ": a number";
		} else {
			std::string e;
			if (!pos_from(x, a.pos, e)) return W + ": " + e;
		}
		f.answers[i] = a;
	}
	return "";
}

std::string answer_json(const FormField &fd, const FillAnswer &a)
{
	if (!a.set) return "null";
	if (fd.kind == "one") return a.choice >= 0 && size_t(a.choice) < fd.choices.size() ? q(fd.choices[a.choice]) : "null";
	if (fd.kind == "many") {
		std::vector<std::string> v;
		for (size_t k = 0; k < fd.choices.size() && k < 64; k++) if (a.mask >> k & 1) v.push_back(fd.choices[k]);
		return list_strs(v);
	}
	if (fd.kind == "text") return q(a.text);
	if (fd.kind == "number") return numtxt(a.num, fd.decimals);
	return pos_json(a.pos);
}

// ---------------------------------------------------------------- the library and the fill-ins

Forms::Forms(std::string root_, std::string mycall) : root(std::move(root_)), me(up(mycall))
{
	dir = root + "/.hf-sync/forms";
	wl_.reset(new WlUpdater(dir + "/winlink"));
	load();
}

double Forms::now() const { return clock ? clock() : double(::time(nullptr)); }

void Forms::attach(Bundles &b)
{
	bundles = &b;
	// a readable copy of what arrived goes in inbox/forms/<SRC>/ too (layout.hpp; the library and fills.json stay the
	// record): a definition as its JSON, a report as JSON with its answers decoded (null while its form is missing)
	auto copy_in = [](const std::string &ib, std::string name, const std::string &data) {
		for (char &c : name) if (!std::isalnum((unsigned char)c) && c != '-' && c != '_' && c != '.') c = '_';
		if (name.empty() || name[0] == '.') name = "form" + name;
		Folder(ib).write_atomic(name, data, std::nullopt);
	};
	auto stamp_utc = [](double t) { const time_t tt = time_t(t); struct tm g; gmtime_r(&tt, &g); char s[40]; std::strftime(s, sizeof s, "%Y%m%d-%H%M%S", &g); return std::string(s); };
	b.handlers["form"] = [this, copy_in](const Bundle &x, const std::string &ib) {
		const std::string e = on_form(x.h.src, x.payload);
		if (e.empty()) copy_in(ib, x.h.name.empty() ? "form-" + x.h.id.substr(0, 8) + ".json" : x.h.name.substr(x.h.name.rfind('/') + 1), x.payload);
		return e;
	};
	b.handlers["fill"] = [this, copy_in, stamp_utc](const Bundle &x, const std::string &ib) {
		const std::string e = on_fill(x.h.id, x.h.src, x.payload, x.trust);
		if (e.empty())
			for (auto it = fills_.rbegin(); it != fills_.rend(); ++it)
				if (it->id == x.h.id) { copy_in(ib, it->form + "-" + stamp_utc(double(it->t)) + "-" + x.h.id.substr(0, 8) + ".json", fill_json(*it) + "\n"); break; }
		return e;
	};
	b.handlers["formreq"] = [this](const Bundle &x, const std::string &) { return on_request(x.h.src, x.payload); };
}

void Forms::load_lib()
{
	lib_.clear();
	alts_.clear();
	const std::string L = dir + "/lib";
	DIR *d = ::opendir(L.c_str());
	if (!d) return;
	for (dirent *e; (e = ::readdir(d));) {
		if (e->d_name[0] == '.') continue;
		const std::string nd = L + "/" + e->d_name;
		DIR *d2 = ::opendir(nd.c_str());
		if (!d2) continue;
		for (dirent *f; (f = ::readdir(d2));) {
			const std::string n = f->d_name;
			if (n.size() < 7 || n[0] != 'v' || n.compare(n.size() - 5, 5, ".json") != 0) continue;
			std::string text;
			FormDef def;
			if (!LimitsStore::slurp(nd + "/" + n, text) || !form_parse(text, def).empty()) continue;
			if (def.name != e->d_name) continue;
			const std::string vn = "v" + std::to_string(def.version);
			if (n == vn + ".json") lib_[def.name][def.version] = def;
			else if (n == vn + "~" + def.hash.substr(0, 16) + ".json") alts_[def.name][def.version].push_back(def);   // (another with this name and version)
		}
		::closedir(d2);
	}
	::closedir(d);
}

void Forms::load()
{
	load_lib();
	fills_.clear();
	from_.clear();
	sent_to_.clear();
	std::string s;
	jsonm::Value v;
	if (LimitsStore::slurp(dir + "/fills.json", s) && jsonm::parse(s, v) && v.kind == jsonm::Value::OBJ) {
		if (const jsonm::Value *a = v.get("fills"))
			for (const jsonm::Value &x : a->a) {
				Fill f;
				f.id = x.str("id"); f.dir = x.str("dir"); f.src = x.str("src"); f.dst = x.str("dst");
				f.t = int64_t(x.num("t")); f.got = int64_t(x.num("got"));
				f.form = x.str("form"); f.version = int(x.num("v")); f.sig = x.str("sig");
				if (!unhex(x.str("hex"), f.bytes)) continue;
				fills_.push_back(f);
			}
		if (const jsonm::Value *a = v.get("sent_to"))
			for (const auto &kv : a->o) for (const jsonm::Value &x : kv.second.a) if (x.kind == jsonm::Value::STR) sent_to_[kv.first].push_back(x.s);
		if (const jsonm::Value *a = v.get("asked")) for (const jsonm::Value &x : a->a) if (x.kind == jsonm::Value::STR) asked_.insert(x.s);
		if (const jsonm::Value *a = v.get("from")) for (const auto &kv : a->o) if (kv.second.kind == jsonm::Value::STR) from_[kv.first] = kv.second.s;
		local_n_ = int(v.num("local_n"));
	}
}

void Forms::save_state() const
{
	std::string o = "{\"v\":1,\"local_n\":" + std::to_string(local_n_) + ",\"fills\":[";
	for (size_t i = 0; i < fills_.size(); i++) {
		const Fill &f = fills_[i];
		o += std::string(i ? ",\n" : "\n") + "{\"id\":" + q(f.id) + ",\"dir\":" + q(f.dir) + ",\"src\":" + q(f.src) + ",\"dst\":" + q(f.dst) + ",\"t\":" + i64(f.t) +
		     ",\"got\":" + i64(f.got) + ",\"form\":" + q(f.form) + ",\"v\":" + std::to_string(f.version) + (f.sig.empty() ? std::string() : ",\"sig\":" + q(f.sig)) +
		     ",\"hex\":\"" + hexs(f.bytes) + "\"}";
	}
	o += "],\"sent_to\":{";
	bool first = true;
	for (const auto &kv : sent_to_) { o += (first ? "" : ",") + q(kv.first) + ":" + list_strs(kv.second); first = false; }
	o += "},\"asked\":" + list_strs(std::vector<std::string>(asked_.begin(), asked_.end())) + ",\"from\":{";
	first = true;
	for (const auto &kv : from_) { o += (first ? "" : ",") + q(kv.first) + ":" + q(kv.second); first = false; }
	o += "}}\n";
	LimitsStore::write_file(dir + "/fills.json", o);
}

const FormDef *Forms::get_tag(const std::string &name, int version, const std::string &tag) const
{
	const FormDef *d = get(name, version);
	if (d && d->tag() == tag) return d;
	auto it = alts_.find(name);
	if (it == alts_.end()) return nullptr;
	auto jt = it->second.find(version);
	if (jt == it->second.end()) return nullptr;
	for (const FormDef &a : jt->second) if (a.tag() == tag) return &a;
	return nullptr;
}

const FormDef *Forms::get(const std::string &name, int version) const
{
	auto it = lib_.find(name);
	if (it == lib_.end() || it->second.empty()) return nullptr;
	if (version <= 0) return &it->second.rbegin()->second;
	auto jt = it->second.find(version);
	return jt == it->second.end() ? nullptr : &jt->second;
}

std::string Forms::save(const std::string &text0, const std::string &from, std::string &name_out, int &version_out)
{
	FormDef d;
	std::string text = text0;
	std::string err = form_parse(text, d);
	if (!err.empty()) return err;
	name_out = d.name;
	version_out = d.version;
	// the issue time (docs/md/forms.md "Versions and the issue time"): a form made here gets one when it has none, and
	// none may be more than 10 minutes ahead of this station's clock (the rule for node records)
	const int64_t t = int64_t(now());
	if (d.issued > t + FORM_AHEAD_S)
		return "form " + d.name + " v" + std::to_string(d.version) + " says it was issued " + std::to_string((long long)(d.issued - t)) +
		       " s from now (more than 10 minutes ahead of this station's clock): refused";
	if (from.empty() && !d.issued) {
		const size_t b = text.find('{');
		if (b == std::string::npos) return "not JSON (a form definition is one JSON object)";
		// the same form saved again without its time (an editor, an import of the file before): the same definition
		if (const FormDef *old = get(d.name, d.version); old && old->issued) {
			const std::string key = "\"issued\":" + i64(old->issued) + ",";
			const size_t k = old->text.find(key);
			if (k != std::string::npos && old->text.substr(0, k) + old->text.substr(k + key.size()) == text) return "";
		}
		const std::string withit = text.substr(0, b + 1) + "\"issued\":" + i64(t) + "," + text.substr(b + 1);
		err = form_parse(withit, d);
		if (!err.empty()) return err;
	}
	bool conflict = false;
	return save_def(d, from, conflict);
}

// d checked; from as save(). "" = in the library (perhaps flagged, beside another with the same name and version).
std::string Forms::save_def(const FormDef &d, const std::string &from, bool &conflict)
{
	conflict = false;
	const std::string base = dir + "/lib/" + d.name + "/v" + std::to_string(d.version);
	FormDef *cur = nullptr;
	if (auto it = lib_.find(d.name); it != lib_.end()) if (auto jt = it->second.find(d.version); jt != it->second.end()) cur = &jt->second;
	if (cur && cur->hash == d.hash) return "";   // the same definition again
	if (cur) {
		std::vector<FormDef> &alts = alts_[d.name][d.version];
		for (const FormDef &a : alts) if (a.hash == d.hash) return "";   // (kept already, flagged)
		// a change made here needs a new version: old reports name the version they were filled in on
		if (from.empty())
			return "form " + d.name + " v" + std::to_string(d.version) + " is already in the library with other content: give the changed form a new version (v" +
			       std::to_string(get(d.name)->version + 1) + ")";
		// from elsewhere: both kept and flagged; the later issue time is the one new reports use
		conflict = true;
		const bool newer = d.issued > cur->issued;
		if (newer) {
			if (!LimitsStore::write_file(base + "~" + cur->hash.substr(0, 16) + ".json", cur->text) || !LimitsStore::write_file(base + ".json", d.text))
				return "cannot write the library (" + dir + "/lib)";
			alts.push_back(*cur);
			*cur = d;
		} else {
			if (!LimitsStore::write_file(base + "~" + d.hash.substr(0, 16) + ".json", d.text)) return "cannot write the library (" + dir + "/lib)";
			alts.push_back(d);
		}
		event("definition_conflict", from, d.name, d.version,
		      "form " + d.name + " v" + std::to_string(d.version) + " from " + from + " has other content than the one here: both kept, " +
		      (newer ? "and the one that arrived (issued later) is now used for new reports" : "and the one here (issued at the same time or later) is still used for new reports") +
		      ". Whoever changed it should give it a new version.");
		return "";
	}
	if (!LimitsStore::write_file(base + ".json", d.text)) return "cannot write the library (" + dir + "/lib)";
	const FormDef *newest = get(d.name);
	lib_[d.name][d.version] = d;
	if (!newest || newest->version < d.version) from_[d.name] = from;
	return "";
}

std::string Forms::remove(const std::string &name, int version)
{
	auto it = lib_.find(name);
	if (it == lib_.end()) return "no form " + name;
	std::vector<int> vs;
	for (auto &kv : it->second) if (version <= 0 || kv.first == version) vs.push_back(kv.first);
	if (vs.empty()) return "no form " + name + " v" + std::to_string(version);
	for (int v : vs) {
		::unlink((dir + "/lib/" + name + "/v" + std::to_string(v) + ".json").c_str());
		for (const FormDef &a : alts_[name][v]) ::unlink((dir + "/lib/" + name + "/v" + std::to_string(v) + "~" + a.hash.substr(0, 16) + ".json").c_str());
		alts_[name].erase(v);
		it->second.erase(v);
	}
	if (it->second.empty()) { lib_.erase(it); alts_.erase(name); from_.erase(name); ::rmdir((dir + "/lib/" + name).c_str()); save_state(); }
	return "";
}

bool Forms::for_me(const std::string &dst) const
{
	if (dst == me) return true;
	if (dst.size() > 1 && dst[0] == '@' && bundles) {
		const std::string l = up(dst.substr(1));
		if (bundles->labels.count(l)) return true;
		// a group we are in: we answer ourselves, and the other members get a copy too (handled by the bundle layer)
	}
	return false;
}

void Forms::event(const std::string &what, const std::string &src, const std::string &name, int version, const std::string &detail, const std::string &more)
{
	if (emit)
		emit("form", "{\"event\":" + q(what) + ",\"src\":" + q(src) + ",\"form\":" + q(name) + ",\"version\":" + std::to_string(version) + ",\"detail\":" + q(detail) + more + "}");
}

std::string Forms::on_form(const std::string &src, const std::string &payload)
{
	std::string name;
	int ver = 0;
	const FormDef *cur0 = nullptr;
	{
		FormDef d;
		if (form_parse(payload, d).empty()) cur0 = get(d.name);
	}
	const int had = cur0 ? cur0->version : 0;
	const std::string err = save(payload, src, name, ver);
	if (!err.empty()) {
		event("definition_refused", src, name, ver, err);
		return "form definition refused: " + err;
	}
	std::string detail = "form " + name + " v" + std::to_string(ver) + " from " + src + " is in the library";
	if (had > ver) detail += " (older than v" + std::to_string(had) + ": kept for reading old reports)";
	else if (had && had < ver) detail += " (replaces v" + std::to_string(had) + " for new reports; v" + std::to_string(had) + " kept)";
	int now_readable = 0;
	for (const Fill &f : fills_) if (f.form == name && f.version == ver) now_readable++;
	if (now_readable) detail += "; " + std::to_string(now_readable) + " waiting report(s) now readable";
	event("definition", src, name, ver, detail);
	save_state();
	return "";
}

std::string Forms::on_fill(const std::string &id, const std::string &src, const std::string &payload, const std::string &sig)
{
	FillIn h;
	std::string err;
	if (!fill_decode_head(payload, h, err)) { event("fill_refused", src, "", 0, "a form report from " + src + " could not be read: " + err); return "form report unreadable: " + err; }
	for (const Fill &f : fills_) if (f.id == id) return "";   // (taken in already)
	Fill f;
	f.id = id; f.dir = "in"; f.src = up(src); f.dst = me; f.t = h.t; f.got = int64_t(now());
	f.form = h.form; f.version = h.version; f.bytes = payload; f.sig = sig;
	fills_.push_back(f);
	if (fills_.size() > 20000) fills_.erase(fills_.begin(), fills_.begin() + (fills_.size() - 20000));
	const FormDef *d = get_tag(h.form, h.version, h.tag);
	if (!d) d = get(h.form, h.version);
	if (d && d->tag() == h.tag) event("fill", src, h.form, h.version, "a " + h.form + " report from " + h.sender, ",\"fill\":" + fill_json(f));
	else {
		// kept, listed as waiting for the form, and the form asked for from the station that sent it: never dropped
		const std::string why = d ? "this station's " + h.form + " v" + std::to_string(h.version) + " is another definition" : "needs form " + h.form + " v" + std::to_string(h.version);
		const std::string k = up(src) + "|" + h.form + "|" + std::to_string(h.version) + "|" + hexs(h.tag);
		if (!asked_.count(k)) {
			asked_.insert(k);
			out_.push_back(Pending{up(src), "formreq", h.form + "-v" + std::to_string(h.version) + ".req",
			                       "{\"name\":" + q(h.form) + ",\"version\":" + std::to_string(h.version) + ",\"tag\":\"" + hexs(h.tag) + "\"}", 3, ""});
		}
		event("needs_form", src, h.form, h.version, "a report from " + h.sender + " " + why + ": kept, and the form asked for from " + up(src), ",\"fill\":" + fill_json(f));
	}
	save_state();
	return "";
}

std::string Forms::on_request(const std::string &src, const std::string &payload)
{
	jsonm::Value v;
	if (!jsonm::parse(payload, v) || v.kind != jsonm::Value::OBJ) return "a form request that is not JSON";
	const std::string name = v.str("name");
	const int ver = int(v.num("version"));
	std::string tag;
	const FormDef *d = !v.str("tag").empty() && unhex(v.str("tag"), tag) && tag.size() == 4 ? get_tag(name, ver, tag) : nullptr;
	if (!d) d = get(name, ver);
	if (!d) {
		event("request", src, name, ver, up(src) + " asked for form " + name + " v" + std::to_string(ver) + ", which is not in this station's library");
		return "";
	}
	out_.push_back(Pending{up(src), "form", d->name + "-v" + std::to_string(d->version) + ".json", d->text, d->prio == 0 ? 0 : 3, "form/" + d->name + "/" + std::to_string(d->version)});
	event("request", src, name, ver, up(src) + " asked for form " + name + " v" + std::to_string(ver) + ": sent");
	return "";
}

void Forms::flush()
{
	if (!bundles) return;
	std::vector<Pending> todo;
	todo.swap(out_);
	for (const Pending &p : todo) {
		std::string id;
		const std::string err = bundles->submit(p.dst, p.type, p.name, p.payload, p.prio, p.key, id);
		if (!err.empty() && emit) emit("info", "{\"text\":" + q("forms: could not send " + p.type + " " + p.name + " to " + p.dst + ": " + err) + "}");
	}
}

bool Forms::decode(const Fill &f, FillIn &out, const FormDef **def, std::string &why) const
{
	const FormDef *d = get(f.form, f.version);
	{   // the definition the report names by its tag (another one with this name and version, when two were made)
		FillIn h;
		std::string e;
		if (fill_decode_head(f.bytes, h, e)) if (const FormDef *t = get_tag(f.form, f.version, h.tag)) d = t;
	}
	if (def) *def = d;
	if (!d) {
		why = "needs form " + f.form + " v" + std::to_string(f.version);
		fill_decode_head(f.bytes, out, why);
		why = "needs form " + f.form + " v" + std::to_string(f.version);
		return false;
	}
	if (!fill_decode(f.bytes, *d, out, why)) return false;
	return true;
}

std::string Forms::bundle_status(const std::string &id, std::string &detail) const
{
	if (!bundles) return "";
	auto it = bundles->records().find(id);
	if (it == bundles->records().end()) { detail = ""; return "sent"; }
	detail = it->second.detail;
	return it->second.status;
}

std::string Forms::fill_json(const Fill &f) const
{
	FillIn x;
	const FormDef *d = nullptr;
	std::string why;
	const bool ok = decode(f, x, &d, why);
	std::string st, detail;
	if (f.dir == "out") st = bundle_status(f.id, detail);
	else { st = ok ? "ok" : (d ? "bad" : "needs form"); detail = ok ? "" : why; }
	std::string ans = "null";
	if (ok) {
		ans = "{";
		bool first = true;
		for (const auto &kv : x.answers) { ans += (first ? "" : ",") + q(d->fields[kv.first].id) + ":" + answer_json(d->fields[kv.first], kv.second); first = false; }
		ans += "}";
	}
	return "{\"id\":" + q(f.id) + ",\"dir\":" + q(f.dir) + ",\"src\":" + q(f.src) + ",\"dst\":" + q(f.dst) + ",\"t\":" + i64(f.t) + ",\"got\":" + i64(f.got) +
	       ",\"form\":" + q(f.form) + ",\"version\":" + std::to_string(f.version) + ",\"bytes\":" + std::to_string(f.bytes.size()) + ",\"status\":" + q(st) +
	       ",\"detail\":" + q(detail) + ",\"sig\":" + q(f.dir == "in" ? f.sig : std::string()) + ",\"verified\":" + (f.dir == "in" && f.sig == "verified" ? "true" : "false") +
	       ",\"pos\":" + pos_json(x.pos) + ",\"answers\":" + ans + "}";
}

std::string Forms::list_json() const
{
	const double t = now();
	std::string o = "{\"me\":" + q(me) + ",\"forms\":[";
	bool first = true;
	for (const auto &kv : lib_) {
		if (kv.second.empty()) continue;
		const FormDef &d = kv.second.rbegin()->second;
		std::string vs = "[";
		for (auto it = kv.second.begin(); it != kv.second.end(); ++it) vs += (it == kv.second.begin() ? "" : ",") + std::to_string(it->first);
		vs += "]";
		int64_t mine = 0;
		int in = 0, waiting = 0;
		for (const Fill &f : fills_) {
			if (f.form != d.name) continue;
			if (f.src == me) mine = std::max(mine, f.t);
			if (f.dir == "in") { in++; if (!get(f.form, f.version)) waiting++; }
		}
		const bool due = d.repeat_h > 0 && t - double(mine) >= d.repeat_h * 3600;
		const std::string s = d.summary_json();
		// where it comes from (the library's groups): Winlink's standard forms, made here, or received from a station
		auto fr = from_.find(d.name);
		const std::string src = d.origin == WL_ORIGIN ? "winlink" : fr != from_.end() && !fr->second.empty() && fr->second != "winlink" && fr->second != me ? "received" : "custom";
		int conflicts = 0;
		if (auto at = alts_.find(d.name); at != alts_.end()) for (auto &kv2 : at->second) conflicts += int(kv2.second.size());
		o += std::string(first ? "" : ",") + s.substr(0, s.size() - 1) + ",\"versions\":" + vs + ",\"last_mine\":" + i64(mine) + ",\"due\":" + (due ? "true" : "false") +
		     ",\"reports\":" + std::to_string(in) + ",\"sent_to\":" + list_strs(sent_to_.count(d.name) ? sent_to_.at(d.name) : std::vector<std::string>{}) +
		     ",\"source\":" + q(src) + ",\"from\":" + q(fr != from_.end() ? fr->second : std::string()) + ",\"folder\":" + q(d.wl_folder) +
		     ",\"approx\":" + (d.wl_approx ? "true" : "false") + ",\"conflicts\":" + std::to_string(conflicts) + "}";
		first = false;
	}
	// forms we have reports for but no definition: listed so the user sees what is missing
	std::set<std::string> missing;
	for (const Fill &f : fills_) if (!get(f.form, f.version)) missing.insert(f.form + " v" + std::to_string(f.version));
	o += "],\"missing\":" + list_strs(std::vector<std::string>(missing.begin(), missing.end())) + ",\"fills\":[";
	int n = 0;
	for (auto it = fills_.rbegin(); it != fills_.rend() && n < 500; ++it, n++) o += (n ? "," : "") + fill_json(*it);
	return o + "]}";
}

std::string Forms::get_json(const std::string &name, int version) const
{
	const FormDef *d = get(name, version);
	if (!d) return "";
	// our last answers for this form (any version: matched by field id), for "defaults from last time"
	std::string last = "null";
	int64_t lt = -1;
	for (const Fill &f : fills_) {
		if (f.form != name || f.src != me || f.t < lt) continue;
		FillIn x;
		const FormDef *fd = nullptr;
		std::string why;
		if (!decode(f, x, &fd, why)) continue;
		lt = f.t;
		last = "{";
		bool first = true;
		for (const auto &kv : x.answers) { last += (first ? "" : ",") + q(fd->fields[kv.first].id) + ":" + answer_json(fd->fields[kv.first], kv.second); first = false; }
		last += "}";
	}
	std::string vs = "[";
	for (auto &kv : lib_.at(name)) vs += (vs.size() > 1 ? "," : "") + std::to_string(kv.first);
	vs += "]";
	Nodes::Pos p = my_pos ? my_pos() : Nodes::Pos{};
	const std::string mp = p.have ? "{\"lat\":" + numtxt(p.lat, 5) + ",\"lon\":" + numtxt(p.lon, 5) + ",\"precision\":" + q(p.prec) + ",\"grid\":" + q(p.grid) + "}" : "null";
	return "{\"summary\":" + d->summary_json() + ",\"def\":" + d->text + ",\"text\":" + q(d->text) + ",\"versions\":" + vs + ",\"last\":" + last + ",\"last_t\":" + i64(lt < 0 ? 0 : lt) +
	       ",\"my_pos\":" + mp + "}";
}

std::string Forms::send_def(const std::string &name, int version, const std::string &dst0, std::string &id_out)
{
	const FormDef *d = get(name, version);
	if (!d) return "no form " + name + (version > 0 ? " v" + std::to_string(version) : "") + " in the library";
	if (!bundles) return "no bundle layer (no call sign set)";
	std::string err;
	const std::string dst = bundle_norm_dest(dst0, err);
	if (dst.empty()) return err;
	err = bundles->submit(dst, "form", d->name + "-v" + std::to_string(d->version) + ".json", d->text, d->prio == 0 ? 0 : 3,
	                      "form/" + d->name + "/" + std::to_string(d->version), id_out);
	if (!err.empty()) return err;
	auto &st = sent_to_[d->name];
	if (std::find(st.begin(), st.end(), dst) == st.end()) st.push_back(dst);
	save_state();
	event("definition_sent", me, d->name, d->version, "form " + d->name + " v" + std::to_string(d->version) + " sent to " + dst);
	return "";
}

std::string Forms::fill(const std::string &name, int version, const jsonm::Value &answers, const std::string &dst0, int prio,
                        std::string &id_out, std::string &bytes_out)
{
	const FormDef *d = get(name, version);
	if (!d) return "no form " + name + (version > 0 ? " v" + std::to_string(version) : "") + " in the library";
	FillIn f;
	std::string err = fill_from_json(answers, *d, f);
	if (!err.empty()) return err;
	f.sender = me;
	f.t = int64_t(now());
	const Nodes::Pos p = my_pos ? my_pos() : Nodes::Pos{};
	// where this station is, at the precision it shares (none: no position), unless the form asks for its own
	if (p.have && p.prec != "none") {
		f.pos.have = true;
		f.pos.prec = p.prec;
		if (p.prec.compare(0, 4, "grid") == 0 && !p.grid.empty()) f.pos.grid = grid_norm(p.grid.substr(0, p.prec == "grid4" ? 4 : 6));
		if (f.pos.grid.empty()) {
			f.pos.lat = p.lat;
			f.pos.lon = p.lon;
			const int dec = p.prec.size() == 3 && p.prec[0] == 'l' ? p.prec[2] - '0' : 5;
			const double m = std::pow(10.0, dec);
			f.pos.lat = std::round(f.pos.lat * m) / m;
			f.pos.lon = std::round(f.pos.lon * m) / m;
		}
	}
	for (size_t i = 0; i < d->fields.size(); i++)   // a "where the filler is" field left empty: this station's position
		if (d->fields[i].kind == "position" && d->fields[i].about == "station" && !f.answers.count(int(i)) && f.pos.have) { FillAnswer a; a.set = true; a.pos = f.pos; f.answers[int(i)] = a; }
	for (size_t i = 0; i < d->fields.size(); i++)
		if (d->fields[i].kind == "position" && f.answers.count(int(i))) { f.pos = FillPos{}; break; }   // the form's own position: the station's is not sent twice
	err = fill_encode(f, *d, bytes_out);
	if (!err.empty()) return err;
	// an internet address: the report leaves the Signum network, so it goes as mail the rest of the world can read
	// (an adapted Winlink form: Winlink's message text and its RMS_Express_Form XML), through the mail gateway
	if (!dst0.empty() && mail_is_internet(dst0)) return send_as_mail(*d, f, dst0, prio < 0 ? d->prio : prio, id_out, bytes_out);
	std::string dst = dst0.empty() ? d->dest : dst0;
	if (dst.empty()) return "no destination: the form names none, so give one (a call sign or @label)";
	const std::string dn = bundle_norm_dest(dst, err);
	if (dn.empty()) return err;
	if (prio < 0) prio = d->prio;
	Fill rec;
	rec.dir = "out"; rec.src = me; rec.dst = dn; rec.t = f.t; rec.got = f.t; rec.form = d->name; rec.version = d->version; rec.bytes = bytes_out;
	if (for_me(dn)) {   // this station holds the destination (HQ answering its own form): kept here, nothing sent
		rec.id = "local-" + std::to_string(++local_n_);
		rec.dir = "in";
		id_out = rec.id;
	} else {
		if (!bundles) return "no bundle layer (no call sign set)";
		err = bundles->submit(dn, "fill", d->name + "-v" + std::to_string(d->version) + ".fill", bytes_out, prio, d->supersede ? "fill/" + d->name : "", id_out, d->ttl);
		if (!err.empty()) return err;
		rec.id = id_out;
	}
	fills_.push_back(rec);
	save_state();
	event("fill_sent", me, d->name, d->version, d->name + " report" + (rec.dir == "in" ? " kept here (" + dn + " is this station)" : " sent to " + dn) + ", " + std::to_string(bytes_out.size()) + " bytes",
	      ",\"fill\":" + fill_json(rec));
	return "";
}

std::vector<std::string> Forms::expected(const std::string &name) const
{
	std::set<std::string> s;
	auto it = sent_to_.find(name);
	if (it != sent_to_.end())
		for (const std::string &d : it->second) {
			if (d.size() > 1 && d[0] == '@') {
				if (label_view) for (const std::string &h : label_view(up(d.substr(1))).holders) s.insert(h);
			} else s.insert(d);
		}
	s.erase(me);
	return std::vector<std::string>(s.begin(), s.end());
}

std::string Forms::results_json(const std::string &name, const std::vector<std::string> &want, int64_t since, bool latest_only) const
{
	const FormDef *cur = get(name);
	if (!cur) return "";
	const double t_now = now();
	std::vector<std::string> fields = want;
	if (fields.empty()) for (const FormField &f : cur->fields) if (f.kind == "one" || f.kind == "many" || f.kind == "number") fields.push_back(f.id);
	// each report decoded with its own version's definition, answers matched by field id
	struct Rep { std::string call, id, sig; int64_t t; int version; FillPos pos; std::string pos_src; std::map<std::string, std::pair<const FormField *, FillAnswer>> a; };
	std::vector<Rep> reps;
	std::map<std::string, int> count;
	int unreadable = 0;
	for (const Fill &f : fills_) {
		if (f.dir != "in" || f.form != name || f.t < since) continue;
		FillIn x;
		const FormDef *d = nullptr;
		std::string why;
		if (!decode(f, x, &d, why)) { unreadable++; continue; }
		Rep r;
		r.call = x.sender; r.id = f.id; r.t = x.t; r.version = f.version;
		// verified: the bundle's signature checked, and the report names the station that signed it
		r.sig = f.sig == "verified" && up(x.sender) != f.src ? "other sender" : f.sig;
		for (const auto &kv : x.answers) r.a[d->fields[kv.first].id] = {&d->fields[kv.first], kv.second};
		for (const auto &kv : x.answers)   // the form's own position (a place, or the station) wins
			if (d->fields[kv.first].kind == "position" && kv.second.pos.have) { r.pos = kv.second.pos; r.pos_src = "answer:" + d->fields[kv.first].id; break; }
		if (!r.pos.have && x.pos.have) { r.pos = x.pos; r.pos_src = "report"; }
		if (!r.pos.have && record_of)
			if (const NodeRecord *nr = record_of(r.call); nr && nr->body.has_pos) {
				r.pos.have = true; r.pos.lat = nr->body.lat; r.pos.lon = nr->body.lon; r.pos.prec = nr->body.prec; r.pos_src = "node";
			}
		count[r.call]++;
		reps.push_back(r);
	}
	std::sort(reps.begin(), reps.end(), [](const Rep &a, const Rep &b) { return a.t != b.t ? a.t > b.t : a.id > b.id; });
	if (latest_only) {
		std::set<std::string> seen;
		std::vector<Rep> v;
		for (const Rep &r : reps) if (seen.insert(r.call).second) v.push_back(r);
		reps.swap(v);
	}
	// the fields: per choice counts and colours (choices matched by text across versions), numbers on a scale
	std::string fj = "[";
	std::map<std::string, std::pair<double, double>> range;
	for (size_t k = 0; k < fields.size(); k++) {
		const int fi = cur->field_index(fields[k]);
		if (fi < 0) return "{\"error\":" + q("form " + name + " has no field " + fields[k]) + "}";
		const FormField &fd = cur->fields[fi];
		std::string extra;
		if (fd.kind == "one" || fd.kind == "many") {
			std::vector<int> n(fd.choices.size(), 0);
			std::map<std::string, int> other;
			int none = 0;
			for (const Rep &r : reps) {
				auto it = r.a.find(fd.id);
				if (it == r.a.end() || !it->second.second.set) { none++; continue; }
				const FormField &rf = *it->second.first;
				const FillAnswer &a = it->second.second;
				auto note = [&](const std::string &txt) {
					auto p = std::find(fd.choices.begin(), fd.choices.end(), txt);
					if (p != fd.choices.end()) n[p - fd.choices.begin()]++; else other[txt]++;
				};
				if (rf.kind == "one" && a.choice >= 0 && size_t(a.choice) < rf.choices.size()) note(rf.choices[a.choice]);
				else if (rf.kind == "many") for (size_t c = 0; c < rf.choices.size() && c < 64; c++) if (a.mask >> c & 1) note(rf.choices[c]);
			}
			extra = ",\"choices\":[";
			for (size_t c = 0; c < fd.choices.size(); c++)
				extra += std::string(c ? "," : "") + "{\"text\":" + q(fd.choices[c]) + ",\"color\":" + q(choice_color(fd, int(c))) + ",\"count\":" + std::to_string(n[c]) + "}";
			for (auto &o : other) extra += ",{\"text\":" + q(o.first) + ",\"color\":\"#8fa3b8\",\"count\":" + std::to_string(o.second) + ",\"other\":true}";
			extra += "],\"no_answer\":" + std::to_string(none);
		} else if (fd.kind == "number") {
			double lo = fd.has_min ? fd.min : 1e300, hi = fd.has_max ? fd.maxv : -1e300;
			int none = 0;
			if (!fd.has_min || !fd.has_max)
				for (const Rep &r : reps) {
					auto it = r.a.find(fd.id);
					if (it == r.a.end() || it->second.first->kind != "number") continue;
					if (!fd.has_min) lo = std::min(lo, it->second.second.num);
					if (!fd.has_max) hi = std::max(hi, it->second.second.num);
				}
			for (const Rep &r : reps) if (!r.a.count(fd.id)) none++;
			if (lo > hi) { lo = 0; hi = 0; }
			range[fd.id] = {lo, hi};
			extra = ",\"min\":" + numtxt(lo) + ",\"max\":" + numtxt(hi) + ",\"unit\":" + q(fd.unit) + ",\"no_answer\":" + std::to_string(none);
		}
		fj += std::string(k ? "," : "") + "{\"id\":" + q(fd.id) + ",\"kind\":" + q(fd.kind) + ",\"label\":" + q(fd.label) + extra + "}";
	}
	fj += "]";
	// a colour for a value: a choice's, or a number on a red (low) to green (high) scale
	auto color_of = [&](const FormField &fd, const FormField &rf, const FillAnswer &a) -> std::string {
		if (!a.set) return "";
		if (fd.kind == "one" && rf.kind == "one" && a.choice >= 0 && size_t(a.choice) < rf.choices.size()) {
			auto p = std::find(fd.choices.begin(), fd.choices.end(), rf.choices[a.choice]);
			return p == fd.choices.end() ? "#8fa3b8" : choice_color(fd, int(p - fd.choices.begin()));
		}
		if (fd.kind == "number" && rf.kind == "number") {
			const auto rg = range[fd.id];
			const double u = rg.second > rg.first ? std::max(0.0, std::min(1.0, (a.num - rg.first) / (rg.second - rg.first))) : 0.5;
			char b[16];
			const int r = int(std::lround(229 - u * (229 - 53))), g = int(std::lround(72 + u * (196 - 72))), bl = int(std::lround(77 + u * (106 - 77)));
			std::snprintf(b, sizeof b, "#%02x%02x%02x", r, g, bl);
			return b;
		}
		return "";
	};
	std::string sj = "[";
	std::set<std::string> answered;
	std::vector<std::string> nopos;
	for (size_t i = 0; i < reps.size(); i++) {
		const Rep &r = reps[i];
		answered.insert(r.call);
		if (!r.pos.have) nopos.push_back(r.call);
		std::string aj = "{", cj = "{";
		bool first = true;
		for (const auto &kv : r.a) { aj += (first ? "" : ",") + q(kv.first) + ":" + answer_json(*kv.second.first, kv.second.second); first = false; }
		first = true;
		for (const std::string &fid : fields) {
			const FormField &fd = cur->fields[cur->field_index(fid)];
			auto it = r.a.find(fid);
			const std::string c = it == r.a.end() ? "" : color_of(fd, *it->second.first, it->second.second);
			cj += (first ? "" : ",") + q(fid) + ":" + (c.empty() ? "null" : q(c));
			first = false;
		}
		sj += std::string(i ? "," : "") + "{\"call\":" + q(r.call) + ",\"id\":" + q(r.id) + ",\"t\":" + i64(r.t) + ",\"age_s\":" + i64(int64_t(t_now) - r.t) +
		      ",\"version\":" + std::to_string(r.version) + ",\"reports\":" + std::to_string(count[r.call]) + ",\"pos\":" + pos_json(r.pos) +
		      ",\"pos_source\":" + q(r.pos_src) + ",\"sig\":" + q(r.sig) + ",\"verified\":" + (r.sig == "verified" ? "true" : "false") +
		      ",\"answers\":" + aj + "},\"colors\":" + cj + "}}";
	}
	sj += "]";
	// stations the form went to that have not answered (in this window): shown greyed
	std::string si = "[";
	bool first = true;
	for (const std::string &c : expected(name)) {
		if (answered.count(c)) continue;
		std::string pj = "null";
		if (record_of) if (const NodeRecord *nr = record_of(c); nr && nr->body.has_pos) pj = "{\"lat\":" + numtxt(nr->body.lat, 5) + ",\"lon\":" + numtxt(nr->body.lon, 5) + "}";
		si += std::string(first ? "" : ",") + "{\"call\":" + q(c) + ",\"pos\":" + pj + "}";
		first = false;
	}
	si += "]";
	return "{\"form\":" + q(name) + ",\"version\":" + std::to_string(cur->version) + ",\"title\":" + q(cur->title) + ",\"since\":" + i64(since) +
	       ",\"latest\":" + (latest_only ? "true" : "false") + ",\"fields\":" + fj + ",\"stations\":" + sj + ",\"silent\":" + si +
	       ",\"no_position\":" + list_strs(nopos) + ",\"unreadable\":" + std::to_string(unreadable) + "}";
}

std::string Forms::csv(const std::string &name) const
{
	const FormDef *cur = get(name);
	if (!cur) return "";
	auto cell = [](const std::string &s) {
		if (s.find_first_of(",\"\n\r") == std::string::npos) return s;
		std::string o = "\"";
		for (char c : s) { if (c == '"') o += '"'; o += c; }
		return o + "\"";
	};
	auto plain = [](const FormField &fd, const FillAnswer &a) -> std::string {
		if (!a.set) return "";
		if (fd.kind == "one") return a.choice >= 0 && size_t(a.choice) < fd.choices.size() ? fd.choices[a.choice] : "";
		if (fd.kind == "many") { std::string s; for (size_t k = 0; k < fd.choices.size() && k < 64; k++) if (a.mask >> k & 1) s += (s.empty() ? "" : "; ") + fd.choices[k]; return s; }
		if (fd.kind == "text") return a.text;
		if (fd.kind == "number") return numtxt(a.num, fd.decimals);
		return a.pos.have ? (a.pos.grid.empty() ? numtxt(a.pos.lat, 5) + " " + numtxt(a.pos.lon, 5) : a.pos.grid) : "";
	};
	std::string o = "station,time_utc,version,lat,lon";
	for (const FormField &f : cur->fields) o += "," + cell(f.label);
	o += "\r\n";
	for (const Fill &f : fills_) {
		if (f.dir != "in" || f.form != name) continue;
		FillIn x;
		const FormDef *d = nullptr;
		std::string why;
		const bool ok = decode(f, x, &d, why);
		char ts[32];
		const time_t tt = time_t(f.t);
		struct tm tmv;
		gmtime_r(&tt, &tmv);
		std::strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
		o += cell(f.src) + "," + ts + "," + std::to_string(f.version) + "," + (x.pos.have ? numtxt(x.pos.lat, 5) + "," + numtxt(x.pos.lon, 5) : ",");
		for (const FormField &cf : cur->fields) {
			std::string v;
			if (ok) { const int k = d->field_index(cf.id); if (k >= 0 && x.answers.count(k)) v = plain(d->fields[k], x.answers.at(k)); }
			else if (&cf == &cur->fields[0]) v = "(" + why + ")";
			o += "," + cell(v);
		}
		o += "\r\n";
	}
	return o;
}


// ---------------------------------------------------------------- Winlink Standard Forms (wlforms.hpp)

namespace {
// a report's answers as Winlink values: by field id, as text
std::map<std::string, std::string> answer_texts(const FormDef &d, const FillIn &f)
{
	std::map<std::string, std::string> m;
	for (const auto &kv : f.answers) {
		if (kv.first < 0 || size_t(kv.first) >= d.fields.size() || !kv.second.set) continue;
		const FormField &fd = d.fields[kv.first];
		const FillAnswer &a = kv.second;
		std::string v;
		if (fd.kind == "one") v = a.choice >= 0 && size_t(a.choice) < fd.choices.size() ? fd.choices[a.choice] : "";
		else if (fd.kind == "many") { for (size_t k = 0; k < fd.choices.size() && k < 64; k++) if (a.mask >> k & 1) { v = fd.choices[k]; break; } }   // (the first: what a browser posts)
		else if (fd.kind == "text") v = a.text;
		else if (fd.kind == "number") v = numtxt(a.num, fd.decimals);
		else if (a.pos.have) v = a.pos.grid.empty() ? numtxt(a.pos.lat, 5) + "," + numtxt(a.pos.lon, 5) : a.pos.grid;
		m[fd.id] = v;
	}
	return m;
}
}  // namespace

std::string Forms::send_as_mail(const FormDef &d, const FillIn &f, const std::string &dst, int prio, std::string &id_out, std::string &bytes_out)
{
	if (!send_mail) return "internet mail is not available here";
	MailMsg m;
	m.to.push_back(dst);
	std::string how;
	if (wl_is_winlink(d)) {
		WlContext cx;
		cx.call = f.sender; cx.t = f.t; cx.program = program;
		const Nodes::Pos p = my_pos ? my_pos() : Nodes::Pos{};
		if (f.pos.have) { cx.have_pos = true; cx.lat = f.pos.lat; cx.lon = f.pos.lon; cx.grid = f.pos.grid; }
		else if (p.have && p.prec != "none") { cx.have_pos = true; cx.lat = p.lat; cx.lon = p.lon; cx.grid = p.prec.compare(0, 4, "grid") == 0 ? p.grid : ""; }
		cx.seq = wl_->next_seq(0);   // (the template's SeqInc: counts it up while it is rendered; the number kept after)
		WlMessage w;
		const std::string e = wl_render(d, answer_texts(d, f), cx, w);
		if (!e.empty()) return e;
		if (w.seq != cx.seq) wl_->next_seq(int(w.seq - cx.seq));   // (Pat and Winlink Express keep it so: the next message gets the next number)
		m.subject = w.subject.empty() ? d.title : w.subject;
		m.body = w.body;
		for (auto &x : w.extra) m.att.push_back(MailAttachment{x.first, "text/plain", x.second});
		if (!w.xml.empty()) m.att.push_back(MailAttachment{w.xml_name, "application/xml", w.xml});
		how = "as a Winlink form (" + std::to_string(m.body.size()) + " bytes of text" + (w.xml.empty() ? "" : " and " + w.xml_name) + ")";
	} else {
		// a form of our own: what a person reads, the label and the answer on each line
		m.subject = d.title;
		const std::map<std::string, std::string> a = answer_texts(d, f);
		m.body = d.title + "\n" + std::string(std::min<size_t>(d.title.size(), 60), '=') + "\n\n";
		for (const FormField &fd : d.fields) {
			auto it = a.find(fd.id);
			std::string v = it == a.end() ? "" : it->second;
			if (fd.kind == "many" && it != a.end()) {   // (every choice made, here: a person reads it)
				v.clear();
				const FillAnswer &x = f.answers.at(d.field_index(fd.id));
				for (size_t k = 0; k < fd.choices.size() && k < 64; k++) if (x.mask >> k & 1) v += (v.empty() ? "" : ", ") + fd.choices[k];
			}
			m.body += fd.label + ": " + v + (fd.kind == "number" && !fd.unit.empty() && !v.empty() ? " " + fd.unit : "") + "\n";
		}
		const time_t tt = time_t(f.t);
		struct tm g;
		gmtime_r(&tt, &g);
		char ts[40];
		std::strftime(ts, sizeof ts, "%Y-%m-%d %H:%M UTC", &g);
		m.body += "\nFilled in by " + f.sender + " at " + ts + " (Signum form " + d.name + " v" + std::to_string(d.version) + ")\n";
		how = "as mail (" + std::to_string(m.body.size()) + " bytes of text)";
	}
	std::vector<std::string> ids;
	const std::string e = send_mail(m, prio, ids);
	if (!e.empty()) return e;
	Fill rec;
	rec.dir = "out"; rec.src = me; rec.dst = dst; rec.t = f.t; rec.got = f.t; rec.form = d.name; rec.version = d.version; rec.bytes = bytes_out;
	rec.id = ids.empty() ? "mail-" + std::to_string(++local_n_) : ids[0];
	id_out = rec.id;
	fills_.push_back(rec);
	save_state();
	event("fill_sent", me, d.name, d.version, d.name + " report sent to " + dst + " " + how + " through the mail gateway", ",\"fill\":" + fill_json(rec));
	return "";
}

std::string Forms::winlink_json(const std::string &fill_id, const std::string &name, int version, const jsonm::Value *answers, std::string &err)
{
	err.clear();
	FillIn f;
	const FormDef *d = nullptr;
	std::string id;
	if (!fill_id.empty()) {
		const Fill *rec = nullptr;
		for (const Fill &x : fills_) if (x.id == fill_id) rec = &x;
		if (!rec) { err = "no report " + fill_id; return ""; }
		if (!decode(*rec, f, &d, err)) return "";
		id = fill_id;
	} else {
		d = get(name, version);
		if (!d) { err = "no form " + name + " in the library"; return ""; }
		jsonm::Value none;
		none.kind = jsonm::Value::OBJ;
		err = fill_from_json(answers ? *answers : none, *d, f);
		if (!err.empty()) return "";
		f.sender = me;
		f.t = int64_t(now());
	}
	if (!wl_is_winlink(*d)) { err = "form " + d->name + " is not an adapted Winlink form"; return ""; }
	WlContext cx;
	cx.call = f.sender; cx.t = f.t; cx.program = program;
	const Nodes::Pos p = my_pos ? my_pos() : Nodes::Pos{};
	if (f.pos.have) { cx.have_pos = true; cx.lat = f.pos.lat; cx.lon = f.pos.lon; cx.grid = f.pos.grid; }
	else if (fill_id.empty() && p.have && p.prec != "none") { cx.have_pos = true; cx.lat = p.lat; cx.lon = p.lon; cx.grid = p.prec.compare(0, 4, "grid") == 0 ? p.grid : ""; }
	cx.seq = wl_->next_seq(0);
	WlMessage w;
	err = wl_render(*d, answer_texts(*d, f), cx, w);
	if (!err.empty()) return "";
	std::string ex = "[";
	for (size_t i = 0; i < w.extra.size(); i++) ex += (i ? "," : "") + std::string("{\"name\":") + q(w.extra[i].first) + ",\"text\":" + q(w.extra[i].second) + "}";
	return "{\"form\":" + q(d->name) + ",\"version\":" + std::to_string(d->version) + ",\"fill\":" + q(id) + ",\"to\":" + q(w.to) + ",\"cc\":" + q(w.cc) +
	       ",\"subject\":" + q(w.subject) + ",\"body\":" + q(w.body) + ",\"xml_name\":" + q(w.xml_name) + ",\"xml\":" + q(w.xml) + ",\"extra\":" + ex + "]}";
}

std::string Forms::wl_view_json(const std::string &xml, std::string &err) const
{
	err.clear();
	WlXml x;
	if (!wl_xml_parse(xml, x, err)) { err = "not a Winlink form's XML: " + err; return ""; }
	auto lower = [](std::string s) { for (char &c : s) c = char(std::tolower((unsigned char)c)); return s; };
	auto strip = [](const std::string &n) { const size_t d = n.rfind('.'); return d == std::string::npos ? n : n.substr(0, d); };
	const std::string disp = lower(x.params.count("display_form") ? x.params.at("display_form") : "");
	// the adapted form with this display form (the newest version), if this station has it
	const FormDef *best = nullptr;
	if (!disp.empty())
		for (const auto &kv : lib_)
			for (const auto &vv : kv.second) {
				const FormDef &d = vv.second;
				if (d.origin != WL_ORIGIN || d.wl_display.empty()) continue;
				const std::string dd = lower(d.wl_display);
				if ((dd == disp || strip(dd) == strip(disp)) && (!best || d.version > best->version)) best = &d;
			}
	std::map<std::string, std::string> vars;   // lower-case name -> value
	for (const auto &kv : x.vars) vars[lower(kv.first)] = kv.second;
	std::set<std::string> used;
	std::string fj = "[", aj = "{";
	if (best) {
		jsonm::Value v;
		jsonm::parse(best->text, v);
		bool first = true;
		if (const jsonm::Value *fs = v.get("fields"))
			for (size_t i = 0; i < fs->a.size() && i < best->fields.size(); i++) {
				const FormField &fd = best->fields[i];
				const std::string var = lower(fs->a[i].str("var", fd.id));
				auto it = vars.find(var);
				const std::string val = it == vars.end() ? "" : it->second;
				used.insert(var);
				fj += std::string(i ? "," : "") + "{\"id\":" + q(fd.id) + ",\"label\":" + q(fd.label) + ",\"kind\":" + q(fd.kind) + ",\"var\":" + q(var) + ",\"value\":" + q(val) + "}";
				// the answers to fill the form in with (a choice only when it is one of the form's)
				if (val.empty()) continue;
				std::string a;
				if (fd.kind == "text") a = q(val);
				else if (fd.kind == "one") { if (std::find(fd.choices.begin(), fd.choices.end(), val) != fd.choices.end()) a = q(val); }
				else if (fd.kind == "many") { if (std::find(fd.choices.begin(), fd.choices.end(), val) != fd.choices.end()) a = "[" + q(val) + "]"; }
				if (!a.empty()) { aj += std::string(first ? "" : ",") + q(fd.id) + ":" + a; first = false; }
			}
	}
	fj += "]";
	aj += "}";
	std::string oj = "[";
	bool first = true;
	for (const auto &kv : x.vars) {
		if (used.count(lower(kv.first))) continue;
		oj += std::string(first ? "" : ",") + "{\"var\":" + q(kv.first) + ",\"value\":" + q(kv.second) + "}";
		first = false;
	}
	oj += "]";
	std::string pj = "{";
	first = true;
	for (const auto &kv : x.params) { pj += std::string(first ? "" : ",") + q(kv.first) + ":" + q(kv.second); first = false; }
	pj += "}";
	return "{\"form\":" + q(best ? best->name : "") + ",\"version\":" + std::to_string(best ? best->version : 0) + ",\"title\":" + q(best ? best->title : disp) +
	       ",\"params\":" + pj + ",\"fields\":" + fj + ",\"other\":" + oj + ",\"answers\":" + aj + "}";
}

std::string Forms::wl_install(const WlSetResult &r, int &added, int &same)
{
	added = same = 0;
	std::string errs;
	for (const WlAdapted &a : r.forms) {
		if (a.status != "full" && a.status != "approximate") continue;
		FormDef d;
		std::string e = form_parse(a.text, d);
		if (e.empty()) {
			const FormDef *had = get(d.name, d.version);
			if (had && had->hash == d.hash) { same++; continue; }
			bool c = false;
			e = save_def(d, "winlink", c);
		}
		if (e.empty()) added++;
		else if (errs.size() < 400) errs += (errs.empty() ? "" : "; ") + a.rel + ": " + e;
	}
	save_state();
	return errs;
}

std::string Forms::wl_update(const std::string &url, bool force) { return wl_->start(url, force); }
std::string Forms::wl_status_json() const { return wl_->status_json(); }

bool Forms::wl_collect()
{
	WlSetResult r;
	std::string st;
	if (!wl_->collect(r, st)) return false;
	int added = 0, same = 0;
	std::string errs;
	if (!r.forms.empty()) errs = wl_install(r, added, same);
	if (emit && !st.empty() && st.back() == '}')
		emit("form_update", st.substr(0, st.size() - 1) + ",\"added\":" + std::to_string(added) + ",\"unchanged\":" + std::to_string(same) + ",\"library_errors\":" + q(errs) + "}");
	return true;
}

std::string Forms::wl_readapt()
{
	WlSetResult r;
	const std::string e = wl_->readapt(r);
	if (!e.empty()) return e;
	int added = 0, same = 0;
	const std::string errs = wl_install(r, added, same);
	if (emit)
		emit("form_update", "{\"state\":\"readapted\",\"installed\":" + q(r.version) + ",\"issued\":" + i64(r.issued) + ",\"full\":" + std::to_string(r.full) +
		                    ",\"approximate\":" + std::to_string(r.approx) + ",\"failed\":" + std::to_string(r.failed) + ",\"skipped\":" + std::to_string(r.skipped) +
		                    ",\"added\":" + std::to_string(added) + ",\"unchanged\":" + std::to_string(same) + ",\"library_errors\":" + q(errs) + "}");
	return "";
}

}  // namespace hfsync
