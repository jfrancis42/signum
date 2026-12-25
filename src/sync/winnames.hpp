// winnames.hpp: file names Windows cannot hold, on a synced folder (docs/md/sync.md "Windows file names").
//
// Peers always see the real names. A Windows station translates them at the disk, in both directions, and nowhere else:
//
//   * REVERSIBLE and stateless: encode() writes every character Windows cannot have in a name as %XX (the byte, two
//     upper-case hex digits): the control characters and < > : " / \ | ? *, a trailing dot or space, and the first
//     letter of a reserved device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9, with any extension). '%' itself is always
//     %25. decode() is the exact inverse. A disk name that is not what encode() would write (a file made on this
//     computer with a '%' in it) is a real name as it stands.
//   * What encoding cannot do is the CASE: Windows treats README.txt and readme.txt as one file. The second of two
//     names that differ only in case gets a disk name `README (2).txt`; the real name is kept in a small map (disk
//     path -> real name, one file in the station's state folder, never synced). Every collision is reported (notices()).
//
// The logic here is plain C++ over two callbacks (list a folder, remember a name), so the tests run it on Linux; only
// Folder (folder.hpp) on Windows runs it for real.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "os_compat.hpp"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../util/json_mini.hpp"

namespace hfsync {
namespace winnames {

inline bool hex_val(char c, int &v)
{
	if (c >= '0' && c <= '9') v = c - '0';
	else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
	else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
	else return false;
	return true;
}
inline std::string pct(unsigned char c)
{
	static const char *d = "0123456789ABCDEF";
	std::string o = "%";
	o += d[c >> 4];
	o += d[c & 15];
	return o;
}

// Case folding as the file system does it (ASCII: the names that collide in practice; a Windows build replaces it
// with the system's own, os::fold_case, through fold_hook())
inline std::string ascii_fold(const std::string &s)
{
	std::string o = s;
	for (char &c : o) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
	return o;
}
inline std::function<std::string(const std::string &)> &fold_hook()
{
	static std::function<std::string(const std::string &)> f = ascii_fold;
	return f;
}
inline std::string fold(const std::string &s) { return fold_hook()(s); }

// Is this (the part before the first dot, trailing spaces ignored) a device name Windows reserves?
inline bool reserved_name(const std::string &name)
{
	std::string base = name.substr(0, name.find('.'));
	while (!base.empty() && base.back() == ' ') base.pop_back();
	for (char &c : base) if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
	if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" || base == "CONIN$" || base == "CONOUT$") return true;
	if (base.size() == 4 && (base.compare(0, 3, "COM") == 0 || base.compare(0, 3, "LPT") == 0) && base[3] >= '0' && base[3] <= '9') return true;
	// COM and LPT with a superscript 1, 2 or 3 (UTF-8 C2 B9, C2 B2, C2 B3) are reserved too
	if (base.size() == 5 && (base.compare(0, 3, "COM") == 0 || base.compare(0, 3, "LPT") == 0) && (unsigned char)base[3] == 0xC2 &&
	    ((unsigned char)base[4] == 0xB9 || (unsigned char)base[4] == 0xB2 || (unsigned char)base[4] == 0xB3)) return true;
	return false;
}

// one path component, real -> disk
inline std::string encode(const std::string &real)
{
	std::string o;
	o.reserve(real.size() + 8);
	const size_t n = real.size();
	size_t trail = n;   // where the trailing dots and spaces begin
	while (trail > 0 && (real[trail - 1] == '.' || real[trail - 1] == ' ')) trail--;
	const bool dev = reserved_name(real);
	for (size_t i = 0; i < n; i++) {
		const unsigned char c = (unsigned char)real[i];
		if (c == '%' || c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*' || i >= trail ||
		    (dev && i == 0))
			o += pct(c);
		else o += char(c);
	}
	return o;
}

// one path component, disk -> real (the exact inverse of encode; a sequence that is not %XX is itself)
inline std::string decode(const std::string &disk)
{
	std::string o;
	o.reserve(disk.size());
	for (size_t i = 0; i < disk.size(); i++) {
		int a, b;
		if (disk[i] == '%' && i + 2 < disk.size() && hex_val(disk[i + 1], a) && hex_val(disk[i + 2], b)) { o += char(a * 16 + b); i += 2; }
		else o += disk[i];
	}
	return o;
}
// the real name a name on the disk stands for: its decoding when encode() would have written it, else itself
inline std::string disk_to_real(const std::string &disk)
{
	const std::string r = decode(disk);
	return encode(r) == disk ? r : disk;
}

// The notices a station's user is told about (never silent): collisions, files another program holds open. A ring of
// the latest ones; log_hook() (the program's log line) gets each as it happens.
inline std::mutex &notice_mutex() { static std::mutex m; return m; }
inline std::deque<std::string> &notice_queue() { static std::deque<std::string> q; return q; }
inline std::function<void(const std::string &)> &log_hook() { static std::function<void(const std::string &)> f; return f; }
inline void notice(const std::string &text)
{
	std::function<void(const std::string &)> h;
	{
		std::lock_guard<std::mutex> g(notice_mutex());
		auto &q = notice_queue();
		if (std::find(q.begin(), q.end(), text) == q.end()) { q.push_back(text); if (q.size() > 200) q.pop_front(); }
		h = log_hook();
	}
	if (h) h(text);
}
// what has not been shown to the user yet (the sync session sends it to the GUI as info lines)
inline std::vector<std::string> take_notices()
{
	std::lock_guard<std::mutex> g(notice_mutex());
	std::vector<std::string> v(notice_queue().begin(), notice_queue().end());
	notice_queue().clear();
	return v;
}

// The case map of one synced folder: the disk path (relative to the folder, '/'-separated) of a name that had to
// be changed for a collision -> the real name of that last component. Saved as JSON next to the station's state.
class CaseMap {
public:
	std::map<std::string, std::string> m;   // disk path -> real name
	std::string file;                       // where it lives ("" = memory only)
	std::function<void(const std::string &)> mkdirs;   // makes the folder `file` is in (before the first save)
	bool dirty = false;

	void load()
	{
		m.clear();
		if (file.empty()) return;
		std::FILE *f = std::fopen(file.c_str(), "rb");
		if (!f) return;
		std::string s;
		char b[4096];
		size_t n;
		while ((n = std::fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
		std::fclose(f);
		jsonm::Value v;
		if (!jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) return;
		for (auto &kv : v.o) if (kv.second.kind == jsonm::Value::STR) m[kv.first] = kv.second.s;
	}
	void save()
	{
		if (!dirty || file.empty()) return;
		std::string j = "{";
		bool first = true;
		for (auto &kv : m) { j += (first ? "" : ",") + jsonm::quote(kv.first) + ":" + jsonm::quote(kv.second); first = false; }
		j += "}\n";
		if (mkdirs) mkdirs(file.substr(0, file.rfind('/') == std::string::npos ? 0 : file.rfind('/')));
		const std::string tmp = file + ".tmp";
		if (std::FILE *f = std::fopen(tmp.c_str(), "wb")) {
			std::fwrite(j.data(), 1, j.size(), f);
			std::fclose(f);
			std::remove(file.c_str());
			if (os::rename(tmp.c_str(), file.c_str()) == 0) dirty = false;
		}
	}
	// the real name a disk entry `name` in the disk folder `dir` stands for
	std::string real_of(const std::string &dir, const std::string &name) const
	{
		auto it = m.find(dir.empty() ? name : dir + "/" + name);
		return it != m.end() ? it->second : disk_to_real(name);
	}
	// forget entries whose disk file is gone (the list says which disk paths exist)
	void prune(const std::function<bool(const std::string &)> &exists)
	{
		for (auto it = m.begin(); it != m.end();) {
			if (!exists(it->first)) { it = m.erase(it); dirty = true; }
			else ++it;
		}
	}
};

// Real relative path -> disk relative path, a component at a time, against what is on the disk.
//   list(diskdir, names): the entry names of a folder (false: it is not there)
class Mapper {
public:
	CaseMap map;
	std::function<bool(const std::string &, std::vector<std::string> &)> list;

	// create: the path is about to be made, so a collision is settled (and recorded and reported) here; false: a
	// lookup of what exists, which settles nothing
	std::string to_disk(const std::string &real_rel, bool create)
	{
		std::string disk;
		size_t s = 0;
		for (size_t i = 0; i <= real_rel.size(); i++) {
			if (i != real_rel.size() && real_rel[i] != '/') continue;
			const std::string comp = real_rel.substr(s, i - s);
			s = i + 1;
			if (comp.empty()) continue;
			const std::string d = component(disk, comp, create);
			disk += (disk.empty() ? "" : "/") + d;
		}
		return disk;
	}
	// every disk entry of `dir` and the real name it stands for (the scan's view)
	void entries(const std::string &diskdir, std::vector<std::pair<std::string, std::string>> &out)
	{
		std::vector<std::string> names;
		if (!list || !list(diskdir, names)) return;
		for (const std::string &n : names) out.emplace_back(n, map.real_of(diskdir, n));
	}

private:
	std::string component(const std::string &diskdir, const std::string &real, bool create)
	{
		std::vector<std::string> names;
		if (list) list(diskdir, names);
		// 1. an entry that already stands for this real name
		for (const std::string &n : names) if (map.real_of(diskdir, n) == real) return n;
		// 2. the plain encoding, unless another name holds it (the same name, case folded)
		const std::string enc = encode(real);
		const std::string fenc = fold(enc);
		std::string holder;
		for (const std::string &n : names) if (fold(n) == fenc) { holder = n; break; }
		if (holder.empty()) return enc;
		// 3. collision: `stem (n).ext`
		std::string stem = enc, ext;
		const size_t dot = enc.rfind('.');
		if (dot != std::string::npos && dot > 0) { stem = enc.substr(0, dot); ext = enc.substr(dot); }
		for (int n = 2; n < 1000; n++) {
			const std::string alt = stem + " (" + std::to_string(n) + ")" + ext;
			const std::string falt = fold(alt);
			bool taken = false;
			for (const std::string &x : names) if (fold(x) == falt) { taken = true; break; }
			if (taken) continue;
			const std::string key = diskdir.empty() ? alt : diskdir + "/" + alt;
			bool mapped = false;
			for (auto &kv : map.m) if (fold(kv.first) == fold(key)) { mapped = true; break; }
			if (mapped) continue;
			if (!create) return alt;   // (a lookup: what is asked for is not there, and must not find the other name's file: this one is free)
			map.m[key] = real;
			map.dirty = true;
			map.save();
			notice("file name collision: " + (diskdir.empty() ? real : diskdir + "/" + real) + " differs from " + holder + " only in upper/lower case, which Windows treats as one name: it is kept on this computer as " + alt + " (the other stations still see " + real + ")");
			return alt;
		}
		return enc;
	}
};

}   // namespace winnames
}   // namespace hfsync
