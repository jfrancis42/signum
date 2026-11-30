// radio_select.hpp: which radio's settings to use (radio = auto|ic7300|ft891|none in the settings file, or
// --radio NAME): the radio's own options (StartConfig::radio_key) then come from radio-NAME.conf beside the
// settings file (docs/md/options.md "More than one radio").
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "radio/ft891.hpp"
#include "radio/ic7300.hpp"

#include <string>

namespace signum {

// radio = auto: the radio plugged in, told by its USB serial chip alone (nothing is sent to it): an IC-7300's
// CP210x names the radio; an FT-891 has a CP2105 (other radios with a CP2105 look the same: name it then).
inline std::string detect_radio(std::string &why, const std::string &root = "")
{
	const bool ic = !radio::ic7300::find(root).empty(), ft = !radio::ft891::find(root).empty();
	if (ic && ft) { why = "both an IC-7300 and an FT-891 (a CP2105 USB serial chip) are plugged in: name one, radio = ic7300 or radio = ft891"; return "none"; }
	if (ic) { why = "an IC-7300 is plugged in"; return "ic7300"; }
	if (ft) { why = "an FT-891 (a CP2105 USB serial chip) is plugged in"; return "ft891"; }
	why = "neither an IC-7300 nor an FT-891 is plugged in";
	return "none";
}

}  // namespace signum
