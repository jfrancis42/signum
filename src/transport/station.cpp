// station.cpp: the station's transports, set up by the front end (station.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "station.hpp"
#include "knobs.hpp"
#include "own_vara.hpp"
#include "../sync/nodes.hpp"
#include "../crypto/legal.hpp"   // (header only, in every build: the acknowledgement word and the warning)

#include "os_compat.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace signum::transport {

static std::string crypto_ack_word() { return signum::crypto::kAck; }

static bool value(int &i, int argc, char **argv, std::string &v)
{
	if (i + 1 >= argc) { std::fprintf(stderr, "%s: needs a value\n", argv[i]); std::exit(2); }
	v = argv[++i];
	return true;
}

bool Station::arg(int &i, int argc, char **argv)
{
	const std::string a = argv[i];
	std::string v;
	if (a == "--tcp-listen") {
		value(i, argc, argv, v);
		TcpAdapter::Listener l;
		std::string err;
		if (!TcpAdapter::parse_listen(v, l, err)) { std::fprintf(stderr, "%s\n", err.c_str()); std::exit(2); }
		o_.tcp_listen.push_back(v);
		return true;
	}
	if (a == "--tcp-port") {
		value(i, argc, argv, v);
		const int p = std::atoi(v.c_str());
		if (p < 1 || p > 65535 - TcpAdapter::kPortSpan) { std::fprintf(stderr, "--tcp-port: the designated TCP port (1-%d; default %d)\n", 65535 - TcpAdapter::kPortSpan, TcpAdapter::kDefaultPort); std::exit(2); }
		o_.tcp_port = p;
		return true;
	}
	if (a == "--tcp-lan") {
		value(i, argc, argv, v);
		if (v == "auto") o_.lan_auto = true;
		else if (v == "none") { o_.lan_auto = false; o_.lan.clear(); }
		else if (reach_addr_ok(v)) o_.lan.push_back(v);
		else { std::fprintf(stderr, "--tcp-lan: HOST:PORT ([V6]:PORT), auto or none\n"); std::exit(2); }
		return true;
	}
	if (a == "--lan-sync") {
		value(i, argc, argv, v);
		const double m = std::atof(v.c_str());
		if (v == "on") hub.lan_sync = true;
		else if (v == "off") hub.lan_sync = false;
		else if (m >= 0.2 && m <= 1440) { hub.lan_sync = true; hub.lan_poll_s = m * 60; }
		else { std::fprintf(stderr, "--lan-sync: on, off or MINUTES (0.2-1440) between syncs with a station reached over a LAN (default on, 5)\n"); std::exit(2); }
		return true;
	}
	if (a == "--tcp-trust") {
		value(i, argc, argv, v);
		if (v != "stored" && v != "verified") { std::fprintf(stderr, "--tcp-trust: stored or verified (first contact only by --tcp-bootstrap CALL)\n"); std::exit(2); }
		o_.trust = v;
		return true;
	}
	if (a == "--tcp-sign") {
		value(i, argc, argv, v);
		if (v != "on" && v != "off") { std::fprintf(stderr, "--tcp-sign: on or off\n"); std::exit(2); }
		o_.sign = v == "on";
		return true;
	}
	if (a == "--tcp-public") {
		value(i, argc, argv, v);
		if (v == "auto") o_.pub_auto = true;
		else if (v == "none") { o_.pub_auto = false; o_.pub.clear(); }
		else if (reach_addr_ok(v)) o_.pub.push_back(v);
		else { std::fprintf(stderr, "--tcp-public: HOST:PORT ([V6]:PORT), auto or none\n"); std::exit(2); }
		return true;
	}
	if (a == "--relay-offer") {
		value(i, argc, argv, v);
		RelayServer::Opts ro;
		std::string err;
		if (!RelayServer::parse(v, ro, err)) { std::fprintf(stderr, "%s\n", err.c_str()); std::exit(2); }
		o_.relay_offer = v;
		return true;
	}
	if (a == "--relay-use") {
		value(i, argc, argv, v);
		const std::string c = v.substr(0, v.find('@'));
		std::string h, pt;
		if (!(v == "auto" || v == "off" || (sc::valid_call(c) && (v.find('@') == std::string::npos || split_hostport(v.substr(v.find('@') + 1), h, pt))))) {
			std::fprintf(stderr, "--relay-use: auto, off, CALL (its address from the map) or CALL@HOST:PORT\n");
			std::exit(2);
		}
		o_.relay_use = v == "auto" || v == "off" ? v : upper(c) + (v.find('@') == std::string::npos ? "" : v.substr(v.find('@')));
		return true;
	}
	if (a == "--tcp-bootstrap") { value(i, argc, argv, v); if (!sc::valid_call(v)) { std::fprintf(stderr, "--tcp-bootstrap: a call sign\n"); std::exit(2); } o_.bootstrap.push_back(upper(v)); return true; }
	if (a == "--agw") {
		value(i, argc, argv, v);
		AgwAdapter t;
		const std::string e = AgwAdapter::parse(v, t);
		if (!e.empty()) { std::fprintf(stderr, "%s\n", e.c_str()); std::exit(2); }
		o_.agw.push_back(v);
		return true;
	}
	if (a == "--vara-modem") {   // Signum as the CLIENT of an external VARA modem (--vara is the opposite: Signum's own server)
		value(i, argc, argv, v);
		VaraModemAdapter t;
		const std::string e = VaraModemAdapter::parse(v, t);
		if (!e.empty()) { std::fprintf(stderr, "%s\n", e.c_str()); std::exit(2); }
		o_.vara_modem.push_back(v);
		return true;
	}
	if (a == "--ardop-modem") {  // Signum as the CLIENT of an external ARDOP modem, ardopcf (--ardop is the opposite: Signum's own server)
		value(i, argc, argv, v);
		ArdopModemAdapter t;
		const std::string e = ArdopModemAdapter::parse(v, t);
		if (!e.empty()) { std::fprintf(stderr, "%s\n", e.c_str()); std::exit(2); }
		o_.ardop_modem.push_back(v);
		return true;
	}
	if (a == "--scs-modem") {    // Signum as the HOST of an external SCS PACTOR modem on a serial port (--pty is the opposite)
		value(i, argc, argv, v);
		ScsModemAdapter t;
		const std::string e = ScsModemAdapter::parse(v, t);
		if (!e.empty()) { std::fprintf(stderr, "%s\n", e.c_str()); std::exit(2); }
		o_.scs_modem.push_back(v);
		return true;
	}
	if (a == "--kiss-modem") {   // a KISS modem (modem73, Dire Wolf's KISS port, a KISS TNC) with Signum's own link on top
		value(i, argc, argv, v);
		KissModemAdapter t;
		const std::string e = KissModemAdapter::parse(v, t);
		if (!e.empty()) { std::fprintf(stderr, "%s\n", e.c_str()); std::exit(2); }
		o_.kiss_modem.push_back(v);
		return true;
	}
	if (a == "--modem-encryption-ack") {   // in every build: an external modem's own encryption (wrol-xara), never Signum's
		value(i, argc, argv, v);
		if (v == crypto_ack_word()) o_.modem_ack = true;
		else if (v == "none") o_.modem_ack = false;
		else { std::fprintf(stderr, "--modem-encryption-ack: NOT-AMATEUR (encryption is illegal on the amateur radio bands), or none\n"); std::exit(2); }
		return true;
	}
	if (a == "--use-modem") {    // which modem every outgoing chat and sync link goes over (Hub::use_modem)
		value(i, argc, argv, v);
		if (!Hub::use_modem_ok(v)) { std::fprintf(stderr, "--use-modem: auto, own, vara, ardop, kiss, agw, scs or tcp (one of several: KIND:WHERE, e.g. vara:127.0.0.1:8300)\n"); std::exit(2); }
#ifdef SIGNUM_NO_MODEM
		if (v == "own") { std::fprintf(stderr, "--use-modem own: signum-comms has no modem of its own (auto or an external modem)\n"); std::exit(2); }
#endif
		o_.use_modem = v;
		return true;
	}
	if (a == "--address-book") { value(i, argc, argv, o_.book); return true; }
	// beacons (docs/md/beacons.md)
	if (a == "--beacon") {
		value(i, argc, argv, v);
		if (v != "on" && v != "off") { std::fprintf(stderr, "--beacon: on or off (default off)\n"); std::exit(2); }
		beacons.enabled = v == "on";
		return true;
	}
	if (a == "--beacon-interval") {
		value(i, argc, argv, v);
		const int m = std::atoi(v.c_str());
		if (v.find_first_not_of("0123456789") != std::string::npos || !beacon::interval_ok(m)) { std::fprintf(stderr, "--beacon-interval: 15 to 60 minutes (default 30)\n"); std::exit(2); }
		beacons.interval_min = m;
		return true;
	}
	if (a == "--beacon-expire") {
		value(i, argc, argv, v);
		const double d = std::atof(v.c_str());
		if (!(d >= 1 && d <= 3650)) { std::fprintf(stderr, "--beacon-expire: 1 to 3650 days (default 30)\n"); std::exit(2); }
		beacons.heard.expire_days = d;
		return true;
	}
	if (a == "--beacon-map-hours") {
		value(i, argc, argv, v);
		const double h = std::atof(v.c_str());
		if (!(h >= 0.1 && h <= 87600)) { std::fprintf(stderr, "--beacon-map-hours: 0.1 or more hours (default 3)\n"); std::exit(2); }
		beacons.map_hours = h;
		return true;
	}
#if !(defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)) || defined(SIGNUM_NO_MODEM)
	if (a == "--key-dir") { value(i, argc, argv, o_.key_dir); return true; }   // (an encryption build: the core's option)
#endif
	return false;
}

void Station::usage(FILE *f)
{
	std::fprintf(f,
	             "Transports for sync besides Signum's radio link (docs/md/transports.md; the station picks one, never the user):\n"
	             "  --address-book FILE     which transports reach which station (default $XDG_CONFIG_HOME/signum/address-book):\n"
	             "                          lines CALL internet|lan HOST:PORT [class=lan|internet] | CALL rf-ip HOST:PORT | CALL ax25 CALL-SSID[@HOST:PORT]\n                          | CALL vara-fm|vara-hf [CALL][@HOST:PORT] | CALL ardop [CALL][@HOST:PORT] | CALL pactor [CALL][@PORT]\n                          | CALL kiss [CALL-SSID][@HOST:PORT|@SERIAL]\n"
	             "  --use-modem auto|own|vara|ardop|kiss|agw|scs|tcp[:WHERE]  the modem every outgoing chat and sync link uses:\n"
	             "                          auto (default) = the station's choice (address book, measurements); own = Signum's\n"
	             "                          own radio link only; a kind = that external modem only (the first configured, or the\n"
	             "                          one at WHERE, e.g. vara:127.0.0.1:8300). Calls are answered on every modem either way\n"
	             "  --tcp-listen MODE[:[ADDR:]PORT][,class=lan|internet]  accept TCP links: MODE internet (encrypted; a caller\n"
	             "                          from a private address is a LAN link, else the internet), lan (encrypted; every link\n"
	             "                          answered there is a LAN link: part of the mesh) or rf-ip (an amateur IP mesh: verify,\n"
	             "                          data in clear); no port: the designated one (--tcp-port), or the next free one when\n"
	             "                          another Signum on this machine holds it; repeatable. Calling out needs no listener\n"
	             "  --tcp-port N            the designated TCP port (default 7390): what a --tcp-listen without a port uses\n"
	             "  --lan-sync on|off|MIN   sync by itself with each station reached over a LAN link: within seconds when\n"
	             "                          something is queued for it, else every MIN minutes (default on, 5)\n"
	             "  --tcp-lan HOST:PORT|auto|none  where stations on the same LAN or VPN call this one, said in its node record\n"
	             "                          (repeatable; auto, the default: the private addresses of this machine that a lan or\n"
	             "                          internet listener answers at; none: say nothing)\n"
	             "  --tcp-trust stored|verified  a TCP link needs the far station's key stored here (default), or stored and verified\n"
	             "  --tcp-bootstrap CALL    allow first contact with CALL over TCP for 30 minutes (its key is then stored)\n"
	             "  --tcp-sign on|off       rf-ip: a tag on every record (default on)\n"
	             "  --tcp-public HOST:PORT|auto|none  where other stations can call this one directly, said in its node record\n"
	             "                          (repeatable; auto, the default: the global IPv6 addresses an internet listener on every\n"
	             "                          address has; none: say nothing)\n"
	             "  --relay-offer [ADDR:]PORT[,public=HOST:PORT][,clients=N][,pairs=N][,quota=MB]  be a relay for stations\n"
	             "                          behind NAT (needs a public address; the record says @RELAY and public=)\n"
	             "  --relay-use auto|off|CALL|CALL@HOST:PORT  be reachable through a relay (auto, the default: one from the map,\n"
	             "                          when this station listens for internet links and has no public address)\n"
	             "  --agw [HOST:]PORT[,call=CALL-SSID][,modem=1200|9600][,channel=N][,paclen=N][,window=N]\n"
	             "                          AX.25 packet through Dire Wolf's AGW port (default 127.0.0.1:8000); repeatable\n"
	             "  --vara-modem [HOST:]PORT[,modem=auto|fm|hf][,bw=500|2300|2750][,call=CALL][,window=N]\n"
	             "                          drive an external VARA-protocol modem (VARA, XARA, Mercury, Aether, Data2G; identified by VERSION) (its command port, data port = PORT+1; default\n"
	             "                          127.0.0.1:8300, modem=auto, bw=2300); repeatable. NOT --vara, which is Signum's own server\n"
	             "                          for Pat and Winlink Express; address-book kinds vara-fm, vara-hf\n"
	             "                          wrol-xara only: ,crypto=off|aes|pqc sets the MODEM's own encryption between two wrol-xara\n"
	             "                          modems, ,require_crypto ends a link it has not encrypted before any sync data (both also\n"
	             "                          per station in the address book). aes, pqc, require_crypto need --modem-encryption-ack\n"
	             "  --modem-encryption-ack NOT-AMATEUR|none  allow an external modem's encryption (wrol-xara crypto=aes|pqc).\n"
	             "                          ENCRYPTION IS ILLEGAL ON THE AMATEUR RADIO BANDS: only where it is lawful (docs/md/encryption.md)\n"
	             "  --ardop-modem [HOST:]PORT[,bw=200|500|1000|2000][,call=CALL][,window=N]\n"
	             "                          drive an external ARDOP modem, ardopcf (its command port, data port = PORT+1; default\n"
	             "                          127.0.0.1:8515, bw=500); repeatable. NOT --ardop, which is Signum's own server for Pat;\n"
	             "                          address-book kind ardop\n"
	             "  --scs-modem [scs:]PORT[,SPEED][,FRAME][,none|rtscts|xonxoff][,dtr=on|off][,rts=on|off][,call=CALL]\n"
	             "              [,channel=N][,level=1-4][,init=FILE][,window=N]\n"
	             "                          drive an external SCS PACTOR modem (PTC-II/IIex/IIusb/IIIusb, P4dragon) on a serial port,\n"
	             "                          e.g. /dev/ttyUSB0,115200,8N1,rtscts or COM3,57600 (default 115200,8N1,none; channel 31);\n"
	             "                          repeatable; address-book kind pactor. NOT --pty, which is Signum's own emulated modem\n"
	             "  --kiss-modem [HOST:]PORT|SERIAL[,SPEED][,FRAME][,FLOW][,call=CALL-SSID][,mtu=N][,window=N][,rate=N][,kport=N]\n"
	             "              [,txdelay=N][,persist=N][,slottime=N][,txtail=N][,enter=none|kantronics|kantronics-old]\n"
	             "                          a KISS modem (modem73, Dire Wolf's KISS port, a KISS TNC) over TCP or a serial port, with\n"
	             "                          Signum's own ARQ link on top (the far end must be Signum); repeatable; address-book kind kiss\n"
	             "                          ,freq=KHZ: where the modem's radio is (shown with what it hears); ,beacon=off: no beacons\n"
	             "                          through it (also on --agw; for a modem on HF)\n"
	             "Beacons (docs/md/beacons.md; packet through --kiss-modem / --agw, VARA FM / XARA FM through the modem's KISS port,\n"
	             "  --vara-modem ...,kiss=8100; one connectionless frame, never a link; not on HF):\n"
	             "  --beacon on|off         send a beacon every --beacon-interval minutes (default off); beacons heard are listed always\n"
	             "  --beacon-interval MIN   15 to 60 (default 30); each interval +/- a random 0-3 min, from the last beacon sent\n"
	             "                          the beacon carries the map entry's letters (--station-kind, --emergency-power)\n"
	             "  --beacon-expire DAYS    forget a station not heard for this long (default 30)\n"
	             "  --beacon-map-hours H    the Soundings map drops a beacon station not heard for this long (default 3)\n"
#if !(defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)) || defined(SIGNUM_NO_MODEM)
	             "  --key-dir DIR           the station key and known stations (default ~/.config/signum/keys)\n"
#endif
	);
}

std::string Station::start(Core &core, const std::string &state_dir)
{
	core_ = &core;
	ks_ = core.key_store();
	if (!ks_) {   // a build without encryption: the TCP transports keep their own (the same directory and files)
		own_ks_.reset(new sc::KeyStore);
		own_ks_->set_dir(o_.key_dir);
		const std::string le = own_ks_->load();
		if (!le.empty()) say("key store: " + le);
		ks_ = own_ks_.get();
		if (!o_.tcp_listen.empty() || !o_.bootstrap.empty()) {
			const std::string lk = ks_->lock(true);
			if (!lk.empty()) say(lk);
		}
	}
	for (const std::string &s : o_.vara_modem) {   // (before anything is opened: a refusal leaves nothing half started)
		VaraModemAdapter t;
		VaraModemAdapter::parse(s, t);
		const std::string e = t.own_server_clash(own_vara_port, own_vara_bind);
		if (!e.empty()) return e;
		if ((t.crypto == "aes" || t.crypto == "pqc" || t.require_crypto) && !o_.modem_ack)
			return "--vara-modem " + s + ": the modem's encryption (crypto=" + t.crypto + (t.require_crypto ? ", require_crypto" : "") +
			       ") needs --modem-encryption-ack NOT-AMATEUR. ENCRYPTION IS ILLEGAL ON THE AMATEUR RADIO BANDS: only where it is lawful (docs/md/encryption.md \"An external modem's encryption\")";
	}
	for (const std::string &s : o_.ardop_modem) {
		ArdopModemAdapter t;
		ArdopModemAdapter::parse(s, t);
		const std::string e = t.own_server_clash(own_ardop_port, own_ardop_bind);
		if (!e.empty()) return e;
	}
	for (const std::string &s : o_.scs_modem) {
		ScsModemAdapter t;
		ScsModemAdapter::parse(s, t);
		const std::string e = t.own_pty_clash(own_host_pty);
		if (!e.empty()) return e;
	}
	auto tcp = std::make_unique<TcpAdapter>();
	tcp_ = tcp.get();
	tcp->mycall = [this]() { return core_->mycall(); };
	tcp->log = [this](const std::string &l) { say(l); };
	tcp->trust.ks = ks_;
	tcp->trust.need_verified = o_.trust == "verified";
	tcp->trust.log = tcp->log;
	tcp->sign = o_.sign;
	tcp->default_port = o_.tcp_port;
	for (const std::string &b : o_.bootstrap) tcp->trust.bootstrap[base_call(b)] = mono_now() + 1800;
	for (const std::string &s : o_.tcp_listen) {
		TcpAdapter::Listener l; std::string e; TcpAdapter::parse_listen(s, l, e);
		// training: internet only (rf-ip is an amateur RF mesh: a training node stays off it, docs/md/training.md)
		if (training::on() && l.mode != SecureChannel::INTERNET) { say("TRAINING: --tcp-listen " + s + " ignored (a training node listens on internet only)"); continue; }
		tcp->listeners.push_back(l);
	}
	const std::string le = tcp->open_listeners();
	if (!le.empty()) return le;
	// relays (relay.hpp): their control channels admit a key stored here, or the one a valid node record carries
	tcp->relay_trust.ks = ks_;
	tcp->relay_trust.log = tcp->log;
	tcp->relay_trust.record_ok = [this](const std::string &call, const sc::Key32 &pub) {
		NodeReach r;
		std::string k;
		return hub.reach.peer(upper(call), r) && hfsync::b64_decode(r.tk, k) && k.size() == pub.size() && std::memcmp(k.data(), pub.data(), pub.size()) == 0;
	};
	tcp->relay_use = o_.relay_use;
	if (o_.relay_use != "auto" && o_.relay_use != "off") {   // a relay named by hand: registering needs our key
		const std::string ke = tcp->ensure_key();
		if (!ke.empty()) return ke;
	}
	tcp->reach = &hub.reach;
	tcp->have_public = [this] { return !pub_now_.empty(); };
	tcp->on_relay_change = [this](const std::string &) { refresh_reach(mono_now()); };
	tcp->event = [this](const std::string &k, const std::string &j) { if (event) event(k, j); };
	if (!o_.relay_offer.empty()) {
		relay_.reset(new RelayServer);
		std::string err;
		RelayServer::parse(o_.relay_offer, relay_->o, err);
		if (relay_->o.advert.empty() && !o_.pub.empty()) {   // the relay's port at the first public address given
			std::string h, pt;
			if (split_hostport(o_.pub.front(), h, pt)) relay_->o.advert = (h.find(':') != std::string::npos ? "[" + h + "]" : h) + ":" + relay_->o.port;
		}
		relay_->mycall = [this]() { return core_->mycall(); };
		relay_->log = [this](const std::string &l) { say(l); };
		relay_->event = [this](const std::string &k, const std::string &j) { if (event) event(k, j); };
		relay_->trust = &tcp->relay_trust;
		const std::string re = relay_->open();
		if (!re.empty()) return re;
		const std::string ke = tcp->ensure_key();
		if (!ke.empty()) return ke;
		tcp->relay_srv = relay_.get();
	}
	hub.learnt = [this](const std::string &peer) { return learnt(peer); };
	if (training::on()) {
		// training (docs/md/training.md): no radio link, no AX.25 or VARA modem (they key radios); the TCP adapter is
		// wrapped so that its links can be presented as simulated HF, VHF packet or VARA FM
		hub.have_core = false;
		if (!o_.agw.empty() || !o_.vara_modem.empty() || !o_.ardop_modem.empty() || !o_.scs_modem.empty() || !o_.kiss_modem.empty()) say("TRAINING: --agw, --vara-modem, --ardop-modem, --scs-modem and --kiss-modem are ignored (they drive radios); links are TCP, presented as simulated transports");
		o_.agw.clear();
		o_.vara_modem.clear();
		o_.ardop_modem.clear();
		o_.scs_modem.clear();
		o_.kiss_modem.clear();
		auto sim = std::make_unique<SimAdapter>(std::move(tcp), &hub.book);
		sim->log = [this](const std::string &l) { say(l); };
		sim_ = sim.get();
		hub.adapters.push_back(std::move(sim));
	} else hub.adapters.push_back(std::move(tcp));
	refresh_reach(mono_now());
	for (const std::string &s : o_.agw) {
		auto a = std::make_unique<AgwAdapter>();
		AgwAdapter::parse(s, *a);
		a->mycall = [this]() { return core_->mycall(); };
		a->log = [this](const std::string &l) { say(l); };
		a->book = &hub.book;
		hub.adapters.push_back(std::move(a));
	}
	for (const std::string &s : o_.vara_modem) {
		auto a = std::make_unique<VaraModemAdapter>();
		VaraModemAdapter::parse(s, *a);
		a->crypto_ack = [this]() { return modem_acked(); };
		a->mycall = [this]() { return core_->mycall(); };
		a->log = [this](const std::string &l) { say(l); };
		a->book = &hub.book;
		hub.adapters.push_back(std::move(a));
	}
	for (const std::string &s : o_.ardop_modem) {
		auto a = std::make_unique<ArdopModemAdapter>();
		ArdopModemAdapter::parse(s, *a);
		a->mycall = [this]() { return core_->mycall(); };
		a->log = [this](const std::string &l) { say(l); };
		a->book = &hub.book;
		hub.adapters.push_back(std::move(a));
	}
	for (const std::string &s : o_.scs_modem) {
		auto a = std::make_unique<ScsModemAdapter>();
		ScsModemAdapter::parse(s, *a);
		a->mycall = [this]() { return core_->mycall(); };
		a->log = [this](const std::string &l) { say(l); };
		a->book = &hub.book;
		hub.adapters.push_back(std::move(a));
	}
	for (const std::string &s : o_.kiss_modem) {
		auto a = std::make_unique<KissModemAdapter>();
		KissModemAdapter::parse(s, *a);
		a->mycall = [this]() { return core_->mycall(); };
		a->log = [this](const std::string &l) { say(l); };
		a->book = &hub.book;
		hub.adapters.push_back(std::move(a));
	}
	if (o_.book.empty()) {
		const char *x = SIGNUM_KNOB("XDG_CONFIG_HOME"), *h = SIGNUM_KNOB("HOME");
		o_.book = x && *x ? std::string(x) + "/signum/address-book" : std::string(h ? h : ".") + "/.config/signum/address-book";
	}
	hub.book.path = o_.book;
	const std::string be = hub.book.load();
	if (!be.empty()) say("address book: " + be);
	if (!hub.book.entries.empty()) say("address book " + hub.book.path + ": " + std::to_string(hub.book.entries.size()) + " way(s) to other stations");
	hub.stats_path = state_dir.empty() ? "" : state_dir + "/transport-stats";
	hub.load_stats();
	// beacons (beacon.hpp): the heard list in STATE/beacons.json, a scheduler for every modem that can beacon
	beacons.path = state_dir.empty() ? "" : state_dir + "/beacons.json";
	beacons.mycall = [this]() { return core_->mycall(); };
	beacons.log = [this](const std::string &l) { say(l); };
	beacons.emit = [this](const std::string &e, const std::string &j) { if (beacon_event) beacon_event(e, j); };
	beacons.sw = std::string("signum ") + SIGNUM_VERSION;
	beacons.load();
	beacons.attach(hub.adapters, mono_now());
	if (beacons.enabled) say("beacons on: every " + std::to_string(beacons.interval_min) + " min through " + std::to_string(std::count_if(hub.adapters.begin(), hub.adapters.end(), [](const std::unique_ptr<Adapter> &a) { return !a->beacon_medium().empty(); })) + " modem(s)");
	hub.use_modem = o_.use_modem;
	if (hub.use_modem != "auto") {
		const std::string w = hub.forced_why();
		say(w.empty() ? "--use-modem " + hub.use_modem + ": every outgoing chat and sync link goes over " + (hub.use_modem == "own" ? std::string("Signum's own modem") : hub.forced_adapter()->name()) : w);
	}
	// the switch over the external modems (docs/md/encryption.md "Over every modem: native or payload"): the core says
	// what it asks for, at each link (it can change at run time); crypto_link.hpp does the rest
	hub.mycall = [this]() { return core_->mycall(); };
	hub.log = [this](const std::string &l) { say(l); };
	hub.payload = [this](sc::PayloadPolicy &p) { return core_->payload_policy(p); };
	{
		sc::PayloadPolicy p;
		bool ext = false;
		for (auto &a : hub.adapters) ext = ext || external_modem(*a);
		if (ext && hub.policy(p) && p.need != sc::PayloadPolicy::NONE)
			say(p.need == sc::PayloadPolicy::REFUSE ? p.refuse_why
			    : std::string("links over the external modems: ") + (p.need == sc::PayloadPolicy::ENCRYPT ? "ENCRYPTED" : "identity checked (data in clear)") +
			          " by the modem itself where it can (wrol-xara), else by Signum's payload encryption; never in clear");
	}
	return "";
}

void Station::pump(double)
{
	// one clock for everything under the transports: mono_now(), as the links and adapters stamp their own times
	// (the caller's clock may start at zero with the program: mixing the two kept an AX.25 link "still ending" for ever)
	const double now = mono_now();
	hub.pump(now);
	beacons.pump(now);   // (after the modems: a beacon due goes out when its modem is idle)
	// (and at once when the station key is made: the first internet call or key request makes it)
	if (now - pub_t_ >= 600 || (!tk_said_ && now - pub_t_ >= 1 && ks_ && ks_->has_key())) refresh_reach(now);
	if (changed && now - last_t_ >= 1.0) {
		last_t_ = now;
		const std::string s = status_json();
		if (s != last_status_) { last_status_ = s; changed(s); }
	}
	panel_pump(now);   // the modems' front panels (station_panel.cpp)
}

std::string Station::status_json() const { return hub.status_json(); }

// The global IPv6 addresses (2000::/3) this machine has: what an internet listener on every address answers at.
static std::vector<std::string> global_v6() { return os::global_v6_addresses(); }

void Station::refresh_reach(double now)
{
	pub_t_ = now;
	std::vector<std::string> p = o_.pub;
	if (o_.pub_auto && tcp_)
		for (const auto &l : tcp_->listeners) {
			if (l.mode != SecureChannel::INTERNET || l.fd < 0) continue;
			const std::string rest = l.spec.substr(l.spec.find(':') + 1);
			const size_t c = rest.rfind(':');
			const std::string host = c == std::string::npos ? "" : rest.substr(0, c), port = c == std::string::npos ? rest : rest.substr(c + 1);
			if (!host.empty() && host != "::" && host != "[::]") continue;   // bound to one address: only what is configured
			for (const std::string &a : global_v6()) {
				const std::string x = "[" + a + "]:" + port;
				if (std::find(p.begin(), p.end(), x) == p.end() && p.size() < 8) p.push_back(x);
			}
		}
	pub_now_ = p;
	// the LAN addresses (class lan, reach.hpp): given by hand, then those our lan and internet listeners answer at
	// (bound to one address: that one, when it is a private one or the listener is lan; on every address: this
	// machine's private addresses, never loopback, which is no use to another machine)
	std::vector<std::string> lp = o_.lan;
	if (o_.lan_auto && tcp_ && !training::on()) {
		std::vector<std::string> mine;
		bool got = false;
		for (const auto &l : tcp_->listeners) {
			if (l.mode != SecureChannel::INTERNET || l.fd < 0 || l.cls == 'i') continue;
			const std::string port = std::to_string(l.bound);
			auto add = [&](const std::string &h) {
				const std::string x = (h.find(':') != std::string::npos ? "[" + h + "]" : h) + ":" + port;
				if (std::find(lp.begin(), lp.end(), x) == lp.end() && lp.size() < 8 && reach_addr_ok(x)) lp.push_back(x);
			};
			if (!l.host.empty() && l.host != "::" && l.host != "0.0.0.0") {
				if (l.cls == 'l' || host_is_lan(l.host)) add(l.host);
				continue;
			}
			if (!got) { mine = os::local_addresses(); got = true; }
			for (const std::string &h : mine) {
				if (h == "::1" || h.compare(0, 4, "127.") == 0 || h.compare(0, 5, "fe80:") == 0) continue;   // (link-local needs a zone: not callable from a record)
				if (host_is_lan(h)) add(h);
			}
		}
	}
	lan_now_ = lp;
	NodeReach r;
	if (ks_ && ks_->has_key()) { r.tk = hfsync::b64_encode(ks_->me().pub.data(), ks_->me().pub.size()); tk_said_ = true; }
	r.a = p;
	r.l = lp;
	if (relay_ && relay_->is_open()) r.ro = relay_->o.advert;
	if (tcp_ && !tcp_->registered().empty()) r.via.push_back(tcp_->registered());
	if (hub.reach.set_own(r)) say("this station's node record will say: reachable at " + (r.a.empty() ? std::string("no public address") : r.a.front() + (r.a.size() > 1 ? " (+" + std::to_string(r.a.size() - 1) + ")" : "")) +
	                              (r.l.empty() ? "" : "; on the LAN at " + r.l.front() + (r.l.size() > 1 ? " (+" + std::to_string(r.l.size() - 1) + ")" : "")) +
	                              (r.ro.empty() ? "" : "; relay at " + r.ro) + (r.via.empty() ? "" : "; through relay " + r.via.front()));
}

// The ways to `peer` its node record gives: its LAN addresses (class lan: docs/md/transports.md "Signum instances
// over a LAN, WAN or VPN"), its direct addresses, then each relay it is registered with (at the address that relay's
// own record gives). Only for a peer whose transport key is stored here, or for which a bootstrap (first contact,
// started by hand) is running: nothing else can link to it (the TCP trust rules: a record never makes a key trusted).
// A direct (internet) address is never a private one (learnt_addr_ok); a LAN address is called as the record gives it.
std::vector<Address> Station::learnt(const std::string &peer) const
{
	std::vector<Address> out;
	NodeReach r;
	const std::string b = base_call(peer), u = upper(peer);
	if (!ks_ || (!hub.reach.peer(u, r) && !hub.reach.peer(b, r))) return out;
	bool boot = false;
	if (tcp_) for (const auto &kv : tcp_->trust.bootstrap) boot = boot || ((kv.first == b || kv.first == u) && kv.second > mono_now());
	if (!ks_->peer(u) && !boot) return out;
	if (!training::on()) for (const std::string &a : r.l) out.push_back(Address{u, "lan", a, "", ""});
	for (const std::string &a : r.a) if (learnt_addr_ok(a)) out.push_back(Address{u, "internet", a, "", ""});
	for (const std::string &v : r.via) {
		NodeReach rr;
		if (hub.reach.peer(v, rr) && !rr.ro.empty() && learnt_addr_ok(rr.ro)) out.push_back(Address{u, "internet", "relay:" + v + "@" + rr.ro, "", ""});
	}
	return out;
}

bool Station::request(const std::string &type, const jsonm::Value &v, std::string &reply)
{
	auto ok = [&](const std::string &text, const std::string &more = "") { reply = "\"ok\":true,\"text\":" + jsonm::quote(text) + more; };
	auto bad = [&](const std::string &text) { reply = "\"ok\":false,\"text\":" + jsonm::quote(text); };
	if (type == "transport_state") { ok("", ",\"transport\":" + status_json()); return true; }
	// training mode's instructor controls (docs/md/training.md): this station dark, one simulated link down
	if (type == "training_status") {   // (the fields of the GUI's training state: dark, the links down)
		if (!sim_) return false;
		std::string d = "[";
		for (const std::string &p : sim_->down) d += (d.size() > 1 ? "," : "") + jsonm::quote(p);
		reply = std::string("\"dark\":") + (sim_->dark ? "true" : "false") + ",\"down\":" + d + "]";
		return true;
	}
	if (type == "training_dark" || type == "training_link") {
		if (!sim_) { bad("not a training station"); return true; }
		const bool on = v.get("on") ? v.get("on")->b : true;
		if (type == "training_dark") {
			sim_->dark = on;
			say(std::string("TRAINING: this station is ") + (on ? "dark: no call goes out and none is answered" : "back: calls go out and are answered again"));
			ok(on ? "dark" : "back");
			return true;
		}
		const std::string p = base_call(v.str("peer"));
		if (!sc::valid_call(p)) { bad("give the peer's call sign"); return true; }
		const bool up = v.get("up") ? v.get("up")->b : !on;
		if (up) sim_->down.erase(p); else sim_->down.insert(p);
		say("TRAINING: the simulated link to " + p + (up ? " is up again" : " is down"));
		ok(p + (up ? " up" : " down"));
		return true;
	}
	if (type == "transport_use_modem") {   // {"modem": "auto"|"own"|KIND[:WHERE]}: at once, this run (the settings file is startup_set's)
		const std::string m = v.str("modem");
		if (!Hub::use_modem_ok(m)) { bad("modem: auto, own, vara, ardop, kiss, agw, scs or tcp (KIND:WHERE for one of several)"); return true; }
		if (m == "own" && !hub.have_core) { bad("this station has no modem of its own"); return true; }
#ifdef SIGNUM_NO_MODEM
		if (m == "own") { bad("signum-comms has no modem of its own"); return true; }
#endif
		hub.use_modem = m;
		const std::string w = hub.forced_why();
		say("modem for outgoing links: " + m + (w.empty() ? "" : " (" + w + ")"));
		panel_layout_.clear();   // (the panel's "forced" now differs: sent again at once)
		panel_t_ = 0;
		ok(w.empty() ? "outgoing links go over " + (m == "auto" ? std::string("the modem the station picks") : m == "own" ? std::string("Signum's own modem") : hub.forced_adapter()->name()) : w,
		   ",\"transport\":" + status_json());
		return true;
	}
	if (type == "transport_reload") {
		const std::string e = hub.book.load();
		ok("address book " + hub.book.path + ": " + std::to_string(hub.book.entries.size()) + " entries" + (e.empty() ? "" : "; " + e), ",\"transport\":" + status_json());
		return true;
	}
	if (type == "transport_bootstrap") {
		const std::string call = upper(v.str("call"));
		if (!sc::valid_call(call) || !tcp_) { bad("give a call sign"); return true; }
		const double mins = v.num("minutes", 30);
		tcp_->trust.bootstrap[base_call(call)] = mono_now() + 60 * std::max(1.0, std::min(mins, 1440.0));
		ok("first contact with " + base_call(call) + " over TCP allowed for " + num(mins, 0) + " minutes (its key is stored, not verified, on the first link)");
		say("bootstrap for " + base_call(call) + " started by hand (" + num(mins, 0) + " min)");
		return true;
	}
	if (type == "transport_key") {
		if (!ks_) { bad("no key store"); return true; }
		if (tcp_) { const std::string e = tcp_->ensure_key(); if (!e.empty()) { bad(e); return true; } }
		ok(sc::fingerprint(ks_->me().pub), ",\"fingerprint\":" + jsonm::quote(sc::fingerprint(ks_->me().pub)) + ",\"block\":" + jsonm::quote(ks_->public_block(core_ ? core_->mycall() : "")));
		return true;
	}
	if (type == "transport_import") {
		if (!ks_) { bad("no key store"); return true; }
		std::string err;
		const auto bl = sc::parse_blocks(v.str("text"), &err);
		int n = 0;
		std::string msg;
		for (const auto &b : bl) {
			if (b.kind != "PUBLIC KEY") continue;
			const std::string call = upper(b.name.empty() ? v.str("call") : b.name);
			if (!sc::valid_call(call)) { msg += "a key block with no call sign; "; continue; }
			const sc::Peer *p = ks_->peer_exact(call);   // (N0GQ-2's own key beside N0GQ's: another node of the call)
			if (p && p->pub != b.key) { msg += call + ": a different key is stored (" + sc::fingerprint(p->pub) + "): not replaced; "; continue; }
			if (p) { msg += call + ": already stored; "; continue; }
			const std::string e = ks_->add_peer(call, b.key, false);
			if (!e.empty()) { msg += call + ": " + e + "; "; continue; }
			msg += call + ": stored (" + sc::fingerprint(b.key) + "), not verified; ";
			n++;
		}
		if (bl.empty()) { bad(err.empty() ? "no key block found" : err); return true; }
		ok(msg, ",\"stored\":" + std::to_string(n));
		return true;
	}
	if (type == "transport_modem_crypto") {   // wrol-xara's encryption: status, keys, mode, relayed to the modem
		VaraModemAdapter *m = nullptr;
		int n = 0;
		const std::string want = v.str("modem");
		for (auto &ad : hub.adapters) {
			auto *x = dynamic_cast<VaraModemAdapter *>(ad.get());
			if (!x) continue;
			if (!want.empty() ? x->name() == want || x->where() == want : x->modem_crypto().ext) { if (!m) m = x; n++; }
		}
		if (!m) { bad(want.empty() ? "no wrol-xara modem (one that answers WROL) is connected" : "no VARA-protocol modem " + want); return true; }
		if (n > 1 && want.empty()) { bad("more than one wrol-xara modem: give \"modem\" (its name, e.g. vara-hf 127.0.0.1:8300)"); return true; }
		const std::string action = v.str("action", "status");
		const bool ack = v.str("ack") == crypto_ack_word();
		if (action == "mode" && v.str("mode") != "off") {
			if (!ack) { bad("turning the modem's encryption on needs \"ack\":\"NOT-AMATEUR\". ENCRYPTION IS ILLEGAL ON THE AMATEUR RADIO BANDS: only where it is lawful"); return true; }
			if (!modem_ack_rt_ && !o_.modem_ack) say("the NOT-AMATEUR acknowledgement for an external modem's encryption was given through the API (this run)");
			modem_ack_rt_ = true;
		}
		const bool verified = v.get("verified") ? v.get("verified")->b : false;
		const std::string e = m->crypto_request(action, v.str("call"), v.str("fingerprint"), verified, v.str("mode"), ack);
		if (!e.empty()) { bad(e); return true; }
		if (action != "status" && action != "peers" && action != "peer") say("relayed to the wrol-xara modem at " + m->where() + ": " + m->modem_crypto().last_cmd);
		ok("sent to the modem: " + m->modem_crypto().last_cmd + " (its answer follows in the transport state)", ",\"modem\":" + jsonm::quote(m->name()) + ",\"crypto\":" + m->modem_crypto().json());
		return true;
	}
	if (type == "transport_verify") {
		if (!ks_) { bad("no key store"); return true; }
		const std::string call = upper(v.str("call"));
		const sc::Peer *p = ks_->peer(call);
		if (!p) { bad("no key stored for " + call); return true; }
		std::string want, have = sc::fingerprint(p->pub);
		for (char c : v.str("fingerprint")) if (!std::isspace((unsigned char)c)) want += char(std::toupper((unsigned char)c));
		std::string hv;
		for (char c : have) if (c != ' ') hv += c;
		if (want.size() < 8 || hv.compare(0, want.size(), want) != 0) { bad("the fingerprint does not match the key stored for " + call + " (" + have + ")"); return true; }
		const sc::Key32 k = p->pub;
		const std::string e = ks_->verify_peer(call, true, &k);
		if (!e.empty()) { bad(e); return true; }
		ok(call + ": key " + have + " marked verified");
		return true;
	}
	return false;
}

}  // namespace signum::transport
