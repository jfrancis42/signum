// tcp.hpp: the TCP transports (docs/md/transports.md): `internet` (encrypted, both ends authenticated) and `rf-ip`
// (the amateur IP meshes, AREDN and HamWAN: the same handshake in verify mode, identity proved, data in clear).
//
// THE RULES. Internet links are encrypted, in every build (the amateur rules govern what goes out over the air, not
// what crosses the internet); there is no plain mode. An amateur IP mesh is RF, so rf-ip never encrypts: the
// handshake proves who is at the other end and every record carries a tag (by default), the data stays readable.
// A link is refused unless the far station's key is the one stored here for the call sign it claims (trust
// "stored", or "verified": also marked verified); first contact (a key not known yet is stored) only while the
// operator has started a bootstrap for that call by hand. A key that changed is refused, never replaced.
//
// The wire (version 1, 8-bit clean): frames TYPE(1) LEN(2, big-endian) BODY(LEN).
//   'P' preamble, in clear, each side sends one at once: "SGNT" VERSION(1)=1 MODE(1)='I'|'V' FLAGS(1) [rf-ip: LEN(1) CALL]
//       (bit 0: this side can do the hybrid post-quantum handshake; bit 1: it asks for signed records (rf-ip))
//   'H' the Noise XX handshake (Noise_XX_25519_AESGCM_SHA256, or Noise_XXhfs_25519+MLKEM768_... when both ends set
//       bit 0), prologue "Signum transport v1" + the initiator's preamble body + the responder's: a changed mode,
//       flag or call sign fails the handshake. internet: message 2's payload is the responder's call sign, message
//       3's the initiator's (encrypted in the handshake, so a call sign never crosses the internet in clear); rf-ip:
//       the call signs are in the preambles, in clear, and the payloads are empty (on amateur RF nothing is hidden
//       but what Noise itself must: the static keys inside the handshake, as Signum's on-air verify mode does).
//   'A' the responder accepts (the far key is trusted): internet: the AEAD of nothing; rf-ip: a tag.
//   'D' data, 'E' an error (why, in ASCII: the link then ends), 'C' the orderly end.
//       internet: the body is the AES-256-GCM ciphertext of the data (the frame type as associated data);
//       rf-ip: the data in clear, followed by a 16-byte tag (the type and the data as associated data) when either
//       side asked for signed records. Each direction counts its own nonces from Noise's Split().
// An 'E' before the handshake completes is in clear (nothing secret: the reason for refusing).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "transport.hpp"
#include "../crypto/keys.hpp"

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace signum::transport {

namespace sc = signum::crypto;

// Who to trust, shared by every TCP link of the station.
struct TrustCfg {
	sc::KeyStore *ks = nullptr;
	bool need_verified = false;                 // --tcp-trust verified
	std::map<std::string, double> bootstrap;    // base call -> until (mono_now): first contact allowed (by hand)
	std::function<void(const std::string &)> log;
	// "" when `call` may use the key `pub` (storing it on a bootstrapped first contact), else why not
	std::string check(const std::string &call, const sc::Key32 &pub);
};

class SecureChannel {
public:
	enum Mode { INTERNET, RFIP };
	enum St { PRE, HS, WAIT_ACCEPT, UP, CLOSED, FAILED };   // (CLOSED: unused, kept for the state names)
	static constexpr size_t kRec = 16384;       // data per record at most

	SecureChannel(bool initiator, Mode mode, std::string mycall, std::string target, TrustCfg *trust, bool sign_want)
	    : init_(initiator), mode_(mode), mycall_(upper(mycall)), target_(upper(target)), trust_(trust), sign_want_(sign_want) {}

	void start();                                // our preamble
	void feed(const char *p, size_t n);
	void send(const std::string &data);          // app data (held until the channel is up)
	void close();                                // orderly: 'C' after everything given
	void refuse(const std::string &why);         // 'E' and the end
	St st() const { return st_; }
	bool up() const { return st_ == UP; }
	bool sent_close() const { return sent_close_; }
	std::string out;                             // bytes for the socket
	std::string app;                             // app data received
	std::string why;                             // why it failed (FAILED), or the far side's error
	bool peer_closed = false;                    // the far side's 'C'
	std::string peer_call;                       // the far station, as its handshake payload named it
	sc::Key32 peer_pub{};
	std::string sas;
	bool pq = false, sign = false;
	Mode mode() const { return mode_; }
	size_t held() const { size_t n = 0; for (auto &s : held_) n += s.size(); return n; }

private:
	bool init_;
	Mode mode_;
	std::string mycall_, target_;
	TrustCfg *trust_;
	bool sign_want_;
	St st_ = PRE;
	std::string in_, my_pre_;
	sc::Handshake hs_;
	sc::CipherState tx_, rx_;
	std::deque<std::string> held_;
	std::string pre_call_;                       // rf-ip: the far station's call, from its preamble
	sc::Bytes payload_call() const { return mode_ == INTERNET ? sc::Bytes(mycall_.begin(), mycall_.end()) : sc::Bytes(); }
	bool closed_sent_ = false;                   // close() asked for before the channel was up
	bool sent_close_ = false;                    // our 'C' is out

	void frame(uint8_t type, const std::string &body);
	void fail(const std::string &w, bool tell);
	void handle(uint8_t type, const std::string &body);
	void keys_ready();
	bool seal(uint8_t type, const std::string &data, std::string &body);
	bool open(uint8_t type, const std::string &body, std::string &data);
	void flush_held();
};

struct ConnJob;   // an outgoing connect on its own thread (tcp.cpp)

class TcpLink : public Link {
public:
	TcpLink(bool caller, SecureChannel::Mode mode, const std::string &mycall, const std::string &peer, const std::string &where, TrustCfg *trust, bool sign_want);
	~TcpLink() override;
	View view() const override;
	void send(const std::string &b) override { if (st_ == State::CONNECTED) { ch_.send(b); ntx_ += int64_t(b.size()); } }
	std::string take_rx() override { std::string r; r.swap(rx_); return r; }
	void disconnect() override;
	void abort() override;
	Info info() const override;
	// the adapter's
	void adopt(int fd);                          // an accepted socket (responder)
	void dial(const std::string &host, const std::string &port);   // the connect thread (caller)
	void pump(double now);
	bool finished() const { return st_ == State::STANDBY && fd_ < 0 && !job_; }
	bool ready() const { return st_ == State::CONNECTED; }
	bool failed_before_up() const { return st_ == State::STANDBY && t_up_ == 0; }
	std::function<void(const std::string &)> log;

private:
	bool caller_;
	State st_ = State::CALLING;
	SecureChannel ch_;
	std::string peer_, where_;
	int fd_ = -1;
	std::shared_ptr<ConnJob> job_;
	double t0_ = 0, close_at_ = 0;
	bool want_close_ = false, shut_ = false;
	std::string rx_;
	void end(const std::string &why);
	size_t kernel_unacked() const;
};

class TcpAdapter : public Adapter {
public:
	struct Listener {
		SecureChannel::Mode mode;
		std::string spec;                        // as given: "internet:7300"
		int fd = -1;
	};
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	TrustCfg trust;
	bool sign = true;                            // rf-ip: ask for signed records (default on: 16 bytes per record)
	std::vector<Listener> listeners;

	~TcpAdapter() override;
	// "" or why not: binds every --tcp-listen
	std::string open_listeners();
	// "" or why not: the station key (made now when there is none)
	std::string ensure_key();
	static bool parse_listen(const std::string &spec, Listener &l, std::string &err);

	std::string name() const override { return "tcp"; }
	bool serves(const std::string &kind) const override { return kind == "internet" || kind == "rf-ip"; }
	bool rf(const std::string &kind) const override { return kind != "internet"; }
	double prior_rate(const std::string &) const override { return 200000.0; }
	void pump(double now) override;
	std::shared_ptr<Link> call(const std::string &peer, const std::string &kind, const std::string &addr, std::string &err) override;
	void set_listen(bool on) override { listen_ = on; }
	std::shared_ptr<Link> take_incoming() override
	{
		if (incoming_.empty()) return nullptr;
		auto l = incoming_.front();
		incoming_.pop_front();
		return l;
	}
	std::string status_json() const override;

private:
	bool listen_ = false;
	std::vector<std::shared_ptr<TcpLink>> live_;       // every link this adapter pumps
	std::vector<std::shared_ptr<TcpLink>> answering_;  // accepted, not yet authenticated
	std::deque<std::shared_ptr<Link>> incoming_;
	int refused_ = 0, accepted_ = 0;
	std::string last_refusal_;
};

}  // namespace signum::transport
