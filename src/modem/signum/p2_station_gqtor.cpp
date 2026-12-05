// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// p2_station_gqtor.cpp: the GQTor waveform mode wired into P2Station — isolated here so the heavy codec/LDPC
// headers (via gqtor_link.hpp) compile in one place. GQTor runs only when gqtor_active_; P1/P2/P3 untouched.
//
// Decode runs on the worker POOL (off the real-time audio thread) so the correlator never underruns playback.
// Two env-gated bring-up modes:
//   * beacon/listen  (GQTOR_BEACON / GQTOR_LISTEN): link-less one-way, proves the waveform over ALSA.
//   * connected ARQ  (GQTOR_CHAT=1 [+ GQTOR_MASTER=1] [+ GQTOR_SEND="text"]): bidirectional stop-and-wait
//     with piggybacked seq/ack and retransmit — a reliable GQTor data link over the aloop bridge.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "signum/p2_station.hpp"

namespace fmodem {

static std::vector<uint8_t> gq_bytes_to_bits(const std::vector<uint8_t> &b, int nbits)
{
	std::vector<uint8_t> bits(size_t(std::max(0, nbits)), 0);
	for (int i = 0; i < nbits; i++) { const int by = i / 8, bit = 7 - (i % 8); if (by < int(b.size())) bits[size_t(i)] = (b[size_t(by)] >> bit) & 1; }
	return bits;
}
static std::vector<uint8_t> gq_bits_to_bytes(const std::vector<uint8_t> &bits)
{
	std::vector<uint8_t> b((bits.size() + 7) / 8, 0);
	for (size_t i = 0; i < bits.size(); i++) if (bits[i]) b[i / 8] |= uint8_t(1 << (7 - (i % 8)));
	return b;
}

// scale a codec waveform to a comfortable int16 level and push it as a TX burst
void P2Station::queue_gqtor(int64_t at)
{
	const int k = gqtor_fr_.info_bits(gqtor_mode_);
	if (k <= 0) return;
	const int nbytes = k / 8;
	std::vector<uint8_t> payload(size_t(nbytes), 0x20);
	if (const char *txt = std::getenv("GQTOR_BEACON")) {
		const std::string s(txt);
		for (int i = 0; i < nbytes && i < int(s.size()); i++) payload[size_t(i)] = uint8_t(s[size_t(i)]);
	}
	std::vector<float> wav = gqtor_fr_.make_tx(gqtor_mode_, gq_bytes_to_bits(payload, k));
	if (wav.empty()) return;
	float pk = 1e-6f; for (float v : wav) pk = std::max(pk, std::fabs(v));
	const float g = 7000.0f / pk;
	for (float &v : wav) v *= g;
	TxBurst tb; tb.start = at; const size_t ns = wav.size(); tb.audio = std::move(wav);
	tx_push(std::move(tb));
	log("[gqtor] TX frame (" + std::to_string(nbytes) + " bytes, " + std::to_string(ns) + " samples)");
}

// the effective ARQ window (blocks per chirp): chat mode forces 1; env GQTOR_WINDOW overrides for testing.
int P2Station::gqtor_eff_window()
{
	int w = cfg_.gqtor_chat ? 1 : cfg_.gqtor_window;    // chat is always stop-and-wait
	// Auto (GQWindow 0, the default), SELF-SETTING by burst DURATION: pack ~kWindowBurstS of data into each over so
	// the turnaround (chirp + listen gap) is amortised on EVERY rung, not only the "fast" ones — a mid rung (frame
	// ~1 s) gets 2-3 blocks, a fast rung (frame ~0.2 s) gets the full 8, a slow rung (frame ~2 s) stays at 1. The
	// cap keeps the data burst ~kWindowBurstS, well short of the 10-17 s multi-block transmission that once
	// monopolised the half-duplex channel and outlasted the engage failsafe (the FORCE_GQ pathology). Both ends
	// compute this from the same agreed rung with no signalling; the receiver sizes its burst wait to match.
	if (w == 0) {
		const int64_t body = gqtor_fr_.frame_body(gqtor_mode_);
		w = (body > 0) ? int(samples(kWindowBurstS) / body) : 1;
	}
	if (const char *e = std::getenv("GQTOR_WINDOW")) { int v = std::atoi(e); if (v >= 1) w = v; }
	if (gqtor_w_cap_ > 0 && w > gqtor_w_cap_) w = gqtor_w_cap_;   // self-adjusting back-off: the policy shrank the window for reliability
	// Cap at 8 blocks/over. Measured on a clean link at SL12: throughput is FLAT (~210 B/s) across window 8..24 —
	// the high-end bottleneck is the half-duplex ARQ cadence (one cumulative ack per over advances ~8 blocks
	// regardless of how many are sent), not the chirp, so a bigger window only lengthens the burst for no gain
	// (and a GQWindow override above this is pointless until that is addressed). Keep 8: amortises the chirp,
	// shortest safe burst. Lifting the high end needs streaming/piggyback ACK or fixing big-N multi-block decode.
	w = w < 1 ? 1 : (w > 8 ? 8 : w);
	return w;
}

// Guaranteed-escape watchdog (owner's idea, 2026-12-04). If the link makes NO PROGRESS (window base / receive
// sequence not advancing) for kWatchdogS despite being engaged, the current rung is too fast for the conditions.
// Recover a STUCK link by resetting to the DETERMINISTIC robust floor (the most-robust agreed rung), NOT by
// stepping down one rung relative to our current rung. A relative step-down is the trap: after an overshoot the
// two ends sit one rung APART (the initiator stayed put, the follower was briefly high), and "each steps one below
// itself" keeps them one apart forever — a lockstep march to the floor that delivers nothing. The floor is the
// same rung at BOTH ends (computed from the shared agreed set, no coordination), so offset ends CONVERGE there and
// the floor is the most robust rung so it always carries. We then re-CLIMB on goodput, bounded by the learned
// ceiling, which we ratchet DOWN to the rung we got stuck on — so repeated stalls settle the link just below the
// marginal rung instead of oscillating or marching. "Progress" (not "decode") is the trigger: a marginal rung
// decodes sporadically but makes no window progress. Returns true if it moved.
bool P2Station::gqtor_step_down(const std::string &why)
{
	// Dead-link safety net: every reset/hold here with NO genuine progress since the last one bumps this counter
	// (real delivery/ack clears it, at the ack/rx-advance points). If recovery keeps firing without the link ever
	// moving a byte, the channel is below GQTor's usable range for sustained ARQ — disconnect CLEANLY rather than
	// wedge silently forever. The operator / P3 layer can then retry. At clean/15/20 dB recovery delivers between
	// resets so this never trips; it catches the very-marginal case (~10 dB) where the two ends cannot hold a rung.
	if (++gqtor_stall_resets_ >= kDeadResets) {
		disconnect("GQTor: no progress through repeated recovery — channel below usable range; disconnecting");
		return false;
	}
	// Ratchet the ceiling down to (at most) the rung we got stuck on: it is too fast for the channel right now.
	if (gqtor_rung_ceiling_ == 0 || signum::gqtor::rung_index(gqtor_mode_) <= signum::gqtor::rung_index(gqtor_rung_ceiling_))
		gqtor_rung_ceiling_ = gqtor_mode_;
	// The deterministic floor = the most robust agreed rung in the ROBUST-DATA range, i.e. the most-robust rung
	// whose profile is not "weak". The deep "weak" rungs (SL1-SL4) are not ARQ-usable yet: SL1 has no room for a
	// data frame after the 5-byte header at all, and SL2-SL4 are so slow that a single frame+ack round-trip can
	// outlast the no-progress watchdog, so a reset there trips the watchdog again at once ("no progress at the
	// floor"). They await the deep-floor DSP work (roadmap). The practical data floor is the most-robust "general"
	// rung (SL5). Both ends compute the same one from the shared agreed set, so offset ends converge on a rung that
	// actually moves bytes and that the watchdog can time.
	int floor = 0;
	for (int id : gqtor_agreed_) {
		const auto *m = signum::gqtor::mode(id);
		if (!m || std::strcmp(m->profile, "weak") == 0) continue;   // skip the deep weak rungs (not ARQ-usable yet)
		if (gqtor_fr_.info_bits(id) / 8 - 5 <= 0) continue;          // and anything with no data room after the header
		if (signum::gqtor::rung_index(id) < 0) continue;
		if (floor == 0 || signum::gqtor::rung_index(id) < signum::gqtor::rung_index(floor)) floor = id;
	}
	if (floor == 0) floor = gqtor_mode_;                      // no robust data rung agreed (shouldn't happen): hold where we are
	if (floor == gqtor_mode_) {                                // already at the robust data floor and STILL stuck
		// Hold at the floor and KEEP THE SENDER ALIVE here: the two ends reset to this same floor independently and
		// up to a watchdog period apart, so when this end arrives first its peer may still be elsewhere — we must
		// keep resending at the floor (not go idle) so that once the peer also lands here the exchange resumes.
		log("[gqtor] " + why + ": no progress at the robust floor rung " + std::to_string(gqtor_mode_) + " — holding at the floor, keeping the sender alive");
		gqtor_last_progress_ = n_;                             // rearm the watchdog window
		if (gqtor_conn_ && !gqtor_kick_pending_ && !gqtor_tx_pending_.empty()) { gqtor_kick_pending_ = true; schedule(n_ + samples(0.3), EV_GQTOR_TX, -2, 0); }
		return false;
	}
	log("[gqtor] " + why + " -> reset to robust floor rung " + std::to_string(gqtor_mode_) + " -> " + std::to_string(floor) + " (ceiling " + std::to_string(gqtor_rung_ceiling_) + "); re-climb from here");
	gqtor_mode_ = floor;
	gqtor_rung_alt_ = 0; gqtor_rung_trial_until_ = 0; gqtor_switch_to_ = 0; gqtor_switch_tries_ = 0;
	gqtor_follow_revert_rung_ = 0; gqtor_follow_at_ = 0;
	gqtor_w_cap_ = 0; gqtor_climb_backoff_ = 1;
	gqtor_retx_run_ = 0; gqtor_clean_run_ = 0; gqtor_decode_fail_ = 0;
	gqtor_sent_len_.clear();
	gqtor_last_progress_ = n_; gqtor_last_decode_ = n_;
	gqtor_adapt_hold_ = n_ + samples(8.0);
	// Re-kick the TX: a watchdog reset fires from rx_poll with NO received frame to reply to, so (unlike the
	// adopt/commit paths, which resend via the reply) nothing would resend the unacked tail at the new rung and the
	// sender would sit idle, holding forever. Nudge the send path (the newly-typed-text kick) to re-chunk and go.
	if (gqtor_conn_ && !gqtor_kick_pending_ && !gqtor_tx_pending_.empty()) { gqtor_kick_pending_ = true; schedule(n_ + samples(0.3), EV_GQTOR_TX, -2, 0); }
	return true;
}

void P2Station::gqtor_watchdog()
{
	if (!gqtor_active_ || !gqtor_conn_ || !gqtor_estab_ || gqtor_agreed_.empty()) return;
	if (gqtor_switch_to_ != 0) return;                         // a coordinated (up) switch is in flight; let it run/abort
	// Fast unwind of an unconfirmed upward climb-follow (BEFORE the 25 s watchdog, so the two ends can never march
	// down in lockstep). If we followed a climb UP and have made progress since, the climb took — keep the rung.
	// If not, and kFollowRevertS has passed, the initiator could not confirm us there: step back to the old rung
	// (where the initiator never stopped transmitting), learning the target as a ceiling, and reconverge at once.
	if (gqtor_follow_revert_rung_ != 0) {
		if (gqtor_last_progress_ > gqtor_follow_at_) { gqtor_follow_revert_rung_ = 0; }
		else if (n_ - gqtor_follow_at_ > samples(kFollowRevertS)) {
			const int old = gqtor_follow_revert_rung_;
			log("[gqtor] climb-follow to rung " + std::to_string(gqtor_mode_) + " never confirmed; reverting to rung " + std::to_string(old) + " (ceiling " + std::to_string(gqtor_mode_) + ")");
			gqtor_rung_ceiling_ = gqtor_mode_;
			gqtor_follow_revert_rung_ = 0;
			gqtor_mode_ = old;
			gqtor_rung_alt_ = 0; gqtor_rung_trial_until_ = 0;
			gqtor_w_cap_ = 0; gqtor_climb_backoff_ = std::min(gqtor_climb_backoff_ * 2, 16);
			gqtor_retx_run_ = 0; gqtor_clean_run_ = 0; gqtor_decode_fail_ = 0;
			gqtor_sent_len_.clear();
			gqtor_last_progress_ = n_; gqtor_last_decode_ = n_;
			gqtor_adapt_hold_ = n_ + samples(8.0);
			if (gqtor_conn_ && !gqtor_kick_pending_ && !gqtor_tx_pending_.empty()) { gqtor_kick_pending_ = true; schedule(n_ + samples(0.3), EV_GQTOR_TX, -2, 0); }   // re-kick: no received frame drove this revert
			return;
		}
	}
	if (gqtor_last_progress_ == 0 || n_ - gqtor_last_progress_ <= samples(kWatchdogS)) return;
	gqtor_step_down("watchdog: no progress for " + std::to_string(int(kWatchdogS)) + "s");
}

// In-link rung adaptation (Stage 3 policy). Climb one rung after a sustained clean run at the current rung; the
// drop side lives in the retransmit path (p2_station_8). Both call gqtor_request_rung(), so the confirmed switch
// does the actual coordination. Env-gated (GQTOR_ADAPT) during alpha; becomes default-on once validated on air.
void P2Station::gqtor_adapt()
{
	static const bool on = std::getenv("GQTOR_ADAPT") != nullptr;
	if (!on || !gqtor_active_ || !gqtor_conn_ || gqtor_agreed_.empty()) return;
	if (gqtor_switch_to_ != 0 || gqtor_rung_trial_until_ > n_) return;      // never adapt mid-switch
	if (n_ < gqtor_adapt_hold_) return;                                     // let a freshly-changed rung settle first
	if (gqtor_clean_run_ >= kGqClimb * gqtor_climb_backoff_) {
		// Self-adjusting window: if we had shrunk it for reliability, restore it (one step) on a clean run BEFORE
		// trying a faster rung — more window at the current rung is cheaper and safer than a rung change.
		if (gqtor_w_cap_ > 0) {
			gqtor_w_cap_ *= 2;
			if (gqtor_w_cap_ >= 8) gqtor_w_cap_ = 0;   // reached full auto
			log("[gqtor] adapt: clean -> grow window" + (gqtor_w_cap_ ? " to " + std::to_string(gqtor_w_cap_) : " to full") + " at rung " + std::to_string(gqtor_mode_));
			gqtor_clean_run_ = 0;
			return;
		}
		const int nxt = signum::gqtor::next_rung(gqtor_agreed_, gqtor_mode_, +1);
		// Respect the learned ceiling: never climb back to (or above) a rung the watchdog found unsustainable.
		if (gqtor_rung_ceiling_ != 0 && nxt != gqtor_mode_ && signum::gqtor::rung_index(nxt) >= signum::gqtor::rung_index(gqtor_rung_ceiling_)) return;
		if (nxt != gqtor_mode_) {
			log("[gqtor] adapt: " + std::to_string(gqtor_clean_run_) + " clean -> climb rung " + std::to_string(gqtor_mode_) + " -> " + std::to_string(nxt));
			gqtor_request_rung(nxt);
			gqtor_clean_run_ = 0;
		} else if (gqtor_climb_backoff_ > 1 && gqtor_clean_run_ >= 4 * kGqClimb) {
			gqtor_climb_backoff_ = std::max(1, gqtor_climb_backoff_ / 2);   // long clean run at the ceiling: relax the hysteresis
			gqtor_clean_run_ = 0;
		}
	}
}

// Begin a confirmed rung change to `id` (approach A). The policy — or a test trigger — calls this. We keep
// sending data at the current rung, drain the window, then send SWITCH(id) frames (gqtor_arq_tx handles the
// sequencing) until we hear the peer transmit at `id`, at which point gqtor_arq_rx_frame commits us to it.
void P2Station::gqtor_request_rung(int id)
{
	if (!gqtor_active_ || !gqtor_conn_ || id == gqtor_mode_ || gqtor_switch_to_ != 0) return;
	if (!signum::gqtor::mode(id)) return;
	gqtor_switch_to_ = id;
	gqtor_switch_tries_ = 0;
	gqtor_rung_alt_ = id;                           // trial {current, target} so we hear the peer's reply at either rung
	gqtor_rung_trial_until_ = n_ + samples(kRungTrialS);
	log("[gqtor] requesting rung change " + std::to_string(gqtor_mode_) + " -> " + std::to_string(id));
}

// Send ONE SWITCH(gqtor_switch_to_) control frame at the CURRENT rung. len-field 0x7e marks it; the target rung
// rides in byte 3. Retransmitted on the EV_GQTOR_TX timer until the peer is heard at the target rung.
void P2Station::gqtor_send_switch(int64_t at)
{
	// A SWITCH is only ever a CLIMB (downshifts are raw steps, not SWITCHes). Send it at the CURRENT rung: the
	// receiver is sized for it and decodes the small SWITCH frame there, then follows to the (faster) target and
	// both move together, the target data correctly sized at both ends. The target rung rides in byte 3.
	const int srung = gqtor_mode_;
	const int k = gqtor_fr_.info_bits(srung);
	const int nbytes = k / 8;
	if (nbytes < 6) { gqtor_switch_to_ = 0; return; }   // no room for seq/ack/flags/target + crc: abandon the switch
	if (++gqtor_switch_tries_ > 12) {                   // the peer never followed the climb within the retry budget
		// The target rung could not be confirmed (peer unreachable there). Set it as the ceiling so we don't keep
		// re-attempting the same unsustainable climb, and stay put. The initiator never left the current rung, so
		// there is nothing to unwind here; a follower stranded at the target walks itself back down via its watchdog.
		log("[gqtor] SWITCH (climb) to rung " + std::to_string(gqtor_switch_to_) + " not followed after " + std::to_string(gqtor_switch_tries_) + " tries; abandoning, ceiling " + std::to_string(gqtor_switch_to_));
		gqtor_rung_ceiling_ = gqtor_switch_to_;
		gqtor_switch_to_ = 0; gqtor_switch_tries_ = 0;
		gqtor_last_progress_ = n_;                      // rearm: the climb attempt sent SWITCHes, not data — not a stuck link (prevents a spurious watchdog march off-by-one from the peer)
		gqtor_adapt_hold_ = n_ + samples(8.0);
		return;
	}
	std::vector<uint8_t> payload(size_t(nbytes), 0x20);
	payload[0] = uint8_t(gqtor_tx_base_);
	payload[1] = uint8_t(gqtor_rx_next_);
	payload[2] = uint8_t(0x7e | (gqtor_estab_ ? 0x80 : 0));   // SWITCH sentinel (data len is always < 0x7e; 0x7f is QRT)
	payload[3] = uint8_t(gqtor_switch_to_);
	const uint16_t crc = crc16_ccitt_reflected(payload.data(), size_t(nbytes - 2));
	payload[size_t(nbytes - 2)] = uint8_t(crc >> 8);
	payload[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
	std::vector<std::vector<uint8_t>> infos{ gq_bytes_to_bits(payload, k) };
	std::vector<float> wav = gqtor_fr_.make_tx_multi(srung, infos);
	if (wav.empty()) return;
	float pk = 1e-6f; for (float v : wav) pk = std::max(pk, std::fabs(v));
	for (float &v : wav) v *= 7000.0f / pk;
	TxBurst tb; tb.start = at; tb.audio = std::move(wav);
	const int64_t frame = int64_t(tb.audio.size());
	tx_push(std::move(tb));
	gqtor_tx_at_ = at;
	gqtor_waiting_ = true;                          // keep the retransmit timer alive until the peer follows
	gqtor_rung_trial_until_ = std::max(gqtor_rung_trial_until_, n_ + samples(kRungTrialS));
	const int64_t reply = int64_t(gqtor_fr_.pre_n) + gqtor_fr_.frame_body(srung);
	schedule(at + frame + reply + samples(gqtor_tx_lead_ ? 1.2 : 2.2), EV_GQTOR_TX, at, 0);
	log("[gqtor] SWITCH -> rung " + std::to_string(gqtor_switch_to_) + " sent (at rung " + std::to_string(srung) + ")");
}

// connected ARQ, go-back-N: one transmission = ONE chirp + up to W frames (the send window) back-to-back.
// Each frame = [seq][ack][len][data...pad...][crc16]. seq numbers DATA chunks of gqtor_tx_pending_ from the
// window base; ack = our next-expected seq (cumulative). W>1 amortises the chirp and carries W chunks per
// ack-round; W=1 is plain stop-and-wait.
void P2Station::gqtor_arq_tx(int64_t at)
{
	const int k = gqtor_fr_.info_bits(gqtor_mode_);
	if (k <= 0) return;
	const int nbytes = k / 8, cap = nbytes - 5;
	if (cap <= 0) return;                          // too-deep rung: no room for data after seq/ack/crc — do NOT go
	                                               // active (it would never transmit a burst -> keepalive failsafe disconnect)
	gqtor_active_ = true;                          // sending a GQTor frame engages GQTor (master-side upgrade)
	// Test one-shot (GQTOR_SWITCH_TEST=<rung>): after the link is cleanly carrying, trigger a single rung change
	// so the confirmed-switch mechanism can be exercised in isolation on the sim.
	if (const char *e = std::getenv("GQTOR_SWITCH_TEST"))
		if (!gqtor_switch_tested_ && gqtor_switch_to_ == 0 && gqtor_estab_ && gqtor_clean_run_ >= 12) { gqtor_switch_tested_ = true; gqtor_request_rung(std::atoi(e)); }
	gqtor_adapt();                                 // in-link rung adaptation (climb); may set gqtor_switch_to_
	// A rung change is pending: send SWITCH frames at the current rung (not data) until the peer follows. Do NOT
	// wait for the window to drain first — a back-off happens precisely because the current rung is failing and
	// may never drain. The unacked tail stays in gqtor_tx_pending_ and is re-chunked at the new rung after the
	// commit (which clears gqtor_sent_len_), re-sent from the window base; the peer discards any duplicates.
	if (gqtor_switch_to_ != 0) { gqtor_send_switch(at); return; }
	const int W = gqtor_eff_window();
	// Bite off NEW fixed chunks from the unframed tail of the pending buffer, up to W outstanding. Once a seq's
	// chunk length is recorded it NEVER changes, even as the user types more — so a resend carries the same
	// bytes and an ack erases exactly what that seq carried (the old fixed-cap erase lost freshly-typed bytes).
	if (cap > 0 && gqtor_switch_to_ == 0) {
		int framed = 0; for (int n : gqtor_sent_len_) framed += n;
		while (int(gqtor_sent_len_.size()) < W && framed < int(gqtor_tx_pending_.size())) {
			const int take = std::min(cap, int(gqtor_tx_pending_.size()) - framed);
			gqtor_sent_len_.push_back(take); framed += take;
		}
	}
	const int nf = std::max(1, int(gqtor_sent_len_.size()));   // >=1 so an idle burst still carries the ack
	std::vector<std::vector<uint8_t>> infos;
	infos.reserve(size_t(nf));
	int off = 0;
	for (int j = 0; j < nf; j++) {
		std::vector<uint8_t> payload(size_t(nbytes), 0x20);
		payload[0] = uint8_t(gqtor_tx_base_ + j);        // seq of this data chunk (window base + j)
		payload[1] = uint8_t(gqtor_rx_next_);            // cumulative ack: the next seq we expect
		const int nd = (j < int(gqtor_sent_len_.size())) ? gqtor_sent_len_[size_t(j)] : 0;
		payload[2] = uint8_t(nd | (gqtor_estab_ ? 0x80 : 0));   // bit7 = "I have heard you" (established); nd <= cap < 128
		for (int i = 0; i < nd; i++) payload[size_t(3 + i)] = uint8_t(gqtor_tx_pending_[size_t(off + i)]);
		off += nd;
		const uint16_t crc = crc16_ccitt_reflected(payload.data(), size_t(nbytes - 2));
		payload[size_t(nbytes - 2)] = uint8_t(crc >> 8);
		payload[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
		infos.push_back(gq_bytes_to_bits(payload, k));
	}
	std::vector<float> wav = gqtor_fr_.make_tx_multi(gqtor_mode_, infos);
	if (wav.empty()) return;
	float pk = 1e-6f; for (float v : wav) pk = std::max(pk, std::fabs(v));
	const float g = 7000.0f / pk;
	for (float &v : wav) v *= g;
	TxBurst tb; tb.start = at; tb.audio = std::move(wav);
	const int64_t frame = int64_t(tb.audio.size());
	tx_push(std::move(tb));
	gqtor_tx_at_ = at;
	gqtor_waiting_ = !gqtor_sent_len_.empty();     // waiting for an ack only if we actually have data frames out
	// Retransmit timeout: if no valid reply advances the window, EV_GQTOR_TX fires and resends from base.
	// The listen gap after our burst must fit the PEER'S REPLY — one reply burst plus the time it needs to
	// detect our burst ended, decode, and key up — or we retransmit ON TOP of its ack and never hear it (the
	// half-duplex collision that stalled slow rungs: a ~2 s frame with a fixed 2.5 s gap keyed up ~0.2 s into
	// the follower's reply, so the window never advanced). So SCALE the gap with the actual burst length:
	// reply ≈ one frame (pre + body), plus a fixed detect/decode/turnaround margin. The lead waits the
	// minimum; the follower waits ~1 s longer so the two cadences cannot resonate (both keying at once).
	const int64_t reply_burst = int64_t(gqtor_fr_.pre_n) + gqtor_fr_.frame_body(gqtor_mode_);   // the peer's ack burst
	const int64_t listen = reply_burst + samples(gqtor_tx_lead_ ? 1.2 : 2.2);
	schedule(at + frame + listen, EV_GQTOR_TX, at, 0);   // ref = this burst's send time (stale timeouts ignored)
	log("[gqtor] ARQ TX base " + std::to_string(gqtor_tx_base_) + " ack " + std::to_string(gqtor_rx_next_) + " (" + std::to_string(nf) + " frame(s), window " + std::to_string(W) + ")");
}

// QRT on an engaged GQTor link: send a disconnect frame to the peer (3 copies behind one chirp, since there
// is no ACK), then tear down locally once the burst has gone out. The peer sees the 0x7f sentinel and drops.
void P2Station::gqtor_qrt()
{
	const int k = gqtor_fr_.info_bits(gqtor_mode_);
	int64_t dur = int64_t(samples(0.3));
	if (k > 0) {
		const int nbytes = k / 8;
		std::vector<std::vector<uint8_t>> infos;
		for (int r = 0; r < 3; r++) {
			std::vector<uint8_t> p(size_t(nbytes), 0x20);
			p[0] = uint8_t(gqtor_tx_base_);
			p[1] = uint8_t(gqtor_rx_next_);
			p[2] = uint8_t(0x7f | (gqtor_estab_ ? 0x80 : 0));   // 0x7f (low 7) = QRT sentinel
			const uint16_t crc = crc16_ccitt_reflected(p.data(), size_t(nbytes - 2));
			p[size_t(nbytes - 2)] = uint8_t(crc >> 8);
			p[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
			infos.push_back(gq_bytes_to_bits(p, k));
		}
		std::vector<float> wav = gqtor_fr_.make_tx_multi(gqtor_mode_, infos);
		if (!wav.empty()) {
			float pk = 1e-6f; for (float v : wav) pk = std::max(pk, std::fabs(v));
			const float g = 7000.0f / pk; for (float &v : wav) v *= g;
			dur = int64_t(wav.size());
			TxBurst tb; tb.start = n_ + samples(0.05); tb.audio = std::move(wav); tx_push(std::move(tb));
		}
	}
	log("[gqtor] QRT: sent disconnect to peer; tearing down after the burst");
	schedule(n_ + dur + samples(0.6), EV_GQTOR_TX, -3, 0);   // local teardown once the QRT burst has gone out
}

// Process ONE CRC-checked ARQ frame: slide our send window by the peer's cumulative ack, and deliver the
// peer's in-order data. No reply here — gqtor_rx_poll sends one reply burst after the whole received burst.
// Returns true if in-order data was delivered to the host.
bool P2Station::gqtor_arq_rx_frame(const std::vector<uint8_t> &by, int id)
{
	const int nbytes = gqtor_fr_.info_bits(id) / 8;   // parse at the rung this frame DECODED at (may differ from gqtor_mode_ mid-switch)
	if (int(by.size()) < nbytes || nbytes < 5) return false;
	const uint16_t got = uint16_t((uint16_t(by[size_t(nbytes - 2)]) << 8) | by[size_t(nbytes - 1)]);
	const uint16_t want = crc16_ccitt_reflected(by.data(), size_t(nbytes - 2));
	if (got != want) return false;                 // bit errors: ignore; go-back-N resends
	gqtor_active_ = true;                           // a valid GQTor frame engages GQTor (slave-side upgrade)
	gqtor_conn_ = true;
	gqtor_switching_ = false;                        // GQTor is now engaged: leave the "switching" suppression
	gqtor_estab_ = true; gqtor_ka_ = 0;             // the GQTor link is confirmed up (peer frame decoded) — stop the upgrade failsafe
	if (gqtor_last_progress_ == 0) gqtor_last_progress_ = n_;   // arm the watchdog from first contact (so a link stuck from the start still resets)
	const int cap = nbytes - 5;
	const uint8_t pseq = by[0], pack = by[1];
	const int lenfield = int(by[2] & 0x7f);
	gqtor_peer_estab_ = (by[2] & 0x80) != 0;        // the peer has heard us: we can stop re-acking
	// slide our send window: pack = the next seq the peer expects, so every seq before it is acked. Erase
	// EXACTLY the bytes that acked seq carried (from gqtor_sent_len_), not a fixed chunk — otherwise freshly
	// typed bytes appended after the frame was built get discarded unsent. (Runs for data, SWITCH and QRT alike.)
	// Only honour an ack that is within what we actually have outstanding: a cumulative ack more than
	// `sent_len_` seqs ahead of base cannot be real (CRC-passing but corrupt `pack`), and sliding on it would
	// erase un-acked / freshly-typed pending bytes. Ignore such a frame's ack rather than lose data.
	if (uint8_t(pack - uint8_t(gqtor_tx_base_)) <= gqtor_sent_len_.size())
		for (int guard = 0; uint8_t(gqtor_tx_base_) != pack && !gqtor_sent_len_.empty() && guard < 64; guard++) {
			const int n = gqtor_sent_len_.front(); gqtor_sent_len_.pop_front();
			gqtor_tx_pending_.erase(0, size_t(std::min(n, int(gqtor_tx_pending_.size()))));
			gqtor_tx_base_++;
			gqtor_clean_run_++; gqtor_acked_bytes_ += n;   // rung-adaptation signal: a frame acked cleanly
			gqtor_retx_run_ = 0;                           // window progress: clear the no-progress retransmit run
			gqtor_last_progress_ = n_; gqtor_stall_resets_ = 0;   // watchdog: the send window advanced (genuine progress clears the dead-link counter)
		}
	gqtor_waiting_ = !gqtor_sent_len_.empty();
	// Rung change (initiator): we hear the peer at the TARGET rung => it has switched => commit to it.
	if (gqtor_switch_to_ != 0 && id == gqtor_switch_to_) {
		log("[gqtor] peer now at rung " + std::to_string(id) + "; committing rung change");
		gqtor_rung_alt_ = gqtor_mode_;                 // keep the old rung as the trial-other for a short grace
		gqtor_mode_ = gqtor_switch_to_;
		gqtor_switch_to_ = 0;
		gqtor_rung_trial_until_ = n_ + samples(kRungTrialS);
		gqtor_adapt_hold_ = n_ + samples(8.0); gqtor_w_cap_ = 0;   // grace + full window on the fresh rung
		gqtor_retx_run_ = 0; gqtor_clean_run_ = 0;     // judge the new rung on its own fresh evidence
		gqtor_switch_tries_ = 0;
		gqtor_sent_len_.clear();                       // re-chunk the unacked tail (gqtor_tx_pending_ from base) at the NEW rung's cap
	}
	if (lenfield == 0x7f) { log("[gqtor] peer sent QRT; disconnecting"); disconnect("GQTor QRT from peer"); return true; }   // 0x7f sentinel (real len <= cap < 0x7e)
	if (lenfield == 0x7e) {                          // SWITCH to rung by[3] (receiver follows)
		const int target = (nbytes > 3) ? int(by[3]) : 0;
		if (target != 0 && target != gqtor_mode_ && signum::gqtor::mode(target)) {
			log("[gqtor] peer SWITCH -> rung " + std::to_string(target) + "; following");
			// If this is a climb UP, arm the fast revert: if the initiator cannot confirm us at the target (the
			// rung is too fast) it abandons and stays put, which would strand us one rung high and march both ends
			// to the floor. gqtor_follow_at_ + kFollowRevertS unwinds us back to the old rung first (see watchdog).
			if (signum::gqtor::rung_index(target) > signum::gqtor::rung_index(gqtor_mode_)) {
				gqtor_follow_revert_rung_ = gqtor_mode_; gqtor_follow_at_ = n_;
			} else { gqtor_follow_revert_rung_ = 0; }
			gqtor_rung_alt_ = gqtor_mode_;             // still trial the old rung: SWITCH retransmits arrive on it
			gqtor_mode_ = target;
			gqtor_rung_trial_until_ = n_ + samples(kRungTrialS);
			gqtor_adapt_hold_ = n_ + samples(8.0);     // grace after following a switch (if WE also run the policy)
			gqtor_retx_run_ = 0; gqtor_clean_run_ = 0;
		}
		gqtor_force_reply_ = true;                     // reply at the (new) rung so the initiator hears us there and commits
		return false;
	}
	// Follow the peer DOWN (fast path for convergence): outside any coordinated climb/trial, if we just decoded a
	// peer DATA frame at a MORE ROBUST rung than ours, the peer has raw-stepped down (watchdog or W=1 back-off) and
	// we are stranded above it — join it at once instead of waiting out our own 25 s watchdog. Down only; a climb is
	// always driven by the explicit SWITCH above, never a stray decode.
	if (gqtor_switch_to_ == 0 && gqtor_rung_trial_until_ <= n_ && id != gqtor_mode_
	    && signum::gqtor::rung_index(id) >= 0 && signum::gqtor::rung_index(id) < signum::gqtor::rung_index(gqtor_mode_)) {
		log("[gqtor] following peer down to rung " + std::to_string(id));
		gqtor_rung_ceiling_ = gqtor_mode_;             // the rung we are leaving is too fast; match the peer's ceiling
		gqtor_mode_ = id;
		gqtor_rung_alt_ = 0; gqtor_w_cap_ = 0; gqtor_climb_backoff_ = 1;
		gqtor_retx_run_ = 0; gqtor_clean_run_ = 0; gqtor_decode_fail_ = 0;
		gqtor_sent_len_.clear();
		gqtor_adapt_hold_ = n_ + samples(8.0); gqtor_last_progress_ = n_; gqtor_last_decode_ = n_;
	}
	const int len = std::min(cap, lenfield);
	if (len > 0) gqtor_rx_data_seen_ = true;        // a data-bearing frame (new OR duplicate): we owe the sender an ack so a lost ack self-heals
	// deliver the peer's data only in order (go-back-N); len==0 is an ack-only / keepalive frame
	bool delivered = false;
	if (len > 0 && pseq == uint8_t(gqtor_rx_next_)) {
		std::string t; for (int i = 0; i < len; i++) t += char(by[size_t(3 + i)]);
		rx_ += t;                                   // deliver to the host (pty/telnet/GUI read rx_)
		std::string show; for (char c : t) show += (uint8_t(c) >= 32 && uint8_t(c) < 127) ? c : '?';
		log("[gqtor] RX text (seq " + std::to_string(pseq) + "): \"" + show + "\"");
		gqtor_rx_next_++;
		delivered = true;
		gqtor_last_progress_ = n_; gqtor_stall_resets_ = 0;   // watchdog: new in-order data delivered (genuine progress clears the dead-link counter)
	}
	// front panel Traffic/Error: a decoded GQTor frame is a good check, so show green while data arrives and
	// neutral on an ack-only/keepalive — never leave the stale P3 red (2) that the switch froze on the slave.
	led_te_ = (len > 0 && delivered) ? 1 : 0;
	led_ir_ = 0;
	return delivered;
}

void P2Station::gqtor_rx_poll()
{
	// switching mode failsafe: if GQTor never engages, revert to P3 rather than stay mute forever
	if (gqtor_switching_ && !gqtor_active_ && n_ - gqtor_switch_at_ > samples(15.0)) {
		gqtor_switching_ = false;
		log("[gqtor] switch did not engage in time; reverting to P3");   // bounds P3 discarded on a lost escalation-S; still > the slowest robust-rung engage
	}
	gqtor_watchdog();   // guaranteed escape: reset a stuck link to the robust entry rung (coordination-free)
	// Rung-change transition over: stop trial-decoding the old rung. If we initiated a switch that the peer never
	// followed within the window, abandon it and go back to single-rung on the rung we are still committed to.
	if (gqtor_rung_trial_until_ != 0 && n_ >= gqtor_rung_trial_until_) {
		if (gqtor_switch_to_ != 0) {
			// An initiated CLIMB that the peer never confirmed. Learn the target as a ceiling so we don't retry it,
			// and REARM the no-progress clock: we spent the trial sending SWITCH frames (not data), which is not a
			// stuck link — without this rearm the watchdog fires the instant the climb ends and marches us down,
			// one rung off from the peer, into a lockstep descent to the floor.
			log("[gqtor] rung change to " + std::to_string(gqtor_switch_to_) + " not followed; abandoning (ceiling " + std::to_string(gqtor_switch_to_) + ")");
			gqtor_rung_ceiling_ = gqtor_switch_to_;
			gqtor_switch_to_ = 0; gqtor_switch_tries_ = 0;
			gqtor_last_progress_ = n_; gqtor_adapt_hold_ = n_ + samples(8.0);
			gqtor_climb_backoff_ = std::min(gqtor_climb_backoff_ * 2, 16);
		}
		gqtor_rung_trial_until_ = 0; gqtor_rung_alt_ = 0;
	}
	// 1) collect a finished async burst decode, process every block, then reply ONCE
	if (gqtor_dec_.valid() && gqtor_dec_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		const signum::gqtor::DecodedBurst br = gqtor_dec_.get();
		gqtor_dec_ = {};
		gqtor_rx_fed_ = gqtor_snap_base_ + br.consumed;
		bool any = false, delivered = false;
		gqtor_rx_data_seen_ = false;
		for (const auto &d : br.blocks) {
			if (!d.ok) continue;
			if (gqtor_conn_) { delivered = gqtor_arq_rx_frame(gq_bits_to_bytes(d.info), br.id) || delivered; any = true; }
			else {
				const std::vector<uint8_t> by = gq_bits_to_bytes(d.info);
				std::string t; for (uint8_t c : by) if (c >= 32 && c < 127) t += char(c);
				while (!t.empty() && t.back() == ' ') t.pop_back();
				log("[gqtor] RX decoded: \"" + t + "\"");
			}
		}
		if (any) { gqtor_last_decode_ = n_; gqtor_decode_fail_ = 0; }   // decoded something: not starved, not failing
		else gqtor_decode_fail_++;                      // a burst produced no valid frame: cue to widen (marginal rung)
		// Reply when there is a reason: the burst CARRIED DATA (new or duplicate — a cumulative re-ack is cheap
		// and idempotent, and without it a single lost ack deadlocks go-back-N forever), we have data to send,
		// the peer has not yet confirmed it heard us, OR a SWITCH just arrived (reply at the new rung so the
		// initiator hears us there and commits). Stay quiet only on a pure ack-only/keepalive burst, so idle.
		if (gqtor_conn_ && ((any && (delivered || gqtor_rx_data_seen_ || !gqtor_tx_pending_.empty() || !gqtor_peer_estab_)) || gqtor_force_reply_))
			gqtor_reply_or_defer();
		gqtor_force_reply_ = false;
	}
	// 2) launch a new burst decode if none in flight and a COMPLETE burst is buffered. A transmission is one
	// chirp + up to W blocks back-to-back, then the sender goes quiet (half-duplex). We must not decode after
	// only the first block has arrived — that would consume the chirp and strand blocks 2..W (they carry no
	// chirp of their own). So wait until the burst has finished arriving: the most recent block-time of audio
	// has gone quiet relative to the burst (its end), or a safety cap is hit. Then one find_decode_burst grabs
	// every block in the burst.
	if (!gqtor_dec_.valid()) {
		// Size the capture for the SLOWEST candidate rung: during a rung-change trial we also decode the "other"
		// rung (gqtor_rung_alt_), and a slower rung's burst is LONGER — sizing `need`/cap/tail-quiet to the current
		// rung only would declare the burst done before a slower candidate's burst was fully buffered, so it never
		// decoded (the cross-rung-decode failure behind the transition stalls). Steady state has no trial, so body
		// is just the current rung and nothing changes.
		int body = gqtor_fr_.frame_body(gqtor_mode_);
		if (gqtor_rung_trial_until_ > n_ && gqtor_rung_alt_ != 0 && gqtor_rung_alt_ != gqtor_mode_)
			body = std::max(body, gqtor_fr_.frame_body(gqtor_rung_alt_));
		const int64_t need = gqtor_fr_.pre_n + body;
		if (gqtor_rx_fed_ > n_) gqtor_rx_fed_ = n_;
		// Never read older than the ring holds: if the receiver stalled and fell far behind, drop the oldest
		// audio rather than index raw_[] past the live window (which would decode wrapped/overwritten samples —
		// garbage, possibly a false-CRC frame). A burst older than the ring is gone; go-back-N resends it.
		if (n_ - gqtor_rx_fed_ > int64_t(kRing) - gqtor_fr_.pre_n) gqtor_rx_fed_ = n_ - (int64_t(kRing) - gqtor_fr_.pre_n);
		// Trim leading SILENCE/gap so the snapshot starts AT the burst (its chirp), not behind it. A half-duplex
		// sender leaves a quiet gap between bursts; that gap sat in front of rx_fed_ and pushed the chirp deep
		// into the fixed-size snapshot, so a multi-block burst's tail blocks fell outside the window and never
		// decoded (the W>1 "only ~5 of 8 blocks" bug, reproducible even with zero collisions). Advance rx_fed_
		// past any run of clearly-quiet leading chunks (energy << the window peak), stopping at the first loud
		// chunk (the burst) and never within `need` of now, so cap/tail-quiet then size the window from the burst.
		if (n_ - gqtor_rx_fed_ > need) {
			const int64_t chunk = std::max<int64_t>(240, int64_t(body) / 4);
			double peak = 0;
			for (int64_t c = gqtor_rx_fed_; c + chunk <= n_; c += chunk) {
				double e = 0; for (int64_t i = c; i < c + chunk; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; }
				if (e > peak) peak = e;
			}
			if (peak > 0) {
				int64_t f = gqtor_rx_fed_;
				while (f + chunk <= n_ - need) {
					double e = 0; for (int64_t i = f; i < f + chunk; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; }
					if (e > peak / 16.0) break;          // loud chunk: the burst starts here
					f += chunk;
				}
				gqtor_rx_fed_ = f;
			}
		}
		const int64_t avail = n_ - gqtor_rx_fed_;
		bool burst_done = false;
		if (avail >= need) {
			double eall = 0, etail = 0;
			const int64_t tail0 = std::max(gqtor_rx_fed_, n_ - body);
			for (int64_t i = gqtor_rx_fed_; i < n_; i++) { const double v = raw_[(i) & (kRing - 1)]; eall += v * v; }
			for (int64_t i = tail0; i < n_; i++) { const double v = raw_[(i) & (kRing - 1)]; etail += v * v; }
			const double rall = std::sqrt(eall / double(std::max<int64_t>(1, avail)));
			const double rtail = std::sqrt(etail / double(std::max<int64_t>(1, n_ - tail0)));
			burst_done = (rall > 1e-6) && (rtail < 0.3 * rall);      // tail quiet => the sender's burst ended
		}
		// A transmission is one chirp + at most W blocks (the ARQ send window), then the sender stops to listen
		// (half-duplex). The burst is therefore certainly complete once chirp + W blocks are buffered, so decode
		// then even when "tail quiet" is fooled by an abutting retransmit. The old fixed 40-block cap made the
		// receiver wait ~33 s per decode whenever tail-quiet failed, so cumulative acks crawled back and the send
		// window barely advanced (~once/33 s); sizing the cap to the real max burst makes it decode once per burst.
		const int win = gqtor_eff_window();
		const bool cap = avail >= need + int64_t(std::max(0, win - 1)) * body + body / 4;
		if (avail >= need && (burst_done || cap)) {
			const int64_t from = gqtor_rx_fed_, cnt = n_ - from;
			std::vector<float> snap(size_t(cnt), 0.0f);
			for (int64_t i = 0; i < cnt; i++) snap[size_t(i)] = raw_[(from + i) & (kRing - 1)];
			gqtor_snap_base_ = from;
			const int maxb = 32;   // decode as many blocks as the burst holds (receiver need not know W)
			// Candidate rung(s): just the committed rung in steady state; during a rung-change transition also the
			// "other" rung, so we decode the peer whichever side of the switch it is on (bounded to 2, brief).
			std::vector<int> cands{gqtor_mode_};
			if (gqtor_rung_trial_until_ > n_ && gqtor_rung_alt_ != 0 && gqtor_rung_alt_ != gqtor_mode_) cands.push_back(gqtor_rung_alt_);
			// Decode-starved (nothing valid for a while): widen to the ADJACENT LOWER rungs so we can catch a
			// back-off SWITCH. The peer backs off ONE step at a time to the last-known-good rung and sends the
			// SWITCH there, so the catch rung is current-1 / current-2 (NOT the robust floor). Only when starved,
			// bounded to 4 candidates total, so steady-state decoding stays single-rung (no false-CRC exposure).
			// Decode-starved OR failing on the current rung: the peer is backing off to the ADJACENT lower rung
			// and sending the SWITCH there, so trial the next one or two rungs down to catch it (size-matched to
			// the current rung, so the capture window still fits). Only when struggling; bounded to 4 candidates.
			if (gqtor_estab_ && !gqtor_agreed_.empty() && (gqtor_decode_fail_ >= 2 || (gqtor_last_decode_ != 0 && n_ - gqtor_last_decode_ > samples(3.0)))) {
				int d = gqtor_mode_;
				for (int k = 0; k < 2; k++) {
					const int nd = signum::gqtor::next_rung(gqtor_agreed_, d, -1);
					if (nd == d) break;
					d = nd;
					if (cands.size() < 4 && std::find(cands.begin(), cands.end(), d) == cands.end()) cands.push_back(d);
				}
			}
			if (pool_.size() > 0) {
				gqtor_dec_ = pool_.submit([this, snap = std::move(snap), cands, maxb]() { return signum::gqtor::find_decode_burst_multi(gqtor_rx_fr_, cands, snap, maxb); }).share();
			} else {
				const auto br = signum::gqtor::find_decode_burst_multi(gqtor_rx_fr_, cands, snap, maxb);   // no workers: inline
				gqtor_rx_fed_ = gqtor_snap_base_ + br.consumed;
				if (gqtor_conn_) {
					bool any = false, delivered = false;
					gqtor_rx_data_seen_ = false;
					for (const auto &d : br.blocks) if (d.ok) { delivered = gqtor_arq_rx_frame(gq_bits_to_bytes(d.info), br.id) || delivered; any = true; }
					if (((any && (delivered || gqtor_rx_data_seen_ || !gqtor_tx_pending_.empty() || !gqtor_peer_estab_)) || gqtor_force_reply_)) gqtor_reply_or_defer();
					gqtor_force_reply_ = false;
				}
			}
		}
	}
	if (gqtor_active_ || gqtor_switching_) schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);   // poll only while engaged or mid-switch — never passively decode P3 audio as GQTor
}

// The P3 link is at its top speed level and the peer just asked to go faster (CS_S). With a shared GQTor
// ladder agreed (the peer's `g` marker — never an SCS peer, so this can never collide with a P4 escalation),
// "one level above SL6" IS GQTor: engage GQTor as the transmitter. The peer, which sent that S, has armed its
// GQTor receiver (gqtor_switch_received) and is listening for our first GQTor burst. This reuses the modem's
// own receiver-driven speed-up signalling instead of a separate GQGO handshake, so it needs no changeover.
void P2Station::gqtor_begin_tx(int64_t at)
{
	if (gqtor_active_ || gqtor_agreed_.empty()) return;
	if (!gqtor_detect_) gqtor_link_ready();                 // sets gqtor_mode_ from the agreed ladder, arms
	gqtor_rx_fed_ = n_;
	gqtor_conn_ = true;
	gqtor_tx_lead_ = true;                                  // we drive the forward cadence (shorter retransmit interval)
	// Carry the P3 send queue over. The host's text goes into txq_ (run-length coded) the moment it is typed, and
	// once GQTor engages P3 is suspended: whatever was still queued there would never go out (a long message typed
	// before the upgrade stopped dead at the flip). The S that brought us here acknowledged the packet in flight,
	// so its pending_used_ bytes are delivered; the rest is decoded back to text (system sequences dropped: they
	// were P3 control) and goes first in GQTor's queue, ahead of anything typed since.
	{
		std::string rest = pending_used_ > 0 && size_t(pending_used_) <= txq_.size() ? txq_.substr(size_t(pending_used_)) : txq_;
		rest += rle_tx_.flush();
		text::RleExpander ex;
		const std::string carried = ex.feed(rest);
		txq_.clear(); pending_used_ = 0;
		if (!carried.empty()) {
			gqtor_tx_pending_ = carried + gqtor_tx_pending_;
			log("[gqtor] " + std::to_string(carried.size()) + " characters still queued for P3 carried over to GQTor");
		}
	}
	log("[gqtor] P3 top + peer S: upgrading to GQTor as transmitter (mode-id " + std::to_string(gqtor_mode_) + ")");
	gqtor_arq_tx(at > n_ + samples(0.02) ? at : n_ + samples(0.05));   // first GQTor burst (sets gqtor_active_)
	schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);                    // start our GQTor receiver for the peer's replies (arq_tx does NOT do this)
}

void P2Station::gqtor_start()
{
	if (gqtor_started_) return;
	int m = 6;
	if (const char *e = std::getenv("GQTOR_MODE")) m = std::atoi(e);
	else if (!gqtor_agreed_.empty()) m = cfg_.gqtor_chat ? signum::gqtor::fastest_robust(gqtor_agreed_) : signum::gqtor::fastest(gqtor_agreed_);
	gqtor_mode_ = m;
	gqtor_rx_fed_ = n_;
	gqtor_started_ = true;
	gqtor_active_ = true;
	log("[gqtor] cadence start, mode-id " + std::to_string(m) + ", k=" + std::to_string(gqtor_fr_.info_bits(m)) + " bits/frame");

	if (std::getenv("GQTOR_CHAT")) {
		gqtor_conn_ = true;
		if (const char *s = std::getenv("GQTOR_SEND")) gqtor_tx_pending_ = s;
		schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);          // both listen
		if (std::getenv("GQTOR_MASTER")) gqtor_arq_tx(n_ + samples(0.3));   // master opens
		return;
	}
	if (std::getenv("GQTOR_BEACON")) schedule(n_ + samples(0.2), EV_GQTOR_TX, 0, 0);
	if (std::getenv("GQTOR_LISTEN")) schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);
}

// Called once per link when the peer's capability marker shows a shared GQTor ladder (core_impl). The link is
// already a normal P3 connect (SCS handshake byte-unchanged). Both ends arm GQTor detection; the master then
// sends the first GQTor frame, which upgrades the link — the slave recognises that frame and follows. GQTor is
// disabled by default, so this only fires when both operators enabled it (allow_gqtor gates the marker).
// The peer announced over reliable P3 (the GQGO SI) that it is switching to GQTor now. Arm detection if
// needed and enter "switching" mode: suppress P3 text/QRT so the peer's imminent GQTor audio is not
// misdecoded as P3 garbage or a false QRT. Cleared when GQTor engages (above) or reverted after a timeout.
void P2Station::gqtor_switch_received()
{
	if (gqtor_active_) return;
	if (!gqtor_detect_ && !gqtor_agreed_.empty()) gqtor_link_ready();
	if (!gqtor_switching_) {
		log("[gqtor] peer is switching to GQTor; holding P3 output and listening for GQTor");
		gqtor_rx_fed_ = n_;                                        // decode only audio from here on (the peer's GQTor, not earlier P3)
		schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);            // start the GQTor receiver now that GQTor is expected
	}
	gqtor_switching_ = true;
	gqtor_switch_at_ = n_;
	led_te_ = 0; led_ir_ = 0;                                          // clear the stale P3 Traffic/Error red the moment we start switching
}

void P2Station::gqtor_link_ready()
{
	if (gqtor_started_ || gqtor_detect_ || gqtor_agreed_.empty()) return;
	// chat profile caps at the fastest ROBUST rung (low latency + good SNR); bulk uses the outright fastest
	// Reliability over speed (owner, alpha): engage at a robust rung, never the fragile fastest rung (it fails
	// on real fading channels). entry_rung is DETERMINISTIC from the negotiated ladder, so both ends pick the
	// SAME rung with no per-station config to mismatch. Chat keeps its own robust pick; GQTOR_MODE overrides.
	int m = cfg_.gqtor_chat ? signum::gqtor::fastest_robust(gqtor_agreed_) : signum::gqtor::entry_rung(gqtor_agreed_);
	if (const char *e = std::getenv("GQTOR_MODE")) m = std::atoi(e);
	gqtor_mode_ = m;
	gqtor_rx_fed_ = n_;
	gqtor_detect_ = true;
	gqtor_conn_ = true;
	if (gqtor_tx_pending_.empty()) if (const char *s = std::getenv("GQTOR_SEND")) gqtor_tx_pending_ = s;   // test data to carry
	log(std::string("[gqtor] link is GQTor-capable (mode-id ") + std::to_string(m) + "); armed" + (master_ ? ", master will upgrade" : ""));
	// Do NOT start the GQTor receiver here. Passively decoding the peer's P3 audio as GQTor produces CRC
	// false-positives (garbage into rx_, and a false "engage"). The receiver starts only when GQTor is actually
	// expected: the slave on the GQGO switch SI (gqtor_switch_received), the master when it flips (below).
	// The switch is no longer initiated here by a separate GQGO handshake. GQTor is "the speed level above
	// P3 SL6": the receiver asks for it with the modem's own per-cycle S signal (CS_S at the top), and the
	// sender engages GQTor on receiving that S (gqtor_begin_tx). That reuses the proven, turn-independent
	// speed-up mechanism, so no master-driven GQGO/changeover is needed. This call only arms (sets the mode).
}

}  // namespace fmodem
