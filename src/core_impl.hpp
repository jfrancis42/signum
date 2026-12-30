// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// core_impl.hpp: signum::Core (src/tnc_core.hpp) over the modem: the station,
// one HostIface per stream client (the pty is client 0), the front panel, the
// listen-mode monitor. service() runs once per audio period on the loop's
// thread: it hands received text and link events to every client, writes
// the panel, and applies what is pending.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "tnc_core.hpp"
#include "host_iface.hpp"
#include "station.hpp"
#include "panel_out.hpp"
#include "monitor_thread.hpp"
#include "cpu_health.hpp"
#include "json_mini.hpp"
#include "position_service.hpp"
#include "ic7300_power.hpp"

#include <atomic>
#include <mutex>
#include <thread>
#include "crypto/crypto_control.hpp"   // every build: Signum's plaintext compression; encryption only with SIGNUM_AIR_CRYPTO

namespace signum {

class CoreImpl : public Core {
public:
	CoreImpl(const fmodem::P2Config &cfg, const HostParams &par, const std::string &version);
	~CoreImpl() override
	{
		mon_.stop();
		if (rx_trace_) std::fclose(rx_trace_);
		if (icp_th_.joinable()) icp_th_.join();
		if (icp_running_) { radio::ic7300::power::busy() = false; hold_ptt(false); }
	}

	Station &station() { return stn_; }
	TuneTone &tune() { return sh_.tune; }
	PeerId &peer() { return sh_.peer; }
	// The ALC warning (src/alc_warn.hpp): the audio loop tells it when our transmitter keys and unkeys.
	AlcWarn &alc() { return sh_.alc; }
	void alc_key(bool keyed)
	{
		const fmodem::P2Station &s = stn_.st();
		sh_.alc.key(keyed, s.link_up() ? s.link_plevel() : 0, s.speed_level(), double(stn_.params().tx_gain_db), last_t_);
	}

	// ---- the audio loop's side: one sample in, one out, and the key ---------------------
	// The modem's, except while the tuning tone before our call sounds (src/tune_tone.hpp):
	// then the tone goes out, and the modem keeps its clock hearing silence (not our own tone
	// through a loopback, nor a call it could not answer while we transmit).
	int16_t tick(int16_t rx)
	{
		if (!sh_.tune.active()) return st().tick(rx);
		(void)st().tick(0);
		return sh_.tune.tick();
	}
	bool key() const { return stn_.st().ptt() || sh_.tune.keyed(); }   // the transmitter keyed (the modem or the tuning tone)
	fmodem::P2Station &st() { return stn_.st(); }

	// ---- CPU health (src/cpu_health.hpp): is this computer keeping up --------------------
	CpuHealth &health() { return health_; }
	// The audio loop's own signs of lateness (the modem's counters are polled in service()).
	// n: samples so far at 9600 Hz. Real-time (ALSA) runs only.
	void cpu_event(CpuHealth::Kind k, uint64_t n, double ms = 0) { health_.event(k, double(n) / 9600.0, ms); }
	// Set by the program: the load average over 1 minute and the core count (false: unknown);
	// read every 5 s of audio time, never in the modem.
	std::function<bool(double &, int &)> load_probe;

	// ---- the loop's side ---------------------------------------------------------
	// Once per audio period (n: samples so far at 9600 Hz; rx/tx: this period's audio).
	void service(uint64_t n, const int16_t *rx, const int16_t *tx, size_t len);
	void training_service(double t) { last_t_ = t; position_service(); }   // training (docs/md/training.md): no audio, no modem: only this, every second
	// The front panel's frequency readout (the PTT's rig control, src/radio/ptt.hpp): the program reads it only in
	// standby (no call, no link, no tuning tone) and passes it here (Hz; -1: no rig control, 0: not known).
	bool rig_standby() { return !st().link_up() && !st().setting_up() && !sh_.tune.keyed(); }
	void rig_freq(double hz) { panel_.rig_hz = hz; }
	double rig_hz() const override { return panel_.rig_hz; }   // the panel's current frequency (0 if unknown)
	void gps_units(const std::string &u) { panel_.gps_units = u; }   // --gps-units
	void gps_data(const std::string &fix_json) { panel_.gps_fix = fix_json; }   // the GPS readouts' fix ("" = none)
	void gps_color(const std::string &c) { panel_.gps = c; }   // the GPS status lamp (--gps), from gpsd
	// Log lines (the modem's, the hosts'): to stdout (the program) and the front ends.
	std::function<void(const std::string &)> log_out;

	// ---- Core --------------------------------------------------------------------
	std::string version() const override { return "Signum " + version_; }
	std::string mycall() const override { return stn_.st().mycall(); }
	const std::string &panel_json() const override { return panel_json_; }
	void on_panel(std::function<void(const std::string &)> f) override { on_panel_ = std::move(f); }
	int attach(const std::string &name) override
	{
		const int id = next_id_++;
		hosts_[id].reset(new HostIface(sh_));
		log_line("[client] " + std::to_string(id) + " attached (" + name + ")\n");
		return id;
	}
	void detach(int c) override { if (c != 0 && hosts_.erase(c)) log_line("[client] " + std::to_string(c) + " detached\n"); }
	void input(int c, const uint8_t *p, size_t n) override { auto it = hosts_.find(c); if (it != hosts_.end()) it->second->input(p, n); }
	std::string take_output(int c) override { auto it = hosts_.find(c); return it == hosts_.end() ? std::string() : it->second->take_out(); }
	bool host_mode(int c) const override { auto it = hosts_.find(c); return it != hosts_.end() && it->second->host_mode(); }
	std::string command(const std::string &line) override { return hosts_.at(0)->command(line); }
	void connect(const std::string &call) override
	{
		std::string c = call;
		for (auto &x : c) x = char(std::toupper(uint8_t(x)));
		sh_.last_call = c; sh_.calling = (c.size() > 1 && (c[0] == '!' || c[0] == ';')) ? c.substr(1) : c;
		if (sh_.tune.active() || st().link_up() || st().setting_up()) return;
		we_placed_ = true;                             // the next link is ours (not gated by --allow-calls)
		sh_.place_call(c);
	}
	// (held encrypted data goes first.) No link: nothing, as the console's D (before, the request stayed pending
	// in the modem and ended the NEXT link at once).
	void disconnect() override
	{
		if (sh_.tune.cancel()) return;
		if (!st().link_up() && !st().setting_up() && !st().unproto()) return;
		if (!(sh_.take_qrt && sh_.take_qrt())) st().qrt();
	}
	void abort() override { if (!sh_.tune.cancel()) st().abort_link(); }
	void send(const std::string &text) override { if (sh_.link_send) sh_.link_send(text); else st().send_text(text); }
	bool changeover(bool break_in_only) override
	{
		if (!st().link_up()) return false;
		return st().changeover_key(break_in_only ? fmodem::P1Station::KEY_BK : fmodem::P1Station::KEY_BK | fmodem::P1Station::KEY_CHO);
	}
	std::string link_json() const override;
	void on_rx(std::function<void(const std::string &)> f) override { on_rx_.push_back(std::move(f)); }
	LinkState link_state() const override;
	void set_answer_calls(bool on) override { answer_calls_ = on; st().set_answer(on); }
	// --allow-calls: only answer incoming calls from these stations (base call sign, SSID ignored). Empty = all.
	void set_allow_calls(const std::vector<std::string> &calls) override
	{
		allow_calls_.clear();
		for (std::string c : calls) { for (auto &ch : c) ch = char(std::toupper((unsigned char)ch)); std::string b = c.substr(0, c.find('-')); if (!b.empty()) allow_calls_.insert(b); }
	}
	bool call_allowed(const std::string &call) const
	{
		if (allow_calls_.empty()) return true;
		std::string b = call.substr(0, call.find('-'));
		for (auto &ch : b) ch = char(std::toupper((unsigned char)ch));
		return !b.empty() && allow_calls_.count(b) != 0;
	}
	void log(const std::string &line) override { log_line(line, last_t_); }
	void on_link(std::function<void(bool, const std::string &)> f) override { on_link_ = std::move(f); }
	void on_log(std::function<void(const std::string &)> f) override { on_log_ = std::move(f); }
	void on_monitor(std::function<void(const std::string &, const std::string &)> f) override { on_monitor_ = std::move(f); }
	void on_sounding(std::function<void(const std::string &, const std::vector<std::string> &)> f) override { on_sounding_.push_back(std::move(f)); }
	void on_audio(std::function<void(const int16_t *, const int16_t *, size_t)> f) override { on_audio_ = std::move(f); }
	std::string settings_json() const override;
	std::string set(const std::string &key, const std::string &v) override;
	// The startup settings shown by settings_json (the program fills them).
	std::string alsa, ptt, pty;
	double max_key_s = 90;                                 // the key-down watchdog (s)
	std::function<void(double)> on_max_key;                // the program: change the PTT watchdog
	// The settings file (the program provides them: src/start_config.hpp).
	std::function<std::string()> startup_json_fn;
	std::function<std::string(const std::string &, const std::string &)> startup_set_fn;
	// The on-air layer, in every build (its plaintext compression: the station setting compress_plain, CRYPTO
	// STATUS / PLAINCOMPRESS); encryption, verify and OTP only in an encryption build, which alone has the "crypto"
	// API and the key store here (a build without it: the TCP transports keep their own).
	crypto::CryptoControl &crypto() { return crypto_; }
#ifdef SIGNUM_AIR_CRYPTO
	bool crypto_built() const override { return true; }
	crypto::KeyStore *key_store() override { return &crypto_.keys; }
	std::string crypto_status() const override { return crypto_.status_json(); }
	std::string crypto_request(const std::string &j) override
	{
		jsonm::Value v;
		if (!jsonm::parse(j, v) || v.kind != jsonm::Value::OBJ) return "\"ok\":false,\"text\":\"not a JSON object\"";
		const std::string r = crypto_.request(v);
		crypto_dirty_ = true;
		return r;
	}
	void on_crypto(std::function<void()> f) override { on_crypto_ = std::move(f); }
#endif
	std::string link_protection() const override
	{
		if (crypto_.link.state() != crypto::LinkCrypto::SECURE) return "";
		if (crypto_.link.verifying()) return "link-verify";
		if (crypto_.cfg.otp) return "link-otp";
		return crypto_.cfg.on ? "link" : "";   // (plaintext compression only: no protection)
	}
	bool payload_policy(crypto::PayloadPolicy &p) const override;   // core_impl.cpp
	std::string startup_json() const override { return startup_json_fn ? startup_json_fn() : Core::startup_json(); }
	std::string startup_set(const std::string &k, const std::string &v) override { return startup_set_fn ? startup_set_fn(k, v) : Core::startup_set(k, v); }
	bool quiet() const override { return stn_.quiet() && !sh_.tune.active(); }
	std::function<void(bool)> on_hold_ptt;                 // the program: hold the PTT unkeyed
	void hold_ptt(bool h) override { if (on_hold_ptt) on_hold_ptt(h); }

	// ---- the scheduler's hooks (src/sched/, docs/md/schedule.md) ----
	std::string tune_now(int secs) override;
	std::string cw_id() override;
	std::string sound_now(const std::string &chan) override { return st().sound_send(chan); }
	std::string ale_now(char type, const std::string &to, const std::string &chan, int snr) override { return st().ale_send(type, to, chan, snr); }
	bool sound_rx() const override { return stn_.st().sound_rx(); }
	void set_sound_rx(bool on) override { st().set_sound_rx(on); }
	void set_sound_signer(std::function<std::string(const std::string &, int64_t)> f) override { st().set_sound_signer(std::move(f)); }
	void set_sound_rx_signed(bool on) override { st().set_sound_rx_signed(on); }
	std::string rig_endpoint_spec;                         // the program: the rigctld the frequency is set through
	std::string rig_endpoint() const override { return rig_endpoint_spec; }
	std::function<bool(const std::string &, int)> rig_hold_fn;   // the program: RigHold::override (false: no hold runs)
	bool rig_hold_override(const std::string &mode, int power) override { return rig_hold_fn && rig_hold_fn(mode, power); }
	bool answering() const override { return answer_calls_; }
	double sound_hz() const override { return stn_.st().sound_hz(); }
	void tune_params(int &hz, int &method) const override { hz = sh_.tune.hz; method = sh_.tune.method; }
	std::function<void(const std::string &, const std::vector<std::string> &)> notify_fn;   // the program: --on-event and --mqtt
	void notify(const std::string &e, const std::vector<std::string> &a) override { if (notify_fn) notify_fn(e, a); }
	void set_sched_cmd(std::function<std::string(const std::string &)> f) override { sh_.sched_cmd = std::move(f); }
	void set_beacon_cmd(std::function<std::string(const std::string &)> f) override { sh_.beacon_cmd = std::move(f); }
	// ---- this station's position (src/util/position_service.hpp) ----
	PositionService &position() { return pos_; }
	double mono_s = 0;                                     // the program's monotonic clock (s), for the GPS fix's age
	std::string position_json() const override { return pos_.json(mono_s); }
	// a gpsd change from the GUI/API (position_set gps): taken by the main loop, which owns the reader
	bool take_gps_request(std::string &spec) { std::lock_guard<std::mutex> l(gps_req_m_); if (gps_req_.empty()) return false; spec.swap(gps_req_); gps_req_.clear(); return true; }
	std::mutex gps_req_m_;
	std::string gps_req_;
	std::string position_set(const std::string &key, const std::string &value) override;

private:
	// ---- ICPower W: the IC-7300's RF POWER for a wanted P2/P3 peak (src/radio/ic7300_power.hpp, the model only) ----
	// Runs on a thread of its own (CI-V takes seconds) with the PTT held unkeyed; ICPower alone shows the result.
	std::thread icp_th_;
	std::atomic<bool> icp_done_{false};
	bool icp_running_ = false;
	std::mutex icp_mu_;
	std::vector<std::string> icp_lines_;
	std::string icp_state_ = "NOT ASKED";
	double icp_gain_ = 0;                                // the TX gain the job chose (applied on the loop's thread)
	bool icp_gain_set_ = false;
	std::string icpower_cmd(const std::string &arg);
	void icpower_service();                               // on the loop's thread: the job's end
	void crypto_init(const std::string &version);
	crypto::CryptoControl crypto_;
	bool crypto_dirty_ = false;
	std::function<void()> on_crypto_;
	FILE *rx_trace_ = nullptr;
	FILE *rx_audio_ = nullptr;
	void log_line(const std::string &s, double t = -1);
	// The panel line (PanelOut's JSON + "t"), plus the tuning indicator: 15 LEDs, the centre
	// one (7) for no offset, one LED per 5 Hz [inferred: the reference unit lights one LED per step of
	// its tuning error; the step size is assumed], none while no signal is tracked.
	// "bar" carries it too: bit 14 - i = LED i of 15 (front ends read tune_led / freq_led first).
	void panel_line(const std::string &line);

	// Turns the modem's cumulative load counters (P2Station::load_counters) into health events.
	void poll_load(double t);

	// The peer marker (src/peer_id.hpp): this link's state from the moment the modem has it up; the marker
	// once, while we hold the sending direction (host_text: just before the host's text for the link).
	// With encryption on, its own record is the marker.
	void peer_begin()
	{
		if (sh_.peer.begun() || !st().link_up()) return;
		crypto_.cfg.announce = sh_.peer.marker;      // plaintext compression is offered only with the marker on
		const bool record = crypto_.cfg.sends_record(st().link_plevel());   // encryption, verify, OTP or plaintext compression
		sh_.peer.begin(st().link_plevel(), record);
		last_marker_send_t_ = -100;                  // fresh link: let the marker (re)send logic run from scratch
		marker_tries_ = 0;
		last_bk_req_t_ = -100;                       // fresh link: the slave's break-in-to-send-marker logic too
		bk_marker_tries_ = 0;
		sent_heard_ = false;
		heard_acked_ = false;
	}
	void peer_marker(bool host_text)
	{
		peer_begin();
		if (!sh_.peer.due() || !st().link_up() || !(host_text || st().sending())) return;
		const std::string mb = PeerId::marker_body(version_,
		    st().allow_gqtor() ? signum::gqtor::supported_ids(st().gqtor_max(), st().gqtor_min()) : std::vector<int>{}, "",
		    sh_.peer.kind() == PeerId::SIGNUM,    // h1: we already have theirs, so they can stop re-sending
		    st().master() ? st().path_late_ms() : 0);   // fix 315: the caller's reading of the callee's answers
		st().send_si(mb, /*priority=*/true);           // jump the marker ahead of any queued bulk host text
		if (sh_.peer.kind() == PeerId::SIGNUM) sent_heard_ = true;
		sh_.peer.sent();
		last_marker_send_t_ = last_t_;
		marker_tries_++;
		log_line("[peer] marker sent (" + mb + ")" + (marker_tries_ > 1 ? " [retry " + std::to_string(marker_tries_ - 1) + "]" : "") + "\n", last_t_);
	}

	// The tuning tone (src/tune_tone.hpp): its log lines, the panel when it keys or unkeys, and the
	// call once the tone and the gap after it are over.
	void tune_service(double t);

	static constexpr double kTxLateMs = 15.0;
	// Robust capability-marker exchange over half-duplex: re-send the marker at most this often, up to this
	// many times, until the peer is identified (see service() and peer_id.hpp).
	static constexpr double kMarkerRetryS = 3.0;
	static constexpr int kMarkerMaxTries = 10;
	double last_marker_send_t_ = -100;
	int marker_tries_ = 0;
	// Slave break-in to send our own capability marker on a one-way link (fix #2, see service()): bounded and
	// throttled, so a quiet link is nudged only a few times and the P3 cadence is barely disturbed.
	static constexpr double kBkMarkerRetryS = 4.0;
	static constexpr int kBkMarkerMaxTries = 4;
	double last_bk_req_t_ = -100;
	int bk_marker_tries_ = 0;
	bool bk_marker_turn_ = false;
	bool sent_heard_ = false;                    // a marker of ours carrying h1 has gone out on this link
	bool heard_acked_ = false;                   // ...and the peer acknowledged it: it has ours AND knows we have theirs
	bool tune_keyed_ = false;
	Station stn_;
	CpuHealth health_;
	fmodem::P2Station::LoadCounters prev_;
	double last_t_ = 0, load_t_ = -100;
	HostShared sh_;
	std::string version_;
	std::map<int, std::unique_ptr<HostIface>> hosts_;
	int next_id_ = 1;
	PanelOut panel_;
	std::string panel_json_;
	MonitorThread mon_;
	bool listen_was_ = false;
	bool gqtor_was_on_ = false;                     // edge-detect GQTor being toggled on mid-link (re-send the marker)
	// Callsigns of GQTor-capable Signums we have linked with (GQCall KNOWN calls them with a direct GQTor call):
	// one per line in gqtor-peers, in $SIGNUM_KEY_DIR if set (the tests), else the config directory.
	std::set<std::string> gq_known_;
	std::string gq_known_path_;
	void gq_known_load();
	void gq_known_sync();
	std::function<void(const std::string &)> on_panel_, on_log_;
	std::vector<std::function<void(const std::string &)>> on_rx_;
	bool answer_calls_ = true;                      // set_answer_calls (applied again after a station rebuild)
	std::set<std::string> allow_calls_;             // --allow-calls: base call signs we answer (empty = all)
	bool we_placed_ = false;                        // we placed the current/last call (not an incoming one)
	std::function<void(bool, const std::string &)> on_link_;
	std::string last_reason_, last_call_;           // the last link's end and call (link_json)
	std::function<void(const std::string &, const std::string &)> on_monitor_;
	std::vector<std::function<void(const std::string &, const std::vector<std::string> &)>> on_sounding_;
	std::function<void(const int16_t *, const int16_t *, size_t)> on_audio_;
	PositionService pos_;
	std::string pos_sent_;                          // what the soundings carry now (a change: the "position" event)
	void position_service();                        // every second: our position into the soundings
};

}  // namespace signum
