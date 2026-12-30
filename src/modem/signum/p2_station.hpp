// P2 ARQ station, C++17.
//
// The timing and behaviour here were measured against reference firmware V.4.1r
// (emulated, confirmed against the real unit); see the protocol description section 3.
//
//   Link set-up runs in P1 FSK (200 Bd): call -> CS1; the caller then
//   sends a P1 data packet "1<mycall>\r" with status bit 4 (0x11) = "P2?";
//   a P2 station answers with the 12-bit code 0x6A9 instead of a CS, and
//   the caller's next transmission (1.286 s after its P1 packet) is PSK.
//
//   PSK link: two carriers (tone pair), 10 ms pulses; data packets are
//   short (82 pulses, 1.25 s cycle) or long (330 pulses, 3.75 s cycle),
//   coded per p2_codec.hpp at speed level 1-4 (the header tells which).
//   Control signals: 22 pulses of DBPSK, the same bits on both carriers.
//     P / Q   acknowledgements, alternating (P, X, P, X ...)
//     R       = acknowledgement in the X position + toggle long packets
//     S       = acknowledgement in the X position + speed up one level
//     T       = speed down (sent after repeated failures)
//   A break-in (the receiver takes the link) is a packet whose header is a
//   24-pulse DBPSK pattern followed by 56 data pulses (7 per row).
//   Status byte: counter (bits 0-1), 0x20 more data follows, 0x40 over.
//
//   Timing (burst starts): the callee answers 0.879 s after the start of the
//   burst it answers, the caller 0.971 s; a station sending data sends its
//   next packet 1.25 s (long: 3.75 s) after its previous one.
//
// Same interface as P1Station: tick() once per sample.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <pthread.h>
#include <sched.h>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <set>
#include <string>
#include <vector>

#include "crc16.hpp"
#include "fsk_discriminator.hpp"
#include "compress.hpp"
#include "gqtor_stream.hpp"
#include "p2_codec.hpp"
#include "p3_modem.hpp"
#include "p3_rx.hpp"
#include "freq_search.hpp"
#include "p3_long.hpp"
#include "p3_unproto_rx.hpp"
#include "p3_papr.hpp"
#include "p1_station.hpp"
#include "gqtor_corpus.hpp"   // GQTOR_CORPUS: the link receiver's decodes recorded for an offline A/B
#include "gqtor_link.hpp"   // GQTor waveform mode (framing + stream sync on top of the rung-aware codec)
#include "features.hpp"
#include "busy_detector.hpp"
#include "rx_meter.hpp"
#include "sounding.hpp"     // the narrow sounding (p2_station_sound.cpp, docs/md/sounding.md)
#include "knobs.hpp"

namespace fmodem {

// Fixed decode threads, started once. Creating a thread per decode costs
// the audio loop dearly under mlockall(MCL_FUTURE) (each new 8 MB stack is
// locked and faulted in while the process's memory map is held). Priority:
// par::set_worker_sched (FIFO 20 below the audio loop's 80). Tasks are
// taken in submission order, so a task may wait on one submitted before it
// (never after: that could deadlock). With 0 threads (small targets, see
// SIGNUM_DECODE_THREADS) a task runs at once, in the caller.
#ifndef SIGNUM_DECODE_THREADS
#define SIGNUM_DECODE_THREADS 4
#endif
class DecodePool {
public:
	explicit DecodePool(int n)
	{
		par::pool();   // the compute pool's threads too, now: not on the first decode while audio runs
		const bool bg = par::background_thread();   // made by the listen monitor: its workers at normal priority
		for (int i = 0; i < n; i++)
			th_.emplace_back([this, bg] {
				par::set_worker_sched(bg);
				for (;;) {
					std::function<void()> f;
					{
						std::unique_lock<std::mutex> lk(m_);
						cv_.wait(lk, [this] { return stop_ || !q_.empty(); });
						if (q_.empty()) return;
						f = std::move(q_.front()); q_.pop_front();
					}
					f();
				}
			});
	}
	~DecodePool()
	{
		{ std::lock_guard<std::mutex> lk(m_); stop_ = true; }
		cv_.notify_all();
		for (auto &t : th_) t.join();
	}
	int size() const { return int(th_.size()); }
	// The deterministic simulator link (P2Config::det): every task runs at once, in the caller, in submission
	// order, whatever the thread count. size() is unchanged, so the code paths are the real-time ones.
	void set_inline(bool on) { inline_ = on; }
	// urgent: to the front of the queue (our transmit audio, due within
	// ~50 ms: behind two queued decodes it was late, 2026-10-18). Safe with
	// the ordering rule: no task ever waits on an urgent one.
	template <class F> auto submit(F f, bool urgent = false) -> std::future<decltype(f())>
	{
		auto t = std::make_shared<std::packaged_task<decltype(f())()>>(std::move(f));
		auto fut = t->get_future();
		if (th_.empty() || inline_) { (*t)(); return fut; }
		{
			std::lock_guard<std::mutex> lk(m_);
			if (urgent) q_.emplace_front([t] { (*t)(); }); else q_.emplace_back([t] { (*t)(); });
		}
		cv_.notify_one();
		return fut;
	}
private:
	std::mutex m_;
	std::condition_variable cv_;
	std::deque<std::function<void()>> q_;
	std::vector<std::thread> th_;
	bool stop_ = false;
	bool inline_ = false;
};

// Shift audio up by df Hz (single sideband: a centred Hilbert FIR, 95 taps; the burst is
// whole, so the filter costs no delay); `start` keeps the phase on the absolute sample clock.
// ssb_shift_range: output samples [i0, i1) of a burst of n samples into y; it reads a up to
// i1 + kSsbReach - 1 (a burst made in pieces is shifted as its pieces come, the same numbers).
constexpr long kSsbReach = 47;
inline void ssb_shift_range(const float *a, long n, float *y, long i0, long i1, double df, int64_t start, double fs)
{
	static const std::vector<double> h = [] {
		std::vector<double> t(95, 0.0);
		for (int k = 1; k <= 47; k += 2) {
			const double w = 0.54 + 0.46 * std::cos(M_PI * k / 48.0);
			t[size_t(47 + k)] = 2.0 / (M_PI * k) * w; t[size_t(47 - k)] = -t[size_t(47 + k)];
		}
		return t;
	}();
	const double dw = 2 * M_PI * df / fs;
	for (long i = i0; i < i1 && i < n; i++) {
		double q = 0;
		for (int k = 1; k <= 47; k += 2) {
			const double xm = i - k >= 0 ? a[size_t(i - k)] : 0.0, xp = i + k < n ? a[size_t(i + k)] : 0.0;
			q += h[size_t(47 + k)] * (xm - xp);
		}
		static const double ph0 = SIGNUM_KNOB("P2_TX_SHIFT_PHASE") ? std::atof(SIGNUM_KNOB("P2_TX_SHIFT_PHASE")) : 0.0;   // test
		const double ph = dw * double(start + i) + ph0;
		y[size_t(i)] = float(a[size_t(i)] * std::cos(ph) - q * std::sin(ph));
	}
}
inline void ssb_shift(std::vector<float> &a, double df, int64_t start, double fs)
{
	const long n = long(a.size());
	std::vector<float> y(a.size());
	ssb_shift_range(a.data(), n, y.data(), 0, n, df, start, fs);
	a.swap(y);
}

struct P2Config {
	float fs = 9600.0f;
	float tone_lo = 1400.0f, tone_hi = 1600.0f;
	float txd_s = 0.020f;                          // FSK lead-in (P1 phase)
	float amplitude = 8000.0f;
	std::string mycall = "N0CALL";
	int timeout_cycles = 70;                       // the firmware's MAXErr default ("TIMEOUT-PARAMETER: 70")
	bool realtime = false;                         // live audio: never block the audio loop on a decode
	// The deterministic simulator link (signum --det-ctl, signum-simplex --det; docs/md/simulators.md): every
	// worker task runs at once, in the caller, and a decode's result is seen det_decode_s after it was launched
	// (at the first look from then), however long it took on the CPU. A run then depends only on the audio it
	// hears and the host input, never on thread timing. Off: real behaviour (the default, and on the air).
	bool det = false;
	double det_decode_s = 0.0;
	// Highest level we send at and ask for (S) as receiver. 4 since
	// 2026-10-21: the real reference unit acknowledged our level-4 packets and
	// break-ins (the protocol description 3).
	int max_level = 4;
	bool request_speedup = true;                   // as receiver, ask for higher levels (S)
	// P3 receiver: while the computer cannot keep up (late or nearly late
	// decodes, CPU throttling), cap the speed level asked for (the design notes 3,
	// the operating notes "Decoding and the back-off")
	bool backoff = true;
	// The audio runs at its real rate (the real-time audio loop): only then is a
	// decode margin (wall time against the sample clock) meaningful. Not in
	// lockstep runs (the lockstep link with --realtime against the reference unit), which go as
	// fast as the CPU allows: no margins, no back-off there.
	bool paced = false;
	bool request_long = true;                      // as P2 receiver, ask for long packets (R)
	bool p3_request_long = true;                   // as P3 receiver, ask for long packets (R; fix 217: on, the firmware's rule)
	bool tx_afc = false;                           // P2: shift our transmissions by the offset we hear the peer at (experimental, off: see README fix 24)
	// Our reply instant relative to the nominal 0.879/0.971 s: the reference unit samples a
	// break-in on a fixed raster; level-4 break-ins are accepted first time for
	// +2..+5 ms (emulated firmware, 2026-10-13), so +3.5 ms.
	// Callee replies (P2): the code default is for links without an audio path (the reference unit);
	// over radios the calibration or self-timing sets it. The reference firmware takes our
	// replies with no level loss from -4 to +4.5 ms (2026-10-22, clean, firmware sending at
	// level 4); 3.5 ms (the 2026-10 value) sat at the edge and lost the step-down test (fix 136).
	float reply_adjust_s = 0.0f;
	float master_adjust_s = 0.0f;                  // caller replies (on its grid)
	// Caller's break-in only (fixes 130, 133): at level 4 the real reference unit takes it first time
	// from about -2 to +1 ms, the reference firmware from -3 to 0 ms; -1 ms is in both.
	float master_bk_adjust_s = -0.001f;
	// (The callee's break-in placement is P2Station::bk_rel_s, fix 215.)
	float first_psk_adjust_s = 0.0f;               // calibration of the caller's first PSK packet
	bool compress = true;                          // online compression (status bits 2-4) when it pays
	bool allow_pmc = true;                         // PMC types too (host MODE 2); MODE 1 = Huffman only (reference manual)
	bool inline_status = true;                     // link up/down also as "*** ..." lines in the RX text
	bool allow_long = true;                        // send long packets when asked (R)
	// P3 (2400 Bd level only, no speed changes yet): offer/accept it in
	// the P1 set-up; the callee sends p3_greeting in its first P3 packet.
	bool allow_p3 = false;
	bool allow_gqtor = false;                     // GQTor 1: allow in-link upgrade to the GQTor mode (Signum↔Signum, ALPHA, off by default)
	bool gqtor_chat = false;                      // GQChat 1: low-latency chat profile — cap the upgrade at a robust (weak/general) rung for latency+SNR over raw speed; off = bulk/throughput (default)
	int gqtor_call = 1;                           // GQCall: how a call is placed with GQTor allowed — 0 OFF (P1 call only), 1 KNOWN (a
	                                              // direct GQTor call first to stations remembered as GQTor-capable Signums, then P1),
	                                              // 2 ALWAYS (direct GQTor call first to anyone, then P1), 3 ONLY (GQTor calls for the
	                                              // whole call time, never P1: for a station scanning several frequencies)
	int gqtor_min = signum::gqtor::kGqMinDefault;  // GQMin N: the slowest M-FSK rung (MF N, 1-5; 6 = none) this station advertises and calls at
	int gqtor_max = 0;                            // GQMax N: the fastest GQTor rung (SL number) this station advertises, so the agreed ladder never goes above it; 0 = no cap (default). From the next link.
	// Soundings (docs/md/sounding.md): the narrow ASCII frame + CW ID that says "available on this channel"; sent only
	// when the operator asks (SOUND), never on a schedule. SOUNDRx decodes others' soundings in standby.
	bool sound_rx = false;                        // SOUNDRx 1: look for soundings in standby (a decode every ~7 s of audio)
	double sound_hz = 1500;                       // SOUNDHz: the audio centre of our soundings and of the search
	std::string sound_grid;                       // SOUNDGrid: our Maidenhead locator in soundings (4 or 6 characters, or none)
	std::string sound_chan;                       // SOUNDChan: the channel id in soundings (up to 4 of A-Z 0-9 . -), or none
	// signed soundings (docs/md/sounding.md "Signed soundings"): the signer gives the 9-byte trailer for (the
	// version-1 text, its unix time), or "" (send unsigned); set by the front end, called on this thread
	std::function<std::string(const std::string &, int64_t)> sound_signer;
	bool sound_rx_signed = false;                 // also look for signed soundings (a station's key is held)
	std::string sound_lat, sound_lon;             // our position in soundings at the sending precision (docs/md/position.md): set = a
	                                              // version-2 SOUND (decimal degrees as sent, "+39.53"); else version 1 with sound_grid
	int gqtor_window = 0;                         // GQWindow N: GQTor ARQ send window = blocks per chirp (go-back-N). 0 = AUTO (default: derived from the rung — fast rungs get a bulk window, robust rungs stop-and-wait); 1 = forced stop-and-wait; >1 forces that window. Chat mode forces 1.
	bool p1_only = false;                         // MYLevel 1: P1 links only (calls placed and answered in P1)
	bool callee_cs4 = true;                       // fix 180: answer a call whose 200 Bd part we cannot read with CS4 (env P2_CALLEE_CS4)
	// Our audio round trip (what we hear is late by the RX latency, what we
	// send leaves late by the TX latency): the callee's P1 replies go out this
	// much early. The P3 caller tolerates only ~4 ms on them. Not derivable
	// from the "p1 reply ... at +X s" log line alone: X also contains the
	// peer's own audio/radio delay (tardis: X - 0.999 = 0.060, yet 0.02-0.03
	// worked and 0.04 failed). Calibrate by a sweep; see the operating notes.
	float rt_latency_s = 0.0f;
	// Fix 243: samples by which the transmitter keys after our audio starts (the host keys the
	// radio when our audio reaches the sound card, less a fixed lead, when the playback path is
	// longer than the default one). What we hear is blanked over the same interval moved by
	// this much, so an answer still arriving before the radio keys is heard. 0: blanked as we
	// transmit (the old way, and the default path).
	int rx_mute_delay = 0;
	// Fix 308: how far rx_mute_delay may grow (samples, counted like it from our key-down; 0: it never grows). As
	// caller in P1, when the far station's tones are still arriving where we go deaf (its answer cut by our own
	// blanking, not by the radio), rx_mute_delay is raised to this, once (P2Station::mute_edge).
	int rx_mute_max = 0;
	int p3_level = 5;                             // 1: as callee ask for level 1 (answer P), as caller send level 1
	std::string p3_greeting = "\r\nSignum P3 station\r\n";
	// Break-in as receiver and "over" as sender (owner decision a): PDuplex / PDTimer, every mode (P1 through
	// P1Config::pduplex, P2/P3 in P2Station::auto_break_in / over_due).
	bool pduplex = false;
	int pdtimer_s = 12;
};

// 2026-12-07 (S/N idea 14): P3_MQ_CAP=C caps each copy's differential products at C x that copy's median
// magnitude before memory ARQ adds the copies, so a copy hit by a static crash (whose products the crash
// inflates) cannot outweigh the clean ones; copies keep their relative strength. Receive-only; off by default.
inline double p3_mq_cap() { static const double v = [] { const char *e = SIGNUM_KNOB("P3_MQ_CAP"); return e ? std::atof(e) : 0.0; }(); return v; }
inline std::vector<std::complex<double>> p3_mq_capped(const std::vector<std::complex<double>> &d)
{
	const double C = p3_mq_cap();
	if (C <= 0 || d.empty()) return d;
	std::vector<double> m; m.reserve(d.size());
	for (const auto &z : d) if (std::abs(z) > 0) m.push_back(std::abs(z));
	if (m.empty()) return d;
	std::nth_element(m.begin(), m.begin() + long(m.size() / 2), m.end());
	const double lim = C * m[m.size() / 2];
	std::vector<std::complex<double>> o(d);
	for (auto &z : o) { const double a = std::abs(z); if (a > lim) z *= lim / a; }
	return o;
}

namespace p2arq {
// P1 FSK control signals (12 bits, LSB first) and the P2 acceptance code.
constexpr uint16_t kP1Cs1 = 0x4D5, kP1Cs2 = 0xAB2, kP2Accept = 0x6A9;
constexpr uint16_t kP1Cs4 = 0xD2C;             // answer to a call: link at 100 Bd (the 200 Bd part graded badly)
// PSK control signals: 21 phase steps after the reference pulse (0 = step
// of 1/8 turn (nibble 2), 1 = step of 5/8 turn (nibble a)).
enum PskCs { CS_NONE = -1, CS_P = 0, CS_Q, CS_R, CS_S, CS_T, CS_COUNT };
constexpr const char *kCsPattern[CS_COUNT] = {
	"2aa2a2a2a2aa2a22a2a22",   // P
	"2a222a2aaa2a2a2a2a2a2",   // Q
	"a2aa2a2a22a2aa2a22a22",   // R
	"a2a222aa2a2aa2a2a22a2",   // S
	"a22aaa22aa2222a2aaa22",   // T
};
constexpr const char *kCsName = "PQRST";
// Break-in packet header (words 1..24).
constexpr const char *kBkPattern = "2a2aa2a222a2a2aa2a2a2222";
// Long-packet headers (words 1..8) [level][counter parity]. All are the
// reference unit's level/toggle codewords (long packets), one nibble
// per pulse; level 1 derived from it , equal to the header of the
// bit-exact P3 SL1 long template.
inline constexpr uint8_t kLongHeader[5][2][8] = {
	{},
	{{0xee, 0x6e, 0xee, 0x66, 0xee, 0x66, 0x26, 0x6a}, {0x26, 0xae, 0xee, 0xee, 0x2a, 0x66, 0xa6, 0xe2}},
	{{0x26, 0x2a, 0x6a, 0xe6, 0x26, 0xa6, 0x62, 0x6a}, {0x66, 0x62, 0xe2, 0xe6, 0x6a, 0x2e, 0x6a, 0x6a}},
	{{0xe6, 0xee, 0xa6, 0x26, 0xe6, 0x2a, 0x2a, 0xa2}, {0x2e, 0x2e, 0xa6, 0xae, 0x22, 0x2a, 0xaa, 0x2a}},
	{{0x2e, 0xaa, 0x22, 0xa6, 0x2e, 0xea, 0x6e, 0xa2}, {0x6e, 0xe2, 0xaa, 0xa6, 0x62, 0x62, 0x66, 0xa2}},
};
inline constexpr uint8_t kLongTail[5] = {0, 0xa2, 0x6e, 0x64, 0x10};   // level 1: the P3 SL1 long template's tail [inferred]
// Break-in packet tails by level (level 1 unknown).
inline constexpr uint8_t kBkTail[5] = {0xaa, 0xaa, 0xaa, 0xea, 0x1b};
}  // namespace p2arq

bool gq_cc_version_ok(const std::string &a, const std::string &b);   // p2_station_gqcall.cpp: the compact CALL fits

class P2Station {
	friend class P2Monitor;                           // monitor mode (monitor.hpp): a passive receiver
public:
	explicit P2Station(const P2Config &c);

	// Long path (manual 6.22.1, "C !CALL" or "C ;CALL"; P2 / -3 descriptions): the
	// link's cycles are 1.4 s and 4.2 s instead of 1.25 s and 3.75 s. Measured on the
	// emulated V.4.1r (2026-10-23, the long-path captures, the provenance record) [bb-emu]: the master
	// (caller) keeps a 1.4 s lattice; everything the slave does relative to the master's
	// bursts is unchanged (it answers 0.879 s after a short packet's start), so the extra
	// 0.15 s is the master's wait after the slave's burst; after a long packet the slave
	// answers (4.2 - 1.4) s + 0.879 s after its start, 0.30 s later than on a short path.
	// Every cycle-relative time below is written in cyc_s() / lcyc_s(), so these rules hold.
	bool long_path_ = false;
	double cyc_s() const { return long_path_ ? 1.4 : 1.25; }
	double lcyc_s() const { return long_path_ ? 4.2 : 3.75; }
	bool long_path() const { return long_path_; }
	// When the slave hears the master's answer (its lattice + 0.6 s): 0.971 s after the slave's
	// burst started, 0.15 s later on a long path (1.121 s measured on the reference firmware).
	double master_seen_s() const { return 0.971 + (cyc_s() - 1.25); }

	// ---- user interface ---------------------------------------------------
	void connect(const std::string &call);
	void send_text(const std::string &t);
	void qrt() { if (state_ == ST_P1) p1_->qrt(); else if (gqtor_active_) { gqtor_want_qrt_ = true; gqtor_kick(); } else want_qrt_ = true; }
	// The break-in / changeover key and host %O / %I (P1Station::changeover_key, the same keys in every
	// mode). P2/P3 as the reference unit (owner decision a): KEY_BK as receiver breaks in at the next good
	// packet, with or without text waiting (the reference unit's over flag); KEY_CHO as sender sets "over" on
	// our packets once the text typed so far has gone (status bit 6). Returns false when there is nothing to do.
	bool changeover_key(int keys);
	void set_pduplex(bool on, int timer_s) { cfg_.pduplex = on; cfg_.pdtimer_s = timer_s; if (p1_) p1_->set_pduplex(on, float(timer_s)); }
	bool pduplex() const { return cfg_.pduplex; }
	int pdtimer() const { return cfg_.pdtimer_s; }
	// Drop the link at once, without a QRT handshake (host mode DD).
	void abort_link() { if (state_ == ST_UNPROTO) { tx_.clear(); unproto_end("aborted (DD)"); } else if (state_ == ST_P1) p1_end("aborted"); else if (state_ != ST_IDLE && state_ != ST_LISTEN) disconnect("aborted"); }
	// Unproto (manual 6.102). Modes 3-6: P2 short-cycle DPSK at levels 1-4 (100,
	// 200, 400, 800 Bd), each packet `reps` times (1-5; carriers swapped on every repeat) on the
	// 0.8875 s grid, as a bench tool sends it (the reference firmware's listen prints
	// it). Modes 1-2: P1 FSK at 100 / 200 Bd as the real reference unit sends it ([bb-ext]
	// 2026-10-22, the provenance record): one continuous transmission, a packet every 1.0125 s, each
	// copy with the shift inverted, the 52.5 ms between them the next copy's mark tone; header
	// AA/55 alternating per new packet, status = the counter (ASCII, type 0), idle first.
	// First an idle packet, then the text as it comes (send_text), idle packets while there
	// is none; qrt() ends it once the text is out, abort_link() at once, and 4 minutes of idle
	// packets end it too (the firmware's rule). Modes 7-10: P2 long packets at levels 1-4
	// (the ARQ long packet: 0x6a, the long header, 40 pulses a row, its tail), 3.305 s each on
	// a 3.3875 s grid, as the real reference unit sends them ([bb-ext] 2026-10-22: its U 7-10 timed).
	bool start_unproto(int mode, int reps);
	bool unproto() const { return state_ == ST_UNPROTO; }
	void set_debug(bool d) { debug_ = d; }
	// Host-mode view: link events (up/down, with the remote call), bytes not
	// yet sent, bytes in the packet awaiting acknowledgement, set-up in progress.
	struct LinkEvent { bool up; std::string call; };
	std::deque<LinkEvent> take_link_events() { std::deque<LinkEvent> e; e.swap(link_events_); return e; }
	size_t tx_unsent() const { return state_ == ST_P1 ? p1_->tx_unsent() : gqtor_active_ ? gqtor_plain_.size() + (gqtor_tx_pending_.size() - std::min(gqtor_tx_pending_.size(), gqtor_framed())) : txq_.size() - size_t(std::max(0, pending_used_)); }
	size_t tx_unacked() const { return state_ == ST_P1 ? p1_->tx_unacked() : gqtor_active_ ? gqtor_framed() : size_t(std::max(0, pending_used_)); }
	size_t tx_backlog() const { return tx_unsent(); }   // host status L "not transmitted" (another modem)
	bool setting_up() const { return state_ == ST_CALLING || state_ == ST_GQCALL || state_ == ST_SETUP_M || state_ == ST_SETUP_S || state_ == ST_P3SETUP || (state_ == ST_P1 && p1_->calling()); }
	bool qrt_pending() const { return state_ == ST_P1 && p1_ ? p1_->qrt_pending() : (want_qrt_ || gqtor_want_qrt_); }   // a D (orderly disconnect) in progress
	bool link_up() const { return link_up_; }       // from "connected" to "disconnected", changeovers included
	int rx_mute_delay() const { return cfg_.rx_mute_delay; }   // fix 308: as grown (kept across a rebuild)
	int watch_fires() const { return watch_fires_; }   // times the link watchdog found the link stalled (link_watch)
	// Self-timing (the real-time audio loop): the callee reply instants from the measured
	// round trip. Applied between links only (a change mid-link would move
	// the replies the peer has locked to).
	bool set_timing(float rt_latency_s, float reply_adjust_s)
	{
		if (link_up_ || setting_up()) return false;
		cfg_.rt_latency_s = rt_latency_s; cfg_.reply_adjust_s = reply_adjust_s;
		if (p1_) p1_->set_rt_latency(rt_latency_s);
		return true;
	}
	// Fix 219: the audio layer saw our round trip move (an overrun resync or a playback restart in
	// the audio loop; a slip test channel): for 30 s the P3 receiver widens its search after misses (p3_search_us).
	// Not otherwise: in noise alone the wider search changed what the 30 decode (p3-rx-fade 4,106 ->
	// 3,899, p3-rx-stepdown 3,756 -> 4,063).
	void note_audio_slip() { slip_hint_n_ = n_; if (p1_) p1_->note_audio_slip(); if (gqtor_zrun_ > 0) { gqtor_dsil_at_ = gqtor_dsil_prev_; gqtor_zrun_ = 0; } }   // fix 234: the P1 link too; (GQTOR_NOISELESS: a stall's zeros are not silence)
	// Self-calibration (autocal.hpp): the callee's clear P1 answers to our call and set-up packets
	// (fix 207's track; s after our first bit), and our role in the link.
	int p1_answers(double &mean_s, double &spread_s) const
	{
		if (p1_trk_n_ <= 0) return 0;
		mean_s = p1_trk_sum_ / p1_trk_n_ / cfg_.fs; spread_s = (p1_trk_hi_ - p1_trk_lo_) / cfg_.fs;
		return p1_trk_n_;
	}
	bool master() const { return master_; }
	bool sending() const { return state_ == ST_P1 ? p1_->sending() : state_ == ST_ISS || state_ == ST_BK_SENT; }
	double cycle_s() const { return cyc_s(); }
	// Fix 231c: the same, with what the audio layer did: ms of silence added to the playback queue
	// (+) or of playback not written (-) to hold the round trip. What we hear then lands that much
	// EARLIER against our own transmissions (a capture slip, fix 219), so as callee our packets must
	// move by -ms to stay on the caller's grid; callee_jump follows a jump only toward that.
	void note_audio_slip(double ms)
	{
		note_audio_slip();
		if (rt_rep_n_ < 0 || n_ - rt_rep_n_ > samples(kRtReportS)) rt_pend_ = 0;
		rt_pend_ -= ms * cfg_.fs / 1000.0;
		rt_rep_n_ = n_;
	}
	float rt_latency() const { return cfg_.rt_latency_s; }
	float reply_adjust() const { return cfg_.reply_adjust_s; }
	const std::string &remote() const { return remote_; }
	void set_mycall(const std::string &c) { cfg_.mycall = c; }
	const std::string &mycall() const { return cfg_.mycall; }
	// Terminal/host settings: MODE (0 = ASCII only, else compress when it
	// pays) and MYLevel 3 (offer/accept P3).
	void set_compress(bool on) { cfg_.compress = on; }
	// Fix 241: as P3 receiver, ask for long packets (adaptive in real time) or never (the user's "off")
	void set_p3_long(bool on) { cfg_.p3_request_long = on; }
	bool p3_long() const { return cfg_.p3_request_long; }
	// CPU fallbacks (scs-modem TODO 5, the same CPUadapt setting): the host's CPU health (src/cpu_health.hpp:
	// 0 OK, 1 BUSY, 2 STARVED), given on every poll. While it is not OK, and for kCpuFbHoldS after, with
	// CPUadapt on, CPU-bound extras are left out (degrade, never fail): P3 decodes only the expected level
	// while packets decode at it (p3_fb_steady). cpu_fallbacks(): the ones applied in the last kCpuFbHoldS
	// (FB_* bits), for the host to report.
	enum { FB_P3_LEVELS = 1, FB_GQ_EXTRAS = 2 };
	void set_cpu_health(int s)
	{
		cpu_health_ = s;
		if (s > 0) cpu_fb_until_ = std::max(cpu_fb_until_, n_ + samples(kCpuFbHoldS));
		// GQTor's decode extras (gqtor::Phy::cpu_lean): left out on the same terms as P3's, but whatever the
		// P3 long-packet setting; a skip since the last poll is reported like P3's fallback
		gqtor_lean_set();
	}
	int cpu_fallbacks() const
	{
		int m = 0;
		for (int k = 0; k < 2; k++) if (fb_at_[k] >= 0 && n_ - fb_at_[k] < samples(kCpuFbHoldS)) m |= 1 << k;
		return m;
	}
	int p3_long_ceiling() const { return p3l_ceil_; }   // the highest level long packets are asked for in real time (0: none)
	void set_p3_long_ceiling(int c) { p3l_ceil_ = std::max(0, std::min(6, c)); }   // a host's new station keeps what the old one measured
	void set_tx_mode(int m) { cfg_.compress = m != 0; cfg_.allow_pmc = m >= 2; }   // host MODE 0/1/2
	int tx_mode() const { return !cfg_.compress ? 0 : cfg_.allow_pmc ? 2 : 1; }
	float tone_lo() const { return cfg_.tone_lo; }
	float tone_hi() const { return cfg_.tone_hi; }
	bool compress() const { return cfg_.compress; }
	void set_allow_p3(bool on) { cfg_.allow_p3 = on; }
	void set_allow_gqtor(bool on) { cfg_.allow_gqtor = on; }   // GQTor 1 (ALPHA; off by default)
	void set_gqtor_chat(bool on) { cfg_.gqtor_chat = on; }     // GQChat 1: low-latency chat profile (off = bulk/throughput)
	bool gqtor_chat() const { return cfg_.gqtor_chat; }
	void set_gqtor_window(int n) { cfg_.gqtor_window = n < 0 ? 0 : (n > 32 ? 32 : n); }   // GQWindow N: ARQ window / blocks per chirp (0 = auto, 1..32 forced)
	int gqtor_window() const { return cfg_.gqtor_window; }
	void set_gqtor_max(int sl) { cfg_.gqtor_max = sl < 0 ? 0 : sl; }
	// Soundings (p2_station_sound.cpp, docs/md/sounding.md)
	std::string sound_send(const std::string &chan);   // one sounding + CW ID now: "" when queued, else why not
	// an ALE frame + CW ID now (docs/md/sounding.md "ALE calls"): type 'C' (CALL to, on chan) or 'A' (ACK to, snr)
	std::string ale_send(char type, const std::string &to, const std::string &chan, int snr);
	bool sound_rx() const { return cfg_.sound_rx; }
	void set_sound_rx(bool on) { cfg_.sound_rx = on; }
	double sound_hz() const { return cfg_.sound_hz; }
	void set_sound_hz(double hz) { cfg_.sound_hz = hz; }
	const std::string &sound_grid() const { return cfg_.sound_grid; }
	void set_sound_grid(const std::string &g) { cfg_.sound_grid = g; }
	const std::string &sound_chan() const { return cfg_.sound_chan; }
	void set_sound_chan(const std::string &c) { cfg_.sound_chan = c; }
	void set_sound_pos(const std::string &lat, const std::string &lon) { cfg_.sound_lat = lat; cfg_.sound_lon = lon; }
	void set_sound_signer(std::function<std::string(const std::string &, int64_t)> f) { cfg_.sound_signer = std::move(f); }
	void set_sound_rx_signed(bool on) { cfg_.sound_rx_signed = on; }
	std::string cwid_send(double hz);             // the CW ID alone now (after a scheduled tune): "" when queued, else why not
	std::vector<signum::sound::Heard> take_soundings() { std::vector<signum::sound::Heard> v; v.swap(sound_heard_); return v; }
	void set_gqtor_min(int mf) { cfg_.gqtor_min = std::max(1, std::min(signum::gqtor::kGqMinNone, mf)); }   // GQMin N: slowest MF rung advertised   // GQMax N: highest SL advertised (0 = no cap)
	void set_gqtor_call(int m) { cfg_.gqtor_call = m < 0 ? 0 : (m > 3 ? 3 : m); }   // GQCall OFF|KNOWN|ALWAYS|ONLY
	int gqtor_call() const { return cfg_.gqtor_call; }
	// Callsigns known to be GQTor-capable Signums (the core keeps them in a file): GQCall KNOWN calls them direct.
	void gqtor_known_add(const std::string &call) { if (!call.empty() && gqtor_known_.insert(call).second) gqtor_known_dirty_ = true; }
	const std::set<std::string> &gqtor_known() const { return gqtor_known_; }
	bool gqtor_known_take_dirty() { const bool d = gqtor_known_dirty_; gqtor_known_dirty_ = false; return d; }
	bool gqtor_direct() const { return gqtor_direct_; }                 // the current link was set up by a direct GQTor call
	bool gqtor_calling() const { return gqtor_calling_; }
	int gqtor_max() const { return cfg_.gqtor_max; }
	int gqtor_min() const { return cfg_.gqtor_min; }
	void set_p1_only(bool on) { cfg_.p1_only = on; }   // MYLevel 1
	bool p1_only() const { return cfg_.p1_only; }
	bool allow_p3() const { return cfg_.allow_p3; }
	bool allow_gqtor() const { return cfg_.allow_gqtor; }
	// GQTor runtime negotiation/transition state (not config): the agreed mode-id ladder from the peer
	// capability exchange, and whether the GQTor mode is currently engaged on this link. The in-link
	// upgrade (the remaining waveform work) reads these. Reset at each link start.
	void set_gqtor_agreed(const std::vector<int> &ids) { gqtor_take_agreed(ids); }
	// The agreed ids minus the short ACK frame (not a speed level), which sets gqtor_short_ack_ instead.
	void gqtor_take_agreed(const std::vector<int> &ids)
	{
		gqtor_agreed_.clear(); gqtor_short_ack_ = false; gqtor_burst_rem_ = false;
		for (int id : ids) {
			if (id == signum::gqtor::kAckId) gqtor_short_ack_ = true;
			else if (id == signum::gqtor::kBurstRemCap) gqtor_burst_rem_ = signum::gqtor::burst_rem_on();
			else gqtor_agreed_.push_back(id);
		}
	}
	const std::vector<int> &gqtor_agreed() const { return gqtor_agreed_; }
	// The P3 speed level at which, with a GQTor ladder agreed, the link steps up to GQTor instead of climbing
	// further in P3. Default 2 since 2026-12-06 (it was 5): GQTor's own ladder starts below P3's middle levels and
	// adapts per burst, so climbing P3 first only delayed it. Over 3 runs per channel (60,000 characters, 200 s):
	// quiet rural 20 dB +25 %, 25 dB +12 %, polar flutter +26 %, residential +15 %, clean 14 dB +5 %, clean 26 dB
	// unchanged; NVIS and noisy urban too poor on both to compare (0-18 % of the text, one run each never connected).
	// GQTOR_ENTRY_LEVEL overrides (2..6). Both ends must match: the receiver's S at this level means "go to GQTor".
	int gqtor_entry_level() const
	{
		static const int e = [] { const char *s = SIGNUM_KNOB("GQTOR_ENTRY_LEVEL"); int v = s && *s ? std::atoi(s) : 2; return v < 2 ? 2 : v > 6 ? 6 : v; }();
		return e;
	}
	bool gqtor_active() const { return gqtor_active_; }
	void set_gqtor_active(bool on) { gqtor_active_ = on; }
	int gqtor_mode() const { return gqtor_mode_; }   // active mode-id (0 = none); the GUI maps it to an SL lamp
	// TEST ONLY (gqtor_upgrade_test FORCE_GQ): force-engage GQTor without the P3 upgrade dance, so the forward
	// ARQ can be measured in isolation (the in-process harness cannot reliably drive the real CS_S upgrade of
	// BOTH ends — the slave often never flips, stranding the link). Not a production path.
	void gqtor_test_begin_tx(int64_t at) { gqtor_begin_tx(at); }
	void gqtor_test_arm_rx() { gqtor_switch_received(); }
	std::vector<int> gqtor_agreed_;
	bool gqtor_short_ack_ = false;            // both ends decode the short ACK frame (gqtor_modes.hpp kAckId)
	bool gqtor_burst_rem_ = false;            // both ends send/read the blocks-to-follow count (gqtor_modes.hpp kBurstRemCap)
	int64_t gqtor_peer_burst_end_ = 0;        // the peer's burst ends here, from that count in a block we decoded (0: unknown)
	bool gqtor_rem_hold_logged_ = false;
	int64_t gqtor_chirp_hold_at_ = -1;         // GQTOR_CHIRP_HOLD: a reply held for a chirp in audio not yet looked at (that chirp)
	int64_t gqtor_chirp_hold_since_ = 0;       // when that hold began
	// GQTOR_TURN (2026-12-18): the late NAK keys only inside the peer's reply window, the stretch after its burst in which
	// its own schedule keeps it listening (gqtor_turn_window); decided later, it is owed to the window after the peer's
	// next burst (gqtor_turn_key, EV_GQTOR_TX ref -21).
	int64_t gqtor_turn_end_ = -1;              // the end of the peer's burst the look in flight (or last finished) was launched at; -1: unknown (a capped look); -2: not yet found
	int64_t gqtor_turn_from_ = 0, gqtor_turn_to_ = 0;   // that look's audio, where gqtor_turn_end() looks for the end
	double gqtor_turn_floor_ = 0;
	int64_t gqtor_turn_end();                  // gqtor_turn_end_, found on first use
	bool gqtor_nak_owed_ = false;              // a late NAK decided after the peer's reply window had closed
	int64_t gqtor_nak_owed_at_ = -1;           // when it was first owed (owed 15 s: sent without a window)
	int gqtor_turn_gen_ = 0;                   // the reply window a -21 event belongs to (stale events ignored)
	static int gq_turn_on() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_TURN"); return e ? std::atoi(e) : 0; }(); return v; }
	bool gqtor_peer_sending();                 // fix 353: the peer's burst is on (blocks to come, or its chirp in audio not yet looked at)
	int64_t gqtor_own_scan_base_ = -1, gqtor_own_scan_ = 0, gqtor_own_chirp_ = -1;   // its chirp search: the audio it covers, how far it has searched, the chirp found
	int64_t gqtor_turn_window();               // how long after the end of its burst the peer is surely still listening, less a margin
	int64_t gqtor_burst_tail_end(int64_t from, int64_t to, double floor_p);   // where the last loud stretch of audio in [from, to) ends
	void gqtor_turn_key(int gen);              // key the owed/decided late NAK if still inside the peer's reply window
	int64_t gqtor_looked_to_ = 0;              // the end of the last finished look's window (raw_ index)
	bool gqtor_look_empty_ = false;            // that look decoded no block (GQTOR_LOOK_STEP)
	int64_t gqtor_unread_chirp();              // the peer's chirp in the audio not yet looked at (raw_ index), -1 if none
	// A decoded OFDM data/ping frame of the peer's: note where its burst ends (block_end: the block's last sample)
	void gqtor_note_burst_rem(const std::vector<uint8_t> &f, int id, int pilotP, int64_t block_end);
	bool gqtor_active_ = false;
	bool gqtor_want_qrt_ = false;            // an orderly disconnect (D) on a GQTor link: QRT once all we queued is acknowledged
	// The acknowledged GQTor QRT (2026-12-10). The QRT sender repeats its QRT burst (gqtor_qrt) until it hears the
	// peer's QRT acknowledgement (a kGqQrt frame with kGqQrtAckFlag in byte 0), at most gqtor_qrt_max_tries(); the
	// receiver answers a QRT with one acknowledgement burst and tears down once it has gone out. No closing state: a
	// station back in standby never answers a stray QRT (GQTor frames carry no address).
	int gqtor_qrt_tries_ = 0;                // QRT bursts of ours sent on this link (0: no QRT of ours under way)
	bool gqtor_qrt_acking_ = false;          // the peer's QRT heard: our acknowledgement goes out, then we tear down
	bool gqtor_qrt_confirmed_ = false;       // the peer acknowledged our QRT (teardown scheduled)
	static constexpr uint8_t kGqQrtAckFlag = 0x80;   // byte 0 bit 7 of a kGqQrt frame: the QRT acknowledgement (survives the compact header as its "held range" bit)
	static constexpr int kGqQrtCopies = 3;   // QRT / acknowledgement frames a burst at an OFDM rung (one short frame at an M-FSK floor rung)
	static int gqtor_qrt_max_tries() { const char *e = SIGNUM_KNOB("GQTOR_QRT_TRIES"); const int v = e ? std::atoi(e) : 4; return v < 1 ? 1 : v > 10 ? 10 : v; }
	// GQTor waveform state (used only when gqtor_active_; implemented in p2_station_gqtor.cpp)
	signum::gqtor::Framer gqtor_fr_;        // TX framing (main thread)
	signum::gqtor::Framer gqtor_rx_fr_;     // RX decode (worker thread only — no sharing with gqtor_fr_)
	int gqtor_mode_ = 0;                     // agreed top mode-id in use (0 = none)
	int64_t gqtor_rx_fed_ = 0;               // raw_ index fed to the GQTor receiver so far
	bool gqtor_started_ = false;             // the GQTor cadence has begun on this link
	std::shared_future<signum::gqtor::DecodedBurst> gqtor_dec_;   // async burst decode in flight (off the audio thread)
	int64_t gqtor_dec_n_ = 0;                // when it was launched (P2Config::det: its result is seen det_decode_s later)
	int64_t gqtor_snap_base_ = 0;            // raw_ index the in-flight snapshot started at
	// GQTOR_FRESH (the reply timer waits only for a look that may hold the peer's answer; gqtor_fresh_live)
	int64_t gqtor_fresh_scan_ = 0;           // the audio after our burst searched for a chirp up to here (raw_ index)
	int64_t gqtor_fresh_scan_tx_ = -1;       // ... from here (our burst's end, or just past the last dead chirp)
	int64_t gqtor_fresh_chirp_ = -1;         // ... and the chirp found (-1: none yet)
	int64_t gqtor_fresh_live();              // the peer's first live chirp after our last burst (-1: none); sets gqtor_fresh_ok_
	bool gqtor_fresh_ok_ = false;            // gqtor_fresh_live's "none" covers the audio up to ~now
	int64_t gqtor_dead_chirp_ = -1;          // the latest chirp whose burst's first block was wholly in a look and decoded at no rung
	// GQTOR_FRESH bits: 2 = a look at audio from before our last burst, 4 = a look at a dead burst, does not hold the reply
	// timer while no live chirp has come since. 0 (default) = off; 6 = both (measured, not adopted).
	static int gqtor_fresh_mode() { static const int m = [] { const char *e = SIGNUM_KNOB("GQTOR_FRESH"); return e ? std::atoi(e) : 0; }(); return m; }
	// ARQ state (connected mode): piggybacked seq/ack, go-back-N sliding window (window 1 = stop-and-wait)
	int gqtor_tx_base_ = 0;                  // seq of the oldest unacked frame (window base); chunk 0 of gqtor_tx_pending_
	int gqtor_rx_next_ = 0;                  // frames delivered (for the log only: delivery is by stream offset)
	// Stream offsets: delivery and acks go by BYTE position in the link's stream, not by frame count, so a frame
	// re-cut at a new rung can never be taken for an old one (that corrupted text under flutter, 2026-12-05).
	uint32_t gqtor_tx_off_ = 0;              // stream offset of gqtor_tx_pending_[0] (the oldest unacked byte)
	uint32_t gqtor_tx_hi_ = 0;               // highest stream offset we have ever put in a frame (bounds a valid ack)
	bool gqtor_wd_waited_ = false;           // GQTOR_WD_WAIT: the watchdog is due and waiting for a reply that may be on its way
	bool gqtor_poll_launch_ = false;          // the burst decode in flight was a floor-rung timed look, not a burst end
	int64_t gqtor_dead_base_ = -1;            // GQTOR_SKIP_DEAD: the window start of the last look that heard a burst and decoded nothing
	int64_t gqtor_skipdbg_mark_ = 0, gqtor_skipdbg_chirp_ = 0;   // GQTOR_SKIPDBG: where the skip would have gone, and the dead burst's chirp
	bool gqtor_look_capped_ = false;         // ... launched by the capture cap at an OFDM rung (no burst end heard): its last burst may have only begun
	int64_t gqtor_snap_len_ = 0, gqtor_poll_hold_ = 0; int gqtor_poll_defers_ = 0;
	uint32_t gqtor_rx_off_ = 0;              // stream bytes delivered from the peer (the ack we send)
	// Per-burst rung detection (gqtor_auto(), default on; GQTOR_NO_AUTODETECT=1 restores the SWITCH handshake):
	bool gqtor_probe_up_ = false;            // gqtor_probe_rung_ is a rung we probed UP to (not a failed probe's fall-back)
	int gqtor_peer_rung_ = 0;                // the rung the peer's last decoded burst used (first candidate next time)
	// An idle link: an engaged GQTor link exchanged NOTHING while neither side had text, so the 25 s watchdog took
	// the pause for a stall, reset to the floor rung and disconnected after ~150 s (2026-12-05). Now the watchdog
	// counts only while we have data outstanding; the lead sends a kGqPing every kIdleKeepS while idle, which the
	// peer answers; and a link on which nothing has been heard for kIdleDeadS is dead, so it disconnects.
	static constexpr double kIdleKeepS = 15.0, kIdleDeadS = 90.0, kAnsweredDeadS = 22.0;
	int64_t gqtor_last_heard_ = 0;           // the last valid frame from the peer
	int64_t gqtor_last_sent_ = 0;            // the start of our last burst
	int64_t gqtor_fail_step_at_ = 0;         // when an undecoded burst last stepped our advice down (0: none since a decode)
	bool gqtor_ping_ = false;                // the burst being built is a keepalive (frame kind kGqPing)
	// Pilot density follows the channel (2026-12-05). The receiver measures how well consecutive pilot rows agree
	// (rho, Phy::RxOut); fading faster than the pilot spacing lowers it. It asks for dense pilots (bit 7 of the
	// advice byte) while the channel needs them and for the rung's own spacing once it settles; the sender's data
	// bursts follow. GQTOR_DENSE=0/1 forces the request (calibration).
	bool gqtor_want_dense_ = false;          // receiver: we ask the peer for dense pilots
	bool gqtor_peer_dense_ = false;          // sender: the peer asked us for dense pilots
	int gqtor_dense_votes_ = 0;
	// The long cyclic prefix (GQTOR_LONGCP, 2026-12-17): the receiver asks for it (bit 6 of the advice byte) while the
	// delay spread it reads from the peer's pilots (DecodedBurst::spread) is longer than the normal prefix covers; the
	// sender's OFDM bursts follow. A full header and an M-FSK ack frame carry the bit; an M-FSK data frame leaves the sender's state.
	bool gqtor_want_long_ = false;           // receiver: we ask the peer for the long prefix
	bool gqtor_peer_long_ = false;           // sender: the peer asked us for it
	int gqtor_long_votes_ = 0;
	// the block layout our OFDM bursts go out with (Codec::encode's pilotP): dense pilots and/or the long prefix
	int gqtor_tx_layout(bool dense) const { return (dense ? signum::gqtor::Codec::kDenseP : 0) | (gqtor_peer_long_ && signum::gqtor::long_cp_on() ? signum::gqtor::Codec::kLongCP : 0); }
	bool gqtor_blanking_ = false;            // the last burst with a chirp had static crashes blanked (log on change)              // receiver: consecutive bursts arguing for the other spacing (hysteresis)
	void gqtor_note_rho(const signum::gqtor::DecodedBurst &br, bool decoded);
	void gqtor_note_delay(const signum::gqtor::DecodedBurst &br, bool decoded);
	int gqtor_loss_at_ = 0;                  // the rung whose burst drew no ack (the cap lifts back to it, then clears)
	int gqtor_loss_cap_ = 0;                 // after a burst drew no ack: the highest rung we send at (0 = none)
	// A direct-call link we ANSWERED: when it came up, and whether a burst from the caller has been heard since
	// (a clear chirp that is not another CALL: a burst too fast for the channel still proves it heard us).
	// The caller sends its first burst 0.3 s after it hears our answer; one that never heard it keeps calling, then
	// falls back to a P1 call after 20 s. Without a deadline we sat in a half-open GQTor link until the 90 s idle
	// timeout and could not hear that P1 call (NVIS static, 2026-12-06: the link never came up).
	// Only a DECODED frame of the caller's proves it heard us (2026-12-17): an undecoded burst may as well be its next
	// CALL (an M-FSK CALL too weak to decode still reads as a chirp), so one only keeps us waiting, as long as the
	// caller could still be calling (gqtor_ans_wait_until_), not until the idle timeout.
	int64_t gqtor_answered_at_ = 0;
	int64_t gqtor_ans_wait_until_ = 0;       // an undecoded burst re-arms gqtor_answered_at_ until here
	int64_t gqtor_ans_rearm_at_ = 0;         // when one last did (0: none); past gqtor_ans_wait_until_ we give up
	int64_t gqtor_ans_undec_at_ = 0;         // where the last such burst started (two less than a CALL cycle apart: not CALLs)
	bool gqtor_caller_heard_ = false;
	// A direct-call link we PLACED (GQTOR_FIRST_CONTACT): the rung our first burst went at when it was an M-FSK rung after
	// an M-FSK call (else 0), when the ANSWER was decoded, and whether any frame of the answerer's has been decoded since.
	int gqtor_first_rung_ = 0;
	int64_t gqtor_direct_up_at_ = 0;
	bool gqtor_callee_heard_ = false;
	bool gqtor_callee_burst_ = false;        // ...or any burst of its (chirp >= 0.4), decoded or not
	static int gq_first_contact() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_FIRST_CONTACT"); return e ? std::atoi(e) : 7; }(); return v; }
	double gq_answered_dead_s();             // the answerer's wait for the caller's first frame, seconds (both ends compute it)
	double gq_ans_wait_s(int crung);         // from an ANSWER to the end of the caller's last possible CALL (+2 s), seconds
	// Probing above the advice (2026-12-05): the advice comes from the decoded SNR, which under impulsive static
	// reads far below what the code actually carries (NVIS: SNR ~1 dB advises SL5 while SL6/SL7 decode every
	// block). After gqtor_ok_run_ fully-acked bursts (3 x gqtor_probe_backoff_) the sender tries one rung higher;
	// a burst at or above the probe rung that draws no ack settles the probe one rung below it and doubles the
	// back-off — unless the probe rung had carried 2+ clean bursts since its last loss: under static, losses come
	// at random and the next rung (~2x the rate) still wins with a fair share of them, so one loss then only costs
	// the loss cap's one burst a rung lower. Measured over direct calls: NVIS +11 %, residential ~+13 %, noisy
	// urban -4 % (2 runs each).
	int gqtor_probe_rung_ = 0, gqtor_ok_run_ = 0, gqtor_probe_backoff_ = 1;
	int gqtor_probe_good_ = 0;               // clean bursts at the probe rung since its last loss: 2+ and a loss keeps it
	// Burst length follows the channel (2026-12-05): each burst carries gqtor_burst_s_ of data. It starts at
	// kWindowBurstS; after 3 fully-acknowledged bursts in a row it grows by 2 s, up to kBurstMaxS; a burst
	// that loses a block takes it down 2 s (gqtor_burst_lost). A steady channel then spends ~90 % of its airtime on data
	// instead of ~82 % (the turnaround and ack are fixed per burst); a fading one keeps short bursts that lose
	// little. GQTOR_BURST_MAX=4 turns it off.
	double gqtor_burst_s_ = 4.0;
	// Receive noise floor (power per sample): the quietest 25 ms heard since our own transmission, allowed to rise
	// ~1 % per poll so it follows a rising floor. The end of the peer's burst and the silence in front of it are
	// judged ABOVE this floor, not against the burst: a powerline comb or noise at low SNR is never "quiet"
	// against the burst, and burst-end detection then fell back to a cap of 8+ s per turn (2026-12-05).
	double gqtor_floor_ = 0;
	double gqtor_floor_logged_ = 0;        // (GQTOR_RXDBG: the floor last logged)
	// A noiseless channel (snd-aloop, signum-netloop, a simulator run without noise): the receiver's audio between the
	// peer's bursts is digital silence, exact zeros. A receiver's own mute (our transmit, and its hang) gives exact zeros
	// too, so silence counts only while not muted and from 0.3 s after the last muted sample. A radio's receiver never
	// gives 0.1 s of exact zeros. gqtor_zrun_: exact zeros in a row (unmuted); gqtor_dsil_at_: when 0.1 s of them was
	// last seen; gqtor_muted_at_: the last muted sample (all set in tick_inner).
	// The audio layer fills a stalled capture with zeros (signum.cpp, "the audio loop stalled"): that is not the band's
	// silence, so note_audio_slip() undoes what the zero run it ended had set (gqtor_dsil_prev_: before the run began).
	// The first 5 s are not counted (a sound card may start with zeros).
	int64_t gqtor_zrun_ = 0, gqtor_dsil_at_ = -1, gqtor_dsil_prev_ = -1, gqtor_muted_at_ = -1;
	bool gqtor_nl_logged_ = false, gqtor_heard_nz_ = false;          // (the noiseless state last logged)
	void gqtor_silence_tick(bool muted, float x)
	{
		// Only zeros AFTER heard audio count (silence between bursts): a simulator is silent until a direction's
		// first burst, and a noisy channel then never is.
		if (muted) { gqtor_muted_at_ = n_; gqtor_zrun_ = 0; }
		else if (x == 0.0f) {
			if (gqtor_zrun_++ == 0) gqtor_dsil_prev_ = gqtor_dsil_at_;
			if (gqtor_heard_nz_ && gqtor_zrun_ >= samples(0.1) && n_ - gqtor_muted_at_ > samples(0.3) && n_ > samples(5.0))
				gqtor_dsil_at_ = n_;
		}
		else { gqtor_zrun_ = 0; gqtor_heard_nz_ = true; }
	}
	// GQTOR_NOISELESS (default on; =0 off): digital silence heard in the last 30 s. Then the band's floor is 0 (the
	// floor reads otherwise climb to the peer's burst level, see gqtor_rx_poll) and carrier sense is an absolute test.
	bool gqtor_noiseless() const
	{
		static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_NOISELESS"); return !e || std::atoi(e) != 0; }();
		return on && gqtor_dsil_at_ >= 0 && n_ - gqtor_dsil_at_ < samples(30.0);
	}
	// GQTOR_RPOW (2026-12-18): the power of raw_[a, b) for the receive path's power tests (the floor reads, the burst's
	// start and end, carrier sense). Off: the mean square. On: per 12.5 ms sub-chunk the median of the squared samples
	// over the median of chi-square(1) (0.4549), i.e. the power of the Gaussian part of the audio (the noise and an
	// OFDM burst, which is near Gaussian), averaged over the sub-chunks. Static impulses are a few percent of the samples
	// and leave a median alone, while they make most of a mean square: under the simulator's NVIS static (8 % of the
	// samples at 800x the background) the noise's mean square is 18 dB over its background, so a burst at 10 dB PEP read
	// as a ~1 dB rise of the mean, the burst-end test (tail back at the floor) seldom fired, and half the looks waited
	// for the 10 s capture cap: acks were decoded a median 4.8 s after they ended, after the sender's reply timer.
	// Sub-chunk values are memoised by sub-chunk index (the audio of a completed sub-chunk never changes).
	struct GqRp { int64_t k = -1; float p = 0; };
	std::vector<GqRp> gqtor_rp_;
	static constexpr int64_t kRpSub = 120;
	static double gq_rmed(const std::vector<float> &ring, int64_t mask, int64_t a, int64_t b)   // median-based power of [a, b)
	{
		if (b <= a) return 0;
		static thread_local std::vector<float> s;
		s.resize(size_t(b - a));
		for (int64_t i = a; i < b; i++) { const float v = ring[size_t(i & mask)]; s[size_t(i - a)] = v * v; }
		std::nth_element(s.begin(), s.begin() + long(s.size() / 2), s.end());
		return double(s[s.size() / 2]) / 0.45494;
	}
	double gqtor_pow(int64_t a, int64_t b)
	{
		// a < 0 (before the stream's start): k below would be negative and index gqtor_rp_ before its start, a read AND a
		// write. No caller does it today (every cursor starts at 0 and only moves forward; checked 2026-12-24 after the
		// P2 demod's read before the ring, 4fb29d8); the guard costs one compare.
		if (a < 0) a = 0;
		if (b <= a) return 0;
		const int64_t k0 = (a + kRpSub - 1) / kRpSub, k1 = b / kRpSub;   // the whole sub-chunks inside [a, b)
		if (k1 <= k0) return gq_rmed(raw_, kRing - 1, a, b);
		if (gqtor_rp_.empty()) gqtor_rp_.resize(size_t(kRing / kRpSub + 2));
		double s = 0;
		for (int64_t k = k0; k < k1; k++) {
			GqRp &r = gqtor_rp_[size_t(k % int64_t(gqtor_rp_.size()))];
			if (r.k != k) { r.k = k; r.p = float(gq_rmed(raw_, kRing - 1, k * kRpSub, (k + 1) * kRpSub)); }
			s += r.p;
		}
		return s / double(k1 - k0);
	}
	static bool gq_rpow_on() { static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_RPOW"); return e ? std::atoi(e) != 0 : true; }(); return on; }
	int64_t gqtor_busy_since_ = 0;   // carrier sense: busy without a break since (0: not busy); see gqtor_channel_busy
	bool gqtor_retx_jittered_ = false;
	int gqtor_kick_dec_ = 0;               // GQTOR_KICK_DEC: defers of a send kick for a look in flight (p2_station_link.cpp)
	double gqtor_cs_med_ = 0;
	int gqtor_cs_by_ = 0;                 // carrier sense's last verdict by: 1/-1 the level test busy/quiet, 2/-2 the contrast test, 0 the noiseless test
	double gqtor_cs_thr_ = 1.5;          // carrier sense: the busy threshold it used last (x the floor)            // carrier sense: the last median chunk power it read (for gqtor_cs_note)
	// A burst held by carrier sense for ~2 s, and again at the cap, is logged with what it read: silences on the air
	// with no log line on either station could not be explained (bench 2026-12-10).
	// (2026-12-19) The reply timer's defers include the ones for our own decode in flight (gqtor_cs_decn_): under static
	// those were most of a "held 10 s by a busy channel", and the line blamed carrier sense, which had read the peer's
	// burst correctly.
	void gqtor_cs_note()
	{
		if (gqtor_cs_defer_ == 8 || gqtor_cs_defer_ == kCsDefers)
			log("[gqtor] carrier sense: our burst held " + std::to_string(gqtor_cs_defer_ == 8 ? 2 : 10) + " s by a busy channel"
			    + (gqtor_cs_decn_ > 0 ? " or our own decode in flight (" + std::to_string(gqtor_cs_decn_) + " of " + std::to_string(gqtor_cs_defer_) + " defers the decode alone)" : std::string())
			    + " (level " + std::to_string(int(gqtor_cs_med_)) + ", floor " + std::to_string(int(gqtor_floor_)) + ", threshold x" + std::to_string(gqtor_cs_thr_).substr(0, 4)
			    + (gqtor_cs_by_ == 2 ? "; the signal's contrast read busy" : gqtor_cs_by_ == -2 ? "; the signal's contrast read quiet" : gqtor_cs_by_ == 1 ? "; the level read busy" : gqtor_cs_by_ == -1 ? "; the level read quiet" : "") + ", last read)");
	}
	int gqtor_cs_decn_ = 0;   // of gqtor_cs_defer_, the reply timer's defers for our decode in flight with the channel quiet   // this retransmit timer has had its random back-off (p2_station_link.cpp)
	bool gqtor_floor_seeded_ = false;      // the floor was seeded from the gap after our upgrade request (once per link)
	bool gqtor_steady_ = false;               // the peer's bursts show a steady channel (pilot coherence high, no notches): steady_only rungs allowed
	int gqtor_steady_votes_ = 0;
	// The agreed ladder as the rung choice may use it now: the steady_only rungs only while the channel is steady
	// (and the current rung always, so a step from it is defined).
	std::vector<int> gqtor_ladder() const
	{
		if (gqtor_steady_) return gqtor_agreed_;
		std::vector<int> v;
		for (int id : gqtor_agreed_) if (!signum::gqtor::steady_only(id) || id == gqtor_mode_) v.push_back(id);
		return v;
	}
	std::deque<double> gqtor_qchunks_;        // energies of the last ~6 s of 100 ms receive chunks (muted ones left out)
	std::deque<double> gqtor_qlong_;          // the same, the last ~12 s: the floor moves up only to its 5th percentile (fix 351)
	std::deque<double> gqtor_qcon_;           // the same chunks' in-band contrast (dB), the last ~10 s (gqtor_cs_contrast)
	// Carrier sense by in-band contrast (2026-12-10): a receiver's AGC hides a burst from the power test (the IC-7300
	// on the bench: the noise outside the burst's band fell 6-13 dB while it was on, the total rose ~1 dB) and moves the
	// noise between bursts as if a burst were on. The power in the burst's band against the bands beside it does not
	// move with the AGC. +1: a signal in the band (the last 0.1 s >= 6 dB over the quiet contrast); -1: noise only
	// (within 2 dB of it); 0: cannot tell (fewer than 20 chunks, bursts in the history not >= 8 dB over the quiet,
	// e.g. band-limited noise with nothing outside the band, or our muted receiver): the power test decides.
	// GQTOR_CS_CONTRAST=0: off.
	int gqtor_cs_contrast(double med_pow = 0)   // med_pow: the last 0.1 s's median chunk power, as the power test reads it
	{
		if (!signum::gqtor::cs_contrast_on() || gqtor_qcon_.size() < 20) return 0;
		const int64_t w = 960;
		if (n_ < w) return 0;
		std::vector<float> x(static_cast<size_t>(w));
		long z = 0;
		for (int64_t i = 0; i < w; i++) { x[size_t(i)] = raw_[size_t((n_ - w + i) & (kRing - 1))]; if (x[size_t(i)] == 0.0f) z++; }
		if (z >= w / 10) return 0;
		std::vector<double> v(gqtor_qcon_.begin(), gqtor_qcon_.end());
		std::sort(v.begin(), v.end());
		double lo = v[v.size() / 10];
		const double hi = v[v.size() * 9 / 10];
		// GQTOR_CS_LO (2026-12-24; 0 = off): the quiet level is the lowest tenth only when a tenth of the history IS quiet.
		// A station that hears mostly bursts has fewer quiet chunks than that: after a direct call the caller's history
		// is the 5 s M-FSK ANSWER (contrast ~33 dB), the callee's first OFDM burst (~20 dB) and 8 chunks of noise
		// (~4 dB) of 81, so the tenth fell on the OFDM burst, the burst read "noise only" against itself, and the
		// caller's reply timer keyed 0.3 s before the callee's burst ended: the callee never heard that burst and the
		// link's first data went out 9 s late, on every direct call at every S/N (simulator, clean 20-35 dB, traced).
		// So: three or more chunks within 3 dB of the second lowest, and the tenth 6 dB or more over them: they are
		// the quiet level. And "noise only" is never said of audio 13 dB over the noise floor (the bench's receiver AGC
		// moved the noise 7 dB at most): the power test decides there.
		static const bool lo_on = [] { const char *e = SIGNUM_KNOB("GQTOR_CS_LO"); return !e || std::atoi(e) != 0; }();
		if (lo_on && v.size() >= 20 && lo > v[1] + 6.0) {
			size_t c = 1;
			while (c < v.size() && v[c] <= v[1] + 3.0) c++;
			if (c >= 3) lo = v[c / 2];
		}
		if (hi - lo < 8.0) return 0;
		const double t = signum::gqtor::band_contrast_db(x.data(), long(w));
		gqtor_cs_dbg_[0] = lo; gqtor_cs_dbg_[1] = hi; gqtor_cs_dbg_[2] = t; gqtor_cs_dbg_[3] = double(v.size());
		if (t >= lo + 6.0) return 1;
		if (t <= lo + 2.0) return lo_on && gqtor_floor_ > 0 && med_pow > 20.0 * gqtor_floor_ ? 0 : -1;
		return 0;
	}
	int64_t gqtor_qchunk_at_ = 0;            // where the next 100 ms chunk starts
	double gqtor_cs_dbg_[4] = {0, 0, 0, 0};   // GQTOR_RXDBG: the contrast test's last quiet level, burst level, reading, history size
	bool gqtor_lines_ = false;
	// Steady lines learned from the band's quiet audio over the link (cw_notch.hpp LineMemory); a fresh one per link.
	// Shared: the decode thread holds its own reference, so a link reset never frees it under a running decode.
	std::shared_ptr<signum::LineMemory> gqtor_linemem_ = std::make_shared<signum::LineMemory>();
	// The link's frequency offset, from the bursts that decoded (gqtor_link.hpp OffsetMemory); a fresh one per link.
	std::shared_ptr<signum::gqtor::OffsetMemory> gqtor_offmem_ = std::make_shared<signum::gqtor::OffsetMemory>();
	signum::gqtor::BurstContrast gqtor_contrast_;   // the burst-end test's band contrast per 0.1 s chunk (gqtor_rx_poll)
	std::shared_ptr<signum::gqtor::ChaseMemory> gqtor_chasemem_ = std::make_shared<signum::gqtor::ChaseMemory>();   // memory ARQ, per link
	int gqtor_mem_gen_ = 0;                          // GQTOR_CORPUS: the three memories above, counted (a fresh set per link)
	signum::gqtor::CorpusTap corpus_;                // GQTOR_CORPUS (gqtor_corpus.hpp; testing, det links only)
	bool corpus_never_ = false;                      // the listen monitor's passive stations (monitor.hpp) never record
	int gqtor_chased_ = 0;
	bool gqtor_starve_dense_ = false;         // sending dense pilots because nothing from the peer has decoded lately (logged once)                   // blocks decoded only with an earlier copy, this link
	double gqtor_cfo_ = 0;                   // the last logged frequency offset of the peer (Hz)               // the line canceller acted on the last burst (logged on change)
	int gqtor_burst_ok_ = 0;
	int gqtor_noack_run_ = 0;
	int gqtor_heard_failed_run_ = 0;          // peer bursts heard (chirp) but not decoded, in a row (the late NAK)                // unacknowledged bursts in a row
	// The first burst's data seconds (A/B: GQTOR_BURST_START; default kWindowBurstS), within 1 s .. gqtor_burst_max().
	static double gqtor_burst_start() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_BURST_START"); const double x = e ? std::atof(e) : kWindowBurstS; return std::max(1.0, std::min(x, gqtor_burst_max())); }(); return v; }
	// GQTOR_BURST_TOL (A/B, 2026-12-16; < 0 = off): with the rung controller, the burst length follows each data burst's
	// outcome (gqtor_ctrl_outcome): at least 1 - tol of its frames through counts as a clean burst.
	static double gqtor_burst_tol() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_BURST_TOL"); return e ? std::max(0.0, std::min(1.0, std::atof(e))) : 0.25; }(); return v; }
	static double gqtor_burst_max() { static const double m = [] { const char *e = SIGNUM_KNOB("GQTOR_BURST_MAX"); const double v = e ? std::atof(e) : 8.0; return v < 1.0 ? 1.0 : (v > 20.0 ? 20.0 : v); }(); return m; }
	// A burst that lost data steps the length down 2 s (it went straight back to kWindowBurstS until 2026-12-06:
	// with selective repeat, and the receiver decoding on past a lost block, a longer burst loses no more per
	// block; it pays the fixed ack and turnaround less often, which on the robust rungs is half of each cycle).
	void gqtor_noack_loss();                 // a burst of ours drew no ack: loss cap, failure count, probe given up (p2_station_link.cpp)
	// GQTOR_GOODPUT (2026-12-13, link adaptation): the sender's own record of how many of its data frames each OFDM rung
	// got through (time-decayed), and a step below the rung the advice picks while the rung below is expected to carry
	// more (its rate times its frame success). See gqtor_gp_pick (p2_station_gqtor.cpp).
	struct GqGp { double n = 0, ok = 0; int64_t at = 0; };
	std::array<GqGp, 64> gqtor_gp_{};
	bool gqtor_gp_open_ = false;             // a data burst of ours whose outcome is not yet counted
	int gqtor_gp_rung_ = 0;
	int64_t gqtor_gp_end_ = 0;               // when that burst ended
	std::vector<std::pair<uint32_t, uint32_t>> gqtor_gp_frames_;   // its frames' stream ranges [start, end)
	void gqtor_gp_eval(bool reply, bool at_tx = false);
	int gqtor_gp_pick(int to);
	double gqtor_gp_rate(int id);
	double gqtor_gp_est(int id, double &n);
	// GQTOR_CTRL=1 (2026-12-13, experimental, off): ONE model-based rung controller for the data sender in place of the
	// advice-follow / probe / loss-cap / GOODPUT / floor-hold / watchdog-reset rules. See gqtor_ctrl_pick
	// (p2_station_gqtor.cpp) and docs/md/gqtor.md "The rung controller".
	static bool gqtor_ctrl_on() { static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_CTRL"); return !e || std::atoi(e) != 0; }(); return on; }
	struct GqCtrl { double n = 0, ok = 0; int64_t at = 0; int fails = 0, again = 0; int64_t tried = 0; };   // per rung: replied bursts (decayed), their held fraction; failed probes, last probe
	std::array<GqCtrl, 64> gqtor_ctrl_{};
	double gqtor_ctrl_en_[2] = {0, 0}, gqtor_ctrl_ef_[2] = {0, 0};   // data bursts and those that drew no reply, per class (0 OFDM, 1 M-FSK), decayed
	int64_t gqtor_ctrl_eat_[2] = {0, 0};
	double gqtor_ctrl_down_ = 0.02;          // P(the OFDM path is down now)
	int gqtor_ctrl_wd_ = 0;                  // watchdog expiries in a row answered by a resend
	int gqtor_ctrl_clean_id_ = 0, gqtor_ctrl_cleanrun_ = 0;   // GQTOR_CTRL_RETURN: the rung of the last counted burst, whole bursts in a row there
	int gqtor_ctrl_failrun_ = 0;             // failed data bursts in a row (no reply, or a reply holding none of it)
	int gqtor_ctrl_probe_ = 0;               // the rung the burst being sent probes (0: not a probe)
	bool gqtor_ctrl_was_probe_ = false;      // the data burst whose outcome is open was a probe
	bool gqtor_ctrl_last_probe_ = false;     // ...and the one whose outcome was counted last
	bool gqtor_tx_was_probe_ = false;        // our last data burst was a probe (GQTOR_PROBE_BURST)
	static bool gq_probe_burst() { static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_PROBE_BURST"); return e && std::atoi(e) != 0; }(); return on; }
	std::array<double, 64> gqtor_ctrl_cycle_{};   // per rung: one exchange (burst, ack, turnaround) in seconds
	int gqtor_ctrl_probe_from_ = 0;          // the rung that probe left (GQTOR_PROBE_STRICT)
	int gqtor_ctrl_again_ = 0;               // a probe rung that got through: probe it again at once
	int gqtor_ctrl_wcap_ = 0;                // the window cap of that probe burst
	void gqtor_ctrl_reset();
	double gqtor_ctrl_eloss(int cls);        // the reply-loss rate of a class
	void gqtor_ctrl_model(std::vector<int> &ids, std::vector<double> &p, std::vector<double> &score);
	int gqtor_ctrl_pick();
	void gqtor_ctrl_outcome(int id, int sent, int held, bool reply, bool at_tx);
	void gqtor_burst_clean()
	{
		// GQTOR_GROW: clean bursts in a row before the next 2 s step (default 3)
		static const int grow = [] { const char *e = SIGNUM_KNOB("GQTOR_GROW"); return e ? std::max(1, std::atoi(e)) : 3; }();
		if (++gqtor_burst_ok_ >= grow && gqtor_burst_s_ < gqtor_burst_max()) {
			gqtor_burst_s_ = std::min(gqtor_burst_max(), gqtor_burst_s_ + 2.0); gqtor_burst_ok_ = 0;
			log("[gqtor] adapt: " + std::to_string(grow) + " clean bursts -> bursts of " + std::to_string(int(gqtor_burst_s_)) + " s");
		}
	}
	void gqtor_burst_lost()
	{
		const double to = std::max(kWindowBurstS, gqtor_burst_s_ - 2.0);
		if (to < gqtor_burst_s_) log("[gqtor] adapt: a burst lost data -> bursts of " + std::to_string(int(to)) + " s");
		gqtor_burst_s_ = to; gqtor_burst_ok_ = 0;
	}
	// Direct GQTor call (2026-12-05; see p2_station_gqcall.cpp). The caller sends CALL bursts (SL5, one block)
	// and listens between them; a station in Listen with GQTor allowed scans for them and answers with ANSWER;
	// both then start the GQTor link with no P1/P3 phase. The frames carry a CRC distinct from data frames.
	std::set<std::string> gqtor_known_;
	bool gqtor_known_dirty_ = false;
	bool gqtor_calling_ = false;             // placing a direct GQTor call
	bool gqtor_scan_ = false;                // the call/answer scanner is running (calling, or in Listen)
	bool gqtor_direct_ = false;              // this link was set up by a direct GQTor call
	int64_t gqtor_call_until_ = 0;           // the direct call gives up (falls back to P1, or ends for ONLY) here
	int64_t gqtor_scan_fed_ = 0;             // the scanner has looked at audio up to here
	int64_t gqtor_scan_base_ = 0;            // where the scanner's decode in flight starts
	int gqtor_call_sent_ = 0;                // CALL bursts sent on this call
	int gqtor_ans_advice_ = 0;               // the rung the answering station advised from our CALL burst
	std::shared_future<signum::gqtor::DecodedBurst> gqtor_scan_dec_;
	int64_t gqtor_scan_dec_n_ = 0;           // when it was launched (as gqtor_dec_n_)
	// Call set-up at the M-FSK floor (2026-12-13, wip floorlink): the scanner's own tone-level memory, so the copies
	// of a CALL (or of an ANSWER) that failed alone are decoded together (GQTOR_CALL_MEM); the answering end's
	// advice, kept so every ANSWER it sends on this call is the same frame (copies combine); its repeated ANSWERs
	// (GQTOR_ANS_REPEAT): how many are left, and a generation so a stale repeat timer does nothing.
	std::shared_ptr<signum::gqtor::ChaseMemory> gqtor_scan_cm_;
	int gqtor_ans_adv_ = -1, gqtor_ans_left_ = 0, gqtor_ans_gen_ = 0;
	static int gq_call_mem() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CALL_MEM"); return e ? std::atoi(e) : 0; }(); return v; }
	static int gq_ans_repeat() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_ANS_REPEAT"); return e ? std::atoi(e) : 0; }(); return v; }
	static int gq_call_tries() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CALL_TRIES"); return e ? std::max(1, std::atoi(e)) : 4; }(); return v; }
	void gqtor_ans_repeat_tick(int gen);
	std::function<bool(const std::vector<uint8_t> &, int)> gq_callframe_valid();   // a CALL/ANSWER frame's CRC     // EV_GQTOR_TX ref -11: the answering end's next repeated ANSWER
	void gqtor_call_start();                 // place a direct GQTor call to remote_
	void gqtor_call_tick();                  // EV_GQTOR_TX ref -10: the next CALL burst, or give up
	static double gq_call_cycle(signum::gqtor::Framer &fr, int rung, double fs);   // one CALL + ANSWER exchange, seconds
	void gqtor_call_fallback(const std::string &why);
	void gqtor_scan_start();
	void gqtor_scan_stop();
	void gqtor_scan_poll();                  // EV_GQTOR_RX while scanning
	// Soundings (p2_station_sound.cpp)
	void sound_poll();                       // every 1024 samples: a look for soundings in standby (SOUNDRx)
	std::shared_future<std::vector<signum::sound::Heard>> sound_dec_;
	int64_t sound_next_ = 0, sound_base_ = 0, sound_tx_end_ = 0;
	std::deque<int64_t> sound_seen_;         // the starts (absolute samples) of soundings already reported
	std::vector<signum::sound::Heard> sound_heard_;   // take_soundings()
	signum::sound::Params sound_params() const { signum::sound::Params p; p.centre = cfg_.sound_hz; return p; }
	void gqtor_send_callframe(bool answer, const std::string &to, int advice, int rung = 0);   // 0: gq_call_rung()
	bool gqtor_callframe_rx(const std::vector<uint8_t> &by, double snr_db, int rung = 0);   // 0: gq_call_rung()
	int64_t gqtor_scan_look_ = 0;            // the caller's last look for an ANSWER (it looks every 0.3 s)
	int64_t gqtor_scan_snap_end_ = 0;        // the end of the audio the scanner's decode in flight holds
	int64_t gqtor_scan_looked_ = 0;          // the scanner has DECODED the audio up to here (its last finished look)
	int64_t gqtor_call_due_ = 0;             // the caller's next CALL was due here and waits for that look (0: none waiting)
	void gqtor_direct_up(const std::vector<int> &peer_ids, bool caller, int start_rung);
	void connect_p1(const std::string &call);   // the P1 call (connect() without the GQTor decision)
	static bool gqtor_auto() { static const bool on = SIGNUM_KNOB("GQTOR_NO_AUTODETECT") == nullptr; return on; }
	std::string gqtor_plain_;                // host text not yet packed into gqtor_tx_pending_'s records (gqtor_stream.hpp)
	signum::gqtor::TextTx gqtor_stx_;      // the link's deflate stream, send side
	signum::gqtor::TextRx gqtor_srx_;      // ...and receive side
	bool gqtor_have_tx() const { return !gqtor_tx_pending_.empty() || !gqtor_plain_.empty(); }
	size_t gqtor_framed() const { size_t f = 0; for (int x : gqtor_sent_len_) f += size_t(std::max(0, gq_len(x))); return f; }
	void gqtor_kick();                       // newly queued text or SI: one pending send kick (see send_text)
	void gqtor_carry_txq();                  // at the switch: P3's unsent stream goes first in GQTor's queue, unchanged
	void gqtor_pack() { if (!gqtor_plain_.empty()) { gqtor_stx_.pack(gqtor_plain_, gqtor_tx_pending_); gqtor_plain_.clear(); } }
	std::string gqtor_tx_pending_;           // bytes queued to go out over GQTor (window base = byte 0)
	std::deque<int> gqtor_sent_len_;         // byte length of each in-flight data frame, front = window base (so an ack erases exactly what that seq carried, not a fixed chunk); kGqSacked set: the peer holds it (selective repeat), not resent
	// Selective repeat (2026-12-06). With go-back-N a block lost early in an 8 s burst threw away every block after
	// it, decoded or not, and the sender resent them all: on slowly fading channels most lost bursts were a fade
	// over a block or two. The receiver now keeps frames beyond a gap (gqtor_ooo_, by stream offset), delivers them
	// when the gap fills, and reports the first range it holds past its ack (frame bytes 8-11); the sender marks the
	// frames inside it and sends only the rest. The report rides only in an ack-only frame of full size (byte 0 bit
	// 7 set, bytes 8-11), so a data frame keeps the 10-byte header: a 14-byte header on every frame cost 5-8 % on
	// every channel, clean ones included (2026-12-06). No report in the short ACK (SL5-SL7b, few blocks a burst) or
	// in a reply that carries data.
	static constexpr int kGqSacked = 1 << 30;
	static int gq_len(int x) { return x & ~kGqSacked; }
	std::map<uint32_t, std::string> gqtor_ooo_;   // the peer's frames received beyond a gap: absolute stream offset -> bytes
	size_t gqtor_ooo_bytes_ = 0;
	// the ranges held past our ack, [s, e) each, in stream order (touching frames are one range); at most `most`
	std::vector<std::pair<uint32_t, uint32_t>> gq_sacks(size_t most) const
	{
		std::vector<std::pair<uint32_t, uint32_t>> v;
		for (const auto &kv : gqtor_ooo_) {
			const uint32_t a = std::max(kv.first, gqtor_rx_off_ + 1), b = kv.first + uint32_t(kv.second.size());
			if (b <= gqtor_rx_off_ || b <= a) continue;
			if (!v.empty() && a <= v.back().second) { v.back().second = std::max(v.back().second, b); continue; }
			if (v.size() >= most) break;
			v.push_back({a, b});
		}
		return v;
	}
	void gq_sack(uint32_t &s, uint32_t &e) const     // the first range held past our ack, [s, e); s == e: none
	{
		const auto v = gq_sacks(1);
		if (v.empty()) s = e = gqtor_rx_off_; else { s = v[0].first; e = v[0].second; }
	}
	bool gqtor_conn_ = false;                // connected ARQ cadence (vs link-less beacon/listen)
	int64_t gqtor_tx_at_ = 0;                // when we last sent our ARQ frame
	bool gqtor_waiting_ = false;             // sent a frame, waiting for the peer's reply (drives retransmit)
	int64_t gqtor_busy_until_ = 0;
	int64_t gqtor_tx_end_ = 0;               // where our last GQTor (or call/answer) burst ends: the floor is read just after it
	int64_t gqtor_floor_turn_ = -1;          // the gqtor_tx_end_ the floor was last read after (once per turn)           // our last data burst's end + the time the peer's reply may take (gqtor_arq_tx)
	bool gqtor_kick_pending_ = false;        // an EV_GQTOR_TX ref=-2 "send newly typed text" kick is already queued (dedup: a flood of host text must not pile up thousands of identical kicks, which turned schedule()'s O(N) insert into O(N^2) and froze the audio loop)
	bool gqtor_rx_data_seen_ = false;        // this burst carried ≥1 data frame (len>0), even if a duplicate we already have: the receiver MUST re-ack every data-bearing burst or a single lost ack deadlocks go-back-N (reset per burst in gqtor_rx_poll, set in gqtor_arq_rx_frame)
	double gqtor_cs_floor_ = 0;              // carrier-sense noise-floor estimate (RMS): tracks down fast, decays up slowly
	int gqtor_cs_defer_ = 0;                 // consecutive retransmits deferred because the channel was busy (bounded)
	int gqtor_dec_defer_ = 0;                // (GQTOR_CS_DEC) the reply timer's defers for a decode in flight alone (bounded)
	// Rung-adaptation measurement (sender side): the climb/back-off signal. gqtor_clean_run_ counts frames the
	// peer has acked since the last data retransmit (a clean run = the current rung is carrying cleanly); a data
	// retransmit resets it and bumps gqtor_retx_. gqtor_acked_bytes_ is the goodput numerator (payload delivered).
	int gqtor_clean_run_ = 0;
	int gqtor_rx_advice_ = 0;                 // the rung we advise the peer to send at (from the SNR of its last burst); rides in every frame
	int gqtor_rx_last_rung_ = 0;              // the rung of the peer's last data burst we decoded (GQTOR_PROBEADV: a step up is a probe)
	int gqtor_peer_advice_ = 0;               // the peer's advice for OUR sending rung (from its last frame)
	int gqtor_peer_advice_run_ = 0;           // consecutive bursts carrying that same advice (a climb waits for 2)
	double gqtor_rx_snr_db_ = -99;            // the lowest per-block SNR in the peer's last burst (status/log)
	int64_t gqtor_rx_snr_at_ = 0;             // when gqtor_rx_snr_db_ was measured (a real decode; step_down does not touch it)
	int gqtor_retx_ = 0;
	int64_t gqtor_acked_bytes_ = 0;
	// Rung change (approach A, confirmed switch). ALL inert unless a switch is pending/active, so the steady-state
	// single-rung path is untouched. gqtor_switch_to_ != 0: a switch WE initiated is in flight — we drain the
	// window, then send SWITCH(target) frames (kind kGqSwitch) at the CURRENT rung until we hear the peer at the
	// target rung, then commit. gqtor_rung_alt_ + gqtor_rung_trial_until_: during the transition we decode incoming
	// at BOTH {gqtor_mode_, gqtor_rung_alt_} so a lost SWITCH or a lost reply cannot desync us. See
	// wip/gqtor-rung-adaptation.md.
	int gqtor_switch_to_ = 0;                // target rung id of a switch we initiated (0 = none in flight)
	int gqtor_rung_alt_ = 0;                 // the OTHER rung to also trial-decode during a transition (0 = none)
	int gqtor_switch_tries_ = 0;             // SWITCH frames sent for the current pending change (bounded; abandon if the peer never follows)
	int64_t gqtor_rung_trial_until_ = 0;     // while > n_: trial-decode {gqtor_mode_, gqtor_rung_alt_}
	// Multi-block bursts at the M-FSK floor (GQTOR_MF_WINDOW, 2026-12-07). The receiver cannot hear a burst end there,
	// so after a FULL data block it holds its reply until the next block slot has passed (or W_mf blocks came).
	static int gq_mf_window() { static const int w = [] { const char *e = SIGNUM_KNOB("GQTOR_MF_WINDOW"); const int v = e ? std::atoi(e) : 3; return v < 1 ? 1 : v > 8 ? 8 : v; }(); return w; }
	bool gqtor_mf_owe_ = false;              // a reply is owed, held for more blocks of the peer's burst
	int gqtor_mf_held_ = 0;                  // blocks of the peer's burst decoded since the hold began
	int64_t gqtor_mf_hold_until_ = 0;        // the hold's safety deadline (absolute sample)
	int64_t gqtor_mf_slot_end_ = 0;          // the end of the next block slot: the hold ends once a finished look covered it
	int64_t gqtor_mf_hold_cap_ = 0;          // no burst outlasts W_mf blocks from its first decoded one
	int64_t gqtor_mf_fb_ = 0;                // the held burst's block length (samples)
	// GQTOR_FSK_EARLY (2026-12-22, off until measured): M-FSK looks every quarter of the longest floor block, also before a
	// whole such block of audio has gathered since rx_fed_ (gqtor_rx_poll)
	static bool gq_fsk_early() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_FSK_EARLY"); return e && std::atoi(e) != 0; }(); return v; }
	// GQTOR_MF_FADE_HOLD (2026-12-22, on since measured: collisions 18 -> 0 over 26 paired NVIS/polar/residential links, NVIS -6 dB +103 cpm): an empty block slot inside the peer's W_mf-block burst does not
	// end the hold; the next slot is waited for too. A middle block lost to a fade ended the hold, and the reply keyed
	// into the sender's next block (NVIS -6 dB, seed 9202, 213.8 s: 3.1 s both keyed).
	static bool gq_mf_fade_hold() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_MF_FADE_HOLD"); return !e || std::atoi(e) != 0; }(); return v; }
	int64_t gqtor_peer_data_at_ = 0;         // when the peer's last data-bearing frame arrived
	bool gqtor_rx_last_full_ = false;       // the last frame processed was a data frame carrying the rung's full payload
	// GQTOR_FSK_RELOOK (2026-12-20, on): after a look that decoded M-FSK data blocks, the next look is due once the audio
	// past them holds one more block of THAT rung (+ a quarter), not the longest floor block a burst may have. The rest
	// of the peer's burst is at the same rung; a longer block is kept by the short look for the next one.
	static int gq_fsk_relook() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_FSK_RELOOK"); return e ? std::atoi(e) : 1; }(); return v; }
	// GQTOR_FSK_NEXT (2026-12-20, on): the M-FSK data rungs next to the peer's are decoded before the short frames
	static bool gq_fsk_next() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_FSK_NEXT"); return !e || std::atoi(e) != 0; }(); return v; }
	// GQTOR_EARLY_FLOOR (2026-12-20, on): new text after an empty opening burst at an M-FSK rung waits out the peer's answer
	static bool gq_early_floor() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_EARLY_FLOOR"); return !e || std::atoi(e) != 0; }(); return v; }
	int gqtor_fsk_next_id_ = 0;              // the M-FSK data rung the last look decoded (0: none)
	int64_t gqtor_fsk_next_fed_ = -1;        // gqtor_rx_fed_ right after that look (a later look moved it: stale)
	void gqtor_fsk_note_look(const signum::gqtor::DecodedBurst &br)
	{
		int id = 0;
		if (signum::gqtor::mf_number(br.id) > 0) for (const auto &d : br.blocks) if (d.ok) { id = br.id; break; }
		gqtor_fsk_next_id_ = id; gqtor_fsk_next_fed_ = id ? gqtor_rx_fed_ : -1;
	}
	bool gqtor_force_reply_ = false;         // a SWITCH arrived: reply (ack) at the new rung so the initiator hears us there
	bool gqtor_switch_tested_ = false;       // GQTOR_SWITCH_TEST has fired its one-shot switch
	// A GQTor frame: [0] bit 7: a held-range report follows (ack-only frames), bits 6-0 seq (log only), [1-2] stream
	// offset of its data (low 16 bits), [3-4] ack: stream bytes delivered (low 16 bits), [5] bit 7 estab | bits 6-5
	// kind | bits 4-0 length high, [6] rung advice (a SWITCH's target), [7] length low, data, crc16. With the report:
	// [8-9] [10-11] the first range of the peer's stream held past the ack, in place of data. 13-bit length: a frame
	// may hold several LDPC codewords.
	static constexpr int kGqHdr = 10;            // bytes per GQTor frame outside the data
	static constexpr int kGqSackMin = 14;        // an ack-only frame carries the held-range report if it has this many bytes
	// The direct GQTor call's CALL/ANSWER frames. GQTOR_CALL_RUNG=<id> (both ends): another frame (it must hold
	// 24 bytes).
	// By default is MF1's short frame (id 21: compact CALL/ANSWER, the deepest frame there is).
	// The CALL frame of the slowest M-FSK rung this station accepts (GQMin; MF3's by default), so a
	// call never goes slower than the caller allows; GQMin 6 (no M-FSK rungs): SL5, as with GQTOR_MFSK=0.
	int gq_call_rung() const
	{
		static const int env = [] { const char *e = SIGNUM_KNOB("GQTOR_CALL_RUNG"); return e ? std::atoi(e) : 0; }();
		if (env) return env;
		if (!signum::gqtor::mfsk_on() || cfg_.gqtor_min >= signum::gqtor::kGqMinNone) return 3;
		return signum::gqtor::kMfFirstId + std::max(1, cfg_.gqtor_min) - 1 + signum::gqtor::kFskCallOff;
	}
	// the frames a listening station scans for a direct CALL: the CALL frame of every M-FSK rung it accepts (a caller
	// calls at its own GQMin rung), and SL5 (a caller without M-FSK rungs)
	std::vector<int> gq_scan_ids() const
	{
		std::vector<int> v;
		if (signum::gqtor::mfsk_on() && !SIGNUM_KNOB("GQTOR_CALL_RUNG"))
			for (int m = std::max(1, cfg_.gqtor_min); m <= signum::gqtor::kMfRungs; m++) v.push_back(signum::gqtor::kMfFirstId + m - 1 + signum::gqtor::kFskCallOff);
		if (std::find(v.begin(), v.end(), gq_call_rung()) == v.end()) v.push_back(gq_call_rung());
		if (std::find(v.begin(), v.end(), 3) == v.end()) v.push_back(3);
		return v;
	}
	int gqtor_call_heard_id_ = 0;                  // the frame id the peer's direct CALL came at (we answer at it)
	static constexpr uint16_t kGqCallCrcXor = 0x5A5A;   // ...with their CRC XORed by this, so never taken for data
	enum : int { kGqData = 0, kGqSwitch = 1, kGqQrt = 2, kGqPing = 3 };   // kGqPing: an idle keepalive the peer must answer
	// bytes 1-4 of a frame: the stream offset of its data and our ack (bytes delivered from the peer)
	void gq_head(std::vector<uint8_t> &p, uint32_t off) const { p[1] = uint8_t(off >> 8); p[2] = uint8_t(off); p[3] = uint8_t(gqtor_rx_off_ >> 8); p[4] = uint8_t(gqtor_rx_off_); }
	// an ack-only frame of at least kGqSackMin bytes: add the held-range report when there is one
	// GQTOR_SACK_N=1 (2026-12-24; off: 20 paired links -0.3 %, 3 better / 3 worse / 14 identical): every range, not the first. A burst that loses two
	// blocks leaves two or three held ranges; with the first alone the sender sent everything after the second gap
	// again (clean 26 dB, SL11: 7 of 15 blocks decoded, "1 frame not resent"). The further ranges ride in the
	// ack-only frame's unused data bytes: byte 12 = 0xA0 | count (an older station fills it with 0x20 and reads
	// nothing there), then count x (start, end), 16 bits each as bytes 8-11; as many as the frame has room for.
	static bool gq_sack_n() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_SACK_N"); return e && std::atoi(e) != 0; }(); return v; }
	static constexpr int kGqSackMore = 15;       // further ranges at most (4 bits)
	void gq_sack_put(std::vector<uint8_t> &p) const
	{
		if (int(p.size()) < kGqSackMin + 0) return;
		const int room = gq_sack_n() ? std::min(kGqSackMore, (int(p.size()) - 2 - 13) / 4) : 0;   // (the last 2 bytes are the frame check)
		const auto v = gq_sacks(size_t(1 + std::max(0, room)));
		if (v.empty()) return;
		p[0] |= 0x80; p[8] = uint8_t(v[0].first >> 8); p[9] = uint8_t(v[0].first); p[10] = uint8_t(v[0].second >> 8); p[11] = uint8_t(v[0].second);
		if (v.size() < 2) return;
		p[12] = uint8_t(0xA0 | (v.size() - 1));
		for (size_t i = 1; i < v.size(); i++) {
			uint8_t *q = &p[13 + 4 * (i - 1)];
			q[0] = uint8_t(v[i].first >> 8); q[1] = uint8_t(v[i].first); q[2] = uint8_t(v[i].second >> 8); q[3] = uint8_t(v[i].second);
		}
	}
	static uint8_t gq_flags(bool estab, int kind, int len) { return uint8_t((estab ? 0x80 : 0) | ((kind & 3) << 5) | ((len >> 8) & 0x1f)); }
	static constexpr int kWindowMax = 40;
	static constexpr int kCsDefers = 40;   // x 0.25-0.3 s: outlasts the longest data burst (8 s) and its turnaround
	static constexpr double kCeilingS = 60.0;   // a learned rung ceiling expires after this
	static constexpr int kSwitchTries = 4;       // SWITCH frames before a rung change is abandoned (was 12: ~65 s lost per failed climb at a ~5 s over)         // carrier-sense deferrals (0.25-0.3 s each) before keying anyway: must cover a peer's full ~4 s over        // blocks per over at most (go-back-N: well inside the 8-bit sequence space)
	static constexpr double kWindowBurstS = 4.0; // auto-window target: data seconds per over (amortises turnaround on every rung; short enough to never hog the half-duplex channel)
	static constexpr double kRungTrialS = 7.0 + kWindowBurstS;   // must outlast the follower's reply, which can be a full ~kWindowBurstS over at the new rung (a fixed 6 s gave up just before a 4 s reply ended)   // how long to keep the 2-rung transition trial after a switch step
	static constexpr double kFollowRevertS = 12.0; // a follower that followed a climb UP but got no progress reverts to the old rung after this long — BEFORE either 25 s watchdog fires, so the two ends can never march down in lockstep one rung apart
	int gqtor_follow_revert_rung_ = 0;           // the rung to revert to if an upward climb-follow is never confirmed (0 = not following up); the initiator never left this rung, so reverting reconverges the link
	int64_t gqtor_follow_at_ = 0;                // when we followed the climb UP (progress after this clears the revert)
	int gqtor_stall_resets_ = 0;                 // consecutive recovery resets/holds with NO genuine progress between them; genuine delivery/ack clears it, kDeadResets of them = an unrecoverable link -> clean disconnect (never a silent wedge)
	static constexpr int kDeadResets = 6;        // ~150 s of no progress through repeated recovery: the channel is below GQTor's usable range for sustained ARQ; disconnect honestly
	// In-link rung adaptation (Stage 3 policy): climb a rung after a sustained clean run, back off after a run of
	// retransmits with no progress (the rung is too fast for conditions). gqtor_climb_backoff_ is hysteresis so
	// the link settles instead of oscillating at a boundary. Drives gqtor_request_rung(). Env-gated for now.
	int gqtor_climb_backoff_ = 1;
	int gqtor_retx_run_ = 0;                 // consecutive data retransmits with NO window progress (reset when base advances)
	int64_t gqtor_last_progress_ = 0;        // n_ when the send window (base) or the receive sequence last ADVANCED — the watchdog's "stuck" signal (a marginal rung decodes frames sporadically but makes no progress, so time-since-decode is the wrong signal; time-since-progress is right)
	int gqtor_rung_ceiling_ = 0;             // learned ceiling: the rung the watchdog found unsustainable; the climb must stay strictly BELOW it so re-climb settles at the best sustainable rung instead of re-overshooting (0 = none)
	int gqtor_ceiling_seen_ = 0;             // the ceiling value last seen by the adapt policy, and when it was set (for kCeilingS)
	int64_t gqtor_ceiling_at_ = 0;
	int gqtor_w_cap_ = 0;                    // self-adjusting window cap (0 = no cap = full auto). The FIRST-LINE back-off: on retransmits, shrink the window (sender-side only, NO handshake/bootstrapping — the receiver just decodes fewer blocks), which shortens bursts and cuts half-duplex collisions. Only when W is already 1 and still failing is the (hard, coordinated) rung drop used. Grows back on a sustained clean run. Reset to full on a rung change.
	int64_t gqtor_last_decode_ = 0;          // n_ of the last successful block decode; when stale (decode-starved) the receiver widens its trial toward robust rungs to catch a back-off SWITCH sent there
	int gqtor_decode_fail_ = 0;              // consecutive burst decodes that produced NO valid frame (reset on any success): a MARGINAL rung decodes sporadically so it is not "starved", but these failures are the cue to widen the trial and catch the peer's back-off SWITCH
	int64_t gqtor_adapt_hold_ = 0;           // after ANY rung change, suppress climb AND back-off until n_ passes this: the new rung needs a grace period to show its true behaviour (a freshly-switched rung has a transition transient, and a half-duplex collision right after a climb must not be misread as "too fast"), and it stops the link oscillating at a rung boundary
	void gqtor_adapt();                      // climb decision, called each burst
	void gqtor_watchdog();                   // guaranteed escape: if the link is STUCK (no window progress for kWatchdogS), raw-step DOWN one rung via gqtor_step_down. Both ends run it independently and converge with NO coordination over the dead channel — the clean fix to the back-off-over-a-failing-rung bootstrapping trap.
	bool gqtor_step_down(const std::string &why); // raw step DOWN one rung (never a SWITCH): learn a ceiling, re-chunk, converge with the peer. Returns false if already at the deepest agreed rung.
	static constexpr double kWatchdogS = 25.0;
	static constexpr int kGqClimb = 4;       // clean acked frames (× backoff) before climbing one rung — low so the link probes UP quickly out of the slow stop-and-wait rungs (the back-off hysteresis prevents overshoot; at a fast W>1 rung a single round acks W frames so it converges fast from there)
	static constexpr int kGqDrop = 6;       // consecutive DATA retransmits with no progress before backing off a rung — high enough that occasional half-duplex collisions on a good channel do not trigger a spurious down-switch, low enough that genuine rung-too-fast failure backs off promptly
	// Listen-before-talk: is the peer transmitting RIGHT NOW? A short-window RMS of what we just heard, judged
	// against a self-calibrating noise floor. Used to defer a retransmit so we never key over the peer's reply
	// (the half-duplex collision that corrupts the tail of a multi-block burst and stalls the window at W>1).
	static bool cs_spread_old() { static const bool v = SIGNUM_KNOB("GQTOR_CS_SPREAD_OLD") != nullptr; return v; }
	bool gqtor_channel_busy()
	{
		const int64_t w = gqtor_fr_.pre_n;              // ~0.1 s window
		if (n_ < w) return false;
		// A noiseless channel (GQTOR_NOISELESS): busy when the median 12 ms chunk of the last 0.1 s holds any real
		// signal (rms over 150, as the old test's absolute gate). Without it the floor was 0 there, so the old test below
		// ran, and that one seeds its floor at its first call, which on a digitally silent channel resets at every
		// silence: the next call, inside the peer's burst, seeded the floor at the burst and read it "quiet" (snd-aloop,
		// 2026-12-20: replies and retransmits keyed into the peer's bursts).
		if (gqtor_noiseless()) {
			const int64_t ck = 120;
			std::vector<double> pc;
			for (int64_t c = n_ - w; c + ck <= n_; c += ck) {
				double e = 0;
				for (int64_t i = c; i < c + ck; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; }
				pc.push_back(e / double(ck));
			}
			if (pc.empty()) return false;
			std::nth_element(pc.begin(), pc.begin() + long(pc.size() / 2), pc.end());
			gqtor_cs_med_ = pc[pc.size() / 2]; gqtor_cs_thr_ = 0; gqtor_cs_by_ = 0;
			gqtor_busy_since_ = 0;
			return gqtor_cs_med_ > 150.0 * 150.0;
		}
		// Against the receiver's own noise floor (2026-12-06): the median of the last 0.1 s in 12 ms chunks above
		// 1.5x it (a signal ~3 dB below the noise, about 8 dB PEP S/N, still counts; a static crash fills a chunk
		// or two and the median ignores it). The old floor below was seeded at the first call, which could fall
		// inside the peer's burst: it then sat at the peer's level and the peer's 8 s data burst read "quiet", so
		// with text both ways each side's retransmit keyed over the other's burst for good (clean 26 dB: 13,000
		// characters a minute instead of ~100,000).
		if (gqtor_floor_ > 0) {
			const int64_t ck = 120;
			std::vector<double> pc;
			for (int64_t c = n_ - w; c + ck <= n_; c += ck) {
				double e = 0;
				if (gq_rpow_on()) e = gq_rmed(raw_, kRing - 1, c, c + ck) * double(ck);   // GQTOR_RPOW: the floor is read the same way
				else for (int64_t i = c; i < c + ck; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; }
				pc.push_back(e / double(ck));
			}
			if (pc.empty()) return false;
			std::nth_element(pc.begin(), pc.begin() + long(pc.size() / 2), pc.end());
			const double med = pc[pc.size() / 2];
			// The threshold follows how much the quiet noise itself moves (2026-12-10): a receiver's AGC moved the noise
			// between bursts ~2.5x on the bench (FT-817), so the fixed 1.5x read "busy" on an empty channel and replies
			// were held up to 10 s while neither radio keyed. 1.25 x the spread of the last ~6 s of 100 ms chunks (40th
			// over 10th percentile), between 1.5x (a steady noise floor, as before) and 3x (an OFDM burst 6 dB over
			// the noise still reads busy). GQTOR_CS_RATIO=<x>: a fixed ratio.
			double thr = 1.5;
			{ static const double fixed = [] { const char *e = SIGNUM_KNOB("GQTOR_CS_RATIO"); return e ? std::atof(e) : 0.0; }();
			  if (fixed > 0) thr = fixed;
			  else if (cs_spread_old() && gqtor_qchunks_.size() >= 20) {
				  std::vector<double> v(gqtor_qchunks_.begin(), gqtor_qchunks_.end());
				  std::sort(v.begin(), v.end());
				  const double p10 = v[v.size() / 10], p40 = v[v.size() * 4 / 10];
				  if (p10 > 0) thr = std::min(3.0, std::max(1.5, 1.25 * p40 / p10));
			  } else if (!cs_spread_old() && gqtor_qlong_.size() >= 40) {
				  // Fix 352 (2026-12-30): the spread of the QUIET noise is read in the lowest twentieth of the last ~12 s
				  // (5th over 2nd percentile). The 40th over the 10th of ~6 s was noise against the peer's burst for a
				  // station that mostly listens (the peer on the air 60 % of the time it is not keyed itself, or more),
				  // so the threshold came out 1.25 x the burst's own level over the noise: a burst less than 2.4x over
				  // the noise could never read busy, by construction (noisy urban 25 dB and NVIS 10 dB: 1.5-2.2x).
				  // GQTOR_CS_SPREAD_OLD=1: as before.
				  std::vector<double> v(gqtor_qlong_.begin(), gqtor_qlong_.end());
				  std::sort(v.begin(), v.end());
				  const double p2 = v[v.size() / 50], p5 = v[v.size() / 20];
				  if (p2 > 0) thr = std::min(3.0, std::max(1.5, 1.25 * p5 / p2));
			  } }
			gqtor_cs_thr_ = thr;
			const int cv = gqtor_cs_contrast(med);
			bool busy = cv != 0 ? cv > 0 : med > thr * gqtor_floor_;
			gqtor_cs_by_ = cv != 0 ? (cv > 0 ? 2 : -2) : (busy ? 1 : -1);
			gqtor_cs_med_ = med;
			// A floor read while the receiver's AGC was pulled down (just after a strong burst) is too low once the
			// AGC recovers: the noise then reads "busy" for good, every reply waits out its defers and the idle
			// keepalive never goes (bench, FT-817 after a nearby IC-7300's bursts: the noise between bursts moved
			// 5x, the floor sat 3 dB under it, both ends silent until the idle timeout). Busy for longer than any
			// burst the peer can send is not the peer: re-read the floor from now. GQTOR_CS_STALE=0: off.
			static const bool stale_on = [] { const char *e = SIGNUM_KNOB("GQTOR_CS_STALE"); return !e || std::atoi(e) != 0; }();
			if (!busy) gqtor_busy_since_ = 0;
			else if (stale_on) {
				if (gqtor_busy_since_ == 0) gqtor_busy_since_ = n_;
				// the slowest rung the peer may be sending at: ours, the one we expect from it, the one we advised, and
				// the slowest agreed rung, since a peer missing our acks drops to the M-FSK floor without telling us (a
				// 10 s MF5 burst was taken for a noise rise, the floor set to its level and our burst sent over it:
				// bench 2026-12-10)
				int slow = 0;
				const int floor_id = gqtor_agreed_.empty() ? 0 : gqtor_agreed_.front();
				for (int id : {gqtor_mode_, gqtor_peer_rung_, gqtor_rx_advice_, floor_id}) if (id > 0 && (slow == 0 || signum::gqtor::rung_index(id) < signum::gqtor::rung_index(slow))) slow = id;
				const int nb = slow > 0 && signum::gqtor::mf_number(slow) > 0 ? gq_mf_window() : 1;   // (gqtor_fr_: main thread only)
				const double longest = slow > 0 ? double(gqtor_fr_.pre_max() + int64_t(nb) * gqtor_fr_.frame_body_max(slow)) / cfg_.fs : 10.0;
				if (n_ - gqtor_busy_since_ > samples(std::max(12.0, longest + 3.0))) {
					log("[gqtor] carrier sense: busy " + std::to_string(int(double(n_ - gqtor_busy_since_) / cfg_.fs)) + " s, longer than any burst of the peer: the noise rose (receiver AGC?), floor " + std::to_string(int(gqtor_floor_)) + " -> " + std::to_string(int(med)));
					gqtor_floor_ = med; gqtor_busy_since_ = 0;
					return false;
				}
			}
			return busy;
		}
		double e = 0; for (int64_t i = n_ - w; i < n_; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; }
		const double rms = std::sqrt(e / double(w));
		// floor: drop to a new quiet level at once, rise toward a louder level only slowly (so a burst does not
		// inflate the floor and blind us). Seed on the first call.
		gqtor_cs_floor_ = gqtor_cs_floor_ <= 0 ? rms : (rms < gqtor_cs_floor_ ? rms : gqtor_cs_floor_ * 0.999 + rms * 0.001);
		return rms > std::max(gqtor_cs_floor_ * 3.0, 150.0);   // 3x the floor (and a small absolute gate for a dead-quiet channel)
	}
	// Send our ARQ reply, but LISTEN-BEFORE-TALK: if the peer is still transmitting (we are hearing the tail of
	// its burst), DO NOT key our ack over it — that mutes our own receiver for the rest of the peer's burst
	// (losing its later blocks) and collides so the peer never hears our ack. Defer and re-check (EV_GQTOR_TX
	// ref=-4). Bounded, so a wedged carrier sense cannot silence us forever.
	void gqtor_reply_or_defer(bool chirp_recheck = false)
	{
		// A reply decided while a burst of ours is on the air (the decode of the peer's burst finished after we keyed):
		// gqtor_arq_tx will not stack a burst behind it, and the reply is dropped; our burst's reply timer recovers.
		// (Keeping it and sending it when our burst ends was measured on 2026-12-11 and not adopted: in nearly every
		// case our burst on the air already carried the same ack.) GQTOR_RXDBG logs every case.
		{ static const bool rxdbg = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
		  if (rxdbg && gqtor_on_air() && !SIGNUM_KNOB("GQTOR_STACK")) log("[gqtor] owed: a reply decided while our burst is on the air (ack " + std::to_string(gqtor_rx_off_) + ", our burst carried " + std::to_string(gqtor_tx_ack_) + (gqtor_tx_data_ ? ", data" : ", ack only") + ")"); }
		static const bool rdbg = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
		if (rdbg) log("[gqtor] rxdbg: reply_or_defer" + std::string(chirp_recheck ? " (chirp recheck)" : "") + " rem " + std::to_string(gqtor_peer_burst_end_ != 0 && n_ < gqtor_peer_burst_end_ + samples(0.05)) + " hold " + std::to_string(gqtor_chirp_hold_at_ >= 0) + " defers " + std::to_string(gqtor_cs_defer_));
		// the peer's burst still has blocks to come (kBurstRemCap): its end was heard early (a fade, a static crash).
		// Reply when it ends, not into it.
		if (gqtor_peer_burst_end_ != 0 && n_ < gqtor_peer_burst_end_ + samples(0.05)) {
			if (!gqtor_rem_hold_logged_) { gqtor_rem_hold_logged_ = true; log("[gqtor] the peer's burst has blocks to come (" + std::to_string(double(gqtor_peer_burst_end_ - n_) / cfg_.fs).substr(0, 4) + " s): replying when it ends"); }
			schedule(gqtor_peer_burst_end_ + samples(0.08), EV_GQTOR_TX, -4, 0); return;
		}
		gqtor_peer_burst_end_ = 0;
		// The peer has begun a burst we have not looked at yet (its chirp is in the audio after our last look): this
		// reply was decided on older audio, and keyed now it lands in that burst (simulator, NVIS: late NAKs and acks
		// keyed into the peer's next burst, after its reply timer ran out). Hold until a look has read past the chirp:
		// the reply decided there replaces this one. At most the longest burst + 1 s (a false chirp).
		// GQTOR_CHIRP_HOLD=0: off.
		{ static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_CHIRP_HOLD"); return !e || std::atoi(e) != 0; }();
		  // The hold re-checks on its own event (-8): a reply from the look that read the chirp is sent; the held one,
		  // re-checked after that look, is dropped.
		  if (on && gqtor_estab_) {
			  if (gqtor_chirp_hold_at_ >= 0) {
				  if (gqtor_looked_to_ > gqtor_chirp_hold_at_ + gqtor_rx_fr_.pre_n) {
					  gqtor_chirp_hold_at_ = -1;
					  if (chirp_recheck) { log("[gqtor] the held reply is superseded by the look at the peer's new burst"); return; }
				  } else if (n_ - gqtor_chirp_hold_since_ < samples(gqtor_burst_max() + 1.0)) {
					  if (chirp_recheck) schedule(n_ + samples(0.25), EV_GQTOR_TX, -8, 0);
					  return;
				  } else gqtor_chirp_hold_at_ = -1;   // held as long as a burst can last: send it
			  } else if (!chirp_recheck) {
				  const int64_t c = gqtor_unread_chirp();
				  if (c >= 0) {
					  gqtor_chirp_hold_at_ = c; gqtor_chirp_hold_since_ = n_;
					  log("[gqtor] the peer began a burst we have not looked at yet (chirp at " + std::to_string(double(c) / cfg_.fs).substr(0, 7) + " s): holding our reply");
					  schedule(n_ + samples(0.25), EV_GQTOR_TX, -8, 0); return;
				  }
			  } else return;   // a re-check with no hold (cleared by a fresh reply): nothing to send
		  } }
		if (gqtor_channel_busy() && gqtor_cs_defer_ < kCsDefers) { gqtor_cs_defer_++; gqtor_cs_note(); schedule(n_ + samples(0.25), EV_GQTOR_TX, -4, 0); return; }
		gqtor_cs_defer_ = 0; gqtor_cs_decn_ = 0;
		gqtor_arq_tx(n_ + samples(0.08));
	}
	bool gqtor_estab_ = false;               // a valid GQTor frame has arrived from the peer: the GQTor link is confirmed up
	bool gqtor_peer_estab_ = false;          // the peer's frame says IT has heard US (its "established" flag): stop re-acking
	int gqtor_ka_ = 0;                        // consecutive upgrade keepalives with no peer reply (failsafe disconnect)
	bool gqtor_detect_ = false;              // listening for a GQTor upgrade frame on a GQTor-capable P3 link
	bool gqtor_switch_sent_ = false;         // master: sent the "GQGO" switch SI over P3, waiting for it to be delivered+acked before flipping
	bool gqtor_rx_first_done_ = false;       // a burst of this link decoded already (the first one is always answered)
	bool gqtor_tx_lead_ = false;             // engaged GQTor as the TRANSMITTER (the P3 sender at the switch): uses the shorter retransmit cadence so a synced pair desyncs and cannot deadlock (both keyed, neither hearing)
	bool gqtor_switching_ = false;           // slave: got "GQGO" — suppress P3 text/QRT (misdecoded GQTor audio) until GQTor engages or times out
	int64_t gqtor_switch_at_ = 0;            // when gqtor_switching_ began (revert to P3 if GQTor never engages)
	void gqtor_switch_received();            // peer announced (over reliable P3) that it is switching to GQTor now
	void gqtor_start();                      // begin the GQTor cadence on this link (env bring-up modes)
	void gqtor_link_ready();                 // a GQTor-capable P3 link is up: arm detection, master upgrades
	void queue_gqtor(int64_t at);            // build + tx_push one GQTor data frame (beacon)
	double gqtor_dbg_floor_ = 0, gqtor_dbg_pall_ = 0, gqtor_dbg_ptail_ = 0;   // GQTOR_RXDBG only
	int64_t gqtor_dbg_launch_n_ = 0;                                          // GQTOR_RXDBG only: when the look in flight was launched
	void gqtor_rx_poll();                    // async-decode new raw_; deliver / drive the ARQ
	void gqtor_arq_tx(int64_t at);           // send one ARQ burst: chirp + up to W window frames (seq + ack + data)
	void gqtor_begin_tx(int64_t at);         // P3 top + peer's S (CS_S upgrade): engage GQTor as the transmitter
	bool gqtor_arq_rx_frame(const std::vector<uint8_t> &by, int id);   // process one decoded peer frame (ack slide + in-order deliver); id = the rung it decoded at
	void gqtor_send_switch(int64_t at);      // send one SWITCH(gqtor_switch_to_) control frame at the current rung
	void gqtor_request_rung(int id);         // begin a confirmed switch to rung `id` (the policy / a test trigger calls this)
	void gqtor_note_rx_snr(const signum::gqtor::DecodedBurst &br);
	void gqtor_ack_rung_fix();                                  // GQTOR_ACK_RUNG: an OFDM short ack moves gqtor_peer_rung_ off the floor
	int gqtor_low_ofdm();                                       // the lowest agreed OFDM rung (0: none)
	int gqtor_eff_window();            // effective ARQ window (chat forces 1; GQTOR_WINDOW env overrides)
	void gqtor_qrt();                        // QRT on a GQTor link, one try: the QRT burst, then wait for the peer's acknowledgement (EV_GQTOR_TX -3)
	void gqtor_qrt_ack();                    // the peer's QRT heard: send our acknowledgement burst, then tear down
	int64_t gqtor_qrt_burst(bool ack);       // put one QRT (or acknowledgement) burst on the air; returns its end
	void gqtor_qrt_shape(int rung, int &id, int &copies);   // the frame id and copies a QRT burst at `rung` uses
	int64_t gqtor_qrt_listen();              // the wait after our QRT for the peer's acknowledgement burst
	int64_t gqtor_floor_block();             // the longest M-FSK floor block either end may be using (0: no floor rung involved)
	bool caller() const { return master_; }         // we called (valid while/after a link)
	// Answer incoming calls (default) or not: with OFDM answering only, or while
	// the OFDM modem has the link (a multi-modem station).
	// Our connect text as callee (the firmware's "CMSG": LinBPQ turns it off,
	// and its BBS then speaks first). Empty: the first P3 packet is idle.
	void set_greeting(const std::string &g) { cfg_.p3_greeting = g; }
	bool answer() const { return answer_; }
	void set_answer(bool on)
	{
		answer_ = on;
		if (!on && state_ == ST_LISTEN) state_ = ST_IDLE;
		else if (on && state_ == ST_IDLE) state_ = ST_LISTEN;
	}
	int link_plevel() const { return p1_link_ ? 1 : p3_ ? 3 : 2; }   // level of the current/last link
	// Why the last link ended (" (timeout)", " (QRT received)", ...; "" while up)
	const std::string &link_note() const { return link_note_; }
	// Decode margin (the design notes 2): for each received data packet decoded on
	// a worker (P2, P3 short and long), how long before its deadline (our answer
	// due) the decode was done, in ms; late = not done in time (the packet then
	// counts as failed). Per link (reset at link up). Real time only.
	struct DecodeStats {
		long n = 0, late = 0, late_sl1 = 0;       // margins measured; late main decodes; late SL1 fallback tries (P3)
		long late_bk = 0;                         // late break-in decodes (we were sending: the peer's break-in answered blind)
		double last_ms = NAN, min_ms = NAN, sum_ms = 0;
		int last_level = 0;                       // the speed level the last one was decoded at
		std::array<float, 32> recent{};           // the last 32 margins (ms; late: -1), ring
		int rn = 0;
		double median_recent() const
		{
			const int k = int(std::min<long>(n + late, long(recent.size())));
			if (k == 0) return NAN;
			std::array<float, 32> c = recent;
			std::sort(c.begin(), c.begin() + k);
			return c[size_t(k / 2)];
		}
	};
	const DecodeStats &decode_stats() const { return dstats_; }
	// Load counters for the host's CPU health indicator (src/cpu_health.hpp): cumulative since this
	// station was built (never reset by a link), real-time (paced) runs only. The host polls them and
	// works out the rest; the modem only counts (no clock, no OS calls beyond what it already uses).
	struct LoadCounters {
		long late = 0;          // main decodes not done in time (note_late)
		long late_bk = 0;       // late break-in decodes
		long thin = 0;          // decodes done with less than kThinMs to spare
		long caps = 0;          // computer back-off steps (the P3 receive level capped lower)
		long hiccups = 0;       // late or thin decodes treated as a hiccup (fix 264: no back-off for them)
		long fallbacks = 0;     // adaptive features switched off by level (long packets)
		long fb_p3_levels = 0;  // CPU fallback applied (TODO 5): P3 packets tried at the expected level only
		long sl1_rescue = 0;    // packets taken from the SL1 try because the main decode was late
		long tx_late = 0;       // transmit bursts whose audio was not ready at their start
		long look_wait = 0;     // P3 control-signal looks waited for before our next burst (fix 250)
		double last_thin_ms = NAN;   // the margin of the last thin decode
		double last_tx_wait_ms = 0;  // how long the last late transmit audio was waited for
		int last_late_level = 0;     // the speed level of the last late decode
	};
	const LoadCounters &load_counters() const { return load_; }
	// Back-off (the design notes 3): the computer throttling now (the real-time audio loop, from
	// sysmon every 2 s); the P3 receive level cap in force (6: none)
	void set_computer_throttled(bool t) { throttled_ = t; }
	int p3_level_cap() const { return p3_cap_; }
	// Front panel statistics of the current/last link (counted at single
	// points, no protocol logic): control signals sent and classified per
	// letter (P Q R S T), text bytes received / queued by the host, link start.
	// pk_ok / pk_err / pk_rep: the packet checks of this link (P2/P3), as the Idle/Request and
	// Traffic/Error LEDs show them: good, nothing decoded (error), a repeat (received again, or
	// asked for again); q_hist: the last 16, newest in bit 0, 1 = good; q_n: how many so far.
	struct PanelStats { std::array<int, 5> cs_tx{}, cs_rx{}; size_t rx_bytes = 0, tx_text = 0; int64_t t_up = -1;
	                    int pk_ok = 0, pk_err = 0, pk_rep = 0, q_n = 0; unsigned q_hist = 0; };
	const PanelStats &panel_stats() const { return pstats_; }
	// Link quality for the front panel: the share of good checks among the last 16, in percent
	// (-1: none yet this link, or a P1 link, which does not count them).
	int link_quality() const
	{
		const int n = std::min(16, pstats_.q_n);
		if (!link_up_ || state_ == ST_P1 || n == 0) return -1;
		return (100 * __builtin_popcount(pstats_.q_hist & ((1u << n) - 1u)) + n / 2) / n;
	}
	double link_seconds() const { return link_up_ && pstats_.t_up >= 0 ? double(n_ - pstats_.t_up) / cfg_.fs : 0.0; }
	double panel_afc_hz() const { return afc_hz(); }   // tracked frequency offset of the peer
	double p3_rx_shift_hz() const { return -p3_rx_df_; }   // the P3 receive shift, Hz as heard (tests)
	int last_cs_rx() const { return last_rx_cs_; }
	int last_cs_tx() const { return last_tx_cs_; }
	// Extended status (host mode channel 254, "G3"; LinBPQ's
	// driver reads it): mode << 4 | sending << 3 | state, level, speed
	// level, frequency offset (128: unknown). Modes: 0 STANDBY, 2 ARQ;
	// states: 1 REQUEST (calling), 2 TRAFFIC. Layout from LinBPQ's decoder and
	// the reference firmware's answer (F7 00 01 80 in standby), 2026-10-19.
	void host_status(uint8_t out[4]) const;
	// Front panel: speed level of the current link (P2 1-4, P3 SL 1-6; 0 =
	// none) and the data type of the last received data packet (status bits 2-4).
	int speed_level() const { return !link_up_ ? 0 : state_ == ST_P1 ? (p1_->link_baud() == 200 ? 2 : 1) : p3_ ? p3_level_ : level_; }
	// Front panel, one row per direction (owner, 2026-11-22: "a TX row with speed LEDs and an RX row"): the level
	// this station sends at and the level it expects the other station to send at, and long or short packets each
	// way. P3 keeps the two apart (p3_level_ / p3_rx_level_); P2 has one level_, set to rx_level_ while receiving,
	// so its TX row shows the level last sent at or now expected. P1: the link's baud rate both ways, no long packets.
	int rx_speed_level() const { return !link_up_ ? 0 : state_ == ST_P1 ? speed_level() : p3_ ? p3_rx_level_ : std::max(1, rx_level_); }
	bool tx_long_packets() const { return link_up_ && state_ != ST_P1 && (p3_ ? p3_long_ : long_); }
	bool rx_long_packets() const { return link_up_ && state_ != ST_P1 && (p3_ ? p3_rx_long_ : rx_long_); }
	// Front panel (owner, 2026-11-22): what the receiver hears (rx_meter.hpp: the S/N during a link, the audio
	// level always), and how the far end hears us: the meaning of the last control signal it sent back while we
	// send (FAR_* bits, 0 = none or not sending; kept for two long cycles: a missing answer darkens it at once).
	const RxMeter &rx_meter() const { return meter_; }
	bool rx_snr(double &db) const { return link_up_ && meter_.snr(db); }
	enum { FAR_OK = 1, FAR_REPEAT = 2, FAR_FASTER = 4, FAR_SLOWER = 8, FAR_LENGTH = 16 };
	int far_end() const
	{
		if (!link_up_) return 0;
		if (state_ == ST_P1) return p1_ && p1_->sending() ? p1_->far_end() : 0;
		return (state_ == ST_ISS || state_ == ST_BK_SENT) && far_n_ >= 0 && n_ - far_n_ < samples(2 * lcyc_s()) ? far_ : 0;
	}
	// Front panel (mode lamps): the P1 phase of a call (calling or
	// setting up) runs at 200 Bd, or 100 Bd after a CS4 answer.
	bool p1_phase() const { return !link_up_ && setting_up() && state_ != ST_P3SETUP; }
	int p1_baud() const { return p1_slow_ ? 100 : 200; }
	int last_rx_type() const { return last_rx_type_; }
	// Front-panel LEDs as seen on the reference unit. Each per-cycle result holds
	// until the next packet/acknowledgement check, i.e. one cycle.
	// Idle/Request: 1 green = the packet (received new / being sent) holds
	// idle fill, 2 red = a repeat (received again / asked for again).
	// Traffic/Error: 1 green = it carries data, 2 red = nothing decoded (bad
	// CRC / no acknowledgement).
	int led_idle_req() const { return link_up_ ? led_ir_ : 0; }
	int led_traffic_err() const { return link_up_ ? led_te_ : standby_status() == 0xF7 ? 1 : 0; }   // standby: green = channel busy
	int led_marq() const { return link_up_ ? led_marq_ : 0; }
	// Send green: we are the sender (the whole time, not only while keyed;
	// also while calling). CHO red: from a change of direction until the
	// first good packet or acknowledgement in the new direction.
	bool led_send() const { return state_ == ST_ISS || state_ == ST_CALLING || state_ == ST_GQCALL; }
	bool p1_sending() const { return state_ == ST_P1 && p1_ && p1_->sending(); }   // the panel's Send lamp on a P1 link
	bool led_cho() const { return link_up_ && led_good_role_ >= 0 && led_good_role_ != (state_ == ST_ISS ? 1 : 0); }
	// Tracking green: a frequency correction was applied this cycle.
	bool led_tracking() const { return link_up_ && led_trk_n_ >= 0 && n_ - led_trk_n_ < samples(cyc_s()); }
	// Compress: the data type of the packet being sent (as sender) or the
	// last received one (status bits 2-4; 4-7 PMC, 1-2 Huffman).
	int panel_data_type() const { return state_ == ST_ISS ? led_tx_type_ : last_rx_type_; }
	// Channel busy (busy_detector.hpp): the standby status byte, 0x87 free / 0xF7 busy,
	// 0xE7 in Listen mode (no busy given there). busy_lamp(): the same detector in any
	// standby (Listen too): 1 busy, 0 free, -1 not evaluated (link).
	void set_listen(bool on) { listen_cmd_ = on; }
	// Fix 269: the other station is a Signum (its marker or encryption record read on this link; the
	// core sets it from src/peer_id.hpp every audio period, false while not known).
	void set_peer_signum(bool on) { peer_signum_ = on; }
	bool peer_signum() const { return peer_signum_; }
	// Fix 315: a longer audio path between two Signums, learnt. Each station times itself with its own round trip,
	// whose hardware part (radio + sound card) is a 20 ms guess until it calibrates against the reference unit,
	// which between two Signums it never does. As the link's master (the caller) our transmissions are on our own
	// grid and the callee times its answers to land on it: its answers reach us by both stations' estimate errors
	// late (each round trip less what that station expects of it). That sum is what the callee's P1 answers to our
	// call show: path_late_ms() is how much later they came than two exact estimates would give (0: earlier, a few ms
	// late, not read, not a real-time link or not the caller). It travels to the callee in the capability record
	// (tag d, peer_caps.hpp), and the callee (set_path_late) answers that much (less kPathSlackS) earlier for the rest of the link, as if
	// its own hardware round trip were that much longer: our looks then find its control signals and break-ins in
	// place. Loopback, both stations' receive 30 ms longer (prime 40 ms): the callee's answers came 19.7 ms late
	// (true sum 20 ms), every break-in of the callee was read too late and the chat never turned over; with the callee
	// 20 ms earlier it passed. kPathAnsS: where a Signum callee's P1 answers come with both estimates exact, measured
	// on the ALSA loopback (known hardware round trip 0 ms; delays 0 and 30 ms: answers at +1.0827 and +1.1429 s with
	// our rt_latency -1.7 ms, sums -40 and +20 ms): kP1Reply + 0.1255 s + rt_latency, to 0.2 ms. Only the master
	// measures, only the slave applies, only on the record of a Signum: the reference unit never reads the tag (it
	// skips the record) and never sees our timing change. SIGNUM_PEER_PATH_OLD=1: neither.
	// kPathSlackS: the callee moves by the reading less this. Its own turnaround shrinks by what it moves (the decode must
	// be in before the answer goes): at 30 ms more on each side, moved by the whole 20 ms, its control signals were queued
	// 5-10 ms after their start in every cycle, a break-in went out 13 ms late and the chat stalled (2 of 3 runs). Our looks
	// take a control signal or break-in 10 ms late (25 ms more on each side passed 3 of 3 unmoved).
	static constexpr double kPathAnsS = 0.1255, kPathMinS = 0.004, kPathMaxS = 0.080, kPathSlackS = 0.006;
	static bool peer_path_old() { static const bool v = SIGNUM_KNOB("SIGNUM_PEER_PATH_OLD") != nullptr; return v; }
	int path_late_ms() const
	{
		if (peer_path_old() || !cfg_.realtime || !master_ || p1_trk_n_ <= 0) return 0;
		if (p1_trk_hi_ - p1_trk_lo_ > double(samples(0.003))) return 0;                 // (answers that disagree: no reading)
		const double s = p1_trk_sum_ / p1_trk_n_ / cfg_.fs - kP1Reply - kPathAnsS - double(cfg_.rt_latency_s);
		return s >= kPathMinS ? int(std::lround(std::min(s, kPathMaxS) * 1000.0)) : 0;
	}
	// The callee: the master's reading (ms); once per link, slave only, P3 links only, undone when the link ends.
	bool set_path_late(int ms)
	{
		if (peer_path_old() || !cfg_.realtime || !link_up_ || !p3_ || master_ || path_late_s_ != 0.0 || ms <= 0) return false;   // (P3 only: what was measured)
		path_late_s_ = std::min(double(ms) / 1000.0, kPathMaxS) - kPathSlackS;
		if (path_late_s_ <= 0.0) { path_late_s_ = 0.0; return false; }
		cfg_.rt_latency_s += float(path_late_s_); cfg_.reply_adjust_s -= float(path_late_s_);
		if (p1_) p1_->set_rt_latency(cfg_.rt_latency_s);
		// What we send on our own lattice (our P3 packets, a break-in sent again) follows our last burst, not what we
		// hear: if such a chain is running, its next burst moves the same amount once (path_chain_shift). On the
		// loopback the record came in the packet our first break-in answered, and every repeat of that break-in went
		// at the old time: none was read.
		chain_path_s_ = state_ == ST_ISS || state_ == ST_P3SETUP || state_ == ST_BK_SENT ? 0.0 : path_late_s_;
		char b[220];
		std::snprintf(b, sizeof b, "the other Signum read our answers %d ms later than both stations' timing expects (a longer audio path): we answer %d ms earlier on this link (fix 315)", ms, int(std::lround(path_late_s_ * 1000.0)));
		log(b);
		return true;
	}
	double path_late_s() const { return path_late_s_; }
	// Fix 315: samples our next burst on our own lattice moves earlier (once), and the lattice is then on the new timing
	int64_t path_chain_shift() { const double d = path_late_s_ - chain_path_s_; chain_path_s_ = path_late_s_; return d != 0.0 ? samples(d) : 0; }
	void path_chain_new() { chain_path_s_ = path_late_s_; }   // a burst placed from what we heard: on the new timing already
	bool p3_late_whole() const { return late_psk_whole(); }   // a late short P3 burst goes whole (fix 257) now
	uint8_t standby_status() const { return !standby() ? 0 : listen_cmd_ ? 0xE7 : busy_.busy() ? 0xF7 : 0x87; }
	int busy_lamp() const { return !standby() ? -1 : busy_.busy_lamp() ? 1 : 0; }
	// New FSK tone pair (P1 phase and P2 PSK centre); only while no link is up.
	void set_tones(float lo, float hi)
	{
		if (state_ != ST_IDLE && state_ != ST_LISTEN) return;
		cfg_.tone_lo = lo; cfg_.tone_hi = hi;
		disc_ = decltype(disc_)(cfg_.fs, (lo + hi) / 2, hi - lo);
		busy_.set_tones(lo, hi);
	}
	bool connected() const { return state_ >= ST_ISS; }
	bool idle() const { return state_ == ST_IDLE; }
	bool ptt() const { return ptt_; }
	int level() const { return level_; }
	std::string take_rx() { std::string s; s.swap(rx_); return s; }
	// Signum's own SIs received on a P2/P3 link (function code 'X', compress.hpp SiFilter): each body with
	// its position in the text take_rx() returns; call it right after take_rx(), on the same thread.
	struct SiMsg { size_t pos; std::string body; };
	std::vector<SiMsg> take_si() { std::vector<SiMsg> v; v.swap(si_rx_); return v; }
	// Sends one of our SIs (0x1C, 'X', body, space) at this point of the text stream, unescaped, so that the far end's
	// SI layer reads it (a reference unit skips it). The body: 0x21-0x7E only, never 0x1C-0x1E or a
	// space (the caller's rule). P2/P3 links only (never P1: other P1 equipment may print it).
	// priority: jump this SI ahead of any already-queued host text, instead of appending after it. The
	// capability marker uses this: a bulk send (a long paste — exactly the GQTor use case) would otherwise
	// bury the marker behind hundreds of KB that drain at the link rate, so it never transmits and the peer
	// never learns we are GQTor-capable (no upgrade). We insert at the front of the UNSENT portion — after
	// the in-flight packet's bytes [0, pending_used_), which stay put so the ARQ position tracking and any
	// retransmit are unaffected — so the marker rides the very next packet regardless of the backlog.
	static std::string dbg_esc(const std::string &s) { std::string o; for (unsigned char c : s) { if (c >= 32 && c < 127) o += char(c); else { char b[8]; std::snprintf(b, sizeof b, "\\x%02x", c); o += b; } } return o; }
	void send_si(const std::string &body, bool priority = false)
	{
		if (state_ == ST_P1) return;
		std::string si;
		si += '\x1c'; si += 'X'; si += body; si += ' ';
		// GQTor carries the same run-length-coded stream as P3 (gqtor_plain_ holds whole tokens only), so the
		// system sequences that encryption, signing and the capability marker ride on cross a GQTor link too.
		if (gqtor_active_) {
			if (priority) gqtor_plain_.insert(0, si);
			else { gqtor_plain_ += rle_tx_.flush(); gqtor_plain_ += si; }
			gqtor_kick();
			return;
		}
		if (priority) {
			const size_t front = txq_boundary(std::min(txq_.size(), size_t(std::max(0, pending_used_))));
			if (SIGNUM_KNOB("SIGNUM_TXQDBG")) log("[txqdbg] priority SI at " + std::to_string(front) + " of " + std::to_string(txq_.size()) + " (pending_used " + std::to_string(pending_used_) + "), before: '" + dbg_esc(txq_.substr(front > 24 ? front - 24 : 0, front > 24 ? 24 : front)) + "' after: '" + dbg_esc(txq_.substr(front, 24)) + "'");
			txq_.insert(front, si);
		} else {
			txq_ += rle_tx_.flush();                   // a held run first, so the SI follows it in the stream
			txq_ += si;
		}
		if (state_ == ST_ISS && !premod_.empty()) premod_stale_ = true;
		if (SIGNUM_KNOB("SIGNUM_SIDBG")) log("[sidbg] send_si pri=" + std::to_string(int(priority)) + " state=" + std::to_string(int(state_)) + " txq=" + std::to_string(txq_.size()) + " premod=" + std::to_string(premod_.size()) + " bodylen=" + std::to_string(body.size()));
	}
	// Is a system sequence whose body starts with `prefix` still waiting to be sent (queued, not yet in a packet)?
	bool si_unsent(const std::string &prefix) const
	{
		const std::string key = std::string("\x1cX") + prefix;
		if (gqtor_active_) return gqtor_plain_.find(key) != std::string::npos;
		const size_t from = std::min(txq_.size(), size_t(std::max(0, pending_used_)));
		return txq_.find(key, from) != std::string::npos;
	}
	std::string take_log() { std::string s; s.swap(log_); return s; }

	int16_t tick(int16_t rx_sample);
	int16_t tick_timed(int16_t rx_sample);   // tick() without the GQTOR_CORPUS recording
	// Fix 290: in real time a sample whose work took more than SLOW_TICK_MS (default 10 ms; 0 = off) on the audio loop
	// is logged with the events handled in it ("[slow] ..."): the bench's underruns showed "this period's work 70-80 ms"
	// with every wake-up on time, and nothing said what the loop had been doing.
	static double slow_tick_ms() { static const double v = SIGNUM_KNOB("SLOW_TICK_MS") ? std::atof(SIGNUM_KNOB("SLOW_TICK_MS")) : 10.0; return v; }
	std::vector<int> slow_evs_;
	int slow_logs_ = 0;
	int16_t tick_inner(int16_t rx_sample);

private:
	enum State { ST_IDLE, ST_LISTEN, ST_CALLING, ST_SETUP_M, ST_SETUP_S, ST_P3SETUP, ST_UNPROTO, ST_ISS, ST_IRS, ST_BK_SENT, ST_P1, ST_GQCALL };   // ST_GQCALL: placing a direct GQTor call
	enum EvType { EV_P1_CS, EV_P1_PKT, EV_P1_AGAIN, EV_REPLY, EV_BK_DONE, EV_PACKET, EV_P3, EV_P3_LAUNCH, EV_BK_DATA, EV_P3_SYNC, EV_P2_SYNC, EV_P3_SL1, EV_P2_LAUNCH, EV_BK_AGAIN, EV_P3L_LAUNCH, EV_UNPROTO, EV_P3L_SYNC, EV_P3L_PRE, EV_P2L_PRE, EV_GQTOR_TX, EV_GQTOR_RX };
	struct Event { int64_t at; EvType type; int64_t ref; int arg; };
	// fut: audio still being made on a worker (play() takes it at `start`)
	// P2_TX_PROF=1 (test): when a burst made on a worker was submitted, began and ended (steady clock, ms),
	// logged when the audio loop had to wait for it (P2 bursts, and P3 data bursts since fix 273)
	struct TxTrace { std::atomic<double> sub{0}, beg{0}, end{0}; std::atomic<int> khz{0}; int64_t queued_n = 0; bool hit = false; };
	static int cur_khz() { int v = 0; if (FILE *f = std::fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r")) { if (std::fscanf(f, "%d", &v) != 1) v = 0; std::fclose(f); } return v; }
	static double now_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	static bool tx_prof() { static const bool on = SIGNUM_KNOB("P2_TX_PROF") != nullptr; return on; }
	template <class F> static auto traced(std::shared_ptr<TxTrace> tr, F f) { tr->sub = now_ms(); return [tr, f]() { if (tx_prof()) tr->khz = cur_khz(); tr->beg = now_ms(); auto r = f(); tr->end = now_ms(); return r; }; }
	// A P2 long packet made in pieces on a worker (p2::modulate_range; scs-modem TODO: the one-core
	// sender): its first kHead samples first, then kChunk at a time; `done` says how far it is. The
	// audio loop plays (and shifts) what is done and waits only for a sample not yet made.
	// P2_TX_PIECES_OLD=1: made whole (the audio loop waits for all of it at its start), as before.
	struct TxProg {
		static constexpr size_t kHead = 480, kChunk = 2048;   // 50 ms, then 213 ms
		p2::ModPlan plan;
		std::vector<float> y;
		std::atomic<size_t> done{0};
		std::mutex m;
		std::condition_variable cv;
		void make()
		{
			for (size_t a = 0; a < y.size();) {
				const size_t b = std::min(y.size(), a + (a == 0 ? kHead : kChunk));
				p2::modulate_range(plan, y.data(), a, b);
				if (test_us() > 0) std::this_thread::sleep_for(std::chrono::microseconds(int64_t(test_us() * double(b - a) / 256.0)));
				{ std::lock_guard<std::mutex> lk(m); done.store(b, std::memory_order_release); }
				cv.notify_all();
				a = b;
			}
		}
		size_t ready() const { return done.load(std::memory_order_acquire); }
		// test hook: P2_TEST_TX_US=U, a P2 long packet's audio made
		// as slowly as on a slow core: U microseconds more per 256 samples made (600: ~75 ms a packet)
		static int test_us() { static const int v = SIGNUM_KNOB("P2_TEST_TX_US") ? std::atoi(SIGNUM_KNOB("P2_TEST_TX_US")) : 0; return v; }
		void wait(size_t n) { std::unique_lock<std::mutex> lk(m); cv.wait(lk, [&] { return done.load(std::memory_order_acquire) >= std::min(n, y.size()); }); }
		// at most ms; true when made up to n
		bool wait_ms(size_t n, double ms)
		{
			std::unique_lock<std::mutex> lk(m);
			return cv.wait_for(lk, std::chrono::duration<double, std::milli>(std::max(0.0, ms)), [&] { return done.load(std::memory_order_acquire) >= std::min(n, y.size()); });
		}
	};
	// Fix 290 (bench 2026-12-15, a loaded laptop: "this period's work 70-80 ms" with every wake-up on time, i.e. the
	// audio loop blocked on our own work): a burst whose audio a worker has not made by its start is waited for at
	// most TX_WAIT_MS (default 25 ms, inside the 40 ms playback cushion, so a wait that short costs nothing on the
	// air); after that the audio loop goes on, the part not made by its time is not sent (silence, keyed) and the
	// rest goes out when made, at its own place. Before, the loop waited for all of it: a 121 ms wait under load
	// (measured, snd-aloop) underran playback (which drops that much of the burst anyway) and lost 130 ms of capture,
	// so what we were about to hear was lost too. TX_WAIT_MS=0: wait for all of it, as before.
	static double tx_wait_ms() { static const double v = SIGNUM_KNOB("TX_WAIT_MS") ? std::atof(SIGNUM_KNOB("TX_WAIT_MS")) : 25.0; return v; }
	static bool tx_pieces_on() { static const bool old = SIGNUM_KNOB("P2_TX_PIECES_OLD") != nullptr || SIGNUM_KNOB("TX_TEST_STEP") != nullptr; return !old; }
	struct TxBurst {
		int64_t start; std::vector<float> audio; std::shared_future<std::vector<float>> fut; bool shifted = false; std::shared_ptr<TxTrace> tr;
		bool gq = false;                                // a GQTor link burst (gqtor_tx_push)
		std::shared_ptr<signum::gqtor::CorpusTruth> truth;   // GQTOR_CORPUS: its rung and frames, logged as it starts
		std::shared_ptr<TxProg> prog;                   // made in pieces (audio unused)
		double df = 0;                                  // prog: its shift (chosen at its start)
		std::vector<float> sy; long sdone = 0;          // prog with a shift: the shifted samples, made up to sdone
		int64_t n_hint = 0;                             // fut: its length, known before it is made (gqtor_make_burst)
		double waited_ms = 0;                           // fix 290: how long the audio loop has waited for its audio so far
		bool gave_up = false;                           // fix 290: the wait ran out: what is not made by its time is not sent
		size_t len() const { return prog ? prog->y.size() : (audio.empty() && fut.valid()) ? size_t(n_hint) : audio.size(); }
	};
	// Fix 253: a burst queued after its start never sends its first part (play() is at n_): counted
	// and logged (in real time always, as a late TX audio; lockstep with --debug), so a look that
	// decides too late shows.
	int tx_cut_ = 0;
	void tx_push(TxBurst &&tb)
	{
		if (tb.start < n_) {
			tx_cut_++;
			if (debug_ || cfg_.realtime) {             // (fix 290: which burst: its length and our state, for the bench's logs)
				char b[160]; std::snprintf(b, sizeof b, "TX burst queued %.1f ms after its start: its first part not sent (a %.0f ms burst, state %d)",
				                           1e3 * double(n_ - tb.start) / cfg_.fs, 1e3 * double(tb.len()) / cfg_.fs, int(state_));
				log(b);
			}
		}
		tx_.push_back(std::move(tb));
	}
	// A GQTor link burst. Only one may be on the air or waiting: two send paths can fire within milliseconds (a
	// reply timeout just before the late-decoded reply it was waiting for; the idle-text kick just after the
	// direct call's opening burst was scheduled), and the two bursts then overlapped on the air and neither
	// decoded. A newer burst REPLACES one of ours not yet started (it was built from older state), and waits for
	// one already on the air (+50 ms). Returns the start it was given.
	// GQTor burst synthesis (2026-12-10). Made on the audio thread it stalled a Pi 4 for ~100 ms a burst (and up to
	// 785 ms at a call): 23 of its 33 real-time underruns on the bench fell on a burst being made. Now made on a
	// worker with its own Framer (in gqtor_txw_, shared with the job so a late job never outlives it). The length
	// comes from the layout first (pre_len + blocks x frame_body, the same as the made burst: checked for every rung,
	// both pilot spacings), so the link timers need not wait for it. The start moves later by that rung's recent make
	// time (x1.5 + 20 ms; 150 ms until measured) so play() finds it ready. Outside real time (the simulator's
	// lockstep) it is made in place. GQTOR_TX_ASYNC=0: in place always. Returns the length (0: nothing to send).
	struct GqTxWork { signum::gqtor::Framer fr; std::mutex mu; std::array<std::atomic<float>, 128> ms; GqTxWork() { for (auto &m : ms) m.store(-1.0f); } };
	std::shared_ptr<GqTxWork> gqtor_txw_ = std::make_shared<GqTxWork>();
	int64_t gqtor_make_burst(TxBurst &tb, int id, std::vector<std::vector<uint8_t>> infos, int pilotP = 0)
	{
		if (infos.empty() || id <= 0 || id >= 128) return 0;
		const int64_t len = int64_t(gqtor_fr_.pre_len(id)) + int64_t(gqtor_fr_.burst_body(id, int(infos.size()), pilotP));
		if (corpus_.active()) { tb.truth = std::make_shared<signum::gqtor::CorpusTruth>(); tb.truth->id = id; tb.truth->pilotP = pilotP; tb.truth->infos = infos; }
		static const bool async_on = [] { const char *e = SIGNUM_KNOB("GQTOR_TX_ASYNC"); return !e || std::atoi(e) != 0; }();
		if (!cfg_.realtime || !async_on || len <= 0 || pool_.size() == 0) {
			tb.audio = gqtor_fr_.make_tx_multi(id, infos, pilotP);
			signum::gqtor::scale_to_peak(tb.audio);
			return int64_t(tb.audio.size());
		}
		const float known = gqtor_txw_->ms[size_t(id)].load();
		const double lead_ms = 1.5 * (known >= 0 ? double(known) : 150.0) + 20.0;
		tb.start = std::max(tb.start, n_ + int64_t(lead_ms * 1e-3 * cfg_.fs));
		tb.n_hint = len;
		tb.fut = pool_.submit([w = gqtor_txw_, id, infos = std::move(infos), pilotP, len]() {
			const auto t0 = std::chrono::steady_clock::now();
			std::vector<float> y;
			{ std::lock_guard<std::mutex> lk(w->mu); y = w->fr.make_tx_multi(id, infos, pilotP); }
			signum::gqtor::scale_to_peak(y);
			y.resize(size_t(len), 0.0f);                // exactly the length the timers were given
			const float ms = float(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
			const float old = w->ms[size_t(id)].load();
			w->ms[size_t(id)].store(old < 0 ? ms : 0.7f * old + 0.3f * ms);
			return y;
		}, true).share();
		return len;
	}
	bool gqtor_on_air() const   // a GQTor burst of ours has started and not ended
	{
		for (const TxBurst &o : tx_) if (o.gq && o.start <= n_ && o.start + int64_t(o.len()) > n_) return true;
		return false;
	}
	int64_t gqtor_on_air_end() const   // the end of our GQTor bursts on the air or queued behind them (n_: none)
	{
		int64_t e = n_;
		for (const TxBurst &o : tx_) if (o.gq && o.start + int64_t(o.len()) > e) e = o.start + int64_t(o.len());
		return e;
	}
	uint32_t gqtor_tx_ack_ = 0;              // the ack our last ARQ burst carried
	bool gqtor_tx_data_ = false;             // our last ARQ burst carried data frames
	int64_t gqtor_tx_push(TxBurst &&tb)
	{
		tb.gq = true;
		gqtor_retx_jittered_ = false;                   // a new burst: its reply timer gets its own back-off
		for (size_t i = 0; i < tx_.size();) {
			const TxBurst &o = tx_[i];
			if (!o.gq) { i++; continue; }
			if (o.start > n_) { tx_.erase(tx_.begin() + long(i)); log("[gqtor] a newer burst replaces one not yet sent"); continue; }
			const int64_t end = o.start + int64_t(o.len());
			if (end > n_ && tb.start < end + samples(0.05)) tb.start = end + samples(0.05);
			i++;
		}
		const int64_t s = tb.start;
		gqtor_tx_end_ = tb.start + int64_t(tb.len());
		tx_push(std::move(tb));
		return s;
	}
	// ~13.6 s at 9600 Hz. A memory-starved build (esp32/, no PSRAM) may set
	// SIGNUM_P2_RING_LOG2 lower; history older than the ring is then unavailable.
#ifndef SIGNUM_P2_RING_LOG2
#define SIGNUM_P2_RING_LOG2 19   // 55 s: an M-FSK floor burst (MF1: one 26 s block) plus the window the floor receiver keeps
#endif
	static constexpr int64_t kRing = int64_t(1) << SIGNUM_P2_RING_LOG2;

	int64_t samples(double s) const { return int64_t(std::llround(s * cfg_.fs)); }
	void log(const std::string &s) { log_ += "[pt2] " + s + "\n"; }
	void schedule(int64_t at, EvType t, int64_t ref, int arg = 0);

	// ======================= P1 FSK (link set-up) ===========================
	double bit_soft(double a, int baud) const;
	void bits_at(double first, int baud, int nbits, bool inv, uint8_t *out) const
	{
		for (int k = 0; k < nbits; k++) out[k] = uint8_t((bit_soft(first + k * cfg_.fs / baud, baud) > 0 ? 1 : 0) ^ (inv ? 1 : 0));
	}
	static void pack(const uint8_t *bits, int n, uint8_t *bytes)
	{
		if (n <= 0) return;
		std::memset(bytes, 0, size_t((n + 7) / 8));
		for (int i = 0; i < n; i++) if (bits[i]) bytes[i / 8] |= uint8_t(1u << (i % 8));
	}
	// Best 12-bit FSK code among `codes` with first bit in [a, b].
	// Power at the two FSK tones against two tones outside the signal, in dB,
	// over n samples from t0 (Goertzel on the received audio).
	double p1_tone_snr_db(int64_t t0, int n) const;
	double p1_tone_ratio_db(int64_t t0, int n) const;   // the same measurement on any window (no minimum length)
	// The answer search's bits from running sums (Signum, 2026-11-13). bit_soft's correlation of
	// a 100 Bd bit with the two tones, done directly, cost the search 12 bits x 88 samples per
	// place: about 80 ms of one audio period on an x86 build machine for the nominal tones and the
	// offset grid of an unanswered call, which drained the playback queue (40 ms) once per call
	// cycle and cut the start of our next call packet (on the air: one playback underrun per cycle,
	// 27.5 ms dropped). Here the samples times each tone are summed once over the search span
	// (ps_hi_, ps_lo_, allocated at construction), and a bit is the difference of two sums: the
	// same value as bit_soft (only the phase reference differs, which the energies do not see).
	// Off (the direct way) for a span longer than the buffer.
	bool p1_tone_sums(int64_t a, int64_t b) const;
	double p1_bit_fast(double a) const;
	mutable std::vector<std::complex<double>> ps_hi_, ps_lo_;
	mutable int64_t ps_t0_ = 0, ps_t1_ = -1;
	double find_p1_code(int64_t a, int64_t b, const std::vector<uint16_t> &codes, uint16_t &code, int64_t &at, int max_weak = 1) const;
	static std::vector<uint8_t> call200(const std::string &call);
	// An FSK burst: `segs` of (baud, bits); first bit at `first`.
	void queue_fsk(int64_t first, const std::vector<std::pair<int, std::vector<uint8_t>>> &segs);
	// Callee: our P2-/P3-accept at `first`. Test hook (fix 218): P2_TEST_ACCEPT_MUTE=N /
	// P3_TEST_ACCEPT_MUTE=N: our first N accepts go out silent (sent, so the P1 polarity still
	// alternates, but nothing heard: a caller that loses them, for the bench).
	void queue_accept(int64_t first, uint16_t code);
	static void push_bits(std::vector<uint8_t> &v, const uint8_t *bytes, int nbits)
	{
		for (int i = 0; i < nbits; i++) v.push_back(uint8_t(bytes[i / 8] >> (i % 8) & 1));
	}
	static std::vector<uint8_t> code_bits(uint16_t c)
	{
		std::vector<uint8_t> v;
		for (int i = 0; i < 12; i++) v.push_back(uint8_t(c >> i & 1));
		return v;
	}
	void send_call(int64_t first);
	// The caller's P1 data packet that asks for P2 (status 0x11).
	void send_p1_setup(int64_t first);
	// Callee: a call to us whose first bit started 72+48 bits ago?
	// Fix 185: the call is looked for on a grid of frequency offsets (0, +-50, +-100 ...
	// up to p1_acq_max_hz(), the non-zero ones every 16th sample), the tones' correlation over a
	// bit (bit_soft) moved by each. On the nominal tones alone a call 100 Hz off puts its low
	// tone half-way between ours: its 0 bits read at random. P1_ACQ_MAX_HZ=0: the old search.
	static double p1_acq_max_hz() { static const double v = SIGNUM_KNOB("P1_ACQ_MAX_HZ") ? std::atof(SIGNUM_KNOB("P1_ACQ_MAX_HZ")) : kP1AcqMaxHz; return v; }
	static constexpr double kP1AcqMaxHz = 100.0;
	void acquire_call();
	// Test hook (fix 187's measurement): P2_TEST_CALL_ANSWER="2,2,0,1": what we answer the
	// calls to us we hear, in turn (2 = CS2 "busy", 4 = CS4, 0 = nothing, 1 or the list used up:
	// as normal). A hooked answer leaves us listening; the same call is not taken again for 1.2 s.
	int64_t acq_hold_until_ = 0;
	size_t test_answer_i_ = 0;
	int test_call_answer()
	{
		const char *e = SIGNUM_KNOB("P2_TEST_CALL_ANSWER");
		if (!e) return 1;
		std::vector<int> v;
		for (const char *q = e; *q; ) { v.push_back(std::atoi(q)); const char *c = std::strchr(q, ','); if (!c) break; q = c + 1; }
		return test_answer_i_ < v.size() ? v[test_answer_i_++] : 1;
	}
	void acquire_call_at();
	// Fix 180's switch (callee CS4): env P2_CALLEE_CS4=0/1 over P2Config::callee_cs4.
	bool callee_cs4() const { const char *e = SIGNUM_KNOB("P2_CALLEE_CS4"); return e ? std::atoi(e) != 0 : cfg_.callee_cs4; }
	static constexpr uint16_t kP1Cs1() { return p2arq::kP1Cs1; }
	// Callee's P1 replies (CS1, accept codes): first bit this long after the
	// first bit of what it answers. 1.003 s worked for P2, but a P3 caller
	// (emulated firmware) only accepts -6..-2 ms around it and answers B1
	// with S otherwise: 0.999 s (2026-10-13).
	static constexpr double kP1Reply = 0.999;

	// A caller's P1 set-up packet (CRC good) with its first bit near `exp`
	// (+-12 ms): its first bit and bytes.
	// After our CS4 call answer (fix 180) it comes at 100 Bd: 96 bits, 8 data bytes; its status
	// byte is copied to bytes[21], where the callers read it.
	bool p1_setup_at(int64_t exp, int64_t &t_out, uint8_t *bytes) const;
	// Callee: the caller's set-up packet near `exp` (+-12 ms): the first position (2-sample
	// steps) and polarity, in that order, whose packet checks (CRC; at 100 Bd also the header),
	// its first bit and bytes. Fix 202: each position's bits are read once for both polarities
	// (the inverted ones are the same bits flipped), and the positions are split over the compute
	// pool, each part in order; the earliest hit wins, so the result is the one-by-one scan's.
	// It runs inside the one sample that answers the set-up (and as callee of a P1-only
	// caller, hands the link over): one by one it was ~8.5 ms of a 35-41 ms tick on the x86 build machine.
	bool p1_setup_scan(int64_t exp, int baud, int nb, int nd, int64_t &t_out, uint8_t *bytes_out) const;
	// Fix 304 (2026-12-25, P1_SU_CENTRE=0: off): the 100 Bd set-up packet's time, from `first` (the first position
	// whose CRC passes). Every reply is timed from that position, and the passing positions span about a bit: at
	// 200 Bd the first lies about half a 200 Bd bit (24 samples) before the centre of the span, which the reply
	// timing was set with; at 100 Bd a 100 Bd bit's span puts it about twice that far ahead (the emulated reference
	// unit after our CS4: read at -41 samples from the slot, CRC good to +51; its repeats at -1, good to +85..+91),
	// so our P3-accept went ~2.5 ms earlier than after a 200 Bd set-up, outside the unit's window, and it sent its
	// set-up packet again 5 to 15 times (6-19 s) before it took one [bb-emu: tests/emu_binary_rx_test.py with
	// P2_CALLEE_FORCE_CS4=1, and tests/scs_transport_test.py --scenario emu, whose call came in at CS4,
	// 2026-12-25]. Now at 100 Bd: the centre of the span less half a 200 Bd bit, as at 200 Bd. 200 Bd: unchanged.
	int64_t p1_setup_time(int64_t first, int baud, int nb, int nd) const;
	// Fix 298 (2026-12-23, receive only): memory ARQ on the P1 set-up packet. The caller repeats the
	// same packet each cycle (each copy's shift inverted against the one before) until we answer; we
	// asked again 3 times and then dropped, while the caller went on calling into a callee that no
	// longer listened ("no answer to set-up" after ~90 s). Simulator, det links: 5 of 32 noisy_urban links
	// at 20-30 dB dead this way, each copy hit by a crash. Each copy's bit values (scaled by their median,
	// clipped at +-3: one crash cannot outweigh the other copies) are kept per position and summed
	// with the copies before (the sign from their correlation); the sum is checked as a copy is
	// (both polarities, the CRC). Default on since the A/B of 2026-12-23 (P1_SU_MARQ=0: off).
	static bool p1_su_marq() { static const bool v = [] { const char *e = SIGNUM_KNOB("P1_SU_MARQ"); return !e || std::atoi(e) != 0; }(); return v; }
	std::vector<float> p1su_mq_;
	int p1su_mq_n_ = 0, p1su_mq_nb_ = 0;
	bool p1_setup_marq(int64_t exp, int baud, int nb, int nd, int64_t &t_out, uint8_t *bytes_out);
	bool p1_call_in_slot(int64_t exp) const;   // fix 299: our call (100 Bd part) begins in this slot
	// Callee: the caller's P1 set-up packet should have started near `exp`.
	void on_p1_packet(int64_t exp);

	// Caller: what answered our call (arg 0) or our set-up packet (arg 1)?
	void on_p1_cs(int64_t ref, int which);

	// ============================ PSK ========================================
	// Words -> audio burst starting (pulse 0) at `start`. Returns where pulse 0 goes (later than `start`
	// for a late short burst, below).
	int64_t queue_psk(int64_t start, const std::vector<uint8_t> &words, bool may_move = false);
	bool late_psk_whole() const
	{
		static const bool old = SIGNUM_KNOB("P3_LATE_CUT_OLD") != nullptr;
		static const bool always = SIGNUM_KNOB("P3_LATE_WHOLE") != nullptr;
		return cfg_.realtime && !old && (always || peer_signum_);
	}
	void send_cs(int cs, int64_t start);
	int reply_delay_mine() const
	{
		if (p3_ && !master_) return int(samples(kP3CalleeReply - cfg_.rt_latency_s));
		return int(samples(master_ ? 0.971 + (cyc_s() - 1.25) + cfg_.master_adjust_s : 0.879 + cfg_.reply_adjust_s));
	}
	// When we answer the burst that started at `rx_start`. The callee answers
	// 0.879 s after what it hears. The caller answers on ITS OWN grid (its
	// transmit lattice + 0.6 s), so the callee sees the answer 0.971 s after
	// its burst whatever the round-trip delay; answering relative to what we
	// hear would arrive late by the round trip (radio + audio latency).
	int64_t reply_at(int64_t rx_start, bool after_long) const;
	int reply_delay_theirs() const { return int(samples(master_ ? 0.879 : 0.971 + (cyc_s() - 1.25))); }

	// Demodulated burst: pulse amplitudes of both carriers from one pulse
	// before the estimated start of pulse 0.
	struct Demod { bool ok = false; double start = 0; std::vector<std::complex<double>> lo, hi; double c[2] = {0, 0}; };
	// A copy of received samples [t0, end) (zero outside), so a decode can
	// run on a worker thread while the audio loop goes on writing the ring.
	struct Snap {
		std::vector<float> v; int64_t t0 = 0, end = 0;
		float at(int64_t t) const { return t >= t0 && t < end ? v[size_t(t - t0)] : 0.0f; }
	};
	// Fix 302: one look's demod_cs results, by their inputs. A P3 look (break-in, then the control signal) demodulated
	// the same window with the same carriers up to five times: 4-33 ms of work where it often had none to spare (on
	// the air the audio loop waited up to 38 ms for it, our bursts went that late). Set by DemodMemo for one task on
	// one thread, for one snapshot only. P3_LOOK_MEMO_OLD=1: off.
	struct DemodMemoEntry { int64_t from, to; int npulses; bool cc; double c0, c1, afc; Demod d; };
	struct DemodMemo {
		const Snap *sp; std::vector<DemodMemoEntry> e; DemodMemo *was;
		explicit DemodMemo(const Snap *s);
		~DemodMemo();
	};
	static DemodMemo *&demod_memo() { static thread_local DemodMemo *m = nullptr; return m; }
	Snap snapshot(int64_t from, int64_t to) const
	{
		Snap sp; sp.t0 = from; sp.end = to;
		sp.v.resize(size_t(std::max<int64_t>(to - from, 0)));
		for (int64_t t = from; t < to; t++)
			sp.v[size_t(t - from)] = (t >= 0 && t < n_ && n_ - t < kRing - 1) ? raw_[size_t(t % kRing)] : 0.0f;
		return sp;
	}
	// The samples find_packet(exp, false, false) reads.
	Snap snapshot_short(int64_t exp) const { return snapshot(exp - samples(0.04) - int64_t(2 * T_), exp + samples(0.86) + int64_t(2 * T_) + 1); }
	// Pulse timing (the first pulse centre on each carrier, samples) from the
	// burst in x, which starts at sample `from`.
	// fshift: the tones moved by the peer's measured offset (fix 206).
	bool timing_of(const std::vector<float> &x, int64_t from, double &c_lo, double &c_hi, double fshift = 0) const;
	// The joint fit's inputs for demod's window [from, to) (its samples from `base`, ysize of them).
	struct LsArgs { int64_t base = 0; size_t ysize = 0; double cA = 0, cB = 0, fA = 0, fB = 0; int n = 0; };
	LsArgs ls_args(int64_t from, int64_t to, double c_lo, double c_hi, double flo, double fhi, int npulses) const
	{
		LsArgs a;
		a.ysize = size_t(to - from) + size_t(4 * T_);
		a.base = from - int64_t(2 * T_);
		a.cA = c_lo - nw_ / 2.0 - T_ - double(a.base); a.cB = c_hi - nw_ / 2.0 - T_ - double(a.base);
		a.fA = flo; a.fB = fhi; a.n = npulses + 2;
		return a;
	}
	Demod demod(int64_t from, int64_t to, int npulses, const Snap *sp = nullptr, const double *cc = nullptr, double fshift = 0) const;
	// Fix 206: control signals (and the other bursts read by their steps: break-ins, set-up
	// words, the QRT end packet) demodulated at the tones moved by the peer's offset. Data
	// packets have been (fix 64, break-ins fix 147), but these were fitted at the nominal tones
	// and their timing (timing_of) mixed there and low-passed at 80 Hz: at 80 Hz and more off,
	// every control signal from the reference unit read at ~0.4 and a P2 link we called sent nothing.
	// The pulses are fitted at the moved tones and then turned back by the offset's phase at
	// each pulse centre, so every step keeps its frame (the offset in it, as afc_ counts it) and
	// the scoring, its priors and the AFC updates are unchanged. afc: in afc_'s units (the
	// worker's copy). P3's control signals and break-ins too (its data packets move their audio
	// instead, fix 49). P2_CS_AFC_MIN (Hz, default 1, as data packets): the smallest offset acted on.
	double cs_shift_hz(double afc) const;
	Demod demod_cs(int64_t from, int64_t to, int npulses, const Snap *sp, const double *cc, double afc) const;
	Demod demod_cs_work(int64_t from, int64_t to, int npulses, const Snap *sp, const double *cc, double afc) const;
	// The demodulation with one carrier slipped a pulse against the other
	// (v 0: the earlier carrier a pulse later; v 1: the later one a pulse
	// earlier), taken from d's fit by re-indexing: the joint fit already has
	// every pulse of both carriers, so a fresh fit (one more ls_pulses, a
	// third of a failed decode's time) gives the same values but at the
	// burst's edges.
	Demod slipped(const Demod &d, int v) const;
	// The earlier carrier's grid moved k pulses later (slipped's variant 0 by k pulses; fix 196, classify_reply).
	Demod slip_by(const Demod &d, int k) const;
	static double nib(const std::complex<double> &a, const std::complex<double> &b)
	{
		const double v = -16.0 * std::arg(b * std::conj(a)) / (2 * M_PI);
		return std::fmod(v + 32.0, 16.0);
	}
	// Steps of words 1..n for carrier order (A on lo if !swap) and word-0
	// position o in the demod arrays.
	static void steps_of(const Demod &d, bool swap, int o, int n, std::vector<std::array<double, 2>> &st)
	{
		const auto &A = swap ? d.hi : d.lo, &B = swap ? d.lo : d.hi;
		st.assign(size_t(n), {0, 0});
		for (int w = 1; w <= n; w++) {
			const size_t i = size_t(o + w);
			if (i >= A.size() || i >= B.size()) break;
			st[size_t(w - 1)] = {nib(A[i - 1], A[i]), nib(B[i - 1], B[i])};
		}
	}
	// Amplitude weight of steps first+1..first+n: |z(k-1)| |z(k)| over the
	// median of that product (a step between weak pulses is mostly noise).
	static void step_weights(const Demod &d, bool swap, int o, int first, int n, double (*w)[2]);
	// Agreement of steps 1..len with a 2/a pattern on both carriers (0..1).
	// Fraction of the steps (both carriers) that match a 'a'/'2' pattern.
	// A frequency offset between the two radios adds a constant to every
	// step (RF bench: two IC-7300s drifted up to ~25 Hz apart, 4/16 of a
	// turn per step), so the common offset is estimated first, limited to
	// +-4/16 so that a pattern and its complement (a half turn apart) are
	// not confused, and removed.
	// prior: the offset tracked from earlier packets (afc_), so that the
	// +-4/16 limit is around it (the offset drifted past half a turn per
	// step, 50 Hz, in one RF bench run; P and an inverted Q are then
	// indistinguishable without it).
	static double pattern_bias(const std::vector<std::array<double, 2>> &st, const char *pat, int len, double prior = 0);
	static double pattern_score(const std::vector<std::array<double, 2>> &st, const char *pat, double prior = 0, double *bias_out = nullptr);

	// Identify a control signal in the burst expected to start near `exp`.
	// Front panel: every control signal classified, per letter (find_psk_cs_raw).
	struct ReplyRx {
		bool bk = false; int cs = p2arq::CS_NONE; double start = 0, score = 0, bias = 0;
		// soft decision (fix 62): best letter's mean cos of the phase error, its
		// margin over the next letter, and the timing it was found with
		int soft_cs = p2arq::CS_NONE; double soft = -1, margin = 0, soft_bias = 0; bool soft_tracked = false;
		double c[2] = {0, 0}; bool has_c = false; double soft_start = 0; int64_t exp = 0;
		double hc[2] = {0, 0}; bool has_hc = false;     // the hard decision's own timing
		bool bk_tracked = false; double bk_soft = -1;   // fix 63: a break-in found at the tracked timing
		bool tracked_look = false;                     // the look had a timing prediction (data-phase acknowledgements only)
		bool ctx = false;                              // a trackable look (data-phase acknowledgement): only these teach a track (fix 71)
		int trk = 0;                                   // which track: 0 short cycle, 1 long cycle (fix 72)
		int cross_cs = p2arq::CS_NONE;                 // fix 169: an untracked look's own clear letter, against the tracked soft one
		int wide = 0;                                  // fix 196: the hard reading came from carriers re-aligned by this many pulses
		int heard_steps = 0;                           // fix 257: read from this many steps heard (a late control signal), 0: all
	};
	struct CsPred { bool ok = false; double c[2][2] = {{0, 0}, {0, 0}}; int first = 0; double start = 0; int trk = 0; };
	int find_psk_cs(int64_t exp, double &start, int track = 0)
	{
		const int c = find_psk_cs_raw(exp, start, track);
		if (c >= 0 && c < 5) pstats_.cs_rx[size_t(c)]++;
		return c;
	}
	// Fix 250: the same from a classification already made (on a worker, p3_look)
	int find_psk_cs_from(int64_t exp, const ReplyRx &rr, double &start, int track)
	{
		const int c = find_psk_cs_apply(exp, rr, start, track);
		if (c >= 0 && c < 5) pstats_.cs_rx[size_t(c)]++;
		return c;
	}
	int find_psk_cs_raw(int64_t exp, double &start, int track = 0);   // track: 0 none (set-up), 1 short cycle, 2 long cycle
	int find_psk_cs_apply(int64_t exp, ReplyRx r, double &start, int track);
	// Frequency offset between the stations, as a constant phase step per
	// pulse (1/16 turn; 6.25 Hz per unit at 100 Bd), tracked from every
	// decoded packet and control signal (RF bench: the two radios drifted
	// apart ~0.7 Hz/s).
	double afc_ = 0;
	// A new estimate b is only known modulo `mod` (data headers are QPSK:
	// a quarter turn, 25 Hz; control signals BPSK: half a turn, 50 Hz):
	// take the candidate nearest the tracked value, then smooth. Assumes the
	// offset at link start is within +-12.5 Hz and drifts < ~10 Hz per cycle.
	void afc_update(double b, double mod);
	// The peer's frequency offset as we hear it, Hz. A step bias of 1/16 turn
	// per 10 ms is 6.25 Hz: control signals and data headers both measure
	// -offset/6.25 to 1 % (exact Hilbert shifts of our own bursts, -25..+25
	// Hz, 2026-10-19). The old -0.675 x that was calibrated in links where the
	// control-signal AFC froze after its first measurement (pattern_bias_of
	// returned the prior), and since fix 64 it made the data demodulation shift
	// 1.48x the offset: the 6 m bench held a false lock (-11 Hz for +13 Hz,
	// residual 4/16 a step, hidden by the mod-4 unwrap), so the headerless
	// decode's data-only bias sat a whole symbol off.
	double afc_hz() const { return afc_ * kAfcHzPerUnit; }
	// A decoded data packet's bias is checked by its CRC (a level or bias a
	// quarter turn off does not decode), so it is unwrapped over the full
	// turn. Modulo a quarter turn (4/16, 25 Hz) a link starting more than
	// 12.5 Hz off locked the wrong alias from its first packet (6 m bench,
	// 2026-10-19: -10.7 Hz for +14.3 Hz until control signals pulled it back).
	static constexpr double afc_data_mod() { return 16.0; }
	static constexpr double kAfcHzPerUnit = -6.25;
	// Shift a burst's frequency by hz (analytic signal, Hilbert FIR).
	static void shift_audio(std::vector<float> &a, double hz, double fs)
	{
		std::vector<float> out(a.size());
		shift_audio_part(a, hz, fs, out.data(), 0);
		a.swap(out);
	}
	// shift_audio's outputs i0.. into out (the filter reaches 63 samples either side: an output more
	// than 63 samples from the end of `a` is the same in any longer window from the same start).
	static void shift_audio_part(const std::vector<float> &a, double hz, double fs, float *out, long i0);
	// The receive shift of P3 windows, kept from window to window: every window of one packet starts at
	// the same sample (slot - 0.06 s: the timing search's, the long demodulation's pieces, the decodes'),
	// so a shifted sample already made from audio that was all in is reused, and only the new ones are
	// shifted (on the Raspberry Pi 4 the long window alone took 11-15 ms of the audio loop, at the long
	// decode's launch, whenever the shift was over 3 Hz). A sample is reused only when every input it
	// read (63 either side) had been received and lies inside the new window too: the same value.
	// P3_SHIFT_CACHE_OLD=1: every window shifted whole, as before.
	struct ShiftCache { int64_t a = -1; double df = 0; long valid = 0; std::vector<float> y; };
	// x: the window from `a` (raw audio), heard: how many of its samples had been received
	static void shift_cached(std::vector<float> &x, double df, double fs, int64_t a, long heard, ShiftCache &c);
	mutable ShiftCache p3_shift_cache_;
	int64_t bk_lattice_ = -1;                        // callee break-in: the caller's packet slot (our receive timeline)
	// Fix 215: where our P2 break-in goes as callee, relative to the reply lattice `at` (hunt offset
	// included). Measured on the reference firmware (break-in at 35 s, first try, P2_TEST_BK_SHIFT_MS
	// sweep in 1 ms steps): taken from at - 2.5 to at + 0.5 ms with its own timing (rt_latency 0,
	// reply_adjust 0; Q at -3.5 and +1.5), from at - 5.5 to at - 3.5 ms with the bench's (2 ms, 1 ms;
	// Q at -6.5 and -2.5). So the caller's window for our break-in sits on the time reference of our
	// P1 answer (as for our packets after it, fix 201), and it follows our control signals slowly
	// (fix 205): 1 ms after our control-signal instant at + cs_ref_s() is its centre in both (taken
	// at +-2 ms of it with the bench's timing at -2, not at +2; the reference at 0 only). The old
	// place, at -2.5 ms (P2Config's callee_bk_adjust_s, since removed), was its early edge on the reference unit and, since fix 208
	// moved our control signals 5 ms earlier on the bench, its late edge there once the window had
	// followed them: rb13-1-2 (Q x4, T x9, nothing taken), the reference unit with the bench's timing at
	// 35 s the same (Q Q Q Q T T T T, 52 break-ins; at 25 s still taken). Fix 208's "break-ins keep
	// their old place" was the error. A repeat (nothing heard) goes in the same place (it went at
	// `at`). P2_TEST_BK_SHIFT_MS=X: our break-ins X ms later (test).
	static constexpr double kBkAfterCs = 0.001;
	double bk_rel_s() const;
	// Fix 201: as P2 callee, where our packets go after our break-in, against our reply lattice
	// (the reply instant: what we hear + 0.879 s + reply_adjust_s). The caller decodes them
	// only in a narrow window, 3-4 ms wide at level 4 and holding 0 (emulated firmware, our
	// first packet moved alone; README fix 201), and the window follows
	// our P1 answers in the set-up (kP1Reply - rt_latency_s, which the caller measures) more
	// than our P2 control signals: rt_latency_s 2 ms alone moved it 2 ms earlier. So they go
	// at the instant consistent with our P1 answers: the reply lattice - (rt_latency_s +
	// reply_adjust_s), unchanged when both are 0 (the reference unit). On the bench (2026-11-10)
	// The self-timing set rt_latency 2 ms and reply_adjust 1 ms (its two constants are
	// 3 ms apart): our packets went 3 ms late, as in rb1-2 (repeat requests, speed-downs,
	// long packets repeated). P2_BK_DATA_LEAD_MS=L: L ms earlier still; P2_DATA_SHIFT_MS=X (test): X ms from the
	// reply lattice instead.
	// Fix 215: 1 ms (was 0): our packets after the break-in in the break-in's own place, 1 ms after our
	// control-signal instant (fix 208 put those 2 ms before this reference, and the caller's window
	// follows them). Emulator, the firmware calls and idles, we break in with 12,000 characters at 70 s,
	// 35 s of link (P2_DATA_SHIFT_MS): 0 ms 629 characters (long packets repeated, R R R ...), -1 / -1.5 /
	// -2 ms 3,930 each (all it sends in that time); at 35 s 3,930 for 0, -1 and -2. With the bench's
	// timing at 35 s: -3 ms (lead 0) 2,902, -4 ms (lead 1) 3,930.
	static constexpr double kBkDataLead = 0.001;
	int64_t bk_data_shift();
	// When to look at the answer to our break-in at `at`. The next break-in
	// (if any) goes out 1.25 s after this one, so the decision must come
	// before that: a check at +1.271 s (0.971 + 0.30) started every repeated
	// break-in 21 ms late, its first pulses cut off (RF bench). The caller's
	// answer (0.24 s) is in by its lattice + 1.85 + 0.25 s.
	int64_t bk_check_at(int64_t at) const
	{
		if (!master_ && !p3_ && bk_lattice_ >= 0) return std::min(bk_lattice_ + samples(cyc_s() + 0.6 + 0.25), at + reply_delay_theirs() + samples(0.30));
		return at + reply_delay_theirs() + samples(0.30);
	}
	// When to look at the answer to our data packet at `ref` (lng: a long
	// packet). The same limit as bk_check_at: our next packet goes out at the
	// next slot (1.25 s, long 3.75 s), so the look must come before it. As
	// callee sending data the usual look (0.971 + 0.30 = 1.271 s) was 21 ms
	// after that slot: every packet after the first one of a turn left with
	// its first two pulses (the header) cut off, and the caller decoded none
	// of them (P2 after the callee's break-in, 2026-10-19: loopback, LinBPQ
	// and 6 m). 5 ms before the slot reply_rx classifies at once, so the
	// packet is queued in time however long that takes; the control signal
	// (0.25 s from +0.971 s) is in by then.
	// Fix 253, P3: the same for the callee sending data. Its look (0.971 + 0.30 = 1.271 s, long
	// 3.771 s) came after its next packet's leading tail (1.238 s): every packet it sent after a
	// look was queued ~33 ms after its start (its 20 ms lead and the first ~10 ms of the packet
	// never sent), with the reference unit as well as between two of our stations. It now comes
	// just before that leading tail (one cycle less the leading tail and 3 ms: 1.235 s, long
	// 3.735 s, as fix 252's callee_look_at and fix 250's look deadline); the caller's control
	// signal arrives at +0.965 s. The caller's look (0.879 + 0.30 s) is unchanged.
	// P2 (TODO Now d, 2026-11-15): the callee's cap at slot - 5 ms still came after its next
	// packet's 12 ms leading tail (slot - 12 ms): every packet it sent after a look was queued
	// ~7 ms after its start (7 of the first pulse's 12 ms leading tail never sent; regression
	// p2-tx-ppm130 31 of 31, compat p2-it-call-we-send). It now comes where fix 253 puts P3's,
	// just before that leading tail (p2_look_deadline: slot - 15 ms, 1.235 s, long 3.735 s), and
	// is classified at once there (reply_rx's deadline the same); the caller's control signal
	// arrives at +0.971 s and lasts ~0.25 s. The caller's look (0.879 + 0.30 s) is unchanged.
	int64_t p2_look_deadline(int64_t next) const { return p3_look_deadline(next); }
	int64_t reply_check_at(int64_t ref, bool lng) const;
	static double wrap16(double b) { b = std::fmod(b + 8.0, 16.0); if (b < 0) b += 16.0; return b - 8.0; }
	// Is the burst starting near `exp` a break-in packet (its header)?
	// Fix 250: the reading (bk_look, const, from a snapshot on a worker in real time) and what it
	// changes (looks_like_bk_apply) are apart; looks_like_bk does both at once, as before.
	struct BkLook { int hit = 0; double start = 0, bias = 0, soft = 0, c[2] = {0, 0}; double own_soft = -1, own_moved = 0, own_rej = -2; int own_slip = 0; double own_lag = 0; double own_hard = -999; double trk_soft = -9, heard_ms = 0; };   // hit: 1 at the tracked timing (soft), 2 hard;
	                                                                 // own_*: fix 266 (the burst's own timing took over a weak tracked reading)
	BkLook bk_look(int64_t exp, const CsPred &pred, const Snap *sp, double afc, int64_t heard) const;
	// The break-in's pattern matched hard on the burst's own demodulation (untracked).
	bool bk_hard(const Demod &d0, int64_t exp, const Snap *sp, double afc, int64_t heard, double &start, double *bias) const;
	bool looks_like_bk(int64_t exp, double &start, bool track = false)
	{
		CsPred pred;
		if (track) pred = cs_pred(exp);
		return looks_like_bk_apply(exp, pred, bk_look(exp, pred, nullptr, afc_, n_), start);
	}
	bool looks_like_bk_apply(int64_t exp, const CsPred &pred, const BkLook &b, double &start);
	int64_t bk_off_exp_ = -1; double bk_off_ = 0;     // fix 74: the last off-track hard break-in
	bool bk_match(const Demod &d, double &start) const { return bk_match(d, start, afc_, n_); }
	bool bk_match(const Demod &d, double &start, double afc, int64_t heard, double *bias_out = nullptr) const;
	struct RxPacket {
		bool ok = false, bk = false, lng = false; int level = 0; std::vector<uint8_t> info; double start = 0, bias = 0;
		// a failed short packet with a header: its soft values, for memory ARQ
		std::vector<float> llr; int llr_level = 0, llr_parity = -1; double llr_rms = 99;
		int swap = -1;                                   // carrier order of the candidate
		int metric = -1, marq_n = 0; double hdr_rms = 99;   // decode diagnostics (Viterbi metric, MARQ copies, header fit)
		double c[2] = {0, 0}; bool has_c = false;         // the carrier timing it decoded with (timing tracking)
		double rc[2] = {0, 0}; bool has_rc = false;       // that timing refined from the decoded data (fix 212; worker)
		double bkc[2] = {0, 0}; bool has_bkc = false;     // a break-in: the carrier timing it decoded with (its quality, item 13)
		// memory ARQ decoded ahead on the worker (P2, real time): the sum of the
		// stored copies (version mq_ver) plus this one, decoded
		bool mq_pre = false, mq_pre_ok = false; uint64_t mq_ver = 0; std::vector<uint8_t> mq_info; int mq_metric = -1;
		int path = 0, pred = -1;                         // debug: which path decoded it (kPathName), the predicted carrier order
	};
	static constexpr const char *kPathName[8] = {"-", "tracked", "tracked-search", "tracked-headerless", "acquisition", "own-timing", "slipped", "headerless"};
	// P3 speed level 1: descramble a decoded P2 level-1 info block in place
	// (-> 5 data bytes + plain status); false if its CRC fails.
	static bool sl1_plain(std::vector<uint8_t> &info)
	{
		if (info.size() < 8) return false;
		uint8_t d[p3::kSl1Data], st;
		if (!p3::sl1_check(info.data(), d, st)) return false;
		for (int i = 0; i < p3::kSl1Data; i++) info[size_t(i)] = d[i];
		info[p3::kSl1Data] = st;
		return true;
	}
	// Decode a data packet (short/long, or break-in) starting near `exp`.
	// Fix 64: P2 data packets are fitted at the AFC's tones (the joint pulse
	// fit at the nominal tones leaked between the carriers, 200 Hz apart, at a
	// 20 Hz offset: P2 L1 decoded 76-81 % against 94 % at 0 Hz, -8.9 dB); the
	// measured bias is then the residual, returned as absolute (+ afc_) so the
	// AFC loop and everything else keep their frame.
	// The timing track as one look sees it (fix 200): taken on the audio loop when a decode is
	// launched on a worker (trk_view), so the worker reads no tracking state.
	struct TrkView { bool on = false; int swap = -1; double dt = 0, lead = 0, stag = 0; };
	// Fix 213: P3 SL1 data packets (and P3 break-ins read here) at the AFC's tones too. P3's levels
	// 2-6 move their audio by p3_rx_df_ (fix 49), but SL1 came through here at the nominal tones:
	// sl1_sens P3 SL1 at +-20 Hz decoded ~7-10 points below 0 Hz.
	// the tones' shift find_packet demodulates at (the AFC)
	double packet_fshift() const;
	// the tracked timing of both carriers (find_packet_at's first try), cc: the early timing if any
	void tracked_c2(int64_t exp, const TrkView &tk, const double *cc, double c2[2]) const
	{
		const double want_start = double(exp) + tk.dt;
		const int sw = tk.swap;
		const double lead = want_start + tk.lead, lag = lead + tk.stag;
		c2[0] = sw ? lag : lead; c2[1] = sw ? lead : lag;
		trk_retime(cc, c2);
	}
	RxPacket find_packet(int64_t exp, bool bk_only, bool allow_long, const Snap *sp = nullptr, const double *cc = nullptr, const TrkView *tv = nullptr);
	RxPacket find_packet_at(int64_t exp, bool bk_only, bool allow_long, const Snap *sp, const double *cc, double fshift, const TrkView *tv);
	// ---- memory ARQ ----------------------------------------------------------
	// The receiver adds the soft values of a packet's failed copies (same level
	// and header parity: the sender repeats a packet we did not acknowledge)
	// and decodes the sum (the 1990 protocol description; "MARQ"). Each copy
	// is weighted by its header fit (1/rms^2). Cleared by any good packet, a
	// new level or parity, or after kMarqMax copies.
	static bool wsoft_on() { static const bool on = SIGNUM_KNOB("P2_NO_WSOFT") == nullptr; return on; }   // fix 105: weighted soft decoding of P2 data packets
	static bool marq_on() { static const bool on = SIGNUM_KNOB("P2_NO_MARQ") == nullptr; return on; }   // test: P2_NO_MARQ turns it off
	static constexpr int kMarqRestart = 6;
	std::vector<float> marq_sum_;
	int marq_level_ = 0, marq_parity_ = -1, marq_n_ = 0, marq_swap_ = -1;
	uint64_t marq_ver_ = 0;                           // changes with every change of the sum (the worker's snapshot is still valid when equal)
	void marq_clear() { marq_sum_.clear(); marq_n_ = 0; led_marq_ = 0; marq_ver_++; }
	// The memory-ARQ trial as marq() would make it, on a snapshot (worker).
	static float marq_weight(const RxPacket &q) { return float(1.0 / std::max(0.25, q.llr_rms * q.llr_rms)); }
	// A sum of a long packet's soft values (40 pulses a group) or a short one's (9).
	static int llr_ppr(int level, size_t n) { return n == size_t(2 * (p2::kInfoBits(level, 40) + 8)) ? 40 : 9; }
	struct MarqSnap { std::vector<float> sum; int level = 0, n = 0; uint64_t ver = 0; };
	static void marq_ahead(RxPacket &q, const MarqSnap &m);
	// ---- timing tracking ----------------------------------------------------
	// A packet's carrier timing from its own first pulses (timing_of) fails
	// at low SNR long before the decoder does: with the true timing SL1 / P2
	// level 1 decode ~99 % of first copies where per-packet timing gets
	// 14 % (a bench tool, -8.6 dB in 3 kHz), and a timing error over
	// ~1.5 ms is already costly. In a link the peer's packets keep their
	// timing against ours, so every good decode gives the next one: its
	// start against the expected one (trk_dt_), the leading carrier's first
	// pulse against the start (trk_lead_), the carriers' stagger, and the
	// carrier order (the leading carrier alternates with each transmission:
	// learned from consecutive good packets, trk_alt_). find_packet tries the
	// tracked timing first. P2_NO_TRACK turns it off (test).
	bool trk_ok_ = false, trk_alt_ = true;
	double trk_dt_ = 0, trk_lead_ = 0, trk_stag_ = 0;
	int trk_swap_ = 0;
	// Fix 200: the peer's transmissions numbered by slot. Each slot looked at gets the next number
	// (trk_view, on the audio loop); the track remembers the number of the slot that taught it
	// (trk_seq_), and the carrier order predicted for a slot follows from the difference. It was a
	// count of looks since the last update (trk_calls_), kept on the decode workers and zeroed by
	// each update: a late decode (fix 149) teaches the track only after the next slot was counted
	// (its decode is launched at 0.845 s, the late result taken at the look, 0.86 / 3.36 s), so that
	// slot's count was lost and every later prediction stayed one transmission behind while the
	// decodes stayed late (each then took the slow paths: once late, always late).
	int64_t trk_n_ = 0, trk_seq_ = 0;
	std::array<std::pair<int64_t, int64_t>, 16> trk_slots_{};   // (slot, number); number 0: empty
	size_t trk_slot_i_ = 0;
	static bool track_on() { static const bool on = SIGNUM_KNOB("P2_NO_TRACK") == nullptr; return on; }
	void trk_clear() { trk_ok_ = false; trk_alt_ = true; trk_seq_ = trk_n_; for (auto &e : trk_slots_) e = {0, 0}; trk_v_ = 0; trk_vacc_ = 0; trk_v_exp_ = -1; trk_v_n_ = 0; trk_v_i_ = 0; }
	// The number of the slot starting at `exp` (add: a new one if it has none; else 0).
	int64_t trk_seq_of(int64_t exp, bool add)
	{
		for (const auto &e : trk_slots_) if (e.second > 0 && e.first == exp) return e.second;
		if (!add) return 0;
		trk_slots_[trk_slot_i_] = {exp, ++trk_n_};
		trk_slot_i_ = (trk_slot_i_ + 1) % trk_slots_.size();
		return trk_n_;
	}
	// The track for the transmission at `exp` (audio loop; counts the slot). count = false: as it
	// would be, without counting (a decode that may not need it; the caller counts later).
	TrkView trk_view(int64_t exp, bool count = true)
	{
		TrkView v;
		int64_t q = trk_seq_of(exp, count);
		if (q <= 0) q = trk_n_ + 1;
		v.on = trk_ok_ && track_on();
		v.swap = trk_swap_ ^ (trk_alt_ ? int((q - trk_seq_) & 1) : 0);
		v.dt = trk_dt_; v.lead = trk_lead_; v.stag = trk_stag_;
		return v;
	}
	// Fix 197: the tracked look re-timed from the packet's own early timing (the clean tree's
	// P2_TRK_RETIME, its PROVENANCE H3/H4/E58/H28, ported in its default form). A packet that
	// decodes at the tracked timing gives that timing back unchanged, so the track never learns
	// from its own decodes: our next look (and as callee our control signal after it) kept an
	// exact cycle of our clock while the peer's walked, until a decode failed and the timing was
	// measured again (a sawtooth). The early timing of the same packet (cc: timing_of over its
	// first 0.3 s, computed for every look anyway) moves the prediction by half the offset when
	// both carriers agree with it within 0.3 pulse and with each other within 0.15 pulse (a pulse
	// slip, the reason for tracking, is not taken). On the bench it took the clean side's P2
	// receive from 1,780-2,404 to 3,000 x4 against a reference unit 130 ppm off [bb-clean E58].
	// P2_TRK_RETIME=0: off; =1: the full offset.
	static double trk_retime_gain() { static const double g = SIGNUM_KNOB("P2_TRK_RETIME") ? (std::atoi(SIGNUM_KNOB("P2_TRK_RETIME")) == 0 ? 0.0 : std::atoi(SIGNUM_KNOB("P2_TRK_RETIME")) == 1 ? 1.0 : 0.5) : 0.5; return g; }
	void trk_retime(const double *cc, double *c2) const;
	// Fix 212: the decoded packet's own timing refined from its data, for the timing track. A
	// decode at the tracked timing returned that timing, so the track learned only from packets
	// that failed at it and decoded at their own timing (timing_of, ~1 ms off at -10 dB); fix 197
	// re-times the look from the early timing, this refines what the track learns. The known
	// data steps (re-encoded from the decoded block) are correlated against the pulses at the
	// timing -h, 0, +h on each carrier (matched filter per pulse); a parabola through the three
	// gives each carrier's error. Short packets, P2 levels 1-4 and P3 SL1. Computed on the decode
	// worker when it has a snapshot (find_packet, has_rc), else in trk_update; ~0.43 ms on the
	// build VM.
	bool trk_refine(const RxPacket &q, double c[2], const Snap *sp = nullptr) const;
	void trk_update(const RxPacket &q_in, int64_t exp);
	// Fix 247: the track's dt is the peer's start against the slot it was taught on (exp). As P2 IRS
	// the next slot is counted from the start we decoded (reply_as_irs(p.start): next = p.start + a
	// cycle), which already holds the tracked dt (a decode at the tracked timing returns exp + dt, plus
	// fix 197's re-time); the next look then added the same dt again. So every cycle our slots moved by
	// the whole tracked dt: a lattice integrating the low-passed error, z^2 - 1.4z + 0.7, poles 0.84 at
	// +-33 deg, and with fix 212's refinement clamped at +-h (an error beyond 1.25 ms reads as 1.25 ms)
	// a swing larger than the error it started from. p2-snr-3-it-call-it-send (the reference unit
	// calls and sends, -3 dB): our first P2 slot 2 ms late of its packets (our call timing in -3 dB), and the
	// slots then swung to 3.3 ms early within 5 cycles (and back, 4 cycles later), so our control signals
	// left the window our P1 answer had placed (three more read, then none); its
	// window then walks away from us and the link was dead from 22 s. Now the
	// shift the slot took is taken off the track (the same absolute prediction in the new slot's frame):
	// the slots follow the track's estimate of the peer's start. That alone is a first-order loop: against
	// a clock skew its slots lag and catch up only at good decodes (between them they keep our exact
	// cycle), and autocal's lattice reading (fix 238, from our transmissions) saw those flat stretches:
	// the autocal P2 200 ppm test read -162.6 ppm for the true -200 (window -235..-165). So the slots also
	// carry the peer's drift a cycle (trk_v_, samples per short cycle, every slot, good or not), the
	// slope of the track's estimates of the peer's start (each good decode's exp + dt, against its slot
	// number) over the last kTrkVPts good decodes, Theil-Sen (the median of the pairwise slopes: the
	// acquisition's first moves and a re-taken track are outliers to it), once kTrkVMin of them span
	// kTrkVSpan cycles; at most +-kTrkVMax (400 ppm). (A drift learnt from each move, a second-order
	// loop, took the acquisition's 12-sample move for a drift of -0.9 samples a cycle and walked our
	// answers off the window: p2-snr-3-it-call-it-send 689.) Not in P3: its slots are p3_slot()'s.
	static constexpr int kTrkVPts = 16, kTrkVMin = 8, kTrkVSpan = 12;
	static constexpr double kTrkVMax = 4.8;
	double trk_v_ = 0, trk_vacc_ = 0;                // fix 247: the peer's drift (samples a short cycle); its fraction carried
	int64_t trk_v_exp_ = -1;                         // the slot numbering's origin (fix 247)
	double trk_v_k_[kTrkVPts] = {}, trk_v_y_[kTrkVPts] = {};
	int trk_v_n_ = 0, trk_v_i_ = 0;
	void trk_reframe(int64_t moved, int64_t exp);
	// fix 247: the drift the next slot carries, `cycles` short cycles on (whole samples; the fraction kept)
	int64_t trk_drift_step(double cycles)
	{
		if (p3_ || trk_v_ == 0) return 0;
		trk_vacc_ += trk_v_ * cycles;
		const int64_t k = int64_t(std::llround(trk_vacc_));
		trk_vacc_ -= double(k);
		return k;
	}
	RxPacket marq(RxPacket q, int64_t exp);

	// ---- sending data ----------------------------------------------------
	static bool long_known(int level) { return p2arq::kLongHeader[level][0][0] != 0; }
	bool long_ok(int level) const { return cfg_.allow_long && long_known(level); }
	// Fix 217: the status's 0x20 bit. P2: more text follows this packet. P3: the reference unit as
	// sender sets a "much to send" flag in the status while it holds plenty of text to send, and as
	// receiver asks for long packets (R) on
	// it, and for short ones again when it clears. On a short packet at
	// SL2-SL6 our codec carries the status XOR 0x22 against the reference unit's (its reading of
	// our packets' status: ours ^ 0x22, 2026-11-11), so there the
	// flag is our 0x20 CLEAR; on a long packet it is our 0x20 set (no XOR). We always set 0x20:
	// to the reference unit our short packets said "little to send" and it never asked R (P3 we send,
	// clean: 4,162 against the reference-unit pair's 6,788). SL1 is left as it was (not measured).
	// Fix 229: NOT at SL4. Watched on the reference unit (p3-moderate-we-call-we-send and p3-we-call-we-send,
	// its received status against what we sent): SL3, SL5, SL6 short ours ^ 0x22, but SL4 short ours ^ 0x02
	// (0x10 -> 0x12, 0x11 -> 0x13, 0x1A -> 0x18 on 18 packets). So at SL4 our "much to send" was read
	// inverted both ways: the reference unit never asked S or R from our SL4 packets, and our R exception at SL4
	// covered the same thing on receive.
	bool p3_short_xor(int level, bool lng) const
	{
		return !lng && level >= 2 && level != 4;
	}
	// Fix 244: the flag on our queue alone, >= 5 packets' worth (5 x the data bytes of a short packet,
	// 5/3 x those of a long one), raised on the
	// first text packet after idle too (checked before each new packet: no
	// other condition). It used to be held below SL6 until a packet after a full one, which
	// matched the reference-unit pair only where the whole text was handed over at once (the
	// pair's host typing 1,000 characters every 2 s keeps under 5 SL5 packets' worth queued at
	// the first text packet). Where the pair has more queued than that (CCIR moderate, SL3: its
	// first text packet after idle carries the flag, status 0x30) the reference unit asks R
	// (long SL3); held, ours got no R, then S, and long SL5 failed twice in the fading (2,079
	// characters against the pair's 2,421). P3_MORE_HOLD=1: the old hold.
	uint8_t more_bit(bool more, size_t queued, int cap) const;
	// The firmware's "much to send" flag in a P3 status we received (level 1: our 0x20, as before)
	bool p3_rx_lots(uint8_t status, int level, bool lng) const
	{
		const bool b = (status & 0x20) != 0;
		return b != p3_short_xor(level, lng);
	}
	int capacity() const { return p3_ ? (p3_long_ ? p3::long_payload(p3_level_) : p3::level_data_bytes(p3_level_)) : p2::data_bytes(level_, long_ ? 40 : 9); }
	void build_packet(bool new_info);
	// Fill pending_data_ (cap bytes) from the queue with the data type that
	// carries the most text (ASCII / Huffman / swapped / PMC), as the reference unit does.
	int fill_pending(int cap);
	// Re-pack the same information for a new level/length (same counter).
	void rebuild_same()
	{
		const int cap = capacity();
		const int type = fill_pending(cap);
		const bool more = txq_.size() > size_t(pending_used_);
		pending_status_ = uint8_t((pending_status_ & ~0x3c) | type << 2 | more_bit(more, txq_.size(), cap));   // as build_packet (fix 217)
		transmit_pending();
	}
	// The words of one data packet in the current mode, and how they are
	// modulated: a pure function of (data, status, counter, first), used for
	// the packet sent now and for the ones made ahead (premod_next).
	enum TxKind { TX_PSK, TX_P3, TX_LV, TX_CS };   // TX_CS: P3's PSK bursts (SL1)
	struct TxWords { TxKind kind; int level; bool lng; std::vector<uint8_t> w; };
	// bytes of data in a packet of the current mode
	int tx_payload() const;
	TxWords tx_words(const std::vector<uint8_t> &data, uint8_t st, int counter, bool first) const;
	void transmit_pending();
	// ---- transmit audio made ahead -------------------------------------
	// Our next packet's words are known only once the peer's control signal
	// says new or repeat (or a level change), and its modulation (13 ms on
	// tardis, 26 ms on a starved worker) then had to finish before the packet
	// was due: late at normal worker priority under load (2026-10-18). Now,
	// as soon as a packet is queued, the two likely next ones are modulated on
	// a worker: the repeat, and the next new packet (a dry run of
	// build_packet). When the real next packet is queued, audio made ahead is
	// used only if every input of the modulation matches exactly (words,
	// carrier map, level, length, gain, shift); otherwise it is made then, as
	// before. A wrong guess costs CPU, never the signal. P3_NO_PREMOD=1: off.
	struct PremodKey {
		TxKind kind; int level; bool lng; bool sw; float amp; double shift; std::vector<uint8_t> w; double lead = 0.0; float clip = 0.0f;
		bool operator==(const PremodKey &o) const { return kind == o.kind && level == o.level && lng == o.lng && sw == o.sw && amp == o.amp && shift == o.shift && lead == o.lead && clip == o.clip && w == o.w; }
	};
	struct Premod { PremodKey key; std::shared_future<std::vector<float>> fut; std::shared_ptr<TxTrace> tr; std::shared_ptr<TxProg> prog; const char *why = nullptr; };   // why: fix 273's guesses
	// a P2 long packet without a static shift: made in pieces (TxProg)
	bool pieces_key(const PremodKey &k) const { return tx_pieces_on() && cfg_.realtime && pool_.size() > 0 && k.kind == TX_PSK && k.shift == 0.0; }
	std::shared_ptr<TxProg> prog_new(const PremodKey &k) const
	{
		auto pr = std::make_shared<TxProg>();
		pr->plan = p2::modulate_plan(k.w, cfg_.fs, cfg_.tone_lo, cfg_.tone_hi, k.sw, k.amp, 0.0f);
		pr->y.assign(pr->plan.len, 0.0f);
		return pr;
	}
	void submit_prog(const std::shared_ptr<TxProg> &pr, const std::shared_ptr<TxTrace> &tr, bool urgent)
	{
		pool_.submit(traced(tr, [pr]() { pr->make(); return 0; }), urgent);
	}
	std::vector<Premod> premod_;
	bool premod_hit_ = false, premod_stale_ = false;
	const char *premod_why_ = nullptr;                 // the packet just queued: which of fix 273's guesses made it (nullptr: none)
	int premod_hits_ = 0, premod_misses_ = 0;
	bool premod_on() const { static const bool off = SIGNUM_KNOB("P3_NO_PREMOD") != nullptr; return !off; }
	// P3_PREMOD_CHECK=1 (simulation): the guesses are compared with the packets
	// sent, nothing is made ahead (the hit count tests predict_new offline)
	static bool premod_check() { static const bool on = SIGNUM_KNOB("P3_PREMOD_CHECK") != nullptr; return on; }
	// The audio made ahead for this burst, if any (and counts hit or miss).
	std::shared_future<std::vector<float>> premod_take(const PremodKey &k, std::shared_ptr<TxTrace> *tr = nullptr, std::shared_ptr<TxProg> *prog = nullptr);
	// a level in dB from the environment; unset or empty: the default
	static double env_db(const char *e, double def) { return e && *e ? std::atof(e) : def; }
	// P2 PSK bursts (packets, control signals): P2_GAIN_DB raises them over
	// the P1 level (2026-10-18: at one amplitude our P2 data peaks ~1 dB under
	// our P1 peak and ~3 dB under our P3 peaks; the reference firmware sends
	// P2 3.7 dB over its P1 RMS). Default +2 dB.
	// P3's two-carrier PSK bursts (control signals, SL1 data, set-up, break-ins):
	// P3_PSK_GAIN_DB over kP3CsGain (2026-10-18: our CS RMS 1,208 / peak 2,467
	// at amplitude 2970, the reference firmware's 1,804 / ~3,600; ours 1.5 dB
	// under our peak-reduced data, the firmware's 2.5 dB over its own). Default
	// +3 dB. Both checked on the air in the night soak of 2026-10-18/19: ALC 0
	// in every session, 37-47 W under the 0128 limit; the raised peaks stay
	// under our P3 data peaks. 0 = the old levels.
	float p3_psk_amp() const { static const float g = std::pow(10.0f, float(env_db(SIGNUM_KNOB("P3_PSK_GAIN_DB"), 3.0)) / 20.0f); return kP3CsGain * cfg_.amplitude * g; }
	float p2_amp() const { static const float g = std::pow(10.0f, float(env_db(SIGNUM_KNOB("P2_GAIN_DB"), 2.0)) / 20.0f); return cfg_.amplitude * g; }
	// P3 data bursts: the modulators, then clip-and-filter peak reduction
	// (p3_papr.hpp): clip at 2 x RMS, the peak kept, so at the same peak
	// (a transmitter's limit) ~3.7 dB more average power. Emulator, noise on
	// what the firmware hears, our text to it: 2.2-2.7x the characters
	// (README). P3_PAPR=R: another clip level, 0 = off.
	static float p3_papr_clip() { static const float v = SIGNUM_KNOB("P3_PAPR") ? float(std::atof(SIGNUM_KNOB("P3_PAPR"))) : 2.0f; return v; }
	// Fix 217: SL5 short packets on a clean link are clipped at P3_PAPR_CLEAN (3 x RMS) instead:
	// the reference unit as receiver asks S to SL6 only on SL5 packets it reads cleanly enough
	// (judged for each packet), and with the
	// 2 x clip our text packets often fell short of that where its own pair's did not (2026-11-11):
	// no S, R at SL5 instead, long SL5 packets before SL6. At 3 x the S comes (the
	// reference-unit pair's own sequence). Clean = our last kP3CleanRun packets taken at the first try;
	// any repeat request, T or missed answer goes back to 2 x (noise: the power matters there;
	// 3 x everywhere cost p3-send-noise 5,285 -> 4,582, p3-send-fade 2,656 -> 1,850).
	static constexpr int kP3CleanRun = 4;
	float p3_clip_now() const
	{
		static const float clean = SIGNUM_KNOB("P3_PAPR_CLEAN") ? float(std::atof(SIGNUM_KNOB("P3_PAPR_CLEAN"))) : 3.0f;
		const float base = p3_papr_clip();
		return base > 0 && clean > 0 && p3_clean_run_ >= kP3CleanRun ? clean : base;
	}
	int p3_clean_run_ = 0;                            // fix 217: our packets taken at the first try in a row
	static constexpr double kP3LongMaxDfTx = 5.0;     // fix 217b: no "much to send" flag beyond this offset
	// test hook (fix 273): P3_TEST_TX_US=U, a P3 data burst made as slowly as
	// on a slow core: U microseconds more per 256 samples (600: ~20 ms a short packet, ~75 ms a long one)
	static void p3_test_tx_slow(size_t n)
	{
		static const int us = SIGNUM_KNOB("P3_TEST_TX_US") ? std::atoi(SIGNUM_KNOB("P3_TEST_TX_US")) : 0;
		if (us > 0) std::this_thread::sleep_for(std::chrono::microseconds(int64_t(us * double(n) / 256.0)));
	}
	static std::vector<float> mod_p3(const std::vector<uint8_t> &w, float fs, bool sw, float amp, double lead, float clip = -1.0f)
	{
		auto y = p3::modulate(w, fs, sw, amp, lead);
		p3_test_tx_slow(y.size());
		if (clip < 0) clip = p3_papr_clip();
		return clip > 0 ? p3::papr_reduce(y, fs, clip, 2) : y;
	}
	static std::vector<float> mod_lv(int level, const std::vector<uint8_t> &w, float fs, bool sw, float amp, double lead, bool lng)
	{
		auto y = p3::modulate_lv(level, w, fs, sw, amp, lead, lng);
		p3_test_tx_slow(y.size());
		return p3_papr_clip() > 0 ? p3::papr_reduce(y, fs, p3_papr_clip(), 2) : y;
	}
	static std::vector<float> premod_make(const PremodKey &k, float fs, float tone_lo, float tone_hi);
	// The key queue_* would use for these words now (false: not a burst made
	// on a worker, nothing to make ahead).
	bool premod_key(const TxWords &t, PremodKey &k) const;
	// the key of a PSK burst queued now (queue_psk)
	PremodKey psk_key(const std::vector<uint8_t> &w, double shift) const
	{
		if (p3_) return PremodKey{TX_CS, 1, false, psk_swap_, p3_psk_amp(), 0.0, w};
		return PremodKey{TX_PSK, level_, long_, psk_swap_, p2_amp(), shift, w};
	}
	// The next new packet's data and status, as build_packet(true) would make
	// them now, without changing anything.
	bool predict_new(std::vector<uint8_t> &d, uint8_t &st) const;
	// (Called again when new text arrives while we send: audio already made
	// for an unchanged guess is kept.)
	// fresh: a packet was just queued (else: text arrived while we send, the guesses made again)
	void premod_next(bool fresh = true);
	static constexpr double kChgRedoS = 0.5;
	int64_t chg_at_ = -1000000000;                    // fix 273: when the change guesses were last made
	bool chg_redo_ = false;                           // fix 273: text came since: make them again at chg_at_ + kChgRedoS
	// Fix 273: P3 packets whose words change with the receiver's answer, made ahead too. A level change
	// (T, P or a failed speed-up: the same information again one level lower; S: the next packet one level
	// higher) and R (the next packet long, or short again) gave a packet that premod_next did not guess:
	// it was modulated and peak-reduced whole (papr_reduce over the whole burst: it cannot be made in
	// pieces as P2's are) only after the answer, and on a slow or one-core computer the audio loop waited
	// for it at its start ("TX audio not ready", Pi 4: 4-60 ms, ~3 a run as sender). Its words are a pure
	// function of the queue and of the state the answer sets, so as soon as a packet is queued these are
	// modulated on a worker too, after the two guesses above: one level lower (the repeat as rebuild_same
	// makes it), one level higher (the next packet as build_packet makes it after S), the other packet
	// length (after R); and at SL5 the repeat and the next packet with the clip (fix 217) that a repeat
	// request or the acknowledgement then sets. As before, audio made ahead is used only when every input
	// matches the packet queued (premod_take), so the audio is the same numbers and a wrong guess costs CPU
	// (the sender's worker is otherwise idle while its packet is on the air), never the signal.
	// P3_TX_EARLY_OLD=1: not made ahead (the old way).
	static bool p3_tx_early_old() { static const bool v = SIGNUM_KNOB("P3_TX_EARLY_OLD") != nullptr; return v; }
	// The repeat as rebuild_same would make it now (at the current level and length), without changing anything.
	bool predict_same(std::vector<uint8_t> &d, uint8_t &st) const;
	template <class Add> void premod_p3_changes(Add &add)
	{
		if (qrt_end_sent_ || pending_qrt_) return;
		const int lv0 = p3_level_, cr0 = p3_clean_run_, hf0 = hdr_flip_;
		const bool lng0 = p3_long_;
		auto restore = [&]() { p3_level_ = lv0; p3_long_ = lng0; p3_clean_run_ = cr0; hdr_flip_ = hf0; };
		std::vector<uint8_t> d; uint8_t st = 0;
		// SL5 short packets: the clip follows the clean run (fix 217), which a repeat request zeroes and
		// an acknowledgement counts up before the packet is made
		if (lv0 == 5 && !lng0) {
			p3_clean_run_ = 0;
			add(tx_words(pending_data_, pending_status_, counter_, false), "repeat");
			p3_clean_run_ = cr0 + 1;
			if (predict_new(d, st)) add(tx_words(d, st, (counter_ + 1) & 3, false), "next packet");
			restore();
		}
		if (lv0 > 1) {                                  // T, P, a failed speed-up, R repeated: down one level, the same information
			p3_level_ = lv0 - 1; p3_clean_run_ = 0; hdr_restart();
			if (predict_same(d, st)) {
				const TxWords t = tx_words(d, st, counter_, false);
				add(t, "level down");
				// P after the break-in's answer keeps the clean run: to SL5 short with the clean clip
				if (p3_level_ == 5 && !lng0 && cr0 >= kP3CleanRun) { p3_clean_run_ = cr0; add(t, "level down"); }
			}
			restore();
		}
		if (lv0 < 6) {                                  // S: up one level, the next packet
			p3_level_ = lv0 + 1; p3_clean_run_ = cr0 + 1;
			if (predict_new(d, st)) add(tx_words(d, st, (counter_ + 1) & 3, false), "level up");
			restore();
		}
		if (!SIGNUM_KNOB("P3_NO_LONG") && (lng0 || p3::long_payload(lv0) > 0)) {   // R: the other packet length, the next packet
			p3_long_ = !lng0 && p3::long_payload(lv0) > 0; p3_clean_run_ = cr0 + 1;
			if (predict_new(d, st)) add(tx_words(d, st, (counter_ + 1) & 3, false), p3_long_ ? "long packets" : "short packets");
			restore();
		}
	}
	// Fix 254: our first packet after our changeover break-in, made ahead. Its words are known only
	// once the break-in's answer says the level (T: SL5, S: SL3, P: SL1), read just before that
	// packet is due (fix 252: one cycle less its leading tail and 3 ms), so its audio was made then
	// and the audio loop waited for it at its start: on a Raspberry Pi 4 8-20 ms ("TX audio not
	// ready"), a playback underrun. Now, as our break-in is queued, the first packet for each of
	// those letters is modulated on a worker (predict_new under the state case 20 sets); the one
	// queued is taken only if every input matches (premod_take), so a wrong guess costs CPU, never
	// the signal. R (SL1 long) is not guessed. Real time only.
	void premod_after_bk();
	// After the QRT packet is acknowledged: a packet with the next counter's
	// header and an alternating 1/0 DBPSK body; its acknowledgement ends the link.
	std::vector<uint8_t> qrt_end_words(int counter) const
	{
		std::vector<uint8_t> w(p2::kHeader[level_][counter & 1], p2::kHeader[level_][counter & 1] + 9);
		for (int k = 0; k < 72; k++) w.push_back(k % 2 ? 0x22 : 0xaa);
		w.push_back(0xa2);
		return w;
	}
	static constexpr int kQrtEndSilent = 4;           // fix 76: silent looks after our end packet before we end the link
	void send_qrt_end()
	{
		misses_ = 0;
		counter_ = (counter_ + 1) & 3;
		queue_psk(next_start_, qrt_end_words(counter_));
		my_start_ = next_start_;
		qrt_end_sent_ = true;
		long_ = false;
		schedule(reply_check_at(my_start_, false), EV_REPLY, my_start_, 0);
		log("QRT end packet");
	}
	void send_bk(int64_t start);

	// ============================ P3 ===================================
	// Measured on the reference firmware (the protocol description section 4.1): the callee
	// answers 0.8848 s after the slot it hears; a P3 packet's pulse 0 is
	// centred 25.5 samples (at 9600 Hz) after the slot's word-0 centre; CS
	// carriers ~2750 and P3 data ~500 per carrier at amplitude 4400.
	static constexpr double kP3CalleeReply = 0.8848, kP3Off = 25.5 / 9600.0;
	static constexpr float kP3CsGain = 0.625f, kP3DataGain = 0.115f;
	double p3_t0_of(int64_t slot) const { return double(slot) + 0.8 * T_ + kP3Off * cfg_.fs; }
	int64_t p3_slot(const p3::RxPacket &r) const { return int64_t(std::llround(r.t0 - 0.8 * T_ - kP3Off * cfg_.fs)); }
	// Where a P3 data burst starts and its pulse 0 lies within it. Default:
	// the start rounded to a sample, the lead fixed (pulse 0 up to half a
	// sample off the nominal instant). Test: P3_TX_SHIFT=S (samples, may be
	// fractional) moves pulse 0 by S from the nominal instant exactly, the
	// fraction carried in the lead.
	static double p3_tx_shift()
	{
		static const double v = SIGNUM_KNOB("P3_TX_SHIFT") ? std::atof(SIGNUM_KNOB("P3_TX_SHIFT")) : std::nan("");
		return v;
	}
	void p3_place(double pulse0, double lead0, int64_t &start, double &lead) const
	{
		const double sh = p3_tx_shift();
		if (std::isnan(sh)) { start = int64_t(std::llround(pulse0 - lead0 * cfg_.fs)); lead = lead0; return; }
		const double p = pulse0 + sh;
		start = int64_t(std::floor(p - lead0 * cfg_.fs));
		lead = (p - double(start)) / cfg_.fs;
	}
	// Fix 225: where a long packet's pulse 0 lies after slot + 0.8 T. The reference unit's long packets keep
	// the pulse grid of its short packets at that level (its own audio: short and long bursts share
	// one grid phase, SL4-SL6). Ours had no
	// offset (fix 13's SL3 reading), 25.5 samples (2.7 ms) early at SL6: the reference unit then
	// failed or passed our long packets by our level and carrier phase. Measured against the
	// reference unit (emulator, SL6 and SL5): best at 14-20 samples, so the level's short offset less
	// 6.5 samples (SL5/6 19, SL4 17.5, SL3 17.25; SL2 0 as before). P3_LONG_SHIFT=S: S samples
	// at every level (test).
	double p3_long_offset_s(int level) const
	{
		static const char *e = SIGNUM_KNOB("P3_LONG_SHIFT");
		if (e) return std::atof(e) / 9600.0;
		if (level <= 2) return 0.0;
		return std::max(0.0, p3::level_offset_s(level) - 6.5 / 9600.0);
	}
	double p3_pulse0(int64_t slot, int level, bool lng) const
	{
		if (level == 5 && !lng) return p3_t0_of(slot);
		return double(slot) + 0.8 * T_ + (lng ? p3_long_offset_s(level) : p3::level_offset_s(level)) * cfg_.fs;
	}
	void queue_p3(int64_t slot, const std::vector<uint8_t> &words_in);
	// A P3 packet in the slot `slot` (absolute t0 in the result).
	// search_ms: coarse timing search half-width (0 = slot already known
	// from the previous packet: fine search only, ~30 ms of CPU).
	// Speed levels 2-4: words -> audio, pulse 0 at the level's offset from the slot.
	// P3_DATA_SCALE / P1_FSK_SCALE (below): our P3 data / P1 FSK levels x
	// a factor (tests, TODO 0b). Our FSK peaks at the PSK peak (RMS 3,058), the
	// emulated firmware's at 1,713 (RMS 1,209, 3.6 dB under its P2 data's
	// 1,843) [bb-ext, D/A]; changing ours moved 0b's stalls around without a
	// trend (2026-10-20: FSK 0.95 / 0.85 cured the 4 stalling texts, 0.90 not,
	// and other scenarios flipped the same way), so the levels stay as they were.
	float p3_data_amp() const { static const float k = SIGNUM_KNOB("P3_DATA_SCALE") ? float(std::atof(SIGNUM_KNOB("P3_DATA_SCALE"))) : 1.0f; return cfg_.amplitude * k; }
	static float fsk_scale() { static const float k = SIGNUM_KNOB("P1_FSK_SCALE") ? float(std::atof(SIGNUM_KNOB("P1_FSK_SCALE"))) : 1.0f; return k; }
	static float lv_gain(int level) { return level == 2 ? 0.354f : level == 3 ? 0.162f : level == 4 ? 0.149f : kP3DataGain; }
	// Test hook (fix 263): P3_TEST_TX_SKEW="AT:UNTIL[:STEP]": from AT to UNTIL s of audio our P3 data packets
	// (levels 2-6) go out with their words' phase steps replaced by skewed ones (90 % within one step of
	// a centre that moves up one step every 10 s from STEP, default 1; the rest random; the same packet
	// gives the same words), and a T does not lower our level (as the reference unit on the air, which
	// went on sending multi-carrier packets while we expected SL1): bursts that do not decode and whose
	// spectrum reads off the true shift by several Hz, wandering, with a comb match like a real burst's
	// (the on-air readings of 2026-11-18).
	int p3_test_skew_step() const;                     // the centre step now, 0: the hook is not active
	std::vector<uint8_t> skew_w_;                     // (the test hook's words)
	const std::vector<uint8_t> &p3_test_skew(const std::vector<uint8_t> &words);
	void queue_lv(int64_t slot, int level, const std::vector<uint8_t> &words_in, bool lng = false);
	// The decode runs on a worker thread, launched once the packet is in
	// (slot + kP3Launch) and collected when the answer is due; in real time
	// it then never stalls the audio loop (a full decode is 20-50 ms).
	static constexpr double kP3Launch = 0.852;
	p3::RxPacket find_p3(int64_t slot, double search_ms)
	{
		if (p3_fut_.valid() && p3_fut_slot_ == slot) return p3_fut_.get();
		launch_p3(slot, search_ms);
		return p3_fut_.get();
	}
	// Decodes we stopped waiting for (their results are dropped when they
	// finish), never waited for on the audio loop.
	std::vector<std::future<p3::RxPacket>> stale_futs_;
	std::chrono::steady_clock::time_point p3_launch_wall_;
	// Timing of a late P3 decode (log only, 2026-11-18: on the Pi one late decode starts a computer
	// back-off; was it compute or waiting?): when each level's decode started and ended against the
	// launch, and when the result came against the deadline it missed. Logged once it is done.
	struct DecodeTimes {
		static constexpr size_t kMax = 8;
		int64_t launch = 0; int n = 0; int lv[kMax] = {};
		std::atomic<int64_t> s[kMax] = {}, e[kMax] = {};
	};
	std::shared_ptr<DecodeTimes> p3_times_, late_watch_;
	std::shared_ptr<std::atomic<int64_t>> late_watch_done_;
	int64_t late_watch_dl_ = 0; int late_watch_lv_ = 0;
	void late_watch_poll();
	void reap_stale_decodes()
	{
		late_watch_poll();
		for (size_t i = 0; i < stale_futs_.size();)
			if (fut_ready(stale_futs_[i])) stale_futs_.erase(stale_futs_.begin() + long(i));
			else i++;
	}
	// The levels a P3 packet is tried at, in order: the expected level, then
	// one lower (the sender steps down after failures); at SL6 also SL5;
	// one higher after our T (the sender steps down on the first T and then
	// only after 5 more). SL5 first when expected (and
	// alone below SL2).
	// Fix 219: re-acquiring (two misses or more), the level last decoded is tried too: our requests
	// for a lower level went out where we expected the packets, not where they came, and the sender
	// may not have read them (a slip test channel, 36/30/10 ms: it stayed at SL6 while we looked at 4/3).
	int p3_last_ok_level_ = 0;
	bool p3_t_untaken_ = false;
	static bool p3_diag() { static const bool v = SIGNUM_KNOB("P3_SU_DIAG") != nullptr; return v; }   // dev: each P3 level decode's sync timing and score (stderr)
	// Fix 287 (stall kind 2): the caller, waiting for the callee's first P3 packet, also tries every level
	// above the one it now expects, up to the level its B1 answer asked for. See p3_levels_now.
	// slot: the packet's (the CPU fallback is decided once per packet); trimmed: set when it left levels out.
	std::vector<int> p3_levels_now(int64_t slot, bool *trimmed = nullptr) const;
	// CPU fallback (TODO 5): the other levels are tried in case the sender changed level unasked (it
	// steps down after failures, or did not take our request). While the packets decode at the level
	// expected, with no failure and no request of ours in flight, only that level is tried when the CPU
	// is short: on one Pi 4 core a level's early timing search and plan are 120-250 ms of CPU and its
	// decode 7-26 ms, all spent on a level the packet is not at. A packet the sender did send at another
	// level then fails once and the next is tried at every level again (misses_ > 0).
	bool p3_fb_steady() const { return misses_ == 0 && !rx_t_state_ && p3_last_ok_level_ == p3_rx_level_; }
	int p3l_last_ok_ = 0;                            // the level of the last long packet decoded
	// The CPU fallbacks' state (set_cpu_health). CPU_FALLBACK_OLD=1: never (the old way); CPU_FALLBACK_FORCE=1:
	// always while CPUadapt is on (a test: what a fallback costs on a computer that keeps up). Real time only.
	static constexpr double kCpuFbHoldS = 60.0;
	int cpu_health_ = 0;
	bool gqtor_last_ack_ = false;                    // the peer's last decoded burst was a short ACK (GQTOR_ACK_FIRST)
	int64_t cpu_fb_until_ = -1;                      // fall back until this sample (the health not OK, plus the hold)
	int64_t fb_at_[2] = {-1, -1};                        // when each fallback last changed something (FB_* bit k)
	mutable int64_t fb_slot_ = -1;
	mutable bool fb_slot_on_ = false;
	static int cpu_fb_env() { static const int v = SIGNUM_KNOB("CPU_FALLBACK_OLD") ? 0 : SIGNUM_KNOB("CPU_FALLBACK_FORCE") ? 1 : -1; return v; }
	bool cpu_fb_now() const
	{
		if (!cfg_.realtime || !cfg_.p3_request_long || cpu_fb_env() == 0) return false;
		return cpu_fb_env() == 1 || n_ < cpu_fb_until_;
	}
	bool cpu_fb_at(int64_t slot) const   // decided once per packet slot (its search, look and decode agree)
	{
		if (slot != fb_slot_) { fb_slot_ = slot; fb_slot_on_ = cpu_fb_now(); }
		return fb_slot_on_;
	}
	void fb_note(int k, long &count)
	{
		if (debug_ && (fb_at_[k] < 0 || n_ - fb_at_[k] >= samples(kCpuFbHoldS)))   // the host reports it ([cpu])
			log(k == 0 ? "CPU fallback: P3 packets tried at the expected level only" : "CPU fallback: GQTor decode extras left out (second decodes, long M-FSK decodes)");
		fb_at_[k] = n_; count++;
	}
	long gqtor_lean_skips_seen_ = 0, gqtor_lean_n_ = 0;
	void gqtor_lean_set();

	static std::vector<int> p3_try_levels(int lv, bool up);
	// One level's timing (SL5: Sync5; SL2-4, SL6: LvSync) and the data-independent part of its demodulation.
	struct P3LvSync { int lv = 0; p3::Sync5 s5; p3::LvSync s; std::shared_ptr<const p3::DemodPlan> plan5; std::shared_ptr<const p3::FlatPlan> plan; };
	// Audio a..b of the ring, zero where not (yet) received.
	std::vector<float> p3_window(int64_t a, int64_t b, bool blank = false) const;   // blank: P3_BLANK before the receive shift (P3_BLANK_PRE)
	double p3_rx_df_ = 0;                            // the peer's offset as the P3 decoders see it, Hz (fix 49)
	// Fix 213b: p3_rx_df_ was set only by a decoded B1/A2/break-in. When none decoded (bench
	// f216-15: the reference unit called at -18 Hz, its 200 Bd part unread (CS4), A2 not decoded) the P3
	// levels 2-6 were read at the nominal tones for the whole link (SL2-SL4 fail at ~20 Hz, fix 70)
	// although the set-up's FSK had measured the offset. Seeded from the AFC (-afc_hz(), the
	// break-in path's convention) at the first P3 decode launch without a measurement.
	bool p3_df_set_ = false;
	void p3_df_seed();
	// ---- Re-acquiring the peer's frequency after a step (2026-11-14) ----
	// The P3 decoders take the receive shift as given and remove only a residual (+-12.5 Hz at
	// SL4-6); the shift itself was followed only from packets that decoded (by readings under 12 Hz),
	// and the control-signal AFC takes the alias nearest its tracked value (half a turn, 50 Hz). After
	// a sudden step (an operator retuning, a VFO jump) of 30 Hz or more nothing decoded again and
	// nothing measured the new offset: ALSA loopback, +30/-40/+50 Hz on the sender at 14-19 s, the
	// receiver asked down to SL1 and the link carried nothing until it timed out.
	// P2 the same: its data packets' bias is unwrapped over the full turn (100 Hz), so a +50 Hz step
	// was followed to -50 Hz (loopback: 1,966 of 6,000 characters in 120 s).
	// Now each burst that fails (a data packet as receiver, a control signal as sender) is measured
	// from its power spectrum (freq_search.hpp: the carrier comb's shift, a few ms on a worker, read at
	// the next look); two failed bursts in a row that agree, both clearly a burst of ours (match), and
	// more than 8 Hz (data) / 15 Hz (control signals: their own reading resolves +-25 Hz) from the
	// shift in use set the shift: the P3 receive shift and the AFC (SL1 and control signals are read
	// at the AFC's tones). Nothing we send changes (the caller's transmit follow then sees the
	// AFC's readings as before). SIGNUM_FSTEP_OLD=1: off (the old behaviour).
	static bool fstep_old() { static const bool v = SIGNUM_KNOB("SIGNUM_FSTEP_OLD") != nullptr; return v; }
	// Fix 261 (on the air 2026-11-18, TODO ff 2): the P3 callee's packets failed for a while after a
	// computer back-off (t2s-pcall, t2s-pcall.3), and each failed packet's spectrum was searched. The
	// 18-carrier comb (template 2) matched the radio's receive pass band itself at 0.50-0.52, over the
	// 0.35 threshold: band-limited noise looked like a burst (freq_search.hpp; on white noise it
	// matches under 0.2). Two such readings 5 Hz apart set the shift, and
	// the next search, kept to +-70 Hz around the shift in use, started from there: -18 -> -10 -> +8 ->
	// +17 -> +29 -> +40 Hz, nothing decoded again, the link timed out. Lockstep with band-limited noise:
	// -34 -> +24 -> +35 -> +16 -> +28 Hz (200-2600 Hz), -34 -> -94 -> -157
	// Hz (300-2400 Hz) while the peer was faded out. Now
	//   (1) the comb templates (1 and 2, the ones that repeat every 120 Hz and are searched around a
	//       centre) count only when their comb match (envelopes removed) is at least kFsComb: band-limited
	//       noise of any shape stays under ~0.27, a P3 burst at 10 dB SNR is over it (at 3 dB mostly);
	//   (2) they are searched around the shift at which a P3 data packet last decoded (or the set-up's,
	//       before any), not around the shift in use, so readings cannot chain: whatever is accepted lies
	//       within +-70 Hz of a shift that was confirmed by a decode.
	// The two-carrier templates (0: P3 SL1 and control signals; 3: P2) are absolute (searched around 0)
	// and band noise matches them under 0.25: unchanged. P3_RXSHIFT_OLD=1: as before.
	static bool rxshift_old() { static const bool v = SIGNUM_KNOB("P3_RXSHIFT_OLD") != nullptr; return v; }
	static constexpr double kFsComb = 0.30;
	double fs_anchor_ = 0;                           // fix 261: the shift (Hz as heard) at the last decoded P3 data packet
	bool fs_anchor_ok_ = false;
	void fs_anchor_set() { fs_anchor_ = -p3_rx_df_; fs_anchor_ok_ = true; }
	// Fix 263 (on the air 2026-11-18, second session: fix 261 did not hold; TODO ff 2): the unit
	// calling at P3 with `--verify --sign`, 5 of 18 runs still walked (-18 -> -7 -> +9 -> +21 -> -83 ->
	// +23 ...), every applied reading with comb 0.30-0.50: real P3 bursts that we did not decode
	// (we expected SL1 after a computer back-off; the unit kept sending multi-carrier packets), read
	// 8-16 Hz above the true shift and wandering. A burst's spectrum cannot tell a frequency offset
	// from a bias in its phase steps: P3 words are phase steps of 1/16 turn per pulse at 100 Bd, so a
	// constant step is exactly a 6.25 Hz offset, and a packet whose steps are not evenly spread (its
	// content; a repeat has the same) moves the comb's peak while keeping its shape (measured: 90 %
	// of steps in 0-2 reads ~6 Hz off at match 0.31-0.36, comb 0.33-0.38; spread steps within 3.6 Hz).
	// So no spectral score can confirm a reading: only a decode can. Now a P3 data-packet reading
	// (two that agree, as before) is a CANDIDATE, tried and kept only if a packet decodes:
	//   (1) tried only after fs_wait_ failed data packets in a row since the last decode: kFsMinFails (2,
	//       what two agreeing readings take anyway, so a real step is re-acquired as fast as before),
	//       doubled after each try that failed (4, 8, 16, at most kFsMaxWait);
	//   (2) a peak within kFsEdge of the search window's edge is not a reading (on air the -81...-84 Hz
	//       readings sat 4-7 Hz inside the -88 Hz edge: the comb's 120 Hz repeat, not a carrier);
	//   (3) a candidate more than kFsCap from the last decoded shift needs three agreeing readings (HF
	//       drift is well under 1 Hz per packet; only a retune jumps);
	//   (4) the candidate is applied for at most kFsTrial failed packets: a packet decoded at level 2 or
	//       above confirms it (it becomes the decoded shift); otherwise the shift and AFC go back to
	//       what they were (a wrong try costs a working link at most kFsTrial packets, then (1) spaces
	//       the next one out);
	//   (5) every candidate not taken and every trial that failed is logged with its scores.
	// P3_RXSHIFT_261=1: fix 261 as it was (applied at once); P3_RXSHIFT_OLD=1: before fix 261.
	static bool rxshift_261() { static const bool v = SIGNUM_KNOB("P3_RXSHIFT_261") != nullptr; return v; }
	bool fs_trial_on() const { return !rxshift_old() && !rxshift_261(); }
	static constexpr int kFsMinFails = 2, kFsTrial = 3, kFsMaxWait = 32;
	static constexpr double kFsEdge = 10.0, kFsCap = 15.0, kFsNearDec = 3.0;
	int fs_fails_ = 0;                               // fix 263: failed P3 data packets since the last decode
	int fs_wait_ = kFsMinFails;                      // fix 263: failed packets needed before the next try
	bool fs_trial_ = false;                          // fix 263: a candidate is being tried
	int fs_trial_fails_ = 0;                         // fix 263: failed packets at the candidate
	double fs_trial_hz_ = 0, fs_trial_was_df_ = 0, fs_trial_was_afc_ = 0;
	struct FsResult { int64_t slot = -1; int kind = 0; bool ok = false; double hz = 0, match = 0, comb = 0; int tmpl = -1; double ms = 0; bool edge = false; double centre = 0; };
	FsResult fs_prev2_;                              // fix 263: the reading before fs_prev_ (three agreeing for a large step)
	// A P3 data packet decoded at `level` (fix 263; fix 261's anchor): a trial is confirmed by a level
	// 2-6 decode (those are read at the receive shift; SL1 is read at the AFC's tones and leaves a
	// trial as it is).
	void fs_decoded(int level);
	// A P3 data packet failed (fix 263): a trial that has had kFsTrial failures goes back.
	void fs_failed();
	std::shared_future<FsResult> fs_fut_;
	FsResult fs_prev_;                               // the last estimate that differed from the shift in use
	int fs_reseeds_ = 0;                             // per link (logged)
	static constexpr double kFsMatch = 0.35;         // noise alone matches the comb at < 0.2
	// The templates: 0 P3 control signals and SL1 (two carriers, the narrow pulse), 1 SL2 (six carriers,
	// the narrow pulse), 2 SL3-6 (the 18-carrier comb, the flat-top pulse), 3 P2 data and control
	// signals (our two tones, the root-raised-cosine pulse).
	static const fmodem::fsearch::PulsePower &fs_p2_pulse()
	{
		static const fmodem::fsearch::PulsePower pw = [] {
			float h[2 * 96 + 1];
			for (int i = 0; i <= 2 * 96; i++) h[i] = float(p2::rrc1(i / 96.0));
			return fmodem::fsearch::PulsePower(h, 2 * 96);
		}();
		return pw;
	}
	static FsResult fs_measure(const std::vector<float> &x, double fs, double centre, int kind, int64_t slot, bool p3, double lo, double hi, bool old);
	// The received audio of [a, b), unshifted (at most 1.3 s: enough for the spectrum).
	std::vector<float> fs_window(int64_t a, int64_t b) const
	{
		b = std::min(b, a + samples(1.3));
		std::vector<float> x(size_t(std::max<int64_t>(b - a, 1)), 0.0f);
		if (a >= 0 && n_ - a < kRing - 2)
			for (int64_t t = a; t < b && t < n_; t++) x[size_t(t - a)] = raw_[size_t(t % kRing)];
		return x;
	}
	// The offset in use, Hz as heard: P3 data packets are read at the receive shift, everything else
	// (P3 SL1, control signals, P2) at the AFC's tones.
	double fs_in_use(int kind) const { return (p3_ && kind == 0) ? -p3_rx_df_ : afc_hz(); }
	// kind 0: a data packet that failed (slot `slot`, [a, b)); 1: a control signal not read.
	void fs_submit(int64_t slot, int64_t a, int64_t b, int kind);
	// A finished estimate, if there is one (no wait): two in a row that agree set the shift.
	void fs_poll();
	static double kLvBiasHz_() { return SIGNUM_KNOB("P3_LVBIAS_HZ") ? std::atof(SIGNUM_KNOB("P3_LVBIAS_HZ")) : 6.25; }
	static P3LvSync p3_sync_lv(int l, const float *x, long n, double fs, double base, double search_ms)
	{
		P3LvSync r; r.lv = l;
		if (l == 5) r.s5 = p3::sync_at(x, n, fs, base + kP3Off * fs, search_ms);
		else r.s = p3::sync_level(l, x, n, fs, base + p3::level_offset_s(l) * fs, search_ms > 0 ? search_ms : 1.0);
		return r;
	}
	// Timing search, run once the headers are in (EV_P3_SYNC): it needs only
	// the first 12 pulses and is most of a decode's cost (36-108 ms per level
	// on a 3.3 GHz i5), which would not fit between the packet's end and our
	// answer (~45 ms).
	// Fix 236: one search per level, on several workers, each level's result published as soon as it
	// is done (a level's decode waits for its own level only). It was one task searching every
	// candidate level in turn: on the Pi 4 ~100-150 ms per level, so with 5 candidates (after a T,
	// with the last level decoded beside them) it was still running at the decode launch 0.55 s later
	// and every level waited ~14 ms for it (f232-1 15:38:09: 25.4 ms against ~23.7 ms, computer
	// back-off). The levels go round-robin, in the order tried, into at most (decode workers - 1)
	// groups (the Pi 4: 3), so one core stays free for the rest of the station. Same searches, same
	// windows, same plans: the decodes are unchanged. P3_SYNC_GROUPS=n: n groups (1: one task, as before).
	struct P3EarlySync { int64_t slot = -1; std::vector<int> lvs; double df = 0; std::vector<std::pair<int, std::shared_future<P3LvSync>>> f; };
	P3EarlySync p3_early_;
	static constexpr double kP3Sync = 0.30;
	// One core for a station's decodes (2026-11-15; the Pi 4's 1k' calm pair, each station pinned to a
	// core): the workers are SCHED_FIFO 20 and do not time-slice, so the early timing searches (a
	// group's levels one after the other: on the Pi 4 SL4 + SL5 418-472 ms, SL3 ~150, SL2 ~120) ran
	// group by group to ~1.04 s after the slot, and the level decodes queued at 0.852 s waited for
	// all of them: every packet late, the computer back-off down to SL1. Now the work is ordered by
	// when it is needed: each level's early search runs at FIFO 18 less its place in the levels
	// tried (the first level first) on its own workers (sync_pool_), an SL1 try started only in case
	// (receiving above SL2) at 19, and the decodes at 20; and the task that takes the first level
	// that decodes runs a level's decode itself when no worker has started it yet (a worker that
	// then takes it does nothing), so it never waits behind a queue. Same tasks, same inputs, same
	// order of choice: no decode changes; with several free cores nothing waits
	// either way. Real-time priority only (FifoPrioScope).
	static int p3_prio(int below) { return std::max(1, par::worker_prio() - below); }
	int p3_sync_groups(size_t nlv) const
	{
		static const int env = SIGNUM_KNOB("P3_SYNC_GROUPS") ? std::atoi(SIGNUM_KNOB("P3_SYNC_GROUPS")) : 0;
		const int g = env > 0 ? env : std::max(1, sync_pool_.size());
		return std::max(1, std::min(g, int(nlv)));
	}
	void launch_p3_sync(int64_t slot, double search_ms);
	static bool p3_blank_long() { static const bool v = [] { const char *e = SIGNUM_KNOB("P3_BLANK_LONG"); return !e || std::atoi(e) != 0; }(); return v; }
	void p3_blank(float *x, long n, int mode) const;   // the impulse blanker of P3_BLANK / P3_CS_BLANK (1 always, 2 auto, 3 local)
	static int p3_blank_mode();
	static int blank_mode_of(const char *e);   // off / 1 / auto / local / soft
	static bool p3_blank_pre() { static const bool v = [] { const char *e = SIGNUM_KNOB("P3_BLANK_PRE"); return e && std::atoi(e) != 0; }(); return v; }
	void p3_rx_clean(std::vector<float> &w, bool blanked = false) const;          // R6/R7 on a P3 receive window (off / always / auto)
	// The SL1 try, once an SL1 packet is fully in (slot + 0.83 s; EV_P3_SL1 at
	// 0.835 s, ~17 ms before the level decodes launch): on the RF bench's 4
	// cores, started with them it was still "not ready" when collected ~28 ms
	// later (KB2PCN-8, 80 m, 2026-10-15 22:03; fix 40 follow-up).
	// The SL1 try on a worker; with P2_DEBUG its time ("P3 SL1 worker: ...", fix 216b).
	// in_case: started before the main decode is known to fail while receiving above SL2 (it then
	// runs below the level decodes on a shared core; above)
	std::future<RxPacket> submit_sl1(int64_t slot, bool in_case = false);
	int p3_since_fail_ = 1 << 20;                    // P3 packets decoded since the last failed one (fix 216b)
	static constexpr int kSl1Recent = 4;
	void launch_sl1(int64_t slot);
	// P3 memory ARQ over failed copies at the expected level (2026-10-18;
	// SL1 has its own, P2-style): combined per word as differential products
	// (maximum-ratio combining for DPSK). Offline (a bench tool, white
	// noise, 3 copies): SL3 noise 3500 0 -> 73 %, SL4 noise 2500 0 -> 55 %.
	struct MqCopy { int level; std::vector<std::complex<double>> d0, d1; p3::FlatZ zf; std::vector<std::complex<double>> z5; };   // zf, z5: fix 343 (the copy's pulses: SL3/4/6, SL5)
	std::vector<MqCopy> mq3_;
	// SL5's memory ARQ (one product stream: its map is known from the header). hscore, parity: this copy's header.
	static bool p3_marq_sl5(const std::vector<std::complex<double>> &dd, const std::vector<std::complex<double>> &z5, double hscore, int parity,
	                        const std::vector<const MqCopy *> &st, int mq_cnt, p3::RxResult &out, int &vfb_round);
	static bool p3_marq_flat(int l, const std::vector<std::complex<double>> &d0, const std::vector<std::complex<double>> &d1, const p3::FlatZ &zf,
	                         const std::vector<const MqCopy *> &st, int mq_cnt, p3::Lv23Rx &out, int &vfb_round);
	static constexpr size_t kMq3Max = 2;            // stored copies (with the newest: 3)
	// P3_MQ_MAX=N (2026-12-23, receive only, test switch): N stored copies instead of kMq3Max.
	static size_t mq3_max() { static const size_t v = [] { const char *e = SIGNUM_KNOB("P3_MQ_MAX"); const int n = e ? std::atoi(e) : 0; return n > 0 ? size_t(n) : kMq3Max; }(); return v; }
	// Fix 295 (2026-12-23, receive only): memory ARQ over the callee's repeated first P3 packet (its
	// greeting) while we, the caller, wait for it in set-up. The callee repeats the same greeting at a level
	// until our letter moves it, for a minute and more on a weak channel, but no copy was kept: at 0 dB
	// (simulator, clean channel) 7 of 8 links connected in P1 and never left set-up, the callee's SL2
	// greetings failing one by one. The greeting is counter 3 (status 0x23/0x63); while waiting at SL1 the
	// SL2 decode (fix 280) is the one combined, as the callee does not go below SL2 after our T.
	// default on since the A/B of 2026-12-23 (P3_SU_MARQ=0: off).
	static bool p3_su_marq() { static const bool v = [] { const char *e = SIGNUM_KNOB("P3_SU_MARQ"); return !e || std::atoi(e) != 0; }(); return v; }
	int p3_su_mq_cnt_ = -1;                         // >= 0: the counter set-up copies are combined for (fix 295)
	int p3_su_mq_level() const { return p3_rx_level_ == 1 ? 2 : p3_rx_level_; }
	void mq3_clear() { mq3_.clear(); }
	void launch_p3(int64_t slot, double search_ms);
	// Does the 2-carrier burst near `exp` carry words 1..n of `w` (either
	// carrier order)? start = its word-0 slot.
	// Set-up words heard late (a Signum change, 2026-11-13): the burst's start is looked for from
	// 40 ms before to 300 ms after `exp` as before, but its pulses are taken from everything heard
	// so far (the caller's B1 look now comes at exp + 0.335 s, kP3B1Look), and only pulses already
	// heard are scored. Two stations of ours on the ALSA loopback: the callee's B1 arrives ~111 ms
	// after exp (each side's audio path, ~45 ms one way, plus the callee's reply timing). The look
	// at exp + 0.30 s had words 1-18 of 24 in; words 19-24 were fitted to the zeros past the last
	// sample and counted as misses, so the match read 39 or 40 of 48 against 40 needed (the logged
	// "best 0.81" = 39/48), decided by one sample of where the burst fell: about one set-up in four
	// (three in four with four pairs at once) ended in "P3 set-up timeout". Two Pis (65 ms round
	// trip each) would put B1 ~130 ms late: 15 words heard at 0.30 s, too few to match at all.
	// The reference unit's B1 comes 3-9 ms after exp (bench), every pulse in by then: unchanged.
	static constexpr double kP3B1Look = 0.335;           // the caller's B1 look, s after exp (the A1 repeat still 30 ms ahead)
	double p3_b1_look() const { return kP3B1Look; }
	// heard_upto >= 0: read as if heard up to there (fix 243's late look at a burst before our own last one).
	bool mw_partial_ = false;                       // fix 257: match_words' last miss was a late burst's words, too few heard
	int64_t mw_partial_at_ = -1;                     // (its word-0 slot)
	bool match_words(int64_t exp, const uint8_t *w, int n, double &start, int64_t heard_upto = -1);
	// Fix 252: the callee's A1 decode (fix 218: B1 only for an A1 that decodes) on a worker. It ran
	// on the audio loop at A1 + 0.86 s, ~25 ms before our B1 is due: on a Raspberry Pi 4 it took 32-35
	// ms (65-95 ms with the station on one core), a playback underrun that cut or lost the B1. Now it
	// is launched once the A1 is in (+0.84 s, as the SL1 try of data packets) and polled every 2 ms;
	// done by our B1's leading tail, B1 goes as before. Done later: the caller, having heard no B1,
	// sends its A1 again a cycle on (as it does for a B1 lost on the air), and our B1 answers that one
	// (the A1 already decoded: nothing more to confirm). Not decoded: as before (step 13). Real time
	// only (lockstep runs as before).
	bool a1_async() const { return cfg_.realtime && pool_.size() > 0; }
	// Fix 271: the A1 decoded without a header match (set-up step 13) on a worker, and what follows it.
	static bool setup_late_old() { static const bool old = SIGNUM_KNOB("P3_SETUP_LATE_OLD") != nullptr; return old; }
	std::future<RxPacket> a1n_fut_;
	int64_t a1n_slot_ = -1;
	// A good SL1 decode of slot `ref` is the caller's A1: B1 at its own start, or at the caller's next A1 when
	// that instant has passed (fix 271). Returns false when the slot held no A1.
	bool a1_nomatch_decoded(const RxPacket &q, int64_t ref);
	// Neither A1 nor the caller's set-up packet in slot `ref` (set-up step 13's end; fix 218)
	void a1_none(int64_t ref);
	std::future<RxPacket> a1d_fut_;
	int64_t a1d_slot_ = -1;
	bool a1d_late_ = false;
	// Fix 252: the callee's set-up and break-in looks before its next burst. The look for the
	// caller's answer to our burst at `burst` (B1, the greeting, our break-in) came at +0.971 s (the
	// answer's place) + 0.30 s = +1.271 s, but whatever it decides (B1 again, the greeting again or at
	// a new level, the break-in again) goes out at +1.25 s (one cycle), so that burst was queued 21 ms
	// after its start plus its leading tail, and its first ~33 ms were never sent. Two of our stations
	// on the ALSA loopback (a Raspberry Pi 4): every B1 sent again lost its first three words, the
	// caller never matched one ("best 0.64 at word -2"), and a first B1 lost (the callee's audio loop
	// stalled at the A1 decode) ended the set-up. The caller's answer arrives at +0.965 s (measured,
	// two Signums) and lasts ~0.13 s; the look now comes just before our next burst's leading tail
	// (as fix 243's cap and fix 250's look deadline), +1.235 s at 1.25 s cycles. The caller's own
	// looks (+0.879 + 0.30 s) were always before its next burst.
	// The caller's look for the answer to its A2 or its break-in at `burst` (+0.8848 + 0.30 s). Fix 257:
	// later by our round trip's excess over the default path, at most to just before our next burst,
	// as fix 243's data-phase look (reply_check_at): the answer reaches us that much later. With the
	// default path (rt_latency <= 0) unchanged.
	int64_t caller_look_at(int64_t burst) const
	{
		const int64_t usual = burst + samples(kP3CalleeReply + 0.30);
		if (!cfg_.realtime || cfg_.rt_latency_s <= 0.0f) return usual;
		return std::max(usual, std::min(usual + samples(cfg_.rt_latency_s), p3_look_deadline(burst + samples(cyc_s()))));
	}
	int64_t callee_look_at(int64_t burst) const
	{
		const int64_t usual = burst + samples(master_seen_s() + 0.30);
		return std::min(usual, p3_look_deadline(burst + samples(cyc_s())));   // (fix 265: our next burst's own lead)
	}
	// The callee's first P3 packet: its connect text, counter 3, OVER.
	int greet_ep_cs_ = -1, greet_fails_ = 0, greet_t_run_ = 0;   // the caller's episode after our B1 (set-up step 12)
	// Fix 210: the caller's receiver after it fell back from its B1 answer (T or S), as a model of
	// what it expects: fb_[k] = {level, T letters counted, lowest level, alive}; two while which
	// letter it fell back from is unknown (both tried in turn until a failure rules one out).
	// greet_guess_ = the B1 answer was taken from a soft reading only; greet_skip_p_ = the next
	// letter may answer the greeting right after our B1 (no information); b1_resends_ / b1_soft_ =
	// our B1 sent again after a look with no letter, the soft letter those looks read.
	struct FbModel { int lvl = 0, t_run = 0, floor = 1; bool alive = false; };
	FbModel fb_[2];                                   // [0] fell back from T, [1] from S
	int fb_next_ = 0, b1_resends_ = 0, b1_soft_ = -1;
	int greet_scan_ = -1;                             // >= 0: the model lost, every level tried in turn (index into kScan)
	bool greet_guess_ = false, greet_skip_p_ = false;
	// Fix 288: our long SL1 greeting went on a B1 answer read as a soft R only (fix 210's guess); see set-up step 12.
	bool greet_soft_r_ = false;
	void b1_reset() { greet_sent_ = false; a2_quiet_at_ = -1; b1_resends_ = 0; b1_soft_ = -1; greet_guess_ = false; greet_skip_p_ = false; greet_soft_r_ = false; fb_[0].alive = fb_[1].alive = false; greet_scan_ = -1; }
	// The last resort: the caller's letters fit no model (e.g. its T run had begun before we heard
	// a letter). While it fails our packets its expected level holds for at least 3 cycles (P, P
	// before its first T, then 5 T per level) and ends at SL2 or SL1, so a sweep of the short
	// levels meets it. Upwards: a packet one level above the one it expects (its previous level)
	// made it refuse the next good one (emulator: after S, SL2 then SL1 refused, SL1 again taken;
	// SL3 then SL1 taken).
	void greet_scan_next(const char *why);
	void fb_start(bool from_t, bool from_s)
	{
		fb_[0] = FbModel{4, 0, 2, from_t};          // after T: SL4, never below SL2 (emulator)
		fb_[1] = FbModel{2, 0, 1, from_s};          // after S: SL2, then SL1
		fb_next_ = from_t ? 0 : 1;
		p3_level_ = fb_[fb_next_].lvl; greet_fails_ = 0;
	}
	bool fb_on() const { return fb_[0].alive || fb_[1].alive; }
	// A letter other than A2 after our greeting at `sent`: rule out a model that expected that level
	// (unless the letter carries no information), step each on its T run, choose the next level.
	void fb_letter(int cs, int sent, bool informative);
	int p3_ans_rep_ = 0;                                          // fix 265: the break-in answer's letter repeated, in a row
	int p3_bk_tries_ = 0, p3_bk_guess_ = -1;                      // fix 265: our break-in sent again (its answer unread), and what those looks read
	int p3_guess_rep_ = -1;                                       // fix 276: our level guessed by fix 265 (>= 0: repeat P's since, -1: not guessed)
	// Fix 306: our long SL1 packets follow an R that was a soft reading only (the answer to our A2 or break-in):
	// >= 0 acknowledgements since (dropped after 2), -1: not so. A T there is no letter a receiver that asked for
	// long SL1 sends: the R was a misreading of its S or T (on_reply).
	int p3_soft_r_ = -1;
	std::string p3_soft_r_txq_;                      // fix 306: what the first acknowledgement of those long packets took off txq_
	text::TxTokenizer p3_soft_r_tok_;                // (and txq_tok_ before it)
	static bool p3_soft_r_old() { static const bool v = SIGNUM_KNOB("P3_SOFT_R_OLD") != nullptr; return v; }
	bool p3_hard_read(int cs) const { return look_hard_cs_ == cs && look_score_ >= 0.8; }
	// Fix 277: a look after our P3 break-in that found the peer's data packet, not an answer. The peer still sends: it has not
	// taken our break-in, so that look is no unread answer for fix 265. On the air 2026-11-23 (link 22, 80 m, an RMS) the five
	// looks fix 265 counted as unread answers read hard 0.38-0.45, soft 0.23-0.28: what a P3 data packet reads as a control
	// signal (a recorded SL3 packet: 0.40-0.52 / 0.22-0.39), not a control signal read at the wrong timing (the recorded
	// answers to our break-ins with a carrier 2-4 pulses off, and with both carriers off: 0.60-0.74). The peer had not taken
	// our break-in; its P that followed was its first answer (level 1), and fix 265 took it for "the missed answer's less one"
	// (level 4) at a receiver on level 1: the 71 repeats fix 276 stops. Told apart by the spectrum: a data packet at level 2 or
	// more has the far tones (k 3, 7, 10, 14: in every level 2-6 packet, two tones or more from the control-signal tones k 5
	// and 12) as strong as the control-signal tones, a control signal has nothing there (recorded: far / CS tones 1.0-1.5 in
	// SL3 packets, 0.08 in the answers); and the far tones must be within 6 dB of those of the packet we decoded just before
	// breaking in, so that noise alone is no packet. Only after a packet at level 2 or more (SL1 packets use the control
	// signal's tones). P3_BK_PK_OLD=1: every look that reads nothing counts as an unread answer, as before.
	double p3_bk_ref_far_ = -1;                                   // fix 277: far-tone power of the peer's packet before our break-in (-1: none)
	static constexpr int kP3FarTones[4] = {3, 7, 10, 14}, kP3CsTones[2] = {5, 12};
	// Mean power per tone over [from, to) of the P3 tones ks (480 + 120 k Hz), in 10 ms blocks mixed to each tone (a block's
	// response falls 28 dB 240 Hz off and 0.4 dB 15 Hz off: the peer's offset is not needed). From the receive ring.
	double p3_tone_power(int64_t from, int64_t to, const int *ks, int nk) const;
	// Fix 277: did the look at `exp` (our break-in's answer) find the peer's data packet?
	bool p3_bk_peer_packet(int64_t exp);
	bool greet_long_ = false;                                     // the greeting as an SL1 long packet (B1 answered with R)
	// Set-up step 12's A2, at `a2`: our answer sets the caller's level, then we receive.
	void take_setup_a2(int64_t a2);
	// Fix 235: an A2 whose header did not match. The caller sends A2 (a break-in) once it has
	// taken our greeting, and repeats it every 1.25 s cycle until it hears a letter to it, for its
	// whole set-up timeout (emulated firmware: our first A2 match made to fail, the repeat one
	// cycle later; the bench f232-2: the same burst read "cs - score 0.714 soft T 0.428" every
	// cycle for 46 s, the emulated A2 reading exactly so). Our next burst (greeting or B1 again,
	// 0.28 s after the A2's start) covers its data: we cannot hear while we send. So a look with
	// no letter but a burst there (score >= 0.6; nothing and noise read 0.36-0.52 on the bench)
	// costs one cycle of silence; the slot is then decoded as a break-in (on a worker in real
	// time: fix 213c's A1 decode held the Pi's audio loop 141 ms) and a good one is answered, in
	// time or at its repeat; otherwise the greeting goes again. Never two silent cycles in a row.
	// The carrier order keeps the cycle grid (fix 222).
	int64_t a2d_slot_ = -1, a2_quiet_at_ = -1;
	bool greet_sent_ = false;
	double look_score_ = 0;
	std::future<RxPacket> a2d_fut_;
	bool match_a2(int64_t exp, double &st);
	bool a2_partial_ = false;                       // fix 257: the last A2 look saw a late A2's first words
	int64_t a2_partial_at_ = -1, a2_late_at_ = -1;  // (where it began; the slot a2_decode reads)
	bool a2_quiet(int64_t exp);
	void a2_decode(int64_t exp);
	void send_greeting(int64_t slot);
	// The set-up letters choose the next sender's level (emulated firmware):
	// T or Q -> 5, S -> 3, P or R -> 1.
	static int letter_level(int cs) { return (cs == p2arq::CS_T || cs == p2arq::CS_Q) ? 5 : cs == p2arq::CS_S ? 3 : 1; }
	static int level_letter(int lv) { return lv >= 5 ? p2arq::CS_T : lv >= 3 ? p2arq::CS_S : p2arq::CS_P; }
	// The 3 characters a P3 break-in (B1, A2, changeover) carries: decoded and
	// delivered once the whole burst is in (it is recognised from its first
	// 24 words, 0.3 s after its start; the data ends 0.82 s after it).
	void p3_bk_rx(int64_t start, const char *what)
	{
		const int kind = what[0] == 'B' && what[1] == '1' ? 0 : what[0] == 'A' ? 1 : 2;
		schedule(start + samples(0.86), EV_BK_DATA, start, kind);
	}
	// Break-in quality (fix 42; item 13, 2026-11-21): how cleanly a break-in or the callee's A2 came
	// through decides the letter we answer it with, and so the new sender's level, as the reference
	// unit's answers do: T (SL5) on a clean one, S (SL3) on a noisy one, else the alternation letter
	// (SL1). Our measure, bk_error(): the mean phase error of the burst's 80 steps (24 pattern + 56
	// data, both carriers), in degrees off the nearest quadrant point after the common offset,
	// demodulated at the carrier timing the break-in decoded with (cc), plus kBkImbDeg degrees per dB
	// of level difference between the two carriers (a burst with one carrier weaker is answered lower
	// than its phase errors alone say; CCIR good: correlation 0.75). T below kBkErrT, S below kBkErrS.
	// Checked on the reference unit's own break-ins in emulator pair runs: white noise clean to 0 dB
	// SNR (180 bursts), CCIR good / moderate / poor at 15-30 dB (200), 7 real RMS break-ins.
	// The first version weighed each step by its pulses' amplitude against the burst's median, so a
	// carrier in a fade (the carriers are 840 Hz apart) counted as error, and found the timing again
	// from each carrier's first strong pulse, so a carrier that began in a fade was placed tens of
	// pulses late: under fading it answered S and P where the reference unit answers T. Without cc
	// the timing is found as before and only steps whose pulses are both above a quarter of their
	// carrier's median count.
	// Fix 305: to a Signum peer a break-in is answered T below kBkErrTSignum (P3_BK_ERR_T_SIGNUM overrides; 0: kBkErrT).
	static constexpr double kBkImbDeg = 0.185, kBkErrT = 1.94, kBkErrS = 19.3, kBkErrTSignum = 8.0;
	double bk_error(int64_t start, const double *cc = nullptr) const;
	void p3_bk_decode(int64_t start, int kind);
	// Our break-in burst: the callee's B1 carries the first characters of its
	// greeting, the caller's A2 and every changeover break-in the first ones
	// of our queued text (pending_used_, consumed when the break-in is
	// acknowledged). Built once and repeated unchanged until then.
	const uint8_t *my_bk(bool b1);
	int bk_spoil_n_ = 0;                            // test: P3_BK_SPOIL break-ins spoilt so far
	// Returns where the burst goes (pulse 0): `at`, or later for a late burst (fix 257, queue_psk).
	int64_t queue_words(int64_t at, const uint8_t *w, int n);
	// Fix 255: our A1 (a level-1 packet) carries the level-1 header of the P1 header toggle. The
	// callee checks A1's header against the header picked by the P1 header it expects next: the
	// toggle of our last P1 packet's header. That is 0xAA normally, so A1's fixed header; 0x55
	// after a speed-down of our set-up packet (fix 82), so the other one. With the fixed header
	// there the reference unit read our A1 as carrier-swapped and took nothing: it repeated its
	// P3-accept for many cycles.
	std::array<uint8_t, 82> setup_a1() const
	{
		std::array<uint8_t, 82> w;
		std::copy(p3::kSetupA1, p3::kSetupA1 + 82, w.begin());
		if (p1_hdr_ & 1) std::copy(p2::kHeader[1][1] + 1, p2::kHeader[1][1] + 9, w.begin() + 1);
		return w;
	}
	void start_p3_master(int64_t ref);
	void start_p3_slave(int64_t a1_slot)
	{
		p3_ = true; p3_first_tx_ = true; level_ = 1; long_ = false; psk_swap_ = false;
		master_ = false; state_ = ST_P3SETUP; misses_ = 0; p3_drift_reset();
		link_status(true, " (P3)");
		log("P3 link set up with " + remote_);
		schedule(a1_slot + samples(0.86), EV_P3, a1_slot, 10);
	}
	// The other side broke in (its burst starts at `start`; our last own burst
	// went out at my_start_): answer with the level letter, receive from now.
	// We become the sender (again): forget the previous sending turn's
	// pending requests. A stale after-S state (p3_up_fails_ >= 0) from an
	// earlier turn made us refuse KB5LZK's R (ack + long) after our next
	// break-in, for ever (30 m, 2026-10-15 18:58; fix 47).
	void new_send_turn();
	// We answered a break-in with `letter`: as after our S, the reference unit
	// as receiver answers the first good packet with Q, repeats T/S on
	// a failure, and after 2 failures sends P and expects one level
	// lower (SL4 after T, SL2 after S).
	// Without it our T's after the answer read as repeats and the sender
	// stayed at SL5 (KC0TPS, 30 m, 2026-10-15 18:47; fix 46).
	void arm_bk_answer(int letter);
	// Fix 83: we answered a break-in starting at `bk` with Q at `q_at`: the
	// breaker sends it again one cycle later. Drop the receive looks scheduled
	// for its first packet and look for the repeat instead.
	std::future<RxPacket> bkd_fut_;
	int64_t bkd_slot_ = -1, bk_q_at_ = -1;
	int bk_rxfail_n_ = 0;                           // test: P3_BK_RX_FAIL decodes failed so far
	void bk_wait_q(int64_t bk, int64_t q_at);
	void on_bk_again(int64_t exp);
	// Fix 270 (TODO ff, fifth on-air session u5-4 / u5-5): the peer repeats its break-in when it did not take our
	// answer. [measured, recordings] A peer break-in read weakly at the tracked timing (soft 0.64-0.69) put our
	// answer 921-926 ms after the burst's onset (the reference unit takes them at 937-943 ms) and our receive
	// lattice ~16 ms early. u5-5: the unit sent the same break-in (data 7a 69 78) again every cycle for ~10 s,
	// 6 of the copies readable at their own timing by the hard look, until it took one of our early answers;
	// u5-4: 2 repeats (data 2c 76 65; the second readable), then it took our third early answer and sent SL3
	// packets on the break-in's own lattice for 30 s, every one decodable offline at that timing, while our
	// looks, 15-20 ms early with a 2 ms search, read "hdr 0" every cycle and the link was lost. We never
	// noticed the repeats. Now, after taking a peer break-in and until a packet decodes, a failed data look
	// also looks for a break-in at the burst (the hard look: its own timing, untracked); one found within
	// kBkRepWin of where the repeat is due is the peer's break-in again: taken at its own timing (our answer
	// at its instant, the lattice re-anchored), its data not delivered a second time. The reference unit does
	// the same as the station taking a break-in: it answers each repeat of our break-in again (emulator:
	// T T P ...). P3_BK_REPEAT_OLD=1: as before (the repeats not looked for).
	static bool bk_rep_old() { static const bool old = SIGNUM_KNOB("P3_BK_REPEAT_OLD") != nullptr; return old; }
	static constexpr double kBkRepWin = 0.035;       // s: the repeat's start this far from where we expect it
	static constexpr int kBkRepMax = 40;            // re-takes after one break-in (the peer's own sender timeout ends it first)
	bool bk_rep_watch_ = false;                     // a peer break-in taken, no packet decoded since
	int64_t bk_rep_first_ = 0, bk_rep_at0_ = 0;     // where we took it, our answer to it (the caller's answer lattice)
	int bk_rep_n_ = 0;                              // re-takes since
	bool bk_rep_dedup_ = false;                     // the data of the break-in being re-taken was delivered already
	std::vector<uint8_t> bk_last_info_;             // the last break-in data delivered
	// A failed data look while bk_rep_watch_: is the burst the peer's break-in again? If so, re-take it.
	bool p3_bk_repeat(int64_t exp);
	void take_p3_bk(double start, int64_t at_override = -1, bool repeat = false);
	// Set-up steps. Caller: 0 = after A1 (expect B1), 1 = after CS T (expect
	// the callee's P3 packet), 2 = after A2 (expect CS T). Callee: 10 = A1
	// due, 11 = after B1 (expect CS T), 12 = after our P3 packet (expect A2).
	// Set-up step 1's first look (fix 79): just after the decode's launch.
	// 2026-12-07: the simulator (not real time) looks where the real-time decode is ready too,
	// as on_packet's first look (p2_station_call.cpp).
	double p3_su_look() const
	{
		return kP3Launch + 0.004;
	}
	void on_p3(int64_t ref, int step);
	// Fix 286: the caller's look for the callee's first P3 packet after `fails` failed looks: the timing
	// search's half-width in us (EV_P3_LAUNCH's arg). The looks sit on the lattice of the callee's B1 as
	// we matched it, and searched +-2 ms: a B1 whose start was misread was never re-acquired. Simulator,
	// polar flutter 25 dB (about 1 link in 100): the B1 start came out 14-20 ms early (measured against the
	// recordings: 14.4, 15.6, 19.8 ms in three stalled links, healthy links within +-0.5 ms; the cause,
	// one carrier's first pulses in a fade, is fix 286b in match_words); every packet the callee sent after
	// that, at every level, missed the search window (SL4 sync pinned at the window's edge, SL5 header
	// 0.1-0.2, while the same packets decode offline at the right slot) until the set-up timeout,
	// "connected, nothing delivered". Now each failed look widens the next one by 5 ms up to +-30 ms
	// (fix 219's coarse-then-fine search, the bench's largest slips), and a packet decoded there sets the
	// lattice (p3_slot). Receive-only: what we send and when is unchanged.
	int p3_su_search_us(int fails) const
	{
		if (fails < 1) return 2000;
		// Fix 286c: only every other look is wide; the rest stay +-2 ms on the matched lattice, where a
		// B1 timed right puts the packet. With every look wide (fix 286 as first merged) the sync of a faded
		// packet could be taken whole symbols off (SL2-SL5 sync wandering +-10..30 ms in two stalled links,
		// inferred, not proven, to have cost them). Simulator, polar flutter 25 dB, 2026-12-13, natural
		// links: old code 4 stalls in 263, every look wide 5 in 263, every other look 0 in 100 (no
		// significant difference yet); B1 forced 15 ms early: 12/12, 1/12, 2/12 stalled.
		// P3_SU_WIDE_ALL=1: every look wide (as first merged).
		static const bool all = SIGNUM_KNOB("P3_SU_WIDE_ALL") && std::atoi(SIGNUM_KNOB("P3_SU_WIDE_ALL")) != 0;
		if (!all && !(fails & 1)) return 2000;
		return std::min(kP3SearchMaxUs, 2000 + 5000 * fails);
	}

	// ---- receiving ---------------------------------------------------------
	// Received data field -> text. `status` = the packet's plain status byte
	// (bits 2-4 = data type, P2/P3 specs: 0 ASCII, 1 Huffman, 2 Huffman
	// with upper/lower case swapped, 4-7 PMC German/English normal/swapped;
	// the Huffman table is P1's); -1 = ASCII (break-ins).
	// Fix 172: a packet whose acknowledgement the sender missed, sent again repacked at another
	// level. The sender then starts again from that packet's first character: its first packet
	// at the new level (the same counter) holds a prefix of the text we already have (to a lower
	// level) or that text and more (to a higher one), and the next packets go on from there. Fix
	// 84 caught this only when the packed bytes began alike; with another data type (Huffman
	// after PMC) the text was delivered twice (emulator: our answers 8 ms early, the sender
	// stepped from L3 to L2 and resent 55 characters). Now the decoded text is compared: a
	// same-counter packet at another level whose text and the last packet's are one a prefix of
	// the other (4 characters at least) starts a resend, and every following character that
	// matches what the last packet carried is dropped, until one differs or that text is used
	// up.
	bool repack_cand_ = false;
	std::string last_dec_, resend_;
	void dedup_repack(std::string &dec);
	// Fix 203: the first packet of such a resend at another level, taken by fix 84 for the last
	// packet (same counter, its first bytes alike: not new) and so never shown to the check above:
	// the resend was not noticed and the next packets, which carry on from it, printed again what
	// we had (real reference unit, rb2-5: L2 "dia delta alph" printed, its acknowledgement lost, our T; the
	// L1 resend "dia d" taken as a repeat, then "elta " and "alph" printed twice). Now its text goes
	// through the check (only when it agrees with the last packet's, so a coincidence of bytes
	// prints nothing): the resend starts there, and text beyond what we have (a resend at a higher
	// level) is delivered.
	void repack_seen(const uint8_t *info, int nbytes, int status, int lvkey);
	// Fix 297 (2026-12-23, receive only): P3 too. A sender that missed our acknowledgement and is then
	// stepped down by our T re-sends that packet's start at the lower level (same counter: p3_fresh calls it
	// a repeat, right) and goes on from where that smaller packet ends; what we had already taken beyond it
	// was delivered a second time (simulator, det links: 3 of 105 links at 0-6 dB, text repeated after the
	// gap). P2 has dropped it since fix 172; P3 never called repack_seen. Default on since the A/B of 2026-12-23 (P3_REPACK_DEDUP=0: off).
	// Fix 301 (2026-12-23, receive only; default on since the A/B of 2026-12-23, P3_CNT_CHECK=0: off): the sender moves its packet
	// counter on by one only when it has read our acknowledgement, so after counter c the next packet carries
	// c (a repeat) or c+1. Anything else is a decode that passed its CRC by chance: simulator, det link,
	// residential 12 dB: a long SL3 packet read with status 211 (sent 57: QRT bit, counter 3 after 0) was
	// acknowledged and not delivered, 532 characters lost. P1 has had this check (P1Station); now taken as
	// a failed packet (asked again).
	// Fix 303 (2026-12-25, receive only): not while a switch of packet length we asked for (R) is pending. The
	// reference unit's first packet of the other length does not carry c or c+1: short counter 2, our R, then its
	// long packets 1, 2, 3, 0, 1, the first one the continuation of the short one's text [bb-emu: the emulated
	// unit calling us with 9 KB queued, tests/emu_binary_rx_test.py, 2026-12-25]. Fix 301 took every one of those
	// long packets for a false decode: on a clean channel the link stepped down from SL6 and never delivered again.
	static bool p3_cnt_check() { static const bool v = [] { const char *e = SIGNUM_KNOB("P3_CNT_CHECK"); return !e || std::atoi(e) != 0; }(); return v; }
	bool p3_cnt_plausible(int cnt) const { return !p3_cnt_check() || last_rx_counter_ < 0 || p3_r_pending_ || cnt == last_rx_counter_ || cnt == ((last_rx_counter_ + 1) & 3); }
	static bool p3_repack_dedup() { static const bool v = [] { const char *e = SIGNUM_KNOB("P3_REPACK_DEDUP"); return !e || std::atoi(e) != 0; }(); return v; }
	void deliver(const std::vector<uint8_t> &info, int nbytes, int status = -1) { deliver(info.data(), nbytes, status); }
	void deliver(const uint8_t *info, int nbytes, int status = -1);
	// Mean power of the received samples in [a, b) (absolute sample times).
	// The peer's frequency offset from its P1 FSK (call, set-up packet,
	// CS replies), Hz as we hear it: the shift of the tone pair that holds the
	// most energy, +-90 Hz (Hann window, coarse 2 Hz then 0.25 Hz). PSK alone
	// measures the offset only modulo a quarter turn per step (data headers,
	// 25 Hz) or half a turn (control signals, 50 Hz), and the AFC took the
	// alias nearest 0 at link start: links beyond +-25 Hz failed, the P3 callee
	// read the caller's S as R from 30 Hz (emulated firmware; the firmware
	// links with itself at 60 Hz). The FSK tones, 200 Hz apart, are not
	// ambiguous. Returns false when the spectrum has no clear peak.
	bool fsk_offset_hz(int64_t a, int64_t b, double &hz) const;
	double fsk_afc_sum_ = 0, fsk_afc_w_ = 0;
	void fsk_afc_reset() { afc_ = 0; fsk_afc_sum_ = fsk_afc_w_ = 0; fsk_afc_n_ = 0; tx_df_ = 0; p1_df_ = 0; tx_est_ = 0; tx_est_n_ = 0; tx_est_out_ = 0; }
	int fsk_afc_n_ = 0;                              // fix 207: measurements in fsk_afc_sum_
	int p1_trk_n_ = 0; double p1_trk_sum_ = 0, p1_trk_lo_ = 1e9, p1_trk_hi_ = -1e9;   // fix 207: clear replies to our call / set-up (samples after our first bit)
	// Fix 185: the offset the P1 FSK of the set-up is read at (bit_soft, p1_tone_snr_db), Hz as we
	// hear the peer: the grid point the call or reply was found at, then the FSK measurement.
	double p1_df_ = 0;
	// Fix 145: our transmit moved by the peer's offset as measured from its P1 FSK, so that it
	// hears us on its own frequency. The reference unit as sender moves its own transmit to cancel
	// the offset it hears on our control signals, and from 50 Hz on 100 Bd DPSK moves the wrong
	// way (60 Hz taken as -40, the alias): 310 characters in 100 s at 50-70 Hz
	// against 4,389 at 0 Hz; with the offset only on what we hear, 4,389 [bb-ext, emulator].
	// Station pairs stay consistent: the callee measures the call (sent unshifted) and shifts
	// what it sends from then on, its P1 replies too, so the caller measures ~0 from them.
	double tx_df_ = 0;                               // Hz added to everything we send (P2/P3 station bursts)
	// Only where the reference unit's own correction fails (from 50 Hz; 40 Hz still works without):
	// on the RF bench (radios 13.75 Hz apart) the real reference unit, hearing our shifted signal, kept
	// moving its own transmit ~1 Hz a cycle through 0 and beyond until the link timed out (its
	// view of us is not the mirror of ours there: an asymmetric channel). P2_TX_AFC_MIN_HZ.
	static double tx_afc_min() { static const double v = SIGNUM_KNOB("P2_TX_AFC_MIN_HZ") ? std::atof(SIGNUM_KNOB("P2_TX_AFC_MIN_HZ")) : 40.0; return v; }
	// Fix 223: as CALLER, our transmit follows the callee below 40 Hz too, as the reference unit's own
	// caller does: as the link's caller it moves its transmit toward the callee a little each cycle,
	// as callee it never moves its transmit in the link. Emulator run, the radios 15 Hz apart in one
	// direction (2026-11-12): the reference unit as caller moved its transmit whether it sent or
	// received, ~0.44 Hz a cycle at first, 10 Hz of the 15 in ~60 s; as callee its transmit stayed.
	// So the callee's frequency is the link's reference and the caller follows it.
	// We do the same, only at once: the shift is the callee's offset as we measure it (the set-up's FSK,
	// then every AFC update from its control signals and packets, averaged), clamped to +-50 Hz, and a
	// burst keeps the shift it started with. As callee we keep our transmit where it is: a reference unit caller
	// moves its own, and two stations both moving their transmit to each other drift together on a
	// radio pair that is not symmetric (fix 145's bench run: through 0 and beyond, link lost).
	static constexpr double kTxFollowMaxHz = 50.0;
	double tx_est_ = 0;                              // the peer's offset as we hear it, averaged (Hz)
	int tx_est_n_ = 0, tx_est_out_ = 0;
	void tx_est_feed(double hz, const char *what);
	// Fix 246: the follow moves our transmit a step a cycle toward the target instead of to the
	// measured offset at once (fix 223's jump), as the reference unit's caller moves its own tones:
	// gradually, over many cycles. P2 and P3 links only. The step (track_step_hz): none within the
	// dead band (P3 1.5 Hz, P2 6 Hz), else a share of the error (P3 5 %, P2 2.5 %), at least 0.15 Hz,
	// at most 3 Hz. Our error is the callee's offset as we measure it (tx_est_, clamped to +-50 Hz)
	// less the shift we send now. The set-up's FSK still seeds the shift at once (fsk_afc_add, as
	// fix 223), and fix 145's rule from 40 Hz still jumps.
	// A frequency step (0.3.4's re-acquire) then moves our transmit over several cycles, so the
	// callee, whose receive shift has just been re-measured, follows a drift instead of a second step.
	static double track_step_hz(double err_hz, bool p3);
	int64_t tx_step_at_ = -(int64_t(1) << 40);       // fix 246: the last step (one a cycle)
	// Is the follow (not fix 145's rule, not the callee's 0) what tx_target() returns now?
	bool tx_target_follows() const
	{
		if (!master_ || tx_est_n_ == 0) return false;
		const double fsk = fsk_afc_w_ > 0 ? fsk_afc_sum_ / fsk_afc_w_ : 0.0;
		return std::fabs(fsk) < tx_afc_min();
	}
	// The shift for the next burst we start, chosen as it starts (fix 223) and moved a step a cycle
	// toward tx_target() while that is the follow (fix 246).
	void tx_shift_choose();
	// The shift the peer hears us moved by now (the 217b gate): fix 223 counted the target.
	double tx_shift_now() const { return tx_df_; }
	// The shift for the next burst we start (Hz, added to our tones).
	double tx_target() const;
	// One FSK measurement over [a, b): the AFC starts from the duration-weighted mean.
	void fsk_afc_add(int64_t a, int64_t b, const char *what);
	double window_power(int64_t a, int64_t b) const
	{
		double e = 0; int64_t n = 0;
		for (int64_t t = std::max<int64_t>(0, a); t < b && t < n_; t++) { if (n_ - t >= kRing - 1) continue; const double x = raw_[size_t(t % kRing)]; e += x * x; n++; }
		return n ? e / double(n) : 0.0;
	}
	// P2 callee before the first good packet: the slot at `exp` held a burst
	// still on at +0.86 s, the caller's P1 set-up packet again (its P2-accept
	// lost)? Decoded once it is in (+0.955 s); then P2-accept again and the PSK
	// phase from it; else this cycle goes unanswered (the caller repeats).
	void on_p1_again(int64_t exp);
	// Fix 218: P2 callee, no good packet yet in the slot at `exp` (the caller's PSK packet start):
	// P2-accept again at the reply time of the set-up packet the slot would hold (its first bit
	// 13.5 ms before the slot), as the reference unit does (reference-unit pairs, replies cut,
	// 2026-11-11), and look at the next slot.
	void p2_accept_again(int64_t exp, const char *why)
	{
		log(std::string("P2: ") + why + ": P2-accept again");
		queue_accept(exp - samples(0.0135) + samples(kP1Reply - cfg_.rt_latency_s + test_call_answer_s()), p2arq::kP2Accept);
		const int64_t next = exp + samples(cyc_s());
		schedule(next + samples(0.86), EV_PACKET, next);
	}
	void enter_psk_irs(int64_t expected_start);
	// IRS: reply to the packet that started at `start` (CS or break-in).
	// Fix 84: new or repeat. The status counter alone failed after the sender
	// stepped down: emulator, noise 3500 on our receiver, a good SL4 packet
	// (counter 2) acknowledged, failures, our T down to SL1; the sender's SL1
	// packet carried new data with counter 2 again, we took it for a repeat
	// and answered T to it 101 times. Same counter at the same level (long counts as
	// its own level): a repeat. Same counter at another level: new unless its
	// data starts as the last packet we took (the sender re-sending, at the
	// lower level, a packet whose acknowledgement it missed).
	int p3_last_lv_ = -1;
	std::vector<uint8_t> p3_last_data_;
	bool p3_fresh(int cnt, int lv, const uint8_t *d, int n) const
	{
		if (cnt != last_rx_counter_) return true;
		if (lv == p3_last_lv_ || p3_last_lv_ < 0) return false;
		const int m = std::min({n, int(p3_last_data_.size()), 8});
		return m > 0 && std::memcmp(d, p3_last_data_.data(), size_t(m)) != 0;
	}
	void p3_note_rx(int lv, const uint8_t *d, int n) { p3_last_lv_ = lv; p3_last_data_.assign(d, d + std::min(n, 8)); }
	// ---- P3 long packets as receiver (2026-10-17) ----------------------------
	bool p3_rx_long_ = false, p3_r_pending_ = false;
	typedef std::vector<std::array<std::complex<double>, 18>> P3LongZ;         // a long packet's pulses per tone (wide levels)
	struct P3Long { bool ok = false; int level = 0; std::vector<uint8_t> data; uint8_t status = 0; double perr = -1;   // perr: fix 229
		double bias = 0;                                                         // fix 241: the common phase step removed (1/16 turn)
		int mq_level = 0, marq = 0; std::vector<std::complex<double>> d0, d1;   // memory ARQ (long): this copy's products, both maps
		int vfb = 0; bool vfb_skipped = false;                                    // fix 340: decoded by the second detection's round n; a round left out for time
		P3LongZ zf; double b0 = 0, b1 = 0; };                                     // fix 341: this copy's pulses and the phase step taken off each map
	static double long_hdr_score(int lv, const std::vector<std::complex<double>> &d);
	// Memory ARQ for long packets (2026-10-18, as fix 86 for short ones): the
	// per-word differential products z_p conj(z_(p-1)) of failed copies at the
	// expected level, for both carrier maps; on the next failure they are summed
	// with the new copy's (the map alternates with every transmission) and the
	// sum decoded; the expected counter must match. P3_NO_MARQ turns it off.
	struct MqLong { int level; std::vector<std::complex<double>> d0, d1; P3LongZ zf; double b0 = 0, b1 = 0; };   // zf, b0, b1: fix 341
	std::vector<MqLong> mql_;
	static constexpr size_t kMqlMax = 4;   // stored copies (with the newest: 5; SL3 at noise 2500 needed 4-5 offline)
	std::future<P3Long> p3l_fut_;
	int64_t p3l_slot_ = -1;
	static constexpr double kP3LongIn = 3.325;       // a long packet's last pulse is in (330 pulses from slot + 0.8 T)
	// Fix 219: P3 receive follows a drifting sample clock. On the bench Pi the sound card's capture
	// now and then runs ~1,000-2,500 ppm slow for 10-30 s (f216b-1: 18 ms in 15 s; sb208b-16: 11 ms in
	// 5 s): the sender's packets then come up to ~3 ms per cycle earlier on our clock. Our next look sat
	// at the last decoded slot + one cycle, searched +-1.5 ms after a decode and +-2 ms after a failure:
	// a drift past that lost every packet from then on (f216b-1: SL5 decodes failed from 88 s, the
	// next one, SL1 at -15.3 ms, 30 s later). This is receive
	// side only: where we look. Our answers stay on the slot we decode (reply_as_irs(p3_slot(r))),
	// so they keep their place against the sender's packet whatever our clock did; an audio loop
	// that holds its round trip (fix 219) keeps them there on the air.
	//  - Drift: from the slot errors of decoded packets (per cycle: error / cycles since the last
	//    decode). Two decodes in a row 1 ms or more off the same way, or one 3 ms or more off after
	//    a miss, start it; then each decode moves it by half its error per cycle (at most 4 ms per
	//    cycle); it ends once it is under 0.3 ms with three decodes in a row within 0.5 ms. While on,
	//    the next look is one cycle plus the drift on, and searched +-2 ms after a decode as well.
	//  - While the audio layer reports our round trip moving (note_audio_slip, within 30 s; the slip
	//    itself, and the moment it hides packets, look like noise from here), the search after
	//    failures widens: +-2 ms after one (as before), then 5 ms more per further
	//    miss (faster than the fastest slip seen, ~3 ms per cycle), at most +-30 ms (the largest slips
	//    seen, 24-28 ms); beyond +-4 ms the sync searches step coarser, then refine (about the same work).
	//    From two misses on, the level last decoded is tried as well (p3_levels_now).
	// (Tested with a slip test channel.)
	double p3_drift_ = 0, p3_drift_prev_ = 0;        // samples per cycle; the last per-cycle error
	bool p3_drift_on_ = false; int p3_drift_quiet_ = 0;
	static constexpr int kP3SearchMaxUs = 30000;     // the bench's largest slips: 24-28 ms (rb9-2, sb208b-16)
	static constexpr double kSlipHintS = 30.0;       // how long the audio layer's word (note_audio_slip) counts
	int64_t slip_hint_n_ = -1;
	void p3_drift_reset() { p3_drift_ = 0; p3_drift_prev_ = 0; p3_drift_on_ = false; p3_drift_quiet_ = 0; }
	int64_t p3_drift_step() const { return p3_drift_on_ ? int64_t(std::llround(p3_drift_)) : 0; }
	int p3_search_us(bool ok) const;
	void p3_drift_note(double err, int cycles);
	// The looks for the packet starting at `next`: long, short, or both while
	// a switch to long is pending (the sender may not take our R).
	void schedule_p3_rx(int64_t next, bool ok);
	// The link watchdog (2026-11-16). Every P2/P3 link state goes on by events it schedules for itself
	// (a look at the next packet, the read of our packet's answer, a break-in's answer). A path that
	// returns without scheduling the next one leaves the station silent for good: no answer, no
	// failure counted, so no timeout either (the P3 receiver after a failed packet at the switch back
	// to short packets did exactly that: bench runs cv-1 and cv-4). The reference unit's receiver
	// answers every cycle and drops the link after MAXErr cycles with nothing heard. So: a link up
	// with no such event pending and nothing to send for longer than a cycle (+0.5 s) is stalled.
	//  - P3 receiver: the looks are made again at the next slot on the sender's grid (one short cycle
	//    on from the last slot scheduled), the cycles lost counted as failed packets; the looks then
	//    answer (repeat requests) and count as usual.
	//  - Any other state: one failed cycle counted per cycle stalled, so the link ends by the timeout
	//    (MAXErr cycles, as the reference unit).
	// Logged ("link stalled"); it should never fire. P2_WATCHDOG_OFF=1: none of this.
	int64_t watch_since_ = -1, watch_p3_next_ = -1;
	int watch_fires_ = 0;
	void link_watch();
	void drop_long_looks(int64_t slot)
	{
		events_.erase(std::remove_if(events_.begin(), events_.end(), [&](const Event &e) {
			return e.ref == slot && (e.type == EV_P3L_LAUNCH || e.type == EV_P3L_SYNC || e.type == EV_P3L_PRE || (e.type == EV_PACKET && (e.arg & 1)));
		}), events_.end());
	}
	// SL2-6: sync on the first 12 pulses (the same layout as a short packet,
	// no per-level offset for long packets), then the long layout and
	// long_decode; SL1: the P2 level-1 long packet.
	// Products of one long copy (layout_long word order) for map false (d0)
	// and, if `both`, map true (d1). Wide levels: one demodulation serves
	// both maps; narrow ones demodulate per map.
	static void long_products(int lv, const std::vector<float> &x, double fs, double t, bool both, bool first_odd,
	                          std::vector<std::complex<double>> &d0, std::vector<std::complex<double>> &d1, P3LongZ *zf_out = nullptr);
	// Fix 236: long_products for a wide level from a plan made early (the same demodulation, both maps).
	static void long_products_planned(const p3::FlatPlan &P, const std::vector<float> &x,
	                                  std::vector<std::complex<double>> &d0, std::vector<std::complex<double>> &d1, p3::FlatProgress *prog = nullptr, P3LongZ *zf_out = nullptr);
	// A long packet from summed products: phase steps, each word's soft bits
	// weighted by its product's magnitude (normalised; 2026-10-18).
	static p3::LongRx long_decode_d(int lv, const std::vector<std::complex<double>> &d);
	// Fix 229: a long packet's quality from its carriers' phase steps alone: the rms distance of each data
	// word's step from the nearest point (SL2/3: 2 and 10, SL4-6: 2, 6, 10, 14, in 1/16 turns), header
	// words skipped. 0 = perfect.
	static double long_phase_err(int lv, const std::vector<std::complex<double>> &d);
	// Fix 241: a long packet's common phase step. Short packets have always had theirs removed (the
	// header's bias, finish_at: the receive shift's residual, b / (16 T) Hz); long ones never did, so
	// a shift that went stale during long packets rotated every step: on the bench (batch lrt,
	// 2026-11-14) the long SL4 phase-error reading grew packet by packet over the link, 0.74 -> 1.22,
	// the same in two runs 40 minutes apart (the far radio drifting while it sends long packets
	// [inf]; nothing updated the shift on long packets), and stayed above the S limit (0.77), so the
	// link never left long SL4. The bias is the circular mean of the steps raised to the
	// constellation's order (SL2/3: 2 points, SL4-6: 4; header words left out, as long_phase_err),
	// weighted by magnitude, and each product is rotated by it before the decode, the memory ARQ
	// store and the phase-error reading.
	static double long_debias(int lv, std::vector<std::complex<double>> &d);
	// Fix 236: the long decode per level. `pre`: the level's timing searched early (on the packet's first
	// 0.36 s, EV_P3L_SYNC) and, for the wide levels, the plan of the long demodulation made with it; null:
	// searched here, as before. Narrow levels (SL2) demodulate the sync's map first and the other map only
	// when memory ARQ needs it (before: both, always, for the expected level; the same products).
	// prog: the demodulation's right-hand side and forward substitution made while the packet arrived
	// (advance_p3_long), finished at the decode; the same operations, so the same products.
	struct P3LProg { std::mutex m; p3::FlatProgress g; };
	struct P3LSync { p3::LvSync s; std::shared_ptr<const p3::FlatPlan> plan; std::shared_ptr<P3LProg> prog; };
	P3Long decode_p3_long_lv(int64_t slot, const std::vector<float> &x, int64_t a, int lv, const Snap &sp,
	                         int mq_lv, int mq_cnt, const std::vector<MqLong> *mq_store, const P3LSync *pre,
	                         const std::chrono::steady_clock::time_point *vfb_until = nullptr);   // fix 340: no round of the second detection started later than this (null: no limit)
	// The levels in order, as one decode tried them in turn: the first that decodes; memory ARQ products
	// from the level that made them (the expected level, first).
	static P3Long p3_long_pick(std::vector<P3Long> &rs);
	// Fix 236: the long receive budget. A long packet's last pulse is in at slot + 3.325 s and our answer
	// is due ~3.379 s: ~50 ms, where the decode took a timing search (+-3 ms: 50-110 ms per level on the
	// build VM, single core) and a demodulation plan (30-57 ms) before the demodulation and the Viterbi
	// (5-20 ms + 1-8 ms), and a second level only after the first failed. Now the search and the plan run
	// at slot + 0.30 s (both need only the first 12 pulses and the window's length), one task per level,
	// and at slot + 3.325 s the levels decode in parallel, the first in order taken: the same decode.
	struct P3LEarly { int64_t slot = -1; double df = 0; std::vector<std::pair<int, std::shared_future<P3LSync>>> f; std::vector<std::pair<int, std::shared_ptr<P3LProg>>> prog; };
	P3LEarly p3l_early_;
	std::vector<int> p3_long_levels(int64_t slot, bool *trimmed = nullptr) const;
	void launch_p3_long_sync(int64_t slot);
	// The long demodulation in pieces while the packet arrives (wide levels, with the early plan): at
	// slot + kP3LPre[i], the right-hand side of every pulse already in and the forward substitution as
	// far as it goes, so at the deadline only the last pulses, the back substitution and the Viterbi are
	// left (on the Raspberry Pi 4 the long SL6 demodulation was 21 ms of a 48 ms decode, 13 of it the
	// right-hand side). The same operations, so the same products (p3::demod_flat_advance). The audio up to now, the same window start, the same receive shift as the
	// early search (else nothing is used); the last 64 samples left out (the receive shift's filter,
	// 63 taps either side, reads past them). P3_LONG_PRE_OFF=1: as before (all at the deadline).
	// (not at 0.80-0.95 s: the packet's short look, kP3Launch, decodes then)
	static constexpr double kP3LPre[6] = {1.0, 1.5, 2.0, 2.5, 2.95, 3.2};
	static bool p3_long_pre_off() { static const bool v = SIGNUM_KNOB("P3_LONG_PRE_OFF") != nullptr; return v; }
	void advance_p3_long(int64_t slot);
	void launch_p3_long(int64_t slot);
	// Fix 236: the long-packet decode budget (real time). A long decode that is late, or done with less
	// than kThinMs to spare, sends us back to short packets (R) and we ask for long ones again only after
	// a hold: 120 s, doubled for each hold of the link (at most 8x). The level is not capped for it (the
	// short decodes are what the level cap is for; before, a late long decode capped the level).
	int64_t p3l_hold_ = 0;                           // no long requests before this sample
	int p3l_holds_ = 0;                              // holds this link
	bool p3_long_budget_ok() const { return !cfg_.realtime || n_ >= p3l_hold_; }
	void p3_long_hold(const std::string &why)
	{
		if (!cfg_.backoff) return;
		const double h = kCapHoldS * double(1 << std::min(3, p3l_holds_++));
		p3l_hold_ = n_ + samples(h);
		log("P3: long-packet budget: " + why + ", short packets only for " + std::to_string(int(h)) + " s at least");
	}
	// Fix 241: long packets as receiver in real time, adaptive (owner, 2026-11-13: "if the cpu cannot do
	// sl6, I'd like for it to automatically be disabled, but otherwise used"). Replaces fix 217b's gate
	// (no long packets in real time unless P3_LONG_RT=1) and, by default, fix 236's timed hold.
	// A ceiling: we ask for long packets (R) only at a level at or below it. Every long decode is
	// measured against its answer deadline (fix 236's margin): a late one at SLn lowers the ceiling to
	// n - 1, one done with less than kThinMs to spare to n (the next level's decode is longer: it
	// would be late). Above the ceiling we ask for short packets (R) and climb on them; at the ceiling
	// a speed-up due goes the same way (R first, then S on short packets: short SL n+1 carries more
	// than long SL n), and R is not asked again at or above the ceiling until the link falls below it,
	// so nothing flaps. The ceiling belongs to the computer, not the link: it is kept from link to
	// link, so a slow computer pays one repeated long packet per level it cannot do, once. It is
	// raised by one level at a link's start only when the last link decoded at least p3l_need_ long
	// packets at the ceiling, all with at least 2 x kThinMs to spare; a raise that fails again doubles
	// that count. No start-up probe: an idle computer's timing says little about the same computer
	// with the audio, the GUI and the other decodes running, and the real decodes are measured anyway.
	// cfg_.p3_request_long false: no long packets at all (the user's "off").
	// P3_LONG_RT=0: never in real time (fix 217b); P3_LONG_RT=1: always, with fix 236's hold (no
	// ceiling); unset: adaptive. Lockstep runs (no deadline) are not affected.
	static int p3_long_rt_env() { static const int v = SIGNUM_KNOB("P3_LONG_RT") ? (std::atoi(SIGNUM_KNOB("P3_LONG_RT")) > 0 ? 1 : 0) : -1; return v; }
	bool p3_long_adaptive() const { return cfg_.realtime && p3_long_rt_env() < 0; }
	int p3l_ceil_ = 6;                               // the highest level we ask long packets at (0: none); kept between links
	int p3l_need_ = 10;                              // long decodes at the ceiling, all with room, that let it rise at the next link
	int p3l_room_n_ = 0;                             // this link: long decodes at the ceiling with >= 2 kThinMs to spare
	bool p3l_room_bad_ = false;                      // this link: one at the ceiling had less
	bool p3l_raised_ = false;                        // the ceiling was raised at this link's start
	bool p3l_up_ = false;                            // this link: left long packets at the ceiling to climb on short ones
	void p3_long_lower(int lv, const std::string &why);
	void p3_long_measured(int lv, double ms);
	void p3_long_link_start();
	void on_p3_long(int64_t exp);
	// Fix 168: the leading carrier of our answer (P2 receiver). Each station's
	// bursts alternate the leading carrier every cycle; the called station's
	// control signal leads with the same carrier as the packet it answers, the
	// caller's with the other one, and a control signal in the other order is
	// refused like a missing one: a sender hearing only that repeats its packet
	// until it times out [bb-emu: the capture generator (a),
	// (b)]; the firmware toggles both orders once per cycle.
	// Our toggle per burst keeps that only while we send exactly one burst
	// per cycle; any cycle with none or two would leave every later answer
	// refused. So each decoded packet sets the order of the answer from its own
	// order and our role.
	// P2_TEST_TONE_SLIP=T: test hook, from T s on our answers in the wrong order.
	// Fix 171: our answers' timing hunted when the sender stops reading them. The emulated
	// firmware reads our answers (as callee) only within about +-5 ms of where it expects them,
	// and near the edge it reads some letters and not others: 8 ms late it reads P and almost
	// never Q, 8 ms early the reverse; then it repeats one packet while we hold it [bb-emu]: the real reference unit's P2 receive stalls look
	// the same (only P read). A packet we already hold, decoded 6 times in a row, moves our answer
	// time through 0, -4, +4, -8, +8, -12, +12 ms, 2 cycles each, our letter alternating every
	// cycle meanwhile (each offset gets both letters: near the edge only one of them is read),
	// until a new packet comes; the offset then stays. P2 receiver only. P2_NO_HUNT=1: off.
	//
	// Fix 205: why the sender stops reading our answers, and the hunt re-centred. The reference unit as
	// P2 sender reads our control signals in a window set at the link's start by our P1 answer to its
	// call, which then follows our answers only slowly. Our answer counts only within about +-5 ms of
	// the window's centre; beyond either edge it reads late P mostly and Q hardly ever
	// (the real reference unit's stall: only P read), and the window then drifts
	// further AWAY from us, so the link stays dead until it times out [bb-emu: the real
	// reference unit's radio-2 recordings of the clean bench's t723-t725 replayed into the emulated
	// firmware; in a live link our P1 answer 6 ms early, P2_NO_HUNT=1: 268 characters].
	// Fix 171's hunt finds the zone again in every such case on the reference unit (reworked by fix 208, below).
	// Test hooks: P2_TEST_CALL_ANSWER_MS=X (our P1 answers as callee
	// X ms later: the sender's window X ms later), P2_TEST_CS_SHIFT="T:X[,T:X]" (from T s
	// on our P2 answers X ms later).
	double hunt_s_ = 0, hunt_base_ = 0; int hunt_i_ = 0, deaf_ = 0;
	static constexpr int kHuntEach = 2;
	// Fix 208: our P2 answers as callee on the time reference of our P1 answer to the call, which is
	// what placed the sender's window: the reply instant less rt_latency_s, as every other callee answer
	// (P1: kP1Reply - rt_latency_s; P3: kP3CalleeReply - rt_latency_s), instead of plus reply_adjust_s.
	// With The self-timing (rt_latency = round trip - 65 ms, reply_adjust = 68 ms - round trip)
	// the two differ by a constant 3 ms: our P2 answers sat 3 ms later against the window than our P1
	// answer had placed it, and on the reference unit (both 0) they are centred (live links, hunt off: clean
	// from -4 to +4 ms, not at +-5). Bench, fix 205/206 builds, 16 P2 receive runs without
	// hooks, the real reference unit's radio-2 audio replayed into the firmware (a bench tool): our answers
	// sat 3.0-5.0 ms late of the window's centre (median 4.0; one 6.5), in 13 of 16 runs with clean reads
	// only 0-1 ms further late; the zone is 8-10 ms wide. In our own output (P2_RXLOG,
	// a bench tool) our P1 answer against the lattice of our P2 answers varied only 83.0-84.1 ms
	// between those runs (the reference unit: 87.1): the 3 ms constant and ~0.7 ms more, and no run-to-run
	// scatter worth carrying over from the call's timing. So: the 3 ms are removed here, and kP2CsBias
	// puts the answers 2 ms earlier still: the bench at ~-1 ms of the centre (-2..0 over those runs),
	// the reference unit at -2 ms; the zone holds +-4.5 ms. Callee break-ins kept their old place (the reply lattice -
	// 2.5 ms; moved by fix 215, bk_rel_s). P2_CS_BIAS_MS=X: the bias X ms instead.
	static constexpr double kP2CsBias = -0.002;
	double cs_ref_s() const;
	// The instant of our P2 control signal answering the burst that started at rx_start (callee: on the
	// P1 answer's reference; caller, P3: the reply lattice).
	int64_t cs_at(int64_t rx_start, bool after_long) const { return reply_at(rx_start, after_long) + samples(cs_ref_s()); }
	// When the decode for that answer must be in (3 ms before it goes out); the hunted offset and the
	// test shift included (fix 208).
	int64_t cs_deadline(int64_t rx_start, bool after_long) const
	{
		if (p3_) return reply_at(rx_start, after_long) - samples(0.003);
		return cs_at(rx_start, after_long) + samples(hunt_s_) + test_cs_shift() - samples(0.003);
	}
	// Fix 208, the hunt (fix 171) reworked:
	// - Sooner when the stall comes out of a clean link: 4 repeats of a packet we hold start it when, before
	//   that run, our last 8 decodes all succeeded and at most one of our 16 answers before it went to a
	//   repeat; else 8 (fix 171: 6 always). A window stall starts abruptly and lasts; a sender that misses
	//   our letters in noise repeats now and then first (emulator, --tx-noise 12000 with our decodes
	//   clean: runs of 4 came often, and every hunt there cost characters). P2_HUNT_AFTER=N,
	//   P2_HUNT_AFTER_NOISY=N.
	// - Toward the likely side first. The letter the sender must read to move on is the one we
	//   acknowledged the held packet with. Late it reads only P (Q mostly not),
	//   so it stalls with Q due; early the reference firmware reads Q and not P, the real reference unit's
	//   recordings read neither. Q due: early first (-4, +4, -8, +8, -12, +12); P due: late first.
	//   Fix 208b: early first always (sb208-14: P due, late first, wrong); late first only with P due
	//   after p2_up_result has seen us early (requests not taken).
	// - (Fix 208b: three, see hunt_keep.) Two new packets in a row at an offset end the hunt, and that offset becomes the base the next
	//   hunt starts from; one new packet and then the same packet again: on to the next offset. Inside
	//   the zone the sender's window slowly follows our answers, so an offset that works gets
	//   centred by it.
	// - Every offset tried and none kept: back to the base, and the next hunt only after twice the
	//   repeats (up to 4x, reset by 24 new packets). Fix 171 went round its list for ever and kept an
	//   offset after a single new packet "on probation": with the sender missing our letters in noise
	//   alone (emulator, --tx-noise 12000, our decodes clean) both walked us to +-8..+-16 ms, beyond
	//   the zone, for most of the link.
	// - Repeats while our S or R is pending are not counted (fix 170's rule answers them).
	// - Meanwhile the held packet is answered with the letter it needs every cycle, the other letter
	//   every 4th (fix 170's probe), not alternating every cycle (see the IRS answer).
	int hunt_k_ = 0;                                  // the repeats that started this hunt (0: not hunting)
	bool hunt_trial_ = false;                         // a new packet came at the hunted offset; a second keeps it
	int hunt_backoff_ = 1, hunt_quiet_ = 0;           // x the repeats before a hunt (after one that found nothing); new packets since
	int hunt_dir_ = -1;                               // -1: early first, +1: late first
	unsigned fail_hist_ = 0;                          // our last 8 decodes, 1 = failed
	unsigned rep_hist_ = 0;                           // our answers, newest in bit 0: 1 = to a packet we already held
	bool hunt_noisy_ = false;                         // the run of repeats began after repeats or failed decodes
	int ack_new_cs_ = -1;                             // the letter that acknowledged the packet we hold (P/Q; -1: other)
	// Fix 208b: an offset is kept after kHuntKeep new packets in a row at it, one of them moved on by the
	// letter that was due when the hunt began (the one the sender had stopped reading).
	int hunt_new_ = 0, hunt_fail_cs_ = -1; bool hunt_fail_seen_ = false;
	static int hunt_keep() { static const int v = SIGNUM_KNOB("P2_HUNT_KEEP") ? std::max(1, std::atoi(SIGNUM_KNOB("P2_HUNT_KEEP"))) : 3; return v; }
	// Fix 208b: our speed-up / long request not taken kUpMissStep times in a row while our P/Q move the
	// sender on is a timing symptom: answers 8+ ms early, the firmware reads P and Q but not S or R
	// (emulator, P1 answer +7 ms: link held at level 2, 2,033 of 4,356; bench sb208-12: 966). Then our
	// answers step 6 ms later (P2_UP_MISS_MS; the base of later hunts too), at most kUpMissMax steps per link,
	// and the requests start again from no backoff. P2_UP_MISS_STEP=0: off.
	int up_miss_run_ = 0, up_miss_steps_ = 0;
	bool early_seen_ = false;                         // requests not taken lately: we were early (a P-due stall then hunts late first)
	static double up_miss_late() { static const double v = SIGNUM_KNOB("P2_UP_MISS_MS") ? std::atof(SIGNUM_KNOB("P2_UP_MISS_MS")) / 1000.0 : 0.006; return v; }
	static int up_miss_step() { static const int v = SIGNUM_KNOB("P2_UP_MISS_STEP") ? std::atoi(SIGNUM_KNOB("P2_UP_MISS_STEP")) : 2; return v; }
	static constexpr int kUpMissMax = 2;
	void p2_up_result(bool taken);
	static int hunt_after_clean() { static const int v = SIGNUM_KNOB("P2_HUNT_AFTER") ? std::max(2, std::atoi(SIGNUM_KNOB("P2_HUNT_AFTER"))) : 4; return v; }
	static int hunt_after_noisy() { static const int v = SIGNUM_KNOB("P2_HUNT_AFTER_NOISY") ? std::max(2, std::atoi(SIGNUM_KNOB("P2_HUNT_AFTER_NOISY"))) : 8; return v; }
	static double test_call_answer_s() { static const double v = SIGNUM_KNOB("P2_TEST_CALL_ANSWER_MS") ? std::atof(SIGNUM_KNOB("P2_TEST_CALL_ANSWER_MS")) / 1000.0 : 0.0; return v; }
	int64_t test_cs_shift() const;
	bool hunting() const { static const bool off = SIGNUM_KNOB("P2_NO_HUNT") != nullptr; return !off && hunt_k_ > 0; }
	void p2_hunt_update(bool ok, bool new_info);
	int ans_swap_ = -1;
	int tone_slips_ = 0;
	void p2_tone_anchor();
	void reply_as_irs(int64_t start, bool was_long, bool new_info, bool ok);
	// Mean power of the received signal over the last `s` seconds.
	double recent_power(double s) const
	{
		const int64_t k = std::min<int64_t>(n_, samples(s));
		double e = 0;
		for (int64_t t = n_ - k; t < n_; t++) e += double(raw_[size_t(t % kRing)]) * raw_[size_t(t % kRing)];
		return k ? e / double(k) : 0.0;
	}
	// P2 receive. The pulse timing comes from the packet's first 0.3 s
	// (EV_P2_SYNC, on a worker); demodulation and decoding start when the
	// packet is in. Our answer is due only ~20 ms after that (callee), and a
	// long packet's decode is ~30 ms even split across cores, so in real
	// time it runs on a worker and is never waited for on the audio loop.
	static constexpr double kP2Sync = 0.30;
	struct P2Timing { bool ok = false; double c[2] = {0, 0}; };
	std::shared_future<P2Timing> p2_sync_fut_;
	int64_t p2_sync_slot_ = -1;
	int64_t setup_again_exp_ = -1;                   // a burst still on at +0.86 s in this slot (fix 104): the set-up packet again if it does not decode
	std::future<RxPacket> p2_fut_, p2_late_;
	int64_t p2_fut_slot_ = -1, p2_late_slot_ = -1;
	RxPacket late_;                                  // fix 200: a late decode's result, taken when done (p2_late_poll)
	int64_t late_slot_ = -1;                         // its slot; -1: none
	int64_t p2_decided_ = -1;                        // the last slot answered (decoded or not)
	bool p2_late_reuse_ = false;                     // p2_late_ may serve the repeat: its slot was answered with a repeat request
	// Fix 200: a decode that finished late is taken as soon as it is done (each launch and each
	// look polls), so its timing teaches the track (fix 149) before the next decode is launched,
	// and its result waits in late_ for the repeat it caused (fix 53; long packets too).
	void p2_late_poll();
	std::chrono::steady_clock::time_point p2_launch_wall_;
	bool p2_fut_long_ = false;
	bool p2_long_possible() const { return rx_long_ || (p2_up_pending_ && p2_req_cs_ == p2arq::CS_R); }
	static constexpr double kP2Launch = 0.845;       // fix 73: a short packet is in by then
	void p2_launch(int64_t exp, bool waited_long);
	// A long packet's joint fit in pieces (scs-modem TODO o). With one core per station (the Pi 4) the
	// whole fit at the end of the packet, from 2.5 s after the short look, took 31-95 ms against the
	// ~30 ms to our answer: every long packet was late, counted failed, and the link fell to level 1
	// with nothing decoded in time (17 characters in 90 s). At kP2LPre the fit's sums over the samples
	// already in are made on a worker (p2::ls_pulses_pre), for the inputs the decode will
	// use (the track, the early timing, the AFC as now); the decode takes them only if its inputs are
	// exactly these (p2::LsPre), so it computes the same numbers. P2_LONG_PRE_OFF=1: the old way.
	static constexpr double kP2LPre[6] = {1.0, 1.5, 2.0, 2.5, 3.0, 3.25};
	std::shared_ptr<p2::LsPre> p2l_pre_;
	int64_t p2l_pre_slot_ = -1;
	bool p2_long_pre_on() const { static const bool off = SIGNUM_KNOB("P2_LONG_PRE_OFF") != nullptr; return cfg_.realtime && !off && !p3_ && pool_.size() > 0; }
	void advance_p2_long(int64_t exp);
	void launch_p2_sync(int64_t exp);
	void on_packet(int64_t exp, bool waited_long, bool relook = false);

	// What came back after our burst (P2): a break-in (want_bk) or which
	// control signal. One demodulation shared by both tests, the carrier-slip
	// variants (see find_packet) made only when needed: the separate
	// looks_like_bk and find_psk_cs did up to six, 25-35 ms on the audio
	// loop on the RF bench, against a 40 ms playback cushion (underruns).
	// Soft score of a control-signal pattern on 21 steps: the mean cos of the
	// phase error after the pattern's own bias fit (1 = every step exact).
	static double pattern_soft(const std::vector<std::array<double, 2>> &st, const char *pat, double prior);
	// Soft score of the break-in pattern (pulses 1-20, as bk_match) with word 0
	// at z index 1 + o: the mean cos of the phase error after a bias fit.
	double bk_soft(const Demod &d, int o, double prior, double *bias_out = nullptr) const;
	static double bk_soft_min() { static const double v = SIGNUM_KNOB("P2_BK_SOFT") ? std::atof(SIGNUM_KNOB("P2_BK_SOFT")) : 0.60; return v; }
	// ---- control-signal timing tracking (fix 62) ----------------------------
	// As for packets (fix 57): a control signal's own first pulses give its
	// timing badly at low SNR; the peer's replies keep their timing against
	// our expected instant, so each one detected gives the next.
	// Two tracks (fix 72): short-cycle acknowledgements, and long-cycle ones
	// (after our long packets the receiver answers on its own 3.75 s grid; our
	// next start follows it, so its answers keep their timing against ours too,
	// but a different one than in the short cycle).
	struct CsTrk {
		bool ok = false, jump_ok = false, turn_new = false;
		double dt = 0, lead = 0, stag = 0, jump_dt = 0, jump_stag = 0;
		int swap = 0, calls = 0;
		int64_t last_exp = -1;
	};
	CsTrk cstk_[2];
	bool cst_ok_short() const { return cstk_[0].ok; }
	int su_cs_ = -1; int64_t su_exp_ = 0;            // fix 68: the last untracked look's soft letter
	int look_soft_cs_ = -1; double look_soft_ = 0, look_margin_ = 0;   // fix 210: find_psk_cs's last soft reading
	int look_hard_cs_ = -1;                          // fix 231c: its hard reading (look_score_: fix 235)
	int su_fail_ = 0, su_letter_ = p2arq::CS_T;       // fix 69: set-up failures after our answer to B1, the letter we repeat                       // a new sending turn: the track holds but is not trusted to refuse a detection, and the first one moves it
	void cst_clear() { cstk_[0] = CsTrk{}; cstk_[1] = CsTrk{}; }
	CsPred cs_pred(int64_t exp, int k = 0);
	void cs_track(const ReplyRx &r, bool soft);
	ReplyRx classify_reply(int64_t exp, bool want_bk, const Snap *sp, double afc) const { return classify_reply(exp, want_bk, sp, afc, CsPred{}); }
	ReplyRx classify_reply(int64_t exp, bool want_bk, const Snap *sp, double afc, CsPred pred) const;
	// Soft acceptance (fix 62): thresholds from noise-only runs (a bench tool --cs).
	static double cs_soft_min() { static const double v = SIGNUM_KNOB("P2_CS_SOFT") ? std::atof(SIGNUM_KNOB("P2_CS_SOFT")) : 0.50; return v; }
	static double cs_margin_min() { static const double v = SIGNUM_KNOB("P2_CS_MARGIN") ? std::atof(SIGNUM_KNOB("P2_CS_MARGIN")) : 0.25; return v; }
	// With the track locked, a hard detection far from it is taken only as a
	// relock candidate (cs_track), not acted on: the peer's reply timing does
	// not jump, noise does (the hard detector's ~5e-4 false rate per look).
	bool cs_hard_on_track(const ReplyRx &r) const { const CsTrk &T = cstk_[r.trk]; return r.score >= 0.9 || T.turn_new || !r.tracked_look || !T.ok || std::fabs(r.start - (double(r.exp) + T.dt)) <= 0.6 * T_; }
	static bool cs_soft_ok(const ReplyRx &r) { return r.soft_tracked && r.soft_cs >= 0 && r.soft >= cs_soft_min() && r.margin >= cs_margin_min(); }
	std::future<ReplyRx> rr_fut_;
	int64_t rr_slot_ = -1;
	// The reply at `exp`, classified on a worker in real time (polled every
	// 2 ms up to `deadline`, then counted as nothing heard). False: not
	// ready yet, on_reply runs again (arg | 8).
	bool reply_rx(int64_t exp, int64_t ref, int arg, bool want_bk, int64_t deadline, ReplyRx &out);
	// Fix 250: P3 looks for a control signal (and a break-in) off the audio loop. They ran in
	// the audio loop (P2's are on a worker, reply_rx): on a Raspberry Pi 4 one took 15-45 ms, and
	// 55-60 ms with the station on one core (its parallel_for helpers then share that core), against
	// ~40 ms of queued playback: a playback underrun, its late audio dropped. Now the same reading
	// (bk_look and classify_reply, from a snapshot) is made on a worker, polled every 2 ms, and what
	// it changes is applied here when it is in. At `deadline` (just before our next burst) the look
	// waits for it, so no answer is lost to a slow computer; nothing is read differently.
	struct P3Look { BkLook bk; ReplyRx cs; double q_ms = 0, run_ms = 0, bk_ms = 0; };   // (q/run: the look's wait in the pool and its work, for the log)
	std::chrono::steady_clock::time_point p3k_t_sub_{};
	int64_t p3k_n_sub_ = 0;
	std::future<P3Look> p3k_fut_;
	int64_t p3k_exp_ = -1; int p3k_ev_ = -1;
	CsPred p3k_pbk_, p3k_pcs_;
	int64_t p3k_trk_exp_ = -1; int p3k_trk_calls_ = 0; int p3k_trk_k_ = 0;
	P3Look p3k_res_;
	bool p3_look_async() const { return cfg_.realtime && pool_.size() > 0; }
	// want_bk: a break-in is looked for too (bk_track: at the tracked timing); track: as find_psk_cs.
	// False: not in yet, `ev` (ref, arg) runs again in 2 ms. True: p3k_res_ holds the reading.
	bool p3_look(int64_t exp, bool want_bk, bool bk_track, int track, int64_t deadline, EvType ev, int64_t ref, int arg);
	// After p3_look: a break-in? (as looks_like_bk). A break-in taken skips the control-signal
	// reading, whose timing prediction the inline look never made: its look count is put back.
	bool p3_look_bk(int64_t exp, double &start)
	{
		if (!looks_like_bk_apply(exp, p3k_pbk_, p3k_res_.bk, start)) return false;
		if (p3k_pcs_.trk == p3k_trk_k_) { cstk_[p3k_trk_k_].last_exp = p3k_trk_exp_; cstk_[p3k_trk_k_].calls = p3k_trk_calls_; }
		return true;
	}
	// After p3_look: the control signal (as find_psk_cs)
	// Fix 257: a control signal that began late (a long audio path: the far end answers late, and our
	// own round trip adds to it), whose last steps are not heard yet when the look must decide (before
	// our next packet). classify_reply scores all 21 steps, the unheard ones as misses: 14 of 21
	// heard read "cs - score 0.667" for every letter sent (two of our stations at a 100 ms prime),
	// and the sender repeated its packet for ever. Here the steps heard are scored alone, at least
	// kCsHeardMin of them (the five letters' first 12 steps differ in 6 places or more; all 21 in
	// 12), with at most one step in ten wrong and the next letter at least 4 steps worse. Only with
	// a longer round trip than the default path's (rt_latency > 0), in real time; a look that
	// already read a letter (hard 0.9 or more, or soft) is unchanged.
	static constexpr int kCsHeardMin = 12;
	bool late_cs_heard() const { return cfg_.realtime && cfg_.rt_latency_s > 0.0f; }
	void heard_cs(int64_t exp, const Snap *sp, double afc, int64_t heard, ReplyRx &r) const;
	int p3_look_cs(int64_t exp, double &start, int track) { return find_psk_cs_from(exp, p3k_res_.cs, start, track); }
	// The last instant a look may finish before our burst at `next` (its leading tail first)
	// The end of the audio a P3 control-signal / break-in look reads (p3_look; fix 300 waits for it)
	int64_t p3_look_to(int64_t exp) const { return exp + samples(0.30) + int64_t(2 * T_) + 1; }
	int64_t p3_look_deadline(int64_t next) const
	{
		const int64_t d = next - int64_t(std::lround(p2::preroll(cfg_.fs))) - samples(0.003);
		return p3_ ? std::min(d, p3_tx_earliest(next) - samples(0.003)) : d;
	}
	// Fix 265 (TODO ff 3): where our next P3 burst at `slot` begins, the earliest of the ones we may send there (every
	// level; our long packet when on): a level 2-4/6 burst begins 30 ms before its pulse 0 (queue_lv),
	// SL5 20 ms (queue_p3), PSK bursts the preroll (12 ms). The looks and their deadlines were placed by the
	// preroll alone: on the air every callee burst at SL2-4 (data, greeting) was "queued 4.5 ms after its start:
	// its first part not sent" and made on demand ("TX audio not ready at its start: waited 6-7 ms", the audio loop
	// blocked), in every run (a.3 22 times; n4a6's greeting at SL4 34 times in a row).
	int64_t p3_tx_earliest(int64_t slot) const;
	// A classified control signal: log it, track the offset (find_psk_cs).
	int reply_cs(const ReplyRx &r);
	// ISS / break-in sender: what came back after our burst at `ref`?
	// arg: kind (0 short, 1 long, 2 our break-in) | 8 (a re-look, reply_rx)
	void on_reply(int64_t ref, int arg);
	// Fix 209: a clean reading of the receiver's control signal, fit to time the follow by:
	// hard score >= 0.95, the soft letter (if any) the same at >= 0.9, the carriers not
	// re-aligned (fix 196). On the bench the readings 14-36 ms off were all below this
	// (rb8-2: score 0.81-0.90, soft 0.46-0.83; rb10-1: score 0.81, soft 0.65), the clean
	// ones within +-2 ms of the receiver's place (score 1.0, soft >= 0.99).
	static bool long_read_good(const ReplyRx &r)
	{
		return r.score >= 0.95 && r.wide == 0 && (r.soft_cs < 0 || (r.soft_cs == r.cs && r.soft >= 0.9));
	}
	// Long cycles, we send: follow the receiver's control signal (fix 209). The reference unit as
	// receiver sends it at a fixed place in its cycle,
	// whatever the level, the letter or the packet length, and that place moves only slowly in a
	// link; it decodes our packets only within a few ms. So the signal never jumps, and a move of ours by
	// more than a ms or so in one cycle loses the link: rb10-1 (2026-11-11), the reference
	// taken from a weak reading 16 ms early (P, score 0.81), the clean readings at the
	// receiver's real place (+16 ms) taken twice for a jump and followed at once: every
	// packet after it was asked for again until the link timed out. Now:
	//  - the reference (where the signal lands relative to our packet) is the first clean
	//    reading (long_read_good; P3 has no quality measure: every reading);
	//  - a clean reading within 4 ms of it steers our next start with a proportional-integral
	//    follow: 0.4 of the difference (P2_LONG_GAIN) plus the drift estimate, which takes 0.08
	//    of each difference (P2_LONG_RATE_GAIN); every move at most 1 ms (P2_LONG_STEP_MS).
	//    Drift is followed without lag (130 ppm is 0.5 ms a cycle) and a single reading never
	//    moves us far. The lag matters: the reference unit's long-packet window is narrow (emulator,
	//    our packets held 1.5 / 3 ms late: 10,125 / 3,371 of 13,146 characters; 1.5 / 3 ms
	//    early: 13,146 / 12,036), and a proportional follow alone sat 1-1.5 ms late at 130 ppm;
	//  - a clean reading further off is never followed: two in a row at the same new place
	//    (within 2 ms) mean the reference was wrong, and it is re-taken there (their mean)
	//    without moving (the receiver's grid does not jump; our timing read can);
	//  - a weak reading only moves us by the drift estimate.
	// (Fix 77's rule before: follow up to 4 ms at once, a jump seen twice.)
	// Test hook P2_TEST_LONG_CS="K:MS[w][,K:MS[w]]": the K-th long-cycle reading of the link
	// (from 1) taken MS ms later than measured, with w as a weak one (as the bench's).
	// Fix 217: where a P2 control signal begins, from its energy envelope (2.5 ms moving mean of
	// |x|, the first crossing of half-way from the floor before it to the median over its body,
	// interpolated). The classifier's start (`start`, a demodulation's carrier timing) wandered
	// +-1 ms from cycle to cycle on a clean channel and did not show the reference unit receiver's grid
	// moving -0.1 to -0.25 ms a cycle against ours (emulator, p2-we-call-we-send: the onsets of
	// its signals measured from the recordings drifted 1.5 ms against our packets while our
	// readings stayed within 3395.3 +-0.3 ms); our level-4 long packets then sat 1.5 ms late and
	// the firmware failed every one of them, memory ARQ and all, until its T (its window: late
	// 1.5 ms fails, early 1.2 ms passes). The onset follows the drift to ~0.1 ms. A reading it
	// cannot take (no clear rise) moves us by the drift estimate only.
	static constexpr double kLongGainOnset = 0.6, kLongRateGainOnset = 0.2;
	bool long_onset_mode_ = false;                    // fix 217: the readings are onsets (the follow's own gains)
	double long_onset_lag_ = 0;                       // the classifier's start minus the onset (last good pair; fallback)
	bool cs_onset(double coarse, double &onset);
	void long_follow(double off, bool good);
	double long_cand_ = 0;                            // fix 209: a clean place off the reference, not followed
	double long_rate_ = 0;                            // fix 209: the receiver's drift against our long cycle (samples a cycle)
	int long_cand_n_ = 0;
	int long_reads_ = 0;                              // long-cycle readings so far (test hook)
	double long_moved_ = 0;                           // our long-cycle start moved in all (samples; log)
	// Fix 231: as callee and sender (ISS) our packets follow the caller's control signals, in short
	// cycles too, and a jump in where they land is followed (fix 209's long-cycle follow refused it).
	// Why: the caller is the master. The reference unit as master keeps its own transmit grid; as
	// slave it moves its whole cycle, transmit and receive, slowly toward the master's bursts,
	// as receiver and as sender. So as callee it is our job to stay on the caller's grid.
	// We did as receiver (our answers sit on the packet we decode; fix 219 for the looks), but as
	// sender our short-cycle packets kept our own lattice, and in long cycles fix 209's rule (made for
	// us as master: the reference unit slave's grid never jumps) took a jump in the caller's signals as a
	// misread reference and re-took the reference without moving. When our sound card's capture slips
	// (the bench Pi, fix 219: 2-28 ms in 5-30 s) our packets then stay that far off the caller's
	// window for good: emulator, the firmware calls, we send, capture losing 18 ms in 7 s at 40 s:
	// P2 1,102 and P3 4,037 printed of 13,000+ (link down to level 1).
	// Now, as callee only (as master we must not follow a follower, fix 163 / fix 192):
	//  - short cycles: the same follow as fix 209's long cycles: a reference from the first clean
	//    reading, a clean reading near it steers our next packet proportional-integral (P2 from
	//    the signal's onset, fix 217's gains); a weak reading or none moves us by the drift estimate;
	//  - both: a jump is followed (fix 231c below has the rules that replaced fix 231's).
	//    The reference unit as slave never jumps. Our capture does, and a follow that slow
	//    would take hundreds of cycles to come back 18 ms.
	// Fix 231c (reference-unit bench, P3, no slip: two control signals read -5 and +19.8 ms off, each
	// followed at once because the audio layer had reported a 1 ms hold 22 s before; our packets sat
	// 15 ms off the reference unit's window: 1,951 of 12,000, timeout). On by default again
	// (CALLEE_FOLLOW=0 or CALLEE_FOLLOW_OFF=1: off), now with these rules:
	//  - a jump (a clear reading 1.5 ms or more off the reference) is followed only when the audio
	//    layer reported, within the last 20 s, a hold of about that size and sign that we have not
	//    followed yet (note_audio_slip(ms): within 3 ms or 30 %), AND the next clear reading agrees as
	//    well; it is then followed whole (at most 30 ms) and the report counts as used. A reading off
	//    the reference with no such report is never followed; three clear readings in a row at one new
	//    place (within 1 ms) re-take the reference there, without moving (the caller's signal moved,
	//    our clock did not: that run's readings after the jump stayed 15 ms on);
	//  - clear: P2 fix 209's test (hard 0.95, soft the same letter at 0.9, carriers not re-aligned); P3
	//    hard 0.95 with the soft letter the same (that run's +19.8 ms reading: hard Q, soft P);
	//  - short cycles, slow drift: the proportional-integral follow takes only clear readings within
	//    2 ms of the reference and moves at most 0.25 ms a cycle (130 ppm is 0.16 ms a cycle);
	//  - P2: the jump test reads the classifier's start (the onset, fix 217, failed on every bench
	//    reading, so P2 never followed its slip: 3,207 of 12,000).
	// An audio layer that does not report the size (note_audio_slip() without ms) gets no jump
	// followed at all.
	static constexpr double kCalleeJumpMaxS = 0.030; // the largest capture slips seen (fix 219): 24-28 ms
	static constexpr double kRtReportS = 20.0;       // how long a reported hold stays to be followed
	static constexpr double kCalleeStepS = 0.00025;  // short-cycle drift follow: at most per cycle
	static bool callee_follow_off()
	{
		static const bool v = SIGNUM_KNOB("CALLEE_FOLLOW_OFF") != nullptr || (SIGNUM_KNOB("CALLEE_FOLLOW") && std::atoi(SIGNUM_KNOB("CALLEE_FOLLOW")) == 0);
		return v;
	}
	double rt_pend_ = 0;                              // reported, not yet followed: where the signal should land now (samples)
	int64_t rt_rep_n_ = -1;
	bool p3_cs_clear(int cs) const { return look_hard_cs_ == cs && look_score_ >= 0.95 && (look_soft_cs_ < 0 || look_soft_cs_ == cs); }
	bool rt_agrees(double d) const
	{
		if (rt_rep_n_ < 0 || n_ - rt_rep_n_ > samples(kRtReportS) || std::fabs(rt_pend_) < double(samples(0.0015))) return false;
		const double tol = std::max(double(samples(0.003)), 0.3 * std::fabs(rt_pend_));
		return (d > 0) == (rt_pend_ > 0) && std::fabs(d - rt_pend_) <= tol;
	}
	struct CalleeJump { double ref = -1, alt = 0; int alt_n = 0; bool cand = false; };
	CalleeJump cj_short_, cj_long_;
	int cj_reads_ = 0;                                // test hook count
	double callee_test_shift();
	// The move for this reading (samples, 0: none). off: where the signal landed after our packet.
	double callee_jump(CalleeJump &J, double off, bool clear, const char *what);
	double sf_ref_ = -1, sf_rate_ = 0, sf_moved_ = 0;
	int64_t sf_next_ = -1;                            // where our next short-cycle packet goes (a run of them)
	// ref: our packet's start; have: a control signal was read; off: where it landed (samples after
	// ref); good: a clean reading; onset: off is the signal's onset (P2); jumped: callee_jump moved us.
	void callee_follow(int64_t ref, bool have, double off, bool good, bool onset, bool jumped = false);
	// Test (fault injection, sender side): P2_TEST_CSFAULT="U<n>+<k>=<L>,..." replaces the
	// k-th control signal after our n-th speed-up (k = 0: the answer to the first packet at
	// the new level) by letter L (P Q R S T, or - = nothing heard). Development only.
	int tf_ups_ = 0, tf_idx_ = -1;
	int test_csfault(int cs);
	// ISS: the receiver broke in; its break-in packet started at `start`.
	// arg bit 0: a retry (we asked for the break-in again), bit 1: a re-look
	struct BkRx { RxPacket p; bool again = false, retried = false; };
	bool bk_cc_ok_ = false; double bk_cc_[2] = {0, 0}; int64_t bk_cc_start_ = -1;   // fix 63: the tracked break-in's timing for its decode
	std::future<BkRx> bk_fut_, bk_late_;
	int64_t bk_fut_slot_ = -1, bk_late_slot_ = -1;
	int bk_rx_fails_ = 0;                             // fix 260: failed reads of the break-in being repeated to us
	static constexpr int kBkRxQ = 4;                  // fix 260: Q answers before T (the reference unit's count)
	BkRx bk_decode(int64_t start, bool retry, const Snap *sp, const TrkView *tv = nullptr);
	void on_bk_done(int64_t start, int arg = 0);

	void handle(const Event &e);
	// ---- P1 links (TODO O) ------------------------------------------------
	// The P1 station runs only while a P1 link (or a MYLevel 1 call) does. At a
	// hand-over it gets our raw receive audio since `from` replayed, so it holds
	// the packet it will read first, its clock in step with ours.
	// Fix 202: the replay starts where the P1 station first reads (`first_read`), less 0.1 s
	// for its discriminator to settle, instead of 1 s before the call. The replay runs on the
	// audio loop, inside the one sample that hands the link over: from 1 s before the call it
	// was 3.2 s of audio as callee (~16 ms on the x86 build machine; with the set-up packet's search and AFC,
	// ~35-41 ms in one tick), and on the bench Pi it took the hand-over past the 40 ms playback
	// queue: every P1 link the real reference unit called underran there, and the restart left our
	// replies ~9 ms late, outside the reference unit's window (the real-time audio loop, the same day).
	// Callee: 1.07 s (the caller's set-up packet); caller: 0.1 s (its next packet's answers lie
	// ahead). Nothing the P1 station reads lies earlier.
	int64_t p1_replay_from(int64_t first_read) const
	{
		return first_read - samples(0.1);
	}
	std::unique_ptr<P1Station> p1_;
	bool p1_link_ = false, p1_up_seen_ = false, p1_closing_ = false;
	int64_t p3_a1_at_ = 0;                            // fix 218: P3 callee, where the A1 header matched
	int64_t acc_first_ = -1;                          // fix 222: callee, the start of our first P2-/P3-accept
	// Fix 222: the callee's first PSK burst (P3 B1, P2 control signal; from queue_psk). The reference unit takes the
	// two-carrier order of a station's bursts as alternating every 1.25 s cycle from its set-up
	// accept, also over cycles it sent an extra accept in or nothing at all; the first PSK burst
	// one cycle after the accept leads low (psk_swap_ false). [bb-emu: the reference unit
	// callee whose caller's first A1 was cut answered it with P3-accept again and then B1 with
	// the carriers the other way round; our B1 with the usual order was never taken. The
	// caller's own bursts follow the same grid: its P2 packet after a P2-accept again leads high,
	// and P2 already answers in the order read from the packet (fix 168), so P2 was not hit.]
	void first_psk_parity(int64_t at);
	bool p2_setup_watch_ = false;                     // P2 callee: no good packet yet (our P2-accept may be lost: on_p1_again)
	int64_t p1_call_first_ = 0;
	void p1_new(int64_t from);
	// The P1 station has the link from here.
	void p1_take_over()
	{
		events_.clear();
		state_ = ST_P1; p1_link_ = true; p1_up_seen_ = true; p3_ = false;
		link_status(true, "");
		log("P1 link set up with " + remote_);
	}
	// The caller's call from its set-up packet's "<level><call>\r".
	std::string p1_caller_guess(const uint8_t *bytes) const;
	int16_t p1_tick(int16_t rx);
	void p1_report_end(const std::string &why)
	{
		log("disconnected: " + why);
		if (link_up_) link_status(false, " (" + why + ")");
		else link_events_.push_back({false, remote_});
	}
	void p1_end(const std::string &why)
	{
		if (p1_) rx_ += p1_->take_rx();
		if (!p1_closing_) p1_report_end(why);
		p1_.reset(); p1_closing_ = false;
		ptt_ = false;
		disconnect_quiet();
	}
	// Link up/down: a "*** ..." line in the received text (inline_status, the
	// CLI tools) and an event for host mode.
	void link_status(bool up, const std::string &note);
	int up_level_ = 1, up_reps_ = 2, up_counter_ = 1, up_rep_ = 0, up_baud_ = 100;
	int64_t up_slot_ = 0, up_idle_since_ = 0;
	bool up_first_ = false, up_p1_ = false, up_inv_ = false, up_long_ = false, up_p3_ = false, up_qrt_sent_ = false;
	static bool p3u_qrt_old() { static const bool v = SIGNUM_KNOB("P3U_QRT_OLD") != nullptr; return v; }   // fix 256 test: P3 unproto ends without its end packet
	uint8_t up_hdr_ = 0x55;
	double up_phase_ = 0;
	std::vector<uint8_t> up_words_, up_p1bits_;
	// One P1 unproto copy: 52.5 ms of the mark tone of its polarity, then the packet,
	// phase-continuous from the copy before (the transmission never stops).
	std::vector<float> up_p1_burst();
	void on_unproto(int64_t ref);
	// Fix 256: P3 unproto (modes 30-41), as the reference unit sends it (the emulated reference unit,
	// every mode recorded): the ARQ packets of the speed
	// level on P2 unproto's grid (a packet every 0.8875 s short, 3.3875 s long), each `reps` times,
	// the carrier map alternating with every transmission (the first even); the header by the
	// counter's parity; the first packet counter 3 (idle until text comes), then 0, 1, ...; the text
	// packed as ARQ packs it (the data type in status bits 2-4, 0x20 "more"). The pulses sit where
	// our ARQ packets put them (p3_pulse0), at our ARQ levels.
	void on_unproto_p3(int64_t ref);
	void unproto_end(const std::string &why)
	{
		log("unproto: " + why);
		want_qrt_ = false; txq_reset();
		for (auto it = events_.begin(); it != events_.end();) it = it->type == EV_UNPROTO ? events_.erase(it) : it + 1;   // a new session starts its own chain
		state_ = answer_ ? ST_LISTEN : ST_IDLE;
	}
	void disconnect(const std::string &why);
	void disconnect_quiet();
	static std::string lower(std::string s) { for (auto &c : s) c = char(std::tolower(c)); return s; }

	// Sample i of a burst made in pieces (TxProg), shifted if its shift is set (the same numbers as
	// ssb_shift on the whole burst, kShiftChunk samples at a time); waits only if not made yet.
	static constexpr long kShiftChunk = 480;
	float prog_sample(TxBurst &b, size_t i);
	bool prog_wait(TxBurst &b, size_t n);
	void tx_wait_log(TxBurst &b, double ms, bool ready, bool at_start);
	int16_t play();

	// ---- state ----------------------------------------------------------------
	P2Config cfg_;
	// the busy detector (busy_detector.hpp): standby only, frozen while we transmit
	BusyDetector busy_{double(cfg_.fs), double(cfg_.tone_lo), double(cfg_.tone_hi)};
	bool listen_cmd_ = false, was_standby_ = true;
	bool standby() const { return state_ == ST_IDLE || state_ == ST_LISTEN; }
	void busy_tick(float x)
	{
		const bool sb = standby();
		if (sb && !was_standby_) busy_.enter_standby();   // from a link back to standby
		was_standby_ = sb;
		if (sb && !ptt_) busy_.process(x, !listen_cmd_);
	}
	FskDiscriminator<> disc_;
	std::vector<float> raw_;
	std::vector<uint8_t> ptt_hist_;                 // fix 243: our keying, per sample (only with rx_mute_delay)
	double gd_ = 0, T_ = 96;
	fmodem::ImpulseLimiter limiter_;               // P1_CLIP (fsk_discriminator.hpp): P1 call answers' tones
	std::vector<float> p1raw_;                     // the clipped copy of raw_ (only with P1_CLIP)
	int nw_ = 154;
	int64_t n_ = 0;
	State state_ = ST_LISTEN;
	bool master_ = false, ptt_ = false, fsk_inv_ = false, debug_ = false, psk_swap_ = false;
	std::string remote_, txq_, rx_, log_;
	// Where token boundaries are in txq_. txq_ holds the run-length coded stream (RleCompressor) with our SIs in it,
	// and the far end reads it through the run-length expander (0x1D ch n) and then the SI layer (0x1C escapes,
	// 0x1C X body ' ' SIs, other 0x1C sequences to a space). P3 cuts packets, and erases acknowledged bytes, at any
	// byte, so txq_ may begin inside a token; txq_tok_ is the reader's state at txq_[0], advanced over every byte
	// erased from the front (txq_consume). A priority SI must go in at a boundary: put inside a triplet or an
	// escape, the far end's expander swallowed the SI's 0x1C and printed the capability marker as text
	// ("GNU GENERAL PUBLv1.14.0;N3,4,...,14 IC LICENSE", 2026-12-05).
	text::TxTokenizer txq_tok_;
	void txq_consume(size_t n)
	{
		n = std::min(n, txq_.size());
		for (size_t i = 0; i < n; i++) txq_tok_.feed(uint8_t(txq_[i]));
		txq_.erase(0, n);
	}
	void txq_reset() { txq_.clear(); txq_tok_ = text::TxTokenizer{}; }
	// The first token boundary at or after `from`.
	size_t txq_boundary(size_t from) const
	{
		text::TxTokenizer t = txq_tok_;
		size_t i = 0;
		for (; i < from && i < txq_.size(); i++) t.feed(uint8_t(txq_[i]));
		for (; i < txq_.size() && !t.boundary(); i++) t.feed(uint8_t(txq_[i]));
		return i;
	}
	std::deque<LinkEvent> link_events_;
	bool link_up_ = false, answer_ = true;
	int64_t last_call_dump_ = 0;                    // (test: P1_CALL_DUMP)
	PanelStats pstats_;
	RxMeter meter_{double(cfg_.fs)};                // the front panel's S/N and audio level (measurement only)
	bool meter_link_ = false;
	int far_ = 0;                                   // the front panel: the last control signal's meaning (FAR_*)
	int64_t far_n_ = -1;
	void far_set(int f) { far_ = f; far_n_ = n_; }
	std::vector<uint8_t> bk_tx_;                   // our P3 break-in burst while it is unacknowledged
	text::RleExpander rle_;
	std::vector<SiMsg> si_rx_;                     // take_si()
	text::RleCompressor rle_tx_;                      // the send-side run-length coder
	size_t p3_greet_off_ = 0;                      // greeting characters already sent in B1
	// The callee's first turn as the reference unit (scs-modem TODO v): the connect text and the text queued
	// when B1 was made (greet_q_ bytes of txq_ then), B1 carrying its first 3; the greeting packet takes what
	// fits (greet_used_ of it, after B1's) and has no "over" if more is left (greet_more_): the caller then
	// acknowledges it and we go on sending, handing over by ourselves when the queue has run dry.
	std::string greet_txt_;
	size_t greet_q_ = 0, greet_used_ = 0;
	bool greet_more_ = false;
	// Typed characters the caller has now taken with B1 and the greeting: off txq_.
	void greet_taken()
	{
		const size_t gl = cfg_.p3_greeting.size(), done = p3_greet_off_ + greet_used_;
		const size_t n = std::min(greet_q_, done > gl ? done - gl : 0);
		if (n > 0) txq_consume(n);
		greet_q_ = 0; greet_used_ = 0;
	}
	std::deque<Event> events_;
	std::vector<TxBurst> tx_;
	int64_t my_first_ = 0, my_start_ = 0, next_start_ = 0, grid_ = 0;
	int level_ = 2, rx_level_ = 2, counter_ = 0, last_rx_counter_ = -1, misses_ = 0, pending_used_ = 0;
	int64_t p1_late_ref_ = -1, p1_late_dec_ = -1, p3_b1_prev_ = -1; int p1_late_which_ = -1;   // fix 243: our last P1 packet whose answer we decided on
	bool mute_was_ = false;                                                    // fix 308: the previous sample was blanked
	void mute_edge();                                                          // fix 308: at the start of our blanking
	int fsk_late_logs_ = 0;                                                  // fix 243: "our answer went out late" lines this link
	int gqtor_p3_idle_run_ = 0;                                                // GQTor link, P3 phase: the peer's text-less packets in a row while our text waits
	bool peer_signum_ = false;                                                // fix 269: late short bursts whole only to a Signum
	double path_late_s_ = 0.0;                                                 // fix 315: our answers this much earlier on this link (slave)
	double chain_path_s_ = 0.0;                                                // fix 315: the path_late_s_ our own lattice was last placed with
	int64_t bk_meant_ = -1;                                                    // fix 315: where our last P3 break-in (callee) was meant to go (it may have gone late, whole)
	int psk_late_logs_ = 0;                                                    // fix 257: the same for short PSK bursts
	int late_cs_logs_ = 0;                                                     // fix 257: control signals read from their first steps
	bool long_ = false, want_qrt_ = false, pending_qrt_ = false, must_break_in_ = false;
	// Owner decision a, P2/P3 (2026-11-15): break-in as receiver and "over" as sender as the reference unit.
	// It breaks in only on the sender's "over" (must_break_in_, fix 50), its break-in key (bk_req_: BKchr,
	// host %I/%O) or its QRT; with PDuplex 1 also on waiting text, but not within PDTimer s of the other
	// station's break-in. Its sender sets "over" only after the changeover key (cho_req_: CHOchr, host
	// %O) or, with PDuplex 1, on every packet while it has no text waiting (P1; P2/P3
	// [bb]: 0 characters without ^Y; the same rule assumed [inf]).
	bool bk_req_ = false, cho_req_ = false;
	int64_t bk_hold_until_ = 0;                     // PDuplex: no break-in on waiting text before this (PDTimer)
	bool auto_break_in() const
	{
		if (txq_.empty()) return false;
		return cfg_.pduplex && n_ >= bk_hold_until_;
	}
	// "Over" on a new packet carrying `used` characters (0: our queue has run empty).
	bool over_due(int used) const
	{
		if (used != 0 || want_qrt_) return false;
		return cho_req_ || cfg_.pduplex;
	}
	// The other station broke in on us: we receive now; PDuplex's own break-ins wait PDTimer (the firmware
	// starts PDTimer at the other's P1 break-in; the same assumed for P2/P3 [inf]).
	void peer_broke_in(int64_t at) { cho_req_ = false; bk_hold_until_ = at + samples(double(cfg_.pdtimer_s)); }
	// Fix 61: an RMS ending the link after the CMS's FQ breaks in to send its
	// own QRT; breaking in again for ours at its next packet kept the link
	// ping-ponging until Pat's DD (KB5LZK 30 m, P2 and P3, 2026-10-16: every
	// session). After the peer takes the link back while our QRT is pending,
	// we wait kQrtHold of its packets for its QRT before breaking in again.
	static constexpr int kQrtHold = 8;
	int qrt_hold_ = 0;
	bool qrt_bk_now() { if (qrt_hold_ > 0) qrt_hold_--; return want_qrt_ && qrt_hold_ == 0; }
	// Fix 87: the hold also covers the peer's "over" (fix 50) when all we
	// would send is our QRT. KB5LZK (2026-10-18, P2 05:06 and P3 07:37) took
	// the link back after each of our QRT packets, then handed it to us with
	// "over" at once: we broke in again, 11-20 times, until Pat's DD (KC0TPS
	// 04:15: acknowledged only at the 31st try).
	bool qrt_hold_on_over() const { return want_qrt_ && qrt_hold_ > 0 && txq_.empty(); }
	// Fix 91: the peer that takes the link back after our QRT packet a third
	// time will not take our QRT: we end the link. On the air the RMS never
	// sent a QRT of its own after taking the link back (31 sessions with a
	// QRT, 2026-10-14 to 19); where it acknowledged ours it did so within 2
	// take-backs (7 sessions), and never after 3 (11 and 13, ended by Pat's
	// DD, which made Pat's driver panic). P2_QRT_TAKEBACKS=N: end at the Nth (0: never).
	int qrt_takes_ = 0;
	bool qrt_tx_since_take_ = false;
	static int qrt_takebacks_max() { const char *e = SIGNUM_KNOB("P2_QRT_TAKEBACKS"); return e && *e ? std::atoi(e) : 3; }
	// True when the link was ended here.
	bool qrt_peer_took_link();
	int last_rx_cs_ = -1, last_tx_cs_ = -1, ack_phase_ = 0, good_run_ = 0;
	bool last_pkt_full_ = false;                      // fix 217: our last new packet was full
	// Fix 217: no failed decode for kRxCleanS. The reference unit as receiver judges S and R packet
	// by packet and stops asking them in noise; our measure is the failed decode, so its
	// faster rules (R at once, P3 long packets, the run kept through R) apply only on a link that
	// has not failed lately. Without this gate the full set lost ground in noise: p2-snr3 2,339 ->
	// 2,243, p2-snr-3 1,186 -> 1,032, p2-moderate 2,122 -> 1,983, p3-snr9 6,441 -> 5,626.
	int64_t rx_last_fail_ = -(int64_t(1) << 40);
	static constexpr double kRxCleanS = 30.0;
	bool rx_clean() const { return n_ - rx_last_fail_ > samples(kRxCleanS); }
	bool p3_last_full_ = false;                       // fix 224: the previous new P3 packet held no fill
	int p3_run_ = 0;                                  // fix 229: good decodes since the last failure / break-in
	double p3_q_ = -1; int p3_q_lv_ = -1; bool p3_q_long_ = false;   // fix 229: the last decoded packet's quality reading
	bool rx_full_ = false, p3_full_ok_ = true;        // fix 217: the last packet received held no fill; the full trigger for R armed
	bool p2_quick_s_ = false;                         // fix 217: the first packet after the other end's break-in may get S at once
	int last_rx_metric_ = -1, last_rx_marq_ = 0;      // fix 217: the decode of the packet being answered
	int prev_rx_metric_ = -1;                         // fix 217: the one before
	// Fix 217: S only when the last two packets decoded with a Viterbi metric (corrected bits) at most
	// this (clean channel: 0 at every level and length). The reference unit as receiver asks S only
	// on packets it reads cleanly enough; without a gate our S
	// into a level the noise did not allow cost a T run each time (p2-snr-3: metrics 22-41 on L2 long,
	// S S S T T T and 23 s without a packet; p2-snr3: 15-34 on L3 long).
	static constexpr int kP2SMetric = 4, kP2SMetricLong = 12;
	static constexpr int kP2QuickSMetric = 4;         // fix 217: Viterbi metric of a "clean" short packet (clean channel: 0)
	bool rx_more_ = false, rx_long_ = false, qrt_rx_ = false, qrt_end_sent_ = false;
	int expect_ack_ = 0, rx_fails_ = 0, last_ack_cs_ = p2arq::CS_P;
	std::vector<uint8_t> pending_data_;
	uint8_t pending_status_ = 0;
	// Fix 229: S quality limits [short: fit residual, long: phase-step rms in 1/16 turn][level], at the noise
	// where the reference unit stops asking S at that level (pair runs, see reply_as_irs). 9 = no limit.
	static constexpr double kP3SQual[2][7] = {{9, 9, 0.47, 0.55, 0.46, 0.22, 0}, {9, 9, 9, 1.12, 0.77, 0.43, 0}};
	static constexpr int kP3TDown = 5;                // P3: failures before T, as the reference unit
	// Header toggle: flips with each new packet and restarts at every speed-down
	// (the firmware's sender restarts it there); counter parity otherwise.
	int hdr_flip_ = 0;
	int64_t bk_ans_at_ = -1; int bk_ans_cap_ = 0;
	int64_t a2_ans_at_ = -1; int a2_ans_cap_ = 0;   // fix 229: our A2 answer, chosen when its data has decoded
	mutable double bk_bias_ = 0;                     // the last matched break-in's offset (steps, absolute)   // our answer to a break-in, chosen after its decode (fix 42)
	bool p1_slow_ = false;                          // P1 link at 100 Bd (call answered with CS4)
	uint8_t p1_hdr_ = 0xAA;                         // our set-up packet's header
	bool p1_sd_ = false;                            // our set-up packet was sped down by CS4 (fix 82)
	int hdr_counter() const { return counter_ ^ hdr_flip_; }
	// A speed-down restarts the sender's header toggle. Fix 282 (2026-12-08): landing on SL1 LONG packets it
	// restarts the other way. Those packets carry the toggle in the status-parity template, and the reference
	// firmware answered our restarted SL1 long packet with a repeat request for ever (on air N5TW 2026-12-08
	// after a refused speed-up to SL2, Q 30 times, link lost; in the emulator R for ever after a drop to SL1).
	// Inverted, the emulated unit took it at once.
	void hdr_restart()
	{
		hdr_flip_ = counter_ & 1;
		if (p3_ && p3_long_ && p3_level_ == 1) hdr_flip_ ^= 1;
	}
	// header words per header pulse, P3 levels (tx_words: the header toggle)
	static constexpr int kHdrWords[7] = {0, 0, 6, 14, 16, 18, 18};
	int p3_t_run_ = 0;                                // T's since our last speed-down (0: no T episode)
	bool rx_t_state_ = false;
	int rx_t_run_ = 0;                                // P2 receiver: T's sent since the sender's expected last speed-down
	static constexpr int kP3SpeedUp = 2;              // the firmware's MAXUp (4) - 2 in P3
	static constexpr int kP2SpeedUp = 4;              // the firmware's MAXUp (4) in P2
	bool p2_up_pending_ = false;
	// P2 receiver: failures before our T (experiment, fix 171 measures it; the firmware: 5)
	static int p2_rx_tdown() { static const int v = SIGNUM_KNOB("P2_RX_TDOWN") ? std::atoi(SIGNUM_KNOB("P2_RX_TDOWN")) : 2; return v; }
	int rep_same_ = 0;                                // fix 170: repeats of a held packet answered with one letter
	static constexpr int kRepeatProbe = 4;
	int p2_up_fails_ = 0, p2_up_bad_ = 0, p2_up_from_ = 0, p2_pre_s_ = p2arq::CS_P, p2_req_cs_ = p2arq::CS_S;
	int p2_backoff_[2] = {1, 1};                     // S, R: request after kP2SpeedUp x this many good packets
	int p3_backoff_ = 1;                             // P3 S: request after kP3SpeedUp x this many good packets (fix 65)
	int rx_good_ = 0, rx_up_fails_ = 0;
	bool rx_up_pending_ = false;
	// Fix 293: our receiver's speed-change episode (S pending, T state) belongs to the turn it was asked in. A
	// QRT break-in right after our S left rx_up_pending_ set into the next link, whose first packet (after the
	// A2 answered T) was then answered with the letter from before that S: P, which the sender reads as "one
	// level lower" (fix 48). Cleared at the link's end and wherever a receiving turn starts.
	void rx_episode_clear() { rx_up_pending_ = false; rx_up_fails_ = 0; rx_t_state_ = false; rx_good_ = 0; rep_same_ = 0; }
	// Fix 293: the sender's repeat requests in a row (letters read, none an acknowledgement). Every letter read
	// cleared misses_, so a sender and a receiver that disagree about the acknowledgement letter, both decoding
	// cleanly, repeated one packet for good (the ALSA loopback, 2026-12-22: 8 minutes, ~350 cycles, no timeout).
	// Past MAXErr (timeout_cycles) of them the link ends.
	int tx_rep_run_ = 0;
	int rx_up_from_ = 1;                            // the receive level to fall back to when a speed-up is not taken (fix 81)
	int rx_up_cs_ = p2arq::CS_S;                     // the level request pending (S, or our T/S answer to a break-in: fix 46)
	int rx_pre_s_ = p2arq::CS_P;                         // receiver: we sent T and have had no good packet since
	bool r_pending_ = false;                          // our last acknowledgement was R (length switch pending)
	int r_run_ = 0;                                   // repeated R's since
	double long_cs_off_ = -1;                         // where the receiver's control signal lands in our long cycle
	int p3_up_fails_ = -1;                            // 0: our speed-up on S awaits its first answer, -1: none
	int p3_ans_cs_ = -1;                              // our break-in was answered with this T/S; awaiting the receiver's Q (fix 48)
	bool p3_a2_rx_t_ = false;                         // fix 258: as receiver, the A2 answered (no plain acknowledgement since while last_ack_cs_ is T)
	int p3_pre_s_ = p2arq::CS_P;                      // the receiver's control signal before its S
	bool p3_ = false, p3_first_tx_ = true;
	int p3_level_ = 5, p3_rx_level_ = 5;
	int last_rx_type_ = 0;
	int led_ir_ = 0, led_te_ = 0, led_good_role_ = -1, led_tx_type_ = 0;   // front panel (led_*() above)
	// A packet check's result for the panel statistics: 0 good, 1 error, 2 repeat.
	void pk_count(int r)
	{
		(r == 0 ? pstats_.pk_ok : r == 1 ? pstats_.pk_err : pstats_.pk_rep)++;
		pstats_.q_hist = (pstats_.q_hist << 1) | (r == 0 ? 1u : 0u);
		pstats_.q_n++;
	}
	int led_marq_ = 0;                                    // 1 = decoded by memory ARQ, 2 = a copy added (MARQ-OK / MARQ-IN)
	bool led_rx_data_ = false, led_rx_idle_ = false;
	int64_t led_trk_n_ = -1;
	bool p3_long_ = false;                   // P3 sender: long-cycle packets (the receiver asked with R)
	std::future<p3::RxPacket> p3_fut_;
	// decode margin and back-off (the design notes 2, 3): when each worker finished
	std::shared_ptr<std::atomic<int64_t>> p3_done_, p3l_done_, p2_done_;
	std::shared_ptr<std::atomic<bool>> p2_short_ok_;   // fix 203: the short look's decode found a short packet
	DecodeStats dstats_;
	std::string link_note_;
	bool throttled_ = false;
	int p3_cap_ = 6;                                  // the P3 receive level cap (6: none)
	int64_t cap_hold_ = 0;                            // the cap stays until this sample
	bool late_sl1_logged_ = false;                    // fix 242: logged once per link
	bool tx_step_logged_ = false;                     // test hook TX_TEST_STEP: logged once
	int caps_ = 0;                                    // caps set this link: each one holds twice as long as the last
	int64_t last_cap_at_ = -1;                        // fix 226: the sample of the last cap this link (-1: none)
	static constexpr double kCapGraceS = 8.0;         // fix 226: lateness this soon after a cap does not cap again
	static constexpr double kCapBurstS = 10.0;        // fix 226: caps this close count once for the hold doubling
	static constexpr double kThinMs = 8.0;            // a margin below this: do not climb
	static constexpr double kCapHoldS = 120.0;        // a cap is lifted after this long without trouble (doubled per cap this link, at most 8x)
	static int64_t wall_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	void dstats_push(float v) { dstats_.recent[size_t(dstats_.rn)] = v; dstats_.rn = (dstats_.rn + 1) % int(dstats_.recent.size()); }
	// A decode done `done` (wall ns), its deadline the sample `deadline`: the margin.
	void note_margin(int level, int64_t deadline, int64_t done, bool p3);
	void note_late(int level, bool p3);
	// Fix 264 (on air 2026-11-18, bench Pi 4): ONE late decode capped the receive level for 120 s, and the
	// reference unit, which has no such rule, went on sending the higher levels: nothing decoded, the link
	// starved. The late decodes there were scheduling stalls, not a shortage of compute [measured: underruns
	// of "a period's work took 0.2 ms", the result 86-168 ms after launch while an SL1 decode's own work was
	// ~15 ms, a capture that had just lost 117 ms]. A computer that is too slow is late again on the next
	// packet (one every 1.25 s cycle: two late decodes are ~2.5 s apart), so the back-off now wants EVIDENCE:
	// two late or thin decodes within kEvidenceS (10 s, ~8 cycles), none of them within kHiccupSlipS of an
	// audio stall or underrun (note_audio_slip: the capture lost time or the playback restarted, a cause
	// outside the decode; a stall long enough to make two decodes late is told this way). The first is
	// logged as a hiccup and changes nothing. What the cap then does is as before (fix 226).
	// One history for the short decodes (kind 0, the level cap) and one for the long ones (kind 1, the long
	// ceiling). P3_BACKOFF_OLD=1: every late or thin decode counts at once, the hold 120 s, as before.
	static constexpr double kEvidenceS = 10.0;        // fix 264: two late or thin decodes this close are a shortage
	static constexpr double kHiccupSlipS = 2.0;       // fix 264: a decode this soon after an audio stall is a hiccup, not counted
	static constexpr double kCapHoldFirstS = 60.0;    // fix 264: the first cap of a link holds this long at least (then doubled per cap)
	int64_t ev_at_[2] = {-1, -1};                     // fix 264: the last late or thin decode (kinds 0, 1) that was not a stall's
	static bool backoff_old() { static const bool v = SIGNUM_KNOB("P3_BACKOFF_OLD") != nullptr; return v; }
	bool backoff_evidence(int kind, const std::string &what);
	void cap_to(int lv, const std::string &why);
	// a cap's hold: 120 s, then 240, 480, 960 s for the next caps of the same link (as the
	// speed-up back-off): a computer that is slow all along is not tried every 2 minutes
	// (fix 264: from 60 s, half the link timeout, so a cap that was not needed cannot outlast the link: the
	// caps now come only after evidence, and a computer that is slow all along is back at 120, 240, 480 s)
	double cap_hold_s() const { return (backoff_old() ? kCapHoldS : kCapHoldFirstS) * double(1 << std::min(3, std::max(0, caps_ - 1))); }
	void relax()
	{
		if (p3_cap_ < 6 && n_ >= cap_hold_ && !throttled_) { p3_cap_ = 6; log("P3: computer back-off lifted (keeping up for " + std::to_string(int(cap_hold_s())) + " s)"); }
	}
	p3::RxPacket p3_res_;
	int64_t p3_res_slot_ = -1;
	bool p3_res_late_ = false;
	std::future<RxPacket> sl1_fut_;
	int64_t sl1_slot_ = -1;
	int64_t p3_fut_slot_ = -1;
	// A worker's result: ready now? In real time, whether the worker has finished. On the deterministic simulator
	// link (P2Config::det) the task ran when it was submitted, so the answer depends only on the sample clock: ready
	// once det_decode_s has passed since `since` (the sample it was launched at; -1: not known, at once).
	template <class F> bool fut_ready(const F &f, int64_t since = -1) const
	{
		if (cfg_.det) {
			if (since >= 0 && n_ - since < int64_t(std::lround(cfg_.det_decode_s * cfg_.fs))) return false;
			f.wait();
			return true;
		}
		return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
	}
	// last: destroyed first, finishing its queued decodes while the rest
	// of the station (which they read) still exists
	DecodePool pool_{SIGNUM_DECODE_THREADS};
	// the early P3 timing searches (launch_p3_sync): their own workers, so that searches running
	// below the decodes' priority never hold the workers the decodes, our transmit audio and the
	// looks need (one core: the searches are preempted and take longer).
	DecodePool sync_pool_{std::max(0, SIGNUM_DECODE_THREADS - 1)};
	LoadCounters load_;
	int tx_late_ = 0;   // transmit bursts whose audio the audio loop had to wait for
};

}  // namespace fmodem
