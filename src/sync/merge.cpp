// merge.cpp: the three-way merge plan(), reproduced exactly from hf_sync/merge.py so both stations compute an
// identical plan (checked by PLANCHK digest).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "merge.hpp"

#include <set>

namespace hfsync {

using Base = std::map<std::string, std::pair<std::optional<std::string>, int>>;

static std::vector<Op> keep_needed_dirs(std::vector<Op> raw, const Side &a, const Side &b)
{
	std::set<std::string> endA, endB;
	for (const auto &kv : a.cur) endA.insert(kv.first);
	for (const auto &kv : b.cur) endB.insert(kv.first);
	auto E = [&](const std::string &side) -> std::set<std::string> & { return side == "A" ? endA : endB; };
	for (const Op &r : raw) {
		if (r.kind == "del") E(r.dst).erase(r.path);
		else if (r.kind == "rename") { E(r.dst).erase(r.path); E(r.dst).insert(r.new_); }
		else if (r.kind == "put" || r.kind == "mkdir") E(r.dst).insert(r.path);
	}
	std::vector<size_t> dels;
	for (size_t i = 0; i < raw.size(); i++)
		if (raw[i].kind == "del" && raw[i].expect && *raw[i].expect == DIR_HASH) dels.push_back(i);
	auto depth = [&](size_t i) { return std::count(raw[i].path.begin(), raw[i].path.end(), '/'); };
	std::sort(dels.begin(), dels.end(), [&](size_t x, size_t y) { return depth(x) > depth(y); });   // deepest first
	for (size_t i : dels) {
		const std::string pre = raw[i].path + "/";
		bool any = false;
		for (const auto *S : {&endA, &endB}) { for (const std::string &x : *S) if (x.compare(0, pre.size(), pre) == 0) { any = true; break; } if (any) break; }
		if (any) {
			Op m;
			m.kind = "mkdir";
			m.path = raw[i].path;
			m.src = raw[i].dst;
			m.dst = raw[i].src;
			m.hash = DIR_HASH;
			E(m.src).insert(m.path);        // src of the new mkdir = old dst
			raw[i] = m;
		} else E(raw[i].dst).erase(raw[i].path);
	}
	return raw;
}

Plan plan(const Side &a, const Side &b, int session, const std::string &date)
{
	// dedup ignore patterns, preserving order
	std::vector<std::string> patterns;
	{
		std::set<std::string> seen;
		for (const auto &v : {a.ignore, b.ignore}) for (const std::string &x : v) if (seen.insert(x).second) patterns.push_back(x);
	}
	int64_t limit = 0;
	if (a.max_size > 0 && b.max_size > 0) limit = std::min(a.max_size, b.max_size);
	else if (a.max_size > 0) limit = a.max_size;
	else if (b.max_size > 0) limit = b.max_size;
	const bool fresh = a.fresh || b.fresh;
	const Base empty;
	const Base &base_a = fresh ? empty : a.base;
	const Base &base_b = fresh ? empty : b.base;

	std::set<std::string> pathset;
	for (const auto &kv : a.cur) pathset.insert(kv.first);
	for (const auto &kv : b.cur) pathset.insert(kv.first);
	for (const auto &kv : base_a) pathset.insert(kv.first);
	for (const auto &kv : base_b) pathset.insert(kv.first);
	std::set<std::string> taken;
	for (const auto &kv : a.cur) taken.insert(kv.first);
	for (const auto &kv : b.cur) taken.insert(kv.first);

	std::vector<Op> raw;
	std::vector<std::array<std::string, 3>> conflicts;

	auto find = [](const std::map<std::string, FileInfo> &m, const std::string &p) -> const FileInfo * { auto it = m.find(p); return it == m.end() ? nullptr : &it->second; };
	auto rbase = [](const Base &m, const std::string &p) -> const std::pair<std::optional<std::string>, int> * { auto it = m.find(p); return it == m.end() ? nullptr : &it->second; };

	for (const std::string &p : pathset) {
		if (ignored(p, patterns)) continue;
		const FileInfo *fa = find(a.cur, p), *fb = find(b.cur, p);
		std::optional<std::string> ha = fa ? std::optional<std::string>(fa->hash) : std::nullopt;
		std::optional<std::string> hb = fb ? std::optional<std::string>(fb->hash) : std::nullopt;
		const auto *ra = rbase(base_a, p), *rb = rbase(base_b, p);
		auto kb = detail::merged_base(ra, rb);
		const bool known = kb.first;
		const std::optional<std::string> &bh = kb.second;

		// big(): a skip op if any of the given files is over the limit
		auto big = [&](std::initializer_list<const FileInfo *> fs) -> std::optional<Op> {
			int64_t mx = -1;
			for (const FileInfo *f : fs) if (f && limit && f->size > limit) mx = std::max(mx, f->size);
			if (mx < 0) return std::nullopt;
			Op o; o.kind = "skip"; o.path = p; o.why = "larger than the size limit (" + std::to_string(mx) + " > " + std::to_string(limit) + " bytes)"; return o;
		};

		if (ha == hb) {
			if (ha) {
				const bool ra_ok = ra && ra->first == ha;
				const bool rb_ok = rb && rb->first == ha;
				if (!ra_ok || !rb_ok) { Op o; o.kind = "same"; o.path = p; o.hash = ha; raw.push_back(o); }
			} else if ((ra && ra->first) || (rb && rb->first)) {
				Op o; o.kind = "gone"; o.path = p; raw.push_back(o);
			}
			continue;
		}
		if (fa && fb && (fa->hash == DIR_HASH) != (fb->hash == DIR_HASH)) {
			const bool a_is_file = fb->hash == DIR_HASH;
			const std::string f_side = a_is_file ? "A" : "B", d_side = a_is_file ? "B" : "A";
			const FileInfo *ff = a_is_file ? fa : fb;
			const std::string fcall = f_side == "A" ? a.call : b.call;
			const std::string cc = detail::conflict_name(p, fcall, date, taken);
			conflicts.push_back({p, cc, fcall});
			{ Op o; o.kind = "rename"; o.path = p; o.dst = f_side; o.expect = ff->hash; o.new_ = cc; o.conflict = true; raw.push_back(o); }
			{ Op o; o.kind = "mkdir"; o.path = p; o.src = d_side; o.dst = f_side; o.hash = DIR_HASH; o.conflict = true; raw.push_back(o); }
			auto sk = big({ff});
			if (sk) raw.push_back(*sk);
			else { Op o; o.kind = "put"; o.path = cc; o.src = f_side; o.dst = d_side; o.hash = ff->hash; o.size = ff->size; o.mtime = ff->mtime; o.expect = std::nullopt; o.conflict = true; raw.push_back(o); }
			continue;
		}
		bool ch_a, ch_b;
		if (known) { ch_a = ha != bh; ch_b = hb != bh; }
		else { ch_a = ha.has_value(); ch_b = hb.has_value(); }

		Op op;
		bool have_op = false;
		if (ch_a && !ch_b) { op = detail::carry("A", "B", p, fa, hb); have_op = true; }
		else if (ch_b && !ch_a) { op = detail::carry("B", "A", p, fb, ha); have_op = true; }
		else if (!fa) { op = detail::carry("B", "A", p, fb, std::nullopt); have_op = true; }
		else if (!fb) { op = detail::carry("A", "B", p, fa, std::nullopt); have_op = true; }
		else {
			auto sk = big({fa, fb});
			if (sk) { raw.push_back(*sk); continue; }
			const bool a_wins = fa->mtime >= fb->mtime;
			const std::string w = a_wins ? "A" : "B", l = a_wins ? "B" : "A";
			const FileInfo *fw = a_wins ? fa : fb, *fl = a_wins ? fb : fa;
			const std::string lcall = l == "A" ? a.call : b.call;
			const std::string cc = detail::conflict_name(p, lcall, date, taken);
			conflicts.push_back({p, cc, lcall});
			{ Op o; o.kind = "rename"; o.path = p; o.dst = l; o.expect = fl->hash; o.new_ = cc; o.conflict = true; raw.push_back(o); }
			{ Op o; o.kind = "put"; o.path = p; o.src = w; o.dst = l; o.hash = fw->hash; o.size = fw->size; o.mtime = fw->mtime; o.expect = std::nullopt; o.conflict = true; raw.push_back(o); }
			{ Op o; o.kind = "put"; o.path = cc; o.src = l; o.dst = w; o.hash = fl->hash; o.size = fl->size; o.mtime = fl->mtime; o.expect = std::nullopt; o.conflict = true; raw.push_back(o); }
			continue;
		}
		if (have_op && op.kind == "put") {
			auto sk = big({op.src == "A" ? fa : fb});
			if (sk) { raw.push_back(*sk); continue; }
		}
		raw.push_back(op);
	}
	raw = keep_needed_dirs(std::move(raw), a, b);
	Plan pl;
	pl.session = session;
	pl.date = date;
	pl.conflicts = conflicts;
	for (size_t i = 0; i < raw.size(); i++) { raw[i].index = int(i); pl.ops.push_back(raw[i]); }
	return pl;
}

}  // namespace hfsync
