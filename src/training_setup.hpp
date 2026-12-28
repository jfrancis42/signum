// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// training_setup.hpp: training mode's start-up decision (src/training.hpp), shared by the two programs that can run
// it: src/signum.cpp (signum-all) and src/comms_main.cpp (signum-comms). The signum-modem package has no network, so
// no training.
#pragma once

#include "os_compat.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "knobs.hpp"
#include "start_config.hpp"
#include "training.hpp"

// Training mode (src/training.hpp, docs/md/training.md), decided before anything reads a path: --training NAME on
// the command line (or off), else `training = NAME` in the real settings file. A training node's state, settings
// and keys all live under its training directory: XDG_STATE_HOME, XDG_CONFIG_HOME and SIGNUM_KEY_DIR are pointed
// there now, so every default path in the program is the training one. A path option that points outside it is
// refused (a training node must not write into a real station's folders or use its keys). 0, or the exit status.
inline int training_setup(int argc, char **argv)
{
	namespace tr = signum::training;
	std::string name, dir, speed, real_cfg = signum::StartConfig::default_path(), src = "command line";
	bool named = false;
	for (int i = 1; i < argc; i++) {
		const std::string a = argv[i];
		if (a == "--help" || a == "-h" || a == "--version") return 0;
		if (a == "--no-config") real_cfg.clear();
		else if (a == "--config" && i + 1 < argc) real_cfg = argv[++i];
		else if (a == "--training" && i + 1 < argc) { name = argv[++i]; named = true; }
		else if (a == "--training-dir" && i + 1 < argc) dir = argv[++i];
		else if (a == "--training-speed" && i + 1 < argc) speed = argv[++i];
	}
	if (!named && !real_cfg.empty()) {
		signum::StartConfig c;
		c.path = real_cfg;
		c.load();
		name = c.get("training");
		if (speed.empty()) speed = c.get("training-speed");
		src = "settings file " + real_cfg;
	}
	if (name.empty() || name == "off") {
		if (!dir.empty() || (named && !speed.empty())) { std::fprintf(stderr, "--training-dir and --training-speed need --training NAME\n"); return 2; }
		return 0;
	}
#ifdef SIGNUM_NO_NETWORK
	// (training is a simulated network: the signum-modem package has none; a settings file's line is only noted)
	if (named) { std::fprintf(stderr, "--training: not in this build (the signum-modem package: ./configure --profile=modem)\n"); return 2; }
	std::printf("[network] training = %s in %s ignored: not in this build (the signum-modem package)\n", name.c_str(), src.c_str());
	return 0;
#endif
	if (!tr::valid_name(name)) { std::fprintf(stderr, "--training %s: a name of 1-32 letters, digits, _ or -\n", name.c_str()); return 2; }
	tr::Mode &m = tr::mode();
	if (speed.empty()) speed = "fast";
	if (!tr::parse_speed(speed, m.factor)) { std::fprintf(stderr, "--training-speed %s: instant, fast, real, or a factor 1-100\n", speed.c_str()); return 2; }
	m.speed = speed;
	auto absolute = [](std::string p) {
		if (!p.empty() && !os::is_absolute(p)) { char b[4096]; if (getcwd(b, sizeof b)) p = std::string(b) + "/" + p; }
		std::string o;   // "." and ".." taken out, so a prefix check means what it says
		std::vector<std::string> parts;
		for (size_t i = 0; i <= p.size();) {
			size_t j = p.find('/', i);
			if (j == std::string::npos) j = p.size();
			const std::string s = p.substr(i, j - i);
			if (s == "..") { if (!parts.empty()) parts.pop_back(); }
			else if (!s.empty() && s != ".") parts.push_back(s);
			i = j + 1;
		}
		for (const auto &s : parts) o += "/" + s;
		return o.empty() ? std::string("/") : o;
	};
	if (dir.empty()) {
		const char *x = SIGNUM_KNOB("XDG_STATE_HOME"), *h = SIGNUM_KNOB("HOME");
		dir = ((x && *x) ? std::string(x) : std::string(h ? h : ".") + "/.local/state") + "/signum-training/" + name;
	}
	dir = absolute(dir);
	// the training directory must not be (or be inside, or hold) the real station's own directories
	{
		const char *x = SIGNUM_KNOB("XDG_STATE_HOME"), *c = SIGNUM_KNOB("XDG_CONFIG_HOME"), *h = SIGNUM_KNOB("HOME"), *k = SIGNUM_KNOB("SIGNUM_KEY_DIR");
		std::vector<std::string> real = {((x && *x) ? std::string(x) : std::string(h ? h : ".") + "/.local/state") + "/signum",
		                                 ((c && *c) ? std::string(c) : std::string(h ? h : ".") + "/.config") + "/signum"};
		if (k && *k) real.push_back(k);
		for (std::string r : real) {
			r = absolute(r);
			if (dir == r || dir.compare(0, r.size() + 1, r + "/") == 0 || r.compare(0, dir.size() + 1, dir + "/") == 0) {
				std::fprintf(stderr, "--training-dir %s: overlaps the real station's %s (a training node keeps everything apart)\n", dir.c_str(), r.c_str());
				return 2;
			}
		}
	}
	m.name = name;
	m.root = dir;
	m.source = src;
	m.real_config = real_cfg;
	for (const char *sub : {"", "/state", "/config", "/config/signum", "/config/signum/keys"}) ::mkdir((dir + sub).c_str(), 0700);
	setenv("XDG_STATE_HOME", (dir + "/state").c_str(), 1);
	setenv("SIGNUM_STATE_DIR", (dir + "/state/signum").c_str(), 1);   // (a named state folder: the sync folders stay inside it too, state_dir.hpp)
	setenv("XDG_CONFIG_HOME", (dir + "/config").c_str(), 1);
	setenv("SIGNUM_KEY_DIR", (dir + "/config/signum/keys").c_str(), 1);
	setenv("SIGNUM_PAD_DIR", (dir + "/config/signum/pads").c_str(), 1);
	unsetenv("SIGNUM_CONFIG");   // (the training node's settings file is its own: below)
	// explicit paths: inside the training directory, or refused
	static const char *path_opts[] = {"--sync-dir", "--chat-dir", "--key-dir", "--pad-dir", "--address-book", "--station-log", "--cal", "--autocal-state", "--mqtt-pass-file"};
	for (int i = 1; i + 1 < argc; i++) {
		const std::string a = argv[i];
		for (const char *o : path_opts) {
			if (a != o) continue;
			const std::string v = argv[i + 1];
			if (a == "--station-log" && (v == "on" || v == "off" || v[0] == '-')) break;
			if (a == "--mqtt-pass-file") break;   // (read once: a secret, not a place this node writes)
			const std::string p = absolute(v);
			if (p.compare(0, dir.size() + 1, dir + "/") != 0) {
				std::fprintf(stderr, "%s %s: a training node keeps every file under its training directory %s (docs/md/training.md)\n", o, v.c_str(), dir.c_str());
				return 2;
			}
		}
		if (a == "--gw-mail" && std::string(argv[i + 1]) != "off") { std::fprintf(stderr, "--gw-mail: not in training (it would send real mail; docs/md/training.md)\n"); return 2; }
	}
	std::printf("[training] TRAINING network %s (from the %s): everything under %s, speed %s; no radio, sound card, PTT, rigctld, CAT or GPS is opened\n",
	            name.c_str(), src.c_str(), dir.c_str(), speed.c_str());
	return 0;
}

