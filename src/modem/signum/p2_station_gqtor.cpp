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
#include "gqtor_compact.hpp"
#include "knobs.hpp"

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
	if (const char *txt = SIGNUM_KNOB("GQTOR_BEACON")) {
		const std::string s(txt);
		for (int i = 0; i < nbytes && i < int(s.size()); i++) payload[size_t(i)] = uint8_t(s[size_t(i)]);
	}
	std::vector<float> wav = gqtor_fr_.make_tx(gqtor_mode_, gq_bytes_to_bits(payload, k));
	if (wav.empty()) return;
	signum::gqtor::scale_to_peak(wav);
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
		const int64_t body = gqtor_fr_.pitch(gqtor_mode_, gqtor_tx_layout(gqtor_peer_dense_));   // the layout we send (block to block)
		w = (body > 0) ? int(samples(gqtor_burst_s_) / body) : 1;
	}
	// An M-FSK floor rung: W_mf blocks a burst (GQTOR_MF_WINDOW, default 3). The receiver decodes every quarter block
	// (it cannot hear the burst end in the noise); after a full data block it holds its reply for the next block slot
	// (gqtor_rx_poll), so both ends must use the same W_mf. Not shrunk by the back-off cap: the receiver would then
	// hold a slot for a block that never comes.
	{ const auto *m = signum::gqtor::mode(gqtor_mode_); if (m && signum::gqtor::is_fsk(*m)) return cfg_.gqtor_chat ? 1 : gq_mf_window(); }
	if (const char *e = SIGNUM_KNOB("GQTOR_WINDOW")) { int v = std::atoi(e); if (v >= 1) w = v; }
	if (gqtor_w_cap_ > 0 && w > gqtor_w_cap_) w = gqtor_w_cap_;   // self-adjusting back-off: the policy shrank the window for reliability
	// Cap at kWindowMax blocks/over (~4.8 s at SL12). The old cap of 8 was set when a measured plateau (8..24
	// flat) came from receive-path bugs since fixed; with them gone the over is ~2.3 s at SL12 and the fixed
	// turnaround (~1 s: two gaps and the ack) made data only ~53% of airtime. A ~4 s over raises that to ~80%.
	w = w < 1 ? 1 : (w > kWindowMax ? kWindowMax : w);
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
	// The deterministic floor = the most robust agreed rung with room for data after the header. Both ends compute
	// the same one from the shared agreed set, so offset ends converge on a rung that actually moves bytes.
	int floor = 0;
	for (int id : gqtor_agreed_) {
		const auto *m = signum::gqtor::mode(id);
		if (!m) continue;
		if (gq_frame_bytes(id, gqtor_fr_.info_bits(id)) - kGqHdr <= 0) continue;     // and anything with no data room after the header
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
		if (gqtor_conn_ && !gqtor_kick_pending_ && gqtor_have_tx()) { gqtor_kick_pending_ = true; schedule(n_ + samples(0.3), EV_GQTOR_TX, -2, 0); }
		return false;
	}
	log("[gqtor] " + why + " -> reset to robust floor rung " + std::to_string(gqtor_mode_) + " -> " + std::to_string(floor) + " (ceiling " + std::to_string(gqtor_rung_ceiling_) + "); re-climb from here");
	gqtor_mode_ = floor;
	gqtor_rung_alt_ = 0; gqtor_rung_trial_until_ = 0; gqtor_switch_to_ = 0; gqtor_switch_tries_ = 0;
	gqtor_follow_revert_rung_ = 0; gqtor_follow_at_ = 0;
	gqtor_w_cap_ = 0; gqtor_climb_backoff_ = 1;
	gqtor_retx_run_ = 0; gqtor_clean_run_ = 0; gqtor_decode_fail_ = 0;
	// and drop a pending probe: gqtor_adapt sends at the probe rung while it is set, so a reset that left it went
	// straight back to the rung it had just given up on, until the link disconnected (an SL5 probe whose reply timer
	// outlasted the watchdog, clean -2 dB, 2026-12-07)
	gqtor_probe_rung_ = 0;
	gqtor_ctrl_down_ = 0.99;                                  // GQTOR_CTRL: the backstop says the OFDM path is down; fresh advice at the floor lifts it
	// ...and drop the peer's advice: it was measured on bursts the peer is evidently no longer decoding (or that
	// we no longer hear it answer), and in auto mode gqtor_adapt sends at the advice, so the next burst went
	// straight back up and the reset never reached the floor ("reset to robust floor rung 5 -> 19", then "adapt:
	// rung 19 -> 5 (advice 7)" one burst later, every time; bench, IC-7300 + FT-817 on 6 m, 2026-12-10). Fresh
	// advice comes with the peer's next decoded frame.
	gqtor_peer_advice_ = 0; gqtor_peer_advice_run_ = 0;
	gqtor_sent_len_.clear();
	gqtor_last_progress_ = n_; gqtor_last_decode_ = n_;
	gqtor_adapt_hold_ = n_ + samples(8.0);
	// Re-kick the TX: a watchdog reset fires from rx_poll with NO received frame to reply to, so (unlike the
	// adopt/commit paths, which resend via the reply) nothing would resend the unacked tail at the new rung and the
	// sender would sit idle, holding forever. Nudge the send path (the newly-typed-text kick) to re-chunk and go.
	if (gqtor_conn_ && !gqtor_kick_pending_ && gqtor_have_tx()) { gqtor_kick_pending_ = true; schedule(n_ + samples(0.3), EV_GQTOR_TX, -2, 0); }
	return true;
}

// How long the answerer of a direct call waits for the caller's first frame after its ANSWER (unless an undecoded burst
// re-arms it). At the M-FSK floor the caller's first burst only starts after our ~9 s ANSWER and its decode, and lasts up
// to ~10 s itself: the wait is a call cycle plus a floor frame (kAnsweredDeadS = 22 s gave up after 22 s, 2026-12-07).
// The caller computes the same to know when the answerer has given up (GQTOR_FIRST_CONTACT bit 4).
double P2Station::gq_answered_dead_s()
{
	const int crung = master_ ? gq_call_rung() : gqtor_call_heard_id_ ? gqtor_call_heard_id_ : gq_call_rung();
	return gq_compact(crung)
		? std::max(kAnsweredDeadS, gq_call_cycle(gqtor_rx_fr_, crung, cfg_.fs) + double(gqtor_rx_fr_.pre_max() + gqtor_rx_fr_.frame_body_max(signum::gqtor::fsk_rung_of(crung))) / cfg_.fs + 4.0)
		: kAnsweredDeadS;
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
			if (gqtor_conn_ && !gqtor_kick_pending_ && gqtor_have_tx()) { gqtor_kick_pending_ = true; schedule(n_ + samples(0.3), EV_GQTOR_TX, -2, 0); }   // re-kick: no received frame drove this revert
			return;
		}
	}
	// A direct call we answered whose caller has sent nothing since: it never heard our answer. Back to listening
	// (where its P1 call, 20 s after its first GQTor call, can be heard) rather than waiting out the idle timeout.
	const double answered_dead = gq_answered_dead_s();
	// GQTOR_FIRST_CONTACT bit 2: not before the caller could have stopped calling (gqtor_ans_wait_until_). A caller that
	// missed our ANSWER is still calling until then (we hear and re-answer those CALLs on the link) and only then calls
	// with P1, so waiting costs its P1 call nothing; a caller that heard us gets that many more floor bursts to reach us
	// with. Before, at the floor we gave up ~28 s after our ANSWER: one ~9 s burst of the caller's, part of a second
	// (2026-12-17: 17 of 20 links at clean -14 dB and 20 of 20 at NVIS -12 carried nothing).
	const bool wait_calling = (gq_first_contact() & 2) && n_ <= gqtor_ans_wait_until_;
	if (gqtor_direct_ && !master_ && gqtor_answered_at_ != 0 && !gqtor_caller_heard_ && !wait_calling && n_ - gqtor_answered_at_ > samples(answered_dead)) {
		gqtor_answered_at_ = 0;
		disconnect("GQTor: the caller sent nothing after our answer (it did not hear it); back to listening");
		return;
	}
	// Kept waiting only by undecoded bursts (see gqtor_rx_poll) past the time the caller's last CALL could have come:
	// a caller that missed our ANSWER is calling with P1 by now, and the answered-dead wait from its last CALL would
	// leave us deaf to that P1 call for most of another call cycle (2026-12-17: P1 connected ~20 s after it began).
	// (Back in Listen a late GQTor CALL of its is heard and answered too.)
	if (gqtor_direct_ && !master_ && gqtor_answered_at_ != 0 && !gqtor_caller_heard_ && gqtor_ans_rearm_at_ != 0
	    && gqtor_ans_rearm_at_ >= gqtor_answered_at_ && n_ > gqtor_ans_wait_until_) {
		gqtor_answered_at_ = 0;
		disconnect("GQTor: nothing decoded from the caller while it could still be calling (only bursts we could not decode); back to listening");
		return;
	}
	// GQTOR_FIRST_CONTACT bit 4: a direct link we placed on which nothing of the answerer's has been
	// decoded by the time it must have given up waiting for our first frame (its wait above, counted from when we
	// decoded its ANSWER, plus one burst of ours for it to decode and 3 s): it is back in Listen and our bursts go to
	// nobody. Before, we sent on until the idle timeout (180 s with data outstanding, 2026-12-17). Not when a burst of
	// its has been heard at all, decoded or not: it is on the link and replying to us (a one-way link, which the
	// idle timeout's longer limit is for).
	if ((gq_first_contact() & 4) && gqtor_direct_ && master_ && !gqtor_callee_heard_ && !gqtor_callee_burst_ && gqtor_direct_up_at_ != 0 && !gqtor_on_air()) {
		double wait = gq_answered_dead_s();
		if (gq_first_contact() & 2) wait = std::max(wait, gq_ans_wait_s(gq_call_rung()));
		const double burst = double(gqtor_fr_.pre_max() + gqtor_fr_.frame_body_max(gqtor_agreed_.front())) / cfg_.fs;   // (the slowest agreed rung's)
		// ...and never before the answerer's own idle limit: one that decodes our bursts while we cannot decode its
		// replies stays on the link that long after each, and such a link can still turn two-way (NVIS -6 dB: the
		// first reply decoded ~80 s after the ANSWER; cut at 62 s, a link the old build delivered was lost, 1 of 8).
		wait = std::max(wait, kIdleDeadS);
		if (n_ - gqtor_direct_up_at_ > samples(wait + burst + 3.0)) {
			disconnect("GQTor: nothing decoded from " + remote_ + " since its ANSWER, and it has stopped waiting for us; disconnecting");
			return;
		}
	}
	// At an M-FSK floor rung one exchange (a ~26 s MF1 block, its ack, a failed probe and the retry) outlasts
	// 90 s, so an idle end gave up on a live MF1 link (2026-12-07, clean -17 dB). Allow six of the slowest
	// agreed rung's frames as well (four was not enough: a failed MF2 probe waits out an ack time, then the MF1 retry
	// is a full frame on top: 105 s ended a live link, 2026-12-07).
	// (gqtor_fr_, the main thread's framer: gqtor_rx_fr_ belongs to the decode worker and frame_body fills a cache.)
	double idle_dead = kIdleDeadS;
	if (!gqtor_agreed_.empty() && signum::gqtor::mf_number(gqtor_agreed_.front()) > 0)
		idle_dead = std::max(idle_dead, double(5 + gq_mf_window()) * double(gqtor_fr_.pre_max() + gqtor_fr_.frame_body_max(gqtor_agreed_.front())) / cfg_.fs);
	// Nothing heard from the peer for that long ends the link with data outstanding too (2026-12-10): a sender whose
	// peer had already given up kept resending at the floor, "keeping the sender alive", for ~12 minutes (six
	// 117 s watchdog rounds at MF3) to nobody (bench, a both-ways run lost to synchronised retransmits).
	// (twice the limit with data outstanding: a live peer that cannot decode us is silent too, and the link can still
	// recover at the floor; 90 s dropped one that decoded the floor burst 0.4 s later, bench 2026-12-10)
	const bool idle_now = !gqtor_waiting_ && !gqtor_have_tx() && gqtor_switch_to_ == 0;
	if (gqtor_last_heard_ != 0 && n_ - gqtor_last_heard_ > samples(idle_now ? idle_dead : 2.0 * idle_dead)) {
		const bool idle = idle_now;
		if (!idle) idle_dead *= 2.0;
		disconnect("GQTor: nothing heard from the peer for " + std::to_string(int(idle_dead)) + " s" + (idle ? " on an idle link" : " with data unacknowledged") + "; disconnecting");
		return;
	}
	// Idle: nothing of ours outstanding, so a quiet link is not a stalled one. Keep it alive and detect a dead one.
	if (!gqtor_waiting_ && !gqtor_have_tx() && gqtor_switch_to_ == 0) {
		if (gqtor_last_progress_ != 0) gqtor_last_progress_ = n_;
		// A receiver with nothing of its own outstanding never runs the watchdog, but the peer's does: after 25 s
		// without our acks it resets to the floor rung on its own. Nothing decoded for that long from a peer that
		// was sending us data: listen at the floor too (2026-12-10: the sender went to MF3, the receiver kept
		// expecting OFDM, ran no M-FSK looks, and dropped the live link 90 s later). GQTOR_RX_FOLLOW=0: off.
		{ static const bool follow = [] { const char *e = SIGNUM_KNOB("GQTOR_RX_FOLLOW"); return !e || std::atoi(e) != 0; }();
		  auto fsk = [](int id) { const auto *m = id > 0 ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); };
		  if (follow && gqtor_estab_ && gqtor_peer_data_at_ != 0 && n_ - gqtor_peer_data_at_ > samples(25.0)
		      && n_ - std::max(gqtor_last_decode_, gqtor_peer_data_at_) > samples(25.0) && !fsk(gqtor_peer_rung_) && !gqtor_agreed_.empty()) {
			  int floor = 0;   // the watchdog's robust floor: the most robust agreed rung with room for data
			  for (int id : gqtor_agreed_) {
				  const auto *m = signum::gqtor::mode(id);
				  if (!m) continue;
				  if (gq_frame_bytes(id, gqtor_fr_.info_bits(id)) - kGqHdr <= 0) continue;
				  if (signum::gqtor::rung_index(id) < 0) continue;
				  if (floor == 0 || signum::gqtor::rung_index(id) < signum::gqtor::rung_index(floor)) floor = id;
			  }
			  if (floor != 0 && fsk(floor)) {
				  log("[gqtor] nothing decoded from the sending peer for 25 s: it will have reset to the floor; listening at rung " + std::to_string(floor));
				  gqtor_peer_rung_ = floor; gqtor_rx_advice_ = floor;
			  }
		  } }
		if (gqtor_tx_lead_ && !gqtor_kick_pending_ && n_ - std::max(gqtor_last_sent_, gqtor_last_heard_) > samples(kIdleKeepS)
		    && !gqtor_channel_busy() && (!gqtor_dec_.valid() || gqtor_poll_launch_)) {
			// (A floor-rung timed look in flight does not hold the keepalive back: with the peer at an M-FSK rung the
			// looks run back to back, so a decode was ALWAYS in flight here and the lead never pinged; the idle link
			// died after 90 s with both ends alive. Bench, IC-7300 + FT-817 on 6 m, 2026-12-10.)
			gqtor_ping_ = true;
			gqtor_arq_tx(n_ + samples(0.05));
			gqtor_ping_ = false;
		}
		return;
	}
	// At an M-FSK floor rung one exchange (a ~10 s burst, the peer's ack, two turnarounds) takes ~17 s: 25 s of no
	// progress is one lost ack, not a stuck rung. There the watchdog waits three exchanges.
	double wd = kWatchdogS;
	{ const auto *m = signum::gqtor::mode(gqtor_mode_);
	  if (m && signum::gqtor::is_fsk(*m)) wd = std::max(wd, 3.0 * (double(1 + gq_mf_window()) * double(gqtor_fr_.pre_max() + gqtor_fr_.frame_body(gqtor_mode_)) / cfg_.fs + 3.0)); }
	// GQTOR_CTRL: the controller goes to the floor when its model says the floor carries more (gqtor_ctrl_pick); the
	// reset here is only the backstop that guarantees both ends meet at the floor, at three times the limit.
	if (gqtor_last_progress_ == 0 || n_ - gqtor_last_progress_ <= samples(wd)) {
		if (gqtor_wd_waited_) { gqtor_wd_waited_ = false; log("[gqtor] watchdog: the reply it waited for made progress; no reset"); }
		return;
	}
	// GQTOR_WD_WAIT (2026-12-12, A/B): not while the peer's reply may be on its way. A quarter of the resets fired
	// with the peer's reply in the air or starting within 1 s (simulator, noisy urban / NVIS / residential 25 dB:
	// 20 of 85); the sender dropped to the M-FSK floor, keyed over the reply that would have acked its burst and
	// spent ~40 s on one floor exchange. Wait while the channel is busy, a heard burst is being decoded, or our own
	// burst ended under 2 s ago (the peer's turnaround), for at most 10 s past the limit.
	// A/B on 72 paired links: noisy urban +293 ± 282 cpm (22 of 36 better), NVIS +98 ± 305, residential +102;
	// 14 resets avoided by a reply that arrived. Modest but the same direction on every channel: ON by default,
	// GQTOR_WD_WAIT=0 turns it off.
	{ static const bool wd_wait = [] { const char *e = SIGNUM_KNOB("GQTOR_WD_WAIT"); return !e || std::atoi(e) != 0; }();
	  if (wd_wait && n_ - gqtor_last_progress_ <= samples(wd + 10.0)
	      && (gqtor_channel_busy() || (gqtor_dec_.valid() && !gqtor_poll_launch_) || (gqtor_tx_end_ != 0 && n_ - gqtor_tx_end_ < samples(2.0)))) {
		  if (!gqtor_wd_waited_) { gqtor_wd_waited_ = true; log("[gqtor] watchdog due: waiting, the peer's reply may be on its way"); }
		  return;
	  } }
	if (gqtor_wd_waited_) { gqtor_wd_waited_ = false; char b[120]; std::snprintf(b, sizeof b, "[gqtor] watchdog: waited %.1f s for a reply, none made progress", double(n_ - gqtor_last_progress_) / cfg_.fs - wd); log(b); }
	// GQTOR_CTRL: the first two expiries only resend (the model picks the rung; the silence is counted like any
	// other); the third in a row (75 s) is the reset to the floor. The resend is needed, not only the reset: under
	// static the sender was at times left with text queued and nothing to send it (a late reply acknowledged the
	// burst on the air and the burst it drove was refused; fixed 2026-12-13 in the reply timer, GQTOR_TIMER_SEND),
	// and in the old logic it was this watchdog that restarted it.
	// Only a real stall is restarted: while our own bursts are going out (one ended in the last 15 s) the reply timer
	// is running and a resend from here cuts its wait short and lands on the peer's reply (noisy urban 25 dB: 10
	// such resends in one 200 s link, 26 data bursts against the old logic's 43).
	if (gqtor_ctrl_on() && gqtor_auto() && n_ - gqtor_last_progress_ <= samples(3.0 * wd)
	    && (gqtor_kick_pending_ || (gqtor_tx_end_ != 0 && n_ - gqtor_tx_end_ < samples(std::max(15.0, 0.5 * wd))))) return;
	if (gqtor_ctrl_on() && gqtor_auto() && gqtor_ctrl_wd_ < 2 && n_ - gqtor_last_progress_ <= samples(3.0 * wd)) {
		gqtor_ctrl_wd_++;
		log("[gqtor] ctrl: watchdog: no progress for " + std::to_string(int(wd)) + " s: resending (" + std::to_string(gqtor_ctrl_wd_) + " of 2 before the reset to the floor)");
		gqtor_gp_eval(false);
		gqtor_sent_len_.clear();
		if (gqtor_conn_ && !gqtor_kick_pending_ && gqtor_have_tx()) { gqtor_kick_pending_ = true; schedule(n_ + samples(0.3), EV_GQTOR_TX, -2, 0); }
		return;
	}
	gqtor_ctrl_wd_ = 0;
	gqtor_step_down("watchdog: no progress for " + std::to_string(int(wd)) + "s");
}

// In-link rung adaptation (Stage 3 policy). Climb one rung after a sustained clean run at the current rung; the
// drop side lives in the retransmit path (p2_station_link). Both call gqtor_request_rung(), so the confirmed switch
// does the actual coordination. On by default since 2026-12-06 (signum::gqtor::adapt_on; GQTOR_ADAPT=0: off).
void P2Station::gqtor_adapt()
{
	static const bool on = signum::gqtor::adapt_on();
	if (!on || !gqtor_active_ || !gqtor_conn_ || gqtor_agreed_.empty()) return;
	// Per-burst rung choice (the receiver detects the rung of every burst, so there is nothing to negotiate):
	// the rung the peer advises from its measured SNR of our bursts, never above gqtor_loss_cap_ (one rung
	// below a burst that drew no ack; it lifts one rung per acknowledged burst). The burst's frames are re-cut
	// at the new rung's size, which the stream offsets make safe.
	if (gqtor_auto()) {
		const auto in = [&](int id) { return id != 0 && std::find(gqtor_agreed_.begin(), gqtor_agreed_.end(), id) != gqtor_agreed_.end(); };
		const bool ctrl = gqtor_ctrl_on() && gqtor_have_tx();   // GQTOR_CTRL: the model picks the rung of every data burst
		if (!ctrl) gqtor_ctrl_probe_ = 0;
		int to = ctrl ? gqtor_ctrl_pick() : in(gqtor_peer_advice_) ? gqtor_peer_advice_ : gqtor_mode_;
		if (!ctrl) {
		if (gqtor_probe_rung_ != 0 && in(gqtor_peer_advice_) && signum::gqtor::rung_index(gqtor_peer_advice_) >= signum::gqtor::rung_index(gqtor_probe_rung_)) gqtor_probe_rung_ = 0;   // the advice has caught up
		if (in(gqtor_probe_rung_) && signum::gqtor::rung_index(gqtor_probe_rung_) > signum::gqtor::rung_index(to)) to = gqtor_probe_rung_;
		if (in(gqtor_loss_cap_) && signum::gqtor::rung_index(to) > signum::gqtor::rung_index(gqtor_loss_cap_)) to = gqtor_loss_cap_;
		to = gqtor_gp_pick(to);                          // GQTOR_GOODPUT: the rung below while it carries more
		}
		// Nothing of our own to send: we never miss an ack, so the loss cap never acts on us. Ack no faster than
		// the rung the peer is sending at (the path is shared): when it has had to step down, our acks follow.
		// Only while the peer is sending us data: its rung is otherwise the one its ANSWER came at (an M-FSK call
		// frame) — a peer that sends nothing but short acks never updates it — and a data sender whose queue had just
		// emptied dropped to MF3 for its QRT and keepalives on an SL10 link (bench, 2026-12-10). GQTOR_ACK_FOLLOW_ANY=1: as before.
		static const bool follow_any = SIGNUM_KNOB("GQTOR_ACK_FOLLOW_ANY") != nullptr;
		const bool peer_sending = follow_any || (gqtor_peer_data_at_ != 0 && n_ - gqtor_peer_data_at_ < samples(60.0));
		if (!gqtor_have_tx() && peer_sending && in(gqtor_peer_rung_) && signum::gqtor::rung_index(to) > signum::gqtor::rung_index(gqtor_peer_rung_)) to = gqtor_peer_rung_;
		// GQTOR_TEST_ACKRUNG=<id> (test hook): an end with nothing to send acks at this rung once the peer is sending it
		// data, whatever the advice: an acknowledging end held at an M-FSK rung (21 = MF5), the case the (unadopted) MFACK A/B was for,
		// in every link instead of a quarter of them
		{ static const int ackrung = [] { const char *e = SIGNUM_KNOB("GQTOR_TEST_ACKRUNG"); return e ? std::atoi(e) : 0; }();
		  if (ackrung && !gqtor_have_tx() && gqtor_peer_data_at_ != 0 && n_ - gqtor_peer_data_at_ < samples(60.0) && in(ackrung)) to = ackrung; }
		// GQTOR_FIRST_CONTACT bit 1: a direct link we placed from an M-FSK call stays at the rung of its first burst (the
		// floor the CALL and ANSWER just crossed) until a frame of the answerer's is decoded. Nothing heard yet says
		// nothing about the faster rungs, and the answerer, which has heard nothing of ours either, waits at the floor.
		// Before, the controller left the floor after the first unanswered burst for a blind OFDM rung (p 0.01) and
		// stepped down through the OFDM ladder while the answerer gave up (2026-12-17, NVIS -10/-12, clean -14 dB).
		// After that, while the answerer advises nothing above the floor, the link does not leave the M-FSK rungs for
		// an OFDM rung (the controller did, on a p of 0.01 times the OFDM rate, the moment the first reply came in).
		if ((gq_first_contact() & 1) && gqtor_direct_ && master_ && in(gqtor_first_rung_)) {
			const bool fsk_adv = gqtor_peer_advice_ == 0 || signum::gqtor::mf_number(gqtor_peer_advice_) != 0;
			int hold = 0;
			if (!gqtor_callee_heard_) hold = gqtor_first_rung_;
			else if (fsk_adv && signum::gqtor::mf_number(gqtor_mode_) && !signum::gqtor::mf_number(to)) hold = gqtor_mode_;
			if (hold != 0 && to != hold) {
				to = hold;
				if (ctrl) { gqtor_ctrl_probe_ = 0; gqtor_ctrl_wcap_ = 0; }
			}
		}
		// Chat mode holds the link at a robust rung (GQChat): advice may move it down, never above that.
		if (cfg_.gqtor_chat) { const int cap = signum::gqtor::fastest_robust(gqtor_agreed_); if (in(cap) && signum::gqtor::rung_index(to) > signum::gqtor::rung_index(cap)) to = cap; }
		if (to != gqtor_mode_) {
			log("[gqtor] adapt: rung " + std::to_string(gqtor_mode_) + " -> " + std::to_string(to) + " (advice " + std::to_string(gqtor_peer_advice_) + (gqtor_loss_cap_ ? ", loss cap " + std::to_string(gqtor_loss_cap_) : std::string()) + ")");
			gqtor_mode_ = to;
			gqtor_sent_len_.clear();
			gqtor_w_cap_ = 0;
		}
		if (gqtor_ctrl_on()) gqtor_w_cap_ = ctrl && gqtor_ctrl_probe_ == gqtor_mode_ ? gqtor_ctrl_wcap_ : 0;   // a probe burst is short
		return;
	}
	if (gqtor_switch_to_ != 0 || gqtor_rung_trial_until_ > n_) return;      // never adapt mid-switch
	// A learned ceiling lasts kCeilingS: HF changes, and one probe that met a fade must not cap the link for good.
	if (gqtor_rung_ceiling_ != gqtor_ceiling_seen_) { gqtor_ceiling_seen_ = gqtor_rung_ceiling_; gqtor_ceiling_at_ = n_; }
	else if (gqtor_rung_ceiling_ != 0 && n_ - gqtor_ceiling_at_ > samples(kCeilingS)) {
		log("[gqtor] adapt: ceiling rung " + std::to_string(gqtor_rung_ceiling_) + " expired; may probe it again");
		gqtor_rung_ceiling_ = gqtor_ceiling_seen_ = 0; gqtor_climb_backoff_ = 1;
	}
	if (n_ < gqtor_adapt_hold_) return;                                     // let a freshly-changed rung settle first
	// The receiver's advice (its measured SNR of our bursts): jump straight to the rung it says the channel holds,
	// once two bursts in a row have said so, instead of one rung per clean run. Never above a learned ceiling.
	// Only the station with data to send acts on it: the advice is about ITS bursts, and the follower's reply
	// to the SWITCH is then a short ack, not a full over that the initiator's switch timer must wait out.
	// From the entry rung one burst is enough: its slow frames cost ~4 s a burst, and a climb that does not hold
	// costs only kSwitchTries SWITCH frames before the link carries on at the entry rung.
	const int need = gqtor_mode_ == gqtor_agreed_.front() ? 1 : 2;
	if (gqtor_peer_advice_ != 0 && gqtor_peer_advice_run_ >= need && gqtor_have_tx()
	    && signum::gqtor::rung_index(gqtor_peer_advice_) > signum::gqtor::rung_index(gqtor_mode_)
	    && std::find(gqtor_agreed_.begin(), gqtor_agreed_.end(), gqtor_peer_advice_) != gqtor_agreed_.end()) {
		int to = gqtor_peer_advice_;
		if (gqtor_rung_ceiling_ != 0)
			while (to != gqtor_mode_ && signum::gqtor::rung_index(to) >= signum::gqtor::rung_index(gqtor_rung_ceiling_))
				to = signum::gqtor::next_rung(gqtor_ladder(), to, -1);
		if (to != gqtor_mode_) {
			log("[gqtor] adapt: peer measures " + std::to_string(gqtor_peer_advice_run_) + " bursts good for rung " + std::to_string(gqtor_peer_advice_) + " -> climb rung " + std::to_string(gqtor_mode_) + " -> " + std::to_string(to));
			gqtor_request_rung(to);
			gqtor_clean_run_ = 0; gqtor_peer_advice_run_ = 0;
			return;
		}
	}
	// ...and DOWN to it the same way when two bursts in a row say our rung is too fast (a fade): a confirmed
	// SWITCH at the current rung, which still carries the small SWITCH frame long before data fails outright.
	// Only with losses as well: on a fading channel the measurement reads LOW (a narrow rung's whole band can
	// sit in one fade, and the code rides through what the SNR says), so advice alone must not pull down a
	// rung that is delivering.
	if (gqtor_peer_advice_ != 0 && gqtor_peer_advice_run_ >= 2 && gqtor_have_tx() && gqtor_retx_run_ > 0
	    && signum::gqtor::rung_index(gqtor_peer_advice_) < signum::gqtor::rung_index(gqtor_mode_)
	    && std::find(gqtor_agreed_.begin(), gqtor_agreed_.end(), gqtor_peer_advice_) != gqtor_agreed_.end()) {
		log("[gqtor] adapt: peer measures " + std::to_string(gqtor_peer_advice_run_) + " bursts too weak for rung " + std::to_string(gqtor_mode_) + " -> down to rung " + std::to_string(gqtor_peer_advice_));
		gqtor_request_rung(gqtor_peer_advice_);             // no ceiling: a fade passes, and the advice brings us back up
		gqtor_clean_run_ = 0; gqtor_peer_advice_run_ = 0;
		return;
	}
	// The clean-run probe: one rung up after a clean run, advice or not (the advice reads low under fading;
	// a probe that fails costs a few SWITCH frames and teaches a ceiling).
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
		const int nxt = signum::gqtor::next_rung(gqtor_ladder(), gqtor_mode_, +1);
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

// The SNR of the peer's last burst -> the rung we advise it to send at (carried in every frame we send).
// Only a burst decoded at our committed rung counts (a trial decode at another rung is not our operating
// point). The MEDIAN ok block decides: the lowest read one fade's worst moment as the whole channel and held the
// advice two rungs low under 0.5 Hz fading (2026-12-05); losses, not the advice alone, bring a rung down.
// Pilot density from the channel. rho (Phy::RxOut) is measured at the burst's own pilot gap; it is brought to the
// rung's normal gap Gs to ask "would normal spacing hold here?". Noise lowers rho by snr/(1+snr) whatever the gap,
// so on a decoded block it is taken out first using the block's measured SNR; then a dense-gap Gd reading becomes
// rho^((Gs/Gd)^2) at the normal gap (a Gaussian Doppler spectrum: correlation falls as exp(-c*lag^2)). Dense below
// kOn, normal above kOff, each after two bursts agree (one odd burst does not flip it).
// Kick a send of newly queued text, but only if one is not already pending: a saturating host feed calls this per
// chunk, and an un-deduped kick piled thousands of identical EV_GQTOR_TX(-2) events into events_, making
// schedule()'s O(N) ordered insert O(N^2) and freezing the audio loop. One pending kick flushes the whole queue,
// so further text just appends and rides that kick (or the ARQ cadence). Cleared when handled (p2_station_link).
void P2Station::gqtor_kick()
{
	if (gqtor_conn_ && !gqtor_waiting_ && !gqtor_kick_pending_) { gqtor_kick_pending_ = true; schedule(n_ + samples(0.05), EV_GQTOR_TX, -2, 0); }
}

// P3 -> GQTor at the switch: P3's unsent bytes (txq_ past the acknowledged packet) go first in GQTor's queue AS
// THEY ARE — the same run-length-coded stream, system sequences included — so the far end's expander (rle_, shared
// by both modes) just carries on. A held run comes after them.
void P2Station::gqtor_carry_txq()
{
	std::string rest = pending_used_ > 0 && size_t(pending_used_) <= txq_.size() ? txq_.substr(size_t(pending_used_)) : (pending_used_ > 0 ? std::string() : txq_);
	rest += rle_tx_.flush();
	if (SIGNUM_KNOB("SIGNUM_TXQDBG")) log("[txqdbg] carry-over: txq " + std::to_string(txq_.size()) + " pending_used " + std::to_string(pending_used_) + " rest " + std::to_string(rest.size()) + " head '" + dbg_esc(rest.substr(0, 40)) + "'");
	txq_reset(); pending_used_ = 0;
	// A D typed while the link was still P3 (want_qrt_) must follow the queue onto GQTor: P3 is suspended from here,
	// so left in want_qrt_ it was never acted on and both ends kept the link up for ever (bench, 2026-12-10).
	if (want_qrt_) { want_qrt_ = false; gqtor_want_qrt_ = true; log("[gqtor] disconnect pending from P3 carried over to GQTor"); }
	if (!rest.empty()) {
		gqtor_plain_ = rest + gqtor_plain_;
		log("[gqtor] " + std::to_string(rest.size()) + " bytes still queued for P3 carried over to GQTor");
	}
}

void P2Station::gqtor_note_rho(const signum::gqtor::DecodedBurst &br, bool decoded)
{
	if (!gqtor_auto() || !gqtor_estab_ || br.rho < 0 || br.gap <= 0) return;
	if (!decoded && br.corr < 0.6) return;            // no clear chirp: nothing measured
	static const int force = [] { const char *e = SIGNUM_KNOB("GQTOR_DENSE"); return e ? std::atoi(e) : -1; }();
	static const double kOn = [] { const char *e = SIGNUM_KNOB("GQTOR_RHO_ON"); return e ? std::atof(e) : 0.90; }();
	static const double kOff = [] { const char *e = SIGNUM_KNOB("GQTOR_RHO_OFF"); return e ? std::atof(e) : 0.95; }();
	double rho = br.rho;
	double snr = -99;
	if (decoded) { std::vector<double> v; for (const auto &d : br.blocks) if (d.ok) v.push_back(d.snr_db); if (!v.empty()) { std::sort(v.begin(), v.end()); snr = v[(v.size() - 1) / 2]; } }
	if (snr > -50) { const double s = std::pow(10.0, snr / 10.0); rho = std::min(1.0, rho * (1.0 + 1.0 / std::max(s, 1e-3))); }
	const int gs = gqtor_rx_fr_.codec.spacing(br.id ? br.id : gqtor_mode_, 0) + 1;
	const double rs = br.gap == gs ? rho : std::pow(std::max(rho, 1e-6), double(gs * gs) / double(br.gap * br.gap));
	bool want = gqtor_want_dense_;
	if (force >= 0) want = force != 0;
	else {
		const bool other = gqtor_want_dense_ ? rs > kOff : rs < kOn;
		gqtor_dense_votes_ = other ? gqtor_dense_votes_ + 1 : 0;
		if (gqtor_dense_votes_ >= 2) { want = !gqtor_want_dense_; gqtor_dense_votes_ = 0; }
	}
	static const bool dbg = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
	if (dbg) { char b[220]; std::snprintf(b, sizeof b, "[gqtor] rho %.3f gap %d P%d %s snr %.1f -> %.3f at gap %d sel %.2f dB%s", br.rho, br.gap, br.pilotP, decoded ? "ok" : "undecoded", snr, rs, gs, br.sel, want != gqtor_want_dense_ ? " (flip)" : ""); log(b); }
	{   // Steady channel (for the steady_only rungs): coherent pilots and a flat band, two decoded bursts running;
		// one burst that is not (or a burst heard but not decoded) ends it at once.
		// selectivity read (simulator, 2026-12-06): clean 0.0-0.1 dB, quiet rural ~1, residential ~3, flutter 50+
		static const double kSel = [] { const char *e = SIGNUM_KNOB("GQTOR_SEL_MAX"); return e ? std::atof(e) : 0.5; }();
		const bool st = decoded && rs >= 0.95 && br.sel >= 0 && br.sel < kSel;
		bool now = gqtor_steady_;
		if (!st) { now = false; gqtor_steady_votes_ = 0; }
		else if (++gqtor_steady_votes_ >= 2) now = true;
		if (now != gqtor_steady_) log(std::string("[gqtor] channel ") + (now ? "steady: the steady-only rungs are allowed" : "not steady: the steady-only rungs are off"));
		gqtor_steady_ = now;
	}
	if (want != gqtor_want_dense_) log(std::string("[gqtor] pilot coherence ") + std::to_string(rs).substr(0, 5) + (want ? ": asking the peer for dense pilots" : ": asking the peer for normal pilot spacing"));
	gqtor_want_dense_ = want;
	gqtor_note_delay(br, decoded);
}

// GQTOR_LONGCP: the long cyclic prefix from the delay spread: DecodedBurst::spread, the share of the delay profile's power
// (Phy::delay_arc, from the first block's pilots) that no 2.75 ms window holds. Read through the burst decoder (40 decoded
// bursts a channel, 12 and 25 dB): clean, quiet rural, residential, polar flutter 0.00-0.07, noisy urban (2 ms) up to
// 0.11, NVIS (3 ms) median 0.29, 10th percentile 0.07-0.12 (one path faded). Asked for after two bursts at
// GQTOR_LONGCP_ON (0.15) or more, dropped after GQTOR_LONGCP_OFF_N (6) in a row at GQTOR_LONGCP_OFF (0.08) or less.
// GQTOR_LONGCP=2: always asked for.
void P2Station::gqtor_note_delay(const signum::gqtor::DecodedBurst &br, bool decoded)
{
	const int mode = signum::gqtor::long_cp_mode();
	if (mode == 0) return;
	bool want = gqtor_want_long_;
	if (mode == 2) want = true;
	else if (decoded && br.spread > 0) {
		static const double kOn = [] { const char *e = SIGNUM_KNOB("GQTOR_LONGCP_ON"); return e ? std::atof(e) : 0.15; }();
		static const double kOff = [] { const char *e = SIGNUM_KNOB("GQTOR_LONGCP_OFF"); return e ? std::atof(e) : 0.08; }();
		static const int kOffN = [] { const char *e = SIGNUM_KNOB("GQTOR_LONGCP_OFF_N"); return e ? std::max(1, std::atoi(e)) : 6; }();
		const bool other = gqtor_want_long_ ? br.spread <= kOff : br.spread >= kOn;
		gqtor_long_votes_ = other ? gqtor_long_votes_ + 1 : 0;
		if (gqtor_long_votes_ >= (gqtor_want_long_ ? kOffN : 2)) { want = !gqtor_want_long_; gqtor_long_votes_ = 0; }
		static const bool dbg = SIGNUM_KNOB("GQTOR_LONGCP_DBG") != nullptr;
		if (dbg) { char b[120]; std::snprintf(b, sizeof b, "[gqtor] delay spread: %.2f outside 2.75 ms (layout %d)%s", br.spread, br.pilotP, want != gqtor_want_long_ ? " (flip)" : ""); log(b); }
	}
	if (want != gqtor_want_long_) log(std::string("[gqtor] delay spread ") + std::to_string(br.spread).substr(0, 4) + (want ? " outside the prefix: asking the peer for the long cyclic prefix" : " outside the prefix: asking the peer for the normal cyclic prefix"));
	gqtor_want_long_ = want;
}

void P2Station::gqtor_note_rx_snr(const signum::gqtor::DecodedBurst &br)
{
	{ bool any = false; for (const auto &d : br.blocks) if (d.ok) any = true; gqtor_note_rho(br, any); }
	if (br.chased > 0) {
		gqtor_chased_ += br.chased;
		log("[gqtor] memory ARQ: " + std::to_string(br.chased) + " block(s) decoded with an earlier copy (" + std::to_string(gqtor_chased_) + " this link)");
	}
	if (br.corr >= 0.6 && std::fabs(br.cfo - gqtor_cfo_) > 2.0 && std::any_of(br.blocks.begin(), br.blocks.end(), [](const auto &d) { return d.ok; })) {   // the radios' frequency offset, logged when it moves
		gqtor_cfo_ = br.cfo;
		char b[120]; std::snprintf(b, sizeof b, "[gqtor] the peer's signal is %+.1f Hz off ours: correcting it", br.cfo); log(b);
	}
	if (br.corr >= 0.6 && (br.lines > 0) != gqtor_lines_) {
		gqtor_lines_ = br.lines > 0;
		log(gqtor_lines_ ? "[gqtor] steady lines (a comb or carriers) under the peer's bursts: cancelling " + std::to_string(br.lines) : std::string("[gqtor] no steady lines: line canceller idle"));
	}
	if (br.corr >= 0.6 && (br.blanked > 0) != gqtor_blanking_) {
		gqtor_blanking_ = br.blanked > 0;
		log(gqtor_blanking_ ? "[gqtor] static crashes in the peer's bursts: blanking them (" + std::to_string(br.blanked) + " samples)" : std::string("[gqtor] no static crashes: blanking idle"));
	}
	if (!gqtor_auto() && br.id != gqtor_mode_) return;   // per-burst detection: br.id is the rung the peer chose
	if (br.id == signum::gqtor::kAckId || signum::gqtor::is_fsk_short(br.id)) {   // a short ACK frame is not a rung: no advice from it
		// ...but its SNR is how well we hear the peer. A sender whose peer only acknowledges never measured it, so
		// the static hold (GQTOR_STATIC_HOLD: no drop to the M-FSK floor on a lost burst while the peer was last
		// heard well) never applied on the sending end of a one-way transfer (simulator, 2026-12-12: 0 of 33 cases).
		// Recorded from the ack too (GQTOR_ACK_SNR=0: off). Throughput measured neutral (simulator, 12 paired seeds: noisy
		// urban +90 +/- 332, NVIS +339 +/- 445 cpm); kept because the hold now does on both ends what it says.
		static const bool ack_snr = [] { const char *e = SIGNUM_KNOB("GQTOR_ACK_SNR"); return !e || std::atoi(e) != 0; }();
		if (ack_snr) {
			std::vector<double> v;
			for (const auto &d : br.blocks) if (d.ok) v.push_back(d.snr_db);
			if (!v.empty()) { std::sort(v.begin(), v.end()); gqtor_rx_snr_db_ = v[(v.size() - 1) / 2]; gqtor_rx_snr_at_ = n_; }
		}
		return;
	}
	// On a burst with static crashes blanked, the robust (median) noise: a few crash-hit symbols the decoder
	// treats as erasures must not set the level (residential +43 %).
	const bool rob = br.blanked > 0;
	std::vector<double> v;
	for (const auto &d : br.blocks) if (d.ok) v.push_back(rob ? d.snr_rob : d.snr_db);
	if (v.empty()) return;
	std::sort(v.begin(), v.end());
	double lo = v[(v.size() - 1) / 2];                // the median block (the lowest read a fade's worst moment as the channel)
	gqtor_rx_snr_db_ = lo;
	gqtor_rx_snr_at_ = n_;
	int adv = signum::gqtor::advise_rung(gqtor_ladder(), br.id, lo, 2.0, gqtor_steady_);
	// GQTOR_ADV_FLOOR=1 (2026-12-24, off until measured; with the rung controller only): a burst never advises lower
	// than one rung below the rung it came at. The reading is taken from blocks that DECODED at that rung, so the
	// channel held it while they lasted; the blocks that survive a failing burst are the marginal ones and read low.
	// Clean 25 dB: a second burst at SL11 (the probe's repeat, 3 of 10 blocks through) read 16 dB and advised SL9,
	// two rungs down; the controller's prior then put SL9 above SL10, which had carried 22 of 22 blocks, and the
	// link stayed there for its last 27 s (GQTOR_PROBEADV covers only the first burst of a step up).
	{
		// =2: and a burst of three or more blocks with none missing (none before its last good one, and that one the
		// burst's last by its own count) advises no lower than its own
		// rung (the same link: an SL9 burst with 11 of 11 blocks decoded read 11 dB where its neighbours read 19, and
		// advised SL8).
		static const int af = [] { const char *e = SIGNUM_KNOB("GQTOR_ADV_FLOOR"); return e ? std::atoi(e) : 0; }();
		if (af && gqtor_ctrl_on() && adv != 0 && !signum::gqtor::mf_number(br.id) && !signum::gqtor::mf_number(adv)) {
			int last = -1, got = 0, rem = -1;   // rem: the blocks of the burst after its last decoded one, by that block's own count
			for (const auto &d : br.blocks) if (d.ok && d.idx >= 0) {
				got++;
				if (d.idx > last) {
					last = d.idx; rem = -1;
					if (gqtor_burst_rem_ && !gq_compact(br.id)) { const auto fr = gq_unpack(br.id, d.info); if (fr.size() >= 8) rem = signum::gqtor::burst_rem_get(fr[0]); }
				}
			}
			const bool whole = af >= 2 && got >= 3 && got == last + 1 && rem == 0;
			const int down = whole ? br.id : signum::gqtor::next_rung(gqtor_ladder(), br.id, -1);
			if (down != 0 && !signum::gqtor::mf_number(down) && signum::gqtor::rung_index(adv) < signum::gqtor::rung_index(down)) {
				if (down != gqtor_rx_advice_) log("[gqtor] peer's burst at rung " + std::to_string(br.id) + ": median block SNR " + std::to_string(int(std::lround(lo))) + " dB would advise rung " + std::to_string(adv) + (whole ? "; the whole burst decoded" : "; its blocks decoded") + ", so no lower than rung " + std::to_string(down));
				adv = down;
			}
		}
	}
	// Blocks lost inside the burst: the SNR above is read from the blocks that DECODED, so on a fading channel that
	// lost half of them it still advised the fast rung it was failing on (flutter 25 dB: SL8/SL9, 52 % of blocks
	// lost). A quarter or more of the blocks before the last good one missing: advise at most one rung below the
	// rung this burst came at. Not while the rung controller (GQTOR_CTRL) is on.
	{
		static const bool on = !gqtor_ctrl_on();   // (GQTOR_CTRL: the sender counts the holes itself; the advice stays a measurement)
		int last = -1, got = 0;
		for (const auto &d : br.blocks) if (d.ok && d.idx >= 0) { last = std::max(last, d.idx); got++; }
		const int holes = last + 1 - got;
		if (on && last >= 3 && holes >= 2 && 4 * holes >= last + 1) {
			const int down = signum::gqtor::next_rung(gqtor_ladder(), br.id, -1);
			if (adv == 0 || signum::gqtor::rung_index(adv) > signum::gqtor::rung_index(down)) {
				if (adv != down) log("[gqtor] peer's burst at rung " + std::to_string(br.id) + " lost " + std::to_string(holes) + " of " + std::to_string(last + 1) + " blocks -> advise rung " + std::to_string(down));
				adv = down;
			}
		}
	}
	if (adv == 0 && gqtor_auto() && signum::gqtor::rung_snr(br.id) && signum::gqtor::rung_snr(br.id)->need_db < 90 && !gqtor_agreed_.empty())
		adv = gqtor_agreed_.front();                     // measured, and too weak for any rung: advise the floor (0 would mean "no advice")
	// A burst at an M-FSK rung measures a constant-envelope signal: it does not say what OFDM will do (bench,
	// 2026-12-10: an MF3 burst read 54 dB and advised SL13; the sender jumped there from the floor, nothing decoded,
	// and its watchdog put it back on the floor 0.03 s later). Advise at most the lowest OFDM rung from it; the first
	// OFDM burst's own SNR advises the climb. The CALL's advice is capped the same way. GQTOR_FSKADV_CAP=0: off.
	{
		static const bool cap_on = [] { const char *e = SIGNUM_KNOB("GQTOR_FSKADV_CAP"); return !e || std::atoi(e) != 0; }();
		if (cap_on && adv != 0 && signum::gqtor::mf_number(br.id) > 0) {
			int low = 0;
			for (int id : gqtor_ladder()) if (!signum::gqtor::mf_number(id) && signum::gqtor::rung_snr(id) && signum::gqtor::rung_snr(id)->need_db < 90 && (low == 0 || signum::gqtor::rung_index(id) < signum::gqtor::rung_index(low))) low = id;
			if (low != 0 && signum::gqtor::rung_index(adv) > signum::gqtor::rung_index(low)) adv = low;
		}
	}
	// GQTOR_PROBEADV=1 (hiphy2, 2026-12-15): a burst at a rung above the one we last advised (the sender probing up)
	// never advises below that advice. The blocks of a failed probe that still decode are the marginal ones, and they
	// read low: with the channel estimate (GQTOR_CE) decoding some of them, a failed probe of the next rung at clean
	// 25 dB read 16 dB and advised two rungs down, and the rung controller then stayed a rung low for 65 s, until its
	// next probe (3 of 8 links, -15 % each). The probe's failure is the sender's to count; what the rung below holds
	// is known from the bursts that set the last advice, and the next burst there measures it again.
	// =2 (the DEFAULT since 2026-12-15, =0 off): only for a burst a rung ABOVE the peer's previous burst as well (a step up: the probe itself). =1 also held
	// the advice for every burst of a sender that stayed above it (the rung controller may), so on clean 6 dB the
	// advice never came down and the sender kept a rung that lost bursts (-13 %, 0 of 3).
	{
		static const int pa = [] { const char *e = SIGNUM_KNOB("GQTOR_PROBEADV"); return e ? std::atoi(e) : 2; }();
		const bool step_up = gqtor_rx_last_rung_ != 0 && !signum::gqtor::mf_number(gqtor_rx_last_rung_)
		                     && signum::gqtor::rung_index(br.id) > signum::gqtor::rung_index(gqtor_rx_last_rung_);
		if (pa && (pa == 1 || step_up) && adv != 0 && gqtor_rx_advice_ != 0 && !signum::gqtor::mf_number(br.id) && !signum::gqtor::mf_number(gqtor_rx_advice_)
		    && signum::gqtor::rung_index(br.id) > signum::gqtor::rung_index(gqtor_rx_advice_)
		    && signum::gqtor::rung_index(adv) < signum::gqtor::rung_index(gqtor_rx_advice_))
			adv = gqtor_rx_advice_;
		gqtor_rx_last_rung_ = br.id;
	}
	if (adv != gqtor_rx_advice_) log("[gqtor] peer's burst at rung " + std::to_string(br.id) + ": median block SNR " + std::to_string(int(std::lround(lo))) + " dB -> advise rung " + std::to_string(adv));
	// GQTOR_ADLOG=1 (link-adaptation study, 2026-12-13): one line per decoded data burst, for offline rung-occupancy and
	// oracle analysis (wip/snr-results/adapt-2026-12-13.md). Log only.
	{ static const bool adlog = SIGNUM_KNOB("GQTOR_ADLOG") != nullptr;
	  if (adlog) {
		  int last = -1, got = 0;
		  for (const auto &d : br.blocks) if (d.ok && d.idx >= 0) { last = std::max(last, d.idx); got++; }
		  const auto *rs = signum::gqtor::rung_snr(br.id);
		  char b[256]; std::snprintf(b, sizeof b, "[adlog] rx id %d ok %d last %d snr %.2f min %.2f chan %.2f adv %d steady %d blank %d", br.id, got, last, lo, v.front(), rs ? lo + rs->offset_db : -99.0, adv, int(gqtor_steady_), br.blanked > 0 ? 1 : 0);
		  log(b);
	  } }
	gqtor_rx_advice_ = adv;
}

// GQTOR_ACK_RUNG (2026-12-13): an OFDM short ack from a peer we last knew at an M-FSK rung moves gqtor_peer_rung_ off
// the floor. A short ACK frame is not a rung, so it never set gqtor_peer_rung_ (the data rung to try first), and after
// a peer that only acknowledges came back from the floor (its acks at MF, then OFDM short ACKs again) the rung stayed
// at MF for the rest of the link: our looks kept a floor block's window, our listen a quarter floor block + 3 s
// more, and a lost OFDM ack was never seen as one (the step-down branch skips a peer at the floor). Measured in the
// 2026-12-13 baseline and ACK_ADV A/B logs (simulator, 25 dB): 452 looks sized for the floor on the data sender
// while both ends' rungs were OFDM, against 1,084 with an end really at the floor. Its new rung: our advice, if
// that is an OFDM rung, else the lowest OFDM rung.
// A/B (simulator, 25 dB, 32 paired seeds per channel, 2 batches; clean 14 dB 18): noisy urban +206 +/- 310 cpm (+11 %,
// 17 of 32 better), NVIS +376 +/- 269 (+16 %, 22 of 32), clean 14 dB +33 +/- 85 on 12 seeds (-843 +/- 1380 on 18 with
// one run that lost its link before the switch acted). Positive on both static channels, neither beyond the spread;
// on by default as a correctness fix (the rung on record is the peer's real one). GQTOR_ACK_RUNG=0: off.
void P2Station::gqtor_ack_rung_fix()
{
	static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_ACK_RUNG"); return !e || std::atoi(e) != 0; }();
	if (!on || !gqtor_auto() || signum::gqtor::mf_number(gqtor_peer_rung_) == 0) return;
	const bool adv_ok = gqtor_rx_advice_ > 0 && !signum::gqtor::mf_number(gqtor_rx_advice_)
	                    && std::find(gqtor_agreed_.begin(), gqtor_agreed_.end(), gqtor_rx_advice_) != gqtor_agreed_.end();
	const int to = adv_ok ? gqtor_rx_advice_ : gqtor_low_ofdm();
	if (to == 0) return;
	log("[gqtor] an OFDM ack from the peer: its rung " + std::to_string(gqtor_peer_rung_) + " -> " + std::to_string(to) + " (off the floor, ACK_RUNG)");
	gqtor_peer_rung_ = to;
}

// GQTOR_GOODPUT=1 (2026-12-13, link adaptation; A/B in wip/snr-results/adapt-2026-12-13.md). The advice is read from
// the S/N of the blocks that DECODED, so under static crashes or fast fading it names a rung on which most frames are
// lost: in the baseline links (simulator, 25 dB) the sender's frames got through at SL7 23 % against SL6 80 % on noisy
// urban, at SL9 18 % against SL8 52 % on residential, at SL9 49 % against SL8 100 % on polar flutter, so the rung below
// the advice would have carried more. The sender now counts, per OFDM rung, how many of the data frames it sent were
// acknowledged (or held by the peer, selective repeat), with the counts halving every GQTOR_GP_HL seconds (default 30),
// and sends one rung lower (repeatedly) while that rung's rate times its frame success beats the chosen rung's by 10 %.
// A rung below with too few frames on record is assumed to get half of the chosen rung's losses through. Sender only,
// nothing on the air changes; it never moves into the M-FSK floor (that stays with the advice and the watchdog).
// A/B (=1, simulator, 25 dB, 7-8 paired seeds, VM load 30-70): residential +49 % (5/7), polar flutter +43 % (5/7),
// noisy urban +16 % (5/8), clean 25 +2 %, NVIS -20 % (2/7: the guess for a rung below with no record, and lost or late
// acks counted as lost frames, stepped SL7 down to SL6, which carries less there). =2 not measured cleanly (load).
// =3 = =2 plus only bursts that drew a reply are counted (see gqtor_gp_eval). Off.
static int gp_mode() { static const int m = [] { const char *e = SIGNUM_KNOB("GQTOR_GOODPUT"); return e ? std::atoi(e) : 0; }(); return m; }
static bool gp_on() { return gp_mode() != 0; }
static double gp_hl() { static const double h = [] { const char *e = SIGNUM_KNOB("GQTOR_GP_HL"); return e ? std::max(1.0, std::atof(e)) : 30.0; }(); return h; }
static double gp_min() { static const double m = [] { const char *e = SIGNUM_KNOB("GQTOR_GP_MIN"); return e ? std::max(1.0, std::atof(e)) : 4.0; }(); return m; }

double P2Station::gqtor_gp_rate(int id)
{
	const int k = gqtor_fr_.info_bits(id), body = gqtor_fr_.pitch(id);
	if (k <= 0 || body <= 0) return 0;
	return double(gq_frame_bytes(id, k) - kGqHdr) / double(body);
}

double P2Station::gqtor_gp_est(int id, double &n)
{
	n = 0;
	if (id <= 0 || id >= 64) return 1.0;
	GqGp &g = gqtor_gp_[size_t(id)];
	if (g.at != 0) { const double f = std::exp2(-double(n_ - g.at) / double(samples(gp_hl()))); g.n *= f; g.ok *= f; g.at = n_; }
	n = g.n;
	return (g.ok + 0.5) / (g.n + 1.0);
}

void P2Station::gqtor_gp_eval(bool reply, bool at_tx)
{
	if (!gqtor_gp_open_) return;
	gqtor_gp_open_ = false;
	// =3: only a burst that drew a reply is counted. A reply timer running out says nothing about the rung when the
	// reply itself was lost (NVIS: late or lost acks made SL7 look worse than it was, -20 % with =1).
	if (!reply && gp_mode() >= 3 && !gqtor_ctrl_on()) return;
	const int id = gqtor_gp_rung_;
	if (id <= 0 || id >= 64 || gqtor_gp_frames_.empty()) return;
	std::vector<std::pair<uint32_t, uint32_t>> sk;            // the frames the peer holds past its ack
	{ uint32_t o = gqtor_tx_off_; for (int x : gqtor_sent_len_) { const uint32_t L = uint32_t(gq_len(x)); if (x & kGqSacked) sk.push_back({o, o + L}); o += L; } }
	int held = 0;
	for (const auto &f : gqtor_gp_frames_) {
		if (int32_t(f.second - gqtor_tx_off_) <= 0) { held++; continue; }
		for (const auto &s : sk) if (int32_t(f.first - s.first) >= 0 && int32_t(s.second - f.second) >= 0) { held++; break; }
	}
	if (gqtor_ctrl_on()) { gqtor_ctrl_outcome(id, int(gqtor_gp_frames_.size()), held, reply, at_tx); return; }
	double n; gqtor_gp_est(id, n);                              // decays the record to now
	GqGp &g = gqtor_gp_[size_t(id)];
	g.n += double(gqtor_gp_frames_.size()); g.ok += held; g.at = n_;
	static const bool adlog = SIGNUM_KNOB("GQTOR_ADLOG") != nullptr;
	if (adlog) { char b[160]; std::snprintf(b, sizeof b, "[adlog] gp rung %d sent %d held %d (%s) record %.1f/%.1f", id, int(gqtor_gp_frames_.size()), held, reply ? "reply" : "timer", g.ok, g.n); log(b); }
}

int P2Station::gqtor_gp_pick(int to)
{
	if (!gp_on() || !gqtor_have_tx()) return to;
	const auto fsk = [](int id) { const auto *m = id > 0 ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); };
	const int from = to;
	for (int guard = 0; guard < 6; guard++) {
		const int lo = signum::gqtor::next_rung(gqtor_ladder(), to, -1);
		if (lo == to || fsk(lo) || fsk(to)) break;
		double nt, nl;
		const double st = gqtor_gp_est(to, nt);
		if (nt < gp_min()) break;
		double sl = gqtor_gp_est(lo, nl);
		if (nl < gp_min()) {
			// GQTOR_GOODPUT=1: a rung below with too few frames on record is assumed to get half of the losses through.
			// =2: it must have a record of its own (no guess). Under heavy static the losses (and the lost acks, which
			// count against the rung too) hardly depend on the rung, so the guess stepped SL7 down to SL6 where SL7
			// carried more (NVIS 25 dB, 7 seeds: -20 %).
			if (gp_mode() >= 2) break;
			sl = st + 0.5 * (1.0 - st);
		}
		sl = std::max(sl, st);
		const double rt = gqtor_gp_rate(to), rl = gqtor_gp_rate(lo);
		if (!(rl * sl > 1.1 * rt * st)) break;
		to = lo;
	}
	if (to != from) {
		double n; const double s = gqtor_gp_est(from, n);
		char b[160]; std::snprintf(b, sizeof b, "[gqtor] adapt: rung %d gets %.0f %% of its frames through (%.0f on record): rung %d carries more (GOODPUT)", from, 100.0 * s, n, to);
		log(b);
	}
	return to;
}

// ---- GQTOR_CTRL=1 (2026-12-13, experimental, off by default): the rung controller ----------------------------------
// One model at the data sender replaces the advice-follow / probe / loss-cap / GOODPUT / floor-hold rules and the
// watchdog's reset to the floor (docs/md/gqtor.md, "The rung controller").
//  - per rung: a record of replied bursts and the fraction of their frames the peer held (bursts, not frames, are
//    the unit: the frames of one burst share its fade or crash), forgotten with half-life GQTOR_CTRL_HL (180 s);
//  - per class (OFDM, M-FSK): the burst-loss rate E, the share of data bursts of which nothing got through (a collision,
//    a crash on the chirp, a lost ack): it does not depend on the rung and is kept out of the rungs' records;
//  - D, the belief that the OFDM path is down: a silent OFDM burst moves it by Bayes with E, a reply resets it;
//  - a prior for every rung from the peer's advice (its S/N report) and the need table, so nothing is guessed;
//  - one rule: send at the rung with the highest expected goodput, cycle time and reply losses included; the floor
//    is one more candidate. Probing one rung up is a short burst at most every 30 s x 2^(failed probes) (to 480 s;
//    at the floor rungs every 8 exchanges x 2^(failed probes)).
// Ideas: SampleRate (Bicket 2005) / Minstrel (measured delivery), loss differentiation (CARA, Kim et al. 2006),
// Bayesian change-point detection (Adams & MacKay 2007). The implementation is our own.
static double ctrl_hl() { static const double h = [] { const char *e = SIGNUM_KNOB("GQTOR_CTRL_HL"); return e ? std::max(5.0, std::atof(e)) : 180.0; }(); return h; }
static constexpr double kCtrlN0 = 1.0;        // the prior's weight, in bursts
static constexpr double kCtrlHazard = 0.02;   // P(OFDM path down) after a reply
static bool ctrl_fsk(int id) { const auto *m = id > 0 ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); }

static int ctrl_prior() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CTRL_PRIOR"); return e ? std::atoi(e) : 0; }(); return v; }
// GQTOR_CTRL_GAP=<dB> (2026-12-18; 0 = off): a rung whose white-noise need is more than this over the channel the peer's
// advice measures (the advised rung's need + the 2 dB advice margin) is neither chosen nor probed: its p is 0, not the
// 0.01 every rung's prior is held above. At NVIS 10 dB, with SL5 advised and the lower rungs' records run down by lost
// bursts, 0.01 times SL13/SL14's bytes out-scored them, and the probe one rung above that went to SL14 too (simulator,
// 6 links: 12 bursts at SL9-SL14, none got anything through). Fading only raises a rung's need, so the gap is safe.
static double ctrl_gap() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_CTRL_GAP"); return e ? std::max(0.0, std::atof(e)) : 0.0; }(); return v; }

void P2Station::gqtor_ctrl_reset()
{
	gqtor_ctrl_.fill(GqCtrl{});
	for (int c = 0; c < 2; c++) { gqtor_ctrl_en_[c] = gqtor_ctrl_ef_[c] = 0; gqtor_ctrl_eat_[c] = 0; }
	gqtor_ctrl_down_ = kCtrlHazard; gqtor_ctrl_failrun_ = 0; gqtor_ctrl_clean_id_ = 0; gqtor_ctrl_cleanrun_ = 0; gqtor_tx_was_probe_ = false; gqtor_ctrl_was_probe_ = false; gqtor_ctrl_probe_ = 0; gqtor_ctrl_again_ = 0; gqtor_ctrl_wcap_ = 0; gqtor_ctrl_wd_ = 0;
}

double P2Station::gqtor_ctrl_eloss(int c)
{
	if (gqtor_ctrl_eat_[c] != 0) { const double f = std::exp2(-double(n_ - gqtor_ctrl_eat_[c]) / double(samples(ctrl_hl()))); gqtor_ctrl_en_[c] *= f; gqtor_ctrl_ef_[c] *= f; }
	gqtor_ctrl_eat_[c] = n_;
	return std::min(0.7, std::max(0.05, (0.15 * 4.0 + gqtor_ctrl_ef_[c]) / (4.0 + gqtor_ctrl_en_[c])));
}

// The usable rungs in throughput order, each one's expected frame success p and expected goodput (bytes a sample).
void P2Station::gqtor_ctrl_model(std::vector<int> &ids, std::vector<double> &p, std::vector<double> &score)
{
	ids.clear();
	for (int id : gqtor_ladder()) {
		if (!signum::gqtor::mode(id) || signum::gqtor::rung_index(id) < 0 || id >= 64) continue;
		if (gq_frame_bytes(id, gqtor_fr_.info_bits(id)) - kGqHdr <= 0) continue;
		ids.push_back(id);
	}
	std::sort(ids.begin(), ids.end(), [](int a, int b) { return signum::gqtor::rung_index(a) < signum::gqtor::rung_index(b); });
	const size_t N = ids.size();
	p.assign(N, 0.0); score.assign(N, 0.0);
	// the prior: the advice says the channel clears need(advice) + the 2 dB advice margin
	const bool adv_ok = gqtor_peer_advice_ != 0 && std::find(gqtor_agreed_.begin(), gqtor_agreed_.end(), gqtor_peer_advice_) != gqtor_agreed_.end();
	const int a = adv_ok ? gqtor_peer_advice_ : gqtor_mode_;
	const auto *ra = signum::gqtor::rung_snr(a);
	const bool have_chan = ra && ra->need_db < 90;
	const double chan = have_chan ? ra->need_db + 2.0 : 0.0;
	const int prior = ctrl_prior();
	std::vector<double> p0(N), n(N), ok(N);
	for (size_t i = 0; i < N; i++) {
		GqCtrl &g = gqtor_ctrl_[size_t(ids[i])];
		if (g.at != 0) { const double f = std::exp2(-double(n_ - g.at) / double(samples(ctrl_hl()))); g.n *= f; g.ok *= f; }
		g.at = n_;
		n[i] = g.n; ok[i] = g.ok;
		const auto *rs = signum::gqtor::rung_snr(ids[i]);
		if (have_chan && rs && rs->need_db < 90) p0[i] = 1.0 / (1.0 + std::exp(-(chan - rs->need_db) / 0.8));
		else { const int d = signum::gqtor::rung_index(ids[i]) - signum::gqtor::rung_index(a); p0[i] = d < 0 ? 0.98 : d == 0 ? 0.92 : 0.1; }
		// GQTOR_CTRL_PRIOR bit 1: a rung far above the channel keeps a prior near 0, not 0.01 (times its many bytes, 0.01
		// out-scored a failing low rung: nvis 10 dB sent SL14 and SL13 bursts with SL5 advised, 2 links of 4, 2026-12-16)
		p0[i] = std::min(0.98, std::max((prior & 1) ? 1e-3 : 0.01, p0[i]));
	}
	// monotone: an untried rung does no better than a tried rung below it, no worse than a tried rung above it
	// (GQTOR_CTRL_PRIOR bit 1: "no better" scaled by how much less likely the prior makes it than the tried rung)
	auto post = [&](size_t i, double pr) { return (kCtrlN0 * pr + ok[i]) / (kCtrlN0 + n[i]); };
	for (size_t i = 0; i < N; i++) {
		double pr = p0[i];
		if (n[i] < 0.5) {
			for (size_t j = 0; j < i; j++) if (n[j] >= 0.5) pr = std::min(pr, post(j, p0[j]) * ((prior & 1) ? std::min(1.0, p0[i] / p0[j]) : 1.0));
			for (size_t j = i + 1; j < N; j++) if (n[j] >= 0.5) pr = std::max(pr, post(j, p0[j]));
		}
		p[i] = post(i, pr);
		if (have_chan && ctrl_gap() > 0) { const auto *rs = signum::gqtor::rung_snr(ids[i]); if (rs && rs->need_db < 90 && rs->need_db > chan + ctrl_gap()) p[i] = 0; }
	}
	const double pre = double(gqtor_fr_.pre_max());
	for (size_t i = 0; i < N; i++) {
		const int id = ids[i];
		const bool fsk = ctrl_fsk(id);
		const double body = double(gqtor_fr_.pitch(id, fsk ? 0 : gqtor_tx_layout(gqtor_peer_dense_)));   // block to block in a burst
		if (body <= 0) continue;
		const double W = fsk ? double(gq_mf_window()) : std::max(1.0, std::min(double(kWindowMax), std::floor(double(samples(gqtor_burst_s_)) / body)));
		const double E = gqtor_ctrl_eloss(fsk ? 1 : 0);
		// the peer's ack and the turnaround; at a floor rung the receiver looks every quarter block and holds its reply a block slot
		const double turn = fsk ? pre + double(gqtor_fr_.frame_body(id + signum::gqtor::kFskAckOff)) + 1.25 * body + double(samples(3.0))
		                        : pre + double(gqtor_fr_.frame_body(signum::gqtor::kAckId)) + double(samples(1.5));
		const double tmo = double(samples(fsk ? 4.0 : 2.0));
		const double bytes = double(gq_frame_bytes(id, gqtor_fr_.info_bits(id)) - kGqHdr) * W;
		score[i] = (fsk ? 1.0 : 1.0 - gqtor_ctrl_down_) * (1.0 - E) * p[i] * bytes / (pre + W * body + turn + E * tmo);
		gqtor_ctrl_cycle_[size_t(id)] = (pre + W * body + turn) / cfg_.fs;
	}
}

// The rung of the next data burst.
int P2Station::gqtor_ctrl_pick()
{
	std::vector<int> ids; std::vector<double> p, score;
	gqtor_ctrl_model(ids, p, score);
	gqtor_ctrl_probe_ = 0; gqtor_ctrl_wcap_ = 0;
	if (ids.empty()) return gqtor_mode_;
	// GQTOR_CTRL_PIN=<mode id> (test only, 2026-12-24): every data burst at this rung, whatever the model says: the
	// fixed-rung goodput the controller is measured against (wip/snr-results/fable-bugs-ctrl-2026-12-24.md).
	{
		static const int pin = [] { const char *e = SIGNUM_KNOB("GQTOR_CTRL_PIN"); return e ? std::atoi(e) : 0; }();
		if (pin > 0 && std::find(ids.begin(), ids.end(), pin) != ids.end()) return pin;
	}
	size_t best = 0, cur = ids.size();
	for (size_t i = 0; i < ids.size(); i++) { if (score[i] > score[best]) best = i; if (ids[i] == gqtor_mode_) cur = i; }
	// GQTOR_CTRL_PRIOR bit 1: when the model expects almost nothing anywhere (p under 0.05 at the best-scoring rung),
	// the burst goes where something is most likely to get through, not to the rung whose near-zero p times its many
	// bytes happens to score highest (nvis 10 dB: eight SL14 bursts in a row with SL5 advised, every p 0.00).
	const bool robust = (ctrl_prior() & 1) && p[best] < 0.05;
	if (robust) {
		size_t r = best;
		for (size_t i = 0; i < ids.size(); i++) if (ctrl_fsk(ids[i]) == ctrl_fsk(ids[best]) && p[i] > p[r]) r = i;
		best = r;
	}
	// Into the M-FSK floor only when it carries half as much again as the best OFDM rung: at the floor the advice says
	// nothing about the OFDM rungs above the lowest (it is read from a constant-envelope burst), both ends run floor
	// timing, and the way back is a probe. (The lowest OFDM rung and MF5 carry about the same, so without this one
	// lost burst at link-up went to the floor: polar flutter 25 dB, 1,353 cpm against 19,979.)
	if (ctrl_fsk(ids[best]) && cur < ids.size() && !ctrl_fsk(ids[cur])) {
		size_t bo = cur;
		for (size_t i = 0; i < ids.size(); i++) if (!ctrl_fsk(ids[i]) && score[i] > score[bo]) bo = i;
		// ...and only when the OFDM path is believed down or the peer itself advises a floor rung: the early estimates of a
		// link under static are a few bursts, most of them lost to crashes, and a floor chosen on them is not unlearned
		// (noisy urban 25 dB, 439 cpm against 2,655).
		const bool weak = gqtor_peer_advice_ != 0 && ctrl_fsk(gqtor_peer_advice_);
		if ((gqtor_ctrl_down_ < 0.9 && !weak) || score[best] <= 1.5 * score[bo]) best = bo;
	}
	// GQTOR_CTRL_HYS_DOWN=<f> (2026-12-24, unset = 1.2 as upward): the hysteresis for a move DOWN the ladder. Staying on
	// a rung that loses blocks costs airtime at once; a rung below that delivers costs only the rate step, and the way
	// back up is the probe. Quiet rural 20 dB: 33 s at SL9 holding 19 of 61 blocks (its record, 0.59-0.65 with two
	// whole bursts from before, never fell under the 0.51 that 1.2 asks) with SL8 at 0.97 one rung down.
	static const double hys_dn = [] { const char *e = SIGNUM_KNOB("GQTOR_CTRL_HYS_DOWN"); return e ? std::max(1.0, std::atof(e)) : 1.2; }();
	const double hys = cur < ids.size() && best < cur ? hys_dn : 1.2;
	if (cur < ids.size() && score[best] <= hys * score[cur] && !(robust && p[cur] < p[best])) best = cur;   // hysteresis: a rung change re-cuts the frames, and the estimates are noisy
	// Exploring upward: a short burst one rung up while the rung in use delivers, at most every 30 s x 2^fails
	// (every 8 of the probed rung's exchanges where those are longer than 30 s: the floor rungs).
	// From a floor rung while the peer advises an OFDM rung, the probe goes to the lowest OFDM rung, every 30 s x
	// 2^fails, whatever the floor rung's own record: the floor learns nothing about OFDM by itself, and without this
	// it was a trap (noisy urban 25 dB: 84 % of the data airtime at MF4/MF5, 725 cpm against 3,612).
	size_t ui = best + 1; bool exitp = false;
	if (ctrl_fsk(ids[best]) && gqtor_peer_advice_ != 0 && !ctrl_fsk(gqtor_peer_advice_))
		for (size_t i = best + 1; i < ids.size(); i++) if (!ctrl_fsk(ids[i])) { ui = i; exitp = true; break; }
	if (!cfg_.gqtor_chat && ui < ids.size()) {
		const int u = ids[ui];
		GqCtrl &g = gqtor_ctrl_[size_t(u)];
		const auto *ru = signum::gqtor::rung_snr(u);
		const bool adv_ok = gqtor_peer_advice_ != 0 && signum::gqtor::rung_index(gqtor_peer_advice_) >= signum::gqtor::rung_index(u);
		if (adv_ok && !exitp) g.fails = 0;               // the advice has caught up: an old failure is no longer the question
		const double every = (exitp ? 30.0 : std::max(30.0, 8.0 * gqtor_ctrl_cycle_[size_t(u)])) * double(1 << std::min(g.fails, 4));
		// GQTOR_CTRL_RETURN=1 (2026-12-24, off until measured): the way back to a rung that carried. The rung above has a
		// good record of its own (0.9 of its frames or better over a burst and more, no failed probe since) and the rung
		// in use has just delivered two whole bursts in a row: the probe goes now, not when the 30 s x 2^fails timer
		// allows. A link moved down by the advice or by one bad stretch otherwise waited out that timer (48 s at SL10).
		// It cannot flap: a return that fails counts as a failed probe (the timer doubles, and this rule is off until
		// the advice catches up), and a rung that loses frames loses the record this rule needs.
		static const bool ret_on = [] { const char *e = SIGNUM_KNOB("GQTOR_CTRL_RETURN"); return e && std::atoi(e) != 0; }();
		const bool ret = ret_on && !exitp && g.fails == 0 && g.n >= 1.0 && g.ok >= 0.9 * g.n && ids[best] == gqtor_mode_
		                 && gqtor_ctrl_clean_id_ == gqtor_mode_ && gqtor_ctrl_cleanrun_ >= 2;
		const bool due = gqtor_ctrl_again_ == u || g.tried == 0 || n_ - g.tried >= samples(every) || ret;
		if (ru && ru->need_db < 90 && p[ui] > 0 && due && (exitp ? gqtor_ctrl_[size_t(ids[best])].n >= 1.0 : gqtor_ctrl_[size_t(ids[best])].n >= 1.5 && p[best] >= 0.85)) {
			const int body = gqtor_fr_.pitch(u, gqtor_tx_layout(gqtor_peer_dense_));
			if (gqtor_ctrl_again_ != u) g.again = 0;
			gqtor_ctrl_probe_ = u; g.tried = n_; gqtor_ctrl_probe_from_ = ids[best];
			gqtor_ctrl_wcap_ = (gqtor_ctrl_again_ == u || ctrl_fsk(u)) ? 0 : std::max(1, int(samples(2.0) / std::max(1, body)));
			if (u != gqtor_mode_) { char b[200]; std::snprintf(b, sizeof b, "[gqtor] ctrl: rung %d delivers (p %.2f): probing rung %d (p %.2f, %d failed, next in %.0f s)", ids[best], p[best], u, p[ui], g.fails, every); log(b); }
			return u;
		}
	}
	// The first burst at a faster rung with no record of its own is a short one (it is an exploration like a probe).
	if (cur < ids.size() && best > cur && !ctrl_fsk(ids[best]) && gqtor_ctrl_[size_t(ids[best])].n < 0.5) {
		gqtor_ctrl_probe_ = ids[best]; gqtor_ctrl_probe_from_ = ids[cur];
		gqtor_ctrl_wcap_ = std::max(1, int(samples(2.0) / std::max(1, gqtor_fr_.pitch(ids[best], gqtor_tx_layout(gqtor_peer_dense_)))));
	}
	if (ids[best] != gqtor_mode_) {
		char b[240]; std::snprintf(b, sizeof b, "[gqtor] ctrl: rung %d (p %.2f, %.0f bit/s) -> rung %d (p %.2f, %.0f bit/s); reply loss %.2f, OFDM down %.2f, advice %d",
		                           gqtor_mode_, cur < ids.size() ? p[cur] : -1.0, cur < ids.size() ? score[cur] * 8.0 * cfg_.fs : -1.0, ids[best], p[best], score[best] * 8.0 * cfg_.fs,
		                           gqtor_ctrl_eloss(ctrl_fsk(ids[best]) ? 1 : 0), gqtor_ctrl_down_, gqtor_peer_advice_);
		log(b);
	}
	return ids[best];
}

// What became of a data burst: `held` of its `sent` frames are with the peer (reply), or its reply timer ran out.
// at_tx: counted because the next data burst is going out (no reply was matched to it): evidence only if it holds some.
void P2Station::gqtor_ctrl_outcome(int id, int sent, int held, bool reply, bool at_tx)
{
	if (id <= 0 || id >= 64 || sent <= 0) return;
	if (at_tx && held == 0) return;
	std::vector<int> ids; std::vector<double> p, score;
	gqtor_ctrl_model(ids, p, score);                           // decays the records to now
	const int c = ctrl_fsk(id) ? 1 : 0;
	const double E = gqtor_ctrl_eloss(c);
	double ph = 0.5;
	for (size_t i = 0; i < ids.size(); i++) if (ids[i] == id) ph = p[i];
	GqCtrl &g = gqtor_ctrl_[size_t(id)];
	g.at = n_;
	const bool fail = !reply || held == 0;                      // nothing of the burst got through
	double w = 1.0;
	gqtor_ctrl_en_[c] += 1.0;
	if (reply) {
		if (!c) gqtor_ctrl_down_ = kCtrlHazard;
		// at a floor rung, a reply that advises an OFDM rung is the receiver's measurement that OFDM will carry
		// (down to 0.2 at once, then halved by each further one)
		else if (held > 0 && gqtor_peer_advice_ != 0 && !ctrl_fsk(gqtor_peer_advice_) && signum::gqtor::mode(gqtor_peer_advice_)) gqtor_ctrl_down_ = std::max(kCtrlHazard, std::min(0.2, 0.5 * gqtor_ctrl_down_));
	} else if (!c) gqtor_ctrl_down_ = std::min(0.995, gqtor_ctrl_down_ / (gqtor_ctrl_down_ + (1.0 - gqtor_ctrl_down_) * std::max(E, 0.3)));   // (never faster than a 0.3 loss rate allows: early in a link the rate is not known)
	if (fail) {
		// A whole burst lost (silence, or a reply holding none of it): the class's burst-loss rate counts it, and the
		// rung is charged the posterior share that the rung, not a crash or a collision, was the cause.
		gqtor_ctrl_ef_[c] += 1.0;
		w = (1.0 - ph) / ((1.0 - ph) + ph * E);
		// a run of them: the successes on record at this rung and above are going stale
		if (gqtor_ctrl_failrun_++ > 0)
			for (int x : ids) if (signum::gqtor::rung_index(x) >= signum::gqtor::rung_index(id) && ctrl_fsk(x) == (c != 0)) gqtor_ctrl_[size_t(x)].ok *= 1.0 - 0.5 * w;
	} else gqtor_ctrl_failrun_ = 0;
	g.n += w;
	if (!fail) g.ok += double(held) / double(sent);
	if (id != gqtor_ctrl_clean_id_) { gqtor_ctrl_clean_id_ = id; gqtor_ctrl_cleanrun_ = 0; }
	gqtor_ctrl_cleanrun_ = !fail && held == sent ? gqtor_ctrl_cleanrun_ + 1 : 0;   // whole bursts in a row at this rung (GQTOR_CTRL_RETURN)
	if (reply && held > 0) gqtor_ctrl_wd_ = 0;
	const bool probe = gqtor_ctrl_was_probe_;
	gqtor_ctrl_was_probe_ = false; gqtor_ctrl_last_probe_ = probe;
	if (probe) {                                                // the probe's answer
		// GQTOR_PROBE_STRICT (2026-12-24; on: 36 short clean links +2.2 %, 5 better 0 worse; 50 long links identical; 0 = off): the probe earns its repeat at full length only when what it
		// held, at its rung's rate, beats what the rung it came from is expected to carry. "Half or more" let a probe that
		// showed the rung does NOT pay repeat for three long bursts: clean 25 dB, SL10 -> SL11 (64-QAM 0.67 -> 0.83, 1.25x
		// the bytes), 4 of 5 held = no gain over SL10 at 22 of 22, then 3-7 of 10 lost in the repeat, 10 s of a 50 s link.
		// 1: no repeat, the record decides (the timer is not doubled); 2: and it counts as a failed probe.
		static const int strict = [] { const char *e = SIGNUM_KNOB("GQTOR_PROBE_STRICT"); return e ? std::atoi(e) : 1; }();
		bool pays = true;
		if (strict && reply && sent > 0) {
			double ru = 0, sf = 0;
			for (size_t i = 0; i < ids.size(); i++) {
				if (ids[i] == id && p[i] > 0) ru = score[i] / p[i];
				if (ids[i] == gqtor_ctrl_probe_from_) sf = score[i];
			}
			if (ru > 0 && sf > 0) pays = double(held) / double(sent) * ru >= 1.05 * sf;
		}
		if (reply && 2 * held >= sent && !pays) { gqtor_ctrl_again_ = 0; if (strict >= 2) g.fails = std::min(g.fails + 1, 8); else g.fails = 0; }
		else
		if (reply && 2 * held >= sent) { g.fails = 0; gqtor_ctrl_again_ = ++g.again <= 3 ? id : 0; }   // (at most 3 more: then the record decides)
		else { g.fails = std::min(g.fails + 1, 8); gqtor_ctrl_again_ = 0; }
	} else if ((fail || (ctrl_prior() & 4)) && gqtor_ctrl_again_ == id) gqtor_ctrl_again_ = 0;
	// (GQTOR_CTRL_PRIOR bit 4: once the rung has carried a burst of its own choosing, its record decides; the pending
	// repeat no longer forces it. Without it, IC-7300 path 25 dB: a 5-of-5 probe at SL9, then two more "repeats" after
	// the record had already moved the link back to SL8, SL9 holding 35 % of its frames, 2026-12-16.)
	// GQTOR_BURST_TOL: the burst length from this burst's outcome. With selective repeat a lost frame costs its own
	// airtime only, so a burst that got most of its frames through is a reason to keep long bursts, not to cut them.
	// A probe counts only when it got through (a failed probe is about its rung, not the burst length).
	if (gqtor_burst_tol() >= 0 && !c) {
		if (!fail && double(held) >= (1.0 - gqtor_burst_tol()) * double(sent) - 1e-9) gqtor_burst_clean();
		else if (!probe) gqtor_burst_lost();
	}
	static const bool adlog = SIGNUM_KNOB("GQTOR_ADLOG") != nullptr;
	if (adlog) {
		char b[320]; std::snprintf(b, sizeof b, "[adlog] ctrl rung %d sent %d held %d (%s%s) record %.2f/%.2f p %.2f E %.2f down %.3f run %d adv %d burst %.0f",
		                           id, sent, held, reply ? "reply" : "timer", probe ? ", probe" : "", g.ok, g.n, ph, E, gqtor_ctrl_down_, gqtor_ctrl_failrun_, gqtor_peer_advice_, gqtor_burst_s_);
		log(b);
	}
}

int P2Station::gqtor_low_ofdm()
{
	int low = 0;
	for (int id : gqtor_ladder())
		if (!signum::gqtor::mf_number(id) && signum::gqtor::rung_snr(id) && signum::gqtor::rung_snr(id)->need_db < 90
		    && (low == 0 || signum::gqtor::rung_index(id) < signum::gqtor::rung_index(low))) low = id;
	return low;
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

// Send ONE SWITCH(gqtor_switch_to_) control frame at the CURRENT rung. kind kGqSwitch marks it; the target rung
// rides in byte 3. Retransmitted on the EV_GQTOR_TX timer until the peer is heard at the target rung.
void P2Station::gqtor_send_switch(int64_t at)
{
	// A SWITCH is only ever a CLIMB (downshifts are raw steps, not SWITCHes). Send it at the CURRENT rung: the
	// receiver is sized for it and decodes the small SWITCH frame there, then follows to the (faster) target and
	// both move together, the target data correctly sized at both ends. The target rung rides in byte 3.
	const int srung = gqtor_mode_;
	const int k = gqtor_fr_.info_bits(srung);
	const int nbytes = gq_frame_bytes(srung, k);
	if (nbytes < kGqHdr) { gqtor_switch_to_ = 0; return; }   // no room for the header + crc: abandon the switch
	if (++gqtor_switch_tries_ > kSwitchTries) {          // the peer never followed within the retry budget
		// The target rung could not be confirmed (peer unreachable there). Set it as the ceiling so we don't keep
		// re-attempting the same unsustainable climb, and stay put. The initiator never left the current rung, so
		// there is nothing to unwind here; a follower stranded at the target walks itself back down via its watchdog.
		log("[gqtor] SWITCH (climb) to rung " + std::to_string(gqtor_switch_to_) + " not followed after " + std::to_string(gqtor_switch_tries_) + " tries; abandoning, ceiling " + std::to_string(gqtor_switch_to_));
		gqtor_rung_ceiling_ = gqtor_switch_to_;
		gqtor_switch_to_ = 0; gqtor_switch_tries_ = 0;
		gqtor_last_progress_ = n_;                      // rearm: the climb attempt sent SWITCHes, not data — not a stuck link (prevents a spurious watchdog march off-by-one from the peer)
		gqtor_adapt_hold_ = n_ + samples(8.0);
		// ...and carry on with DATA at this rung now. Returning here left gqtor_waiting_ set from the last SWITCH
		// with no timer armed, and the idle kick will not send while "waiting": the sender fell silent for the
		// rest of the link (residential fading sim, 2026-12-05: no frame after the abandon, 300 s).
		gqtor_waiting_ = false;
		gqtor_arq_tx(at);
		return;
	}
	std::vector<uint8_t> payload(size_t(nbytes), 0x20);
	payload[0] = uint8_t(gqtor_tx_base_ & 0x7f);
	gq_head(payload, gqtor_tx_off_);
	payload[5] = gq_flags(gqtor_estab_, kGqSwitch, 0);
	payload[6] = uint8_t(gqtor_switch_to_);
	payload[7] = 0;
	const uint16_t crc = crc16_ccitt_reflected(payload.data(), size_t(nbytes - 2));
	payload[size_t(nbytes - 2)] = uint8_t(crc >> 8);
	payload[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
	std::vector<std::vector<uint8_t>> infos{ gq_pack(srung, payload, k) };
	TxBurst tb; tb.start = at;
	const int64_t frame = gqtor_make_burst(tb, srung, std::move(infos));
	if (frame <= 0) return;
	at = gqtor_tx_push(std::move(tb));
	gqtor_tx_at_ = at;
	gqtor_waiting_ = true;                          // keep the retransmit timer alive until the peer follows
	gqtor_rung_trial_until_ = std::max(gqtor_rung_trial_until_, n_ + samples(kRungTrialS));
	// the follower answers at the TARGET rung, and if it has data that answer is a full over: wait it out, or
	// the retransmit keys over the very reply that would confirm the switch
	const int64_t reply = int64_t(gqtor_fr_.pre_max()) + std::max<int64_t>(gqtor_fr_.frame_body(srung),
	                      std::max<int64_t>(gqtor_fr_.frame_body(gqtor_switch_to_), samples(kWindowBurstS)));
	schedule(at + frame + reply + samples(gqtor_tx_lead_ ? 1.2 : 2.2), EV_GQTOR_TX, at, 0);
	log("[gqtor] SWITCH -> rung " + std::to_string(gqtor_switch_to_) + " sent (at rung " + std::to_string(srung) + ")");
}

// connected ARQ, go-back-N: one transmission = ONE chirp + up to W frames (the send window) back-to-back.
// Each frame = [seq][ack][len][data...pad...][crc16]. seq numbers DATA chunks of gqtor_tx_pending_ from the
// window base; ack = our next-expected seq (cumulative). W>1 amortises the chirp and carries W chunks per
// ack-round; W=1 is plain stop-and-wait.
void P2Station::gqtor_arq_tx(int64_t at)
{
	// A QRT of ours is under way (its retries run from EV_GQTOR_TX ref -3), or we are acknowledging the peer's: no
	// data, ack, keepalive or SWITCH burst may go out over it.
	if (gqtor_qrt_tries_ > 0 || gqtor_qrt_acking_) return;
	// A burst of ours on the air now: no second burst behind it. The peer replies to the one on the air, and a burst
	// stacked 50 ms after it keyed over that reply (simplex-sim bench profile: 7-12 a run on weak paths). The on-air
	// burst's reply timer still runs, and the next burst carries what this one would have. GQTOR_STACK=1: the old way.
	{ static const bool stack = SIGNUM_KNOB("GQTOR_STACK") != nullptr;
	  if (!stack && gqtor_on_air()) { if (SIGNUM_KNOB("GQTOR_RXDBG")) log("[gqtor] rxdbg: arq_tx: a burst of ours is on the air; not stacking another"); return; } }
	// The answerer of a direct call speaks only once it has heard the caller's first burst: text typed at the
	// answerer as the link came up went out at once, on top of the caller's first data burst, and neither decoded
	// the other (bench 2026-12-10, both-ways run 603). The caller's burst, once decoded, drives our reply, which
	// carries our text.
	// (A burst of the caller's heard but not decoded releases the hold as before 2026-12-17, when it also counted as
	// "heard": our reply to it carries the advice the caller needs. It no longer ends our wait for the caller; see
	// gqtor_ans_undec_at_.)
	if (gqtor_direct_ && !master_ && gqtor_answered_at_ != 0 && !gqtor_caller_heard_ && gqtor_ans_undec_at_ == 0) {
		if (SIGNUM_KNOB("GQTOR_RXDBG")) log("[gqtor] rxdbg: answerer holds its burst until the caller's first burst is heard");
		return;
	}
	// Per-burst rung choice first: the frame size below must be the rung this burst goes out at (sizing
	// before the choice cut the first burst after every change at the old rung's size; all its CRCs failed).
	if (gqtor_auto() && gqtor_estab_) gqtor_adapt();
	const int k = gqtor_fr_.info_bits(gqtor_mode_);
	if (k <= 0) return;
	const int nbytes = gq_frame_bytes(gqtor_mode_, k), cap = nbytes - kGqHdr;
	if (cap <= 0) return;                          // too-deep rung: no room for data after seq/ack/crc — do NOT go
	                                               // active (it would never transmit a burst -> keepalive failsafe disconnect)
	gqtor_active_ = true;                          // sending a GQTor frame engages GQTor (master-side upgrade)
	// Test one-shot (GQTOR_SWITCH_TEST=<rung>): after the link is cleanly carrying, trigger a single rung change
	// so the confirmed-switch mechanism can be exercised in isolation on the sim.
	if (const char *e = SIGNUM_KNOB("GQTOR_SWITCH_TEST"))
		if (!gqtor_switch_tested_ && gqtor_switch_to_ == 0 && gqtor_estab_ && gqtor_clean_run_ >= 12) { gqtor_switch_tested_ = true; gqtor_request_rung(std::atoi(e)); }
	if (!gqtor_auto()) gqtor_adapt();              // in-link rung adaptation (climb); may set gqtor_switch_to_
	// A rung change is pending: send SWITCH frames at the current rung (not data) until the peer follows. Do NOT
	// wait for the window to drain first — a back-off happens precisely because the current rung is failing and
	// may never drain. The unacked tail stays in gqtor_tx_pending_ and is re-chunked at the new rung after the
	// commit (which clears gqtor_sent_len_), re-sent from the window base; the peer discards any duplicates.
	// The peer's multi-block burst is still arriving (we hold our reply for its next block): do not key over it.
	// The held reply (gqtor_rx_poll) sends this burst when the hold ends.
	if (gqtor_mf_owe_ && n_ < gqtor_mf_hold_until_) { if (SIGNUM_KNOB("GQTOR_RXDBG")) log("[gqtor] rxdbg: arq_tx held: the peer's M-FSK burst may continue"); return; }
	if (gqtor_switch_to_ != 0) { gqtor_send_switch(at); return; }
	// Orderly disconnect: what was queued is sent first (Ctrl-D, D), then the QRT once the peer holds all of it.
	if (gqtor_want_qrt_) { gqtor_pack(); if (gqtor_tx_pending_.empty() && gqtor_sent_len_.empty()) { gqtor_want_qrt_ = false; gqtor_qrt(); return; } }
	const int W = gqtor_eff_window();
	// Bite off NEW fixed chunks from the unframed tail of the pending buffer, up to W outstanding. Once a seq's
	// chunk length is recorded it NEVER changes, even as the user types more — so a resend carries the same
	// bytes and an ack erases exactly what that seq carried (the old fixed-cap erase lost freshly-typed bytes).
	if (cap > 0 && gqtor_switch_to_ == 0) {
		gqtor_pack();                              // newly typed text -> the stream's records (compressed when it pays)
		int framed = 0, unsent = 0;                // unsent: frames the peer does not hold (selective repeat)
		for (int n : gqtor_sent_len_) { framed += gq_len(n); if (!(n & kGqSacked)) unsent++; }
		// Every frame marked held but the window not acknowledged: the report cannot be right (the gap's own
		// frame is never held). Send them all again rather than nothing.
		if (unsent == 0 && !gqtor_sent_len_.empty()) { for (int &n : gqtor_sent_len_) n = gq_len(n); unsent = int(gqtor_sent_len_.size()); }
		while (unsent < W && framed < int(gqtor_tx_pending_.size())) {
			const int take = std::min(cap, int(gqtor_tx_pending_.size()) - framed);
			gqtor_sent_len_.push_back(take); framed += take; unsent++;
		}
	}
	// The frames this burst carries: (index from the window base, byte offset from it), skipping those the peer
	// holds.
	std::vector<std::pair<int, int>> sendf;
	{
		int o = 0;
		for (size_t c = 0; c < gqtor_sent_len_.size(); c++) {
			const int x = gqtor_sent_len_[c];
			if (!(x & kGqSacked) && int(sendf.size()) < W) sendf.push_back({int(c), o});
			o += gq_len(x);
		}
	}
	const int nf = std::max(1, int(sendf.size()));   // >=1 so an idle burst still carries the ack
	// Nothing to send but the ack: the short ACK frame, when the peer decodes it (it advertised it and has
	// heard us, so it is detecting per burst) and it is shorter than a frame at this rung (SL5-SL7b; from SL8 up
	// a data block is already shorter).
	int txid = gqtor_mode_, tk = k, tnb = nbytes;
	const auto *mdef = signum::gqtor::mode(gqtor_mode_);
	const bool floor_rung = mdef && signum::gqtor::is_fsk(*mdef);
	if (floor_rung) {
		// an M-FSK floor rung: an ack-only burst goes as the rung's own short frame (the same tones, 128 info bits),
		// never as the OFDM short ACK, which holds only where SL5 does (an ack less robust than the data it
		// acknowledges would cap the link at the ack's floor)
		if (gqtor_sent_len_.empty() && gqtor_auto() && gqtor_peer_estab_) {
			const int sid = gqtor_mode_ + signum::gqtor::kFskAckOff;
			if (signum::gqtor::mode(sid) && gqtor_fr_.frame_body(sid) < gqtor_fr_.frame_body(gqtor_mode_)) { txid = sid; tk = gqtor_fr_.info_bits(txid); tnb = gq_frame_bytes(txid, tk); }
		}
	} else if (gqtor_sent_len_.empty() && gqtor_short_ack_ && gqtor_auto() && gqtor_peer_estab_
	    && gqtor_fr_.frame_body(signum::gqtor::kAckId) < gqtor_fr_.frame_body(gqtor_mode_)) {
		// GQTOR_SACK_FULL (2026-12-24; 0 = off): not the short ACK when we hold frames past a gap. The short ACK's 12
		// bytes have no room for the held-range report (selective repeat), and it goes out whenever it is shorter than
		// a frame at OUR OWN rung. It was meant for the slow rungs' few-block bursts, but a frame of the 4-codeword
		// rungs (SL12, SL13, SL14: 0.6 s against 0.51) is longer too, and a station receiving a one-way transfer on a
		// clean channel sits at such a rung: every reply was a short ACK, no held range was ever reported, and one
		// lost block threw away every block after it in the burst (clean 32 dB, SL14: 14 of 15 blocks decoded, 4
		// counted, 11 sent again). With something to report the reply is the full frame, 0.09 s longer.
		static const bool sack_full = [] { const char *e = SIGNUM_KNOB("GQTOR_SACK_FULL"); return !e || std::atoi(e) != 0; }();
		uint32_t hs = 0, he = 0;
		if (sack_full) gq_sack(hs, he);
		if (hs == he) { txid = signum::gqtor::kAckId; tk = gqtor_fr_.info_bits(txid); tnb = tk / 8; }
	}
	std::vector<std::vector<uint8_t>> infos;
	infos.reserve(size_t(nf));
	for (int j = 0; j < nf; j++) {
		std::vector<uint8_t> payload(size_t(tnb), 0x20);
		const int ci = j < int(sendf.size()) ? sendf[size_t(j)].first : int(gqtor_sent_len_.size());
		const int off = j < int(sendf.size()) ? sendf[size_t(j)].second : int(gqtor_framed());
		payload[0] = uint8_t((gqtor_tx_base_ + ci) & 0x7f);   // seq of this data chunk (window base + its index; log only)
		if (gqtor_burst_rem_ && !floor_rung && txid != signum::gqtor::kAckId)   // kBurstRemCap: bits 6-4 = blocks of this burst after this one
			payload[0] = signum::gqtor::burst_rem_put(gqtor_tx_base_ + ci, nf - 1 - j);
		const int nd = j < int(sendf.size()) ? gq_len(gqtor_sent_len_[size_t(ci)]) : 0;
		gq_head(payload, gqtor_tx_off_ + uint32_t(off));  // this chunk's stream offset + our ack
		gqtor_tx_hi_ = std::max(gqtor_tx_hi_, gqtor_tx_off_ + uint32_t(off + nd));
		payload[5] = gq_flags(gqtor_estab_, (gqtor_ping_ && nd == 0) ? kGqPing : kGqData, nd);   // bit7 = "I have heard you" (established)
		payload[6] = uint8_t(gqtor_rx_advice_ | (gqtor_want_dense_ ? 0x80 : 0) | (gqtor_want_long_ ? 0x40 : 0));   // the rung we advise the peer to send at (0 = no advice); bit 7: send dense pilots; bit 6: the long prefix (GQTOR_LONGCP)
		payload[7] = uint8_t(nd & 0xff);
		for (int i = 0; i < nd; i++) payload[size_t(kGqHdr - 2 + i)] = uint8_t(gqtor_tx_pending_[size_t(off + i)]);
		if (nd == 0 && txid != signum::gqtor::kAckId) gq_sack_put(payload);   // ack-only: what we hold past the gap
		const uint16_t crc = crc16_ccitt_reflected(payload.data(), size_t(tnb - 2));
		payload[size_t(tnb - 2)] = uint8_t(crc >> 8);
		payload[size_t(tnb - 1)] = uint8_t(crc & 0xff);
		infos.push_back(gq_pack(txid, payload, tk));
	}
	// Dense pilots when the peer asked, or when nothing from it has decoded for 8 s. The peer asks only in a reply,
	// and it replies only once it decodes something: under fast fading at normal spacing it decodes nothing, so
	// it never asked, and the sender resent the same undecodable burst until the link ended (polar flutter 25 dB,
	// a link that came up during a fade: 0 % in 200 s, 2 of 3 runs).
	const bool starved = gqtor_last_heard_ != 0 && n_ - gqtor_last_heard_ > samples(8.0);
	if (starved && !gqtor_peer_dense_ && !gqtor_starve_dense_) log("[gqtor] nothing from the peer decoded for 8 s: sending with dense pilots until it is heard");
	gqtor_starve_dense_ = starved && !gqtor_peer_dense_;
	TxBurst tb; tb.start = at;
	const int64_t frame = gqtor_make_burst(tb, txid, std::move(infos), gqtor_tx_layout(gqtor_peer_dense_ || starved));
	if (frame <= 0) return;
	at = gqtor_tx_push(std::move(tb));
	gqtor_last_sent_ = at;
	gqtor_tx_at_ = at;
	gqtor_nak_owed_ = false;   // (GQTOR_TURN) this burst carries our ack and advice
	if ((gp_on() || gqtor_ctrl_on()) && !sendf.empty() && txid == gqtor_mode_) {   // GQTOR_GOODPUT / GQTOR_CTRL: this data burst's frames, counted at its reply
		gqtor_gp_eval(true, true);                               // (an earlier burst not yet counted: what is acked by now)
		gqtor_gp_frames_.clear();
		for (const auto &f : sendf) {
			const uint32_t s0 = gqtor_tx_off_ + uint32_t(f.second);
			gqtor_gp_frames_.push_back({s0, s0 + uint32_t(gq_len(gqtor_sent_len_[size_t(f.first)]))});
		}
		gqtor_gp_rung_ = txid; gqtor_gp_end_ = at + frame; gqtor_gp_open_ = true;
		gqtor_ctrl_was_probe_ = gqtor_ctrl_on() && gqtor_ctrl_probe_ == txid;
		gqtor_tx_was_probe_ = gqtor_ctrl_was_probe_;
	}
	gqtor_tx_ack_ = gqtor_rx_off_; gqtor_tx_data_ = !sendf.empty();
	gqtor_waiting_ = !gqtor_sent_len_.empty();     // waiting for an ack only if we actually have data frames out
	// Retransmit timeout: if no valid reply advances the window, EV_GQTOR_TX fires and resends from base.
	// The listen gap after our burst must fit the PEER'S REPLY — one reply burst plus the time it needs to
	// detect our burst ended, decode, and key up — or we retransmit ON TOP of its ack and never hear it (the
	// half-duplex collision that stalled slow rungs: a ~2 s frame with a fixed 2.5 s gap keyed up ~0.2 s into
	// the follower's reply, so the window never advanced). So SCALE the gap with the actual burst length:
	// reply ≈ one frame (pre + body), plus a fixed detect/decode/turnaround margin. The lead waits the
	// minimum; the follower waits ~1 s longer so the two cadences cannot resonate (both keying at once).
	// Per-burst detection: the peer replies at ITS rung, not ours (after our climb its ack may still be a slow
	// block several times longer than ours): fit the longer of the two, so we never key over the ack.
	int rb = gqtor_fr_.frame_body_max(gqtor_mode_);
	// The peer's rung is learned only from its DATA bursts (gqtor_rx_poll). (Sizing for the short ACK frame of a peer
	// that has only acknowledged was measured on 2026-12-08 and lost everywhere above +2 dB.)
	// Not heard yet (a new link): it replies at the rung the link started at, ours. Sizing for the slowest agreed
	// rung (an MF3 block, ~9 s) made every unanswered burst at link-up cost ~10 s of silence on both radios (bench
	// 2026-12-10); a peer that really is at a floor rung is on the air then, and carrier sense holds our
	// retransmit until its burst ends. GQTOR_LISTEN_SLOW=1: the old guess.
	static const bool listen_slow = SIGNUM_KNOB("GQTOR_LISTEN_SLOW") != nullptr;
	const int peer_guess = gqtor_peer_rung_ ? gqtor_peer_rung_
	                     : (listen_slow && !gqtor_agreed_.empty()) ? gqtor_agreed_.front() : gqtor_mode_;
	if (gqtor_auto()) rb = std::max(rb, gqtor_fr_.frame_body_max(peer_guess));
	int64_t reply_burst = int64_t(gqtor_fr_.pre_max()) + rb;   // the peer's ack burst
	const int wmf = gq_mf_window();
	{ auto fsk = [](int id) { const auto *m = id > 0 ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); };
	  // its reply may carry W_mf data blocks, if it is at a floor rung and has been sending data (an ack-only peer
	  // replies with one short frame: sizing every listen for W_mf blocks outlasted the watchdog after an SL5 probe)
	  if (wmf > 1 && fsk(gqtor_peer_rung_) && gqtor_peer_data_at_ != 0 && n_ - gqtor_peer_data_at_ < samples(60.0))
		reply_burst = int64_t(gqtor_fr_.pre_max()) + int64_t(gqtor_fr_.frame_body_max(gqtor_peer_rung_)) * wmf + std::max(0, rb - gqtor_fr_.frame_body_max(gqtor_peer_rung_)); }
	int64_t listen = reply_burst + samples(gqtor_tx_lead_ ? 1.2 : 2.2);
	// An M-FSK floor receiver cannot hear a burst end below 0 dB: it looks every quarter block and acquires the block
	// from its sync (gqtor_rx_poll), so its reply starts up to a quarter block plus a decode (1-2 s on a loaded CPU) late.
	// That holds whenever either end is at a floor rung (the peer's look interval is a quarter of the longest floor
	// block it may expect: its rung, ours, the next one down), also after we climbed to an OFDM rung above it.
	{ auto fsk = [](int id) { const auto *m = id > 0 ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); };
	  if (const int64_t fl = gqtor_floor_block()) {
		listen += fl / 4 + samples(3.0);
		// W_mf > 1: after our last full block the peer holds its reply for one more block slot (it cannot tell our
		// burst ended), so its reply comes up to a block later
		if (wmf > 1 && fsk(gqtor_mode_) && !gqtor_sent_len_.empty()) listen += fl;   // (only after our own floor data)
		// GQTOR_MF_FADE_HOLD: a peer that lost a block of a burst shorter than W_mf blocks holds up to W_mf blocks from
		// the first it decoded: up to W_mf - nf slots after our burst
		if (gq_mf_fade_hold() && wmf > 1 && fsk(gqtor_mode_) && !gqtor_sent_len_.empty() && wmf - nf > 1) listen += fl * (wmf - nf - 1);
	  } }
	{ static const bool ldbg = SIGNUM_KNOB("GQTOR_LISTENDBG") != nullptr;
	  if (ldbg) log("[gqtor] listendbg: mode " + std::to_string(gqtor_mode_) + " peer_rung " + std::to_string(gqtor_peer_rung_) + " frame " + std::to_string(double(frame) / cfg_.fs) + " s, reply_burst " + std::to_string(double(reply_burst) / cfg_.fs) + " s, listen " + std::to_string(double(listen) / cfg_.fs) + " s"); }
	schedule(at + frame + listen, EV_GQTOR_TX, at, 0);   // ref = this burst's send time (stale timeouts ignored)
	gqtor_busy_until_ = at + frame + listen;
	log("[gqtor] ARQ TX base " + std::to_string(gqtor_tx_base_) + " off " + std::to_string(gqtor_tx_off_) + " ack " + std::to_string(gqtor_rx_off_) + " (" + std::to_string(nf) + " frame(s), window " + std::to_string(W) + ") rung " + std::to_string(txid) + " data " + std::to_string(int(sendf.size())) + " dur " + std::to_string(double(frame) / cfg_.fs).substr(0, 5));
}

// The longest M-FSK floor block either end may be using: ours, the peer's last, and the next one down. An M-FSK floor
// receiver cannot hear a burst end below 0 dB: it looks every quarter block and acquires the block from its sync
// (gqtor_rx_poll), so its reply starts up to a quarter block plus a decode late. 0: no floor rung involved.
int64_t P2Station::gqtor_floor_block()
{
	auto fsk = [](int id) { const auto *m = id > 0 ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); };
	if (!fsk(gqtor_mode_) && !fsk(gqtor_peer_rung_)) return 0;
	int fl = 0;
	for (int id : {gqtor_mode_, gqtor_peer_rung_, gqtor_agreed_.empty() ? 0 : signum::gqtor::next_rung(gqtor_ladder(), gqtor_peer_rung_ ? gqtor_peer_rung_ : gqtor_mode_, -1)})
		if (fsk(id)) fl = std::max(fl, gqtor_fr_.frame_body_max(id));
	return int64_t(fl);
}

// The shape of a QRT (or QRT acknowledgement) burst sent at `rung`: at an OFDM rung kGqQrtCopies frames of the rung
// behind one chirp (as the unacknowledged QRT always was); at an M-FSK floor rung ONE of the rung's short ack frames
// (the same tones, as deep as its data, a fraction of the time: three MF data blocks made a very long burst). Both
// ends compute the same shape, so the sender can size its wait for the acknowledgement.
static bool gq_qrt_short_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_QRT_SHORT"); return !e || std::atoi(e) != 0; }(); return v; }

void P2Station::gqtor_qrt_shape(int rung, int &id, int &copies)
{
	id = rung; copies = kGqQrtCopies;
	const auto *m = rung > 0 ? signum::gqtor::mode(rung) : nullptr;
	if (m && signum::gqtor::is_fsk(*m)) {
		copies = 1;
		const int sid = rung + signum::gqtor::kFskAckOff;
		if (gqtor_auto() && signum::gqtor::mode(sid) && gqtor_fr_.frame_body(sid) < gqtor_fr_.frame_body(rung)) id = sid;
	} else if (m && gqtor_auto() && gqtor_short_ack_ && gq_qrt_short_on()) {
		// At an OFDM rung: three copies of the short ACK frame (BPSK 1/6 on all 22 carriers, ~0.4 s, a little more
		// robust than SL5; the 10-byte QRT header fits). Three frames at the rung itself made a 4.4 s burst at SL5 —
		// and a peer with only acks to send stays at SL5 — while a fast rung's QRT was the link's least robust
		// burst (2026-12-10). GQTOR_QRT_SHORT=0: at the rung, as before.
		id = signum::gqtor::kAckId;
	}
}

// Put one QRT burst (ack: the QRT acknowledgement) on the air at our current rung. Returns the sample its audio ends
// at (when a test hook withholds it, when it would have ended: the timing is kept, only the audio is not sent).
//   GQTOR_QRT_DROP=n     test: the QRT sender withholds its first n QRT bursts (a QRT lost on the way)
//   GQTOR_QRTACK_DROP=1  test: the QRT receiver withholds its acknowledgement (an ack lost on the way)
int64_t P2Station::gqtor_qrt_burst(bool ack)
{
	int id = 0, copies = 0;
	gqtor_qrt_shape(gqtor_mode_, id, copies);
	const int k = gqtor_fr_.info_bits(id);
	int64_t start = n_ + samples(0.05), end = start + samples(0.3);
	if (k <= 0) return end;
	const int nbytes = gq_frame_bytes(id, k);
	if (nbytes < kGqHdr) return end;
	std::vector<std::vector<uint8_t>> infos;
	for (int r = 0; r < copies; r++) {
		std::vector<uint8_t> p(size_t(nbytes), 0x20);
		p[0] = uint8_t((gqtor_tx_base_ & 0x7f) | (ack ? kGqQrtAckFlag : 0));
		gq_head(p, gqtor_tx_off_);
		p[5] = gq_flags(gqtor_estab_, kGqQrt, 0);
		p[6] = 0; p[7] = 0;
		const uint16_t crc = crc16_ccitt_reflected(p.data(), size_t(nbytes - 2));
		p[size_t(nbytes - 2)] = uint8_t(crc >> 8);
		p[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
		infos.push_back(gq_pack(id, p, k));
	}
	// made on the worker like every GQTor burst (gqtor_make_burst): its start may move later, so the end is taken
	// from the start it was given
	TxBurst tb; tb.start = start;
	const int64_t len = gqtor_make_burst(tb, id, std::move(infos), gqtor_tx_layout(gqtor_peer_dense_));
	if (len <= 0) return end;
	const char *drop_e = std::getenv(ack ? "GQTOR_QRTACK_DROP" : "GQTOR_QRT_DROP");
	const int drop = drop_e ? std::atoi(drop_e) : 0;
	if (ack ? drop > 0 : gqtor_qrt_tries_ <= drop) {
		log(std::string("[gqtor] test: ") + (ack ? "QRT acknowledgement" : "QRT burst") + " withheld (" + (ack ? "GQTOR_QRTACK_DROP" : "GQTOR_QRT_DROP") + ")");
		start = tb.start; end = start + len;
	} else {
		start = gqtor_tx_push(std::move(tb));
		end = start + len;
	}
	gqtor_tx_at_ = start; gqtor_last_sent_ = start;
	return end;
}

// The wait after our QRT burst for the peer's acknowledgement: its burst (the QRT shape at its rung, and at ours, the
// longer) plus the turnaround, plus a quarter floor block and a decode when a floor rung is involved (the margins
// gqtor_arq_tx allows for an ack).
int64_t P2Station::gqtor_qrt_listen()
{
	int64_t rb = 0;
	// (gqtor_rx_advice_ too: the peer sends at the rung we advised it, and a peer that has only acknowledged leaves
	// gqtor_peer_rung_ unset or stale: a 2.65 s wait for a 4.5 s SL5 acknowledgement keyed try 2 over it.)
	// (and the link's first OFDM rung while we have heard no data from the peer: a peer that has only acknowledged
	// sends at the rung it started at, SL5, unless we advised it otherwise: its 4.4 s acknowledgement (three SL5
	// copies) came after our 2.76 s wait for an SL14 one, and our try 2 keyed over it — every link's end on the
	// bench and on loopback, 2026-12-10)
	const int start_rung = (gqtor_peer_data_at_ == 0 && !gqtor_agreed_.empty()) ? [&] { for (int id : gqtor_ladder()) { const auto *m = signum::gqtor::mode(id); if (m && !signum::gqtor::is_fsk(*m)) return id; } return 0; }() : 0;
	for (int r : {gqtor_mode_, gqtor_peer_rung_, gqtor_rx_advice_, start_rung}) {
		if (r <= 0) continue;
		int id = 0, copies = 0;
		gqtor_qrt_shape(r, id, copies);
		rb = std::max(rb, int64_t(gqtor_fr_.frame_body_max(id)) * copies);
	}
	int64_t listen = int64_t(gqtor_fr_.pre_max()) + rb + samples(gqtor_tx_lead_ ? 1.2 : 2.2);
	if (const int64_t fl = gqtor_floor_block()) listen += fl / 4 + samples(3.0);
	return listen;
}

// QRT on an engaged GQTor link (one try): send the QRT burst, then wait for the peer's acknowledgement. EV_GQTOR_TX
// ref -3 fires when the wait is over without one: the next try, or after gqtor_qrt_max_tries() the teardown anyway
// (the peer may have gone, or be an older Signum that drops on the QRT without acknowledging it). The
// acknowledgement (gqtor_arq_rx_frame) schedules the teardown at once (ref -5).
void P2Station::gqtor_qrt()
{
	gqtor_qrt_tries_++;
	const int64_t end = gqtor_qrt_burst(false);
	const int64_t listen = gqtor_qrt_listen();
	gqtor_busy_until_ = end + listen;
	gqtor_cs_defer_ = 0; gqtor_cs_decn_ = 0;
	log("[gqtor] QRT: sent disconnect to peer (try " + std::to_string(gqtor_qrt_tries_) + " of " + std::to_string(gqtor_qrt_max_tries()) + "); waiting " + std::to_string(double(listen) / cfg_.fs).substr(0, 4) + " s for its acknowledgement");
	schedule(end + listen, EV_GQTOR_TX, -3, 0);
}

// The peer's QRT heard: acknowledge it (one burst at our rung), then tear down once it has gone out. Listen before
// talk first, as for an ack: the rest of the peer's burst may still be on the air (EV_GQTOR_TX ref -6 re-checks).
void P2Station::gqtor_qrt_ack()
{
	if (gqtor_channel_busy() && gqtor_cs_defer_ < kCsDefers) { gqtor_cs_defer_++; gqtor_cs_note(); schedule(n_ + samples(0.25), EV_GQTOR_TX, -6, 0); return; }
	gqtor_cs_defer_ = 0; gqtor_cs_decn_ = 0;
	const int64_t end = gqtor_qrt_burst(true);
	gqtor_busy_until_ = end;
	log("[gqtor] QRT: acknowledged the peer's disconnect; tearing down after the burst");
	schedule(end + samples(0.6), EV_GQTOR_TX, -5, 1);
}

// The peer's chirp in the audio no look has read yet (after the last finished look's window, and after the audio
// consumed), as a raw_ index; -1 if none. Not from gqtor_rx_fed_ alone: a look that decoded nothing consumes nothing,
// and its burst's chirp would hold the late NAK about that very burst. Our own bursts are muted zeros; the search
// skips silence.
int64_t P2Station::gqtor_unread_chirp()
{
	const long pre = gqtor_rx_fr_.pre_n;
	const int64_t from = std::max({gqtor_rx_fed_, gqtor_looked_to_, n_ - samples(30.0)}), len = n_ - from;
	if (len < 2 * pre) return -1;
	std::vector<float> b(static_cast<size_t>(len));
	for (int64_t i = 0; i < len; i++) b[size_t(i)] = raw_[size_t((from + i) & (kRing - 1))];
	static thread_local std::vector<float> tmpl; static thread_local double te = 0;
	if (tmpl.empty()) { tmpl = gqtor_rx_fr_.chirp(); for (float v : tmpl) te += double(v) * v; }
	double best = 0; long off = -1;
	signum::gqtor::chirp_search(b, tmpl, te, pre, long(len) - pre - 1, best, off);
	return off >= 0 && best >= signum::gqtor::chirp_min() ? from + int64_t(off) : -1;
}

// Fix 353 (2026-12-30): is the peer in the middle of a burst, as far as the protocol can tell? Carrier sense reads
// power, and under static or a fade of a few tenths of a second a burst that is on reads as an empty band: text typed
// meanwhile (the "kick") and the reply timer's retransmit then keyed 0.4-3.4 s into the peer's burst (simulator,
// noisy urban 25 dB and NVIS 10 dB: every both-keyed stretch left after fixes 351 and 352 but one). Two things say
// more than the power does. (1) A block of the burst that decoded gave the count of the blocks after it
// (gqtor_note_burst_rem): until that end the burst is on, whatever the band sounds like; replies have waited for
// it since 12-11, our own transmissions did not. (2) A chirp of the peer's in audio no look has read yet
// (gqtor_unread_chirp, which holds replies since 12-12): a burst began there, and it is over only when a look has
// read past it, or after the longest burst + 1 s. The chirp is searched for once per stretch of audio (only what
// came since the last search, with a chirp's overlap). Not at an M-FSK floor rung (no chirp there).
// GQTOR_OWN_TX_HOLD_OLD=1: off (carrier sense alone, as before).
bool P2Station::gqtor_peer_sending()
{
	static const bool old = SIGNUM_KNOB("GQTOR_OWN_TX_HOLD_OLD") != nullptr;
	if (old || !gqtor_estab_) return false;
	if (gqtor_peer_burst_end_ != 0 && n_ < gqtor_peer_burst_end_ + samples(0.05)) return true;
	{ auto fsk = [](int id) { const auto *m = id > 0 ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); };
	  if (fsk(gqtor_mode_) || fsk(gqtor_peer_rung_)) return false; }
	const long pre = gqtor_rx_fr_.pre_n;
	const int64_t base = std::max({gqtor_rx_fed_, gqtor_looked_to_, gqtor_tx_end_});
	if (gqtor_own_scan_base_ != base) { gqtor_own_scan_base_ = base; gqtor_own_scan_ = base; gqtor_own_chirp_ = -1; }
	if (gqtor_own_chirp_ < 0) {
		const int64_t from = std::max({base, gqtor_own_scan_ - 2 * int64_t(pre), n_ - samples(30.0)}), len = n_ - from;
		if (len >= 3 * pre) {
			std::vector<float> b(static_cast<size_t>(len));
			for (int64_t i = 0; i < len; i++) b[size_t(i)] = raw_[size_t((from + i) & (kRing - 1))];
			static thread_local std::vector<float> tmpl; static thread_local double tme = 0;
			if (tmpl.empty()) { tmpl = gqtor_rx_fr_.chirp(); for (float v : tmpl) tme += double(v) * v; }
			double best = 0; long off = -1;
			signum::gqtor::chirp_search(b, tmpl, tme, pre, long(len) - pre - 1, best, off);
			gqtor_own_scan_ = n_;
			if (off >= 0 && best >= signum::gqtor::chirp_min()) gqtor_own_chirp_ = from + int64_t(off);
		}
	}
	return gqtor_own_chirp_ >= 0 && n_ - gqtor_own_chirp_ < samples(gqtor_burst_max() + 1.0);
}

// GQTOR_TURN (2026-12-18): the late NAK's turn. After each burst the peer listens for its reply for at least the reply
// timer it computes in gqtor_arq_tx: the reply burst it expects (a preamble and a block at least as long as the
// shortest agreed one, dense pilots counted) plus 1.2 s for the link's lead, 2.2 s for the other end (exactly one end
// leads, so the peer leads when we do not), then a random back-off and carrier sense. Inside that
// window it never keys on its own; after it, it may key at any moment. A late NAK is decided when a look at the
// peer's second undecodable burst finishes, which under static is seconds after that burst ended (the look waits for
// the burst's end, then decodes up to ~12 s of audio, 1-4 s of CPU on a loaded machine): it then keyed inside the
// peer's back-off or the end of a carrier-sense hold, and now and then on top of its retransmit (both keyed within
// ~0.15 s, too close for either to hear the other). Both ends can compute the window from the end of the peer's burst,
// so the late NAK keys only inside it; decided after it closed, it is owed to the window after the peer's next burst
// (its retransmit), keyed there when the look at that burst has not answered by the window's end.
// The window less a margin: our key-up latency (0.08 s) plus the peer's carrier-sense window (0.1 s) plus slack.
int64_t P2Station::gqtor_turn_window()
{
	int body = 0;
	auto take = [&](int id) {   // a rung the peer can send at (not the short ack: its timer is sized by rungs)
		const int b = id > 0 && id != signum::gqtor::kAckId && signum::gqtor::mode(id) ? gqtor_fr_.frame_body_max(id) : 0;
		if (b > 0 && (body == 0 || b < body)) body = b; };
	for (int id : gqtor_agreed_) take(id);
	take(gqtor_mode_);
	return int64_t(gqtor_fr_.pre_max()) + int64_t(body) + samples(gqtor_tx_lead_ ? 2.2 : 1.2) - samples(0.35);
}

// Where the last loud stretch of [from, n_) ends (25 ms chunks, the robust power when GQTOR_RPOW is on): the end of
// the peer's burst as heard, when a look is launched at it. Loud = 8 chunks in a row (0.2 s) 2 dB over the floor: a
// single chunk 1.3 dB over it (the first try) was met by static seconds after a burst on NVIS 10 dB and put the end
// 2.9 s late, which keyed a late NAK onto the retransmit. -1: nothing loud (or no floor yet).
int64_t P2Station::gqtor_burst_tail_end(int64_t from, int64_t to, double floor_p)
{
	if (floor_p <= 0 || to - from > int64_t(kRing) - samples(1.0)) return -1;
	constexpr int64_t ck = 240;
	constexpr int run_need = 8;
	int run = 0;
	int64_t run_end = -1;
	for (int64_t c = to - ck; c >= from; c -= ck) {
		double e = 0;
		if (gq_rpow_on()) e = gqtor_pow(c, c + ck);
		else { for (int64_t i = c; i < c + ck; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; } e /= double(ck); }
		if (e > 1.585 * floor_p) {
			if (run++ == 0) run_end = c + ck;
			if (run >= run_need) return run_end;
		} else run = 0;
	}
	return -1;
}

// The end of the burst the last look was launched at, found when first asked (only a late NAK asks: no cost per look).
int64_t P2Station::gqtor_turn_end()
{
	if (gqtor_turn_end_ == -2) {
		gqtor_turn_end_ = n_ - gqtor_turn_from_ < int64_t(kRing) - samples(1.0) ? gqtor_burst_tail_end(gqtor_turn_from_, gqtor_turn_to_, gqtor_turn_floor_) : -1;
		static const bool rxdbg_t = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
		if (rxdbg_t && gqtor_turn_end_ >= 0) log("[gqtor] rxdbg: turn end " + std::to_string(double(gqtor_turn_end_) / cfg_.fs) + " s");
	}
	return gqtor_turn_end_;
}

// Key the late NAK now if the peer's reply window (after the burst gqtor_turn_end_ marks) is still open; otherwise it
// stays owed. Carrier sense still applies (a false burst end), re-checked every 0.1 s while the window lasts.
void P2Station::gqtor_turn_key(int gen)
{
	if (gen != gqtor_turn_gen_ || !gqtor_nak_owed_ || !gqtor_conn_ || !gqtor_active_ || gqtor_on_air()) return;
	const int64_t te = gqtor_turn_end();
	const int64_t dl = te >= 0 ? te + gqtor_turn_window() : -1;
	if (dl < 0 || n_ + samples(0.08) > dl) return;
	if (gqtor_channel_busy()) {
		if (n_ + samples(0.18) <= dl) schedule(n_ + samples(0.1), EV_GQTOR_TX, -21, gen);
		return;
	}
	log("[gqtor] turn: late NAK keyed " + std::to_string(double(n_ - gqtor_turn_end_) / cfg_.fs).substr(0, 4) + " s after the peer's burst ended (its reply window: " + std::to_string(double(gqtor_turn_window()) / cfg_.fs).substr(0, 4) + " s)");
	gqtor_nak_owed_ = false;
	gqtor_cs_defer_ = 0; gqtor_cs_decn_ = 0;
	gqtor_arq_tx(n_ + samples(0.08));
}

// GQTOR_FRESH (2026-12-14): the reply timer waits only for a look that may hold the peer's answer. Under heavy static,
// and more on a slow CPU, the receiver falls behind the air: a look that decodes nothing keeps its audio, so the next
// look re-reads it with a little more, each taking longer (up to 3-6 s on two VM cores), and a decode in flight held
// the reply timer 0.3 s at a time, up to 12 s. Two kinds of look cannot hold the answer to our last burst: one whose
// audio began before that burst ended, when no chirp of the peer's has come since (=2), and a repeat look at a burst
// whose first block was already wholly in a look and decoded at no rung, when no other chirp has come since (=4).
// This returns the peer's first chirp after our burst's end (and after the last such dead chirp, with 4): raw_ index,
// -1 if none. gqtor_fresh_ok_ says the "none" covers the audio up to ~now. Not at an M-FSK floor rung (its frames carry
// no chirp: the hold stays as it was).
int64_t P2Station::gqtor_fresh_live()
{
	gqtor_fresh_ok_ = false;
	const int64_t te = gqtor_tx_end_;
	if (te <= 0 || n_ < te + samples(0.3)) return -1;   // our burst on the air, or just ended (the receiver coming back)
	{ auto fsk = [](int id) { const auto *m = id > 0 ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); };
	  if (fsk(gqtor_mode_) || fsk(gqtor_peer_rung_)) return -1; }
	const long pre = gqtor_rx_fr_.pre_n;
	const int64_t after = std::max(te, (gqtor_fresh_mode() & 4) && gqtor_dead_chirp_ >= 0 ? gqtor_dead_chirp_ + int64_t(pre) : int64_t(0));
	if (gqtor_fresh_scan_tx_ != after) { gqtor_fresh_scan_tx_ = after; gqtor_fresh_scan_ = after; gqtor_fresh_chirp_ = -1; }
	if (gqtor_fresh_chirp_ < 0) {                      // searched again only past what was searched (with a chirp's overlap)
		const int64_t from = std::max({after, gqtor_fresh_scan_ - 2 * int64_t(pre), n_ - samples(30.0)}), len = n_ - from;
		if (len >= 3 * pre) {
			std::vector<float> b(static_cast<size_t>(len));
			for (int64_t i = 0; i < len; i++) b[size_t(i)] = raw_[size_t((from + i) & (kRing - 1))];
			static thread_local std::vector<float> tmpl; static thread_local double tme = 0;
			if (tmpl.empty()) { tmpl = gqtor_rx_fr_.chirp(); for (float v : tmpl) tme += double(v) * v; }
			double best = 0; long off = -1;
			signum::gqtor::chirp_search(b, tmpl, tme, pre, long(len) - pre - 1, best, off);
			gqtor_fresh_scan_ = n_;
			if (off >= 0 && best >= signum::gqtor::chirp_min()) gqtor_fresh_chirp_ = from + int64_t(off);
		}
	}
	gqtor_fresh_ok_ = gqtor_fresh_chirp_ < 0 && gqtor_fresh_scan_ >= n_ - samples(0.6);
	return gqtor_fresh_chirp_;
}

// a decoded OFDM data/ping frame of the peer's: note where its burst ends (block_end: the block's last sample).
// Called after gqtor_arq_rx_frame, so a capability agreed by this very frame counts for its burst (bench sim: the
// first data burst of a link was otherwise never held).
void P2Station::gqtor_note_burst_rem(const std::vector<uint8_t> &f, int id, int pilotP, int64_t block_end)
{
	if (!gqtor_burst_rem_ || f.size() < 8 || gq_compact(id) || id == signum::gqtor::kAckId) return;
	const int kind = (f[5] >> 5) & 3;
	if (kind != kGqData && kind != kGqPing) return;
	// GQTOR_REM_SL5 (2026-12-19): the frame check must cover the frame's own bytes. SL5's block carries 540 info bits,
	// not a whole number of bytes, so the unpacked frame has one byte more than the frame, the check over all of it
	// always failed, and no SL5 burst was ever held for: the rung that static drives links to (simulator, NVIS 10 dB:
	// acks keyed 2-4 s into the peer's SL5 burst with the hold silent). Every other rung is whole bytes.
	static const bool sl5 = [] { const char *e = SIGNUM_KNOB("GQTOR_REM_SL5"); return !e || std::atoi(e) != 0; }();
	const size_t nb = sl5 ? size_t(gq_frame_bytes(id, gqtor_fr_.info_bits(id))) : f.size();
	if (nb < 8 || f.size() < nb) return;
	const uint16_t crc = crc16_ccitt_reflected(f.data(), nb - 2);
	if (f[nb - 2] != uint8_t(crc >> 8) || f[nb - 1] != uint8_t(crc & 0xff)) return;
	const int rem = signum::gqtor::burst_rem_get(f[0]);
	// The burst's own pilot spacing: a dense block is ~30 % longer. The first version used the normal length, so under
	// fading most remaining collisions keyed 0.4-0.85 s early (simulator NVIS 25 dB, 17 pairs: +20 %, collisions 2.8 -> 2.3/link).
	const int64_t fb = int64_t(gqtor_rx_fr_.pitch(id, pilotP));   // block to block
	if (rem == 0 || fb <= 0) return;
	{ static const bool rxdbg = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr; if (rxdbg && rem >= signum::gqtor::burst_rem_sat()) log("[gqtor] rxdbg: burst rem saturated (" + std::to_string(rem) + " or more)"); }
	const int64_t end = std::min(block_end + int64_t(rem) * fb, n_ + samples(gqtor_burst_max() + 1.0));
	if (end > gqtor_peer_burst_end_) gqtor_peer_burst_end_ = end;
}

// Process ONE CRC-checked ARQ frame: slide our send window by the peer's cumulative ack, and deliver the
// peer's in-order data. No reply here — gqtor_rx_poll sends one reply burst after the whole received burst.
// Returns true if in-order data was delivered to the host.
bool P2Station::gqtor_arq_rx_frame(const std::vector<uint8_t> &by, int id)
{
	const int nbytes = gq_frame_bytes(id, gqtor_fr_.info_bits(id));   // parse at the rung this frame DECODED at (may differ from gqtor_mode_ mid-switch)
	if (int(by.size()) < nbytes || nbytes < kGqHdr) return false;
	const uint16_t got = uint16_t((uint16_t(by[size_t(nbytes - 2)]) << 8) | by[size_t(nbytes - 1)]);
	const uint16_t want = crc16_ccitt_reflected(by.data(), size_t(nbytes - 2));
	if (got != want) { if (SIGNUM_KNOB("GQTOR_FRDBG")) log("[gqtor] frdbg: CRC mismatch id " + std::to_string(id) + " nbytes " + std::to_string(nbytes) + " size " + std::to_string(by.size()) + " b0 " + std::to_string(by[0]) + " b5 " + std::to_string(by[5])); return false; }                 // bit errors: ignore; go-back-N resends
	if (SIGNUM_KNOB("GQTOR_FRDBG")) log("[gqtor] frdbg: frame id " + std::to_string(id) + " nbytes " + std::to_string(nbytes) + " b0 " + std::to_string(by[0]) + " b5 " + std::to_string(by[5]) + " b6 " + std::to_string(by[6]));
	gqtor_caller_heard_ = true;                     // a data frame (CALLs go to gqtor_callframe_rx, not here)
	if (gqtor_direct_ && master_ && !gqtor_callee_heard_ && gqtor_first_rung_ != 0 && gq_first_contact())
		log("[gqtor] first frame from " + remote_ + " decoded " + std::to_string(int(double(n_ - gqtor_direct_up_at_) / cfg_.fs)) + " s after its ANSWER");
	gqtor_callee_heard_ = true;
	gqtor_last_heard_ = n_;
	if (!gqtor_active_) gqtor_carry_txq();          // the slave's own P3 queue (a marker, a crypto record) follows it onto GQTor
	gqtor_active_ = true;                           // a valid GQTor frame engages GQTor (slave-side upgrade)
	gqtor_conn_ = true;
	gqtor_switching_ = false;                        // GQTor is now engaged: leave the "switching" suppression
	gqtor_estab_ = true; gqtor_ka_ = 0;             // the GQTor link is confirmed up (peer frame decoded) — stop the upgrade failsafe
	if (gqtor_last_progress_ == 0) gqtor_last_progress_ = n_;   // arm the watchdog from first contact (so a link stuck from the start still resets)
	const int cap = nbytes - kGqHdr;
	const uint8_t pseq = by[0];
	const uint16_t poff = uint16_t((by[1] << 8) | by[2]), pack = uint16_t((by[3] << 8) | by[4]);
	const int kind = (by[5] >> 5) & 3;
	const int lenfield = ((by[5] & 0x1f) << 8) | by[7];
	gqtor_peer_estab_ = (by[5] & 0x80) != 0;        // the peer has heard us: we can stop re-acking
	// Slide our send window by the peer's ack: the stream bytes it has delivered. Honour it only within what we
	// have ever sent (gqtor_tx_hi_): an ack beyond that cannot be real (a CRC-passing corrupt frame) and would
	// erase unsent bytes. It may end inside a frame (the frames were re-cut after a rung change while the peer
	// held part of the old cut): that frame then shrinks to its unacked tail. (Data, SWITCH and QRT alike.)
	{
		const uint32_t a = uint16_t(pack - uint16_t(gqtor_tx_off_));
		if (a > 0 && a <= gqtor_tx_hi_ - gqtor_tx_off_ && a <= gqtor_tx_pending_.size()) {
			gqtor_tx_pending_.erase(0, size_t(a));
			gqtor_tx_off_ += a;
			gqtor_acked_bytes_ += a;
			uint32_t left = a;
			while (left > 0 && !gqtor_sent_len_.empty()) {
				const uint32_t n = uint32_t(gq_len(gqtor_sent_len_.front()));
				if (n <= left) { left -= n; gqtor_sent_len_.pop_front(); gqtor_tx_base_++; gqtor_clean_run_++; }   // rung-adaptation signal: a frame acked cleanly
				else { gqtor_sent_len_.front() = int(n - left); left = 0; }   // its unacked tail: not known to be held
			}
			gqtor_retx_run_ = 0;                           // window progress: clear the no-progress retransmit run
			gqtor_noack_run_ = 0;
			// Probe above the advice after a run of fully-acknowledged bursts (see gqtor_probe_rung_).
			if (gqtor_sent_len_.empty() && gqtor_auto() && !gqtor_ctrl_on() && gqtor_have_tx() && !cfg_.gqtor_chat) {   // (GQTOR_CTRL probes by its own rule)
				// A clean burst at the rung we probed UP to halves the back-off. Not at the fall-back rung a failed probe
				// leaves in gqtor_probe_rung_: that undid the doubling at once, so a rung that always fails was probed
				// again every 3 bursts, ~11-18 s lost each time (simulator, clean 6 dB, 2026-12-08; OFDM ladder, 4 seeds: +6 dB 13.2k ->
				// 16.2k cpm, +2 dB 3.9k -> 4.4k).
				if (gqtor_probe_rung_ != 0 && gqtor_mode_ == gqtor_probe_rung_) { gqtor_probe_good_++; if (gqtor_ok_run_ == 0 && gqtor_probe_up_) gqtor_probe_backoff_ = std::max(1, gqtor_probe_backoff_ / 2); }
				if (++gqtor_ok_run_ >= 3 * gqtor_probe_backoff_) {
					const int up = signum::gqtor::next_rung(gqtor_ladder(), gqtor_mode_, +1);
					if (up != gqtor_mode_ && (gqtor_peer_advice_ == 0 || signum::gqtor::rung_index(up) > signum::gqtor::rung_index(gqtor_peer_advice_))
					    && (gqtor_loss_cap_ == 0 || signum::gqtor::rung_index(up) <= signum::gqtor::rung_index(gqtor_loss_cap_))) {
						gqtor_probe_rung_ = up; gqtor_probe_good_ = 0; gqtor_probe_up_ = true;
						log("[gqtor] adapt: " + std::to_string(gqtor_ok_run_) + " clean bursts at rung " + std::to_string(gqtor_mode_) + " -> probing rung " + std::to_string(up) + " (advice " + std::to_string(gqtor_peer_advice_) + ")");
					}
					gqtor_ok_run_ = 0;
				}
			} else if (!gqtor_sent_len_.empty()) gqtor_ok_run_ = 0;   // part of the burst lost: not a clean burst
			if (gqtor_burst_tol() >= 0 && gqtor_ctrl_on()) {}  // GQTOR_BURST_TOL: the burst's outcome sets the length (gqtor_ctrl_outcome)
			else if (gqtor_sent_len_.empty()) gqtor_burst_clean();   // the whole burst acknowledged: maybe longer bursts
			// GQTOR_PROBE_BURST=1 (2026-12-24, off until measured): frames lost from the rung controller's probe (or its
			// repeats) do not shorten the bursts. A failed probe is about its rung, not the burst length: the silent-burst
			// path has said so since the controller came (p2_station_link.cpp), this one, the usual end of a probe (part of
			// it acknowledged), did not, so every failed probe on a steady channel cost 2 s of burst length and three
			// clean bursts to get it back (clean 25 dB: 6 s -> 4 s bursts for 22 s after the SL11 probe).
			else if (gq_probe_burst() && gqtor_ctrl_on() && gqtor_tx_was_probe_) {}
			else gqtor_burst_lost();
			// An acknowledged burst lifts the loss cap: back to the rung that failed, and on the next one away
			// altogether (the advice then governs). It used to rise one rung per burst, so a single loss low on the
			// ladder (a collision at the start, or the clipped rungs at the bottom) took ~8 bursts to climb out of
			// while the peer advised the top rung: clean 40 dB at equal PEP, ~84k instead of ~135k cpm.
			// (A per-rung failure back-off, a rung that kept failing tried again only after 1, 2, 4, 8 clean bursts below
			// it, was measured on the weak bench path on 2026-12-10 and lost: ~1,200 cpm against ~5,200. Removed.)
			if (gqtor_loss_cap_ != 0) {
				const int up = signum::gqtor::next_rung(gqtor_ladder(), gqtor_loss_cap_, +1);
				if (gqtor_loss_at_ != 0 && signum::gqtor::rung_index(gqtor_loss_cap_) < signum::gqtor::rung_index(gqtor_loss_at_)) gqtor_loss_cap_ = gqtor_loss_at_;
				else gqtor_loss_cap_ = (up == gqtor_loss_cap_ || gqtor_loss_at_ != 0) ? 0 : up;
				if (gqtor_loss_cap_ == 0) gqtor_loss_at_ = 0;
			}
			gqtor_last_progress_ = n_; gqtor_stall_resets_ = 0;   // watchdog: the send window advanced (genuine progress clears the dead-link counter)
		}
	}
	// Selective repeat: the range the peer holds past its ack. The frames wholly inside it are not sent again.
	if (kind == kGqData && lenfield == 0 && (pseq & 0x80) && nbytes >= kGqSackMin) {
		const uint32_t base = gqtor_tx_off_, held = gqtor_tx_hi_ - gqtor_tx_off_;
		// the first range in bytes 8-11, further ones behind byte 12 (GQTOR_SACK_N; see gq_sack_put)
		int more = 0;
		if (gq_sack_n() && nbytes >= 13 + 4 + 2 && (by[12] & 0xF0) == 0xA0) more = std::min(int(by[12] & 0x0F), (nbytes - 2 - 13) / 4);
		uint32_t bytes = 0; int marked = 0;
		for (int r = 0; r <= more; r++) {
			const uint8_t *q = r == 0 ? &by[8] : &by[13 + 4 * (r - 1)];
			const uint32_t rs = uint16_t(uint16_t((q[0] << 8) | q[1]) - uint16_t(base));
			const uint32_t re = uint16_t(uint16_t((q[2] << 8) | q[3]) - uint16_t(base));
			if (!(rs > 0 && rs < re && re <= held)) continue;
			uint32_t o = 0; bytes += re - rs;
			for (int &x : gqtor_sent_len_) {
				const uint32_t L = uint32_t(gq_len(x));
				if (!(x & kGqSacked) && L > 0 && o >= rs && o + L <= re) { x |= kGqSacked; marked++; }
				o += L;
			}
		}
		if (marked) log("[gqtor] peer holds " + std::to_string(bytes) + " bytes past its ack: " + std::to_string(marked) + " frame(s) not resent");
	}
	gqtor_waiting_ = !gqtor_sent_len_.empty();
	// A D waiting for this ack (gqtor_want_qrt_): everything is acknowledged now, so the QRT goes at once rather than
	// with the next keepalive (an ack-only burst draws no reply of ours)
	if (gqtor_want_qrt_ && !gqtor_waiting_ && gqtor_tx_pending_.empty() && gqtor_plain_.empty() && gqtor_qrt_tries_ == 0) gqtor_kick();
	// Rung change (initiator): we hear the peer at the TARGET rung => it has switched => commit to it.
	if (!gqtor_auto() && gqtor_switch_to_ != 0 && id == gqtor_switch_to_) {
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
	if (kind == kGqQrt) {
		// The teardown is scheduled, not done here: the copies after this one in the same burst are still to be
		// processed, and they must find the link as it was.
		if (pseq & kGqQrtAckFlag) {                  // the QRT acknowledgement
			if (gqtor_qrt_tries_ > 0 && !gqtor_qrt_confirmed_ && !gqtor_qrt_acking_) {
				gqtor_qrt_confirmed_ = true;
				log("[gqtor] peer acknowledged our QRT (try " + std::to_string(gqtor_qrt_tries_) + "); disconnecting");
				schedule(n_, EV_GQTOR_TX, -5, 0);
			} else if (gqtor_qrt_tries_ == 0 && !gqtor_qrt_acking_) {
				// an acknowledgement of a QRT we never sent: the peer holds the link to be over, so do we (no burst of
				// ours: there is nothing to acknowledge)
				gqtor_qrt_acking_ = true;
				log("[gqtor] peer acknowledged a QRT we did not send: it has ended the link; disconnecting");
				schedule(n_, EV_GQTOR_TX, -5, 2);
			}
			return true;
		}
		if (!gqtor_qrt_acking_ && !gqtor_qrt_confirmed_) {   // the QRT (ours may have crossed it: acknowledge it all the same)
			gqtor_qrt_acking_ = true; gqtor_cs_defer_ = 0; gqtor_cs_decn_ = 0;
			log(std::string("[gqtor] peer sent QRT") + (gqtor_qrt_tries_ > 0 ? " (crossing ours)" : "") + "; acknowledging, then disconnecting");
			schedule(n_ + samples(0.02), EV_GQTOR_TX, -6, 0);
		}
		return true;
	}
	if (kind == kGqPing) { gqtor_force_reply_ = true; return false; }   // idle keepalive: answer it (the reply carries our ack)
	if (kind == kGqSwitch) {                         // SWITCH to rung by[6] (receiver follows)
		const int target = int(by[6]);
		if (!gqtor_auto() && target != 0 && target != gqtor_mode_ && signum::gqtor::mode(target)) {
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
	if (!gqtor_auto() && gqtor_switch_to_ == 0 && gqtor_rung_trial_until_ <= n_ && id != gqtor_mode_
	    && signum::gqtor::rung_index(id) >= 0 && signum::gqtor::rung_index(id) < signum::gqtor::rung_index(gqtor_mode_)) {
		log("[gqtor] following peer down to rung " + std::to_string(id));
		gqtor_rung_ceiling_ = gqtor_mode_;             // the rung we are leaving is too fast; match the peer's ceiling
		gqtor_mode_ = id;
		gqtor_rung_alt_ = 0; gqtor_w_cap_ = 0; gqtor_climb_backoff_ = 1;
		gqtor_retx_run_ = 0; gqtor_clean_run_ = 0; gqtor_decode_fail_ = 0;
		gqtor_sent_len_.clear();
		gqtor_adapt_hold_ = n_ + samples(8.0); gqtor_last_progress_ = n_; gqtor_last_decode_ = n_;
	}
	// the peer's advice for our sending rung (data/ack frames only; SWITCH uses byte 3 for its target)
	const int advb = int(by[6] & 0x3f);
	if (gqtor_auto()) {
		const bool d = (by[6] & 0x80) != 0;
		if (d != gqtor_peer_dense_) log(std::string("[gqtor] peer asks for ") + (d ? "dense pilots (fast fading)" : "normal pilot spacing"));
		gqtor_peer_dense_ = d;
		if (!gq_compact(id) || signum::gqtor::is_fsk_ack(id)) {   // GQTOR_LONGCP: bit 6 (of the compact headers only an M-FSK ack's carries it)
			const bool l = (by[6] & 0x40) != 0;
			if (l != gqtor_peer_long_ && signum::gqtor::long_cp_on()) log(std::string("[gqtor] peer asks for ") + (l ? "the long cyclic prefix (long delay spread)" : "the normal cyclic prefix"));
			gqtor_peer_long_ = l;
		}
	}
	if (advb != 0 && signum::gqtor::mode(advb)) {
		gqtor_peer_advice_run_ = advb == gqtor_peer_advice_ ? gqtor_peer_advice_run_ + 1 : 1;
		gqtor_peer_advice_ = advb;
	}
	const int len = std::min(cap, lenfield);
	gqtor_rx_last_full_ = kind == kGqData && cap > 0 && len == cap;   // more blocks may follow it in the burst (W_mf)
	if (len > 0) { gqtor_rx_data_seen_ = true; gqtor_peer_data_at_ = n_; }        // a data-bearing frame (new OR duplicate): we owe the sender an ack so a lost ack self-heals
	// Deliver the peer's data in stream order. A frame starting at or before what we have delivered and reaching
	// past it gives its new part; one wholly delivered is a duplicate. One starting beyond it (a gap: an earlier
	// frame was lost) is kept (selective repeat) and delivered when the gap fills
	// and go-back-N resends it. len==0 is an ack-only / keepalive frame.
	bool delivered = false;
	auto deliver = [&](const std::string &w) {
		gqtor_rx_off_ += uint32_t(w.size());
		const std::string raw = gqtor_srx_.feed(w); // the stream's records -> the run-length-coded stream (inflated as it arrives)
		const size_t base = rx_.size();
		const std::string t = rle_.feed(raw);       // the same expander as P3: runs, escapes, and system sequences out
		rx_ += t;                                   // deliver to the host (pty/telnet/GUI read rx_)
		pstats_.rx_bytes += raw.size();             // the panel's chars in / per minute, counted as P3 counts (its decoded bytes):
		                                            // never counted on GQTor, so a receiving station's counters sat at 0 (bench 2026-12-10)
		for (auto &e : rle_.si.ext_done) if (si_rx_.size() < 16) si_rx_.push_back({base + e.pos, std::move(e.body)});   // our 'X' SIs: encryption, signing, the marker (host layer)
		rle_.si.ext_done.clear();
		std::string show; for (char c : t) show += (uint8_t(c) >= 32 && uint8_t(c) < 127) ? c : '?';
		log("[gqtor] RX text (seq " + std::to_string(pseq & (gqtor_burst_rem_ ? 0x0f : 0x7f)) + (gqtor_burst_rem_ && signum::gqtor::burst_rem_wide() && ((pseq >> 4) & 7) == 7 ? "?" : "") + "): \"" + show + "\"");
		gqtor_rx_next_++;
		delivered = true;
		gqtor_last_progress_ = n_; gqtor_stall_resets_ = 0;   // watchdog: new in-order data delivered (genuine progress clears the dead-link counter)
	};
	const int ahead = int(int16_t(uint16_t(poff - uint16_t(gqtor_rx_off_))));   // >0: a gap; <=0: -ahead bytes already held
	if (len > 0 && ahead <= 0 && -ahead < len) {
		std::string w; for (int i = -ahead; i < len; i++) w += char(by[size_t(kGqHdr - 2 + i)]);
		deliver(w);
		// the gap may be filled now: deliver what was kept beyond it, in order
		while (!gqtor_ooo_.empty()) {
			auto it = gqtor_ooo_.begin();
			const uint32_t a = it->first, b = a + uint32_t(it->second.size());
			if (a > gqtor_rx_off_) break;
			std::string rest = b > gqtor_rx_off_ ? it->second.substr(size_t(gqtor_rx_off_ - a)) : std::string();
			gqtor_ooo_bytes_ -= it->second.size();
			gqtor_ooo_.erase(it);
			if (!rest.empty()) deliver(rest);
		}
	} else if (len > 0 && ahead > 0 && ahead < 30000) {
		const uint32_t a = gqtor_rx_off_ + uint32_t(ahead);
		std::string w; for (int i = 0; i < len; i++) w += char(by[size_t(kGqHdr - 2 + i)]);
		auto it = gqtor_ooo_.find(a);
		if (it == gqtor_ooo_.end() && gqtor_ooo_bytes_ + w.size() <= 65536) { gqtor_ooo_bytes_ += w.size(); gqtor_ooo_.emplace(a, std::move(w)); }
		else if (it != gqtor_ooo_.end() && it->second.size() < w.size() && gqtor_ooo_bytes_ - it->second.size() + w.size() <= 65536) { gqtor_ooo_bytes_ += w.size() - it->second.size(); it->second = std::move(w); }
	}
	// front panel Traffic/Error: a decoded GQTor frame is a good check, so show green while data arrives and
	// neutral on an ack-only/keepalive — never leave the stale P3 red (2) that the switch froze on the slave.
	led_te_ = (len > 0 && delivered) ? 1 : 0;
	led_ir_ = 0;
	// The panel's packet checks and Quality: a frame with new data or an ack is good, data held already a repeat
	// (a burst heard but not decoded is the error: gqtor_rx_poll). GQTor counted none, so Quality read "none" on
	// every GQTor link (bench 2026-12-10).
	pk_count(len > 0 && !delivered && ahead <= 0 ? 2 : 0);
	return delivered;
}

// Robust power of ring[a..b) (2026-12-07, GQTOR_ROBUST_CAP=1): the median of 12.5 ms sub-chunk energies instead of
// their mean, so a few crashes of static inside a window no longer read as signal (burst-end test never firing,
// capture waiting for the cap) or as noise (floor inflated). Gaussian noise: median/mean of a 120-sample chi^2 ~0.994.
// Off (default): the plain mean, as before.
static bool gq_robust_cap()
{
	static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_ROBUST_CAP"); return e && std::atoi(e) != 0; }();
	return on;
}
// The median of ring[a..b)'s 12.5 ms sub-chunk powers (GQTOR_ROBUST_CAP's floor chunks).
static double gq_qpow_median(const std::vector<float> &ring, int64_t mask, int64_t a, int64_t b)
{
	constexpr int64_t S = 120;
	std::vector<double> sub;
	for (int64_t c = a; c + S <= b; c += S) {
		double e = 0;
		for (int64_t i = c; i < c + S; i++) { const double v = ring[size_t(i & mask)]; e += v * v; }
		sub.push_back(e / double(S));
	}
	if (sub.empty()) return 0;
	std::nth_element(sub.begin(), sub.begin() + long(sub.size() / 2), sub.end());
	return sub[sub.size() / 2];
}
static double gq_pow(const std::vector<float> &ring, int64_t mask, int64_t a, int64_t b)
{
	const int64_t n = b - a;
	if (n <= 0) return 0;
	if (!gq_robust_cap() || n < 240) {
		double e = 0;
		for (int64_t i = a; i < b; i++) { const double v = ring[size_t(i & mask)]; e += v * v; }
		return e / double(n);
	}
	constexpr int64_t S = 120;
	static thread_local std::vector<double> sub;
	sub.clear();
	for (int64_t c = a; c + S <= b; c += S) {
		double e = 0;
		for (int64_t i = c; i < c + S; i++) { const double v = ring[size_t(i & mask)]; e += v * v; }
		sub.push_back(e / double(S));
	}
	std::nth_element(sub.begin(), sub.begin() + long(sub.size() / 2), sub.end());
	return sub[sub.size() / 2];
}

void P2Station::gqtor_rx_poll()
{
	// switching mode failsafe: if GQTor never engages, revert to P3 rather than stay mute forever
	if (gqtor_switching_ && !gqtor_active_ && n_ - gqtor_switch_at_ > samples(15.0)) {
		gqtor_switching_ = false;
		log("[gqtor] switch did not engage in time; reverting to P3");
		// The peer's "over" may have come while we listened for GQTor: with text waiting, take the link at its next packet
		if (!txq_.empty() && state_ == ST_IRS) { bk_req_ = true; log("[gqtor] our text waits: breaking in at the peer's next packet"); }   // bounds P3 discarded on a lost escalation-S; still > the slowest robust-rung engage
	}
	gqtor_watchdog();   // guaranteed escape: reset a stuck link to the robust entry rung (coordination-free)
	if (!gqtor_active_ && !gqtor_switching_) return;   // the watchdog dropped the link: launch nothing (see below)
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
	if (gqtor_dec_.valid() && fut_ready(gqtor_dec_, gqtor_dec_n_)) {
		signum::gqtor::DecodedBurst br = gqtor_dec_.get();
		gqtor_dec_ = {};
		// GQTOR_TEST_LINK_DEAF=1 (test): the answerer of a direct call hears nothing on the link (the caller's bursts below
		// the data floor while its CALL got through): no frame decoded, no chirp
		{ static const bool deaf = SIGNUM_KNOB("GQTOR_TEST_LINK_DEAF") != nullptr;
		  if (deaf && gqtor_direct_ && !master_) { for (auto &d : br.blocks) d.ok = false; br.corr = 0; br.chirp_at = -1; br.corr_at = -1; } }
		gqtor_looked_to_ = gqtor_snap_base_ + gqtor_snap_len_;
		gqtor_look_empty_ = std::none_of(br.blocks.begin(), br.blocks.end(), [](const auto &d) { return d.ok; });
		// A timed look (floor rung, ours or the peer's) that decoded an OFDM burst whose last block ends at the end
		// of the audio: more blocks may still be arriving, and they carry no chirp of their own. Drop the result and
		// look again a block later (the audio is kept), at most ~16 times; above 0 dB the burst end is heard anyway.
		if (gqtor_poll_launch_ && br.id > 0 && br.id != signum::gqtor::kAckId && !br.blocks.empty() && gqtor_poll_defers_ < 16) {
			const auto *m = signum::gqtor::mode(br.id);
			const int64_t bb = gqtor_fr_.frame_body(br.id);
			if (m && !signum::gqtor::is_fsk(*m) && gqtor_snap_len_ - int64_t(br.consumed) < bb + samples(0.3)) {
				gqtor_poll_defers_++;
				gqtor_poll_hold_ = n_ + std::max<int64_t>(samples(0.5), bb);
				if (gqtor_active_ || gqtor_switching_) schedule(n_ + samples(0.03), EV_GQTOR_RX, 0, 0);
				return;
			}
		}
		gqtor_poll_defers_ = 0;
		// A look the capture cap launched (no burst end heard for ~10 s) that found a chirp too late in its audio for
		// the slowest rung's first block: that burst had only begun. Keep it, from just before its chirp, for the look
		// at its end, instead of logging it as heard but not decoded (advising a rung down, the panel's error) and
		// consuming the chirp, which lost the burst unless an M-FSK candidate's keep happened to hold it (bench
		// 2026-12-10, N0GQ-1, replayed with tools/gqtor-replay). GQTOR_CAP_INCOMPLETE=0: off.
		{
			static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_CAP_INCOMPLETE"); return !e || std::atoi(e) != 0; }();
			const bool none = std::none_of(br.blocks.begin(), br.blocks.end(), [](const auto &d) { return d.ok; });
			if (on && gqtor_look_capped_ && none && br.chirp_at >= 0 && gqtor_auto() && !gqtor_agreed_.empty()) {
				int64_t maxb = 0;
				for (int id : gqtor_agreed_) if (!signum::gqtor::mf_number(id)) maxb = std::max<int64_t>(maxb, gqtor_fr_.frame_body_max(id));
				if (gqtor_snap_len_ - (int64_t(br.chirp_at) + gqtor_fr_.pre_n) < maxb) {
					gqtor_rx_fed_ = gqtor_snap_base_ + std::max<int64_t>(0, int64_t(br.chirp_at) - samples(0.15));
					if (SIGNUM_KNOB("GQTOR_RXDBG")) log("[gqtor] rxdbg: capped look ends inside a burst (chirp at " + std::to_string(double(gqtor_snap_base_ + br.chirp_at) / cfg_.fs) + " s): kept for the next look");
					if (gqtor_active_ || gqtor_switching_) schedule(n_ + samples(0.03), EV_GQTOR_RX, 0, 0);
					return;
				}
			}
		}
		static const bool rxdbg = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
		if (rxdbg) { int ok = 0; for (const auto &d : br.blocks) ok += d.ok; log("[gqtor] rxdbg: decoded snap@" + std::to_string(gqtor_snap_base_) + " (" + std::to_string(double(gqtor_snap_base_) / cfg_.fs) + " s) corr " + std::to_string(br.corr) + " blocks " + std::to_string(ok) + " consumed " + std::to_string(br.consumed) + " id " + std::to_string(br.id) + " lines " + std::to_string(br.lines) + " chirp_at " + (br.chirp_at >= 0 ? std::to_string(double(gqtor_snap_base_ + br.chirp_at) / cfg_.fs) : std::string("-")) + " corr_at " + (br.corr_at >= 0 ? std::to_string(double(gqtor_snap_base_ + br.corr_at) / cfg_.fs) : std::string("-")) + " len " + std::to_string(double(gqtor_snap_len_) / cfg_.fs) + " took " + std::to_string(double(n_ - gqtor_dbg_launch_n_) / cfg_.fs) + " pattern " + [&br] { std::string p; for (const auto &d : br.blocks) { if (d.idx < 0) continue; while (int(p.size()) < d.idx) p += '0'; p += '1'; } return p; }()); }
		gqtor_rx_fed_ = gqtor_snap_base_ + br.consumed;
		gqtor_fsk_note_look(br);
		// a burst of the answerer's, decoded or not: it is on the link (GQTOR_FIRST_CONTACT bit 4 then waits for the idle timeout)
		if (gqtor_direct_ && master_ && br.corr >= 0.4 && !gqtor_callee_burst_) {
			gqtor_callee_burst_ = true;
			if (gq_first_contact() & 4) log("[gqtor] a burst from " + remote_ + " heard (chirp " + std::to_string(br.corr).substr(0, 4) + "): it is on the link");
		}
		if (br.corr >= 0.4 && br.id != gq_call_rung() && !signum::gqtor::is_fsk_call(br.id)) {   // see gqtor_answered_at_
			// A direct call we answered: an undecoded burst does not prove that the caller heard our ANSWER. It may be
			// its next CALL, too weak to decode: an M-FSK CALL the link fails on reads as a chirp (0.97 at 25 dB) at an
			// OFDM rung. Taken for the caller's first burst (before 2026-12-17), it kept us on a dead link while the
			// caller called on and fell back to P1, which we heard only after the idle timeout (the caller made to miss
			// the ANSWER, we to miss the repeated CALLs: 4 of 4 connected through P1 at ~100 s). It now only keeps us
			// waiting while the caller could still be calling; a decoded frame (gqtor_arq_rx_frame) is the proof.
			// Two such bursts that start closer together than a CALL cycle cannot both be CALLs (the caller keys a CALL
			// at most once a cycle, after the previous one: its hold only delays it): the caller is sending on the link,
			// so it heard us, as before. (Without that, a live link whose bursts we could not yet decode was given up
			// once the caller could no longer be calling: noisy urban 5 dB, 1 of 20 links lost, 2026-12-17.)
			if (gqtor_direct_ && !master_ && gqtor_answered_at_ != 0 && !gqtor_caller_heard_) {
				if (std::none_of(br.blocks.begin(), br.blocks.end(), [](const auto &d) { return d.ok; })) {
					const int crung = gqtor_call_heard_id_ ? gqtor_call_heard_id_ : gq_call_rung();
					const double cyc = gq_call_cycle(gqtor_fr_, crung, cfg_.fs);
					const int64_t at = gqtor_snap_base_ + int64_t(br.chirp_at >= 0 ? br.chirp_at : std::max(0L, br.corr_at));
					const int64_t gap = gqtor_ans_undec_at_ != 0 ? at - gqtor_ans_undec_at_ : 0;
					if (gap > samples(1.0) && gap < samples(cyc - 1.0)) {
						log("[gqtor] bursts from " + remote_ + " " + std::to_string(double(gap) / cfg_.fs).substr(0, 4) + " s apart, not decoded: not CALLs (a CALL cycle is " + std::to_string(cyc).substr(0, 4) + " s); it heard our ANSWER");
						gqtor_caller_heard_ = true;
					} else if (n_ <= gqtor_ans_wait_until_) {
						if (gap > samples(1.0) || gqtor_ans_undec_at_ == 0) gqtor_ans_undec_at_ = at;
						if (n_ - gqtor_answered_at_ > samples(3.0)) log("[gqtor] a burst from " + remote_ + " not decoded (chirp " + std::to_string(br.corr).substr(0, 4) + ", id " + std::to_string(br.id) + "): still waiting for its first burst or a repeated CALL");
						gqtor_answered_at_ = gqtor_ans_rearm_at_ = std::max(gqtor_answered_at_, n_);
					}
				}
			} else gqtor_caller_heard_ = true;
		}
		bool any = false, delivered = false, heard_failed = false, call_again = false;
		gqtor_rx_data_seen_ = false;
		const int64_t acked_before = gqtor_acked_bytes_;
		const uint32_t rxoff_before = gqtor_rx_off_;   // (GQTOR_MF_FADE_HOLD: where the peer's burst began in its stream,
		std::vector<std::pair<uint32_t, uint32_t>> ooo_before;   // and what it skips: the frames we hold past a gap)
		if (gq_mf_fade_hold()) for (const auto &kv : gqtor_ooo_) ooo_before.push_back({kv.first, uint32_t(kv.second.size())});
		const bool waiting_before = gqtor_waiting_;
		for (const auto &d : br.blocks) {
			if (!d.ok) continue;
			if (gqtor_conn_) {
				if (gqtor_direct_ && (br.id == gq_call_rung() || signum::gqtor::is_fsk_call(br.id)) && gqtor_callframe_rx(gq_bits_to_bytes(d.info), d.snr_db, br.id)) { call_again = true; continue; }   // a repeated CALL: re-answered
				{ const auto fr = gq_unpack(br.id, d.info); delivered = gqtor_arq_rx_frame(fr, br.id) || delivered; gqtor_note_burst_rem(fr, br.id, br.pilotP, gqtor_snap_base_ + int64_t(d.consumed)); any = true; }
			}
			else {
				const std::vector<uint8_t> by = gq_bits_to_bytes(d.info);
				std::string t; for (uint8_t c : by) if (c >= 32 && c < 127) t += char(c);
				while (!t.empty() && t.back() == ' ') t.pop_back();
				log("[gqtor] RX decoded: \"" + t + "\"");
			}
		}
		// GQTOR_GOODPUT: the peer's reply to our last data burst says which of its frames got through
		if (any && gqtor_conn_ && gqtor_gp_open_ && gqtor_snap_base_ + int64_t(br.consumed) > gqtor_gp_end_ + samples(0.3)) gqtor_gp_eval(true);
		// A failed probe answered by the peer (2026-12-11; GQTOR_PROBE_NOPROG=0: off): the
		// peer's reply to our burst at the probe rung acknowledged nothing new. It is a late NAK (the peer heard a
		// burst it could not decode) with lower advice. The reply drives our next burst at once (gqtor_reply_or_defer
		// below), so the reply timer, where a lost burst is charged, never fires, and the probe rung outranks the
		// lower advice in gqtor_adapt: the sender resent the whole window at the failed rung until the 25 s
		// watchdog dropped the link to the floor (simulator, clean 14 dB: 25-75 s lost per run). Charge the loss
		// here, as the reply timer would have. Only a reply that ended after our burst did: one already on the air
		// when we keyed says nothing about our burst. Measured (6 paired seeds, 60,000 chars in 200 s): clean 14 dB
		// 17,900 -> 31,300 cpm, every run complete; quiet rural 20 dB, in the 3 of 12 runs where it acted: +164 %,
		// 0, +16 %; never acted on polar flutter 25 dB.
		{ static const bool noprog = [] { const char *e = SIGNUM_KNOB("GQTOR_PROBE_NOPROG"); return !e || std::atoi(e) != 0; }();
		  if (noprog && any && gqtor_conn_ && waiting_before && gqtor_acked_bytes_ == acked_before && gqtor_estab_
		      && gqtor_auto() && signum::gqtor::adapt_on() && !gqtor_agreed_.empty()
		      && gqtor_probe_rung_ != 0 && gqtor_mode_ == gqtor_probe_rung_
		      && gqtor_tx_end_ > 0 && gqtor_snap_base_ + int64_t(br.consumed) > gqtor_tx_end_ + samples(1.0)) {
			  log("[gqtor] adapt: the peer's reply acknowledged nothing of our burst at probe rung " + std::to_string(gqtor_mode_) + ": a lost burst");
			  gqtor_noack_loss();
		  } }
		// GQTOR_FRESH: a chirp whose burst's first block was wholly in this look and decoded at no rung is dead: the reply
		// timer does not wait for later looks at it (gqtor_fresh_live)
		if (!any && br.chirp_at >= 0 && gqtor_conn_ && br.id > 0) {
			const int pr = gqtor_peer_rung_ > 0 && signum::gqtor::mf_number(gqtor_peer_rung_) == 0 ? gqtor_peer_rung_ : gqtor_low_ofdm();
			const int64_t need = int64_t(gqtor_rx_fr_.pre_max()) + std::max<int64_t>(pr > 0 ? gqtor_rx_fr_.frame_body_max(pr) : 0, gqtor_rx_fr_.frame_body_max(signum::gqtor::kAckId)) + samples(0.1);
			const int64_t c = gqtor_snap_base_ + int64_t(br.chirp_at);
			if (gqtor_snap_len_ - int64_t(br.chirp_at) >= need && c > gqtor_dead_chirp_) gqtor_dead_chirp_ = c;
		}
		if (any) gqtor_last_ack_ = br.id == signum::gqtor::kAckId;   // GQTOR_ACK_FIRST
		if (any) { gqtor_last_decode_ = n_; gqtor_decode_fail_ = 0; gqtor_fail_step_at_ = 0; if (br.id != signum::gqtor::kAckId) gqtor_peer_rung_ = signum::gqtor::fsk_rung_of(br.id); else gqtor_ack_rung_fix(); }   // decoded something: not starved, not failing
		else if (gqtor_auto() && gqtor_estab_ && br.corr >= 0.6 && !gqtor_agreed_.empty() && !call_again   // (a repeated CALL decoded fine)
		         && ![this] { auto fsk = [](int id) { const auto *m = id ? signum::gqtor::mode(id) : nullptr; return m && signum::gqtor::is_fsk(*m); };
		                      return fsk(gqtor_mode_) || fsk(gqtor_peer_rung_) || fsk(gqtor_rx_advice_); }()) {
			// (Not at an M-FSK floor rung: there the receiver looks every quarter block, most looks fail by design, and
			// the OFDM chirp detector reads ~0.6 on M-FSK audio; this branch then advised a rung down and replied on
			// every look, colliding with the peer's burst. Floor rungs carry no chirp to judge by.)
			// A clear chirp but no rung decoded its first block: the peer's burst was too fast for the channel.
			// Advise one rung below what it last used (or below our standing advice, if lower). Without this the
			// advice stood at its last good value while the peer's bursts failed, and a peer with nothing but acks
			// to send (so it never misses an ack itself) kept acking at a rung we could not hear (2026-12-05).
			// (the peer's rung unknown: the rung we advised it, before the ladder's floor — a peer that only ever sent
			// short ACKs left it unknown, and one ack lost under our own burst advised it MF3, bench 2026-12-10)
			const int from = gqtor_peer_rung_ ? gqtor_peer_rung_ : gqtor_rx_advice_ ? gqtor_rx_advice_ : gqtor_agreed_.front();
			int adv = signum::gqtor::next_rung(gqtor_ladder(), from, -1);
			if (gqtor_rx_advice_ != 0 && signum::gqtor::rung_index(gqtor_rx_advice_) < signum::gqtor::rung_index(adv)) adv = gqtor_rx_advice_;
			// GQTOR_STATIC_HOLD (signum::gqtor::static_hold_db, default 4 dB, 2026-12-12): not into the M-FSK floor on a lost burst while the peer's last
			// decoded burst (within 30 s) measured at least this SNR: the loss was a static crash or a collision, not a
			// weak channel. At the floor every reply wait grows to ~24 s (noisy urban 25 dB: 6-10 dB block SNR, yet
			// the link spent long stretches at MF after single lost bursts).
			{ static const double hold = signum::gqtor::static_hold_db();
			  if (hold > -1e8 && signum::gqtor::mf_number(adv) > 0 && signum::gqtor::mf_number(from) == 0
			      && gqtor_last_decode_ != 0 && n_ - gqtor_last_decode_ < samples(30.0) && gqtor_rx_snr_db_ >= hold) {
				  if (adv != gqtor_rx_advice_) log("[gqtor] peer's burst lost, but its last decoded at " + std::to_string(int(gqtor_rx_snr_db_)) + " dB: advice held above the M-FSK floor");
				  adv = from; } }
			// One step per advice the peer could have heard: a further step only once we have sent a burst since the
			// last one. Several looks at one burst (the capture cap, the burst's end) and the peer's next burst, sent
			// before it heard us, each stepped down: SL6, SL5, MF5 in 5 s on the bench (2026-12-10), the peer then
			// spent 13 s at MF5 on a channel that carried SL7. GQTOR_FAIL_STEP_ONCE=0: a step at every failed look.
			static const bool once = [] { const char *e = SIGNUM_KNOB("GQTOR_FAIL_STEP_ONCE"); return !e || std::atoi(e) != 0; }();
			if (once && gqtor_fail_step_at_ != 0 && gqtor_last_sent_ <= gqtor_fail_step_at_ && gqtor_rx_advice_ != 0) adv = gqtor_rx_advice_;
			else if (adv != gqtor_rx_advice_) gqtor_fail_step_at_ = n_;
			// GQTOR_CTRL: a peer that is sending data learns of the lost burst from our reply (nothing of it held) and
			// its controller charges the rung; the advice stays our S/N measurement, not a second charge for one loss.
			// A peer that only acknowledges has no such record of its own: for it the step above stands.
			const bool ctrl_hold = gqtor_ctrl_on() && gqtor_rx_advice_ != 0 && gqtor_peer_rung_ != 0 && gqtor_peer_data_at_ != 0 && n_ - gqtor_peer_data_at_ < samples(60.0);
			if (ctrl_hold) adv = gqtor_rx_advice_;
			if (adv != gqtor_rx_advice_) log("[gqtor] peer's burst heard (chirp " + std::to_string(br.corr).substr(0, 4) + ") but not decoded at any rung -> advise rung " + std::to_string(adv));
			gqtor_rx_advice_ = adv;
			if (!ctrl_hold) gqtor_peer_rung_ = adv;         // and try that rung first next time
			heard_failed = true;
			led_te_ = 2; pk_count(1);                       // front panel: a burst heard, nothing decoded (Traffic/Error red)
		}
		else gqtor_decode_fail_++;                      // a burst produced no valid frame: cue to widen (marginal rung)
		// A burst heard (a clear chirp, its end heard) that decoded at no rung on two looks at the same audio: go past it.
		// A look that decodes nothing consumes nothing (the audio is kept for a look at another rung), so the receiver
		// then re-read that burst at each capture cap, moving on ~1.5 s a look, and fell ~10 s behind the air; the cap
		// then cut the sender's next burst after its first few blocks (the rest carry no chirp: lost), and a late NAK
		// went out while that burst was still waiting to be looked at (simulator, after a failed probe, clean 14 dB
		// every seed, quiet rural often; 2026-12-11). The second look's window ends after the burst (its tail was
		// quiet), so the next one starts there. Measured (simulator, paired seeds, 60,000 chars in 200 s): clean 14 dB
		// +20 %, quiet rural 20 dB +34 %, quiet rural 25 dB +44 %, polar flutter 25 dB +28 % (48 pairs), residential
		// 25 dB +6 % (36 pairs, within the spread). Going only past the dead chirp instead lost the clean 14 dB gain.
		// GQTOR_SKIP_DEAD=0: off.
		{
			static const bool skip_dead = [] { const char *e = SIGNUM_KNOB("GQTOR_SKIP_DEAD"); return !e || std::atoi(e) != 0; }();
			// GQTOR_SKIPDBG (measurement only, with the skip off): log where the skip would have gone, and any later
			// look that decoded blocks from a chirp before that point (audio the skip would have thrown away)
			static const bool skipdbg = SIGNUM_KNOB("GQTOR_SKIPDBG") != nullptr;
			const auto *m = br.id > 0 ? signum::gqtor::mode(br.id) : nullptr;
			auto t = [this](int64_t x) { return std::to_string(double(x) / cfg_.fs).substr(0, 7); };
			if (skipdbg && !skip_dead && any && gqtor_skipdbg_mark_ > 0) {
				int ok = 0; for (const auto &d : br.blocks) ok += d.ok;
				const int64_t cp = br.chirp_at >= 0 ? gqtor_snap_base_ + int64_t(br.chirp_at) : -1;
				if (gqtor_snap_base_ < gqtor_skipdbg_mark_)
					log("[gqtor] skipdbg: look from " + t(gqtor_snap_base_) + " decoded " + std::to_string(ok) + " blocks, chirp at " + (cp >= 0 ? t(cp) : std::string("?")) + ", id " + std::to_string(br.id) + "; the skip would have gone to " + t(gqtor_skipdbg_mark_) + " (dead chirp at " + t(gqtor_skipdbg_chirp_) + ")"
					    + (cp >= 0 && cp < gqtor_skipdbg_mark_ ? ": LOST BY SKIP" : ": after the mark"));
				gqtor_skipdbg_mark_ = 0;
			}
			if ((skip_dead || skipdbg) && !any && br.corr >= 0.6 && !gqtor_look_capped_ && !gqtor_poll_launch_ && m && !signum::gqtor::is_fsk(*m)) {
				if (gqtor_dead_base_ == gqtor_snap_base_) {
					if (skip_dead) {
						// The chirp search stops at the first chirp over the bar, so a second burst whose chirp lies inside
						// the dead look's window was thrown away with it (7 of 87 would-skips, simulator 2026-12-11; 11 blocks
						// decoded later in one). Search the audio after the dead burst's first block for another chirp, and
						// go only as far as just before it. GQTOR_SKIP_SECOND=0: off (to the window's end, as before).
						static const bool second = [] { const char *e = SIGNUM_KNOB("GQTOR_SKIP_SECOND"); return !e || std::atoi(e) != 0; }();
						int64_t to = gqtor_snap_base_ + gqtor_snap_len_ - samples(0.15);
						if (second && br.chirp_at >= 0) {
							const long pre = gqtor_rx_fr_.pre_n;
							const int64_t s0 = gqtor_snap_base_ + int64_t(br.chirp_at) + pre + int64_t(std::max(1, gqtor_rx_fr_.frame_body(br.id)));
							const int64_t e = gqtor_snap_base_ + gqtor_snap_len_;
							if (e - s0 > 2 * pre && e - s0 < samples(60.0)) {
								std::vector<float> b(size_t(e - s0));
								for (int64_t i = 0; i < e - s0; i++) b[size_t(i)] = raw_[size_t((s0 + i) & (kRing - 1))];
								const std::vector<float> tmpl = gqtor_rx_fr_.chirp();
								double te = 0; for (float v : tmpl) te += double(v) * v;
								double best = 0; long off = -1;
								signum::gqtor::chirp_search(b, tmpl, te, pre, long(b.size()) - pre - 1, best, off);
								if (off >= 0 && best >= signum::gqtor::chirp_min()) {
									to = std::min(to, s0 + int64_t(off) - samples(0.05));
									log("[gqtor] a later chirp inside the dead burst's window (at " + std::to_string(double(s0 + off) / cfg_.fs).substr(0, 7) + " s, corr " + std::to_string(best).substr(0, 4) + "): going only that far");
								}
							}
						}
						gqtor_rx_fed_ = std::max(gqtor_rx_fed_, to);
						log("[gqtor] a burst heard but not decoded on two looks: going past it");
					} else {
						gqtor_skipdbg_mark_ = gqtor_snap_base_ + gqtor_snap_len_ - samples(0.15);
						gqtor_skipdbg_chirp_ = br.chirp_at >= 0 ? gqtor_snap_base_ + int64_t(br.chirp_at) : -1;
						log("[gqtor] skipdbg: would skip from " + t(gqtor_snap_base_) + " to " + t(gqtor_skipdbg_mark_) + " (chirp at " + t(gqtor_skipdbg_chirp_) + ", corr " + std::to_string(br.corr).substr(0, 4) + ")");
					}
					gqtor_dead_base_ = -1;
				} else gqtor_dead_base_ = gqtor_snap_base_;
			} else if (any) gqtor_dead_base_ = -1;
		}
		gqtor_note_rx_snr(br);
		// Reply when there is a reason: the burst CARRIED DATA (new or duplicate — a cumulative re-ack is cheap
		// and idempotent, and without it a single lost ack deadlocks go-back-N forever), we have data to send,
		// the peer has not yet confirmed it heard us, OR a SWITCH just arrived (reply at the new rung so the
		// initiator hears us there and commits). Stay quiet only on a pure ack-only/keepalive burst, so idle.
		// A late NAK (2026-12-10): two undecodable bursts in a row and nothing sent by us for 10 s. A receiver with only
		// acks to send stays silent while it cannot decode, so its advice to go lower never left it, and the sender
		// took the silence for a dead peer (bench, weak path: 50 s silent, link dropped). Never on a working link,
		// unlike a NAK for every failed burst (measured 2026-12-06: it lost to false NAKs). GQTOR_LATE_NAK=0: off.
		static const bool late_nak_on = [] { const char *e = SIGNUM_KNOB("GQTOR_LATE_NAK"); return !e || std::atoi(e) != 0; }();
		if (any) gqtor_heard_failed_run_ = 0; else if (heard_failed) gqtor_heard_failed_run_++;
		const bool late_nak = late_nak_on && heard_failed && gqtor_heard_failed_run_ >= 2 && n_ - gqtor_last_sent_ > samples(10.0);
		if (late_nak) log("[gqtor] " + std::to_string(gqtor_heard_failed_run_) + " bursts heard but not decoded, nothing sent for 10 s: answering with our ack and advice (rung " + std::to_string(gqtor_rx_advice_) + ")");
		// The first burst of a link the peer leads is answered even when it carries no data: a caller sends one at
		// once (its ack, "I heard your ANSWER", nothing queued yet) and holds its next burst for our reply, which an
		// empty frame from a peer that has heard us never drew: ~4.4 s lost at every link-up, the text typed meanwhile
		// waiting (bench and loopback, 2026-12-10). Our reply also carries the advice, so the caller climbs at once.
		// GQTOR_FIRST_REPLY=0: off.
		static const bool first_reply_on = [] { const char *e = SIGNUM_KNOB("GQTOR_FIRST_REPLY"); return !e || std::atoi(e) != 0; }();
		const bool first_reply = first_reply_on && any && !gqtor_tx_lead_ && !gqtor_rx_first_done_;
		if (any) gqtor_rx_first_done_ = true;
		bool reply = gqtor_conn_ && ((any && (delivered || gqtor_rx_data_seen_ || gqtor_have_tx() || !gqtor_peer_estab_)) || first_reply || gqtor_force_reply_ || late_nak);
		// GQTOR_TURN: a reply for no reason but the late NAK keys only inside the peer's reply window (gqtor_turn_window);
		// decided after it, it is owed to the next one. Anything decoded answers in the usual way.
		if (gq_turn_on()) {
			if (any) gqtor_nak_owed_ = false;
			const bool other = gqtor_conn_ && ((any && (delivered || gqtor_rx_data_seen_ || gqtor_have_tx() || !gqtor_peer_estab_)) || first_reply || gqtor_force_reply_);
			if (late_nak && !other) {
				reply = false;
				const bool was = gqtor_nak_owed_;
				gqtor_nak_owed_ = true;
				if (!was) gqtor_nak_owed_at_ = n_;
				const int64_t te = gqtor_turn_end();
				const int64_t dl = te >= 0 ? te + gqtor_turn_window() : -1;
				if ((dl < 0 && !gqtor_look_capped_) || (was && n_ - gqtor_nak_owed_at_ > samples(15.0))) {
					// No burst end to time it from (a burst we cannot hear above the floor), or owed 15 s without a window
					// this receiver could meet (it runs that far behind): the late NAK goes now, as without the turn.
					log(std::string("[gqtor] turn: late NAK sent without a window (") + (dl < 0 ? "no burst end heard" : "owed 15 s") + ")");
					reply = true;
				} else if (dl >= 0 && n_ + samples(0.08) <= dl) gqtor_turn_key(gqtor_turn_gen_);
				else if (!was) log("[gqtor] turn: late NAK decided " + (te >= 0 ? std::to_string(double(n_ - te) / cfg_.fs).substr(0, 4) + " s after the peer's burst ended" : std::string("on a look at the capture cap"))
				                   + ", after its reply window (" + std::to_string(double(gqtor_turn_window()) / cfg_.fs).substr(0, 4) + " s): owed to the window after its next burst");
			}
		}
		// Multi-block bursts at the M-FSK floor (GQTOR_MF_WINDOW = W_mf > 1): the peer may send up to W_mf blocks back
		// to back, and below 0 dB we cannot hear its burst end. After a data block carrying the rung's FULL payload more
		// may follow, so hold the reply until the next block slot has passed (the block's end + one block + a look and
		// a decode), at most W_mf blocks from the first. A short frame, an ack, a SWITCH/ping, or the W_mf-th block ends
		// the hold at once; a failed look inside it does not (the deadline does).
		if (gq_mf_window() > 1 && gqtor_conn_) {
			// The hold ends when a FINISHED look has covered the next block slot (its audio reached the slot's end) and
			// found no new block there: a fixed deadline raced the look (the look window is sized for the longest
			// candidate block, the next rung down's, so it came after a deadline of one block: the reply keyed over
			// blocks 2-3, 2026-12-07). gqtor_mf_hold_until_ is only a safety net.
			int nblk = 0; int64_t last_end = 0, first_start = 0;
			const int64_t fb = br.id > 0 ? int64_t(gqtor_rx_fr_.frame_body(br.id)) : 0;
			const int64_t snap_end = gqtor_snap_base_ + gqtor_snap_len_;
			for (const auto &d : br.blocks) if (d.ok) { if (nblk == 0) first_start = gqtor_snap_base_ + int64_t(d.consumed) - fb; nblk++; last_end = gqtor_snap_base_ + int64_t(d.consumed); }
			const bool mfdata = any && signum::gqtor::mf_number(br.id) > 0 && gqtor_rx_last_full_ && !gqtor_force_reply_;
			if (mfdata) {
				if (!gqtor_mf_owe_) {
					gqtor_mf_held_ = 0;
					// GQTOR_MF_FADE_HOLD: the first block decoded need not be the burst's first. A burst begins at what the
					// sender had unacknowledged, which is what we had delivered (unless our last ack was lost: then it
					// begins behind it, and this reads 0): a first decoded frame k blocks past it had k blocks before it.
					int before = 0;
					if (gq_mf_fade_hold()) {
						const int capb = gq_frame_bytes(br.id, gqtor_rx_fr_.info_bits(br.id)) - kGqHdr;
						for (const auto &d : br.blocks) if (d.ok) {
							const auto fr = gq_unpack(br.id, d.info);
							if (capb > 0 && fr.size() >= 3) {
								uint32_t diff = (uint32_t((fr[1] << 8) | fr[2]) - (rxoff_before & 0xffff)) & 0xffff;
								if (diff < 0x8000) {
									// the frames we already hold in between were not sent again (selective repeat)
									const uint32_t d0 = diff;
									for (const auto &o : ooo_before) if (o.first - rxoff_before < d0) diff -= std::min(diff, o.second);
									before = std::min(gq_mf_window() - 1, int(diff) / capb);
								}
							}
							break;
						}
						if (before > 0) log("[gqtor] the peer's first M-FSK block decoded is " + std::to_string(before) + " block(s) into its burst (stream offset)");
					}
					gqtor_mf_held_ = before;
					gqtor_mf_hold_cap_ = first_start + fb * (gq_mf_window() - before);
				}
				gqtor_mf_fb_ = fb;
				gqtor_mf_held_ += nblk;
				gqtor_mf_slot_end_ = std::min(last_end + fb, gqtor_mf_hold_cap_);
				// more may follow: hold, unless W_mf blocks came or this look already held the next slot (nothing there)
				if (reply && gqtor_mf_held_ < gq_mf_window() && snap_end < gqtor_mf_slot_end_ + samples(0.2)) {
					gqtor_mf_owe_ = true;
					gqtor_mf_hold_until_ = gqtor_mf_slot_end_ + 2 * fb + samples(6.0);
					reply = false;
				}
			} else if (gqtor_mf_owe_ && any) reply = true;   // an ack / short frame / other rung after held blocks: reply now
			else if (gqtor_mf_owe_ && !any && snap_end >= gqtor_mf_slot_end_ + samples(0.2)) {   // the slot was looked at: empty
				// GQTOR_MF_FADE_HOLD: an empty slot short of W_mf blocks from the burst's first may be a block lost to a fade, with
				// more of the burst after it: hold for the next slot too (the cap: no burst is longer than W_mf blocks)
				if (gq_mf_fade_hold() && gqtor_mf_fb_ > 0 && gqtor_mf_slot_end_ + gqtor_mf_fb_ / 2 <= gqtor_mf_hold_cap_) {
					gqtor_mf_slot_end_ = std::min(gqtor_mf_slot_end_ + gqtor_mf_fb_, gqtor_mf_hold_cap_);
					gqtor_mf_hold_until_ = gqtor_mf_slot_end_ + 2 * gqtor_mf_fb_ + samples(6.0);
					log("[gqtor] the peer's next M-FSK block slot decoded nothing, short of its " + std::to_string(gq_mf_window()) + "-block burst: holding the reply for the slot after it (to " + std::to_string(double(gqtor_mf_slot_end_) / cfg_.fs).substr(0, 6) + " s)");
					reply = false;
				} else reply = true;
			}
			else if (gqtor_mf_owe_) reply = false;           // a look that ended before the slot did: keep holding
			if (reply) gqtor_mf_owe_ = false;
		}
		if (reply) gqtor_reply_or_defer();
		gqtor_force_reply_ = false;
	}
	// the held reply's safety deadline (no decode in flight: a look that may still hold a block is waited for)
	if (gqtor_mf_owe_ && n_ >= gqtor_mf_hold_until_ && !gqtor_dec_.valid()) {
		gqtor_mf_owe_ = false;
		if (gqtor_conn_) gqtor_reply_or_defer();
	}
	// The link went down above (the peer's QRT, a dead-link disconnect): stop here. disconnect_quiet() had already
	// waited for and dropped gqtor_dec_ and zeroed gqtor_rx_fed_, so step 2 below went on to launch a NEW decode
	// over the whole ring (gqtor_rx_fed_ 0 is clamped to the oldest audio) with nothing to collect it: polling
	// stops with the link. It ran on gqtor_rx_fr_ beside the call scanner's decodes (the overlap disconnect_quiet()
	// waits to avoid), then sat in gqtor_dec_ until the NEXT GQTor link's first poll (a direct call's or a P3
	// upgrade's) collected it and set gqtor_rx_fed_ back to that old snapshot, up to 55 s before the link: the
	// next looks decoded the previous link's audio again. On the air (bench, 2026-12-10) that audio held the
	// QRT: the answerer of a direct call 28 s after a P3->GQTor link ended by a QRT dropped the new link 0.9 s
	// after answering it, on "peer sent QRT". (Simulator: the orphan launch after every GQTor disconnect, QRT or
	// watchdog, and the next link's receiver chewing through 50 s of old audio for 26 s.)
	if (!gqtor_active_ && !gqtor_switching_) return;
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
		// Per-burst rung detection: the peer may send any agreed rung, so size by the SHORTEST block (a burst can
		// be that short) and cap by the longest burst any rung can make (kWindowBurstS, or one slow block).
		int maxbody = body;
		if (gqtor_auto() && !gqtor_agreed_.empty()) {
			body = 0;
			// (maxbody: OFDM rungs only. An M-FSK floor block (~9 s at MF3) made the cap below ~26 s, longer than the
			// 15 s a P3 upgrade's receiver waits for the first GQTor burst: at 10 dB, with no floor seed, the first SL5
			// burst was never decoded and the upgrade fell back to P3 every time (tests/gqtor_upgrade_test SNR=10,
			// 2026-12-10). A burst at a floor rung is looked for in the fsk_len path below, and a floor block a look
			// cuts short is kept for the next look (find_decode_burst_auto).)
			for (int id : gqtor_agreed_) { const int b = gqtor_fr_.frame_body(id); if (b > 0 && (body == 0 || b < body)) body = b; if (!signum::gqtor::mf_number(id)) maxbody = std::max(maxbody, gqtor_fr_.frame_body_max(id)); }
			if (gqtor_short_ack_) { const int b = gqtor_fr_.frame_body(signum::gqtor::kAckId); if (b > 0 && b < body) body = b; }
			for (int id : gqtor_agreed_) { const int sid = id + signum::gqtor::kFskAckOff; if (signum::gqtor::is_fsk_ack(sid)) { const int b = gqtor_fr_.frame_body(sid); if (b > 0 && b < body) body = b; } }
			if (body <= 0) body = gqtor_fr_.frame_body(gqtor_mode_);
		}
		// At an M-FSK floor rung (ours or the peer's) a burst cannot be seen in the noise below 0 dB: the window
		// always holds the longest block that may come (the rungs either end may be on, and the next one down, and
		// their short frames), and is decoded every quarter of it (the "cap" below); the acquisition finds the block.
		int64_t fsk_len = 0;
		{
			auto fsk = [&](int id) { const auto *m = signum::gqtor::mode(id); return id > 0 && m && signum::gqtor::is_fsk(*m); };
			if ((fsk(gqtor_mode_) || fsk(gqtor_peer_rung_))) {
				std::vector<int> ids{gqtor_mode_, gqtor_peer_rung_, gqtor_rx_advice_};
				// nothing heard from the peer yet, or for a while: it may be at the agreed floor (where its watchdog sends it)
				if (!gqtor_agreed_.empty() && (gqtor_peer_rung_ == 0 || n_ - gqtor_last_decode_ > samples(20.0))) ids.push_back(gqtor_agreed_.front());
				if (!gqtor_agreed_.empty()) ids.push_back(signum::gqtor::next_rung(gqtor_ladder(), gqtor_mode_, -1));
				for (int id : ids) {
					if (fsk(id)) fsk_len = std::max<int64_t>(fsk_len, gqtor_fr_.frame_body(id));
					if (fsk(id) && signum::gqtor::mode(id + signum::gqtor::kFskAckOff)) fsk_len = std::max<int64_t>(fsk_len, gqtor_fr_.frame_body(id + signum::gqtor::kFskAckOff));
				}
			}
		}
		// GQTOR_FSK_RELOOK: just after a look that decoded M-FSK data blocks, the rest of that burst is at the same rung:
		// the next look needs one more such block, not the longest floor block (MF1, 26 s, on a GQMin 1 link at MF2: the
		// reply to a 30 s burst came 13-23 s after it ended). A slower block is cut short by this look and kept for the
		// next (an empty M-FSK look keeps the longest block's audio).
		if (fsk_len > 0 && gq_fsk_relook() && gqtor_fsk_next_id_ != 0 && gqtor_fsk_next_fed_ == gqtor_rx_fed_) {
			const int64_t nb = gqtor_fr_.frame_body(gqtor_fsk_next_id_);
			if (nb > 0 && nb < fsk_len) fsk_len = nb;
		}
		const int64_t need = gqtor_fr_.pre_max() + std::max<int64_t>(body, fsk_len);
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
		{   // Noise floor (2026-12-06), once per turn, from the 100 ms right after our own transmission ends: the peer
			// cannot have begun its reply by then (it must first hear 0.1 s of quiet after our burst, then decode it),
			// so that stretch is the band's noise alone. (A window 50-200 ms after took the start of a reply that
			// came straight back, the floor read signal + noise, and the burst-end test never fired: clean 4 dB.) The median of its 25 ms chunks; chunks of a muted receiver (exact
			// zeros: our own transmit or its hang) left out — none left (a noiseless channel) and the floor stands.
			// The old floor was the minimum over the whole wait, which took the muted chunks, read 0, subtracted
			// nothing, and below ~13 dB S/N the noise alone kept "tail quiet" from firing: every burst waited for the
			// 10 s cap, the sender's reply timer ran out first and it retransmitted over the reply (clean 12 dB ~7 %
			// delivered). Minimum or median over the wait without the muted chunks instead let the burst's own quiet
			// stretches (a fade, or a noiseless channel's gaps) set it, and bursts were declared over in the middle.
			// Read from 120 ms after our burst, not at once (2026-12-10): a real radio is still coming back from transmit.
			// The FT-817's receiver gave ~59 rms in the first 100 ms against ~110 settled (5 dB low), the IC-7300 a
			// third muted samples and a ramp; the floor came out low, the noise then read "busy", and an ack waited out
			// all 40 carrier-sense defers (10 s) and collided with the sender's retransmit (bench, N0GQ-1 / N0GQ-2).
			// The earliest reply measured on the bench began after 300 ms. GQTOR_FLOOR_SKIP_MS=0: at once, as before.
			static const int64_t skip = [this] { const char *e = SIGNUM_KNOB("GQTOR_FLOOR_SKIP_MS"); return samples((e ? std::atof(e) : 120.0) / 1000.0); }();
			const int64_t q0 = gqtor_tx_end_ + skip;
			const int64_t q1 = q0 + 960;
			if (gqtor_tx_end_ > 0 && gqtor_floor_turn_ != gqtor_tx_end_ && n_ >= q1 && n_ - q0 < int64_t(kRing) / 2) {
				gqtor_floor_turn_ = gqtor_tx_end_;
				std::vector<double> ce;
				int64_t zall = 0;
				for (int64_t c = q0; c + 240 <= q1; c += 240) {
					double e = 0; int zeros = 0;
					for (int64_t i = c; i < c + 240; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; if (v == 0.0f) zeros++; }
					if (gq_rpow_on()) e = gqtor_pow(c, c + 240) * 240.0;   // GQTOR_RPOW
					if (zeros < 24) ce.push_back(e / 240.0);
					zall += zeros;
				}
				// GQTOR_NOISELESS: this stretch is the band with nobody on it; not one exact zero in it is noise, so the
				// channel is not noiseless (whatever silence came before: a simulator is silent until the first burst
				// in each direction, and a stall's fill is zeros). On a loopback it is digital silence.
				if (zall == 0 && gqtor_dsil_at_ >= 0) gqtor_dsil_at_ = -1;
				if (gq_robust_cap() && !gq_rpow_on() && ce.size() >= 2) {   // the median of the 12.5 ms sub-chunks of the unmuted stretch
					ce.clear();
					for (int64_t c = q0; c + 120 <= q1; c += 120) {
						double e = 0; int zeros = 0;
						for (int64_t i = c; i < c + 120; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; if (v == 0.0f) zeros++; }
						if (zeros < 12) ce.push_back(e / 120.0);
					}
				}
				if (ce.size() >= 2) {
					std::nth_element(ce.begin(), ce.begin() + long(ce.size() / 2), ce.end());
					gqtor_floor_ = ce[ce.size() / 2];
				}
			}
		}
		{   // ... and never above the quiet end of the last ~6 s. The per-turn read assumes the peer is silent just after
			// our burst; when our burst overlapped the peer's (a collision), it read signal + noise, the start test
			// then found no chunk loud enough, and the receiver stayed deaf: it only re-reads the floor after its own
			// next transmission, which it only sends once it has decoded something (clean 4 dB: deaf for good after
			// 28 s). The 20th percentile of 100 ms chunks: noise between bursts sits there; a 100 ms noise chunk
			// varies ~5 %, so it reads the floor ~5 % low, which the burst-end test (9 % of the burst) tolerates.
			const int64_t qc = 960;
			if (gqtor_qchunk_at_ < n_ - int64_t(kRing) / 2) gqtor_qchunk_at_ = n_ - int64_t(kRing) / 2;
			while (gqtor_qchunk_at_ + qc <= n_) {
				double e = 0; int zeros = 0;
				for (int64_t i = gqtor_qchunk_at_; i < gqtor_qchunk_at_ + qc; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; if (v == 0.0f) zeros++; }
				if (gq_rpow_on()) e = gqtor_pow(gqtor_qchunk_at_, gqtor_qchunk_at_ + qc) * double(qc);   // GQTOR_RPOW
				else if (gq_robust_cap() && zeros < int(qc / 10)) e = gq_qpow_median(raw_, kRing - 1, gqtor_qchunk_at_, gqtor_qchunk_at_ + qc) * double(qc);
				// (not a chunk within 300 ms after our burst: the receiver is still coming back from transmit, see above)
				const bool recovering = gqtor_tx_end_ > 0 && gqtor_qchunk_at_ + qc > gqtor_tx_end_ && gqtor_qchunk_at_ < gqtor_tx_end_ + samples(0.3);
				if (zeros < int(qc / 10) && !recovering) {
					gqtor_qchunks_.push_back(e / double(qc)); if (gqtor_qchunks_.size() > 60) gqtor_qchunks_.pop_front();
					gqtor_qlong_.push_back(e / double(qc)); if (gqtor_qlong_.size() > 120) gqtor_qlong_.pop_front();   // (fix 351)
				}
				// the same chunk's in-band contrast, for carrier sense (gqtor_cs_contrast): ~10 s of them
				if (zeros < int(qc / 10) && !recovering && signum::gqtor::cs_contrast_on()) {
					std::vector<float> w(static_cast<size_t>(qc));
					for (int64_t i = 0; i < qc; i++) w[size_t(i)] = raw_[size_t((gqtor_qchunk_at_ + i) & (kRing - 1))];
					gqtor_qcon_.push_back(signum::gqtor::band_contrast_db(w.data(), long(qc)));
					if (gqtor_qcon_.size() > 100) gqtor_qcon_.pop_front();
				}
				gqtor_qchunk_at_ += qc;
			}
			if (gqtor_qchunks_.size() >= 10) {
				std::vector<double> v(gqtor_qchunks_.begin(), gqtor_qchunks_.end());
				const size_t k = v.size() / 5;
				std::nth_element(v.begin(), v.begin() + long(k), v.end());
				if (gqtor_floor_ > 0 && v[k] < gqtor_floor_) gqtor_floor_ = v[k];   // a floor of 0 (no noise: a noiseless channel) cannot deafen
				// ... and up to it, by at most 3x (2026-12-10): the FT-817's noise stepped up ~2.5-3x for tens of seconds
				// (its AGC), the floor only came down, and carrier sense held our replies 10 s at a time with neither
				// radio keyed. The 20th percentile of 6 s is the noise unless the peer was on the air 80 % of it; the 3x
				// bound keeps even then a burst 6 dB over the noise from becoming the floor.
				// Fix 351 (2026-12-30): upward only to the 5th percentile of the last ~12 s, not the 20th of ~6 s. A station
				// that mostly listens hears the peer more than 80 % of the time it is not keyed itself (a data burst of
				// 4-8 s, then ~0.5 s of band before and after its own ack; a caller after the 4.6 s answer to its call),
				// so the 20th percentile of 6 s was the peer's burst, and when that stood less than 3x over the noise
				// (under static, or a weak signal: where it matters) the floor went up to the burst. Carrier sense then
				// read the peer's burst as an empty band and the burst-end test fired inside it: the caller's first
				// retransmit keyed 2-3 s into the callee's first burst on nearly every noisy urban 25 dB and NVIS 10 dB
				// link, and replies and retransmits keyed into bursts later on. 12 s holds the gaps on both sides of
				// the longest OFDM burst. A noise that really rose (the FT-817's AGC) is followed after ~11 s instead
				// of ~5, and carrier sense's own re-read (GQTOR_CS_STALE) still acts at 12 s. GQTOR_FLOOR_UP_OLD=1: as before.
				static const bool up_old = SIGNUM_KNOB("GQTOR_FLOOR_UP_OLD") != nullptr;
				double up = v[k];
				if (!up_old) {
					std::vector<double> w(gqtor_qlong_.begin(), gqtor_qlong_.end());
					const size_t k2 = w.size() / 20;
					std::nth_element(w.begin(), w.begin() + long(k2), w.end());
					// (the 20th percentile still, while it lies within 1.3x of that quiet tail: then it is noise too, and the
					// steadier reading: the lowest twentieth of 100 ms noise chunks sits ~10 % under their 20th percentile)
					if (!(w[k2] > 0 && v[k] <= 1.3 * w[k2])) up = w[k2];
					// ... and only when that quiet tail is level: under a long burst on a clean channel fewer than a twentieth
					// of the chunks are band noise, the 5th percentile is a chunk that straddles a burst's edge (between
					// the two levels, so inside the 3x bound), and the floor climbed to the burst in two steps (clean 14 dB:
					// 1.76M -> 4.6M -> 9.8M, the next burst's end not seen, 4 links in 14 lost 6 %).
					const size_t k1 = k2 / 3;
					std::nth_element(w.begin(), w.begin() + long(k1), w.begin() + long(k2) + 1);
					if (w[k2] > 1.5 * w[k1]) up = 0;
				}
				if (gqtor_floor_ > 0 && up > gqtor_floor_ && up < 3.0 * gqtor_floor_) gqtor_floor_ = up;
			}
			{ static const bool fdbg = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
			  if (fdbg && (gqtor_floor_ > 1.5 * gqtor_floor_logged_ || gqtor_floor_ < gqtor_floor_logged_ / 1.5 || (gqtor_floor_ == 0) != (gqtor_floor_logged_ == 0))) {
				  log("[gqtor] rxdbg: floor " + std::to_string(int64_t(gqtor_floor_logged_)) + " -> " + std::to_string(int64_t(gqtor_floor_)));
				  gqtor_floor_logged_ = gqtor_floor_;
			  } }
		}
		// No floor yet (2026-12-07): the receiver of a P3 upgrade has sent no GQTor burst, so the per-turn read above
		// never ran, and with a floor of 0 the burst-end test cannot fire below ~20 dB: the first GQTor bursts were
		// each decoded only at the 10 s capture cap (clean 14 dB: 10 s lost at every upgrade, the upgrade path slower
		// than staying on P3). The gap after our S does not help: the peer's burst begins as our receiver unmutes.
		// The P3 phase just before has short quiet gaps between the peer's packets and our control signals: over
		// the last 4 s, 12.5 ms chunks with no muted (exact-zero) sample; the 10th percentile is the band in those
		// gaps, if it sits well below the median (the packets). Otherwise no seed, as before.
		{
			static const bool rxdbg3 = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
			if (gqtor_floor_ <= 0 && gqtor_switching_ && !gqtor_floor_seeded_) {
				gqtor_floor_seeded_ = true;
				const int64_t b0 = std::max<int64_t>(0, std::max(gqtor_switch_at_ - samples(4.0), n_ - int64_t(kRing) / 2));
				std::vector<double> ce;
				for (int64_t c = b0; c + 120 <= gqtor_switch_at_; c += 120) {
					double e = 0; bool z = false;
					for (int64_t k2 = c; k2 < c + 120; k2++) { const double v = raw_[size_t(k2 & (kRing - 1))]; e += v * v; if (v == 0.0f) z = true; }
					if (gq_rpow_on()) e = gqtor_pow(c, c + 120) * 120.0;   // GQTOR_RPOW
					if (!z) ce.push_back(e / 120.0);
				}
				if (ce.size() >= 40) {
					std::sort(ce.begin(), ce.end());
					const double p2 = ce[ce.size() / 50], p10 = ce[ce.size() / 10], p50 = ce[ce.size() / 2];
					if (p10 > 0 && p10 < 0.3 * p50) gqtor_floor_ = p10;
					if (rxdbg3) log("[gqtor] rxdbg: floor seed from P3 gaps: p2 " + std::to_string(p2) + " p10 " + std::to_string(p10) + " p50 " + std::to_string(p50) + " -> floor " + std::to_string(gqtor_floor_));
				}
			}
		}
		// GQTOR_NOISELESS: on a noiseless channel the band's floor is 0. The reads above leave out chunks with exact
		// zeros (a muted receiver), and there those are all the quiet ones: what is left is the peer's bursts, so a
		// floor that ever became non-zero (a reply that began inside the per-turn read, the seed from P3 gaps, or
		// carrier sense's re-read) climbed to the burst's own level, and the peer's bursts then read "quiet".
		{ const bool nl = gqtor_noiseless();
		  if (nl) gqtor_floor_ = 0;
		  if (nl != gqtor_nl_logged_) {
			  gqtor_nl_logged_ = nl;
			  log(nl ? "[gqtor] digital silence between the peer's bursts: a noiseless channel (a loopback?); noise floor 0, carrier sense on the signal alone"
			         : "[gqtor] no digital silence for 30 s: carrier sense against the noise floor again");
		  } }
		const double floor_p = gqtor_floor_;
		if (n_ - gqtor_rx_fed_ > need && fsk_len == 0) {   // (not at an M-FSK floor rung: it kept the window at `need`, so the
			                                                 // quarter-block look never came; the acquisition needs no trimmed start)
			const int64_t chunk = std::max<int64_t>(240, int64_t(body) / 4);
			double peak = 0;
			for (int64_t c = gqtor_rx_fed_; c + chunk <= n_; c += chunk) {
				double e = 0;
				if (gq_rpow_on()) e = gqtor_pow(c, c + chunk) * double(chunk);   // GQTOR_RPOW
				else if (gq_robust_cap()) e = gq_pow(raw_, kRing - 1, c, c + chunk) * double(chunk);
				else for (int64_t i = c; i < c + chunk; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; }
				if (e > peak) peak = e;
			}
			if (peak > 0) {
				int64_t f = gqtor_rx_fed_;
				while (f + chunk <= n_ - need) {
					double e = 0;
					if (gq_rpow_on()) e = gqtor_pow(f, f + chunk) * double(chunk);   // GQTOR_RPOW
					else if (gq_robust_cap()) e = gq_pow(raw_, kRing - 1, f, f + chunk) * double(chunk);
					else for (int64_t i = f; i < f + chunk; i++) { const double v = raw_[size_t(i & (kRing - 1))]; e += v * v; }
					// loud above the floor: the burst starts here. Over the floor by 1/16 of the loudest chunk, and by
					// more than a noise chunk varies (0.35 of the floor: a 240-sample chunk varies ~9 %), or in noise
					// alone every chunk "started" the burst and the window never moved on
					if (e - floor_p * double(chunk) > std::max((peak - floor_p * double(chunk)) / 16.0, 0.35 * floor_p * double(chunk))) break;
					f += chunk;
				}
				// keep one chunk in front of the first loud one: the chirp can begin late in a chunk that is not yet
				// loud enough to count, and skipping it started the window inside the chirp, which the correlator
				// (it needs the whole chirp) then missed: ~1 burst or ack in 4 lost on a clean channel at SL12
				// and at least 0.15 s: the steady-line canceller finds its lines in this silence before the chirp
				gqtor_rx_fed_ = std::max(gqtor_rx_fed_, f - std::max<int64_t>(chunk, samples(0.15)));
			}
		}
		const int64_t avail = n_ - gqtor_rx_fed_;
		bool burst_done = false;
		if (avail >= need) {
			double eall = 0, etail = 0;
			// the burst has ended once its last ~0.1 s is quiet: OFDM has no gaps inside a burst, so this holds at
			// every rung (a whole block-time of quiet cost up to 1.9 s per turn at the slow rungs)
			const int64_t tail0 = std::max(gqtor_rx_fed_, n_ - std::min<int64_t>(body, samples(0.1)));
			if (!gq_rpow_on()) {
				for (int64_t i = gqtor_rx_fed_; i < n_; i++) { const double v = raw_[(i) & (kRing - 1)]; eall += v * v; }
				for (int64_t i = tail0; i < n_; i++) { const double v = raw_[(i) & (kRing - 1)]; etail += v * v; }
			}
			double pall = eall / double(std::max<int64_t>(1, avail)) - floor_p;
			double ptail = etail / double(std::max<int64_t>(1, n_ - tail0)) - floor_p;
			if (gq_rpow_on()) { pall = gqtor_pow(gqtor_rx_fed_, n_) - floor_p; ptail = gqtor_pow(tail0, n_) - floor_p; }   // GQTOR_RPOW
			else if (gq_robust_cap()) { pall = gq_pow(raw_, kRing - 1, gqtor_rx_fed_, n_) - floor_p; ptail = gq_pow(raw_, kRing - 1, tail0, n_) - floor_p; }
			static const bool rxdbg4 = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
			if (rxdbg4) { gqtor_dbg_floor_ = floor_p; gqtor_dbg_pall_ = pall; gqtor_dbg_ptail_ = ptail; }
			// tail back at the floor => the sender's burst ended. And there was a burst: above the floor by more than
			// the window's noise varies (in noise alone the test fired every few tens of ms, each a wasted decode)
			burst_done = (pall > std::max(1e-9, 0.15 * floor_p)) && (ptail < 0.09 * pall);
			// ... judged also by the burst's band against the band outside it (BurstContrast: a radio's AGC holds the
			// audio's power, and the test above fired inside bursts, one block before their end, or never after a long
			// one; bench 2026-12-10, N0GQ-1): still on, the burst is not over; back at the noise with the tail quiet,
			// it is, however little the window's mean stands over the floor. Can't tell: the test above alone. Not at
			// an M-FSK floor rung (its looks are timed). GQTOR_BURST_CONTRAST=0: off.
			if (fsk_len == 0 && signum::gqtor::burst_contrast_on()) {
				const int st = gqtor_contrast_.state([this](int64_t i) { return raw_[size_t(i & (kRing - 1))]; }, gqtor_rx_fed_, tail0, n_, gqtor_snap_base_ + gqtor_snap_len_);
				if (st > 0) burst_done = false;
				else if (st < 0 && ptail < 0.09 * std::max(pall, 0.0)) burst_done = true;
			}
		}
		// A transmission is one chirp + at most W blocks (the ARQ send window), then the sender stops to listen
		// (half-duplex). The burst is therefore certainly complete once chirp + W blocks are buffered, so decode
		// then even when "tail quiet" is fooled by an abutting retransmit. The old fixed 40-block cap made the
		// receiver wait ~33 s per decode whenever tail-quiet failed, so cumulative acks crawled back and the send
		// window barely advanced (~once/33 s); sizing the cap to the real max burst makes it decode once per burst.
		const int win = gqtor_eff_window();
		const bool cap = fsk_len > 0 ? avail >= need + std::max<int64_t>(samples(0.5), fsk_len / 4)
		               : gqtor_auto() ? avail >= int64_t(gqtor_fr_.pre_max()) + std::max<int64_t>(samples(std::max(kWindowBurstS, gqtor_burst_max())), maxbody) + maxbody
		                              : avail >= need + int64_t(std::max(0, win - 1)) * body + body / 4;
		{ static const bool rxd = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr; static int64_t last = 0;
		  if (rxd && fsk_len > 0 && n_ - last > samples(1.0)) { last = n_; log("[gqtor] rxdbg: floor wait: avail " + std::to_string(double(avail) / cfg_.fs) + " need " + std::to_string(double(need) / cfg_.fs) + " cap " + std::to_string(int(cap)) + " done " + std::to_string(int(burst_done)) + " fed " + std::to_string(double(gqtor_rx_fed_) / cfg_.fs)); } }
		// GQTOR_LOOK_STEP=<s> (2026-12-14, A/B; off by default): a look launched by the cap or the M-FSK timing (not by a
		// burst's end) after a look that decoded nothing waits for this much new audio past that look's window. Each such
		// look decodes the whole window again, and the next one launched as soon as the last finished, with only the audio
		// that came meanwhile (30 ms at the poll rate, or the decode's own time): the receiver decoded the same seconds of
		// audio ~24 times over (simulator, noisy urban 25 dB, one core a link). Measured with GQTOR_DEAD_MEM and
		// GQTOR_FSK_INCR on (which make such a look cheap): =0.25 cost NVIS throughput on a Raspberry Pi; left off.
		static const int64_t look_step = [this] { const char *e = SIGNUM_KNOB("GQTOR_LOOK_STEP"); return e ? samples(std::max(0.0, std::atof(e))) : int64_t(0); }();
		const bool step_hold = look_step > 0 && gqtor_look_empty_ && gqtor_looked_to_ > 0 && n_ - gqtor_looked_to_ < look_step;
		// GQTOR_FSK_EARLY (2026-12-22, off until measured): at an M-FSK rung a look is due every quarter of the longest floor
		// block of new audio, also before a whole such block has gathered since rx_fed_ (the start of the link, or of our own
		// burst): the first look after it waited for the whole window (with GQMin 1 at MF2: MF1's 26 s block + a quarter, the
		// peer's 6 s MF2 ack decoded 12.7 s after it ended). Never inside our own burst. A short window keeps its audio (an
		// empty M-FSK look keeps the longest block's), so a longer block is decoded by a later look as before.
		bool early = false;
		if (fsk_len > 0 && gq_fsk_early() && !(avail >= need && cap) && avail >= int64_t(gqtor_fr_.pre_max()) + body && n_ >= gqtor_poll_hold_) {
			const int64_t q = std::max<int64_t>(samples(0.5), fsk_len / 4);
			early = n_ - std::max({gqtor_looked_to_, gqtor_rx_fed_, gqtor_tx_end_}) >= q;
			if (early && SIGNUM_KNOB("GQTOR_RXDBG")) log("[gqtor] rxdbg: early M-FSK look (" + std::to_string(double(avail) / cfg_.fs).substr(0, 5) + " s of a " + std::to_string(double(need) / cfg_.fs).substr(0, 5) + " s window)");
		}
		if ((avail >= need && (burst_done || (cap && n_ >= gqtor_poll_hold_ && !step_hold))) || early) {
			const int64_t from = gqtor_rx_fed_, cnt = n_ - from;
			gqtor_poll_launch_ = !burst_done && fsk_len > 0; gqtor_snap_len_ = cnt;
			gqtor_look_capped_ = !burst_done && fsk_len == 0;
			// GQTOR_TURN: the end of the peer's burst this look was launched at opens its reply window (a look at the cap:
			// the burst may still be on, no window). An owed late NAK goes at the window's end unless this look answers first.
			if (gq_turn_on()) {
				++gqtor_turn_gen_;
				gqtor_turn_end_ = burst_done ? -2 : -1;   // -2: found when first asked (gqtor_turn_end)
				gqtor_turn_from_ = from; gqtor_turn_to_ = n_; gqtor_turn_floor_ = floor_p;
				if (gqtor_nak_owed_ && gqtor_turn_end() >= 0)
					schedule(std::max(n_, gqtor_turn_end_ + gqtor_turn_window() - samples(0.3)), EV_GQTOR_TX, -21, gqtor_turn_gen_);
			}
			static const bool rxdbg2 = SIGNUM_KNOB("GQTOR_RXDBG") != nullptr;
			gqtor_dbg_launch_n_ = n_;
			if (rxdbg2) log("[gqtor] rxdbg: launch from " + std::to_string(double(from) / cfg_.fs) + " s, " + std::to_string(double(cnt) / cfg_.fs) + " s of audio, " + (burst_done ? "tail quiet" : "cap") + ", window " + std::to_string(win) + ", floor " + std::to_string(gqtor_dbg_floor_) + " pall " + std::to_string(gqtor_dbg_pall_) + " ptail " + std::to_string(gqtor_dbg_ptail_));
			std::vector<float> snap(size_t(cnt), 0.0f);
			for (int64_t i = 0; i < cnt; i++) snap[size_t(i)] = raw_[(from + i) & (kRing - 1)];
			gqtor_snap_base_ = from;
			const int maxb = kWindowMax + 2;   // decode as many blocks as the burst holds (receiver need not know W)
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
					const int nd = signum::gqtor::next_rung(gqtor_ladder(), d, -1);
					if (nd == d) break;
					d = nd;
					if (cands.size() < 4 && std::find(cands.begin(), cands.end(), d) == cands.end()) cands.push_back(d);
				}
			}
			// Per-burst rung detection: every agreed rung is a candidate, most likely first (the peer's last rung,
			// then the one we advised it, then the rest fastest first).
			const bool autod = gqtor_auto() && gqtor_estab_ && !gqtor_agreed_.empty();
			if (autod) {
				cands.clear();
				auto add = [&](int id) { if (id != 0 && std::find(gqtor_agreed_.begin(), gqtor_agreed_.end(), id) != gqtor_agreed_.end() && std::find(cands.begin(), cands.end(), id) == cands.end()) cands.push_back(id); };
				add(gqtor_peer_rung_); add(gqtor_rx_advice_); add(gqtor_mode_);
				if (gqtor_peer_rung_ == 0 || n_ - gqtor_last_decode_ > samples(20.0)) add(gqtor_agreed_.front());   // see fsk_len above
				// GQTOR_FSK_NEXT (2026-12-20, on): the data rungs next to the peer's, before the short frames below. The decoder
				// tries at most GQTOR_MFSK_MAXIDS (6) M-FSK candidates; with GQMin 1 (five floor rungs, five short frames) the
				// short frames filled them, and the rung above the peer's, where its controller probes, was never tried: a
				// link at MF2 never decoded an MF3 probe and stayed at MF2 (clean -12 dB: 34 chars a minute, where MF3 delivers 470).
				// With the default GQMin (MF3) the candidates are the same set as before, in another order.
				if (gq_fsk_next()) { const int pr = gqtor_peer_rung_ ? gqtor_peer_rung_ : gqtor_mode_;
				  if (signum::gqtor::mf_number(pr)) for (int d : {+1, -1}) add(signum::gqtor::next_rung(gqtor_ladder(), pr, d)); }
				if (gqtor_short_ack_) cands.push_back(signum::gqtor::kAckId);   // the peer's ack, when it had no data
				// GQTOR_ACK_FIRST (fable audit, 2026-12-23; ON by default since the validation, =0 off): the short ACK tried first while the peer's last decoded
				// burst was one. A station sending data hears nothing but acks, yet every ack look first decoded its own
				// data rung on the ack's samples (pilot rows in the same places, so nothing stops it early): two estimates
				// x K codewords x 50 LDPC iterations of a block that is not there, before the ack's one small codeword.
				// Only while no burst has failed since that ack: the first candidate is the one that may lose a block and
				// keeps copies for memory ARQ, and a peer that starts sending data at a marginal rung needs both.
				// Clean 25 dB det links (2 seeds): CPU of both stations and the simulator -18 %, -17 %; the same cpm.
				{
					static const bool ack_first = [] { const char *e = SIGNUM_KNOB("GQTOR_ACK_FIRST"); return !e || std::atoi(e) != 0; }();
					if (ack_first && gqtor_short_ack_ && gqtor_last_ack_ && gqtor_decode_fail_ == 0 && !cands.empty() && cands.back() == signum::gqtor::kAckId && cands.size() > 1)
						std::rotate(cands.begin(), cands.end() - 1, cands.end());
				}
				// the answerer of a direct call, until the caller's first data: a repeated CALL means it missed our
				// ANSWER, and must be heard to be re-answered (an M-FSK call rung is a short frame, not in the ladder)
				if (gqtor_direct_ && !master_ && gqtor_rx_off_ == 0 && signum::gqtor::is_fsk_call(gqtor_call_heard_id_)
				    && std::find(cands.begin(), cands.end(), gqtor_call_heard_id_) == cands.end()) cands.push_back(gqtor_call_heard_id_);
				// an M-FSK rung's short frame (the peer's ack): of the rungs it is likely on (each costs an acquisition)
				{ std::vector<int> base(cands);
				  for (int d : {-1, +1}) base.push_back(signum::gqtor::next_rung(gqtor_ladder(), gqtor_mode_, d));   // the peer may still be one rung away
				  for (int id : base) { const int sid = id + signum::gqtor::kFskAckOff; if (signum::gqtor::is_fsk_ack(sid) && signum::gqtor::mode(sid) && std::find(cands.begin(), cands.end(), sid) == cands.end()) cands.push_back(sid); } }
				for (auto it = gqtor_agreed_.rbegin(); it != gqtor_agreed_.rend(); ++it) add(*it);
			}
			const long bph = 0;   // the soft suppressor's grid as the window starts (moving it on a repeat look was measured
			                      // on 2026-12-11 and not adopted; tools/gqtor-replay --phase still moves it)
			// GQTOR_OFDM_FIRST: the peer's last burst was at an OFDM rung (known, not an M-FSK one): its next is decoded at
			// the OFDM candidates before any M-FSK acquisition (find_decode_burst_auto)
			const bool ofirst = [this] { const auto *m = gqtor_peer_rung_ > 0 ? signum::gqtor::mode(gqtor_peer_rung_) : nullptr; return m && !signum::gqtor::is_fsk(*m); }();
			// GQTOR_CORPUS (testing): this decode's every input but the audio, and below its result (gqtor_corpus.hpp)
			const long cseq = !corpus_.active() ? -1 : corpus_.look_begin(n_, from, cnt, maxb, gqtor_mem_gen_,
				unsigned(autod) | unsigned(gqtor_want_dense_) << 1 | unsigned(gqtor_want_long_) << 2 | unsigned(ofirst) << 3
				| unsigned(gqtor_burst_rem_ && signum::gqtor::rem_miss_on()) << 4 | unsigned(gqtor_direct_) << 5 | unsigned(gq_call_rung()) << 8, cands);
			auto dec0 = [this, autod, bph, ofirst, brem = gqtor_burst_rem_, wd = gqtor_want_dense_, wl = gqtor_want_long_, lm = gqtor_linemem_, cm = gqtor_chasemem_, om = gqtor_offmem_, base = gqtor_snap_base_](const std::vector<int> &cs, const std::vector<float> &sn, int mb) {
				struct Ph { explicit Ph(long v, bool of, bool lc) { signum::gqtor::blank_phase() = v; signum::gqtor::ofdm_first_hint() = of; signum::gqtor::long_cp_asked() = lc; }
					~Ph() { signum::gqtor::blank_phase() = 0; signum::gqtor::ofdm_first_hint() = false; signum::gqtor::long_cp_asked() = false; } } ph(bph, ofirst, wl);
				if (!autod) return signum::gqtor::find_decode_burst_multi(gqtor_rx_fr_, cs, sn, mb);
				auto valid = [this, callv = gq_callframe_valid()](const std::vector<uint8_t> &info, int id) {      // the frame CRC, as gqtor_arq_rx_frame checks it
					// on a link set up by a direct call, a repeated CALL (the caller missed our ANSWER) must decode too.
					// Checked as gqtor_callframe_rx reads it, on the block's own bytes: an M-FSK CALL is not a compact
					// data frame, and unpacked as one (gq_unpack) its XORed CRC read as broken, so the answerer never
					// heard a repeated M-FSK CALL and never answered it again (answer-loss, 2026-12-17).
					// GQTOR_TEST_CALL_DEAF=1 (test): the link never decodes a repeated CALL, as with one too weak to decode
					static const bool call_deaf = SIGNUM_KNOB("GQTOR_TEST_CALL_DEAF") != nullptr;
					if (gqtor_direct_ && (id == gq_call_rung() || signum::gqtor::is_fsk_call(id)) && !call_deaf && callv(info, id)) return true;
					const std::vector<uint8_t> by = gq_unpack(id, info);
					const int nb = gq_frame_bytes(id, gqtor_rx_fr_.info_bits(id));
					if (nb < kGqHdr || int(by.size()) < nb) return false;
					const uint16_t got = uint16_t((uint16_t(by[size_t(nb - 2)]) << 8) | by[size_t(nb - 1)]), want = crc16_ccitt_reflected(by.data(), size_t(nb - 2));
					return got == want;
				};
				// GQTOR_REM_MISS: a decoded data/ping block's count of the blocks of its burst after it (kBurstRemCap)
				struct RemReader { RemReader(bool on, P2Station *st) {
						if (!on) return;
						signum::gqtor::burst_rem_reader() = [st](const std::vector<uint8_t> &info, int id) -> int {
							if (gq_compact(id) || id == signum::gqtor::kAckId) return -1;
							const std::vector<uint8_t> by = gq_unpack(id, info);
							const int nb = gq_frame_bytes(id, st->gqtor_rx_fr_.info_bits(id));
							if (nb < 8 || int(by.size()) < nb) return -1;
							const int kind = (by[5] >> 5) & 3;
							if (kind != kGqData && kind != kGqPing) return -1;
							if (crc16_ccitt_reflected(by.data(), size_t(nb - 2)) != uint16_t((uint16_t(by[size_t(nb - 2)]) << 8) | by[size_t(nb - 1)])) return -1;
							return signum::gqtor::burst_rem_get(by[0]);
						}; }
					~RemReader() { signum::gqtor::burst_rem_reader() = nullptr; } } rem_reader(brem && signum::gqtor::rem_miss_on(), this);
				if (om) om->base = long(base);   // (the floor acquisition's due window, FskAnchor, is in stream indices too)
				if (cm) cm->base = long(base);   // where this buffer lies in the receive stream (tone-level memory ARQ: overlapping looks are one copy)
				return signum::gqtor::find_decode_burst_auto(gqtor_rx_fr_, cs, sn, mb, valid, wd, lm.get(), cm.get(), om.get());
			};
			auto dec = [this, dec0, cseq](const std::vector<int> &cs, const std::vector<float> &sn, int mb) {
				signum::gqtor::DecodedBurst r = dec0(cs, sn, mb);
				if (cseq >= 0) {
					std::vector<signum::gqtor::Corpus::Blk> ok;
					for (const auto &d : r.blocks) if (d.ok) ok.push_back({d.idx, d.consumed, d.snr_db, d.info});
					corpus_.look_end(cseq, r.id, r.consumed, r.corr, r.rho, r.blocks.size(), ok);
				}
				return r;
			};
			if (pool_.size() > 0) {
				gqtor_dec_n_ = n_;
				// GQTOR_DET_SLOPE=<s> (test, the deterministic simulator link only): a look's result is seen this much later
				// for every second of audio it covers, on top of --det-decode-ms. The fixed delay alone models a receiver
				// that never falls behind the air; a real one under static decodes 10 s of audio in a second or more, and
				// the late replies that come of it are what collides with the sender's retransmit.
				if (cfg_.det) {
					static const double slope = [] { const char *e = SIGNUM_KNOB("GQTOR_DET_SLOPE"); return e ? std::max(0.0, std::atof(e)) : 0.0; }();
					if (slope > 0) gqtor_dec_n_ += int64_t(slope * double(cnt));
				}
				gqtor_dec_ = pool_.submit([dec, snap = std::move(snap), cands, maxb]() { return dec(cands, snap, maxb); }).share();
			} else {
				const auto br = dec(cands, snap, maxb);   // no workers: inline
				gqtor_looked_to_ = gqtor_snap_base_ + gqtor_snap_len_;
				gqtor_rx_fed_ = gqtor_snap_base_ + br.consumed;
				gqtor_fsk_note_look(br);
				if (gqtor_conn_) {
					bool any = false, delivered = false;
					gqtor_rx_data_seen_ = false;
					for (const auto &d : br.blocks) if (d.ok) { const auto fr = gq_unpack(br.id, d.info); delivered = gqtor_arq_rx_frame(fr, br.id) || delivered; gqtor_note_burst_rem(fr, br.id, br.pilotP, gqtor_snap_base_ + int64_t(d.consumed)); any = true; }
					if (any && br.id != signum::gqtor::kAckId) gqtor_peer_rung_ = signum::gqtor::fsk_rung_of(br.id);   // an M-FSK short frame tells the peer's rung
					else if (any) gqtor_ack_rung_fix();
					gqtor_note_rx_snr(br);
					if (((any && (delivered || gqtor_rx_data_seen_ || gqtor_have_tx() || !gqtor_peer_estab_)) || gqtor_force_reply_)) gqtor_reply_or_defer();
					gqtor_force_reply_ = false;
				}
			}
		}
	}
	if (gqtor_active_ || gqtor_switching_) schedule(n_ + samples(0.03), EV_GQTOR_RX, 0, 0);   // poll only while engaged or mid-switch — never passively decode P3 audio as GQTor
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
	gqtor_carry_txq();
	log("[gqtor] P3 top + peer S: upgrading to GQTor as transmitter (mode-id " + std::to_string(gqtor_mode_) + ")");
	gqtor_arq_tx(at > n_ + samples(0.02) ? at : n_ + samples(0.05));   // first GQTor burst (sets gqtor_active_)
	schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);                    // start our GQTor receiver for the peer's replies (arq_tx does NOT do this)
}

void P2Station::gqtor_start()
{
	if (gqtor_started_) return;
	int m = 6;
	if (const char *e = SIGNUM_KNOB("GQTOR_MODE")) m = std::atoi(e);
	else if (!gqtor_agreed_.empty()) m = cfg_.gqtor_chat ? signum::gqtor::fastest_robust(gqtor_agreed_) : signum::gqtor::fastest(gqtor_agreed_);
	gqtor_mode_ = m;
	gqtor_rx_fed_ = n_;
	gqtor_started_ = true;
	gqtor_active_ = true;
	log("[gqtor] cadence start, mode-id " + std::to_string(m) + ", k=" + std::to_string(gqtor_fr_.info_bits(m)) + " bits/frame");

	if (SIGNUM_KNOB("GQTOR_CHAT")) {
		gqtor_conn_ = true;
		if (const char *s = SIGNUM_KNOB("GQTOR_SEND")) gqtor_plain_ = s;
		schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);          // both listen
		if (SIGNUM_KNOB("GQTOR_MASTER")) gqtor_arq_tx(n_ + samples(0.3));   // master opens
		return;
	}
	if (SIGNUM_KNOB("GQTOR_BEACON")) schedule(n_ + samples(0.2), EV_GQTOR_TX, 0, 0);
	if (SIGNUM_KNOB("GQTOR_LISTEN")) schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);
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
	if (const char *e = SIGNUM_KNOB("GQTOR_MODE")) m = std::atoi(e);
	gqtor_mode_ = m;
	gqtor_rx_fed_ = n_;
	gqtor_detect_ = true;
	gqtor_conn_ = true;
	if (!gqtor_have_tx()) if (const char *s = SIGNUM_KNOB("GQTOR_SEND")) gqtor_plain_ = s;   // test data to carry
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

// GQTor's CPU-bound decode extras follow the host's CPU health (set_cpu_health, every poll): left out while it is
// not OK and for kCpuFbHoldS after, as P3's fallback, on a real-time station only (CPU_FALLBACK_OLD=1: never,
// CPU_FALLBACK_FORCE=1: always). The decoder counts the extras it left out; a new one is reported (FB_GQ_EXTRAS).
void fmodem::P2Station::gqtor_lean_set()
{
	const bool lean = cfg_.realtime && cpu_fb_env() != 0 && (cpu_fb_env() == 1 || n_ < cpu_fb_until_);
	::gqtor::Phy::cpu_lean().store(lean, std::memory_order_relaxed);
	const long k = ::gqtor::Phy::lean_skips().load(std::memory_order_relaxed);
	if (k != gqtor_lean_skips_seen_) { gqtor_lean_skips_seen_ = k; fb_note(1, gqtor_lean_n_); }
}
