// session.hpp: one chat session over one link — the protocol engine, wire-compatible with hf-tools/chat
// (hf_chat/session.py). Spec: research/chat-interop.md.
//
// Both sides run the same steps: PAD + HELLO, then exchange queued messages as numbered MSG frames, each
// acknowledged (ACK makes it "delivered"); PING keeps a quiet link up; RESEND recovers a numbering gap or a
// frame lost at the tail; BYE ends the conversation on the link. Driven by the host in one thread: feed() the
// received bytes, tick() for the timers and to flush outgoing frames; it never blocks and owns no socket.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "frame.hpp"
#include "store.hpp"
#include "../util/flavors.hpp"
#include "../util/json_mini.hpp"

#include <deque>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace chat {

struct Options {
	double idle = 600;                   // end the link after this long with no message either way (0: never); PINGs do not count
	double keepalive = 30;               // PING after this long with nothing sent or received (0: never)
	double answer_timeout = 90;          // nothing at all received this long after the link came up: RESEND 0
	int answer_tries = 3;
	double ack_wait = 180;               // when ending: give up waiting for the acknowledgements after this without progress
	double tail_wait = 10;               // a frame rejected by CRC and the link quiet this long: ask for it
	double timeout = 600;                // no progress this long while an ACK is owed: give up the link
	int max_attempts = 3;                // links a message may go out on without an ACK before it is `failed`
	bool once = false;                   // end when this side's queue is delivered and the peer's announced arrived
	int proto = 1;
	std::string app = "signum";
};

using SendFn = std::function<void(const std::string &bytes)>;             // bytes to the link
using EventFn = std::function<void(const std::string &kind, const std::string &json)>;   // for the GUI/log

// kinds: "hello" {peer,pending}, "message" {message:...}, "status" {message:...}, "info" {text},
//        "ended" {by,error,sent,delivered,received}
class Session {
public:
	Session(std::string role, std::string mycall, std::string peer, Conversation &conv, Options opts, SendFn send, EventFn emit)
	    : role_(std::move(role)), mycall_(up(mycall)), peer_(up(peer)), conv_(conv), o_(std::move(opts)),
	      send_(std::move(send)), emit_(std::move(emit)) {}

	// The link is CONNECTED: start the session (resets per-link state).
	void link_up(double now)
	{
		tx_seq_ = 0;
		rx_expect_ = 0;
		scanner_ = Scanner{};
		ctrl_.clear();
		resend_.clear();
		sent_.clear();
		order_.clear();
		ahead_.clear();
		inflight_.clear();
		peer_hello_valid_ = false;
		peer_bye_ = bye_sent_ = false;
		end_req_.clear();
		ended_by_.clear();
		error_.clear();
		got_any_ = false;
		hello_tries_ = 0;
		peer_announced_ = peer_arrived_ = 0;
		bad_seen_ = 0;
		bad_since_ = -1;
		bad_tries_ = 0;
		bad_expect_ = 0;
		tail_asked_ = -1e9;
		gap_asked_seq_ = -1;
		gap_asked_at_ = -1e9;
		sent_ct_ = delivered_ct_ = received_ct_ = dup_ct_ = failed_ct_ = 0;
		last_activity_ = last_traffic_ = progress_ = link_up_at_ = now;
		state_ = CHAT_WAIT_HELLO;
		send_(pad());
		queue(HELLO, "{\"proto\":" + std::to_string(o_.proto) + ",\"app\":" + jsonm::quote(o_.app) + ",\"call\":" +
		                 jsonm::quote(mycall_) + ",\"peer\":" + jsonm::quote(peer_) + ",\"role\":" + jsonm::quote(role_) +
		                 ",\"pending\":" + std::to_string(conv_.queued().size()) + ",\"fl\":" + jsonm::quote(signum::flavor::mine()) + "}");   // (fl: compatibility.md)
	}

	// Received link bytes.
	void feed(const std::string &bytes, double now)
	{
		if (!bytes.empty()) last_traffic_ = now;
		for (const Frame &f : scanner_.feed(bytes)) on_frame(f, now);
	}

	// Timers and the outgoing flush. Call often (e.g. every 0.25-1 s) and right after feed().
	void tick(double now)
	{
		if (state_ == DONE) { flush_out(now); return; }

		// the HELLO handshake
		if (state_ == CHAT_WAIT_HELLO) {
			if (peer_hello_valid_) { state_ = CHAT; }
			else if (!error_.empty()) { finish("us", now); flush_out(now); return; }
			else if (now - link_up_at_ - hello_tries_ * o_.answer_timeout > o_.answer_timeout) {
				if (hello_tries_ >= o_.answer_tries) { error_ = "no chat program answered at " + peer_; finish("link", now); flush_out(now); return; }
				hello_tries_++;
				emit_("info", "{\"text\":\"nothing from " + peer_ + " yet: asking again (" + std::to_string(hello_tries_) + " of " + std::to_string(o_.answer_tries) + ")\"}");
				queue(RESEND, "{\"from\":0}");
			}
		}

		if (state_ == CHAT) {
			send_queued(now);
			std::string reason = end_req_;
			if (reason.empty() && peer_bye_) reason = "peer";
			if (reason.empty() && o_.once && inflight_.empty() && conv_.queued().empty() && peer_arrived_ >= peer_announced_) reason = "done";
			if (reason.empty() && o_.idle > 0 && now - last_activity_ > o_.idle && inflight_.empty() && conv_.queued().empty()) reason = "idle";
			if (!reason.empty()) {
				const bool waiting = !inflight_.empty() && (now - last_traffic_) < o_.ack_wait && reason != "peer";
				if (waiting) { /* let the acknowledgements come first */ }
				else {
					ended_by_ = reason;
					if (reason != "peer") { bye_sent_ = true; queue(BYE, "{\"why\":" + jsonm::quote(reason) + "}"); }
					state_ = ENDING;
				}
			} else {
				if (!inflight_.empty() && now - progress_ > o_.timeout) { error_ = "no progress on the link while waiting for acknowledgements"; finish("link", now); flush_out(now); return; }
				if (o_.keepalive > 0 && now - last_traffic_ > o_.keepalive && ctrl_.empty() && resend_.empty()) {
					queue(PING, "{\"next\":" + std::to_string(tx_seq_) + "}");
				}
				tail_check(now);
			}
		}

		flush_out(now);

		if (state_ == ENDING && ctrl_.empty() && resend_.empty()) {
			// our BYE and any pending ACKs have gone out; we are done (the host disconnects the link)
			finish(ended_by_.empty() ? "us" : ended_by_, now);
		}
	}

	// The user wrote a message (stored queued; sent at once if a link is up).
	Message *type_message(const std::string &text, double now = -1)
	{
		Message *m = conv_.add_out(text, now < 0 ? -1 : now);
		if (m) emit_("status", "{\"message\":" + m->json() + "}");
		return m;
	}

	void request_end(const std::string &reason, double now) { if (end_req_.empty()) end_req_ = reason; tick_wake(now); }

	// The link dropped or was disconnected: finalize. Messages sent-but-not-acked go back to queued (attempt+1)
	// or become failed after max_attempts.
	void link_down(double now)
	{
		for (const std::string &id : inflight_) {
			Message *m = conv_.get(id);
			if (!m || m->status != SENT) continue;
			const int at = m->attempts + 1;
			if (at >= o_.max_attempts) { conv_.set_status(id, FAILED, at); failed_ct_++; }
			else conv_.set_status(id, QUEUED, at);
			if (Message *u = conv_.get(id)) emit_("status", "{\"message\":" + u->json() + "}");
		}
		inflight_.clear();
		if (state_ != DONE) finish(ended_by_.empty() ? (error_.empty() ? "link" : "link") : ended_by_, now);
	}

	bool done() const { return state_ == DONE; }
	const std::string &ended_by() const { return ended_by_; }
	const std::string &error() const { return error_; }
	long sent_ct() const { return sent_ct_; }
	long delivered_ct() const { return delivered_ct_; }
	long received_ct() const { return received_ct_; }

private:
	enum State { CHAT_WAIT_HELLO, CHAT, ENDING, DONE };

	std::string role_, mycall_, peer_;
	Conversation &conv_;
	Options o_;
	SendFn send_;
	EventFn emit_;

	State state_ = CHAT_WAIT_HELLO;
	Scanner scanner_;
	uint16_t tx_seq_ = 0, rx_expect_ = 0;
	std::deque<std::pair<uint8_t, std::string>> ctrl_;        // (type, payload) to send
	std::deque<std::string> resend_;                          // already-encoded frames to resend (priority)
	std::unordered_map<uint16_t, std::string> sent_;          // seq -> encoded frame (for RESEND)
	std::deque<uint16_t> order_;                              // insertion order of kept seqs (last 256)
	std::unordered_map<uint16_t, Frame> ahead_;              // frames received ahead of rx_expect
	std::unordered_set<std::string> inflight_;               // message ids sent on this link, no ACK yet

	bool peer_hello_valid_ = false, peer_bye_ = false, bye_sent_ = false, got_any_ = false;
	std::string end_req_, ended_by_, error_;
	int hello_tries_ = 0, peer_announced_ = 0, peer_arrived_ = 0;
	long bad_seen_ = 0;
	double bad_since_ = -1;
	int bad_tries_ = 0;
	uint16_t bad_expect_ = 0;
	double tail_asked_ = -1e9;
	long gap_asked_seq_ = -1;
	double gap_asked_at_ = -1e9;
	long sent_ct_ = 0, delivered_ct_ = 0, received_ct_ = 0, dup_ct_ = 0, failed_ct_ = 0;
	double last_activity_ = 0, last_traffic_ = 0, progress_ = 0, link_up_at_ = 0;

	static std::string up(const std::string &s) { std::string r = s; for (char &c : r) c = char(std::toupper((unsigned char)c)); return r; }
	static std::string base(const std::string &call) { return call.substr(0, call.find('-')); }

	void queue(uint8_t type, const std::string &json) { ctrl_.push_back({type, pack_json(json)}); }
	void tick_wake(double) {}                                 // (the host ticks us; nothing to signal)

	void remember(uint16_t seq, const std::string &raw)
	{
		sent_[seq] = raw;
		order_.push_back(seq);
		while (order_.size() > 256) { sent_.erase(order_.front()); order_.pop_front(); }
	}

	void flush_out(double now)
	{
		while (!resend_.empty()) { send_(resend_.front()); last_traffic_ = now; resend_.pop_front(); }
		while (!ctrl_.empty()) {
			const uint8_t type = ctrl_.front().first;
			const std::string pay = ctrl_.front().second;
			ctrl_.pop_front();
			std::string raw;
			if (out_of_band(type)) raw = encode(type, 0, pay);
			else {
				const uint16_t seq = tx_seq_;
				tx_seq_ = uint16_t(tx_seq_ + 1);
				raw = encode(type, seq, pay);
				remember(seq, raw);
			}
			send_(raw);
			last_traffic_ = now;
			if (type != PING) progress_ = now;
		}
	}

	void send_queued(double now)
	{
		for (Message *m : conv_.queued()) {
			if (inflight_.count(m->id)) continue;
			char tb[64];
			std::snprintf(tb, sizeof tb, "%.3f", m->ts);
			queue(MSG, "{\"id\":" + jsonm::quote(m->id) + ",\"ts\":" + tb + ",\"text\":" + jsonm::quote(m->text) + "}");
			inflight_.insert(m->id);
			conv_.set_status(m->id, SENT);
			sent_ct_++;
			last_activity_ = now;
			if (Message *u = conv_.get(m->id)) emit_("status", "{\"message\":" + u->json() + "}");
		}
	}

	bool parse(const Frame &f, jsonm::Value &v)
	{
		std::string j;
		return unpack_json(f.payload, j) && jsonm::parse(j, v) && v.kind == jsonm::Value::OBJ;
	}

	void on_frame(const Frame &f, double now)
	{
		got_any_ = true;
		if (f.type == RESEND) {
			jsonm::Value v;
			if (!parse(f, v)) return;
			const long lo = long(v.num("from", -1));
			const bool has_to = v.get("to") != nullptr;
			const long hi = has_to ? long(v.num("to")) : -1;
			if (lo < 0) return;
			if (!sent_.count(uint16_t(lo))) {
				if (uint16_t(lo) == tx_seq_) return;         // nothing at that seq yet: benign
				error_ = "the other side asks again for frame " + std::to_string(lo) + ", no longer kept";
				queue(ERROR, "{\"why\":" + jsonm::quote(error_) + "}");
				return;
			}
			bool on = false;
			for (uint16_t s : order_) {
				if (s == uint16_t(lo)) on = true;
				if (!on) continue;
				if (has_to && s == uint16_t(hi)) break;
				resend_.push_back(sent_[s]);
			}
			return;
		}
		if (f.type == PING) {
			jsonm::Value v;
			if (!f.payload.empty() && parse(f, v) && v.get("next")) {
				const uint16_t nxt = uint16_t(long(v.num("next")));
				const uint16_t d = uint16_t(nxt - rx_expect_);
				if (d > 0 && d < 0x8000) ask_tail(now);       // the peer sent frames that never arrived (tail lost)
			}
			return;
		}
		progress_ = now;
		if (f.type == ERROR) {
			jsonm::Value v;
			std::string why = parse(f, v) ? v.str("why") : "";
			error_ = "the other side stopped: " + why;
			finish("link", now);
			return;
		}
		// in-band (HELLO, MSG, ACK, BYE): ordered by seq
		const uint16_t d = uint16_t(f.seq - rx_expect_);
		if (d >= 0x8000) return;                              // already received (after a RESEND)
		if (d > 0) {
			if (d < 512 && ahead_.size() < 512) ahead_[f.seq] = f;
			ask_gap(now);
			return;
		}
		deliver(f, now);
		while (ahead_.count(rx_expect_)) { Frame nf = ahead_[rx_expect_]; ahead_.erase(rx_expect_); deliver(nf, now); }
		if (!ahead_.empty()) ask_gap(now);
	}

	// A HELLO refused: say why to the other side too (an ERROR frame), so neither end is left with a bare hang-up
	void refuse_hello(const std::string &why)
	{
		error_ = why;
		queue(ERROR, "{\"why\":" + jsonm::quote(why) + "}");
	}

	void deliver(const Frame &f, double now)
	{
		rx_expect_ = uint16_t(rx_expect_ + 1);
		last_activity_ = now;
		jsonm::Value v;
		if (!parse(f, v)) { error_ = "a damaged frame"; finish("link", now); return; }
		if (f.type == HELLO) {
			if (int(v.num("proto", -1)) != o_.proto) { refuse_hello("protocol mismatch: update both"); return; }
			// the network flavor (docs/md/compatibility.md; none said: hf-chat or an older Signum, judged by proto alone)
			if (const jsonm::Value *fl = v.get("fl"))
				if (const std::string w = signum::flavor::judge(signum::flavor::parse(fl), peer_); !w.empty()) { refuse_hello("network flavor: " + w); return; }
			const std::string their = up(v.str("call"));
			if (!their.empty() && base(their) != base(peer_)) { refuse_hello("the other side says it is " + their + ", not " + peer_); return; }
			const std::string theirpeer = up(v.str("peer"));
			if (!theirpeer.empty() && base(theirpeer) != base(mycall_)) { refuse_hello("the other side expected " + theirpeer); return; }
			peer_announced_ = int(v.num("pending", 0));
			peer_hello_valid_ = true;
			emit_("hello", "{\"peer\":" + jsonm::quote(peer_) + ",\"pending\":" + std::to_string(peer_announced_) + "}");
		} else if (f.type == MSG) {
			const std::string id = v.str("id"), text = v.str("text");
			const double ts = v.num("ts", now_s());
			Message *m = conv_.add_in(id, text, ts, now);
			if (!m) dup_ct_++;
			else { received_ct_++; emit_("message", "{\"message\":" + m->json() + "}"); }
			peer_arrived_++;
			queue(ACK, "{\"ids\":[" + jsonm::quote(id) + "]}");
		} else if (f.type == ACK) {
			const jsonm::Value *ids = v.get("ids");
			if (ids && ids->kind == jsonm::Value::ARR) {
				for (const jsonm::Value &e : ids->a) {
					if (e.kind != jsonm::Value::STR) continue;
					inflight_.erase(e.s);
					Message *cur = conv_.get(e.s);
					if (cur && cur->dir == "out" && (cur->status == SENT || cur->status == QUEUED)) {
						conv_.set_status(cur->id, DELIVERED);
						delivered_ct_++;
						emit_("status", "{\"message\":" + conv_.get(cur->id)->json() + "}");
					}
				}
			}
		} else if (f.type == BYE) {
			peer_bye_ = true;
		}
	}

	void ask_gap(double now)
	{
		if (ahead_.empty()) return;
		if (gap_asked_seq_ == long(rx_expect_) && now - gap_asked_at_ <= 60) return;
		uint16_t first = 0;
		uint16_t best = 0xFFFF;
		for (const auto &kv : ahead_) { uint16_t dd = uint16_t(kv.first - rx_expect_); if (dd < best) { best = dd; first = kv.first; } }
		gap_asked_seq_ = long(rx_expect_);
		gap_asked_at_ = now;
		queue(RESEND, "{\"from\":" + std::to_string(rx_expect_) + ",\"to\":" + std::to_string(first) + "}");
	}

	void ask_tail(double now)
	{
		if (!ahead_.empty()) { ask_gap(now); return; }
		if (now - tail_asked_ < 10) return;
		tail_asked_ = now;
		queue(RESEND, "{\"from\":" + std::to_string(rx_expect_) + "}");
	}

	void tail_check(double now)
	{
		if (scanner_.bad != bad_seen_) { bad_seen_ = scanner_.bad; bad_since_ = now; bad_tries_ = 0; bad_expect_ = rx_expect_; }
		if (bad_since_ < 0) return;
		if (rx_expect_ != bad_expect_ || bad_tries_ >= 5) { bad_since_ = -1; return; }
		if (now - last_traffic_ >= o_.tail_wait && now - bad_since_ >= o_.tail_wait) {
			bad_tries_++;
			bad_since_ = now;
			tail_asked_ = -1e9;
			ask_tail(now);
		}
	}

	void finish(const std::string &by, double now)
	{
		if (state_ == DONE) return;
		if (ended_by_.empty()) ended_by_ = by;
		state_ = DONE;
		(void)now;
		emit_("ended", "{\"by\":" + jsonm::quote(ended_by_) + ",\"error\":" + jsonm::quote(error_) + ",\"sent\":" +
		                   std::to_string(sent_ct_) + ",\"delivered\":" + std::to_string(delivered_ct_) + ",\"received\":" +
		                   std::to_string(received_ct_) + "}");
	}
};

}  // namespace chat
