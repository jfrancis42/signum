// sync_iface.hpp: the Dropbox-like file sync (hf-tools/sync) wired onto a Signum link. Runs a SyncSession over
// the station's ARQ link (interoperable with hf-sync), driven by the GUI / WebSocket: call a station to sync,
// listen for calls, start/stop. Per-peer: <root>/<PEER>/ is the synced folder, <root>/.hf-sync/<PEER>/ its
// state and cache. A sync is one-shot per link: it runs to completion, then the link ends.
//
// Threads. on_rx and pump() run on the station's audio loop, which must never block (tnc_core.hpp). The
// session does file work: a scan that hashes the folder, reading, compressing and delta-coding the files it
// sends, writing (fsync'd) what it receives, its state and its cache. All of that runs on a worker thread of
// its own (SyncWorker below), which owns the session, the folder, the state and the cache. The audio loop
// only hands it commands and the received text, and takes back the bytes to send and the events for the GUI,
// through two queues it touches with try_lock (a busy queue waits for the next period) and never across
// slow work. Everything that touches the Core (calls, disconnects, PDuplex, sends) stays on the audio loop.
//
// Like chat, do not run it while a Pat host interface drives the same link; it sets automatic changeover
// (PDuplex 1) while a sync runs and puts it back after.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "session.hpp"
#include "../tnc_core.hpp"
#include "../util/json_mini.hpp"

#include <pthread.h>
#include <sched.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace signum {

// The sync's worker thread: owns the session and does all of its file work. Commands in, results out, each
// through a short-held queue; the audio loop's side (SyncIface) never waits on it.
class SyncWorker {
public:
	enum Kind { START, FEED, TXP, LINK_DOWN, END, MKDIR, FOLDERS };
	struct Cmd {
		explicit Cmd(Kind k) : kind(k) {}
		Kind kind;
		unsigned gen = 0;                // the session it is for (START, FEED, TXP, LINK_DOWN)
		std::string a, b, c;             // START: role, mycall, peer; FEED: bytes; MKDIR: path
		size_t pending = 0;              // TXP: the link's unacknowledged bytes
		int64_t handed = 0;              // TXP: of this session's bytes, how many the link had then
		long id = 0;                     // FOLDERS: the request
	};
	enum OutKind { SEND, EVENT, DONE, REPLY };
	struct Out {
		Out(OutKind k, unsigned g, std::string x = {}, std::string y = {}, long i = 0) : kind(k), gen(g), a(std::move(x)), b(std::move(y)), id(i) {}
		OutKind kind;
		unsigned gen = 0;
		std::string a, b;                // SEND: bytes; EVENT: kind, json; REPLY: json
		long id = 0;
	};

	std::string root;
	hfsync::SyncOptions opts;

	~SyncWorker() { stop(); }

	void start()
	{
		if (th_.joinable()) return;
		run_ = true;
		th_ = std::thread([this] { loop(); });
	}
	void stop()
	{
		{ std::lock_guard<std::mutex> g(in_m_); run_ = false; }
		cv_.notify_one();
		if (th_.joinable()) th_.join();
	}

	// From the audio loop. try_put: false when the queue is busy (keep the commands, try again next period).
	bool try_put(std::deque<Cmd> &cmds, bool wake)
	{
		if (cmds.empty()) return true;
		std::unique_lock<std::mutex> g(in_m_, std::try_to_lock);
		if (!g.owns_lock()) return false;
		for (auto &c : cmds) in_.push_back(std::move(c));
		cmds.clear();
		g.unlock();
		if (wake) cv_.notify_one();
		return true;
	}
	bool try_take(std::deque<Out> &out)
	{
		std::unique_lock<std::mutex> g(out_m_, std::try_to_lock);
		if (!g.owns_lock()) return false;
		if (out.empty()) out.swap(out_);
		else { for (auto &o : out_) out.push_back(std::move(o)); out_.clear(); }
		return true;
	}

	// The peers with a synced folder (a scan of the root, file counts and sizes) as JSON.
	static std::string folders_json(const std::string &root)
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

private:
	std::thread th_;
	std::mutex in_m_, out_m_;
	std::condition_variable cv_;
	bool run_ = false;                   // (under in_m_)
	std::deque<Cmd> in_;
	std::deque<Out> out_;

	// the worker's own: the session and its files
	std::unique_ptr<hfsync::Folder> folder_;
	std::unique_ptr<hfsync::State> fstate_;
	std::unique_ptr<hfsync::Cache> cache_;
	std::unique_ptr<hfsync::SyncSession> sess_;
	unsigned gen_ = 0;
	bool done_sent_ = false;
	std::deque<Out> pend_;               // results not yet in out_ (its lock is taken once a round)

	void end()
	{
		sess_.reset();
		folder_.reset();
		fstate_.reset();
		cache_.reset();                  // (saves the cache)
	}

	void loop()
	{
		// normal priority, never the audio loop's SCHED_FIFO (inherited when started from a real-time thread)
		{ sched_param sp{}; pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp); }
		std::deque<Cmd> cmds;
		for (;;) {
			{
				std::unique_lock<std::mutex> g(in_m_);
				// a session ticks every 20 ms (its sender, its progress); with none, wait for a command
				if (in_.empty() && run_) {
					if (sess_) cv_.wait_for(g, std::chrono::milliseconds(20));
					else cv_.wait(g, [this] { return !in_.empty() || !run_; });
				}
				if (!run_) break;
				cmds.swap(in_);
			}
			for (Cmd &c : cmds) run(c);
			cmds.clear();
			if (sess_) {
				sess_->tick(hfsync::now_s());
				if (sess_->done() && !done_sent_) { done_sent_ = true; pend_.push_back(Out{DONE, gen_, "", "", 0}); }
			}
			if (!pend_.empty()) {
				std::lock_guard<std::mutex> g(out_m_);
				for (auto &o : pend_) out_.push_back(std::move(o));
				pend_.clear();
			}
		}
		end();
	}

	void run(Cmd &c)
	{
		const double now = hfsync::now_s();
		switch (c.kind) {
		case START: {
			end();
			gen_ = c.gen;
			done_sent_ = false;
			const std::string &role = c.a, &mycall = c.b, &p = c.c;
			hfsync::Folder::mkpath(root + "/" + p);   // make sure this peer's folder exists (callee side, too)
			folder_.reset(new hfsync::Folder(root + "/" + p, opts.ignore));
			fstate_.reset(new hfsync::State(root + "/.hf-sync/" + p, p));
			cache_.reset(new hfsync::Cache(root + "/.hf-sync/" + p + "/cache"));
			const unsigned gen = gen_;
			sess_.reset(new hfsync::SyncSession(role, mycall, p, *folder_, *fstate_, *cache_, opts,
			                                    [this, gen](const std::string &b) { pend_.push_back(Out{SEND, gen, b, "", 0}); },
			                                    [this, gen, p](const std::string &kind, const std::string &json) {
				                                    const std::string j = json.size() >= 2 && json[0] == '{' ? "{\"peer\":" + jsonm::quote(p) + "," + json.substr(1) : json;
				                                    pend_.push_back(Out{EVENT, gen, kind, j, 0});
			                                    }));
			sess_->link_up(now);
			break;
		}
		case FEED: if (sess_ && c.gen == gen_) sess_->feed(c.a, now); break;
		case TXP: if (sess_ && c.gen == gen_) sess_->set_tx_pending(c.pending, c.handed); break;
		case LINK_DOWN: if (sess_ && c.gen == gen_) sess_->link_down(now); break;
		case END: if (c.gen == gen_) end(); break;
		case MKDIR: hfsync::Folder::mkpath(c.a); break;
		case FOLDERS: pend_.push_back(Out{REPLY, 0, folders_json(root), "", c.id}); break;
		}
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

class SyncIface {
public:
	std::string root;                    // where the per-peer folders live
	hfsync::SyncOptions opts;
	std::function<void(const std::string &kind, const std::string &json)> on_event;   // "state","progress","info","ended",...

	~SyncIface() { stop(); }

	bool start(Core &core, std::string &err)
	{
		core_ = &core;
		(void)err;
		if (!root.empty()) hfsync::Folder::mkpath(root);   // create the sync root so it exists and the user can find it
		w_.root = root;
		w_.opts = opts;
		w_.start();
		core.on_rx([this](const std::string &t) { if (!t.empty()) { std::lock_guard<std::mutex> g(m_); rxbuf_ += t; } });
		return true;
	}

	void pump()
	{
		if (!core_) return;
		const Core::LinkState L = core_->link_state();
		const int64_t handed_at_L = handed_;   // what of the session's bytes the link had when tx_pending was read

		// the worker's results first: the bytes it has to send, its events, its session's end
		take_results();

		if (L.state == Core::LinkState::CONNECTED && last_ != Core::LinkState::CONNECTED && !active_) {
			if (L.caller && !want_call_.empty()) start_session("caller", want_call_);
			// The answering side starts when the caller's sync HELLO arrives (below), not when the link comes up:
			// the link may be for a chat or a host interface, or a sync may be started on a link already up.
		}
		if (L.state != Core::LinkState::CONNECTED) { probe_ = hfsync::Scanner{}; pre_.clear(); }
		if (L.state == Core::LinkState::STANDBY && last_ != Core::LinkState::STANDBY) {
			if (active_) { cmd(SyncWorker::LINK_DOWN); end_session(); }
			else if (!want_call_.empty()) emit("info", "{\"text\":\"call to " + want_call_ + " did not connect\"}");
			want_call_.clear();
		}
		last_ = L.state;

		std::string rx;
		{ std::lock_guard<std::mutex> g(m_); rx.swap(rxbuf_); }
		if (!active_ && listen_ && L.state == Core::LinkState::CONNECTED && !rx.empty()) {
			// a link without a sync: answer when the other station's sync HELLO arrives (a whole, checked frame)
			pre_ += rx;
			if (pre_.size() > 65536) pre_.erase(0, pre_.size() - 65536);
			bool hello = false;
			for (const hfsync::Frame &f : probe_.feed(rx)) hello = hello || f.type == hfsync::HELLO;
			if (hello) {
				start_session("callee", L.remote.empty() ? std::string("?") : L.remote);
				rx.swap(pre_);
				pre_.clear();
				probe_ = hfsync::Scanner{};
			}
		}
		if (active_) {
			if (!rx.empty()) { SyncWorker::Cmd c{SyncWorker::FEED}; c.gen = gen_; c.a = std::move(rx); stage_.push_back(std::move(c)); wake_ = true; }
			if (L.tx_pending != last_pending_ || handed_at_L != last_handed_) {
				last_pending_ = L.tx_pending;
				last_handed_ = handed_at_L;
				SyncWorker::Cmd c{SyncWorker::TXP};
				c.gen = gen_;
				c.pending = L.tx_pending;
				c.handed = handed_at_L;
				stage_.push_back(std::move(c));
			}
			if (done_) {
				if (others_busy && others_busy()) end_session();   // a chat shares the link: leave it up
				else if (L.state == Core::LinkState::CONNECTED) core_->disconnect();
			}
		}
		if (w_.try_put(stage_, wake_)) wake_ = false;
		maybe_post_state();
	}

	void stop() { w_.stop(); }

	// ---- driven by the GUI / WebSocket ----

	std::string call(const std::string &peer)
	{
		if (!core_) return "sync not started";
		const Core::LinkState L = core_->link_state();
		if (active_) return "a sync is already running";
		if (L.state == Core::LinkState::CALLING) return "a link is being set up";
		const std::string p = up(peer);
		if (p.empty()) return "no call sign";
		if (L.state == Core::LinkState::CONNECTED) {
			// a link is up already (a chat, or a sync that ended): sync over it, no new call
			const std::string r = up(L.remote);
			if (!r.empty() && r != p) return "linked with " + r + ": end that link first to sync with " + p;
			start_session("caller", r.empty() ? p : r);   // (makes the peer's folder)
			emit("info", "{\"text\":\"syncing with " + p + " over the link that is up\"}");
			flush();
			return "";
		}
		want_call_ = p;
		{ SyncWorker::Cmd c{SyncWorker::MKDIR}; c.a = root + "/" + p; stage_.push_back(std::move(c)); wake_ = true; }   // the folder we keep in sync with p — ready for files now
		core_->connect(p);
		emit("info", "{\"text\":\"calling " + p + " to sync\"}");
		flush();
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
			if (active_) { cmd(SyncWorker::LINK_DOWN); end_session(); }
		} else {
			if (active_) cmd(SyncWorker::LINK_DOWN);
			if (core_ && core_->link_state().state != Core::LinkState::STANDBY) core_->disconnect();
		}
		want_call_.clear();
		flush();
	}

	// For the GUI: the peers with a synced folder. The scan runs on the worker; `reply` gets the JSON later, on
	// the audio loop (in pump()).
	void folders(std::function<void(const std::string &)> reply)
	{
		const long id = ++req_;
		replies_[id] = std::move(reply);
		SyncWorker::Cmd c{SyncWorker::FOLDERS};
		c.id = id;
		stage_.push_back(std::move(c));
		wake_ = true;
		flush();
	}

	// The other application on the same link (chat): whether it has a session now, and taking over the PDuplex
	// value to restore when this one ends first. Set by the front end.
	std::function<bool()> others_busy;
	std::function<void(int)> hand_pduplex;
	bool active() const { return active_; }
	void adopt_pduplex(int v) { saved_pduplex_ = v; }

	std::string state_json() const
	{
		const Core::LinkState L = core_ ? core_->link_state() : Core::LinkState{};
		return "{\"syncing\":" + std::string(active_ ? "true" : "false") + ",\"peer\":" + jsonm::quote(active_ ? sess_peer_ : std::string()) +
		       ",\"listening\":" + (listen_ ? "true" : "false") + ",\"calling\":" + jsonm::quote(want_call_) + ",\"link\":" + std::to_string(int(L.state)) +
		       ",\"root\":" + jsonm::quote(root) + "}";
	}

private:
	Core *core_ = nullptr;
	SyncWorker w_;
	std::deque<SyncWorker::Cmd> stage_;  // commands for the worker not yet in its queue
	bool wake_ = false;                  // (one of them wants the worker now)
	std::deque<SyncWorker::Out> res_;    // its results, taken
	unsigned gen_ = 0;                   // the session now (each start_session a new one)
	bool active_ = false, done_ = false;
	int64_t handed_ = 0, last_handed_ = -1;   // this session's bytes given to the link
	size_t last_pending_ = size_t(-1);
	long req_ = 0;
	std::map<long, std::function<void(const std::string &)>> replies_;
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
	void cmd(SyncWorker::Kind k) { SyncWorker::Cmd c{k}; c.gen = gen_; stage_.push_back(std::move(c)); wake_ = true; }
	void flush() { if (w_.try_put(stage_, wake_)) wake_ = false; }

	void take_results()
	{
		if (!w_.try_take(res_)) return;   // busy: next period
		while (!res_.empty()) {
			SyncWorker::Out o = std::move(res_.front());
			res_.pop_front();
			switch (o.kind) {
			case SyncWorker::SEND:
				// only the running session's bytes (a session ended or replaced sends nothing more)
				if (active_ && o.gen == gen_) { handed_ += int64_t(o.a.size()); core_->send(o.a); }
				break;
			case SyncWorker::EVENT: emit(o.a, o.b); break;
			case SyncWorker::DONE: if (active_ && o.gen == gen_) done_ = true; break;
			case SyncWorker::REPLY: {
				auto it = replies_.find(o.id);
				if (it != replies_.end()) { auto f = std::move(it->second); replies_.erase(it); if (f) f(o.a); }
				break;
			}
			}
		}
	}

	void start_session(const std::string &role, const std::string &peer)
	{
		const std::string p = up(peer);
		sess_peer_ = p;
		saved_pduplex_ = 0;
		{ jsonm::Value v; if (jsonm::parse(core_->settings_json(), v)) saved_pduplex_ = int(v.num("pduplex", 0)); }
		if (saved_pduplex_ != 1) core_->set("pduplex", "1");
		gen_++;
		active_ = true;
		done_ = false;
		handed_ = 0;
		last_handed_ = -1;
		last_pending_ = size_t(-1);
		SyncWorker::Cmd c{SyncWorker::START};
		c.gen = gen_;
		c.a = role;
		c.b = core_->mycall();
		c.c = p;
		stage_.push_back(std::move(c));
		wake_ = true;
		maybe_post_state();
		core_->log("[sync] " + role + " session with " + p + "\n");
	}

	void end_session()
	{
		cmd(SyncWorker::END);
		active_ = done_ = false;
		if (core_ && saved_pduplex_ != 1) {   // put the changeover setting back (or leave that to a chat still running)
			if (others_busy && others_busy() && hand_pduplex) hand_pduplex(saved_pduplex_);
			else core_->set("pduplex", std::to_string(saved_pduplex_));
		}
		maybe_post_state();
	}
};

}  // namespace signum
