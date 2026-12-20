// cache.hpp: the sync content cache (hf_sync/cache.py) — file contents by hash, kept beside the synced folder
// (never inside it), so content this station has had before (a move, rename, revert, restore, or a delta base)
// never crosses the link again. Layout dir/<hash[:2]>/<hash>, matching hf-sync so a dir can be shared. Local
// storage, not interop-sensitive (each station has its own); content is always hash-verified before use.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "sha256.hpp"
#include "../util/json_mini.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <linux/fs.h>
#endif
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hfsync {

class Cache {
public:
	Cache(std::string dir, int64_t max_bytes = (1 << 30), double days = 30.0, bool enabled = true)
	    : dir_(std::move(dir)), max_bytes_(max_bytes), days_(days), enabled_(enabled)
	{
		if (!enabled_) return;
		FILE *f = std::fopen(meta().c_str(), "r");
		if (f) {
			std::string s;
			char b[4096];
			size_t n;
			while ((n = std::fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
			std::fclose(f);
			jsonm::Value v;
			if (jsonm::parse(s, v) && v.kind == jsonm::Value::OBJ) for (auto &kv : v.o) used_[kv.first] = kv.second.n;
		}
	}
	~Cache() { save(); }

	bool valid_hash(const std::string &h) const
	{
		if (h.size() != 32) return false;
		for (char c : h) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
		return true;
	}
	std::string path(const std::string &h) const { return dir_ + "/" + h.substr(0, 2) + "/" + h; }
	bool has(const std::string &h) const { return enabled_ && valid_hash(h) && access(path(h).c_str(), F_OK) == 0; }

	std::optional<std::string> get(const std::string &h)
	{
		if (!has(h)) return std::nullopt;
		std::string data;
		if (!read_file(path(h), data)) return std::nullopt;
		if (data_hash(data) != h) { remove(h); return std::nullopt; }
		touch(h);
		return data;
	}

	void add_bytes(const std::string &h, const std::string &data)
	{
		if (!enabled_ || !valid_hash(h) || has(h)) { if (has(h)) touch(h); return; }
		const std::string dst = path(h);
		mkpath(dir_ + "/" + h.substr(0, 2));
		const std::string tmp = dst + ".tmp" + std::to_string(::getpid());
		FILE *f = std::fopen(tmp.c_str(), "wb");
		if (!f) return;
		std::fwrite(data.data(), 1, data.size(), f);
		std::fflush(f);
		::fsync(::fileno(f));
		std::fclose(f);
		if (std::rename(tmp.c_str(), dst.c_str()) != 0) ::unlink(tmp.c_str());
		touch(h);
	}

	// Keep a file by content hash, if it still has that hash: a copy-on-write clone where the file system can
	// (btrfs, XFS: no disk space until one of them changes), else a copy — like hf-sync's _clone_or_copy. Never a
	// hard link: an edit in place would change the cached version too.
	void add_file(const std::string &src, const std::string &h)
	{
		if (!enabled_ || !valid_hash(h) || has(h)) { if (has(h)) touch(h); return; }
		std::string data;
		if (!read_file(src, data) || data_hash(data) != h) return;
#ifdef FICLONE
		const std::string dst = path(h);
		mkpath(dir_ + "/" + h.substr(0, 2));
		const std::string tmp = dst + ".tmp" + std::to_string(::getpid());
		const int in = ::open(src.c_str(), O_RDONLY);
		if (in >= 0) {
			const int out = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
			bool ok = false;
			if (out >= 0) { ok = ::ioctl(out, FICLONE, in) == 0; ::close(out); }
			::close(in);
			std::string back;
			if (ok && read_file(tmp, back) && data_hash(back) == h && std::rename(tmp.c_str(), dst.c_str()) == 0) { touch(h); return; }
			::unlink(tmp.c_str());
		}
#endif
		add_bytes(h, data);
	}

	void save()
	{
		if (!enabled_ || !dirty_) return;
		mkpath(dir_);
		std::string j = "{";
		bool first = true;
		for (auto &kv : used_) {
			char b[32];
			std::snprintf(b, sizeof b, "%.0f", kv.second);
			j += (first ? "" : ",") + jsonm::quote(kv.first) + ":" + b;
			first = false;
		}
		j += "}";
		const std::string tmp = meta() + ".tmp";
		FILE *f = std::fopen(tmp.c_str(), "w");
		if (!f) return;
		std::fwrite(j.data(), 1, j.size(), f);
		std::fclose(f);
		std::rename(tmp.c_str(), meta().c_str());
		dirty_ = false;
	}

	// Apply the limits (days, then max_bytes LRU).
	void prune()
	{
		if (!enabled_) return;
		const double now = double(::time(nullptr));
		struct E { double used; std::string h; int64_t size; };
		std::vector<E> entries;
		DIR *d = ::opendir(dir_.c_str());
		if (d) {
			for (dirent *e; (e = ::readdir(d));) {
				if (e->d_name[0] == '.') continue;
				const std::string sub = dir_ + "/" + e->d_name;
				struct stat st;
				if (::stat(sub.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
				DIR *d2 = ::opendir(sub.c_str());
				if (!d2) continue;
				for (dirent *e2; (e2 = ::readdir(d2));) {
					if (e2->d_name[0] == '.') continue;
					struct stat s2;
					if (::stat((sub + "/" + e2->d_name).c_str(), &s2) != 0) continue;
					auto it = used_.find(e2->d_name);
					entries.push_back({it != used_.end() ? it->second : double(s2.st_mtime), e2->d_name, int64_t(s2.st_size)});
				}
				::closedir(d2);
			}
			::closedir(d);
		}
		std::vector<E> keep;
		for (auto &e : entries) { if (now - e.used > days_ * 86400) remove(e.h); else keep.push_back(e); }
		int64_t own = 0;
		for (auto &e : keep) own += e.size;
		std::sort(keep.begin(), keep.end(), [](const E &x, const E &y) { return x.used < y.used; });
		for (auto &e : keep) { if (own <= max_bytes_) break; remove(e.h); own -= e.size; }
		save();
	}

private:
	std::string dir_;
	int64_t max_bytes_;
	double days_;
	bool enabled_;
	std::map<std::string, double> used_;
	bool dirty_ = false;

	std::string meta() const { return dir_ + "/used.json"; }
	void touch(const std::string &h) { used_[h] = double(::time(nullptr)); dirty_ = true; }
	void remove(const std::string &h) { ::unlink(path(h).c_str()); used_.erase(h); dirty_ = true; }

	static bool read_file(const std::string &p, std::string &out)
	{
		FILE *f = std::fopen(p.c_str(), "rb");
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
			if (i == p.size() || p[i] == '/') { if (!cur.empty() && cur != ".") ::mkdir(cur.c_str(), 0755); if (i < p.size()) cur.push_back('/'); }
			else cur.push_back(p[i]);
		}
	}
};

}  // namespace hfsync
