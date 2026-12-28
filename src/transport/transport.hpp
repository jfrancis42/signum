// transport.hpp: the transport layer under sync (docs/md/transports.md). Every way of reaching a neighbour is an
// adapter with one small interface: call a neighbour at an address, accept calls, carry a byte stream both ways,
// report the link's state, what it has not yet delivered, and its end. Sync (and later chat and the bundle layer)
// sits above and never knows which transport carried it.
//
//   signum  Signum's own radio link (P1-P3, GQTor): the station core's one ARQ link (CoreLink below)
//   internet  TCP with a Noise session, encrypted, both ends proving their key for their call sign (tcp.hpp)
//   rf-ip   TCP over an amateur IP mesh (AREDN, HamWAN): the same handshake in verify mode, data in clear (tcp.hpp)
//   ax25    AX.25 connected mode through Dire Wolf's AGW port (agw.hpp)
//   vara-fm, vara-hf  an external VARA FM / VARA HF modem driven through its TCP ports (vara_modem.hpp)
//   ardop   an external ARDOP modem (ardopcf) driven through its TCP ports (ardop_modem.hpp)
//   pactor  an external SCS PACTOR modem (PTC-II ... P4dragon) driven through a serial port (scs_modem.hpp)
//   kiss    a KISS modem (modem73, Dire Wolf's KISS port, a KISS TNC) with Signum's own ARQ link on top (kiss_modem.hpp)
//
// The user never picks a transport (owner's rule, 2026-12-20): the Hub picks one from the address book (which
// transports a peer is reachable by, and where) and from what each has measured on earlier links (rate, failed
// calls), and falls back to the next when a call fails. The API may pin one, for testing only.
//
// Threads: everything here runs on the station's audio loop (frontend_pump), so nothing may block: sockets are
// non-blocking and polled with a zero timeout; name lookups and outgoing TCP connects run on a short-lived thread.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "modem_panel.hpp"
#include "reach.hpp"
#include "../training.hpp"
#include "../tnc_core.hpp"
#include "../util/json_mini.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace signum::transport {

enum class State { STANDBY, CALLING, CONNECTED };

double mono_now();                       // seconds, monotonic
inline std::string upper(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
inline std::string base_call(const std::string &c) { const std::string u = upper(c); return u.substr(0, u.find('-')); }
std::string num(double v, int prec = 1);

// What a link is, for the API and the GUI ("via"): never used to make security decisions above this layer.
struct Info {
	std::string transport;               // "signum", "internet", "rf-ip", "ax25", "vara-fm", "vara-hf", "pactor", "kiss"
	std::string detail;                  // "P3", "1200 baud", "host:port"
	std::string channel;                 // where: host:port, CALL-SSID via host:port
	bool rf = true;                      // amateur RF (internet: false)
	bool encrypted = false;
	bool authenticated = false;          // the far station proved the key stored here for its call sign
	bool signed_records = false;         // rf-ip: every record carries a tag
	bool pq = false;                     // the hybrid post-quantum handshake
	std::string peer_key, sas;           // the far station's key fingerprint, the session's short authentication string
	// An external modem's own encryption (wrol-xara, docs/md/transports.md "wrol-xara"): its mode (aes, pqc; "" = none,
	// the fields above are then Signum's or the transport's), the far key verified there, and the set-up state
	std::string modem_crypto, crypto_state;
	bool verified = false;
	std::string json() const;
};

// One link to one neighbour: a reliable, ordered byte stream both ways.
class Link {
public:
	struct View {
		State state = State::STANDBY;
		bool caller = false;
		std::string remote;              // the far station's call sign (authenticated where the transport proves it)
		size_t tx_pending = 0;           // bytes given and not yet acknowledged by the far end (or not yet sent)
	};
	virtual ~Link() = default;
	virtual View view() const = 0;
	virtual void send(const std::string &bytes) = 0;
	virtual std::string take_rx() = 0;
	virtual void disconnect() = 0;       // orderly: what was given is delivered first
	virtual void abort() = 0;            // at once
	virtual Info info() const = 0;
	virtual bool is_core() const { return false; }
	const std::string &why() const { return why_; }   // why it failed or ended ("" = an orderly end)
	int64_t rx_bytes() const { return nrx_; }
	int64_t tx_bytes() const { return ntx_; }
	double up_at() const { return t_up_; }         // when it came up (mono_now), 0 = not yet

protected:
	std::string why_;
	int64_t nrx_ = 0, ntx_ = 0;
	double t_up_ = 0;
};

// One transport (or one instance of it: two Dire Wolfs are two adapters).
class Adapter {
public:
	virtual ~Adapter() = default;
	virtual std::string name() const = 0;                         // for the status: "tcp", "ax25 127.0.0.1:8000"
	virtual bool serves(const std::string &kind) const = 0;       // an address-book transport word it can carry
	virtual bool rf(const std::string &kind) const = 0;
	virtual double prior_rate(const std::string &kind) const = 0; // bytes/s assumed before anything is measured
	// An address-book address this adapter can reach (ax25: "CALL-SSID@host:port" names the Dire Wolf).
	virtual bool reaches(const std::string &kind, const std::string &addr) const { (void)addr; return serves(kind); }
	virtual void pump(double now) = 0;
	// A call to `peer` at `addr`: the link (CALLING), or null and why not.
	virtual std::shared_ptr<Link> call(const std::string &peer, const std::string &kind, const std::string &addr, std::string &err) = 0;
	virtual void set_listen(bool on) = 0;
	virtual std::shared_ptr<Link> take_incoming() = 0;            // a link that came up from a call to us (null: none)
	virtual std::string status_json() const = 0;
	// The front panel (modem_panel.hpp, docs/md/gui.md "The panel for other modems"): this modem's lamps, readouts and
	// display lines. The Station adds the readouts every modem has (from panel_link()'s counters). Default: Connect/Call.
	virtual void panel(ModemPanel &p, double now) const;
	// The link this adapter carries now (calling or up), for the panel; null when none.
	virtual std::shared_ptr<Link> panel_link() const { return nullptr; }

	// ---- beacons (beacon.hpp, docs/md/beacons.md): one connectionless broadcast frame, never a link ----------------------
	// The small interface the beacon service drives. An adapter that cannot send a broadcast frame keeps the defaults (no
	// beacons). Today: packet (KISS, AGW) and VARA FM / XARA FM through the modem's KISS port. An HF sender (a native
	// broadcast, ARDOP or VARA HF) would implement the same four calls; none does, on purpose (owner, 2026-12-28).
	struct UiFrame {
		std::string dst, src, info;      // AX.25 calls as canonical (CALL or CALL-SSID), the info field as received
		bool has_snr = false;            // the modem said a S/N or a level for this frame (none of today's do: see beacons.md)
		double snr = 0;
	};
	// "" = this adapter cannot beacon; else the medium as the heard list names it ("ax25", "kiss", "vara-fm")
	virtual std::string beacon_medium() const { return ""; }
	// true when a beacon may go out now: the modem is connected, no link (calling or up) through it, its transmitter idle
	// and the channel not busy as far as the modem says. false: why not, in words.
	virtual bool beacon_idle(double now, std::string &why) const { (void)now; why = "this modem cannot send a beacon"; return false; }
	// One frame dst <- beacon_call() with `info`. false: why not.
	virtual bool send_beacon(const std::string &dst, const std::string &info, std::string &err) { (void)dst; (void)info; err = "this modem cannot send a beacon"; return false; }
	virtual std::string beacon_call() const { return ""; }   // the source call a beacon goes out as (the station's legal ID)
	std::function<void(const UiFrame &)> on_ui;                // a connectionless frame heard (set by the beacon service)
	double freq_khz = 0;                                       // freq=KHZ in the modem's option: where its radio is (informational)
};

// The station core's radio link as a Link: exactly the calls sync made on the core before the transport layer.
class CoreLink : public Link {
public:
	explicit CoreLink(Core &c) : c_(c)
	{
		c.on_rx([this](const std::string &t) { if (!t.empty()) { std::lock_guard<std::mutex> g(m_); rx_ += t; } });
	}
	void connect(const std::string &call) { c_.connect(call); }
	View view() const override
	{
		const Core::LinkState L = c_.link_state();
		View v;
		v.state = L.state == Core::LinkState::CONNECTED ? State::CONNECTED : L.state == Core::LinkState::CALLING ? State::CALLING : State::STANDBY;
		v.caller = L.caller;
		v.remote = L.remote;
		v.tx_pending = L.tx_pending;
		return v;
	}
	void send(const std::string &b) override { c_.send(b); }
	std::string take_rx() override { std::string r; std::lock_guard<std::mutex> g(m_); r.swap(rx_); return r; }
	void disconnect() override { c_.disconnect(); }
	void abort() override { c_.abort(); }
	bool is_core() const override { return true; }
	Info info() const override
	{
		const Core::LinkState L = c_.link_state();
		Info i;
		i.transport = "signum";
		i.detail = L.plevel ? "P" + std::to_string(L.plevel) : "";
		i.rf = true;
		return i;
	}
	Core &core() { return c_; }

private:
	Core &c_;
	mutable std::mutex m_;
	std::string rx_;
};

// The address book: which transports reach a peer, and where. One line per way:  CALL TRANSPORT ADDRESS
//   N0AAA internet n0aaa.example.org:7300      N0AAA rf-ip 10.54.1.2:7300      N0AAA ax25 N0AAA-7[@host:port]
//   N0AAA vara-hf [N0AAA][@host:port]   (the call the VARA modem connects to; default: the station's own call)
//   N0AAA ardop [N0AAA][@host:port]      (the call the ARDOP modem connects to; default: the station's own call)
//   N0AAA pactor [N0AAA][@PORT]          (the call an external SCS modem connects to; @PORT: which --scs-modem)
//   N0AAA kiss [N0AAA-7][@WHICH]         (the far station's AX.25 call; @HOST:PORT or @SERIAL: which --kiss-modem)
// A peer not in it is reached by Signum's radio link, as before.
struct Address {
	std::string call, kind, addr;
	std::string opts;                    // words after the address (training's simulated links: hours=06-18)
};
class AddressBook {
public:
	std::string path;
	std::vector<Address> entries;
	// "" or what was wrong (lines that are wrong are skipped and named; a missing file is an empty book).
	std::string load();
	std::vector<Address> for_call(const std::string &call) const;
	// the station a far call belongs to (an ax25 CALL-SSID, an rf-ip address's call), "" when none
	std::string station_for(const std::string &kind, const std::string &far_call) const;
	std::string json() const;
	// (the simulated transports, sim-hf, sim-vhf and sim-vara-fm, only in training mode: docs/md/training.md)
	static bool valid_kind(const std::string &k) { return k == "internet" || k == "rf-ip" || k == "ax25" || k == "vara-fm" || k == "vara-hf" || k == "ardop" || k == "pactor" || k == "kiss" || k == "signum" || (training::on() && training::sim_kind(k)); }
};

// What each (peer, transport) has done: kept across runs, the cost the Hub ranks by.
struct Measure {
	int calls = 0, failed = 0, syncs = 0, lost = 0;
	double rate = 0;                     // bytes/s on links that moved at least 4 KB (EWMA), 0 = none yet
	double last = 0;                     // unix time of the last use
};

class Hub {
public:
	std::vector<std::unique_ptr<Adapter>> adapters;
	AddressBook book;
	std::string stats_path;              // "" = not kept
	bool have_core = true;               // Signum's radio link is a route of last resort for every peer
	Reach reach;                         // the internet reach: ours (for our node record) and the map's (reach.hpp)
	// ways to a peer learnt from its node record (direct addresses, then relay:R@HOST:PORT), after the address book's
	std::function<std::vector<Address>(const std::string &peer)> learnt;

	struct Route {
		std::string kind, addr;
		Adapter *ad = nullptr;           // null: Signum's radio link
		double score = 0, rate = 0, p_ok = 1;
		std::string key() const { return kind + " " + addr; }
	};
	// The ways to reach `peer`, best first. pin: only that transport (testing; the API's "transport").
	std::vector<Route> routes(const std::string &peer, const std::string &pin) const;
	Adapter *adapter_for(const std::string &kind, const std::string &addr) const;

	void pump(double now) { for (auto &a : adapters) a->pump(now); }
	void set_listen(bool on) { for (auto &a : adapters) a->set_listen(on); }
	std::shared_ptr<Link> take_incoming()
	{
		for (auto &a : adapters) if (auto l = a->take_incoming()) return l;
		return nullptr;
	}

	// measurements
	void load_stats();
	void note_call(const std::string &peer, const Route &r, bool ok);
	// a link ended: bytes both ways over the seconds it was up; lost = it dropped (not an orderly end)
	void note_link(const std::string &peer, const std::string &kind, const std::string &addr, int64_t bytes, double secs, bool lost);
	std::string status_json() const;

private:
	std::map<std::string, Measure> m_;   // "PEER kind addr"
	static std::string mkey(const std::string &peer, const std::string &kind, const std::string &addr) { return base_call(peer) + " " + kind + " " + addr; }
	void save_stats() const;
};

}  // namespace signum::transport
