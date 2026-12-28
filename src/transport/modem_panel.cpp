// modem_panel.cpp: the front panel of every external modem (modem_panel.hpp, docs/md/gui.md "The panel for other
// modems"). One function per adapter, all here so that what each lamp means, and where it comes from, is in one place.
// The protocols were read from each modem's own documentation and sources for what it sends; nothing is copied.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "modem_panel.hpp"
#include "agw.hpp"
#include "ardop_modem.hpp"
#include "kiss_modem.hpp"
#include "scs_modem.hpp"
#include "sim.hpp"
#include "tcp.hpp"
#include "vara_modem.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

namespace signum::transport {

// ---- the description ------------------------------------------------------------------------------------------
PanelGroup &ModemPanel::group(const std::string &gid, const std::string &label, const std::string &slot)
{
	for (PanelGroup &g : groups) if (g.id == gid) return g;
	groups.push_back(PanelGroup{gid, label, slot, {}});
	return groups.back();
}

void ModemPanel::add_lamp(const std::string &gid, const std::string &lid, std::vector<std::pair<char, std::string>> labels, const std::string &tip)
{
	for (PanelGroup &g : groups)
		if (g.id == gid) { g.lamps.push_back(PanelLamp{lid, std::move(labels), tip}); return; }
}

void ModemPanel::add_readout(const std::string &rid, const std::string &label, int cells, const std::string &fmt, const std::string &tip)
{
	PanelReadout r;
	r.id = rid;
	r.label = label;
	r.cells = cells;
	r.fmt = fmt;
	r.tip = tip;
	readouts.push_back(r);
}

bool ModemPanel::has_lamp(const std::string &lid) const
{
	for (const PanelGroup &g : groups) for (const PanelLamp &l : g.lamps) if (l.id == lid) return true;
	return false;
}

static std::string q(const std::string &s) { return jsonm::quote(s); }

std::string ModemPanel::layout_json() const
{
	std::string j = "{\"modem\":" + q(modem) + ",\"radio\":" + (radio ? "true" : "false") + ",\"title\":" + q(title) + ",\"where\":" + q(where) +
	                ",\"note\":" + q(note) + ",\"groups\":[";
	for (size_t i = 0; i < groups.size(); i++) {
		const PanelGroup &g = groups[i];
		j += (i ? "," : "") + std::string("{\"id\":") + q(g.id) + ",\"label\":" + q(g.label) + (g.slot.empty() ? "" : ",\"slot\":" + q(g.slot)) + ",\"lamps\":[";
		for (size_t k = 0; k < g.lamps.size(); k++) {
			const PanelLamp &l = g.lamps[k];
			j += (k ? "," : "") + std::string("{\"id\":") + q(l.id) + ",\"labels\":[";
			for (size_t m = 0; m < l.labels.size(); m++) j += (m ? "," : "") + std::string("[") + q(std::string(1, l.labels[m].first)) + "," + q(l.labels[m].second) + "]";
			j += "],\"tip\":" + q(l.tip) + "}";
		}
		j += "]}";
	}
	j += "],\"readouts\":[";
	for (size_t i = 0; i < readouts.size(); i++) {
		const PanelReadout &r = readouts[i];
		j += (i ? "," : "") + std::string("{\"id\":") + q(r.id) + ",\"label\":" + q(r.label) + ",\"cells\":" + std::to_string(r.cells) + ",\"fmt\":" + q(r.fmt) +
		     ",\"tip\":" + q(r.tip) + "}";
	}
	return j + "]}";
}

std::string ModemPanel::state_json() const
{
	std::string j = "{\"link\":" + q(link) + ",\"lines\":[" + q(line1) + "," + q(line2) + "],\"lamps\":{";
	bool f = true;
	for (const auto &kv : lamp) { j += (f ? "" : ",") + q(kv.first) + ":" + q(kv.second); f = false; }
	j += "},\"values\":{";
	f = true;
	for (const auto &kv : value) {
		if (!std::isfinite(kv.second)) continue;
		char b[40];
		std::snprintf(b, sizeof b, "%.10g", kv.second);
		j += (f ? "" : ",") + q(kv.first) + ":" + b;
		f = false;
	}
	j += "},\"now\":{";
	f = true;
	for (const auto &kv : now) { j += (f ? "" : ",") + q(kv.first) + ":" + q(kv.second); f = false; }
	return j + "}}";
}

std::string ModemPanel::key() const
{
	// (the layout itself, hashed: any change to it is a new key)
	const std::string l = id + "\n" + layout_json();
	uint64_t h = 1469598103934665603ull;
	for (unsigned char c : l) { h ^= c; h *= 1099511628211ull; }
	char b[24];
	std::snprintf(b, sizeof b, "%016llx", (unsigned long long)h);
	return b;
}

std::string panel_clip(const std::string &s, size_t n)
{
	std::string o;
	for (char c : s) o += (c >= 32 && c < 127) ? char(std::toupper((unsigned char)c)) : ' ';
	return o.substr(0, n);
}

void panel_lines(ModemPanel &p, const std::string &word, int link_state, bool caller, const std::string &far, const std::string &mycall)
{
	if (link_state == 2) { p.line1 = panel_clip("LINK " + far); p.line2 = caller ? "OUTGOING" : "INCOMING"; }
	else if (link_state == 1) { p.line1 = panel_clip("CALL " + far); p.line2 = caller ? "OUTGOING" : "INCOMING"; }
	else { p.line1 = panel_clip(word); p.line2 = panel_clip(mycall); }
}

void panel_connect_lamp(ModemPanel &p, const std::string &gid, const std::string &how)
{
	p.add_lamp(gid, "conn", {{'g', "Connect"}, {'r', "Call"}},
	           "Connect (green): a link with the other station is up. Call (red): a call is in progress. " + how);
}

// The link state from the adapter's link (panel_link): 0 none, 1 calling, 2 up.
static int link_state(const std::shared_ptr<Link> &l)
{
	if (!l) return 0;
	const State s = l->view().state;
	return s == State::CONNECTED ? 2 : s == State::CALLING ? 1 : 0;
}

static void common_link(ModemPanel &p, const std::shared_ptr<Link> &l, const std::string &word, const std::string &mycall)
{
	const int ls = link_state(l);
	p.link = ls == 2 ? "connected" : ls == 1 ? "calling" : "";
	p.set("conn", ls == 2 ? "green" : ls == 1 ? "red" : "");
	const Link::View v = l ? l->view() : Link::View();
	panel_lines(p, word, ls, v.caller, v.remote, mycall);
}

void panel_crypto_group(ModemPanel &p, const std::string &how)
{
	p.group("crypto", "Crypto", "crypto");
	p.add_lamp("crypto", "key", {{'g', "Key"}, {'r', "Fail"}},
	           "Key (blinking amber): the encryption set-up of this link is running; green: keys agreed; red: the set-up failed (the link is ended, "
	           "nothing was sent in clear). Dark: no encrypted session. " + how);
	p.add_lamp("crypto", "secure", {{'g', "Secure"}}, "Secure (green): this link's traffic is encrypted. Dark: it is not. " + how);
	p.add_lamp("crypto", "verified", {{'g', "Verified"}, {'y', "Unverified"}},
	           "Verified (green): the other station's key is one you verified (compared the fingerprint or the SAS by voice). Unverified (amber): "
	           "an encrypted link with a key not verified (first contact, or accepted without checking). Dark: no encrypted session. " + how);
}

void panel_crypto_state(ModemPanel &p, const Info *i)
{
	if (!i || !i->encrypted) return;
	p.set("key", "green");
	p.set("secure", "green");
	p.set("verified", i->authenticated ? "green" : "yellow");
	if (!i->sas.empty()) p.now["verified"] = "SAS " + i->sas + (i->peer_key.empty() ? "" : ", their key " + i->peer_key);
}

// ---- the default: any adapter without a panel of its own -------------------------------------------------------
void Adapter::panel(ModemPanel &p, double) const
{
	p.modem = "other";
	p.title = name();
	p.group("link", "Link");
	panel_connect_lamp(p, "link", "");
	common_link(p, panel_link(), "STBY", "");
}

// ---- VARA and every modem that speaks its host protocol --------------------------------------------------------
// Lines read here besides the ones the link needs (vara_modem.cpp): SN <dB> (XARA, VARA, Data2G and Aether send it as
// they decode; Mercury and Ion HF answer it only when asked, so it is asked every 5 s during a link), BITRATE (<level>)
// <bps> [bps] [TX|RX] (XARA, VARA, Data2G, Aether, Mercury: Mercury writes no direction, and the PTT at that moment
// tells which way it was), PENDING / CANCELPENDING, the CONNECTED line's bandwidth word, BUSY, REGISTERED.
static std::vector<std::string> words_of(const std::string &l)
{
	std::vector<std::string> w;
	size_t i = 0;
	while (i < l.size()) {
		while (i < l.size() && std::isspace((unsigned char)l[i])) i++;
		size_t j = i;
		while (j < l.size() && !std::isspace((unsigned char)l[j])) j++;
		if (j > i) w.push_back(l.substr(i, j - i));
		i = j;
	}
	return w;
}

static bool sn_polled(const VaraQuirk *qk) { return qk && (!std::strcmp(qk->id, "mercury") || !std::strcmp(qk->id, "ion-hf")); }

bool VaraModemAdapter::panel_line(const std::string &line, double now)
{
	const std::vector<std::string> w = words_of(line);
	if (w.empty()) return false;
	const std::string k = upper(w[0]);
	if (k == "SN" && w.size() >= 2) {
		char *e = nullptr;
		const double v = std::strtod(w[1].c_str(), &e);
		if (e != w[1].c_str() && std::isfinite(v)) {
			pi_.snr = v;
			pi_.t_snr = now;
			if (v != 0) pi_.snr_nonzero = true;
		}
		const bool ours = pi_.poll_wait;
		pi_.poll_wait = false;
		return ours;
	}
	if (k == "WRONG" && pi_.poll_wait && now - pi_.t_poll < 5) { pi_.poll_wait = false; return true; }   // (no S/N yet: Ion HF says WRONG)
	if (k == "BITRATE") {
		int lv = 0;
		long bps = -1;
		int dir = 0;   // 1 TX, -1 RX, 0 not said
		for (size_t i = 1; i < w.size(); i++) {
			const std::string u = upper(w[i]);
			if (u.size() > 2 && u.front() == '(' && u.back() == ')') lv = std::atoi(u.c_str() + 1);
			else if (u == "TX") dir = 1;
			else if (u == "RX") dir = -1;
			else if (u != "BPS" && std::isdigit((unsigned char)u[0]) && bps < 0) bps = std::atol(u.c_str());
		}
		if (dir == 0) dir = ptt_ ? 1 : -1;   // (Mercury: no direction written; keyed = a frame it sent)
		if (lv > 0) pi_.level = lv;
		if (bps >= 0) (dir > 0 ? pi_.bps_tx : pi_.bps_rx) = bps;
		return false;
	}
	if (k == "PENDING") pi_.t_pending = now;
	else if (k == "CANCELPENDING") pi_.t_pending = 0;
	else if (k == "BUSY") pi_.seen_busy = true;
	else if (k == "REGISTERED") pi_.registered = true;
	else if (k == "CONNECTED" && w.size() >= 3) {   // a new link: what the last one reported is not this one's
		pi_.t_pending = 0;
		pi_.t_snr = 0;
		pi_.snr_nonzero = false;
		pi_.level = 0;
		pi_.bps_tx = pi_.bps_rx = -1;
		pi_.bw_word = w.size() > 3 ? upper(w.back()) : "";
	}
	return false;
}

void VaraModemAdapter::panel_pump(double now)
{
	if (!up_) { pi_.seen_busy = false; pi_.poll_wait = false; pi_.t_pending = 0; return; }
	if (pi_.poll_wait && now - pi_.t_poll > 5) pi_.poll_wait = false;   // (no answer: ask again later)
	if (!sn_polled(quirk_) || !link_ || link_->st_ != State::CONNECTED || pi_.poll_wait || now - pi_.t_poll < 5) return;
	send_cmd("SN");
	pi_.t_poll = now;
	pi_.poll_wait = true;
}

void VaraModemAdapter::panel(ModemPanel &p, double now) const
{
	p.modem = "vara";
	p.where = where();
	// the title: what the modem said to VERSION (its answer proper, after Mercury's VARA line), else what it is taken for
	std::string t = identity_;
	if (t.find(" | ") != std::string::npos) t = t.substr(t.rfind(" | ") + 3);
	if (upper(t).compare(0, 8, "VERSION ") == 0) t = t.substr(8);
	const bool wrol = quirk_ && (quirk_->flags & VQ_WROL) && mc_.ext;
	if (wrol && !mc_.software.empty()) t = mc_.software;   // (its VERSION answer is in the Modem lamp's tooltip)
	p.title = !t.empty() ? t : std::string(hf ? "VARA HF" : "VARA FM") + " protocol modem";
	const std::string from = "From the modem's command port (" + where() + ").";
	p.group("modem", "Modem");
	p.add_lamp("modem", "mdm", {{'g', "Modem"}, {'r', "Lost"}, {'y', "Ident"}},
	           "Modem (green): connected to the modem's command and data ports, and it said what it is (VERSION). Ident (amber): connected, waiting "
	           "for its answer. Lost (red): not connected (why: the Now line above).");
	p.add_lamp("modem", "alive", {{'g', "Alive"}}, "Alive (green): the modem's IAMALIVE keep-alive line came in the last 3 minutes. Dark: none heard (not every "
	           "modem of this protocol sends it). " + from);
	// Registered means a licensed copy only on VARA and XARA (which answers in VARA's words); Mercury, Data2G, Aether and
	// the others say REGISTERED <call> only to acknowledge MYCALL, so the lamp would mean nothing there and is not shown
	const bool reg_lamp = !quirk_ || std::string(quirk_->id).compare(0, 4, "vara") == 0;
	if (reg_lamp)
		p.add_lamp("modem", "reg", {{'g', "Registered"}}, "Registered (green): the modem said REGISTERED: a registered (licensed) copy of VARA or XARA. "
		           "Dark: it has not said so (an unregistered copy). " + from);
	p.add_lamp("modem", "listen", {{'g', "Listen"}}, "Listen (green): Signum told the modem to answer calls (LISTEN ON), because it listens for sync calls. Dark: LISTEN OFF.");
	p.group("chan", "Channel");
	p.add_lamp("chan", "busy", {{'g', "Free"}, {'r', "Busy"}}, "Free (green) / Busy (red): the modem's own busy detector, its last BUSY ON or BUSY OFF line. "
	           "Dark until it has sent one. " + from);
	p.group("link", "Link");
	panel_connect_lamp(p, "link", "The modem's CONNECTED and DISCONNECTED lines.");
	p.add_lamp("link", "pend", {{'y', "Pending"}}, "Pending (amber): the modem heard the start of a call (PENDING) and is checking whether it is for this "
	           "station; dark after CANCELPENDING, CONNECTED or 10 s. " + from);
	p.add_lamp("link", "tx", {{'r', "TX"}}, "TX (red): the modem keys the transmitter (its PTT ON line; dark after PTT OFF). " + from);
	if (wrol) panel_crypto_group(p, "wrol-xara's own encryption, between the two modems, as its host port reports it (CRYPTO STATUS and its CRYPTO lines).");
	p.add_readout("snr", "S/N dB", 4, "dec1", "The S/N the modem reports (its SN lines), in its own measure. XARA, VARA, Data2G and Aether send it as they decode; "
	              "Mercury and Ion HF only when asked, so Signum asks every 5 s during a link. Dashes: the modem has reported none on this link "
	              "(VardeFM never does; Mercury's 0.0 before its first measurement is not shown).");
	p.add_readout("lvl", "Level", 3, "int", "The speed level (or mode code: Mercury) of the modem's last BITRATE line on this link. Dashes: none yet, or this modem "
	              "sends no BITRATE (VardeFM, Ion HF).");
	p.add_readout("bpstx", "Bit/s TX", 5, "int", "The bit rate of the modem's last BITRATE line for what it sent (TX). Mercury writes no direction: "
	              "the PTT at that moment is taken as the direction. Dashes: none on this link.");
	p.add_readout("bpsrx", "Bit/s RX", 5, "int", "The bit rate of the modem's last BITRATE line for what it received (RX). Dashes: none on this link.");
	p.add_readout("bw", "Bandw. Hz", 4, "int", "The link's bandwidth as the modem's CONNECTED line gave it. Dashes: no number given (VARA FM says NARROW or WIDE, "
	              "shown in the tooltip; some modems give none).");
	p.add_readout("buf", "Modem buf", 6, "int", "Bytes the modem still has to send, its last BUFFER line. " + from);
	p.out_tip = "Characters sent: given to the modem and no longer in its buffer (its BUFFER count went down past them), which the modem counts as delivered.";
	p.queue_tip = "Characters not yet delivered: waiting in Signum (no more than the window is given to the modem at a time) plus those in the modem's buffer.";
	// ---- state
	p.set("mdm", !up_ ? "red" : ident_done_ ? "green" : "yellow");
	p.now["mdm"] = !up_ ? (err_.empty() ? "not connected yet" : err_) : !ident_done_ ? "waiting for VERSION" :
	               std::string(quirk_ ? std::string("known as ") + quirk_->id : "not in the table of known modems") + ", " + (hf ? "HF" : "FM") +
	               (identity_.empty() ? "" : "; it said " + identity_);
	if (up_ && t_alive_ > 0 && now - t_alive_ < 180) p.set("alive", "green");
	if (t_alive_ > 0) p.now["alive"] = "last IAMALIVE " + num(now - t_alive_, 0) + " s ago";
	if (reg_lamp && up_ && pi_.registered) p.set("reg", "green");
	if (up_ && listen_sent_ == 1) p.set("listen", "green");
	if (up_ && pi_.seen_busy) p.set("busy", busy_ ? "red" : "green");
	if (up_ && pi_.t_pending > 0 && now - pi_.t_pending < 10) p.set("pend", "yellow");
	if (up_ && ptt_) p.set("tx", "red");
	// the standby line: the modem's short name, its band when that fits in the display's 16 characters
	std::string nm = quirk_ ? quirk_->id : "vara";
	for (const char *sfx : {"-hf", "-fm"})
		if (nm.size() > 3 && nm.compare(nm.size() - 3, 3, sfx) == 0) nm.resize(nm.size() - 3);
	std::string word = "STBY " + nm;
	if (word.size() + 3 <= 16) word += hf ? " HF" : " FM";
	common_link(p, link_, word, wire_call());
	if (!up_) p.line2 = "NO MODEM";
	if (wrol && link_) {
		const std::string &s = mc_.state;
		p.set("key", s == "secure" ? "green" : s == "failed" ? "red" : s == "handshake" ? "yellow" : "");
		p.now["key"] = "state: " + s + (mc_.method.empty() ? "" : ", " + mc_.method) + (mc_.why.empty() ? "" : " (" + mc_.why + ")");
		if (s == "secure") {
			p.set("secure", "green");
			p.set("verified", mc_.verified ? "green" : "yellow");
			p.now["verified"] = (mc_.sas.empty() ? std::string() : "SAS " + group4(mc_.sas)) + (mc_.peer_fp.empty() ? "" : ", their key " + group4(mc_.peer_fp));
		}
	}
	if (p.link != "connected") return;
	if (pi_.t_snr > 0 && (pi_.snr_nonzero || !quirk_ || std::strcmp(quirk_->id, "mercury"))) {
		p.value["snr"] = pi_.snr;
		p.now["snr"] = "reported " + num(now - pi_.t_snr, 0) + " s ago";
	}
	if (pi_.level > 0) p.value["lvl"] = pi_.level;
	if (pi_.bps_tx >= 0) p.value["bpstx"] = double(pi_.bps_tx);
	if (pi_.bps_rx >= 0) p.value["bpsrx"] = double(pi_.bps_rx);
	if (link_->bw_ > 0) p.value["bw"] = link_->bw_;
	else if (!pi_.bw_word.empty()) p.now["bw"] = "the modem said " + pi_.bw_word;
	p.value["buf"] = double(buffer_ < 0 ? 0 : buffer_);
}

// ---- ardopcf -------------------------------------------------------------------------------------------------------
// ardopcf's host protocol (its docs/Host_Interface_Commands.md) reports, unasked: NEWSTATE (DISC, ISS, IRS, IDLE,
// IRStoISS, ...), PTT TRUE/FALSE, BUSY TRUE/FALSE (only in DISC), BUFFER, PENDING/CANCELPENDING, CONNECTED <call> <bw>.
// It reports no S/N, frame type, speed or repeats during an ARQ link (S/N only in PING/PINGACK, not used here).
void ArdopModemAdapter::panel(ModemPanel &p, double now) const
{
	p.modem = "ardop";
	p.where = where();
	p.title = identity_.empty() ? "ardopcf (ARDOP)" : identity_;
	p.note = "ardopcf reports no S/N, speed level or repeats during a link";
	const std::string from = "From ardopcf's command port (" + where() + ").";
	p.group("modem", "Modem");
	p.add_lamp("modem", "mdm", {{'g', "Modem"}, {'r', "Lost"}, {'y', "Ident"}},
	           "Modem (green): connected to ardopcf's command and data ports, and it said it is ardopcf (VERSION). Ident (amber): connected, waiting for "
	           "that. Lost (red): not connected (why: the Now line above).");
	p.add_lamp("modem", "listen", {{'g', "Listen"}}, "Listen (green): Signum told ardopcf to answer calls (LISTEN TRUE), because it listens for sync calls.");
	p.group("chan", "Channel");
	p.add_lamp("chan", "busy", {{'g', "Free"}, {'r', "Busy"}}, "Free (green) / Busy (red): ardopcf's busy detector (BUSY TRUE / FALSE), which it reports only "
	           "outside a link. Dark until it has sent one, and during a link. " + from);
	p.group("link", "Link");
	panel_connect_lamp(p, "link", "ardopcf's CONNECTED and DISCONNECTED lines.");
	p.add_lamp("link", "send", {{'g', "Send"}, {'r', "Chg-over"}}, "Send (green): this station holds the sending side (NEWSTATE ISS). Chg-over (red): the "
	           "sending side is changing over to us (IRStoISS). " + from);
	p.add_lamp("link", "recv", {{'g', "Receive"}}, "Receive (green): the other station sends, we receive (NEWSTATE IRS). " + from);
	p.add_lamp("link", "idle", {{'y', "Idle"}}, "Idle (amber): a link with nothing to send either way (NEWSTATE IDLE). " + from);
	p.add_lamp("link", "pend", {{'y', "Pending"}}, "Pending (amber): ardopcf heard the start of a call or a ping (PENDING) and is checking whether it is for this "
	           "station; dark after CANCELPENDING, CONNECTED or 10 s. " + from);
	p.add_lamp("link", "tx", {{'r', "TX"}}, "TX (red): ardopcf keys the transmitter (PTT TRUE; dark after PTT FALSE). " + from);
	p.add_readout("bw", "Bandw. Hz", 4, "int", "The link's bandwidth as ardopcf's CONNECTED line gave it (the two stations' common ARQ bandwidth).");
	p.add_readout("buf", "Modem buf", 6, "int", "Bytes ardopcf still has to send (its BUFFER line; Signum asks every 2 s while it holds any).");
	p.add_readout("turns", "Turns", 4, "int", "How often the sending side changed on this link (NEWSTATE between ISS and IRS): half duplex, each turn costs a changeover.");
	p.out_tip = "Characters sent: given to ardopcf and no longer in its buffer (BUFFER), which ardopcf counts as acknowledged by the other station.";
	p.queue_tip = "Characters not yet acknowledged: waiting in Signum (no more than the window is given at a time) plus those in ardopcf's buffer.";
	const bool ok = up_ && verified_;
	p.set("mdm", !up_ ? "red" : verified_ ? "green" : "yellow");
	p.now["mdm"] = !up_ ? (err_.empty() ? "not connected yet" : err_) : verified_ ? "state " + (state_.empty() ? std::string("?") : state_) : "waiting for VERSION";
	if (ok && listen_sent_ == 1) p.set("listen", "green");
	const bool in_link = link_ && link_->st_ == State::CONNECTED;
	if (ok && seen_busy_ && !in_link) p.set("busy", busy_ ? "red" : "green");
	if (ok && in_link) {
		if (state_ == "ISS") p.set("send", "green");
		else if (state_ == "IRSTOISS") p.set("send", "red");
		if (state_ == "IRS") p.set("recv", "green");
		if (state_ == "IDLE") p.set("idle", "yellow");
	}
	if (ok && t_pending_ > 0 && now - t_pending_ < 10) p.set("pend", "yellow");
	if (ok && ptt_) p.set("tx", "red");
	common_link(p, link_, "STBY ARDOP", wire_call());
	if (!up_) p.line2 = "NO MODEM";
	if (in_link && !state_.empty()) p.line1 = panel_clip(state_ + " " + link_->far_);
	if (!in_link) return;
	if (link_->bw_ > 0) p.value["bw"] = link_->bw_;
	p.value["buf"] = double(buffer_ < 0 ? 0 : buffer_);
	p.value["turns"] = double(turns_);
}

// ---- a KISS modem with Signum's own ARQ on top -------------------------------------------------------------------
// KISS moves frames and says nothing back: no PTT, no S/N, no busy channel, no identity. Everything here is Signum's
// own link (kiss_arq.hpp) or the frames it sees pass.
void KissModemAdapter::panel(ModemPanel &p, double now) const
{
	p.modem = "kiss";
	p.where = where();
	p.title = serial ? "KISS modem (serial)" : "KISS modem (TCP)";
	p.note = "KISS reports nothing back: no TX, S/N or busy channel; the link is Signum's own ARQ";
	p.group("modem", "Modem");
	p.add_lamp("modem", "mdm", {{'g', "Modem"}, {'r', "Lost"}, {'y', "Opening"}},
	           std::string("Modem (green): the KISS port is open") + (serial ? " (and the TNC in KISS mode)" : "") + ". Opening (amber): connecting" +
	           (serial ? " or putting the TNC into KISS mode" : "") + ". Lost (red): not open (why: the Now line above).");
	p.add_lamp("modem", "listen", {{'g', "Listen"}}, "Listen (green): Signum answers calls through this modem, because it listens for sync calls.");
	p.group("chan", "Channel");
	p.add_lamp("chan", "heard", {{'g', "Heard"}}, "Heard (green, a flash): the modem passed up a frame it decoded, from any station, in the last half second.");
	p.group("link", "Link");
	panel_connect_lamp(p, "link", "Signum's own link over KISS (both stations must be Signum).");
	p.add_lamp("link", "fout", {{'g', "Frame out"}}, "Frame out (green, a flash): Signum handed one of its frames to the modem in the last half second. "
	           "Not the transmitter: KISS does not say when, or whether, the modem keys it.");
	p.add_lamp("link", "fin", {{'g', "Frame in"}}, "Frame in (green, a flash): a frame of Signum's link protocol for this station arrived in the last half second.");
	p.add_lamp("link", "wait", {{'y', "Waiting"}}, "Waiting (amber): a frame asking for an answer (POLL) is out; no new frame goes until the other station answers.");
	p.add_lamp("link", "resent", {{'r', "Resent"}}, "Resent (red, 3 s): a frame was sent again: the other station did not acknowledge it.");
	p.add_lamp("link", "tmo", {{'r', "Timeout"}}, "Timeout (red, 3 s): nothing came back in time; the oldest frame goes again, and after 8 timeouts in a row the link is given up.");
	p.add_readout("rate", "Rate B/s", 5, "int", "The link's speed as Signum measures it (air bytes a second, fitted to the round trips). Dashes: not measured yet.");
	p.add_readout("lat", "Latency s", 4, "dec1", "The fixed part of a round trip (the modem's and the radios' delays), fitted with the rate. Dashes: not measured yet.");
	p.add_readout("fly", "In flight", 3, "int", "Frames sent and not yet acknowledged (at most the window).");
	p.add_readout("sent", "Frames out", 6, "int", "Data frames sent on this link, repeats included.");
	p.add_readout("resent", "Resent", 5, "int", "Data frames sent again on this link.");
	p.add_readout("tmo", "Timeouts", 4, "int", "Times nothing came back in time on this link.");
	p.out_tip = "Characters sent and acknowledged by the other station (Signum's own ARQ).";
	p.queue_tip = "Characters given and not yet acknowledged by the other station.";
	p.set("mdm", phase_ == READY ? "green" : phase_ == CLOSED ? "red" : "yellow");
	p.now["mdm"] = phase_ == READY ? std::to_string(frames_in_) + " frames in, " + std::to_string(frames_out_) + " out" + (last_heard_.empty() ? "" : ", last heard " + last_heard_)
	                                : err_.empty() ? "not open yet" : err_;
	if (phase_ == READY && want_listen_) p.set("listen", "green");
	if (phase_ == READY && t_heard_ > 0 && now - t_heard_ < 0.5) p.set("heard", "green");
	const kiss::Arq *a = link_ ? &link_->arq : nullptr;
	if (a && t_out_ > 0 && now - t_out_ < 0.5) p.set("fout", "green");
	if (a && t_ours_ > 0 && now - t_ours_ < 0.5) p.set("fin", "green");
	if (a && a->awaiting_answer()) p.set("wait", "yellow");
	if (a && t_resent_ > 0 && now - t_resent_ < 3) p.set("resent", "red");
	if (a && t_tmo_ > 0 && now - t_tmo_ < 3) p.set("tmo", "red");
	common_link(p, link_, "STBY KISS", wire_call());
	if (phase_ != READY) p.line2 = "NO MODEM";
	if (p.link != "connected") return;
	if (a->rtt_samples() > 0) {
		p.value["rate"] = a->rate();
		p.value["lat"] = a->latency();
		p.now["rate"] = std::to_string(a->rtt_samples()) + " round trips measured";
	}
	p.value["fly"] = double(a->frames_in_flight());
	p.value["sent"] = double(a->sent_frames());
	p.value["resent"] = double(a->resent_frames());
	p.value["tmo"] = double(a->timeouts());
}

// ---- Dire Wolf through AGW ------------------------------------------------------------------------------------------
// Dire Wolf runs AX.25 itself; over AGW it tells: the link's unacknowledged frames ('Y'), the port's frames waiting for
// the transmitter ('y'), and with monitoring on ('m') every frame it decodes on the channel in its monitor format
// ("<I S3 R2 pid=F0 Len=256 P=0 >", "<RR R4 P=1 >", "<REJ R2 ...>"). It reports no PTT, S/N or audio level.
static int mon_field(const std::string &d, const char *key)
{
	const size_t at = d.find(key);
	return at == std::string::npos ? -1 : std::atoi(d.c_str() + at + std::strlen(key));
}

void AgwAdapter::panel_mon(char kind, int prt, const std::string &frm, const std::string &to, const std::string &data)
{
	const double now = mono_now();
	if (kind == 'Y' && data.size() >= 4) {
		mon_.y_link = long(uint32_t(uint8_t(data[0])) | (uint32_t(uint8_t(data[1])) << 8) | (uint32_t(uint8_t(data[2])) << 16) | (uint32_t(uint8_t(data[3])) << 24));
		return;
	}
	if (kind == 'y' && data.size() >= 4) {
		mon_.y_port = long(uint32_t(uint8_t(data[0])) | (uint32_t(uint8_t(data[1])) << 8) | (uint32_t(uint8_t(data[2])) << 16) | (uint32_t(uint8_t(data[3])) << 24));
		return;
	}
	if ((kind != 'I' && kind != 'S' && kind != 'U') || prt != channel) return;
	mon_.t_heard = now;
	const std::string wc = wire_call();
	if (to != wc) return;
	auto it = links_.find(frm);
	if (it == links_.end() || it->second->st_ != State::CONNECTED) return;
	if (mon_.far != frm) { const double th = mon_.t_heard; const long yp = mon_.y_port; const double ty = mon_.t_yport; mon_ = Mon(); mon_.t_heard = th; mon_.y_port = yp; mon_.t_yport = ty; mon_.far = frm; }
	const std::string d = data.substr(0, data.find('>') == std::string::npos ? std::min<size_t>(data.size(), 200) : data.find('>') + 1);
	if (d.find("P=1") != std::string::npos && kind == 'S') mon_.t_poll = now;
	if (kind == 'I') {
		mon_.t_iin = now;
		mon_.iin++;
		const int ns = mon_field(d, "<I S");
		if (ns >= 0 && ns == mon_.last_ns) mon_.repeats++;
		if (ns >= 0) mon_.last_ns = ns;
	} else if (d.find("<REJ") != std::string::npos || d.find("<SREJ") != std::string::npos) { mon_.t_rej = now; mon_.rejects++; }
	else if (d.find("<RNR") != std::string::npos) mon_.t_rnr = now;
	else if (d.find("<RR") != std::string::npos) mon_.t_rnr = 0;
}

std::shared_ptr<Link> AgwAdapter::panel_link() const
{
	std::shared_ptr<Link> calling;
	for (auto &kv : links_) {
		if (kv.second->st_ == State::CONNECTED) return kv.second;
		if (kv.second->st_ == State::CALLING && !calling) calling = kv.second;
	}
	return calling;
}

void AgwAdapter::panel(ModemPanel &p, double now) const
{
	p.modem = "ax25";
	p.where = where();
	p.title = "Dire Wolf (AGW), AX.25";   // (its AGW version answer is AGWPE's, not its own: in the Modem lamp's tooltip)
	p.note = "Dire Wolf reports no TX, S/N or audio level over AGW";
	const std::string mon = "From Dire Wolf's monitoring of the channel (the frames it decodes).";
	p.group("modem", "Modem");
	p.add_lamp("modem", "mdm", {{'g', "Modem"}, {'r', "Lost"}}, "Modem (green): connected to Dire Wolf's AGW port. Lost (red): not connected (why: the Now line above).");
	p.add_lamp("modem", "listen", {{'g', "Listen"}}, "Listen (green): this station's call is registered with Dire Wolf ('X'), so it answers AX.25 calls to it.");
	p.group("chan", "Channel");
	p.add_lamp("chan", "heard", {{'g', "Heard"}}, "Heard (green, a flash): Dire Wolf decoded a frame on this radio channel, from any station, in the last half second. " + mon);
	p.group("link", "Link");
	panel_connect_lamp(p, "link", "Dire Wolf's connect and disconnect reports.");
	p.add_lamp("link", "fin", {{'g', "Frame in"}}, "Frame in (green, a flash): an information frame from the other station of this link, in the last half second. " + mon);
	p.add_lamp("link", "unack", {{'y', "Unacked"}}, "Unacked (amber): frames given to Dire Wolf for this link and not yet acknowledged by the other station "
	           "(its 'Y' count, asked every half second while any are out).");
	p.add_lamp("link", "rej", {{'r', "Reject"}}, "Reject (red, 3 s): the other station asked for frames again (REJ or SREJ). " + mon);
	p.add_lamp("link", "rnr", {{'y', "Not ready"}}, "Not ready (amber): the other station said it cannot take more now (RNR), until its next RR. " + mon);
	p.add_lamp("link", "poll", {{'y', "Poll"}}, "Poll (amber, 3 s): the other station asked for our state (a frame with P=1): it waited for an acknowledgement. " + mon);
	p.add_readout("unack", "Unacked", 3, "int", "Frames of this link not yet acknowledged by the other station (Dire Wolf's last 'Y' answer).");
	p.add_readout("toair", "To air", 3, "int", "Frames waiting on this radio port for the transmitter (Dire Wolf's 'y' answer, every second during a link).");
	p.add_readout("iin", "Frames in", 6, "int", "Information frames from the other station on this link. " + mon);
	p.add_readout("rpt", "Repeats in", 5, "int", "Of them, frames the other station sent again (a sequence number already seen). " + mon);
	p.add_readout("rej", "Rejects", 4, "int", "REJ and SREJ frames from the other station on this link. " + mon);
	p.out_tip = "Characters sent and acknowledged by the other station (Dire Wolf's outstanding-frame count no longer holds them).";
	p.queue_tip = "Characters not yet acknowledged: waiting in Signum plus those Dire Wolf holds unacknowledged.";
	const bool up = fd_ >= 0 && !connecting_;
	p.set("mdm", up ? "green" : "red");
	p.now["mdm"] = up ? (identity_.empty() ? std::string("connected") : "connected; its AGW version answer: " + identity_.substr(identity_.compare(0, 4, "AGW ") == 0 ? 4 : 0) + " (the AGWPE version it emulates)") : err_.empty() ? "not connected yet" : err_;
	if (up && registered_) p.set("listen", "green");
	if (up && mon_.t_heard > 0 && now - mon_.t_heard < 0.5) p.set("heard", "green");
	const std::shared_ptr<Link> l = panel_link();
	common_link(p, l, "STBY AX.25", wire_call());
	if (!up) p.line2 = "NO MODEM";
	if (p.link != "connected") return;
	const bool mine = !mon_.far.empty() && mon_.far == static_cast<const AgwLink *>(l.get())->far_;
	if (mine && now - mon_.t_iin < 0.5) p.set("fin", "green");
	if (mon_.y_link > 0) p.set("unack", "yellow");
	if (mine && mon_.t_rej > 0 && now - mon_.t_rej < 3) p.set("rej", "red");
	if (mine && mon_.t_rnr > 0) p.set("rnr", "yellow");
	if (mine && mon_.t_poll > 0 && now - mon_.t_poll < 3) p.set("poll", "yellow");
	if (mon_.y_link >= 0) p.value["unack"] = double(mon_.y_link);
	if (mon_.y_port >= 0) p.value["toair"] = double(mon_.y_port);
	p.value["iin"] = double(mine ? mon_.iin : 0);
	p.value["rpt"] = double(mine ? mon_.repeats : 0);
	p.value["rej"] = double(mine ? mon_.rejects : 0);
}

// ---- an SCS PACTOR modem in host mode ------------------------------------------------------------------------------
// The status block (G3 on channel 254): byte 0 the status byte (bits 4-6 the mode: 2 PACTOR ARQ, 7 channel busy in
// standby; bit 3 we send, ISS; bits 0-2 the state: 0 ERROR, 1 REQUEST, 2 TRAFFIC, 3 IDLE, 4 OVER, 5 PHASE, 6 SYNCH),
// byte 1 the PACTOR level, byte 2 the speed level. The channel's L answer: frames not yet sent, not yet acknowledged,
// tries. The modem reports no PTT and no S/N in host mode.
void ScsModemAdapter::panel(ModemPanel &p, double now) const
{
	(void)now;
	p.modem = "pactor";
	p.where = where();
	p.title = identity_.empty() ? "SCS PACTOR modem" : identity_;
	p.note = "the SCS host mode reports no TX and no S/N";
	const std::string sb = "From the modem's status byte (G3 on channel 254, asked every 0.5-10 s).";
	p.group("modem", "Modem");
	p.add_lamp("modem", "mdm", {{'g', "Modem"}, {'r', "Lost"}, {'y', "Starting"}},
	           "Modem (green): the modem is in host mode for Signum. Starting (amber): opening the port and setting it up. Lost (red): not open (why: the Now line above).");
	p.add_lamp("modem", "listen", {{'g', "Listen"}}, "Listen (green): Signum takes the links the modem answers (it listens for sync calls); otherwise it ends them at once.");
	p.group("chan", "Channel");
	p.add_lamp("chan", "busy", {{'g', "Free"}, {'r', "Busy"}}, "Free (green) / Busy (red): in standby, the modem's busy detector (the status byte's mode 7). Dark during a link. " + sb);
	p.group("link", "Link");
	panel_connect_lamp(p, "link", "The modem's link status texts and its L answer.");
	p.add_lamp("link", "send", {{'g', "Send"}, {'r', "Chg-over"}}, "Send (green): we hold the sending side (ISS, the status byte's bit 3). Chg-over (red): a changeover (OVER). " + sb);
	p.add_lamp("link", "traf", {{'g', "Traffic"}, {'r', "Error"}, {'y', "Request"}}, "Traffic (green): packets with data go through. Error (red): a packet failed. "
	           "Request (amber): a repeat is asked for. Dark: idle. " + sb);
	p.add_lamp("link", "brk", {{'y', "Break-in"}}, "Break-in (amber, 4 s): Signum asked the modem to take the sending side (%I): it has data while the other side is idle.");
	p.group("mode", "Mode");
	for (int k = 1; k <= 4; k++) p.add_lamp("mode", "p" + std::to_string(k), {{'g', "P" + std::to_string(k)}}, "P" + std::to_string(k) + " (green): the link runs at "
	           "PACTOR level " + std::to_string(k) + " (the status block's byte 1).");
	p.add_readout("lvl", "Level", 2, "int", "The PACTOR level of the link (P1-P4), from the status block. Dashes: the modem gives no status block.");
	p.add_readout("sl", "Speed lvl", 2, "int", "The speed level within it (the status block's byte 2). Dashes: no status block.");
	p.add_readout("unsent", "Unsent", 3, "int", "Frames in the modem not yet sent (its L answer).");
	p.add_readout("unack", "Unacked", 3, "int", "Frames sent and not yet acknowledged by the other station (its L answer).");
	p.add_readout("tries", "Tries", 3, "int", "The modem's tries on the current packet (its L answer's fifth number).");
	p.add_readout("bk", "Break-ins", 4, "int", "Break-ins (%I) Signum asked for on this link.");
	p.out_tip = "Characters sent: given to the modem and no longer counted in it (its L answer).";
	p.queue_tip = "Characters not yet sent: waiting in Signum plus those the modem still holds.";
	p.set("mdm", phase_ == HOST ? "green" : phase_ == CLOSED ? "red" : "yellow");
	p.now["mdm"] = phase_ == HOST ? (have_stb_ ? "status byte " + std::to_string(stb_[0]) : std::string("host mode")) : err_.empty() ? "not open yet" : err_;
	if (phase_ == HOST && want_listen_) p.set("listen", "green");
	const bool in_link = link_ && link_->st_ == State::CONNECTED;
	if (phase_ == HOST && have_stb_ && !link_) p.set("busy", (stb_[0] & 0x70) == 0x70 ? "red" : "green");
	if (phase_ == HOST && have_stb_ && in_link) {
		const int low = stb_[0] & 0x07;
		if (low == 4) p.set("send", "red");
		else if (stb_[0] & 0x08) p.set("send", "green");
		p.set("traf", low == 2 ? "green" : low == 0 ? "red" : low == 1 ? "yellow" : "");
		if (stb_[1] >= 1 && stb_[1] <= 4) p.set("p" + std::to_string(stb_[1]), "green");
	}
	if (in_link && t_bk_ > 0 && mono_now() - t_bk_ < 4) p.set("brk", "yellow");
	common_link(p, link_, "STBY PACTOR", wire_call());
	if (phase_ != HOST) p.line2 = "NO MODEM";
	if (in_link && link_->level_ > 0) p.line1 = panel_clip("P" + std::to_string(link_->level_) + " " + link_->far_);
	if (!in_link) return;
	if (have_stb_ && status_ok_) { if (stb_[1] >= 1) p.value["lvl"] = stb_[1]; if (stb_[2] >= 1) p.value["sl"] = stb_[2]; }
	p.value["unsent"] = L_.c;
	p.value["unack"] = L_.d;
	p.value["tries"] = L_.e;
	p.value["bk"] = double(breakins_ - breakins_at_up_);
}

// ---- the internet ---------------------------------------------------------------------------------------------------
std::shared_ptr<Link> TcpAdapter::panel_link() const
{
	std::shared_ptr<Link> calling;
	for (auto &l : live_) {
		if (l == reg_) continue;
		const State s = l->view().state;
		if (s == State::CONNECTED) return l;
		if (s == State::CALLING && !calling) calling = l;
	}
	return calling;
}

void TcpAdapter::panel(ModemPanel &p, double) const
{
	p.modem = "internet";
	p.radio = false;
	p.title = "Internet (TCP)";
	std::string ls;
	for (auto &l : listeners) ls += (ls.empty() ? "" : ", ") + l.spec;
	p.where = ls;
	p.group("net", "Network");
	p.add_lamp("net", "listen", {{'g', "Listen"}}, "Listen (green): a --tcp-listen socket is open and Signum takes calls on it.");
	p.add_lamp("net", "relay", {{'g', "Relay"}}, "Relay (green): registered with a relay, so stations can call this one without a public address.");
	p.group("link", "Link");
	panel_connect_lamp(p, "link", "");
	panel_crypto_group(p, "The link's Noise session (internet: always encrypted; rf-ip: signed, in clear).");
	p.out_tip = "Characters sent over the link's session.";
	p.queue_tip = "Characters given and not yet written to the connection.";
	bool open = false;
	for (auto &l : listeners) open = open || l.fd >= 0;
	if (open && listen_) p.set("listen", "green");
	if (reg_ok_) { p.set("relay", "green"); p.now["relay"] = "relay " + reg_call_; }
	const std::shared_ptr<Link> l = panel_link();
	common_link(p, l, "STBY INTERNET", mycall ? mycall() : "");
	if (l && link_state(l) == 2) { const Info i = l->info(); panel_crypto_state(p, &i); }
}

// ---- training ---------------------------------------------------------------------------------------------------------
void SimAdapter::panel(ModemPanel &p, double) const
{
	p.modem = "sim";
	p.radio = false;
	p.title = "Training (simulated links)";
	p.note = "training: no radio; links are TCP, presented as simulated transports";
	p.group("link", "Link");
	panel_connect_lamp(p, "link", "");
	common_link(p, panel_link(), "TRAINING", "");
}

}  // namespace signum::transport
