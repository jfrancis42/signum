// otp_pad.hpp: the one-time-pad store for the OTP mode (1.6.0 WIP). Pads are files of true-random bytes in a
// per-peer-callsign directory (~/.config/signum/pads/<PEER>/), exchanged out of band. The pad ID is the file
// name. A pad is used exactly once: before any of its bytes are transmitted it is renamed into a `used/`
// subdirectory (atomic, fsync'd) so a crash can only waste a pad, never reuse one; a pad already in `used/` is
// refused. Raw files of random bytes (bring-your-own) are first class.
//
// Direction separation (the two-time-pad trap): both stations transmit on a link, so A->B and B->A MUST XOR
// against disjoint pad material. Rule: split the file in half; the lexicographically-lower callsign transmits
// from the first half, the higher from the second. Both sides compute the same split. This store serves bytes
// at an offset within a station's half; how the crypto layer partitions that half (hash key, keystream, per-chunk
// MAC masks) is its own concern. Design: wip/otp-design.md + wip/otp-mac.md.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <dirent.h>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "knobs.hpp"

namespace signum {
namespace otp {

// The pads root: --pad-dir, else $SIGNUM_PAD_DIR, else $XDG_CONFIG_HOME/signum/pads, else ~/.config/signum/pads
// (mirrors KeyStore::set_dir). The per-peer directory is <root>/<CALLSIGN>.
inline std::string pads_root(const std::string &override_dir)
{
	if (!override_dir.empty()) return override_dir;
	if (const char *e = SIGNUM_KNOB("SIGNUM_PAD_DIR")) if (*e) return e;
	const char *x = SIGNUM_KNOB("XDG_CONFIG_HOME"), *h = SIGNUM_KNOB("HOME");
	return x && *x ? std::string(x) + "/signum/pads" : std::string(h ? h : ".") + "/.config/signum/pads";
}

class PadStore {
public:
	// base = the pads root (e.g. ~/.config/signum/pads); peer = the other station's base callsign (no SSID).
	PadStore(const std::string &base, const std::string &peer) : dir_(join(base, up(peer))) {}

	const std::string &dir() const { return dir_; }

	// Pad IDs (file names) present and NOT yet used, sorted — skips the used/ subdir, dotfiles and directories.
	std::vector<std::string> unused() const
	{
		std::vector<std::string> v;
		if (DIR *d = ::opendir(dir_.c_str())) {
			while (dirent *e = ::readdir(d)) {
				const std::string n = e->d_name;
				if (n.empty() || n[0] == '.') continue;
				struct stat st;
				if (::stat(join(dir_, n).c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 2) v.push_back(n);
			}
			::closedir(d);
		}
		std::sort(v.begin(), v.end());
		return v;
	}

	bool is_used(const std::string &id) const
	{
		struct stat st;
		return ::stat(join(join(dir_, "used"), id).c_str(), &st) == 0;
	}
	bool exists(const std::string &id) const
	{
		struct stat st;
		return ::stat(join(dir_, id).c_str(), &st) == 0 && S_ISREG(st.st_mode);
	}
	size_t size(const std::string &id) const
	{
		struct stat st;
		return (::stat(join(dir_, id).c_str(), &st) == 0 && S_ISREG(st.st_mode)) ? size_t(st.st_size) : 0;
	}

	// The lexicographically-lower callsign transmits from the first half. true: I am lower, so my transmit
	// bytes are the first half and I decrypt the peer from the second (and vice-versa).
	static bool i_am_lower(const std::string &my_call, const std::string &peer_call) { return up(my_call) < up(peer_call); }

	// The byte range (offset, len) of ONE direction's half of a pad of total size `total`. tx: my transmit half.
	struct Range { size_t off = 0, len = 0; };
	static Range half(size_t total, bool i_am_lower, bool tx)
	{
		const size_t h = total / 2;
		const bool first = (tx == i_am_lower);   // my-tx is the first half iff I am lower; my-rx is the opposite
		return first ? Range{0, h} : Range{h, total - h};
	}

	// Read n bytes at `off` (absolute offset in the file). Refuses a used pad. Returns true on a full read.
	bool read(const std::string &id, size_t off, uint8_t *buf, size_t n) const
	{
		if (is_used(id)) return false;
		const int fd = ::open(join(dir_, id).c_str(), O_RDONLY);
		if (fd < 0) return false;
		bool ok = ::lseek(fd, off_t(off), SEEK_SET) == off_t(off);
		size_t got = 0;
		while (ok && got < n) {
			const ssize_t r = ::read(fd, buf + got, n - got);
			if (r <= 0) { ok = false; break; }
			got += size_t(r);
		}
		::close(fd);
		return ok && got == n;
	}

	// Mark a pad used BEFORE transmitting (commit-ahead): atomic rename into used/, fsync the directory. A crash
	// after this only wastes the pad. Returns true once the pad is durably in used/.
	bool mark_used(const std::string &id)
	{
		const std::string ud = join(dir_, "used");
		::mkdir(dir_.c_str(), 0700);
		::mkdir(ud.c_str(), 0700);
		if (::rename(join(dir_, id).c_str(), join(ud, id).c_str()) != 0) return is_used(id);   // already moved = fine
		if (int dfd = ::open(ud.c_str(), O_RDONLY | O_DIRECTORY); dfd >= 0) { ::fsync(dfd); ::close(dfd); }
		if (int dfd = ::open(dir_.c_str(), O_RDONLY | O_DIRECTORY); dfd >= 0) { ::fsync(dfd); ::close(dfd); }
		return true;
	}

	// The lowest-numbered pad both sides can still use: the first of our unused list (caller proposes, the peer
	// refuses any it has already used; see the handshake). "" if none remain.
	std::string lowest_unused() const
	{
		const auto v = unused();
		return v.empty() ? std::string() : v.front();
	}

	// The next unused 4-digit numeric id not already present (in the main dir OR used/). For --make-pad's default.
	std::string next_numeric_id() const
	{
		long hi = 0;
		auto scan = [&](const std::string &d) {
			if (DIR *dd = ::opendir(d.c_str())) {
				while (dirent *e = ::readdir(dd)) { char *end = nullptr; long v = std::strtol(e->d_name, &end, 10); if (end != e->d_name && end && *end == '\0' && v > hi) hi = v; }
				::closedir(dd);
			}
		};
		scan(dir_);
		scan(join(dir_, "used"));
		char buf[32];
		std::snprintf(buf, sizeof buf, "%04ld", hi + 1);
		return buf;
	}

	// Create a pad of `size` true-random bytes (system CSPRNG) at id, atomically (temp file, fsync, rename).
	// Returns the full path, or "" with err set. Refuses to overwrite an existing id (in the dir or used/).
	std::string make(const std::string &id, size_t size, std::string &err)
	{
		if (id.empty() || id[0] == '.' || id.find('/') != std::string::npos) { err = "bad pad id"; return ""; }
		if (exists(id) || is_used(id)) { err = "a pad with that id already exists (never overwrite a pad)"; return ""; }
		if (!mkdir_p(dir_)) { err = "cannot create " + dir_; return ""; }
		const std::string path = join(dir_, id), tmp = path + ".tmp";
		const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
		if (fd < 0) { err = std::string("cannot create the pad file: ") + std::strerror(errno); return ""; }
		uint8_t buf[65536];
		size_t left = size;
		while (left) {
			const size_t want = left < sizeof buf ? left : sizeof buf;
			size_t got = 0;
			while (got < want) {
				const ssize_t r = ::getrandom(buf + got, want - got, 0);
				if (r < 0) { if (errno == EINTR) continue; err = std::string("getrandom: ") + std::strerror(errno); ::close(fd); ::unlink(tmp.c_str()); return ""; }
				got += size_t(r);
			}
			size_t off = 0;
			while (off < want) {
				const ssize_t w = ::write(fd, buf + off, want - off);
				if (w <= 0) { if (errno == EINTR) continue; err = std::string("write: ") + std::strerror(errno); ::close(fd); ::unlink(tmp.c_str()); std::memset(buf, 0, sizeof buf); return ""; }
				off += size_t(w);
			}
			left -= want;
		}
		std::memset(buf, 0, sizeof buf);
		if (::fsync(fd) != 0) { err = "fsync failed"; ::close(fd); ::unlink(tmp.c_str()); return ""; }
		::close(fd);
		if (::rename(tmp.c_str(), path.c_str()) != 0) { err = "rename failed"; ::unlink(tmp.c_str()); return ""; }
		if (int dfd = ::open(dir_.c_str(), O_RDONLY | O_DIRECTORY); dfd >= 0) { ::fsync(dfd); ::close(dfd); }
		return path;
	}

private:
	std::string dir_;
	static std::string up(std::string s) { for (auto &c : s) c = char(std::toupper((unsigned char)c)); return s; }
	// Create a directory and every parent (like mkdir -p), mode 0700. true on success or already present.
	static bool mkdir_p(const std::string &path)
	{
		for (size_t i = 1; i <= path.size(); i++) {
			if (i == path.size() || path[i] == '/') {
				const std::string part = path.substr(0, i);
				if (::mkdir(part.c_str(), 0700) != 0 && errno != EEXIST) return false;
			}
		}
		return true;
	}
	static std::string join(const std::string &a, const std::string &b)
	{
		if (a.empty()) return b;
		return a.back() == '/' ? a + b : a + "/" + b;
	}
};

}  // namespace otp
}  // namespace signum
