// layout.hpp: the designated, versioned folder layout under the sync root (docs/md/sync.md "Folder layout").
//
//   ROOT/<PEER>/                     synced with PEER (one folder per neighbour)
//     to/<CALL>/, to/@LABEL/         the outbox: a file dropped here is routed (bundle.hpp)
//     shared/                        ordinary two-way shared files with PEER
//     .signum/out/                   bundles handed to PEER, and from PEER (bundle.hpp)
//     .signum/nodes/                 node records (nodes.hpp)
//     .signum/lqa/                   sounding charts (sched/lqa.hpp)
//     .signum/schedule/              schedules offered to PEER (sched_iface.hpp)
//     .signum/keys/                  TESLA key files (sched/tesla.hpp)
//   ROOT/inbox/mail/<SRC>/           what arrived here, by type, the sending station a sub-folder (local, never synced)
//   ROOT/inbox/messages/<SRC>/
//   ROOT/inbox/files/<SRC>/
//   ROOT/inbox/forms/<SRC>/
//   ROOT/sent/<DEST>/                the originals of files sent from to/ (local)
//   ROOT/maps/                       built here from records, read-only for users (local)
//   ROOT/.hf-sync/                   internal state (local)
//
// The mandatory directories (the list of layout version VERSION) are created at start-up and before every sync, and
// made again when one is missing. Between two Signums that both offer the layout ("lay" in the sync HELLO), the
// mandatory directories of a peer folder are left out of the sync altogether: not in the manifest, not in the plan,
// so a deleted one never becomes a delete at the other end. With hf-sync (or an older Signum) they go as ordinary
// directories.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "os_compat.hpp"
#include "folder.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace hfsync {
namespace layout {

constexpr int VERSION = 1;                     // the layout this build makes and offers (HELLO "lay")

// The mandatory directories of a peer folder, relative to it, for a layout version (a later version may add
// directories; the two ends use the lower version, so they always leave out the same set).
inline const std::vector<std::string> &peer_dirs(int v = VERSION)
{
	static const std::vector<std::string> v1 = {"to", "shared", ".signum", ".signum/out", ".signum/nodes", ".signum/lqa",
	                                            ".signum/schedule", ".signum/keys"};
	static const std::vector<std::string> none;
	return v >= 1 ? v1 : none;
}

inline bool is_mandatory(const std::string &rel, int v)
{
	if (v < 1) return false;
	for (const std::string &d : peer_dirs(v)) if (d == rel) return true;
	return false;
}

inline const char *INBOX = "inbox";
inline const std::vector<std::string> &inbox_kinds()
{
	static const std::vector<std::string> k = {"mail", "messages", "files", "forms"};
	return k;
}

// The local (never synced) names directly under the root: never a peer's folder.
inline bool is_local_name(const std::string &n) { return n == INBOX || n == "sent" || n == "maps"; }

// Which inbox sub-folder a bundle type is delivered into.
inline std::string inbox_kind(const std::string &type)
{
	if (type == "msg") return "messages";
	if (type == "mail") return "mail";
	if (type == "form" || type == "fill" || type == "formreq") return "forms";
	return "files";
}
// ROOT/inbox/<kind>/<SRC> (absolute) and inbox/<kind>/<SRC> (relative to the root)
inline std::string inbox_rel(const std::string &type, const std::string &src) { return std::string(INBOX) + "/" + inbox_kind(type) + "/" + src; }
inline std::string inbox_dir(const std::string &root, const std::string &type, const std::string &src) { return root + "/" + inbox_rel(type, src); }
inline std::string sent_dir(const std::string &root) { return root + "/sent"; }

namespace detail {
inline bool isdir(const std::string &p) { struct stat st; return ::lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
inline bool exists(const std::string &p) { struct stat st; return ::lstat(p.c_str(), &st) == 0; }
inline std::vector<std::string> entries(const std::string &d, int want)   // want: 0 files, 1 directories
{
	std::vector<std::string> v;
	DIR *dd = ::opendir(d.c_str());
	if (!dd) return v;
	for (dirent *e; (e = ::readdir(dd));) {
		const std::string n = e->d_name;
		if (n == "." || n == "..") continue;
		struct stat st;
		if (::lstat((d + "/" + n).c_str(), &st) != 0) continue;
		if ((want == 1) == S_ISDIR(st.st_mode)) v.push_back(n);
	}
	::closedir(dd);
	std::sort(v.begin(), v.end());
	return v;
}
inline bool slurp(const std::string &p, std::string &out)
{
	std::ifstream f(p, std::ios::binary);
	if (!f) return false;
	std::ostringstream s;
	s << f.rdbuf();
	out = s.str();
	return true;
}
// make one directory; "" = made or there already; else why not
inline std::string mkone(const std::string &p, bool &made)
{
	made = false;
	if (isdir(p)) return "";
	if (exists(p)) return "a file is in the way";
	Folder::mkpath(p);
	if (!isdir(p)) return "cannot make it";
	made = true;
	return "";
}
// remove empty directories under d (deepest first), d too when it ends empty
inline void prune(const std::string &d)
{
	for (const std::string &s : entries(d, 1)) prune(d + "/" + s);
	::rmdir(d.c_str());   // (fails, harmlessly, when something is left)
}
inline std::string stamp_now()
{
	const time_t t = ::time(nullptr);
	struct tm g;
	gmtime_r(&t, &g);
	char b[32];
	std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &g);
	return b;
}
}  // namespace detail

// The root's local directories. made: the ones made now (relative); problems: "path: why".
inline void ensure_root(const std::string &root, std::vector<std::string> *made = nullptr, std::vector<std::string> *problems = nullptr)
{
	if (root.empty()) return;
	Folder::mkpath(root);
	std::vector<std::string> want = {".hf-sync", INBOX};
	for (const std::string &k : inbox_kinds()) want.push_back(std::string(INBOX) + "/" + k);
	want.push_back("sent");
	want.push_back("maps");
	for (const std::string &d : want) {
		bool m = false;
		const std::string why = detail::mkone(root + "/" + d, m);
		if (m && made) made->push_back(d);
		if (!why.empty() && problems) problems->push_back(d + ": " + why);
	}
}

// A peer folder's mandatory directories (and the folder). A name taken by a file is left alone (reported).
inline void ensure_peer(const std::string &root, const std::string &peer, std::vector<std::string> *made = nullptr,
                        std::vector<std::string> *problems = nullptr)
{
	if (root.empty() || peer.empty() || peer[0] == '.' || is_local_name(peer) || peer.find('/') != std::string::npos) return;
	const std::string base = root + "/" + peer;
	Folder::mkpath(base);
	for (const std::string &d : peer_dirs()) {
		bool m = false;
		const std::string why = detail::mkone(base + "/" + d, m);
		if (m && made) made->push_back(peer + "/" + d);
		if (!why.empty() && problems) problems->push_back(peer + "/" + d + ": " + why);
	}
}

// Move one file to `to` (made unique with " (2)" ... when another file is there; the same bytes there already: the
// old copy is dropped). The relative name it got, "" when it could not be moved.
inline std::string move_file(const std::string &from, const std::string &to_dir, const std::string &name)
{
	std::string rel = name;
	Folder::mkpath((to_dir + "/" + rel).substr(0, (to_dir + "/" + rel).rfind('/')));
	for (int k = 2; detail::exists(to_dir + "/" + rel) && k < 1000; k++) {
		std::string a, b;
		if (detail::slurp(to_dir + "/" + rel, a) && detail::slurp(from, b) && a == b) { ::unlink(from.c_str()); return rel; }
		const size_t slash = name.rfind('/'), dot = name.rfind('.');
		const bool ext = dot != std::string::npos && (slash == std::string::npos || dot > slash + 1);
		rel = ext ? name.substr(0, dot) + " (" + std::to_string(k) + ")" + name.substr(dot) : name + " (" + std::to_string(k) + ")";
	}
	if (detail::exists(to_dir + "/" + rel)) return "";
	if (os::rename(from.c_str(), (to_dir + "/" + rel).c_str()) != 0) return "";
	return rel;
}

// Every file under d, relative to it, any depth.
inline void files_under(const std::string &d, const std::string &rel, std::vector<std::string> &out)
{
	const std::string here = rel.empty() ? d : d + "/" + rel;
	for (const std::string &f : detail::entries(here, 0)) out.push_back(rel.empty() ? f : rel + "/" + f);
	for (const std::string &s : detail::entries(here, 1)) files_under(d, rel.empty() ? s : rel + "/" + s, out);
}

// The kind of an inbox file of the old layout (inbox/<SRC>/...): by the names the bundle layer and the mail
// handler gave them.
inline std::string old_inbox_kind(const std::string &rel)
{
	const std::string n = rel.substr(rel.rfind('/') + 1);
	auto starts = [&](const char *p) { return n.compare(0, std::string(p).size(), p) == 0; };
	auto ends = [&](const char *s) { const std::string x(s); return n.size() >= x.size() && n.compare(n.size() - x.size(), x.size(), x) == 0; };
	if (rel.find('/') == std::string::npos && starts("msg-") && ends(".txt")) return "messages";
	if (rel.find('/') == std::string::npos && starts("mail-") && ends(".eml")) return "mail";
	return "files";
}

// Once at start (and harmless every start: it only moves what is still in an old place):
//   inbox/<SRC>/...               -> inbox/<messages|mail|files>/<SRC>/...
//   .hf-sync/bundles/sent/...     -> sent/...
// and the Messages tab's index (.hf-sync/bundles/messages.json) is pointed at the new paths. Loose files in a peer
// folder stay where they are (moving them would look like a rename or delete to the other station). Each move is
// one line of the result and of ROOT/.hf-sync/layout.log.
inline std::vector<std::string> migrate(const std::string &root)
{
	std::vector<std::string> log;
	if (root.empty() || !detail::isdir(root)) return log;
	std::vector<std::pair<std::string, std::string>> moved;   // relative to the root: old, new
	const std::string ib = root + "/" + INBOX;
	for (const std::string &src : detail::entries(ib, 1)) {
		bool kind = false;
		for (const std::string &k : inbox_kinds()) kind = kind || k == src;
		if (kind || src[0] == '.') continue;
		std::vector<std::string> fs;
		files_under(ib + "/" + src, "", fs);
		for (const std::string &rel : fs) {
			const std::string k = old_inbox_kind(rel);
			const std::string to = ib + "/" + k + "/" + src;
			const std::string got = move_file(ib + "/" + src + "/" + rel, to, rel);
			const std::string o = std::string(INBOX) + "/" + src + "/" + rel;
			if (got.empty()) { log.push_back("not moved (cannot): " + o); continue; }
			const std::string n = std::string(INBOX) + "/" + k + "/" + src + "/" + got;
			moved.push_back({o, n});
			log.push_back("moved " + o + " -> " + n);
		}
		detail::prune(ib + "/" + src);
	}
	const std::string old_sent = root + "/.hf-sync/bundles/sent";
	if (detail::isdir(old_sent)) {
		std::vector<std::string> fs;
		files_under(old_sent, "", fs);
		for (const std::string &rel : fs) {
			const std::string got = move_file(old_sent + "/" + rel, sent_dir(root), rel);
			if (got.empty()) { log.push_back("not moved (cannot): .hf-sync/bundles/sent/" + rel); continue; }
			log.push_back("moved .hf-sync/bundles/sent/" + rel + " -> sent/" + got);
		}
		detail::prune(old_sent);
	}
	// the Messages tab's items name their files: point them at the new places
	if (!moved.empty()) {
		const std::string mf = root + "/.hf-sync/bundles/messages.json";
		std::string j;
		if (detail::slurp(mf, j)) {
			bool changed = false;
			for (const auto &m : moved) {
				const std::string a = "\"file\":" + jsonm::quote(m.first), b = "\"file\":" + jsonm::quote(m.second);
				for (size_t at = j.find(a); at != std::string::npos; at = j.find(a, at + b.size())) { j.replace(at, a.size(), b); changed = true; }
			}
			if (changed) Folder(root + "/.hf-sync/bundles").write_atomic("messages.json", j, std::nullopt);
		}
	}
	if (!log.empty()) {
		Folder::mkpath(root + "/.hf-sync");
		if (std::FILE *f = std::fopen((root + "/.hf-sync/layout.log").c_str(), "a")) {
			const std::string t = detail::stamp_now();
			for (const std::string &l : log) std::fprintf(f, "%s layout %d: %s\n", t.c_str(), VERSION, l.c_str());
			std::fclose(f);
		}
	}
	return log;
}

}  // namespace layout
}  // namespace hfsync
