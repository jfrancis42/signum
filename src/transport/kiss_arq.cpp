// kiss_arq.cpp: KISS framing, AX.25 UI frames and the selective-repeat link over them (kiss_arq.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "kiss_arq.hpp"
#include "agw.hpp"   // (ax25_call)

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace signum::transport::kiss {

int16_t sdiff(uint16_t a, uint16_t b) { return int16_t(uint16_t(a - b)); }

// ---- KISS ------------------------------------------------------------------------------------------------------
static void esc(std::string &o, uint8_t b)
{
	if (b == FEND) { o += char(FESC); o += char(TFEND); }
	else if (b == FESC) { o += char(FESC); o += char(TFESC); }
	else o += char(b);
}

std::string encode(uint8_t type, const std::string &payload)
{
	std::string o;
	o.reserve(payload.size() + payload.size() / 16 + 4);
	o += char(FEND);
	esc(o, type);
	for (char c : payload) esc(o, uint8_t(c));
	o += char(FEND);
	return o;
}

std::vector<Decoder::Frame> Decoder::feed(const char *p, size_t n)
{
	std::vector<Frame> out;
	for (size_t i = 0; i < n; i++) {
		uint8_t b = uint8_t(p[i]);
		if (b == FEND) {
			if (in_ && !over_ && !cur_.empty()) out.push_back(Frame{uint8_t(cur_[0]), cur_.substr(1)});
			cur_.clear();
			in_ = true;
			esc_ = over_ = false;
			continue;
		}
		if (!in_) continue;
		if (esc_) {
			esc_ = false;
			if (b == TFEND) b = FEND;
			else if (b == TFESC) b = FESC;   // (anything else after FESC: kept as it is)
		} else if (b == FESC) {
			esc_ = true;
			continue;
		}
		if (cur_.size() > max_) over_ = true;
		else cur_ += char(b);
	}
	return out;
}

// ---- AX.25 -------------------------------------------------------------------------------------------------------
static void put_addr(std::string &o, const std::string &call, bool cbit, bool last)
{
	const size_t d = call.find('-');
	const std::string base = call.substr(0, d);
	const int ssid = d == std::string::npos ? 0 : std::atoi(call.c_str() + d + 1);
	for (size_t i = 0; i < 6; i++) o += char((i < base.size() ? uint8_t(base[i]) : uint8_t(' ')) << 1);
	o += char((cbit ? 0x80 : 0) | 0x60 | (ssid << 1) | (last ? 1 : 0));
}

std::string ax25_ui(const std::string &dst, const std::string &src, const std::string &info)
{
	const std::string d = transport::ax25_call(dst), s = transport::ax25_call(src);
	if (d.empty() || s.empty()) return "";
	std::string o;
	o.reserve(AX25_HDR + info.size());
	put_addr(o, d, true, false);         // a command frame: C bit set in the destination
	put_addr(o, s, false, true);
	o += char(0x03);                     // UI
	o += char(0xF0);                     // no layer 3
	return o + info;
}

static std::string get_addr(const std::string &f, size_t at)
{
	std::string c;
	for (size_t i = 0; i < 6; i++) {
		const char ch = char(uint8_t(f[at + i]) >> 1);
		if (ch == ' ') break;
		if (!std::isalnum((unsigned char)ch)) return "";
		c += char(std::toupper((unsigned char)ch));
	}
	if (c.empty()) return "";
	const int ssid = (uint8_t(f[at + 6]) >> 1) & 15;
	return ssid ? c + "-" + std::to_string(ssid) : c;
}

bool ax25_parse(const std::string &f, std::string &dst, std::string &src, std::string &info)
{
	size_t at = 0;
	int n = 0;
	for (;;) {
		if (at + 7 > f.size() || n >= 10) return false;
		const bool last = uint8_t(f[at + 6]) & 1;
		if (n == 0) dst = get_addr(f, at);
		else if (n == 1) src = get_addr(f, at);
		at += 7;
		n++;
		if (last) break;
	}
	if (n < 2 || dst.empty() || src.empty() || at + 2 > f.size()) return false;
	if ((uint8_t(f[at]) & ~0x10) != 0x03 || uint8_t(f[at + 1]) != 0xF0) return false;   // UI (P/F either way), PID F0
	info = f.substr(at + 2);
	return true;
}

// ---- the packets ---------------------------------------------------------------------------------------------------
static void u16(std::string &o, uint16_t v) { o += char(v >> 8); o += char(v & 0xFF); }
static void u32(std::string &o, uint32_t v) { u16(o, uint16_t(v >> 16)); u16(o, uint16_t(v & 0xFFFF)); }
static uint16_t g16(const std::string &s, size_t i) { return uint16_t(uint8_t(s[i]) << 8 | uint8_t(s[i + 1])); }
static uint32_t g32(const std::string &s, size_t i) { return uint32_t(g16(s, i)) << 16 | g16(s, i + 2); }

std::string Pkt::encode() const
{
	std::string o = "SK";
	o += char(version);
	o += char(type);
	o += char(flags);
	u16(o, sid);
	switch (type) {
	case CONN: case ACCEPT: o += char(window); u16(o, mtu); break;
	case DAT: u16(o, seq); u16(o, ack); u32(o, sack); o += body; break;
	case ACK: u16(o, ack); u32(o, sack); break;
	default: o += char(reason); break;
	}
	return o;
}

bool Pkt::parse(const std::string &s, Pkt &p)
{
	if (s.size() < 7 || s[0] != 'S' || s[1] != 'K') return false;
	p = Pkt();
	p.version = uint8_t(s[2]);
	p.type = uint8_t(s[3]);
	p.flags = uint8_t(s[4]);
	p.sid = g16(s, 5);
	if (p.version != VERSION) return true;   // (another version: only its type and session are read)
	switch (p.type) {
	case CONN: case ACCEPT:
		if (s.size() < 10) return false;
		p.window = uint8_t(s[7]);
		p.mtu = g16(s, 8);
		return true;
	case DAT:
		if (s.size() < DATA_HDR) return false;
		p.seq = g16(s, 7); p.ack = g16(s, 9); p.sack = g32(s, 11);
		p.body = s.substr(DATA_HDR);
		return true;
	case ACK:
		if (s.size() < 13) return false;
		p.ack = g16(s, 7); p.sack = g32(s, 9);
		return true;
	case DISC: case DISC_ACK: case REJECT:
		p.reason = s.size() > 7 ? uint8_t(s[7]) : 0;
		return true;
	default: return false;
	}
}

const char *type_name(uint8_t t)
{
	switch (t) {
	case CONN: return "CONN"; case ACCEPT: return "ACCEPT"; case DAT: return "DATA"; case ACK: return "ACK";
	case DISC: return "DISC"; case DISC_ACK: return "DISC_ACK"; case REJECT: return "REJECT";
	default: return "?";
	}
}

// ---- the link ----------------------------------------------------------------------------------------------------
static size_t air(const std::string &b) { return b.size() + AX25_HDR + DATA_HDR; }

double Arq::rto(size_t q) const
{
	const double t = lat_ + double(q) / std::max(rate_, 1.0) + 4 * dev_ + 1;
	return std::min(90.0, std::max(2.0, t));
}

size_t Arq::in_flight() const
{
	size_t n = 0;
	for (const Seg &s : fly_) if (!s.sacked) n += air(s.b);
	return n;
}

size_t Arq::tx_pending() const
{
	if (st_ == DOWN) return 0;
	size_t n = waiting_.size();
	for (const Seg &s : fly_) n += s.b.size();
	return n;
}

void Arq::start(double now)
{
	cfg.window = std::max(1, std::min(32, cfg.window));
	cfg.mtu = std::max<size_t>(AX25_HDR + DATA_HDR + 16, std::min<size_t>(cfg.mtu, 8192));
	rate_ = cfg.rate;
	lat_ = cfg.latency;
	dev_ = cfg.latency / 2;
	// the prior as two light samples, which the measured ones soon outweigh
	const double q0 = 0, q1 = double(cfg.mtu) * cfg.window;
	fw_ = 1;
	fx_ = q0 + q1;
	fy_ = 2 * lat_ + q1 / rate_;
	fxx_ = q1 * q1;
	fxy_ = q1 * (lat_ + q1 / rate_);
	fw_ = 2 * 0.5; fx_ *= 0.5; fy_ *= 0.5; fxx_ *= 0.5; fxy_ *= 0.5;
	t_rx_ = t_call_ = now;
}

static std::string describe(const Pkt &p)
{
	std::string s = type_name(p.type);
	if (p.type == DAT) s += " seq " + std::to_string(p.seq) + " " + std::to_string(p.body.size()) + " B";
	if (p.type == DAT || p.type == ACK) {
		char b[40];
		std::snprintf(b, sizeof b, " ack %u sack %08x", unsigned(p.ack), unsigned(p.sack));
		s += b;
	}
	if (p.flags & POLL) s += " POLL";
	return s;
}

void Arq::emit(Pkt p, double now)
{
	p.sid = sid;
	if (trace) trace(std::to_string(now) + " > " + describe(p));
	const std::string f = ax25_ui(far, me, p.encode());
	if (!f.empty() && out) out(f);
}

void Arq::call(double now)
{
	caller_ = true;
	st_ = CALLING;
	start(now);
	t_next_ = now;
}

void Arq::accept(const Pkt &c, double now)
{
	caller_ = false;
	start(now);
	sid = c.sid;
	if (c.window >= 1) cfg.window = std::min<int>(cfg.window, c.window);
	if (c.mtu >= 64) cfg.mtu = std::min<size_t>(cfg.mtu, c.mtu);
	st_ = UP;
	t_up_ = now;
	Pkt a;
	a.type = ACCEPT;
	a.window = uint8_t(cfg.window);
	a.mtu = uint16_t(cfg.mtu);
	emit(a, now);
}

void Arq::down(const std::string &why)
{
	if (st_ == DOWN) return;
	st_ = DOWN;
	why_ = why;
	fly_.clear();
	waiting_.clear();
}

void Arq::sample(double rtt, size_t q)
{
	// rtt = latency + q / rate, fitted by least squares over the recent samples (each older one weighs 0.85 as much);
	// while the samples' q are too alike to tell the two apart, only the latency moves
	n_rtt_++;
	const double pred = lat_ + double(q) / rate_;
	dev_ = std::min(15.0, 0.75 * dev_ + 0.25 * std::fabs(rtt - pred));
	const double x = double(q);
	for (double *v : {&fw_, &fx_, &fy_, &fxx_, &fxy_}) *v *= 0.85;
	fw_ += 1; fx_ += x; fy_ += rtt; fxx_ += x * x; fxy_ += x * rtt;
	const double mx = fx_ / fw_, my = fy_ / fw_, vx = fxx_ / fw_ - mx * mx;
	if (vx > 0.04 * mx * mx && vx > 100) {
		const double b = (fxy_ / fw_ - mx * my) / vx;
		if (b > 1e-6) rate_ = std::min(1e6, std::max(10.0, 1 / b));
	}
	lat_ = std::min(60.0, std::max(0.3, my - mx / rate_));
}

uint32_t Arq::sack_bits() const
{
	uint32_t m = 0;
	for (int i = 0; i < 32; i++) if (ooo_.count(uint16_t(rnxt_ + 1 + i))) m |= 1u << i;
	return m;
}

void Arq::tx_seg(Seg &s, bool poll, bool last, double now)
{
	Pkt p;
	p.type = DAT;
	p.flags = poll ? POLL : 0;
	p.seq = s.seq;
	p.ack = rnxt_;
	p.sack = sack_bits();
	p.body = s.b;
	s.tries++;
	s.t = now;
	s.order = n_sent_ + 1;   // (the order frames went to the modem in: several go in the same instant)
	if (s.tries == 1) s.first = s.order;
	s.last = last;
	if (burst_open_ < 0) burst_open_ = s.order;
	if (poll) { answer_due_ = true; poll_seq_ = s.seq; burst_first_ = burst_open_; burst_open_ = -1; }
	if (s.tries > 1) n_resent_++;
	n_sent_++;
	emit(p, now);
	q_ += air(s.b);
	s.q = q_;
	ack_now_ = false;   // (every DATA carries the acknowledgement)
	ack_at_ = 0;
}

void Arq::send_ack(bool poll, double now)
{
	Pkt p;
	p.type = ACK;
	p.flags = poll ? POLL : 0;
	p.ack = rnxt_;
	p.sack = sack_bits();
	emit(p, now);
	ack_now_ = false;
	ack_at_ = 0;
}

void Arq::got_ack(uint16_t ack, uint32_t sack, double now)
{
	const int d = sdiff(ack, una_);
	if (d < 0 || d > int(fly_.size())) return;   // an old acknowledgement (or nonsense)
	bool progress = d > 0;
	long known = -1;                             // the latest frame (in sending order) now known to have arrived
	// (of a frame sent more than once, which copy arrived is not known: the first, so that the frames sent between
	// its copies are not taken for lost)
	auto order = [](const Seg &s) { return s.tries > 1 ? s.first : s.order; };
	// a round trip is measured on the last frame of a burst, sent once, with no timeout since (after one, the
	// acknowledgement that comes may be a later one than its own, which was lost)
	auto measure = [&](const Seg &s) { if (s.last && s.tries == 1 && s.t > t_timeout_) sample(now - s.t, s.q); };
	for (int i = 0; i < d; i++) {
		Seg &s = fly_.front();
		if (!s.sacked) measure(s);
		known = std::max(known, order(s));
		fly_.pop_front();
	}
	una_ = ack;
	for (int i = 0; i < 32; i++) {
		if (!(sack & (1u << i))) continue;
		const int k = sdiff(uint16_t(ack + 1 + i), una_);
		if (k < 0 || k >= int(fly_.size())) continue;
		Seg &s = fly_[size_t(k)];
		if (!s.sacked) {
			progress = true;
			measure(s);
			s.sacked = true;
		}
	}
	for (const Seg &s : fly_) if (s.sacked) known = std::max(known, order(s));
	if (progress) { tries_ = 0; backoff_ = 1; }
	// what may still wait in the modem: the frames handed over after the latest one known to have arrived
	if (known >= 0) {
		q_ = 0;
		for (const Seg &s : fly_) if (!s.sacked && s.order > known) q_ += air(s.b);
	}
	// The answer to the last POLL is in when that frame, or any frame of its burst, is acknowledged (then the POLL
	// frame, if missing, is taken for lost like any hole: now and then an acknowledgement sent in the middle of the
	// burst costs one frame sent twice, less than waiting out a timeout for each lost POLL). An acknowledgement the far
	// end sent before the burst reached it, delayed in the modems' queues, is not an answer: new frames on it would
	// pile up in the modem.
	bool poll_lost = false;
	if (answer_due_) {
		bool missing = false;
		for (const Seg &s : fly_) if (s.seq == poll_seq_ && !s.sacked) missing = true;
		if (!missing) answer_due_ = false;
		else if (known >= burst_first_) { answer_due_ = false; poll_lost = true; }
	}
	// selective repeat: a frame sent before one that has arrived, and not itself arrived, was lost
	std::vector<size_t> again;
	for (size_t i = 0; i < fly_.size(); i++)
		if (!fly_[i].sacked && (fly_[i].order < known || (poll_lost && fly_[i].seq == poll_seq_))) again.push_back(i);
	for (size_t i = 0; i < again.size(); i++) tx_seg(fly_[again[i]], i + 1 == again.size(), i + 1 == again.size(), now);
	if (fly_.empty()) t_next_ = 0;
	else if (progress || !again.empty()) arm(now, std::max(q_, size_t(1)));
}

void Arq::got_data(const Pkt &p, double now)
{
	// the longest recent gap between frames, so that a modem that sends a burst in parts (modem73: two frames, then
	// a pause to listen) is not answered in the middle of it
	if (last_in_ > 0 && now - last_in_ < 30) gap_ = std::max(now - last_in_, 0.8 * gap_);
	last_in_ = now;
	const int d = sdiff(p.seq, rnxt_);
	if (d == 0) {
		rx_ += p.body;
		rnxt_++;
		for (auto it = ooo_.find(rnxt_); it != ooo_.end(); it = ooo_.find(rnxt_)) {
			rx_ += it->second;
			ooo_.erase(it);
			rnxt_++;
		}
	} else if (d > 0 && d <= 32) {
		ooo_.emplace(p.seq, p.body);
	}
	if (p.flags & POLL) ack_now_ = true;
	else ack_at_ = now + std::min(10.0, std::max(0.5, gap_ > 0 ? 1.5 * gap_ + 0.3 : 2.0));
}

void Arq::on_pkt(const Pkt &p, double now)
{
	if (st_ == DOWN) return;
	if (trace) trace(std::to_string(now) + " < " + describe(p));
	t_rx_ = now;
	probes_ = 0;
	const bool calling = st_ == CALLING && caller_;
	auto up = [&] { st_ = UP; t_up_ = now; tries_ = 0; backoff_ = 1; t_next_ = 0; };
	switch (p.type) {
	case ACCEPT:
		if (!calling) return;
		if (p.window >= 1) cfg.window = std::min<int>(cfg.window, p.window);
		if (p.mtu >= 64) cfg.mtu = std::min<size_t>(cfg.mtu, p.mtu);
		up();
		return;
	case CONN:
		if (!caller_) {   // our ACCEPT was lost: again
			Pkt a;
			a.type = ACCEPT;
			a.window = uint8_t(cfg.window);
			a.mtu = uint16_t(cfg.mtu);
			emit(a, now);
		}
		return;
	case DAT:
		if (calling) up();
		got_ack(p.ack, p.sack, now);
		got_data(p, now);
		return;
	case ACK:
		if (calling) up();
		got_ack(p.ack, p.sack, now);
		if (p.flags & POLL) ack_now_ = true;
		return;
	case DISC: {
		Pkt a;
		a.type = DISC_ACK;
		emit(a, now);
		const size_t left = tx_pending();
		down(p.reason == 1 ? far + " aborted the link" : left ? far + " ended the link with " + std::to_string(left) + " bytes not delivered" : "");
		return;
	}
	case DISC_ACK:
		if (closing_ || disc_sent_) down("");
		return;
	case REJECT:
		if (st_ == CALLING) down(p.reason == 1 ? far + " is busy with another link" : p.reason == 2 ? far + " is not taking calls" :
		                         p.reason == 3 ? far + " speaks another version of the KISS link protocol" : far + " refused the call");
		return;
	default: return;
	}
}

void Arq::pump(double now)
{
	if (st_ == DOWN) return;
	if (st_ == CALLING) {
		if (!caller_ || now < t_next_) return;
		if (tries_ >= 8 || now - t_call_ > cfg.call_timeout) { down("no answer from " + far); return; }
		Pkt c;
		c.type = CONN;
		c.flags = POLL;
		c.window = uint8_t(cfg.window);
		c.mtu = uint16_t(cfg.mtu);
		emit(c, now);
		tries_++;
		t_next_ = now + rto(40) * backoff_;
		backoff_ = std::min(8.0, backoff_ * 1.5);
		return;
	}
	// new frames, up to the window; a partial one waits 0.5 s for more (writes close together go in one frame). Not
	// while the answer to a POLL is due: on a half-duplex channel a window refilled frame by frame as acknowledgements
	// come would make the far end answer every frame or two, and miss the next frame while it does
	// Nor while the far end is in the middle of a burst (its frames coming, the acknowledgement held): what is sent
	// now would be sent while it transmits, and go when the burst ends, carrying the acknowledgement.
	if (waiting_.empty()) t_wait_ = 0;
	else if (t_wait_ == 0) t_wait_ = now;
	const bool far_sending = ack_at_ > now;
	std::vector<size_t> fresh;
	while (int(fly_.size()) < cfg.window && !waiting_.empty() && !disc_sent_ && !answer_due_ && !far_sending) {
		if (waiting_.size() < payload() && now - t_wait_ < 0.5 && !closing_) break;
		const size_t n = std::min(payload(), waiting_.size());
		if (fly_.empty()) t_next_ = 0;
		fly_.push_back(Seg{nxt_++, waiting_.substr(0, n)});
		waiting_.erase(0, n);
		fresh.push_back(fly_.size() - 1);
		t_wait_ = waiting_.empty() ? 0 : now;
	}
	// POLL only when the window is full (nothing more can go until an answer comes): otherwise the far end answers
	// when the frames stop, so a burst costs one acknowledgement however it was cut into writes
	for (size_t i = 0; i < fresh.size(); i++) {
		const bool last = i + 1 == fresh.size();
		tx_seg(fly_[fresh[i]], last && int(fly_.size()) >= cfg.window, last, now);
	}
	if (!fresh.empty()) arm(now, q_);
	// nothing back in time: the oldest frame not known to have arrived again, asking for an answer
	// (not while the far end's frames are coming: it is transmitting, and would not hear it)
	if (!fly_.empty() && t_next_ > 0 && now >= t_next_ && !far_sending) {
		n_timeouts_++;
		t_timeout_ = now;
		if (trace) trace(std::to_string(now) + " timeout " + std::to_string(tries_ + 1) + ", backoff " + std::to_string(backoff_));
		if (++tries_ > cfg.max_tries) { down("no answer from " + far + " (" + std::to_string(cfg.max_tries) + " tries)"); return; }
		backoff_ = std::min(2.0, backoff_ * 2);
		for (Seg &s : fly_) if (!s.sacked) { tx_seg(s, true, true, now); arm(now, q_); break; }
	}
	if (ack_now_ || (ack_at_ > 0 && now >= ack_at_)) send_ack(false, now);
	// an idle link: probe now and then; given up when nothing answers
	if (fly_.empty() && waiting_.empty() && !closing_ && now - t_rx_ > cfg.keepalive && now - t_probe_ > cfg.keepalive) {
		if (probes_ >= 8) { down("no answer from " + far + " (the link was idle and " + std::to_string(probes_) + " probes went unanswered)"); return; }
		send_ack(true, now);
		probes_++;
		t_probe_ = now;
	}
	if (closing_ && fly_.empty() && waiting_.empty() && (!disc_sent_ || now >= t_disc_)) {
		if (disc_tries_ >= 4) { down(""); return; }   // (everything was acknowledged: an orderly end, unconfirmed)
		Pkt d;
		d.type = DISC;
		d.flags = POLL;
		emit(d, now);
		disc_sent_ = true;
		st_ = CLOSING;
		disc_tries_++;
		t_disc_ = now + rto(40) * (1 << (disc_tries_ - 1));
	}
}

void Arq::close(double now)
{
	if (st_ == DOWN) return;
	if (st_ == CALLING) { abort(now); return; }
	closing_ = true;
}

void Arq::abort(double now)
{
	if (st_ == DOWN) return;
	const bool calling = st_ == CALLING;
	if (!calling || tries_ > 0) {   // (a call that has gone out may have been accepted: tell the far end)
		Pkt d;
		d.type = DISC;
		d.reason = 1;
		emit(d, now);
	}
	down(calling ? "the call was stopped" : "aborted");
}

}  // namespace signum::transport::kiss
