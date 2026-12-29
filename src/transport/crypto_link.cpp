// crypto_link.cpp: the wrappers around an external modem's link (crypto_link.hpp) and the Hub's part in them: which
// link is wrapped how, placing a call through the wrapper, holding an incoming link until it is secure.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "crypto_link.hpp"

#include <algorithm>

namespace signum::transport {

namespace sc = signum::crypto;

std::string payload_refusal(const std::string &why)
{
	std::string t;
	for (char c : why.substr(0, 300)) t += (c >= 32 && c < 127) ? c : '?';
	std::string f(sc::kPayloadMarker, sc::kPayloadMarkerLen);
	f.push_back('E');
	f.push_back(char((t.size() >> 8) & 0xFF));
	f.push_back(char(t.size() & 0xFF));
	return f + t;
}

// ---- what protects a link, for the status ------------------------------------------------------------------------------
std::string Info::protection_word() const
{
	if (!protection.empty()) return protection;
	if (transport == "internet" && encrypted) return "internet";
	if (transport == "rf-ip" && authenticated) return "rf-ip";
	if (!modem_crypto.empty() && encrypted) return "native";
	return "none";
}

std::string Info::protection_text() const
{
	const std::string w = protection_word();
	const std::string key = sas.empty() ? std::string() : ", SAS " + sas;
	if (w == "payload") return std::string("encrypted: Signum payload (AES-256-GCM") + (pq ? ", post-quantum" : "") + ") inside the modem's link" + key;
	if (w == "payload-verify") return std::string("identity checked: Signum payload verify, data IN CLEAR") + (signed_records ? ", every record tagged" : "") + key;
	if (w == "native") return "encrypted by the modem (" + (modem_crypto.empty() ? std::string("its own") : "wrol-xara " + modem_crypto) + ")" + key;
	if (w == "link") return "encrypted: Signum's own link" + (detail.empty() ? std::string() : " (" + detail + ")");
	if (w == "link-verify") return "identity checked: Signum's own link, data in clear" + (detail.empty() ? std::string() : " (" + detail + ")");
	if (w == "link-otp") return "encrypted: Signum's own link, one-time pad" + (detail.empty() ? std::string() : " (" + detail + ")");
	if (w == "internet") return std::string("encrypted: internet (Noise") + (pq ? ", post-quantum" : "") + ")";
	if (w == "rf-ip") return std::string("identity checked: rf-ip, data in clear") + (signed_records ? ", every record tagged" : "");
	return "not encrypted";
}

// ---- the guard (the switch off or signing) ----------------------------------------------------------------------------
Link::View GuardLink::view() const
{
	View v = in_->view();
	if (started_) v.state = st_;
	return v;
}

void GuardLink::look()
{
	if (decided_ || tripped_) return;
	const size_t stem = sc::kPayloadMarkerStemLen;
	const size_t k = std::min(buf_.size(), stem);
	if (buf_.compare(0, k, sc::kPayloadMarkerStem, k) != 0) { decided_ = true; return; }   // not the marker: a plain stream
	if (buf_.size() < stem) return;                                                       // (could still be)
	// The other station opens with the payload marker: it requires encryption or the identity check. Its first frame
	// (after the 14-byte marker) says which, or why it refuses: wait for it (a few bytes more), then end the link.
	const size_t at = sc::kPayloadMarkerLen;
	std::string what;
	if (buf_.size() >= at + 3) {
		const size_t len = (size_t(uint8_t(buf_[at + 1])) << 8) | uint8_t(buf_[at + 2]);
		if (buf_.size() < at + 3 + len && buf_.size() < 4096) return;
		const std::string body = buf_.substr(at + 3, std::min(len, buf_.size() - at - 3));
		if (buf_[at] == 'E') {
			for (char c : body) what += (c >= 32 && c < 127) ? c : '?';
			why_ = "the other station ended the link, saying: " + what;
		} else if (buf_[at] == 'P' && body.size() >= 2) what = body[1] == 'V' ? "the identity check (--encryption verify)" : "encryption (--encryption on)";
	} else return;
	tripped_ = true;
	if (why_.empty()) {
		const std::string mine = signum::crypto::PayloadPolicy::need_name(signum::crypto::PayloadPolicy::NONE);
		why_ = "the other station requires " + (what.empty() ? std::string("Signum's payload encryption") : what) + " on this modem, and this station has it " + mine +
		       ": the link is ended. Switch it on here too (the same --encryption as the other station) to link with it";
		in_->send(payload_refusal("this station has encryption " + mine + " (the switch), so it cannot take a protected link: switch it on there, or link with the same setting"));
	}
	buf_.clear();
	say(why_);
	in_->disconnect();
}

std::string GuardLink::take_rx()
{
	std::string r = in_->take_rx();
	if (decided_) { nrx_ += int64_t(r.size()); return r; }
	if (tripped_) return std::string();
	buf_ += r;
	look();
	if (!decided_) return std::string();
	r.swap(buf_);
	buf_.clear();
	nrx_ += int64_t(r.size());
	return r;
}

void GuardLink::pump(double)
{
	const View v = in_->view();
	if (!started_) started_ = true;
	if (v.state == State::CONNECTED && t_up_ == 0) t_up_ = in_->up_at() > 0 ? in_->up_at() : mono_now();
	if (v.state == State::STANDBY) {
		if (why_.empty()) why_ = in_->why();
		st_ = State::STANDBY;
		return;
	}
	// tripped: over for the user at once (the modem still delivers the refusal and ends its link by itself)
	st_ = tripped_ ? State::STANDBY : v.state;
}

// ---- otp: refused over an external modem ------------------------------------------------------------------------------
void RefuseLink::pump(double)
{
	const View v = in_->view();
	started_ = true;
	if (v.state == State::STANDBY) { if (why_.empty()) why_ = reason_; st_ = State::STANDBY; return; }
	st_ = State::CALLING;
	if (v.state == State::CONNECTED && !told_) {
		told_ = true;
		in_->send(payload_refusal(reason_));
		in_->disconnect();
		say(reason_);
	}
}

#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
// ---- the payload encryption ---------------------------------------------------------------------------------------------
PayloadLink::PayloadLink(std::shared_ptr<Link> in, const sc::PayloadPolicy &pol, bool caller, const std::string &mycall, const std::string &target, const std::string &modem)
    : WrapLink(std::move(in)), ch_(caller, pol, mycall, target), modem_(modem), caller_(caller)
{
}

Link::View PayloadLink::view() const
{
	View v = in_->view();
	v.state = st_;
	v.caller = caller_;
	if (!ch_.peer_call().empty()) v.remote = ch_.peer_call();
	v.tx_pending = ch_.held() + ch_.out.size() + v.tx_pending;
	return v;
}

std::string PayloadLink::state_word() const
{
	if (ch_.failed()) return "failed";
	if (ch_.up()) return "secure";
	if (ch_.st() != sc::PayloadChannel::START) return "handshake";
	return "";
}

Info PayloadLink::info() const
{
	Info i = in_->info();
	const bool up = ch_.up();
	i.encrypted = up && ch_.encrypt();
	i.authenticated = up && ch_.peer_verified();
	i.signed_records = up && !ch_.encrypt() && ch_.signed_records();
	i.pq = up && ch_.pq();
	i.peer_key = ch_.peer_fp();
	i.sas = ch_.sas();
	i.protection = ch_.encrypt() ? "payload" : "payload-verify";
	i.crypto_state = state_word();
	return i;
}

void PayloadLink::pump(double now)
{
	if (st_ == State::STANDBY && started_) return;
	started_ = true;
	const View v = in_->view();
	auto end_now = [&](const std::string &w) {
		if (why_.empty()) why_ = w;
		st_ = State::STANDBY;
	};
	if (v.state == State::STANDBY) {
		// what came with the end (the other station's reason, its last records) first
		if (ch_.st() != sc::PayloadChannel::START) { const std::string r = in_->take_rx(); if (!r.empty()) ch_.feed(r, now); }
		std::string w = ch_.why();
		if (w.empty()) w = in_->why();
		if (w.empty() && st_ == State::CONNECTED && !ch_.peer_closed() && !want_close_)
			w = "the link ended without the other station's end record: it was cut off (what it had sent may be incomplete)";
		if (w.empty() && st_ != State::CONNECTED) w = "the link ended before the " + std::string(ch_.encrypt() ? "encryption" : "identity-check") + " handshake was complete";
		if (st_ != State::CONNECTED && !said_fail_ && !w.empty()) { said_fail_ = true; say(modem_ + ": " + (ch_.encrypt() ? "payload encryption" : "payload identity check") + " with " + (v.remote.empty() ? std::string("the other station") : v.remote) + " failed: " + w); }
		end_now(w);
		return;
	}
	if (v.state == State::CALLING) { st_ = State::CALLING; return; }
	// the modem's link is up: the session runs over it
	if (ch_.st() == sc::PayloadChannel::START) {
		t_start_ = now;
		ch_.start(now);
		say(modem_ + ": " + (caller_ ? "link to " : "link from ") + (v.remote.empty() ? std::string("?") : v.remote) + " up: Signum's payload " +
		    (ch_.encrypt() ? "encryption" : "identity check") + " starts (no user data until it is done)");
	}
	const std::string r = in_->take_rx();
	if (!r.empty()) ch_.feed(r, now);
	ch_.tick(now);
	if (ch_.failed()) {
		if (!ch_.out.empty()) { in_->send(ch_.out); ch_.out.clear(); }   // (the reason only)
		if (!said_fail_) { said_fail_ = true; say(modem_ + ": " + (ch_.encrypt() ? "payload encryption" : "payload identity check") + " with " + (v.remote.empty() ? std::string("the other station") : v.remote) + " FAILED: " + ch_.why()); }
		in_->disconnect();   // (orderly: the reason is delivered first)
		end_now(ch_.why());
		return;
	}
	if (ch_.up() && st_ != State::CONNECTED) {
		st_ = State::CONNECTED;
		t_up_ = now;
		if (!said_up_) {
			said_up_ = true;
			say(modem_ + ": " + (ch_.encrypt() ? "ENCRYPTED (Signum payload, " + std::string(ch_.pq() ? "X25519 + ML-KEM-768" : "X25519") + ", AES-256-GCM" : std::string("IDENTITY VERIFIED (Signum payload verify, DATA IN CLEAR")) +
			    ", " + ch_.pattern() + (ch_.compressing() ? ", zstd+en1" : "") + (!ch_.encrypt() ? (ch_.signed_records() ? ", every record tagged" : ", checked at link start only") : "") +
			    ") with " + ch_.peer_call() + " in " + num(now - t_start_, 1) + " s. SAS " + ch_.sas() + (ch_.peer_fp().empty() ? std::string() : ", their key " + ch_.peer_fp()) +
			    (ch_.key_note().empty() ? std::string() : " (" + ch_.key_note() + ")") +
			    ". The modem's own connect, its headers, the call signs, timing and sizes are NOT hidden");
		}
	} else if (!ch_.up()) st_ = State::CALLING;
	// records while the modem has room, then everything made to the modem
	const size_t pend = in_->view().tx_pending;
	ch_.pump(pend >= kWindow ? 0 : kWindow - pend);
	if (!ch_.out.empty()) { in_->send(ch_.out); ch_.out.clear(); }
	if (ch_.failed()) { in_->disconnect(); end_now(ch_.why()); return; }
	// the orderly end: the end record delivered (the modem's buffer empty) before the modem's own disconnect, at most 30 s
	if (want_close_ && ch_.close_sent() && !disc_sent_) {
		if (close_t_ < 0) close_t_ = now;
		if (in_->view().tx_pending == 0 || now - close_t_ > 30) { disc_sent_ = true; in_->disconnect(); }
	}
}
#endif

// ---- the Hub's part ---------------------------------------------------------------------------------------------------
bool external_modem(const Adapter &a)
{
	const std::string f = Hub::family_of(a);
	return f == "vara" || f == "ardop" || f == "kiss" || f == "agw" || f == "scs";
}

bool Hub::policy(sc::PayloadPolicy &p) const
{
	p = sc::PayloadPolicy();
	if (!payload || !payload(p)) { p = sc::PayloadPolicy(); return false; }
	p.xx_next = const_cast<std::set<std::string> *>(&xx_next_);
	return true;
}

std::shared_ptr<Link> Hub::wrap(const std::shared_ptr<Link> &l, Adapter &ad, bool caller, const std::string &peer, std::string &err)
{
	(void)peer;   // (used only in a build with encryption)
	if (!l || !external_modem(ad)) return l;
	sc::PayloadPolicy p;
	policy(p);
	std::shared_ptr<WrapLink> w;
	if (p.need == sc::PayloadPolicy::REFUSE) {
		const std::string why = p.refuse_why.empty() ? "this station's switch allows no link over " + ad.name() : p.refuse_why;
		if (caller) { l->abort(); err = why; return nullptr; }
		w = std::make_shared<RefuseLink>(l, why);
	} else if (p.need == sc::PayloadPolicy::ENCRYPT && !ad.native_crypto().empty()) {
		return l;   // the modem encrypts the link itself (require_native told it to, and to refuse a link it cannot): not stacked
	} else if (p.protects()) {
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
		w = std::make_shared<PayloadLink>(l, p, caller, mycall ? mycall() : "", peer, ad.name());
#else
		if (caller) { l->abort(); err = "this build has no encryption: a protected link over " + ad.name() + " cannot be made"; return nullptr; }
		w = std::make_shared<RefuseLink>(l, "this build has no encryption");
#endif
	} else w = std::make_shared<GuardLink>(l);
	w->log = [this](const std::string &s) { if (log) log(s); };
	wraps_.push_back(w);
	return w;
}

std::shared_ptr<Link> Hub::call(const Route &r, const std::string &peer, std::string &err)
{
	if (!r.ad) { err = "Signum's own radio link is not called here"; return nullptr; }
	sc::PayloadPolicy p;
	policy(p);
	if (external_modem(*r.ad) && p.need == sc::PayloadPolicy::REFUSE) { err = p.refuse_why; return nullptr; }   // (before the modem is called at all)
	auto l = r.ad->call(peer, r.kind, r.addr, err);
	if (!l) return l;
	return wrap(l, *r.ad, true, peer, err);
}

std::shared_ptr<Link> Hub::take_incoming()
{
	for (auto &a : adapters)
		while (auto l = a->take_incoming()) {
			std::string err;
			auto w = wrap(l, *a, false, l->view().remote, err);
			if (!w) continue;
			if (w.get() == l.get() || std::dynamic_pointer_cast<GuardLink>(w)) ready_in_.push_back(w);   // (plain or guarded: at once, as before)
			else pending_in_.push_back(std::static_pointer_cast<WrapLink>(w));                                                            // (protected: once secure)
		}
	// an incoming protected link is handed on only once its session is up; one that failed is dropped (its log said why)
	for (size_t i = 0; i < pending_in_.size();) {
		const State s = pending_in_[i]->view().state;
		if (s == State::CONNECTED) { ready_in_.push_back(pending_in_[i]); pending_in_.erase(pending_in_.begin() + long(i)); }
		else if (s == State::STANDBY) pending_in_.erase(pending_in_.begin() + long(i));
		else i++;
	}
	if (ready_in_.empty()) return nullptr;
	auto l = ready_in_.front();
	ready_in_.pop_front();
	return l;
}

void Hub::pump(double now)
{
	sc::PayloadPolicy p;
	policy(p);
	const bool req = p.need == sc::PayloadPolicy::ENCRYPT;   // (a modem's own encryption is encryption: verify is Signum's)
	for (auto &a : adapters) {
		a->require_native(req, p.pq);
		a->pump(now);
	}
	for (size_t i = 0; i < wraps_.size();) {
		auto w = wraps_[i].lock();
		if (!w) { wraps_.erase(wraps_.begin() + long(i)); continue; }
		w->pump(now);
		i++;
	}
}

std::shared_ptr<WrapLink> Hub::wrap_of(const Link *inner) const
{
	if (!inner) return nullptr;
	for (const auto &x : wraps_) if (auto w = x.lock()) if (w->inner().get() == inner) return w;
	return nullptr;
}

}  // namespace signum::transport
