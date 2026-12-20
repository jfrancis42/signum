// chat_iface.hpp: native keyboard-to-keyboard chat wired into a Signum link. Runs a chat::Session over the
// station's ARQ link (interoperable with hf-tools/chat; see research/chat-interop.md), driven by the GUI /
// WebSocket / CLI: call a station, listen for calls, type messages (queued until a link), hang up. Histories
// are kept per peer under <root>/<PEER>/chat.jsonl and reloaded.
//
// on_rx fires on the audio thread, so it only buffers; pump() (the main loop) feeds the session, runs its
// timers, and does the sending, calling, and disconnecting. Chat owns the link while a session runs: do not
// run it at the same time as a Pat host interface (ardop/vara/telnet) driving the same link.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "session.hpp"
#include "store.hpp"
#include "../tnc_core.hpp"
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

	void pump()
	{
		if (!core_) return;
		const Core::LinkState L = core_->link_state();
		const double now = chat::now_s();

		// ---- link transitions ----
		if (L.state == Core::LinkState::CONNECTED && last_ != Core::LinkState::CONNECTED && !sess_) {
			if (L.caller && !want_call_.empty()) start_session("caller", want_call_, now);
			// The answering side starts when the caller's chat HELLO arrives (below), not when the link comes up:
			// the link may be for a sync or a host interface, or a chat may be started on a link already up.
		}
		if (L.state != Core::LinkState::CONNECTED) { probe_ = chat::Scanner{}; pre_.clear(); }
		if (L.state == Core::LinkState::STANDBY && last_ != Core::LinkState::STANDBY) {
			if (sess_) { sess_->link_down(now); end_session(); }
			else if (!want_call_.empty()) { emit("info", "{\"text\":\"call to " + want_call_ + " did not connect\"}"); }
			want_call_.clear();
		}
		last_ = L.state;

		// ---- feed + tick the session ----
		std::string rx;
		{ std::lock_guard<std::mutex> g(m_); rx.swap(rxbuf_); }
		if (!sess_ && listen_ && L.state == Core::LinkState::CONNECTED && !rx.empty()) {
			// a link without a chat: answer when the other station's chat HELLO arrives (a whole, checked frame)
			pre_ += rx;
			if (pre_.size() > 65536) pre_.erase(0, pre_.size() - 65536);
			bool hello = false;
			for (const chat::Frame &f : probe_.feed(rx)) hello = hello || f.type == chat::HELLO;
			if (hello) {
				start_session("callee", L.remote.empty() ? std::string("?") : L.remote, now);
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

	// Call a station and chat. "" on success, else why not.
	std::string call(const std::string &peer)
	{
		if (!core_) return "chat not started";
		const Core::LinkState L = core_->link_state();
		if (sess_) return "a chat is already running";
		if (L.state == Core::LinkState::CALLING) return "a link is being set up";
		const std::string p = up(peer);
		if (p.empty()) return "no call sign";
		if (L.state == Core::LinkState::CONNECTED) {
			// a link is up already (a sync, or a chat that ended): chat over it, no new call
			const std::string r = up(L.remote);
			if (!r.empty() && r != p) return "linked with " + r + ": end that link first to chat with " + p;
			start_session("caller", r.empty() ? p : r, chat::now_s());
			emit("info", "{\"text\":\"chatting with " + p + " over the link that is up\"}");
			return "";
		}
		want_call_ = p;
		core_->connect(p);
		emit("info", "{\"text\":\"calling " + p + "\"}");
		return "";
	}

	void set_listen(bool on)
	{
		listen_ = on;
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
		else if (core_ && core_->link_state().state != Core::LinkState::STANDBY && !(others_busy && others_busy())) core_->disconnect();
		want_call_.clear();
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

	std::string state_json() const
	{
		const Core::LinkState L = core_ ? core_->link_state() : Core::LinkState{};
		const bool linked = sess_ != nullptr;
		return "{\"linked\":" + std::string(linked ? "true" : "false") + ",\"peer\":" + jsonm::quote(linked && conv_ ? conv_->peer : std::string()) +
		       ",\"listening\":" + (listen_ ? "true" : "false") + ",\"calling\":" + jsonm::quote(want_call_) +
		       ",\"link\":" + std::to_string(int(L.state)) + "}";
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

	static std::string up(const std::string &s) { std::string r = s; for (char &c : r) c = char(std::toupper((unsigned char)c)); return r; }
	std::string dir_for(const std::string &peer) const { return root + "/" + peer; }

	void emit(const std::string &kind, const std::string &json) { if (on_event) on_event(kind, json); }

	// Emit a "state" event only when the state actually changed (linked/peer/listening/calling/link).
	void maybe_post_state()
	{
		std::string j = state_json();
		if (j != last_state_json_) { last_state_json_ = j; emit("state", j); }
	}

	void start_session(const std::string &role, const std::string &peer, double now)
	{
		const std::string p = up(peer);
		// automatic changeover (PDuplex 1) so the link turns around for the other side's messages and ACKs, as
		// the VARA/ARDOP host interfaces do; the setting is put back when the chat ends.
		saved_pduplex_ = 0;
		{ jsonm::Value v; if (jsonm::parse(core_->settings_json(), v)) saved_pduplex_ = int(v.num("pduplex", 0)); }
		if (saved_pduplex_ != 1) core_->set("pduplex", "1");
		conv_.reset(new chat::Conversation(p, dir_for(p)));
		conv_->load();
		sess_.reset(new chat::Session(role, core_->mycall(), p, *conv_, opts,
		                              [this](const std::string &b) { if (core_) core_->send(b); },
		                              [this, p](const std::string &kind, const std::string &json) {
			                              // tag every event with the peer so the GUI can route it
			                              if (json.size() >= 2 && json[0] == '{')
				                              emit(kind, "{\"peer\":" + jsonm::quote(p) + "," + json.substr(1));
			                              else emit(kind, json);
		                              }));
		sess_->link_up(now);
		maybe_post_state();
		core_->log("[chat] " + role + " session with " + p + "\n");
	}

	void end_session()
	{
		sess_.reset();
		conv_.reset();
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
