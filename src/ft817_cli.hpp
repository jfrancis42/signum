// ft817_cli.hpp: the FT-817 set-up actions on the command line (--detect-ft817, --backup-ft817-settings,
// --configure-my-ft817-and-overwrite-its-settings, --restore-ft817-settings). One action, then Signum exits.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include <string>

namespace signum {

struct Ft817Args {
	bool detect = false, backup = false, configure = false, scripted = false;
	bool no_cat = false;       // --ft817-no-cat: key by RTS only, no rigctld, frequency on the dial (no Pat QSY)
	std::string restore, serial, config;
	bool any() const { return detect || backup || configure || !restore.empty(); }
};

// Parse the FT-817 options. false (err) on a bad combination.
bool ft817_args(int argc, char **argv, Ft817Args &a, std::string &err);
// Run the chosen action. Returns the process exit code.
int ft817_main(const Ft817Args &a);

}  // namespace signum
