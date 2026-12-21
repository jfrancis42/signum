// state_dir.hpp: this station's state folder (docs/md/options.md "--state-dir").
//
// Everything a running Signum keeps about itself (chat, sync, schedules, the channel chart, positions, the station
// log, the transports' state, the node key) lives under one folder: --state-dir DIR (SIGNUM_STATE_DIR), else
// $XDG_STATE_HOME/signum, else ~/.local/state/signum. Two Signums run by one account on one machine need two
// folders: state_lock() takes the folder for this process and refuses a second one with the reason.
#pragma once
#include "knobs.hpp"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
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
	if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
		char b[32] = {0};
		const ssize_t n = ::pread(fd, b, sizeof b - 1, 0);
		std::string pid = n > 0 ? std::string(b, size_t(n)) : "";
		while (!pid.empty() && (pid.back() == '\n' || pid.back() == ' ')) pid.pop_back();
		::close(fd);
		why = "another Signum" + (pid.empty() ? std::string() : " (pid " + pid + ")") + " is using the state folder " + dir +
		      ": give this one its own with --state-dir DIR (docs/md/options.md)";
		state_shared_why() = why;
		return false;
	}
	if (::ftruncate(fd, 0) == 0) { const std::string p = std::to_string(::getpid()) + "\n"; (void)!::pwrite(fd, p.data(), p.size(), 0); }
	return true;   // (fd stays open: the lock lasts as long as the process)
}

}   // namespace signum
