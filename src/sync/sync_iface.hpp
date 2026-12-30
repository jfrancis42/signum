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

#include "bundle.hpp"
#include "forms.hpp"
#include "gateway.hpp"
#include "updates.hpp"
#include "msgbox.hpp"
#include "prune.hpp"
#include "route.hpp"
#include "session.hpp"
#include "../knobs.hpp"
#include "../tnc_core.hpp"
#include "../transport/probe.hpp"
#include "../transport/sim.hpp"
#include "../transport/transport.hpp"
#include "../util/json_mini.hpp"

#include <pthread.h>
#include <sched.h>

#include <condition_variable>
#include <ctime>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <fstream>
#include <iterator>

namespace signum {

// The sync's worker thread: owns the session and does all of its file work. Commands in, results out, each
// through a short-held queue; the audio loop's side (SyncIface) never waits on it.
class SyncWorker {
public:
	std::vector<hfsync::NodePos> positions() { std::lock_guard<std::mutex> g(pos_m_); return pos_; }
	// this station's post offices (postoffice.md), as of the last pass: po_collect calls the first it can
	std::vector<std::string> post_offices() { std::lock_guard<std::mutex> g(pos_m_); return po_offices_; }
	// this station's map-entry letters (f p m, e: nodes.md), as of the last pass: the beacon's fl field (beacon.hpp)
	std::string kd() { std::lock_guard<std::mutex> g(pos_m_); return kd_; }
	// the watch plan of a station's valid record, as of the last pass (SyncIface::watch_of)
	std::vector<hfsync::NodeWatch> watch_of(const std::string &call, std::string &node)
	{
		std::string c = call;
		for (char &x : c) x = char(std::toupper((unsigned char)x));
		std::lock_guard<std::mutex> g(pos_m_);
		node.clear();
		auto it = watch_.find(c);
		if (it == watch_.end() && c.find('-') == std::string::npos)   // a bare call: the first of its nodes
			for (auto i = watch_.begin(); i != watch_.end(); ++i) if (i->first.substr(0, i->first.find('-')) == c) { it = i; break; }
		if (it == watch_.end()) return {};
		node = it->first;
		return it->second;
	}
	enum Kind { START, FEED, TXP, LINK_DOWN, END, MKDIR, FOLDERS, CHECKS, ACTION, LIMITS, RATE, BUNDLE, NODE, FORM, CONTACT, ROUTE, GW, UPD };
	struct Cmd {
		explicit Cmd(Kind k) : kind(k) {}
		Kind kind;
		unsigned gen = 0;                // the session it is for (START, FEED, TXP, LINK_DOWN)
		std::string a, b, c;             // START: role, mycall, peer; FEED: bytes; MKDIR: path
		size_t pending = 0;              // TXP: the link's unacknowledged bytes
		double rate = 0;                 // START: this link's measured bytes/s (0: none yet); RATE: a link's, for peer a
		// CHECKS: a = peer ("" = every folder); ACTION: a = peer, b = the action's JSON; LIMITS: b = JSON ("" = read)
		// BUNDLE: b = the request's JSON (bundle layer: list, send, route, labels, process)
		// NODE: b = the request's JSON (node records: list, labels, trust, grant, grant_add, services, controlled, key, pos)
		// FORM: b = the request's JSON (forms: list, get, save, delete, send, fill, results, csv)
		// CONTACT: a sync ended: a = peer, b = transport, c = "rf" or "", handed = bytes, rate = seconds, pending = lost (route.hpp)
		// ROUTE: b = the request's JSON (routing: table, partitions, explain, schedule)
		// GW: b = the request's JSON (gateways, gateway.hpp: spacewx, subscribe, mail_send, status)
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
	std::string mycall;                  // this station (the bundle layer's own call; updated at each sync's start)
	std::string node_key;                // the node key's file (nodes.hpp; "": ROOT/.hf-sync/nodes/node.key)
	hfsync::LinkSources links;           // the transports' measurements and address book (route.hpp; set before start)
	transport::Reach *reach = nullptr;   // the internet reach our record says, and everyone else's (transport/reach.hpp)
	hfsync::SyncOptions opts;
	hfsync::GatewayOpts gw_opts;         // the gateway services this station offers (gateway.hpp; set before start)
	hfsync::UpdatesOpts upd_opts;        // software updates (updates.hpp, --updates; set before start)
	std::string upd_test_root;           // a TEST build's --updates-pubkey (64 hex); ignored by any other build
	std::vector<hfsync::NodeWatch> watch_fixed;   // --watch: the declared watch plan, for our node record (nodes.hpp)
	std::string area_fixed;              // --area: this station's area for the run ("" = the saved one, "-" = none)
	int backbone_fixed = -1;             // --backbone on|off (-1: the saved setting)
	int power_fixed = -1;                // --emergency-power yes|no (-1: the saved setting; nodes.md "Emergency power")
	std::string kind_fixed;              // --station-kind: how this station is operated, for the run ("" = the saved one, "-" = none)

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
				if (!hfsync::is_peer_dir_name(e->d_name)) continue;   // (not the bundle inbox)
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
	std::mutex pos_m_;
	std::string kd_;   // (pos_m_)
	std::vector<hfsync::NodePos> pos_;          // the records' positions (on_positions), read by the audio loop
	std::vector<std::string> po_offices_;       // (under pos_m_) this station's post offices: the valid ones, else the named
	std::map<std::string, std::vector<hfsync::NodeWatch>> watch_;   // (under pos_m_) every other valid record's watch plan
	std::condition_variable cv_;
	bool run_ = false;                   // (under in_m_)
	std::deque<Cmd> in_;
	std::deque<Out> out_;

	// the worker's own: the session and its files
	std::unique_ptr<hfsync::Folder> folder_;
	std::unique_ptr<hfsync::State> fstate_;
	std::unique_ptr<hfsync::Cache> cache_;
	std::unique_ptr<hfsync::SyncSession> sess_;
	std::unique_ptr<hfsync::Checks> checks_;          // the session's folder checks (checks.hpp)
	std::string sess_peer_;
	unsigned gen_ = 0;
	bool done_sent_ = false;
	std::deque<Out> pend_;               // results not yet in out_ (its lock is taken once a round)
	double next_check_ = 0;              // the next look at every folder while no session runs
	std::unique_ptr<hfsync::MsgBox> box_;        // the Messages tab's inbox and sent list (msgbox.hpp; first: destroyed last)
	std::unique_ptr<hfsync::Bundles> bundles_;   // store-and-forward over the folders (bundle.hpp)
	std::unique_ptr<hfsync::Nodes> nodes_;       // node records and labels, flooded over the folders (nodes.hpp)
	std::unique_ptr<hfsync::Forms> forms_;       // forms and their fill-ins, carried as bundles (forms.hpp)
	std::unique_ptr<hfsync::Routing> routing_;   // the next hop for each bundle, over the network map (route.hpp)
	std::string sched_json_;                     // the active schedule's sync entries, as the front end last sent them
	hfsync::Nodes::Pos node_pos_;                // our position as sent (the front end's), for our record
	std::string watch_auto_;                     // the schedule's and the modems' watch plan (the front end's), for our record
	double next_bundles_ = 0;            // the next bundle pass while no session runs
	std::unique_ptr<hfsync::Gateway> gw_;        // space weather and mail: every station's handlers, a gateway's services
	std::unique_ptr<hfsync::Updates> upd_;       // signed software updates (updates.hpp): every station checks what it passes on

	// The bundle layer: made for this station's call (again if the call changes). Its events go out as sync events.
	hfsync::Bundles *bundles(const std::string &call)
	{
		std::string c = call;
		for (char &x : c) x = char(std::toupper((unsigned char)x));
		if (c.empty()) return bundles_.get();
		if (!bundles_ || bundles_->me != c) {
			upd_.reset();  // (it holds the old bundle layer)
			gw_.reset();   // (it holds the old bundle layer)
			bundles_.reset(new hfsync::Bundles(root, c));
			bundles_->net = training::net();   // (training: every bundle and record carries the network: training.md)
			box_.reset(new hfsync::MsgBox(root));
			box_->net = training::net();
			bundles_->emit = [this](const std::string &kind, const std::string &json) {
				event(kind == "message" ? "bundle_message" : kind, json);
				// the Messages tab's inbox (msgbox.hpp): a message, or a file, delivered here
				const std::string n = !box_ ? std::string() : kind == "message" ? box_->on_message(json) : kind == "bundle" ? box_->on_bundle(json) : std::string();
				if (!n.empty()) event("msg_in", n);
			};
			nodes_.reset(new hfsync::Nodes(root, c, node_key));
			nodes_->net = training::net();
			if (training::on()) {   // the network's clocks at the speed dial too: a new record (a new link) at most every 30 s at fast
				const double k = training::mode().factor > 0 ? training::mode().factor : 120;
				nodes_->min_interval_s = std::min(nodes_->min_interval_s, 600 / k);
				bundles_->resend_min_s = std::min(bundles_->resend_min_s, 600 / k);
			}
			nodes_->emit = [this](const std::string &kind, const std::string &json) { event(kind, json); };
			nodes_->pos = node_pos_;
			nodes_->fixed_watch = watch_fixed;
			nodes_->fixed_area = area_fixed;   // (areas: routing.md "Areas and the backbone")
			nodes_->fixed_backbone = backbone_fixed;
			nodes_->fixed_kind = kind_fixed;   // (fixed / portable / mobile: nodes.md)
			nodes_->fixed_power = power_fixed;   // (emergency power: nodes.md)
			{ const std::string kd = nodes_->record_kd(); std::lock_guard<std::mutex> g(pos_m_); kd_ = kd; }
			if (!watch_auto_.empty()) nodes_->set_auto_watch(watch_auto_);
			nodes_->stats_path = links.stats_path;
			nodes_->book_path = links.book_path;
			if (reach) {
				nodes_->own_reach = [this] { return reach->own(); };
				nodes_->on_reach = [this](std::map<std::string, transport::NodeReach> m) { reach->set_peers(std::move(m)); };
			}
			nodes_->on_positions = [this](std::vector<hfsync::NodePos> v) { std::lock_guard<std::mutex> g(pos_m_); pos_ = std::move(v); };
			// labels resolve on the network map; every next hop is the router's (route.hpp)
			bundles_->label_view = [this](const std::string &l) { return nodes_ ? nodes_->label(l) : hfsync::LabelView{}; };
			routing_.reset(new hfsync::Routing(*bundles_, *nodes_));
			routing_->src = links;
			routing_->emit = [this](const std::string &kind, const std::string &json) { event(kind, json); };
			if (!sched_json_.empty()) routing_->set_schedule(sched_json_);
			routing_->install();
			forms_.reset(new hfsync::Forms(root, c));
			forms_->emit = [this](const std::string &kind, const std::string &json) { event(kind, json); };
			forms_->my_pos = [this] { return node_pos_; };
			forms_->record_of = [this](const std::string &call) { return nodes_ ? nodes_->record(call) : nullptr; };
			forms_->label_view = [this](const std::string &l) { return nodes_ ? nodes_->label(l) : hfsync::LabelView{}; };
#ifdef SIGNUM_VERSION
			forms_->program = std::string("Signum ") + SIGNUM_VERSION;   // (ProgramVersion in a Winlink message)
#endif
			// a report for an internet address leaves as mail through the nearest mail gateway (gateway.hpp)
			forms_->send_mail = [this](const hfsync::MailMsg &m, int prio, std::vector<std::string> &ids) { return gw_ ? gw_->mail_send(m, prio, ids) : std::string("no mail layer"); };
			forms_->attach(*bundles_);
			gw_.reset(new hfsync::Gateway(root, c, gw_opts));
			gw_->emit = [this](const std::string &kind, const std::string &json) {
				event(kind, json);
				const std::string n = box_ && kind == "mail" ? box_->on_mail(json) : std::string();   // (mail delivered here: the inbox)
				if (!n.empty()) event("msg_in", n);
			};
			gw_->attach(*bundles_, *nodes_);
#ifdef SIGNUM_UPDATES
			// software updates (docs/md/updates.md): the trust root is the release key compiled in; only a TEST build
			// (make UPDATES_TEST=yes) takes --updates-pubkey instead
			upd_.reset(new hfsync::Updates(root, c, upd_opts));
#ifdef SIGNUM_UPDATES_TEST
			if (!upd_test_root.empty()) {
				hfsync::release::Key k;
				if (hfsync::release::key_from_hex(upd_test_root, k)) { upd_->trust.roots = {k}; upd_->trust.test = true; }
			}
#endif
			upd_->training = training::on();
			upd_->emit = [this](const std::string &kind, const std::string &json) { event(kind, json); };
			upd_->attach(*bundles_, *nodes_);
#else
			// Software updates are turned off in every build (docs/md/updates.md; the code is kept: make UPDATES=yes):
			// nothing of them is taken in, delivered or passed on
			for (const char *t : {hfsync::UPD_MANIFEST, hfsync::UPD_PIECE, hfsync::UPD_REQUEST}) {
				bundles_->transit_check[t] = [](const hfsync::Bundle &) { return std::string("software updates are turned off in this build"); };
				bundles_->handlers[t] = [](const hfsync::Bundle &, const std::string &) { return std::string("refused: software updates are turned off in this build"); };
			}
#endif
		}
		return bundles_.get();
	}
	// Software updates (updates.hpp): {"op":"get"|"fetch"|"install"|"publish",...}: an "updates" event answers
	void upd_cmd(const std::string &req)
	{
		bundles(mycall);
#ifndef SIGNUM_UPDATES
		event("updates", "{\"event\":\"result\",\"ok\":false,\"detail\":\"software updates are turned off in this build\",\"state\":null}");
		return;
#endif
		if (!upd_) { event("updates", "{\"event\":\"result\",\"ok\":false,\"detail\":\"no call sign set\",\"state\":null}"); return; }
		event("updates", upd_->request(req));
		jsonm::Value v;
		if (jsonm::parse(req, v) && v.str("op") != "get" && !v.str("op").empty()) bundle_pass("");   // what it queued goes at once
	}
	// A pass: before a sync (what is queued goes in it), after one (what arrived is taken in), and every minute.
	void bundle_pass(const std::string &call)
	{
		if (hfsync::Bundles *b = bundles(call.empty() ? mycall : call)) {
			if (nodes_) nodes_->process(b->labels, b->groups);   // the records first: routing uses what just arrived
			if (routing_) routing_->rebuild();
			b->process();
			if (forms_) forms_->flush();   // what the form handlers queued (a form asked for, a form to send back)
			if (gw_) gw_->tick();          // a bulletin due, the mail gateway's Maildir and spool
			if (upd_) upd_->tick();        // software updates: requests due, an install finished, install=auto
			if (routing_) routing_->after_pass();                // destinations that became reachable or not: events
			// post offices (postoffice.md): the ones po_collect calls
			if (nodes_) {
				const hfsync::PoView pv = nodes_->post_office(b->me);
				std::map<std::string, std::vector<hfsync::NodeWatch>> wp;   // the watch plans (the Chat and Sync tabs' map entry choice)
				for (const std::string &c : nodes_->calls())
					if (c != b->me && nodes_->state(c) == "valid")
						if (const hfsync::NodeRecord *r = nodes_->record(c)) wp[c] = r->body.watch;
				const std::string kd = nodes_->record_kd();
				std::lock_guard<std::mutex> g(pos_m_);
				po_offices_ = pv.offices.empty() ? pv.named : pv.offices;
				kd_ = kd;
				watch_.swap(wp);
			}
			// maps/network.json (layout.hpp: built here, read-only for users): the node records this station holds
			if (nodes_) {
				const std::string j = nodes_->list_json();
				if (j != maps_json_ && hfsync::Folder(root + "/maps").write_atomic("network.json", j + "\n", std::nullopt)) maps_json_ = j;
			}
		}
		next_bundles_ = hfsync::now_s() + 60;
	}
	void bundle_cmd(const std::string &req)
	{
		jsonm::Value v;
		hfsync::Bundles *b = bundles(mycall);
		std::string err, extra;
		if (!b) err = "no call sign set";
		else if (!jsonm::parse(req, v) || v.kind != jsonm::Value::OBJ) err = "bad request";
		else if (v.str("op").compare(0, 4, "msg_") == 0) { msg_cmd(v); return; }
		else {
			const std::string op = v.str("op");
			if (op == "list") {}
			else if (op == "process") bundle_pass("");
			else if (op == "cancel") err = b->cancel(v.str("id"));
			else if (op == "send") {
				std::string id;
				int64_t ttl = 0;
				err = msg_ttl(v, ttl);
				if (err.empty())
					err = b->submit(v.str("dst"), "msg", "", v.str("text"), int(v.num("class", 4)), "", id, ttl,
					                v.get("internet_ok") && v.get("internet_ok")->b);
				if (err.empty()) extra = ",\"id\":" + jsonm::quote(id);
			} else if (op == "route") err = b->set_route(v.str("dst"), v.str("hop"));
			else if (op == "labels") {
				std::vector<std::string> l;
				if (const jsonm::Value *a = v.get("labels")) for (auto &x : a->a) if (x.kind == jsonm::Value::STR) l.push_back(x.s);
				err = b->set_labels(l);
			} else err = "unknown bundle request " + op;
			if (err.empty() && op == "labels" && nodes_) nodes_->force_issue();   // our record says it at once
			if (err.empty() && (op == "route" || op == "labels")) bundle_pass("");   // act on the new routes or labels now
		}
		event("bundle_result", "{\"ok\":" + std::string(err.empty() ? "true" : "false") + ",\"error\":" + jsonm::quote(err) + extra + ",\"request\":" + (v.kind == jsonm::Value::OBJ ? req : std::string("null")) + "}");
		if (b) event("bundles", b->list_json());
	}

	// The Messages tab (msgbox.hpp, docs/md/gui.md): {"op":"msg_list"|"msg_send"|"msg_preview"|"msg_read"|"msg_delete"|
	// "msg_resend",...}. Answers: "messages" (the inbox, the sent items with their bundles' records, who can be
	// written to), "msg_preview", "msg_result" ({ok, error, request, sid, ids}); "msg_in" when something arrives.
	std::string directory_json()
	{
		std::vector<std::string> calls;
		std::map<std::string, bool> labels;
		std::vector<std::string> gws;
		if (nodes_) {
			for (const std::string &c : nodes_->calls()) {
				if (c == bundles_->me || !nodes_->routable(c)) continue;
				calls.push_back(c);
				if (const hfsync::NodeRecord *r = nodes_->record(c))
					for (const hfsync::NodeLabel &l : r->body.labels) labels[l.name] = labels[l.name] || l.group;
			}
			for (const std::string &h : nodes_->label(hfsync::MAIL_INTERNET).holders) if (h != bundles_->me) gws.push_back(h);
		}
		// calls with several nodes: the bare call is a destination of its own (its mail home)
		std::string multi = "{";
		if (nodes_) {
			std::set<std::string> bases;
			for (const std::string &c : calls) bases.insert(hfsync::node_base_call(c));
			bases.insert(hfsync::node_base_call(bundles_->me));
			bool f1 = true;
			for (const std::string &bc : bases) {
				const hfsync::CallView cv = nodes_->call_view(bc);
				if (cv.members.empty()) continue;
				if (bc != hfsync::node_base_call(bundles_->me) && std::find(calls.begin(), calls.end(), bc) == calls.end()) calls.push_back(bc);
				std::string m = "[";
				for (size_t i = 0; i < cv.members.size(); i++) m += (i ? "," : "") + jsonm::quote(cv.members[i]);
				multi += std::string(f1 ? "" : ",") + jsonm::quote(bc) + ":{\"nodes\":" + m + "],\"home\":" + jsonm::quote(cv.home) + "}";
				f1 = false;
			}
			std::sort(calls.begin(), calls.end());
		}
		multi += "}";
		// aliases: what each expands to, for the To field's suggestions and the "expands to" line
		std::string al = "[";
		if (nodes_) {
			jsonm::Value av;
			if (jsonm::parse(nodes_->aliases_json(), av) && av.kind == jsonm::Value::OBJ)
				if (const jsonm::Value *l = av.get("list")) {
					bool f2 = true;
					for (const jsonm::Value &a : l->a) {
						if (a.str("state") != "valid") continue;
						int nc = 0, ni = 0;
						if (const jsonm::Value *e = a.get("expanded")) for (const jsonm::Value &m : e->a) (m.str("kind") == "inet" ? ni : nc)++;
						al += std::string(f2 ? "" : ",") + "{\"name\":" + jsonm::quote(a.str("name")) + ",\"owner\":" + jsonm::quote(a.str("owner")) + ",\"desc\":" +
						      jsonm::quote(a.str("desc")) + ",\"stations\":" + std::to_string(nc) + ",\"inet\":" + std::to_string(ni) + "}";
						f2 = false;
					}
				}
		}
		al += "]";
		const bool gw_here = bundles_->labels.count(hfsync::MAIL_INTERNET) > 0;
		std::string j = "{\"calls\":[";
		for (size_t i = 0; i < calls.size(); i++) j += (i ? "," : "") + jsonm::quote(calls[i]);
		j += "],\"labels\":[";
		bool f = true;
		for (auto &kv : labels) {
			if (kv.first == hfsync::MAIL_INTERNET) continue;   // (mail goes to an address, never to the label itself)
			j += std::string(f ? "" : ",") + "{\"name\":" + jsonm::quote(kv.first) + ",\"group\":" + (kv.second ? "true" : "false") + "}";
			f = false;
		}
		j += "],\"mail_gateways\":[";
		for (size_t i = 0; i < gws.size(); i++) j += (i ? "," : "") + jsonm::quote(gws[i]);
		return j + "],\"gateway_here\":" + (gw_here ? "true" : "false") + ",\"aliases\":" + al + ",\"multi\":" + multi + "}";
	}
	void msg_list_event()
	{
		hfsync::Bundles *b = bundles_.get();
		const std::string box = box_->json([b](const std::string &id) { const hfsync::BundleRec *r = b->record(id); return r ? r->json() : std::string(); });
		event("messages", "{\"me\":" + jsonm::quote(b->me) + ",\"net\":" + jsonm::quote(b->net) + ",\"directory\":" + directory_json() + "," + box.substr(1));
	}
	// A request's lifetime (docs/md/bundles.md "Expiry"): "expire" as a person writes it ("2d", "2026-12-31T18:00Z",
	// "never"), else "ttl" in seconds (-1 or "never": never), else 0 (the class's). "" = fine, else why not.
	static std::string msg_ttl(const jsonm::Value &v, int64_t &ttl)
	{
		ttl = 0;
		const std::string ex = v.str("expire");
		if (!ex.empty()) return hfsync::bundle_expire_ttl(ex, double(std::time(nullptr)), ttl);
		if (const jsonm::Value *t = v.get("ttl")) {
			if (t->kind == jsonm::Value::STR) return hfsync::bundle_expire_ttl(t->s, double(std::time(nullptr)), ttl);
			if (t->kind == jsonm::Value::NUM) ttl = t->n < 0 ? hfsync::BUNDLE_TTL_NEVER : int64_t(t->n);
		}
		return "";
	}
	// One recipient as written: an internet address (mail through @INTERNET), a call sign or an @label. "" = not one.
	static std::string msg_kind(const std::string &a)
	{
		if (hfsync::mail_is_internet(a)) return "inet";
		std::string e;
		const std::string d = hfsync::bundle_norm_dest(a, e);
		return d.empty() ? std::string() : d[0] == '@' ? "label" : "call";
	}
	static std::vector<std::string> msg_recipients(const jsonm::Value &v)
	{
		std::vector<std::string> out;
		auto add = [&](const std::string &s) {
			for (const std::string &x : hfsync::mail_split_list(s)) {
				std::string t = x;
				while (!t.empty() && (t.back() == ' ' || t.back() == ';')) t.pop_back();
				while (!t.empty() && (t.front() == ' ' || t.front() == ';')) t.erase(0, 1);
				if (!t.empty() && std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
			}
		};
		if (const jsonm::Value *t = v.get("to")) {
			if (t->kind == jsonm::Value::STR) add(t->s);
			else if (t->kind == jsonm::Value::ARR) for (auto &x : t->a) if (x.kind == jsonm::Value::STR) add(x.s);
		}
		return out;
	}
	// Send one item: to calls (a msg bundle each, or mail when there is a subject or an attachment), @labels (msg, and
	// the attachment as a file bundle) and internet addresses (mail through the nearest gateway). The transport is
	// never chosen here: the router carries each bundle. sid: the new item's handle.
	std::string msg_send(const std::vector<std::string> &to, const std::string &subject, const std::string &text, int prio, const std::string &aname,
	                     const std::string &adata, bool attach, const std::string &reply_to, std::string &sid, std::vector<std::string> &ids,
	                     const std::string &expire = "")
	{
		hfsync::Bundles *b = bundles_.get();
		if (to.empty()) return "no recipient";
		if (text.empty() && !attach) return "nothing to send: write a text or attach a file";
		int64_t ttl = 0;   // its expiry (expiry.hpp): "" = by class
		if (const std::string e = hfsync::bundle_expire_ttl(expire, double(std::time(nullptr)), ttl); !e.empty()) return "expires: " + e;
		std::vector<std::string> inet, calls, labels, errs;
		// an @alias is expanded here, at the source (docs/md/bundles.md "Aliases"): one bundle per station it names, and the
		// internet addresses in the one mail bundle for @INTERNET; each member's status is kept with the sent item
		std::vector<hfsync::MsgBox::Out::Member> members;
		std::vector<std::string> to_x;
		std::set<std::string> from_alias;   // members that came from an alias: blind copies (no member sees the others)
		for (const std::string &a : to) {
			if (nodes_ && !a.empty() && a[0] == '@' && nodes_->is_alias(a)) {
				const hfsync::AliasExpansion x = nodes_->expand(a);
				int n = 0;
				for (const hfsync::AliasMember &m : x.members) {
					if (m.dst == b->me) continue;   // (the sender itself, when it is on the list)
					n++;
					members.push_back(hfsync::MsgBox::Out::Member{m.dst, m.kind, m.via, ""});
					if (std::find(to_x.begin(), to_x.end(), m.dst) == to_x.end()) { to_x.push_back(m.dst); from_alias.insert(m.dst); }
				}
				if (!n) errs.push_back(a + ": no member to send to" + (x.notes.empty() ? std::string() : " (" + x.notes[0] + ")"));
			} else if (std::find(to_x.begin(), to_x.end(), a) == to_x.end()) to_x.push_back(a);
			else from_alias.erase(a);   // (named in To as well: an open recipient)
		}
		for (const std::string &a : to_x) {
			const std::string k = msg_kind(a);
			if (k.empty()) return "not a call sign, an @label or an internet address: " + a;
			(k == "inet" ? inet : k == "call" ? calls : labels).push_back(a);
		}
		if (attach && (aname.empty() || aname.find('/') != std::string::npos || aname[0] == '.')) return "the attachment needs a plain file name";
		std::set<std::string> before;
		for (auto &kv : b->records()) before.insert(kv.first);
		const bool mail_calls = !subject.empty() || attach;
		std::vector<std::string> got;
		std::string kind = "msg";
		if (!inet.empty() || (mail_calls && !calls.empty())) {
			hfsync::MailMsg m;
			// typed recipients in To; an alias's members as Bcc, so its list stays private (the mail goes out "To:" the
			// typed ones only, each station's copy names only itself)
			for (const std::string &a : inet) (from_alias.count(a) ? m.bcc : m.to).push_back(a);
			if (mail_calls) for (const std::string &c : calls) (from_alias.count(c) ? m.bcc : m.to).push_back(c);
			m.subject = subject;
			m.body = text;
			m.in_reply_to = reply_to;
			if (attach) m.att.push_back(hfsync::MailAttachment{aname, hfsync::msg_mime_type(aname), adata});
			std::vector<std::string> mi;
			const std::string e = gw_->mail_send(m, prio, mi, ttl);
			if (!e.empty()) errs.push_back(e);
			for (const std::string &x : mi) got.push_back(x);
			kind = "mail";
		}
		// a message for several stations (calls, anycast labels): ONE bundle with the destination set, split only where
		// the routes to them diverge (docs/md/bundles.md "One bundle for many destinations"). A group label keeps its own
		// bundle (its members are resolved along the way, new members get it later)
		std::vector<std::string> set;
		if (!mail_calls) {
			set = calls;
			for (const std::string &l : labels) if (!(b->label_view && b->label_view(l.substr(1)).group)) set.push_back(l);
		}
		if (set.size() > 1) {
			std::string id;
			const std::string e = b->submit_multi(set, "msg", "", text, prio, "", id, ttl);
			if (!e.empty()) errs.push_back(e);
			else got.push_back(id);
			calls.clear();
			std::vector<std::string> rest;
			for (const std::string &l : labels) if (std::find(set.begin(), set.end(), l) == set.end()) rest.push_back(l);
			labels = rest;
		}
		for (const std::string &c : calls) {
			if (mail_calls) break;
			std::string id;
			const std::string e = b->submit(c, "msg", "", text, prio, "", id, ttl);
			if (!e.empty()) errs.push_back(c + ": " + e);
			else got.push_back(id);
		}
		for (const std::string &l : labels) {
			std::string id;
			if (!text.empty() || !attach) {
				const std::string e = b->submit(l, "msg", "", subject.empty() ? text : "Subject: " + subject + "\n\n" + text, prio, "", id, ttl);
				if (!e.empty()) errs.push_back(l + ": " + e);
				else got.push_back(id);
			}
			if (attach) {
				const std::string e = b->submit(l, "file", aname, adata, prio, "", id, ttl);
				if (!e.empty()) errs.push_back(l + " (" + aname + "): " + e);
				else { got.push_back(id); if (kind == "msg" && text.empty()) kind = "file"; }
			}
		}
		// every bundle made (chunks too): what this item's status is made of; mail sent out from this station itself (a
		// gateway) has no record, its id kept as it is
		for (const std::string &x : got) if (std::find(ids.begin(), ids.end(), x) == ids.end()) ids.push_back(x);
		for (auto &kv : b->records())
			if (!before.count(kv.first) && kv.second.role == "source" && std::find(ids.begin(), ids.end(), kv.first) == ids.end() && !kv.second.h.extra.count("gid"))
				ids.push_back(kv.first);
		std::string err;
		for (const std::string &e : errs) err += (err.empty() ? "" : "; ") + e;
		if (ids.empty()) return err.empty() ? "nothing was sent" : err;
		// each alias member's bundle: a station's (its destination), an internet address's (the mail bundle for @INTERNET,
		// or, at a gateway, the mail it sent at once, which has no record)
		for (hfsync::MsgBox::Out::Member &m : members) {
			for (const std::string &id : ids) {
				const hfsync::BundleRec *r = b->record(id);
				const std::string d = r ? r->h.dest() : std::string("@") + hfsync::MAIL_INTERNET;
				if (r && r->h.chunk > 0) continue;   // (a file's later chunks: the first stands for it)
				// (a destination set: the copy that carries the member; its answer is the record's mstat)
				if (m.kind == "inet" ? d == std::string("@") + hfsync::MAIL_INTERNET : (r && r->h.multi() ? r->h.carries(m.to) : d == m.to)) { m.id = id; break; }
			}
		}
		hfsync::MsgBox::Out o;
		o.sid = sid = ids[0];
		o.kind = kind;
		o.to = to;
		o.subject = subject;
		o.text = text;
		o.attach = attach ? aname : "";
		o.attach_size = attach ? int64_t(adata.size()) : 0;
		o.in_reply_to = reply_to;
		o.prio = prio;
		o.expire = expire;
		o.t = double(std::time(nullptr));
		o.ids = ids;
		o.members = members;
		box_->add_sent(o);
		return err;   // (some recipients refused: said, the others sent)
	}
	void msg_cmd(const jsonm::Value &v)
	{
		const std::string op = v.str("op");
		std::string err, extra;
		bool answer = true;
		if (!bundles_ || !box_ || !gw_) err = "no call sign set";
		else if (op == "msg_list") { msg_list_event(); return; }
		else if (op == "msg_attachment") {
			// a received item's attachment (mail: index n of its .eml's attachments) or the file a "file" item saved,
			// as base64 in a "msg_attachment" event; up to 3 MB (the WebSocket's queue)
			const std::string id = v.str("item");   // ("id" is the WebSocket request's own)
			const int n = int(v.num("n", 0));
			const hfsync::MsgBox::In *it = nullptr;
			for (const auto &x : box_->inbox()) if (x.id == id) it = &x;
			std::string name, type, data;
			if (!it) err = "no such received item";
			else if (it->file.empty() || it->file.find("..") != std::string::npos) err = "it has no file kept here";
			else {
				std::string raw;
				std::ifstream f(root + "/" + it->file, std::ios::binary);
				if (!f) err = "cannot read " + it->file + " (moved or deleted?)";
				else {
					raw.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
					if (it->kind == "mail") {
						hfsync::MailMsg m;
						std::vector<std::pair<std::string, std::string>> hdr;
						std::string e;
						if (!hfsync::mail_from_rfc5322(raw, m, hdr, e)) err = "cannot read the mail: " + e;
						else if (n < 0 || size_t(n) >= m.att.size()) err = "no attachment " + std::to_string(n);
						else { name = m.att[size_t(n)].name; type = m.att[size_t(n)].type; data = m.att[size_t(n)].data; }
					} else {
						const size_t sl = it->file.rfind('/');
						name = sl == std::string::npos ? it->file : it->file.substr(sl + 1);
						data = raw;
					}
					if (err.empty() && type.empty()) type = hfsync::msg_mime_type(name);
					if (err.empty() && data.size() > (3u << 20)) err = "too big to fetch through the page (" + std::to_string(data.size()) + " bytes): it is in " + it->file;
				}
			}
			if (err.empty()) {
				event("msg_attachment", "{\"item\":" + jsonm::quote(id) + ",\"n\":" + std::to_string(n) + ",\"name\":" + hfsync::json_quote_bytes(name) +
				                        ",\"type\":" + jsonm::quote(type) + ",\"size\":" + std::to_string(data.size()) + ",\"data\":\"" + hfsync::msg_b64_encode(data) + "\"}");
				return;
			}
		}
		else if (op == "msg_preview") {
			// what each recipient's bundle would do now: route, ETA, airtime, chunks, a refusal (nothing is made)
			const int prio = int(v.num("class", 4));
			const int64_t size = int64_t(std::max(0.0, v.num("size")));
			int64_t ttl = 0;
			const std::string terr = msg_ttl(v, ttl);   // (a bad expiry: each recipient's line says so)
			const bool attach = v.get("attach") && v.get("attach")->b;
			const std::string subject = v.str("subject");
			std::string j = "{\"tag\":" + std::to_string((long long)v.num("tag")) + ",\"to\":[";
			bool f = true;
			auto one = [&](const std::string &a) {
				const std::string k = msg_kind(a);
				if (k.empty()) return "{\"to\":" + jsonm::quote(a) + ",\"error\":" + jsonm::quote("not a call sign, an @label or an internet address") + "}";
				// the bundle's size: the text, the attachment, and the mail wrapping (headers, addresses)
				const bool mail = k == "inet" || (k == "call" && (attach || !subject.empty()));
				const int64_t sz = size + (mail ? 64 + int64_t(subject.size()) : 0);
				if (!terr.empty()) return "{\"to\":" + jsonm::quote(a) + ",\"error\":" + jsonm::quote("expires: " + terr) + "}";
				std::string p = bundles_->preview_json(k == "inet" ? std::string("@") + hfsync::MAIL_INTERNET : a, sz, prio, false, ttl);
				if (k == "inet" && bundles_->labels.count(hfsync::MAIL_INTERNET))
					p = "{\"dst\":\"@INTERNET\",\"here\":true,\"why\":\"this station is the mail gateway: it goes out by SMTP at once\"}";
				std::string extra;
				if (k == "call" && nodes_) {   // a call with several nodes: which node takes it
					const hfsync::CallView cv = nodes_->call_view(a);
					if (!cv.members.empty()) {
						std::string m = "[";
						for (size_t i = 0; i < cv.members.size(); i++) m += (i ? "," : "") + jsonm::quote(cv.members[i]);
						extra = ",\"nodes\":" + m + "],\"home\":" + jsonm::quote(cv.home) + ",\"home_note\":" + jsonm::quote(cv.note);
					}
				}
				return "{\"to\":" + jsonm::quote(a) + ",\"kind\":" + jsonm::quote(mail ? (k == "inet" ? "internet mail" : "mail") : k == "label" && attach ? "message and file" : "message") + extra + "," + p.substr(1);
			};
			for (const std::string &a : msg_recipients(v)) {
				std::string p;
				if (nodes_ && !a.empty() && a[0] == '@' && nodes_->is_alias(a)) {
					// an alias: who it expands to (stations and internet addresses), each with its own route and ETA
					const hfsync::AliasExpansion x = nodes_->expand(a);
					p = "{\"to\":" + jsonm::quote(a) + ",\"kind\":\"alias\",\"owner\":" + jsonm::quote(x.owner) + ",\"notes\":[";
					for (size_t i = 0; i < x.notes.size(); i++) p += (i ? "," : "") + jsonm::quote(x.notes[i]);
					p += "],\"members\":[";
					bool f3 = true;
					for (const hfsync::AliasMember &m : x.members) {
						if (m.dst == bundles_->me) continue;
						std::string o = one(m.dst);
						o = "{\"via\":" + jsonm::quote(m.via) + ",\"member_kind\":" + jsonm::quote(m.kind) + "," + o.substr(1);
						p += (f3 ? "" : ",") + o;
						f3 = false;
					}
					p += "]}";
				} else p = one(a);
				j += (f ? "" : ",") + p;
				f = false;
			}
			event("msg_preview", j + "]}");
			return;
		} else if (op == "msg_send") {
			std::string sid, adata;
			std::vector<std::string> ids;
			const jsonm::Value *at = v.get("attach");
			const bool attach = at && at->kind == jsonm::Value::OBJ;
			if (attach && !hfsync::msg_b64_decode(at->str("data"), adata)) err = "the attachment is not base64";
			else {
				err = msg_send(msg_recipients(v), v.str("subject"), v.str("text"), int(v.num("class", 4)), attach ? at->str("name") : "", adata, attach,
				               v.str("in_reply_to"), sid, ids, v.str("expire"));
				if (!sid.empty()) {
					extra = ",\"sid\":" + jsonm::quote(sid) + ",\"ids\":[";
					for (size_t i = 0; i < ids.size(); i++) extra += (i ? "," : "") + jsonm::quote(ids[i]);
					extra += "]";
				}
			}
			event("msg_result", "{\"ok\":" + std::string(sid.empty() ? "false" : "true") + ",\"error\":" + hfsync::json_quote_bytes(err) + extra +
			                        ",\"op\":\"msg_send\",\"tag\":" + std::to_string((long long)v.num("tag")) + "}");
			msg_list_event();
			return;
		} else if (op == "msg_resend") {
			// the same text to the same recipients, as a new item (an attachment is not kept: attach it again)
			hfsync::MsgBox::Out *o = box_->sent(v.str("sid"));
			if (!o) err = "no sent item " + v.str("sid");
			else if (!o->attach.empty()) err = "it had an attachment, which is not kept here: write it again (Reply/Forward) and attach the file";
			else {
				const hfsync::MsgBox::Out was = *o;
				std::string sid;
				std::vector<std::string> ids;
				err = msg_send(was.to, was.subject, was.text, was.prio, "", "", false, was.in_reply_to, sid, ids, was.expire);
				if (!sid.empty()) {
					if (hfsync::MsgBox::Out *p = box_->sent(was.sid)) { p->resent_as = sid; box_->save(); }
					extra = ",\"sid\":" + jsonm::quote(sid);
				}
				else if (err.empty()) err = "nothing was sent";
			}
		} else if (op == "msg_cancel") {
			hfsync::MsgBox::Out *o = box_->sent(v.str("sid"));
			if (!o) err = "no sent item " + v.str("sid");
			else {
				int n = 0;
				std::string why;
				for (const std::string &id : o->ids) {
					const hfsync::BundleRec *r = bundles_->record(id);
					if (!r || r->final_()) continue;
					const std::string e = bundles_->cancel(id);
					if (e.empty()) n++;
					else why = e;
				}
				if (!n) err = why.empty() ? "nothing of it is still on its way" : why;
			}
		} else if (op == "msg_read") {
			std::vector<std::string> ids;
			if (const jsonm::Value *a = v.get("ids")) for (auto &x : a->a) if (x.kind == jsonm::Value::STR) ids.push_back(x.s);
			if (ids.empty() && !(v.get("all") && v.get("all")->b)) err = "ids: the items to mark (or all: true)";
			else err = box_->set_read(ids, !(v.get("read") && v.get("read")->kind == jsonm::Value::BOOL && !v.get("read")->b));
			if (err.empty()) { event("msg_unread", "{\"unread\":" + std::to_string(box_->unread()) + "}"); return; }   // (the page marks it itself)
			answer = false;
		} else if (op == "msg_delete") err = box_->remove(v.str("item").empty() ? v.str("id") : v.str("item"));
		else if (op == "msg_move" || op == "msg_purge") {
			// the mail client's folders: {"in":[received ids],"out":[sent sids],"to":""|"archive"|"trash"}; purge: for good
			std::vector<std::string> in, out;
			if (const jsonm::Value *a = v.get("in")) for (auto &x : a->a) if (x.kind == jsonm::Value::STR) in.push_back(x.s);
			if (const jsonm::Value *a = v.get("out")) for (auto &x : a->a) if (x.kind == jsonm::Value::STR) out.push_back(x.s);
			if (in.empty() && out.empty()) err = "in / out: the items";
			else err = op == "msg_move" ? box_->move(in, out, v.str("to")) : box_->purge(in, out);
			if (err.empty()) event("msg_unread", "{\"unread\":" + std::to_string(box_->unread()) + "}");
		} else if (op == "msg_empty_trash") extra = ",\"purged\":" + std::to_string(box_->empty_trash());
		else err = "unknown message request " + op;
		if (answer || !err.empty())
			event("msg_result", "{\"ok\":" + std::string(err.empty() ? "true" : "false") + ",\"error\":" + hfsync::json_quote_bytes(err) + extra + ",\"op\":" + jsonm::quote(op) + "}");
		if (bundles_ && box_) msg_list_event();
	}

	// Node records (nodes.hpp): {"op":"list"|"labels"|"trust"|"grant"|"grant_add"|"services"|"controlled"|"key"|"pos",...}.
	// Answers: "nodes" (the list) and "node_result"; changes come as "node" events by themselves.
	void node_cmd(const std::string &req)
	{
		jsonm::Value v;
		hfsync::Bundles *b = bundles(mycall);
		std::string err, extra;
		const bool parsed = jsonm::parse(req, v) && v.kind == jsonm::Value::OBJ;
		const std::string op = parsed ? v.str("op") : "";
		auto strs = [&](const char *k) { std::vector<std::string> l; if (const jsonm::Value *a = v.get(k)) for (auto &x : a->a) if (x.kind == jsonm::Value::STR) l.push_back(x.s); return l; };
		if (op == "pos") {   // (from the front end, now and then: no answer)
			const hfsync::Nodes::Pos was = node_pos_;
			node_pos_.have = v.get("have") && v.get("have")->b;
			node_pos_.lat = v.num("lat");
			node_pos_.lon = v.num("lon");
			node_pos_.prec = v.str("precision");
			node_pos_.grid = v.str("grid");
			if (nodes_) nodes_->pos = node_pos_;
			// a move is a change of our record: a pass now, so it is reissued as soon as the usual rate limit (min_interval_s)
			// allows, not at the next minute's pass (fix 312); a limited one is caught up by the passes that follow
			if (nodes_ && (was.have != node_pos_.have || was.lat != node_pos_.lat || was.lon != node_pos_.lon || was.prec != node_pos_.prec || was.grid != node_pos_.grid))
				bundle_pass("");
			return;
		}
		if (op == "watch_auto") {   // (from the front end when the schedule's or the modems' part changes: no answer;
			                        // the record follows at the next pass, at most once in min_interval_s)
			watch_auto_ = req;
			if (nodes_) nodes_->set_auto_watch(req);
			return;
		}
		if (!b || !nodes_) err = "no call sign set";
		else if (!parsed) err = "bad request";
		else if (op == "list") {}
		else if (op == "labels") {
			const std::vector<std::string> l = strs("labels"), g = strs("groups");
			err = b->set_labels(l, v.get("groups") ? &g : nullptr);
			if (err.empty() && v.get("services")) err = nodes_->set_services(strs("services"));
			if (err.empty()) for (const std::string &t : strs("grants")) if (!t.empty() && (err = nodes_->add_grant(t)) != "") break;
			if (err.empty()) { nodes_->force_issue(); bundle_pass(""); }
		} else if (op == "trust") { err = nodes_->trust(v.str("call")); if (err.empty()) bundle_pass(""); }
		else if (op == "grant") {
			std::string g;
			err = nodes_->make_grant(v.str("label"), v.str("call"), v.str("key"), v.num("days", 365), v.get("group") && v.get("group")->b, g);
			if (err.empty()) extra = ",\"grant\":" + jsonm::quote(g);
		} else if (op == "grant_add") { err = nodes_->add_grant(v.str("grant")); if (err.empty()) bundle_pass(""); }
		else if (op == "services") { err = nodes_->set_services(strs("services")); if (err.empty()) bundle_pass(""); }
		else if (op == "controlled") err = nodes_->set_controlled(v.str("label"), strs("authorities"));
		// aliases and calls with several nodes (docs/md/nodes.md)
		else if (op == "alias_set") { err = nodes_->alias_set(v.str("name"), strs("members"), v.str("desc")); if (err.empty()) bundle_pass(""); }
		else if (op == "alias_delete") { err = nodes_->alias_delete(v.str("name")); if (err.empty()) bundle_pass(""); }
		else if (op == "alias_trust") { err = nodes_->alias_trust(v.str("name")); if (err.empty()) bundle_pass(""); }
		else if (op == "home") { err = nodes_->set_home(v.str("home")); if (err.empty()) bundle_pass(""); }
		// the declared watch plan (nodes.md "The watch plan"): lines as --watch takes them; [] = none
		else if (op == "watch") { err = nodes_->set_watch(strs("watch")); if (err.empty()) { nodes_->force_issue(); bundle_pass(""); } }
		// areas (routing.md "Areas and the backbone"): this station's area and whether it is a backbone node
		else if (op == "area") {
			const jsonm::Value *bbv = v.get("backbone");
			err = nodes_->set_area(v.str("area"), bbv && bbv->kind == jsonm::Value::BOOL && bbv->b);
			if (err.empty()) { nodes_->force_issue(); bundle_pass(""); }
		}
		// fixed / portable / mobile (nodes.md): "kind" is a string ("fixed,portable"), a list, or "none"
		else if (op == "kind") {
			std::string spec = v.str("kind");
			for (const auto &x : strs("kind")) spec += (spec.empty() ? "" : ",") + x;
			err = nodes_->set_kind(spec);
			if (err.empty()) { nodes_->force_issue(); bundle_pass(""); }
		}
		// emergency power (nodes.md "Emergency power"): {"type":"node_power","on":true}
		else if (op == "power") {
			const jsonm::Value *o = v.get("on");
			if (!o || o->kind != jsonm::Value::BOOL) err = "node_power: \"on\": true or false";
			else if (nodes_->fixed_power >= 0) err = "set for this run by --emergency-power";
			else err = nodes_->set_power(o->b);
			if (err.empty()) { nodes_->force_issue(); bundle_pass(""); }
		}
		// post offices (postoffice.md): what this station names and offers, its mailboxes; answered by "po" too
		else if (op == "po_status" || op == "po_mailboxes") {}
		else if (op == "po_set") {
			if (v.get("offices")) err = nodes_->set_post_offices(strs("offices"));
			if (err.empty() && (v.get("smarthost") || v.get("fallback") || v.get("fallback_h"))) err = b->set_po(v);
			if (const jsonm::Value *o = v.get("offer"); err.empty() && o && o->kind == jsonm::Value::OBJ) {
				hfsync::PoOffer p = nodes_->po_offer;
				auto flag = [&](const char *k, bool &x) { if (const jsonm::Value *f = o->get(k)) x = f->kind == jsonm::Value::BOOL ? f->b : o->num(k) != 0; };
				flag("on", p.on);
				flag("open", p.open);
				if (const jsonm::Value *u = o->get("users"); u && u->kind == jsonm::Value::ARR) { p.users.clear(); for (auto &x : u->a) if (x.kind == jsonm::Value::STR) p.users.push_back(x.s); }
				if (o->get("days")) p.days = int(o->num("days"));
				if (o->get("quota_mb")) p.quota = int64_t(o->num("quota_mb") * 1e6);
				err = nodes_->set_po_offer(p);
			}
			if (err.empty()) bundle_pass("");
		}
		else if (op == "callkey") {
			const std::string a = v.str("action");
			if (a == "make") err = nodes_->make_call_key();
			else if (a == "import") err = nodes_->import_call_key(v.str("key"));
			else if (a == "export") {
				std::string t;
				if (!(v.get("confirm") && v.get("confirm")->b)) err = "the call key is a secret: export needs confirm: true";
				else if ((err = nodes_->export_call_key(t)).empty()) extra = ",\"call_key\":" + jsonm::quote(t);
			} else if (a == "forget") err = (v.get("confirm") && v.get("confirm")->b) ? nodes_->forget_call_key() : "forget needs confirm: true";
			else err = "action: make, import, export or forget";
			if (err.empty() && a != "export") bundle_pass("");
		} else if (op == "position") {   // what our record says of our position (the precision is the soundings')
			if (const jsonm::Value *x = v.get("share")) nodes_->share_position = x->kind == jsonm::Value::BOOL && x->b;
			err = nodes_->save_config();
			if (err.empty()) { nodes_->force_issue(); bundle_pass(""); }
		}
		else if (op == "key") {
			const std::string a = v.str("action");
			if (!(v.get("confirm") && v.get("confirm")->b)) err = "a key change needs confirm: true";
			else if (a == "rotate") err = nodes_->rotate_key();
			else if (a == "revoke") err = nodes_->revoke(v.str("why"));
			else err = "action: rotate or revoke";
			if (err.empty()) bundle_pass("");
		} else err = "unknown node request " + op;
		event("node_result", "{\"ok\":" + std::string(err.empty() ? "true" : "false") + ",\"error\":" + jsonm::quote(err) + extra + ",\"request\":" + (parsed ? req : std::string("null")) + "}");
		if (op.compare(0, 3, "po_") == 0 && nodes_ && b) {
			event("po", "{\"me\":" + jsonm::quote(b->me) + ",\"node\":" + nodes_->po_json() + ",\"mail\":" + b->po_json() + "}");
			if (op != "po_set") return;
		}
		if (nodes_) event("nodes", nodes_->list_json());
	}

	// Forms (forms.hpp, docs/md/forms.md): {"op":"list"|"get"|"save"|"delete"|"send"|"fill"|"results"|"csv",...}.
	// Answers: "forms" (the library and the fill-ins), "form_def", "form_results", "form_csv", "form_result"
	// ({ok, error, request, ...}); what arrives comes as "form" events by themselves.
	void form_cmd(const std::string &req)
	{
		jsonm::Value v;
		hfsync::Bundles *b = bundles(mycall);
		std::string err, extra;
		const bool parsed = jsonm::parse(req, v) && v.kind == jsonm::Value::OBJ;
		const std::string op = parsed ? v.str("op") : "";
		const std::string fname = parsed ? v.str("form", v.str("name")) : "";
		const bool query = op == "list" || op == "get" || op == "results" || op == "csv" || op == "update_status" || op == "winlink" || op == "wl_view";
		if (!b || !forms_) err = "no call sign set";
		else if (!parsed) err = "bad request";
		else if (op == "list") {}
		else if (op == "get") {
			const std::string j = forms_->get_json(fname, int(v.num("version")));
			if (j.empty()) err = "no form " + fname + " in the library";
			else event("form_def", j);
		} else if (op == "save") {
			std::string name;
			int ver = 0;
			err = forms_->save(v.str("text"), "", name, ver);
			if (err.empty()) extra = ",\"name\":" + jsonm::quote(name) + ",\"version\":" + std::to_string(ver);
		} else if (op == "delete") err = forms_->remove(fname, int(v.num("version")));
		else if (op == "send") {
			std::string id;
			err = forms_->send_def(fname, int(v.num("version")), v.str("dst"), id);
			if (err.empty()) extra = ",\"id\":" + jsonm::quote(id);
		} else if (op == "fill") {
			std::string id, bytes;
			const jsonm::Value *a = v.get("answers");
			jsonm::Value none;
			none.kind = jsonm::Value::OBJ;
			err = forms_->fill(fname, int(v.num("version")), a ? *a : none, v.str("dst"), v.get("class") ? int(v.num("class", -1)) : -1, id, bytes);
			if (err.empty()) extra = ",\"id\":" + jsonm::quote(id) + ",\"bytes\":" + std::to_string(bytes.size());
		} else if (op == "results") {
			std::vector<std::string> f;
			if (const jsonm::Value *a = v.get("fields")) for (auto &x : a->a) if (x.kind == jsonm::Value::STR) f.push_back(x.s);
			if (!v.str("field").empty()) f.push_back(v.str("field"));
			const jsonm::Value *lt = v.get("latest");
			const std::string j = forms_->results_json(fname, f, int64_t(v.num("since")), !(lt && lt->kind == jsonm::Value::BOOL && !lt->b));
			jsonm::Value e;
			if (j.empty()) err = "no form " + fname + " in the library";
			else if (jsonm::parse(j, e) && !e.str("error").empty()) err = e.str("error");
			else event("form_results", v.str("tag").empty() ? j : "{\"tag\":" + hfsync::json_quote_bytes(v.str("tag")) + "," + j.substr(1));   // (tag: the caller's, echoed)
		} else if (op == "csv") {
			std::string c = forms_->csv(fname);
			if (c.empty()) err = "no form " + fname + " in the library";
			else {
				// an export from a training network says so on its first line (docs/md/training.md)
				if (!bundles_->net.empty()) c = "TRAINING (network " + bundles_->net + "): not real traffic\r\n" + c;
				event("form_csv", "{\"form\":" + jsonm::quote(fname) + ",\"text\":" + hfsync::json_quote_bytes(c) + ",\"training\":" + jsonm::quote(bundles_->net) + "}");
			}
		} else if (op == "update") {
			// Update Forms (docs/md/forms.md "Winlink Standard Forms"): the download runs in a thread of its own; the
			// adapted forms go in the library when it ends (loop(): wl_collect). local: adapt the installed files again
			const jsonm::Value *fo = v.get("force"), *lo = v.get("local");
			if (lo && lo->kind == jsonm::Value::BOOL && lo->b) err = forms_->wl_readapt();
			else err = forms_->wl_update(v.str("url"), fo && fo->kind == jsonm::Value::BOOL && fo->b);
			event("form_update", forms_->wl_status_json());
		} else if (op == "update_status") event("form_update", forms_->wl_status_json());
		else if (op == "winlink") {
			// the Winlink message for a report (fill: its id) or for answers given now: to copy into Pat or Winlink Express
			const std::string j = forms_->winlink_json(v.str("fill"), fname, int(v.num("version")), v.get("answers"), err);
			if (err.empty()) event("form_winlink", j);
		} else if (op == "wl_view") {
			// an RMS_Express_Form XML (a Winlink form that arrived as mail): the form it belongs to, its values by field
			const std::string j = forms_->wl_view_json(v.str("xml"), err);
			if (err.empty()) event("form_wl_view", v.str("tag").empty() ? j : "{\"tag\":" + hfsync::json_quote_bytes(v.str("tag")) + "," + j.substr(1));
		} else err = "unknown form request " + op;
		if (!query || !err.empty())
			event("form_result", "{\"ok\":" + std::string(err.empty() ? "true" : "false") + ",\"error\":" + hfsync::json_quote_bytes(err) + extra + ",\"request\":" + (parsed ? req : std::string("null")) + "}");
		if (forms_ && (op == "list" || !query)) event("forms", forms_->list_json());
	}

	// Routing (route.hpp): {"op":"table"|"partitions"|"explain"|"schedule",...}. Answers: "route_table",
	// "route_partitions", "route_explain"; reachability changes come as "route" events by themselves.
	void route_cmd(const std::string &req)
	{
		jsonm::Value v;
		const bool parsed = jsonm::parse(req, v) && v.kind == jsonm::Value::OBJ;
		const std::string op = parsed ? v.str("op") : "";
		if (op == "schedule") {   // (from the front end when the active schedule changes: no answer)
			sched_json_ = req;
			if (routing_) routing_->set_schedule(req);
			return;
		}
		bundles(mycall);
		if (!routing_) { event("route_result", "{\"ok\":false,\"error\":\"no call sign set\"}"); return; }
		if (op == "table") event("route_table", routing_->table_json());
		else if (op == "partitions") event("route_partitions", routing_->partitions_json());
		else if (op == "explain") event("route_explain", routing_->explain_json(v.str("id")));
		else event("route_result", "{\"ok\":false,\"error\":" + jsonm::quote("unknown route request " + op) + "}");
	}

	// Gateways (gateway.hpp, docs/md/gateways.md): {"op":"spacewx"|"subscribe"|"mail_send"|"status",...}. Answers: events
	// "spacewx", "mail_result", "gateway"; what arrives comes as "spacewx" and "mail" events by themselves.
	void gw_cmd(const std::string &req)
	{
		bundles(mycall);
		if (!gw_) { event("gateway", "{\"ok\":false,\"error\":\"no call sign set\"}"); return; }
		std::string kind;
		const std::string j = gw_->request(req, kind);
		event(kind, j);
		jsonm::Value v;
		if (jsonm::parse(req, v) && v.str("op") == "subscribe") bundle_pass("");   // our record says it at once
	}

	void end()
	{
		const bool had = sess_ != nullptr;
		sess_.reset();
		folder_.reset();
		fstate_.reset();
		cache_.reset();                  // (saves the cache)
		checks_.reset();
		sess_peer_.clear();
		if (had) bundle_pass("");   // what the sync brought: taken in, routed on
	}

	void event(const std::string &kind, const std::string &json) { pend_.push_back(Out{EVENT, 0, kind, json, 0}); }

	hfsync::Limits limits() const { return hfsync::LimitsStore(root + "/.hf-sync/limits.json").get("signum"); }

	// A folder's checks object, its decisions and rules loaded (the speed: the last links with the peer, or assumed).
	std::unique_ptr<hfsync::Checks> make_checks(const std::string &p, double link_rate) const
	{
		std::unique_ptr<hfsync::Checks> c(new hfsync::Checks(root + "/" + p, root + "/.hf-sync/" + p, limits()));
		c->methods = opts.methods;
		c->load();
		c->load_rules();
		c->choose_rate(link_rate);
		return c;
	}
	std::vector<std::string> ignore_for(const hfsync::Checks &c) const
	{
		std::vector<std::string> v = opts.ignore;
		for (const std::string &x : c.ignore_patterns()) if (std::find(v.begin(), v.end(), x) == v.end()) v.push_back(x);
		return v;
	}
	// a file held or waiting for the first time (this version): the GUI, --on-event / MQTT and the station log hear of it once
	void announce(const std::string &p, const hfsync::Checks &c)
	{
		for (const hfsync::FileCheck &f : c.files) {
			if (!f.first) continue;
			char b[64];
			std::snprintf(b, sizeof b, ",\"size\":%lld,\"airtime\":%.0f", (long long)f.size, f.airtime);
			event("held", "{\"peer\":" + jsonm::quote(p) + ",\"path\":" + jsonm::quote(f.path) + ",\"outcome\":\"" + hfsync::outcome_name(f.out) +
			                  "\",\"code\":" + jsonm::quote(f.code) + b + ",\"reason\":" + jsonm::quote(f.reason) + "}");
		}
	}
	// .signum-sync `prune = N` (prune.hpp, docs/md/sync.md "Pruning old files"): the folder's files older than that are
	// deleted here; the next sync carries the deletions to the other station. Every one is told (an info event and the
	// folder's .signum-prune.signum-status). Not while a sync of that folder runs.
	void prune_peer(const std::string &p, const hfsync::Checks &c)
	{
		if (c.prune_s <= 0 || (sess_ && p == sess_peer_)) return;
		hfsync::State st(root + "/.hf-sync/" + p, p);
		hfsync::Folder f(root + "/" + p, ignore_for(c));
		const std::vector<std::string> gone = hfsync::prune_folder(root + "/" + p, c.prune_s, f.scan(&st.scan_cache), double(std::time(nullptr)));   // (wall time: file times are)
		if (gone.empty()) return;
		std::string l;
		for (size_t i = 0; i < gone.size() && i < 20; i++) l += (i ? ", " : "") + gone[i];
		if (gone.size() > 20) l += ", ... (" + std::to_string(gone.size() - 20) + " more)";
		event("info", "{\"text\":" + jsonm::quote(p + ": " + std::to_string(gone.size()) + " file(s) older than prune = " + hfsync::fmt_dur(double(c.prune_s)) +
		                                         " (.signum-sync) deleted here, and at " + p + " with the next sync: " + l + " (listed in " + p + "/" + hfsync::PRUNE_STATUS + ")") + "}");
	}
	// Look at a folder now (no session for it): scan, check, report. Its scan cache is kept (state.json).
	void check_folder(const std::string &p)
	{
		if (sess_ && checks_ && p == sess_peer_) { event("checks", checks_->report_json(p)); return; }   // as the running sync saw it
		if (std::unique_ptr<hfsync::Checks> pc = make_checks(p, 0); pc->prune_s > 0) prune_peer(p, *pc);
		std::unique_ptr<hfsync::Checks> c = make_checks(p, 0);
		hfsync::State st(root + "/.hf-sync/" + p, p);
		hfsync::Folder f(root + "/" + p, ignore_for(*c));
		auto local = f.scan(&st.scan_cache);
		c->evaluate(local, st.live_base(), f.skipped);
		if (c->auto_copies() > 0) { local = f.scan(&st.scan_cache); c->evaluate(local, st.live_base(), f.skipped); }   // (policy auto: the copies are files too)
		c->save();
		st.save();
		event("checks", c->report_json(p));
		announce(p, *c);
	}
	std::vector<std::string> peers() const
	{
		std::vector<std::string> v;
		DIR *d = ::opendir(root.c_str());
		if (!d) return v;
		for (dirent *e; (e = ::readdir(d));) {
			if (!hfsync::is_peer_dir_name(e->d_name)) continue;
			struct stat st;
			if (::stat((root + "/" + e->d_name).c_str(), &st) == 0 && S_ISDIR(st.st_mode)) v.push_back(e->d_name);
		}
		::closedir(d);
		std::sort(v.begin(), v.end());
		return v;
	}
	static bool good_peer(const std::string &p) { return !p.empty() && p.size() <= 16 && p[0] != '.' && p.find('/') == std::string::npos && !hfsync::layout::is_local_name(p); }

	// The folder layout (layout.hpp, docs/md/sync.md "Folder layout"): at start, the files of the old places moved to
	// the new ones (each move logged in ROOT/.hf-sync/layout.log and told the GUI), then every mandatory folder made.
	void layout_startup()
	{
		if (root.empty()) return;
		hfsync::layout::ensure_root(root);
		const std::vector<std::string> moved = hfsync::layout::migrate(root);
		if (!moved.empty()) {
			std::string s;
			for (size_t i = 0; i < moved.size() && i < 6; i++) s += (i ? "; " : "") + moved[i];
			if (moved.size() > 6) s += "; and " + std::to_string(moved.size() - 6) + " more (all in .hf-sync/layout.log)";
			event("info", "{\"text\":" + jsonm::quote("folder layout " + std::to_string(hfsync::layout::VERSION) + ": " + std::to_string(moved.size()) +
			                                          (moved.size() == 1 ? " file moved to its new place: " : " files moved to their new places: ") + s) + "}");
			std::fprintf(stderr, "sync: folder layout: %zu file(s) moved (see %s/.hf-sync/layout.log)\n", moved.size(), root.c_str());
		}
		ensure_layout();
	}
	// the mandatory folders: the root's, and every peer folder's ("" = all), made again if one is missing
	void ensure_layout(const std::string &peer = "")
	{
		if (root.empty()) return;
		std::vector<std::string> made, problems;
		if (peer.empty()) {
			hfsync::layout::ensure_root(root, &made, &problems);
			for (const std::string &p : peers()) hfsync::layout::ensure_peer(root, p, &made, &problems);
		} else if (good_peer(peer)) hfsync::layout::ensure_peer(root, peer, &made, &problems);
		for (const std::string &x : problems)
			if (layout_told_.insert(x).second) event("info", "{\"text\":" + jsonm::quote("folder layout: " + x + " (the name is reserved for a folder)") + "}");
	}
	std::set<std::string> layout_told_;  // the layout problems already told (once each)
	std::string maps_json_;              // what maps/network.json holds now

	void loop()
	{
		// normal priority, never the audio loop's SCHED_FIFO (inherited when started from a real-time thread)
		{ sched_param sp{}; pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp); }
		std::deque<Cmd> cmds;
		next_check_ = hfsync::now_s() + 20;   // the first look at the folders shortly after the start
		layout_startup();
		for (;;) {
			{
				std::unique_lock<std::mutex> g(in_m_);
				// a session ticks every 20 ms (its sender, its progress); with none, wait for a command (or the next look)
				if (in_.empty() && run_) {
					if (sess_) cv_.wait_for(g, std::chrono::milliseconds(20));
					else cv_.wait_for(g, std::chrono::seconds(5), [this] { return !in_.empty() || !run_; });
				}
				if (!run_) break;
				cmds.swap(in_);
			}
			for (Cmd &c : cmds) run(c);
			cmds.clear();
			if (upd_) upd_->collect();   // a software update's install finished: said now, not at the next bundle pass
			if (forms_ && forms_->wl_collect()) event("forms", forms_->list_json());   // Update Forms finished: its forms are in the library
			if (sess_) {
				sess_->tick(hfsync::now_s());
				if (sess_->done() && !done_sent_) { done_sent_ = true; pend_.push_back(Out{DONE, gen_, "", "", 0}); }
			} else {
				if (hfsync::now_s() >= next_bundles_) bundle_pass("");   // every minute: files dropped in to/<CALL>/, expiry, resends
				if (hfsync::now_s() >= next_check_) {
					// every 10 minutes: the layout's folders made again where one is missing (layout.hpp), and what is held
					// or waiting in each folder (a photo dropped in is reported before any sync)
					ensure_layout();
					for (const std::string &p : peers()) check_folder(p);
					next_check_ = hfsync::now_s() + 600;
				}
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
			ensure_layout(p);                        // and its mandatory folders (layout.hpp), before the scan
			if (!mycall.empty()) this->mycall = mycall;
			bundle_pass(mycall);                     // bundles queued for this peer go in this sync
			checks_ = make_checks(p, c.rate);
			prune_peer(p, *checks_);                 // (.signum-sync prune = N: what is too old goes before the scan)
			sess_peer_ = p;
			hfsync::SyncOptions o = opts;
			o.ignore = ignore_for(*checks_);         // the folder's ignore rules: the scan's, and the HELLO's (the peer's plan too)
			if (SIGNUM_KNOB("SIGNUM_SYNC_NO_COMPACT")) o.compact = false;   // (compact.hpp: offered unless this is set)
			if (SIGNUM_KNOB("SIGNUM_SYNC_NO_LAYOUT")) o.layout = 0;         // (layout.hpp: offered unless this is set)
			folder_.reset(new hfsync::Folder(root + "/" + p, o.ignore));
			fstate_.reset(new hfsync::State(root + "/.hf-sync/" + p, p));
			if (checks_->eff_policy() == "auto") {   // radio copies first, so this sync offers them
				checks_->evaluate(folder_->scan(&fstate_->scan_cache), fstate_->live_base(), folder_->skipped);
				checks_->auto_copies();
			}
			cache_.reset(new hfsync::Cache(root + "/.hf-sync/" + p + "/cache"));
			const unsigned gen = gen_;
			sess_.reset(new hfsync::SyncSession(role, mycall, p, *folder_, *fstate_, *cache_, o,
			                                    [this, gen](const std::string &b) { pend_.push_back(Out{SEND, gen, b, "", 0}); },
			                                    [this, gen, p](const std::string &kind, const std::string &json) {
				                                    const std::string j = json.size() >= 2 && json[0] == '{' ? "{\"peer\":" + jsonm::quote(p) + "," + json.substr(1) : json;
				                                    pend_.push_back(Out{EVENT, gen, kind, j, 0});
			                                    }));
			sess_->set_checks(checks_.get());
			sess_->link_up(now);
			checks_->save();
			announce(p, *checks_);
			break;
		}
		case FEED: if (sess_ && c.gen == gen_) sess_->feed(c.a, now); break;
		case TXP: if (sess_ && c.gen == gen_) sess_->set_tx_pending(c.pending, c.handed); break;
		// (a tick first: what the last bytes settled, e.g. the peer's BYE that came with the end of the link, counts)
		case LINK_DOWN: if (sess_ && c.gen == gen_) { sess_->tick(now); sess_->link_down(now); } break;
		case END: if (c.gen == gen_) end(); break;
		case MKDIR:
			hfsync::Folder::mkpath(c.a);
			if (c.a.compare(0, root.size() + 1, root + "/") == 0) ensure_layout(c.a.substr(root.size() + 1));
			break;
		case FOLDERS: pend_.push_back(Out{REPLY, 0, folders_json(root), "", c.id}); break;
		case CHECKS:
			if (c.a.empty()) { for (const std::string &p : peers()) check_folder(p); }
			else if (good_peer(c.a)) check_folder(c.a);
			break;
		case ACTION: {
			jsonm::Value v;
			std::string err, res;
			const bool parsed = jsonm::parse(c.b, v) && v.kind == jsonm::Value::OBJ;
			if (!good_peer(c.a)) err = "no such folder";
			else if (!parsed) err = "bad action";
			else if (sess_ && checks_ && c.a == sess_peer_) {
				// a sync with this station runs: the decision is kept and applies from the next sync
				err = checks_->action(v);
				res = checks_->last_result;
				if (err.empty()) { checks_->save(); event("info", "{\"peer\":" + jsonm::quote(c.a) + ",\"text\":\"your decision applies from the next sync with " + c.a + "\"}"); }
			} else {
				std::unique_ptr<hfsync::Checks> k = make_checks(c.a, 0);
				hfsync::State st(root + "/.hf-sync/" + c.a, c.a);
				hfsync::Folder f(root + "/" + c.a, ignore_for(*k));
				const auto local = f.scan(&st.scan_cache);
				k->evaluate(local, st.live_base(), f.skipped);   // the files as they are now (a decision is for this version)
				err = k->action(v);
				res = k->last_result;
				if (err.empty()) k->save();
			}
			event("action", "{\"peer\":" + jsonm::quote(c.a) + ",\"ok\":" + (err.empty() ? "true" : "false") + ",\"error\":" + jsonm::quote(err) + ",\"request\":" + (parsed ? c.b : std::string("null")) + ",\"result\":" + (res.empty() ? std::string("null") : res) + "}");
			if (good_peer(c.a)) check_folder(c.a);
			break;
		}
		case LIMITS: {
			hfsync::LimitsStore ls(root + "/.hf-sync/limits.json");
			std::string err;
			if (!c.b.empty()) {
				jsonm::Value v;
				if (!jsonm::parse(c.b, v) || v.kind != jsonm::Value::OBJ) err = "bad limits";
				else err = ls.set(v.str("transport", "signum"), v);
			}
			event("limits", "{\"limits\":" + ls.json() + ",\"ok\":" + (err.empty() ? "true" : "false") + ",\"error\":" + jsonm::quote(err) + "}");
			if (!c.b.empty() && err.empty()) for (const std::string &p : peers()) check_folder(p);   // the new limits, at once
			break;
		}
		case BUNDLE: bundle_cmd(c.b); break;
		case NODE: node_cmd(c.b); break;
		case FORM: form_cmd(c.b); break;
		case ROUTE: route_cmd(c.b); break;
		case GW: gw_cmd(c.b); break;
		case UPD: upd_cmd(c.b); break;
		case CONTACT:
			if (good_peer(c.a)) hfsync::note_contact(root, c.a, c.b, c.c == "rf", c.handed, c.rate, c.pending != 0, double(::time(nullptr)));
			break;
		case RATE: {
			if (!good_peer(c.a) || !(c.rate > 0)) break;
			const double when = double(::time(nullptr));
			if (sess_ && checks_ && c.a == sess_peer_) { checks_->record_rate(c.rate, when); checks_->save(); }
			else { std::unique_ptr<hfsync::Checks> k = make_checks(c.a, 0); k->record_rate(c.rate, when); k->save(); }
			break;
		}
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


// The sync's side on the audio loop: the link (through the transport layer, src/transport/), calls, listening.
// Signum's own radio link (the core's) is the default and always there; a Hub (set by the front end) adds the
// other transports and picks one per call from the address book and what each has measured. The user never picks
// a transport; call()'s `pin` (the API's "transport") is for testing.
class SyncIface {
public:
	// The positions other stations' node records carry (nodes.md; the Soundings map, sched/stations.hpp), as of the
	// sync worker's last pass over the records. Our own record is left out.
	std::vector<hfsync::NodePos> node_positions() { return w_.positions(); }
	std::vector<std::string> post_offices() { return w_.post_offices(); }   // (postoffice.md: po_collect)
	// A station's watch plan as its valid record says it (nodes.md "The watch plan"; the Chat and Sync tabs' map
	// entry choice). node: the record it came from ("" = none held: the call exactly, else a node of that bare call).
	std::vector<hfsync::NodeWatch> watch_of(const std::string &call, std::string &node) { return w_.watch_of(call, node); }

	std::string root;                    // where the per-peer folders live
	std::string node_key;                // the node key's file ("": ROOT/.hf-sync/nodes/node.key)
	hfsync::SyncOptions opts;
	hfsync::GatewayOpts gw;              // the gateway services (--gw-spacewx, --gw-mail; gateway.hpp)
	hfsync::UpdatesOpts upd;             // software updates (--updates, --updates-installer; updates.hpp)
	std::string upd_test_root;           // --updates-pubkey in a TEST build only (64 hex)
	std::function<void(const std::string &kind, const std::string &json)> on_event;   // "state","progress","info","ended",...
	transport::Hub *hub = nullptr;       // the other transports (null: Signum's radio link only)
	std::vector<hfsync::NodeWatch> watch;   // --watch: the declared watch plan (nodes.md "The watch plan"; set before start)
	std::string area;                    // --area (routing.md "Areas and the backbone"; "" = the saved one, "-" = none)
	int backbone = -1;                   // --backbone on|off (-1: the saved setting)
	int emergency_power = -1;            // --emergency-power yes|no (-1: the saved setting)
	std::string station_kind;            // --station-kind (nodes.md "Fixed, portable, mobile"; "" = the saved one, "-" = none)

	~SyncIface() { stop(); }
	bool listening() const { return listen_; }   // sync calls are answered (--sync-listen, the Sync tab)

	bool start(Core &core, std::string &err)
	{
		core_ = &core;
		(void)err;
		if (!root.empty()) hfsync::Folder::mkpath(root);   // create the sync root so it exists and the user can find it
		w_.root = root;
		w_.node_key = node_key;
		if (hub) { w_.links.stats_path = hub->stats_path; w_.links.book_path = hub->book.path; w_.reach = &hub->reach; }
		w_.opts = opts;
		w_.gw_opts = gw;
		w_.upd_opts = upd;
		w_.upd_test_root = upd_test_root;
		w_.watch_fixed = watch;
		w_.area_fixed = area;
		w_.backbone_fixed = backbone;
		w_.kind_fixed = station_kind;
		w_.power_fixed = emergency_power;
		w_.mycall = core.mycall();
		w_.start();
		hf_.reset(new transport::CoreLink(core));      // (registers its on_rx listener, as sync did before)
		if (hub) hub->set_listen(listen_ || chat_listen_);
		return true;
	}

	void pump()
	{
		if (!core_) return;
		const double now = hfsync::now_s();
		adopt_incoming(now);
		transport::Link &LK = lk();
		const transport::Link::View L = LK.view();
		const int64_t handed_at_L = handed_;   // what of the session's bytes the link had when tx_pending was read

		// the worker's results first: the bytes it has to send, its events, its session's end
		take_results();
		measure(L, LK);

		if (L.state == transport::State::CONNECTED && last_ != transport::State::CONNECTED && !active_) {
			if (L.caller && !want_call_.empty()) {
				if (hub && route_i_ < routes_.size()) hub->note_call(want_call_, routes_[route_i_], true);
				if (link_for_ == "probe") probe_connected(LK, now);   // the connectivity probe: the PROBE goes out, no sync session
				else if (!link_for_.empty()) {   // a call placed for the chat or the keyboard link (call_link): theirs; no sync session
					emit("info", "{\"text\":" + jsonm::quote("linked with " + want_call_ + " over " + LK.info().transport + " for " + (link_for_ == "chat" ? "a chat" : "a keyboard link")) + "}");
					want_call_.clear();
					link_for_.clear();
					in_since_ = now;
				} else start_session("caller", want_call_);
			}
			// The answering side starts when the caller's sync HELLO arrives (below), not when the link comes up:
			// the link may be for a chat or a host interface, or a sync may be started on a link already up.
		}
		if (L.state != transport::State::CONNECTED) { probe_ = hfsync::Scanner{}; pre_.clear(); }
		std::string rx = LK.take_rx();
		if (cur_) hf_->take_rx();   // (the radio link's text while another transport has the sync: not ours)
		if (cur_ && !rx.empty()) rx = probe_rx(L, rx, now);   // a probe's ACK, or a probe asking us: not the sync's or the chat's
		probe_tick(L, now);
		if (cur_ && !rx.empty() && on_link_rx) on_link_rx(cur_.get(), rx);   // the chat reads the same stream (the radio link's it reads itself)
		if (!rx.empty()) sess_rx_ += int64_t(rx.size());
		bool released = false;
		if (L.state == transport::State::STANDBY && last_ != transport::State::STANDBY) {
			if (active_) {
				// what came with the end of the link goes to the session before it hears of the end
				if (!rx.empty()) { SyncWorker::Cmd c{SyncWorker::FEED}; c.gen = gen_; c.a = std::move(rx); stage_.push_back(std::move(c)); rx.clear(); }
				cmd(SyncWorker::LINK_DOWN);
				end_session(LK.is_core() ? !done_ : (!LK.why().empty() && LK.why() != "aborted"));   // (the radio link gives no reason: lost = ended before the sync did)
			}
			else if (!want_call_.empty()) {
				const std::string why = LK.why();
				if (hub && route_i_ < routes_.size()) hub->note_call(want_call_, routes_[route_i_], false);
				if (cur_) { cur_.reset(); released = true; }
				if (pr_.on && link_for_ == "probe" && route_i_ < routes_.size()) pr_.tried += routes_[route_i_].kind + ": " + (why.empty() ? std::string("no answer") : why) + "; ";
				if (next_route(why.empty() ? std::string("no link") : why)) { last_ = lk().view().state; maybe_post_state(); return; }
				if (pr_.on && link_for_ == "probe") { probe_finish(false, pr_.why.empty() ? pr_.tried : pr_.why); released = true; }
			}
			want_call_.clear();
			link_for_.clear();
			if (cur_) { cur_.reset(); released = true; }
		}
		last_ = released ? hf_->view().state : L.state;
		if (released) { flush(); maybe_post_state(); return; }

		if (!active_ && listen_ && L.state == transport::State::CONNECTED && !rx.empty()) {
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
		// a link of another transport that came to us and never asked for a sync: end it
		// (or for a chat: one running on it keeps it, others_busy)
		if (cur_ && !active_ && want_call_.empty() && L.state == transport::State::CONNECTED && now - in_since_ > 120 && !(others_busy && others_busy())) {
			emit("info", "{\"text\":" + jsonm::quote("the " + cur_->info().transport + " link with " + L.remote + " carried no sync or chat in 2 minutes: ended") + "}");
			cur_->disconnect();
			in_since_ = now;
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
				if (others_busy && others_busy()) end_session(false);   // a chat shares the link (radio or another transport): leave it up
				else if (L.state == transport::State::CONNECTED && !(cur_ && disc_asked_)) { disc_asked_ = true; LK.disconnect(); }
			}
		}
		if (w_.try_put(stage_, wake_)) wake_ = false;
		maybe_post_state();
		if (training::on()) training_tick(now);
		else lan_tick(now);
	}

	void stop() { w_.stop(); }

	// Training mode (docs/md/training.md): the network moves traffic by itself, as a station with a schedule would.
	// Each neighbour in the address book is called when something is queued for it (within seconds), and otherwise
	// every poll interval (15 minutes at real speed, divided by the speed dial; 20 s at instant), so what others
	// hold for this station comes in too. A call that fails waits a little (a random back-off: two stations that
	// call each other at once both fail, and must not do it again in step).
	double training_poll_s() const
	{
		const double f = training::mode().factor;
		return f > 0 ? std::max(20.0, 900.0 / f) : 20.0;
	}
	std::string training_json() const
	{
		std::string j = "[";
		bool first = true;
		const double now = hfsync::now_s();
		for (const auto &kv : tr_next_) { j += (first ? "" : ",") + std::string("{\"peer\":") + jsonm::quote(kv.first) + ",\"next_s\":" + std::to_string(int(std::max(0.0, kv.second - now))) + "}"; first = false; }
		return j + "]";
	}

	// the letters of this station's map entry (f p m, e = emergency power: nodes.md): the beacon's fl field (beacon.hpp)
	std::string node_kd() { return w_.kd(); }

private:
	// LAN links (docs/md/transports.md "Signum instances over a LAN, WAN or VPN", Hub::lan_sync): a station whose best
	// way is a LAN link is synced with by itself, as training does with every neighbour: within seconds when something
	// is queued for it (a bundle passed on: N0BBB-1 to N0BBB-2), and every poll otherwise. Never while a link or a
	// sync is up or being set up, nor when not listening (the operator stopped the station's syncs).
	std::map<std::string, double> lan_next_, lan_called_;
	double lan_look_ = 0;
	void lan_tick(double now)
	{
		if (!hub || !hub->lan_sync || !core_ || now < lan_look_) return;
		lan_look_ = now + 2;
		if (active_ || cur_ || !want_call_.empty() || !listen_ || hf_->view().state != transport::State::STANDBY) return;
		const std::string me = up(core_->mycall());
		std::set<std::string> cand;
		for (const auto &a : hub->book.entries) if (a.kind == "lan") cand.insert(a.call);
		for (const auto &kv : hub->reach.peers()) if (!kv.second.l.empty()) cand.insert(up(kv.first));
		cand.erase(me);
		std::string pick;
		double pick_t = 0;
		for (const std::string &p : cand) {
			const std::vector<transport::Hub::Route> rs = hub->routes(p, "");
			if (rs.empty() || rs.front().kind != "lan") { lan_next_.erase(p); continue; }   // (not reached over a LAN: the schedule's, or by hand)
			// the first poll: within a poll interval of the start (spread, so two stations do not always call at once)
			if (!lan_next_.count(p)) lan_next_[p] = now + hub->lan_poll_s * (0.5 + 0.5 * double(std::hash<std::string>()(me + p) % 1000) / 1000.0);
			bool queued = false;
			if (DIR *d = ::opendir((root + "/" + p + "/.signum/out/" + me).c_str())) {
				for (dirent *e; (e = ::readdir(d));) if (e->d_name[0] != '.') { queued = true; break; }
				::closedir(d);
			}
			double due = lan_next_[p];
			if (queued) due = std::min(due, (lan_called_.count(p) ? lan_called_[p] + 10 : now));
			if (due <= now && (pick.empty() || due < pick_t)) { pick = p; pick_t = due; }
		}
		if (pick.empty()) return;
		const std::string why = call(pick, "lan");   // (the LAN ways only: an automatic sync never falls back to a radio)
		lan_called_[pick] = now;
		lan_next_[pick] = now + (why.empty() ? hub->lan_poll_s : 30);
		if (!why.empty()) emit("info", "{\"text\":" + jsonm::quote("the automatic sync with " + pick + " over the LAN did not start: " + why) + "}");
	}
	std::map<std::string, double> tr_next_;   // peer -> the next poll (now_s)
	std::map<std::string, double> tr_called_; // peer -> the last automatic call
	double tr_look_ = 0;
	unsigned tr_rand_ = 0;
	void training_tick(double now)
	{
		if (!hub || now < tr_look_) return;
		tr_look_ = now + 2;
		if (!tr_rand_) tr_rand_ = unsigned(std::hash<std::string>()(core_->mycall())) | 1u;
		auto jitter = [this](double lo, double hi) { tr_rand_ = tr_rand_ * 1103515245u + 12345u; return lo + (hi - lo) * double((tr_rand_ >> 8) & 0xFFFF) / 65535.0; };
		std::set<std::string> peers;
		for (const auto &a : hub->book.entries) peers.insert(a.call);
		for (const std::string &p : peers) if (!tr_next_.count(p)) tr_next_[p] = now + jitter(3, 3 + training_poll_s() / 2);
		for (auto it = tr_next_.begin(); it != tr_next_.end();) it = peers.count(it->first) ? std::next(it) : tr_next_.erase(it);
		if (active_ || cur_ || !want_call_.empty() || !listen_) return;
		for (auto &a : hub->adapters) if (auto *s = dynamic_cast<transport::SimAdapter *>(a.get())) if (s->dark) return;   // (the instructor's "dark")
		const std::string me = up(core_->mycall());
		std::string pick;
		for (auto &kv : tr_next_) {
			// queued for it: soon (a short random wait, so the two ends of a busy link do not always call at once)
			bool queued = false;
			if (DIR *d = ::opendir((root + "/" + kv.first + "/.signum/out/" + me).c_str())) {
				for (dirent *e; (e = ::readdir(d));) if (e->d_name[0] != '.') { queued = true; break; }
				::closedir(d);
			}
			const double earliest = tr_called_.count(kv.first) ? tr_called_[kv.first] + std::max(10.0, training_poll_s() / 4) : 0;
			if (queued && kv.second > now + 8) kv.second = std::max(now + jitter(1, 8), earliest);
			if (kv.second <= now && (pick.empty() || kv.second < tr_next_[pick])) pick = kv.first;
		}
		if (pick.empty()) return;
		const std::string why = call(pick);
		tr_called_[pick] = now;
		tr_next_[pick] = now + (why.empty() ? training_poll_s() * jitter(0.8, 1.2) : jitter(5, 15));
		if (!why.empty()) emit("info", "{\"text\":" + jsonm::quote("TRAINING: the automatic sync with " + pick + " did not start: " + why) + "}");
	}

public:

	// ---- driven by the GUI / WebSocket ----

	// pin: only this transport ("signum", "internet", "rf-ip", "ax25"; "" = the Hub chooses). For testing.
	// user: the operator's call from the Sync tab (the station's pick counts: Hub::routes); every automatic sync false.
	std::string call(const std::string &peer, const std::string &pin = "", bool user = false)
	{
		if (!core_) return "sync not started";
		const transport::Link::View L = hf_->view();
		if (active_) return "a sync is already running";
		const std::string p = up(peer);
		if (cur_ && link_taken && link_taken(cur_.get())) return "a keyboard link is up over " + cur_->info().transport + ": end it first to sync";
		if (cur_ && want_call_.empty() && cur_->view().state == transport::State::CONNECTED && (pin.empty() || pin == cur_->info().transport)) {
			// another transport's link is up already (a chat's): sync over it, no new call
			const std::string r = up(cur_->view().remote);
			if (!r.empty() && !p.empty() && transport::base_call(r) != transport::base_call(p)) return "linked with " + r + " over " + cur_->info().transport + ": end that link first to sync with " + p;
			if (r.empty() && p.empty()) return "no call sign";
			routes_.clear();
			route_i_ = size_t(-1);
			start_session("caller", r.empty() ? p : r);
			emit("info", "{\"text\":" + jsonm::quote("syncing with " + (r.empty() ? p : r) + " over the " + cur_->info().transport + " link that is up") + "}");
			flush();
			return "";
		}
		if (cur_ || !want_call_.empty()) return "a link is being set up or is up on another transport";
		if (L.state == transport::State::CALLING) return "a link is being set up";
		if (p.empty()) return "no call sign";
		if (L.state == transport::State::CONNECTED && (pin.empty() || pin == "signum") && !(hub && hub->forced_external())) {
			// a link is up already (a chat, or a sync that ended): sync over it, no new call
			const std::string r = up(L.remote);
			if (!r.empty() && r != p) return "linked with " + r + ": end that link first to sync with " + p;
			routes_.clear();
			route_i_ = size_t(-1);
			start_session("caller", r.empty() ? p : r);   // (makes the peer's folder)
			emit("info", "{\"text\":\"syncing with " + p + " over the link that is up\"}");
			flush();
			return "";
		}
		if (hub) routes_ = hub->routes(p, pin, user);
		else { routes_.clear(); if (pin.empty() || pin == "signum") { transport::Hub::Route r; r.kind = "signum"; routes_.push_back(r); } }
		if (routes_.empty()) return no_route(p, pin, user);
		map_pick(p, user);
		route_i_ = size_t(-1);
		last_route_err_.clear();
		want_call_ = p;
		link_for_.clear();
		{ SyncWorker::Cmd c{SyncWorker::MKDIR}; c.a = root + "/" + p; stage_.push_back(std::move(c)); wake_ = true; }   // the folder we keep in sync with p — ready for files now
		if (!next_route("")) { const std::string w = last_route_err_; want_call_.clear(); flush(); maybe_post_state(); return w.empty() ? "cannot call " + p : w; }
		flush();
		return "";
	}

	// ---- the other applications' links over the other transports (chat: src/chat/chat_iface.hpp; the keyboard
	// link: src/transport/kbd_link.hpp) ----
	// The sync is the one owner of the other transports' link (one at a time, as the radio link): their calls are
	// placed here, chosen exactly as a sync's (Hub::routes: the address book, the measurements, --use-modem).
	// "" and radio = true: the best way is Signum's own radio link (the caller calls it itself, as before); "" and
	// radio = false: calling over another transport (the link shows in ext_link()); else why not.
	// purpose: "chat" or "keyboard" (for the messages and calling_for()).
	// (a chat is always the operator's call, from the Chat tab: the station's pick counts; the keyboard link's does not)
	std::string call_for_chat(const std::string &peer, bool &radio) { return call_link(peer, "chat", radio, true); }
	std::string call_link(const std::string &peer, const std::string &purpose, bool &radio, bool user = false)
	{
		radio = false;
		const std::string p = up(peer);
		if (!core_ || !hub) { radio = true; return ""; }
		if (p.empty()) return "no call sign";
		const std::vector<transport::Hub::Route> rs = hub->routes(p, "", user);
		if (rs.empty()) return no_route(p, "", user);
		map_pick(p, user);
		if (!rs.front().ad) { map_note(rs.front()); radio = true; return ""; }   // (Signum's own link: whatever the other transports are doing, as before)
		if (cur_ || !want_call_.empty()) return "a link is being set up or is up on another transport";
		if (active_) return "a sync is running on Signum's radio link";
		routes_ = rs;
		route_i_ = size_t(-1);
		last_route_err_.clear();
		want_call_ = p;
		link_for_ = purpose;
		if (!next_route("")) { const std::string w = last_route_err_; want_call_.clear(); link_for_.clear(); flush(); maybe_post_state(); return w.empty() ? "cannot call " + p : w; }
		flush();
		return "";
	}
	bool calling_for(const std::string &purpose) const { return link_for_ == purpose && !want_call_.empty(); }   // still calling for it (on any route)
	bool chat_calling() const { return calling_for("chat"); }
	void cancel_chat_call() { cancel_link_call("chat"); }
	void cancel_link_call(const std::string &purpose)
	{
		if (!calling_for(purpose)) return;
		if (cur_) cur_->abort();
		else if (hf_->view().state != transport::State::STANDBY) hf_->disconnect();
		routes_.clear();
		want_call_.clear();
		link_for_.clear();
	}
	// the other transport's link now (calling or up; null: none, the radio link is the one)
	std::shared_ptr<transport::Link> ext_link() const { return cur_; }
	// every chunk received on it (the sync reads it; the chat reads the same stream: set by the front end)
	std::function<void(const transport::Link *, const std::string &)> on_link_rx;
	std::function<bool(const transport::Link *)> link_taken;   // that link carries what no sync may join (the keyboard link)
	// ---- connectivity probes (docs/md/sounding.md "Probes over external modems and IP") ----
	// A probe of `peer` over the external transport `transport` (a schedule's name: vara-fm, ax25-1200, robust-packet,
	// tcp, ...): the call is placed through the Hub over the first way that transport has for the peer, a PROBE goes
	// over the link, the far Signum answers PROBE-ACK, the link is closed. "" or why it cannot start; the outcome
	// (pass or fail, with the reason and what the link reported) comes to on_probe. A station that answers a probe
	// reports it too (inbound). The probe is the modem's own connect: nothing else is sent, nothing keys by itself.
	std::function<void(const transport::probe::Result &)> on_probe;
	std::string probe_call(const std::string &peer, const std::string &tr)
	{
		if (!core_) return "sync not started";
		if (!hub) return "no transports are set up (a probe needs an external modem or TCP)";
		const std::string p = up(peer);
		if (p.empty()) return "no call sign";
		const std::vector<std::string> &kinds = sched::transport_kinds(tr);
		if (kinds.empty()) return "transport " + tr + " is not an external modem or TCP";
		if (link_busy()) return "busy: a link or a sync is in progress";
		std::vector<transport::Hub::Route> ours;
		for (const auto &r : hub->routes(p, ""))
			if (r.ad && std::find(kinds.begin(), kinds.end(), r.kind) != kinds.end()) ours.push_back(r);
		if (ours.empty()) {
			const std::string w = hub->forced_why();
			return !w.empty() ? w : "no " + tr + " way to " + p + " (the address book or its node record, and a " + tr + " modem set up here)";
		}
		pr_ = ProbeRun{};
		pr_.on = true;
		pr_.peer = p;
		pr_.transport = tr;
		pr_.t_start = transport::mono_now();
		routes_ = ours;
		route_i_ = size_t(-1);
		last_route_err_.clear();
		want_call_ = p;
		link_for_ = "probe";
		if (!next_route("")) {
			const std::string w = pr_.tried.empty() ? last_route_err_ : pr_.tried;
			pr_ = ProbeRun{};
			want_call_.clear();
			link_for_.clear();
			flush();
			maybe_post_state();
			return w.empty() ? "cannot call " + p : w;
		}
		flush();
		return "";
	}
	bool probing() const { return pr_.on; }
	void cancel_probe() { if (pr_.on) { pr_.why = "cancelled"; probe_finish(false, "cancelled"); } }
	// a link or a sync is in progress on any transport (the scheduler waits for it)
	bool link_busy() const { return active_ || cur_ || !want_call_.empty() || pr_.on || (hf_ && hf_->view().state != transport::State::STANDBY); }
	// the stations the address book has a way for over `tr` (a probe of "every station")
	std::vector<std::string> probe_peers(const std::string &tr) const
	{
		std::vector<std::string> v;
		if (!hub) return v;
		const std::vector<std::string> &kinds = sched::transport_kinds(tr);
		for (const auto &a : hub->book.entries)
			if (std::find(kinds.begin(), kinds.end(), a.kind) != kinds.end() && std::find(v.begin(), v.end(), a.call) == v.end()) v.push_back(a.call);
		return v;
	}
	// the frequency the declared watch plan (--watch) gives `tr` now (kHz, 0: none declared): where an external modem on
	// its own radio is, as far as this station knows
	double declared_khz(const std::string &tr, int64_t unix_now) const
	{
		const std::vector<std::string> &kinds = sched::transport_kinds(tr);
		const int64_t day = unix_now / 86400;
		const int min = int(unix_now % 86400 / 60);
		for (const hfsync::NodeWatch &w : watch) {
			bool same = w.tr == tr || std::find(kinds.begin(), kinds.end(), w.tr) != kinds.end();
			for (const std::string &k : sched::transport_kinds(w.tr)) same = same || std::find(kinds.begin(), kinds.end(), k) != kinds.end();
			if (!same || w.khz <= 0) continue;
			const bool in = w.from <= w.to ? (min >= w.from && min < w.to) : (min >= w.from || min < w.to);
			const bool days = w.date >= 0 ? w.date == day : (w.mask >> sched::weekday(day)) & 1u;
			if (in && days) return w.khz;
		}
		return 0;
	}

	// the chat listens too: the other transports answer calls when either does
	void set_chat_listen(bool on) { chat_listen_ = on; if (hub && core_) hub->set_listen(listen_ || chat_listen_); }
	bool on_ext() const { return bool(cur_); }
	bool active_on(bool ext) const { return active_ && bool(cur_) == ext; }

	void set_listen(bool on)
	{
		listen_ = on;
		if (hub) hub->set_listen(on || chat_listen_);
		emit("info", on ? "{\"text\":\"listening for sync calls\"}" : "{\"text\":\"not listening for sync calls\"}");
		if (core_) maybe_post_state();
	}

	// hard: on another transport, cut the link at once; else the modem's own orderly disconnect (the panel's Disconnect,
	// first press). The Sync tab's Stop cuts at once, as before (an orderly end would first deliver everything queued).
	void stop_sync(bool hard = true)
	{
		if (others_busy && others_busy()) {   // a chat shares the link (radio or another transport): end the sync only, keep the link
			if (active_) { cmd(SyncWorker::LINK_DOWN); end_session(false); }
		} else if (cur_) {   // another transport
			if (active_) cmd(SyncWorker::LINK_DOWN);
			if (hard) cur_->abort(); else cur_->disconnect();
		} else {
			if (active_) cmd(SyncWorker::LINK_DOWN);
			if (core_ && hf_->view().state != transport::State::STANDBY) hf_->disconnect();
		}
		routes_.clear();
		want_call_.clear();
		link_for_.clear();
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

	// The checks (checks.hpp): look at a folder now ("" = every folder), the operator's decision on a file, the
	// limits (json "" = just report them). The answers come as events: "checks", "action", "limits", "held".
	void checks(const std::string &peer) { SyncWorker::Cmd c{SyncWorker::CHECKS}; c.a = up(peer); stage_.push_back(std::move(c)); wake_ = true; flush(); }
	void action(const std::string &peer, const std::string &json) { SyncWorker::Cmd c{SyncWorker::ACTION}; c.a = up(peer); c.b = json; stage_.push_back(std::move(c)); wake_ = true; flush(); }
	void limits(const std::string &json) { SyncWorker::Cmd c{SyncWorker::LIMITS}; c.b = json; stage_.push_back(std::move(c)); wake_ = true; flush(); }
	// The bundle layer (bundle.hpp): {"op":"list"|"send"|"route"|"labels"|"process",...}. Answers: events "bundles",
	// "bundle_result"; status changes come as "bundle" events by themselves.
	void bundle(const std::string &json) { SyncWorker::Cmd c{SyncWorker::BUNDLE}; c.b = json; stage_.push_back(std::move(c)); wake_ = true; flush(); }
	// Node records (nodes.hpp): {"op":"list"|"labels"|"trust"|"grant"|"grant_add"|"services"|"controlled"|"key"|"pos",...}.
	// Answers: events "nodes", "node_result"; changes come as "node" events by themselves.
	void node(const std::string &json) { SyncWorker::Cmd c{SyncWorker::NODE}; c.b = json; stage_.push_back(std::move(c)); wake_ = true; flush(); }
	// Forms (forms.hpp): {"op":"list"|"get"|"save"|"delete"|"send"|"fill"|"results"|"csv",...}. Answers: events "forms",
	// "form_def", "form_results", "form_csv", "form_result"; what arrives comes as "form" events by themselves.
	void form(const std::string &json) { SyncWorker::Cmd c{SyncWorker::FORM}; c.b = json; stage_.push_back(std::move(c)); wake_ = true; flush(); }
	// Routing (route.hpp): {"op":"table"|"partitions"|"explain"|"schedule",...}. Answers: events "route_table",
	// "route_partitions", "route_explain"; "route" events when a destination becomes reachable or not.
	void route(const std::string &json) { SyncWorker::Cmd c{SyncWorker::ROUTE}; c.b = json; stage_.push_back(std::move(c)); wake_ = true; flush(); }
	// Gateways (gateway.hpp): {"op":"spacewx"|"subscribe"|"mail_send"|"status",...}. Answers: events "spacewx",
	// "mail_result", "gateway"; bulletins and mail arriving come as "spacewx" and "mail" events by themselves.
	void gateway(const std::string &json) { SyncWorker::Cmd c{SyncWorker::GW}; c.b = json; stage_.push_back(std::move(c)); wake_ = true; flush(); }
	// Software updates (updates.hpp): {"op":"get"|"fetch"|"install"|"publish",...}: answered by an "updates" event
	void updates(const std::string &json) { SyncWorker::Cmd c{SyncWorker::UPD}; c.b = json; stage_.push_back(std::move(c)); wake_ = true; flush(); }

	// The other application on the same link (chat): whether it has a session now, and taking over the PDuplex
	// value to restore when this one ends first. Set by the front end. (Signum's radio link only: a sync on
	// another transport does not hold the radio link.)
	std::function<bool()> others_busy;
	std::function<void(int)> hand_pduplex;
	bool active() const { return active_ && !cur_; }
	void adopt_pduplex(int v) { saved_pduplex_ = v; }

	std::string state_json() const
	{
		const transport::Link::View L = hf_ ? (cur_ ? cur_->view() : hf_->view()) : transport::Link::View{};
		const bool busy = active_ || (!want_call_.empty() && link_for_.empty()) || cur_;
		const std::string via = busy && hf_ ? (cur_ ? cur_->info() : hf_->info()).json() : "null";
		const std::string trying = route_i_ < routes_.size() && !want_call_.empty() ? routes_[route_i_].kind : "";
		return "{\"syncing\":" + std::string(active_ ? "true" : "false") + ",\"peer\":" + jsonm::quote(active_ ? sess_peer_ : std::string()) +
		       ",\"listening\":" + (listen_ ? "true" : "false") + ",\"calling\":" + jsonm::quote(link_for_.empty() ? want_call_ : std::string()) + ",\"link\":" + std::to_string(int(L.state)) +
		       ",\"root\":" + jsonm::quote(root) + ",\"via\":" + via + ",\"trying\":" + jsonm::quote(trying) + ",\"last_via\":" + (last_via_.empty() ? "null" : last_via_) + "}";
	}

private:
	Core *core_ = nullptr;
	std::unique_ptr<transport::CoreLink> hf_;   // Signum's radio link
	std::shared_ptr<transport::Link> cur_;      // another transport's link, while it is called or used (null: the radio link)
	std::vector<transport::Hub::Route> routes_; // the ways to the peer being called, best first
	// A Chat or Sync tab call with the station's map entry pick (Hub::routes: its modem's routes are `picked`, the usual
	// ones follow): when the call moves on to a usual one, the tab is told (on_dest_note), once per call.
	std::string map_peer_, map_why_;
	bool map_noted_ = true;
	void map_pick(const std::string &p, bool user)
	{
		std::string from;
		if (user && hub) hub->modem_for(p, &from, true);
		map_noted_ = from != "map";   // (nothing to tell unless the map entry's modem is tried first)
		map_peer_ = p;
		map_why_.clear();
	}
	void map_note(const transport::Hub::Route &r)
	{
		if (map_noted_ || r.picked || !hub) return;
		map_noted_ = true;
		const transport::Hub::Pick *pk = hub->pick_of(map_peer_);
		const std::string um = pk ? pk->modem : std::string();
		const std::string what = pk && !pk->what.empty() ? pk->what : um;
		std::string K = r.kind;
		for (char &c : K) c = char(std::toupper((unsigned char)c));
		const std::string over = r.ad ? K + " (" + (r.addr.empty() ? r.ad->name() : r.addr) + ")" : std::string("Signum's own modem");
		const std::string t = map_peer_ + "'s map entry says " + what + ", " +
		                      (map_why_.empty() ? (um != "own" && !hub->adapter_named(um) ? std::string("not set up here") : std::string("no way to it")) : "it did not connect (" + map_why_ + ")") +
		                      ": calling over " + over + " instead";
		emit("info", "{\"text\":" + jsonm::quote(t) + "}");
		if (on_dest_note) on_dest_note(map_peer_, t);
	}
public:
	std::function<void(const std::string &peer, const std::string &text)> on_dest_note;   // (the front end: DestIface::note)
private:
	size_t route_i_ = size_t(-1);
	std::string last_route_err_, last_via_;
	double in_since_ = 0;
	SyncWorker w_;
	std::deque<SyncWorker::Cmd> stage_;  // commands for the worker not yet in its queue
	bool wake_ = false;                  // (one of them wants the worker now)
	std::deque<SyncWorker::Out> res_;    // its results, taken
	unsigned gen_ = 0;                   // the session now (each start_session a new one)
	bool active_ = false, done_ = false, disc_asked_ = false;
	int64_t handed_ = 0, last_handed_ = -1;   // this session's bytes given to the link
	int64_t sess_rx_ = 0;
	double sess_t0_ = 0;
	size_t last_pending_ = size_t(-1);
	long req_ = 0;
	std::map<long, std::function<void(const std::string &)>> replies_;
	std::string want_call_, sess_peer_, last_state_json_;
	int sess_route_ = -1;   // routes_ index of the call this session came from; -1: an incoming session
	bool listen_ = false;
	hfsync::Scanner probe_;              // on a link without a sync: looks for the other station's HELLO
	std::string pre_;                    // what arrived meanwhile (fed to the session it starts)
	int saved_pduplex_ = 0;
	transport::State last_ = transport::State::STANDBY;
	std::string link_for_;               // want_call_ is another application's call (call_link: "chat", "keyboard"): no sync session on its link
	bool chat_listen_ = false;           // the chat listens (the other transports answer calls for it too)
	// ---- connectivity probes: the caller's run (pr_), and answering a probe asked of us ----
	struct ProbeRun {
		bool on = false, sent = false, got_ack = false;
		std::string peer, transport, kind, via, why, tried;
		uint32_t nonce = 0;
		double t_start = 0, t_up = 0, t_sent = 0, t_ack = 0, grace_until = 0;
		transport::probe::Reader rd;
		transport::probe::Extras ex;
		bool peer_snr_ok = false;
		int peer_snr = 0;
	} pr_;
	static constexpr double kProbeCallMaxS = 240, kProbeAckS = 45, kProbeGraceS = 3;
	transport::probe::Reader in_rd_;     // an incoming link's first bytes: a probe, or another protocol's
	const transport::Link *in_for_ = nullptr;
	bool in_acked_ = false;
	double in_ack_t_ = 0;

	transport::Adapter *adapter_of(const transport::Link *l) const
	{
		if (!hub || !l) return nullptr;
		for (auto &a : hub->adapters) if (a->panel_link().get() == l) return a.get();
		return nullptr;
	}
	transport::probe::Extras link_extras(const transport::Link *l) const
	{
		transport::probe::Extras e;
		if (transport::Adapter *a = adapter_of(l)) { transport::ModemPanel p; a->panel(p, transport::mono_now()); e = transport::probe::extras_from_panel(p); }
		return e;
	}
	static uint32_t probe_nonce()
	{
		static uint32_t n = 0;
		if (!n) n = uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()) ^ (uint32_t(::getpid()) << 16);
		n = n * 1664525u + 1013904223u;
		return n ? n : 1;
	}
	// the link is up for our probe: send the PROBE
	void probe_connected(transport::Link &LK, double now)
	{
		const double t = transport::mono_now();
		pr_.t_up = t;
		const transport::Info inf = LK.info();
		if (pr_.kind.empty()) pr_.kind = inf.transport;
		pr_.via = inf.channel;
		pr_.nonce = probe_nonce();
		transport::probe::Frame f;
		f.nonce = pr_.nonce;
		f.call = core_->mycall();
		LK.send(transport::probe::encode(f));
		pr_.t_sent = transport::mono_now();
		pr_.sent = true;
		want_call_.clear();    // (the link is the probe's now: no sync session, no other route)
		link_for_.clear();
		routes_.clear();
		in_since_ = now;
		emit("info", "{\"text\":" + jsonm::quote("probe: connected to " + pr_.peer + " over " + pr_.kind + ", PROBE sent") + "}");
	}
	// what the link brought, before the sync and the chat see it: the ACK of our PROBE, or a PROBE asking us.
	// Returns what is left for the others.
	std::string probe_rx(const transport::Link::View &L, const std::string &rx, double now)
	{
		if (pr_.on && pr_.sent) {
			for (const transport::probe::Frame &f : pr_.rd.feed(rx).frames)
				if (f.ack && f.nonce == pr_.nonce && !pr_.got_ack) {
					pr_.got_ack = true;
					pr_.t_ack = transport::mono_now();
					pr_.peer_snr_ok = f.snr_ok;
					pr_.peer_snr = f.snr;
					pr_.ex = link_extras(cur_.get());
					const bool vara_like = pr_.kind.compare(0, 5, "vara-") == 0 || pr_.kind == "ardop";
					pr_.grace_until = pr_.ex.snr_ok || !vara_like ? 0 : transport::mono_now() + kProbeGraceS;   // those modems send their S/N a moment later
				}
			return "";
		}
		if (!cur_ || active_ || pr_.on || !want_call_.empty() || L.state != transport::State::CONNECTED) return rx;
		if (link_taken && link_taken(cur_.get())) return rx;
		if (in_for_ != cur_.get()) { in_for_ = cur_.get(); in_rd_.reset(); in_acked_ = false; }
		transport::probe::Reader::Out o = in_rd_.feed(rx);
		for (const transport::probe::Frame &f : o.frames) {
			if (f.ack || in_acked_) continue;
			const transport::Info inf = cur_->info();
			transport::probe::Result r;
			r.inbound = true;
			r.kind = inf.transport;
			r.via = inf.channel;
			r.t = int64_t(std::time(nullptr));
			r.peer = !L.remote.empty() ? up(L.remote) : up(f.call);   // the far call as the transport knows it, else as it says
			r.ex = link_extras(cur_.get());
			if (f.ver != transport::probe::kVersion) {
				r.ok = false;
				r.reason = "PROBE version " + std::to_string(f.ver) + " (this station reads " + std::to_string(transport::probe::kVersion) + "): not answered";
			} else {
				transport::probe::Frame a;
				a.ack = true;
				a.nonce = f.nonce;
				a.call = core_->mycall();
				a.snr_ok = r.ex.snr_ok;
				a.snr = int(std::lround(r.ex.snr));
				cur_->send(transport::probe::encode(a));
				r.ok = true;
				in_acked_ = true;
				in_ack_t_ = now;
			}
			emit("info", "{\"text\":" + jsonm::quote("probe from " + r.peer + " over " + r.kind + (r.ok ? ": answered" : ": " + r.reason)) + "}");
			emit("probe", r.json());
			if (on_probe) on_probe(r);
		}
		return o.other;
	}
	// every pump: the probe's timeouts and ends
	void probe_tick(const transport::Link::View &L, double now)
	{
		if (in_acked_ && cur_ && now - in_ack_t_ > 20) { cur_->disconnect(); in_acked_ = false; }   // the caller closes it; this is the backstop
		if (!cur_) { in_for_ = nullptr; in_acked_ = false; }
		if (!pr_.on) return;
		const double t = transport::mono_now();
		if (!pr_.sent) {   // still calling
			if (t - pr_.t_start > kProbeCallMaxS && cur_ && L.state == transport::State::CALLING) {
				pr_.why = "no answer from " + pr_.peer + " in " + std::to_string(int(kProbeCallMaxS)) + " s";
				pr_.tried += pr_.kind + ": " + pr_.why + "; ";
				if (hub && route_i_ < routes_.size()) hub->note_call(want_call_, routes_[route_i_], false);
				routes_.clear();   // no other way: the call's end finishes the probe
				cur_->abort();
			}
			return;
		}
		if (pr_.got_ack) {
			if (!pr_.ex.snr_ok && t < pr_.grace_until) {   // the modem's S/N, which it sends a moment after the data
				const transport::probe::Extras e = link_extras(cur_.get());
				if (e.snr_ok) { pr_.ex.snr_ok = true; pr_.ex.snr = e.snr; }
				if (e.level && !pr_.ex.level) pr_.ex.level = e.level;
				if (e.bps > 0) pr_.ex.bps = e.bps;
				if (e.retries_ok) { pr_.ex.retries_ok = true; pr_.ex.retries = e.retries; }
				if (!pr_.ex.snr_ok) return;
			}
			probe_finish(true, "");
			return;
		}
		if (L.state != transport::State::CONNECTED) {
			const std::string w = cur_ ? cur_->why() : std::string();
			probe_finish(false, "the link dropped before the PROBE-ACK came" + (w.empty() ? std::string() : " (" + w + ")"));
		} else if (t - pr_.t_sent > kProbeAckS)
			probe_finish(false, "connected, but no PROBE-ACK in " + std::to_string(int(kProbeAckS)) + " s (the far station is not a Signum that answers probes, or it is not listening)");
	}
	void probe_finish(bool ok, const std::string &reason)
	{
		if (!pr_.on) return;
		transport::probe::Result r;
		r.ok = ok;
		r.peer = pr_.peer;
		r.kind = pr_.kind.empty() ? pr_.transport : pr_.kind;
		r.via = pr_.via;
		r.reason = ok ? std::string() : (reason.empty() ? std::string("failed") : reason);
		r.t = int64_t(std::time(nullptr));
		r.connect_s = pr_.t_up > 0 ? pr_.t_up - pr_.t_start : 0;
		r.rtt_s = ok ? pr_.t_ack - pr_.t_sent : 0;
		r.ex = pr_.ex;
		r.peer_snr_ok = pr_.peer_snr_ok;
		r.peer_snr = pr_.peer_snr;
		const bool linked = pr_.sent;
		bool rf = true;
		if (cur_) rf = cur_->info().rf;
		pr_.on = false;
		want_call_.clear();
		link_for_.clear();
		routes_.clear();
		if (cur_ && linked) { if (ok) cur_->disconnect(); else cur_->abort(); }
		else if (cur_) cur_->abort();
		if (ok || linked) {   // a contact with the peer for the routing's history (route.hpp); a probe that connected and got no ACK counts as a lost one
			SyncWorker::Cmd c{SyncWorker::CONTACT};
			c.a = r.peer;
			c.b = r.kind;
			c.c = rf ? "rf" : "";
			c.handed = 0;
			c.rate = r.rtt_s;
			c.pending = ok ? 0 : 1;
			stage_.push_back(std::move(c));
			wake_ = true;
		}
		emit("info", "{\"text\":" + jsonm::quote("probe: " + r.text()) + "}");
		emit("probe", r.json());
		if (core_) core_->log("[probe] " + r.text() + "\n");
		if (on_probe) on_probe(r);
		maybe_post_state();
	}
	std::string what() const { return link_for_.empty() ? std::string("sync") : link_for_ == "keyboard" ? std::string("connect") : link_for_; }
	std::string no_route(const std::string &p, const std::string &pin, bool user = false) const
	{
		std::string from;
		const std::string um = hub ? hub->modem_for(p, &from, user) : std::string("auto");
		if (from == "manual")   // (the operator's own choice for p in the Chat or Sync tab, docs/md/transports.md: no fallback)
			return "the modem you chose for " + p + " (" + um + ") " +
			       (um != "own" && !hub->adapter_named(um) ? "is not set up here" : "has no way to reach it" + (pin.empty() ? std::string() : " by " + pin));
		if (from == "map") {
			const transport::Hub::Pick *pk = hub->pick_of(p);
			return p + "'s map entry says " + (pk && !pk->what.empty() ? pk->what : um) + ", " + (um != "own" && !hub->adapter_named(um) ? "not set up here" : "no way to it") +
			       ", and there is no other way to reach " + p + (pin.empty() ? "" : " by " + pin);
		}
		if (hub && hub->use_modem != "auto") {
			const std::string w = hub->forced_why();
			return !w.empty() ? w : "the modem this station is set to use (--use-modem " + hub->use_modem + ") has no way to reach " + p + (pin.empty() ? "" : " by " + pin);
		}
		return pin.empty() ? "no way to reach " + p : "no " + pin + " route to " + p + " (address book, and this station's transports)";
	}

	// The link's speed, measured from what it carries (any link: a sync's, a chat's): bytes acknowledged out plus
	// bytes in, over the seconds it had something to move. Conservative: idle turns and repeats count as time.
	// At the link's end it is kept for that peer (the checks' speed before the next link, checks.hpp).
	struct Meas { bool on = false; std::string peer; double t = 0, busy_s = 0; int64_t bytes = 0; long long acked = 0, rx = 0; } meas_;
	double link_rate() const { return meas_.on && meas_.busy_s >= 15 && meas_.bytes >= 1000 ? double(meas_.bytes) / meas_.busy_s : 0; }
	// Only the radio link is measured: the checks' limits are for the radio (a TCP or packet link's speed kept as
	// the peer's would let a radio sync think a big file fits).
	void measure(const transport::Link::View &L, const transport::Link &LK)
	{
		const double now = hfsync::now_s();
		if (L.state == transport::State::CONNECTED && LK.is_core()) {
			const Core::LinkState CL = core_->link_state();   // the radio link's own counters (CoreLink keeps none)
			const long long acked = (long long)CL.tx_bytes - (long long)CL.tx_pending, rx = (long long)CL.rx_bytes;
			if (!meas_.on) { meas_ = Meas{}; meas_.on = true; meas_.peer = up(L.remote); meas_.t = now; meas_.acked = acked; meas_.rx = rx; return; }
			if (meas_.peer.empty()) meas_.peer = up(L.remote);
			if (now - meas_.t < 1.0) return;
			const long long d = std::max(0LL, acked - meas_.acked) + std::max(0LL, rx - meas_.rx);
			if (L.tx_pending > 0 || d > 0) { meas_.busy_s += now - meas_.t; meas_.bytes += d; }
			meas_.t = now;
			meas_.acked = std::max(meas_.acked, acked);
			meas_.rx = std::max(meas_.rx, rx);
		} else if (meas_.on) {
			const double r = link_rate();
			const std::string p = meas_.peer.empty() ? sess_peer_ : meas_.peer;
			meas_.on = false;
			if (r > 0 && !p.empty()) { SyncWorker::Cmd c{SyncWorker::RATE}; c.a = p; c.rate = r; stage_.push_back(std::move(c)); }
		}
	}

	transport::Link &lk() { return cur_ ? *cur_ : *hf_; }
	static std::string up(const std::string &s) { std::string r = s; for (char &c : r) c = char(std::toupper((unsigned char)c)); return r; }
	void emit(const std::string &kind, const std::string &json) { if (on_event) on_event(kind, json); }
	void maybe_post_state() { std::string j = state_json(); if (j != last_state_json_) { last_state_json_ = j; emit("state", j); } }
	void cmd(SyncWorker::Kind k) { SyncWorker::Cmd c{k}; c.gen = gen_; stage_.push_back(std::move(c)); wake_ = true; }
	void flush() { if (w_.try_put(stage_, wake_)) wake_ = false; }

	// A call to want_call_ by the next route (after `why` for the one that failed); false: none left.
	bool next_route(const std::string &why)
	{
		if (!why.empty() && route_i_ < routes_.size()) {
			emit("info", "{\"text\":" + jsonm::quote("call to " + want_call_ + " over " + routes_[route_i_].kind + " did not connect: " + why) + "}");
			if (routes_[route_i_].picked) map_why_ = why;
		}
		for (route_i_ = route_i_ == size_t(-1) ? 0 : route_i_ + 1; route_i_ < routes_.size(); route_i_++) {
			const transport::Hub::Route &r = routes_[route_i_];
			map_note(r);
			if (!r.ad) {   // Signum's radio link, exactly as before the transport layer
				if (hf_->view().state != transport::State::STANDBY) { last_route_err_ = "the radio link is busy"; continue; }
				hf_->connect(want_call_);
				emit("info", "{\"text\":" + jsonm::quote("calling " + want_call_ + " to " + what()) + "}");
				maybe_post_state();
				return true;
			}
			std::string err;
			auto l = hub->call(r, want_call_, err);   // (the adapter's call, protected as the switch says: transport/crypto_link.hpp)
			if (pr_.on && link_for_ == "probe") { pr_.kind = r.kind; if (!l) pr_.tried += r.kind + ": " + err + "; "; }
			if (!l) {
				last_route_err_ = r.kind + " " + r.addr + ": " + err;
				if (r.picked) map_why_ = err;
				emit("info", "{\"text\":" + jsonm::quote("cannot call " + want_call_ + " over " + r.kind + ": " + err) + "}");
				if (hub) hub->note_call(want_call_, r, false);
				continue;
			}
			cur_ = l;
			// (calling from now on: a connect refused at once, before the next tick looks, still ends the call; else the
			// end is missed, want_call_ stays set and every later call and incoming link is refused as busy)
			last_ = transport::State::CALLING;
			emit("info", "{\"text\":" + jsonm::quote("calling " + want_call_ + " to " + what() + " over " + r.kind + " (" + (r.addr.empty() ? r.ad->name() : r.addr) + ")") + "}");
			maybe_post_state();
			return true;
		}
		if (!why.empty() || routes_.size() > 1)
			emit("info", "{\"text\":" + jsonm::quote("call to " + want_call_ + " did not connect" + (routes_.size() > 1 ? " on any transport" : "")) + "}");
		else emit("info", "{\"text\":\"call to " + want_call_ + " did not connect\"}");
		routes_.clear();
		return false;
	}

	// a link that another transport brought in: taken when nothing else is going on, else refused
	void adopt_incoming(double now)
	{
		if (!hub) return;
		while (auto in = hub->take_incoming()) {
			const transport::Link::View v = in->view();
			const transport::Info inf = in->info();
			const bool listening = listen_ || chat_listen_;   // (for a sync or a chat: whichever the caller asks for)
			if (!listening || cur_ || active_ || !want_call_.empty() || hf_->view().state != transport::State::STANDBY) {
				emit("info", "{\"text\":" + jsonm::quote("a " + inf.transport + " call from " + v.remote + " was not answered (" + (listening ? "busy" : "not listening") + ")") + "}");
				in->abort();
				continue;
			}
			cur_ = in;
			last_ = transport::State::STANDBY;
			in_since_ = now;
			routes_.clear();
			route_i_ = size_t(-1);
			emit("info", "{\"text\":" + jsonm::quote("link from " + v.remote + " over " + inf.transport + (inf.channel.empty() ? "" : " (" + inf.channel + ")")) + "}");
		}
	}

	void take_results()
	{
		if (!w_.try_take(res_)) return;   // busy: next period
		while (!res_.empty()) {
			SyncWorker::Out o = std::move(res_.front());
			res_.pop_front();
			switch (o.kind) {
			case SyncWorker::SEND:
				// only the running session's bytes (a session ended or replaced sends nothing more)
				if (active_ && o.gen == gen_) { handed_ += int64_t(o.a.size()); lk().send(o.a); }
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
		if (!cur_) {   // Signum's radio link: automatic changeover while the sync runs
			{ jsonm::Value v; if (jsonm::parse(core_->settings_json(), v)) saved_pduplex_ = int(v.num("pduplex", 0)); }
			if (saved_pduplex_ != 1) core_->set("pduplex", "1");
		} else saved_pduplex_ = 1;   // (nothing to put back)
		gen_++;
		active_ = true;
		done_ = disc_asked_ = false;
		handed_ = 0;
		sess_rx_ = 0;
		sess_t0_ = hfsync::now_s();
		// the route of the call this station placed, if this session is that call (an incoming session is not: the
		// routes are from an earlier call of ours, and its statistics must not go to that route)
		sess_route_ = role == "caller" && route_i_ < routes_.size() && routes_[route_i_].kind == lk().info().transport ? int(route_i_) : -1;
		last_handed_ = -1;
		last_pending_ = size_t(-1);
		last_via_ = lk().info().json();
		SyncWorker::Cmd c{SyncWorker::START};
		c.gen = gen_;
		c.a = role;
		c.b = core_->mycall();
		c.c = p;
		c.rate = link_rate();          // a link already up (a chat) may have been measured: the checks use that speed
		stage_.push_back(std::move(c));
		wake_ = true;
		maybe_post_state();
		core_->log("[sync] " + role + " session with " + p + " over " + lk().info().transport + "\n");
	}

	void end_session(bool lost)
	{
		cmd(SyncWorker::END);
		{   // a contact with the peer, whoever called and over whatever transport: the routing's history (route.hpp)
			const auto in = lk().info();
			SyncWorker::Cmd c{SyncWorker::CONTACT};
			c.a = sess_peer_;
			c.b = in.transport;
			c.c = in.rf ? "rf" : "";
			c.handed = handed_ + sess_rx_;
			c.rate = hfsync::now_s() - sess_t0_;
			c.pending = lost ? 1 : 0;
			stage_.push_back(std::move(c));
		}
		// what this link did, for the next choice of transport (calls we placed: their route is known)
		if (hub && sess_route_ >= 0 && size_t(sess_route_) < routes_.size())
			hub->note_link(sess_peer_, routes_[sess_route_].kind, routes_[sess_route_].addr, handed_ + sess_rx_, hfsync::now_s() - sess_t0_, lost);
		sess_route_ = -1;
		active_ = done_ = false;
		if (core_ && saved_pduplex_ != 1) {   // put the changeover setting back (or leave that to a chat still running)
			if (others_busy && others_busy() && hand_pduplex) hand_pduplex(saved_pduplex_);
			else core_->set("pduplex", std::to_string(saved_pduplex_));
		}
		maybe_post_state();
	}
};

}  // namespace signum
