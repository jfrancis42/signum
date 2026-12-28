// chat_iface.hpp: native keyboard-to-keyboard chat wired into a Signum link. Runs a chat::Session over the
// station's ARQ link (interoperable with hf-tools/chat; see research/chat-interop.md), driven by the GUI /
// WebSocket / CLI: call a station, listen for calls, type messages (queued until a link), hang up. Histories
// are kept per peer under <root>/<PEER>/chat.jsonl and reloaded.
//
// on_rx fires on the audio thread, so it only buffers; pump() (the main loop) feeds the session, runs its
// timers, and does the sending, calling, and disconnecting. Chat owns the link while a session runs: do not
// run it at the same time as a Pat host interface (ardop/vara/telnet) driving the same link.
//
// The link is Signum's own radio link (the core's), or another transport's (an external VARA-protocol modem,
// ardopcf, KISS, AGW, SCS, TCP: src/transport/), whichever the station picks for the peer, exactly as a sync's
// (Hub::routes, --use-modem). The other transports' one link is owned by the sync (SyncIface: it places the calls,
// answers them, keeps the link while either has a session on it); the front end wires the ext_* hooks to it, and
// the sync hands every chunk received on that link to ext_rx(). A chat and a sync can share either kind of link.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "session.hpp"
#include "store.hpp"
#include "../tnc_core.hpp"
#include "../transport/transport.hpp"
#include "../util/json_mini.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace signum {

class ChatIface {
public:
	std::string root;                    // where conversations live (default set by the caller)
	chat::Options opts;
	// kinds: "state" {linked,peer,listening,calling}, "hello", "message", "status", "info", "ended"
	std::function<void(const std::string &kind, const std::string &json)> on_event;

	bool start(Core &core, std::string &err)
	{
		core_ = &core;
		(void)err;
		core.on_rx([this](const std::string &t) { if (!t.empty()) { std::lock_guard<std::mutex> g(m_); rxbuf_ += t; } });
		return true;
	}

	// ---- the other transports' link (wired by the front end to the sync, which owns it) ----
	std::function<std::shared_ptr<transport::Link>()> ext_link;               // the link now (calling or up), null: none
	std::function<std::string(const std::string &peer, bool &radio)> ext_call; // place a call (SyncIface::call_for_chat)
	std::function<bool()> ext_calling;                                         // that call is still being placed
	std::function<void()> ext_cancel;
	std::function<void(bool)> on_listen;                                       // listening changed (the transports answer for us too)
	void ext_rx(const transport::Link *l, const std::string &b)
	{
		if (b.empty()) return;
		std::lock_guard<std::mutex> g(m_);
		if (l != xrx_link_) { xrxbuf_.clear(); xrx_link_ = l; }
		xrxbuf_ += b;
	}
	bool on_ext() const { return sess_ ? sess_ext_ : xl_ != nullptr; }   // (the link chat is on, or would answer on, is another transport's)

	void pump()
	{
		if (!core_) return;
		const double now = chat::now_s();
		const Core::LinkState L = core_->link_state();
		// The other transports' link, while no session holds one: the sync's link now. A session keeps its own, so it
		// sees that link end even after the sync has let go of it.
		if (!(sess_ && sess_ext_)) {
			std::shared_ptr<transport::Link> x = ext_link ? ext_link() : nullptr;
			if (x != xl_) { xl_ = x; xlast_ = transport::State::STANDBY; xprobe_ = chat::Scanner{}; xpre_.clear(); }
		}
		std::string rx, xrx;
		{
			std::lock_guard<std::mutex> g(m_);
			rx.swap(rxbuf_);
			if (xl_ && xrx_link_ == xl_.get()) xrx.swap(xrxbuf_);
			else xrxbuf_.clear();
		}
		// A call placed through the transports (via_hub_) that ended on none of them: not connected. (One that went to
		// the radio link, its best way or after the others failed, is the radio link's below, as before.)
		if (via_hub_ && !want_call_.empty() && !sess_ && !xl_ && L.state == Core::LinkState::STANDBY && !(ext_calling && ext_calling())) {
			emit("info", "{\"text\":\"call to " + want_call_ + " did not connect\"}");
			want_call_.clear();
			via_hub_ = false;
		}
		if (sess_ ? sess_ext_ : xl_ != nullptr) {
			pump_ext(now, xrx);   // (the radio link's text meanwhile is not this chat's)
			last_ = L.state;
			maybe_post_state();
			return;
		}

		// ---- link transitions ----
		if (L.state == Core::LinkState::CONNECTED && last_ != Core::LinkState::CONNECTED && !sess_) {
			if (L.caller && !want_call_.empty()) start_session("caller", want_call_, now, false);
			// The answering side starts when the caller's chat HELLO arrives (below), not when the link comes up:
			// the link may be for a sync or a host interface, or a chat may be started on a link already up.
		}
		if (L.state != Core::LinkState::CONNECTED) { probe_ = chat::Scanner{}; pre_.clear(); }
		if (L.state == Core::LinkState::STANDBY && last_ != Core::LinkState::STANDBY) {
			if (sess_) { sess_->link_down(now); end_session(); }
			else if (!want_call_.empty() && !via_hub_) { emit("info", "{\"text\":\"call to " + want_call_ + " did not connect\"}"); }
			if (!via_hub_) want_call_.clear();   // (through the transports: the sync may try the next way; settled above)
		}
		last_ = L.state;

		// ---- feed + tick the session ----
		if (!sess_ && listen_ && L.state == Core::LinkState::CONNECTED && !rx.empty()) {
			// a link without a chat: answer when the other station's chat HELLO arrives (a whole, checked frame)
			pre_ += rx;
			if (pre_.size() > 65536) pre_.erase(0, pre_.size() - 65536);
			bool hello = false;
			for (const chat::Frame &f : probe_.feed(rx)) hello = hello || f.type == chat::HELLO;
			if (hello) {
				start_session("callee", L.remote.empty() ? std::string("?") : L.remote, now, false);
				rx.swap(pre_);
				pre_.clear();
				probe_ = chat::Scanner{};
			}
		}
		if (sess_) {
			if (!rx.empty()) sess_->feed(rx, now);
			sess_->tick(now);
			if (sess_->done()) {
				if (others_busy && others_busy()) end_session();   // a sync shares the link: leave it up
				else if (L.state == Core::LinkState::CONNECTED) core_->disconnect();   // tear the link down; end_session on STANDBY
			}
		}
		maybe_post_state();
	}

	void stop() {}

	// ---- driven by the GUI / WebSocket / CLI ----

	// Call a station and chat. "" on success, else why not. The way is the station's choice, as for a sync
	// (SyncIface::call_for_chat): another transport's link, or Signum's own radio link exactly as before.
	std::string call(const std::string &peer)
	{
		if (!core_) return "chat not started";
		const Core::LinkState L = core_->link_state();
		if (sess_) return "a chat is already running";
		const std::string p = up(peer);
		if (p.empty()) return "no call sign";
		if (xl_) {   // the other transports' link (a sync's, or one being called)
			const transport::Link::View v = xl_->view();
			if (v.state != transport::State::CONNECTED) return "a link is being set up";
			const std::string r = up(v.remote);
			if (!r.empty() && transport::base_call(r) != transport::base_call(p)) return "linked with " + r + " over " + xl_->info().transport + ": end that link first to chat with " + p;
			start_session("caller", r.empty() ? p : r, chat::now_s(), true);
			emit("info", "{\"text\":" + jsonm::quote("chatting with " + p + " over the " + xl_->info().transport + " link that is up") + "}");
			return "";
		}
		if (via_hub_ && !want_call_.empty()) return "a link is being set up";
		if (L.state == Core::LinkState::CALLING) return "a link is being set up";
		if (L.state == Core::LinkState::CONNECTED) {
			// a link is up already (a sync, or a chat that ended): chat over it, no new call
			const std::string r = up(L.remote);
			if (!r.empty() && r != p) return "linked with " + r + ": end that link first to chat with " + p;
			start_session("caller", r.empty() ? p : r, chat::now_s(), false);
			emit("info", "{\"text\":\"chatting with " + p + " over the link that is up\"}");
			return "";
		}
		bool radio = true;
		if (ext_call) {
			const std::string why = ext_call(p, radio);
			if (!why.empty()) return why;
		}
		want_call_ = p;
		if (!radio) {   // through another transport (or, failing those, the radio link): the sync places the call
			via_hub_ = true;
			emit("info", "{\"text\":\"calling " + p + "\"}");
			return "";
		}
		via_hub_ = false;
		core_->connect(p);
		emit("info", "{\"text\":\"calling " + p + "\"}");
		return "";
	}

	void set_listen(bool on)
	{
		listen_ = on;
		if (on_listen) on_listen(on);
		emit("info", on ? "{\"text\":\"listening for chat calls\"}" : "{\"text\":\"not listening for chat calls\"}");
		maybe_post_state();
	}
	bool listening() const { return listen_; }

	// Queue a message to a peer (sent at once if that peer is the one linked now). "" on success, else why not.
	std::string type(const std::string &peer, const std::string &text)
	{
		const std::string p = up(peer);
		if (text.empty() || text.find_first_not_of(" \t\r\n") == std::string::npos) return "empty message";
		if (text.size() > chat::MAX_TEXT) return "message too long (max " + std::to_string(chat::MAX_TEXT) + " bytes)";
		if (sess_ && conv_ && conv_->peer == p) { sess_->type_message(text); return ""; }
		chat::Conversation c(p, dir_for(p));
		c.load();
		chat::Message *m = c.add_out(text);
		if (!m) return "could not store the message";
		emit("status", "{\"peer\":" + jsonm::quote(p) + ",\"message\":" + m->json() + "}");
		return "";
	}

	void hangup()
	{
		if (sess_) sess_->request_end("us", chat::now_s());
		else if (via_hub_ && !want_call_.empty() && ext_cancel) ext_cancel();   // (a call through the transports: the sync's to stop)
		else if (xl_) { if (!(others_busy && others_busy())) xl_->disconnect(); }
		else if (core_ && core_->link_state().state != Core::LinkState::STANDBY && !(others_busy && others_busy())) core_->disconnect();
		want_call_.clear();
		via_hub_ = false;
	}

	// The panel's Disconnect for another modem's link (owner, 2026-12-28): orderly = the chat's own end, then the link;
	// hard = cut the link at once. false: chat has no link on another transport.
	bool end_ext(bool hard)
	{
		if (!xl_) return false;
		if (hard) xl_->abort();
		else if (sess_ && sess_ext_) sess_->request_end("us", chat::now_s());
		else xl_->disconnect();
		want_call_.clear();
		via_hub_ = false;
		return true;
	}

	// ---- for the GUI ----

	// The peers with a history, each with its last message time, unread count and status summary.
	std::string conversations_json()
	{
		std::string j = "[";
		bool first = true;
		for (const std::string &peer : peers()) {
			chat::Conversation c(peer, dir_for(peer));
			c.load();
			const auto &all = c.all();
			std::string last;
			double last_at = 0;
			for (const auto &m : all) { last = m->text; last_at = m->at; }
			char ab[32];
			std::snprintf(ab, sizeof ab, "%.3f", last_at);
			j += (first ? "" : ",");
			first = false;
			j += "{\"peer\":" + jsonm::quote(peer) + ",\"messages\":" + std::to_string(all.size()) + ",\"unread\":" +
			     std::to_string(c.unread()) + ",\"last_at\":" + ab + ",\"last\":" + jsonm::quote(last) + "}";
		}
		return j + "]";
	}

	std::string history_json(const std::string &peer, int limit = 500)
	{
		chat::Conversation c(up(peer), dir_for(up(peer)));
		c.load();
		const auto &all = c.all();
		size_t start = (limit > 0 && all.size() > size_t(limit)) ? all.size() - size_t(limit) : 0;
		std::string j = "[";
		for (size_t i = start; i < all.size(); i++) j += (i > start ? "," : "") + all[i]->json();
		return j + "]";
	}

	// The other application on the same link (file sync): whether it has a session now, and taking over the
	// PDuplex value to restore when this one ends first. Set by the front end.
	std::function<bool()> others_busy;
	std::function<void(int)> hand_pduplex;
	bool active() const { return sess_ != nullptr; }
	void adopt_pduplex(int v) { saved_pduplex_ = v; }

	// via: the link the chat runs on (transport::Info, as the Sync tab's), null while none; last_via: the last one
	std::string state_json() const
	{
		const Core::LinkState L = core_ ? core_->link_state() : Core::LinkState{};
		const bool linked = sess_ != nullptr;
		int link = int(L.state);
		if (sess_ ? sess_ext_ : xl_ != nullptr) {
			const transport::State xs = xl_ ? xl_->view().state : transport::State::STANDBY;
			link = xs == transport::State::CONNECTED ? int(Core::LinkState::CONNECTED) : xs == transport::State::CALLING ? int(Core::LinkState::CALLING) : int(Core::LinkState::STANDBY);
		}
		return "{\"linked\":" + std::string(linked ? "true" : "false") + ",\"peer\":" + jsonm::quote(linked && conv_ ? conv_->peer : std::string()) +
		       ",\"listening\":" + (listen_ ? "true" : "false") + ",\"calling\":" + jsonm::quote(want_call_) +
		       ",\"link\":" + std::to_string(link) + ",\"via\":" + (linked ? via_json() : std::string("null")) +
		       ",\"last_via\":" + (last_via_.empty() ? std::string("null") : last_via_) + "}";
	}

private:
	Core *core_ = nullptr;
	std::unique_ptr<chat::Session> sess_;
	std::unique_ptr<chat::Conversation> conv_;
	std::string want_call_;
	bool listen_ = false;
	int saved_pduplex_ = 0;              // the station's PDuplex before the chat, restored after
	Core::LinkState::State last_ = Core::LinkState::STANDBY;
	std::string last_state_json_;
	std::mutex m_;
	std::string rxbuf_;
	chat::Scanner probe_;                // on a link without a chat: looks for the other station's HELLO
	std::string pre_;                    // what arrived meanwhile (fed to the session it starts)
	// the other transports' link (the sync's): the one now or the session's, its text, its HELLO probe
	std::shared_ptr<transport::Link> xl_;
	bool sess_ext_ = false;              // the session runs on xl_ (else on the radio link)
	bool via_hub_ = false;               // want_call_ was placed through the transports (the sync calls)
	transport::State xlast_ = transport::State::STANDBY;
	const transport::Link *xrx_link_ = nullptr;
	std::string xrxbuf_;
	chat::Scanner xprobe_;
	std::string xpre_;
	std::string last_via_;

	std::string via_json() const
	{
		if (sess_ext_ && xl_) return xl_->info().json();
		transport::Info i;   // Signum's own radio link, as the sync's CoreLink describes it
		i.transport = "signum";
		const Core::LinkState L = core_ ? core_->link_state() : Core::LinkState{};
		i.detail = L.plevel ? "P" + std::to_string(L.plevel) : "";
		return i.json();
	}

	// The session's side on another transport's link: as the radio link's in pump(), on xl_.
	void pump_ext(double now, std::string &rx)
	{
		const transport::Link::View L = xl_ ? xl_->view() : transport::Link::View{};
		if (L.state == transport::State::CONNECTED && xlast_ != transport::State::CONNECTED && !sess_) {
			if (L.caller && !want_call_.empty() && via_hub_) start_session("caller", want_call_, now, true);
		}
		if (L.state != transport::State::CONNECTED) { xprobe_ = chat::Scanner{}; xpre_.clear(); }
		if (L.state == transport::State::STANDBY && xlast_ != transport::State::STANDBY) {
			if (sess_) {
				// what arrived with the link's end (a refusal's ERROR frame, the last lines) is read before the session ends
				if (!rx.empty()) { sess_->feed(rx, now); rx.clear(); sess_->tick(now); }
				sess_->link_down(now);
				end_session();
			}
			if (!via_hub_) want_call_.clear();   // (a call through the transports: the sync may try the next way)
		}
		xlast_ = L.state;
		if (!sess_ && listen_ && L.state == transport::State::CONNECTED && !rx.empty()) {
			xpre_ += rx;
			if (xpre_.size() > 65536) xpre_.erase(0, xpre_.size() - 65536);
			bool hello = false;
			for (const chat::Frame &f : xprobe_.feed(rx)) hello = hello || f.type == chat::HELLO;
			if (hello) {
				start_session("callee", L.remote.empty() ? std::string("?") : L.remote, now, true);
				rx.swap(xpre_);
				xpre_.clear();
				xprobe_ = chat::Scanner{};
			}
		}
		if (sess_) {
			if (!rx.empty()) sess_->feed(rx, now);
			sess_->tick(now);
			if (sess_ && sess_->done()) {
				if (others_busy && others_busy()) end_session();   // a sync shares the link: leave it up
				else if (L.state == transport::State::CONNECTED && !xdisc_) { xdisc_ = true; xl_->disconnect(); }   // end_session on STANDBY
				else if (L.state == transport::State::STANDBY) end_session();
			}
		}
	}
	bool xdisc_ = false;

	static std::string up(const std::string &s) { std::string r = s; for (char &c : r) c = char(std::toupper((unsigned char)c)); return r; }
	std::string dir_for(const std::string &peer) const { return root + "/" + peer; }

	void emit(const std::string &kind, const std::string &json) { if (on_event) on_event(kind, json); }

	// Emit a "state" event only when the state actually changed (linked/peer/listening/calling/link).
	void maybe_post_state()
	{
		std::string j = state_json();
		if (j != last_state_json_) { last_state_json_ = j; emit("state", j); }
	}

	void start_session(const std::string &role, const std::string &peer, double now, bool ext)
	{
		const std::string p = up(peer);
		sess_ext_ = ext && xl_;
		via_hub_ = false;
		xdisc_ = false;
		// automatic changeover (PDuplex 1) so the link turns around for the other side's messages and ACKs, as
		// the VARA/ARDOP host interfaces do; the setting is put back when the chat ends. (Another transport's link
		// is not Signum's modem: nothing to set.)
		saved_pduplex_ = 1;
		if (!sess_ext_) {
			saved_pduplex_ = 0;
			{ jsonm::Value v; if (jsonm::parse(core_->settings_json(), v)) saved_pduplex_ = int(v.num("pduplex", 0)); }
			if (saved_pduplex_ != 1) core_->set("pduplex", "1");
		}
		conv_.reset(new chat::Conversation(p, dir_for(p)));
		conv_->load();
		std::shared_ptr<transport::Link> link = sess_ext_ ? xl_ : nullptr;
		sess_.reset(new chat::Session(role, core_->mycall(), p, *conv_, opts,
		                              [this, link](const std::string &b) { if (link) link->send(b); else if (core_) core_->send(b); },
		                              [this, p](const std::string &kind, const std::string &json) {
			                              // tag every event with the peer so the GUI can route it
			                              if (kind == "ended" && core_) {   // a chat that ended on an error says so in the log too
				                              jsonm::Value v;
				                              if (jsonm::parse(json, v) && !v.str("error").empty()) core_->log("[chat] " + p + ": ended: " + v.str("error") + "\n");
			                              }
			                              if (json.size() >= 2 && json[0] == '{')
				                              emit(kind, "{\"peer\":" + jsonm::quote(p) + "," + json.substr(1));
			                              else emit(kind, json);
		                              }));
		sess_->link_up(now);
		last_via_ = via_json();
		maybe_post_state();
		core_->log("[chat] " + role + " session with " + p + " over " + (sess_ext_ ? xl_->info().transport + (xl_->info().channel.empty() ? std::string() : " " + xl_->info().channel) : std::string("signum")) + "\n");
	}

	void end_session()
	{
		sess_.reset();
		conv_.reset();
		sess_ext_ = false;
		if (core_ && saved_pduplex_ != 1) {   // put the changeover setting back (or leave that to a sync still running)
			if (others_busy && others_busy() && hand_pduplex) hand_pduplex(saved_pduplex_);
			else core_->set("pduplex", std::to_string(saved_pduplex_));
		}
		maybe_post_state();
	}

	// The peer directories under root (each holds a chat.jsonl).
	std::vector<std::string> peers() const
	{
		std::vector<std::string> out;
		DIR *d = ::opendir(root.c_str());
		if (!d) return out;
		for (dirent *e; (e = ::readdir(d));) {
			if (e->d_name[0] == '.') continue;
			struct stat st;
			if (::stat((root + "/" + e->d_name + "/chat.jsonl").c_str(), &st) == 0) out.push_back(e->d_name);
		}
		::closedir(d);
		return out;
	}
};

}  // namespace signum
