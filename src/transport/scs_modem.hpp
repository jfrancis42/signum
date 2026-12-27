// scs_modem.hpp: an external SCS PACTOR modem (PTC-II, PTC-IIex, PTC-IIusb, PTC-IIIusb, P4dragon DR-7400/DR-7800) on a
// serial port, as a transport under sync: the address-book kind `pactor` (docs/md/transports.md "An external SCS modem").
//
// Signum is the HOST of the modem here, as Pat, Airmail or paclink are: it opens the serial port (serial_port.hpp), sets
// the modem up in its terminal mode, switches it to CRC host mode (JHOST4) and drives one PACTOR channel through it.
// (The opposite direction, Signum EMULATING such a modem for those programs, is its own host interface: --pty,
// src/host_iface.cpp. --scs-modem never points at this station's own --pty: Station::start refuses that.)
//
// Terminal mode, at every (re)start: leave a host mode left over by another program (the CRC host-mode frame JHOST0, as
// Pat's driver sends it), CR until the "cmd:" prompt, then MYcall CALL, PTChn N (the PACTOR channel in host mode,
// default 31 as Pat uses), CMsg 0 (no connect text: it would arrive in the sync stream), MYLevel N (only with level=),
// the lines of the init= file, VERsion (logged), and JHOST4.
//
// CRC host mode (WA8DED host mode with the SCS CRC extension), host -> modem: AA AA ch ctl len-1 payload crc_lo crc_hi,
// ctl bit 0 = command, bit 7 = the toggle (flipped after every answer); CRC-16/X.25 over ch..payload; an AA after the
// header is sent as AA 00. Modem -> host: AA AA ch code [payload] crc, code 0 OK, 1 text, 2 error text, 3 link status,
// 4/5 monitor headers (all four ending in NUL), 6/7 monitor data / link data (len-1 byte, then the bytes). AA AA AA 55
// either way: "send that again". One request is outstanding at a time; an answer that does not come in 3 s is asked for
// again with the same toggle (the modem answers a repeat with its last answer).
//
// Commands used in host mode, on the PACTOR channel unless said: G on 255 (which channels have something to fetch), G
// (fetch: link status texts "(31) CONNECTED to CALL", "(31) DISCONNECTED fm CALL", and link data), L (the channel's
// status "a b c d e f": c frames not yet sent, d not yet acknowledged, f the link state, 0 disconnected, 1 link set-up,
// 2/4/5/6 connected, 3 disconnect request), G3 on 254 (the status block: byte 0 the status byte, byte 1 the PACTOR level),
// C CALL, D (orderly), DD (at once), %I (break-in), JHOST0 (back to terminal mode when the program ends). Link data:
// 1-256 bytes per frame, sent while at most `window` bytes are known to be in the modem and unsent.
//
// Turns: PACTOR is half duplex, and a modem in host mode (as the reference firmware with PDuplex off) does not hand the
// link over by itself: the station sending keeps it, idling, while the other's reply waits in its modem. So while the
// status byte says we are receiving (bit 3 clear), our modem holds data WE gave it (or Signum has more to give), and the
// other side has nothing more (the status byte's low bits say IDLE, or no link data came for 4 s), Signum breaks in
// (%I) after 0.5 s, at most every 4 s. The station that has finished sending need do nothing: the other breaks in when it has something.
//
// Incoming calls: the modem answers calls to its MYcall by itself in standby. Signum takes the link when listening for
// sync calls, and ends it at once (DD) when not.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "serial_port.hpp"
#include "transport.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace signum::transport {

// ---- CRC host mode, the framing (unit-tested: tests/scs_transport_unit.cpp) -------------------------------------
uint16_t scs_crc(const uint8_t *p, size_t n);
// One host -> modem frame, header, stuffing and CRC included.
std::string scs_frame(uint8_t ch, bool command, bool toggle, const std::string &payload);
// The modem's "send that again" (and ours): AA AA AA 55.
inline std::string scs_resend() { return std::string("\xAA\xAA\xAA\x55", 4); }

struct ScsReply {
	uint8_t ch = 0, code = 0;
	std::string data;                    // code 1-5: the text (no NUL); 6, 7: the bytes
};

// Splits the modem's bytes into answers, however the serial reads cut them.
class ScsReplyParser {
public:
	enum Result { MORE, REPLY, RESEND, BAD_CRC };
	Result feed(uint8_t b, ScsReply &out);
	void reset() { aa_ = 0; esc_ = false; body_.clear(); }

private:
	int aa_ = 0;                         // AA bytes seen before a frame
	bool esc_ = false;                   // an AA inside the frame: the next byte says what it was
	std::string body_;                   // ch code ... crc, unstuffed
	Result done(ScsReply &out);
};

// "a b c d e f" (the L command's answer): false when it is not that.
struct ScsChannelState { int a = 0, b = 0, c = 0, d = 0, e = 0, f = 0; static bool parse(const std::string &s, ScsChannelState &out); };

class ScsModemAdapter;

class ScsLink : public Link {
public:
	ScsLink(ScsModemAdapter &a, const std::string &far, bool caller) : a_(&a), far_(far), caller_(caller) { t_call_ = mono_now(); }
	View view() const override;
	void send(const std::string &b) override { if (st_ == State::CONNECTED && !want_close_) { waiting_ += b; ntx_ += int64_t(b.size()); } }
	std::string take_rx() override { std::string r; r.swap(rx_); return r; }
	void disconnect() override;
	void abort() override;
	Info info() const override;

private:
	friend class ScsModemAdapter;
	ScsModemAdapter *a_;
	std::string far_, station_;          // the far call as the modem writes it; the station it belongs to
	bool caller_;
	State st_ = State::CALLING;
	std::string rx_, waiting_;           // received; given, not yet handed to the modem
	bool want_close_ = false, d_sent_ = false, dd_sent_ = false;
	bool seen_setup_ = false;            // (calling) the modem reported the link set-up (L state 1)
	double t_call_ = 0, t_close_ = 0, t_d_ = 0, t_cok_ = 0;
	int level_ = 0;                      // the PACTOR level the modem reports (status block byte 1), 0 = not known
	void ended(const std::string &why);
};

class ScsModemAdapter : public Adapter {
public:
	serial::Settings ser;
	std::string scs_call;                // MYcall (default: the station's call)
	int channel = 31;                    // PTChn: the PACTOR channel in host mode
	int level = 0;                       // MYLevel to send (1-4), 0 = leave the modem's
	std::string init_file;               // terminal-mode commands sent before JHOST4, one per line
	size_t window = 1024;                // bytes in the modem not yet sent
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	const AddressBook *book = nullptr;

	~ScsModemAdapter() override;
	// --scs-modem [scs:]PORT[,SPEED][,FRAME][,FLOW][,dtr=on|off][,rts=on|off][,call=CALL][,channel=N][,level=N]
	//             [,init=FILE][,window=N]: "" or why not
	static std::string parse(const std::string &spec, ScsModemAdapter &a);
	std::string own_pty_clash(const std::string &own_pty) const;   // "" or why this is the station's own --pty
	std::string where() const { return ser.port; }
	static std::string kind() { return "pactor"; }

	std::string name() const override { return "scs " + where(); }
	bool serves(const std::string &k) const override { return k == kind(); }
	bool rf(const std::string &) const override { return true; }
	// a GUESS until a sync is measured: PACTOR runs from tens of bytes/s (P1) to a few hundred (P3) and more (P4)
	double prior_rate(const std::string &) const override { return 150.0; }
	bool reaches(const std::string &k, const std::string &addr) const override;
	void pump(double now) override;
	std::shared_ptr<Link> call(const std::string &peer, const std::string &k, const std::string &addr, std::string &err) override;
	void set_listen(bool on) override { want_listen_ = on; }
	std::shared_ptr<Link> take_incoming() override
	{
		if (incoming_.empty()) return nullptr;
		auto l = incoming_.front();
		incoming_.pop_front();
		return l;
	}
	std::string status_json() const override;
	void panel(ModemPanel &p, double now) const override;   // (modem_panel.cpp)
	std::shared_ptr<Link> panel_link() const override { return link_; }

	std::string wire_call() const;
	size_t outstanding() const { return modem_unsent_ + unconf_; }
	bool host_up() const { return phase_ == HOST; }
	// Data is held back while the link is still at level 1 shortly after it came up (the P1 set-up of a P2/P3
	// link): see data_hold in scs_modem.cpp.
	static constexpr double kLevel1Hold = 10;   // s after the link came up; a real P1 link then gets its data
	bool data_hold(double now) const;

private:
	enum Phase { CLOSED, BOOT, TERM, HOST };
	enum ReqKind { R_POLL, R_FETCH, R_STATUS, R_L, R_DATA, R_CALL, R_DISC, R_ABORT, R_OTHER };
	struct Req { ReqKind kind = R_OTHER; uint8_t ch = 0; bool cmd = true; std::string payload; };
	serial::Port port_;
	Phase phase_ = CLOSED;
	double next_try_ = 0, t_phase_ = 0, t_wait_ = 0;
	int boot_step_ = 0;
	std::string term_in_;                // terminal mode: what the modem answered since the last line was sent
	std::vector<std::string> term_lines_;
	size_t term_i_ = 0;
	std::string out_;                    // bytes for the port, not yet written
	std::string err_, identity_, mycall_sent_;
	// host mode
	ScsReplyParser parser_;
	bool toggle_ = false, have_req_ = false;
	Req cur_;
	std::string cur_frame_;
	double t_sent_ = 0;
	int tries_ = 0;
	std::deque<Req> cmdq_;
	bool fetch_ = false, status_want_ = false, need_l_ = false, end_after_fetch_ = false, status_ok_ = true;
	double next_poll_ = 0, next_status_ = 0, t_incoming_seen_ = 0;
	double t_irs_data_ = 0, t_bk_ = 0;          // (break-in) since when we receive with data to send; the last %I
	long breakins_ = 0;
	long breakins_at_up_ = 0;                   // (the front panel: break-ins on this link)
	double t_last_rx_ = 0;                      // link data last fetched (or the link came up)
	bool ours_in_modem_ = false;                // link data we gave the modem that its L does not yet show sent
	ScsChannelState L_;
	int last_f_ = 0;
	uint8_t stb_[4] = {0, 0, 0, 0};
	bool have_stb_ = false;
	size_t modem_unsent_ = 0, unconf_ = 0;
	bool unacked_ = false;
	bool want_listen_ = false;
	double ending_until_ = 0;
	std::string early_;
	std::shared_ptr<ScsLink> link_;
	std::deque<std::shared_ptr<Link>> incoming_;
	long calls_ = 0, incoming_n_ = 0, resends_ = 0;

	void say(const std::string &l) const { if (log) log("SCS modem " + where() + ": " + l); }
	void lost(const std::string &why, double now);
	void open_port(double now);
	void boot(double now);
	void term(double now);
	void host(double now);
	void flush();
	void send_req(const Req &r, double now);
	bool next_req(double now);
	void on_reply(const ScsReply &r, double now);
	void link_text(const std::string &t, double now);
	void on_state(double now);
	void breakin(double now);
	void incoming(const std::string &call, double now);
	void end_link(const std::string &why);
	void move_data(double now);
	void enqueue(ReqKind k, const std::string &cmd) { Req r; r.kind = k; r.ch = uint8_t(channel); r.cmd = true; r.payload = cmd; cmdq_.push_back(r); }
	friend class ScsLink;
};

}  // namespace signum::transport
