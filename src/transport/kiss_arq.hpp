// kiss_arq.hpp: Signum's own reliable link over a KISS modem (docs/md/transports.md "KISS modems"): the KISS framing,
// the AX.25 UI frame each packet travels in, and the selective-repeat ARQ that turns unconnected KISS data frames
// into the reliable, ordered byte stream a transport Link carries. No I/O here (kiss_modem.hpp does the sockets and
// serial ports) and no clock of its own: every call is given `now`, so the unit test runs it in simulated time.
//
// Why: modem73, a KISS TNC (Kantronics, ...) or Dire Wolf's KISS port move single frames, unconnected, with no
// retries. Signum's sync needs a reliable stream, so both ends run this. It is Signum's own protocol, written for
// this (nothing taken from another code base); both ends must be Signum.
//
// On the wire, every packet is one KISS data frame (FEND 0x00|port<<4 ... FEND, FESC escaping) holding one AX.25 UI
// frame: destination and source address (6 shifted characters + SSID each), control 0x03, PID 0xF0, then the info
// field below. AX.25 so that Dire Wolf and KISS TNCs accept it as they accept any packet, and so that the source call
// identifies the station on the air. Info field, version 1, big-endian:
//
//   0-1  'S' 'K'      magic          2  version (1)       3  type       4  flags (bit 0 POLL: answer now)
//   5-6  session id   (the caller's, random; a packet of another session is never taken for this one)
//   CONN, ACCEPT:  7 window (frames, 1-32)   8-9 mtu (the largest KISS frame payload this end takes)
//   DATA:          7-8 seq   9-10 ack   11-14 sack bitmap   15- the bytes
//   ACK:           7-8 ack   9-12 sack bitmap
//   DISC, DISC_ACK, REJECT:  7 reason (REJECT: 1 busy, 2 not listening, 3 version; DISC: 0 orderly, 1 aborted, 2 no such link)
//
// ack = the next sequence number expected (everything before it has arrived); bit i of the bitmap = seq ack+1+i has
// arrived too. Sequence numbers are 16 bits and wrap; at most `window` (<= 32) are outstanding.
//
// The link: the caller sends CONN (again on its timeout); the called station answers ACCEPT (window and mtu the smaller
// of the two ends') and is up; the caller is up on ACCEPT (or on the first DATA of the session). Data: up to `window`
// frames in flight, POLL on the frame that fills the window and no new frame until something comes back (half
// duplex: a window refilled frame by frame makes the far end answer, deaf, mid-burst); the receiver answers a POLL at once, and otherwise
// acknowledges when the frames stop coming (1.5 times the gap between them), with one ACK for the whole burst (or in a
// DATA frame of its own, which always carries the acknowledgement). A frame the bitmap shows missing behind a later one
// that arrived is sent again at once; when nothing comes back in time the oldest unacknowledged frame is sent again with
// POLL, the time doubled (once), and after max_tries timeouts in a row the link is given up. The time is fitted to what
// was measured (least squares, 2-90 s): a latency plus the bytes ahead in the modem over a rate, plus 4 times the fit's
// error. Writes within 0.5 s go in one frame. An idle link is probed (an ACK with POLL) after `keepalive` seconds and
// given up after 8 probes unanswered. DISC (after everything given is acknowledged), answered by DISC_ACK, ends it.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace signum::transport::kiss {

// ---- KISS ------------------------------------------------------------------------------------------------------
constexpr uint8_t FEND = 0xC0, FESC = 0xDB, TFEND = 0xDC, TFESC = 0xDD;
enum Cmd : uint8_t { DATA = 0x00, TXDELAY = 0x01, PERSIST = 0x02, SLOTTIME = 0x03, TXTAIL = 0x04, FULLDUPLEX = 0x05, RETURN = 0xFF };
// FEND type payload FEND, escaped. type = port << 4 | cmd (RETURN: the whole byte 0xFF).
std::string encode(uint8_t type, const std::string &payload);
inline std::string encode_data(const std::string &payload, int port = 0) { return encode(uint8_t((port & 15) << 4), payload); }
// The frame that takes a KISS TNC back to its command mode: C0 FF C0.
inline std::string return_frame() { return std::string("\xC0\xFF\xC0", 3); }

// Bytes in, frames out, however the reads cut them: junk before the first FEND and empty frames are dropped, a frame
// longer than `max` is dropped whole.
class Decoder {
public:
	struct Frame { uint8_t type = 0; std::string data; };
	explicit Decoder(size_t max = 16384) : max_(max) {}
	std::vector<Frame> feed(const char *p, size_t n);
	std::vector<Frame> feed(const std::string &s) { return feed(s.data(), s.size()); }
	void reset() { in_ = esc_ = over_ = false; cur_.clear(); }
private:
	size_t max_;
	bool in_ = false, esc_ = false, over_ = false;
	std::string cur_;
};

// ---- AX.25 UI ----------------------------------------------------------------------------------------------------
// (Calls: transport::ax25_call in agw.hpp, CALL or CALL-SSID canonical, "" when not an AX.25 call.)
// The UI frame dst <- src with the info field; "" if either call cannot be written in AX.25.
std::string ax25_ui(const std::string &dst, const std::string &src, const std::string &info);
// A UI frame with PID F0 (digipeater addresses allowed and skipped): its calls (canonical) and info. false otherwise.
bool ax25_parse(const std::string &f, std::string &dst, std::string &src, std::string &info);

// ---- the packets ---------------------------------------------------------------------------------------------------
constexpr uint8_t VERSION = 1;
enum Type : uint8_t { CONN = 1, ACCEPT = 2, DAT = 3, ACK = 4, DISC = 5, DISC_ACK = 6, REJECT = 7 };
enum Flag : uint8_t { POLL = 1 };
constexpr size_t DATA_HDR = 15, AX25_HDR = 16;   // the DATA header; the AX.25 addresses, control and PID
struct Pkt {
	uint8_t version = VERSION, type = 0, flags = 0;
	uint16_t sid = 0;
	uint16_t seq = 0, ack = 0;           // DATA: seq, ack; ACK: ack
	uint32_t sack = 0;
	uint8_t window = 0, reason = 0;      // CONN/ACCEPT: window; DISC/DISC_ACK/REJECT: reason
	uint16_t mtu = 0;
	std::string body;                    // DATA
	std::string encode() const;
	// false: not one of ours (no magic, too short). A packet of another version parses (version set) with its type.
	static bool parse(const std::string &info, Pkt &p);
};
const char *type_name(uint8_t t);

// ---- the link ----------------------------------------------------------------------------------------------------
struct Cfg {
	int window = 8;                      // frames in flight (1-32)
	size_t mtu = 256;                    // the largest KISS frame payload (AX.25 frame) to send and to accept
	double rate = 150;                   // bytes/s assumed before anything is measured
	double latency = 6;                  // s, the same: a frame's turn-round besides its own air time
	int max_tries = 8;                   // timeouts in a row without progress before the link is given up
	double keepalive = 60;               // s idle before a probe
	double call_timeout = 180;           // s before an unanswered call is given up
};

class Arq {
public:
	enum St { CALLING, UP, CLOSING, DOWN };
	Cfg cfg;
	std::string me, far;                 // AX.25 calls (canonical)
	uint16_t sid = 0;
	// a packet to send: the AX.25 frame (the caller wraps it in KISS)
	std::function<void(const std::string &frame)> out;
	std::function<void(const std::string &line)> trace;   // optional: every packet in and out, every timeout (debugging)

	void call(double now);                               // as the caller: CONN
	void accept(const Pkt &conn, double now);            // as the called station: ACCEPT
	void on_pkt(const Pkt &p, double now);               // a packet of this session from `far`
	void pump(double now);
	void send(const std::string &b) { if (st_ == UP && !closing_) waiting_ += b; }
	std::string take_rx() { std::string r; r.swap(rx_); return r; }
	void close(double now);                              // orderly: DISC once everything given is acknowledged
	void abort(double now);                              // DISC once, down at once

	St state() const { return st_; }
	bool caller() const { return caller_; }
	size_t tx_pending() const;                           // given and not yet acknowledged
	const std::string &why() const { return why_; }      // why it went down ("" = orderly)
	double up_at() const { return t_up_; }
	// measurements, for the status and the test
	double rate() const { return rate_; }
	double latency() const { return lat_; }
	int rtt_samples() const { return n_rtt_; }             // round trips the fit has seen
	long sent_frames() const { return n_sent_; }
	long resent_frames() const { return n_resent_; }
	long timeouts() const { return n_timeouts_; }
	size_t payload() const { return cfg.mtu > AX25_HDR + DATA_HDR ? cfg.mtu - AX25_HDR - DATA_HDR : 1; }
	size_t frames_in_flight() const { return fly_.size(); }   // sent, not yet acknowledged (the front panel)
	bool awaiting_answer() const { return answer_due_; }      // a POLL is out: no new frame until the far end answers
	double rto(size_t queued) const;                     // the timeout for a frame with `queued` bytes ahead of it (and its own)

private:
	struct Seg { uint16_t seq; std::string b; double t = 0; long order = 0, first = 0; int tries = 0; bool sacked = false; bool last = false; size_t q = 0; };
	St st_ = CALLING;
	bool caller_ = false, closing_ = false, disc_sent_ = false;
	std::string why_, waiting_, rx_;
	std::deque<Seg> fly_;                 // in flight, oldest first (fly_[0].seq == una_)
	uint16_t una_ = 0, nxt_ = 0;          // oldest unacknowledged, next new
	uint16_t rnxt_ = 0;                   // next expected in
	std::map<uint16_t, std::string> ooo_; // arrived ahead of rnxt_
	bool ack_now_ = false;
	bool answer_due_ = false;   // a POLL went out and is not acknowledged yet: no new frames until it is
	uint16_t poll_seq_ = 0;     // (that frame)
	long burst_open_ = -1, burst_first_ = 0;   // sending order of the first frame: of the burst being sent; of the last POLLed one
	double ack_at_ = 0, last_in_ = 0, gap_ = 0;   // the receiver's ACK timer, the last DATA in, the (longest recent) gap between DATA
	double t_up_ = 0, t_call_ = 0, t_next_ = 0, t_rx_ = 0, t_probe_ = 0, t_wait_ = 0, t_disc_ = 0;
	int tries_ = 0, probes_ = 0, disc_tries_ = 0;
	size_t q_ = 0;                        // air bytes handed to the modem and perhaps not yet sent (handed after the last one known to have arrived)
	double backoff_ = 1;
	int n_rtt_ = 0;
	double rate_ = 0, lat_ = 0, dev_ = 0; // fitted: air bytes/s, the fixed latency (s), the error of the fit (s)
	double fw_ = 0, fx_ = 0, fy_ = 0, fxx_ = 0, fxy_ = 0;   // the fit's weighted sums
	long n_sent_ = 0, n_resent_ = 0, n_timeouts_ = 0;
	double t_timeout_ = -1;               // the last timeout
	void start(double now);
	void sample(double rtt, size_t q);
	uint32_t sack_bits() const;
	void emit(Pkt p, double now);
	void tx_seg(Seg &s, bool poll, bool last, double now);
	void send_ack(bool poll, double now);
	void got_ack(uint16_t ack, uint32_t sack, double now);
	void got_data(const Pkt &p, double now);
	void down(const std::string &why);
	void arm(double now, size_t q) { t_next_ = now + rto(q) * backoff_; }
	size_t in_flight() const;
};

int16_t sdiff(uint16_t a, uint16_t b);   // a - b as a signed distance

}  // namespace signum::transport::kiss
