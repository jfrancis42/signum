// vara_modem.cpp: VARA FM / VARA HF as client transports (vara_modem.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "vara_modem.hpp"
#include "../app_events.hpp"
#include <ctime>

#include <fcntl.h>
#include "os_compat.hpp"
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace signum::transport {

// ---- the command port's lines -------------------------------------------------------------------------------
std::vector<std::string> VaraLineSplitter::feed(const char *p, size_t n)
{
	std::vector<std::string> out;
	for (size_t i = 0; i < n; i++) {
		const char c = p[i];
		if (c == '\r' || c == '\n') {
			if (!buf_.empty()) out.push_back(buf_);
			buf_.clear();
		} else if (buf_.size() < 4096) {
			buf_ += c;
		}   // (a line longer than that is not the modem's: its tail is dropped)
	}
	return out;
}

VaraEvent VaraEvent::parse(const std::string &line)
{
	VaraEvent e;
	e.text = line;
	std::vector<std::string> w;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && std::isspace((unsigned char)line[i])) i++;
		size_t j = i;
		while (j < line.size() && !std::isspace((unsigned char)line[j])) j++;
		if (j > i) w.push_back(line.substr(i, j - i));
		i = j;
	}
	if (w.empty()) return e;
	const std::string k = upper(w[0]);
	auto onoff = [&](bool &on) { on = w.size() > 1 && upper(w[1]) == "ON"; return w.size() > 1 && (upper(w[1]) == "ON" || upper(w[1]) == "OFF"); };
	if (k == "OK") e.kind = OK;
	else if (k == "WRONG") e.kind = WRONG;
	else if (k == "PENDING") e.kind = PENDING;
	else if (k == "CANCELPENDING") e.kind = CANCELPENDING;
	else if (k == "DISCONNECTED") e.kind = DISCONNECTED;
	else if (k == "IAMALIVE") e.kind = IAMALIVE;
	else if (k == "CONNECTED") {
		if (w.size() >= 3) { e.kind = CONNECTED; e.a = upper(w[1]); e.b = upper(w[2]); if (w.size() > 3) e.bw = std::atoi(w[3].c_str()); }
		else e.kind = OTHER;
	}
	else if (k == "BUFFER") { if (w.size() >= 2 && std::isdigit((unsigned char)w[1][0])) { e.kind = BUFFER; e.n = std::atol(w[1].c_str()); } else e.kind = OTHER; }
	else if (k == "BITRATE") {
		// BITRATE (9)  922 bps TX | RX (wrol-xara and XARA say the direction; a modem that does not is taken for TX)
		long bps = -1;
		for (size_t q = 1; q + 1 < w.size() && bps < 0; q++) if (upper(w[q + 1]) == "BPS" && std::isdigit((unsigned char)w[q][0])) bps = std::atol(w[q].c_str());
		if (bps >= 0) { e.kind = VaraEvent::BITRATE; e.n = bps; e.on = upper(w.back()) != "RX"; }
		else e.kind = OTHER;
	}
	else if (k == "PTT") e.kind = onoff(e.on) ? PTT : OTHER;
	else if (k == "BUSY") e.kind = onoff(e.on) ? BUSY : OTHER;
	else if (k == "REGISTERED") { e.kind = REGISTERED; e.text = w.size() > 1 ? w[1] : ""; }
	else if (k == "LINK" && w.size() > 1 && upper(w[1]) == "REGISTERED") e.kind = LINK_REGISTERED;
	else if (k == "LINK" && w.size() > 1 && upper(w[1]) == "UNREGISTERED") e.kind = LINK_UNREGISTERED;
	else if (k == "MISSING" && w.size() > 1 && upper(w[1]) == "SOUNDCARD") e.kind = MISSING_SOUNDCARD;
	else if (k == "VARA" || k == "VERSION") e.kind = VERSION;
	else if ((k == "ENCRYPTED" || k == "UNENCRYPTED") && w.size() > 1 && upper(w[1]) == "LINK") e.kind = k == "ENCRYPTED" ? ENCRYPTED_LINK : UNENCRYPTED_LINK;
	else if (k == "WROL" && w.size() >= 2) { e.kind = WROL; e.words.assign(w.begin() + 1, w.end()); }
	else if (k == "CRYPTO" && w.size() >= 2) {
		// wrol-xara: CRYPTO SUB [WORD ...] [key=value ...] [why=the rest of the line]
		e.kind = CRYPTO;
		e.sub = upper(w[1]);
		std::string rest = line;
		const size_t wy = rest.find(" why=");
		if (wy != std::string::npos) { e.kv["why"] = rest.substr(wy + 5); rest.erase(wy); }
		size_t n = 0;
		for (size_t p = 0, q; p <= rest.size(); p = q + 1) {
			q = rest.find(' ', p);
			if (q == std::string::npos) q = rest.size();
			const std::string t = rest.substr(p, q - p);
			if (t.empty()) continue;
			if (n++ < 2) continue;                               // CRYPTO, SUB
			const size_t eq = t.find('=');
			if (eq != std::string::npos && eq > 0) e.kv[t.substr(0, eq)] = t.substr(eq + 1) == "-" ? "" : t.substr(eq + 1);
			else e.words.push_back(t);
		}
	}
	else e.kind = OTHER;
	return e;
}

std::string group4(const std::string &hex)
{
	std::string o;
	for (size_t i = 0; i < hex.size(); i++) { if (i && i % 4 == 0) o += ' '; o += hex[i]; }
	return o;
}

std::string ModemCrypto::json() const
{
	auto q = [](const std::string &v) { return jsonm::quote(v); };
	std::string pj;
	for (const auto &kv : peers) pj += (pj.empty() ? "" : ",") + q(kv.first) + ":" + kv.second;
	return "{\"software\":" + q(software) + ",\"version\":" + std::to_string(version) + ",\"mode\":" + q(mode) + ",\"trust\":" + q(trust) +
	       ",\"wait_s\":" + std::to_string(wait) + ",\"can_change\":" + (can_change ? "true" : "false") + ",\"fingerprint\":" + q(group4(fp)) +
	       ",\"state\":" + q(state) + ",\"peer\":" + q(peer) + ",\"method\":" + q(method) + ",\"protocol\":" + q(protocol) +
	       ",\"sas\":" + q(group4(sas)) + ",\"peer_fingerprint\":" + q(group4(peer_fp)) + ",\"peer_verified\":" + (verified ? "true" : "false") +
	       ",\"reason\":" + q(why) + ",\"changed_key\":" + (changed_peer.empty() ? std::string("null") : "{\"call\":" + q(changed_peer) + ",\"stored\":" + q(group4(changed_stored)) +
	       ",\"presented\":" + q(group4(changed_presented)) + "}") + ",\"last_command\":" + q(last_cmd) + ",\"last_reply\":" + q(last_reply) +
	       ",\"handshake_s\":" + (t_hs > 0 && t_secure >= t_hs ? num(t_secure - t_hs, 1) : std::string("null")) + ",\"peers\":{" + pj + "}}";
}

// ---- the modems we know ----------------------------------------------------------------------------------------
// One line per modem; the first line whose needle is in the VERSION reply (upper case) wins, so specific names come first.
// What each says to VERSION (checked against the sources and on the loopback, docs/md/transports.md):
//   Mercury   "VARA version 4.9.0 registered" then "VERSION MERCURY HF v4.9.0 (Mercury ...)"
//   XARA      "VERSION VARA HF v4.9.0" or "VERSION VARA FM v4.4.0"      (the same words as VARA's own)
//   Aether    "VERSION Aether HF 0.3.0-beta.30" / "VERSION Aether FM ..."  (no BW commands on FM)
//   Data2G    "VERSION Data2G 1.0.0"
static const VaraQuirk kVaraQuirks[] = {
	// id           needle        band bw     prior B/s  flags
	{"mercury",     "MERCURY",      1, true,   0,        VQ_NONE},
	{"ion-hf",      "IONHF",        1, true,   0,        VQ_NONE},
	{"vardefm",     "VARDEFM",      0, false,  0,        VQ_NONE},
	{"freedata",    "FREEDATA",    -1, false,  0,        VQ_UNUSABLE},  // its data port appends CR and strips whitespace (0.17.8, 0.18.2)
	{"aether-fm",   "AETHER FM",    0, false,  0,        VQ_NONE},
	{"aether-hf",   "AETHER HF",    1, true,   0,        VQ_NONE},
	{"data2g",      "DATA2G",      -1, true,   0,        VQ_NONE},
	// wrol-xara says VARA's words to VERSION (for Pat); it is told from XARA and VARA by its answer to WROL, which they
	// refuse (WRONG): the identity is then "VERSION VARA HF v4.9.0 | WROL 1 wrol-xara 0.1.2 crypto"
	{"wrol-xara-fm", "WROL-XARA&VARA FM", 0, false, 0,       VQ_WROL | VQ_RATE_WINDOW},
	{"wrol-xara-hf", "WROL-XARA&VARA HF", 1, true,  0,       VQ_WROL | VQ_RATE_WINDOW},
	{"vara-fm",     "VARA FM",      0, false,  0,        VQ_ASK_WROL | VQ_RATE_WINDOW},
	{"vara-hf",     "VARA HF",      1, true,   0,        VQ_ASK_WROL | VQ_RATE_WINDOW},
};

const VaraQuirk *vara_identify(const std::string &text)
{
	const std::string t = upper(text);
	for (const VaraQuirk &q : kVaraQuirks) {
		const std::string n = q.needle;
		bool all = true;
		for (size_t p = 0, a; p <= n.size() && all; p = a + 1) {
			a = n.find('&', p);
			if (a == std::string::npos) a = n.size();
			if (t.find(n.substr(p, a - p)) == std::string::npos) all = false;
		}
		if (all) return &q;
	}
	return nullptr;
}

// ---- the link -------------------------------------------------------------------------------------------------
Link::View VaraLink::view() const
{
	View v;
	v.state = st_;
	v.caller = caller_;
	v.remote = station_.empty() ? far_ : station_;
	v.tx_pending = st_ == State::STANDBY ? 0 : waiting_.size() + (a_ ? a_->outstanding() : 0);
	return v;
}

Info VaraLink::info() const
{
	Info i;
	i.transport = a_ ? a_->kind() : "vara";
	if (a_ && a_->hf) i.detail = std::to_string(bw_ ? bw_ : a_->bw) + " Hz";
	else i.detail = "FM";
	i.channel = far_ + " via " + (a_ ? a_->where() : std::string("?"));
	i.rf = true;
	if (!mode_.empty()) {   // wrol-xara's own encryption, between the two modems (never Signum's)
		i.modem_crypto = mode_;
		i.encrypted = secure_;
		i.authenticated = secure_;           // the Noise handshake proved the far modem's station key (verified or not: `verified`)
		i.verified = secure_ && verified_;
		i.pq = secure_ && pq_;
		i.peer_key = group4(peer_fp_);
		i.sas = group4(sas_);
		i.crypto_state = secure_ ? "secure" : gated_ ? "handshake" : st_ == State::STANDBY && !why_.empty() ? "failed" : "none";
	}
	return i;
}

void VaraLink::ended(const std::string &why)
{
	if (st_ == State::STANDBY) return;
	why_ = why;
	st_ = State::STANDBY;
	if (a_ && a_->log) a_->log(std::string(a_->hf ? "VARA HF link " : "VARA FM link ") + (caller_ ? "to " : "from ") + far_ + " ended" + (why.empty() ? "" : ": " + why));
}

void VaraLink::disconnect()
{
	if (st_ == State::STANDBY) return;
	if (st_ == State::CALLING) { abort(); return; }
	if (!want_close_) { want_close_ = true; t_close_ = mono_now(); }   // DISCONNECT once the modem has sent everything (move_data)
}

void VaraLink::abort()
{
	if (st_ == State::STANDBY) return;
	const bool calling = st_ == State::CALLING;
	waiting_.clear();
	want_close_ = true;
	if (a_ && a_->link_.get() == this) {
		if (a_->cmd_.fd >= 0) a_->send_cmd("ABORT");
		a_->link_.reset();
		a_->ending_until_ = mono_now() + 10;   // the modem confirms with DISCONNECTED; until then it takes no new call
		a_->buffer_ = 0;
		a_->unconf_ = 0;
		a_->tx_bps_ = 0;
		a_->dat_.out.clear();
	}
	ended(calling ? "the call was stopped" : "aborted");
}

// ---- the adapter ---------------------------------------------------------------------------------------------
VaraModemAdapter::~VaraModemAdapter()
{
	if (cmd_.fd >= 0 && link_ && link_->st_ != State::STANDBY) {
		const std::string c = "ABORT\r";
		const ssize_t n = os::send(cmd_.fd, c.data(), c.size(), MSG_NOSIGNAL);
		(void)n;
	}
	close_sockets();
	if (k_.fd >= 0) os::close(k_.fd);
}

std::string VaraModemAdapter::parse(const std::string &spec, VaraModemAdapter &a)
{
	std::vector<std::string> parts;
	size_t i = 0;
	while (i <= spec.size()) {
		size_t j = spec.find(',', i);
		if (j == std::string::npos) j = spec.size();
		parts.push_back(spec.substr(i, j - i));
		i = j + 1;
	}
	const std::string hp = parts.empty() ? "" : parts[0];
	if (!hp.empty()) {
		const size_t c = hp.rfind(':');
		if (c != std::string::npos) { a.host = hp.substr(0, c); a.port = hp.substr(c + 1); }
		else if (hp.find_first_not_of("0123456789") == std::string::npos) a.port = hp;
		else a.host = hp;
		if (a.host.empty()) a.host = "127.0.0.1";
	}
	bool bw_given = false;
	for (size_t k = 1; k < parts.size(); k++) {
		const std::string &p = parts[k];
		const size_t e = p.find('=');
		const std::string key = p.substr(0, e), v = e == std::string::npos ? "" : p.substr(e + 1);
		if (key == "modem") {
			if (v == "hf") { a.hf = true; a.band_given = true; }
			else if (v == "fm") { a.hf = false; a.band_given = true; }
			else if (v == "auto") a.band_given = false;
			else return "--vara-modem: modem=auto, modem=fm or modem=hf (the modem says which; VARA FM or VARA HF), not \"" + v + "\"";
		}
		else if (key == "bw") {
			a.bw = std::atoi(v.c_str());
			bw_given = true;
			if (a.bw != 500 && a.bw != 2300 && a.bw != 2750) return "--vara-modem: bw=500, 2300 or 2750 (the HF modem's bandwidths), not \"" + v + "\"";
		}
		else if (key == "call") {
			bool ok = v.size() >= 3 && v.size() <= 12;
			for (char c : v) if (!std::isalnum((unsigned char)c) && c != '-' && c != '/') ok = false;
			if (!ok) return "--vara-modem: call=" + v + " is not a call sign";
			a.vara_call = upper(v);
		}
		else if (key == "crypto") {
			if (v != "off" && v != "aes" && v != "pqc") return "--vara-modem: crypto=off, aes or pqc (wrol-xara's encryption, set in the modem), not \"" + v + "\"";
			a.crypto = v;
		}
		else if (key == "require_crypto") {
			if (v.empty() || v == "on" || v == "yes") a.require_crypto = true;
			else if (v == "off" || v == "no") a.require_crypto = false;
			else return "--vara-modem: require_crypto or require_crypto=on|off, not \"" + v + "\"";
		}
		else if (key == "window") {
			a.window = size_t(std::atoi(v.c_str()));
			a.window_given = true;
			if (a.window < 256 || a.window > 65536) return "--vara-modem: window is 256-65536 bytes";
		}
		else if (key == "kiss") {   // the modem's KISS port (beacons): PORT, or HOST:PORT
			const size_t c = v.rfind(':');
			a.kiss_host = c == std::string::npos ? std::string() : v.substr(0, c);
			a.kiss_port = c == std::string::npos ? v : v.substr(c + 1);
			const int kp = std::atoi(a.kiss_port.c_str());
			if (a.kiss_port.empty() || a.kiss_port.find_first_not_of("0123456789") != std::string::npos || kp <= 0 || kp > 65535)
				return "--vara-modem: kiss=PORT or kiss=HOST:PORT, the modem's KISS port (VARA FM, XARA: 8100)";
		}
		else if (key == "freq") {
			a.freq_khz = std::atof(v.c_str());
			if (!(a.freq_khz > 0 && a.freq_khz < 1e8)) return "--vara-modem: freq is the radio's frequency in kHz (e.g. 145050)";
		}
		else return "--vara-modem: unknown setting " + key + " (modem, bw, call, window, crypto, require_crypto, kiss, freq)";
	}
	if (!a.kiss_port.empty() && a.band_given && a.hf) return "--vara-modem: kiss= (beacons) is for an FM modem: beacons are VHF/UHF only, not HF";
	if (bw_given && a.band_given && !a.hf) return "--vara-modem: bw= is for modem=hf (VARA FM has no bandwidth command)";
	const int pn = std::atoi(a.port.c_str());
	if (a.port.find_first_not_of("0123456789") != std::string::npos || pn <= 0 || pn > 65534) return "--vara-modem " + spec + ": the command port is 1-65534 (the data port is the next one)";
	return "";
}

std::string VaraModemAdapter::own_server_clash(int own_port, const std::string &own_bind) const
{
	if (own_port <= 0) return "";
	char hn[256] = "";
	::gethostname(hn, sizeof hn - 1);
	const std::string h = upper(host);
	const bool local = h == "127.0.0.1" || h == "LOCALHOST" || h == "::1" || h == "0.0.0.0" || h == "::" || h == upper(own_bind) || (hn[0] && h == upper(hn)) ||
	                   h.compare(0, 4, "127.") == 0;
	if (!local) return "";
	const int p = std::atoi(port.c_str());
	if (p != own_port && p != own_port + 1 && p + 1 != own_port) return "";
	return "--vara-modem " + where() + " is this station's own --vara server (commands on " + std::to_string(own_port) + ", data on " +
	       std::to_string(own_port + 1) + "). --vara is the interface for Pat and Winlink Express to drive Signum; --vara-modem is the opposite "
	       "direction, Signum driving an external VARA modem, and needs that modem's own ports (or move one of the two)";
}

std::string VaraModemAdapter::wire_call() const { return upper(vara_call.empty() ? (mycall ? mycall() : std::string()) : vara_call); }

bool VaraModemAdapter::reaches(const std::string &k, const std::string &addr) const
{
	if (!kind_ok(k)) return false;
	const size_t at = addr.find('@');
	if (at == std::string::npos) return true;
	const std::string w = addr.substr(at + 1);
	return w == where() || (w == "localhost:" + port && (host == "127.0.0.1" || host == "localhost"));
}

static bool connect_one(const std::string &host, const std::string &port, int &fd, bool &connecting, std::string &err)
{
	if (signum::training::no_radio("a VARA modem (--vara-modem)")) { err = "training: no radio"; return false; }
	addrinfo hints{}, *res = nullptr;
	hints.ai_socktype = SOCK_STREAM;
	if (os::getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) { err = "cannot look up " + host; return false; }
	const int s = os::socket(res->ai_family, res->ai_socktype | SOCK_CLOEXEC, res->ai_protocol);
	if (s < 0) { os::freeaddrinfo(res); err = "no socket"; return false; }
	os::fcntl(s, F_SETFL, os::fcntl(s, F_GETFL) | O_NONBLOCK);
	const int one = 1;
	os::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	const int r = os::connect(s, res->ai_addr, res->ai_addrlen);
	os::freeaddrinfo(res);
	if (r != 0 && errno != EINPROGRESS) { err = host + ":" + port + ": " + std::strerror(errno); os::close(s); return false; }
	fd = s;
	connecting = true;
	return true;
}

bool VaraModemAdapter::open_sockets(double now)
{
	next_try_ = now + 5;
	std::string e;
	const std::string dport = std::to_string(std::atoi(port.c_str()) + 1);
	if (!connect_one(host, port, cmd_.fd, cmd_.connecting, e) || !connect_one(host, dport, dat_.fd, dat_.connecting, e)) {
		err_ = "cannot connect to the " + kind() + " modem " + where() + ": " + e;
		close_sockets();
		return false;
	}
	t_conn_ = now;
	return true;
}

void VaraModemAdapter::close_sockets()
{
	for (Sock *s : {&cmd_, &dat_}) {
		if (s->fd >= 0) os::close(s->fd);
		s->fd = -1;
		s->connecting = false;
		s->out.clear();
	}
}

void VaraModemAdapter::lost(const std::string &why)
{
	close_sockets();
	up_ = false;
	if (err_ != why && log) log(kind() + " modem " + where() + ": " + why);
	err_ = why;
	split_ = VaraLineSplitter();
	early_.clear();
	buffer_ = 0;
	unconf_ = 0;
	tx_bps_ = 0;
	ending_until_ = 0;
	ident_done_ = false;
	wrol_asked_ = false;
	mc_ = ModemCrypto();   // (wrol-xara drops a host's settings when the host goes: they are set again on the next connection)
	mode_sent_.clear();
	busy_ = ptt_ = false;
	if (link_) { auto l = link_; link_.reset(); l->ended("the connection to the VARA modem was lost"); }
	for (auto &in : incoming_) if (in->view().state != State::STANDBY) static_cast<VaraLink *>(in.get())->ended("the connection to the VARA modem was lost");
	incoming_.clear();
}

void VaraModemAdapter::finish_ident(double now)
{
	if (ident_done_) return;
	ident_done_ = true;
	quirk_ = vara_identify(identity_);
	if (quirk_ && !band_given && quirk_->band >= 0) hf = quirk_->band == 1;
	(void)now;
	if (quirk_ && (quirk_->flags & VQ_WROL) && mc_.ext) send_cmd("CRYPTO STATUS");   // its encryption: mode, this station's key, the last link
	if (log) log(std::string("the modem at ") + where() + (identity_.empty() ? " did not answer VERSION" : " says \"" + identity_ + "\"") +
	             (quirk_ ? std::string(": known as ") + quirk_->id : std::string(": not in the table of known modems, taken as ") + (hf ? "an HF" : "an FM") + " VARA modem") +
	             ", " + (hf ? "HF" : "FM") + (band_given ? " (as set)" : "") +
	             (quirk_ && (quirk_->flags & VQ_UNUSABLE) ? std::string("; it is known not to carry a byte stream intact, so it is never called") : std::string()));
}

void VaraModemAdapter::configure()
{
	if (!up_ || !ident_done_) return;
	const std::string wc = wire_call();
	if (!wc.empty() && wc != mycall_sent_ && !link_) { send_cmd("MYCALL " + wc); mycall_sent_ = wc; }
	// wrol-xara: the mode for incoming calls (crypto=), set between links; a call with its own mode sets it in call()
	const std::string inc = incoming_mode();   // (crypto=, or the station's switch: native encryption)
	if (mc_.ext && !link_ && !mc_.mode.empty() && !inc.empty() && inc != mc_.mode && inc != mode_sent_) set_mode(inc);
	if (hf && (!quirk_ || quirk_->bw) && bw_sent_ != bw && !link_) { send_cmd("BW" + std::to_string(bw)); bw_sent_ = bw; }
	const int want = want_listen_ && !mycall_sent_.empty() ? 1 : 0;
	if (want != listen_sent_ && !mycall_sent_.empty()) { send_cmd(want ? "LISTEN ON" : "LISTEN OFF"); listen_sent_ = want; }
}

bool VaraModemAdapter::flush(Sock &s)
{
	while (!s.out.empty()) {
		const ssize_t n = os::send(s.fd, s.out.data(), s.out.size(), MSG_NOSIGNAL);
		if (n > 0) { s.out.erase(0, size_t(n)); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
		lost(std::string("connection: ") + std::strerror(errno));
		return false;
	}
	return true;
}

// ---- the KISS port (beacons) ------------------------------------------------------------------------------------------
void VaraModemAdapter::kiss_lost(const std::string &why, double now)
{
	if (k_.fd >= 0) os::close(k_.fd);
	k_.fd = -1;
	k_.connecting = false;
	k_.out.clear();
	k_dec_.reset();
	k_next_ = now + 5;
	if (k_err_ != why && log) log(kind() + " modem " + where() + ", KISS port: " + why);
	k_err_ = why;
}

void VaraModemAdapter::kiss_pump(double now)
{
	if (kiss_port.empty()) return;
	const std::string kh = kiss_host.empty() ? host : kiss_host;
	if (k_.fd < 0) {
		if (now < k_next_) return;
		k_next_ = now + 5;
		std::string e;
		if (!connect_one(kh, kiss_port, k_.fd, k_.connecting, e)) { if (k_err_ != e && log) log(kind() + " modem " + where() + ", KISS port: " + e); k_err_ = e; return; }
		k_t_conn_ = now;
	}
	if (k_.connecting) {
		pollfd p{k_.fd, POLLOUT, 0};
		if (os::poll(&p, 1, 0) != 1) { if (now - k_t_conn_ > 10) kiss_lost("no answer from " + kh + ":" + kiss_port, now); return; }
		int e = 0;
		socklen_t el = sizeof e;
		if (os::getsockopt(k_.fd, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0) { kiss_lost("cannot connect to " + kh + ":" + kiss_port + ": " + std::strerror(e), now); return; }
		k_.connecting = false;
		k_err_.clear();
		if (log) log("connected to the KISS port " + kh + ":" + kiss_port + " of the modem " + where() + " (beacons)");
	}
	char buf[8192];
	for (int k = 0; k < 8; k++) {
		const ssize_t n = os::recv(k_.fd, buf, sizeof buf, 0);
		if (n > 0) {
			for (const kiss::Decoder::Frame &f : k_dec_.feed(buf, size_t(n))) {
				if ((f.type & 0x0F) != kiss::DATA) continue;
				k_in_++;
				k_heard_ = now;
				UiFrame u;
				if (on_ui && kiss::ax25_parse(f.data, u.dst, u.src, u.info)) on_ui(u);
			}
			continue;
		}
		if (n == 0) { kiss_lost("the modem closed its KISS port", now); return; }
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		kiss_lost(std::string("KISS port: ") + std::strerror(errno), now);
		return;
	}
	while (!k_.out.empty()) {
		const ssize_t n = os::send(k_.fd, k_.out.data(), k_.out.size(), MSG_NOSIGNAL);
		if (n > 0) { k_.out.erase(0, size_t(n)); continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
		kiss_lost(std::string("KISS port: ") + std::strerror(errno), now);
		return;
	}
}

bool VaraModemAdapter::beacon_idle(double now, std::string &why) const
{
	if (kiss_port.empty()) { why = "no KISS port (kiss= on --vara-modem)"; return false; }
	if (!up_ || !ident_done_) { why = "the modem " + where() + " is not connected"; return false; }
	if (hf) { why = "an HF modem: beacons are VHF/UHF only (VARA FM, XARA FM)"; return false; }
	if (k_.fd < 0 || k_.connecting) { why = "the modem's KISS port is not connected" + (k_err_.empty() ? std::string() : ": " + k_err_); return false; }
	if (link_) { why = "a link is up through the modem"; return false; }
	if (busy_) { why = "the modem says the channel is busy"; return false; }
	if (ptt_) { why = "the modem is transmitting"; return false; }
	if (buffer_ > 0 || !k_.out.empty()) { why = "the modem still has data to send"; return false; }
	if (k_heard_ > 0 && now - k_heard_ < 3) { why = "a frame was heard less than 3 s ago"; return false; }
	if (k_sent_ > 0 && now - k_sent_ < 3) { why = "our own frame went out less than 3 s ago"; return false; }
	return true;
}

bool VaraModemAdapter::send_beacon(const std::string &dst, const std::string &info, std::string &err)
{
	if (k_.fd < 0 || k_.connecting) { err = "the modem's KISS port is not connected"; return false; }
	const std::string f = kiss::ax25_ui(dst, beacon_call(), info);
	if (f.empty()) { err = "the modem's call " + wire_call() + " is not an AX.25 call (1-6 letters and digits, an SSID 0-15)"; return false; }
	k_.out += kiss::encode_data(f);
	k_out_++;
	k_sent_ = mono_now();
	return true;
}

void VaraModemAdapter::pump(double now)
{
	kiss_pump(now);   // (the KISS port, when kiss= is given: beacons)
	if (cmd_.fd < 0) { if (now < next_try_) return; if (!open_sockets(now)) return; }
	if (!up_) {
		for (Sock *s : {&cmd_, &dat_}) {
			if (!s->connecting) continue;
			pollfd p{s->fd, POLLOUT, 0};
			if (os::poll(&p, 1, 0) != 1) continue;
			int e = 0;
			socklen_t el = sizeof e;
			if (os::getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0) { lost("cannot connect to the " + kind() + " modem " + where() + ": " + std::strerror(e)); return; }
			s->connecting = false;
		}
		if (cmd_.connecting || dat_.connecting) { if (now - t_conn_ > 10) lost("no answer from the " + kind() + " modem " + where()); return; }
		up_ = true;
		err_.clear();
		mycall_sent_.clear();
		listen_sent_ = -1;
		bw_sent_ = 0;
		identity_.clear();
		quirk_ = nullptr;
		ident_done_ = false;
		wrol_asked_ = false;
		mc_ = ModemCrypto();
		mode_sent_.clear();
		t_ident_ = now;
		send_cmd("VERSION");   // every modem of the table answers it; the answer decides what is sent next (finish_ident)
		if (log) log("connected to the " + kind() + " modem " + where() + " as " + wire_call() + (hf ? " (BW" + std::to_string(bw) + ")" : ""));
	}
	char buf[16384];
	for (int k = 0; k < 8; k++) {
		const ssize_t n = os::recv(cmd_.fd, buf, sizeof buf, 0);
		if (n > 0) {
			for (const std::string &l : split_.feed(buf, size_t(n))) {
				if (panel_line(l, now)) continue;   // (the front panel's own SN question answered: modem_panel.cpp)
				on_event(VaraEvent::parse(l), now);
				if (!up_) return;
			}
			continue;
		}
		if (n == 0) { lost("the modem closed its command connection"); return; }
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		lost(std::string("command connection: ") + std::strerror(errno));
		return;
	}
	for (int k = 0; k < 8; k++) {
		const ssize_t n = os::recv(dat_.fd, buf, sizeof buf, 0);
		if (n > 0) {
			if (link_ && link_->st_ == State::CONNECTED) { link_->rx_.append(buf, size_t(n)); link_->nrx_ += n; }
			else if (ending_until_ <= now) { early_.append(buf, size_t(n)); early_t_ = now; }   // (before CONNECTED: two sockets, no order between them)
			if (early_.size() > 65536) early_.erase(0, early_.size() - 65536);
			continue;
		}
		if (n == 0) { lost("the modem closed its data connection"); return; }
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
		lost(std::string("data connection: ") + std::strerror(errno));
		return;
	}
	if (!early_.empty() && now - early_t_ > 5) early_.clear();
	if (!ident_done_ && now - t_ident_ > 2) finish_ident(now);   // a modem that does not answer VERSION (or WROL): taken as set
	panel_pump(now);   // (the front panel: an SN question to a modem that reports it only when asked, modem_panel.cpp)
	configure();
	move_data(now);
	if (!flush(cmd_)) return;
	flush(dat_);
}

void VaraModemAdapter::on_event(const VaraEvent &e, double now)
{
	switch (e.kind) {
	case VaraEvent::BUFFER:
		buffer_ = e.n;
		last_report_ = now;
		if (now - last_write_ >= 0.3 && dat_.out.empty()) unconf_ = 0;   // reported well after our last write: it counts all of it
		return;
	case VaraEvent::BITRATE: if (e.on) tx_bps_ = double(e.n); return;
	case VaraEvent::BUSY: busy_ = e.on; return;
	case VaraEvent::PTT: ptt_ = e.on; return;
	case VaraEvent::IAMALIVE: t_alive_ = now; return;
	case VaraEvent::REGISTERED: have_license_ = true; licensed_ = true; return;
	case VaraEvent::LINK_REGISTERED: return;
	case VaraEvent::LINK_UNREGISTERED: if (log && err_ != "VARA link unregistered") log(kind() + " modem " + where() + ": the Winlink link is unregistered"); return;
	case VaraEvent::MISSING_SOUNDCARD:
		if (err_ != "the modem has no sound card") { err_ = "the modem has no sound card"; if (log) log(kind() + " modem " + where() + ": MISSING SOUNDCARD (its sound card is not set up)"); }
		return;
	case VaraEvent::VERSION:
		if (!ident_done_ && !wrol_asked_) {
			identity_ += (identity_.empty() ? "" : " | ") + e.text;
			if (upper(e.text).compare(0, 8, "VERSION ") == 0) {   // the answer proper (Mercury sends a VARA line before it)
				const VaraQuirk *q = vara_identify(identity_);
				// It says VARA's words: XARA, VARA, or wrol-xara, which alone answers WROL (the others: WRONG)
				if (q && (q->flags & VQ_ASK_WROL)) { wrol_asked_ = true; t_ident_ = now; send_cmd("WROL"); return; }
				finish_ident(now);
			}
		}
		return;
	case VaraEvent::WROL:
		if (!ident_done_ && wrol_asked_) {
			identity_ += " | " + e.text;
			mc_.ext = true;
			mc_.version = e.words.empty() ? 0 : std::atoi(e.words[0].c_str());
			for (size_t k = 1; k < e.words.size() && k < 3; k++) mc_.software += (k > 1 ? " " : "") + e.words[k];
			finish_ident(now);
		}
		return;
	case VaraEvent::WRONG:
		if (!ident_done_) { finish_ident(now); return; }   // VERSION (or WROL: not wrol-xara) refused
		if (log) { log(kind() + " modem " + where() + " refused a command (WRONG)"); }
		return;
	case VaraEvent::OK: return;
	case VaraEvent::CRYPTO: on_crypto(e, now); return;
	case VaraEvent::ENCRYPTED_LINK:
		if (link_ && link_->gated_) ungate(*link_, now);
		return;
	case VaraEvent::UNENCRYPTED_LINK: return;
	case VaraEvent::PENDING: case VaraEvent::CANCELPENDING: case VaraEvent::OTHER: case VaraEvent::NONE: return;
	case VaraEvent::CONNECTED: {
		const std::string me = wire_call();
		auto mine = [&](const std::string &c) { return base_call(c) == base_call(me); };
		const std::string remote = mine(e.b) ? e.a : mine(e.a) ? e.b : e.a;
		if (link_ && link_->st_ == State::CALLING && link_->caller_ && !link_->gated_) {
			link_->bw_ = e.bw;
			if (link_->require_ && !encrypting()) {   // Signum's own rule on top of the modem's: never sync data in clear here
				auto k = link_;
				link_.reset();
				send_cmd("ABORT");
				ending_until_ = now + 10;
				k->ended("require_crypto: the link to " + k->far_ + " is not encrypted by the modem (" + (mc_.ext ? "its encryption is " + (mc_.mode.empty() ? std::string("unknown") : mc_.mode) : std::string("it is not wrol-xara")) + "): ended before any sync data");
				return;
			}
			if (encrypting()) {   // wrol-xara encrypts it: no data either way until it says ENCRYPTED LINK
				link_->gated_ = true;
				link_->t_gate_ = now;
				link_->mode_ = mc_.mode;
				if (log) log(std::string(hf ? "VARA HF" : "VARA FM") + " link to " + link_->far_ + " up (" + where() + (e.bw ? ", " + std::to_string(e.bw) + " Hz" : "") + "): the modem sets up its encryption (" + mc_.mode + ")");
				return;
			}
			link_->st_ = State::CONNECTED;
			link_->t_up_ = mono_now();
			link_->bw_ = e.bw;
			if (!early_.empty()) { link_->rx_ += early_; link_->nrx_ += int64_t(early_.size()); early_.clear(); }
			if (log) log(std::string(hf ? "VARA HF" : "VARA FM") + " link to " + link_->far_ + " up (" + where() + (e.bw ? ", " + std::to_string(e.bw) + " Hz" : "") + ")");
			return;
		}
		if (link_ || now < ending_until_ || !want_listen_) {   // a link already, one being ended, or a call while not listening
			if (link_ && link_->st_ == State::CONNECTED) return;
			send_cmd("ABORT");
			return;
		}
		auto l = std::make_shared<VaraLink>(*this, remote, false);
		l->bw_ = e.bw;
		l->station_ = book ? book->station_for(kind(), remote) : "";
		if (l->station_.empty()) l->station_ = base_call(remote);
		bool require = require_crypto || (sw_on_ && mc_.ext);   // (the switch on: the modem's encryption, never clear)
		if (book) for (const Address &ad : book->for_call(l->station_)) if (ad.kind == kind()) { std::string m; bool r = false; crypto_opts(ad.opts, m, r); require = require || r; }
		if (require && !encrypting()) {
			send_cmd("ABORT");
			ending_until_ = now + 10;
			if (log) log(std::string(hf ? "VARA HF" : "VARA FM") + " call from " + remote + " (" + where() + ") turned away: require_crypto, and the modem does not encrypt it (" +
			             (mc_.ext ? "its encryption is " + (mc_.mode.empty() ? std::string("unknown") : mc_.mode) : std::string("it is not wrol-xara")) + ")");
			return;
		}
		l->require_ = require;
		link_ = l;
		if (encrypting()) {   // not handed to sync until the modem has encrypted it
			l->gated_ = true;
			l->t_gate_ = now;
			l->mode_ = mc_.mode;
			if (log) log(std::string(hf ? "VARA HF" : "VARA FM") + " call from " + remote + " (" + where() + "): the modem sets up its encryption (" + mc_.mode + ")");
			return;
		}
		l->st_ = State::CONNECTED;
		l->t_up_ = mono_now();
		if (!early_.empty()) { l->rx_ += early_; l->nrx_ += int64_t(early_.size()); early_.clear(); }
		incoming_.push_back(l);
		incoming_n_++;
		if (log) log(std::string(hf ? "VARA HF" : "VARA FM") + " call from " + remote + " (" + where() + ")");
		return;
	}
	case VaraEvent::DISCONNECTED: {
		ending_until_ = 0;
		buffer_ = 0;
		unconf_ = 0;
		tx_bps_ = 0;
		early_.clear();
		if (!link_) return;   // the confirmation of an end already reported
		auto l = link_;
		link_.reset();
		if (l->gated_) l->ended("the modem ended the link before it was encrypted" + (mc_.state == "failed" && !mc_.why.empty() ? ": " + mc_.why : std::string(": nothing was sent in clear")));
		else if (l->st_ == State::CALLING) l->ended("no answer from " + l->far_ + " (or it refused the call)");
		else if (l->st_ == State::CONNECTED) l->ended(l->want_close_ ? "" : l->far_ + " ended the link, or it was lost");
		return;
	}
	}
}

void VaraModemAdapter::move_data(double now)
{
	if (!link_) {
		if (ending_until_ && now > ending_until_) ending_until_ = 0;   // (no DISCONNECTED came: take the modem as free)
		return;
	}
	VaraLink &l = *link_;
	if (l.gated_) {
		const double w = std::max(mc_.wait > 0 ? double(mc_.wait) : 60.0, l.mode_ == "pqc" ? 180.0 : 0.0) + 30;
		if (now - l.t_gate_ > w) {
			send_cmd("ABORT");
			auto k = link_;
			link_.reset();
			ending_until_ = now + 10;
			k->ended("the modem did not report the link encrypted within " + num(w, 0) + " s: ended, nothing sent");
		}
		return;
	}
	if (l.st_ == State::CALLING && now - l.t_call_ > 180) {
		send_cmd("ABORT");
		auto k = link_;
		link_.reset();
		ending_until_ = now + 10;
		k->ended("no answer (gave up after 180 s)");
		return;
	}
	if (l.st_ != State::CONNECTED) return;
	while (!l.waiting_.empty()) {
		const size_t c = std::min<size_t>(1024, l.waiting_.size());
		if (outstanding() > 0 && outstanding() + c > window_now()) break;
		dat_.out += l.waiting_.substr(0, c);
		l.waiting_.erase(0, c);
		unconf_ += c;
		last_write_ = now;
	}
	// What we gave is the modem's (BUFFER says so) once it reported AFTER our last write and 0.4 s on has not contradicted
	// it (the two ports are two sockets: a 0 sent before the modem read our bytes is followed by a BUFFER above 0).
	// A modem that never reports: after 5 s the bytes are taken as sent.
	if (unconf_ > 0 && dat_.out.empty() &&
	    ((buffer_ == 0 && last_report_ > last_write_ && now - last_write_ > 0.4) || now - last_write_ > 5)) unconf_ = 0;
	if (l.want_close_ && !l.d_sent_ && ((l.waiting_.empty() && outstanding() == 0) || now - l.t_close_ > 600)) {
		send_cmd("DISCONNECT");
		l.d_sent_ = true;
		l.t_d_ = now;
	}
	if (l.d_sent_) {
		const double age = now - l.t_d_;
		if (age > 30 && !l.abort_sent_) { send_cmd("ABORT"); l.abort_sent_ = true; }
		if (age > 45) {
			auto k = link_;
			link_.reset();
			ending_until_ = now + 5;
			k->ended("the modem did not confirm the end");
		}
	}
}

std::shared_ptr<Link> VaraModemAdapter::call(const std::string &peer, const std::string &k, const std::string &addr, std::string &err)
{
	if (!kind_ok(k)) { err = kind() + " does not carry " + k; return nullptr; }
	if (up_ && !ident_done_) { err = "the " + kind() + " modem " + where() + " has not said what it is yet (VERSION): try again in a moment"; return nullptr; }
	if (!up_) { err = "the " + kind() + " modem " + where() + " is not connected" + (err_.empty() ? "" : ": " + err_); return nullptr; }
	std::string far = upper(addr.substr(0, addr.find('@')));
	if (far.empty()) far = upper(peer);
	for (char c : far) if (!std::isalnum((unsigned char)c) && c != '-' && c != '/') { err = "address " + addr + " is not a call sign"; return nullptr; }
	const std::string me = wire_call();
	if (me.empty()) { err = "this station has no call sign for the VARA modem (give --vara-modem ...,call=CALL)"; return nullptr; }
	const double now = mono_now();
	if (link_) { err = "the " + kind() + " modem has a link with " + link_->far_ + " up"; return nullptr; }
	if (now < ending_until_) { err = "the " + kind() + " modem is still ending the last link: try again in a few seconds"; return nullptr; }
	if (err_ == "the modem has no sound card") { err = "the " + kind() + " modem " + where() + " has no sound card (MISSING SOUNDCARD)"; return nullptr; }
	if (quirk_ && (quirk_->flags & VQ_UNUSABLE)) { err = std::string("the modem at ") + where() + " is " + quirk_->id + ", which does not carry a byte stream intact (see the transports guide)"; return nullptr; }
	// wrol-xara's encryption for this call: the address book line's crypto= / require_crypto, else this modem's
	std::string want = crypto;
	bool require = require_crypto;
	if (book) for (const Address &ad : book->for_call(upper(peer))) {
		if (ad.kind != k || upper(ad.addr) != upper(addr)) continue;
		std::string m;
		bool r = false;
		const std::string oe = crypto_opts(ad.opts, m, r);
		if (!oe.empty()) { err = oe; return nullptr; }
		if (!m.empty()) want = m;
		require = require || r;
	}
	if (sw_on_ && mc_.ext) {   // the station's switch on: the modem encrypts this link (native), whatever the book says
		if (want.empty() || want == "off") want = sw_pq_ ? "pqc" : "aes";
		else if (sw_pq_ && want == "aes") want = "pqc";
		require = true;
	}
	if ((require || want == "aes" || want == "pqc") && !mc_.ext) {
		err = std::string(require ? "require_crypto" : "crypto=" + want) + ": the modem at " + where() + " is not wrol-xara (it did not answer WROL), so it cannot encrypt the link";
		return nullptr;
	}
	if (require && want == "off") { err = "require_crypto with crypto=off: a link that must be encrypted cannot be placed with the modem's encryption off"; return nullptr; }
	if ((want == "aes" || want == "pqc" || require) && !acked()) {
		err = "the modem's encryption needs the NOT-AMATEUR acknowledgement (--modem-encryption-ack NOT-AMATEUR): ENCRYPTION IS ILLEGAL ON THE AMATEUR RADIO BANDS";
		return nullptr;
	}
	configure();
	if (mc_.ext && !want.empty() && want != mc_.mode && !set_mode(want)) { err = "the modem's encryption could not be set to " + want; return nullptr; }
	auto l = std::make_shared<VaraLink>(*this, far, true);
	l->station_ = upper(peer);
	l->want_mode_ = want;
	l->require_ = require;
	link_ = l;
	early_.clear();
	send_cmd("CONNECT " + me + " " + far);
	calls_++;
	if (log) log("calling " + far + " through the " + kind() + " modem " + where() + (busy_ ? " (the channel is busy: it will wait)" : ""));
	return l;
}

std::string VaraModemAdapter::status_json() const
{
	const double now = mono_now();
	return "{\"name\":" + jsonm::quote(name()) + ",\"serves\":[" + jsonm::quote(kind()) + "],\"modem\":" + jsonm::quote(hf ? "hf" : "fm") +
	       ",\"tnc\":" + jsonm::quote(where()) + ",\"connected\":" + (up_ ? "true" : "false") + ",\"identity\":" + jsonm::quote(identity_) + ",\"known_as\":" + jsonm::quote(quirk_ ? quirk_->id : "") +
	       ",\"call\":" + jsonm::quote(wire_call()) + ",\"bw\":" + std::to_string(hf ? bw : 0) + ",\"listening\":" + (up_ && listen_sent_ == 1 ? "true" : "false") +
	       ",\"busy\":" + (busy_ ? "true" : "false") + ",\"ptt\":" + (ptt_ ? "true" : "false") + ",\"buffer\":" + std::to_string(buffer_) +
	       ",\"registered\":" + (have_license_ ? (licensed_ ? "true" : "false") : "null") + ",\"alive_s\":" + (t_alive_ > 0 ? num(now - t_alive_, 0) : "null") +
	       ",\"links\":" + std::to_string(link_ && link_->st_ == State::CONNECTED ? 1 : 0) + ",\"calls\":" + std::to_string(calls_) +
	       ",\"incoming\":" + std::to_string(incoming_n_) + ",\"error\":" + jsonm::quote(err_) +
	       ",\"crypto_setting\":" + jsonm::quote(crypto) + ",\"require_crypto\":" + (require_crypto ? "true" : "false") +
	       ",\"crypto\":" + (mc_.ext ? mc_.json() : std::string("null")) +
	       (kiss_port.empty() ? std::string() : ",\"kiss\":{\"port\":" + jsonm::quote((kiss_host.empty() ? host : kiss_host) + ":" + kiss_port) +
	                                             ",\"connected\":" + (k_.fd >= 0 && !k_.connecting ? "true" : "false") + ",\"frames_in\":" + std::to_string(k_in_) +
	                                             ",\"frames_out\":" + std::to_string(k_out_) + ",\"error\":" + jsonm::quote(k_err_) + "}") + "}";
}

// ---- wrol-xara's encryption ----------------------------------------------------------------------------------------
// An event of the modem's encryption to --on-event / MQTT (`modem-crypto <what> <peer> <detail>`) and the station log
// ({"type":"modem_crypto", ...}): what the station did is on record, as for Signum's own links.
static void mc_event(const std::string &what, const std::string &modem, const std::string &peer, const std::string &detail, const std::string &more)
{
	const std::string t = std::to_string((long long)std::time(nullptr));
	signum::app_event("modem-crypto", {what, peer, detail},
	                  "{\"type\":\"modem_crypto\",\"t\":" + t + ",\"event\":" + jsonm::quote(what) + ",\"modem\":" + jsonm::quote(modem) +
	                  ",\"peer\":" + jsonm::quote(peer) + ",\"detail\":" + jsonm::quote(detail) + more + "}");
}

bool VaraModemAdapter::set_mode(const std::string &m)
{
	if (!mc_.ext) return false;
	if (m != "off" && !acked()) {
		if (log && mode_sent_ != m) log("the wrol-xara modem at " + where() + ": crypto=" + m + " not set: it needs the NOT-AMATEUR acknowledgement (--modem-encryption-ack NOT-AMATEUR)");
		mode_sent_ = m;
		return false;
	}
	send_cmd("CRYPTO MODE " + upper(m) + (m == "off" ? "" : " NOT-AMATEUR"));
	mode_sent_ = m;
	return true;
}

void VaraModemAdapter::ungate(VaraLink &l, double now)
{
	l.gated_ = false;
	l.st_ = State::CONNECTED;
	l.t_up_ = mono_now();
	if (!l.secure_) {   // (CRYPTO SECURE came first and filled these in; without it the modem's word alone)
		l.secure_ = true;
		l.sas_ = mc_.sas;
		l.peer_fp_ = mc_.peer_fp;
		l.verified_ = mc_.verified;
		l.pq_ = l.mode_ == "pqc";
	}
	if (!early_.empty()) { l.rx_ += early_; l.nrx_ += int64_t(early_.size()); early_.clear(); }
	if (!l.caller_) { incoming_.push_back(link_); incoming_n_++; }
	mc_event("encrypted", name(), l.far_, l.mode_ + (l.verified_ ? " verified" : " not-verified"),
	         ",\"mode\":" + jsonm::quote(l.mode_) + ",\"protocol\":" + jsonm::quote(l.protocol_) + ",\"sas\":" + jsonm::quote(group4(l.sas_)) +
	         ",\"peer_fingerprint\":" + jsonm::quote(group4(l.peer_fp_)) + ",\"verified\":" + (l.verified_ ? "true" : "false") + ",\"handshake_s\":" + num(now - l.t_gate_, 1));
	if (log) log(std::string(hf ? "VARA HF" : "VARA FM") + " link " + (l.caller_ ? "to " : "from ") + l.far_ + " ENCRYPTED by the wrol-xara modem (" + l.mode_ +
	             (l.protocol_.empty() ? "" : ", " + l.protocol_) + ") after " + num(now - l.t_gate_, 1) + " s; SAS " + group4(l.sas_) +
	             "; their key " + (l.peer_fp_.empty() ? std::string("(none: a pre-shared key)") : group4(l.peer_fp_)) + (l.verified_ ? " (verified)" : " (NOT verified)"));
}

void VaraModemAdapter::on_crypto(const VaraEvent &e, double now)
{
	const std::string &s = e.sub;
	auto who = [&]() { return "the wrol-xara modem at " + where() + ": "; };
	if (s == "STATUS") {
		mc_.mode = e.get("mode");
		mc_.trust = e.get("trust");
		mc_.wait = std::atoi(e.get("wait").c_str());
		mc_.can_change = e.get("change") == "yes";
		mc_.fp = e.get("fp");
		mc_.state = e.get("state").empty() ? "none" : e.get("state");
		mc_.peer = e.get("peer");
		mc_.method = e.get("method");
		mc_.protocol = e.get("protocol");
		mc_.sas = e.get("sas");
		mc_.peer_fp = e.get("peer_fp");
		mc_.verified = e.get("verified") == "yes";
		mc_.why = e.get("why");
		return;
	}
	if (s == "MODE" || s == "TRUST" || s == "WAIT") {
		const std::string v = e.words.empty() ? "" : e.words[0];
		if (s == "MODE") {
			if (log && !mc_.mode.empty() && v != mc_.mode) log(who() + "encryption " + v + " from the next link");
			mc_.mode = v;
		}
		else if (s == "TRUST") mc_.trust = v; else mc_.wait = std::atoi(v.c_str());
		if (mc_.last_cmd.compare(0, 8 + s.size(), "CRYPTO " + s + " ") == 0) mc_.last_reply = e.text;
		return;
	}
	if (s == "KEY") { mc_.last_reply = e.text; mc_.fp = e.get("fp"); return; }
	if (s == "PEERS" || s == "PEER") {
		mc_.last_reply = e.text;
		if (s == "PEER" && !e.get("call").empty()) {
			std::string j;
			for (const auto &kv : e.kv) j += (j.empty() ? "" : ",") + jsonm::quote(kv.first) + ":" + jsonm::quote(kv.first == "fp" || kv.first == "changed" ? group4(kv.second) : kv.second);
			mc_.peers[e.get("call")] = "{" + j + "}";
		}
		return;
	}
	if (s == "REFUSED") {
		const std::string c = e.get("cmd");
		mc_.last_reply = "refused: " + e.get("why");
		if (log) log(who() + "refused CRYPTO " + c + ": " + e.get("why"));
		if (c == "MODE" && link_ && link_->st_ == State::CALLING && !link_->gated_ && !link_->want_mode_.empty() && link_->want_mode_ != "off") {
			// the call's encryption could not be set: never let the call go on in clear
			send_cmd("ABORT");
			auto k = link_;
			link_.reset();
			ending_until_ = now + 10;
			k->ended("the modem refused to set its encryption to " + k->want_mode_ + " (" + e.get("why") + "): the call was stopped, nothing sent");
		}
		return;
	}
	// asynchronous: the link's encryption
	if (s == "HANDSHAKE") {
		mc_.state = "handshake";
		mc_.peer = e.get("peer");
		mc_.why.clear();
		mc_.sas.clear();
		mc_.peer_fp.clear();
		mc_.verified = false;
		mc_.t_hs = now;
		mc_.t_secure = 0;
		if (!e.get("mode").empty()) mc_.mode = e.get("mode");
		if (log) log(who() + "encryption handshake (" + e.get("mode") + ") with " + e.get("peer") + " started, as the " + e.get("role"));
		return;
	}
	if (s == "SECURE") {
		mc_.state = "secure";
		mc_.peer = e.get("peer");
		mc_.method = e.get("method");
		mc_.protocol = e.get("protocol");
		mc_.sas = e.get("sas");
		mc_.peer_fp = e.get("peer_fp");
		mc_.verified = e.get("verified") == "yes";
		mc_.t_secure = now;
		if (link_) {
			VaraLink &l = *link_;
			l.secure_ = true;
			l.sas_ = mc_.sas;
			l.peer_fp_ = mc_.peer_fp;
			l.verified_ = mc_.verified;
			l.method_ = mc_.method;
			l.protocol_ = mc_.protocol;
			if (l.mode_.empty()) l.mode_ = e.get("mode");
			l.pq_ = e.get("mode") == "pqc";
		}
		return;
	}
	if (s == "FAILED") {
		mc_.state = "failed";
		mc_.why = e.get("why");
		if (!e.get("peer").empty()) mc_.peer = e.get("peer");
		mc_event("failed", name(), mc_.peer, mc_.why, "");
		if (log) log(who() + "ENCRYPTION FAILED with " + mc_.peer + ": " + mc_.why + " (the modem ends the link; nothing was sent in clear)");
		return;
	}
	if (s == "KEYCHANGED") {
		mc_.changed_peer = e.get("peer");
		mc_.changed_stored = e.get("stored");
		mc_.changed_presented = e.get("presented");
		mc_event("key-changed", name(), mc_.changed_peer, group4(mc_.changed_presented),
		         ",\"stored\":" + jsonm::quote(group4(mc_.changed_stored)) + ",\"presented\":" + jsonm::quote(group4(mc_.changed_presented)));
		if (log) log(who() + "WARNING: " + mc_.changed_peer + " presented ANOTHER key (stored " + group4(mc_.changed_stored) + ", presented " + group4(mc_.changed_presented) +
		             "): the link was ended. It may be someone posing as " + mc_.changed_peer + ". Check the new fingerprint with its operator by another channel, then accept it (Sync tab, or transport_modem_crypto replace)");
		return;
	}
}

std::string VaraModemAdapter::crypto_opts(const std::string &opts, std::string &mode, bool &require) const
{
	for (size_t p = 0, q; p <= opts.size(); p = q + 1) {
		q = opts.find(' ', p);
		if (q == std::string::npos) q = opts.size();
		const std::string w = opts.substr(p, q - p);
		if (w.compare(0, 7, "crypto=") == 0) mode = w.substr(7);
		else if (w == "require_crypto" || w == "require_crypto=on" || w == "require_crypto=yes") require = true;
	}
	if (!mode.empty() && mode != "off" && mode != "aes" && mode != "pqc") return "address book: crypto=" + mode + ": off, aes or pqc";
	if ((mode == "aes" || mode == "pqc" || require) && !acked())
		return "the modem's encryption (address book: crypto=" + mode + (require ? " require_crypto" : "") + ") needs the NOT-AMATEUR acknowledgement (--modem-encryption-ack NOT-AMATEUR): ENCRYPTION IS ILLEGAL ON THE AMATEUR RADIO BANDS";
	return "";
}

std::string VaraModemAdapter::crypto_request(const std::string &action, const std::string &call, const std::string &fp, bool verified, const std::string &mode, bool ack)
{
	if (!up_) return "the modem at " + where() + " is not connected";
	if (!mc_.ext) return "the modem at " + where() + " is not wrol-xara (it did not answer WROL): it has no encryption to drive";
	const std::string c = upper(call);
	for (char ch : c) if (!std::isalnum((unsigned char)ch) && ch != '-' && ch != '/') return "not a call sign: " + call;
	std::string f;
	for (char ch : fp) { if (std::isxdigit((unsigned char)ch)) f += char(std::toupper((unsigned char)ch)); else if (ch != ' ' && ch != '-' && ch != ':') return "a fingerprint is hex digits"; }
	std::string cmd;
	if (action == "status") cmd = "CRYPTO STATUS";
	else if (action == "peers") cmd = "CRYPTO PEERS";
	else if (action == "peer" && !c.empty()) cmd = "CRYPTO PEER " + c;
	else if (action == "verify" && !c.empty()) { if (f.size() < 4) return "give the fingerprint you compared (at least its first 4 digits)"; cmd = "CRYPTO VERIFY " + c + " " + f; }
	else if (action == "unverify" && !c.empty()) cmd = "CRYPTO UNVERIFY " + c;
	else if (action == "replace" && !c.empty()) { if (f.size() < 4) return "give the NEW key's fingerprint (at least its first 4 digits), checked with its operator"; cmd = "CRYPTO REPLACE " + c + " " + f + (verified ? " VERIFIED" : ""); }
	else if (action == "mode") {
		if (mode != "off" && mode != "aes" && mode != "pqc") return "mode off, aes or pqc";
		if (mode != "off" && !(ack && crypto_ack && crypto_ack()))
			return "turning the modem's encryption on needs the NOT-AMATEUR acknowledgement (\"ack\":\"NOT-AMATEUR\" here, and --modem-encryption-ack NOT-AMATEUR at start): ENCRYPTION IS ILLEGAL ON THE AMATEUR RADIO BANDS";
		if (link_) return "a link is up: the modem's encryption changes between links";
		crypto = mode;   // (this modem's setting from now on: configure() keeps the modem at it between links)
		if (!set_mode(mode)) return "not set";
		return "";
	}
	else return "action status, peers, peer, verify, unverify, replace or mode (with call, fingerprint as needed)";
	send_cmd(cmd);
	mc_.last_cmd = cmd;
	mc_.last_reply = "sent";
	if (action == "verify" || action == "unverify" || action == "replace") send_cmd("CRYPTO STATUS");   // (the link's verified= follows)
	return "";
}

}  // namespace signum::transport
