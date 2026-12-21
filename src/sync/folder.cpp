// folder.cpp: the sync ignore matcher (fnmatch), reproduced from hf_sync/folder.py `ignored`.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "merge.hpp"

#include <fnmatch.h>

#include <string>
#include <vector>

namespace hfsync {

// fnmatch patterns matched against the whole relative path and against each of its parts. Python
// fnmatch.fnmatchcase: case-sensitive, '*' matches '/' too (no FNM_PATHNAME).
// ignored_by: the first pattern that matches ("" = none), for the sync checks' report of what is ignored.
std::string ignored_by(const std::string &p, const std::vector<std::string> &patterns)
{
	std::vector<std::string> parts;
	size_t s = 0;
	for (size_t i = 0; i <= p.size(); i++)
		if (i == p.size() || p[i] == '/') { parts.push_back(p.substr(s, i - s)); s = i + 1; }
	for (const std::string &pat : patterns) {
		if (::fnmatch(pat.c_str(), p.c_str(), 0) == 0) return pat;
		for (const std::string &x : parts) if (::fnmatch(pat.c_str(), x.c_str(), 0) == 0) return pat;
	}
	return "";
}

bool ignored(const std::string &p, const std::vector<std::string> &patterns) { return !ignored_by(p, patterns).empty(); }

}  // namespace hfsync
