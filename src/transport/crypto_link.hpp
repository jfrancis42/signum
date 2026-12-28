// crypto_link.hpp: what the transport layer puts around a link over an external modem (docs/md/encryption.md "Over
// every modem: native or payload", docs/md/transports.md "What works over every modem"). The Hub (transport.hpp) wraps
// every link of a VARA-protocol modem, ardopcf, a KISS modem, Dire Wolf's AGW port or an SCS modem, by the switch:
//
//   - the switch off or signing: GuardLink. The stream passes unchanged, byte for byte, both ways. Only when the other
//     station opens it with Signum's payload-encryption marker (it requires encryption or the identity check) does the
//     guard end the link, with the reason at both ends (it answers the marker with an 'E' frame).
//   - on (encryption) or verify (the identity check), and the modem cannot encrypt the link itself: PayloadLink, the
//     stream inside Signum's payload encryption (src/crypto/payload_channel.hpp). The link counts as up for chat, sync
//     and the keyboard link only once the handshake is done; it never carries a user byte in clear.
//   - on, and the modem encrypts the link itself (wrol-xara: Adapter::native_crypto): nothing is wrapped. The adapter is
//     told to encrypt every link and to refuse one it cannot (Adapter::require_native): native, never stacked.
//   - otp (one-time pad, Signum's own HF link only): no link over an external modem at all; a call is refused with
//     the reason, an incoming one is answered with the reason and ended (RefuseLink).
// Signum's own HF link (its own link encryption) and TCP (Noise, always) are never wrapped.
//
// Everything runs on the station's loop (the Hub pumps the wrappers), nothing blocks.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "transport.hpp"
#include "../crypto/payload_channel.hpp"

#include <functional>
#include <memory>
#include <string>

namespace signum::transport {

// A link around another one. The Hub pumps it every loop period; its view() follows what pump() found, so a
// wrapper's why() is set before its state says STANDBY.
class WrapLink : public Link {
public:
	explicit WrapLink(std::shared_ptr<Link> in) : in_(std::move(in)) {}
	virtual void pump(double now) = 0;
	const std::shared_ptr<Link> &inner() const { return in_; }
	bool ended() const { return st_ == State::STANDBY && started_; }
	bool is_core() const override { return false; }
	std::function<void(const std::string &)> log;      // one line, for the transport log

protected:
	std::shared_ptr<Link> in_;
	State st_ = State::CALLING;
	bool started_ = false;                              // pump() has seen the inner link (its state is ours from then on)
	void say(const std::string &l) { if (log) log(l); }
};

// The switch off or signing: everything passes, unless the other station opens with the payload marker.
class GuardLink : public WrapLink {
public:
	explicit GuardLink(std::shared_ptr<Link> in) : WrapLink(std::move(in)) {}
	View view() const override;
	void send(const std::string &b) override { if (!tripped_) { in_->send(b); ntx_ += int64_t(b.size()); } }
	std::string take_rx() override;
	void disconnect() override { in_->disconnect(); }
	void abort() override { in_->abort(); }
	Info info() const override { return in_->info(); }
	void pump(double now) override;
	bool tripped() const { return tripped_; }

private:
	std::string buf_;                                   // what came while it could still be the marker
	bool decided_ = false, tripped_ = false;
	void look();                                        // decide from buf_ (pass, wait, or trip)
};

// otp: an incoming link over an external modem is answered with the reason and ended; it never comes up.
class RefuseLink : public WrapLink {
public:
	RefuseLink(std::shared_ptr<Link> in, std::string why) : WrapLink(std::move(in)), reason_(std::move(why)) {}
	View view() const override { View v = in_->view(); v.state = st_; return v; }
	void send(const std::string &) override {}
	std::string take_rx() override { in_->take_rx(); return std::string(); }
	void disconnect() override { in_->disconnect(); }
	void abort() override { in_->abort(); }
	Info info() const override { return in_->info(); }
	void pump(double now) override;

private:
	std::string reason_;
	bool told_ = false;
};

// The frame a station that does not protect its links (or cannot) answers the marker with: marker + 'E' + reason.
std::string payload_refusal(const std::string &why);
// A modem whose links are wrapped (VARA protocol, ardopcf, KISS, AGW, SCS): not TCP, not Signum's own link.
bool external_modem(const Adapter &a);

#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
class PayloadLink : public WrapLink {
public:
	// caller: we placed the call; target: the station called (or the caller the modem reported)
	PayloadLink(std::shared_ptr<Link> in, const crypto::PayloadPolicy &pol, bool caller, const std::string &mycall, const std::string &target, const std::string &modem);
	View view() const override;
	void send(const std::string &b) override { if (st_ == State::CONNECTED && !want_close_) { ch_.send(b); ntx_ += int64_t(b.size()); } }
	std::string take_rx() override { std::string r; r.swap(ch_.app); nrx_ += int64_t(r.size()); return r; }
	void disconnect() override { if (st_ == State::CONNECTED) { want_close_ = true; ch_.close(); } else in_->disconnect(); }
	void abort() override { in_->abort(); }
	Info info() const override;
	void pump(double now) override;
	const crypto::PayloadChannel &channel() const { return ch_; }
	// for the panel's Key lamp: "handshake", "secure", "failed", "" (none yet)
	std::string state_word() const;

	static constexpr size_t kWindow = 2048;            // record bytes queued at the modem at most (handshake frames go at once)

private:
	crypto::PayloadChannel ch_;
	std::string modem_;
	bool caller_ = false, want_close_ = false, disc_sent_ = false, said_up_ = false, said_fail_ = false;
	double close_t_ = -1;   // when the end record was made
	double t_start_ = 0;
};
#endif

}  // namespace signum::transport
