// scs_modem.cpp: an external SCS PACTOR modem on a serial port as a transport (scs_modem.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "scs_modem.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace signum::transport {

// ---- the framing ---------------------------------------------------------------------------------------------
uint16_t scs_crc(const uint8_t *p, size_t n)
{
	uint16_t c = 0xffff;   // CRC-16/X.25 (reflected CCITT), as the modem computes it
	for (size_t i = 0; i < n; i++) {
		c ^= p[i];
		for (int k = 0; k < 8; k++) c = (c & 1) ? uint16_t((c >> 1) ^ 0x8408) : uint16_t(c >> 1);
	}
	return uint16_t(c ^ 0xffff);
}

std::string scs_frame(uint8_t ch, bool command, bool toggle, const std::string &payload)
{
	std::string b;
	b += char(ch);
	b += char((command ? 0x01 : 0x00) | (toggle ? 0x80 : 0x00));
	b += char(payload.empty() ? 0 : uint8_t(payload.size() - 1));
	b += payload.empty() ? std::string(1, '\0') : payload;   // (an empty payload cannot be framed: one NUL)
	const uint16_t c = scs_crc(reinterpret_cast<const uint8_t *>(b.data()), b.size());
	b += char(c & 0xff);
	b += char(c >> 8);
	std::string out = "\xAA\xAA";
	for (char x : b) { out += x; if (uint8_t(x) == 0xAA) out += '\0'; }
	return out;
}

ScsReplyParser::Result ScsReplyParser::feed(uint8_t b, ScsReply &out)
{
	if (aa_ < 2) {
		aa_ = b == 0xAA ? aa_ + 1 : 0;
		body_.clear();
		esc_ = false;
		return MORE;
	}
	if (esc_) {
		esc_ = false;
		if (b == 0x00) { body_ += '\xAA'; return done(out); }
		if (b == 0x55 && body_.empty()) { reset(); return RESEND; }
		if (body_.empty()) {                          // AA AA AA x: a stray AA before the header; x starts the frame
			if (b == 0xAA) { esc_ = true; return MORE; }
			body_ += char(b);
			return done(out);
		}
		body_.clear();                                // AA, then not 00: a new frame (AA AA) or noise
		aa_ = b == 0xAA ? 2 : 0;
		return MORE;
	}
	if (b == 0xAA) { esc_ = true; return MORE; }
	body_ += char(b);
	return done(out);
}

ScsReplyParser::Result ScsReplyParser::done(ScsReply &out)
{
	const size_t n = body_.size();
	if (n < 2) return MORE;
	const uint8_t code = uint8_t(body_[1]);
	size_t need = 0, dlen = 0, dpos = 2;
	if (code == 0) need = 4;
	else if (code == 6 || code == 7) {
		if (n < 3) return MORE;
		dlen = size_t(uint8_t(body_[2])) + 1;
		dpos = 3;
		need = 3 + dlen + 2;
	} else if (code <= 5) {
		const size_t z = body_.find('\0', 2);
		if (z == std::string::npos) { if (n > 600) reset(); return MORE; }
		dlen = z - 2;
		need = z + 1 + 2;
	} else { reset(); return MORE; }                  // not a code the modem sends: noise, wait for the next AA AA
	if (n < need) return MORE;
	const uint16_t want = uint16_t(uint8_t(body_[need - 2]) | uint8_t(body_[need - 1]) << 8);
	if (scs_crc(reinterpret_cast<const uint8_t *>(body_.data()), need - 2) != want) { reset(); return BAD_CRC; }
	out.ch = uint8_t(body_[0]);
	out.code = code;
	out.data = body_.substr(dpos, dlen);
	reset();
	return REPLY;
}

bool ScsChannelState::parse(const std::string &s, ScsChannelState &o)
{
	int v[6], n = 0;
	size_t i = 0;
	while (i < s.size() && n < 6) {
		while (i < s.size() && s[i] == ' ') i++;
		if (i >= s.size() || !std::isdigit((unsigned char)s[i])) break;
		v[n++] = std::atoi(s.c_str() + i);
		while (i < s.size() && std::isdigit((unsigned char)s[i])) i++;
	}
	if (n < 6) return false;
	o.a = v[0]; o.b = v[1]; o.c = v[2]; o.d = v[3]; o.e = v[4]; o.f = v[5];
	return true;
}

static bool connected_state(int f) { return f == 2 || f == 4 || f == 5 || f == 6; }

// ---- the link ------------------------------------------------------------------------------------------------
Link::View ScsLink::view() const
{
	View v;
	v.state = st_;
	v.caller = caller_;
	v.remote = station_.empty() ? far_ : station_;
	v.tx_pending = st_ == State::STANDBY ? 0 : waiting_.size() + (a_ ? a_->outstanding() + (a_->unacked_ ? 1 : 0) : 0);
	return v;
}

Info ScsLink::info() const
{
	Info i;
	i.transport = "pactor";
	i.detail = level_ > 0 ? "P" + std::to_string(level_) : "PACTOR";
	i.channel = far_ + " via " + (a_ ? a_->where() : std::string("?"));
	i.rf = true;
	return i;
}

void ScsLink::ended(const std::string &why)
{
	if (st_ == State::STANDBY) return;
	why_ = why;
	st_ = State::STANDBY;
	if (a_ && a_->log) a_->log(std::string("PACTOR link ") + (caller_ ? "to " : "from ") + far_ + " (SCS modem " + a_->where() + ") ended" + (why.empty() ? "" : ": " + why));
}

void ScsLink::disconnect()
{
	if (st_ == State::STANDBY) return;
	if (st_ == State::CALLING) { abort(); return; }
	if (!want_close_) { want_close_ = true; t_close_ = mono_now(); }   // D once the modem has sent everything (move_data)
}

void ScsLink::abort()
{
	if (st_ == State::STANDBY) return;
	const bool calling = st_ == State::CALLING;
	waiting_.clear();
	want_close_ = true;
	if (a_ && a_->link_.get() == this) {
		if (a_->host_up()) a_->enqueue(ScsModemAdapter::R_ABORT, "DD");
		a_->link_.reset();
		a_->ending_until_ = mono_now() + 10;   // the modem reports the end; until then it takes no new call
	}
	ended(calling ? "the call was stopped" : "aborted");
}

// ---- the adapter: options -----------------------------------------------------------------------------------
ScsModemAdapter::~ScsModemAdapter()
{
	if (port_.is_open() && phase_ == HOST) {   // as Pat's driver does at its end: the link down, the modem back in terminal mode
		std::string bye;
		if (link_ && link_->st_ != State::STANDBY) { bye += scs_frame(uint8_t(channel), true, toggle_, "DD"); toggle_ = !toggle_; }
		bye += scs_frame(0, true, toggle_, "JHOST0");
		for (int k = 0; k < 20 && !bye.empty(); k++) {
			const long n = port_.write(bye.data(), bye.size());
			if (n < 0) break;
			bye.erase(0, size_t(n));
		}
	}
	port_.close();
}

std::string ScsModemAdapter::parse(const std::string &spec, ScsModemAdapter &a)
{
	std::vector<std::string> rest;
	std::string e = serial::parse(spec, a.ser, &rest);
	if (!e.empty()) return "--scs-modem " + spec + ": " + e;
	if (a.ser.data_bits != 8) return "--scs-modem " + spec + ": the modem's host mode is binary and needs 8 data bits (8N1, 8E1, 8O1, ...)";
	for (const std::string &p : rest) {
		const size_t q = p.find('=');
		const std::string key = p.substr(0, q), v = p.substr(q + 1);
		if (key == "call") {
			bool ok = v.size() >= 3 && v.size() <= 9;   // (the modem's MYcall holds at most 9 characters)
			for (char c : v) if (!std::isalnum((unsigned char)c) && c != '-' && c != '/') ok = false;
			if (!ok) return "--scs-modem: call=" + v + " is not a call sign (3-9 letters, digits, - or /)";
			a.scs_call = upper(v);
		} else if (key == "channel") {
			a.channel = std::atoi(v.c_str());
			if (v.find_first_not_of("0123456789") != std::string::npos || a.channel < 1 || a.channel > 31) return "--scs-modem: channel=1-31 (the PACTOR channel in host mode, PTChn; default 31)";
		} else if (key == "level") {
			a.level = std::atoi(v.c_str());
			if (v.size() != 1 || a.level < 1 || a.level > 4) return "--scs-modem: level=1-4 (sent as MYLevel: the highest PACTOR level)";
		} else if (key == "init") {
			FILE *f = std::fopen(v.c_str(), "r");
			if (!f) return "--scs-modem: init=" + v + ": cannot be read (" + std::strerror(errno) + ")";
			std::fclose(f);
			a.init_file = v;
		} else if (key == "window") {
			a.window = size_t(std::atoi(v.c_str()));
			if (a.window < 256 || a.window > 16384) return "--scs-modem: window is 256-16384 bytes";
		} else {
			return "--scs-modem: unknown setting " + key + " (the port's: speed, frame, flow, dtr, rts; the modem's: call, channel, level, init, window)";
		}
	}
	return "";
}

std::string ScsModemAdapter::own_pty_clash(const std::string &own) const
{
	if (own.empty() || own == "none" || !serial::same_device(ser.port, own)) return "";
	return "--scs-modem " + ser.port + " is this station's own host interface (--pty " + own + "): that is Signum EMULATING an SCS "
	       "modem for Pat and other host programs. --scs-modem is the opposite direction, Signum driving a real (or another "
	       "program's) modem: give that modem's serial port";
}

std::string ScsModemAdapter::wire_call() const { return upper(scs_call.empty() ? (mycall ? mycall() : std::string()) : scs_call); }

bool ScsModemAdapter::reaches(const std::string &k, const std::string &addr) const
{
	if (k != kind()) return false;
	const size_t at = addr.find('@');
	if (at == std::string::npos) return true;
	const std::string w = addr.substr(at + 1);
	return w == ser.port || serial::same_device(w, ser.port);
}

// ---- the adapter: the modem's set-up ------------------------------------------------------------------------
void ScsModemAdapter::lost(const std::string &why, double now)
{
	port_.close();
	phase_ = CLOSED;
	next_try_ = now + 5;
	if (err_ != why) say(why);
	err_ = why;
	out_.clear();
	parser_.reset();
	have_req_ = false;
	cmdq_.clear();
	fetch_ = status_want_ = need_l_ = end_after_fetch_ = false;
	modem_unsent_ = unconf_ = 0;
	unacked_ = false;
	have_stb_ = false;
	ending_until_ = 0;
	early_.clear();
	if (link_) { auto l = link_; link_.reset(); l->ended("the connection to the SCS modem was lost (" + why + ")"); }
	for (auto &in : incoming_) static_cast<ScsLink *>(in.get())->ended("the connection to the SCS modem was lost (" + why + ")");
	incoming_.clear();
}

void ScsModemAdapter::open_port(double now)
{
	next_try_ = now + 5;
	if (signum::training::no_radio("an SCS modem (--scs-modem)")) { err_ = "training: no radio"; return; }
	const std::string e = port_.open(ser);
	if (!e.empty()) {
		if (err_ != e) say("cannot open: " + e);
		err_ = e;
		return;
	}
	phase_ = BOOT;
	boot_step_ = 0;
	t_phase_ = now;
	t_wait_ = now;
	term_in_.clear();
	out_.clear();
	parser_.reset();
	identity_.clear();
	say("opened " + ser.str() + (port_.is_tty_pty() ? " (a pseudo-terminal: no modem lines)" : "") + "; setting the modem up");
}

// Out of any host mode, to the "cmd:" prompt. The CRC host-mode JHOST0 first (what Pat's driver sends), then, if no
// prompt comes, the plain host-mode one (a modem another program left in JHOST1); a modem that is still starting
// (or off) is tried again every few seconds.
void ScsModemAdapter::boot(double now)
{
	switch (boot_step_) {
	case 0: out_ += scs_frame(0, true, false, "JHOST0"); t_wait_ = now + 0.4; boot_step_ = 1; return;
	case 1: if (now < t_wait_) return; term_in_.clear(); out_ += "\r"; t_wait_ = now + 3; boot_step_ = 2; return;
	case 2:
		if (term_in_.find("cmd:") != std::string::npos) break;
		if (now < t_wait_) return;
		out_ += std::string("\x00\x01\x05JHOST0", 9);
		t_wait_ = now + 0.4;
		boot_step_ = 3;
		return;
	case 3: if (now < t_wait_) return; term_in_.clear(); out_ += "\r"; t_wait_ = now + 3; boot_step_ = 4; return;
	case 4:
		if (term_in_.find("cmd:") != std::string::npos) break;
		if (now < t_wait_) return;
		lost("no answer (no \"cmd:\" prompt) at " + ser.str() + ": is the modem on, at that speed, and the cable a straight one?", now);
		return;
	}
	// the prompt: the set-up lines
	const std::string wc = wire_call();
	if (wc.empty()) { lost("no call sign to set as MYcall (give --scs-modem ...,call=CALL)", now); return; }
	term_lines_.clear();
	term_lines_.push_back("MYcall " + wc);
	term_lines_.push_back("PTCH " + std::to_string(channel));
	term_lines_.push_back("CMsg 0");
	if (level > 0) term_lines_.push_back("MYLevel " + std::to_string(level));
	if (!init_file.empty()) {
		FILE *f = std::fopen(init_file.c_str(), "r");
		if (!f) { lost("init=" + init_file + ": cannot be read", now); return; }
		char b[512];
		while (std::fgets(b, sizeof b, f)) {
			std::string l = b;
			while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' ')) l.pop_back();
			const size_t s = l.find_first_not_of(" \t");
			if (s == std::string::npos || l[s] == '#') continue;
			l.erase(0, s);
			const std::string u = upper(l);
			if (u.compare(0, 5, "JHOST") == 0) continue;   // (the host mode is ours to switch)
			term_lines_.push_back(l);
		}
		std::fclose(f);
	}
	term_lines_.push_back("VERsion");
	term_i_ = 0;
	mycall_sent_ = wc;
	phase_ = TERM;
	t_wait_ = 0;
}

void ScsModemAdapter::term(double now)
{
	if (t_wait_ > 0) {                                // a line was sent: its answer ends with the prompt
		const size_t p = term_in_.rfind("cmd:");
		if (p == std::string::npos) {
			if (now > t_wait_) lost("no answer to \"" + term_lines_[term_i_] + "\" in terminal mode", now);
			return;
		}
		std::string ans = term_in_.substr(0, p);
		for (char &c : ans) if (c == '\r' || c == '\n' || c == '\a') c = ' ';
		const size_t a = ans.find_first_not_of(' '), b = ans.find_last_not_of(' ');
		ans = a == std::string::npos ? "" : ans.substr(a, b - a + 1);
		const std::string &line = term_lines_[term_i_];
		const bool bad = upper(ans).find("ERROR") != std::string::npos || upper(ans).find("BAD ARGUMENT") != std::string::npos;
		if (bad && term_i_ < 2) { lost("the modem refused \"" + line + "\": " + ans, now); return; }
		if (bad) say("the modem refused \"" + line + "\": " + ans + " (going on)");
		if (upper(line) == "VERSION") identity_ = ans.substr(0, 120);
		term_i_++;
		t_wait_ = 0;
	}
	if (term_i_ < term_lines_.size()) {
		term_in_.clear();
		out_ += term_lines_[term_i_] + "\r";
		t_wait_ = now + 4;
		return;
	}
	out_ += "JHOST4\r";                                // CRC host mode; the modem answers nothing
	phase_ = HOST;
	t_phase_ = now;
	toggle_ = false;
	have_req_ = false;
	tries_ = 0;
	cmdq_.clear();
	fetch_ = status_want_ = need_l_ = end_after_fetch_ = false;
	status_ok_ = true;
	next_poll_ = now + 0.5;                            // (what the modem says in the next half second is not host mode: dropped)
	err_.clear();
	say("ready in CRC host mode as " + mycall_sent_ + " on channel " + std::to_string(channel) + (identity_.empty() ? "" : " (" + identity_ + ")"));
}

// ---- host mode -------------------------------------------------------------------------------------------------
// SIGNUM_SCS_TRACE=1 in the environment: every host-mode request and answer in the log (empty polls left out), for
// finding out what a real modem says.
static bool scs_trace() { static const bool on = [] { const char *e = std::getenv("SIGNUM_SCS_TRACE"); return e && *e && *e != '0'; }(); return on; }
static std::string printable(const std::string &d, size_t max = 80)
{
	std::string o;
	for (size_t i = 0; i < d.size() && i < max; i++) {
		const unsigned char c = uint8_t(d[i]);
		if (c >= 32 && c < 127) o += char(c);
		else { char b[8]; std::snprintf(b, sizeof b, "\\x%02x", c); o += b; }
	}
	if (d.size() > max) o += "...(" + std::to_string(d.size()) + " bytes)";
	return o;
}

void ScsModemAdapter::send_req(const Req &r, double now)
{
	if (scs_trace() && !(r.kind == R_POLL))
		say("trace > ch " + std::to_string(r.ch) + (r.cmd ? " cmd " : " data ") + printable(r.payload));
	cur_ = r;
	cur_frame_ = scs_frame(r.ch, r.cmd, toggle_, r.payload);
	out_ += cur_frame_;
	have_req_ = true;
	t_sent_ = now;
	tries_ = 0;
}

// An SCS modem codes the host's bytes by the link's level at the moment it takes them into its send queue
// [bb-emu: the emulated reference unit, tests/emu_binary_rx_test.py, 2026-12-25]. CONNECTED comes at the P1
// set-up, before the switch to P2/P3: the bytes given then (1,024 in that run, while the status block said
// level 1) went out with only the 0x1C escapes, a literal 0x1D unescaped and no run-length coding, though they
// travelled in P3 packets; the bytes given once it said level 3 were run-length coded, 0x1D as 1D 1D 61. A P3
// receiver reads every 1D x n as a run, the reference unit's own too (Signum's raw 1D 95 13 came out of the
// unit's host port as 19 x 0x95), so those early bytes were garbled: a sync of zlib data over the modem lost its
// first 256-byte frame (1D 95 13 read as 19 x 0x95). Held here until the status block shows level 2 or more; a
// link still at level 1 after kLevel1Hold seconds is a P1 link (the far end offered no more) and gets its data
// then. MYLevel 1 (level=1): no hold. No status block (a modem that refuses G3 on channel 254): no hold.
bool ScsModemAdapter::data_hold(double now) const
{
	if (!link_ || level == 1 || !status_ok_) return false;
	if (link_->level_ >= 2) return false;
	return link_->t_up_ > 0 && now - link_->t_up_ < kLevel1Hold;
}

bool ScsModemAdapter::next_req(double now)
{
	Req r;
	r.ch = uint8_t(channel);
	if (!cmdq_.empty()) { r = cmdq_.front(); cmdq_.pop_front(); }
	else if (fetch_) { r.kind = R_FETCH; r.payload = "G"; }
	else if (status_want_ && status_ok_) { r.kind = R_STATUS; r.ch = 254; r.payload = "G3"; status_want_ = false; }
	else if (need_l_) { r.kind = R_L; r.payload = "L"; need_l_ = false; }
	else if (link_ && link_->st_ == State::CONNECTED && !link_->waiting_.empty() && !link_->d_sent_ && !data_hold(now) &&
	         (outstanding() == 0 || outstanding() + std::min<size_t>(256, link_->waiting_.size()) <= window)) {
		const size_t c = std::min<size_t>(256, link_->waiting_.size());
		r.kind = R_DATA;
		r.cmd = false;
		r.payload = link_->waiting_.substr(0, c);
		link_->waiting_.erase(0, c);
		unconf_ += c;
		ours_in_modem_ = true;
		need_l_ = true;                                // the next L says how much of it is still unsent
	}
	else if (now >= next_poll_) {
		r.kind = R_POLL; r.ch = 255; r.payload = "G";
		next_poll_ = now + (link_ ? 0.1 : 0.5);
		const bool up = link_ && link_->st_ == State::CONNECTED;
		const bool to_send = up && (modem_unsent_ > 0 || !link_->waiting_.empty());
		if (status_ok_ && now >= next_status_) { status_want_ = true; next_status_ = now + (to_send ? 0.5 : up ? 2 : 10); }
	}
	else return false;
	send_req(r, now);
	return true;
}

void ScsModemAdapter::host(double now)
{
	if (have_req_ && now - t_sent_ > 3) {
		if (tries_ >= 4) { lost("no answer in host mode (" + std::to_string(tries_ + 1) + " tries)", now); return; }
		out_ += cur_frame_;                            // the same toggle: a modem that did answer sends that answer again
		tries_++;
		t_sent_ = now;
	}
	if (!have_req_ && now >= t_phase_ + 0.5) next_req(now);
}

void ScsModemAdapter::on_reply(const ScsReply &r, double now)
{
	if (scs_trace() && !(cur_.kind == R_POLL && r.code == 0))
		say("trace < ch " + std::to_string(r.ch) + " code " + std::to_string(r.code) + " " + printable(r.data));
	switch (cur_.kind) {
	case R_POLL:
		if (r.code == 1)
			for (char c : r.data) {
				const int ch = int(uint8_t(c)) - 1;
				if (ch == channel) fetch_ = true;
				if (ch == 254) status_want_ = true;
			}
		need_l_ = true;
		return;
	case R_FETCH:
		if (r.code == 0) {
			fetch_ = false;
			if (end_after_fetch_) {
				end_after_fetch_ = false;
				if (link_ && link_->st_ == State::CONNECTED) end_link(link_->want_close_ ? "" : link_->far_ + " ended the link, or it was lost");
			}
			return;
		}
		if (r.code == 3) { link_text(r.data, now); return; }
		if (r.code == 7) {
			if (link_ && link_->st_ == State::CONNECTED) { link_->rx_ += r.data; link_->nrx_ += int64_t(r.data.size()); t_last_rx_ = now; }
			else if (now >= ending_until_) { early_ += r.data; if (early_.size() > 65536) early_.erase(0, early_.size() - 65536); }
			return;
		}
		if (r.code == 1 || r.code == 2) say("the modem says: " + r.data);
		return;   // (4-6: monitor frames, not asked for)
	case R_STATUS:
		if (r.code == 7 && r.data.size() >= 1) {
			for (size_t i = 0; i < 4 && i < r.data.size(); i++) stb_[i] = uint8_t(r.data[i]);
			have_stb_ = true;
			if (link_ && link_->st_ == State::CONNECTED && r.data.size() >= 2 && stb_[1] >= 1 && stb_[1] <= 4 && stb_[1] != link_->level_) {
				if (link_->level_ != 0) say("the link to " + link_->far_ + " is now at PACTOR level " + std::to_string(stb_[1]));
				link_->level_ = stb_[1];
			}
			breakin(now);
		} else if (r.code == 2 || r.code == 1) {
			status_ok_ = false;
			say("no status block (G3 on channel 254: " + r.data + "): the PACTOR level is not shown");
		}
		return;
	case R_L: {
		ScsChannelState s;
		if (r.code == 1 && ScsChannelState::parse(r.data, s)) { L_ = s; on_state(now); }
		return;
	}
	case R_DATA:
		if (r.code == 2 || r.code == 1) say("the modem refused link data: " + r.data);
		return;
	case R_CALL:
		if (link_ && link_->st_ == State::CALLING) {
			if (r.code == 0) link_->t_cok_ = now;
			else { end_link("the modem refused the call: " + r.data); ending_until_ = 0; }
		}
		return;
	case R_DISC: case R_ABORT:
		if (r.code == 1 || r.code == 2) {                // CHANNEL NOT CONNECTED: it is down already
			if (link_ && link_->st_ == State::CONNECTED && link_->want_close_) end_link("");
			ending_until_ = 0;
		}
		return;
	case R_OTHER:
		if (r.code == 2) say("the modem refused \"" + cur_.payload + "\": " + r.data);
		return;
	}
}

void ScsModemAdapter::link_text(const std::string &t0, double now)
{
	std::string t = t0;
	if (!t.empty() && t[0] == '(') { const size_t p = t.find(')'); if (p != std::string::npos) t.erase(0, p + 1); }
	const size_t s = t.find_first_not_of(' ');
	t = s == std::string::npos ? "" : t.substr(s);
	const std::string u = upper(t);
	auto word_after = [&](size_t at) { std::string w = t.substr(std::min(at, t.size())); w = w.substr(0, w.find(' ')); return upper(w); };
	if (u.compare(0, 13, "CONNECTED TO ") == 0) {
		const std::string call = word_after(13);
		if (link_ && link_->st_ == State::CALLING && link_->caller_) {
			link_->st_ = State::CONNECTED; t_last_rx_ = now; ours_in_modem_ = false; breakins_at_up_ = breakins_;
			link_->t_up_ = mono_now();
			if (!early_.empty()) { link_->rx_ += early_; link_->nrx_ += int64_t(early_.size()); early_.clear(); }
			status_want_ = true;
			say("PACTOR link to " + link_->far_ + " up");
		} else if (!link_) incoming(call, now);
		return;
	}
	const bool down = u.compare(0, 12, "DISCONNECTED") == 0 || u.compare(0, 12, "LINK FAILURE") == 0 || u.compare(0, 4, "BUSY") == 0;
	if (down) {
		ending_until_ = 0;
		if (!link_) return;                            // (the end of a link already reported)
		if (link_->st_ == State::CALLING) end_link(u.compare(0, 4, "BUSY") == 0 ? link_->far_ + " is busy (" + t + ")" : "no answer from " + link_->far_ + " (" + t + ")");
		else end_link(link_->want_close_ ? "" : link_->far_ + " ended the link, or it was lost (" + t + ")");
		return;
	}
	say("the modem says: " + t);
}

void ScsModemAdapter::on_state(double now)
{
	modem_unsent_ = size_t(std::max(0, L_.c)) * 256;   // (frames of up to 256 bytes: an upper bound)
	if (L_.c <= 0 && !(have_req_ && cur_.kind == R_DATA)) ours_in_modem_ = false;
	unconf_ = 0;                                       // (no data frame is sent while an L is outstanding: it counts them all)
	unacked_ = L_.d > 0;
	const int f = L_.f;
	if (link_ && link_->st_ == State::CALLING) {
		if (f == 1) link_->seen_setup_ = true;
		if (connected_state(f)) {
			fetch_ = true;                             // the CONNECTED text is waiting: it brings the link up (link_text)
			if (now - link_->t_call_ > 5 && link_->seen_setup_) {   // (none came: up all the same)
				link_->st_ = State::CONNECTED; t_last_rx_ = now; ours_in_modem_ = false; breakins_at_up_ = breakins_;
				link_->t_up_ = mono_now();
				status_want_ = true;
				say("PACTOR link to " + link_->far_ + " up (by its state, no CONNECTED text)");
			}
		} else if (f == 0 && (link_->seen_setup_ || (link_->t_cok_ > 0 && now - link_->t_cok_ > 20))) {
			end_link("no answer from " + link_->far_ + " (or it refused the call)");
			ending_until_ = 0;
		}
	} else if (link_ && link_->st_ == State::CONNECTED) {
		if (f == 0) { fetch_ = true; end_after_fetch_ = true; }   // what was received before the end, first
	} else if (!link_) {
		if (connected_state(f) && now >= ending_until_) {
			fetch_ = true;                             // a call to us: its CONNECTED text names the caller
			if (t_incoming_seen_ == 0) t_incoming_seen_ = now;
			else if (now - t_incoming_seen_ > 8) {
				enqueue(R_ABORT, "DD");
				say("a link came up with no CONNECTED text naming the caller: ended");
				t_incoming_seen_ = 0;
				ending_until_ = now + 10;
			}
		} else t_incoming_seen_ = 0;
	}
	last_f_ = f;
	breakin(now);
}

void ScsModemAdapter::breakin(double now)
{
	if (!link_ || link_->st_ != State::CONNECTED || !have_stb_ || link_->d_sent_) { t_irs_data_ = 0; return; }
	const bool receiving = !(stb_[0] & 0x08);          // the status byte's bit 3: we are sending (ISS)
	// Our own bytes, not a frame the modem queued itself (Signum's modem sends a capability record at link-up).
	const bool to_send = !link_->waiting_.empty() || (ours_in_modem_ && modem_unsent_ > 0);
	// The other side has nothing more: the status says IDLE (low bits 3, as the reference firmware reports a receiving
	// station that gets idle packets), or no link data came for 4 s (a modem that does not report IDLE: Signum's own).
	const bool other_idle = (stb_[0] & 0x07) == 3 || now - t_last_rx_ >= 4;
	if (!receiving || !to_send || !other_idle) { t_irs_data_ = 0; return; }
	if (t_irs_data_ == 0) t_irs_data_ = now;
	if (now - t_irs_data_ >= 0.5 && now - t_bk_ >= 4) {
		enqueue(R_OTHER, "%I");
		t_bk_ = now;
		breakins_++;
		status_want_ = true;
	}
}

void ScsModemAdapter::incoming(const std::string &call, double now)
{
	t_incoming_seen_ = 0;
	if (call.empty()) return;
	if (!want_listen_ || now < ending_until_) {
		enqueue(R_ABORT, "DD");
		ending_until_ = now + 10;
		say("call from " + call + " ended at once: " + (want_listen_ ? "the last link is still ending" : "not listening for sync calls"));
		return;
	}
	auto l = std::make_shared<ScsLink>(*this, call, false);
	l->st_ = State::CONNECTED; t_last_rx_ = now; ours_in_modem_ = false; breakins_at_up_ = breakins_;
	l->t_up_ = mono_now();
	l->station_ = book ? book->station_for(kind(), call) : "";
	if (l->station_.empty()) l->station_ = base_call(call);
	if (!early_.empty()) { l->rx_ += early_; l->nrx_ += int64_t(early_.size()); early_.clear(); }
	link_ = l;
	incoming_.push_back(l);
	incoming_n_++;
	status_want_ = true;
	say("PACTOR call from " + call);
}

void ScsModemAdapter::end_link(const std::string &why)
{
	end_after_fetch_ = false;
	if (!link_) return;
	auto l = link_;
	link_.reset();
	l->ended(why);
}

void ScsModemAdapter::move_data(double now)
{
	if (!link_) {
		if (ending_until_ && now > ending_until_) ending_until_ = 0;   // (no end was reported: take the modem as free)
		return;
	}
	ScsLink &l = *link_;
	if (l.st_ == State::CALLING && now - l.t_call_ > 180) {
		enqueue(R_ABORT, "DD");
		end_link("no answer (gave up after 180 s)");
		ending_until_ = now + 10;
		return;
	}
	if (l.st_ != State::CONNECTED || !l.want_close_) return;
	const bool sent_all = l.waiting_.empty() && outstanding() == 0 && !unacked_ && !need_l_ && !(have_req_ && cur_.kind == R_DATA);
	if (!l.d_sent_ && (sent_all || now - l.t_close_ > 600)) {
		enqueue(R_DISC, "D");                          // orderly: the modem ends the link once its buffer is out
		l.d_sent_ = true;
		l.t_d_ = now;
	}
	if (l.d_sent_) {
		if (now - l.t_d_ > 60 && !l.dd_sent_) { enqueue(R_ABORT, "DD"); l.dd_sent_ = true; }
		if (now - l.t_d_ > 90) { end_link("the modem did not confirm the end"); ending_until_ = now + 5; }
	}
}

void ScsModemAdapter::flush()
{
	while (!out_.empty() && phase_ != CLOSED) {
		const long n = port_.write(out_.data(), out_.size());
		if (n < 0) { lost("write: " + port_.err(), mono_now()); return; }
		if (n == 0) return;
		out_.erase(0, size_t(n));
	}
}

void ScsModemAdapter::pump(double now)
{
	if (phase_ == CLOSED) {
		if (now < next_try_) return;
		open_port(now);
		if (phase_ == CLOSED) return;
	}
	char buf[4096];
	for (int k = 0; k < 16; k++) {
		const long n = port_.read(buf, sizeof buf);
		if (n < 0) { lost("read: " + port_.err() + " (unplugged?)", now); return; }
		if (n == 0) break;
		if (phase_ == HOST) {
			if (now < t_phase_ + 0.5) continue;      // (just after JHOST4: not host mode yet)
			for (long i = 0; i < n; i++) {
				ScsReply r;
				const ScsReplyParser::Result res = parser_.feed(uint8_t(buf[i]), r);
				if (res == ScsReplyParser::REPLY && have_req_) {
					have_req_ = false;
					toggle_ = !toggle_;
					on_reply(r, now);
					if (phase_ != HOST) return;
				} else if (res == ScsReplyParser::RESEND && have_req_) {
					out_ += cur_frame_;
					resends_++;
					t_sent_ = now;
				} else if (res == ScsReplyParser::BAD_CRC && have_req_) {
					out_ += scs_resend();                // ask for that answer again
					resends_++;
					t_sent_ = now;
				}
			}
		} else {
			term_in_.append(buf, size_t(n));
			if (term_in_.size() > 65536) term_in_.erase(0, term_in_.size() - 65536);
		}
	}
	if (phase_ == BOOT) boot(now);
	if (phase_ == TERM) term(now);
	if (phase_ == HOST) {
		if (!link_ && ending_until_ == 0 && !have_req_ && cmdq_.empty() && wire_call() != mycall_sent_ && !wire_call().empty()) {
			lost("the call sign changed: setting the modem up again", now);
			next_try_ = now;
			return;
		}
		move_data(now);
		host(now);
	}
	flush();
}

std::shared_ptr<Link> ScsModemAdapter::call(const std::string &peer, const std::string &k, const std::string &addr, std::string &err)
{
	if (k != kind()) { err = "an SCS modem does not carry " + k; return nullptr; }
	if (phase_ != HOST) { err = "the SCS modem " + where() + " is not ready" + (err_.empty() ? std::string(" (being set up)") : ": " + err_); return nullptr; }
	std::string far = upper(addr.substr(0, addr.find('@')));
	if (far.empty()) far = upper(peer);
	for (char c : far) if (!std::isalnum((unsigned char)c) && c != '-' && c != '/') { err = "address " + addr + " is not a call sign"; return nullptr; }
	const double now = mono_now();
	if (link_) { err = "the SCS modem " + where() + " has a link with " + link_->far_ + " up"; return nullptr; }
	if (now < ending_until_) { err = "the SCS modem is still ending the last link: try again in a few seconds"; return nullptr; }
	auto l = std::make_shared<ScsLink>(*this, far, true);
	l->station_ = upper(peer);
	link_ = l;
	early_.clear();
	enqueue(R_CALL, "C " + far);
	calls_++;
	say("calling " + far + (have_stb_ && (stb_[0] & 0x70) == 0x70 ? " (the channel is busy)" : ""));
	return l;
}

std::string ScsModemAdapter::status_json() const
{
	static const char *ph[] = {"closed", "starting", "setting up", "host mode"};
	const bool busy = have_stb_ && !link_ && (stb_[0] & 0x70) == 0x70;
	return "{\"name\":" + jsonm::quote(name()) + ",\"serves\":[" + jsonm::quote(kind()) + "],\"port\":" + jsonm::quote(ser.port) +
	       ",\"serial\":" + jsonm::quote(ser.str()) + ",\"connected\":" + (phase_ == HOST ? "true" : "false") + ",\"phase\":" + jsonm::quote(ph[phase_]) +
	       ",\"identity\":" + jsonm::quote(identity_) + ",\"call\":" + jsonm::quote(wire_call()) + ",\"channel\":" + std::to_string(channel) +
	       ",\"mylevel\":" + std::to_string(level) + ",\"level\":" + std::to_string(link_ && link_->st_ == State::CONNECTED ? link_->level_ : 0) +
	       ",\"listening\":" + (phase_ == HOST && want_listen_ ? "true" : "false") + ",\"busy\":" + (busy ? "true" : "false") +
	       ",\"status_byte\":" + (have_stb_ ? std::to_string(stb_[0]) : std::string("null")) + ",\"unsent\":" + std::to_string(outstanding()) +
	       ",\"links\":" + std::to_string(link_ && link_->st_ == State::CONNECTED ? 1 : 0) + ",\"calls\":" + std::to_string(calls_) +
	       ",\"incoming\":" + std::to_string(incoming_n_) + ",\"resends\":" + std::to_string(resends_) + ",\"breakins\":" + std::to_string(breakins_) + ",\"error\":" + jsonm::quote(err_) + "}";
}

}  // namespace signum::transport
