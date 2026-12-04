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
int P2Station::gqtor_eff_window() const
{
	int w = cfg_.gqtor_chat ? 1 : cfg_.gqtor_window;
	if (const char *e = std::getenv("GQTOR_WINDOW")) { int v = std::atoi(e); if (v >= 1) w = v; }
	w = w < 1 ? 1 : (w > 32 ? 32 : w);
	// A window > 1 only pays off on the FAST rungs, whose frames are short (~150-225 ms) so several fit in one
	// over and amortise the chirp. On a slow/robust rung (frame ~2 s) a multi-block burst becomes a 10-17 s
	// transmission that monopolises the half-duplex channel (no ack can get back) and can outlast the peer's
	// engage failsafe — the pathology the FORCE_GQ bench exposed. So clamp to stop-and-wait on non-fast rungs.
	if (w > 1) { const auto *m = signum::gqtor::mode(gqtor_mode_); if (!m || std::strcmp(m->profile, "fast") != 0) w = 1; }
	return w;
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
	const int W = gqtor_eff_window();
	// Bite off NEW fixed chunks from the unframed tail of the pending buffer, up to W outstanding. Once a seq's
	// chunk length is recorded it NEVER changes, even as the user types more — so a resend carries the same
	// bytes and an ack erases exactly what that seq carried (the old fixed-cap erase lost freshly-typed bytes).
	if (cap > 0) {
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
bool P2Station::gqtor_arq_rx_frame(const std::vector<uint8_t> &by)
{
	const int nbytes = gqtor_fr_.info_bits(gqtor_mode_) / 8;
	if (int(by.size()) < nbytes || nbytes < 5) return false;
	const uint16_t got = uint16_t((uint16_t(by[size_t(nbytes - 2)]) << 8) | by[size_t(nbytes - 1)]);
	const uint16_t want = crc16_ccitt_reflected(by.data(), size_t(nbytes - 2));
	if (got != want) return false;                 // bit errors: ignore; go-back-N resends
	gqtor_active_ = true;                           // a valid GQTor frame engages GQTor (slave-side upgrade)
	gqtor_conn_ = true;
	gqtor_switching_ = false;                        // GQTor is now engaged: leave the "switching" suppression
	gqtor_estab_ = true; gqtor_ka_ = 0;             // the GQTor link is confirmed up (peer frame decoded) — stop the upgrade failsafe
	if ((by[2] & 0x7f) == 0x7f) { log("[gqtor] peer sent QRT; disconnecting"); disconnect("GQTor QRT from peer"); return true; }   // 0x7f sentinel (real len <= cap < 127)
	const int cap = nbytes - 5;
	const uint8_t pseq = by[0], pack = by[1];
	gqtor_peer_estab_ = (by[2] & 0x80) != 0;        // the peer has heard us: we can stop re-acking
	const int len = std::min(cap, int(by[2] & 0x7f));
	if (len > 0) gqtor_rx_data_seen_ = true;        // a data-bearing frame (new OR duplicate): we owe the sender an ack so a lost ack self-heals
	// slide our send window: pack = the next seq the peer expects, so every seq before it is acked. Erase
	// EXACTLY the bytes that acked seq carried (from gqtor_sent_len_), not a fixed chunk — otherwise freshly
	// typed bytes appended after the frame was built get discarded unsent.
	// Only honour an ack that is within what we actually have outstanding: a cumulative ack more than
	// `sent_len_` seqs ahead of base cannot be real (CRC-passing but corrupt `pack`), and sliding on it would
	// erase un-acked / freshly-typed pending bytes. Ignore such a frame's ack rather than lose data.
	if (uint8_t(pack - uint8_t(gqtor_tx_base_)) <= gqtor_sent_len_.size())
		for (int guard = 0; uint8_t(gqtor_tx_base_) != pack && !gqtor_sent_len_.empty() && guard < 64; guard++) {
			const int n = gqtor_sent_len_.front(); gqtor_sent_len_.pop_front();
			gqtor_tx_pending_.erase(0, size_t(std::min(n, int(gqtor_tx_pending_.size()))));
			gqtor_tx_base_++;
		}
	gqtor_waiting_ = !gqtor_sent_len_.empty();
	// deliver the peer's data only in order (go-back-N); len==0 is an ack-only / keepalive frame
	bool delivered = false;
	if (len > 0 && pseq == uint8_t(gqtor_rx_next_)) {
		std::string t; for (int i = 0; i < len; i++) t += char(by[size_t(3 + i)]);
		rx_ += t;                                   // deliver to the host (pty/telnet/GUI read rx_)
		std::string show; for (char c : t) show += (uint8_t(c) >= 32 && uint8_t(c) < 127) ? c : '?';
		log("[gqtor] RX text (seq " + std::to_string(pseq) + "): \"" + show + "\"");
		gqtor_rx_next_++;
		delivered = true;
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
	// 1) collect a finished async burst decode, process every block, then reply ONCE
	if (gqtor_dec_.valid() && gqtor_dec_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		const signum::gqtor::DecodedBurst br = gqtor_dec_.get();
		gqtor_dec_ = {};
		gqtor_rx_fed_ = gqtor_snap_base_ + br.consumed;
		bool any = false, delivered = false;
		gqtor_rx_data_seen_ = false;
		for (const auto &d : br.blocks) {
			if (!d.ok) continue;
			if (gqtor_conn_) { delivered = gqtor_arq_rx_frame(gq_bits_to_bytes(d.info)) || delivered; any = true; }
			else {
				const std::vector<uint8_t> by = gq_bits_to_bytes(d.info);
				std::string t; for (uint8_t c : by) if (c >= 32 && c < 127) t += char(c);
				while (!t.empty() && t.back() == ' ') t.pop_back();
				log("[gqtor] RX decoded: \"" + t + "\"");
			}
		}
		// Reply when there is a reason: the burst CARRIED DATA (new or duplicate — a cumulative re-ack is cheap
		// and idempotent, and without it a single lost ack deadlocks go-back-N forever), we have data to send,
		// or the peer has not yet confirmed it heard us. Stay quiet only on a pure ack-only/keepalive burst on an
		// established link, so an idle link does not ping-pong.
		if (gqtor_conn_ && any && (delivered || gqtor_rx_data_seen_ || !gqtor_tx_pending_.empty() || !gqtor_peer_estab_))
			gqtor_reply_or_defer();
	}
	// 2) launch a new burst decode if none in flight and a COMPLETE burst is buffered. A transmission is one
	// chirp + up to W blocks back-to-back, then the sender goes quiet (half-duplex). We must not decode after
	// only the first block has arrived — that would consume the chirp and strand blocks 2..W (they carry no
	// chirp of their own). So wait until the burst has finished arriving: the most recent block-time of audio
	// has gone quiet relative to the burst (its end), or a safety cap is hit. Then one find_decode_burst grabs
	// every block in the burst.
	if (!gqtor_dec_.valid()) {
		const int body = gqtor_fr_.frame_body(gqtor_mode_);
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
			const int mode = gqtor_mode_;
			const int maxb = 32;   // decode as many blocks as the burst holds (receiver need not know W)
			if (pool_.size() > 0) {
				gqtor_dec_ = pool_.submit([this, snap = std::move(snap), mode, maxb]() { return signum::gqtor::find_decode_burst(gqtor_rx_fr_, mode, snap, maxb); }).share();
			} else {
				const auto br = signum::gqtor::find_decode_burst(gqtor_rx_fr_, mode, snap, maxb);   // no workers: inline
				gqtor_rx_fed_ = gqtor_snap_base_ + br.consumed;
				if (gqtor_conn_) {
					bool any = false, delivered = false;
					gqtor_rx_data_seen_ = false;
					for (const auto &d : br.blocks) if (d.ok) { delivered = gqtor_arq_rx_frame(gq_bits_to_bytes(d.info)) || delivered; any = true; }
					if (any && (delivered || gqtor_rx_data_seen_ || !gqtor_tx_pending_.empty() || !gqtor_peer_estab_)) gqtor_reply_or_defer();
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
