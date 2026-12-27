// ardop_modem.hpp: ardopcf (the open ARDOP modem, https://github.com/pflarue/ardop) as a transport under sync
// (docs/md/transports.md "ARDOP (ardopcf)").
//
// Signum is the CLIENT of an external ARDOP modem (ardopcf, run by the operator, on this machine or another): TCP to its
// command port (default 8515) and data port (command + 1). Nothing of ardopcf is copied here: this speaks the host
// protocol it documents for programs like Pat (docs/Host_Interface_Commands.md of ardopcf). (The opposite direction,
// Signum's own ARDOP-style SERVER for Pat, is `--ardop`, src/ardop.hpp. Do not confuse them: --ardop-modem points at
// somebody else's modem, never at --ardop's own ports; Station::start refuses that.)
//
// Command port, lines ending in CR, both ways. Sent: VERSION (first: it must answer "VERSION ardopcf_x"; anything else,
// a VARA modem or Signum's own server, is refused by name), PROTOCOLMODE ARQ, ARQBW <n>MAX, MYCALL, LISTEN TRUE/FALSE,
// ARQCALL <peer> <repeats>, DISCONNECT (orderly), ABORT (at once), BUFFER (a poll). Read: CONNECTED <call> <bw>,
// DISCONNECTED, BUFFER <n> (bytes the modem still has to send), NEWSTATE, PENDING, CANCELPENDING, TARGET, BUSY TRUE/FALSE,
// PTT TRUE/FALSE, STATUS, FAULT, REJECTEDBW, REJECTEDBUSY. Data port: host to modem [u16 big-endian length][bytes], modem
// to host [u16 length][3-byte tag][bytes] with the tag counted in the length: "ARQ" is the link's data (FEC, ERR and IDF
// frames are not ours and are dropped).
//
// Back-pressure as for the VARA modem (vara_modem.hpp): no more than `window` bytes outstanding at the modem, DISCONNECT
// only once the modem's buffer is empty.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "transport.hpp"
#include "vara_modem.hpp"   // (VaraLineSplitter: the command port's lines are CR-terminated, the same)

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace signum::transport {

// One line from the modem's command port, understood.
struct ArdopEvent {
	enum Kind { NONE, VERSION, CONNECTED, DISCONNECTED, BUFFER, NEWSTATE, PENDING, CANCELPENDING, TARGET, BUSY, PTT, STATUS, FAULT,
	            REJECTED, ABORTED, WRONG, OTHER } kind = NONE;
	std::string a;                       // CONNECTED: the far call; TARGET, REJECTED: the call; NEWSTATE: the state
	int bw = 0;                          // CONNECTED: the session bandwidth
	long n = 0;                          // BUFFER
	bool on = false;                     // BUSY, PTT
	bool by_bw = false;                  // REJECTED: REJECTEDBW (else REJECTEDBUSY)
	std::string text;                    // the line (STATUS, FAULT, OTHER), the version word (VERSION)
	static ArdopEvent parse(const std::string &line);
};

// The data port's bytes from the modem: [u16 BE length][3-byte tag][payload], however the TCP reads cut them.
class ArdopFrameSplitter {
public:
	struct Frame { std::string tag, payload; };
	std::vector<Frame> feed(const char *p, size_t n);
	size_t pending() const { return buf_.size(); }
private:
	std::string buf_;
};
// one host-to-modem data frame
std::string ardop_frame(const std::string &payload);

class ArdopModemAdapter;

class ArdopLink : public Link {
public:
	ArdopLink(ArdopModemAdapter &a, const std::string &far, bool caller) : a_(&a), far_(far), caller_(caller) { t_call_ = mono_now(); }
	View view() const override;
	void send(const std::string &b) override { if (st_ == State::CONNECTED && !want_close_) { waiting_ += b; ntx_ += int64_t(b.size()); } }
	std::string take_rx() override { std::string r; r.swap(rx_); return r; }
	void disconnect() override;
	void abort() override;
	Info info() const override;

private:
	friend class ArdopModemAdapter;
	ArdopModemAdapter *a_;
	std::string far_, station_;
	bool caller_;
	State st_ = State::CALLING;
	std::string rx_, waiting_;
	bool want_close_ = false, d_sent_ = false, abort_sent_ = false;
	double t_call_ = 0, t_close_ = 0, t_d_ = 0;
	int bw_ = 0;
	void ended(const std::string &why);
};

class ArdopModemAdapter : public Adapter {
public:
	std::string host = "127.0.0.1", port = "8515";
	int bw = 500;                        // 200, 500, 1000 or 2000 (ARQBW <n>MAX)
	std::string ardop_call;              // MYCALL (default: the station's call)
	size_t window = 2048;                // bytes outstanding at the modem
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	const AddressBook *book = nullptr;

	~ArdopModemAdapter() override;
	// --ardop-modem [HOST:]PORT[,bw=200|500|1000|2000][,call=CALL][,window=N]: "" or why not
	static std::string parse(const std::string &spec, ArdopModemAdapter &a);
	// "" or why this modem is this station's own --ardop server (its command port or its data port, on this machine)
	std::string own_server_clash(int own_port, const std::string &own_bind) const;
	std::string where() const { return host + ":" + port; }

	std::string name() const override { return "ardop " + where(); }
	bool serves(const std::string &k) const override { return k == "ardop"; }
	bool rf(const std::string &) const override { return true; }
	// GUESSES until a sync is measured (measured over a loopback: 500 Hz about 40 B/s, 2000 Hz about 140 B/s)
	double prior_rate(const std::string &) const override { return bw >= 2000 ? 130.0 : bw >= 1000 ? 80.0 : bw >= 500 ? 40.0 : 15.0; }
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
	bool up_ = false, verified_ = false;
	double next_try_ = 0, t_conn_ = 0, last_write_ = 0, last_report_ = 0, last_poll_ = 0, ending_until_ = 0, t_ver_ = 0;
	std::string err_, identity_, mycall_sent_, state_;
	int listen_sent_ = -1, bw_sent_ = 0;
	bool want_listen_ = false, busy_ = false, ptt_ = false;
	long buffer_ = 0;
	size_t unconf_ = 0;
	VaraLineSplitter split_;
	ArdopFrameSplitter dsplit_;
	std::string early_;                  // data that came before the CONNECTED line (two sockets: no order between them)
	double early_t_ = 0;
	std::shared_ptr<ArdopLink> link_;
	std::deque<std::shared_ptr<Link>> incoming_;
	long calls_ = 0, incoming_n_ = 0;
	// the front panel (modem_panel.cpp): PENDING heard (0: none since, or CANCELPENDING / CONNECTED), a BUSY line came,
	// the turns of this link (the sending side changed: NEWSTATE between ISS and IRS)
	double t_pending_ = 0;
	bool seen_busy_ = false;
	long turns_ = 0;
	int side_ = 0;                       // 1: we send (ISS, IRStoISS), -1: we receive (IRS), 0: neither yet

	bool open_sockets(double now);
	void close_sockets();
	void lost(const std::string &why);
	void send_cmd(const std::string &c) { cmd_.out += c + "\r"; }
	void on_event(const ArdopEvent &e, double now);
	void configure();
	void move_data(double now);
	bool flush(Sock &s);
	friend class ArdopLink;
};

}  // namespace signum::transport
