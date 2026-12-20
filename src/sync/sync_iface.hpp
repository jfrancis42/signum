// sync_iface.hpp: the Dropbox-like file sync (hf-tools/sync) wired onto a Signum link. Runs a SyncSession over
// the station's ARQ link (interoperable with hf-sync), driven by the GUI / WebSocket: call a station to sync,
// listen for calls, start/stop. Per-peer: <root>/<PEER>/ is the synced folder, <root>/.hf-sync/<PEER>/ its
// state and cache. A sync is one-shot per link: it runs to completion, then the link ends.
//
// on_rx fires on the audio thread (only buffers); pump() (the main loop) feeds the session, runs it, and does
// the calling/disconnecting. Like chat, do not run it while a Pat host interface drives the same link; it sets
// automatic changeover (PDuplex 1) while a sync runs and puts it back after.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "session.hpp"
#include "../tnc_core.hpp"
#include "../util/json_mini.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace signum {

class SyncIface {
public:
	std::string root;                    // where the per-peer folders live
	hfsync::SyncOptions opts;
	std::function<void(const std::string &kind, const std::string &json)> on_event;   // "state","progress","info","ended"

	bool start(Core &core, std::string &err)
	{
		core_ = &core;
		(void)err;
		if (!root.empty()) hfsync::Folder::mkpath(root);   // create the sync root so it exists and the user can find it
		core.on_rx([this](const std::string &t) { if (!t.empty()) { std::lock_guard<std::mutex> g(m_); rxbuf_ += t; } });
		return true;
	}

	void pump()
	{
		if (!core_) return;
		const Core::LinkState L = core_->link_state();
		const double now = hfsync::now_s();

		if (L.state == Core::LinkState::CONNECTED && last_ != Core::LinkState::CONNECTED && !sess_) {
			if (L.caller && !want_call_.empty()) start_session("caller", want_call_, now);
			// The answering side starts when the caller's sync HELLO arrives (below), not when the link comes up:
			// the link may be for a chat or a host interface, or a sync may be started on a link already up.
		}
		if (L.state != Core::LinkState::CONNECTED) { probe_ = hfsync::Scanner{}; pre_.clear(); }
		if (L.state == Core::LinkState::STANDBY && last_ != Core::LinkState::STANDBY) {
			if (sess_) { sess_->link_down(now); end_session(); }
			else if (!want_call_.empty()) emit("info", "{\"text\":\"call to " + want_call_ + " did not connect\"}");
			want_call_.clear();
		}
		last_ = L.state;

		std::string rx;
		{ std::lock_guard<std::mutex> g(m_); rx.swap(rxbuf_); }
		if (!sess_ && listen_ && L.state == Core::LinkState::CONNECTED && !rx.empty()) {
			// a link without a sync: answer when the other station's sync HELLO arrives (a whole, checked frame)
			pre_ += rx;
			if (pre_.size() > 65536) pre_.erase(0, pre_.size() - 65536);
			bool hello = false;
			for (const hfsync::Frame &f : probe_.feed(rx)) hello = hello || f.type == hfsync::HELLO;
			if (hello) {
				start_session("callee", L.remote.empty() ? std::string("?") : L.remote, now);
				rx.swap(pre_);
				pre_.clear();
				probe_ = hfsync::Scanner{};
			}
		}
		if (sess_) {
			if (!rx.empty()) sess_->feed(rx, now);
			sess_->set_tx_pending(L.tx_pending);
			sess_->tick(now);
			if (sess_->done()) {
				if (others_busy && others_busy()) end_session();   // a chat shares the link: leave it up
				else if (L.state == Core::LinkState::CONNECTED) core_->disconnect();
			}
		}
		maybe_post_state();
	}

	void stop() {}

	// ---- driven by the GUI / WebSocket ----

	std::string call(const std::string &peer)
	{
		if (!core_) return "sync not started";
		const Core::LinkState L = core_->link_state();
		if (sess_) return "a sync is already running";
		if (L.state == Core::LinkState::CALLING) return "a link is being set up";
		const std::string p = up(peer);
		if (p.empty()) return "no call sign";
		if (L.state == Core::LinkState::CONNECTED) {
			// a link is up already (a chat, or a sync that ended): sync over it, no new call
			const std::string r = up(L.remote);
			if (!r.empty() && r != p) return "linked with " + r + ": end that link first to sync with " + p;
			hfsync::Folder::mkpath(root + "/" + p);
			start_session("caller", r.empty() ? p : r, hfsync::now_s());
			emit("info", "{\"text\":\"syncing with " + p + " over the link that is up\"}");
			return "";
		}
		want_call_ = p;
		hfsync::Folder::mkpath(root + "/" + p);   // the folder we keep in sync with p — ready for files now
		core_->connect(p);
		emit("info", "{\"text\":\"calling " + p + " to sync\"}");
		return "";
	}

	void set_listen(bool on)
	{
		listen_ = on;
		emit("info", on ? "{\"text\":\"listening for sync calls\"}" : "{\"text\":\"not listening for sync calls\"}");
		if (core_) maybe_post_state();
	}

	void stop_sync()
	{
		if (others_busy && others_busy()) {   // a chat shares the link: end the sync only, keep the link
			if (sess_) { sess_->link_down(hfsync::now_s()); end_session(); }
		} else {
			if (sess_) { sess_->link_down(hfsync::now_s()); }
			if (core_ && core_->link_state().state != Core::LinkState::STANDBY) core_->disconnect();
		}
		want_call_.clear();
	}

	// For the GUI: the peers with a synced folder (scan the root for subdirs).
	std::string folders_json()
	{
		std::string j = "[";
		bool first = true;
		DIR *d = ::opendir(root.c_str());
		if (d) {
			for (dirent *e; (e = ::readdir(d));) {
				if (e->d_name[0] == '.') continue;
				struct stat st;
				if (::stat((root + "/" + e->d_name).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
				int files = 0;
				int64_t bytes = 0;
				count_dir(root + "/" + e->d_name, files, bytes);
				j += (first ? "" : ",");
				first = false;
				j += "{\"peer\":" + jsonm::quote(e->d_name) + ",\"files\":" + std::to_string(files) + ",\"bytes\":" + std::to_string(bytes) + "}";
			}
			::closedir(d);
		}
		return j + "]";
	}

	// The other application on the same link (chat): whether it has a session now, and taking over the PDuplex
	// value to restore when this one ends first. Set by the front end.
	std::function<bool()> others_busy;
	std::function<void(int)> hand_pduplex;
	bool active() const { return sess_ != nullptr; }
	void adopt_pduplex(int v) { saved_pduplex_ = v; }

	std::string state_json() const
	{
		const Core::LinkState L = core_ ? core_->link_state() : Core::LinkState{};
		return "{\"syncing\":" + std::string(sess_ ? "true" : "false") + ",\"peer\":" + jsonm::quote(sess_ ? sess_peer_ : std::string()) +
		       ",\"listening\":" + (listen_ ? "true" : "false") + ",\"calling\":" + jsonm::quote(want_call_) + ",\"link\":" + std::to_string(int(L.state)) +
		       ",\"root\":" + jsonm::quote(root) + "}";
	}

private:
	Core *core_ = nullptr;
	std::unique_ptr<hfsync::Folder> folder_;
	std::unique_ptr<hfsync::State> fstate_;
	std::unique_ptr<hfsync::Cache> cache_;
	std::unique_ptr<hfsync::SyncSession> sess_;
	std::string want_call_, sess_peer_, last_state_json_;
	bool listen_ = false;
	hfsync::Scanner probe_;              // on a link without a sync: looks for the other station's HELLO
	std::string pre_;                    // what arrived meanwhile (fed to the session it starts)
	int saved_pduplex_ = 0;
	Core::LinkState::State last_ = Core::LinkState::STANDBY;
	std::mutex m_;
	std::string rxbuf_;

	static std::string up(const std::string &s) { std::string r = s; for (char &c : r) c = char(std::toupper((unsigned char)c)); return r; }
	void emit(const std::string &kind, const std::string &json) { if (on_event) on_event(kind, json); }
	void maybe_post_state() { std::string j = state_json(); if (j != last_state_json_) { last_state_json_ = j; emit("state", j); } }

	void start_session(const std::string &role, const std::string &peer, double now)
	{
		const std::string p = up(peer);
		sess_peer_ = p;
		saved_pduplex_ = 0;
		{ jsonm::Value v; if (jsonm::parse(core_->settings_json(), v)) saved_pduplex_ = int(v.num("pduplex", 0)); }
		if (saved_pduplex_ != 1) core_->set("pduplex", "1");
		hfsync::Folder::mkpath(root + "/" + p);   // make sure this peer's folder exists (callee side, too)
		folder_.reset(new hfsync::Folder(root + "/" + p, opts.ignore));
		fstate_.reset(new hfsync::State(root + "/.hf-sync/" + p, p));
		cache_.reset(new hfsync::Cache(root + "/.hf-sync/" + p + "/cache"));
		sess_.reset(new hfsync::SyncSession(role, core_->mycall(), p, *folder_, *fstate_, *cache_, opts,
		                                    [this](const std::string &b) { if (core_) core_->send(b); },
		                                    [this, p](const std::string &kind, const std::string &json) {
			                                    if (json.size() >= 2 && json[0] == '{') emit(kind, "{\"peer\":" + jsonm::quote(p) + "," + json.substr(1));
			                                    else emit(kind, json);
		                                    }));
		sess_->link_up(now);
		maybe_post_state();
		core_->log("[sync] " + role + " session with " + p + "\n");
	}

	void end_session()
	{
		sess_.reset();
		folder_.reset();
		fstate_.reset();
		cache_.reset();
		if (core_ && saved_pduplex_ != 1) {   // put the changeover setting back (or leave that to a chat still running)
			if (others_busy && others_busy() && hand_pduplex) hand_pduplex(saved_pduplex_);
			else core_->set("pduplex", std::to_string(saved_pduplex_));
		}
		maybe_post_state();
	}

	static void count_dir(const std::string &path, int &files, int64_t &bytes)
	{
		DIR *d = ::opendir(path.c_str());
		if (!d) return;
		for (dirent *e; (e = ::readdir(d));) {
			if (e->d_name[0] == '.') continue;
			const std::string f = path + "/" + e->d_name;
			struct stat st;
			if (::lstat(f.c_str(), &st) != 0) continue;
			if (S_ISDIR(st.st_mode)) count_dir(f, files, bytes);
			else if (S_ISREG(st.st_mode)) { files++; bytes += st.st_size; }
		}
		::closedir(d);
	}
};

}  // namespace signum
