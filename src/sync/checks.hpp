// checks.hpp: what goes into a sync, checked before anything uses airtime (docs/md/sync.md "What is sent, and
// what is not"). Every changed file in a folder gets one of four outcomes:
//
//   send      fits the limits (or the operator chose Send anyway)
//   waiting   under the hard cap, but longer than the airtime limit at the link's speed: it goes by itself at a
//             later sync, when the link is faster or the limit higher
//   held      over the hard cap, or a type that does not go by radio as it is (video): needs a decision
//   ignored   matches an ignore rule (built-in junk, .signumignore)
//
// Nothing is dropped silently and the user's file is never changed or deleted. A held or waiting file is left
// out of the list this station offers, so the other station (Signum or hf-sync) needs nothing new: a new file
// is simply not offered, and a file the two stations had agreed on before is offered at that agreed version
// (unchanged as far as the other side can tell, so it never deletes or overwrites its copy). Ignore rules go in
// the HELLO's ignore list, which hf-sync honours too (the plan leaves those paths alone on both sides).
//
// Also the send order (class, then smallest): `.signum/` files are class 1, a `.signum-priority` file sets
// classes by pattern, and the operator can mark one file. The order is this station's own choice, nothing on
// the air changes.
//
// Files: ROOT/.hf-sync/limits.json (the limits, per transport), ROOT/.hf-sync/<PEER>/checks.json (this
// station's decisions for that folder, and the measured speed of the last links with that peer).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "os_compat.hpp"
#include "expiry.hpp"
#include "folder.hpp"
#include "radio_copy.hpp"
#include "transfer.hpp"
#include "../util/json_mini.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <ctime>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace hfsync {

// ---------------------------------------------------------------- limits (per transport)

struct Limits {
	double airtime_s = 600;          // one file: at most this long on the air at the link's speed (10 min)
	int64_t hard_cap = 1000000;      // one file: never over this many bytes without a decision, whatever the speed
	double daily_s = 7200;           // the whole queue: warn when it needs more airtime than this a day (2 h)
	double assumed_rate = 100;       // bytes/s when no link with the peer has been measured yet
};

// ROOT/.hf-sync/limits.json: {"signum": {"airtime_min":10,"hard_cap":1000000,"daily_min":120,"assumed_bps":100}}.
// One entry per transport; "signum" (Signum's own HF link) is the only one today.
class LimitsStore {
public:
	std::string path;
	std::map<std::string, Limits> t;

	explicit LimitsStore(std::string p = "") : path(std::move(p)) { load(); }

	Limits get(const std::string &transport) const { auto it = t.find(transport); return it == t.end() ? Limits{} : it->second; }

	void load()
	{
		if (path.empty()) return;
		std::string s;
		if (!slurp(path, s)) return;
		jsonm::Value v;
		if (!jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) return;
		for (auto &kv : v.o) { Limits l; set_from(l, kv.second); t[kv.first] = l; }
	}
	bool save() const
	{
		if (path.empty()) return false;
		return write_file(path, json());
	}
	std::string json() const
	{
		std::map<std::string, Limits> all = t;
		if (!all.count("signum")) all["signum"] = Limits{};
		std::string j = "{";
		bool f = true;
		for (auto &kv : all) { j += (f ? "" : ",") + jsonm::quote(kv.first) + ":" + one(kv.second); f = false; }
		return j + "}";
	}
	static std::string one(const Limits &l)
	{
		char b[200];
		std::snprintf(b, sizeof b, "{\"airtime_min\":%g,\"hard_cap\":%lld,\"daily_min\":%g,\"assumed_bps\":%g}", l.airtime_s / 60.0,
		              (long long)l.hard_cap, l.daily_s / 60.0, l.assumed_rate);
		return b;
	}
	// Apply {"airtime_min":..,"hard_cap":..,"daily_min":..,"assumed_bps":..} (any subset) to a transport. "" = ok.
	std::string set(const std::string &transport, const jsonm::Value &v)
	{
		Limits l = get(transport);
		const std::string e = set_from(l, v);
		if (!e.empty()) return e;
		t[transport] = l;
		return save() ? "" : "cannot write " + path;
	}

	static bool slurp(const std::string &p, std::string &out)
	{
		FILE *f = std::fopen(p.c_str(), "rb");
		if (!f) return false;
		out.clear();
		char b[1 << 14];
		size_t n;
		while ((n = std::fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
		std::fclose(f);
		return true;
	}
	static bool write_file(const std::string &p, const std::string &data)
	{
		Folder::mkpath(p.substr(0, p.rfind('/')));
		const std::string tmp = p + ".tmp";
		FILE *f = std::fopen(tmp.c_str(), "wb");
		if (!f) return false;
		std::fwrite(data.data(), 1, data.size(), f);
		std::fflush(f);
		::fsync(::fileno(f));
		std::fclose(f);
		return os::rename(tmp.c_str(), p.c_str()) == 0;
	}

private:
	static std::string set_from(Limits &l, const jsonm::Value &v)
	{
		if (v.kind != jsonm::Value::OBJ) return "limits: not an object";
		auto num = [&](const char *k, double lo, double hi, double &out) -> std::string {
			const jsonm::Value *x = v.get(k);
			if (!x) return "";
			double d = x->kind == jsonm::Value::NUM ? x->n : x->kind == jsonm::Value::STR ? std::atof(x->s.c_str()) : NAN;
			if (!(d >= lo && d <= hi)) { char b[120]; std::snprintf(b, sizeof b, "%s: %g to %g", k, lo, hi); return b; }
			out = d;
			return "";
		};
		double a = l.airtime_s / 60, c = double(l.hard_cap), d = l.daily_s / 60, r = l.assumed_rate;
		std::string e;
		if (!(e = num("airtime_min", 0.1, 1440, a)).empty()) return e;
		if (!(e = num("hard_cap", 1000, 1e10, c)).empty()) return e;
		if (!(e = num("daily_min", 1, 1440, d)).empty()) return e;
		if (!(e = num("assumed_bps", 0.5, 1e7, r)).empty()) return e;
		l.airtime_s = a * 60;
		l.hard_cap = int64_t(c);
		l.daily_s = d * 60;
		l.assumed_rate = r;
		return "";
	}
};

// ---------------------------------------------------------------- rules

inline const std::vector<std::string> &builtin_ignore()
{
	// files that are never meant to travel: system junk, Office lock files, editor swap/backup files, partial downloads
	static const std::vector<std::string> v = {".DS_Store", "Thumbs.db", "desktop.ini", "~$*", "*.swp", "*~", "*.crdownload", "*.part"};
	return v;
}

// The rules the bundle layer adds (bundle.hpp, docs/md/bundles.md): files under to/<CALL>/ never travel as plain
// files (they become bundles), and the status files it writes are this station's own.
inline const std::vector<std::string> &bundle_ignore()
{
	static const std::vector<std::string> v = {"to/*", "*.signum-status", "*.signum-status.problems"};
	return v;
}

// A name as a pattern that matches only itself: * ? [ in brackets (no backslash: Python's fnmatch, which
// hf-sync uses, has no backslash escape, glibc's has: brackets mean the same to both).
inline std::string fn_escape(const std::string &s)
{
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		const char c = s[i];
		if (c == '*' || c == '?' || c == '[') { o += '['; o += c; o += ']'; }
		else if (c == ' ' && i + 1 == s.size()) o += "[ ]";       // a trailing space would be trimmed from the line
		else o += c;
	}
	return o;
}

// One .signumignore / .signum-priority line (gitignore style) as a sync ignore pattern: fnmatch, matched against
// the whole relative path and each of its parts, '*' crossing '/'. false + why for a line it cannot take.
inline bool gitignore_to_fnmatch(std::string line, std::string &pat, std::string &why)
{
	while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
	size_t a = 0;
	while (a < line.size() && (line[a] == ' ' || line[a] == '\t')) a++;
	line = line.substr(a);
	if (line.empty() || line[0] == '#') { pat.clear(); return true; }
	if (line[0] == '!') { why = "negation (!) is not supported: line not used"; return false; }
	if (line.find('\\') != std::string::npos) { why = "backslash escapes are not supported (write [*] for a literal *): line not used"; return false; }
	if (line.find("[^") != std::string::npos) { why = "[^...] is not supported (write [!...]): line not used"; return false; }
	if (line[0] == '/') line.erase(0, 1);                       // anchored: the whole path (see sync.md for the limits)
	while (!line.empty() && line.back() == '/') line.pop_back();   // a folder: the same pattern (matches files too)
	std::string o;
	for (size_t i = 0; i < line.size(); i++) {                  // ** = * (which crosses / here); **/ at the start = anywhere
		if (line.compare(i, 3, "**/") == 0 && i == 0) { i += 2; continue; }
		if (line.compare(i, 2, "**") == 0) { o += '*'; i++; continue; }
		o += line[i];
	}
	if (o.empty()) { pat.clear(); return true; }
	pat = o;
	return true;
}

// ---------------------------------------------------------------- one file's outcome

enum class Outcome { SEND, WAITING, HELD, IGNORED };
inline const char *outcome_name(Outcome o) { return o == Outcome::SEND ? "send" : o == Outcome::WAITING ? "waiting" : o == Outcome::HELD ? "held" : "ignored"; }

struct FileCheck {
	std::string path, hash;
	int64_t size = 0;                // bytes (-1: an ignored folder)
	int64_t est = 0;                 // bytes on the air (compressed where that helps), estimated
	double airtime = 0;              // seconds at the speed used
	Outcome out = Outcome::SEND;
	std::string code;                // send: "" / "approved"; waiting: "airtime"; held: "cap" / "type"; ignored: "rule"
	std::string reason;              // a sentence for the user
	std::string rule, rule_src;      // ignored: the pattern and where it is from
	int klass = 4;
	std::string decided;             // "send_anyway" / "leave_held" / ""
	bool image = false;              // a radio-sized copy can be made (when built with image support)
	bool first = false;              // held or waiting for the first time (this version): announce it
};

inline std::string fmt_bytes(double b)
{
	char s[32];
	if (b < 1000) std::snprintf(s, sizeof s, "%.0f B", b);
	else if (b < 1e6) std::snprintf(s, sizeof s, "%.1f kB", b / 1e3);
	else std::snprintf(s, sizeof s, "%.1f MB", b / 1e6);
	return s;
}
inline std::string fmt_dur(double s)
{
	char b[48];
	if (!(s >= 0) || !std::isfinite(s)) return "?";
	if (s < 60) std::snprintf(b, sizeof b, "%.0f s", std::max(1.0, s));
	else if (s < 3600) std::snprintf(b, sizeof b, "%.0f min", s / 60);
	else if (s < 86400) std::snprintf(b, sizeof b, "%d h %02d min", int(s / 3600), int(std::fmod(s, 3600) / 60));
	else std::snprintf(b, sizeof b, "%.1f days", s / 86400);
	return b;
}

inline bool ext_is(const std::string &p, std::initializer_list<const char *> exts)
{
	const size_t d = p.rfind('.');
	if (d == std::string::npos || p.find('/', d) != std::string::npos) return false;
	std::string e = p.substr(d + 1);
	for (char &c : e) c = char(std::tolower((unsigned char)c));
	for (const char *x : exts) if (e == x) return true;
	return false;
}
inline bool is_video(const std::string &p) { return ext_is(p, {"mp4", "mov", "m4v", "avi", "mkv", "webm", "wmv", "flv", "mpg", "mpeg", "3gp", "mts", "m2ts", "vob"}); }
inline bool is_image(const std::string &p) { return ext_is(p, {"jpg", "jpeg", "png", "webp", "heic", "heif"}); }

// ---------------------------------------------------------------- a folder's checks

class Checks {
public:
	std::string folder;              // ROOT/PEER
	std::string sdir;                // ROOT/.hf-sync/PEER
	std::string transport = "signum";
	Limits lim;
	std::vector<std::string> methods = {"none", "zlib", "lzma"};

	// the speed the checks use, and where it came from
	double rate = 0;
	std::string rate_src;

	// this station's decisions (checks.json)
	std::string policy;                              // ask / strict / auto ("" = not set here: .signum-sync, else ask)
	std::map<std::string, std::string> approved;     // path -> hash: Send anyway (that version)
	std::map<std::string, std::string> kept;         // path -> hash: Leave held (that version)
	std::map<std::string, std::string> announced;    // path -> hash: already announced as held / waiting
	std::map<std::string, int> marks;                // path -> class (the operator's mark)
	std::map<std::string, int64_t> est_cache;        // hash -> estimated bytes on the air
	std::map<std::string, std::string> copies;       // radio copy path -> its hash (the ones made here: may be replaced)
	double peer_rate = 0, peer_rate_at = 0;          // the last links with the peer: bytes/s (smoothed), when
	std::string last_result;                         // JSON: what the last action produced (a radio copy's preview)

	// the folder's own rule files
	struct Rule { std::string pattern, src; int line = 0; };
	std::vector<Rule> ignore_rules;                  // built-in, then .signumignore
	std::vector<std::string> notes;                  // lines of those files that could not be used, and why
	std::vector<std::pair<std::string, int>> prio_rules;   // .signum-priority: pattern -> class (last match wins)
	int folder_class = -1;
	std::string file_policy;                         // .signum-sync
	// Expiry (docs/md/bundles.md "Expiry"): .signum-priority lines' expire= / renew= (the last matching line that sets
	// either wins), and the folder's own (`expire = X`, `renew = N` lines, or options on the `class` line). Applied to
	// what becomes a bundle here (to/ files, .signum-dest folders); a plain sync never expires anything.
	struct ExpRule { std::string pattern; ExpireSpec e; int line = 0; };
	std::vector<ExpRule> exp_rules;
	ExpireSpec folder_expire;
	// .signum-sync `prune = 30d`: files of this folder older than that (by their time) are deleted here, so at both ends
	// (the other station prunes too, and sync carries the deletion). 0 = never (the default). docs/md/sync.md "Pruning"
	int64_t prune_s = 0;

	// the last evaluation
	std::vector<FileCheck> files;                    // every changed file (send, waiting, held) and every ignored one
	double queue_s = 0;                              // airtime of what would go now plus what waits
	int64_t queue_bytes = 0;

	Checks(std::string folder_path, std::string state_dir, Limits l) : folder(std::move(folder_path)), sdir(std::move(state_dir)), lim(l) {}

	std::string file() const { return sdir + "/checks.json"; }

	void load()
	{
		std::string s;
		if (!LimitsStore::slurp(file(), s)) return;
		jsonm::Value v;
		if (!jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) return;
		policy = v.str("policy");
		auto smap = [&](const char *k, std::map<std::string, std::string> &m) { if (const jsonm::Value *o = v.get(k)) for (auto &kv : o->o) if (kv.second.kind == jsonm::Value::STR) m[kv.first] = kv.second.s; };
		smap("approved", approved);
		smap("kept", kept);
		smap("announced", announced);
		smap("copies", copies);
		if (const jsonm::Value *o = v.get("marks")) for (auto &kv : o->o) if (kv.second.kind == jsonm::Value::NUM) marks[kv.first] = int(kv.second.n);
		if (const jsonm::Value *o = v.get("est")) for (auto &kv : o->o) if (kv.second.kind == jsonm::Value::NUM) est_cache[kv.first] = int64_t(kv.second.n);
		if (const jsonm::Value *o = v.get("rate")) { peer_rate = o->num("bps"); peer_rate_at = o->num("at"); }
	}
	bool save() const
	{
		auto smap = [](const std::map<std::string, std::string> &m) { std::string j = "{"; bool f = true; for (auto &kv : m) { j += (f ? "" : ",") + jsonm::quote(kv.first) + ":" + jsonm::quote(kv.second); f = false; } return j + "}"; };
		std::string j = "{\"format\":1,\"policy\":" + jsonm::quote(policy) + ",\"approved\":" + smap(approved) + ",\"kept\":" + smap(kept) +
		                ",\"announced\":" + smap(announced) + ",\"copies\":" + smap(copies) + ",\"marks\":{";
		bool f = true;
		for (auto &kv : marks) { j += (f ? "" : ",") + jsonm::quote(kv.first) + ":" + std::to_string(kv.second); f = false; }
		j += "},\"est\":{";
		f = true;
		for (auto &kv : est_cache) { j += (f ? "" : ",") + jsonm::quote(kv.first) + ":" + std::to_string(kv.second); f = false; }
		char b[96];
		std::snprintf(b, sizeof b, "},\"rate\":{\"bps\":%.1f,\"at\":%.0f}}", peer_rate, peer_rate_at);
		return LimitsStore::write_file(file(), j + b);
	}

	// The folder's .signumignore, .signum-priority and .signum-sync (read at every check: they may have arrived
	// from the other station).
	void load_rules()
	{
		ignore_rules.clear();
		notes.clear();
		prio_rules.clear();
		folder_class = -1;
		file_policy.clear();
		exp_rules.clear();
		folder_expire = ExpireSpec();
		prune_s = 0;
		for (const std::string &p : builtin_ignore()) ignore_rules.push_back(Rule{p, "built-in", 0});
		for (const std::string &p : bundle_ignore()) ignore_rules.push_back(Rule{p, "bundles", 0});
		std::string s;
		if (LimitsStore::slurp(folder + "/.signumignore", s)) {
			int ln = 0;
			for (const std::string &line : lines(s)) {
				ln++;
				std::string pat, why;
				if (!gitignore_to_fnmatch(line, pat, why)) { notes.push_back(".signumignore line " + std::to_string(ln) + ": " + why); continue; }
				if (pat.empty()) continue;
				if (ignore_rules.size() >= 200) { notes.push_back(".signumignore: more than 200 rules, the rest not used"); break; }
				ignore_rules.push_back(Rule{pat, ".signumignore", ln});
			}
		}
		if (LimitsStore::slurp(folder + "/.signum-priority", s)) {
			int ln = 0;
			for (const std::string &line : lines(s)) {
				ln++;
				std::string l = trim(line);
				if (l.empty() || l[0] == '#') continue;
				const std::string at = ".signum-priority line " + std::to_string(ln) + ": ";
				// the expiry settings at the end of the line (expire=23h renew=7d), or a line of its own for the folder
				ExpireSpec ex;
				std::string why;
				if (!take_expire_opts(l, ex, why)) { notes.push_back(at + why + ": line not used"); continue; }
				if (l.empty()) { merge_expire(folder_expire, ex); continue; }   // (`expire = 7d` alone: the whole folder)
				const size_t eq = l.rfind('=');
				if (eq == std::string::npos) { notes.push_back(at + "no '= CLASS'"); continue; }
				const std::string k = trim(l.substr(0, eq)), val = trim(l.substr(eq + 1));
				int c = -1;
				if (!(val.empty() && ex.set()) && !parse_class(val, c, why)) { notes.push_back(at + why); continue; }
				if (k == "class") { if (c >= 0) folder_class = c; merge_expire(folder_expire, ex); continue; }
				std::string pat;
				if (!gitignore_to_fnmatch(k, pat, why)) { notes.push_back(at + why); continue; }
				if (pat.empty()) continue;
				if (c >= 0) prio_rules.push_back({pat, c});
				if (ex.set()) exp_rules.push_back(ExpRule{pat, ex, ln});
			}
		}
		if (LimitsStore::slurp(folder + "/.signum-sync", s)) {
			for (const std::string &line : lines(s)) {
				std::string l = trim(line);
				if (l.empty() || l[0] == '#') continue;
				const size_t eq = l.find('=');
				if (eq == std::string::npos) continue;
				if (trim(l.substr(0, eq)) == "policy") {
					const std::string v = trim(l.substr(eq + 1));
					if (v == "ask" || v == "strict" || v == "auto") file_policy = v;
					else notes.push_back(".signum-sync: policy must be ask, strict or auto");
				} else if (trim(l.substr(0, eq)) == "prune") {
					const std::string v = trim(l.substr(eq + 1));
					int64_t n = 0;
					std::string why;
					if (expire_lower(v) == "never" || v == "0") prune_s = 0;
					else if (!parse_duration(v, n, why)) notes.push_back(".signum-sync: prune: " + why + ": not used");
					else if (n < 3600) notes.push_back(".signum-sync: prune: at least 1 h (" + v + "): not used");
					else prune_s = n;
				}
			}
		}
	}

	// The ignore patterns for the folder scan and the HELLO (the other station leaves those paths alone too).
	std::vector<std::string> ignore_patterns() const
	{
		std::vector<std::string> v;
		for (const Rule &r : ignore_rules) if (std::find(v.begin(), v.end(), r.pattern) == v.end()) v.push_back(r.pattern);
		return v;
	}

	std::string eff_policy() const { return !policy.empty() ? policy : !file_policy.empty() ? file_policy : "ask"; }

	// A person may set 0 (emergency), 3 (priority), 4 (routine, the default) or 5 (bulk); 1, 2 and 6 are the
	// software's (docs/md/sync.md "Priority").
	static bool parse_class(const std::string &v, int &c, std::string &why)
	{
		char *e = nullptr;
		const long n = std::strtol(v.c_str(), &e, 10);
		if (v.empty() || (e && *e)) { why = "the class is a number 0-6"; return false; }
		if (n == 0 || n == 3 || n == 4 || n == 5) { c = int(n); return true; }
		why = "class " + v + " is set by the software only (a person sets 0, 3, 4 or 5)";
		return false;
	}

	// The expiry settings at the end of a .signum-priority line ("... = 5 expire=23h renew=7d", "expire = 2026-12-31T18:00Z"),
	// taken off l (what is left: "PATTERN = CLASS", "PATTERN =", or "" for a line of only settings). false: a bad value.
	static bool take_expire_opts(std::string &l, ExpireSpec &e, std::string &why)
	{
		static const std::regex opt(R"(^(.*?)(?:^|\s)(expire|renew)\s*=\s*(\d{4}-\d\d-\d\d[ T]\d\d:\d\d(?::\d\d)?[Zz]?|\S+)\s*$)", std::regex::icase);
		std::vector<std::pair<std::string, std::string>> got;
		std::smatch m;
		std::string cur = l;
		while (std::regex_match(cur, m, opt)) {
			got.insert(got.begin(), {expire_lower(m[2].str()), m[3].str()});
			cur = trim(m[1].str());
		}
		for (auto &kv : got) {
			if (kv.first == "expire" && e.kind != ExpireSpec::NONE) { why = "expire is set twice"; return false; }
			if (!expire_setting(kv.first, kv.second, e, why)) return false;
		}
		l = cur;
		return true;
	}
	static void merge_expire(ExpireSpec &into, const ExpireSpec &e)
	{
		if (e.kind != ExpireSpec::NONE) { into.kind = e.kind; into.secs = e.secs; into.at = e.at; }
		if (e.renew > 0) into.renew = e.renew;
		if (!e.text.empty()) into.text += (into.text.empty() ? "" : " ") + e.text;
	}
	// The expiry for a file at path p (relative to the folder): the last .signum-priority line matching it that sets an
	// expiry, else the folder's. rule: where it is from. false = none (the class's lifetime).
	bool expiry(const std::string &p, ExpireSpec &e, std::string *rule = nullptr) const
	{
		const ExpRule *hit = nullptr;
		for (const ExpRule &r : exp_rules) if (ignored(p, {r.pattern})) hit = &r;
		if (hit) {
			e = hit->e;
			if (rule) *rule = ".signum-priority line " + std::to_string(hit->line) + " (" + hit->pattern + ")";
			return true;
		}
		if (folder_expire.set()) { e = folder_expire; if (rule) *rule = ".signum-priority (the folder)"; return true; }
		return false;
	}
	// A renew rule's pattern for p ("" = none): every file it matches replaces the one before (bulletin-* renew=7d)
	std::string renew_pattern(const std::string &p) const
	{
		const ExpRule *hit = nullptr;
		for (const ExpRule &r : exp_rules) if (ignored(p, {r.pattern})) hit = &r;
		return hit && hit->e.renew > 0 ? hit->pattern : std::string();
	}

	int klass(const std::string &p) const
	{
		if (p.compare(0, 12, ".signum/out/") == 0) {               // a bundle: its class is the first character of its name
			const size_t k = p.rfind('/');
			if (k + 2 < p.size() && p[k + 1] >= '0' && p[k + 1] <= '6' && p[k + 2] == '-') return p[k + 1] - '0';
		}
		if (p.compare(0, 8, ".signum/") == 0) return 1;            // the network's own control files
		auto m = marks.find(p);
		if (m != marks.end()) return m->second;
		int c = -1;
		for (auto &r : prio_rules) if (ignored(p, {r.first})) c = r.second;   // the last match wins (as gitignore)
		if (c >= 0) return c;
		return folder_class >= 0 ? folder_class : 4;
	}

	// The speed: this link's measured rate when there is one, else the last links with the peer, else assumed.
	void choose_rate(double link_rate)
	{
		if (link_rate > 0) { rate = link_rate; rate_src = "measured on this link"; return; }
		if (peer_rate > 0) {
			rate = peer_rate;
			char b[64] = "";
			if (peer_rate_at > 0) { time_t t = time_t(peer_rate_at); struct tm g; gmtime_r(&t, &g); std::strftime(b, sizeof b, " (%Y-%m-%d)", &g); }
			rate_src = std::string("measured on the last links with this station") + b;
			return;
		}
		rate = lim.assumed_rate;
		rate_src = "assumed (no link with this station measured yet)";
	}
	// A link's measured rate (bytes/s): smoothed into the peer's.
	void record_rate(double r, double when)
	{
		if (!(r > 0)) return;
		peer_rate = peer_rate > 0 ? 0.5 * peer_rate + 0.5 * r : r;
		peer_rate_at = when;
	}

	// Every changed file (not what both stations already agree on) gets its outcome. scan: the folder now;
	// live: path -> the hash both stations last agreed on; skipped: what the scan left out by a rule.
	void evaluate(const std::map<std::string, FileInfo> &scan, const std::map<std::string, std::string> &live, const std::vector<Folder::Skipped> &skipped)
	{
		files.clear();
		queue_s = 0;
		queue_bytes = 0;
		const double r = rate > 0 ? rate : lim.assumed_rate;
		std::set<std::string> held_now;
		for (const auto &kv : scan) {
			const std::string &p = kv.first;
			const FileInfo &fi = kv.second;
			if (fi.hash == DIR_HASH) continue;
			auto b = live.find(p);
			if (b != live.end() && b->second == fi.hash) continue;    // nothing new to offer
			FileCheck c;
			c.path = p;
			c.hash = fi.hash;
			c.size = fi.size;
			c.klass = klass(p);
			c.image = radio_copy_can(p);
			c.est = fi.size;
			c.airtime = air(c.est, r);
			const bool ok_anyway = approved.count(p) && approved.at(p) == fi.hash;
			const bool keep = kept.count(p) && kept.at(p) == fi.hash;
			if (fi.size > lim.hard_cap) {
				c.out = Outcome::HELD;
				c.code = "cap";
				c.reason = "held: " + fmt_bytes(double(fi.size)) + " is over this link's " + fmt_bytes(double(lim.hard_cap)) + " limit per file (would take about " + fmt_dur(c.airtime) + ")";
			} else if (is_video(p)) {
				c.out = Outcome::HELD;
				c.code = "type";
				c.reason = "held: a video does not go by radio as it is (" + fmt_bytes(double(fi.size)) + ", about " + fmt_dur(c.airtime) + ")";
			} else if (c.airtime > lim.airtime_s) {
				// over the airtime limit as it is: what would it be compressed (the sync compresses what it sends)?
				c.est = estimate(p, fi);
				c.airtime = air(c.est, r);
				if (c.airtime > lim.airtime_s) {
					c.out = Outcome::WAITING;
					c.code = "airtime";
					c.reason = "waits for a faster link: about " + fmt_dur(c.airtime) + " at the present speed (limit " + fmt_dur(lim.airtime_s) + ")";
				}
			}
			if (c.out != Outcome::SEND && ok_anyway) {
				c.out = Outcome::SEND;
				c.code = "approved";
				c.decided = "send_anyway";
				c.reason = "sent anyway (your decision): about " + fmt_dur(c.airtime) + " of airtime";
			}
			if (c.out == Outcome::HELD && keep) c.decided = "leave_held";
			if (c.out == Outcome::WAITING || c.out == Outcome::HELD) {
				held_now.insert(p);
				if (!(announced.count(p) && announced.at(p) == fi.hash)) { c.first = c.decided.empty(); announced[p] = fi.hash; }
			}
			if (c.out == Outcome::SEND || c.out == Outcome::WAITING) { queue_s += c.airtime; queue_bytes += c.est; }
			files.push_back(c);
		}
		for (const Folder::Skipped &s : skipped) {
			FileCheck c;
			c.path = s.path;
			c.size = s.size;
			c.out = Outcome::IGNORED;
			c.code = "rule";
			c.rule = s.rule;
			c.rule_src = "?";
			for (const Rule &ru : ignore_rules) if (ru.pattern == s.rule) { c.rule_src = ru.line ? ru.src + " line " + std::to_string(ru.line) : ru.src; break; }
			c.reason = std::string("ignored") + (s.size < 0 ? " (a folder, with everything in it)" : "") + " by the rule " + s.rule + " (" + c.rule_src + ")";
			files.push_back(c);
		}
		// forget decisions about versions that are gone (the file changed, was sent, or was removed)
		prune(approved, scan);
		prune(kept, scan);
		for (auto it = announced.begin(); it != announced.end();) it = held_now.count(it->first) ? std::next(it) : announced.erase(it);
		if (est_cache.size() > 400) est_cache.clear();
	}

	// Leave the held and waiting files out of what this station offers: a new file is not listed at all, a file the
	// stations agreed on before is listed at that agreed version (the other side sees no change).
	void apply(std::map<std::string, FileInfo> &local, const std::map<std::string, std::string> &live) const
	{
		for (const FileCheck &c : files) {
			if (c.out != Outcome::WAITING && c.out != Outcome::HELD) continue;
			auto b = live.find(c.path);
			if (b != live.end()) local[c.path] = FileInfo{b->second, 0, 0.0};
			else local.erase(c.path);
		}
	}

	const FileCheck *held(const std::string &p) const
	{
		for (const FileCheck &c : files) if (c.path == p && (c.out == Outcome::WAITING || c.out == Outcome::HELD)) return &c;
		return nullptr;
	}

	int count(Outcome o) const { int n = 0; for (const FileCheck &c : files) n += c.out == o; return n; }

	// The other station's view, in the HELLO (an extra field: hf-sync and older Signums ignore it):
	// [[path, size, code], ...] for the first 20, and how many in all.
	std::string hello_held(int &n) const
	{
		std::string j = "[";
		n = 0;
		for (const FileCheck &c : files) {
			if (c.out != Outcome::WAITING && c.out != Outcome::HELD) continue;
			if (n++ < 20) j += (j.size() > 1 ? "," : "") + std::string("[") + jsonm::quote(c.path) + "," + std::to_string(c.size) + "," + jsonm::quote(c.code) + "]";
		}
		return j + "]";
	}

	// One line for the end of a sync and the log: "2 files not sent: IMG_1234.HEIC 9.8 MB held (...); ..." ("" = none).
	std::string summary() const
	{
		std::string s;
		int n = 0;
		for (const FileCheck &c : files) {
			if (c.out != Outcome::WAITING && c.out != Outcome::HELD) continue;
			if (n < 8) s += (n ? "; " : "") + c.path + " " + fmt_bytes(double(c.size)) + " " + (c.out == Outcome::HELD ? (c.code == "type" ? "held (video)" : "held (over the size limit, about " + fmt_dur(c.airtime) + ")") : "waiting (about " + fmt_dur(c.airtime) + " at the present speed)");
			n++;
		}
		if (!n) return "";
		if (n > 8) s += "; and " + std::to_string(n - 8) + " more";
		return std::to_string(n) + (n == 1 ? " file" : " files") + " not sent: " + s;
	}

	std::string report_json(const std::string &peer) const
	{
		std::string j = (peer.empty() ? std::string("{") : "{\"peer\":" + jsonm::quote(peer) + ",") + "\"transport\":" + jsonm::quote(transport) + ",\"policy\":" + jsonm::quote(eff_policy()) +
		                ",\"policy_set\":" + jsonm::quote(policy) + ",\"policy_file\":" + jsonm::quote(file_policy);
		char b[256];
		std::snprintf(b, sizeof b, ",\"rate\":%.1f,\"airtime_limit_s\":%.0f,\"hard_cap\":%lld,\"daily_s\":%.0f,\"queue_s\":%.0f,\"queue_bytes\":%lld,\"over_budget\":%s",
		              rate, lim.airtime_s, (long long)lim.hard_cap, lim.daily_s, queue_s, (long long)queue_bytes, queue_s > lim.daily_s ? "true" : "false");
		j += b;
		j += ",\"rate_src\":" + jsonm::quote(rate_src) + ",\"copy_outputs\":" + jsonm::quote(radio_copy_outputs());
		j += ",\"budget_note\":" + jsonm::quote(queue_s > lim.daily_s ? "about " + fmt_dur(queue_s) + " of airtime queued for this station: more than the day's budget of " + fmt_dur(lim.daily_s) : std::string());
		j += ",\"counts\":{\"send\":" + std::to_string(count(Outcome::SEND)) + ",\"waiting\":" + std::to_string(count(Outcome::WAITING)) +
		     ",\"held\":" + std::to_string(count(Outcome::HELD)) + ",\"ignored\":" + std::to_string(count(Outcome::IGNORED)) + "}";
		j += ",\"summary\":" + jsonm::quote(summary()) + ",\"notes\":[";
		for (size_t i = 0; i < notes.size(); i++) j += (i ? "," : "") + jsonm::quote(notes[i]);
		j += "],\"files\":[";
		bool f = true;
		for (const FileCheck &c : files) {
			std::snprintf(b, sizeof b, ",\"size\":%lld,\"est\":%lld,\"airtime\":%.0f,\"class\":%d", (long long)c.size, (long long)c.est, c.airtime, c.klass);
			j += (f ? "" : ",") + std::string("{\"path\":") + jsonm::quote(c.path) + ",\"outcome\":\"" + outcome_name(c.out) + "\",\"code\":" + jsonm::quote(c.code) + b +
			     ",\"marked\":" + (marks.count(c.path) ? "true" : "false") + ",\"reason\":" + jsonm::quote(c.reason) + ",\"rule\":" + jsonm::quote(c.rule) +
			     ",\"decided\":" + jsonm::quote(c.decided) + ",\"image\":" + (c.image && eff_policy() != "strict" && c.out != Outcome::IGNORED ? "true" : "false") + "}";
			f = false;
		}
		return j + "]}";
	}

	// The operator's decisions (the Sync tab / API): {"action": ..., "path": ..., ...}. "" = done, else why not.
	//   send_anyway {path, confirm:true}   leave_held {path}   cancel {path} (withdraw either)
	//   ignore_file {path}   ignore_pattern {pattern}   (append to the folder's .signumignore)
	//   priority {path, class: 0|3|4|5, or -1 to clear}   policy {policy: ask|strict|auto|""}
	std::string action(const jsonm::Value &v)
	{
		const std::string a = v.str("action"), p = v.str("path");
		auto cur = [&]() -> const FileCheck * { for (const FileCheck &c : files) if (c.path == p) return &c; return nullptr; };
		if (a == "send_anyway" || a == "leave_held") {
			const FileCheck *c = cur();
			if (!c || c->hash.empty()) return "no changed file " + p + " in this folder";
			if (a == "send_anyway") {
				if (!(v.get("confirm") && v.get("confirm")->b)) return "confirm: " + p + " takes about " + fmt_dur(c->airtime) + " of airtime at the present speed";
				approved[p] = c->hash;
				kept.erase(p);
			} else { kept[p] = c->hash; approved.erase(p); }
			return "";
		}
		if (a == "cancel") { approved.erase(p); kept.erase(p); return ""; }
		if (a == "ignore_file" || a == "ignore_pattern") {
			std::string line;
			if (a == "ignore_file") {
				if (p.empty() || !safe_relpath(p)) return "not a path in this folder";
				line = "/" + fn_escape(p);
			} else {
				line = trim(v.str("pattern"));
				std::string pat, why;
				if (line.empty() || line.find('\n') != std::string::npos) return "no pattern";
				if (!gitignore_to_fnmatch(line, pat, why)) return why;
			}
			std::string s;
			LimitsStore::slurp(folder + "/.signumignore", s);
			for (const std::string &l : lines(s)) if (trim(l) == line) return "";   // there already
			if (!s.empty() && s.back() != '\n') s += "\n";
			if (s.empty()) s = "# files this folder never syncs (gitignore style; docs/md/sync.md)\n";
			s += line + "\n";
			if (!LimitsStore::write_file(folder + "/.signumignore", s)) return "cannot write .signumignore";
			return "";
		}
		if (a == "priority") {
			if (p.empty()) return "no path";
			const int c = int(v.num("class", -1));
			if (c < 0) { marks.erase(p); return ""; }
			int k = 0;
			std::string why;
			if (!parse_class(std::to_string(c), k, why)) return why;
			marks[p] = k;
			return "";
		}
		if (a == "radio_copy") {
			last_result.clear();
			const FileCheck *c = cur();
			if (!c || c->hash.empty()) return "no changed file " + p + " in this folder";
			if (eff_policy() == "strict") return "this folder's policy is strict: no copies are offered";
			int px = int(v.num("px", 0));
			if (px <= 0) px = 640;
			int q = int(v.num("quality", 0));
			if (q <= 0) q = 60;
			const std::string fmt = v.str("format").empty() ? "jpeg" : v.str("format");
			const bool make = v.get("confirm") && v.get("confirm")->b;   // without: a preview (nothing written)
			return radio_copy(*c, std::clamp(px, 320, 1280), fmt, std::clamp(q, 20, 90), make);
		}
		if (a == "policy") {
			const std::string pol = v.str("policy");
			if (!pol.empty() && pol != "ask" && pol != "strict" && pol != "auto") return "policy: ask, strict or auto";
			policy = pol;
			return "";
		}
		return "unknown action " + a;
	}

	// A radio-sized copy of a held or waiting photo (radio_copy.hpp) beside it, as NAME.radio.jpg: all metadata
	// gone, the original untouched and left held (its reminders stop). make false: a preview only (last_result
	// says the size and airtime). A file of the copy's name that this station did not make is never replaced.
	std::string radio_copy(const FileCheck &c, int px, const std::string &fmt, int quality, bool make)
	{
		if (!radio_copy_can(c.path)) return radio_copy_inputs().empty() ? "this Signum was built without image support (./configure --enable-images)" : "not an image this Signum can copy (" + radio_copy_inputs() + ")";
		std::string data;
		if (!LimitsStore::slurp(folder + "/" + c.path, data)) return "cannot read " + c.path;
		const RadioCopy r = make_radio_copy(data, px, fmt, quality);
		if (!r.ok) return r.err;
		const std::string name = radio_copy_name(c.path, r.fmt), full = folder + "/" + name;
		std::string old;
		const bool exists = LimitsStore::slurp(full, old);
		const bool ours = exists && copies.count(name) && copies.at(name) == data_hash(old);
		char b[400];
		std::snprintf(b, sizeof b, ",\"bytes\":%zu,\"w\":%d,\"h\":%d,\"src_w\":%d,\"src_h\":%d,\"px\":%d,\"quality\":%d,\"airtime\":%.0f,\"exists\":%s",
		              r.data.size(), r.w, r.h, r.src_w, r.src_h, px, quality, air(int64_t(r.data.size()), rate > 0 ? rate : lim.assumed_rate),
		              exists ? (ours ? "\"ours\"" : "true") : "false");
		auto result = [&](bool made) { last_result = "{\"path\":" + jsonm::quote(c.path) + ",\"copy\":" + jsonm::quote(name) + ",\"format\":" + jsonm::quote(r.fmt) + b + ",\"made\":" + (made ? "true" : "false") + "}"; };
		result(false);
		if (!make) return "";
		if (exists && !ours) return name + " exists already and is not a copy made here: rename or remove it first";
		if (!LimitsStore::write_file(full, r.data)) return "cannot write " + name;
		copies[name] = data_hash(r.data);
		kept[c.path] = c.hash;          // the original stays held; the copy goes in its place
		approved.erase(c.path);
		result(true);
		return "";
	}

	// The folder policy "auto": a radio copy (640 px JPEG) of every held or waiting photo that has none and no
	// decision yet, reported in the notes. The number made (the caller scans again when > 0).
	int auto_copies()
	{
		if (eff_policy() != "auto" || radio_copy_inputs().empty()) return 0;
		int n = 0;
		const std::vector<FileCheck> fs = files;
		for (const FileCheck &c : fs) {
			if ((c.out != Outcome::HELD && c.out != Outcome::WAITING) || !c.image || !c.decided.empty()) continue;
			if (::access((folder + "/" + radio_copy_name(c.path, "jpeg")).c_str(), F_OK) == 0) continue;
			const std::string e = radio_copy(c, 640, "jpeg", 60, true);
			if (e.empty()) { n++; notes.push_back("made a radio copy of " + c.path + ": " + radio_copy_name(c.path, "jpeg") + " (policy auto)"); }
			else notes.push_back("no radio copy of " + c.path + ": " + e);
		}
		return n;
	}

	static std::vector<std::string> lines(const std::string &s)
	{
		std::vector<std::string> v;
		size_t a = 0;
		while (a < s.size()) {
			size_t e = s.find('\n', a);
			if (e == std::string::npos) e = s.size();
			v.push_back(s.substr(a, e - a));
			a = e + 1;
		}
		return v;
	}
	static std::string trim(const std::string &s)
	{
		size_t a = 0, e = s.size();
		while (a < e && std::isspace((unsigned char)s[a])) a++;
		while (e > a && std::isspace((unsigned char)s[e - 1])) e--;
		return s.substr(a, e - a);
	}

private:
	// bytes on the air for n file bytes: the frames' overhead (a FILE and FEND, ~10 bytes a 1 kB DATA frame)
	static double air(int64_t n, double r) { return (double(n) * 1.012 + 200.0) / (r > 0 ? r : 1); }

	// What the sync would send for this file, compressed with the methods it uses (cached by content hash).
	int64_t estimate(const std::string &p, const FileInfo &fi)
	{
		auto it = est_cache.find(fi.hash);
		if (it != est_cache.end()) return it->second;
		std::string data;
		FILE *f = std::fopen((folder + "/" + p).c_str(), "rb");
		if (!f) return fi.size;
		char b[1 << 16];
		size_t n;
		while ((n = std::fread(b, 1, sizeof b, f)) > 0) data.append(b, n);
		std::fclose(f);
		std::string m, pay;
		compress(data, methods, m, pay);
		const int64_t e = std::min<int64_t>(fi.size, int64_t(pay.size()));
		est_cache[fi.hash] = e;
		return e;
	}
	static void prune(std::map<std::string, std::string> &m, const std::map<std::string, FileInfo> &scan)
	{
		for (auto it = m.begin(); it != m.end();) {
			auto s = scan.find(it->first);
			it = (s == scan.end() || s->second.hash != it->second) ? m.erase(it) : std::next(it);
		}
	}
};

}  // namespace hfsync
