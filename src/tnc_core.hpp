// tnc_core.hpp: the interface between signum's core (the modem, the reference unit
// command interpreter, audio, PTT, the pty) and its front ends (WebSocket
// server, web GUI, TUI, the command shell on a WebSocket).
//
// Threading: the core runs one loop (the audio loop; in FIFO mode the
// lockstep loop). EVERY call below is made on that loop's thread, from a
// front end's pump() (called by the loop about every 2.5 ms, never while a
// sample is being computed), and every callback is invoked on it too. A
// front end with threads of its own (ws_server.hpp's) hands data across
// with its own queues, as the WebSocket server does (post/commit/take).
// pump() must never block: the audio loop's timing is the modem's.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace signum::crypto { class KeyStore; struct PayloadPolicy; }

namespace signum {

class Core {
public:
	virtual ~Core() = default;

	// ---- identity --------------------------------------------------------------
	virtual std::string version() const = 0;          // "Signum 0.1.0"
	virtual std::string mycall() const = 0;

	// ---- the front panel / status ------------------------------------------------
	// The panel state: one JSON object, the format src/util/panel_out.hpp
	// writes for the modem ({"src":"cpp","modem":"signum","text":..,"leds":{..},
	// "mode":{..},"detail":{..},"bar":..,"t":..}), so tui/signum-tui and the
	// GUI's render() read it unchanged. Empty until the first update.
	virtual const std::string &panel_json() const = 0;
	// Called with the new JSON whenever it changes (at most every 50 ms).
	virtual void on_panel(std::function<void(const std::string &json)> f) = 0;

	// ---- stream clients: the command interpreter, exactly as on the pty --------------
	// Each client gets its own interpreter state (terminal mode, cmd: prompt,
	// JHOST1/JHOST4 host mode, its own host-mode queues), as a second serial
	// port would. Received text and link events are delivered to every client
	// (each formats them for its own mode). Bytes in: the client's typing or
	// host frames; bytes out: everything the TNC would send on its serial port.
	// The pty is client 0. Returns the client id (> 0).
	virtual int attach(const std::string &name) = 0;
	virtual void detach(int client) = 0;
	virtual void input(int client, const uint8_t *p, size_t n) = 0;
	virtual std::string take_output(int client) = 0;   // bytes for the client (may hold 0xAA... in host mode)
	virtual bool host_mode(int client) const = 0;       // in JHOST1/JHOST4

	// ---- one-shot commands and the link --------------------------------------------
	// One terminal command line, answered with the text the terminal would show
	// (no prompt). JHOST is refused here (host mode belongs to a stream client).
	virtual std::string command(const std::string &line) = 0;
	virtual void connect(const std::string &call) = 0;  // as "C CALL"
	virtual void disconnect() = 0;                      // orderly (as "D")
	virtual void abort() = 0;                           // at once (as "DD")
	virtual void send(const std::string &text) = 0;     // text for the link (CR = new line)
	// The host's Ctrl-Y (host mode %O): break in while receiving, change over while sending; with
	// break_in_only (%I) only the break-in. false: nothing to do now (no link, or not built in).
	virtual bool changeover(bool /*break_in_only*/) { return false; }
	// The link now, one JSON object (src/web/README.md "link_status"): {"state":"standby|calling|connected",
	// "call","role":"caller|callee|"","plevel","level","unsent","unacked","held","rx_bytes","tx_bytes",
	// "link_s","reason"}; "" when not provided.
	virtual std::string link_json() const { return ""; }
	// The link now, as values (the VARA-style interface, src/vara.hpp, polls it every period).
	struct LinkState {
		enum State { STANDBY, CALLING, CONNECTED } state = STANDBY;   // CALLING: a call being placed or answered
		bool caller = false;          // we placed the call (CALLING, CONNECTED)
		int plevel = 0;               // 1-3 while CONNECTED
		std::string remote;           // the other station (CALLING, CONNECTED)
		size_t tx_pending = 0;        // bytes given to the link and not yet acknowledged (held, unsent, unacked)
		int busy = -1;                // the channel in standby: 1 busy, 0 free; -1 not evaluated (a link)
		bool transmitting = false;    // the modem keys the transmitter now
		bool snr_valid = false;       // snr_db: the received signal's SNR on a link
		double snr_db = 0;
		size_t rx_bytes = 0, tx_bytes = 0;   // cumulative for the current link (0 in standby)
	};
	virtual LinkState link_state() const { return LinkState(); }
	// Answer incoming calls (the default) or not (VARA's LISTEN OFF); kept across station rebuilds.
	virtual void set_answer_calls(bool) {}
	// Only answer incoming calls from these stations (base call sign; empty = any). --allow-calls.
	virtual void set_allow_calls(const std::vector<std::string> &) {}
	// A line for the modem's log (written off the loop's thread, as the modem's own lines).
	virtual void log(const std::string &) {}

	// ---- events -----------------------------------------------------------------
	// on_rx adds a listener (the GUI's and the VARA interface's both receive the text); the others replace.
	virtual void on_rx(std::function<void(const std::string &text)> f) = 0;          // received link text
	virtual void on_link(std::function<void(bool up, const std::string &call)> f) = 0;
	virtual void on_log(std::function<void(const std::string &line)> f) = 0;          // the modem's log lines
	virtual void on_monitor(std::function<void(const std::string &who, const std::string &text)> f) = 0;   // listen mode
	// A decoded sounding (SOUNDRx, docs/md/sounding.md): its JSON object and the --on-event/MQTT arguments
	// (call, grid, channel, S/N dB, offset Hz). Adds a listener (the GUI and the main loop both take them).
	virtual void on_sounding(std::function<void(const std::string &json, const std::vector<std::string> &args)>) {}
	// Audio as the modem hears it and sends it, 9600 Hz mono, one period at a time (waterfall).
	virtual void on_audio(std::function<void(const int16_t *rx, const int16_t *tx, size_t n)> f) = 0;

	// ---- settings (the GUI's Configure tab) -------------------------------------------
	// {"mycall":..,"mylevel":1-4 (4 = GQTor on),"tone_lo":..,"tone_hi":..,"mode":0-2,"listen":0/1,
	//  "maxerr":..,"txdelay":..,"pska":..,"fska":..,"cpu_adaptive":0/1,"p3_long_ceiling":0-6 (read only),
	//  "tune_s","tune_hz","tune_db","tx_gain","max_key","pduplex":0/1,"pdtimer":2-30,"cmsg","status","escchr","qrtchr","bkchr","chochr","urep",
	//  "alsa":..,"ptt":..,"pty":..}
	virtual std::string settings_json() const = 0;
	// Apply one key from settings_json (the station keys only): the interpreter answer, or "*** ERROR: ...".
	virtual std::string set(const std::string &key, const std::string &value) = 0;

	// ---- the settings file (src/start_config.hpp): what applies at the next start ------------
	// {"file":PATH or "","read":bool,"values":{option:value},"running":{option:value},"options":[every option the file takes]};
	// logins as "***".
	virtual std::string startup_json() const { return "{\"file\":\"\",\"read\":false,\"values\":{},\"running\":{}}"; }
	// Set one option in the file (value "" removes it): "" or why not.
	virtual std::string startup_set(const std::string &, const std::string &) { return "no settings file"; }

	// ---- the radio's own set-up (the GUI's IC-7300 set-up, src/radio/ic7300.hpp) ----------------------
	// No link, no link being set up, no unproto and no tuning tone: nothing that keys the transmitter.
	virtual bool quiet() const { return true; }
	// While held, the PTT never keys (a call answered meanwhile goes unanswered): the radio's settings are
	// being changed.
	virtual void hold_ptt(bool) {}

	// ---- the scheduler's hooks (src/sched/, docs/md/schedule.md) -------------------------------------------
	// A tune now, with no call after it (TUnetone's method, `secs` seconds): "" when started, else why not.
	virtual std::string tune_now(int /*secs*/) { return "not available"; }
	// The CW ID alone now (after a tune with no transmission of ours after it, 97.119): "" when queued, else why not.
	virtual std::string cw_id() { return "not available"; }
	// One sounding now on channel `chan` ("" = SOUNDChan): "" when queued, else why not (SOUND's own checks).
	virtual std::string sound_now(const std::string & /*chan*/) { return "not available"; }
	virtual std::string ale_now(char /*type*/, const std::string & /*to*/, const std::string & /*chan*/, int /*snr*/) { return "not available"; }
	virtual bool sound_rx() const { return false; }           // SOUNDRx
	virtual void set_sound_rx(bool) {}
	// Signed soundings (docs/md/sounding.md "Signed soundings"): the signer gives a sounding's 9-byte trailer for
	// (its version-1 text, its unix time), "" = unsigned; with_signed: receivers also look for signed soundings.
	virtual void set_sound_signer(std::function<std::string(const std::string &, int64_t)>) {}
	virtual void set_sound_rx_signed(bool) {}
	// The radio's frequency as the core polls it (--ptt rig: / --rig-freq), Hz; 0 = not polled or unknown.
	virtual double rig_hz() const { return 0; }
	// The rigctld the radio's frequency is set through ("HOST:PORT"; "" = none known).
	virtual std::string rig_endpoint() const { return ""; }
	// A mode / RF POWER hold for the frequency the scheduler moves to (--rig-mode/--rig-power's machinery). true: a
	// hold runs and applies them (in standby); false: none runs (the caller sets them itself). Empty / 0 = the
	// hold's own (or none).
	virtual bool rig_hold_override(const std::string & /*mode*/, int /*power_pct*/) { return false; }
	virtual bool answering() const { return true; }          // the station answers calls
	virtual double sound_hz() const { return 1500; }         // SOUNDHz
	virtual void tune_params(int &hz, int &method) const { hz = 1500; method = 0; }   // TUnetone's tone and method (0 auto, 1 tone, 2 radio)
	// An event for --on-event and --mqtt (as the core's own: "schedule", "position", ...).
	virtual void notify(const std::string & /*event*/, const std::vector<std::string> & /*args*/) {}
	// The console's SCHED command (answered by the scheduler, which lives in the front end).
	virtual void set_sched_cmd(std::function<std::string(const std::string &)>) {}
	// The console's BEACON command (answered by the beacon service, src/transport/beacon.hpp, in the front end).
	virtual void set_beacon_cmd(std::function<std::string(const std::string &)>) {}
	// ---- this station's position (docs/md/position.md) ----
	// {"have":bool,"lat","lon","source":"gps|fixed|grid|none","fix":"...","precision":"grid4",...,"sent":{...}}
	virtual std::string position_json() const { return "{\"have\":false}"; }
	// Set "precision" (none/grid4/grid6/ll2/ll3/ll4/ll5) or "fixed" (LAT,LON or a locator; "" clears): "" or why not.
	virtual std::string position_set(const std::string & /*key*/, const std::string & /*value*/) { return "not available"; }

	// ---- the on-air layer (src/crypto/, docs/md/encryption.md): Signum's plaintext compression in every build,
	// encryption only when built with it ---------------------------------------------------------------------
	// false: built without ./configure --enable-encryption (SIGNUM_NO_CRYPTO): no encryption code, options or
	// commands; the front ends hide every encryption control (the WebSocket hello's "crypto": false). The status
	// and requests below still carry the plaintext compression (compress_plain).
	virtual bool crypto_built() const { return false; }
	// The whole state as JSON (src/web/README.md "crypto"); "" when the core has no such layer.
	virtual std::string crypto_status() const { return ""; }
	// One {"type":"crypto","op":...} request (its JSON text): the reply's fields ("ok", "text", ...).
	virtual std::string crypto_request(const std::string &) { return "\"ok\":false,\"text\":\"not built with encryption\""; }
	// Called (on the loop's thread) whenever the state changed.
	virtual void on_crypto(std::function<void()>) {}
	// The station's key store (src/crypto/keys.hpp) when the core holds one (an encryption build: one key
	// directory, one lock); null otherwise, and the front end opens its own for the TCP transports.
	virtual crypto::KeyStore *key_store() { return nullptr; }
	// How Signum's own radio link is protected now (src/transport/transport.hpp Info::protection): "link", "link-verify"
	// or "link-otp" while its encryption, identity check or one-time pad is up; "" otherwise.
	virtual std::string link_protection() const { return ""; }
	// What the switch asks for on a link over an external modem (src/crypto/payload_channel.hpp, docs/md/encryption.md
	// "Over every modem: native or payload"): false = nothing (the switch off or signing; links in clear).
	virtual bool payload_policy(crypto::PayloadPolicy &) const { return false; }
};

// ---- what the front ends provide (src/web/frontend.cpp; src/frontend_none.cpp
// when there is none) ----------------------------------------------------------------
// The program's argument loop offers each argument to frontend_arg first: it
// consumes it (and its value: advance i) and returns true, or returns false.
bool frontend_arg(int &i, int argc, char **argv);
bool frontend_modem_only();   // --modem-only (docs/md/modem-only.md): read after the arguments
void frontend_usage(FILE *f);                         // its lines for --help
bool frontend_start(Core &core, std::string &err);    // after the core is up; false: exit with err
void frontend_pump(Core &core);                       // every loop period (~2.5 ms), on the loop's thread
void frontend_stop();                                 // at exit

}  // namespace signum
