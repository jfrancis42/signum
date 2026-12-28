// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// payload_channel.cpp: Signum's payload encryption over any byte-stream link (payload_channel.hpp). Compiled to
// nothing in a build without encryption (./configure without --enable-encryption): there the transport layer only
// refuses an encrypted peer with the reason (src/transport/crypto_link.hpp's guard).
#include "payload_channel.hpp"

#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
#include "noise.hpp"
#include "zstd_en1.hpp"
#include "../sync/signing.hpp"

#include <algorithm>
#include <new>

namespace signum::crypto {

namespace {
const char kProEnc[] = "Signum payload v1";
const char kProVer[] = "Signum payload verify v1";
const char kClearAd[] = "Signum payload verify v1 clear";
enum : uint8_t { F_PQ_CAN = 1, F_PQ_REQ = 2, F_KEY = 4, F_PSK = 8, F_COMP = 16, F_SIGN = 32 };
std::string upcase(std::string s) { for (char &c : s) c = char(std::toupper(uint8_t(c))); return s; }
std::string base_of(const std::string &c) { const std::string u = upcase(c); return u.substr(0, u.find('-')); }
bool pq_can()
{
#ifdef SIGNUM_PQC
	return hfsync::signing::pqc_works();
#else
	return false;
#endif
}
char pattern_letter(Pattern p)
{
	switch (p) { case Pattern::NNpsk0: return 'N'; case Pattern::IK: return 'I'; case Pattern::IKpsk2: return 'i'; case Pattern::XX: return 'X'; case Pattern::XXpsk3: return 'x'; default: return '?'; }
}
}  // namespace

PayloadChannel::PayloadChannel(bool initiator, const PayloadPolicy &pol, const std::string &mycall, const std::string &peer)
    : init_(initiator), pol_(pol), mycall_(upcase(mycall)), peer_(upcase(peer))
{
	mode_ = pol.need == PayloadPolicy::VERIFY ? 'V' : 'E';
}

PayloadChannel::~PayloadChannel() { wipe(&held_[0], held_.size()); }

void PayloadChannel::frame(uint8_t type, const std::string &body)
{
	out.push_back(char(type));
	out.push_back(char((body.size() >> 8) & 0xFF));
	out.push_back(char(body.size() & 0xFF));
	out += body;
}

void PayloadChannel::fail(const std::string &w, bool tell)
{
	if (st_ == FAILED) return;
	// nothing held goes out, only the reason (what is already in out is the marker, the preamble, handshake messages or
	// sealed records: kept, so that the other end can read the reason in order)
	wipe(&held_[0], held_.size());
	held_.clear();
	if (tell) {
		if (st_ == START) out.append(kPayloadMarker, kPayloadMarkerLen);   // (so that the other end reads the frame)
		std::string t;
		for (char c : w.substr(0, 300)) t += (c >= 32 && c < 127) ? c : '?';
		frame('E', t);
	}
	why_ = w;
	st_ = FAILED;
}

std::string PayloadChannel::own_key_text() const
{
	return "the other station presents this station's own key (" + fingerprint(pol_.ks->me().pub) + "): the two stations share one key pair, probably because they use the same key"
	       " directory. Give each Signum its own --key-dir and its own key pair (CRYPTO KEYGEN FORCE in the copy), then exchange the public keys again";
}

void PayloadChannel::start(double now)
{
	if (st_ != START) return;
	t0_ = now;
	if (!pol_.ks) { fail("no key store: payload encryption cannot start", true); return; }
	if (mode_ == 'E' && pol_.pq && !pq_can()) {
		fail(std::string("post-quantum encryption is required here (--encryption-pq on), but ") +
		     (hfsync::signing::pqc_built() ? "the libcrypto this program runs with has no ML-KEM-768" : "this Signum was built without it (./configure --enable-pqc)"), true);
		return;
	}
	out.append(kPayloadMarker, kPayloadMarkerLen);
	my_pre_.clear();
	my_pre_.push_back(char(kPayloadVersion));
	my_pre_.push_back(mode_);
	uint8_t fl = 0;
	if (pq_can()) fl |= F_PQ_CAN;
	if (mode_ == 'E' && pol_.pq) fl |= F_PQ_REQ;
	if (pol_.ks->has_key()) fl |= F_KEY;
	if (!peer_.empty() && pol_.ks->psk(peer_)) fl |= F_PSK;
	if (pol_.compress) fl |= F_COMP;
	if (mode_ == 'V' && pol_.sign) fl |= F_SIGN;
	my_pre_.push_back(char(fl));
	const std::string c = mycall_.substr(0, 32);
	my_pre_.push_back(char(c.size()));
	my_pre_ += c;
	frame('P', my_pre_);
	st_ = PRE;
}

void PayloadChannel::tick(double now)
{
	if ((st_ == PRE || st_ == HS) && now - t0_ > pol_.wait()) {
		fail(std::string("no ") + (mode_ == 'E' ? "encryption" : "identity-check") + " handshake with " + (peer_.empty() ? std::string("the other station") : peer_) + " within " +
		     std::to_string(int(pol_.wait())) + " s" + (marker_seen_ ? "" : " (it sent nothing Signum's payload encryption understands: is its encryption on, and is it Signum 3.0.0-pre5 or later?)") +
		     ": the link is ended, nothing was sent in clear", true);
	}
}

void PayloadChannel::feed(const char *p, size_t n, double now)
{
	if (st_ == FAILED || st_ == START) return;
	in_.append(p, n);
	if (!marker_seen_) {
		const size_t k = std::min(in_.size(), kPayloadMarkerLen);
		if (in_.compare(0, k, kPayloadMarker, k) != 0) {
			// the other end sends something else: another version's marker, or its data in clear
			if (in_.size() >= kPayloadMarkerStemLen && in_.compare(0, kPayloadMarkerStemLen, kPayloadMarkerStem) == 0) {
				fail("the other station speaks another version of Signum's payload encryption (" + in_.substr(kPayloadMarkerStemLen, std::min<size_t>(3, in_.size() - kPayloadMarkerStemLen)) +
				     ", this one 1): update the older one", true);
				return;
			}
			const size_t stem = std::min(in_.size(), kPayloadMarkerStemLen);
			if (in_.compare(0, stem, kPayloadMarkerStem, stem) == 0 && in_.size() < kPayloadMarkerLen) return;   // (still possible)
			fail(std::string("the other station sent its data IN CLEAR, not with Signum's payload ") + (mode_ == 'E' ? "encryption" : "identity check") +
			     ": its encryption is off (or it is not Signum, or an older one). This station requires " + (mode_ == 'E' ? "encryption (--encryption on)" : "the identity check (--encryption verify)") +
			     ": the link is ended, the data is not passed on and nothing was sent in clear", true);
			return;
		}
		if (in_.size() < kPayloadMarkerLen) return;
		in_.erase(0, kPayloadMarkerLen);
		marker_seen_ = true;
	}
	try {
		while (st_ != FAILED && in_.size() >= 3) {
			const uint8_t type = uint8_t(in_[0]);
			const size_t len = (size_t(uint8_t(in_[1])) << 8) | uint8_t(in_[2]);
			if (in_.size() < 3 + len) break;
			const std::string body = in_.substr(3, len);
			in_.erase(0, 3 + len);
			handle(type, body, now);
		}
	} catch (const std::bad_alloc &) { fail("out of memory in the payload encryption", true); }
	catch (const std::exception &e) { fail(std::string("internal error in the payload encryption: ") + e.what(), true); }
}

void PayloadChannel::handle(uint8_t type, const std::string &body, double)
{
	if (type == 'E') {
		std::string w;
		for (char c : body) w += (c >= 32 && c < 127) ? c : '?';
		const bool ik = init_ && st_ == HS && hs_ && !hs_->done() && (pattern_ == "IK" || pattern_ == "IKpsk2");
		if (ik && pol_.xx_next) pol_.xx_next->insert(base_of(peer_));
		why_ = "the other station ended the link, saying: " + w + (ik ? ". If its key changed, call it again: Signum then asks for its key (XX) and, if it differs from the stored one, offers to replace it" : "");
		wipe(&held_[0], held_.size());
		held_.clear();
		out.clear();
		st_ = FAILED;
		return;
	}
	switch (st_) {
	case PRE:
		if (type != 'P') { fail("the other station's payload encryption sent no preamble", true); return; }
		preamble_in(body);
		return;
	case HS:
		if (type == 'H') { handshake_in(body); return; }
		if (type == 'C' && mode_ == 'V' && hs_ && hs_->done()) {   // (its 'C' can come before our handshake finished reading: handled below)
			if (!check_tag(std::string(kClearAd) + char(sign_ ? 1 : 0), body)) { fail("the other station's key confirmation did not check (the keys differ): the link is ended", true); return; }
			c_seen_ = true;
			if (c_sent_) st_ = UP;
			return;
		}
		fail(type == 'D' ? "data before the handshake was complete: the link is ended, nothing is passed on" : "an unexpected frame during the handshake", true);
		return;
	case UP:
		if (type == 'D') { record_in(body); return; }
		if (type == 'Z') {
			bool ok;
			if (mode_ == 'E') { Bytes o; ok = hs_->rx().decrypt(reinterpret_cast<const uint8_t *>("Z"), 1, reinterpret_cast<const uint8_t *>(body.data()), body.size(), o) && o.empty(); }
			else ok = check_tag("Z", body);
			if (!ok) { fail("the other station's end record did not check: the link is ended", true); return; }
			peer_z_ = true;
			return;
		}
		fail("an unknown frame from the other station: the link is ended", true);
		return;
	default: return;
	}
}

void PayloadChannel::preamble_in(const std::string &b)
{
	if (b.size() < 4) { fail("the other station's preamble is too short", true); return; }
	if (uint8_t(b[0]) != kPayloadVersion) { fail("the other station speaks payload encryption version " + std::to_string(int(uint8_t(b[0]))) + ", this one 1: update the older one", true); return; }
	const char their = b[1];
	const uint8_t fl = uint8_t(b[2]), mf = uint8_t(my_pre_[2]);
	const size_t cl = uint8_t(b[3]);
	if (b.size() < 4 + cl || cl == 0) { fail("the other station's preamble names no call sign", true); return; }
	peer_pre_ = b;
	peer_call_ = upcase(b.substr(4, cl));
	if (!valid_call(peer_call_)) { fail("the other station's preamble names no valid call sign", true); return; }
	if (their != mode_) {
		auto nm = [](char m) { return m == 'E' ? std::string("encryption (on)") : m == 'V' ? std::string("the identity check (verify)") : std::string("an unknown mode"); };
		fail("the two stations disagree: this one requires " + nm(mode_) + ", the other " + nm(their) + ". Both must use the same setting of --encryption", true);
		return;
	}
	if (!peer_.empty() && base_of(peer_call_) != base_of(peer_)) {
		fail(init_ ? "reached " + peer_call_ + ", not " + peer_ : "the modem says the call is from " + peer_ + ", but the station says it is " + peer_call_, true);
		return;
	}
	if (peer_.empty()) peer_ = peer_call_;
	if (mode_ == 'E') {
		const bool req = (fl & F_PQ_REQ) || (mf & F_PQ_REQ);
		if (req && !((fl & F_PQ_REQ) && (mf & F_PQ_REQ))) {
			fail((mf & F_PQ_REQ) ? std::string("this station requires post-quantum encryption and the other does not") + ((fl & F_PQ_CAN) ? " (it could: --encryption-pq on there)" : " (it cannot: its build has none)") +
			                           ": never a fallback to classical encryption"
			                     : std::string("the other station requires post-quantum encryption and this one does not (--encryption-pq on here") + (pq_can() ? ")" : "; this build cannot)"),
			     true);
			return;
		}
		pq_ = req;
	}
	comp_ = (fl & F_COMP) && (mf & F_COMP);
	sign_ = mode_ == 'V' && ((fl & F_SIGN) || (mf & F_SIGN));
	const bool keys = (fl & F_KEY) && (mf & F_KEY), psks = (fl & F_PSK) && (mf & F_PSK);
	if (!keys && !psks) {
		fail(std::string("no common way to prove who the stations are: ") + ((mf & F_KEY) ? "this station has a key pair" : "this station has NO key pair") + " and " +
		     ((fl & F_KEY) ? "the other one has one" : "the other one has NONE") + ", and no pre-shared key is held at both ends. Make a key pair (CRYPTO KEYGEN) or share a pre-shared key", true);
		return;
	}
	psk_ = psks;
	psk_only_ = !keys;
	if (psk_) for (const auto &kv : pol_.ks->psks()) if (&kv.second == pol_.ks->psk(peer_call_)) psk_name_ = kv.first;
	if (mode_ == 'V' && psk_only_ && psk_name_ == "*" && pol_.trust != Trust::TOFU) {
		fail(std::string("this link would rest on the \"*\" pre-shared key alone, which every station holding it shares: it does not show which station this is, and the trust policy is \"") +
		     trust_name(pol_.trust) + "\" (a key pair at both ends, or a pre-shared key for " + peer_call_ + " alone, would)", true);
		return;
	}
	if (psk_only_) key_note_ = psk_name_ == "*" ? "pre-shared key \"*\" (shared by every station holding it)" : "the pre-shared key set for it here";
	st_ = HS;
	if (!init_) return;   // the responder waits for the caller's first message
	// the caller picks the pattern (as Signum's own link: link_crypto.cpp start_handshake)
	Pattern p = Pattern::NNpsk0;
	const Peer *known = pol_.ks->peer(peer_call_);
	if (!psk_only_) {
		if (known && pol_.trust == Trust::VERIFIED && !known->verified) { fail("the key stored for " + peer_call_ + " is not verified, and trust is \"verified\"", true); return; }
		if (!known && pol_.trust == Trust::VERIFIED) { fail("no verified key for " + peer_call_ + " here, and trust is \"verified\" (import it and verify it first)", true); return; }
		if (!known && pol_.trust == Trust::STORED) { fail("no key stored for " + peer_call_ + " here, and trust is \"stored\" (import its public key first, or allow first contact: trust tofu)", true); return; }
		if (known && known->pub == pol_.ks->me().pub) { fail(own_key_text(), true); return; }
		p = known ? (psk_ ? Pattern::IKpsk2 : Pattern::IK) : (psk_ ? Pattern::XXpsk3 : Pattern::XX);
		if (known && pol_.xx_next && pol_.xx_next->erase(base_of(peer_call_))) p = psk_ ? Pattern::XXpsk3 : Pattern::XX;
	}
	const bool ik = p == Pattern::IK || p == Pattern::IKpsk2;
	const std::string pro = std::string(mode_ == 'E' ? kProEnc : kProVer) + '\0' + my_pre_ + '\0' + peer_pre_;
	hs_.reset(new Handshake());
	hs_->init(p, true, to_bytes(pro), psk_only_ ? nullptr : &pol_.ks->me(), known && ik ? &known->pub : nullptr, psk_ ? pol_.ks->psk(peer_call_) : nullptr, pq_);
	if (!hs_->ok()) { fail("post-quantum encryption was agreed, but this Signum was built without it (./configure --enable-pqc)", true); return; }
	pattern_ = pattern_name(p);
	if (known && ik) {   // IK: the handshake proves the callee holds the stored key
		peer_pub_ = known->pub;
		peer_fp_ = fingerprint(known->pub);
		peer_verified_ = known->verified;
		key_note_ = known->verified ? "known, verified" : "known, NOT verified";
	}
	Bytes m;
	if (!hs_->write({}, m)) { fail("the handshake could not start (the random generator or the key failed)", true); return; }
	std::string f(1, pattern_letter(p));
	f.append(m.begin(), m.end());
	frame('H', f);
}

void PayloadChannel::handshake_in(const std::string &body)
{
	Bytes payload;
	if (!hs_) {   // the responder: the caller's first message
		if (init_ || body.empty()) { fail("an unexpected handshake message", true); return; }
		Pattern p;
		switch (body[0]) { case 'N': p = Pattern::NNpsk0; break; case 'I': p = Pattern::IK; break; case 'i': p = Pattern::IKpsk2; break; case 'X': p = Pattern::XX; break; case 'x': p = Pattern::XXpsk3; break; default: fail("an unknown handshake pattern from the caller", true); return; }
		const bool psk_p = p == Pattern::NNpsk0 || p == Pattern::IKpsk2 || p == Pattern::XXpsk3;
		if (psk_p != psk_ || psk_only_ != (p == Pattern::NNpsk0)) { fail(std::string("the caller chose a pattern (") + pattern_name(p) + ") the preambles do not agree on", true); return; }
		const std::string pro = std::string(mode_ == 'E' ? kProEnc : kProVer) + '\0' + peer_pre_ + '\0' + my_pre_;
		hs_.reset(new Handshake());
		hs_->init(p, false, to_bytes(pro), p == Pattern::NNpsk0 ? nullptr : &pol_.ks->me(), nullptr, psk_ ? pol_.ks->psk(peer_call_) : nullptr, pq_);
		if (!hs_->ok()) { fail("post-quantum encryption was agreed, but this Signum was built without it (./configure --enable-pqc)", true); return; }
		pattern_ = pattern_name(p);
		if (!hs_->read(Bytes(body.begin() + 1, body.end()), payload)) {
			fail(p == Pattern::NNpsk0 ? "the handshake failed: the pre-shared keys differ"
			     : p == Pattern::IK || p == Pattern::IKpsk2 ? "the handshake failed: the caller's copy of this station's public key is wrong (or the pre-shared keys differ, or the message was altered)"
			                                               : "the handshake failed (the message was damaged or altered, or the pre-shared keys differ)", true);
			return;
		}
		if (hs_->has_remote_static() && !trust(hs_->remote_static())) return;
	} else if (!hs_->read(Bytes(body.begin(), body.end()), payload)) {
		fail(psk_ ? "the handshake failed: wrong key or the pre-shared keys differ" : "the handshake failed: the other station's key is not the one stored for it, or the message was altered", true);
		return;
	} else if (init_ && hs_->message_index() == 2 && hs_->has_remote_static() && (pattern_ == "XX" || pattern_ == "XXpsk3") && !trust(hs_->remote_static()))
		return;
	else if (!init_ && hs_->done() && hs_->has_remote_static() && (pattern_ == "XX" || pattern_ == "XXpsk3") && !trust(hs_->remote_static()))
		return;
	if (!hs_->done() && hs_->my_turn()) {
		Bytes m;
		if (!hs_->write({}, m)) { fail("the handshake could not continue", true); return; }
		frame('H', std::string(m.begin(), m.end()));
	}
	if (hs_->done()) handshake_done();
}

bool PayloadChannel::trust(const Key32 &rs)
{
	KeyStore &ks = *pol_.ks;
	const Peer *known = ks.peer(peer_call_);
	peer_fp_ = fingerprint(rs);
	peer_pub_ = rs;
	if (ks.has_key() && rs == ks.me().pub) { fail(own_key_text(), true); return false; }
	if (known && known->pub != rs) {
		const std::string name = ks.peers().count(peer_call_) ? peer_call_ : KeyStore::base_call(peer_call_);
		if (pol_.changed_key) pol_.changed_key(peer_call_, name, known->pub, rs);
		fail("the other station's key is NOT the one stored for " + name + " (stored " + fingerprint(known->pub) + ", presented " + peer_fp_ +
		     "): someone may be posing as it. If its key really changed, confirm the new fingerprint with its operator by another channel, then replace the stored key: CRYPTO PEER REPLACE " +
		     name + " " + peer_fp_.substr(0, 4) + " (GUI: Replace stored key...)", false);
		// the other end is told less (it may be the impostor): that its key is not the one stored here
		std::string t = "your station's key (" + peer_fp_ + ") is not the one stored for you at this station: its operator must confirm your new key and replace the stored one, or someone is posing as you";
		frame('E', t.substr(0, 300));
		return false;
	}
	if (known) {
		if (pol_.trust == Trust::VERIFIED && !known->verified) { fail("the key stored for " + peer_call_ + " is not verified, and trust is \"verified\"", true); return false; }
		peer_verified_ = known->verified;
		key_note_ = known->verified ? "known, verified" : "known, NOT verified";
		return true;
	}
	if (pol_.trust != Trust::TOFU) { fail("the other station's key (" + peer_fp_ + ") is not known here, and trust is \"" + std::string(trust_name(pol_.trust)) + "\"", true); return false; }
	const std::string e = ks.add_peer(peer_call_, rs, false);
	key_note_ = std::string("new: stored, NOT verified (trust on first use)") + (e.empty() ? "" : "; not saved: " + e);
	if (pol_.changed) pol_.changed();
	return true;
}

void PayloadChannel::handshake_done()
{
	sas_ = crypto::sas(hs_->hash());
	if (comp_) zs_.reset(new Zstd());
	if (comp_ && !zs_->ok()) { fail("the compressor could not start (out of memory)", true); return; }
	if (mode_ == 'E') { st_ = UP; return; }
	// verify: our key confirmation; up once theirs is in too
	std::string t;
	if (!tag(std::string(kClearAd) + char(sign_ ? 1 : 0), t)) { fail("the identity check could not finish (the cipher failed)", true); return; }
	frame('C', t);
	c_sent_ = true;
	if (c_seen_) st_ = UP;
}

bool PayloadChannel::tag(const std::string &ad, std::string &out_tag)
{
	Bytes o;
	if (!hs_->tx().encrypt(reinterpret_cast<const uint8_t *>(ad.data()), ad.size(), nullptr, 0, o) || o.size() != 16) return false;
	out_tag.assign(o.begin(), o.end());
	return true;
}

bool PayloadChannel::check_tag(const std::string &ad, const std::string &t)
{
	Bytes o;
	return t.size() == 16 && hs_->rx().decrypt(reinterpret_cast<const uint8_t *>(ad.data()), ad.size(), reinterpret_cast<const uint8_t *>(t.data()), 16, o) && o.empty();
}

void PayloadChannel::pump(size_t room, int max_records)
{
	if (st_ != UP) return;
	try {
		while (!held_.empty() && max_records-- > 0 && out.size() < room) {
			const size_t n = std::min(held_.size(), kPayloadRec);
			const std::string in = held_.substr(0, n);
			std::string pt(1, '\0');
			if (comp_) {
				Bytes c;
				if (!zs_->comp(in, c)) { fail("the compressor failed", true); return; }
				if (c.size() < in.size()) { pt[0] = 1; pt.append(c.begin(), c.end()); }
				else zs_->reset_c();   // did not shrink: raw, and both ends start a new context
			}
			if (pt[0] == 0) pt += in;
			std::string body;
			if (mode_ == 'E') {
				Bytes ct;
				if (!hs_->tx().encrypt(reinterpret_cast<const uint8_t *>("D"), 1, reinterpret_cast<const uint8_t *>(pt.data()), pt.size(), ct)) { fail("encryption failed", true); return; }
				body.assign(ct.begin(), ct.end());
			} else {
				body = pt;
				if (sign_) { std::string t; if (!tag("D" + pt, t)) { fail("the record's tag could not be made", true); return; } body += t; }
			}
			wipe(&pt[0], pt.size());
			if (++tx_n_ % rekey_every_ == 0 && !hs_->tx().rekey()) { fail("rekeying failed", true); return; }
			frame('D', body);
			tx_rec_++;
			held_.erase(0, n);
		}
		if (held_.empty() && close_asked_ && !z_sent_) {
			std::string body;
			if (mode_ == 'E') { Bytes ct; if (!hs_->tx().encrypt(reinterpret_cast<const uint8_t *>("Z"), 1, nullptr, 0, ct)) { fail("encryption failed", true); return; } body.assign(ct.begin(), ct.end()); }
			else if (!tag("Z", body)) { fail("the end record's tag could not be made", true); return; }
			frame('Z', body);
			z_sent_ = true;
		}
	} catch (const std::bad_alloc &) { fail("out of memory in the payload encryption", true); }
}

void PayloadChannel::record_in(const std::string &body)
{
	std::string pt;
	if (mode_ == 'E') {
		Bytes o;
		if (!hs_->rx().decrypt(reinterpret_cast<const uint8_t *>("D"), 1, reinterpret_cast<const uint8_t *>(body.data()), body.size(), o)) {
			fail("a record failed authentication (altered, replayed, reordered, or wrong keys): the link is ended", true);
			return;
		}
		pt.assign(o.begin(), o.end());
		wipe(o.data(), o.size());
	} else if (sign_) {
		if (body.size() < 17) { fail("a record without its authentication tag: the link is ended (the data is not passed on)", true); return; }
		pt = body.substr(0, body.size() - 16);
		if (!check_tag("D" + pt, body.substr(body.size() - 16))) { fail("a record's authentication tag did not check (altered, replayed, reordered): the link is ended (the data is not passed on)", true); return; }
	} else pt = body;
	if (++rx_n_ % rekey_every_ == 0 && !hs_->rx().rekey()) { fail("rekeying failed", true); return; }   // (both ends, every mode)
	if (pt.empty() || uint8_t(pt[0]) > 1) { fail("a record with an unknown flag: the link is ended", true); return; }
	std::string d;
	if (pt[0] == 0) { d.assign(pt.begin() + 1, pt.end()); if (comp_) zs_->reset_d(); }
	else if (!comp_ || !zs_->decomp(reinterpret_cast<const uint8_t *>(pt.data()) + 1, pt.size() - 1, d, kPayloadRec * 4)) { fail("a record could not be decompressed: the link is ended", true); return; }
	wipe(&pt[0], pt.size());
	rx_rec_++;
	app += d;
}

}  // namespace signum::crypto
#endif
