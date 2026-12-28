// agw.hpp: AX.25 connected-mode packet through Dire Wolf's AGW (AGWPE) TCP port (docs/md/transports.md "Packet").
// Dire Wolf runs the AX.25 link layer itself (v2.0/v2.2, retries, window, FRACK, PACLEN), the modem (1200 AFSK,
// 9600 G3RUH, ... its MODEM line) and the radio's PTT: Signum only opens links and carries sync's byte stream.
// Nothing here touches a radio. The protocol and its traps follow the hf-tools `ax25:` driver
// (~/Dropbox/build/hf-tools/hftools/drivers/packet/agw.py, the same author's), which is tested against Dire Wolf.
//
// AGW message: PORT(1) 0 0 0 KIND(1) 0 PID(1) 0 FROM(10) TO(10) LEN(4, little-endian) 0 0 0 0 DATA(LEN).
// Used: 'R' version, 'X'/'x' register/unregister our call (Dire Wolf answers connects only for registered calls:
// listening = registered), 'C' connect (and the TNC's "*** CONNECTED To/With Station"), 'D' data, 'd' disconnect
// (and the TNC's "*** DISCONNECTED ...", RETRYOUT when the far station did not answer), 'Y' outstanding frames.
//
// Back-pressure: data goes to the TNC in messages of at most `paclen` bytes (one AX.25 frame each); no more than
// `window` bytes are handed over and not yet acknowledged by the far station. The TNC's outstanding-frame count
// ('Y', polled every 0.5 s while anything is unacknowledged) answers for exactly the messages sent before the
// question, so the oldest messages it no longer counts are acknowledged. tx_pending() = not handed over + handed
// over and unacknowledged, which is what sync's progress and an orderly end wait on.
// Dire Wolf discards data not yet sent when a link is ended, so disconnect() waits until everything is
// acknowledged before it asks the TNC to end the link.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "transport.hpp"

#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace signum::transport {

class AgwAdapter;

class AgwLink : public Link {
public:
	AgwLink(AgwAdapter &a, const std::string &far, bool caller) : a_(&a), far_(far), caller_(caller) { t_call_ = mono_now(); }
	View view() const override;
	void send(const std::string &b) override { if (st_ == State::CONNECTED && !want_close_) { waiting_ += b; ntx_ += int64_t(b.size()); } }
	std::string take_rx() override { std::string r; r.swap(rx_); return r; }
	void disconnect() override;
	void abort() override;
	Info info() const override;

private:
	friend class AgwAdapter;
	AgwAdapter *a_;
	std::string far_;                    // the far call as the TNC writes it (no "-0")
	std::string station_;                // the station it belongs to (the address book; else the base call)
	bool caller_;
	State st_ = State::CALLING;
	std::string rx_, waiting_;           // received; given, not yet handed to the TNC
	std::deque<size_t> unacked_;         // sizes of the messages handed over, not yet acknowledged
	size_t held_ = 0;                    // their sum
	long sent_n_ = 0, acked_n_ = 0;      // messages handed over; of them the oldest acknowledged
	std::deque<std::pair<long, double>> y_asked_;   // (messages sent when asked, when) per 'Y' query
	bool want_close_ = false, d_sent_ = false, second_d_ = false;
	double t_call_ = 0, t_close_ = 0, t_d_ = 0;
	void ended(const std::string &why);
};

class AgwAdapter : public Adapter {
public:
	std::string host = "127.0.0.1", port = "8000";
	std::string ax_call;                 // this station's AX.25 call (CALL or CALL-SSID; default: the station's call)
	int channel = 0;                     // the TNC's radio port
	int modem = 1200;                    // what the TNC's modem is (for the prior rate and the default window)
	size_t paclen = 256, window = 0;     // window 0: 2048 at 1200 (eight frames), 4096 at higher rates
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	const AddressBook *book = nullptr;

	~AgwAdapter() override;
	// --agw [HOST:]PORT[,call=CALL-SSID][,modem=9600][,channel=N][,paclen=N][,window=N][,freq=KHZ][,beacon=on|off]: "" or why not
	static std::string parse(const std::string &spec, AgwAdapter &a);
	std::string where() const { return host + ":" + port; }

	std::string name() const override { return "ax25 " + where(); }
	bool serves(const std::string &kind) const override { return kind == "ax25"; }
	bool rf(const std::string &) const override { return true; }
	double prior_rate(const std::string &) const override { return modem >= 9600 ? 700.0 : modem >= 2400 ? 200.0 : 90.0; }
	bool reaches(const std::string &kind, const std::string &addr) const override;
	void pump(double now) override;
	std::shared_ptr<Link> call(const std::string &peer, const std::string &kind, const std::string &addr, std::string &err) override;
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
	std::shared_ptr<Link> panel_link() const override;

	// for AgwLink
	void send_msg(char kind, const std::string &to, const std::string &data, int pid = 0);
	std::string wire_call() const;
	size_t win() const { return window ? window : (modem >= 2400 ? 4096 : 2048); }

	// beacons (beacon.hpp): a UI frame to BEACON through AGW 'M' (unproto, PID F0); heard through Dire Wolf's raw monitoring
	// ('k': every frame it decodes, 8-bit clean). Sent while no link is up or ending and the channel was quiet 3 s (Dire
	// Wolf's own DCD and persist then decide the moment). beacon=off: none, sent or heard (a Dire Wolf on HF)
	bool beacon_on = true;
	std::string beacon_medium() const override { return beacon_on ? "ax25" : ""; }
	bool beacon_idle(double now, std::string &why) const override;
	bool send_beacon(const std::string &dst, const std::string &info, std::string &err) override;
	std::string beacon_call() const override { return wire_call(); }

private:
	int fd_ = -1;
	bool connecting_ = false;
	double next_try_ = 0, t_conn_ = 0;
	std::string in_, out_;
	std::string identity_, err_;
	bool want_listen_ = false, registered_ = false, reg_asked_ = false;
	std::string reg_call_;
	std::map<std::string, std::shared_ptr<AgwLink>> links_;   // by far call
	std::deque<std::shared_ptr<Link>> incoming_;
	std::map<std::string, double> zombies_;                    // far calls whose late reports are swallowed, until when
	double last_poll_ = 0;
	double t_beacon_ = 0;                // our last beacon handed to Dire Wolf (mono_now)
	long calls_ = 0, incoming_n_ = 0;
	// the front panel (modem_panel.cpp), from Dire Wolf's monitoring ('m': the frames it decodes on the channel, in its
	// monitor format) and its frame counts ('Y' for our link, 'y' for the radio port)
	struct Mon {
		double t_heard = 0, t_iin = 0, t_rej = 0, t_rnr = 0, t_poll = 0;   // a frame on the channel; from the far station: I, REJ/SREJ, RNR, a poll
		long iin = 0, repeats = 0, rejects = 0;     // this link: I frames from the far station, of them again (an N(S) seen), REJ/SREJ
		int last_ns = -1;                           // the far station's last N(S)
		long y_link = -1, y_port = -1;              // the last 'Y' (our link's unacknowledged frames) and 'y' (frames waiting for the transmitter)
		double t_yport = 0;
		std::string far;                            // the far call these counts are for
	} mon_;
	void panel_mon(char kind, int port, const std::string &frm, const std::string &to, const std::string &data);

	void open_socket(double now);
	void lost(const std::string &why);
	void on_msg(char kind, int port, const std::string &frm, const std::string &to, const std::string &data);
	void move_data(double now);
};

std::string ax25_call(const std::string &c);   // upper case, "-0" dropped; "" when not an AX.25 call

}  // namespace signum::transport
