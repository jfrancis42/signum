// compact.hpp: the compact sync encodings, Signum to Signum only (negotiated in HELLO; hf-sync never sees them).
//
// Negotiation: a Signum puts "cx":1 (the highest compact version it reads) in its JSON HELLO. hf-sync ignores the
// key (it reads every HELLO field with a default). Once a side has the other's HELLO with cx >= 1, everything it
// sends after that goes in PACK frames (type 15). The caller's HELLO and MANIFEST go before it knows, so they are
// always today's JSON; the callee answers the caller's HELLO, so its whole side is compact.
//
// PACK payload:  VERSION(1) = 1, then messages:  TYPE(1) LEN(varint) BODY(LEN)
//   TYPE bits 0-6: the frame type the message stands for (HELLO..HAVE; never RESEND/ERROR, never PACK)
//   TYPE bit 7:    BODY is a JSON payload exactly as in a frame of its own ('j' or 'z' + JSON): a message the
//                  compact layout cannot carry goes this way, so nothing is ever lost to the compact form
//   else           BODY is the compact layout below. One PACK takes one frame sequence number.
//
// Primitives: u = unsigned LEB128 varint; s = u length + bytes; H (a hash or other short string) = one byte L:
//   0 null; 1..127: L bytes of text follow; 0x80|n: n bytes follow that stand for the lowercase hex string of 2n
//   characters (a 32-hex hash: 17 bytes, not 34 with quotes); P (a path in a sorted list) = u bytes shared with
//   the previous path of the list + s the rest; M (an mtime) = u (ms << 1) when the time is a whole number of ms,
//   else u 1 + the IEEE double, 8 bytes big-endian.
//
// Bodies (fields the receiver never reads, or knows from the plan, are left out):
//   HELLO     flags(1: 0 fresh, 1 dry_run, 2 delta, 3 ignore = the receiver's own list, 4 tail follows, 5 lay follows)
//             s call, u session, u max_size, [u n, n x s ignore], u n partials x (H file, H payload, u have),
//             [u lay: the folder layout version (layout.hpp); only to a peer whose HELLO offered "lay", so an older
//             Signum never sees bit 5], [s tail: pack_json of every other field (held, held_n, date, ...)]
//             left out: proto (1), app, peer, role, methods, cx (implied); date unless the sender is the caller
//   MANIFEST  flags(1: 0 full, 1 gone follows, 2 base follows), H digest, u n files x (P path, H hash, u size, M mtime),
//             [u n x P gone], [u n base x (P path, H hash or null, u session)]
//   NEEDFULL  H digest
//   PLANCHK   H the digest's first 16 hex characters (a check only: 64 bits are plenty), u ops
//   FILE      u op, flags(1: 0-1 method 0 none 1 zlib 2 lzma 3 named, 2 payload_hash = the file's hash (left out),
//             3 base follows), [s method], u payload, [H payload_hash], u start, [H base]
//             left out: path, hash, size, mtime (the receiver has them from the plan)
//   DATA      u op, u offset, the bytes (the JSON-less DATA layout op(4) offset(4) with varints)
//   FEND, ACK u op            NAK  u op, retry(1), s why          SKIP  u op, s why
//   BYE       u sent, u received                                  HAVE  u n, n x u (first, then differences)
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "frame.hpp"
#include "../util/json_mini.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace hfsync {
namespace cx {

constexpr int VERSION = 1;               // the compact version this build writes and reads (HELLO "cx")
constexpr uint8_t JSON_BODY = 0x80;

using jsonm::Value;

// ---------------------------------------------------------------- primitives
struct W {
	std::string b;
	void byte(uint8_t c) { b.push_back(char(c)); }
	void u(uint64_t v) { do { uint8_t c = uint8_t(v & 0x7F); v >>= 7; if (v) c |= 0x80; b.push_back(char(c)); } while (v); }
	void s(const std::string &x) { u(x.size()); b += x; }
	void raw(const std::string &x) { b += x; }
};

struct R {
	const std::string &b;
	size_t i = 0;
	bool ok = true;
	explicit R(const std::string &x, size_t at = 0) : b(x), i(at) {}
	bool end() const { return i >= b.size(); }
	uint8_t byte() { if (i >= b.size()) { ok = false; return 0; } return uint8_t(b[i++]); }
	uint64_t u()
	{
		uint64_t v = 0;
		for (int sh = 0; sh < 64; sh += 7) {
			if (i >= b.size()) { ok = false; return 0; }
			const uint8_t c = uint8_t(b[i++]);
			v |= uint64_t(c & 0x7F) << sh;
			if (!(c & 0x80)) return v;
		}
		ok = false;
		return 0;
	}
	std::string bytes(size_t n) { if (n > b.size() - std::min(i, b.size())) { ok = false; return ""; } std::string r = b.substr(i, n); i += n; return r; }
	std::string s() { const uint64_t n = u(); if (!ok || n > b.size()) { ok = false; return ""; } return bytes(size_t(n)); }
};

inline bool is_hex(const std::string &x)
{
	if (x.empty() || x.size() % 2 || x.size() > 254) return false;
	for (char c : x) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
	return true;
}
inline int hexv(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

// H: a short string or null
inline bool put_h(W &w, const Value *v)
{
	if (!v || v->kind == Value::NUL) { w.byte(0); return true; }
	if (v->kind != Value::STR) return false;
	const std::string &x = v->s;
	if (is_hex(x)) {
		w.byte(uint8_t(0x80 | (x.size() / 2)));
		for (size_t k = 0; k < x.size(); k += 2) w.byte(uint8_t(hexv(x[k]) << 4 | hexv(x[k + 1])));
		return true;
	}
	if (x.empty() || x.size() > 127) return false;
	w.byte(uint8_t(x.size()));
	w.raw(x);
	return true;
}
inline Value get_h(R &r)
{
	Value v;
	const uint8_t L = r.byte();
	if (!r.ok || L == 0) return v;                 // null
	v.kind = Value::STR;
	if (L & 0x80) {
		static const char *hx = "0123456789abcdef";
		const std::string raw = r.bytes(L & 0x7F);
		for (unsigned char c : raw) { v.s += hx[c >> 4]; v.s += hx[c & 15]; }
	} else v.s = r.bytes(L);
	return v;
}

inline bool uint_of(const Value *v, uint64_t &out)
{
	if (!v || v->kind != Value::NUM || !(v->n >= 0) || v->n > 9.0e15 || std::floor(v->n) != v->n) return false;
	out = uint64_t(v->n);
	return true;
}
inline bool put_u(W &w, const Value *v) { uint64_t x; if (!uint_of(v, x)) return false; w.u(x); return true; }
inline bool put_s(W &w, const Value *v) { if (!v || v->kind != Value::STR) return false; w.s(v->s); return true; }
inline bool bool_of(const Value *v, bool &out) { if (!v) { out = false; return true; } if (v->kind != Value::BOOL) return false; out = v->b; return true; }

inline void put_m(W &w, double t)
{
	if (t >= 0 && t < 4.0e15) {
		const double ms = std::round(t * 1000.0);
		if (double(int64_t(ms)) / 1000.0 == t) { w.u(uint64_t(ms) << 1); return; }
	}
	w.u(1);
	uint64_t bits;
	std::memcpy(&bits, &t, 8);
	for (int k = 56; k >= 0; k -= 8) w.byte(uint8_t(bits >> k));
}
inline double get_m(R &r)
{
	const uint64_t v = r.u();
	if (!(v & 1)) return double(int64_t(v >> 1)) / 1000.0;
	if (v != 1) { r.ok = false; return 0; }
	uint64_t bits = 0;
	for (int k = 0; k < 8; k++) bits = bits << 8 | r.byte();
	double t;
	std::memcpy(&t, &bits, 8);
	return t;
}

inline void put_p(W &w, std::string &prev, const std::string &p)
{
	size_t n = 0;
	while (n < prev.size() && n < p.size() && prev[n] == p[n]) n++;
	w.u(n);
	w.s(p.substr(n));
	prev = p;
}
inline std::string get_p(R &r, std::string &prev)
{
	const uint64_t n = r.u();
	if (!r.ok || n > prev.size()) { r.ok = false; return ""; }
	const std::string p = prev.substr(0, size_t(n)) + r.s();
	prev = p;
	return p;
}

inline Value num(double x) { Value v; v.kind = Value::NUM; v.n = x; return v; }
inline Value str(const std::string &x) { Value v; v.kind = Value::STR; v.s = x; return v; }
inline Value boolean(bool x) { Value v; v.kind = Value::BOOL; v.b = x; return v; }
inline Value arr() { Value v; v.kind = Value::ARR; return v; }
inline Value obj() { Value v; v.kind = Value::OBJ; return v; }

// only these keys (and no others) may be in `v` for the layout to carry it whole
inline bool only(const Value &v, std::initializer_list<const char *> keys)
{
	if (v.kind != Value::OBJ) return false;
	for (const auto &kv : v.o) {
		bool k = false;
		for (const char *x : keys) if (kv.first == x) { k = true; break; }
		if (!k) return false;
	}
	return true;
}

// ---------------------------------------------------------------- layouts
struct Ctx {
	std::vector<std::string> peer_ignore;   // encode: the receiver's ignore list (a HELLO can say "the same as yours")
	std::vector<std::string> my_ignore;     // decode: this side's own list (what "the same as yours" means here)
	bool peer_lay = false;                  // encode: the receiver offered "lay" (it reads HELLO flag bit 5)
};

inline std::vector<std::string> strings(const Value *v)
{
	std::vector<std::string> r;
	if (v && v->kind == Value::ARR) for (const auto &e : v->a) r.push_back(e.s);
	return r;
}

inline bool enc_hello(const Value &v, const Ctx &c, W &w)
{
	if (v.kind != Value::OBJ || int(v.num("proto", -1)) != 1) return false;
	bool fresh, dry, delta;
	if (!bool_of(v.get("fresh"), fresh) || !bool_of(v.get("dry_run"), dry) || !bool_of(v.get("delta"), delta)) return false;
	const Value *ig = v.get("ignore");
	if (ig && ig->kind != Value::ARR) return false;
	if (ig) for (const auto &e : ig->a) if (e.kind != Value::STR) return false;
	const bool same = ig && strings(ig) == c.peer_ignore;
	const bool caller = v.str("role") == "caller";
	Value tail = obj();
	static const char *known[] = {"proto", "app", "call", "peer", "role", "session", "fresh", "date", "ignore", "max_size",
	                              "methods", "partials", "dry_run", "delta", "cx"};
	uint64_t lay = 0;
	const bool lay_bit = c.peer_lay && v.get("lay") && uint_of(v.get("lay"), lay);
	for (const auto &kv : v.o) {
		bool k = lay_bit && kv.first == "lay";
		for (const char *x : known) if (kv.first == x) { k = true; break; }
		if (!k || (kv.first == "date" && caller)) tail.o[kv.first] = kv.second;
	}
	const Value *pp = v.get("partials");
	if (pp && pp->kind != Value::ARR) return false;
	W body;
	if (!put_s(body, v.get("call"))) return false;
	uint64_t x;
	if (!uint_of(v.get("session"), x)) return false;
	body.u(x);
	if (v.get("max_size") && !uint_of(v.get("max_size"), x)) return false;
	body.u(v.get("max_size") ? x : 0);
	if (!same) { body.u(ig ? ig->a.size() : 0); if (ig) for (const auto &e : ig->a) body.s(e.s); }
	body.u(pp ? pp->a.size() : 0);
	if (pp)
		for (const auto &e : pp->a) {
			if (!only(e, {"file", "payload", "have"}) || !put_h(body, e.get("file")) || !put_h(body, e.get("payload")) || !put_u(body, e.get("have"))) return false;
		}
	if (lay_bit) body.u(lay);
	std::string tj;
	if (!tail.o.empty()) {
		// the rest as JSON (held reasons, the caller's date, fields of later versions)
		tj = "{";
		for (const auto &kv : tail.o) {
			std::string val;
			// re-serialise: only the shapes a HELLO carries (strings, numbers, bools, arrays of those or of arrays)
			std::function<bool(const Value &, std::string &)> ser = [&](const Value &a, std::string &o) -> bool {
				switch (a.kind) {
				case Value::NUL: o += "null"; return true;
				case Value::BOOL: o += a.b ? "true" : "false"; return true;
				case Value::NUM: { char b[40]; std::snprintf(b, sizeof b, "%.17g", a.n); o += b; return true; }
				case Value::STR: o += jsonm::quote(a.s); return true;
				case Value::ARR: { o += "["; for (size_t k = 0; k < a.a.size(); k++) { if (k) o += ","; if (!ser(a.a[k], o)) return false; } o += "]"; return true; }
				case Value::OBJ: { o += "{"; bool f = true; for (const auto &e : a.o) { if (!f) o += ","; f = false; o += jsonm::quote(e.first) + ":"; if (!ser(e.second, o)) return false; } o += "}"; return true; }
				}
				return false;
			};
			if (!ser(kv.second, val)) return false;
			tj += (tj.size() > 1 ? "," : "") + jsonm::quote(kv.first) + ":" + val;
		}
		tj += "}";
	}
	w.byte(uint8_t((fresh ? 1 : 0) | (dry ? 2 : 0) | (delta ? 4 : 0) | (same ? 8 : 0) | (tj.empty() ? 0 : 16) | (lay_bit ? 32 : 0)));
	w.raw(body.b);
	if (!tj.empty()) w.s(pack_json(tj));
	return true;
}
inline bool dec_hello(R &r, const Ctx &c, Value &v)
{
	v = obj();
	const uint8_t f = r.byte();
	if (f & ~63) return false;
	v.o["proto"] = num(1);
	v.o["cx"] = num(VERSION);
	v.o["fresh"] = boolean(f & 1);
	v.o["dry_run"] = boolean(f & 2);
	v.o["delta"] = boolean(f & 4);
	v.o["call"] = str(r.s());
	v.o["session"] = num(double(r.u()));
	v.o["max_size"] = num(double(r.u()));
	Value ig = arr();
	if (f & 8) for (const auto &e : c.my_ignore) ig.a.push_back(str(e));
	else { const uint64_t n = r.u(); for (uint64_t k = 0; k < n && r.ok; k++) ig.a.push_back(str(r.s())); }
	v.o["ignore"] = ig;
	Value pp = arr();
	const uint64_t n = r.u();
	for (uint64_t k = 0; k < n && r.ok; k++) {
		Value e = obj();
		e.o["file"] = get_h(r);
		e.o["payload"] = get_h(r);
		e.o["have"] = num(double(r.u()));
		pp.a.push_back(e);
	}
	v.o["partials"] = pp;
	if (f & 32) v.o["lay"] = num(double(r.u()));
	if (f & 16) {
		std::string j;
		Value t;
		if (!unpack_json(r.s(), j) || !jsonm::parse(j, t) || t.kind != Value::OBJ) return false;
		for (auto &kv : t.o) v.o[kv.first] = kv.second;
	}
	return r.ok && r.end();
}

inline bool enc_manifest(const Value &v, W &w)
{
	if (!only(v, {"full", "digest", "files", "gone", "base"})) return false;
	bool full;
	if (!bool_of(v.get("full"), full)) return false;
	const Value *fs = v.get("files"), *gone = v.get("gone"), *base = v.get("base");
	if (!fs || fs->kind != Value::ARR || (gone && gone->kind != Value::ARR) || (base && base->kind != Value::ARR)) return false;
	w.byte(uint8_t((full ? 1 : 0) | (gone ? 2 : 0) | (base ? 4 : 0)));
	if (!put_h(w, v.get("digest"))) return false;
	w.u(fs->a.size());
	std::string prev;
	for (const auto &e : fs->a) {
		if (e.kind != Value::ARR || e.a.size() != 4 || e.a[0].kind != Value::STR || e.a[3].kind != Value::NUM) return false;
		put_p(w, prev, e.a[0].s);
		if (!put_h(w, &e.a[1]) || !put_u(w, &e.a[2])) return false;
		put_m(w, e.a[3].n);
	}
	if (gone) {
		w.u(gone->a.size());
		prev.clear();
		for (const auto &e : gone->a) { if (e.kind != Value::STR) return false; put_p(w, prev, e.s); }
	}
	if (base) {
		w.u(base->a.size());
		prev.clear();
		for (const auto &e : base->a) {
			if (e.kind != Value::ARR || e.a.size() != 3 || e.a[0].kind != Value::STR) return false;
			put_p(w, prev, e.a[0].s);
			if (!put_h(w, &e.a[1]) || !put_u(w, &e.a[2])) return false;
		}
	}
	return true;
}
inline bool dec_manifest(R &r, Value &v)
{
	v = obj();
	const uint8_t f = r.byte();
	if (f & ~7) return false;
	v.o["full"] = boolean(f & 1);
	v.o["digest"] = get_h(r);
	Value fs = arr();
	std::string prev;
	uint64_t n = r.u();
	for (uint64_t k = 0; k < n && r.ok; k++) {
		Value e = arr();
		e.a.push_back(str(get_p(r, prev)));
		e.a.push_back(get_h(r));
		e.a.push_back(num(double(r.u())));
		e.a.push_back(num(get_m(r)));
		fs.a.push_back(e);
	}
	v.o["files"] = fs;
	if (f & 2) {
		Value g = arr();
		prev.clear();
		n = r.u();
		for (uint64_t k = 0; k < n && r.ok; k++) g.a.push_back(str(get_p(r, prev)));
		v.o["gone"] = g;
	}
	if (f & 4) {
		Value b = arr();
		prev.clear();
		n = r.u();
		for (uint64_t k = 0; k < n && r.ok; k++) {
			Value e = arr();
			e.a.push_back(str(get_p(r, prev)));
			e.a.push_back(get_h(r));
			e.a.push_back(num(double(r.u())));
			b.a.push_back(e);
		}
		v.o["base"] = b;
	}
	return r.ok && r.end();
}

inline int method_code(const std::string &m) { return m == "none" ? 0 : m == "zlib" ? 1 : m == "lzma" ? 2 : 3; }

inline bool enc_file(const Value &v, W &w)
{
	if (!only(v, {"op", "path", "hash", "size", "mtime", "method", "payload", "payload_hash", "start", "base"})) return false;
	const Value *m = v.get("method"), *ph = v.get("payload_hash"), *b = v.get("base");
	if (!m || m->kind != Value::STR || !ph || ph->kind != Value::STR) return false;
	const int mc = method_code(m->s);
	const bool same = ph->s == v.str("hash");
	const bool has_base = b && b->kind != Value::NUL;
	if (!put_u(w, v.get("op"))) return false;
	w.byte(uint8_t(mc | (same ? 4 : 0) | (has_base ? 8 : 0)));
	if (mc == 3) w.s(m->s);
	if (!put_u(w, v.get("payload"))) return false;
	if (!same && !put_h(w, ph)) return false;
	uint64_t st = 0;
	if (v.get("start") && !uint_of(v.get("start"), st)) return false;
	w.u(st);
	if (has_base && !put_h(w, b)) return false;
	return true;
}
inline bool dec_file(R &r, Value &v)
{
	v = obj();
	v.o["op"] = num(double(r.u()));
	const uint8_t f = r.byte();
	if (f & ~15) return false;
	static const char *names[] = {"none", "zlib", "lzma"};
	v.o["method"] = str((f & 3) == 3 ? r.s() : std::string(names[f & 3]));
	v.o["payload"] = num(double(r.u()));
	if (!(f & 4)) v.o["payload_hash"] = get_h(r);   // (else: the file's hash, which the receiver has from the plan)
	v.o["start"] = num(double(r.u()));
	v.o["base"] = (f & 8) ? get_h(r) : Value();
	return r.ok && r.end();
}

// DATA: the frame-of-its-own layout op(4) offset(4) bytes <-> u op, u offset, bytes
inline bool enc_data(const std::string &legacy, W &w)
{
	uint32_t op, off;
	std::string d;
	if (!unpack_data(legacy, op, off, d)) return false;
	w.u(op);
	w.u(off);
	w.raw(d);
	return true;
}
inline bool dec_data(R &r, std::string &legacy)
{
	const uint64_t op = r.u(), off = r.u();
	if (!r.ok || op > 0xFFFFFFFFu || off > 0xFFFFFFFFu) return false;
	legacy = pack_data(uint32_t(op), uint32_t(off), r.b.substr(r.i));
	r.i = r.b.size();
	return true;
}

// one message's compact body; false: the layout cannot carry it (send it as JSON)
inline bool encode(uint8_t type, const Value &v, const Ctx &c, std::string &body)
{
	W w;
	bool ok = false;
	switch (type) {
	case HELLO: ok = enc_hello(v, c, w); break;
	case MANIFEST: ok = enc_manifest(v, w); break;
	case NEEDFULL: ok = only(v, {"digest"}) && put_h(w, v.get("digest")); break;
	case PLANCHK: {
		const std::string d = v.str("digest");
		ok = only(v, {"digest", "ops"}) && is_hex(d) && d.size() >= 16;
		if (ok) { const Value t = str(d.substr(0, 16)); ok = put_h(w, &t) && put_u(w, v.get("ops")); }
		break;
	}
	case FEND: case ACK: ok = only(v, {"op"}) && put_u(w, v.get("op")); break;
	case NAK: {
		bool retry;
		ok = only(v, {"op", "retry", "why"}) && put_u(w, v.get("op")) && bool_of(v.get("retry"), retry);
		if (ok) { w.byte(retry ? 1 : 0); ok = put_s(w, v.get("why")); }
		break;
	}
	case SKIP: ok = only(v, {"op", "why"}) && put_u(w, v.get("op")) && put_s(w, v.get("why")); break;
	case BYE: ok = only(v, {"sent", "received"}) && put_u(w, v.get("sent")) && put_u(w, v.get("received")); break;
	case HAVE: {
		const Value *nd = v.get("need");
		ok = only(v, {"need"}) && nd && nd->kind == Value::ARR;
		if (!ok) break;
		w.u(nd->a.size());
		uint64_t prev = 0;
		for (const auto &e : nd->a) {
			uint64_t x;
			if (!uint_of(&e, x) || x < prev) { ok = false; break; }
			w.u(x - prev);
			prev = x;
		}
		break;
	}
	case FILE: ok = enc_file(v, w); break;
	default: ok = false;
	}
	if (ok) body.swap(w.b);
	return ok;
}

inline bool decode(uint8_t type, const std::string &body, const Ctx &c, Value &v)
{
	R r(body);
	switch (type) {
	case HELLO: return dec_hello(r, c, v);
	case MANIFEST: return dec_manifest(r, v);
	case NEEDFULL: v = obj(); v.o["digest"] = get_h(r); break;
	case PLANCHK: v = obj(); v.o["digest"] = get_h(r); v.o["ops"] = num(double(r.u())); break;
	case FEND: case ACK: v = obj(); v.o["op"] = num(double(r.u())); break;
	case NAK: v = obj(); v.o["op"] = num(double(r.u())); v.o["retry"] = boolean(r.byte() != 0); v.o["why"] = str(r.s()); break;
	case SKIP: v = obj(); v.o["op"] = num(double(r.u())); v.o["why"] = str(r.s()); break;
	case BYE: v = obj(); v.o["sent"] = num(double(r.u())); v.o["received"] = num(double(r.u())); break;
	case HAVE: {
		v = obj();
		Value nd = arr();
		const uint64_t n = r.u();
		uint64_t x = 0;
		for (uint64_t k = 0; k < n && r.ok; k++) { x += r.u(); nd.a.push_back(num(double(x))); }
		v.o["need"] = nd;
		break;
	}
	case FILE: return dec_file(r, v);
	default: return false;
	}
	return r.ok && r.end();
}

// ---------------------------------------------------------------- PACK
// one message for a PACK: type + length + body (compact, or JSON when `json`)
inline std::string message(uint8_t type, const std::string &body, bool json)
{
	W w;
	w.byte(uint8_t(type | (json ? JSON_BODY : 0)));
	w.s(body);
	return w.b;
}

struct Msg { uint8_t type; bool json; std::string body; };

// a PACK payload's messages; false: malformed or a version this build does not read
inline bool unpack(const std::string &payload, std::vector<Msg> &out, std::string &why)
{
	out.clear();
	R r(payload);
	const uint8_t ver = r.byte();
	if (!r.ok || ver != VERSION) { why = "a compact frame of version " + std::to_string(int(ver)) + " (this station reads version " + std::to_string(VERSION) + ")"; return false; }
	while (!r.end()) {
		const uint8_t t = r.byte();
		Msg m{uint8_t(t & 0x7F), (t & JSON_BODY) != 0, r.s()};
		if (!r.ok || !known_type(m.type) || m.type == PACK || out_of_band(m.type)) { why = "a compact frame could not be read"; return false; }
		out.push_back(std::move(m));
	}
	if (out.empty()) { why = "an empty compact frame"; return false; }
	return true;
}

}  // namespace cx
}  // namespace hfsync
