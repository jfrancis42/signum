// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// CoreImpl member functions (out of core_impl.hpp, so that they build in parallel).
#include "core_impl.hpp"
#include "knobs.hpp"
#include "crypto/payload_channel.hpp"

namespace signum {
static std::string sound_prec(const signum::sound::Frame &f);   // (below)
// a signed sounding's trailer for the JSON: ,"key_id":N,"tag":"hex" (version 3 only)
static std::string sig_json(const signum::sound::Heard &h)
{
	if (h.f.version != 3 || h.f.sig.size() != size_t(signum::sound::kSigBytes)) return "";
	static const char *d = "0123456789abcdef";
	std::string t;
	for (size_t i = 1; i < h.f.sig.size(); i++) { t += d[uint8_t(h.f.sig[i]) >> 4]; t += d[uint8_t(h.f.sig[i]) & 15]; }
	return ",\"key_id\":" + std::to_string(int(uint8_t(h.f.sig[0]))) + ",\"tag\":\"" + t + "\"";
}

CoreImpl::CoreImpl(const fmodem::P2Config &cfg, const HostParams &par, const std::string &version)
	: stn_(cfg), version_(version)
{
	stn_.params() = par;
	if (par.maxerr != 70 || par.txdelay != 4 || par.pska != 140 || par.tx_gain_db != 0) stn_.params_changed();
	sh_.stn = &stn_;
	sh_.version_text = "Signum " + version + " - P1/P2/P3 HF data modem, classic host-mode interface\r\n";
	// the tones the station starts with, as TOnes reports them
	const float lo = cfg.tone_lo, hi = cfg.tone_hi;
	sh_.tones = lo == 1400.0f && hi == 1600.0f ? 4 : lo == 1200.0f && hi == 1400.0f ? 0 : lo == 2100.0f && hi == 2300.0f ? 1 : 2;
	sh_.mark = int(hi); sh_.space = int(lo);
	panel_.ws_sink = [this](const std::string &l) { panel_line(l); };
	sh_.cpu_status = [this]() { return health_.console(last_t_); };
	sh_.icpower = [this](const std::string &a) { return icpower_cmd(a); };
	hosts_[0].reset(new HostIface(sh_));       // the pty (client 0)
	// Host data for the link: the peer marker first when it is due (src/peer_id.hpp), then the on-air layer
	// (plaintext compression in every build; encryption when built in: it holds, compresses or encrypts).
	sh_.link_send = [this](const std::string &x) {
		peer_marker(true);
		crypto_.link.host_send(x);
	};
	gq_known_load();
	if (const char *f = SIGNUM_KNOB("SIGNUM_RX_TRACE")) rx_trace_ = std::fopen(f, "ab");   // tests: the link text as received, before any decryption
	if (const char *f = SIGNUM_KNOB("SIGNUM_RX_AUDIO")) rx_audio_ = std::fopen(f, "wb");   // diagnostics: the received audio (s16le, 9600 Hz)
	crypto_init(version);
}

void CoreImpl::gq_known_load()
{
	std::string dir;
	if (const char *e = SIGNUM_KNOB("SIGNUM_KEY_DIR")) if (*e) dir = e;
	if (dir.empty()) {
		if (const char *x = SIGNUM_KNOB("XDG_CONFIG_HOME")) if (*x) dir = std::string(x) + "/signum";
		if (dir.empty()) if (const char *h = SIGNUM_KNOB("HOME")) if (*h) dir = std::string(h) + "/.config/signum";
	}
	if (dir.empty()) return;
	gq_known_path_ = dir + "/gqtor-peers";
	if (FILE *f = std::fopen(gq_known_path_.c_str(), "r")) {
		char b[64];
		while (std::fgets(b, sizeof b, f)) {
			std::string c(b);
			while (!c.empty() && (c.back() == '\n' || c.back() == '\r' || c.back() == ' ')) c.pop_back();
			if (!c.empty() && c[0] != '#') gq_known_.insert(c);
		}
		std::fclose(f);
	}
	for (const auto &c : gq_known_) st().gqtor_known_add(c);
	st().gqtor_known_take_dirty();
}

// Keep the station's list and the file in step: the station may be rebuilt (RESTart) with an empty list, and it
// adds a callsign when a link shows the other end is a GQTor Signum.
void CoreImpl::gq_known_sync()
{
	if (st().gqtor_known().size() < gq_known_.size()) { for (const auto &c : gq_known_) st().gqtor_known_add(c); st().gqtor_known_take_dirty(); }
	if (!st().gqtor_known_take_dirty()) return;
	size_t before = gq_known_.size();
	for (const auto &c : st().gqtor_known()) gq_known_.insert(c);
	if (gq_known_.size() == before || gq_known_path_.empty()) return;
	const std::string tmp = gq_known_path_ + ".tmp";
	if (FILE *f = std::fopen(tmp.c_str(), "w")) {
		std::fprintf(f, "# Signum: stations known to run GQTor (GQCall KNOWN calls them with a direct GQTor call)\n");
		for (const auto &c : gq_known_) std::fprintf(f, "%s\n", c.c_str());
		std::fclose(f);
		std::rename(tmp.c_str(), gq_known_path_.c_str());
	}
}

void CoreImpl::service(uint64_t n, const int16_t *rx, const int16_t *tx, size_t len)
{
	const double t = double(n) / 9600.0;
	last_t_ = t;
	poll_load(t);
	if (on_audio_) on_audio_(rx, tx, len);
	if (rx_audio_) std::fwrite(rx, sizeof *rx, len, rx_audio_);
	// listen mode: the monitor hears what we hear while idle
	tune_service(t);
	icpower_service();
	if (n % 960 < len) gq_known_sync();
	const bool listen_now = stn_.params().listen != 0 && stn_.quiet() && !sh_.tune.active();
	if (listen_now && !mon_.running()) mon_.start(stn_.config());
	if (!listen_now && listen_was_) mon_.reset();
	listen_was_ = listen_now;
	st().set_listen(stn_.params().listen != 0);    // the busy detector gives no busy in Listen mode
	if (listen_now && mon_.running()) mon_.push(rx, len);
	if (mon_.running() && n % 960 < len)
		for (const auto &l : mon_.take()) {
			const std::string txt = l.who.empty() ? "*** LISTEN: " + l.text : l.who + "> " + l.text;
			for (auto &h : hosts_) h.second->notice(txt);
			if (on_monitor_) on_monitor_(l.who, l.text);
			log_line("[listen] " + txt + "\n");
		}
	if (st().link_up()) { sh_.had_link = true; sh_.last_level = st().link_plevel(); }
	for (const auto &h : st().take_soundings()) {      // SOUNDRx: decoded soundings (docs/md/sounding.md)
		char b[400];
		std::snprintf(b, sizeof b, ",\"snr_db\":%.1f,\"offset_hz\":%.2f,\"drift_hz_min\":%.2f,\"fading_hz\":%.2f,\"s4\":%.2f,\"delay_ms\":%.1f,\"esn0_db\":%.1f,\"iterations\":%d}",
		              h.snr_db, h.foff_hz, h.drift_hz_min, h.doppler_hz, h.s4, h.delay_ms, h.esn0_db, h.iters);
		const std::string j = "{\"type\":\"sounding\",\"t\":" + std::to_string((long long)std::time(nullptr)) + ",\"frame\":" + jsonm::quote(signum::sound::base_text(h.text)) + sig_json(h) +
		                      ",\"call\":" + jsonm::quote(h.f.call) + ",\"grid\":" + jsonm::quote(h.f.grid) + ",\"channel\":" + jsonm::quote(h.f.chan) +
		                      ",\"version\":" + std::to_string(h.f.version) + ",\"lat\":" + (h.f.lat.empty() ? std::string("null") : std::to_string(std::atof(h.f.lat.c_str()))) +
		                      ",\"lon\":" + (h.f.lon.empty() ? std::string("null") : std::to_string(std::atof(h.f.lon.c_str()))) +
		                      ",\"precision\":\"" + sound_prec(h.f) + "\",\"utc\":\"" + signum::sound::text_utc(h.text) + "\"" +
		                      ",\"kind\":\"" + (h.f.type == 'C' ? "call" : h.f.type == 'A' ? "ack" : h.f.type == 'P' ? "probe" : h.f.type == 'R' ? "report" : "sound") + "\",\"to\":" + jsonm::quote(h.f.to) +
		                      (signum::sound::snr_type(h.f.type) ? ",\"ack_snr\":" + std::to_string(h.f.snr) : std::string()) + b;
		char s1[32], s2[32];
		std::snprintf(s1, sizeof s1, "%.1f", h.snr_db); std::snprintf(s2, sizeof s2, "%.1f", h.foff_hz);
		const std::vector<std::string> args{h.f.call, h.f.version == 2 ? h.f.lat + "," + h.f.lon : h.f.grid, h.f.chan, s1, s2};
		for (auto &f : on_sounding_) f(j, args);
	}
	std::string r = st().take_rx();
	auto si = st().take_si();
	auto ev = st().take_link_events();
	{ std::string c; if (sh_.tune.take_aborted(c) && !c.empty()) ev.push_back({false, c}); }   // the tuning tone aborted: the call's end (a scheduled tune has none)
	if (n % 9600 < len) position_service();
	if (rx_trace_ && !r.empty()) { std::fwrite(r.data(), 1, r.size(), rx_trace_); std::fflush(rx_trace_); }
	// Who the other station is (src/peer_id.hpp): from the text and SIs as received, before any decryption.
	{
		bool ch = false;
		for (const auto &e : ev) if (!e.up && sh_.peer.begun()) { sh_.peer.end(); ch = true; }
		if (!sh_.peer.begun() && st().link_up()) { peer_begin(); ch = true; }
		ch = sh_.peer.text(r.size()) || ch;
		if (SIGNUM_KNOB("SIGNUM_PEERDBG") && !r.empty()) log_line("[peerdbg] rx text +" + std::to_string(r.size()) + " chars (total " + std::to_string(sh_.peer.chars()) + ")\n", t);
		for (const auto &x : si) {
			if (SIGNUM_KNOB("SIGNUM_PEERDBG")) log_line("[peerdbg] rx SI len=" + std::to_string(x.body.size()) + " body='" + x.body + "'\n", t);
			if (x.body == "GQGO") { st().gqtor_switch_received(); continue; }   // peer is switching to GQTor now (coordinated over P3)
			if (sh_.peer.si(x.body)) {
				ch = true;
				log_line("[peer] the other station is a Signum" + (sh_.peer.version().empty() ? std::string() : " " + sh_.peer.version()) + "\n", t);
				if (!sh_.peer.peer_gqtor().empty() && !st().remote().empty()) st().gqtor_known_add(st().remote());   // GQCall KNOWN
				if (st().allow_gqtor() && !sh_.peer.peer_gqtor().empty()) {
					const auto ag = sh_.peer.agreed_gqtor(signum::gqtor::supported_ids(st().gqtor_max(), st().gqtor_min()));
					st().set_gqtor_agreed(ag);        // the in-link upgrade reads this
						if (!ag.empty()) st().gqtor_link_ready();   // arm GQTor detection; the master opens the upgrade
					if (!ag.empty()) {
						std::string ids; for (size_t i = 0; i < ag.size(); i++) ids += (i ? "," : "") + std::to_string(ag[i]);
						log_line("[gqtor] enabled both ends; agreed mode-id ladder: " + ids + " — in-link upgrade pending (alpha)\n", t);
					}
				}
			}
			}
		if (ch && sh_.peer.kind() == PeerId::OTHER)
			log_line("[peer] no marker in the other station's first " + std::to_string(PeerId::kOtherAfter) + " characters: not a Signum with its marker on\n", t);
		if (ch) panel_.last.clear();                 // the lamps: the panel goes out again
		st().set_peer_signum(sh_.peer.begun() && sh_.peer.kind() == PeerId::SIGNUM);   // fix 269
		if (sh_.peer.kind() == PeerId::SIGNUM && sh_.peer.peer_late_ms() > 0) st().set_path_late(sh_.peer.peer_late_ms());   // fix 315 (once per link, the callee)
	}
	// GQTor toggled ON during a live link (e.g. the GUI switch, after connecting): the capability marker has
	// already gone out WITHOUT the `g` tag, so re-send it now carrying g, and — if the peer already advertised
	// GQTor in an earlier marker — arm the upgrade immediately from what we already have.
	if (st().allow_gqtor() && !gqtor_was_on_ && st().link_up()) {
		log_line("[gqtor] enabled mid-link; re-sending the capability marker so the link can upgrade\n", t);
		sh_.peer.rearm();
		if (!sh_.peer.peer_gqtor().empty()) {
			const auto ag = sh_.peer.agreed_gqtor(signum::gqtor::supported_ids(st().gqtor_max(), st().gqtor_min()));
			if (!ag.empty()) { st().set_gqtor_agreed(ag); st().gqtor_link_ready(); }
		}
	}
	gqtor_was_on_ = st().allow_gqtor();
	// The on-air layer (compression; encryption when built in): a new link first, then the received text
	// (decompressed, decrypted, or held back), then an end.
	for (const auto &e : ev) if (e.up) { crypto_.cfg.announce = sh_.peer.marker; crypto_.link.link_up(e.call, st().master(), st().link_plevel(), t); }
	{
		std::vector<std::pair<size_t, std::string>> s2;
		for (auto &x : si) s2.emplace_back(x.pos, std::move(x.body));
		r = crypto_.link.rx(r, s2, t);
	}
	for (const auto &e : ev) if (!e.up) crypto_.link.link_down(t);
	crypto_.link.tick(t);
	if (crypto_dirty_ && on_crypto_) { crypto_dirty_ = false; on_crypto_(); }
	// Robust capability-marker exchange over half-duplex (see peer_id.hpp). The marker is a single SI; on a
	// half-duplex link our first one is usually emitted while the peer is still synchronising and decodes
	// nothing yet, and — being sent once — it was then lost for good, so the peer never learned we are a
	// Signum and no GQTor upgrade could happen (the full-duplex loopback decodes from t=0 and never hit
	// this). Re-arm it, bounded, until we have identified the peer or the upgrade engages, so a first marker
	// lost to the link's stabilisation gap is retried on a later over.
	// An h1 marker of ours that the peer has ACKNOWLEDGED (everything we sent is acked) needs no answer to
	// count as delivered: re-sending it kept the slave holding the turn ~4 s on every link (2026-12-05).
	if (sent_heard_ && !heard_acked_ && st().link_up() && st().sending() && !sh_.peer.due()
	    && st().tx_unsent() == 0 && st().tx_unacked() == 0)
		heard_acked_ = true;
	if (st().link_up() && sh_.peer.marker_link() && !sh_.peer.due() && !heard_acked_
	    && marker_tries_ < kMarkerMaxTries && last_t_ - last_marker_send_t_ > kMarkerRetryS
	    // The re-sends exist to agree a GQTor upgrade: without GQTor here one marker does (as before 2026-12-04).
	    // Never another copy while one is still queued: each goes in at the front, and on a slow link (SL1, a
	    // marker takes seconds) a copy every 3 s kept the host's text from ever being sent (suite 1j: 0 texts).
	    && st().allow_gqtor() && !st().si_unsent(PeerId::marker_body(version_).substr(0, 3))
	    && !st().gqtor_active() && !(sh_.peer.peer_heard_us() && sent_heard_)   // until both know: they have ours, and ours told them we have theirs
	    && !(sh_.peer.kind() == PeerId::SIGNUM && sh_.peer.peer_gqtor().empty()))
		sh_.peer.rearm();
	peer_marker(false);                          // the marker, once we hold the sending direction
	// Fix #2 (proactive marker exchange for quiet links). On a one-way bulk transfer the slave (IRS) never gets
	// a sending turn, so its capability marker never reaches the master; the master never learns the peer is a
	// GQTor-capable Signum, gqtor_agreed_ stays empty, and the P3-top CS_S never engages GQTor (p2_station_cs_rx,
	// gqtor_begin_tx). When GQTor is enabled, we have already heard the peer's `g` marker (so we know it IS a
	// GQTor Signum and our own detection is armed), and our own marker is still due but unsent because we are
	// only receiving, break in briefly to send it. This reuses the proven break-in path (as the crypto
	// handshake does in LinkCrypto::turns); it is bounded and throttled, so a quiet link is nudged only a few
	// times and never once GQTor is active or the marker has gone out.
	if (st().link_up() && st().allow_gqtor() && !st().sending() && !st().gqtor_active()
	    && sh_.peer.marker_link() && sh_.peer.due()
	    && sh_.peer.kind() == PeerId::SIGNUM && !sh_.peer.peer_gqtor().empty() && !sh_.peer.peer_heard_us()
	    && bk_marker_tries_ < kBkMarkerMaxTries && last_t_ - last_bk_req_t_ > (sent_heard_ ? 15.0 : kBkMarkerRetryS)) {   // our h1 marker already out: its answer is probably on the way, so wait longer before turning the link round again
		if (st().changeover_key(fmodem::P1Station::KEY_BK)) {
			last_bk_req_t_ = last_t_;
			bk_marker_tries_++;
			log_line("[gqtor] breaking in to send our capability marker so the master can upgrade [try " + std::to_string(bk_marker_tries_) + "]\n", last_t_);
			bk_marker_turn_ = true;
		}
	}
	// ...and hand the turn straight back once the marker is out and acknowledged and we have nothing else to
	// say. Without this the station that broke in only for its marker held the sending direction with idle
	// packets while the other station's text waited (300 s in the simulator); the master's own marker break-in
	// used to give it back by accident, at the cost of a break-in ping-pong of ~20 s on every link.
	if (bk_marker_turn_ && st().link_up() && st().sending() && !sh_.peer.due()
	    && st().tx_unsent() == 0 && st().tx_unacked() == 0) {
		bk_marker_turn_ = false;
		if (st().changeover_key(fmodem::P1Station::KEY_CHO))
			log_line("[gqtor] capability marker delivered; handing the turn back\n", last_t_);
	}
	if (!st().link_up()) bk_marker_turn_ = false;
	for (auto &h : hosts_) h.second->deliver(r, ev);
	// The order every client sees: a link coming up, then the text received in this pass (it belongs to
	// that link: e.g. the caller's first text in its set-up packet, taken at link set-up), then a link
	// ending. Text before the link-up event was dropped by host programs as received with no link.
	auto link_event = [&](const fmodem::P2Station::LinkEvent &e) {
		if (e.up) {
			last_reason_.clear();
			// callsign allow list (--allow-calls): an incoming call (we did not place it) from a station not on
			// the list is dropped at once. By here the modem has answered; we end it and do not announce it.
			if (!we_placed_ && !allow_calls_.empty() && !call_allowed(e.call)) {
				log_line("[allow] incoming call from " + std::string(e.call.empty() ? "?" : e.call) + " refused (not in --allow-calls)\n", t);
				st().abort_link();
				return;
			}
		} else {                                    // why it ended (the modem's note, without its brackets)
			std::string w = st().link_note();
			while (!w.empty() && (w[0] == ' ' || w[0] == '(')) w.erase(0, 1);
			while (!w.empty() && w.back() == ')') w.pop_back();
			last_reason_ = w.empty() ? "ended" : w;
			we_placed_ = false;                     // the link ended: the next call is incoming unless we place one
		}
		last_call_ = e.call;
		if (on_link_) on_link_(e.up, e.call);
	};
	for (const auto &e : ev) if (e.up) link_event(e);
	if (!r.empty()) for (auto &f : on_rx_) f(r);
	for (const auto &e : ev) if (!e.up) link_event(e);
	std::string lg = st().take_log();
	for (auto &h : hosts_) lg += h.second->take_log();
	if (!lg.empty()) log_line(lg, t);
	stn_.tick_idle();                         // parameters that need a new station, once idle
	if (st().answer() != answer_calls_) st().set_answer(answer_calls_);   // (a rebuilt station answers by default)
	if (health_.update(t)) { panel_.last.clear(); }      // a new CPU state or reason: the panel goes out again
	{ const std::string l = health_.take_log(); if (!l.empty()) log_line(l, t); }
	sh_.alc.service(t, st().link_up(), st().link_plevel());
	{ const std::string l = sh_.alc.take_log(); if (!l.empty()) log_line(l, t); }
	if (sh_.alc.take_dirty()) panel_.last.clear();      // the ALC card: the panel goes out again
	if (n % 480 < len) panel_.update(st(), t);   // the panel, every 50 ms (written on change)
}

std::string CoreImpl::link_json() const
{
	const fmodem::P2Station &s = stn_.st();
	const bool up = s.link_up(), setup = s.setting_up() || sh_.tune.active();
	const size_t held = sh_.held ? sh_.held() : 0;
	const auto &ps = s.panel_stats();
	std::string j = "{\"state\":\"" + std::string(up ? "connected" : setup ? "calling" : "standby") + "\",\"call\":" +
	                jsonm::quote(up || setup ? s.remote() : last_call_) + ",\"role\":\"" + (up || setup ? (s.caller() ? "caller" : "callee") : "") +
	                "\",\"plevel\":" + std::to_string(up ? s.link_plevel() : 0) + ",\"level\":" + std::to_string(s.speed_level()) +
	                ",\"unsent\":" + std::to_string(s.tx_unsent() + held) + ",\"unacked\":" + std::to_string(s.tx_unacked()) +
	                ",\"held\":" + std::to_string(held) + ",\"rx_bytes\":" + std::to_string(ps.rx_bytes) + ",\"tx_bytes\":" + std::to_string(ps.tx_text);
	char b[48];
	std::snprintf(b, sizeof b, ",\"link_s\":%.1f", s.link_seconds());
	return j + b + ",\"reason\":" + jsonm::quote(up || setup ? std::string() : last_reason_) + "}";
}

Core::LinkState CoreImpl::link_state() const
{
	const fmodem::P2Station &s = stn_.st();
	LinkState L;
	const bool up = s.link_up(), setup = s.setting_up() || sh_.tune.active();
	L.state = up ? LinkState::CONNECTED : setup ? LinkState::CALLING : LinkState::STANDBY;
	L.caller = (up || setup) && (s.caller() || sh_.tune.active());
	L.plevel = up ? s.link_plevel() : 0;
	if (up || setup) L.remote = s.remote().empty() ? sh_.calling : s.remote();
	L.tx_pending = s.tx_unsent() + s.tx_unacked() + (sh_.held ? sh_.held() : 0);
	L.busy = s.busy_lamp();
	L.transmitting = s.ptt() || sh_.tune.active();
	L.snr_valid = s.rx_snr(L.snr_db);
	const auto &ps = s.panel_stats();
	L.rx_bytes = ps.rx_bytes;
	L.tx_bytes = ps.tx_text;
	return L;
}

std::string CoreImpl::settings_json() const
{
	const auto &s = stn_.st();
	const HostParams &p = stn_.params();
	char b[1536];
	std::snprintf(b, sizeof b,
	              "{\"mycall\":\"%s\",\"mylevel\":%d,\"tone_lo\":%.0f,\"tone_hi\":%.0f,\"mode\":%d,\"listen\":%d,\"maxerr\":%d,\"txdelay\":%d,"
	              "\"pska\":%d,\"fska\":%d,\"maxup\":%d,\"maxdown\":%d,\"maxtry\":%d,\"maxsum\":%d,\"hostch\":%d,\"cpu_adaptive\":%d,\"p3_long_ceiling\":%d,"
	              "\"tune_s\":%d,\"tune_hz\":%d,\"tune_db\":%d,\"tune_method\":\"%s\",\"tx_gain\":%.1f,\"max_key\":%.0f,\"pduplex\":%d,\"pdtimer\":%d,"
	              "\"alc_warn\":%d,\"peer_marker\":%d,\"compress_plain\":%d,\"gqtor\":%d,\"gqchat\":%d,\"gqwindow\":%d,\"gqmax\":%d,\"gqmin\":%d,\"gqcall\":%d,\"cmsg\":%d,\"status\":%d,\"escchr\":%d,\"qrtchr\":%d,\"bkchr\":%d,\"chochr\":%d,\"urep\":%d,"
	              "\"alsa\":\"%s\",\"ptt\":\"%s\",\"pty\":\"%s\"}",
	              s.mycall().c_str(), s.p1_only() ? 1 : !s.allow_p3() ? 2 : s.allow_gqtor() ? 4 : 3, double(s.tone_lo()), double(s.tone_hi()), s.tx_mode(), p.listen,
	              p.maxerr, p.txdelay, p.pska, p.fska, p.maxup, p.maxdown, p.maxtry, p.maxsum, p.hostch, s.p3_long() ? 1 : 0, s.p3_long_ceiling(),
	              sh_.tune.secs, sh_.tune.hz, sh_.tune.db, TuneTone::method_name(sh_.tune.method), double(p.tx_gain_db), max_key_s, s.pduplex() ? 1 : 0, s.pdtimer(),
	              sh_.alc.enabled ? 1 : 0, sh_.peer.marker ? 1 : 0, crypto_.cfg.compress_plain ? 1 : 0, s.allow_gqtor() ? 1 : 0, s.gqtor_chat() ? 1 : 0, s.gqtor_window(), s.gqtor_max(), s.gqtor_min(), s.gqtor_call(), hosts_.at(0)->cmsg(), p.status, p.escchr, p.qrtchr, p.bkchr, p.chochr, sh_.up_reps,
	              alsa.c_str(), ptt.c_str(), pty.c_str());
	return b;
}

std::string CoreImpl::set(const std::string &key, const std::string &v)
{
	static const std::map<std::string, std::string> verb = {
	    {"mycall", "MYcall"}, {"mylevel", "MYLevel"}, {"mode", "MOde"}, {"listen", "Listen"}, {"maxerr", "MAXErr"}, {"txdelay", "TXDelay"},
	    {"pska", "PSKAmpl"}, {"fska", "FSKAmpl"}, {"maxup", "MAXUp"}, {"maxdown", "MAXDown"}, {"maxtry", "MAXTry"}, {"maxsum", "MAXSum"},
	    {"hostch", "PTChn"}, {"tone_lo", "SPAce"}, {"tone_hi", "MARk"}, {"cpu_adaptive", "CPUadapt"}, {"pduplex", "PDuplex"}, {"pdtimer", "PDTimer"},
	    {"cmsg", "CMsg"}, {"peer_marker", "PEERmark"}, {"gqtor", "GQTor"}, {"gqchat", "GQChat"}, {"gqwindow", "GQWindow"}, {"gqmax", "GQMax"}, {"gqmin", "GQMIn"}, {"gqcall", "GQCall"}, {"alc_warn", "ALCwarn"}, {"status", "STatus"}, {"escchr", "ESCchr"}, {"qrtchr", "QRTChr"}, {"bkchr", "BKchr"}, {"chochr", "CHOchr"}};
	if (key == "compress_plain") {                // Signum's plaintext compression (every build): CRYPTO PLAINCOMPRESS
		if (v != "0" && v != "1") return "*** BAD ARGUMENT (COMPRESS_PLAIN 0 OR 1)\r\n";
		const std::string r = crypto_.command(v == "1" ? "PLAINCOMPRESS ON" : "PLAINCOMPRESS OFF");
		crypto_dirty_ = true;
		return r;
	}
	if (key == "tx_gain" || key == "max_key" || key == "urep") {   // no terminal command of their own (urep: U *n, which is silent during a link)
		char *e = nullptr;
		const double d = std::strtod(v.c_str(), &e);
		const bool num_ok = e != v.c_str() && !*e && std::isfinite(d);
		char b[96];
		if (key == "tx_gain") {
			if (!num_ok || d < -40 || d > 20) return "*** BAD ARGUMENT (TX GAIN -40 TO 20 DB)\r\n";
			stn_.params().tx_gain_db = float(d);
			stn_.params_changed();                    // now when idle, else after the link
			std::snprintf(b, sizeof b, "*** TX GAIN (ON TOP OF PSKAMPL): %.1f DB\r\n", d);
			return b;
		}
		if (key == "max_key") {
			if (!num_ok || d < 1 || d > 600) return "*** BAD ARGUMENT (KEY-DOWN WATCHDOG 1 TO 600 S)\r\n";
			max_key_s = d;
			if (on_max_key) on_max_key(d);
			std::snprintf(b, sizeof b, "*** KEY-DOWN WATCHDOG: %.0f S\r\n", d);
			return b;
		}
		if (!num_ok || d < 1 || d > 5 || d != std::floor(d)) return "*** BAD ARGUMENT\r\n";
		sh_.up_reps = int(d);
		return "*** UNPROTO-REPETITION-TIME: " + std::to_string(sh_.up_reps) + "\r\n";
	}
	if (key == "tune_s" || key == "tune_hz" || key == "tune_db" || key == "tune_method") {   // TUnetone S HZ DB METHOD, the others as they are
		const TuneTone &t = sh_.tune;
		const std::string s = key == "tune_s" ? v : std::to_string(t.secs), h = key == "tune_hz" ? v : std::to_string(t.hz), d = key == "tune_db" ? v : std::to_string(t.db),
		                  m = key == "tune_method" ? v : std::string(TuneTone::method_name(t.method));
		return command("TUNETONE " + s + " " + h + " " + d + " " + m);
	}
	auto it = verb.find(key);
	if (it == verb.end()) return "*** ERROR: " + key + " cannot be set here";
	std::string r = command(it->second + " " + v);
	if ((key == "tone_lo" || key == "tone_hi") && r.find("ERROR") == std::string::npos && r.find("BAD") == std::string::npos) r += command("TOnes 2");
	return r;
}

std::string CoreImpl::icpower_cmd(const std::string &arg)
{
	namespace pw = radio::ic7300::power;
	const std::string head = "*** IC-7300 POWER: ";
	if (arg.empty()) {
		std::lock_guard<std::mutex> g(icp_mu_);
		std::string s = head + icp_state_;
		for (const auto &l : icp_lines_) s += "\r\n    " + l;
		return s;
	}
	char *e = nullptr;
	const double w = std::strtod(arg.c_str(), &e);
	std::string rest = e ? e : "";
	while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
	for (auto &c : rest) c = char(std::toupper(static_cast<unsigned char>(c)));
	if (e == arg.c_str() || !(w > 0)) return "*** INVALID VALUE: ICPOWER W (THE WANTED P2/P3 PEAK POWER IN WATTS)";
	if (!rest.empty() && std::string("MEASURE").compare(0, rest.size(), rest) == 0)
		return head + "MEASURE NEEDS THE SOUND CARD THIS SIGNUM HOLDS: STOP SIGNUM AND RUN signum --ic7300-power W --measure";
	if (!rest.empty()) return "*** INVALID VALUE: ICPOWER W";
	if (icp_running_) return head + "BUSY (ICPOWER ALONE SHOWS THE RESULT)";
	if (!quiet()) return head + "NOT DURING A LINK OR WHILE TRANSMITTING";
	bool expect = false;
	if (!pw::busy().compare_exchange_strong(expect, true)) return head + "THE RADIO IS BUSY (THE GUI'S IC-7300 DIALOG)";
	pw::Drive d;
	d.tx_gain_db = stn_.params().tx_gain_db;
	d.pska = stn_.params().pska;
	char b[160];
	std::snprintf(b, sizeof b, "WORKING ON %.1f W PEAKS (TX GAIN %+.1f DB, PSKAMPL %d)", w, d.tx_gain_db, d.pska);
	{ std::lock_guard<std::mutex> g(icp_mu_); icp_state_ = b; icp_lines_.clear(); }
	if (icp_th_.joinable()) icp_th_.join();
	hold_ptt(true);                                  // opening the radio's port clears RTS/DTR (our PTT's lines)
	icp_running_ = true; icp_done_ = false;
	icp_th_ = std::thread([this, w, d]() {
		namespace ic = radio::ic7300;
		std::vector<std::string> out;
		std::string state;
		const char *root = SIGNUM_KNOB("SIGNUM_TEST_IC7300_ROOT");   // tests: a fake /dev + /sys tree
		const auto all = ic::find(root ? root : "");
		if (all.empty()) state = "NO IC-7300 FOUND";
		else if (all.size() > 1) state = "MORE THAN ONE IC-7300: USE THE GUI OR signum --ic7300-power W --ic7300-serial N";
		else {
			util::SafePort port;
			const pw::Result r = pw::set_power(port, all[0], w, d, nullptr, [&out](const std::string &, const std::string &, int) {});
			char t[120];
			if (r.ok) std::snprintf(t, sizeof t, "SET %d/255 FOR %.1f W PEAKS (WAS %d/255)", r.after, w, r.before);
			else std::snprintf(t, sizeof t, "NOT SET (NOTHING CHANGED%s)", r.backup.empty() ? "" : "; A BACKUP WAS SAVED");
			state = t;
			out = r.lines;
			if (r.lines.empty() && !r.error.empty()) out.push_back(r.error);
			if (!r.backup.empty()) out.push_back("Backup (restores RF POWER and the USB MOD Level too): " + r.backup);
			if (r.ok) { icp_gain_ = r.gain_after; icp_gain_set_ = true; }
		}
		{ std::lock_guard<std::mutex> g(icp_mu_); icp_state_ = state; icp_lines_ = out; }
		icp_done_ = true;
	});
	return head + b + "; ICPOWER ALONE SHOWS THE RESULT";
}

void CoreImpl::icpower_service()
{
	if (!icp_running_ || !icp_done_) return;
	if (icp_th_.joinable()) icp_th_.join();
	icp_running_ = false;
	hold_ptt(false);
	radio::ic7300::power::busy() = false;
	std::lock_guard<std::mutex> g(icp_mu_);
	if (icp_gain_set_) {                             // the drive chosen: live now, and in the settings file
		icp_gain_set_ = false;
		char v[24];
		std::snprintf(v, sizeof v, "%g", icp_gain_);
		const double was = stn_.params().tx_gain_db;
		if (std::fabs(was - icp_gain_) > 1e-6) set("tx_gain", v);
		const std::string e = startup_set("tx-gain", v);
		char t[200];
		std::snprintf(t, sizeof t, "TX gain %+.1f dB -> %+.1f dB now; settings file: %s", was, icp_gain_, e.empty() ? ("tx-gain = " + std::string(v)).c_str() : ("NOT saved (" + e + ")").c_str());
		icp_lines_.push_back(t);
	}
	log_line("[ic7300] ICPower: " + icp_state_ + "\n", last_t_);
}

void CoreImpl::crypto_init(const std::string &version)
{
	crypto_.link.version = version;
	crypto_.link.modem_send = [this](const std::string &x) { st().send_text(x); };
	crypto_.link.modem_si = [this](const std::string &x) { st().send_si(x); };
	crypto_.link.modem_qrt = [this]() { st().qrt(); };
	crypto_.link.modem_abort = [this]() { st().abort_link(); };
	crypto_.link.modem_unsent = [this]() { return st().tx_unsent(); };
	crypto_.link.modem_sending = [this]() { return st().sending(); };
	crypto_.link.gqtor_ids = [this]() { return st().allow_gqtor() ? signum::gqtor::supported_ids(st().gqtor_max(), st().gqtor_min()) : std::vector<int>{}; };
	crypto_.link.path_late_ms = [this]() { return st().path_late_ms(); };   // fix 315
	crypto_.link.modem_break_in = [this]() { return st().changeover_key(fmodem::P1Station::KEY_BK); };
	crypto_.link.modem_changeover = [this]() { return st().changeover_key(fmodem::P1Station::KEY_CHO); };
	crypto_.link.log = [this](const std::string &l) { log_line("[crypto] " + l + "\n", last_t_); };
	crypto_.link.changed = [this]() { crypto_dirty_ = true; };
	crypto_.mycall = [this]() { return st().mycall(); };
	crypto_.link.mycall = [this]() { return st().mycall(); };
	crypto_.link_is_up = [this]() { return st().link_up(); };
	sh_.take_qrt = [this]() { return crypto_.link.take_qrt(); };
	sh_.held = [this]() { return crypto_.link.held(); };
	sh_.unproto_refused = [this]() {
		return crypto_.cfg.on ? std::string("*** ERROR: UNPROTO REFUSED: ENCRYPTION IS ON (a broadcast cannot be encrypted; CRYPTO OFF first)\r\n")
		     : crypto_.cfg.otp ? std::string("*** ERROR: UNPROTO REFUSED: OTP ENCRYPTION IS ON (a broadcast cannot be encrypted; CRYPTO OFF first)\r\n")
		     : crypto_.cfg.verify ? std::string("*** ERROR: UNPROTO REFUSED: THE IDENTITY CHECK IS ON (a broadcast cannot be verified; CRYPTO OFF first)\r\n") : std::string();
	};
	sh_.crypto_cmd = [this](const std::string &a) { const std::string r = crypto_.command(a); crypto_dirty_ = true; return r; };
}

void CoreImpl::log_line(const std::string &s, double t)
{
	std::string o;
	if (t >= 0) {
		char tb[24]; std::snprintf(tb, sizeof tb, "%8.3f ", t);
		size_t a = 0;
		while (a < s.size()) { size_t b = s.find('\n', a); if (b == std::string::npos) b = s.size() - 1; o += tb + s.substr(a, b - a + 1); a = b + 1; }
	} else o = s;
	if (log_out) log_out(o);
	if (on_log_) on_log_(o);
}

void CoreImpl::panel_line(const std::string &line)
{
	std::string j = line.substr(0, line.find_last_not_of('\n') + 1);
	int lit = -1;
	const auto &s = st();
	if (s.link_up()) lit = 7 + std::max(-7, std::min(7, int(std::lround(s.panel_afc_hz() / 5.0))));
	const unsigned bar = lit >= 0 ? 1u << (14 - lit) : 0u;
	if (!j.empty() && j.back() == '}') {
		j.pop_back();
		j += ",\"bar\":" + std::to_string(bar) + ",\"tune_led\":" + std::to_string(lit) +
		     ",\"freq_led\":\"" + std::string(lit >= 0 && std::fabs(s.panel_afc_hz()) > 10.0 ? "red" : "off") + "\",\"cpu\":" + health_.json(last_t_) +
		     ",\"peer\":" + sh_.peer.json() + ",\"alc\":" + sh_.alc.json() + "}";
	}
	if (sh_.tune.keyed()) {                      // the tuning tone: the transmitter is keyed (the TX lamp)
		const size_t k = j.find("\"ptt\":false");
		if (k != std::string::npos) j.replace(k, 11, "\"ptt\":true");
	}
	panel_json_ = j;
	if (on_panel_) on_panel_(panel_json_);
}

void CoreImpl::poll_load(double t)
{
	const auto &c = st().load_counters();
	if (c.late < prev_.late || c.thin < prev_.thin || c.caps < prev_.caps || c.tx_late < prev_.tx_late ||
	    c.sl1_rescue < prev_.sl1_rescue || c.fallbacks < prev_.fallbacks || c.late_bk < prev_.late_bk)
		prev_ = {};                                     // a new station (MAXErr/TXDelay/PSKAmpl rebuilt it): count from zero
	auto feed = [&](long now, long &was, CpuHealth::Kind k, double ms) {
		for (long i = 0, m = std::min(now - was, 8L); i < m; i++) health_.event(k, t, ms);
		was = now;
	};
	feed(c.late, prev_.late, CpuHealth::LATE, 0);
	feed(c.late_bk, prev_.late_bk, CpuHealth::LATE, 0);
	feed(c.thin, prev_.thin, CpuHealth::THIN, std::isnan(c.last_thin_ms) ? 0 : c.last_thin_ms);
	feed(c.caps, prev_.caps, CpuHealth::BACKOFF, 0);
	feed(c.fallbacks, prev_.fallbacks, CpuHealth::BACKOFF, 0);
	feed(c.sl1_rescue, prev_.sl1_rescue, CpuHealth::SL1, 0);
	// A transmit burst's audio is normally 4-7 ms short of its start (the audio loop waits for it,
	// well inside the playback cushion): only a wait that eats the cushion is a sign of lateness.
	if (c.last_tx_wait_ms >= kTxLateMs) feed(c.tx_late, prev_.tx_late, CpuHealth::TXLATE, c.last_tx_wait_ms);
	else prev_.tx_late = c.tx_late;
	// The CPU fallbacks (CPUadapt, scs-modem TODO 5): the modem drops CPU-bound extras while the state
	// is not OK, and says which it used.
	st().set_cpu_health(int(health_.state()));
	{
		const int m = st().cpu_fallbacks();
		std::vector<std::string> f;
		if (m & fmodem::P2Station::FB_P3_LEVELS) f.push_back("P3 packets tried at the expected level only");
		if (m & fmodem::P2Station::FB_GQ_EXTRAS) f.push_back("GQTor decode extras left out");
		if (health_.set_fallbacks(f)) panel_.last.clear();
	}
	if (load_probe && t - load_t_ >= 5.0) {
		load_t_ = t;
		double l = 0; int cores = 0;
		if (load_probe(l, cores)) health_.set_load(l, cores);
	}
}

void CoreImpl::tune_service(double t)
{
	sh_.tune.service();
	std::string l;
	if (sh_.tune.take_note(l)) log_line("[tune] " + l + "\n", t);
	if (sh_.tune.keyed() != tune_keyed_) { tune_keyed_ = sh_.tune.keyed(); panel_.last.clear(); }
	std::string c;
	if (sh_.tune.take_call(c)) {
		if (c.empty()) log_line("[tune] the scheduled tune is over\n", t);   // tune_now: no call after it
		else if (stn_.quiet()) st().connect(c);
		else log_line("[tune] the call to " + c + " not placed: the station is busy\n", t);
	}
}

// The precision of the position a sounding carries (docs/md/position.md): none, grid4, grid6, ll2..ll5.
static std::string sound_prec(const signum::sound::Frame &f)
{
	if (f.version == 2 && !f.lat.empty()) { const size_t d = f.lat.find('.'); return "ll" + std::to_string(d == std::string::npos ? 0 : f.lat.size() - d - 1); }
	return f.grid.size() >= 6 ? "grid6" : f.grid.size() >= 4 ? "grid4" : "none";
}

// The scheduler's tune (docs/md/schedule.md): TUnetone's method and tone, `secs` seconds, no call after it.
std::string CoreImpl::tune_now(int secs)
{
	if (!quiet()) return "the station is not in standby";
	if (secs <= 0) secs = sh_.tune.secs > 0 ? sh_.tune.secs : 3;   // TUnetone's seconds, else 3
	if (secs > TuneTone::kMaxS) return "tune seconds 1-" + std::to_string(TuneTone::kMaxS);
	const int keep = sh_.tune.secs;
	sh_.tune.secs = secs;
	sh_.tune.start("", stn_.config().amplitude, stn_.config().fs);
	sh_.tune.secs = keep;
	return "";
}
std::string CoreImpl::cw_id() { return st().cwid_send(double(sh_.tune.hz)); }

std::string CoreImpl::position_set(const std::string &key, const std::string &value)
{
	if (key == "precision") {
		pos::Prec p;
		if (!pos::parse_prec(value, p)) return "precision: none, grid4, grid6, ll2, ll3, ll4 or ll5 (exact)";
		pos_.prec = p;
	} else if (key == "fixed") {
		if (value.empty() || value == "none") pos_.clear_fixed();
		else if (!pos_.set_fixed(value)) return "position: LAT,LON in decimal degrees (south and west negative) or a Maidenhead locator";
	} else if (key == "units") {
		// the GPS readouts' units (docs/md/position.md): imperial (mph, ft) or metric (km/h, m)
		if (!pos_.set_units(value)) return "units: imperial (mph, ft) or metric (km/h, m)";
		panel_.gps_units = value;
	} else if (key == "from_gps") {
		// fix 322: gpsd's fix as this station's position (default off: the display only)
		if (value != "on" && value != "off") return "from_gps: on or off";
		if (!pos_.set_from_gps(value == "on")) return "the GPS position is locked off (--no-gps-position on the command line): only a restart of Signum without that option allows a GPS";
	} else if (key == "gps") {
		// gpsd at run time: "off", or HOST:PORT (HOST a name, an IPv4 address or [IPv6]); applied by the main loop
		std::string v = value.empty() ? "off" : value;
		if (v == "on") v = "127.0.0.1:2947";
		if (pos_.gps_locked() && v != "off")
			return "the GPS position is locked off (--no-gps-position on the command line): only a restart of Signum without that option allows a GPS";
		if (v != "off") {
			const size_t c = v.rfind(':');
			if (c == std::string::npos || c == 0 || c + 1 >= v.size()) return "gpsd: HOST:PORT (a name, an address or [IPv6]), or off";
			char *e = nullptr;
			const long p = std::strtol(v.c_str() + c + 1, &e, 10);
			if (*e || p <= 0 || p > 65535) return "gpsd: the port must be 1-65535";
		}
		std::lock_guard<std::mutex> l(gps_req_m_);
		gps_req_ = v;
		return "";
	} else return "unknown position setting " + key;
	position_service();
	return "";
}

// Every second (and on a change): what our soundings carry of our position. Only with a position source (--gps with
// a fix, --position); otherwise SOUNDGrid stays as the user set it.
void CoreImpl::position_service()
{
	const PositionService::Now n = pos_.now(mono_s);
	if (!n.have || !n.sends) {
		if (!pos_sent_.empty()) { pos_sent_.clear(); st().set_sound_pos("", ""); notify("position", {"", "", pos::prec_name(pos_.prec), n.source}); }
		return;
	}
	const pos::Sent s = pos_.sent(n);
	std::string key = std::string(pos::prec_name(s.prec)) + " " + s.grid + s.lat_s + "," + s.lon_s;
	if (pos::is_ll(s.prec)) { st().set_sound_pos(s.lat_s, s.lon_s); st().set_sound_grid(pos::to_grid(s.lat, s.lon, 6)); }   // the locator: for a signed sounding (version 3)
	else { st().set_sound_pos("", ""); st().set_sound_grid(s.grid); }
	if (key != pos_sent_) {
		pos_sent_ = key;
		char a[32], b[32];
		std::snprintf(a, sizeof a, "%.5f", n.lat); std::snprintf(b, sizeof b, "%.5f", n.lon);
		log_line("[position] " + n.source + " " + a + "," + b + ": soundings carry " +
		         (s.any() ? (pos::is_ll(s.prec) ? s.lat_s + "," + s.lon_s : s.grid) + " (" + pos::prec_name(s.prec) + ")" : std::string("no position (precision none)")) + "\n", last_t_);
		if (!s.any()) { st().set_sound_grid(""); notify("position", {"", "", "none", n.source}); }
		else {
			std::snprintf(a, sizeof a, "%.5f", s.lat); std::snprintf(b, sizeof b, "%.5f", s.lon);
			notify("position", {a, b, pos::prec_name(s.prec), n.source});
		}
	}
}

// The switch, for a link over an external modem (src/transport/crypto_link.hpp): encryption on = Signum's payload
// encryption (or the modem's own, wrol-xara), verify = its identity check, otp = no such link (the pads are Signum's own
// link's), off and signing = nothing.
bool CoreImpl::payload_policy(crypto::PayloadPolicy &p) const
{
#ifdef SIGNUM_AIR_CRYPTO
	const crypto::CryptoConfig &c = crypto_.cfg;
	if (c.on) p.need = crypto::PayloadPolicy::ENCRYPT;
	else if (c.verify) p.need = crypto::PayloadPolicy::VERIFY;
	else if (c.otp) {
		p.need = crypto::PayloadPolicy::REFUSE;
		p.refuse_why = "one-time-pad encryption (--encryption otp) runs on Signum's own HF link only: no link over an external modem is made "
		               "(nothing is sent in clear). Use Signum's own modem, or --encryption on for payload encryption over the other modems";
		return true;
	} else return false;
	p.trust = c.policy();
	p.pq = c.on && c.pq;
	p.compress = c.compress;
	p.sign = c.sign;
	p.wait_s = c.wait_s;
	CoreImpl *self = const_cast<CoreImpl *>(this);   // (the key store and the changed-key note are the loop's, as every crypto call)
	p.ks = &self->crypto_.keys;
	p.changed_key = [self](const std::string &call, const std::string &stored_as, const crypto::Key32 &o, const crypto::Key32 &n) {
		self->crypto_.link.note_changed_key(call, stored_as, o, n);
		self->crypto_dirty_ = true;
	};
	p.changed = [self]() { self->crypto_dirty_ = true; };   // (a key stored: the GUI's crypto status is sent again)
	return true;
#else
	(void)p;
	return false;
#endif
}

}  // namespace signum
