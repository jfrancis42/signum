// sched_iface.hpp: the scheduler, the channel chart and the station positions, as the front end runs them
// (docs/md/schedule.md, docs/md/position.md). Lives beside SyncIface: pump() on the audio loop's thread (never
// blocks: the files are read and written on a worker thread, rigctld is asked on SchedRig's), handle() for the
// WebSocket's sched_* / lqa_* / station_* messages, console() for the SCHED command.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "os_compat.hpp"
#include "schedule.hpp"
#include "rules.hpp"
#include "lqa.hpp"
#include "ale.hpp"
#include "stations.hpp"
#include "sched_rig.hpp"
#include "tesla.hpp"
#include "../tnc_core.hpp"
#include "../sync/sync_iface.hpp"
#include "../sync/signing.hpp"
#include "../transport/probe.hpp"
#include "../util/json_mini.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <algorithm>
#include <string>
#include <thread>
#include <vector>

namespace signum {
namespace sched {

// ---- small file helpers (the worker's thread) ----
inline bool read_file(const std::string &p, std::string &out, size_t max = 4 * 1024 * 1024)
{
	FILE *f = std::fopen(p.c_str(), "rb");
	if (!f) return false;
	out.clear();
	char b[8192];
	size_t n;
	while ((n = std::fread(b, 1, sizeof b, f)) > 0) { out.append(b, n); if (out.size() > max) { std::fclose(f); return false; } }
	std::fclose(f);
	return true;
}
inline void mkpath(const std::string &p)
{
	for (size_t i = 1; i <= p.size(); i++)
		if (i == p.size() || p[i] == '/') ::mkdir(p.substr(0, i).c_str(), 0700);
}
// written whole or not at all; the temporary name is one file sync never carries (.~hf-sync-*)
inline bool write_file(const std::string &p, const std::string &text)
{
	const size_t sl = p.rfind('/');
	const std::string dir = sl == std::string::npos ? "." : p.substr(0, sl);
	mkpath(dir);
	const std::string tmp = dir + "/.~hf-sync-sched-" + std::to_string(::getpid());
	FILE *f = std::fopen(tmp.c_str(), "wb");
	if (!f) return false;
	const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
	if (std::fclose(f) != 0 || !ok) { ::unlink(tmp.c_str()); return false; }
	return os::rename(tmp.c_str(), p.c_str()) == 0;
}
inline std::vector<std::string> list_dir(const std::string &d, bool dirs)
{
	std::vector<std::string> r;
	DIR *dp = ::opendir(d.c_str());
	if (!dp) return r;
	while (dirent *e = ::readdir(dp)) {
		const std::string n = e->d_name;
		if (n.empty() || n[0] == '.') continue;
		struct stat st{};
		if (::stat((d + "/" + n).c_str(), &st) != 0) continue;
		if (dirs ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)) r.push_back(n);
	}
	::closedir(dp);
	std::sort(r.begin(), r.end());
	return r;
}
inline bool ends_with(const std::string &s, const std::string &x) { return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0; }

// The worker: jobs run in order on its thread; what they hand back runs on the loop's (take()).
class IoWorker {
public:
	~IoWorker() { stop(); }
	void start() { run_ = true; th_ = std::thread([this] { loop(); }); }
	void stop()
	{
		{ std::lock_guard<std::mutex> g(m_); if (!run_) return; run_ = false; }
		cv_.notify_all();
		if (th_.joinable()) th_.join();
	}
	// from the loop: staged, handed over when the lock is free (never waits)
	void put(std::function<void()> f) { stage_.push_back(std::move(f)); flush(); }
	void flush()
	{
		if (stage_.empty()) return;
		std::unique_lock<std::mutex> g(m_, std::try_to_lock);
		if (!g.owns_lock()) return;
		for (auto &f : stage_) jobs_.push_back(std::move(f));
		stage_.clear();
		cv_.notify_all();
	}
	// from a job: something to run on the loop
	void back(std::function<void()> f) { std::lock_guard<std::mutex> g(r_); res_.push_back(std::move(f)); }
	void take(std::vector<std::function<void()>> &out)
	{
		std::unique_lock<std::mutex> g(r_, std::try_to_lock);
		if (!g.owns_lock()) return;
		for (auto &f : res_) out.push_back(std::move(f));
		res_.clear();
	}
	// at the end (no loop any more): the jobs still queued, run here
	void drain()
	{
		flush();
		for (;;) {
			std::function<void()> f;
			{ std::lock_guard<std::mutex> g(m_); if (jobs_.empty()) break; f = std::move(jobs_.front()); jobs_.pop_front(); }
			f();
		}
	}

private:
	std::thread th_;
	std::mutex m_, r_;
	std::condition_variable cv_;
	bool run_ = false;
	std::deque<std::function<void()>> jobs_;
	std::vector<std::function<void()>> stage_, res_;
	void loop()
	{
		std::unique_lock<std::mutex> g(m_);
		for (;;) {
			while (run_ && jobs_.empty()) cv_.wait(g);
			if (!run_ && jobs_.empty()) return;
			if (jobs_.empty()) continue;
			auto f = std::move(jobs_.front());
			jobs_.pop_front();
			g.unlock();
			f();
			g.lock();
		}
	}
};

class SchedIface {
public:
	// set before start()
	std::string state_root;               // $XDG_STATE_HOME/signum: schedule/, lqa/, positions.json
	std::string rig_spec;                 // --sched-rig ("" = the core's rig_endpoint())
	bool rules_us = true;                 // --rules us|none
	int presence_min = 10;                // --sched-presence
	bool start_off = false;               // --sched off
	std::string shared_why;               // another Signum holds the state folder: the scheduler stays off (and writes nothing)
	bool sign_on = false;                 // --sound-sign on: sign our soundings (docs/md/sounding.md "Signed soundings")
	std::function<void(const std::string &stream_json)> on_event;   // the "sched" stream

	~SchedIface() { stop(); }

	bool start(Core &core, SyncIface &sync, std::string &err)
	{
		(void)err;
		core_ = &core; sync_ = &sync;
		mycall_ = upper(core.mycall());
		sched_dir_ = state_root + "/schedule";
		lqa_dir_ = state_root + "/lqa";
		mkpath(sched_dir_); mkpath(lqa_dir_);
		load_all();
		keys_start();
		if (start_off || !shared_why.empty()) on_ = false;
		if (!shared_why.empty()) log("off: " + shared_why);
		const std::string rs = rig_spec.empty() ? core.rig_endpoint() : rig_spec;
		if (!rs.empty() && !rig_.set_endpoint(rs)) log("--sched-rig " + rs + ": not HOST:PORT; the scheduler cannot change frequency");
		io_.start();
		core.on_sounding([this](const std::string &j, const std::vector<std::string> &) { heard_sounding(j); });
		sync.on_probe = [this](const transport::probe::Result &r) { probe_result(r); };   // a probe over an external modem or TCP: either end
		core.set_sched_cmd([this](const std::string &a) { return console(a); });
		last_t_ = now();
		rig_read_t_ = last_t_ - 45;   // the first read after 15 s: the core's own poll (if any) comes first
		log(std::string("scheduler ") + (on_ ? "on" : "off") + ", active schedule " + (active_.empty() ? "none" : active_) + ", rules " + (rules_us ? "us" : "none") +
		    ", rigctld " + (rig_.configured() ? rig_.endpoint() : std::string("none (no frequency changes)")));
		return true;
	}
	void stop()
	{
		if (!core_) return;
		save_chart(true);
		if (sync_) sync_->on_probe = nullptr;
		io_.stop();
		io_.drain();
		rig_.stop();
		core_ = nullptr;
	}

	// a sync event (SyncIface::on_event): after a session, look at what it brought
	void on_sync_event(const std::string &kind, const std::string &json)
	{
		if (kind != "ended") return;
		sync_ended_ = true;
		jsonm::Value v;
		if (jsonm::parse(json, v)) sync_error_ = v.str("error");
		scan_t_ = 0;   // the received schedules and charts now
		recpos_t_ = 0;   // and the positions in the node records it brought
	}

	void pump()
	{
		if (!core_) return;
		std::vector<std::function<void()>> done;
		io_.take(done);
		for (auto &f : done) f();
		io_.flush();
		if (user_id_ && !user_put_) user_put_ = rig_.put(user_job_);   // (the lock was busy)
		SchedRig::Result rr;
		while (rig_.take(rr)) rig_result(rr);
		const double t = mono();
		if (t - tick_t_ < 0.25) return;
		tick_t_ = t;
		const int64_t T = now();
		link_sample(T);
		tick(T);
		if (T - scan_t_ >= 300 && !sync_->active()) { scan_t_ = T; scan_sync(); }
		if (T - recpos_t_ >= 60) { recpos_t_ = T; record_positions(); }
		if (T - chart_save_t_ >= 60) { chart_save_t_ = T; save_chart(false); }
		if (sign_on && T - krot_t_ >= 3600) keys_rotate(false);
		if (run_.phase == IDLE && core_->rig_hz() > 0) { radio_khz_ = core_->rig_hz() / 1000.0; rig_read_t_ = T; }   // the core polls it: no second reader
		if (T - rig_read_t_ >= 60 && run_.phase == IDLE && standby_ok() && rig_.configured()) {   // the radio's frequency now (moved by hand?)
			rig_read_t_ = T;
			SchedRig::Job j; j.id = ++rig_id_; read_only_id_ = j.id;
			rig_.put(j);
		}
		const std::string s = state_json();
		if (s != last_state_) { last_state_ = s; emit("{\"type\":\"sched\",\"event\":\"state\",\"data\":" + s + "}"); }
	}

	// ---- the WebSocket (src/web/README.md "Schedule"): true if the type is ours; reply: the answer's JSON ----
	bool handle(const std::string &type, const jsonm::Value &v, std::function<void(const std::string &)> reply, std::function<void(const std::string &, bool)> result)
	{
		if (type.compare(0, 6, "sched_") != 0 && type.compare(0, 4, "lqa_") != 0 && type.compare(0, 8, "station_") != 0 && type.compare(0, 5, "keys_") != 0 && type != "position_set") return false;
		auto ok_or = [&](const std::string &why, const std::string &okt) { result(why.empty() ? okt : why, why.empty()); };
		if (type == "sched_state") { reply("{\"type\":\"sched\",\"event\":\"state\",\"data\":" + state_json() + "}"); reply(list_msg()); return true; }
		if (type == "sched_list") { reply(list_msg()); return true; }
		if (type == "sched_get") {
			auto it = mine_.find(v.str("sched"));
			if (it == mine_.end()) { result("no schedule " + v.str("sched"), false); return true; }
			reply("{\"type\":\"sched\",\"event\":\"schedule\",\"data\":{\"id\":" + jsonm::quote(it->first) + ",\"text\":" + jsonm::quote(to_json(it->second)) +
			      ",\"findings\":" + findings_json(check(it->second, rules_us, params())) + "}}");
			return true;
		}
		if (type == "sched_check") {
			Schedule s; std::string why;
			if (!from_json(v.str("text"), s, why)) { result(why, false); return true; }
			const auto f = check(s, rules_us, params());
			reply("{\"type\":\"sched\",\"event\":\"check\",\"data\":{\"findings\":" + findings_json(f) + "}}");
			result(has_error(f) ? "refused: " + findings_text(f, true) : "no errors", !has_error(f));
			return true;
		}
		if (type == "sched_put") { std::string id; const std::string why = put(v.str("text"), id); ok_or(why, "saved " + id); if (why.empty()) reply(list_msg()); return true; }
		if (type == "sched_import") { std::string id; const std::string why = put(v.str("text"), id, true); ok_or(why, "imported " + id + " (not active)"); if (why.empty()) reply(list_msg()); return true; }
		if (type == "sched_delete") { ok_or(remove(v.str("sched")), "deleted " + v.str("sched")); reply(list_msg()); return true; }
		if (type == "sched_activate") { ok_or(activate(v.str("sched")), v.str("sched").empty() || v.str("sched") == "-" ? "no active schedule" : "active: " + v.str("sched")); return true; }
		if (type == "sched_on" && !shared_why.empty()) { result("the scheduler is off: " + shared_why, false); return true; }
		if (type == "sched_on") { set_on(bval(v, "on", true)); result(on_ ? "scheduler on" : "scheduler off", true); return true; }
		if (type == "sched_present") { present(); result("presence confirmed for " + std::to_string(presence_min) + " min", true); return true; }
		if (type == "sched_absent") { present_until_ = 0; log("presence withdrawn"); result("presence withdrawn", true); return true; }
		if (type == "sched_enable") { ok_or(enable(v.str("sched"), v.str("entry"), bval(v, "on", true)), "done"); reply(list_msg()); return true; }
		if (type == "sched_run") { ok_or(run_now(v.str("entry")), "running " + v.str("entry")); return true; }
		if (type == "sched_cancel") { ok_or(cancel(), "cancelled"); return true; }
		if (type == "sched_ale_plan") { reply("{\"type\":\"sched\",\"event\":\"ale_plan\",\"data\":" + ale_plan_json(upper(v.str("peer"))) + "}"); return true; }
		if (type == "sched_probe") { ok_or(probe_start(v.str("peer"), v.num("khz", 0), v.str("transport")), "probe of " + (v.str("peer").empty() ? std::string("every station") : upper(v.str("peer"))) + " started"); return true; }
		if (type == "sched_ale_call") { ok_or(ale_start(v.str("peer")), "ALE call to " + upper(v.str("peer")) + " started"); return true; }
		if (type == "sched_export") { ok_or(export_to(v.str("sched"), v.str("peer")), "written to " + upper(v.str("peer")) + "'s sync folder: it goes with the next sync"); return true; }
		if (type == "sched_download") {
			auto it = mine_.find(v.str("sched"));
			if (it == mine_.end()) { result("no schedule " + v.str("sched"), false); return true; }
			reply("{\"type\":\"sched\",\"event\":\"download\",\"data\":{\"name\":" + jsonm::quote(it->first + ".json") + ",\"text\":" + jsonm::quote(to_json(it->second)) + "}}");
			return true;
		}
		if (type == "sched_received") { scan_t_ = 0; reply(list_msg()); return true; }
		if (type == "sched_adopt") { ok_or(adopt(v.str("peer"), v.str("sched"), true), "adopted " + v.str("sched")); reply(list_msg()); return true; }
		if (type == "sched_trust") {
			const std::string k = upper(v.str("peer"));
			if (k.empty()) { result("no peer", false); return true; }
			if (bval(v, "on", true)) trust_.insert(k); else trust_.erase(k);
			save_state();
			result(std::string(bval(v, "on", true) ? "trusting " : "not trusting ") + k, true);
			reply(list_msg());
			return true;
		}
		if (type == "sched_history") { reply("{\"type\":\"sched\",\"event\":\"history\",\"data\":" + history_json() + "}"); return true; }
		if (type == "lqa_get") {
			const std::string st = upper(v.str("station"));
			const Chart *c = st.empty() || st == mycall_ ? &chart_ : nullptr;
			if (!c) { auto it = others_.find(st); if (it != others_.end()) c = &it->second; }
			if (!c) { result("no chart from " + st, false); return true; }
			reply("{\"type\":\"sched\",\"event\":\"lqa\",\"data\":{\"station\":" + jsonm::quote(c->station) + ",\"stations\":" + chart_list() + ",\"chart\":" + c->json() + "}}");
			return true;
		}
		if (type == "station_list") { reply(stations_msg()); return true; }
		if (type == "keys_get") { reply(keys_msg()); return true; }
		if (type == "keys_sign") {
			// (signed soundings are signatures: a build without signing has none, docs/md/signing.md)
			if (bval(v, "on", true) && !hfsync::signing::built()) { result(hfsync::signing::needs_signing("signing soundings"), false); return true; }
			sign_on = bval(v, "on", true);
			keys_rotate(true);
			core_->set_sound_signer(sign_on ? signer_fn() : nullptr);
			log(std::string("signed soundings ") + (sign_on ? "on" : "off"));
			result(std::string("signing ") + (sign_on ? "on" : "off"), true);
			emit(keys_msg());
			return true;
		}
		if (type == "keys_forget") {   // a station's keys dropped: its next key file is taken on first use again
			const std::string c = upper(v.str("call"));
			const bool had = kstore_.peers.erase(c) != 0;
			io_.put([d = keys_dir_ + "/peers", c]() { for (const auto &n : list_dir(d, false)) if (n.rfind(c + "@", 0) == 0) ::unlink((d + "/" + n).c_str()); });
			kseen_.clear();
			result(had ? "forgot " + c + "'s keys" : "no keys held for " + c, had);
			emit(keys_msg());
			return true;
		}
		if (type == "station_set") {
			const std::string why = st_.set_manual(v.str("call"), v.str("at"), v.str("label"));
			if (why.empty()) save_positions();
			ok_or(why, "saved");
			if (why.empty()) { emit(stations_msg()); core_->notify("station", {upper(v.str("call")), v.str("at"), v.str("label")}); }
			return true;
		}
		if (type == "station_prefer") { st_.prefer_sent = bval(v, "sent", true); save_positions(); result(st_.prefer_sent ? "a station's own position wins" : "the position typed here wins", true); emit(stations_msg()); return true; }
		if (type == "position_set") {
			const std::string why = core_->position_set(v.str("key"), v.str("value"));
			ok_or(why, "done");
			if (why.empty()) { core_->startup_set(v.str("key") == "precision" ? "position-precision" : v.str("key") == "units" ? "gps-units" : v.str("key") == "from_gps" ? "position-from-gps" : v.str("key") == "gps" ? "gps" : "position", v.str("key") == "gps" && v.str("value") == "on" ? std::string("127.0.0.1:2947") : v.str("value")); emit(stations_msg()); }
			return true;
		}
		result("unknown " + type, false);
		return true;
	}

	// ---- the console's SCHED command ----
	std::string console(const std::string &arg0)
	{
		std::string arg = arg0;
		while (!arg.empty() && arg.back() == ' ') arg.pop_back();
		const size_t sp = arg.find(' ');
		const std::string verb = upper(arg.substr(0, sp)), rest = sp == std::string::npos ? std::string() : arg.substr(sp + 1);
		auto out = [](const std::string &s) { return "*** SCHED: " + s + "\r\n"; };
		if (verb.empty()) {
			int which = -1;
			const Schedule *a = active();
			const int64_t nx = a && on_ ? next_due(*a, now(), which) : -1;
			std::string s = std::string(on_ ? "ON" : "OFF") + ", active " + (active_.empty() ? "none" : active_) + ", rules " + (rules_us ? "us" : "none");
			if (nx > 0 && which >= 0) s += ", next " + a->entries[size_t(which)].id + " (" + action_name(a->entries[size_t(which)].action) + ") at " + fmt_utc(nx);
			s += ", presence " + (present_now() ? "until " + fmt_utc(present_until_) : std::string("not confirmed"));
			if (cur_khz_ > 0) s += ", scheduled " + khz_text(cur_khz_) + " kHz";
			if (run_.phase != IDLE) s += ", running " + run_.e.id;
			return out(s);
		}
		if (verb == "ON" && !shared_why.empty()) return out("the scheduler is off: " + shared_why);
		if (verb == "ON" || verb == "OFF") { set_on(verb == "ON"); return out(on_ ? "ON" : "OFF"); }
		if (verb == "PRESENT") { present(); return out("presence confirmed until " + fmt_utc(present_until_)); }
		if (verb == "LIST") {
			std::string s;
			for (const auto &kv : mine_) s += "*** SCHED: " + kv.first + " rev " + std::to_string(kv.second.rev) + ", " + std::to_string(kv.second.entries.size()) + " entries" + (kv.first == active_ ? " (active)" : "") + "\r\n";
			for (const auto &r : recv_) s += "*** SCHED: received from " + r.peer + ": " + r.s.id() + " rev " + std::to_string(r.s.rev) + (has_error(r.f) ? " (refused by the rule check)" : "") + "\r\n";
			return s.empty() ? out("no schedules") : s;
		}
		if (verb == "USE") { const std::string why = activate(rest); return out(why.empty() ? "active: " + (active_.empty() ? std::string("none") : active_) : why); }
		if (verb == "RUN") { const std::string why = run_now(rest); return out(why.empty() ? "running " + rest : why); }
		if (verb == "PROBE") {   // SCHED PROBE PEER [KHZ] [TRANSPORT]: the ALE probe; with a transport (vara-fm, ax25-1200, tcp, ...) the connectivity probe
			std::vector<std::string> w;
			for (size_t a = 0; a < rest.size();) {
				size_t b = rest.find(' ', a);
				if (b == std::string::npos) b = rest.size();
				if (b > a) w.push_back(rest.substr(a, b - a));
				a = b + 1;
			}
			std::string tr, peer = w.empty() ? std::string() : w[0];
			double khz = 0;
			for (size_t i = 1; i < w.size(); i++) {
				char *end = nullptr;
				const double x = std::strtod(w[i].c_str(), &end);
				if (end && *end == 0 && end != w[i].c_str()) khz = x; else tr = w[i];
			}
			if (w.size() == 1 && (w[0] == "*" || w[0][0] == '@')) peer = w[0];
			const std::string why = probe_start(peer, khz, tr);
			return out(why.empty() ? "probe started" : why);
		}
		if (verb == "ALE") {   // SCHED ALE PEER: call it by ALE and sync; SCHED ALE PEER ?: the channels it would try
			const size_t s2 = rest.find(' ');
			const std::string peer = upper(rest.substr(0, s2));
			if (s2 != std::string::npos && rest.substr(s2 + 1) == "?") {
				std::string s;
				for (const auto &c : ale_plan_for(peer)) { char b[160]; std::snprintf(b, sizeof b, "*** SCHED: ALE %s %s kHz%s%s from %s, %.0f dB\r\n", peer.c_str(), khz_text(c.khz).c_str(), c.chan.empty() ? "" : " ch ", c.chan.c_str(), fmt_utc(c.start).c_str(), c.score); s += b; }
				return s.empty() ? out("ALE: no channel for " + peer) : s;
			}
			const std::string why = ale_start(peer);
			return out(why.empty() ? "ALE call to " + peer + " started" : why);
		}
		if (verb == "ADOPT") {   // SCHED ADOPT PEER ID
			const size_t s2 = rest.find(' ');
			const std::string why = s2 == std::string::npos ? std::string("SCHED ADOPT PEER ID") : adopt(rest.substr(0, s2), rest.substr(s2 + 1), true);
			return out(why.empty() ? "adopted " + rest.substr(s2 + 1) : why);
		}
		if (verb == "EXPORT") {   // SCHED EXPORT ID PEER
			const size_t s2 = rest.find(' ');
			const std::string why = s2 == std::string::npos ? std::string("SCHED EXPORT ID PEER") : export_to(rest.substr(0, s2), rest.substr(s2 + 1));
			return out(why.empty() ? "exported: it goes with the next sync" : why);
		}
		return "*** SCHED: SCHED, SCHED ON|OFF, SCHED PRESENT, SCHED LIST, SCHED USE ID|-, SCHED RUN ENTRY, SCHED ALE PEER [?], SCHED PROBE PEER [KHZ] [TRANSPORT], SCHED ADOPT PEER ID, SCHED EXPORT ID PEER\r\n";
	}

	// The active schedule's sync entries (while the scheduler is on), for the router's contact times (src/sync/route.hpp)
	std::string sync_entries_json() const
	{
		const Schedule *a = on_ ? active() : nullptr;
		std::string j = "{\"op\":\"schedule\",\"entries\":[";
		bool first = true;
		if (a)
			for (const Entry &e : a->entries)
				if (e.on && e.action == Action::SYNC) { j += (first ? "" : ",") + entry_json(e); first = false; }
		return j + "]}";
	}

	// Where the active schedule keeps the station (while the scheduler is on), for this station's node record (the
	// watch plan, docs/md/nodes.md): [{"t":transport,"f":kHz,"m":mode,"bw":Hz,"s":min,"e":min,"d":days,"o":"s"}],
	// the record's own keys (sync/nodes.hpp NodeWatch). From sched::sit_spans: 7 days from today, UTC.
	std::string watch_json() const
	{
		const Schedule *a = on_ ? active() : nullptr;
		std::string j = "[";
		if (!a) return j + "]";
		bool first = true;
		for (const Span &sp : sit_spans(*a, now())) {
			const Entry &e = a->entries[sp.entry];
			const int s = sp.from / 60, en = sp.to / 60;
			if (s == en) continue;   // (under a minute)
			const size_t c = e.mode.find(':');
			j += (first ? "{" : ",{") + std::string("\"t\":") + jsonm::quote(e.transport) + ",\"f\":" + num_text(e.khz);
			if (!e.mode.empty()) j += ",\"m\":" + jsonm::quote(e.mode.substr(0, c));
			if (c != std::string::npos) j += ",\"bw\":" + std::to_string(std::atoi(e.mode.c_str() + c + 1));
			if (s) j += ",\"s\":" + std::to_string(s);
			if (en != 1440) j += ",\"e\":" + std::to_string(en);
			if (sp.days.kind == Days::DATE) j += ",\"d\":" + jsonm::quote(sp.days.text());
			else if (sp.days.kind == Days::WEEKDAYS) j += ",\"d\":" + std::to_string(sp.days.mask);
			j += ",\"o\":\"s\"}";
			first = false;
		}
		return j + "]";
	}

	std::string state_json() const
	{
		const Schedule *a = active();
		int which = -1;
		const int64_t T = now();
		const int64_t nx = a && on_ ? next_due(*a, T, which) : -1;
		std::string j = "{\"on\":" + std::string(on_ ? "true" : "false") + ",\"active\":" + jsonm::quote(active_) + ",\"rules\":\"" + (rules_us ? "us" : "none") +
		                "\",\"rig\":" + jsonm::quote(rig_.endpoint()) + ",\"present_until\":" + std::to_string((long long)(present_now() ? present_until_ : 0)) +
		                ",\"presence_min\":" + std::to_string(presence_min) + ",\"mycall\":" + jsonm::quote(mycall_);
		char b[96];
		std::snprintf(b, sizeof b, ",\"scheduled_khz\":%.3f,\"radio_khz\":%.3f", cur_khz_, radio_khz_);
		j += b;
		if (nx > 0 && which >= 0) {
			const Entry &e = a->entries[size_t(which)];
			j += ",\"next\":{\"entry\":" + jsonm::quote(e.id) + ",\"action\":\"" + action_name(e.action) + "\",\"t\":" + std::to_string((long long)nx) + ",\"khz\":" + num_text(e.khz) + "}";
		} else j += ",\"next\":null";
		j += ",\"running\":";
		if (run_.phase == IDLE) j += "null";
		else j += "{\"entry\":" + jsonm::quote(run_.e.id) + ",\"action\":\"" + action_name(run_.e.action) + "\",\"phase\":\"" + phase_name(run_.phase) + "\",\"by_hand\":" + (run_.by_hand ? "true" : "false") + "}";
		j += ",\"waiting\":" + std::to_string(pending_.size());
		return j + "}";
	}

	// ---- a frequency change the operator asked for (picking a station in the Chat or Sync tab: its map entry, or
	// the operator's own frequency; src/web/dest_iface.hpp, docs/md/transports.md "Which transport is used") ----
	// The same rigctld path the entries use (SchedRig: F, M when given, f read back), never keying anything. ""
	// = queued (the answer comes to on_user_tune), else why not. Refused while an entry of ours runs, while a
	// link, a transmission or a sync is in progress, and with no rigctld. The scheduler is not paused: its next
	// entry moves the radio as planned.
	std::function<void(bool ok, double khz, const std::string &text)> on_user_tune;
	bool rig_configured() const { return rig_.configured(); }
	std::string rig_endpoint() const { return rig_.endpoint(); }
	bool entry_running() const { return run_.phase != IDLE; }
	bool standby() const { return core_ && standby_ok(); }
	double radio_khz() const { return radio_khz_; }
	// the scheduler is on with an active schedule: when its next entry is due (UTC s; 0 = none, or off)
	int64_t next_entry_t() const { int w = -1; const Schedule *a = on_ ? active() : nullptr; const int64_t t = a ? next_due(*a, now(), w) : -1; return t > 0 ? t : 0; }
	bool user_tuning() const { return user_id_ != 0; }
	std::string user_tune(double khz, const std::string &mode, int passband)
	{
		if (!core_) return "the scheduler is not started";
		if (!rig_.configured()) return "no rigctld (--rig-freq, --ptt rig:, --own-rigctld or --sched-rig)";
		if (run_.phase != IDLE) return "the scheduler is running entry " + run_.e.id;
		if (!standby_ok()) return "a link, a transmission or a sync is in progress";
		if (user_id_) return "a frequency change is already under way";
		SchedRig::Job j;
		j.id = ++rig_id_;
		j.hz = khz * 1000.0;
		if (!core_->rig_hold_override(mode, 0)) { j.mode = mode; j.passband = passband; }   // (a --rig-mode hold runs: it sets the mode)
		user_id_ = j.id;
		user_job_ = j;
		user_put_ = rig_.put(j);
		log("frequency change asked by the operator: " + khz_text(khz) + " kHz" + (mode.empty() ? "" : " " + mode));
		return "";
	}

	// ---- the model (also for the tests) ----
	const Chart &chart() const { return chart_; }
	Chart &chart_mut() { return chart_; }
	StationParams params() const
	{
		StationParams p;
		if (core_) { p.sound_hz = core_->sound_hz(); core_->tune_params(p.tune_hz, p.tune_method); p.answering = core_->answering(); }
		return p;
	}

private:
	enum Phase { IDLE, RIG, TUNE, CWID, ACTION, SOUNDING, SYNCING, RETRY_RIG, RETURN_RIG, ALE_SLOT, ALE_CALL, ALE_WAIT, ALE_REPORT, PROBING };
	static const char *phase_name(Phase p)
	{
		static const char *const n[] = {"idle", "frequency", "tune", "cw-id", "action", "sounding", "sync", "frequency (also current)", "frequency (back)",
		                                "ALE: waiting for the station's slot", "ALE: calling", "ALE: waiting for the answer", "ALE: reporting", "probing"};
		return n[int(p)];
	}
	struct Pending { Entry e; int64_t due = 0; bool by_hand = false; bool waited = false; };
	struct Run {
		Phase phase = IDLE;
		Entry e;
		bool by_hand = false;
		int64_t due = 0;
		double t0 = 0;                    // this phase's start (mono)
		double target_khz = 0;
		std::string tx_refused, rule;     // the transmission refused (the frequency still changes)
		bool excursion = false, retried = false, connected = false, keyed = false, placed = false;
		double return_khz = 0;
		long rig_job = 0;
		std::string result, text;         // set when the action is done (before a return QSY)
		// ALE (docs/md/ale.md): the channels to try, best first, and where we are
		std::vector<AleCand> ale;
		size_t ale_i = 0;
		bool ale_acked = false, rx_was = false, rx_set = false;
		int ale_ack_snr = 0;
		double ale_rx_snr = 0;            // the S/N we heard the ACK at
		std::string ale_tried;            // "7102 (no answer), 10145 (ACK, -12 dB)"
		// the connectivity probe over an external transport (docs/md/sounding.md): the stations, and how far we are
		std::vector<std::string> pt;
		size_t pi = 0;
		int pok = 0, pn = 0;
		bool p_started = false;
		std::string p_peer, psum;
		double p_khz = 0;
	};
	struct Received { std::string peer, path; Schedule s; std::vector<Finding> f; };

	Core *core_ = nullptr;
	SyncIface *sync_ = nullptr;
	IoWorker io_;
	SchedRig rig_;
	std::string mycall_, sched_dir_, lqa_dir_;
	std::map<std::string, Schedule> mine_;
	std::vector<Received> recv_;
	std::set<std::string> trust_;
	std::string active_;
	bool on_ = false;
	int64_t present_until_ = 0;
	int64_t last_t_ = 0, scan_t_ = 0, chart_save_t_ = 0, rig_read_t_ = 0, recpos_t_ = 0;
	double tick_t_ = 0;
	double cur_khz_ = 0, radio_khz_ = 0;
	long rig_id_ = 0, read_only_id_ = 0;
	std::deque<Pending> pending_;
	Run run_;
	bool sync_ended_ = false;
	std::string sync_error_;
	Chart chart_;
	std::map<std::string, Chart> others_;   // the other stations' charts (by station)
	std::map<std::string, std::string> others_raw_;   // ... as their bytes came: relayed unchanged (unknown keys kept: compatibility.md)
	int64_t ale_hold_until_ = 0;            // answered an ALE call: the schedule's frequency changes wait till then
	std::string ale_hold_for_;
	struct Answered { std::string first; int64_t second; double snr; };
	std::deque<Answered> ale_answered_;   // (caller, when, its S/N here): one ACK per call, not one per decode
	Chart rep_;                             // what the others told us of how they hear us (ACK, REPORT)
	bool rep_dirty_ = false;
	bool chart_dirty_ = false;
	Stations st_;
	std::deque<std::string> hist_;
	std::string last_state_;
	// a link's S/N (the chart's "link" samples)
	std::string link_peer_;
	double link_sum_ = 0;
	int link_n_ = 0;

	static int64_t now() { return int64_t(std::time(nullptr)); }
	static double mono() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	static bool bval(const jsonm::Value &v, const char *k, bool def)
	{
		const jsonm::Value *x = v.get(k);
		if (!x) return def;
		return x->kind == jsonm::Value::BOOL ? x->b : x->kind == jsonm::Value::NUM ? x->n != 0 : def;
	}
	void emit(const std::string &j) { if (on_event) on_event(j); }
	void log(const std::string &s) { if (core_) core_->log("[sched] " + s + "\n"); }
	bool present_now() const { return present_until_ > now(); }
	const Schedule *active() const { auto it = mine_.find(active_); return it == mine_.end() ? nullptr : &it->second; }
	bool standby_ok() const
	{
		const Core::LinkState L = core_->link_state();
		return L.state == Core::LinkState::STANDBY && !L.transmitting && core_->quiet() && !sync_->active() && !sync_->link_busy();
	}

	// ---- the files ----
	std::string sched_path(const std::string &id) const { return sched_dir_ + "/" + id + ".json"; }
	void load_all()
	{
		for (const auto &n : list_dir(sched_dir_, false)) {
			if (!ends_with(n, ".json") || n == "state.json") continue;
			std::string text, why;
			Schedule s;
			if (!read_file(sched_dir_ + "/" + n, text) || !from_json(text, s, why)) { log("not loaded: " + n + ": " + why); continue; }
			mine_[s.id()] = s;
		}
		std::string text;
		jsonm::Value v;
		if (read_file(sched_dir_ + "/state.json", text) && jsonm::parse(text, v) && v.kind == jsonm::Value::OBJ) {
			on_ = bval(v, "on", false);
			const std::string a = v.str("active");
			if (const jsonm::Value *t = v.get("trust")) if (t->kind == jsonm::Value::ARR) for (const auto &x : t->a) if (x.kind == jsonm::Value::STR) trust_.insert(upper(x.s));
			cur_khz_ = v.num("scheduled_khz", 0);
			if (!a.empty() && mine_.count(a)) {
				const auto f = check(mine_[a], rules_us, params());
				if (has_error(f)) { log("the saved active schedule " + a + " is refused by the rule check: " + findings_text(f, true)); on_ = false; }
				else active_ = a;
			}
		}
		for (const auto &n : list_dir(lqa_dir_, false)) {
			if (!ends_with(n, ".json")) continue;
			std::string t2, why;
			Chart c;
			if (!read_file(lqa_dir_ + "/" + n, t2) || !Chart::from_json(t2, c, why)) continue;
			if (c.station == mycall_) chart_ = c; else { others_[c.station] = c; others_raw_[c.station] = t2; }
		}
		chart_.station = mycall_;
		{ std::string t2, why; Chart c; if (read_file(state_root + "/ale-reported.json", t2) && Chart::from_json(t2, c, why)) rep_ = c; rep_.station = mycall_; }
		if (read_file(state_root + "/positions.json", text)) { std::string why; Stations s; if (Stations::from_file(text, s, why)) st_ = s; }
	}
	void save_state()
	{
		if (!shared_why.empty()) return;   // (the other Signum's state: not ours to write)
		std::string j = "{\"on\":" + std::string(on_ ? "true" : "false") + ",\"active\":" + jsonm::quote(active_) + ",\"scheduled_khz\":" + num_text(cur_khz_) + ",\"trust\":[";
		bool first = true;
		for (const auto &t : trust_) { j += std::string(first ? "" : ",") + jsonm::quote(t); first = false; }
		j += "]}\n";
		const std::string p = sched_dir_ + "/state.json";
		io_.put([p, j]() { write_file(p, j); });
	}
	void save_schedule(const Schedule &s)
	{
		const std::string p = sched_path(s.id()), t = to_json(s);
		io_.put([p, t]() { write_file(p, t); });
	}
	void save_chart(bool now_too)
	{
		if (rep_dirty_) { rep_dirty_ = false; const std::string p = state_root + "/ale-reported.json", t = rep_.json(); io_.put([p, t]() { write_file(p, t); }); }
		if (!chart_dirty_) return;
		chart_dirty_ = false;
		const std::string p = lqa_dir_ + "/" + mycall_ + ".json", t = chart_.json();
		if (now_too && !core_) { write_file(p, t); return; }
		io_.put([p, t]() { write_file(p, t); });
	}
	void save_positions()
	{
		const std::string p = state_root + "/positions.json", t = st_.file_json();
		io_.put([p, t]() { write_file(p, t); });
	}

	// ---- the schedules ----
	std::string put(const std::string &text, std::string &id, bool import = false)
	{
		Schedule s;
		std::string why;
		if (!from_json(text, s, why)) return why;
		s.owner = upper(s.owner);
		id = s.id();
		auto it = mine_.find(id);
		if (it != mine_.end() && !import) s.rev = std::max(s.rev, it->second.rev + 1);
		if (it != mine_.end() && import && s.rev < it->second.rev) return "an older revision (" + std::to_string(s.rev) + ") than the one held (" + std::to_string(it->second.rev) + ")";
		s.updated = now();
		const auto f = check(s, rules_us, params());
		if (id == active_ && has_error(f)) return "refused (it is the active schedule): " + findings_text(f, true);
		mine_[id] = s;
		save_schedule(s);
		log(std::string(import ? "imported " : "saved ") + id + " rev " + std::to_string(s.rev) + (f.empty() ? "" : ": " + findings_text(f, false)));
		return "";
	}
	std::string remove(const std::string &id)
	{
		if (!mine_.count(id)) return "no schedule " + id;
		if (id == active_) { active_.clear(); save_state(); }
		mine_.erase(id);
		const std::string p = sched_path(id);
		io_.put([p]() { ::unlink(p.c_str()); });
		log("deleted " + id);
		return "";
	}
	std::string activate(const std::string &id)
	{
		if (!shared_why.empty()) return "the scheduler is off: " + shared_why;
		if (id.empty() || id == "-") { active_.clear(); pending_.clear(); save_state(); log("no active schedule"); return ""; }
		auto it = mine_.find(id);
		if (it == mine_.end()) return "no schedule " + id;
		const auto f = check(it->second, rules_us, params());
		if (has_error(f)) return "refused: " + findings_text(f, true);
		active_ = id;
		pending_.clear();
		last_t_ = now();
		save_state();
		log("active: " + id + (f.empty() ? "" : " (" + findings_text(f, false) + ")"));
		return "";
	}
	void set_on(bool on)
	{
		if (on && !on_) last_t_ = now();   // from now: nothing due while it was off runs late
		on_ = on;
		if (!on) pending_.clear();
		save_state();
		log(on ? "on" : "off");
		core_->notify("schedule", {"-", on ? "on" : "off", "0", "ok"});
	}
	void present()
	{
		present_until_ = now() + int64_t(presence_min) * 60;
		log("operator presence confirmed until " + fmt_utc(present_until_));
	}
	std::string enable(const std::string &id, const std::string &eid, bool on)
	{
		auto it = mine_.find(id);
		if (it == mine_.end()) return "no schedule " + id;
		Schedule s = it->second;
		bool found = false;
		for (auto &e : s.entries) if (e.id == eid) { e.on = on; found = true; }
		if (!found) return "no entry " + eid;
		s.rev++;
		s.updated = now();
		if (id == active_) { const auto f = check(s, rules_us, params()); if (has_error(f)) return "refused: " + findings_text(f, true); }
		it->second = s;
		save_schedule(s);
		return "";
	}
	std::string run_now(const std::string &eid)
	{
		const Schedule *a = active();
		if (!a) return "no active schedule";
		const Entry *e = a->find(eid);
		if (!e) return "no entry " + eid + " in " + active_;
		if (run_.phase != IDLE) return "busy: " + run_.e.id + " is running";
		Pending p; p.e = *e; p.due = now(); p.by_hand = true;
		pending_.push_front(p);
		return "";
	}
	std::string cancel()
	{
		pending_.clear();
		if (run_.phase == IDLE) return "";
		if (run_.phase == SYNCING) sync_->stop_sync();
		if (run_.phase == PROBING) sync_->cancel_probe();
		finish("cancelled", "by the operator");
		return "";
	}
	std::string export_to(const std::string &id, const std::string &peer_in)
	{
		auto it = mine_.find(id);
		if (it == mine_.end()) return "no schedule " + id;
		const std::string peer = upper(peer_in);
		if (!call_ok(peer)) return "not a call sign: " + peer_in;
		if (sync_->root.empty()) return "no sync folder";
		const std::string p = sync_->root + "/" + peer + "/.signum/schedule/" + id + ".json", t = to_json(it->second);
		io_.put([p, t]() { write_file(p, t); });
		log("exported " + id + " rev " + std::to_string(it->second.rev) + " to " + peer);
		return "";
	}
	std::string adopt(const std::string &peer_in, const std::string &id, bool by_hand)
	{
		const std::string peer = upper(peer_in);
		for (const auto &r : recv_) {
			if (r.peer != peer || r.s.id() != id) continue;
			if (has_error(r.f)) return "refused: " + findings_text(r.f, true);
			auto it = mine_.find(id);
			if (it != mine_.end() && it->second.rev > r.s.rev) return "ours is newer (rev " + std::to_string(it->second.rev) + ")";
			Schedule s = r.s;
			mine_[id] = s;
			save_schedule(s);
			log(std::string(by_hand ? "adopted " : "adopted (trusted) ") + id + " rev " + std::to_string(s.rev) + " from " + peer);
			core_->notify("schedule", {"-", "adopt", "0", id});
			if (by_hand || id == active_) return activate(id);
			return "";
		}
		return "no received schedule " + id + " from " + peer;
	}

	// ---- received schedules and charts (the sync folders) ----
	// the positions in other stations' node records (they come with sync), for the map
	void record_positions()
	{
		std::map<std::string, HeardAt> m;
		for (const auto &n : sync_->node_positions()) {
			HeardAt h;
			h.call = upper(n.call);
			if (!call_ok(h.call) || !pos::valid(n.lat, n.lon)) continue;
			h.at.have = true; h.at.lat = n.lat; h.at.lon = n.lon; h.at.prec = n.prec; h.at.grid = n.grid; h.t = n.t;
			m[h.call] = h;
		}
		auto same = [](const std::map<std::string, HeardAt> &a, const std::map<std::string, HeardAt> &b) {
			if (a.size() != b.size()) return false;
			for (auto i = a.begin(), j = b.begin(); i != a.end(); ++i, ++j)
				if (i->first != j->first || i->second.t != j->second.t || i->second.at.lat != j->second.at.lat || i->second.at.lon != j->second.at.lon) return false;
			return true;
		};
		if (same(m, st_.recorded)) return;
		st_.recorded = std::move(m);
		emit(stations_msg());
	}

	void scan_sync(const std::string &also_peer = "")   // also_peer: a station about to be synced with (its folder made first)
	{
		const std::string root = sync_->root, me = mycall_;
		if (root.empty()) return;
		// what we hand the peers: our chart and the newest of every other we hold
		std::vector<std::pair<std::string, std::string>> charts;
		charts.push_back({mycall_, chart_.json()});
		for (const auto &kv : others_) {
			auto raw = others_raw_.find(kv.first);   // (as it came: a newer station's keys are passed on)
			charts.push_back({kv.first, raw != others_raw_.end() ? raw->second : kv.second.json()});
		}
		IoWorker *io = &io_;
		const std::string kpub = sign_on && !signer_.own.empty() ? signer_.file(now() / tesla::kInterval * tesla::kInterval).json() : std::string();
		auto kf = std::make_shared<std::vector<std::string>>();
		io_.put([this, io, root, me, charts, kpub, kf, also_peer]() {
			struct Found { std::string peer, path, text; };
			if (!also_peer.empty()) mkpath(root + "/" + also_peer);
			auto out = std::make_shared<std::vector<Found>>();
			auto lq = std::make_shared<std::vector<std::string>>();
			for (const auto &peer : list_dir(root, true)) {
				if (!hfsync::is_peer_dir_name(peer)) continue;   // (inbox/, sent/, maps/: not peers, layout.hpp)
				const std::string sd = root + "/" + peer + "/.signum/schedule";
				for (const auto &n : list_dir(sd, false)) {
					if (!ends_with(n, ".json")) continue;
					std::string t;
					if (read_file(sd + "/" + n, t, 256 * 1024)) out->push_back({peer, sd + "/" + n, t});
				}
				const std::string ld = root + "/" + peer + "/.signum/lqa";
				std::set<std::string> canon;
				for (const auto &n : list_dir(ld, false)) {
					if (!ends_with(n, ".json")) continue;
					std::string t;
					if (!read_file(ld + "/" + n, t)) continue;
					lq->push_back(t);
					bool c = false;
					for (const auto &ch : charts) if (n == ch.first + ".json") c = true;
					if (!c && n.find(" (") != std::string::npos) ::unlink((ld + "/" + n).c_str());   // a conflicted copy: its content is kept (newest wins)
				}
				for (const auto &ch : charts) {   // ours and those we hold, where the copy there differs
					std::string have;
					const std::string p = ld + "/" + ch.first + ".json";
					if (read_file(p, have) && have == ch.second) continue;
					Chart in, mine;
					std::string why;
					if (!have.empty() && Chart::from_json(have, in, why) && Chart::from_json(ch.second, mine, why) && in.updated >= mine.updated) continue;
					write_file(p, ch.second);
				}
			}
			if (!kpub.empty()) for (const auto &peer : list_dir(root, true)) {   // our public key file in every peer's folder
				if (!hfsync::is_peer_dir_name(peer)) continue;
				const std::string kd = root + "/" + peer + "/.signum/keys", p = kd + "/" + me + ".json";
				std::string have;
				if (read_file(p, have) && have == kpub) continue;
				mkpath(kd);
				write_file(p, kpub);
			}
			for (const auto &peer : list_dir(root, true)) {   // the stations' key files
				if (!hfsync::is_peer_dir_name(peer)) continue;
				const std::string kd = root + "/" + peer + "/.signum/keys";
				for (const auto &n : list_dir(kd, false)) {
					if (!ends_with(n, ".json") || n == me + ".json") continue;
					std::string t;
					if (read_file(kd + "/" + n, t, 256 * 1024)) kf->push_back(t);
				}
			}
			io->back([this, out, lq, kf]() {
				if (hfsync::signing::built()) keys_feed(*kf);   // (a build without signing checks no sounding)
				recv_.clear();
				for (const auto &f : *out) {
					Received r;
					std::string why;
					r.peer = upper(f.peer); r.path = f.path;
					if (!from_json(f.text, r.s, why)) { log("received " + f.path + ": " + why); continue; }
					if (upper(r.s.owner) == mycall_) continue;   // ours, exported
					r.f = check(r.s, rules_us, params());
					recv_.push_back(r);
				}
				for (const auto &t : *lq) {
					Chart c;
					std::string why;
					if (!Chart::from_json(t, c, why) || c.station == mycall_) continue;
					auto it = others_.find(c.station);
					if (it == others_.end() || newer(c, it->second)) {
						others_[c.station] = c;
						others_raw_[c.station] = t;
						const std::string p = lqa_dir_ + "/" + c.station + ".json";
						io_.put([p, t]() { write_file(p, t); });
					}
				}
				trust_pass();
				emit(list_msg());
			});
		});
	}
	// trusted peers: a newer revision of their own schedule is adopted (after the rule check)
	void trust_pass()
	{
		for (const auto &r : recv_) {
			const std::string base = r.peer.substr(0, r.peer.find('-')), owner = upper(r.s.owner), obase = owner.substr(0, owner.find('-'));
			if (obase != base) continue;   // only the peer's own
			if (!trust_.count(r.peer) && !trust_.count(r.peer + "/" + r.s.name)) continue;
			auto it = mine_.find(r.s.id());
			if (it != mine_.end() && it->second.rev >= r.s.rev) continue;
			if (has_error(r.f)) { log("trusted " + r.s.id() + " rev " + std::to_string(r.s.rev) + " not adopted: " + findings_text(r.f, true)); continue; }
			adopt(r.peer, r.s.id(), false);
		}
	}

	// ---- the chart ----
	void heard_sounding(const std::string &j)
	{
		jsonm::Value v;
		if (!jsonm::parse(j, v) || v.kind != jsonm::Value::OBJ) return;
		const std::string from = upper(v.str("call"));
		if (!call_ok(from)) return;
		const int64_t t = int64_t(v.num("t", double(now())));
		chart_.add(from, radio_khz_, upper(v.str("channel")), t, v.num("snr_db"), v.num("offset_hz"), "sound");
		chart_dirty_ = true;
		if (hfsync::signing::built()) sig_check(v, from, t);   // (a build without signing checks no sounding's tag)
		if (v.str("kind") != "sound" && !v.str("kind").empty()) ale_heard(v, from);   // CALL, PROBE, ACK, REPORT
		const bool had = st_.heard.count(from) != 0;
		const std::string before = had ? Stations::place_json(st_.heard[from].at) : "";
		st_.heard_sounding(v, t);
		if (st_.heard.count(from)) {
			const std::string after = Stations::place_json(st_.heard[from].at);
			if (after != before) { save_positions(); core_->notify("station", {from, num_text(st_.heard[from].at.lat) + "," + num_text(st_.heard[from].at.lon), st_.heard[from].at.prec}); }
		}
		emit("{\"type\":\"sched\",\"event\":\"heard\",\"data\":{\"call\":" + jsonm::quote(from) + ",\"khz\":" + num_text(radio_khz_) + "}}");
		emit(stations_msg());
	}
	void link_sample(int64_t T)
	{
		const Core::LinkState L = core_->link_state();
		if (L.state == Core::LinkState::CONNECTED) {
			if (!L.remote.empty()) link_peer_ = upper(L.remote);
			if (L.snr_valid) { link_sum_ += L.snr_db; link_n_++; }
			return;
		}
		if (L.state == Core::LinkState::STANDBY && link_n_ > 0 && call_ok(link_peer_)) {
			const double m = link_sum_ / link_n_;
			chart_.add(link_peer_, radio_khz_, run_.phase != IDLE ? run_.e.chan : std::string(), T, m, 0, "link");
			chart_dirty_ = true;
			char b[32];
			std::snprintf(b, sizeof b, "%.1f", m);
			log("chart: link with " + link_peer_ + " at " + khz_text(radio_khz_) + " kHz, mean S/N " + b + " dB (" + std::to_string(link_n_) + " samples)");
		}
		if (L.state == Core::LinkState::STANDBY && link_n_ > 0 && ale_hold_until_ > T && link_peer_ == ale_hold_for_) {   // the link we stayed for is over
			log("ALE: the link with " + ale_hold_for_ + " ended: the schedule's frequency changes go on");
			ale_hold_until_ = 0;
		}
		if (L.state == Core::LinkState::STANDBY) { link_sum_ = 0; link_n_ = 0; link_peer_.clear(); }
	}

	// ---- the timetable ----
	void tick(int64_t T)
	{
		if (T < last_t_) last_t_ = T;   // the clock went back
		const Schedule *a = active();
		if (on_ && a && T > last_t_) {
			std::vector<Pending> add;
			for (const auto &e : a->entries) {
				if (!e.on) continue;
				for (int64_t d : e.due(last_t_, T)) { Pending p; p.e = e; p.due = d; add.push_back(p); }
			}
			std::stable_sort(add.begin(), add.end(), [](const Pending &x, const Pending &y) { return x.due < y.due; });
			for (auto &p : add) pending_.push_back(p);
		}
		if (T > last_t_) last_t_ = T;
		if (run_.phase != IDLE) {
			// entries due while one of ours runs: they wait for it (and are skipped after their grace)
			for (auto it = pending_.begin(); it != pending_.end();) {
				if (!it->by_hand && T - it->due > int64_t(it->e.grace_min) * 60) {
					event(it->e, it->e.khz, "skipped", run_.e.id + " ran past the grace (" + std::to_string(it->e.grace_min) + " min)");
					it = pending_.erase(it);
					continue;
				}
				if (!it->waited) { it->waited = true; event(it->e, it->e.khz, "waiting", run_.e.id + " (" + action_name(run_.e.action) + ") is running"); }
				++it;
			}
			advance(T);
			return;
		}
		while (!pending_.empty()) {
			Pending &p = pending_.front();
			const int64_t late = T - p.due;
			if (!p.by_hand && late > int64_t(p.e.grace_min) * 60) {
				event(p.e, p.e.khz, p.waited ? "skipped" : "missed", p.waited ? "the station stayed busy past the grace (" + std::to_string(p.e.grace_min) + " min)" : "due at " + fmt_utc(p.due) + ", " + std::to_string(late) + " s ago (the computer was off or asleep, or the clock moved)");
				pending_.pop_front();
				continue;
			}
			if (!standby_ok()) {
				if (!p.waited) { p.waited = true; event(p.e, p.e.khz, "waiting", "a link, a transmission or a sync is in progress"); }
				return;
			}
			if (user_id_) return;   // the operator's frequency change is under way (a second or two): then this entry

			if (ale_hold_until_ > T && !p.by_hand && p.e.khz > 0) {   // we answered an ALE call here: stay for the link
				if (!p.waited) { p.waited = true; event(p.e, p.e.khz, "waiting", "answered an ALE call from " + ale_hold_for_ + ": staying on " + khz_text(radio_khz_) + " kHz until " + fmt_utc(ale_hold_until_)); }
				return;
			}
			Pending q = p;
			pending_.pop_front();
			begin(q, T);
			return;
		}
	}
	void begin(const Pending &p, int64_t T)
	{
		run_ = Run{};
		run_.e = p.e; run_.by_hand = p.by_hand; run_.due = p.due;
		const Entry &e = run_.e;
		run_.excursion = excursion(e.action) && e.khz > 0;
		run_.return_khz = cur_khz_;
		if (e.ale) { ale_begin(); return; }
		run_.target_khz = e.khz > 0 ? e.khz : (cur_khz_ > 0 ? cur_khz_ : radio_khz_);
		log("running " + e.id + " (" + action_name(e.action) + (e.khz > 0 ? " at " + khz_text(e.khz) + " kHz" : " on the current frequency") + (p.by_hand ? ", by hand" : "") +
		    (p.due < T - 1 ? ", due " + fmt_utc(p.due) : "") + ")");
		pre_check(run_.target_khz);
		if (e.khz > 0) {
			if (!rig_.configured() && e.external()) { after_rig(); return; }   // (an external modem on its own radio: the frequency is declared, not set)
			if (!rig_.configured()) { finish("failed", "no rigctld to change frequency through (--rig-freq, --ptt rig:, --own-rigctld or --sched-rig)"); return; }
			rig_job(e.khz, RIG);
			return;
		}
		after_rig();
	}
	void pre_check(double khz)
	{
		std::string rule;
		const std::string why = check_now(run_.e, khz, rules_us, present_now(), run_.by_hand, params(), rule);
		if (!why.empty() && run_.tx_refused.empty()) { run_.tx_refused = why; run_.rule = rule; }
	}
	void rig_job(double khz, Phase ph)
	{
		SchedRig::Job j;
		j.id = ++rig_id_;
		j.hz = khz * 1000.0;
		const Entry &e = run_.e;
		const bool back = ph == RETURN_RIG;
		const std::string mode = back ? std::string() : e.mode;
		const int power = back ? 0 : e.power;
		if (!core_->rig_hold_override(mode, power)) {   // no --rig-mode/--rig-power hold runs: set them here
			const size_t c = mode.find(':');
			j.mode = mode.substr(0, c);
			j.passband = c == std::string::npos ? 0 : std::atoi(mode.c_str() + c + 1);
			j.power_pct = power;
		}
		run_.rig_job = j.id;
		run_.phase = ph;
		run_.t0 = mono();
		pending_job_ = j;
		if (!rig_.put(j)) run_.rig_job = -1;   // the lock was busy: tried again by advance()
	}
	SchedRig::Job pending_job_;
	long user_id_ = 0;                       // the operator's frequency change under way (user_tune), 0 = none
	SchedRig::Job user_job_;
	bool user_put_ = true;                   // handed to the rig thread (else tried again by pump)
	void rig_result(const SchedRig::Result &r)
	{
		if (r.id == read_only_id_) {
			if (r.ok) radio_khz_ = r.hz / 1000.0;
			return;
		}
		if (user_id_ && r.id == user_id_) {
			user_id_ = 0;
			if (r.ok) radio_khz_ = r.hz / 1000.0;
			log(r.ok ? "the operator's frequency change: on " + khz_text(r.hz / 1000.0) + " kHz" + (r.text.empty() ? "" : " (" + r.text + ")") : "the operator's frequency change failed: " + r.text);
			if (on_user_tune) on_user_tune(r.ok, r.hz / 1000.0, r.text);
			return;
		}
		if (run_.phase == IDLE || r.id != run_.rig_job) return;
		if (!r.ok) {
			const Phase ph = run_.phase;
			if (ph == RETURN_RIG) { log("the return to " + khz_text(run_.return_khz) + " kHz failed: " + r.text); finish(run_.result, run_.text); return; }
			finish("failed", "frequency change: " + r.text);
			return;
		}
		radio_khz_ = r.hz / 1000.0;
		if (!r.text.empty()) log("rigctld: " + r.text);
		const Phase ph = run_.phase;
		if (ph == RETURN_RIG) { finish(run_.result, run_.text); return; }
		if (ph == RIG && !run_.excursion) { cur_khz_ = run_.e.khz; save_state(); }
		pre_check(radio_khz_);   // against the frequency the radio is actually on
		if (ph == RETRY_RIG) { start_sync(); return; }
		after_rig();
	}
	void after_rig()
	{
		const Entry &e = run_.e;
		if (e.tune) {
			if (!run_.tx_refused.empty()) log("tune not sent: " + run_.tx_refused + (run_.rule.empty() ? "" : " [" + run_.rule + "]"));
			else {
				const std::string why = core_->tune_now(0);
				if (why.empty()) { run_.phase = TUNE; run_.t0 = mono(); run_.keyed = false; return; }
				log("tune not started: " + why);
			}
		}
		action();
	}
	void action()
	{
		const Entry &e = run_.e;
		run_.phase = ACTION;
		run_.t0 = mono();
		if (e.action == Action::QSY) { finish("ok", "on " + khz_text(radio_khz_) + " kHz"); return; }
		if (e.action == Action::LISTEN) {
			core_->set_sound_rx(true);
			finish("ok", "on " + khz_text(radio_khz_) + " kHz, decoding soundings (SOUNDRx on)");
			return;
		}
		if (!run_.tx_refused.empty()) { finish("refused", run_.tx_refused + (run_.rule.empty() ? "" : " [" + run_.rule + "]")); return; }
		if (e.external() && (e.action == Action::SOUND || e.action == Action::PROBE)) { probe_begin(); return; }
		if (e.action == Action::SOUND) { try_sound(); return; }
		if (e.ale || e.action == Action::PROBE) { if (e.action == Action::PROBE) { run_.rx_set = !core_->sound_rx(); run_.rx_was = false; core_->set_sound_rx(true); } ale_call(); return; }
		start_sync();
	}
	void try_sound()
	{
		const std::string why = core_->sound_now(run_.e.chan);
		if (why.empty()) { run_.phase = SOUNDING; run_.t0 = mono(); run_.keyed = false; return; }
		if (why.find("busy") != std::string::npos && mono() - run_.t0 < 60) return;   // tried again (advance)
		finish("failed", "sounding: " + why);
	}
	void start_sync()
	{
		run_.phase = SYNCING;
		run_.t0 = mono();
		run_.connected = false;
		sync_ended_ = false;
		sync_error_.clear();
		run_.placed = false;
		scan_sync(run_.e.peer);   // our chart, those we hold, our key file into the peer's folder before the call: the call after it
		IoWorker *io = &io_;
		const std::string eid = run_.e.id;
		io_.put([this, io, eid]() {
			io->back([this, eid]() {
				if (run_.phase != SYNCING || run_.e.id != eid || run_.placed) return;
				run_.placed = true;
				run_.t0 = mono();
				const std::string why = sync_->call(run_.e.peer);
				if (!why.empty()) done_sync(false, "sync: " + why);
			});
		});
	}
	void done_sync(bool ok, const std::string &text)
	{
		if (run_.e.ale) {
			if (!ok && !run_.connected) { run_.ale_tried += " (ACK, but the link did not come up)"; ale_next(); return; }
			ale_rx_restore();
			end_with(ok ? "ok" : "failed", text + "; ALE: " + run_.ale_tried);
			return;
		}
		if (!ok && !run_.connected && run_.e.also_current && run_.excursion && !run_.retried && run_.return_khz > 0) {
			run_.retried = true;
			log(run_.e.id + ": no link at " + khz_text(run_.e.khz) + " kHz; calling again on the current scheduled frequency " + khz_text(run_.return_khz) + " kHz");
			run_.excursion = false;   // already going back
			run_.tx_refused.clear();
			pre_check(run_.return_khz);
			if (!run_.tx_refused.empty()) { finish("refused", run_.tx_refused); return; }
			rig_job(run_.return_khz, RETRY_RIG);
			return;
		}
		end_with(ok ? "ok" : "failed", text);
	}
	// the action's result; back to the current scheduled frequency first after an excursion
	void end_with(const std::string &result, const std::string &text)
	{
		if (run_.excursion && run_.return_khz > 0 && rig_.configured()) {
			run_.result = result; run_.text = text;
			rig_job(run_.return_khz, RETURN_RIG);
			return;
		}
		finish(result, text);
	}
	void advance(int64_t T)
	{
		(void)T;
		const double el = mono() - run_.t0;
		const Core::LinkState L = core_->link_state();
		if (run_.rig_job == -1 && (run_.phase == RIG || run_.phase == RETRY_RIG || run_.phase == RETURN_RIG)) { if (rig_.put(pending_job_)) run_.rig_job = pending_job_.id; return; }
		switch (run_.phase) {
		case RIG: case RETRY_RIG: case RETURN_RIG:
			if (el > 30) { if (run_.phase == RETURN_RIG) finish(run_.result, run_.text + "; no answer from rigctld for the return"); else finish("failed", "no answer from rigctld in 30 s"); }
			return;
		case TUNE:
			if (!core_->quiet()) { run_.keyed = true; if (el > 90) finish("failed", "the tune did not end"); return; }
			if (!run_.keyed && el < 2) return;
			// a tune not followed by a transmission of ours: the CW ID (97.119)
			if (run_.e.action == Action::QSY || run_.e.action == Action::LISTEN || !run_.tx_refused.empty()) {
				const std::string why = core_->cw_id();
				if (!why.empty()) log("CW ID after the tune not sent: " + why);
				else { run_.phase = CWID; run_.t0 = mono(); run_.keyed = false; return; }
			}
			action();
			return;
		case CWID:
			if (!core_->quiet() || L.transmitting) { run_.keyed = true; if (el > 60) action(); return; }
			if (!run_.keyed && el < 2) return;
			action();
			return;
		case ACTION:
			if (run_.e.action == Action::SOUND) try_sound();
			else if (run_.e.ale || run_.e.action == Action::PROBE) ale_call();
			return;
		case ALE_REPORT:
			if (L.transmitting || !core_->quiet()) { run_.keyed = true; if (el > 120) probe_done(); return; }
			if (!run_.keyed && el < 3) return;
			probe_done();
			return;
		case ALE_SLOT:
			if (now() >= run_.ale[run_.ale_i].start + kAleSettleS) ale_go();
			return;
		case ALE_CALL:
			if (L.transmitting || !core_->quiet()) { run_.keyed = true; if (el > 120) { ale_rx_restore(); end_with("failed", "the ALE call did not end"); } return; }
			if (!run_.keyed && el < 3) return;
			run_.phase = ALE_WAIT;
			run_.t0 = mono();
			log(run_.e.id + (run_.e.action == Action::PROBE ? ": PROBE" : ": CALL") + " sent to " + upper(run_.e.peer) + " at " + khz_text(radio_khz_) + " kHz; listening for the ACK (" + std::to_string(kAleWaitS) + " s)");
			return;
		case ALE_WAIT:
			if (run_.ale_acked && run_.e.action == Action::PROBE) {   // tell it how we heard its ACK: both ends then know both ways
				const std::string why = core_->ale_now('R', upper(run_.e.peer), "", int(std::lround(run_.ale_rx_snr)));
				if (!why.empty()) { if (why.find("busy") != std::string::npos && el < kAleWaitS + 60) return; log(run_.e.id + ": the REPORT was not sent: " + why); probe_done(); return; }
				run_.phase = ALE_REPORT; run_.t0 = mono(); run_.keyed = false;
				return;
			}
			if (run_.ale_acked) {
				char b[48]; std::snprintf(b, sizeof b, " (ACK, heard us at %+d dB)", run_.ale_ack_snr);
				run_.ale_tried += b;
				log(run_.e.id + ": " + upper(run_.e.peer) + " answered at " + khz_text(radio_khz_) + " kHz" + b + "; calling it");
				start_sync();
				return;
			}
			if (el > kAleWaitS && run_.e.action == Action::PROBE) { ale_rx_restore(); end_with("no answer", "no ACK from " + upper(run_.e.peer) + " at " + khz_text(radio_khz_) + " kHz in " + std::to_string(kAleWaitS) + " s"); return; }
			if (el > kAleWaitS) { run_.ale_tried += " (no answer)"; log(run_.e.id + ": no ACK from " + upper(run_.e.peer) + " at " + khz_text(radio_khz_) + " kHz"); ale_next(); }
			return;
		case PROBING: probe_step(el); return;
		case SOUNDING:
			if (L.transmitting || !core_->quiet()) { run_.keyed = true; if (el > 120) finish("failed", "the sounding did not end"); return; }
			if (!run_.keyed && el < 3) return;
			end_with("ok", "sounding sent at " + khz_text(radio_khz_) + " kHz" + (run_.e.chan.empty() ? "" : ", channel " + run_.e.chan));
			return;
		case SYNCING:
			if (!run_.placed) { if (el > 30) done_sync(false, "the sync call was not placed (the files did not get ready)"); return; }
			if (L.state == Core::LinkState::CONNECTED) run_.connected = true;
			if (sync_->active() || L.state != Core::LinkState::STANDBY) { if (el > 3 * 3600) { sync_->stop_sync(); done_sync(false, "the sync ran 3 hours: stopped"); } return; }
			if (el < 3) return;
			if (sync_ended_) done_sync(sync_error_.empty(), sync_error_.empty() ? "synced with " + upper(run_.e.peer) : "sync with " + upper(run_.e.peer) + ": " + sync_error_);
			else done_sync(false, run_.connected ? "the link ended before the sync" : "the call to " + upper(run_.e.peer) + " did not connect");
			return;
		default: return;
		}
	}
	// ---- ALE (docs/md/ale.md) ----
	static constexpr int kAleWaitS = 110;   // after our CALL: their decode (up to ~16 s), their ACK (~40 s with the CW ID), ours
	static constexpr int kAleHoldS = 300;   // after our ACK: the schedule's frequency changes wait this long for the link
	static constexpr int kAleSlotWaitS = 1800;
	static constexpr int kAleSettleS = 5;   // after the station's slot starts: its radio moves, its receiver settles
	const Schedule *ale_where(const std::string &peer) const   // the peer's own schedule if held (the newest), else ours
	{
		const Schedule *best = nullptr;
		for (const auto &r : recv_) if (upper(r.s.owner) == peer && (!best || r.s.rev > best->rev)) best = &r.s;
		return best ? best : active();
	}
	std::vector<AleCand> ale_plan_for(const std::string &peer) const
	{
		auto it = others_.find(peer);
		const double cur = cur_khz_ > 0 ? cur_khz_ : radio_khz_;
		// theirs: its chart, and what it told us in ACKs and REPORTs (as cells "from us")
		Chart th;
		if (it != others_.end()) th = it->second;
		bool any = it != others_.end();
		for (const auto &kv : rep_.cells) if (kv.second.from == peer) { Cell c = kv.second; c.from = mycall_; th.cells[Chart::Key{c.from, c.transport, Chart::kkey(c.khz), c.chan + "~", c.hour}] = c; any = true; }
		return ale_plan(ale_where(peer), chart_, any ? &th : nullptr, mycall_, peer, now(), cur, kAleSlotWaitS);
	}
	std::string ale_plan_json(const std::string &peer) const
	{
		const Schedule *w = ale_where(peer);
		std::string j = "{\"peer\":" + jsonm::quote(peer) + ",\"where\":" + jsonm::quote(w ? w->id() : std::string()) + ",\"their_chart\":" + (others_.count(peer) ? "true" : "false") + ",\"channels\":[";
		const auto v = ale_plan_for(peer);
		for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + ale_cand_json(v[i]);
		return j + "]}";
	}
	// an ALE call by hand (the API, SCHED ALE): one-off sync entry, channel chosen by ALE
	std::string ale_start(const std::string &peer_in)
	{
		const std::string peer = upper(peer_in);
		if (!call_ok(peer)) return "not a call sign: " + peer_in;
		if (peer == mycall_) return "that is this station";
		if (run_.phase != IDLE) return "busy: " + run_.e.id + " is running";
		if (!shared_why.empty()) return "the scheduler is off: " + shared_why;
		Pending p;
		p.e.id = "ALE-" + peer.substr(0, 12);
		for (auto &c : p.e.id) if (!(std::isalnum(uint8_t(c)) || c == '-' || c == '_')) c = '_';
		p.e.action = Action::SYNC; p.e.peer = peer; p.e.ale = true; p.e.attended = true;
		p.e.days.mask = 0x7F;
		p.due = now(); p.by_hand = true;
		pending_.push_front(p);
		return "";
	}
	// a probe by hand: CALL-for-an-ACK only, at khz (0: here), back after
	std::string probe_start(const std::string &peer_in, double khz, const std::string &transport = "")
	{
		const std::string peer = upper(peer_in);
		if (!transport.empty() && transport != "signum-hf") {   // the connectivity probe over an external modem or TCP: the station(s), CALL, @LABEL, * or a list
			if (!transport_external(transport)) return "transport " + transport + ": signum-hf (the ALE probe) or vara-fm, vara-hf, ardop, ax25-1200, ax25-9600, robust-packet, kiss, tcp";
			for (const std::string &t : peer_tokens(peer))
				if (!(t == "*" || (t.size() > 1 && t[0] == '@' && name_ok(t.substr(1), 24)) || call_ok(t))) return "not a call sign, @LABEL or *: " + t;
			if (run_.phase != IDLE) return "busy: " + run_.e.id + " is running";
			if (khz < 0 || khz > 10000000) return "khz out of range";
			Pending p;
			p.e.id = "PROBE-" + transport.substr(0, 9);
			for (auto &c : p.e.id) if (!(std::isalnum(uint8_t(c)) || c == '-' || c == '_')) c = '_';
			p.e.action = Action::PROBE; p.e.peer = peer; p.e.khz = khz; p.e.transport = transport; p.e.attended = true;
			p.e.days.mask = 0x7F;
			p.due = now(); p.by_hand = true;
			pending_.push_front(p);
			return "";
		}
		if (!call_ok(peer)) return "not a call sign: " + peer_in;
		if (peer == mycall_) return "that is this station";
		if (run_.phase != IDLE) return "busy: " + run_.e.id + " is running";
		if (!shared_why.empty()) return "the scheduler is off: " + shared_why;
		if (khz < 0 || khz > 10000000) return "khz out of range";
		Pending p;
		p.e.id = "PROBE-" + peer.substr(0, 10);
		for (auto &c : p.e.id) if (!(std::isalnum(uint8_t(c)) || c == '-' || c == '_')) c = '_';
		p.e.action = Action::PROBE; p.e.peer = peer; p.e.khz = khz; p.e.attended = true;
		p.due = now(); p.by_hand = true;
		pending_.push_front(p);
		return "";
	}
	// ---- connectivity probes over external modems and TCP (docs/md/sounding.md "Probes over external modems and IP") ----
	// the stations an entry names: CALL, @LABEL (the label typed on the Soundings map), * or none (every station the transport has a way for)
	std::vector<std::string> probe_targets(const Entry &e) const
	{
		std::vector<std::string> out;
		auto add = [&](const std::string &c) { if (call_ok(c) && c != mycall_ && std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c); };
		std::vector<std::string> tok = peer_tokens(e.peer);
		if (tok.empty()) tok.push_back("*");
		for (const std::string &t : tok) {
			if (t == "*") for (const std::string &c : sync_->probe_peers(e.transport)) add(upper(c));
			else if (t[0] == '@') { for (const auto &kv : st_.manual) if (upper(kv.second.label) == t.substr(1)) add(kv.first); }
			else add(t);
		}
		if (out.size() > size_t(kProbeMaxStations)) out.resize(size_t(kProbeMaxStations));   // (airtime: a run probes at most this many)
		return out;
	}
	static constexpr int kProbeMaxStations = 20;
	static constexpr int kProbeCooldownS = 60;   // the same station over the same transport is not probed again within this (not by hand)
	std::map<std::string, int64_t> probe_last_;
	void probe_begin()
	{
		const Entry &e = run_.e;
		run_.pt = probe_targets(e);
		run_.pi = 0; run_.pok = run_.pn = 0; run_.p_started = false; run_.psum.clear();
		run_.p_khz = e.khz > 0 ? e.khz : sync_->declared_khz(e.transport, now());
		if (run_.pt.empty()) {
			end_with("failed", "no station to probe over " + e.transport + (e.peer.empty() ? ": the address book has no way for any station" : " (" + e.peer + "): none has a way for it"));
			return;
		}
		std::string l;
		for (const auto &c : run_.pt) l += (l.empty() ? "" : ", ") + c;
		log(run_.e.id + ": probing " + l + " over " + e.transport + (run_.p_khz > 0 ? " at " + khz_text(run_.p_khz) + " kHz" : std::string(", frequency not known")));
		run_.phase = PROBING;
		run_.t0 = mono();
	}
	void probe_step(double el)
	{
		if (run_.p_started) {   // the result comes through probe_result(); the backstop is the modem's call timeout plus ours
			if (el > 420) {
				sync_->cancel_probe();   // (its result comes through probe_result and moves on)
				if (run_.p_started && !sync_->probing()) { run_.p_started = false; run_.pi++; run_.t0 = mono(); }
			}
			return;
		}
		if (run_.pi >= run_.pt.size()) { probe_end(); return; }
		const std::string peer = run_.pt[run_.pi];
		const std::string key = peer + "|" + run_.e.transport;
		auto it = probe_last_.find(key);
		if (!run_.by_hand && it != probe_last_.end() && now() - it->second < kProbeCooldownS) {
			run_.psum += (run_.psum.empty() ? "" : "; ") + peer + " skipped (probed " + std::to_string(now() - it->second) + " s ago)";
			run_.pi++;
			return;
		}
		if (sync_->link_busy()) {   // another link on a transport: wait for it, up to two minutes
			if (el > 120) { run_.psum += (run_.psum.empty() ? "" : "; ") + peer + " skipped (a link stayed up)"; run_.pi++; run_.t0 = mono(); }
			return;
		}
		const std::string why = sync_->probe_call(peer, run_.e.transport);
		probe_last_[key] = now();
		if (!why.empty()) {   // nothing was tried (no way to it, a modem not set up): not a measurement, so not in the chart
			run_.pn++;
			run_.psum += (run_.psum.empty() ? "" : "; ") + peer + " not tried: " + why;
			run_.pi++;
			return;
		}
		run_.p_started = true;
		run_.p_peer = peer;
		run_.t0 = mono();
	}
	void probe_end()
	{
		const Entry &e = run_.e;
		char b[96];
		std::snprintf(b, sizeof b, "%d of %d answered over %s", run_.pok, run_.pn, e.transport.c_str());
		const std::string text = std::string(b) + (run_.p_khz > 0 ? " at " + khz_text(run_.p_khz) + " kHz" : "") + ": " + run_.psum;
		end_with(run_.pok > 0 ? "ok" : "failed", text);
	}
	// one probe's outcome, either end (SyncIface::on_probe): into the chart, the stations' status, the event stream
	void probe_result(const transport::probe::Result &r)
	{
		if (!core_ || !call_ok(r.peer)) return;
		const bool mine = run_.phase == PROBING && run_.p_started && !r.inbound && r.peer == run_.p_peer;
		const double khz = mine ? run_.p_khz : (r.inbound ? sync_->declared_khz(r.kind, r.t) : 0.0);
		ProbeSample ps;
		ps.ok = r.ok;
		ps.why = r.reason;
		ps.connect_s = r.connect_s;
		ps.rtt_s = r.rtt_s;
		ps.snr_ok = r.ex.snr_ok; ps.snr = r.ex.snr;
		ps.bps = r.ex.bps; ps.level = r.ex.level;
		ps.retries_ok = r.ex.retries_ok; ps.retries = r.ex.retries;
		const std::string chan = mine ? upper(run_.e.chan) : std::string();
		chart_.add_probe(upper(r.peer), khz, chan, r.t, r.kind, ps);
		if (r.ok && r.peer_snr_ok) {   // how it hears us: what ALE keeps as "reported"
			rep_.station = mycall_;
			rep_.add(upper(r.peer), khz, chan, r.t, double(r.peer_snr), 0, "probe", r.kind);
			rep_dirty_ = true;
		}
		chart_dirty_ = true;
		log(std::string("probe ") + (r.inbound ? "from " : "of ") + r.text() + (khz > 0 ? " (" + khz_text(khz) + " kHz)" : ""));
		emit("{\"type\":\"sched\",\"event\":\"probe\",\"data\":" + r.json() + "}");
		emit(stations_msg());
		if (mine) {
			run_.pn++;
			if (r.ok) run_.pok++;
			run_.psum += (run_.psum.empty() ? "" : "; ") + r.text();
			run_.p_started = false;
			run_.pi++;
			run_.t0 = mono();
		}
	}
	void ale_begin()
	{
		run_.ale = ale_plan_for(upper(run_.e.peer));
		run_.ale_i = 0;
		run_.excursion = true;   // back to the current scheduled frequency after
		if (run_.ale.empty()) { finish("failed", "ALE: no channel to call " + upper(run_.e.peer) + " on (no schedule says where it listens, and the radio's frequency is not known)"); return; }
		std::string s;
		for (const auto &c : run_.ale) { char b[64]; std::snprintf(b, sizeof b, "%s%s kHz (%.0f dB)", s.empty() ? "" : ", ", khz_text(c.khz).c_str(), c.score); s += b; }
		log(run_.e.id + ": ALE call to " + upper(run_.e.peer) + ", channels " + s);
		if (!core_->sound_rx()) { run_.rx_was = false; run_.rx_set = true; core_->set_sound_rx(true); }   // to hear the ACK
		ale_try();
	}
	void ale_try()
	{
		if (run_.ale_i >= run_.ale.size()) { ale_rx_restore(); end_with("failed", "ALE: no answer from " + upper(run_.e.peer) + ": " + run_.ale_tried); return; }
		const AleCand &c = run_.ale[run_.ale_i];
		run_.ale_tried += std::string(run_.ale_tried.empty() ? "" : ", ") + khz_text(c.khz);
		if (c.start + kAleSettleS > now()) {
			if (c.start - now() > kAleSlotWaitS) { run_.ale_tried += " (too far ahead)"; ale_next(); return; }
			log(run_.e.id + ": " + upper(run_.e.peer) + " is on " + khz_text(c.khz) + " kHz from " + fmt_utc(c.start) + ": waiting");
			run_.phase = ALE_SLOT; run_.t0 = mono();
			return;
		}
		ale_go();
	}
	void ale_go()
	{
		const AleCand &c = run_.ale[run_.ale_i];
		run_.ale_acked = false;
		run_.e.chan = c.chan;
		run_.tx_refused.clear(); run_.rule.clear();
		pre_check(c.khz);
		if (!run_.tx_refused.empty()) { run_.ale_tried += " (refused: " + run_.tx_refused + ")"; ale_next(); return; }
		if (rig_.configured() && std::fabs(c.khz - radio_khz_) > 0.0005) { rig_job(c.khz, RIG); return; }
		after_rig();
	}
	void ale_next() { run_.ale_i++; ale_try(); }
	void probe_done()
	{
		char b[200];
		std::snprintf(b, sizeof b, "%s heard us at %+d dB; we heard it at %+.0f dB (%s kHz)", upper(run_.e.peer).c_str(), run_.ale_ack_snr, run_.ale_rx_snr, khz_text(radio_khz_).c_str());
		log(run_.e.id + ": probe: " + b);
		emit_ale("probe", upper(run_.e.peer), b);
		ale_rx_restore();
		end_with("ok", b);
	}
	// what another station told us of how it hears us (an ACK's or a REPORT's S/N): kept as a chart of ours, keyed by
	// that station, and used for "theirs" where its own chart has nothing yet (docs/md/ale.md)
	void reported(const std::string &by, int snr, const std::string &chan)
	{
		rep_.station = mycall_;
		rep_.add(by, radio_khz_, chan, now(), double(snr), 0, "ale");
		rep_dirty_ = true;
	}
	void ale_call()
	{
		const std::string why = core_->ale_now(run_.e.action == Action::PROBE ? 'P' : 'C', upper(run_.e.peer), run_.e.chan, 0);
		if (why.empty()) { run_.phase = ALE_CALL; run_.t0 = mono(); run_.keyed = false; return; }
		if (why.find("busy") != std::string::npos && mono() - run_.t0 < 60) { run_.phase = ACTION; return; }   // tried again (advance)
		run_.ale_tried += " (not sent: " + why + ")";
		ale_next();
	}
	void ale_rx_restore() { if (run_.rx_set) { core_->set_sound_rx(run_.rx_was); run_.rx_set = false; } }
	// a CALL or an ACK heard (heard_sounding)
	void ale_heard(const jsonm::Value &v, const std::string &from)
	{
		const std::string kind = v.str("kind"), to = upper(v.str("to"));
		if (to != mycall_) { log("heard an ALE " + kind + " from " + from + " to " + to); return; }
		if (kind == "ack") {
			if (run_.phase == ALE_WAIT && from == upper(run_.e.peer)) { run_.ale_acked = true; run_.ale_ack_snr = int(v.num("ack_snr", 0)); run_.ale_rx_snr = v.num("snr_db", 0); reported(from, run_.ale_ack_snr, run_.e.chan); }
			else log("an ALE ACK from " + from + " that no call of ours is waiting for");
			return;
		}
		if (kind == "report") {   // the end of a probe we answered: how it heard our ACK
			const int theirs = int(v.num("ack_snr", 0));
			double ours = 0;
			for (const auto &a : ale_answered_) if (a.first == from) ours = a.snr;
			reported(from, theirs, "");
			char b[200];
			std::snprintf(b, sizeof b, "%s heard us at %+d dB; we heard it at %+.0f dB (%s kHz)", from.c_str(), theirs, ours, khz_text(radio_khz_).c_str());
			log("ALE probe from " + from + ": " + b);
			emit_ale("report", from, b);
			return;
		}
		if (kind != "call" && kind != "probe") return;
		const bool probe = kind == "probe";
		const int64_t T = now();
		while (!ale_answered_.empty() && T - ale_answered_.front().second > 120) ale_answered_.pop_front();
		for (const auto &a : ale_answered_) if (a.first == from) return;   // answered already
		const int snr = int(std::lround(v.num("snr_db", 0)));
		std::string why;
		if (run_.phase != IDLE) why = run_.e.id + " is running";
		else if (!probe && !core_->answering()) why = "this station does not answer calls";
		else if (rules_us && probe) {   // only the narrow ACK goes out: unattended, inside the 97.221(b) segments
			std::string rule, text;
			if (radio_khz_ <= 0) why = "the radio's frequency is not known [97.305(c)]";
			else if (!check_emission(radio_khz_, false, !present_now(), emission_probe(params()), false, false, rule, text)) why = text + " [" + rule + "]";
		} else if (rules_us) {
			// the ACK is narrow (97.221(c) allows an automatic station to answer at 500 Hz or less), but the link after
			// it is not: unattended, it must be inside the 97.221(b) segments
			std::string rule, text;
			if (radio_khz_ <= 0) why = "the radio's frequency is not known [97.305(c)]";
			else if (!check_emission(radio_khz_, false, !present_now(), emission_link(), false, false, rule, text)) why = text + " [" + rule + "]";
		}
		const std::string K = probe ? "PROBE" : "CALL";
		if (!why.empty()) { log("ALE " + K + " from " + from + " not answered: " + why); emit_ale(kind, from, "not answered: " + why); return; }
		const std::string r = core_->ale_now('A', from, "", snr);
		if (!r.empty()) { log("ALE " + K + " from " + from + ": the ACK was not sent: " + r); emit_ale(kind, from, "ACK not sent: " + r); return; }
		ale_answered_.push_back({from, T, v.num("snr_db", 0)});
		if (probe) { log("ALE PROBE from " + from + " at " + khz_text(radio_khz_) + " kHz (S/N " + std::to_string(snr) + " dB): ACK sent"); emit_ale(kind, from, "answered"); return; }
		ale_hold_until_ = T + kAleHoldS;
		ale_hold_for_ = from;
		log("ALE CALL from " + from + " at " + khz_text(radio_khz_) + " kHz (S/N " + std::to_string(snr) + " dB): ACK sent; staying here " + std::to_string(kAleHoldS / 60) + " min for the link");
		emit_ale("call", from, "answered");
	}
	void emit_ale(const std::string &what, const std::string &from, const std::string &text)
	{
		core_->notify("ale", {what, from, khz_text(radio_khz_), text});
		emit("{\"type\":\"sched\",\"event\":\"ale\",\"data\":{\"what\":" + jsonm::quote(what) + ",\"from\":" + jsonm::quote(from) + ",\"khz\":" + num_text(radio_khz_) + ",\"text\":" + jsonm::quote(text) + "}}");
	}
	void finish(const std::string &result, const std::string &text)
	{
		ale_rx_restore();
		event(run_.e, run_.e.khz > 0 ? run_.e.khz : radio_khz_, result, text);
		run_ = Run{};
	}
	void event(const Entry &e, double khz, const std::string &result, const std::string &text)
	{
		const int64_t T = now();
		log(e.id + " " + action_name(e.action) + " " + khz_text(khz) + " kHz: " + result + (text.empty() ? "" : " (" + text + ")"));
		core_->notify("schedule", {e.id, action_name(e.action), khz_text(khz), result});
		const std::string j = "{\"t\":" + std::to_string((long long)T) + ",\"entry\":" + jsonm::quote(e.id) + ",\"action\":\"" + action_name(e.action) + "\",\"khz\":" + num_text(khz) +
		                      ",\"result\":" + jsonm::quote(result) + ",\"text\":" + jsonm::quote(text) + "}";
		hist_.push_back(j);
		while (hist_.size() > 200) hist_.pop_front();
		emit("{\"type\":\"sched\",\"event\":\"run\",\"data\":" + j + "}");
	}
	std::string history_json() const
	{
		std::string j = "[";
		for (size_t i = 0; i < hist_.size(); i++) j += (i ? "," : "") + hist_[i];
		return j + "]";
	}

	// ---- messages ----
	std::string list_msg() const
	{
		const StationParams p = params();
		std::string j = "{\"type\":\"sched\",\"event\":\"list\",\"data\":{\"mine\":[";
		bool first = true;
		for (const auto &kv : mine_) {
			const auto f = check(kv.second, rules_us, p);
			j += std::string(first ? "" : ",") + "{\"id\":" + jsonm::quote(kv.first) + ",\"name\":" + jsonm::quote(kv.second.name) + ",\"owner\":" + jsonm::quote(kv.second.owner) +
			     ",\"rev\":" + std::to_string(kv.second.rev) + ",\"active\":" + (kv.first == active_ ? "true" : "false") + ",\"findings\":" + findings_json(f) +
			     ",\"schedule\":" + to_json(kv.second) + "}";
			first = false;
		}
		j += "],\"received\":[";
		first = true;
		for (const auto &r : recv_) {
			auto it = mine_.find(r.s.id());
			j += std::string(first ? "" : ",") + "{\"peer\":" + jsonm::quote(r.peer) + ",\"id\":" + jsonm::quote(r.s.id()) + ",\"rev\":" + std::to_string(r.s.rev) +
			     ",\"have_rev\":" + std::to_string(it == mine_.end() ? 0L : it->second.rev) + ",\"entries\":" + std::to_string(r.s.entries.size()) +
			     ",\"trusted\":" + (trust_.count(r.peer) || trust_.count(r.peer + "/" + r.s.name) ? "true" : "false") + ",\"findings\":" + findings_json(r.f) + ",\"schedule\":" + to_json(r.s) + "}";
			first = false;
		}
		j += "],\"trust\":[";
		first = true;
		for (const auto &t : trust_) { j += std::string(first ? "" : ",") + jsonm::quote(t); first = false; }
		return j + "]}}";
	}
	std::string chart_list() const
	{
		std::string j = "[" + jsonm::quote(mycall_);
		for (const auto &kv : others_) j += "," + jsonm::quote(kv.first);
		return j + "]";
	}
	// ---- signed soundings (docs/md/sounding.md "Signed soundings"; src/sched/tesla.hpp) ----
	tesla::Signer signer_;
	tesla::Store kstore_;
	std::string keys_dir_;
	std::set<std::string> kseen_;                                   // key file texts already fed (by hash)
	std::map<std::string, std::pair<std::string, int64_t>> verdict_;   // station -> (verdict, when heard)
	struct PendingSig { std::string call; int id = 0; int64_t ts = 0, rx = 0; std::string cov, tag; };
	std::vector<PendingSig> psig_;
	int64_t krot_t_ = 0;

	static tesla::Key random_key()
	{
		tesla::Key k{};
		if (!os::random_bytes(k.data(), k.size())) throw std::runtime_error("no system random numbers (/dev/urandom)");
		return k;
	}
	std::function<std::string(const std::string &, int64_t)> signer_fn()
	{
		return [this](const std::string &base, int64_t t) -> std::string {
			if (!sign_on) return "";
			const tesla::OwnChain *c = signer_.at(t);
			if (!c) return "";
			const int i = c->pub.index(t);
			return std::string(1, char(uint8_t(c->pub.id))) + tesla::tag(c->key(i), tesla::sig_covered(base, uint8_t(c->pub.id)));
		};
	}
	void keys_start()
	{
		if (!hfsync::signing::built()) {   // (no signed soundings in a build without signing: none sent, none checked)
			keys_dir_ = state_root + "/keys";
			if (sign_on) log("signed soundings: " + hfsync::signing::needs_signing("signing soundings") + "; soundings go out unsigned");
			sign_on = false;
			core_->set_sound_signer(nullptr);
			core_->set_sound_rx_signed(false);
			return;
		}
		keys_dir_ = state_root + "/keys";
		mkpath(keys_dir_ + "/peers");
		std::string t;
		if (read_file(keys_dir_ + "/secret.json", t) && !tesla::Signer::from_secret(t, signer_)) log("keys/secret.json: not readable; a new chain is made");
		signer_.call = mycall_;
		keys_rotate(false);
		// the stations' key files, in the order they came (name CALL@RX.json)
		std::vector<std::pair<int64_t, std::string>> fs;
		for (const auto &n : list_dir(keys_dir_ + "/peers", false)) {
			const size_t at = n.find('@');
			std::string x;
			if (at != std::string::npos && ends_with(n, ".json") && read_file(keys_dir_ + "/peers/" + n, x)) fs.push_back({std::atoll(n.c_str() + at + 1), x});
		}
		std::sort(fs.begin(), fs.end());
		for (const auto &f : fs) {
			tesla::KeyFile k;
			std::string why;
			if (tesla::KeyFile::parse(f.second, k, why)) { kstore_.feed(k, f.first); kseen_.insert(hfsync::data_hash(f.second)); }
		}
		core_->set_sound_signer(sign_on ? signer_fn() : nullptr);
		core_->set_sound_rx_signed(!kstore_.peers.empty());
		if (sign_on && !signer_.own.empty()) log("signed soundings on: chain " + std::to_string(signer_.own.back().pub.id) + ", fingerprint " + tesla::fingerprint(signer_.own.front().pub));
		if (!kstore_.peers.empty()) log("keys held for " + std::to_string(kstore_.peers.size()) + " station(s): looking for signed soundings too");
	}
	// make the next chain when it is due (only while signing); the secret file is 0600
	void keys_rotate(bool force_save)
	{
		krot_t_ = now();
		if (!sign_on) return;
		const bool changed = signer_.rotate(krot_t_, random_key);
		if (!changed && !force_save) return;
		const std::string p = keys_dir_ + "/secret.json", text = signer_.secret_json();
		io_.put([p, text]() { write_file(p, text); ::chmod(p.c_str(), 0600); });
		if (changed) log("signing chain " + std::to_string(signer_.own.back().pub.id) + " made (starts " + fmt_utc(signer_.own.back().pub.start) + ")");
	}
	void keys_feed(const std::vector<std::string> &texts)
	{
		const int64_t T = now();
		bool any = false;
		for (const auto &t : texts) {
			const std::string h = hfsync::data_hash(t);
			if (kseen_.count(h)) continue;
			kseen_.insert(h);
			tesla::KeyFile f;
			std::string why;
			if (!tesla::KeyFile::parse(t, f, why)) { log("a key file: " + why); continue; }
			if (f.call == mycall_) continue;
			for (const auto &l : kstore_.feed(f, T)) log("keys: " + l);
			io_.put([d = keys_dir_ + "/peers", c = f.call, T, t]() {
				write_file(d + "/" + c + "@" + std::to_string((long long)T) + ".json", t);
				std::vector<std::string> mine;   // keep the newest 8 of a station's files
				for (const auto &n : list_dir(d, false)) if (n.rfind(c + "@", 0) == 0) mine.push_back(n);
				std::sort(mine.begin(), mine.end(), [](const std::string &a, const std::string &b) { return std::atoll(a.c_str() + a.find('@') + 1) < std::atoll(b.c_str() + b.find('@') + 1); });
				for (size_t i = 0; i + 8 < mine.size(); i++) ::unlink((d + "/" + mine[i]).c_str());
			});
			any = true;
		}
		if (!any) return;
		core_->set_sound_rx_signed(!kstore_.peers.empty());
		// soundings waiting for a key
		for (auto it = psig_.begin(); it != psig_.end();) {
			const tesla::Verdict r = tesla::verify(kstore_.peer(it->call), it->id, it->ts, it->rx, it->cov, it->tag);
			if (r == tesla::Verdict::PENDING && T - it->rx < 3 * 3600) { ++it; continue; }
			sig_result(it->call, it->rx, r);
			it = psig_.erase(it);
		}
		emit(keys_msg());
	}
	void sig_result(const std::string &call, int64_t rx, tesla::Verdict r)
	{
		auto &v = verdict_[call];
		if (v.second > rx) return;   // a newer sounding of that station already judged
		v = {tesla::verdict_name(r), rx};
		log("sounding from " + call + " at " + fmt_utc(rx) + ": " + tesla::verdict_name(r));
		core_->notify("signed", {call, tesla::verdict_name(r)});
		emit(stations_msg());
	}
	void sig_check(const jsonm::Value &v, const std::string &from, int64_t t)
	{
		const std::string th = v.str("tag");
		if (th.size() != 16) {   // unsigned: worth saying only for a station that has keys
			verdict_[from] = {kstore_.peer(from) ? "unsigned" : "", t};
			return;
		}
		std::string tg;
		for (size_t i = 0; i < 16; i += 2) tg += char(std::strtol(th.substr(i, 2).c_str(), nullptr, 16));
		const int id = int(v.num("key_id"));
		const std::string utc = v.str("utc");
		const int64_t ts = utc.size() == 4 ? tesla::sounding_time(std::atoi(utc.substr(0, 2).c_str()), std::atoi(utc.substr(2, 2).c_str()), t) : t;
		const std::string cov = tesla::sig_covered(v.str("frame"), uint8_t(id));
		const tesla::Verdict r = tesla::verify(kstore_.peer(from), id, ts, t, cov, tg);
		if (r == tesla::Verdict::PENDING) { psig_.push_back({from, id, ts, t, cov, tg}); verdict_[from] = {"pending", t}; if (psig_.size() > 200) psig_.erase(psig_.begin()); return; }
		sig_result(from, t, r);
	}
	std::string sig_json() const
	{
		std::string j = "{";
		bool first = true;
		for (const auto &kv : verdict_) {
			if (kv.second.first.empty()) continue;
			j += std::string(first ? "" : ",") + jsonm::quote(kv.first) + ":{\"v\":\"" + kv.second.first + "\",\"t\":" + std::to_string((long long)kv.second.second) + "}";
			first = false;
		}
		return j + "}";
	}
	std::string keys_msg() const
	{
		std::string j = "{\"type\":\"sched\",\"event\":\"keys\",\"data\":{\"sign\":" + std::string(sign_on ? "true" : "false") +
		                ",\"signing_built\":" + (hfsync::signing::built() ? "true" : "false") + ",\"own\":[";
		for (size_t n = 0; n < signer_.own.size(); n++) {
			const auto &c = signer_.own[n].pub;
			j += std::string(n ? "," : "") + "{\"id\":" + std::to_string(c.id) + ",\"start\":" + std::to_string((long long)c.start) + ",\"end\":" +
			     std::to_string((long long)(c.start + int64_t(tesla::kChainLen) * tesla::kInterval)) + ",\"fingerprint\":\"" + tesla::fingerprint(c) + "\"}";
		}
		j += "],\"peers\":[";
		bool first = true;
		for (const auto &kv : kstore_.peers) {
			j += std::string(first ? "" : ",") + "{\"call\":" + jsonm::quote(kv.first) + ",\"first_on_trust\":" + (kv.second.trusted_first ? "true" : "false") + ",\"chains\":[";
			first = false;
			bool f2 = true;
			for (const auto &c : kv.second.chains) {
				auto d = kv.second.disclosed.find(c.first);
				j += std::string(f2 ? "" : ",") + "{\"id\":" + std::to_string(c.first) + ",\"start\":" + std::to_string((long long)c.second.start) + ",\"fingerprint\":\"" +
				     tesla::fingerprint(c.second) + "\",\"disclosed_to\":" + (d == kv.second.disclosed.end() ? std::string("null") : std::to_string((long long)(c.second.start + int64_t(d->second.first + 1) * tesla::kInterval))) + "}";
				f2 = false;
			}
			j += "]}";
		}
		return j + "],\"pending\":" + std::to_string(psig_.size()) + "}}";
	}

	std::string stations_msg() const
	{
		return "{\"type\":\"sched\",\"event\":\"stations\",\"data\":{\"mycall\":" + jsonm::quote(mycall_) + ",\"own\":" + core_->position_json() +
		       ",\"prefer_sent\":" + (st_.prefer_sent ? "true" : "false") + ",\"stations\":" + st_.map_json(chart_, now()) + ",\"sig\":" + sig_json() + "}}";
	}
};

}  // namespace sched
}  // namespace signum
