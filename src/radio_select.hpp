// radio_select.hpp: which radio's settings to use (radio = auto|ic7300|ft891|none in the settings file, or
// --radio NAME): the radio's own options (StartConfig::radio_key) then come from radio-NAME.conf beside the
// settings file (docs/md/options.md "More than one radio").
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "radio/ft817.hpp"
#include "radio/ft891.hpp"
#include "radio/ic7300.hpp"

#include <string>

namespace signum {

// radio = auto: the radio plugged in, told by its USB serial chip alone (nothing is sent to it): an IC-7300's
// CP210x names the radio; an FT-891 has a CP2105. An FT-817/818 has no USB of its own -- it is reached through a
// Digirig -- so a Digirig with NO FT-891 CP2105 is taken to be an FT-817 (its radio-ft817.conf is just the
// Digirig's own audio + RTS keying, which is right for any Digirig-on-a-radio; an FT-891's Digirig is the
// FT-891's, not a second radio).
inline std::string detect_radio(std::string &why, const std::string &root = "")
{
	const bool ic = !radio::ic7300::find(root).empty(), ft = !radio::ft891::find(root).empty();
	const bool ft817 = !ft && !radio::ft817::find_digirigs(root).empty();
	// Both plugged in: the IC-7300 (owner, 2026-12-06: "for now, default to the ic7300"). Giving up instead left the
	// service exiting and restarting every 5 s with no GUI to say why; radio = ft891 / ft817 names the other one.
	if (ic && (ft || ft817)) { why = std::string("an IC-7300 and an ") + (ft ? "FT-891" : "FT-817 (a Digirig)") + " are plugged in: using the IC-7300 (radio = " + (ft ? "ft891" : "ft817") + " for the other)"; return "ic7300"; }
	if (ic) { why = "an IC-7300 is plugged in"; return "ic7300"; }
	if (ft) { why = "an FT-891 (a CP2105 USB serial chip) is plugged in"; return "ft891"; }
	if (ft817) { why = "a Digirig is plugged in with no FT-891 or IC-7300: an FT-817/818 on the ACC jack"; return "ft817"; }
	why = "no IC-7300, FT-891 or Digirig (FT-817) is plugged in";
	return "none";
}

}  // namespace signum
