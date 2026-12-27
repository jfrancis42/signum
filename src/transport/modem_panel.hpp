// modem_panel.hpp: the front panel of a modem other than Signum's own (docs/md/gui.md "The panel for other modems",
// src/web/README.md "modem_panel"). Owner, 2026-12-27: every supported modem gets the virtual front panel back, with
// whatever lamps that modem honestly supports, the seven-segment throughput readouts for all of them, and the panel
// reconfigures itself once for each new modem (an exception to modelling one physical panel).
//
// Two parts, built by each transport adapter (Adapter::panel) and sent by the Station (station.cpp):
//   layout  what the panel has: a title, lamp groups and their lamps (the colours each can show, an engraved label per
//           colour, a tooltip saying what it means and where it comes from), the seven-segment readouts. Its key
//           changes when the modem's identity does (a modem connected, or it said what it is): only then does the GUI
//           rebuild the panel.
//   state   what it shows now: each lamp's colour, each readout's value, the two display lines, the link state.
//
// Honesty rules: a lamp exists only for something the modem (or Signum's own link on top of it) actually reports; a
// readout with no data during a link is sent without a value (the GUI shows dashes) and its tooltip says why; the
// common readouts (link time, chars in/out, char/min, to send) come from the Link's own counters, never from the modem.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace signum::transport {

struct PanelLamp {
	std::string id;
	std::vector<std::pair<char, std::string>> labels;   // the engraved labels, one per colour it can show: 'g' 'r' 'y'
	std::string tip;                                     // what it means and where it comes from
};

struct PanelGroup {
	std::string id, label;
	std::string slot;                                    // "crypto": the encryption group (docs/md/gui.md); "" otherwise
	std::vector<PanelLamp> lamps;
};

struct PanelReadout {
	std::string id, label;
	int cells = 5;                                       // digit cells
	std::string fmt = "int";                             // int | dec1 (one decimal) | time (seconds, H:MM:SS)
	std::string tip;
};

struct ModemPanel {
	// ---- layout ----
	std::string id;                                      // the adapter (Adapter::name()): which modem of this station
	std::string modem;                                   // vara | ardop | kiss | ax25 | pactor | internet | sim
	bool radio = true;                                   // a radio modem (internet and the training simulator: false)
	std::string title;                                   // what the modem is ("XARA FM v1.2.3", "ardopcf_1.0.4.1.3")
	std::string where;                                   // host:port or the serial port
	std::string note;                                    // one engraved line under the lamps ("" = none)
	std::vector<PanelGroup> groups;
	std::vector<PanelReadout> readouts;
	// the tooltips of the common readouts Chars out and To send: what "acknowledged" means through this modem
	std::string out_tip, queue_tip;
	// ---- state ----
	std::string link;                                    // "" (none) | "calling" | "connected"
	std::string line1, line2;                            // the display's two lines (16 characters each)
	std::map<std::string, std::string> lamp;             // id -> green | red | yellow (absent: dark)
	std::map<std::string, double> value;                 // readout id -> value (absent during a link: dashes)
	std::map<std::string, std::string> now;              // lamp or readout id -> what it says now (added to its tooltip)

	PanelGroup &group(const std::string &gid, const std::string &label, const std::string &slot = "");
	void add_lamp(const std::string &gid, const std::string &lid, std::vector<std::pair<char, std::string>> labels, const std::string &tip);
	void add_readout(const std::string &rid, const std::string &label, int cells, const std::string &fmt, const std::string &tip);
	bool has_lamp(const std::string &lid) const;
	void set(const std::string &lid, const char *colour) { if (colour && *colour) lamp[lid] = colour; else lamp.erase(lid); }
	std::string layout_json() const;
	std::string state_json() const;
	std::string key() const;                             // changes whenever the layout does
};

// For the adapters: the display's first line for a link ("CALL N0BBB", "LINK N0BBB") or the modem's own word in
// standby, and the second ("OUTGOING", "INCOMING", or the station's call).
void panel_lines(ModemPanel &p, const std::string &word, int link_state, bool caller, const std::string &far, const std::string &mycall);
// The Link group every modem has: Connect/Call (green linked, red calling).
void panel_connect_lamp(ModemPanel &p, const std::string &gid, const std::string &how);
// The encryption group (Secure, Verified, PQ) from a link's Info: internet always, a modem that encrypts (the slot
// for wrol-xara's modem-side encryption) when its adapter says so.
struct Info;
void panel_crypto_group(ModemPanel &p, const std::string &how);
void panel_crypto_state(ModemPanel &p, const Info *i);
std::string panel_clip(const std::string &s, size_t n = 16);

}  // namespace signum::transport
