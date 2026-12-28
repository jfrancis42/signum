// station_panel.cpp: the modems' front panels as the Station sends them (modem_panel.hpp, src/web/README.md
// "modem_panel"): every adapter's own lamps and readouts, plus the readouts every modem has, from the link's counters.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "station.hpp"

#include <algorithm>
#include <cmath>

namespace signum::transport {

static std::string active_of(const std::vector<ModemPanel> &v)
{
	std::string calling;
	for (const ModemPanel &p : v) {
		if (p.link == "connected") return p.id;
		if (p.link == "calling" && calling.empty()) calling = p.id;
	}
	return calling;
}

// The Crypto lamps of Signum's payload encryption on a modem that has none of its own (crypto_link.hpp): shown while the
// switch asks for protection, or while such a link runs; lit from the wrapper around the modem's link.
void Station::payload_lamps(ModemPanel &p, const Adapter &a, const Link *l) const
{
	sc::PayloadPolicy pol;
	const bool asks = external_modem(a) && hub.policy(pol) && pol.protects() && (pol.need != sc::PayloadPolicy::ENCRYPT || a.native_crypto().empty());
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
	const auto w = hub.wrap_of(l);
	const PayloadLink *pl = dynamic_cast<const PayloadLink *>(w.get());
#else
	(void)l;
	const void *pl = nullptr;
#endif
	if (!asks && !pl) return;
	if (!p.has_lamp("key"))
		panel_crypto_group(p, "Signum's payload encryption inside this modem's link (docs/md/encryption.md \"Over every modem\"): the modem's own connect, call signs, timing and sizes are not hidden.");
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
	if (!pl) return;
	const std::string s = pl->state_word();
	const crypto::PayloadChannel &c = pl->channel();
	p.set("key", s == "secure" ? "green" : s == "failed" ? "red" : s == "handshake" ? "yellow" : "");
	p.now["key"] = "Signum payload " + std::string(c.encrypt() ? "encryption" : "identity check") + ": " + (s.empty() ? std::string("waiting for the link") : s) +
	               (c.pattern().empty() ? "" : ", " + c.pattern()) + (c.failed() ? " (" + c.why() + ")" : "");
	if (s == "secure") {
		if (c.encrypt()) p.set("secure", "green");
		p.set("verified", c.peer_verified() ? "green" : "yellow");
		p.now["verified"] = "SAS " + c.sas() + (c.peer_fp().empty() ? std::string() : ", their key " + c.peer_fp()) + (c.key_note().empty() ? std::string() : " (" + c.key_note() + ")");
	}
#endif
}

// 4 times a second while a link is up or being called, else once a second; sent only on change, the layout only when
// a modem's layout changed (then the state too, so the GUI never draws a state against an old layout).
void Station::panel_pump(double now)
{
	if (!panel_changed) return;
	bool busy = false;
	for (auto &a : hub.adapters) if (a->panel_link()) busy = true;
	if (now - panel_t_ < (busy ? 0.25 : 1.0)) return;
	panel_t_ = now;
	const std::vector<ModemPanel> v = panels(now);
	const std::string active = active_of(v);
	const std::string forced = forced_json();
	const std::string lay = panels_json(v, true, false, active, forced), st = panels_json(v, false, true, active, forced);
	if (lay != panel_layout_) {
		panel_layout_ = lay;
		panel_changed("{\"type\":\"modem_panel\",\"event\":\"layout\",\"data\":" + lay + "}");
		panel_state_.clear();
	}
	if (st != panel_state_) {
		panel_state_ = st;
		panel_changed("{\"type\":\"modem_panel\",\"event\":\"state\",\"data\":" + st + "}");
	}
}

// Chars out = given and no longer pending (acknowledged as far as the transport knows: each panel's out_tip says what
// that is); char/min each way over the last minute of the link (from its start while it is shorter), as Signum's own panel.
std::vector<ModemPanel> Station::panels(double now)
{
	std::vector<ModemPanel> out;
	meters_.resize(hub.adapters.size());
	for (size_t i = 0; i < hub.adapters.size(); i++) {
		const Adapter &a = *hub.adapters[i];
		ModemPanel p;
		p.id = a.name();
		a.panel(p, now);
		const std::shared_ptr<Link> l = a.panel_link();
		payload_lamps(p, a, l.get());
		std::vector<PanelReadout> own;
		own.swap(p.readouts);
		p.add_readout("time", "Link time", 5, "time", "How long the link has been up (Signum's own count).");
		p.add_readout("in", "Chars in", 7, "int", "Characters received on this link (Signum's own count).");
		p.add_readout("out", "Chars out", 7, "int", p.out_tip.empty() ? "Characters sent and acknowledged on this link." : p.out_tip);
		p.add_readout("rin", "Char/min in", 5, "int", "Characters a minute received, over the last minute of the link (from its start while it is shorter).");
		p.add_readout("rout", "Char/min out", 5, "int", "Characters a minute sent (as Chars out counts them), over the last minute of the link (from its start while it is shorter).");
		p.add_readout("queue", "To send", 6, "int", p.queue_tip.empty() ? "Characters given and not yet acknowledged." : p.queue_tip);
		for (auto &r : own) p.readouts.push_back(r);
		p.group("data", "Data");
		p.add_lamp("data", "din", {{'g', "In"}}, "In (green, a flash): characters of this link arrived in the last half second (Signum's own count).");
		p.add_lamp("data", "dout", {{'g', "Out"}}, "Out (green, a flash): characters of this link were delivered in the last half second (Chars out grew).");
		Meter &m = meters_[i];
		const bool up = l && l->view().state == State::CONNECTED;
		if (!up) { m = Meter(); out.push_back(std::move(p)); continue; }
		if (m.l != l.get()) { m = Meter(); m.l = l.get(); }
		const Link::View lv = l->view();
		// (sent never goes back: new data counted before the transport's pending count catches up must not lower it)
		const int64_t rx = l->rx_bytes(), sent = std::max<int64_t>(std::max<int64_t>(0, m.out), l->tx_bytes() - int64_t(lv.tx_pending));
		if (m.rx >= 0 && rx > m.rx) m.t_in = now;
		if (m.out >= 0 && sent > m.out) m.t_out = now;
		m.rx = rx;
		m.out = sent;
		if (m.s.empty() || now - m.s.back()[0] >= 1.0) m.s.push_back({now, double(rx), double(sent)});
		while (m.s.size() > 2 && now - m.s[1][0] >= 60) m.s.pop_front();
		const double t_up = l->up_at() > 0 ? l->up_at() : now;
		double t0 = t_up, r0 = 0, o0 = 0;
		if (now - t_up > 60 && !m.s.empty()) { t0 = m.s.front()[0]; r0 = m.s.front()[1]; o0 = m.s.front()[2]; }
		const double dt = now - t0;
		p.value["time"] = std::max(0.0, now - t_up);
		p.value["in"] = double(rx);
		p.value["out"] = double(sent);
		p.value["queue"] = double(lv.tx_pending);
		if (dt >= 1) {
			p.value["rin"] = std::round((double(rx) - r0) / dt * 60);
			p.value["rout"] = std::round((double(sent) - o0) / dt * 60);
		}
		if (m.t_in > 0 && now - m.t_in < 0.5) p.set("din", "green");
		if (m.t_out > 0 && now - m.t_out < 0.5) p.set("dout", "green");
		out.push_back(std::move(p));
	}
	return out;
}

// The panel --use-modem names (an adapter's name, "own", "" = auto), the setting, and why it cannot be used ("" = it can)
std::string Station::forced_json() const
{
	return "\"forced\":" + jsonm::quote(hub.forced_panel()) + ",\"use_modem\":" + jsonm::quote(hub.use_modem) + ",\"use_modem_why\":" + jsonm::quote(hub.forced_why());
}

std::string Station::panels_json(const std::vector<ModemPanel> &v, bool layout, bool state, const std::string &active, const std::string &forced)
{
	// forced: forced_json(), the modem --use-modem names (the GUI shows it while no link is up)
	std::string j = "{\"active\":" + jsonm::quote(active) + "," + forced + ",\"modems\":[";
	for (size_t i = 0; i < v.size(); i++) {
		j += (i ? "," : "") + std::string("{\"id\":") + jsonm::quote(v[i].id) + ",\"key\":" + jsonm::quote(v[i].key());
		if (layout) j += ",\"layout\":" + v[i].layout_json();
		if (state) j += ",\"state\":" + v[i].state_json();
		j += "}";
	}
	return j + "]}";
}

std::string Station::modem_panel_reply()
{
	const std::vector<ModemPanel> v = panels(mono_now());
	return "\"data\":" + panels_json(v, true, true, active_of(v), forced_json());
}

}  // namespace signum::transport
