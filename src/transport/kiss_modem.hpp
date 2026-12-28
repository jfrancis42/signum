// kiss_modem.hpp: a KISS modem as a transport under sync, the address-book kind `kiss` (docs/md/transports.md "KISS
// modems"): modem73, Dire Wolf's KISS port, a hardware KISS TNC (Kantronics KPC-3/KPC-3+/KAM, ...), over TCP or a
// serial port. Such a modem moves single frames with no connection and no retries, so the reliable link is Signum's
// own (kiss_arq.hpp), and the far station must be Signum too.
//
//   --kiss-modem [HOST:]PORT[,KEY=VALUE...]           KISS over TCP (modem73: 8001; Dire Wolf: 8001)
//   --kiss-modem SERIAL[,SPEED][,FRAME][,FLOW][,dtr=..][,rts=..][,KEY=VALUE...]   a serial port (serial_port.hpp):
//                SERIAL is a device path (/dev/ttyUSB0), COMn, \\.\COMn, or serial:NAME; default 9600,8N1,none
//   KEY: call=CALL[-SSID] (the AX.25 call, default the station's), mtu=N (the largest KISS frame payload, 64-8192,
//        default 256: modem73 takes its payload_size - 2), window=N (frames in flight, 1-32, default 8),
//        rate=N (bytes/s assumed before measured, default 150), kport=N (the TNC's port, 0-15),
//        txdelay=N, persist=N, slottime=N, txtail=N (KISS parameters, sent once at start, 0-255; not sent unless given),
//        freq=KHZ (where the modem's radio is: shown with the beacons it hears), beacon=on|off (default on: beacons, when
//        they are switched on, go out and are heard through this modem; off for a modem on HF),
//        enter=none|kantronics|kantronics-old (put a TNC in terminal mode into KISS: INTFACE KISS + RESET, or KISS ON +
//        RESET; on exit C0 FF C0 takes it back, sent only if this put it into KISS. Serial only. Default none)
//
// One link at a time per modem. Packets for other calls, and anything that is not this protocol, are ignored.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "kiss_arq.hpp"
#include "serial_port.hpp"
#include "transport.hpp"

#include <deque>
#include <functional>
#include <memory>
#include <string>

namespace signum::transport {

class KissModemAdapter;

class KissLink : public Link {
public:
	KissLink(KissModemAdapter &a, const std::string &station) : a_(&a), station_(station) {}
	View view() const override;
	void send(const std::string &b) override;
	std::string take_rx() override;
	void disconnect() override { arq.close(mono_now()); }
	void abort() override { arq.abort(mono_now()); why_ = arq.why(); }
	Info info() const override;
	kiss::Arq arq;

private:
	friend class KissModemAdapter;
	KissModemAdapter *a_;
	std::string station_;                // the station the far call belongs to
	bool ended_ = false;
};

class KissModemAdapter : public Adapter {
public:
	bool serial = false;
	std::string host = "127.0.0.1", port = "8001";
	signum::serial::Settings ser;
	std::string kiss_call;               // the AX.25 call (default: the station's)
	kiss::Cfg cfg;
	int kport = 0;
	bool beacon_on = true;               // beacon=off: no beacons sent or heard through this modem (one on HF: beacons are VHF/UHF only)
	int txdelay = -1, persist = -1, slottime = -1, txtail = -1;
	enum Enter { ENTER_NONE, ENTER_KANTRONICS, ENTER_KANTRONICS_OLD } enter = ENTER_NONE;
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	const AddressBook *book = nullptr;

	~KissModemAdapter() override;
	static std::string parse(const std::string &spec, KissModemAdapter &a);   // "" or why not
	std::string where() const { return serial ? ser.port : host + ":" + port; }
	std::string wire_call() const;

	std::string name() const override { return "kiss " + where(); }
	bool serves(const std::string &k) const override { return k == "kiss"; }
	bool rf(const std::string &) const override { return true; }
	double prior_rate(const std::string &) const override { return cfg.rate; }
	kiss::Cfg link_cfg() const {   // a new link's settings: the priors from the last link through this modem, if any
		kiss::Cfg c = cfg;
		if (seen_rate_ > 0) { c.rate = seen_rate_; c.latency = seen_lat_; }
		return c;
	}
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

	void write_frame(const std::string &ax25);   // one AX.25 frame to the modem, in KISS

	// beacons (beacon.hpp): a UI frame to BEACON, sent while no link is up and nothing was heard or sent for 3 s (a KISS
	// modem says nothing about the channel; the TNC's own CSMA, persist and slottime, does the rest)
	std::string beacon_medium() const override { return beacon_on ? "kiss" : ""; }
	bool beacon_idle(double now, std::string &why) const override;
	bool send_beacon(const std::string &dst, const std::string &info, std::string &err) override;
	std::string beacon_call() const override { return wire_call(); }

private:
	double seen_rate_ = 0, seen_lat_ = 0; // fitted on the last link that measured anything: the next one starts there
	int fd_ = -1;                        // TCP
	bool connecting_ = false;
	signum::serial::Port port_;          // serial
	enum Phase { CLOSED, CONNECTING, ENTERING, READY } phase_ = CLOSED;
	bool entered_ = false;               // we put the TNC into KISS (so we take it out at the end)
	double next_try_ = 0, t_phase_ = 0;
	int enter_step_ = 0;
	std::string out_, err_;
	kiss::Decoder dec_{9000};
	bool want_listen_ = false;
	std::shared_ptr<KissLink> link_;
	std::deque<std::shared_ptr<Link>> incoming_;
	long calls_ = 0, incoming_n_ = 0, frames_in_ = 0, frames_out_ = 0, ours_in_ = 0;
	std::string last_heard_;
	// the front panel (modem_panel.cpp): when a frame last came from the modem (any station's), one of this protocol for
	// us, a frame went to the modem; when the link last sent a frame again or timed out (and its counts then)
	double t_heard_ = 0, t_ours_ = 0, t_out_ = 0, t_resent_ = 0, t_tmo_ = 0;
	long seen_resent_ = 0, seen_tmo_ = 0;

	void open(double now);
	void close_io();
	void lost(const std::string &why, double now);
	bool flush();
	void on_frame(const std::string &ax25, double now);
	void reply(const std::string &to, const kiss::Pkt &p);
	void ready(double now);
	void say(const std::string &l) { if (log) log(l); }
};

}  // namespace signum::transport
