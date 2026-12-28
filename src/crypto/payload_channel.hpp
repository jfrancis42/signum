// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// payload_channel.hpp: Signum's PAYLOAD encryption (and identity check) over any byte-stream link between two
// Signums: the external modems that have no encryption of their own (VARA-protocol modems, ardopcf, KISS, Dire Wolf's
// AGW port, an SCS PACTOR modem). docs/md/encryption.md "Over every modem: native or payload".
//
// It is one implementation for every modem: the transport layer wraps the modem's link in it (src/transport/
// crypto_link.hpp) when the switch asks for it (--encryption on: encrypted; verify: the identity check, data in clear),
// and never when the modem encrypts the link itself (wrol-xara: "native"), on Signum's own HF link (its own link
// encryption, link_crypto.hpp) or on TCP (Noise, always). It reuses the keys, the trust policy (tofu / stored /
// verified), the pre-shared keys, the SAS, the post-quantum hybrid and the record method of the link encryption.
//
// THE RULE (as on Signum's own link): when the switch requires protection, no user byte goes out in clear and none
// is passed on unchecked. Every failure (the other end sends in clear, has encryption off, another mode, no common
// way to prove its identity, a wrong or changed key, a bad tag, a replayed or reordered record, a timeout, a decoding
// error, out of memory) ends the link with the reason at both ends where it can be told; data held is discarded.
//
// What payload encryption does NOT hide (the owner accepted it, 2026-12-27): the modem's own connect and its headers
// (both call signs, in clear, as the modem sends them), when and how much is sent, the modem's own control traffic,
// and this layer's preamble (the version, the mode, the flags and the sender's call sign, in clear; the handshake
// binds them). Native encryption (wrol-xara) hides more of the modem's own frames; Signum's own link hides its records.
//
// THE WIRE (version 1, 8-bit clean, docs/md/compatibility.md "payload"):
//   marker  "ESC SIGNUM-SEC/1 CR" (14 bytes), each end at once, before anything else. A station that does not
//           protect its links knows the marker and ends the link with the reason (crypto_link.hpp's guard); an older
//           one shows it as a line of text (as the keyboard link's marker "ESC SIGNUM-KBD/1 CR").
//   frames  TYPE(1) LEN(2, big-endian) BODY(LEN)
//   'P' the preamble, in clear: VERSION(1)=1 MODE(1)='E' (encrypted) | 'V' (verify: the identity check, data in clear)
//       FLAGS(1) CALLLEN(1) CALL. Flags: bit 0 can do the post-quantum hybrid, bit 1 requires it, bit 2 has a key
//       pair, bit 3 has a pre-shared key for the other station, bit 4 offers compression (zen1), bit 5 asks for a tag
//       on every record (verify). Unknown bits are ignored.
//   'H' the Noise handshake (Noise_{IK,IKpsk2,XX,XXpsk3,NNpsk0}_25519_AESGCM_SHA256, or ...hfs_25519+MLKEM768_... when
//       both require post-quantum), the prologue "Signum payload v1" or "Signum payload verify v1", NUL, the caller's
//       preamble body, NUL, the callee's. The caller's first message starts with the pattern letter (N I i X x, as
//       link_crypto). The caller picks the pattern as Signum's own link does: IK when it holds the callee's key, XX
//       when not (or when the last IK call was refused), the psk variants when both hold a pre-shared key for each
//       other, NNpsk0 when only pre-shared keys are held.
//   'C' (verify only) key confirmation, once from each end when its handshake is done: the AES-GCM tag of nothing,
//       associated data "Signum payload verify v1 clear" + one byte (1: every record tagged).
//   'D' a record: encrypted: AES-256-GCM(associated data "D", FLAG(1) DATA), FLAG 0 raw, 1 zstd+en1 (the stream
//       context reset on both ends after a raw record); verify: FLAG(1) DATA in clear, then the 16-byte tag of
//       ("D" FLAG DATA) when either end asked for tags. At most 1024 bytes of DATA before compression. Each direction
//       counts its own nonces from Noise's Split() and rekeys (Noise Rekey()) after every 65536 records.
//   'Z' the orderly end (sealed: encrypted, the AEAD of nothing, associated data "Z"; verify, its tag): what was sent
//       is complete. A link that ends without it was cut off, and says so.
//   'E' an error, in clear (ASCII, at most 300 bytes): the reason, sent before the link ends so the other end can say
//       it. (Not authenticated: an attacker who can send it could also have cut the link.)
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>

#include "keys.hpp"
#include "trust.hpp"

namespace signum::crypto {

constexpr const char kPayloadMarker[] = "\x1bSIGNUM-SEC/1\r";    // this version's marker
constexpr size_t kPayloadMarkerLen = sizeof kPayloadMarker - 1;  // 14
constexpr const char kPayloadMarkerStem[] = "\x1bSIGNUM-SEC/";   // any version's: what the guard looks for
constexpr size_t kPayloadMarkerStemLen = sizeof kPayloadMarkerStem - 1;
constexpr int kPayloadVersion = 1;                               // the format (src/util/flavors.hpp "payload")
constexpr size_t kPayloadRec = 1024;                             // plaintext per record at most

// What the station asks for on a link over a modem without its own encryption (the switch, and the settings that
// go with it: src/transport/transport.hpp Hub::payload).
struct PayloadPolicy {
	enum Need { NONE, VERIFY, ENCRYPT, REFUSE };
	Need need = NONE;                    // NONE: links in clear (the switch off or signing); REFUSE: none at all (otp)
	std::string refuse_why;              // REFUSE: why
	Trust trust = Trust::TOFU;           // the first-contact policy (encryption's, or verify's)
	bool pq = false;                     // ENCRYPT: require the hybrid post-quantum handshake (both ends must)
	bool compress = true;                // offer zstd+en1 (both must)
	bool sign = false;                   // VERIFY: a tag on every record
	double wait_s = 60;                  // the handshake, at most this long (pq: at least 180 s)
	KeyStore *ks = nullptr;
	// a station presented another key than the one stored for it (the link fails): for the GUI's Replace stored key
	std::function<void(const std::string &call, const std::string &stored_as, const Key32 &old_pub, const Key32 &new_pub)> changed_key;
	std::function<void()> changed;   // the key store changed (a key stored at first contact): the GUI's Known stations refresh
	std::set<std::string> *xx_next = nullptr;   // stations whose last IK call they refused: XX next time (the Hub keeps it)
	double wait() const { return need == ENCRYPT && pq ? (wait_s > 180 ? wait_s : 180.0) : wait_s; }
	bool protects() const { return need == VERIFY || need == ENCRYPT; }
	static const char *need_name(Need n) { return n == VERIFY ? "verify" : n == ENCRYPT ? "on" : n == REFUSE ? "refuse" : "off"; }
};

#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
class Zstd;
class Handshake;

class PayloadChannel {
public:
	enum St { START, PRE, HS, UP, FAILED };

	// initiator: this end placed the call. mycall: this station; peer: the far station as the modem names it (the one
	// called, or the caller the modem reported; "" = not known).
	PayloadChannel(bool initiator, const PayloadPolicy &pol, const std::string &mycall, const std::string &peer);
	~PayloadChannel();
	PayloadChannel(const PayloadChannel &) = delete;
	PayloadChannel &operator=(const PayloadChannel &) = delete;

	void start(double now);                      // our marker and preamble (into out)
	void feed(const char *p, size_t n, double now);
	void feed(const std::string &s, double now) { feed(s.data(), s.size(), now); }
	void tick(double now);                       // the handshake's time limit
	void send(const std::string &d) { if (st_ != FAILED && !close_asked_) held_ += d; }   // plaintext (held until up)
	size_t held() const { return held_.size(); }
	// Records from what is held, while the link has room for `room` more bytes (at most `max_records`).
	void pump(size_t room, int max_records = 4);
	void close() { close_asked_ = true; }        // 'Z' once everything held is in records (pump)
	bool close_sent() const { return z_sent_; }
	void refuse(const std::string &why) { fail(why, true); }

	std::string out;                             // bytes for the link (take them)
	std::string app;                             // plaintext received (take it)
	St st() const { return st_; }
	bool up() const { return st_ == UP; }
	bool failed() const { return st_ == FAILED; }
	const std::string &why() const { return why_; }
	bool peer_closed() const { return peer_z_; }

	// the session, for the status (Info, the panel)
	bool encrypt() const { return mode_ == 'E'; }
	bool pq() const { return pq_; }
	bool signed_records() const { return sign_; }
	bool compressing() const { return comp_; }
	bool peer_verified() const { return peer_verified_; }
	const std::string &peer_call() const { return peer_call_; }
	const std::string &peer_fp() const { return peer_fp_; }
	const std::string &sas() const { return sas_; }
	const std::string &pattern() const { return pattern_; }
	const std::string &key_note() const { return key_note_; }   // "known, verified", "new: stored, NOT verified", "pre-shared key"
	uint64_t records_out() const { return tx_rec_; }
	uint64_t records_in() const { return rx_rec_; }
	// Tests only: the rekey interval (records each way)
	void set_rekey_every(uint64_t n) { rekey_every_ = n ? n : 1; }

private:
	bool init_;
	PayloadPolicy pol_;
	std::string mycall_, peer_;
	St st_ = START;
	char mode_ = 'E';
	std::string why_, in_, my_pre_, peer_pre_, held_;
	bool marker_seen_ = false, close_asked_ = false, z_sent_ = false, peer_z_ = false;
	bool pq_ = false, sign_ = false, comp_ = false, psk_ = false, psk_only_ = false;
	bool peer_verified_ = false, c_sent_ = false, c_seen_ = false;
	std::string peer_call_, peer_fp_, sas_, pattern_, key_note_, psk_name_;
	Key32 peer_pub_{};
	double t0_ = 0;
	std::unique_ptr<Handshake> hs_;
	std::unique_ptr<Zstd> zs_;
	uint64_t tx_n_ = 0, rx_n_ = 0, tx_rec_ = 0, rx_rec_ = 0, rekey_every_ = 1u << 16;

	void frame(uint8_t type, const std::string &body);
	void fail(const std::string &w, bool tell);
	void handle(uint8_t type, const std::string &body, double now);
	void preamble_in(const std::string &body);
	void handshake_in(const std::string &body);
	bool trust(const Key32 &rs);
	void handshake_done();
	void record_in(const std::string &body);
	bool tag(const std::string &ad, std::string &out);           // our tag of nothing over ad (verify)
	bool check_tag(const std::string &ad, const std::string &t); // theirs
	std::string own_key_text() const;
};
#endif

}  // namespace signum::crypto
