// kbd_link.hpp: the keyboard link (Link Control's Connect, the WebSocket "connect", what C CALL does on Signum's own
// modem) over another transport: an external modem (VARA protocol, ardopcf, KISS, AGW, SCS) or TCP, whichever the
// station picks for the peer, as for a chat or a sync (Hub::routes, --use-modem). docs/md/transports.md "The keyboard
// link over the transports".
//
// The stream: the caller sends the marker KbdLink::kMarker first, then the operator's text as typed (the same bytes as
// on Signum's own link: Latin-1, lines ending in CR); everything else both ways is that text. The answering station
// knows a keyboard link by the marker at the start of the stream (a sync or a chat starts with its own HELLO frame), so
// one incoming link of any transport can be a sync, a chat or a keyboard link. The marker is versioned ("/1"): a later
// version (a crypto layer wrapping the stream, docs/md/transports.md) changes it, and an old station shows it as text.
//
// The other transports' one link is owned by the sync (SyncIface: it places the call, answers, ends a link that carries
// nothing); the front end wires the ext_* hooks to it and hands this every chunk received on that link (ext_rx).
// Everything runs on the main loop (pump), nothing blocks.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "transport.hpp"

#include <functional>
#include <memory>
#include <string>

namespace signum::transport {

class KbdLink {
public:
	static constexpr const char *kMarker = "\x1bSIGNUM-KBD/1\r";

	std::function<std::shared_ptr<Link>()> ext_link;                                    // the transports' link now
	std::function<std::string(const std::string &peer, bool &radio)> ext_call;          // SyncIface::call_link(.., "keyboard", ..)
	std::function<bool()> ext_calling;                                                  // that call is still being placed
	std::function<void()> ext_cancel;
	std::function<bool()> radio_busy;                                                   // Signum's own link is calling or up
	std::function<void(const std::string &text)> on_rx;                                 // for the terminal (the "rx" stream)
	std::function<void(bool up, const std::string &call, const std::string &via)> on_link;   // via: Info::json()
	std::function<void(const std::string &line)> log;

	// A keyboard call to `peer`. "" and radio = true: the way is Signum's own modem (the caller connects it, as
	// before); "" and radio = false: calling over another transport; else why not.
	std::string call(const std::string &peer, bool &radio)
	{
		radio = true;
		if (busy()) return "a keyboard link is being set up or is up";
		if (!ext_call) return "";
		const std::string why = ext_call(upper(peer), radio);
		if (!why.empty() || radio) return why;
		want_ = upper(peer);
		say("*** calling " + want_ + " (the station's way to it, not Signum's own modem)\r\n");
		return "";
	}
	bool busy() const { return !want_.empty() || l_ != nullptr; }   // calling or up over a transport
	bool up() const { return l_ != nullptr; }
	const std::shared_ptr<Link> &link() const { return l_; }
	bool on(const Link *l) const { return l && l == l_.get(); }

	// The operator's text (already Latin-1, as for Signum's own link)
	void send(const std::string &b) { if (l_ && !b.empty()) l_->send(b); }
	void disconnect()
	{
		if (!want_.empty() && !l_) { if (ext_cancel) ext_cancel(); want_.clear(); say("*** call cancelled\r\n"); return; }
		if (l_) l_->disconnect();
	}
	void abort()
	{
		if (!want_.empty() && !l_) { disconnect(); return; }
		if (l_) l_->abort();
	}

	// every chunk the transports' link received (the sync's tee)
	void ext_rx(const Link *l, const std::string &b)
	{
		if (b.empty()) return;
		if (on(l)) { if (on_rx) on_rx(b); return; }
		if (l && l == marked_) { rest_ += b; return; }   // (marked, taken at the next pump)
		if (l != probe_l_) { probe_l_ = l; probe_.clear(); probe_done_ = false; }
		if (probe_done_) return;
		probe_ += b;   // the first bytes of an incoming link: the marker, or not a keyboard link
		const std::string m = kMarker;
		if (probe_.size() < m.size() && m.compare(0, probe_.size(), probe_) == 0) return;   // not all there yet
		probe_done_ = true;
		if (probe_.compare(0, m.size(), m) == 0) { marked_ = l; rest_ = probe_.substr(m.size()); }
		probe_.clear();
	}

	void pump()
	{
		const std::shared_ptr<Link> x = ext_link ? ext_link() : nullptr;
		if (x != seen_) {   // another link (held here, so a new one never has the old one's address): probe it afresh
			seen_ = x;
			if (!x || probe_l_ != x.get()) { probe_l_ = nullptr; probe_.clear(); probe_done_ = false; }
			if (!x || marked_ != x.get()) { marked_ = nullptr; rest_.clear(); }
		}
		if (l_) {   // up: until the link ends
			if (l_->view().state == State::STANDBY) {
				say("\r\n*** DISCONNECTED from " + peer_ + (l_->why().empty() ? std::string() : ": " + l_->why()) + "\r\n");
				if (on_link) on_link(false, peer_, l_->info().json());
				l_.reset();
				peer_.clear();
			}
			return;
		}
		if (!want_.empty()) {   // calling: the sync places it, on one route after another
			if (x && x->view().state == State::CONNECTED && x->view().caller) {
				up_on(x, want_);
				x->send(kMarker);
				want_.clear();
				return;
			}
			if (!x && !(ext_calling && ext_calling())) {
				// no link: it did not connect, or the last way tried was Signum's own modem (that link is the core's, as
				// a Connect on it always was)
				if (!(radio_busy && radio_busy())) say("*** call to " + want_ + " did not connect (the Chat or Sync tab's log says why)\r\n");
				want_.clear();
			}
			return;
		}
		if (x && marked_ == x.get() && x->view().state == State::CONNECTED) {   // an incoming keyboard link
			up_on(x, upper(x->view().remote));
			marked_ = nullptr;
			if (!rest_.empty() && on_rx) on_rx(rest_);
			rest_.clear();
		} else if (marked_ && (!x || marked_ != x.get() || x->view().state == State::STANDBY)) { marked_ = nullptr; rest_.clear(); }
	}

private:
	std::shared_ptr<Link> l_, seen_;
	std::string want_, peer_;
	const Link *probe_l_ = nullptr, *marked_ = nullptr;
	std::string probe_, rest_;
	bool probe_done_ = false;

	static std::string upper(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
	void say(const std::string &t) { if (on_rx) on_rx(t); }
	void up_on(const std::shared_ptr<Link> &x, const std::string &peer)
	{
		l_ = x;
		peer_ = peer.empty() ? std::string("?") : peer;
		const Info i = x->info();
		say("*** CONNECTED to " + peer_ + " over " + i.transport + (i.channel.empty() ? std::string() : " (" + i.channel + ")") + "\r\n");
		if (log) log("[link] keyboard link with " + peer_ + " over " + i.transport + (i.channel.empty() ? std::string() : " " + i.channel) + "\n");
		if (on_link) on_link(true, peer_, i.json());
	}
};

}  // namespace signum::transport
