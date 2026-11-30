// alsa_mixer.hpp: --alsa-mixer "NAME=VALUE;NAME=VALUE": mixer controls of the sound card set at every start, before
// the audio is opened. For an interface whose card has controls that matter to a modem and are lost when it is
// unplugged (a Digirig's C-Media chip: automatic gain control on, capture gain at its least). VALUE: on/off for a
// switch, a whole number (the control's own steps) or max for a volume; all channels alike. The card is the one of
// --alsa (plughw:CARD=X, hw:X, ...).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <alsa/asoundlib.h>

#include <cstdlib>
#include <string>
#include <vector>

namespace signum {

// "plughw:CARD=Device,DEV=0" -> "hw:CARD=Device"; "hw:2" -> "hw:2"; "" when no card can be read from it.
inline std::string mixer_card(const std::string &alsa)
{
	const size_t c = alsa.find(':');
	if (c == std::string::npos) return "";
	std::string rest = alsa.substr(c + 1);
	if (rest.compare(0, 5, "CARD=") == 0) rest = rest.substr(5);
	const size_t k = rest.find(',');
	if (k != std::string::npos) rest = rest.substr(0, k);
	return rest.empty() ? "" : "hw:" + rest;
}

// Each NAME=VALUE: its result line ("Auto Gain Control: off"); false when any failed.
inline bool apply_mixer(const std::string &alsa, const std::string &spec, std::vector<std::string> &lines)
{
	const std::string card = mixer_card(alsa);
	if (card.empty()) { lines.push_back("no card in --alsa " + alsa); return false; }
	snd_mixer_t *m = nullptr;
	if (snd_mixer_open(&m, 0) < 0) { lines.push_back("cannot open a mixer"); return false; }
	if (snd_mixer_attach(m, card.c_str()) < 0 || snd_mixer_selem_register(m, nullptr, nullptr) < 0 || snd_mixer_load(m) < 0) {
		snd_mixer_close(m);
		lines.push_back("cannot open the mixer of " + card);
		return false;
	}
	bool ok = true;
	size_t a = 0;
	while (a < spec.size()) {
		size_t e = spec.find(';', a);
		if (e == std::string::npos) e = spec.size();
		const std::string item = spec.substr(a, e - a);
		a = e + 1;
		const size_t eq = item.find('=');
		if (item.empty()) continue;
		if (eq == std::string::npos) { lines.push_back(item + ": NAME=VALUE expected"); ok = false; continue; }
		std::string full = item.substr(0, eq), val = item.substr(eq + 1);
		// the control's name as amixer shows it ("Mic Capture Volume"): the element "Mic", capture, volume
		bool cap = false, sw = false, vol = false;
		std::string name = full;
		auto cut = [&](const char *suffix) { const std::string s = suffix; if (name.size() > s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0) { name.erase(name.size() - s.size()); return true; } return false; };
		if (cut(" Capture Volume")) { cap = true; vol = true; }
		else if (cut(" Playback Volume")) vol = true;
		else if (cut(" Capture Switch")) { cap = true; sw = true; }
		else if (cut(" Playback Switch")) sw = true;
		snd_mixer_selem_id_t *sid;
		snd_mixer_selem_id_alloca(&sid);
		snd_mixer_selem_id_set_name(sid, name.c_str());
		snd_mixer_elem_t *el = snd_mixer_find_selem(m, sid);
		if (!el) { lines.push_back(full + ": no such control on " + card); ok = false; continue; }
		const bool on = val == "on" || val == "1", off = val == "off" || val == "0";
		int r = -1;
		if (!sw && !vol) {                                   // a plain switch ("Auto Gain Control")
			if (!on && !off) { lines.push_back(full + ": on or off"); ok = false; continue; }
			r = snd_mixer_selem_has_playback_switch(el) ? snd_mixer_selem_set_playback_switch_all(el, on)
			  : snd_mixer_selem_has_capture_switch(el) ? snd_mixer_selem_set_capture_switch_all(el, on) : -1;
		} else if (sw) {
			if (!on && !off) { lines.push_back(full + ": on or off"); ok = false; continue; }
			r = cap ? snd_mixer_selem_set_capture_switch_all(el, on) : snd_mixer_selem_set_playback_switch_all(el, on);
		} else {
			long lo = 0, hi = 0;
			if (cap) snd_mixer_selem_get_capture_volume_range(el, &lo, &hi); else snd_mixer_selem_get_playback_volume_range(el, &lo, &hi);
			char *x = nullptr;
			long v = val == "max" ? hi : std::strtol(val.c_str(), &x, 10);
			if (val != "max" && (x == val.c_str() || *x)) { lines.push_back(full + ": a whole number or max"); ok = false; continue; }
			if (v < lo || v > hi) { lines.push_back(full + ": " + val + " is outside " + std::to_string(lo) + "-" + std::to_string(hi)); ok = false; continue; }
			r = cap ? snd_mixer_selem_set_capture_volume_all(el, v) : snd_mixer_selem_set_playback_volume_all(el, v);
			val = std::to_string(v) + " of " + std::to_string(lo) + "-" + std::to_string(hi);
		}
		if (r < 0) { lines.push_back(full + ": " + snd_strerror(r)); ok = false; continue; }
		lines.push_back(full + ": " + val);
	}
	snd_mixer_close(m);
	return ok;
}

}  // namespace signum
