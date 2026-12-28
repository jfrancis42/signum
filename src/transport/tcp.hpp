// tcp.hpp: the TCP transports (docs/md/transports.md): `internet` (encrypted, both ends authenticated) and `rf-ip`
// (the amateur IP meshes, AREDN and HamWAN: the same handshake in verify mode, identity proved, data in clear).
// An `internet` link is of class `lan` or `internet` (reach.hpp, docs/md/transports.md "Signum instances over a LAN,
// WAN or VPN"): the same wire and the same encryption; only the routing treats them differently (a LAN link is part of
// the mesh). Its transport name is then "lan". Each end classes its own side; nothing about it goes on the wire.
//
// THE RULES. Internet links are encrypted, in every build (the amateur rules govern what goes out over the air, not
// what crosses the internet); there is no plain mode. An amateur IP mesh is RF, so rf-ip never encrypts: the
// handshake proves who is at the other end and every record carries a tag (by default), the data stays readable.
// A link is refused unless the far station's key is the one stored here for the call sign it claims (trust
// "stored", or "verified": also marked verified); first contact (a key not known yet is stored) only while the
// operator has started a bootstrap for that call by hand. A key that changed is refused, never replaced.
//
// The wire (version 1, 8-bit clean): frames TYPE(1) LEN(2, big-endian) BODY(LEN).
//   'P' preamble, in clear, each side sends one at once: "SGNT" VERSION(1)=1 MODE(1)='I'|'V'|'R' FLAGS(1) [rf-ip: LEN(1) CALL]
//       (MODE 'R': rf-ip from a build without signing (docs/md/signing.md): when either end says 'R' there is no
//        handshake and no tag at all: both ends are up as soon as each has the other's preamble, and 'D', 'E', 'C' carry
//        the data in clear, nothing added. A 'V' end takes that only with its flag bit 4 set (it does not refuse
//        unsigned links); an 'R' end always sets it.)
//       (bit 0: this side can do the hybrid post-quantum handshake; bit 1: it asks for signed records (rf-ip);
//        bit 2: a relay's control channel (relay.hpp): both ends must set it, so a relay port and a station's own
//        port never answer each other's handshake; bit 3: a training station (docs/md/training.md): the preamble
//        then ends with LEN(1) NETWORK, and the prologue below has "\ntraining:" NETWORK after its first line)
//   'H' the Noise XX handshake (Noise_XX_25519_AESGCM_SHA256, or Noise_XXhfs_25519+MLKEM768_... when both ends set
//       bit 0), prologue "Signum transport v1" + the initiator's preamble body + the responder's: a changed mode,
//       flag or call sign fails the handshake. internet: message 2's payload is the responder's call sign, message
//       3's the initiator's (encrypted in the handshake, so a call sign never crosses the internet in clear); rf-ip:
//       the call signs are in the preambles, in clear, and the payloads are empty (on amateur RF nothing is hidden
//       but what Noise itself must: the static keys inside the handshake, as Signum's on-air verify mode does).
//   'A' the responder accepts (the far key is trusted): internet: the AEAD of nothing; rf-ip: a tag.
//   'D' data, 'E' an error (why, in ASCII: the link then ends), 'C' the orderly end.
//   'S' (relay control channels only: preamble flag bit 2) the relay splices: this channel ends here, and every byte
//       after this record is the far station's own end-to-end session (relay.hpp), which the relay passes untouched.
//       internet: the body is the AES-256-GCM ciphertext of the data (the frame type as associated data);
//       rf-ip: the data in clear, followed by a 16-byte tag (the type and the data as associated data) when either
//       side asked for signed records. Each direction counts its own nonces from Noise's Split().
// An 'E' before the handshake completes is in clear (nothing secret: the reason for refusing).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "reach.hpp"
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
	// Relays only (their control channels, never a data link): a key not stored here is also good when a valid node
	// record for `call` carries it ("tk", reach.hpp). Null: stored keys only.
	std::function<bool(const std::string &call, const sc::Key32 &pub)> record_ok;
	// "" when `call` may use the key `pub` (storing it on a bootstrapped first contact), else why not
	std::string check(const std::string &call, const sc::Key32 &pub);
};

class SecureChannel {
public:
	enum Mode { INTERNET, RFIP };
	enum St { PRE, HS, WAIT_ACCEPT, UP, CLOSED, FAILED, SPLICED };   // (CLOSED: unused, kept for the state names)
	static constexpr size_t kRec = 16384;       // data per record at most

	SecureChannel(bool initiator, Mode mode, std::string mycall, std::string target, TrustCfg *trust, bool sign_want, bool relay_ctl = false)
	    : init_(initiator), mode_(mode), mycall_(upper(mycall)), target_(upper(target)), trust_(trust), sign_want_(sign_want), relay_ctl_(relay_ctl) {}

	void start();                                // our preamble
	void feed(const char *p, size_t n);
	void send(const std::string &data);          // app data (held until the channel is up)
	void close();                                // orderly: 'C' after everything given
	void refuse(const std::string &why);         // 'E' and the end
	void splice();                               // relay control: 'S', then the raw stream (SPLICED)
	std::string take_rest() { std::string r; r.swap(in_); return r; }   // SPLICED: what came after the 'S'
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
	bool plain() const { return plain_; }        // unsigned rf-ip (MODE 'R'): no handshake, nothing proves the far call
	size_t held() const { size_t n = 0; for (auto &s : held_) n += s.size(); return n; }

private:
	bool init_;
	Mode mode_;
	std::string mycall_, target_;
	TrustCfg *trust_;
	bool sign_want_;
	bool relay_ctl_;
	// The training network this end is in ("" = real; training.hpp): sent in the preamble (flag bit 3) and mixed into
	// the prologue, so a real and a training station, or two training networks, never complete a handshake
	std::string net_ = training::net();
	St st_ = PRE;
	std::string in_, my_pre_;
	sc::Handshake hs_;
	sc::CipherState tx_, rx_;
	std::deque<std::string> held_;
	std::string pre_call_;                       // rf-ip: the far station's call, from its preamble
	bool plain_ = false;                         // unsigned rf-ip (either end 'R')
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

bool split_hostport(const std::string &a, std::string &host, std::string &port);   // HOST:PORT, [V6]:PORT
void tune_socket(int fd);                    // no delay, keepalives (a vanished peer is noticed in ~90 s), non-blocking
// An address learnt from someone else's node record that this station will connect to: not a loopback, private,
// link-local or carrier-grade NAT literal (a record must not point a station at its own LAN), unless the knob
// SIGNUM_TCP_LAN_ADDRS is set (tests; a mesh that is one LAN). Names are taken (they are looked up when called).
bool learnt_addr_ok(const std::string &a);

class TcpLink : public Link {
public:
	TcpLink(bool caller, SecureChannel::Mode mode, const std::string &mycall, const std::string &peer, const std::string &where, TrustCfg *trust, bool sign_want,
	        bool relay_ctl = false);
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
	void set_lan(bool on) { lan_ = on; }         // an internet-mode link of class lan (its transport name is "lan")
	bool lan() const { return lan_; }
	// Through a relay (relay.hpp): before the link's own session, a control channel to the relay `relay_call` (its key
	// checked by `rtrust`) sends `cmd` ("CALL X" or "ACC ID") and waits for the splice; then the link's own session
	// runs end to end over the same socket. Call before dial().
	void via_relay(const std::string &relay_call, const std::string &cmd, TrustCfg *rtrust, const std::string &mycall);
	const std::string &relay() const { return relay_; }
	void pump(double now);
	bool finished() const { return st_ == State::STANDBY && fd_ < 0 && !job_; }
	bool ready() const { return st_ == State::CONNECTED; }
	bool failed_before_up() const { return st_ == State::STANDBY && t_up_ == 0; }
	std::function<void(const std::string &)> log;

private:
	bool caller_;
	bool lan_ = false;
	State st_ = State::CALLING;
	SecureChannel ch_;
	std::string peer_, where_;
	int fd_ = -1;
	std::shared_ptr<ConnJob> job_;
	double t0_ = 0, close_at_ = 0;
	bool want_close_ = false, shut_ = false;
	std::string rx_;
	std::unique_ptr<SecureChannel> pre_;         // the relay's control channel, until the splice
	std::string pre_cmd_, relay_;
	bool pre_sent_ = false;
	void end(const std::string &why);
	void start_session();                        // the socket is connected: the relay's channel first, or our own
	size_t kernel_unacked() const;
};

class RelayServer;   // relay.hpp

class TcpAdapter : public Adapter {
public:
	// The designated port (docs/md/transports.md "Designated ports"): a listener given without a port takes it, or the
	// next free one up to kPortSpan above it when another program (another Signum on this machine) holds it.
	static constexpr int kDefaultPort = 7390;
	static constexpr int kPortSpan = 9;
	int default_port = kDefaultPort;             // --tcp-port
	struct Listener {
		SecureChannel::Mode mode;
		std::string spec;                        // as given: "internet:7300", "lan", "lan:192.168.1.20:7390,class=lan"
		std::string host;                        // "" = every address
		int port = 0;                            // 0 = the designated port (default_port, or the next free one)
		int bound = 0;                           // the port it listens on (0: not open)
		char cls = 'a';                          // the class of the links it answers: 'a' by the caller's address, 'l' lan, 'i' internet
		int fd = -1;
		std::string where() const;               // "lan 0.0.0.0:7390"
	};
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	TrustCfg trust;
	TrustCfg relay_trust;                        // relays and their clients: stored keys, or the key a valid record carries
	bool sign = true;                            // rf-ip: ask for signed records (default on: 16 bytes per record)
	std::vector<Listener> listeners;
	// relays (relay.hpp): "auto" (a relay from the map, when this station listens for internet links and has no public
	// address), "off", or a call ("CALL" from the map, "CALL@HOST:PORT" given here)
	std::string relay_use = "auto";
	Reach *reach = nullptr;                      // the map's reach (reach.hpp): where relays are, who is registered where
	std::function<bool()> have_public;           // this station advertises an address others can call directly
	std::function<void(const std::string &)> on_relay_change;   // registered / lost: the record says it (reach "via")
	std::function<void(const std::string &event, const std::string &json)> event;   // "relay" events for the API
	RelayServer *relay_srv = nullptr;            // this station is a relay (owned by the Station)

	~TcpAdapter() override;
	// "" or why not: binds every --tcp-listen
	std::string open_listeners();
	// "" or why not: the station key (made now when there is none)
	std::string ensure_key();
	static bool parse_listen(const std::string &spec, Listener &l, std::string &err);

	std::string name() const override { return "tcp"; }
	bool serves(const std::string &kind) const override { return kind == "internet" || kind == "lan" || kind == "rf-ip"; }
	bool rf(const std::string &kind) const override { return kind == "rf-ip"; }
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
	void panel(ModemPanel &p, double now) const override;   // (modem_panel.cpp)
	std::shared_ptr<Link> panel_link() const override;
	// the relay this station is registered with ("" = none)
	std::string registered() const { return reg_ok_ ? reg_call_ : std::string(); }
	bool internet_listener() const { for (auto &l : listeners) if (l.mode == SecureChannel::INTERNET && l.fd >= 0) return true; return false; }

private:
	bool listen_ = false;
	// the relay client: one control link to the chosen relay
	std::shared_ptr<TcpLink> reg_;
	std::string reg_call_, reg_addr_, reg_rx_, reg_why_;
	bool reg_ok_ = false;
	double reg_since_ = 0, reg_next_ = 0, reg_backoff_ = 5;
	std::map<std::string, double> relay_bad_;   // relay call -> until when it is not tried again
	int relayed_in_ = 0, relayed_out_ = 0;
	void relay_pump(double now);
	bool pick_relay(std::string &call, std::string &addr, std::string &why) const;
	void relay_lost(const std::string &why, double now);
	std::string relay_json() const;
	std::vector<std::shared_ptr<TcpLink>> live_;       // every link this adapter pumps
	std::vector<std::shared_ptr<TcpLink>> answering_;  // accepted, not yet authenticated
	std::deque<std::shared_ptr<Link>> incoming_;
	int refused_ = 0, accepted_ = 0;
	std::string last_refusal_;
};

}  // namespace signum::transport
