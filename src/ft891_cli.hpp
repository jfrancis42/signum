// ft891_cli.hpp: the command-line side of the FT-891 set-up (src/radio/ft891.hpp; docs/md/radio-ft891.md):
// --detect-ft891, --backup-ft891-settings, --configure-my-ft891-and-overwrite-its-settings, --restore-ft891-settings FILE,
// --ft891-serial N, --ft891-ptt digirig|usb, --ft891-power W, and for scripts the equally long
// --i-understand-this-overwrites-my-ft891-settings. One action per run; Signum exits afterwards.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <string>

namespace signum {

struct Ft891Args {
	bool detect = false, configure = false, backup = false, scripted = false;
	std::string restore, serial, config;   // config: --config FILE ("" = the default; "none" = --no-config)
	std::string ptt = "digirig";           // --ft891-ptt: digirig (SSB PTT SELECT = DAKY) or usb (RTS of the radio's Standard USB port)
	int power = 0;                         // --ft891-power W (with the set-up; 0 = the power is left as it is)
	bool any() const { return detect || backup || configure || !restore.empty(); }
};

// The FT-891 options in argv; false and a message on a bad combination.
bool ft891_args(int argc, char **argv, Ft891Args &a, std::string &err);

int ft891_main(const Ft891Args &a);

}  // namespace signum
