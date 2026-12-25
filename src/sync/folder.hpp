// folder.hpp: the local side — scanning a station's folder (files + directories, hashed), safe paths, atomic
// writes, and the stored per-peer "last synced" state (hf_sync/folder.py). Per-peer: ROOT/<PEER>/ is the
// folder, ROOT/.hf-sync/<PEER>/ its state and cache.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "merge.hpp"                     // FileInfo, DIR_HASH, json_float
#include "sha256.hpp"
#include "../util/json_mini.hpp"

#include "../os_compat.hpp"
#include "winnames.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hfsync {

inline const char *STATE_DIR = ".hf-sync";
inline const char *TMP_PREFIX = ".~hf-sync-";

inline double now_s()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return double(ts.tv_sec) + double(ts.tv_nsec) / 1e9;
}

bool ignored(const std::string &p, const std::vector<std::string> &patterns);   // folder.cpp
std::string ignored_by(const std::string &p, const std::vector<std::string> &patterns);   // the pattern that matched

// SHA-256 of a file's contents, first 128 bits (32 hex). "" on error.
inline std::string file_hash(const std::string &path)
{
	FILE *f = os::fopen_utf8(path, "rb");
	if (!f) return "";
	Sha256 s;
	char b[1 << 20];
	size_t n;
	while ((n = std::fread(b, 1, sizeof b, f)) > 0) s.update(b, n);
	std::fclose(f);
	return s.hex().substr(0, 32);
}

// A relative path the other side may name: relative, '/'-separated, no '.'/'..'/empty parts, no NUL or '\',
// not inside the state dir or a temporary name.
inline bool safe_relpath(const std::string &p)
{
	if (p.empty() || p.size() > 1024 || p[0] == '/' || p.find('\0') != std::string::npos || p.find('\\') != std::string::npos) return false;
	size_t s = 0;
	bool first = true;
	for (size_t i = 0; i <= p.size(); i++) {
		if (i == p.size() || p[i] == '/') {
			const std::string part = p.substr(s, i - s);
			if (part.empty() || part == "." || part == "..") return false;
			if (first && part == STATE_DIR) return false;
			if (part.compare(0, std::string(TMP_PREFIX).size(), TMP_PREFIX) == 0) return false;
			s = i + 1;
			first = false;
		}
	}
	return true;
}

class Folder {
public:
	std::string path;
	std::vector<std::string> ignore;
	// What the last scan left out by an ignore pattern (never silently: the sync checks list it). A directory is
	// one entry (size -1); its contents are not walked. The sync's own temporary files are not listed.
	struct Skipped { std::string path, rule; int64_t size = 0; };
	std::vector<Skipped> skipped;
	// Why the last write or delete failed ("" = it did not): a file another program holds open (Windows), or not
	std::string why;

	Folder(std::string p, std::vector<std::string> ig = {}) : path(std::move(p))
	{
		ignore.push_back(std::string(TMP_PREFIX) + "*");
		for (auto &x : ig) ignore.push_back(x);
		if (os::is_windows) setup_names();
	}

	// The path of a file of this folder on the disk. On Windows its name is the translated one (winnames.hpp).
	std::string full(const std::string &rel) const
	{
		if (!os::is_windows) return path + "/" + rel;
		return path + "/" + const_cast<Folder *>(this)->names_.to_disk(rel, false);
	}

	// Every regular file and directory, any depth (symlinks/special left out). cache: rel -> [size, mtime_ns,
	// hash] to skip rehashing unchanged files (updated in place).
	std::map<std::string, FileInfo> scan(std::map<std::string, std::array<std::string, 3>> *cache = nullptr)
	{
		std::map<std::string, FileInfo> out;
		std::map<std::string, std::array<std::string, 3>> nc;
		skipped.clear();
		walk("", "", out, cache, nc);
		if (cache) *cache = nc;
		if (os::is_windows && !names_.map.m.empty()) {   // a collision name whose file is gone is forgotten
			names_.map.prune([this](const std::string &disk) { return os::path_exists(path + "/" + disk); });
			names_.map.save();
		}
		return out;
	}

	// The file's hash on disk now; "" = no such file; "dir" = a directory.
	std::string current_hash(const std::string &rel) const
	{
		const os::FileStat st = os::stat_file(full(rel));
		if (!st.exists) return "";
		if (st.is_dir) return DIR_HASH;
		if (!st.is_file) return "not-a-file";
		return file_hash(full(rel));
	}

	void mkdir_rel(const std::string &rel) { mkpath(full_create(rel)); }
	bool rmdir_rel(const std::string &rel) const { return os::remove_dir(full(rel)); }

	// The file deleted. false only when it is still there and cannot be removed now (Windows: another program has it
	// open: the sync tries again at its next run, and says so); a file that was not there is deleted.
	bool remove_rel(const std::string &rel)
	{
		why.clear();
		bool busy = false;
		if (os::remove_file(full(rel), &busy) || !busy) return true;
		why = rel + " is open in another program: it is deleted at a later sync, once that program lets go";
		winnames::notice(why);
		return false;
	}

	// Write through a temp file in the same directory, fsync, rename over the old one (atomic).
	bool write_atomic(const std::string &rel, const std::string &data, std::optional<double> mtime)
	{
		why.clear();
		const std::string f = full_create(rel);
		const std::string d = f.substr(0, f.rfind('/'));
		mkpath(d);
		const std::string tmp = d + "/" + TMP_PREFIX + std::to_string(::getpid()) + "-" + std::to_string(::time(nullptr));
		FILE *fp = os::fopen_utf8(tmp, "wb");
		if (!fp) { why = "cannot write " + rel + " (" + std::strerror(errno) + ")"; return false; }
		std::fwrite(data.data(), 1, data.size(), fp);
		std::fflush(fp);
		::fsync(::fileno(fp));
		std::fclose(fp);
		if (mtime) {
			const double sec = std::floor(*mtime);
			os::set_mtime(tmp, int64_t(sec) * 1000000000LL + int64_t((*mtime - sec) * 1e9));
		}
		bool busy = false;
		if (!os::replace_file(tmp, f, &busy)) {
			os::remove_file(tmp);
			if (busy) {
				why = rel + " is open in another program and cannot be replaced now: it is tried again at the next sync";
				winnames::notice(why);
			} else why = "cannot replace " + rel + " (" + std::strerror(errno) + ")";
			return false;
		}
		return true;
	}

	bool rename_rel(const std::string &rel, const std::string &new_rel)
	{
		const std::string dst = full_create(new_rel);
		mkpath(dst.substr(0, dst.rfind('/')));
		if (os::path_exists(dst)) return false;
		return os::replace_file(full(rel), dst);
	}

	bool read_rel(const std::string &rel, std::string &out) const
	{
		FILE *f = os::fopen_utf8(full(rel), "rb");
		if (!f) return false;
		out.clear();
		char b[1 << 16];
		size_t n;
		while ((n = std::fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
		std::fclose(f);
		return true;
	}

	static void mkpath(const std::string &p)
	{
		std::string cur;
		for (size_t i = 0; i <= p.size(); i++) {
			if (i == p.size() || p[i] == '/') {
				if (!cur.empty() && cur != "." && !(cur.size() == 2 && cur[1] == ':')) os::make_dir(cur);
				if (i < p.size()) cur.push_back('/');
			}
			else cur.push_back(p[i]);
		}
	}

private:
	winnames::Mapper names_;

	// the disk path of a file about to be made (a name that collides is settled here)
	std::string full_create(const std::string &rel)
	{
		if (!os::is_windows) return path + "/" + rel;
		return path + "/" + names_.to_disk(rel, true);
	}

	void setup_names()
	{
		winnames::fold_hook() = os::fold_case;
		const size_t sl = path.rfind('/');
		const std::string root = sl == std::string::npos ? std::string(".") : path.substr(0, sl);
		const std::string base = sl == std::string::npos ? path : path.substr(sl + 1);
		names_.map.file = root + "/" + STATE_DIR + "/winnames/" + (base.empty() ? "root" : base) + ".json";
		names_.map.mkdirs = [](const std::string &d) { mkpath(d); };
		names_.map.load();
		names_.list = [this](const std::string &dir, std::vector<std::string> &v) { return os::list_dir(dir.empty() ? path : path + "/" + dir, v); };
	}

	void note_skip(const std::string &rel, int64_t size)
	{
		const std::string r = ignored_by(rel, ignore);
		if (r == std::string(TMP_PREFIX) + "*") return;   // the sync's own temporary files
		skipped.push_back(Skipped{rel, r, size});
	}

	// reldir: the real name of the folder walked, diskdir: where it is on the disk (the same, but on Windows)
	void walk(const std::string &reldir, const std::string &diskdir, std::map<std::string, FileInfo> &out,
	          std::map<std::string, std::array<std::string, 3>> *cache, std::map<std::string, std::array<std::string, 3>> &nc)
	{
		const std::string dirpath = diskdir.empty() ? path : path + "/" + diskdir;
		std::vector<std::pair<std::string, std::string>> ents;   // (disk name, real name)
		if (os::is_windows) names_.entries(diskdir, ents);
		else {
			std::vector<std::string> names;
			if (!os::list_dir(dirpath, names)) return;
			for (std::string &n : names) ents.emplace_back(n, n);
		}
		std::sort(ents.begin(), ents.end(), [](const std::pair<std::string, std::string> &a, const std::pair<std::string, std::string> &b) { return a.second < b.second; });
		for (const auto &en : ents) {
			const std::string &nm = en.second;
			const std::string rel = reldir.empty() ? nm : reldir + "/" + nm;
			const std::string dnm = diskdir.empty() ? en.first : diskdir + "/" + en.first;
			const std::string f = dirpath + "/" + en.first;
			const os::FileStat st = os::stat_file(f);
			if (!st.exists || st.is_link) continue;
			if (st.is_dir) {
				if (ignored(rel, ignore)) { note_skip(rel, -1); continue; }
				if (!safe_relpath(rel)) continue;
				out[rel] = FileInfo{DIR_HASH, 0, 0.0};
				walk(rel, dnm, out, cache, nc);
			} else if (st.is_file) {
				if (ignored(rel, ignore)) { note_skip(rel, st.size); continue; }
				if (!safe_relpath(rel)) continue;
				const int64_t size = st.size;
				const long long mtns = (long long)st.mtime_ns;
				std::string h;
				if (cache) { auto it = cache->find(rel); if (it != cache->end() && it->second[0] == std::to_string(size) && it->second[1] == std::to_string(mtns)) h = it->second[2]; }
				if (h.empty()) { h = file_hash(f); if (h.empty()) continue; }
				nc[rel] = {std::to_string(size), std::to_string(mtns), h};
				double mt = double(st.mtime_ns / 1000000000LL) + double(st.mtime_ns % 1000000000LL) / 1e9;
				mt = std::round(mt * 1000.0) / 1000.0;      // round to 3 decimals (as the manifest carries it)
				out[rel] = FileInfo{h, size, mt};
			}
		}
	}
};

// Per-peer stored state: session number and base (path -> (hash|none, session)).
class State {
public:
	std::string dir, peer;
	int session = 0;
	std::map<std::string, std::pair<std::optional<std::string>, int>> base;
	std::map<std::string, std::array<std::string, 3>> scan_cache;   // path -> [size, mtime_ns, hash]

	State(std::string d, std::string p) : dir(std::move(d)), peer(std::move(p)) { load(); }

	std::string file() const { return dir + "/state.json"; }

	void load()
	{
		FILE *f = std::fopen(file().c_str(), "r");
		if (!f) return;
		std::string s;
		char b[1 << 16];
		size_t n;
		while ((n = std::fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
		std::fclose(f);
		jsonm::Value v;
		if (!jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) return;
		session = int(v.num("session", 0));
		if (const jsonm::Value *bs = v.get("base"))
			for (auto &kv : bs->o) {
				std::optional<std::string> h;
				if (kv.second.a.size() >= 1 && kv.second.a[0].kind == jsonm::Value::STR) h = kv.second.a[0].s;
				const int sess = kv.second.a.size() >= 2 ? int(kv.second.a[1].n) : 0;
				base[kv.first] = {h, sess};
			}
		if (const jsonm::Value *c = v.get("cache"))
			for (auto &kv : c->o)
				if (kv.second.a.size() >= 3)
					scan_cache[kv.first] = {num_or_str(kv.second.a[0]), num_or_str(kv.second.a[1]), kv.second.a[2].s};
	}

	void save()
	{
		Folder::mkpath(dir);
		std::string j = "{\"format\":1,\"peer\":" + jsonm::quote(peer) + ",\"session\":" + std::to_string(session) + ",\"base\":{";
		bool first = true;
		for (auto &kv : base) {
			j += (first ? "" : ",") + jsonm::quote(kv.first) + ":[" + (kv.second.first ? jsonm::quote(*kv.second.first) : "null") + "," + std::to_string(kv.second.second) + "]";
			first = false;
		}
		j += "},\"cache\":{";
		first = true;
		for (auto &kv : scan_cache) { j += (first ? "" : ",") + jsonm::quote(kv.first) + ":[" + kv.second[0] + "," + kv.second[1] + "," + jsonm::quote(kv.second[2]) + "]"; first = false; }
		j += "}}";
		const std::string tmp = file() + ".tmp";
		FILE *f = std::fopen(tmp.c_str(), "w");
		if (!f) return;
		std::fwrite(j.data(), 1, j.size(), f);
		std::fflush(f);
		::fsync(::fileno(f));
		std::fclose(f);
		os::rename(tmp.c_str(), file().c_str());
	}

	std::optional<std::string> base_hash(const std::string &p) const
	{
		auto it = base.find(p);
		return it == base.end() ? std::nullopt : it->second.first;
	}
	void set_base(const std::string &p, const std::optional<std::string> &h, int sess) { base[p] = {h, sess}; }

	std::map<std::string, std::string> live_base() const
	{
		std::map<std::string, std::string> out;
		for (auto &kv : base) if (kv.second.first) out[kv.first] = *kv.second.first;
		return out;
	}
	std::string digest() const { return base_digest(live_base()); }

private:
	static std::string num_or_str(const jsonm::Value &v) { if (v.kind == jsonm::Value::STR) return v.s; char b[32]; std::snprintf(b, sizeof b, "%.0f", v.n); return b; }
};

}  // namespace hfsync
