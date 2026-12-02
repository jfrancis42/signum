// merge.hpp: the three-way merge — the plan of what to transfer, delete and rename, from both folders now and
// the base (what both last agreed on). A pure function reproduced exactly from hf_sync/merge.py: both stations
// compute the same plan and check each other's digest (PLANCHK), so it MUST match byte-for-byte, including the
// plan digest's JSON (sorted keys, compact, Python-json float and ensure_ascii string escaping).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hfsync {

inline const char *DIR_HASH = "dir";     // a directory entry's "hash"

struct FileInfo {
	std::string hash;
	int64_t size = 0;
	double mtime = 0;
};

struct Side {
	std::string call;
	std::map<std::string, FileInfo> cur;                       // its files now (sorted by path)
	std::map<std::string, std::pair<std::optional<std::string>, int>> base;   // path -> (hash|none, session)
	std::vector<std::string> ignore;
	int64_t max_size = 0;                                      // 0: no limit
	bool fresh = false;
};

struct Op {
	int index = 0;
	std::string kind, path, src, dst;
	std::optional<std::string> hash;
	int64_t size = 0;
	double mtime = 0;
	std::optional<std::string> expect;
	std::string new_;
	std::string why;
	bool conflict = false;
};

// ---- Python-json-compatible serialisation (for the plan digest) ----

// A float as Python's json.dumps writes it: shortest round-trip (std::to_chars), with ".0" added when there
// is no fractional/exponent part (Python always marks a float). mtimes stay in fixed notation.
inline std::string json_float(double v)
{
	char buf[64];
	auto r = std::to_chars(buf, buf + sizeof buf, v);
	std::string s(buf, r.ptr);
	bool hasdot = false;
	for (char c : s) if (c == '.' || c == 'e' || c == 'E' || c == 'n' || c == 'i') { hasdot = true; break; }
	if (!hasdot) s += ".0";
	return s;
}

// A string as Python's json.dumps(ensure_ascii=True) writes it: escape " \ and the control chars; every byte
// >= 0x80 is decoded from UTF-8 and emitted as \uXXXX (a surrogate pair above the BMP).
inline std::string json_str(const std::string &s)
{
	static const char *hx = "0123456789abcdef";
	auto u4 = [&](std::string &o, unsigned cp) { o += "\\u"; for (int k = 12; k >= 0; k -= 4) o += hx[(cp >> k) & 0xF]; };
	std::string o = "\"";
	size_t i = 0;
	while (i < s.size()) {
		const unsigned char c = (unsigned char)s[i];
		if (c == '"') { o += "\\\""; i++; }
		else if (c == '\\') { o += "\\\\"; i++; }
		else if (c == '\b') { o += "\\b"; i++; }
		else if (c == '\f') { o += "\\f"; i++; }
		else if (c == '\n') { o += "\\n"; i++; }
		else if (c == '\r') { o += "\\r"; i++; }
		else if (c == '\t') { o += "\\t"; i++; }
		else if (c < 0x20) { u4(o, c); i++; }
		else if (c < 0x80) { o += char(c); i++; }
		else {                                               // decode UTF-8 -> codepoint -> \uXXXX
			unsigned cp = 0;
			int n = 0;
			if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 1; }
			else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 2; }
			else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 3; }
			else { u4(o, c); i++; continue; }                // not valid UTF-8 lead: best-effort
			if (i + n >= s.size()) { u4(o, c); i++; continue; }
			bool ok = true;
			for (int k = 1; k <= n; k++) { const unsigned char cc = (unsigned char)s[i + k]; if ((cc & 0xC0) != 0x80) { ok = false; break; } cp = (cp << 6) | (cc & 0x3F); }
			if (!ok) { u4(o, c); i++; continue; }
			i += n + 1;
			if (cp > 0xFFFF) { cp -= 0x10000; u4(o, 0xD800 + (cp >> 10)); u4(o, 0xDC00 + (cp & 0x3FF)); }
			else u4(o, cp);
		}
	}
	return o + "\"";
}

inline std::string op_json(const Op &o)
{
	return "{\"conflict\":" + std::string(o.conflict ? "true" : "false") +
	       ",\"dst\":" + json_str(o.dst) +
	       ",\"expect\":" + (o.expect ? json_str(*o.expect) : "null") +
	       ",\"hash\":" + (o.hash ? json_str(*o.hash) : "null") +
	       ",\"index\":" + std::to_string(o.index) +
	       ",\"kind\":" + json_str(o.kind) +
	       ",\"mtime\":" + json_float(o.mtime) +
	       ",\"new\":" + json_str(o.new_) +
	       ",\"path\":" + json_str(o.path) +
	       ",\"size\":" + std::to_string(o.size) +
	       ",\"src\":" + json_str(o.src) +
	       ",\"why\":" + json_str(o.why) + "}";
}

struct Plan {
	std::vector<Op> ops;
	int session = 0;
	std::string date;
	std::vector<std::array<std::string, 3>> conflicts;        // (path, copy name, whose copy)

	std::string digest() const
	{
		std::string blob = "[";
		for (size_t i = 0; i < ops.size(); i++) blob += (i ? "," : "") + op_json(ops[i]);
		blob += "]";
		Sha256 s;
		s.update(std::to_string(session));
		s.update("|");
		s.update(date);
		s.update("|");
		s.update(blob);
		return s.hex().substr(0, 32);
	}
};

// ---- the merge (reproduced from merge.py) ----

bool ignored(const std::string &p, const std::vector<std::string> &patterns);   // folder.cpp

namespace detail {

inline std::string splitext_name(const std::string &path, std::string &stem, std::string &ext)
{
	const size_t sl = path.rfind('/');
	const std::string d = sl == std::string::npos ? "" : path.substr(0, sl);
	const std::string base = sl == std::string::npos ? path : path.substr(sl + 1);
	const size_t dot = base.rfind('.');
	// os.path.splitext: the extension is the last '.'; a leading-dot name with no other dot has no ext
	if (dot == std::string::npos || dot == 0) { stem = base; ext = ""; }
	else { stem = base.substr(0, dot); ext = base.substr(dot); }
	// hf_sync extra rule: a dotfile like ".bashrc" keeps the whole name as stem
	if (stem.empty() || (base[0] == '.' && ext.empty() && base.find('.', 1) == std::string::npos)) { stem = base; ext = ""; }
	return d;
}

inline std::string conflict_name(const std::string &path, const std::string &call, const std::string &date, std::set<std::string> &taken)
{
	std::string stem, ext;
	const std::string d = splitext_name(path, stem, ext);
	for (int n = 1;; n++) {
		std::string tag = " (conflicted copy from " + call + " " + date + (n > 1 ? " " + std::to_string(n) + ")" : ")");
		std::string name = stem + tag + ext;
		std::string full = d.empty() ? name : d + "/" + name;
		if (!taken.count(full)) { taken.insert(full); return full; }
	}
}

// (known, hash): the base of a file from both sides' records.
inline std::pair<bool, std::optional<std::string>> merged_base(const std::pair<std::optional<std::string>, int> *a,
                                                               const std::pair<std::optional<std::string>, int> *b)
{
	if (!a && !b) return {false, std::nullopt};
	if (!a) return {true, b->first};
	if (!b) return {true, a->first};
	if (a->second != b->second) return {true, (a->second > b->second ? a : b)->first};
	if (a->first == b->first) return {true, a->first};
	return {false, std::nullopt};
}

inline Op carry(const std::string &src, const std::string &dst, const std::string &p, const FileInfo *f, const std::optional<std::string> &dst_hash)
{
	Op o;
	o.path = p;
	o.src = src;
	o.dst = dst;
	if (!f) { o.kind = "del"; o.expect = dst_hash; return o; }
	if (f->hash == DIR_HASH) { o.kind = "mkdir"; o.hash = DIR_HASH; return o; }
	o.kind = "put";
	o.hash = f->hash;
	o.size = f->size;
	o.mtime = f->mtime;
	o.expect = dst_hash;
	return o;
}

}  // namespace detail

Plan plan(const Side &a, const Side &b, int session, const std::string &date);

}  // namespace hfsync
