// state_dir.hpp: this station's state folder (docs/md/options.md "--state-dir").
//
// Everything a running Signum keeps about itself (chat, sync, schedules, the channel chart, positions, the station
// log, the transports' state, the node key) lives under one folder: --state-dir DIR (SIGNUM_STATE_DIR), else
// $XDG_STATE_HOME/signum, else ~/.local/state/signum. Two Signums run by one account on one machine need two
// folders: state_lock() takes the folder for this process and refuses a second one with the reason.
#pragma once
#include "os_compat.hpp"
#include "knobs.hpp"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace signum {

inline std::string &state_shared_why()   // set when another Signum holds the folder (state_lock false)
{
	static std::string w;
	return w;
}

inline std::string state_root()
{
	const char *d = SIGNUM_KNOB("SIGNUM_STATE_DIR");
	if (d && *d) return d;
	const char *x = SIGNUM_KNOB("XDG_STATE_HOME"), *h = SIGNUM_KNOB("HOME");
	if (x && *x) return std::string(x) + "/signum";
	if (h && *h) return std::string(h) + "/.local/state/signum";
	return "state";
}

inline void state_mkpath(const std::string &p)
{
	for (size_t i = 1; i <= p.size(); i++)
		if (i == p.size() || p[i] == '/') ::mkdir(p.substr(0, i).c_str(), 0700);
}

// Holds the state folder for this process (flock on DIR/.lock, released when the process ends). false and why:
// another process holds it (its pid in why).
inline bool state_lock(std::string &why)
{
	const std::string dir = state_root();
	state_mkpath(dir);
	const std::string f = dir + "/.lock";
	const int fd = ::open(f.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0) { why = f + ": " + std::strerror(errno); return true; }   // (a folder we cannot lock: carry on, as before)
	if (!os::lock_exclusive(fd)) {
		char b[32] = {0};
		const ssize_t n = os::pread(fd, b, sizeof b - 1, 0);
		std::string pid = n > 0 ? std::string(b, size_t(n)) : "";
		while (!pid.empty() && (pid.back() == '\n' || pid.back() == ' ')) pid.pop_back();
		os::close(fd);
		why = "another Signum" + (pid.empty() ? std::string() : " (pid " + pid + ")") + " is using the state folder " + dir +
		      ": give this one its own with --state-dir DIR (docs/md/options.md)";
		state_shared_why() = why;
		return false;
	}
	if (::ftruncate(fd, 0) == 0) { const std::string p = std::to_string(::getpid()) + "\n"; (void)!os::pwrite(fd, p.data(), p.size(), 0); }
	return true;   // (fd stays open: the lock lasts as long as the process)
}

// ---- the sync root: ~/signum
// The files a person works with (the per-peer folders, inbox/, sent/, maps/, and .hf-sync inside) are in ~/signum
// (Windows %USERPROFILE%\signum), not in the state folder: --sync-dir DIR names another. Before 3.0.0-pre5 they were in
// STATE/sync; the first start that finds that and no ~/signum moves it (rename, never a copy) and leaves a link behind.
// A state folder that was named (--state-dir, SIGNUM_STATE_DIR; a training node's too) keeps its sync folders inside it
// (two Signums must not share one sync folder). Decided once; the one line to log is sync_default_note().
struct SyncChoice { std::string root, note; };

inline bool sync_is_root(const std::string &p)   // empty, or a Signum sync root (has .hf-sync or its layout folders)
{
	std::vector<std::string> names;
	if (!os::list_dir(p, names)) return false;
	if (names.empty()) return true;
	for (const auto &n : names)
		if (n == ".hf-sync" || n == "inbox" || n == "sent" || n == "maps") return true;
	return false;
}

inline SyncChoice sync_choose()
{
	SyncChoice c;
	const std::string old = state_root() + "/sync";
	c.root = old;
	const char *d = SIGNUM_KNOB("SIGNUM_STATE_DIR"), *h = SIGNUM_KNOB("HOME");
	if ((d && *d) || !h || !*h) return c;
	const std::string nw = std::string(h) + "/signum";
	if (nw == old) return c;
	const os::FileStat so = os::stat_file(old), sn = os::stat_file(nw);
	if (so.is_link) {   // (what an earlier move left: the link leads to ~/signum, or to what the owner chose)
		if (sn.exists && sn.is_dir) c.root = nw;
		return c;
	}
	if (sn.exists && !sn.is_dir) { c.note = nw + " is a file, not a folder: the sync folders stay in " + old; return c; }
	if (sn.exists) {
		if (!sync_is_root(nw)) {
			c.note = nw + " is in use by something else (it is not empty and has no .hf-sync, inbox/, sent/ or maps/): the sync folders stay in " + old +
			         ". Give them a place with --sync-dir DIR (or move " + nw + " away to have them in it)";
			return c;
		}
		c.root = nw;
		if (so.is_dir) c.note = "the old sync folder " + old + " is still there and is not used: the sync folders are in " + nw + " (move what you want from it, or remove it)";
		return c;
	}
	if (!so.exists) { c.root = nw; state_mkpath(nw); return c; }   // (a new station: ~/signum from the start)
	if (!so.is_dir) return c;
	if (!state_shared_why().empty()) { c.note = "another Signum is using the state folder: the sync folder " + old + " is not moved to " + nw + " this run"; return c; }
	const char *t = SIGNUM_KNOB("SIGNUM_TEST_SYNC_EXDEV");   // (test: the move fails as it does across file systems)
	int rc;
	if (t && *t == '1') { errno = EXDEV; rc = -1; }
	else rc = os::rename(old.c_str(), nw.c_str());
	if (rc == 0) {
		::chmod(nw.c_str(), 0700);
		const bool linked = os::symlink(nw.c_str(), old.c_str()) == 0;
		c.root = nw;
		c.note = "moved the sync folders " + old + " to " + nw + (linked ? " (the old path is now a link to it)" : "");
		return c;
	}
	c.note = "could not move the sync folders " + old + " to " + nw + " (" + std::strerror(errno) + "): using them where they are; move them by hand with Signum stopped (mv " +
	         old + " " + nw + ")";
	return c;
}

inline const SyncChoice &sync_choice()
{
	static const SyncChoice c = sync_choose();
	return c;
}
inline std::string sync_default_root() { return sync_choice().root; }
inline std::string sync_default_note() { return sync_choice().note; }

}   // namespace signum
