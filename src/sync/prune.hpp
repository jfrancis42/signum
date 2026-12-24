// prune.hpp: a plain mirrored folder's counterpart of a bundle's expiry (docs/md/sync.md "Pruning old files"). A
// folder's `.signum-sync` may say `prune = 30d`: every file in it older than that (its modification time, which sync
// carries to the other station) is deleted here. The other station has the same `.signum-sync` and prunes its copy too,
// and a sync carries a deletion either way (an hf-sync station's copy goes by that deletion), so the file goes at both
// ends. Never silent: every deletion is listed in the folder's `.signum-prune.signum-status` (local, never synced:
// `*.signum-status`) and told as an info event.
//
// Never pruned: the folder's own files (any name starting with '.': .signum/, .signum-sync, .signum-priority,
// .signum-dest, .signumignore), the outbox to/ and every .signum-dest folder (their files become bundles, with an
// expiry of their own: docs/md/bundles.md "Expiry"), status files, ignored files (not in the scan),
// directories (an emptied one stays).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "checks.hpp"
#include "folder.hpp"

#include <unistd.h>

#include <algorithm>
#include <ctime>
#include <map>
#include <string>
#include <vector>

namespace hfsync {

inline const char *PRUNE_STATUS = ".signum-prune.signum-status";

inline bool prune_candidate(const std::string &rel)
{
	if (rel.empty() || rel.compare(0, 3, "to/") == 0 || rel == "to") return false;
	size_t a = 0;
	for (;;) {   // no part of the path may start with '.'
		if (rel[a] == '.') return false;
		const size_t k = rel.find('/', a);
		if (k == std::string::npos) break;
		a = k + 1;
		if (a >= rel.size()) return false;
	}
	const std::string st = ".signum-status";
	return !(rel.size() >= st.size() && rel.compare(rel.size() - st.size(), st.size(), st) == 0);
}

// Deletes what is too old in `folder` (scan: the folder now, Folder::scan). The deleted paths, oldest first; each
// also appended to the folder's PRUNE_STATUS (the last 500 lines kept).
inline std::vector<std::string> prune_folder(const std::string &folder, int64_t prune_s, const std::map<std::string, FileInfo> &scan, double now)
{
	std::vector<std::string> gone;
	if (prune_s <= 0) return gone;
	std::vector<std::pair<double, std::string>> old;
	std::map<std::string, bool> dest;   // dir -> it, or a folder above it, has a .signum-dest
	auto in_dest = [&](const std::string &rel) {
		for (size_t k = rel.rfind('/'); k != std::string::npos && k > 0; k = rel.rfind('/', k - 1)) {
			const std::string d = rel.substr(0, k);
			auto it = dest.find(d);
			if (it == dest.end()) it = dest.emplace(d, ::access((folder + "/" + d + "/.signum-dest").c_str(), F_OK) == 0).first;
			if (it->second) return true;
		}
		return false;
	};
	for (const auto &kv : scan) {
		if (kv.second.hash == DIR_HASH || !prune_candidate(kv.first) || in_dest(kv.first)) continue;
		if (kv.second.mtime > 0 && kv.second.mtime < now - double(prune_s)) old.push_back({kv.second.mtime, kv.first});
	}
	std::sort(old.begin(), old.end());
	if (old.empty()) return gone;
	auto utc = [](double t) {
		char b[40];
		const time_t tt = time_t(t);
		struct tm g;
		gmtime_r(&tt, &g);
		std::strftime(b, sizeof b, "%Y-%m-%d %H:%MZ", &g);
		return std::string(b);
	};
	std::string log;
	LimitsStore::slurp(folder + "/" + PRUNE_STATUS, log);
	for (auto &o : old) {
		if (::unlink((folder + "/" + o.second).c_str()) != 0) continue;
		gone.push_back(o.second);
		log += utc(now) + " deleted " + o.second + " (last changed " + utc(o.first) + ", older than prune = " + fmt_dur(double(prune_s)) + ")\n";
	}
	// the last 500 lines
	size_t n = 0;
	for (size_t i = log.size(); i-- > 0;)
		if (log[i] == '\n' && ++n > 500) { log = log.substr(i + 1); break; }
	LimitsStore::write_file(folder + "/" + PRUNE_STATUS, log);
	return gone;
}

}  // namespace hfsync
