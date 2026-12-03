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

// connected ARQ: send one frame = [seq][ack][data...], from the front of gqtor_tx_pending_
void P2Station::gqtor_arq_tx(int64_t at)
{
	const int k = gqtor_fr_.info_bits(gqtor_mode_);
	if (k <= 0) return;
	gqtor_active_ = true;                          // sending a GQTor frame engages GQTor (master-side upgrade)
	// frame = [seq][ack][len][data...pad...][crc16 over all preceding]
	const int nbytes = k / 8, cap = nbytes - 5;
	std::vector<uint8_t> payload(size_t(nbytes), 0x20);
	payload[0] = gqtor_tx_seq_;
	payload[1] = gqtor_rx_seq_;
	const int nd = std::max(0, std::min(cap, int(gqtor_tx_pending_.size())));
	payload[2] = uint8_t(nd);
	for (int i = 0; i < nd; i++) payload[size_t(3 + i)] = uint8_t(gqtor_tx_pending_[size_t(i)]);
	const uint16_t crc = crc16_ccitt_reflected(payload.data(), size_t(nbytes - 2));
	payload[size_t(nbytes - 2)] = uint8_t(crc >> 8);
	payload[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
	std::vector<float> wav = gqtor_fr_.make_tx(gqtor_mode_, gq_bytes_to_bits(payload, k));
	if (wav.empty()) return;
	float pk = 1e-6f; for (float v : wav) pk = std::max(pk, std::fabs(v));
	const float g = 7000.0f / pk;
	for (float &v : wav) v *= g;
	TxBurst tb; tb.start = at; tb.audio = std::move(wav);
	tx_push(std::move(tb));
	gqtor_tx_at_ = at;
	gqtor_waiting_ = true;
	// retransmit timeout: if no valid reply advances us, EV_GQTOR_TX fires and resends (RTT is ~1.5-2 s)
	const int64_t frame = int64_t(tb.audio.size());
	schedule(at + frame + samples(2.5), EV_GQTOR_TX, at, 0);   // ref = this frame's send time (stale timeouts ignored)
	log("[gqtor] ARQ TX seq " + std::to_string(gqtor_tx_seq_) + " ack " + std::to_string(gqtor_rx_seq_) + " (" + std::to_string(nd) + " data bytes)");
}

void P2Station::gqtor_arq_on_decode(const signum::gqtor::Decoded &d)
{
	if (!d.ok || d.info.empty()) return;
	const std::vector<uint8_t> by = gq_bits_to_bytes(d.info);
	const int nbytes = gqtor_fr_.info_bits(gqtor_mode_) / 8;
	if (int(by.size()) < nbytes || nbytes < 5) return;
	const uint16_t got = uint16_t((uint16_t(by[size_t(nbytes - 2)]) << 8) | by[size_t(nbytes - 1)]);
	const uint16_t want = crc16_ccitt_reflected(by.data(), size_t(nbytes - 2));
	if (got != want) return;                      // decode failed (bit errors): ignore; the sender will retransmit
	gqtor_active_ = true;                          // a valid GQTor frame engages GQTor (slave-side upgrade)
	gqtor_conn_ = true;
	const uint8_t pseq = by[0], pack = by[1];
	const int len = std::min(nbytes - 5, int(by[2]));
	const uint8_t old_rx = gqtor_rx_seq_;
	// our last frame acked? drop the data we had sent and advance our seq
	if (gqtor_waiting_ && pack == gqtor_tx_seq_) {
		const int cap = nbytes - 5;
		const int sent = std::min(cap, int(gqtor_tx_pending_.size()));
		gqtor_tx_pending_.erase(0, size_t(sent));
		gqtor_tx_seq_++;
		gqtor_waiting_ = false;
	}
	// new data from the peer? deliver it once
	if (pseq != gqtor_rx_seq_) {
		gqtor_rx_seq_ = pseq;
		std::string t;
		for (int i = 0; i < len; i++) t += char(by[size_t(3 + i)]);
		if (!t.empty()) {
			rx_ += t;                                  // deliver to the host (pty/telnet/GUI read rx_)
			std::string show; for (char c : t) show += (uint8_t(c) >= 32 && uint8_t(c) < 127) ? c : '?';
			log("[gqtor] RX text (seq " + std::to_string(pseq) + "): \"" + show + "\"");
		}
	}
	// reply: fast while data is moving (either direction), a slow keepalive when the link is idle
	const bool active = !gqtor_tx_pending_.empty() || (pseq != old_rx && len > 0);
	gqtor_arq_tx(n_ + samples(active ? 0.15 : 1.0));
}

void P2Station::gqtor_rx_poll()
{
	// 1) collect a finished async decode
	if (gqtor_dec_.valid() && gqtor_dec_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		const signum::gqtor::Decoded d = gqtor_dec_.get();
		gqtor_dec_ = {};
		gqtor_rx_fed_ = gqtor_snap_base_ + d.consumed;
		if (d.ok) {
			if (gqtor_conn_) gqtor_arq_on_decode(d);
			else {
				const std::vector<uint8_t> by = gq_bits_to_bytes(d.info);
				std::string t; for (uint8_t c : by) if (c >= 32 && c < 127) t += char(c);
				while (!t.empty() && t.back() == ' ') t.pop_back();
				log("[gqtor] RX decoded: \"" + t + "\"");
			}
		}
	}
	// 2) launch a new decode if none in flight and enough new audio is buffered
	if (!gqtor_dec_.valid()) {
		const int body = gqtor_fr_.frame_body(gqtor_mode_);
		const int64_t need = gqtor_fr_.pre_n + body;
		if (gqtor_rx_fed_ > n_) gqtor_rx_fed_ = n_;
		if (n_ - gqtor_rx_fed_ >= need) {
			const int64_t from = gqtor_rx_fed_, cnt = n_ - from;
			std::vector<float> snap(size_t(cnt), 0.0f);
			for (int64_t i = 0; i < cnt; i++) snap[size_t(i)] = raw_[(from + i) & (kRing - 1)];
			gqtor_snap_base_ = from;
			const int mode = gqtor_mode_;
			if (pool_.size() > 0) {
				gqtor_dec_ = pool_.submit([this, snap = std::move(snap), mode]() { return signum::gqtor::find_decode(gqtor_rx_fr_, mode, snap); }).share();
			} else {
				const auto d = signum::gqtor::find_decode(gqtor_rx_fr_, mode, snap);   // no workers: inline (small targets)
				gqtor_rx_fed_ = gqtor_snap_base_ + d.consumed;
				if (d.ok) { if (gqtor_conn_) gqtor_arq_on_decode(d); }
			}
		}
	}
	schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);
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
void P2Station::gqtor_link_ready()
{
	if (gqtor_started_ || gqtor_detect_ || gqtor_agreed_.empty()) return;
	// chat profile caps at the fastest ROBUST rung (low latency + good SNR); bulk uses the outright fastest
	int m = cfg_.gqtor_chat ? signum::gqtor::fastest_robust(gqtor_agreed_) : signum::gqtor::fastest(gqtor_agreed_);
	if (const char *e = std::getenv("GQTOR_MODE")) m = std::atoi(e);
	gqtor_mode_ = m;
	gqtor_rx_fed_ = n_;
	gqtor_detect_ = true;
	gqtor_conn_ = true;
	if (gqtor_tx_pending_.empty()) if (const char *s = std::getenv("GQTOR_SEND")) gqtor_tx_pending_ = s;   // test data to carry
	log(std::string("[gqtor] link is GQTor-capable (mode-id ") + std::to_string(m) + "); detection on" + (master_ ? ", master will upgrade" : ""));
	schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);                    // both watch for the upgrade frame
	if (master_) schedule(n_ + samples(1.0), EV_GQTOR_TX, -1, 0);      // master opens GQTor after 1 s (ref -1 = initiate)
}

}  // namespace fmodem
