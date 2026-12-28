// session.hpp: one sync session over one link — the protocol engine (hf_sync/session.py), ported to Signum's
// single-thread feed/tick pump model. Wire-interoperable with hf-sync (all frame/merge/delta/compression
// formats verified against the Python). Spec: research/sync-interop.md.
//
// Both sides: PAD + HELLO + MANIFEST; from the peer's HELLO+MANIFEST compute the same plan (checked by
// PLANCHK), do the local steps, exchange the files the plan gives (found locally by hash where possible,
// else FILE/DATA/FEND, verified by hash and written atomically), then the callee BYEs and the caller ends.
//
// Compact mode (compact.hpp): two Signums that both offer "cx" in HELLO send everything after it in PACK frames
// (binary layouts, several messages per frame). The callee greets only once the caller's HELLO is here, so its
// whole side is compact; with hf-sync (or compact off) every byte is as before.
//
// Folder layout (layout.hpp): two Signums that both offer "lay" in HELLO leave the layout's mandatory directories out
// of the sync entirely: out of the manifest, and out of both sides of the plan (so the two plans are still the same,
// whatever either manifest held). The caller's manifest goes before it knows, so it is today's; at the end of every
// plan under the layout both sides put the mandatory directories in the agreed state (the same at both ends), so a
// later manifest names them only if one is changed. The callee's manifest leaves them out; a digest check accepts
// a base with or without them. hf-sync sees no change.
//
// A received transfer is kept on disk as it arrives (partial.hpp), so a dropped link resumes it next time;
// delta and the local-by-hash shortcut are in. The session does file work (scans, hashes, compression, fsync'd
// writes) in link_up(), feed() and tick(): it must never run on the audio loop. sync_iface.hpp runs it on a
// worker thread of its own.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "cache.hpp"
#include "checks.hpp"
#include "compact.hpp"
#include "delta.hpp"
#include "folder.hpp"
#include "frame.hpp"
#include "layout.hpp"
#include "merge.hpp"
#include "partial.hpp"
#include "transfer.hpp"
#include "../util/flavors.hpp"
#include "../util/json_mini.hpp"

#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace hfsync {

struct SyncOptions {
	std::vector<std::string> ignore;
	int64_t max_size = 0;
	bool delta = true;
	std::vector<std::string> methods = {"none", "zlib", "lzma"};
	int frame_bytes = 1024;
	bool dry_run = false;
	std::string date;                    // "" = today (UTC)
	double answer_timeout = 90, idle = 600;
	int answer_tries = 3;
	bool compact = true;                 // offer the compact encodings (compact.hpp): used when the other side offers them too
	int layout = layout::VERSION;        // offer the folder layout (layout.hpp): its mandatory directories are left out of
	                                     // the sync when the other side offers it too (0: not offered)
};

using SyncSend = std::function<void(const std::string &)>;
using SyncEvent = std::function<void(const std::string &kind, const std::string &json)>;   // "progress","info","ended"

class SyncSession {
public:
	SyncSession(std::string role, std::string mycall, std::string peer, Folder &folder, State &state, Cache &cache,
	            SyncOptions o, SyncSend send, SyncEvent emit)
	    : role_(std::move(role)), mycall_(up(mycall)), peer_(up(peer)), folder_(folder), state_(state), cache_(cache),
	      o_(std::move(o)), send_(std::move(send)), emit_(std::move(emit)), me_(role_ == "caller" ? "A" : "B") {}

	// The checks before anything is offered (checks.hpp): held and waiting files are left out of the manifest, the
	// send order is by class. Optional (none: every file is offered, smallest first, as hf-sync does).
	void set_checks(Checks *c) { checks_ = c; }

	void link_up(double now)
	{
		now_ = now;
		local_ = folder_.scan(&state_.scan_cache);
		std::string held_field;
		if (checks_) {
			const auto live = state_.live_base();
			checks_->evaluate(local_, live, folder_.skipped);
			checks_->apply(local_, live);
			int n = 0;
			const std::string h = checks_->hello_held(n);
			if (n) held_field = ",\"held\":" + h + ",\"held_n\":" + std::to_string(n);
			emit_("checks", checks_->report_json(""));   // (the session's events get the peer added)
			const std::string s = checks_->summary();
			if (!s.empty()) emit_("info", "{\"text\":" + jsonm::quote(s) + "}");
		}
		partials_.dir = state_.dir + "/partial";
		const std::string date = o_.date.empty() ? today() : o_.date;
		std::string live_count = std::to_string(local_.size());
		std::string hello = "{\"proto\":1,\"app\":\"hf-sync\",\"call\":" + jsonm::quote(mycall_) + ",\"peer\":" + jsonm::quote(peer_) +
		                    ",\"role\":" + jsonm::quote(role_) + ",\"session\":" + std::to_string(state_.session) +
		                    ",\"fresh\":" + (state_.session == 0 && state_.base.empty() ? "true" : "false") +
		                    ",\"date\":" + jsonm::quote(date) + ",\"ignore\":" + strarr(o_.ignore) + ",\"max_size\":" + std::to_string(o_.max_size) +
		                    ",\"methods\":" + strarr(o_.methods) + ",\"partials\":" + partials_.held_json() + ",\"dry_run\":" + (o_.dry_run ? "true" : "false") +
		                    ",\"delta\":" + (o_.delta ? "true" : "false") + held_field + (o_.compact ? ",\"cx\":" + std::to_string(cx::VERSION) : "") +
		                    ",\"fl\":" + jsonm::quote(signum::flavor::mine()) + "}";   // (the network flavor: compatibility.md; hf-sync ignores it)
		hello_json_ = hello;
		last_rx_ = now;
		up_at_ = now;
		cx_.my_ignore = o_.ignore;
		// The callee answers the caller's HELLO (a Signum answers in compact form when the caller offers it); the caller
		// cannot know the other side yet, so its HELLO and MANIFEST are today's JSON. sync_iface starts the callee when
		// the caller's HELLO has arrived, so waiting for it costs nothing; after answer_timeout it greets anyway.
		// (the folder layout too: its manifest leaves the mandatory folders out only once it knows the caller offered it)
		if (role_ == "callee" && (o_.compact || o_.layout > 0)) greet_wait_ = true;
		else greet();
	}

	void feed(const std::string &bytes, double now)
	{
		now_ = now;
		if (!bytes.empty()) last_rx_ = now;
		for (const Frame &f : scanner_.feed(bytes)) on_frame(f);
	}

	void tick(double now)
	{
		now_ = now;
		if (state_done_) { flush(); return; }
		if (greet_wait_ && now - up_at_ > o_.answer_timeout) greet();   // no HELLO from the caller yet: greet anyway (JSON)
		if (!planned_ && peer_hello_ok_ && manifest_usable_) make_plan_and_start();
		if (planned_) {
			run_sender();
			check_complete();
		}
		flush();
		if (planned_) {
			account_tx();
			progress();
		}
	}

	// the link's bytes given and not yet acknowledged (Core::LinkState::tx_pending), for the progress of what we send
	void set_tx_pending(size_t n) { tx_pending_ = n; since_pending_ = 0; }
	// the same, from another thread: `handed` is how many of the bytes this session gave send_ had reached the link
	// when tx_pending was read (the rest are on their way, so they count as not acknowledged either)
	void set_tx_pending(size_t n, int64_t handed) { tx_pending_ = n; since_pending_ = std::max<int64_t>(0, given_ - handed); }

	void link_down(double now)
	{
		now_ = now;
		partials_.close();   // what has arrived of the file in transfer stays on disk: the next sync resumes it
		if (!state_done_) finish("link", "the link ended");
	}

	bool done() const { return state_done_; }
	bool compact() const { return compact_; }       // the compact encodings are in use (both sides offered them)
	int layout() const { return lay_; }              // the layout version both sides offered (0: none; mandatory dirs synced)
	const std::string &ended_by() const { return ended_by_; }
	const std::string &error() const { return error_; }

private:
	// ---------- members ----------
	std::string role_, mycall_, peer_;
	Folder &folder_;
	State &state_;
	Cache &cache_;
	SyncOptions o_;
	SyncSend send_;
	SyncEvent emit_;
	Checks *checks_ = nullptr;                       // (checks.hpp) none: every file offered
	std::string peer_held_;                          // what the other station said it holds back
	std::string me_;

	Scanner scanner_;
	uint16_t tx_seq_ = 0, rx_expect_ = 0;
	// a message to send: a frame of its own (`packed` false: the payload as today), or a message for a PACK
	// (compact mode, compact.hpp: type + length + body); equiv: the file bytes a DATA carries
	struct Out { uint8_t type; std::string payload; bool packed; int64_t equiv; };
	std::deque<Out> ctrl_, data_;
	bool compact_ = false;                           // both sides offered compact (the peer's HELLO had cx >= 1)
	int lay_ = 0, peer_lay_ = 0;                     // the layout both offered (0: none); the peer's offer
	bool greet_wait_ = false;                        // the callee waits for the caller's HELLO before its own
	double up_at_ = 0;
	std::string hello_json_;
	cx::Ctx cx_;
	// progress: wire bytes handed to the link, and the DATA frames still in it (wire end, file bytes)
	int64_t wire_out_ = 0;
	size_t tx_pending_ = 0;
	int64_t since_pending_ = 0;                      // wire bytes handed over since tx_pending_ was read
	int64_t given_ = 0;                              // every byte given to send_ (the pad too)
	struct Inflight { int64_t start, end, equiv; };   // a DATA frame in the link: its wire span, its file bytes
	std::deque<Inflight> inflight_;
	int64_t sent_done_ = 0;
	Partials partials_;                              // what we have received of interrupted transfers (resume)
	std::map<std::pair<std::string, std::string>, int64_t> peer_partials_;   // (file hash, payload hash) -> bytes the peer holds
	std::set<int> resend_full_;                      // ops the peer NAKed: sent again from the start                          // file bytes of DATA frames the link has fully acknowledged
	std::deque<std::string> resend_;
	std::unordered_map<uint16_t, std::string> sent_;
	std::deque<uint16_t> order_;
	std::map<uint16_t, Frame> ahead_;

	std::map<std::string, FileInfo> local_;
	std::optional<jsonm::Value> peer_hello_, peer_manifest_;
	bool peer_hello_ok_ = false, manifest_usable_ = false, needfull_sent_ = false, full_sent_ = false;
	bool planned_ = false, state_done_ = false, peer_bye_ = false;
	std::string peer_planchk_, ended_by_, error_;
	int session_ = 0;
	Plan plan_;

	std::set<int> waiting_, final_ok_;               // op indices waited for / settled
	std::map<int, std::string> final_;               // index -> ok/failed/skipped
	std::set<int> peer_need_;
	bool have_need_ = false;
	std::vector<Op> send_ops_;                       // my put ops to send (sorted), consumed by run_sender
	size_t send_i_ = 0;
	std::map<std::string, int> dup_first_;           // hash -> first recv op index (same content under many names)
	std::map<int, std::vector<Op>> dups_;

	// current receive transfer
	bool rx_active_ = false;
	Op rx_op_;
	std::string rx_buf_, rx_payload_hash_, rx_method_;
	std::optional<std::string> rx_base_;
	int64_t rx_payload_len_ = 0;

	double now_ = 0, last_rx_ = 0;
	long sent_ct_ = 0, recv_ct_ = 0, local_ct_ = 0, failed_ct_ = 0;
	int64_t bytes_sent_ = 0, bytes_recv_ = 0, bytes_total_ = 0;
	int64_t recv_total_ = 0, recv_done_ = 0;         // file bytes this side fetches over the link; of them installed
	std::string last_prog_json_;
	std::map<std::string, std::string> installed_;

	// ---------- helpers ----------
	static std::string up(const std::string &s) { std::string r = s; for (char &c : r) c = char(std::toupper((unsigned char)c)); return r; }
	static std::string base_call(const std::string &c) { return c.substr(0, c.find('-')); }
	static std::string strarr(const std::vector<std::string> &v) { std::string j = "["; for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + jsonm::quote(v[i]); return j + "]"; }
	std::string today() const { time_t t = ::time(nullptr); struct tm g; gmtime_r(&t, &g); char b[16]; std::snprintf(b, sizeof b, "%04d-%02d-%02d", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday); return b; }

	void out(const std::string &b) { given_ += int64_t(b.size()); send_(b); }
	// a JSON message: in compact mode the compact layout when it can carry it (else the JSON, in the PACK)
	Out msg(uint8_t type, const std::string &json)
	{
		if (!compact_ || out_of_band(type)) return Out{type, pack_json(json), false, 0};
		jsonm::Value v;
		std::string body;
		if (jsonm::parse(json, v) && cx::encode(type, v, cx_, body)) return Out{type, cx::message(type, body, false), true, 0};
		return Out{type, cx::message(type, pack_json(json), true), true, 0};
	}
	void queue(uint8_t type, const std::string &json) { ctrl_.push_back(msg(type, json)); }
	void queue_raw(uint8_t type, const std::string &payload, int64_t equiv = 0)
	{
		cx::W w;
		if (compact_ && type == DATA && cx::enc_data(payload, w)) data_.push_back(Out{type, cx::message(type, w.b, false), true, equiv});
		else data_.push_back(Out{type, payload, false, equiv});
	}
	// PAD + HELLO + MANIFEST
	void greet()
	{
		greet_wait_ = false;
		out(pad());
		// "lay": the caller always offers it (it cannot know whom it reaches); the callee says it when the caller offered it
		// (or before the caller's HELLO is here), so an older Signum never gets a compact HELLO flag it does not know
		std::string h = hello_json_;
		if (o_.layout > 0 && (role_ == "caller" || !peer_hello_ || peer_lay_ > 0))
			h.insert(h.size() - 1, ",\"lay\":" + std::to_string(o_.layout));
		queue(HELLO, h);
		queue(MANIFEST, manifest(false, lay_));   // (the caller's: before it knows, 0)
	}

	// lay: leave out the layout's mandatory directories (and its digest is of the base without them)
	std::string manifest(bool full, int lay)
	{
		auto live = eff_live(lay);
		std::string files = "[", base = "[", gone = "[";
		bool f1 = true;
		for (auto &kv : local_) {
			if (layout::is_mandatory(kv.first, lay)) continue;
			if (!full) { auto it = live.find(kv.first); if (it != live.end() && it->second == kv.second.hash) continue; }
			char mb[64]; std::snprintf(mb, sizeof mb, "%s", json_float(kv.second.mtime).c_str());
			files += (f1 ? "" : ",") + std::string("[") + jsonm::quote(kv.first) + "," + jsonm::quote(kv.second.hash) + "," + std::to_string(kv.second.size) + "," + mb + "]";
			f1 = false;
		}
		files += "]";
		if (full) {
			bool b1 = true;
			for (auto &kv : state_.base) { if (layout::is_mandatory(kv.first, lay)) continue; base += (b1 ? "" : ",") + std::string("[") + jsonm::quote(kv.first) + "," + (kv.second.first ? jsonm::quote(*kv.second.first) : "null") + "," + std::to_string(kv.second.second) + "]"; b1 = false; }
			base += "]";
			return "{\"full\":true,\"digest\":" + jsonm::quote(base_digest(live)) + ",\"files\":" + files + ",\"base\":" + base + "}";
		}
		bool g1 = true;
		for (auto &kv : live) if (!local_.count(kv.first)) { gone += (g1 ? "" : ",") + jsonm::quote(kv.first); g1 = false; }
		gone += "]";
		return "{\"full\":false,\"digest\":" + jsonm::quote(base_digest(live)) + ",\"files\":" + files + ",\"gone\":" + gone + "}";
	}

	// the agreed state as both sides see it under the layout: without its mandatory directories
	std::map<std::string, std::string> eff_live(int lay) const
	{
		auto live = state_.live_base();
		if (lay > 0) for (auto it = live.begin(); it != live.end();) it = layout::is_mandatory(it->first, lay) ? live.erase(it) : std::next(it);
		return live;
	}
	// a Side without the layout's mandatory directories (both ends do the same to both sides: the same plan)
	static void strip(Side &s, int lay)
	{
		if (lay <= 0) return;
		for (auto it = s.cur.begin(); it != s.cur.end();) it = layout::is_mandatory(it->first, lay) ? s.cur.erase(it) : std::next(it);
		for (auto it = s.base.begin(); it != s.base.end();) it = layout::is_mandatory(it->first, lay) ? s.base.erase(it) : std::next(it);
	}

	bool parse(const Frame &f, jsonm::Value &v) { std::string j; return unpack_json(f.payload, j) && jsonm::parse(j, v) && v.kind == jsonm::Value::OBJ; }

	// ---------- frame dispatch ----------
	void on_frame(const Frame &f)
	{
		if (f.type == RESEND) { on_resend(f); return; }
		if (f.type == ERROR) {
			jsonm::Value v;
			const bool ok = parse(f, v);
			error_ = "the other side stopped" + std::string(ok ? ": " + v.str("why") : "");
			// refused for the network flavor (its "fl": what it speaks): said from here, naming the side to update
			if (const jsonm::Value *fl = ok ? v.get("fl") : nullptr)
				if (const std::string w = signum::flavor::judge(signum::flavor::parse(fl), peer_); !w.empty()) error_ = "network flavor: " + w + " (" + error_ + ")";
			finish("link", error_);
			return;
		}
		const uint16_t d = uint16_t(f.seq - rx_expect_);
		if (d >= 0x8000) return;
		if (d > 0) { if (d < 512 && ahead_.size() < 512) ahead_[f.seq] = f; ask_gap(); return; }
		deliver(f);
		while (ahead_.count(rx_expect_)) { Frame nf = ahead_[rx_expect_]; ahead_.erase(rx_expect_); deliver(nf); }
		if (!ahead_.empty()) ask_gap();
	}

	void deliver(const Frame &f)
	{
		rx_expect_ = uint16_t(rx_expect_ + 1);
		if (f.type == PACK) {
			// compact mode: one frame, several messages, each handled as a frame of its own would be
			std::vector<cx::Msg> ms;
			std::string why;
			if (!cx::unpack(f.payload, ms, why)) { error_ = why; queue(ERROR, "{\"why\":" + jsonm::quote(why) + "}"); finish("link", error_); return; }
			for (cx::Msg &m : ms) {
				Frame sf;
				sf.type = m.type;
				sf.seq = f.seq;
				sf.payload.swap(m.body);
				sf.cx = !m.json;
				dispatch(sf);
				if (state_done_) return;
			}
			return;
		}
		dispatch(f);
	}
	void dispatch(const Frame &f)
	{
		// everything but HELLO, MANIFEST and NEEDFULL needs the plan: held until it is made, then handled in order
		// (as hf-sync does). Without this an ACK that came first (the other side planned sooner and answered at
		// once, e.g. a directory it made) was dropped, and the op it settled was waited for until the link ended.
		if (!planned_ && f.type != HELLO && f.type != MANIFEST && f.type != NEEDFULL) { held_.push_back(f); return; }
		handle(f);
	}
	std::deque<Frame> held_;                         // frames that came before the plan, handled once it is made

	void handle(const Frame &f)
	{
		if (f.type == DATA) {
			std::string legacy;
			if (f.cx) { cx::R r(f.payload); if (!cx::dec_data(r, legacy)) return; }
			uint32_t op, off;
			std::string dat;
			if (unpack_data(f.cx ? legacy : f.payload, op, off, dat)) on_data(int(op), off, dat);
			return;
		}
		jsonm::Value v;
		if (f.cx ? !cx::decode(f.type, f.payload, cx_, v) : !parse(f, v)) return;
		switch (f.type) {
		case HELLO: peer_hello_ = v; check_hello(); break;
		case MANIFEST: peer_manifest_ = v; check_manifest(); break;
		case NEEDFULL: if (!full_sent_) { full_sent_ = true; queue(MANIFEST, manifest(true, lay_)); } break;
		case PLANCHK: {
			peer_planchk_ = v.str("digest");
			if (planned_ && !planchk_ok()) { error_ = "the two sides computed different plans"; queue(ERROR, "{\"why\":" + jsonm::quote(error_) + "}"); finish("link", error_); }
			break;
		}
		case HAVE: { peer_need_.clear(); if (const jsonm::Value *nd = v.get("need")) for (auto &e : nd->a) peer_need_.insert(int(e.n)); have_need_ = true; recount_total(); break; }
		case BYE: peer_bye_ = true; break;
		case FILE: on_file(v); break;
		case FEND: on_fend(int(v.num("op"))); break;
		case ACK: on_answer(ACK, v); break;
		case NAK: on_answer(NAK, v); break;
		case SKIP: on_answer(SKIP, v); break;
		default: break;
		}
	}

	// the other side's plan digest is ours (in compact form: its first 16 hex characters)
	bool planchk_ok() const
	{
		const std::string d = plan_.digest();
		return peer_planchk_ == d || (compact_ && peer_planchk_.size() >= 16 && d.compare(0, peer_planchk_.size(), peer_planchk_) == 0);
	}

	void check_hello()
	{
		const jsonm::Value &v = *peer_hello_;
		if (int(v.num("proto", -1)) != 1) { error_ = "protocol mismatch"; finish("link", error_); return; }
		const std::string their = up(v.str("call"));
		if (!their.empty() && base_call(their) != base_call(peer_)) { error_ = "the other side is " + their + ", not " + peer_; finish("link", error_); return; }
		// the network flavor (docs/md/compatibility.md): a Signum of another flavor is refused, said why. A HELLO that
		// names none (hf-sync, a Signum before 3.0.0-pre5) is judged by "proto" alone: plain file sync stays open to it.
		if (const jsonm::Value *fl = v.get("fl")) {
			const std::string why = signum::flavor::judge(signum::flavor::parse(fl), their.empty() ? peer_ : their);
			if (!why.empty()) {
				error_ = "network flavor: " + why;
				// (the other side reads "the other side stopped: ...": said from here)
				queue(ERROR, "{\"why\":" + jsonm::quote(mycall_ + " runs network flavor " + signum::flavor::mine() + " and refuses " +
				                                         signum::flavor::parse(fl).flavor + ": update one of them") +
				                     ",\"fl\":" + jsonm::quote(signum::flavor::mine()) + "}");
				finish("link", error_);
				return;
			}
		}
		peer_hello_ok_ = true;
		// compact mode: both offered it (a Signum's HELLO "cx"; hf-sync sends none). From here on what this side sends
		// is compact; what arrives is read in either form.
		if (o_.compact && v.num("cx", 0) >= 1 && !compact_) {
			compact_ = true;
			cx_.peer_ignore.clear();
			if (const jsonm::Value *ig = v.get("ignore")) for (auto &e : ig->a) cx_.peer_ignore.push_back(e.s);
		}
		// the folder layout: both offered it (hf-sync and older Signums send no "lay")
		peer_lay_ = int(v.num("lay", 0));
		lay_ = o_.layout > 0 && peer_lay_ > 0 ? std::min(o_.layout, peer_lay_) : 0;
		if (o_.layout > 0) cx_.peer_lay = peer_lay_ > 0;
		if (greet_wait_) greet();
		// what the other station holds back and why (a Signum's HELLO field; hf-sync sends none): shown here too
		if (const jsonm::Value *h = v.get("held")) {
			const int n = int(v.num("held_n", double(h->a.size())));
			std::string s;
			int k = 0;
			for (const auto &e : h->a) {
				if (e.kind != jsonm::Value::ARR || e.a.size() < 3 || e.a[0].kind != jsonm::Value::STR) continue;
				const std::string code = e.a[2].kind == jsonm::Value::STR ? e.a[2].s : "";
				if (k++ < 8) s += (s.empty() ? "" : "; ") + e.a[0].s + " " + fmt_bytes(e.a[1].n) + (code == "airtime" ? " waiting for a faster link" : code == "type" ? " held (video)" : " held (over its size limit)");
			}
			const int shown = std::min(k, 8);
			if (n > shown && shown) s += "; and " + std::to_string(n - shown) + " more";
			if (n > 0) {
				peer_held_ = peer_ + " holds back " + std::to_string(n) + (n == 1 ? " file" : " files") + ": " + s;
				emit_("info", "{\"text\":" + jsonm::quote(peer_held_) + "}");
			}
		}
		peer_partials_.clear();
		if (const jsonm::Value *pp = v.get("partials"))
			for (const auto &e : pp->a)
				if (e.kind == jsonm::Value::OBJ && e.num("have") > 0) peer_partials_[{e.str("file"), e.str("payload")}] = int64_t(e.num("have"));
	}

	void check_manifest()
	{
		const jsonm::Value &m = *peer_manifest_;
		const bool full = m.get("full") && m.get("full")->b;
		// (under the layout the other side's digest may be of its base with or without the mandatory directories: the
		// plan leaves them out either way)
		const std::string d = m.str("digest");
		if (full || d == state_.digest() || (lay_ > 0 && d == base_digest(eff_live(lay_)))) { manifest_usable_ = true; return; }
		if (!needfull_sent_) { needfull_sent_ = true; queue(NEEDFULL, "{\"digest\":" + jsonm::quote(state_.digest()) + "}"); }
		peer_manifest_.reset();        // wait for the full manifest
	}

	// ---------- plan + local steps ----------
	Side my_side()
	{
		Side s;
		s.call = mycall_;
		s.cur = local_;
		for (auto &kv : state_.base) s.base[kv.first] = {kv.second.first, kv.second.second};
		s.ignore = o_.ignore;
		s.max_size = o_.max_size;
		s.fresh = state_.session == 0 && state_.base.empty();
		return s;
	}
	Side peer_side()
	{
		Side s;
		s.call = peer_;
		const jsonm::Value &ph = *peer_hello_, &m = *peer_manifest_;
		if (const jsonm::Value *ig = ph.get("ignore")) for (auto &e : ig->a) s.ignore.push_back(e.s);
		s.max_size = int64_t(ph.num("max_size"));
		s.fresh = ph.get("fresh") && ph.get("fresh")->b;
		const bool full = m.get("full") && m.get("full")->b;
		build_peer_base_cur(ph, m, full, s);
		return s;
	}
	void build_peer_base_cur(const jsonm::Value &ph, const jsonm::Value &m, bool full, Side &s)
	{
		(void)ph;
		s.base.clear();
		s.cur.clear();
		if (full) {
			if (const jsonm::Value *b = m.get("base"))
				for (auto &r : b->a) { if (r.a.size() < 3) continue; const std::string p = r.a[0].s; std::optional<std::string> h; if (r.a[1].kind == jsonm::Value::STR) h = r.a[1].s; s.base[p] = {h, int(r.a[2].n)}; }
		} else {
			for (auto &kv : state_.base) s.base[kv.first] = {kv.second.first, kv.second.second};
			for (auto &kv : state_.live_base()) s.cur[kv.first] = FileInfo{kv.second, -1, 0.0};
			if (const jsonm::Value *g = m.get("gone")) for (auto &e : g->a) s.cur.erase(e.s);
		}
		if (const jsonm::Value *fs = m.get("files"))
			for (auto &r : fs->a) { if (r.a.size() < 4) continue; s.cur[r.a[0].s] = FileInfo{r.a[1].s, int64_t(r.a[2].n), r.a[3].n}; }
	}

	void make_plan_and_start()
	{
		const jsonm::Value &ph = *peer_hello_;
		session_ = std::max(state_.session, int(ph.num("session", 0))) + 1;
		const std::string date = role_ == "caller" ? (o_.date.empty() ? today() : o_.date) : (ph.get("date") ? ph.str("date") : today());
		Side mine = my_side(), theirs = peer_side();
		strip(mine, lay_);
		strip(theirs, lay_);
		Side &a = (me_ == "A") ? mine : theirs;
		Side &b = (me_ == "A") ? theirs : mine;
		plan_ = plan(a, b, session_, date);
		queue(PLANCHK, "{\"digest\":" + jsonm::quote(plan_.digest()) + ",\"ops\":" + std::to_string(plan_.ops.size()) + "}");
		auto side = plan_.ops;   // iterate
		state_.session = session_;
		// under the layout both ends hold its directories as agreed (the same entries at both: the digests stay equal), so
		// the caller's manifest, which goes before it knows whom it reaches, names them only when one has changed
		if (lay_ > 0) for (const std::string &p : layout::peer_dirs(lay_)) state_.set_base(p, std::string(DIR_HASH), session_);

		// tell the GUI the whole plan up front (one row per file it will act on), all "queued"
		{
			std::string pj = "[";
			bool pf = true;
			for (const Op &op : plan_.ops) {
				const char *act = nullptr;
				if (op.kind == "put" && op.src == me_) act = "send";
				else if (op.kind == "put" && op.dst == me_) act = "receive";
				else if (op.kind == "del" && op.dst == me_) act = "delete";
				else if (op.kind == "mkdir" && op.dst == me_) act = "mkdir";
				else if (op.kind == "rename" && op.dst == me_) act = "rename";
				else continue;   // same/gone, or purely the peer's action: nothing for this station to show
				pj += (pf ? "" : ",") + std::string("{\"op\":") + std::to_string(op.index) +
				      ",\"path\":" + jsonm::quote(op.kind == "rename" ? (op.path + " \xe2\x86\x92 " + op.new_) : op.path) +
				      ",\"act\":\"" + act + "\",\"size\":" + std::to_string(op.size) +
				      ",\"why\":" + jsonm::quote(op.why) + ",\"conflict\":" + (op.conflict ? "true" : "false") + "}";
				pf = false;
			}
			emit_("plan", "{\"files\":" + pj + "]}");
		}

		// local steps + the "need" list
		std::vector<int> need;
		std::vector<Op> recv_ops, renames, mkdirs, dels;
		for (const Op &op : plan_.ops) {
			if (op.kind == "put" && op.src == me_) { if (op.src == me_) send_ops_.push_back(op); waiting_.insert(op.index); }
			else if (op.kind == "put" && op.dst == me_) { recv_ops.push_back(op); waiting_.insert(op.index); }
			else if ((op.kind == "del" || op.kind == "mkdir")) { if (op.dst == me_) (op.kind == "del" ? dels : mkdirs).push_back(op); else if (op.src == me_) waiting_.insert(op.index); }
			else if (op.kind == "rename" && op.dst == me_) renames.push_back(op);
			else if (op.kind == "same") state_.set_base(op.path, op.hash, session_);
			else if (op.kind == "gone") state_.set_base(op.path, std::nullopt, session_);
		}
		// the send order is this station's own: by class (checks.hpp; 4 when there are no checks), then smallest first
		std::sort(send_ops_.begin(), send_ops_.end(), [this](const Op &x, const Op &y) {
			const int cx = checks_ ? checks_->klass(x.path) : 4, cy = checks_ ? checks_->klass(y.path) : 4;
			if (cx != cy) return cx < cy;
			return x.size != y.size ? x.size < y.size : x.path < y.path;
		});
		for (const Op &op : renames) do_rename(op);
		std::sort(mkdirs.begin(), mkdirs.end(), [](const Op &x, const Op &y) { return std::count(x.path.begin(), x.path.end(), '/') < std::count(y.path.begin(), y.path.end(), '/'); });
		for (const Op &op : mkdirs) do_mkdir(op);
		// receives: find locally by hash first
		std::sort(recv_ops.begin(), recv_ops.end(), [](const Op &x, const Op &y) { return x.index < y.index; });
		for (const Op &op : recv_ops) {
			std::string data;
			if (op.hash && find_local(*op.hash, data) && install(op, data, true)) continue;
			if (final_.count(op.index)) continue;
			if (op.hash && dup_first_.count(*op.hash)) dups_[dup_first_[*op.hash]].push_back(op);
			else { if (op.hash) dup_first_[*op.hash] = op.index; need.push_back(op.index); }
		}
		std::string nj = "[";
		for (size_t i = 0; i < need.size(); i++) nj += (i ? "," : "") + std::to_string(need[i]);
		nj += "]";
		queue(HAVE, "{\"need\":" + nj + "}");
		// deletes: files first (into the cache), then directories deepest-first
		std::sort(dels.begin(), dels.end(), [](const Op &x, const Op &y) { const bool xd = x.expect && *x.expect == DIR_HASH, yd = y.expect && *y.expect == DIR_HASH; if (xd != yd) return !xd; return std::count(x.path.begin(), x.path.end(), '/') > std::count(y.path.begin(), y.path.end(), '/'); });
		for (const Op &op : dels) do_delete(op);
		state_.save();
		recv_total_ = 0;
		for (int i : need) recv_total_ += plan_.ops[size_t(i)].size;
		recount_total();
		planned_ = true;
		progress();
		std::deque<Frame> held;
		held.swap(held_);
		for (const Frame &f : held) handle(f);
	}

	// ---------- the sender ----------
	void run_sender()
	{
		if (!have_need_ || data_.size() >= 8) return;
		while (send_i_ < send_ops_.size() && data_.size() < 8) {
			const Op op = send_ops_[send_i_++];
			if (!peer_need_.count(op.index)) { /* peer found it locally */ continue; }
			send_file(op, !resend_full_.count(op.index));
		}
	}

	void send_file(const Op &op, bool resume)
	{
		emit_file(op.index, "active");
		std::string data;
		if (checks_) if (const FileCheck *h = checks_->held(op.path)) { skip(op, h->reason); return; }   // (the peer planned it anyway: a fresh state)
		if (!folder_.read_rel(op.path, data)) { skip(op, "cannot read it"); return; }
		if (!op.hash || data_hash(data) != *op.hash) { skip(op, "changed here since the sync started"); return; }
		Outgoing out = Outgoing::make(op.index, op.path, data, op.mtime, o_.methods);
		std::optional<std::string> base;
		// a delta against the version the peer has, the first time only: sent again (NAKed) it goes whole (hf-sync does the same)
		if (resume && o_.delta && peer_hello_ && peer_hello_->get("delta") && peer_hello_->get("delta")->b && op.expect && *op.expect != DIR_HASH) {
			std::string old;
			if (find_local(*op.expect, old)) {
				std::string dm, dp;
				compress(delta::make(old, data), o_.methods, dm, dp);
				if (dp.size() < out.payload.size()) { out.method = dm; out.payload = dp; out.payload_hash = data_hash(dp); base = op.expect; }
			}
		}
		// the peer holds the start of this transfer (same file, same compressed bytes): go on from there
		int64_t start = 0;
		if (resume) {
			auto it = peer_partials_.find({out.hash, out.payload_hash});
			if (it != peer_partials_.end()) { start = it->second; peer_partials_.erase(it); }
			if (start < 0 || start > int64_t(out.payload.size())) start = 0;
		}
		if (start) {
			sent_done_ += share(op.size, 0, start, int64_t(out.payload.size()));
			emit_("info", "{\"text\":" + jsonm::quote("resuming " + op.path + ": " + std::to_string(start) + " bytes already there, not sent again") + "}");
		}
		char mb[64]; std::snprintf(mb, sizeof mb, "%s", json_float(op.mtime).c_str());
		std::string fj = "{\"op\":" + std::to_string(op.index) + ",\"path\":" + jsonm::quote(op.path) + ",\"hash\":" + jsonm::quote(out.hash) +
		                 ",\"size\":" + std::to_string(out.size) + ",\"mtime\":" + mb + ",\"method\":" + jsonm::quote(out.method) +
		                 ",\"payload\":" + std::to_string(out.payload.size()) + ",\"payload_hash\":" + jsonm::quote(out.payload_hash) +
		                 ",\"start\":" + std::to_string(start) + ",\"base\":" + (base ? jsonm::quote(*base) : "null") + "}";
		queue_raw_json(FILE, fj);
		const int64_t pl = int64_t(out.payload.size());
		for (size_t off = size_t(start); off < out.payload.size(); off += size_t(o_.frame_bytes)) {
			const int64_t end = std::min<int64_t>(pl, int64_t(off) + o_.frame_bytes);
			queue_raw(DATA, pack_data(uint32_t(op.index), uint32_t(off), out.payload.substr(off, size_t(o_.frame_bytes))),
			          share(op.size, int64_t(off), end, pl));
		}
		queue_raw_json(FEND, "{\"op\":" + std::to_string(op.index) + "}");
	}
	void queue_raw_json(uint8_t type, const std::string &json) { data_.push_back(msg(type, json)); }

	void skip(const Op &op, const std::string &why)
	{
		queue(SKIP, "{\"op\":" + std::to_string(op.index) + ",\"why\":" + jsonm::quote(why) + "}");
		final_[op.index] = "skipped";
		emit_file(op.index, "skipped");
	}

	// ---------- the receiver ----------
	void on_file(const jsonm::Value &m)
	{
		const int i = int(m.num("op"));
		if (i < 0 || i >= int(plan_.ops.size())) return;
		const Op &op = plan_.ops[i];
		if (op.kind != "put" || op.dst != me_) return;
		if (rx_active_) { rx_active_ = false; partials_.close(); }
		// (a compact FILE leaves out the file's hash, and the payload's when it is the same: the plan has it)
		if (!op.hash || m.str("hash", *op.hash) != *op.hash) { nak(op, true, "the transfer does not match the plan"); return; }
		rx_buf_.clear();
		rx_method_ = m.str("method");
		rx_payload_hash_ = m.str("payload_hash", *op.hash);
		rx_payload_len_ = int64_t(m.num("payload"));
		rx_base_.reset();
		if (m.get("base") && m.get("base")->kind == jsonm::Value::STR) rx_base_ = m.str("base");
		// what arrives is kept on disk as it comes, so a dropped link resumes here next time (start > 0: we said we hold it)
		const int64_t start = int64_t(m.num("start", 0));
		const std::string meta = "{\"file\":" + jsonm::quote(*op.hash) + ",\"path\":" + jsonm::quote(op.path) + ",\"method\":" + jsonm::quote(rx_method_) +
		                         ",\"payload\":" + std::to_string(rx_payload_len_) + ",\"size\":" + std::to_string(op.size) +
		                         ",\"base\":" + (rx_base_ ? jsonm::quote(*rx_base_) : std::string("null")) + "}";
		std::string err;
		if (!partials_.open(rx_payload_hash_, meta, start, rx_buf_, err)) { nak(op, true, err); return; }
		if (start) emit_("info", "{\"text\":" + jsonm::quote("resuming " + op.path + ": " + std::to_string(start) + " bytes already here") + "}");
		emit_file(op.index, "active");
		rx_active_ = true;
		rx_op_ = op;
	}
	void on_data(int i, uint32_t off, const std::string &dat)
	{
		if (!rx_active_ || rx_op_.index != i) return;
		if (off != rx_buf_.size()) { rx_active_ = false; partials_.drop(rx_payload_hash_); nak(rx_op_, true, "bytes out of order"); return; }
		rx_buf_ += dat;
		partials_.append(dat);
		bytes_recv_ = recv_done_ + (rx_payload_len_ > 0 ? share(rx_op_.size, 0, int64_t(rx_buf_.size()), rx_payload_len_) : 0);
	}
	void on_fend(int i)
	{
		if (!rx_active_ || rx_op_.index != i) return;
		Op op = rx_op_;
		rx_active_ = false;
		partials_.drop(rx_payload_hash_);   // complete (or bad): either way nothing to resume
		if (int64_t(rx_buf_.size()) != rx_payload_len_ || data_hash(rx_buf_) != rx_payload_hash_) { nak(op, true, "bytes do not match their hash"); return; }
		std::string data;
		if (rx_base_) {
			std::string old;
			if (!folder_.read_rel(op.path, old) || data_hash(old) != *rx_base_) { nak(op, true, "the version here is not the delta's base"); return; }
			std::string raw;
			if (!decompress_upto(rx_method_, rx_buf_, size_t(1) << 31, raw) || !delta::apply(old, raw, data)) { nak(op, true, "delta apply failed"); return; }
		} else if (!decompress(rx_method_, rx_buf_, size_t(op.size), data)) { nak(op, true, "decompress failed"); return; }
		if (int64_t(data.size()) != op.size || !op.hash || data_hash(data) != *op.hash) { nak(op, true, "file does not match its hash"); return; }
		recv_done_ += op.size;
		bytes_recv_ = recv_done_;
		if (install(op, data, false))
			for (const Op &dup : dups_[op.index]) install(dup, data, true);
		dups_.erase(op.index);
		progress();
	}

	bool install(const Op &op, const std::string &data, bool local)
	{
		const std::string now = folder_.current_hash(op.path);
		const std::string exp = op.expect ? *op.expect : "";
		if (now != exp) { failed_ct_++; nak(op, false, "changed here during the sync"); final_[op.index] = "failed"; return false; }
		if (!now.empty() && now != DIR_HASH) cache_.add_file(folder_.full(op.path), now);
		if (!folder_.write_atomic(op.path, data, op.mtime)) { failed_ct_++; if (!folder_.why.empty()) winnames::notice(folder_.why); nak(op, false, folder_.why.empty() ? "cannot write it" : "cannot write it: " + folder_.why); final_[op.index] = "failed"; flush_notices(); return false; }
		flush_notices();
		state_.set_base(op.path, op.hash, session_);
		installed_[op.path] = op.hash ? *op.hash : "";
		final_[op.index] = "ok";
		emit_file(op.index, local ? "local" : "ok");
		if (local) local_ct_++; else recv_ct_++;
		queue(ACK, "{\"op\":" + std::to_string(op.index) + "}");
		state_.save();
		return true;
	}

	void nak(const Op &op, bool retry, const std::string &why) { queue(NAK, "{\"op\":" + std::to_string(op.index) + ",\"retry\":" + (retry ? "true" : "false") + ",\"why\":" + jsonm::quote(why) + "}"); if (!retry) { final_[op.index] = "failed"; emit_file(op.index, "failed"); } }

	void do_rename(const Op &op) { folder_.rename_rel(op.path, op.new_); emit_file(op.index, "ok"); flush_notices(); }
	void do_mkdir(const Op &op)
	{
		const std::string cur = folder_.current_hash(op.path);
		if (!cur.empty() && cur != DIR_HASH) { nak(op, false, "a file is in the way"); return; }
		folder_.mkdir_rel(op.path);
		flush_notices();
		state_.set_base(op.path, std::string(DIR_HASH), session_);
		queue(ACK, "{\"op\":" + std::to_string(op.index) + "}");
		emit_file(op.index, "ok");
	}
	void do_delete(const Op &op)
	{
		// a mandatory directory (layout.hpp) the other side deleted (hf-sync, an older Signum): it stays here, and goes
		// back to the other side at the next sync. Never turned into a delete at this end.
		if (o_.layout > 0 && layout::is_mandatory(op.path, o_.layout) && folder_.current_hash(op.path) == DIR_HASH) {
			state_.set_base(op.path, std::nullopt, session_);
			queue(ACK, "{\"op\":" + std::to_string(op.index) + "}");
			emit_file(op.index, "skipped");
			emit_("info", "{\"text\":" + jsonm::quote(op.path + "/ is a folder of the layout: kept here (it goes back to " + peer_ + " at the next sync)") + "}");
			return;
		}
		const std::string cur = folder_.current_hash(op.path);
		const std::string exp = op.expect ? *op.expect : "";
		bool ok = false;
		if (cur.empty()) ok = true;
		else if (cur != exp) { nak(op, false, "changed here during the sync"); return; }
		else if (cur == DIR_HASH) ok = folder_.rmdir_rel(op.path);
		else { cache_.add_file(folder_.full(op.path), cur); ok = folder_.remove_rel(op.path); if (ok) state_.scan_cache.erase(op.path); }
		if (ok) { state_.set_base(op.path, std::nullopt, session_); queue(ACK, "{\"op\":" + std::to_string(op.index) + "}"); emit_file(op.index, "ok"); }
		else nak(op, false, folder_.why.empty() ? "cannot delete" : "cannot delete: " + folder_.why);
		flush_notices();
	}

	// what the folder had to tell the user (a file name Windows cannot hold as it is, a file another program has open):
	// into the sync's event stream, so the GUI shows it, and the log
	void flush_notices() { for (const std::string &n : winnames::take_notices()) emit_("info", "{\"text\":" + jsonm::quote(n) + "}"); }

	// peer's ACK/NAK/SKIP for ops I own (sends, await_local)
	void on_answer(uint8_t t, const jsonm::Value &m)
	{
		const int i = int(m.num("op"));
		if (i < 0 || i >= int(plan_.ops.size())) return;
		const Op &op = plan_.ops[i];
		if (t == SKIP) { if (op.kind == "put" && op.dst == me_) { final_[op.index] = "skipped"; emit_file(op.index, "skipped"); if (rx_active_ && rx_op_.index == op.index) { rx_active_ = false; partials_.close(); } } return; }
		if (op.src != me_ || final_.count(op.index)) return;
		if (t == ACK) {
			if (op.kind == "put") { state_.set_base(op.path, op.hash, session_); sent_ct_++; }
			else if (op.kind == "del") state_.set_base(op.path, std::nullopt, session_);
			else if (op.kind == "mkdir") state_.set_base(op.path, std::string(DIR_HASH), session_);
			final_[op.index] = "ok";
			emit_file(op.index, "ok");
			state_.save();
		} else {   // NAK of my send: resend from start
			if (op.kind == "put" && m.get("retry") && m.get("retry")->b) { resend_full_.insert(op.index); send_ops_.push_back(op); return; }   // re-queue
			final_[op.index] = "failed";
			emit_file(op.index, "failed");
		}
	}

	bool find_local(const std::string &h, std::string &out)
	{
		if (h.empty() || h == DIR_HASH) return false;
		for (auto &kv : local_) if (kv.second.hash == h) { if (folder_.read_rel(kv.first, out) && data_hash(out) == h) return true; }
		auto c = cache_.get(h);
		if (c) { out = *c; return true; }
		return false;
	}

	// ---------- completion ----------
	void check_complete()
	{
		for (int i : waiting_) if (!final_.count(i)) return;
		if (state_done_) return;
		// everything we wait for is settled
		if (role_ == "callee") { queue(BYE, "{\"sent\":" + std::to_string(sent_ct_) + ",\"received\":" + std::to_string(recv_ct_) + "}"); if (ctrl_.empty() && data_.empty() && resend_.empty()) finish("us", ""); else ended_by_ = "us"; }
		else { if (peer_bye_) finish("peer", ""); }
	}

	// ---------- gap recovery ----------
	long gap_seq_ = -1;
	double gap_at_ = -1e9;
	void ask_gap()
	{
		if (ahead_.empty()) return;
		if (gap_seq_ == long(rx_expect_) && now_ - gap_at_ <= 60) return;
		uint16_t first = 0, best = 0xFFFF;
		for (auto &kv : ahead_) { uint16_t dd = uint16_t(kv.first - rx_expect_); if (dd < best) { best = dd; first = kv.first; } }
		gap_seq_ = long(rx_expect_);
		gap_at_ = now_;
		queue(RESEND, "{\"from\":" + std::to_string(rx_expect_) + ",\"to\":" + std::to_string(first) + "}");
	}
	void on_resend(const Frame &f)
	{
		jsonm::Value v;
		if (!parse(f, v)) return;
		const long lo = long(v.num("from", -1));
		const bool has_to = v.get("to") != nullptr;
		const long hi = has_to ? long(v.num("to")) : -1;
		if (lo < 0 || !sent_.count(uint16_t(lo))) return;
		bool on = false;
		for (uint16_t s : order_) { if (s == uint16_t(lo)) on = true; if (!on) continue; if (has_to && s == uint16_t(hi)) break; resend_.push_back(sent_[s]); }
	}

	void remember(uint16_t seq, const std::string &raw) { sent_[seq] = raw; order_.push_back(seq); while (order_.size() > 4096) { sent_.erase(order_.front()); order_.pop_front(); } }

	void flush()
	{
		while (!resend_.empty()) { wire_out_ += int64_t(resend_.front().size()); since_pending_ += int64_t(resend_.front().size()); out(resend_.front()); resend_.pop_front(); }
		auto emit_frame = [&](uint8_t type, const std::string &pay, int64_t equiv = 0) {
			std::string raw;
			if (out_of_band(type)) raw = encode(type, 0, pay);
			else { const uint16_t seq = tx_seq_; tx_seq_ = uint16_t(tx_seq_ + 1); raw = encode(type, seq, pay); remember(seq, raw); }
			if (equiv > 0) inflight_.push_back({wire_out_, wire_out_ + int64_t(raw.size()), equiv});
			wire_out_ += int64_t(raw.size());
			since_pending_ += int64_t(raw.size());
			out(raw);
		};
		// control goes ahead of data; in compact mode, messages next to each other share a PACK frame
		std::vector<Out> go(std::make_move_iterator(ctrl_.begin()), std::make_move_iterator(ctrl_.end()));
		ctrl_.clear();
		for (size_t budget = 64; !data_.empty() && budget; budget--) { go.push_back(std::move(data_.front())); data_.pop_front(); }
		const size_t cap = size_t(std::max(256, o_.frame_bytes + 128));
		for (size_t i = 0; i < go.size();) {
			if (!go[i].packed) { emit_frame(go[i].type, go[i].payload, go[i].equiv); i++; continue; }
			std::string pay(1, char(cx::VERSION));
			int64_t eq = 0;
			do { pay += go[i].payload; eq += go[i].equiv; i++; } while (i < go.size() && go[i].packed && pay.size() + go[i].payload.size() <= cap);
			emit_frame(PACK, pay, eq);
		}
		// after sending, if the callee has queued BYE and everything is out, we are done
		if (ended_by_ == "us" && role_ == "callee" && ctrl_.empty() && data_.empty() && resend_.empty() && !state_done_) finish("us", "");
	}

	// the file bytes a slice [a, b) of an n-byte payload stands for, of a `size`-byte file (slices add up exactly)
	static int64_t share(int64_t size, int64_t a, int64_t b, int64_t n) { return n > 0 ? (size * b) / n - (size * a) / n : 0; }
	void recount_total()
	{
		int64_t s = 0;
		for (const Op &op : send_ops_) if (peer_need_.count(op.index) || !have_need_) s += op.size;
		bytes_total_ = s + recv_total_;
	}
	// what the link has acknowledged moves the sent count (the link's held/unsent/unacked bytes are not sent yet)
	void account_tx()
	{
		const int64_t acked = wire_out_ - std::min<int64_t>(int64_t(tx_pending_) + since_pending_, wire_out_);
		while (!inflight_.empty() && inflight_.front().end <= acked) { sent_done_ += inflight_.front().equiv; inflight_.pop_front(); }
		int64_t part = 0;   // the frame the link is part way through: what of it is acknowledged (every ARQ cycle moves it)
		if (!inflight_.empty() && acked > inflight_.front().start) {
			const Inflight &f = inflight_.front();
			part = share(f.equiv, 0, acked - f.start, f.end - f.start);
		}
		bytes_sent_ = std::min(sent_done_ + part, bytes_total_ - recv_total_);   // a file sent again (NAK) does not count twice
		// receiving: the frame being assembled counts as it arrives, not only once complete
		if (rx_active_ && rx_payload_len_ > 0) {
			const int64_t got = std::min<int64_t>(rx_payload_len_, int64_t(rx_buf_.size() + scanner_.buffered()));
			bytes_recv_ = recv_done_ + share(rx_op_.size, 0, got, rx_payload_len_);
		}
	}
	void progress()
	{
		const std::string j = std::string("{\"files_done\":") + std::to_string(recv_ct_ + sent_ct_ + local_ct_) + ",\"sent\":" + std::to_string(sent_ct_) +
		                      ",\"received\":" + std::to_string(recv_ct_) + ",\"local\":" + std::to_string(local_ct_) +
		                      ",\"bytes_sent\":" + std::to_string(bytes_sent_) + ",\"bytes_recv\":" + std::to_string(bytes_recv_) +
		                      ",\"bytes_total\":" + std::to_string(bytes_total_) + ",\"send_total\":" + std::to_string(bytes_total_ - recv_total_) +
		                      ",\"recv_total\":" + std::to_string(recv_total_) + "}";
		if (j == last_prog_json_) return;   // sent whenever a count moves: each acknowledged / received burst
		last_prog_json_ = j;
		emit_("progress", j);
	}
	// one file's status changed (the GUI's per-file list): queued (in "plan") -> active -> ok/local/skipped/failed.
	void emit_file(int idx, const char *status) { emit_("file", std::string("{\"op\":") + std::to_string(idx) + ",\"status\":\"" + status + "\"}"); }

	// At the end: every file both sides agree on goes into the cache (hf_sync session._cache_agreed), so the next
	// edit of it can go as a delta against this version, and a later move, rename, revert or restore needs no
	// transfer. Files already cached cost nothing; the cache's limits are applied after.
	void cache_agreed()
	{
		for (const auto &kv : state_.live_base()) {
			const std::string &p = kv.first, &h = kv.second;
			if (h.empty() || h == DIR_HASH || cache_.has(h)) continue;
			auto in = installed_.find(p);
			auto lo = local_.find(p);
			if ((in != installed_.end() && in->second == h) || (lo != local_.end() && lo->second.hash == h)) cache_.add_file(folder_.full(p), h);
		}
		cache_.prune();
		cache_.save();
	}

	void finish(const std::string &by, const std::string &err)
	{
		if (state_done_) return;
		if (ended_by_.empty()) ended_by_ = by;
		if (!err.empty() && error_.empty()) error_ = err;
		state_done_ = true;
		state_.save();
		partials_.close();
		if (planned_ && !o_.dry_run) cache_agreed();
		// what this station held back, and what the other one said it held back: in the end line, never silent
		const std::string mine = checks_ ? checks_->summary() : std::string();
		emit_("ended", "{\"by\":" + jsonm::quote(ended_by_) + ",\"error\":" + jsonm::quote(error_) + ",\"sent\":" + std::to_string(sent_ct_) +
		                   ",\"received\":" + std::to_string(recv_ct_) + ",\"local\":" + std::to_string(local_ct_) + ",\"failed\":" + std::to_string(failed_ct_) +
		                   ",\"not_sent\":" + jsonm::quote(mine) + ",\"peer_not_sent\":" + jsonm::quote(peer_held_) + ",\"compact\":" + (compact_ ? "true" : "false") + ",\"layout\":" + std::to_string(lay_) + "}");
	}
};

}  // namespace hfsync
