// vara_modem.hpp: VARA FM and VARA HF as transports under sync (docs/md/transports.md "VARA").
//
// Signum is the CLIENT of an external VARA modem (the closed-source program, run by the operator, on this machine or
// another): TCP to its command port (default 8300) and data port (command + 1). Nothing of VARA is copied here:
// this speaks the host protocol the modems document for programs like Pat and Winlink Express. (The opposite
// direction, Signum's own VARA-style SERVER for those programs, is `--vara`, src/vara.hpp. Do not confuse them:
// --vara-modem points at somebody else's modem, never at --vara's own ports; Station::start refuses that.)
//
// Command port, lines ending in CR, both ways. Sent: MYCALL, LISTEN ON/OFF, BW500/BW2300/BW2750 (HF only: VARA FM
// has no such command), CONNECT <me> <peer>, DISCONNECT (orderly), ABORT (at once). Read: OK, WRONG, PENDING,
// CANCELPENDING, CONNECTED <a> <b> [bw], DISCONNECTED, BUFFER <n> (bytes the modem still has to send), PTT ON/OFF,
// BUSY ON/OFF, REGISTERED, LINK REGISTERED/UNREGISTERED, IAMALIVE, MISSING SOUNDCARD. Data port: raw bytes both ways.
//
// Back-pressure: the modem has a buffer of its own and reports it (BUFFER). No more than `window` bytes are
// outstanding at the modem (given, not yet reported gone), so an interrupted sync does not leave minutes of
// frames in it; tx_pending = what is not yet given + what is outstanding, which sync's progress and the orderly
// end wait on: DISCONNECT is sent only when that is 0 (a VARA modem does not promise to flush before it ends).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "transport.hpp"

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace signum::transport {

// One line from the modem's command port, understood.
struct VaraEvent {
	enum Kind { NONE, OK, WRONG, PENDING, CANCELPENDING, CONNECTED, DISCONNECTED, BUFFER, PTT, BUSY, REGISTERED, LINK_REGISTERED,
	            LINK_UNREGISTERED, IAMALIVE, MISSING_SOUNDCARD, VERSION, OTHER } kind = NONE;
	std::string a, b;                    // CONNECTED: the two calls as written
	int bw = 0;                          // CONNECTED: the bandwidth word, if there was one
	long n = 0;                          // BUFFER
	bool on = false;                     // PTT, BUSY
	std::string text;                    // the line (WRONG, OTHER, VERSION), REGISTERED's call
	static VaraEvent parse(const std::string &line);
};

// Splits the command port's bytes into lines (CR, LF or CRLF; empty lines dropped), however the TCP reads cut them.
class VaraLineSplitter {
public:
	std::vector<std::string> feed(const char *p, size_t n);
	std::vector<std::string> feed(const std::string &s) { return feed(s.data(), s.size()); }
	size_t pending() const { return buf_.size(); }
private:
	std::string buf_;
};

// What is known about each modem that speaks this host protocol, found from its VERSION reply (kVaraQuirks in
// vara_modem.cpp, a table: one line per modem, so adding a modem is adding a line). `needle` is searched, in upper case,
// in everything the modem said to VERSION; the first line that matches wins, so specific names come before general ones.
struct VaraQuirk {
	const char *id;                      // what the log and the status call it
	const char *needle;                  // upper case, in the VERSION reply
	int band;                            // 1 = an HF modem, 0 = an FM modem, -1 = not told by the name (the setting decides)
	bool bw;                             // takes BW500 / BW2300 / BW2750 (an HF modem)
	double prior;                        // bytes/s expected before a sync is measured, 0 = the band's default (300 HF, 800 FM)
	unsigned flags;                      // VQ_*
};
enum : unsigned {
	VQ_NONE = 0,                         // (flags for the oddities a modem shows in testing are added here, one bit each)
	VQ_UNUSABLE = 1u << 0,               // known not to carry a byte stream intact: never called, and the log says why
};
const VaraQuirk *vara_identify(const std::string &version_text);   // nullptr: not a modem in the table

class VaraModemAdapter;

class VaraLink : public Link {
public:
	VaraLink(VaraModemAdapter &a, const std::string &far, bool caller) : a_(&a), far_(far), caller_(caller) { t_call_ = mono_now(); }
	View view() const override;
	void send(const std::string &b) override { if (st_ == State::CONNECTED && !want_close_) { waiting_ += b; ntx_ += int64_t(b.size()); } }
	std::string take_rx() override { std::string r; r.swap(rx_); return r; }
	void disconnect() override;
	void abort() override;
	Info info() const override;

private:
	friend class VaraModemAdapter;
	VaraModemAdapter *a_;
	std::string far_, station_;          // the far call as the modem writes it; the station it belongs to
	bool caller_;
	State st_ = State::CALLING;
	std::string rx_, waiting_;           // received; given, not yet handed to the modem
	bool want_close_ = false, d_sent_ = false, abort_sent_ = false;
	double t_call_ = 0, t_close_ = 0, t_d_ = 0;
	int bw_ = 0;                         // what the modem said the link is (CONNECTED ... 2300), 0 = unknown
	void ended(const std::string &why);
};

class VaraModemAdapter : public Adapter {
public:
	std::string host = "127.0.0.1", port = "8300";
	bool hf = true;                      // modem=hf or fm; with modem=auto (the default) what the modem says it is (HF until it does)
	bool band_given = false;             // modem=hf|fm was written: it overrides what the modem says
	int bw = 2300;                       // HF only: 500, 2300 or 2750
	std::string vara_call;               // MYCALL (default: the station's call)
	size_t window = 4096;                // bytes outstanding at the modem
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	const AddressBook *book = nullptr;

	~VaraModemAdapter() override;
	// --vara-modem [HOST:]PORT[,modem=auto|fm|hf][,bw=500|2300|2750][,call=CALL][,window=N]: "" or why not
	static std::string parse(const std::string &spec, VaraModemAdapter &a);
	// "" or why this modem is this station's own --vara server (its command port or its data port, on this machine)
	std::string own_server_clash(int own_port, const std::string &own_bind) const;
	std::string where() const { return host + ":" + port; }
	std::string kind() const { return hf ? "vara-hf" : "vara-fm"; }
	// until the modem has said what it is, a modem that was not told its band carries both kinds
	bool kind_ok(const std::string &k) const { return k == kind() || (!band_given && !ident_done_ && (k == "vara-hf" || k == "vara-fm")); }
	const VaraQuirk *quirk() const { return quirk_; }
	bool identified() const { return ident_done_; }

	std::string name() const override { return kind() + " " + where(); }
	bool serves(const std::string &k) const override { return kind_ok(k); }
	bool rf(const std::string &) const override { return true; }
	// GUESSES until a sync is measured (VARA FM roughly 1.5 kB/s at best, VARA HF 100-2000 B/s by bandwidth), unless the
	// modem's table line says better: kept low
	double prior_rate(const std::string &) const override { return quirk_ && quirk_->prior > 0 ? quirk_->prior : hf ? 300.0 : 800.0; }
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
	size_t outstanding() const { return size_t(buffer_ < 0 ? 0 : buffer_) + unconf_; }

private:
	struct Sock { int fd = -1; bool connecting = false; std::string out; };
	Sock cmd_, dat_;
	bool up_ = false;
	double next_try_ = 0, t_conn_ = 0, t_alive_ = 0, last_write_ = 0, last_report_ = 0, ending_until_ = 0;
	std::string err_, identity_, mycall_sent_;
	const VaraQuirk *quirk_ = nullptr;   // the modem's table line, once it has said what it is
	bool ident_done_ = false;            // VERSION answered (or given up on): until then nothing is configured and no call is placed
	double t_ident_ = 0;
	int listen_sent_ = -1, bw_sent_ = 0;
	bool want_listen_ = false, busy_ = false, ptt_ = false, licensed_ = false, have_license_ = false;
	long buffer_ = 0;
	size_t unconf_ = 0;
	VaraLineSplitter split_;
	std::string early_;                  // data that came before the CONNECTED line (two sockets: no order between them)
	double early_t_ = 0;
	std::shared_ptr<VaraLink> link_;
	std::deque<std::shared_ptr<Link>> incoming_;
	long calls_ = 0, incoming_n_ = 0;

	// The front panel (modem_panel.cpp): what the modem says beyond what the link needs (SN, BITRATE, PENDING, ...).
	struct PanelInfo {
		double snr = 0, t_snr = 0;           // the last SN line (t_snr 0: none on this link)
		bool snr_nonzero = false;            // (Mercury answers SN 0.0 before it has measured anything)
		int level = 0;                       // the last BITRATE (level), 0: none on this link
		long bps_tx = -1, bps_rx = -1;       // the last BITRATE's bit/s each way (-1: none on this link)
		std::string bw_word;                 // CONNECTED's bandwidth word as written (2300, NARROW, WIDE)
		bool seen_busy = false;              // a BUSY line came (before it: the channel lamp stays dark)
		double t_pending = 0;                // PENDING heard (0: none, or CANCELPENDING / CONNECTED since)
		double t_poll = 0;                   // the last SN asked (Mercury, Ion HF: they answer only when asked)
		bool poll_wait = false;              // an SN asked and not answered yet
		bool registered = false;             // the modem said REGISTERED
		bool crypto = false;                 // the modem encrypts the link itself: the panel has a Crypto group (the slot)
	} pi_;
	bool panel_line(const std::string &line, double now);   // true: the answer to the panel's own SN question
	void panel_pump(double now);
	bool open_sockets(double now);
	void close_sockets();
	void lost(const std::string &why);
	void send_cmd(const std::string &c) { cmd_.out += c + "\r"; }
	void on_event(const VaraEvent &e, double now);
	void configure();
	void finish_ident(double now);
	void move_data(double now);
	bool flush(Sock &s);
	friend class VaraLink;
};

}  // namespace signum::transport
