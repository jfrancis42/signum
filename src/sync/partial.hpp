// partial.hpp: the receiver's partial transfers (hf_sync/transfer.py Partials), kept on disk so a dropped or
// stopped sync resumes where it stopped instead of sending the file again from the start.
//
// A transfer is named by the hash of its compressed bytes (the payload): <state>/partial/<payload hash>.part
// holds what has arrived, in order, and a .json beside it says which file it is ({"file": file hash, ...}). The
// next session's HELLO lists them ("partials": [{file, payload, have}]); a sender whose compressed bytes for that
// file have the same hash starts at `have`. The path is not part of the name, so a file moved or renamed between
// the two sessions still resumes. The receiver checks the whole payload's hash at the end as always, so a bad
// partial costs a resend, never a bad file. Partials older than 30 days are thrown away.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "folder.hpp"
#include "../util/json_mini.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <ctime>
#include <string>

namespace hfsync {

class Partials {
public:
	static constexpr int KEEP_DAYS = 30;
	std::string dir;

	~Partials() { close(); }

	static bool valid_id(const std::string &h)
	{
		if (h.size() != 32) return false;
		for (char c : h) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
		return true;
	}

	// [{"file":..,"payload":..,"have":n}, ...] for every partial kept (old or unreadable ones are removed)
	std::string held_json()
	{
		std::string j = "[";
		bool first = true;
		DIR *d = dir.empty() ? nullptr : ::opendir(dir.c_str());
		if (!d) return "[]";
		const time_t now = ::time(nullptr);
		for (dirent *e; (e = ::readdir(d));) {
			const std::string n = e->d_name;
			if (n.size() != 37 || n.compare(32, 5, ".json") != 0) continue;
			const std::string ph = n.substr(0, 32);
			if (!valid_id(ph)) continue;
			struct stat st;
			std::string meta;
			jsonm::Value m;
			if (::stat(part(ph).c_str(), &st) != 0 || !read_file(json(ph), meta) || !jsonm::parse(meta, m) || m.str("file").empty()) { drop(ph); continue; }
			if (now - st.st_mtime > time_t(KEEP_DAYS) * 86400) { drop(ph); continue; }
			if (st.st_size <= 0) continue;
			j += (first ? "" : ",") + std::string("{\"file\":") + jsonm::quote(m.str("file")) + ",\"payload\":" + jsonm::quote(ph) +
			     ",\"have\":" + std::to_string(int64_t(st.st_size)) + "}";
			first = false;
		}
		::closedir(d);
		return j + "]";
	}

	// Begin (start 0) or continue (start = what we said we hold) the transfer `ph`; `held` gets the bytes kept.
	bool open(const std::string &ph, const std::string &meta_json, int64_t start, std::string &held, std::string &err)
	{
		close();
		held.clear();
		if (!valid_id(ph)) { err = "bad transfer id"; return false; }
		Folder::mkpath(dir);
		std::string have_bytes;
		const bool exists = read_file(part(ph), have_bytes);
		if (start != 0 && (!exists || int64_t(have_bytes.size()) != start)) {
			err = "the sender resumes at " + std::to_string(start) + ", but " + std::to_string(exists ? have_bytes.size() : 0) + " bytes are held here";
			drop(ph);
			return false;
		}
		if (!write_file(json(ph), meta_json)) { err = "cannot write the partial transfer"; return false; }
		f_ = std::fopen(part(ph).c_str(), start == 0 ? "wb" : "ab");
		if (!f_) { err = "cannot write the partial transfer"; return false; }
		cur_ = ph;
		unsynced_ = 0;
		if (start) held.swap(have_bytes);
		return true;
	}

	void append(const std::string &data)
	{
		if (!f_) return;
		std::fwrite(data.data(), 1, data.size(), f_);
		std::fflush(f_);
		unsynced_ += data.size();
		if (unsynced_ >= 8192) { ::fsync(::fileno(f_)); unsynced_ = 0; }
	}

	void close()
	{
		if (f_) { std::fflush(f_); ::fsync(::fileno(f_)); std::fclose(f_); f_ = nullptr; }
		cur_.clear();
	}

	void drop(const std::string &ph)
	{
		if (ph == cur_) close();
		if (!valid_id(ph)) return;
		::unlink(part(ph).c_str());
		::unlink(json(ph).c_str());
	}

private:
	std::FILE *f_ = nullptr;
	std::string cur_;
	size_t unsynced_ = 0;

	std::string part(const std::string &ph) const { return dir + "/" + ph + ".part"; }
	std::string json(const std::string &ph) const { return dir + "/" + ph + ".json"; }

	static bool read_file(const std::string &p, std::string &out)
	{
		std::FILE *f = std::fopen(p.c_str(), "rb");
		if (!f) return false;
		out.clear();
		char b[1 << 16];
		size_t n;
		while ((n = std::fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
		std::fclose(f);
		return true;
	}
	static bool write_file(const std::string &p, const std::string &s)
	{
		std::FILE *f = std::fopen(p.c_str(), "wb");
		if (!f) return false;
		const bool ok = std::fwrite(s.data(), 1, s.size(), f) == s.size();
		return std::fclose(f) == 0 && ok;
	}
};

}  // namespace hfsync
