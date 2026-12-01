// otp_session.hpp: the OTP record engine for the OTP encryption mode (1.6.0 WIP) — the security core, with
// NO modem, NO threads, NO frames, so it can be unit-tested end to end (two sessions, round-trip a stream).
//
// A session is one pad file, opened once (the fd survives the commit-ahead rename into used/, so the handshake
// marks the pad used before any payload and this still reads it). The pad is split into two disjoint halves by
// callsign (otp_pad.hpp half()): the lexicographically-lower station transmits from the first half, the higher
// from the second — A->B and B->A therefore never XOR the same bytes (the two-time-pad trap, invariant 1).
//
// Each direction's half is consumed strictly sequentially as a cursor:
//   [ 16 B Wegman-Carter hash key (once per session) ][ per record: clen keystream bytes | 16 B MAC mask ] ...
// Per record (mirrors the AES path src/crypto/link_crypto.cpp make_record/record_data):
//   plaintext record = [flag][ payload ]   flag 1 = zstd-compressed, 0 = raw (and both ends reset the stream);
//   ciphertext       = record XOR keystream(clen)                    (clen = record length);
//   wire body        = ciphertext(clen) || tag(16)                  tag = WC-MAC over the ciphertext, seq-bound.
// Encrypt-then-MAC. clen is recovered from the body length (tau is fixed at 16), and is bound into the MAC, so
// any truncation/extension/alteration fails the tag. The receiver reads the same clen, so both cursors advance
// in lockstep. ARQ delivers the logical stream in order, so a retransmit never re-consumes pad (invariant 1).
//
// Pad exhaustion: before a record, if the cursor + (clen + 16) would pass the end of this half, encrypt reports
// `exhausted` and emits nothing — the caller ends the link cleanly between records (teardown is unencrypted
// modem framing and consumes no pad). A used/garbled/short/over-run record fails; NOTHING ever goes out or is
// passed on in clear (invariant 5). Design: wip/otp-design.md, wip/otp-mac.md.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "otp_mac.hpp"
#include "otp_pad.hpp"

namespace signum {
namespace otp {

using Bytes = std::vector<uint8_t>;

class OtpSession {
public:
	static constexpr size_t kTau = 16;         // the WC-MAC tag length (bytes): forgery <= L/2^128, see otp_mac.hpp
	static constexpr size_t kHashKey = 16;     // the one-time hash key per direction, at the head of each half

	// Compression (optional). comp fills `out` and returns true on success (false = compressor error, the record
	// fails); the caller here decides raw vs compressed from whether it shrank. decomp turns n bytes at p back
	// into out (at most `max`); false on error. reset_c/reset_d start a fresh stream (called on a raw record, both
	// ends, exactly as the AES path). With comp unset, every record is raw and the resets are never called.
	struct Codec {
		std::function<bool(const std::string &, Bytes &)> comp;
		std::function<bool(const uint8_t *, size_t, std::string &, size_t)> decomp;
		std::function<void()> reset_c, reset_d;
	};
	void set_codec(Codec c) { codec_ = std::move(c); }

	~OtpSession() { close_fd(); }

	// Open the pad file and set up both cursors. i_am_lower: this station's callsign sorts below the peer's, so
	// it transmits from the first half. false + err on failure (cannot open, or the pad is too small).
	bool begin(const std::string &path, bool i_am_lower, std::string &err)
	{
		close_fd();
		fd_ = ::open(path.c_str(), O_RDONLY);
		if (fd_ < 0) { err = "cannot open the pad file"; return false; }
		struct stat st;
		if (::fstat(fd_, &st) != 0 || !S_ISREG(st.st_mode)) { err = "the pad is not a regular file"; close_fd(); return false; }
		total_ = size_t(st.st_size);
		const auto tx = PadStore::half(total_, i_am_lower, true);
		const auto rx = PadStore::half(total_, i_am_lower, false);
		const size_t need = kHashKey + kTau + 1;        // the hash key + at least a one-byte record + its tag
		if (tx.len < need || rx.len < need) { err = "the pad is too small for an OTP session"; close_fd(); return false; }
		if (!read_pad(tx.off, tx_k16_, kHashKey) || !read_pad(rx.off, rx_k16_, kHashKey)) { err = "cannot read the pad"; close_fd(); return false; }
		tx_cur_ = tx.off + kHashKey; tx_end_ = tx.off + tx.len;
		rx_cur_ = rx.off + kHashKey; rx_end_ = rx.off + rx.len;
		tx_seq_ = rx_seq_ = 0;
		ok_ = true;
		return true;
	}

	struct Enc { bool ok = false, exhausted = false; Bytes body; };
	// Encrypt one plaintext chunk (the caller cuts to at most kBatch). exhausted: this record will not fit the
	// remaining pad — nothing is emitted, end the link. ok=false without exhausted: a compressor error.
	Enc encrypt(const std::string &plain)
	{
		Enc e;
		if (!ok_) return e;
		Bytes rec(1, 0);                                 // [flag]
		if (codec_.comp) {
			Bytes c;
			if (!codec_.comp(plain, c)) return e;        // compressor error: ok=false, not exhausted
			if (c.size() < plain.size()) { rec[0] = 1; rec.insert(rec.end(), c.begin(), c.end()); }
			else if (codec_.reset_c) codec_.reset_c();   // did not shrink: raw, both ends start a new stream
		}
		if (rec[0] == 0) rec.insert(rec.end(), plain.begin(), plain.end());
		const size_t clen = rec.size();
		if (tx_cur_ + clen + kTau > tx_end_) { e.exhausted = true; return e; }

		Bytes pad(clen + kTau);
		if (!read_pad(tx_cur_, pad.data(), pad.size())) return e;   // ok=false: treat as a hard failure
		Bytes ct(clen);
		for (size_t i = 0; i < clen; i++) ct[i] = rec[i] ^ pad[i];
		uint8_t tagb[kTau];
		otp::tag(tx_seq_, ct.data(), clen, tx_k16_, pad.data() + clen, kTau, tagb);

		e.body = std::move(ct);
		e.body.insert(e.body.end(), tagb, tagb + kTau);
		tx_cur_ += clen + kTau; tx_seq_++;
		wipe(rec); wipe(pad);
		e.ok = true;
		return e;
	}

	struct Dec { bool ok = false, exhausted = false, auth_fail = false; std::string plain; };
	// Decrypt one wire body (ciphertext || 16-byte tag). auth_fail: the tag did not check (altered, replayed,
	// reordered, or the wrong pad) — the link ends and NOTHING is passed on. exhausted: the body needs more pad
	// than this half has left. A short or undecompressable body is auth_fail/ok=false; never clear text.
	Dec decrypt(const Bytes &body)
	{
		Dec d;
		if (!ok_) return d;
		if (body.size() < kTau + 1) { d.auth_fail = true; return d; }   // need a flag byte + a tag at least
		const size_t clen = body.size() - kTau;
		if (rx_cur_ + clen + kTau > rx_end_) { d.exhausted = true; return d; }

		Bytes pad(clen + kTau);
		if (!read_pad(rx_cur_, pad.data(), pad.size())) return d;
		if (!otp::verify(rx_seq_, body.data(), clen, rx_k16_, pad.data() + clen, kTau, body.data() + clen)) {
			wipe(pad); d.auth_fail = true; return d;
		}
		Bytes rec(clen);
		for (size_t i = 0; i < clen; i++) rec[i] = body[i] ^ pad[i];
		rx_cur_ += clen + kTau; rx_seq_++;
		wipe(pad);

		if (rec[0] > 1) { wipe(rec); d.auth_fail = true; return d; }    // unknown flag (authenticated, so a bug/mismatch)
		if (rec[0] == 0) { d.plain.assign(rec.begin() + 1, rec.end()); if (codec_.reset_d) codec_.reset_d(); }
		else if (!codec_.decomp || !codec_.decomp(rec.data() + 1, rec.size() - 1, d.plain, kMaxPlain)) { wipe(rec); return d; }
		wipe(rec);
		d.ok = true;
		return d;
	}

	bool active() const { return ok_; }
	size_t tx_remaining() const { return (ok_ && tx_cur_ <= tx_end_) ? tx_end_ - tx_cur_ : 0; }
	size_t rx_remaining() const { return (ok_ && rx_cur_ <= rx_end_) ? rx_end_ - rx_cur_ : 0; }
	size_t pad_total() const { return total_; }
	// Bytes of plaintext (before compression) this direction can still carry, worst case (every record raw,
	// paying flag+tag per kBatch chunk). A conservative figure for the "pad nearly out" warning.
	size_t tx_plain_budget(size_t batch) const
	{
		size_t rem = tx_remaining(), chunks = rem / (batch + 1 + kTau);
		size_t tail = rem - chunks * (batch + 1 + kTau);
		return chunks * batch + (tail > 1 + kTau ? tail - 1 - kTau : 0);
	}

private:
	static constexpr size_t kMaxPlain = 1u << 20;        // a decompressed record at most (matches the AES path's cap scale)
	bool read_pad(size_t off, uint8_t *buf, size_t n) const
	{
		size_t got = 0;
		while (got < n) {
			const ssize_t r = ::pread(fd_, buf + got, n - got, off_t(off + got));
			if (r <= 0) return false;
			got += size_t(r);
		}
		return true;
	}
	static void wipe(Bytes &b) { if (!b.empty()) std::memset(b.data(), 0, b.size()); }
	static void wipe(std::string &s) { if (!s.empty()) std::memset(&s[0], 0, s.size()); }
	void close_fd() { if (fd_ >= 0) { ::close(fd_); fd_ = -1; } ok_ = false; }

	int fd_ = -1;
	bool ok_ = false;
	size_t total_ = 0, tx_end_ = 0, tx_cur_ = 0, rx_end_ = 0, rx_cur_ = 0;
	uint8_t tx_k16_[kHashKey]{}, rx_k16_[kHashKey]{};
	uint64_t tx_seq_ = 0, rx_seq_ = 0;
	Codec codec_;
};

}  // namespace otp
}  // namespace signum
