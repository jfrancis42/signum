// p2_station_gqcall.cpp: the direct GQTor call (2026-12-05).
//
// Two Signum stations with GQTor allowed need not set a link up over P1 and P3 and upgrade it: the caller sends
// CALL bursts (SL5, the most robust data rung, one block behind a chirp) and listens between them; a station in
// Listen with GQTor allowed scans its audio for them and answers with an ANSWER burst. Each frame carries both
// callsigns and the sender's GQTor ladder; the ANSWER also carries the rung the answering station measured our
// CALL good for, so the link starts there. Both ends then run the ordinary GQTor link (ARQ, per-burst rung,
// adaptive pilots) with no P1/P3 phase at all.
//
// GQCall (cfg_.gqtor_call): OFF never; KNOWN to callsigns remembered as GQTor-capable Signums; ALWAYS to anyone;
// in both cases a call nobody answers falls back to the ordinary P1 call after kGqCallS. ONLY sends GQTor calls
// for kGqCallOnlyS and never falls back — for a station that scans several frequencies and needs time to reach
// ours. The P3-to-GQTor upgrade stays: a link set up by a P1 call still upgrades as before.
//
// The frames' CRC is XORed with kGqCallCrcXor, so a CALL is never taken for a data frame or the reverse.

#include "p2_station.hpp"
#include "gqtor_modes.hpp"

namespace fmodem {

namespace {
std::vector<uint8_t> gq_bytes_to_bits(const std::vector<uint8_t> &b, int nbits)
{
	std::vector<uint8_t> bits(size_t(std::max(0, nbits)), 0);
	for (int i = 0; i < nbits; i++) { const int by = i / 8, bit = 7 - (i % 8); if (by < int(b.size())) bits[size_t(i)] = (b[size_t(by)] >> bit) & 1; }
	return bits;
}
std::vector<uint8_t> gq_bits_to_bytes(const std::vector<uint8_t> &bits)
{
	std::vector<uint8_t> b((bits.size() + 7) / 8, 0);
	for (size_t i = 0; i < bits.size(); i++) if (bits[i]) b[i / 8] |= uint8_t(1 << (7 - (i % 8)));
	return b;
}
constexpr double kGqCallS = 20.0;          // KNOWN/ALWAYS: direct calls for this long, then the P1 call
constexpr double kGqCallOnlyS = 90.0;      // ONLY: direct calls for this long, then give up
constexpr double kGqCallCycleS = 5.0;      // CALL burst (~1.6 s) + the answer's turnaround and burst (~3 s)
// Version 2 (2026-12-06): a caller decodes an ANSWER at SL5, SL7 or SL8, so the answerer may answer faster when
// the CALL came in strong. A version-1 caller is answered at SL5 as before.
constexpr uint8_t kGqCallVer = 2;
constexpr int kGqAnsFast[] = {5, 6};       // SL7 (0.69 s) and SL8 (0.35 s) against SL5's 1.46 s
}

void P2Station::gqtor_call_start()
{
	master_ = true;
	state_ = ST_GQCALL;
	gqtor_calling_ = true; gqtor_direct_ = false;
	gqtor_call_sent_ = 0; gqtor_ans_advice_ = 0;
	gqtor_call_until_ = n_ + samples(cfg_.gqtor_call == 3 ? kGqCallOnlyS : kGqCallS);
	gqtor_scan_start();
	log("calling " + remote_ + " (direct GQTor call" + std::string(cfg_.gqtor_call == 3 ? ", GQTor only" : "") + ")");
	gqtor_call_tick();
}

void P2Station::gqtor_call_tick()
{
	if (!gqtor_calling_ || state_ != ST_GQCALL) return;
	if (n_ >= gqtor_call_until_) {
		if (cfg_.gqtor_call == 3) {
			log("[gqtor] no answer to " + std::to_string(gqtor_call_sent_) + " direct GQTor calls; giving up (GQCall ONLY)");
			gqtor_calling_ = false; gqtor_scan_stop();
			state_ = answer_ ? ST_LISTEN : ST_IDLE;
			link_events_.push_back({false, remote_});
			link_note_ = " (no answer)";
			if (cfg_.inline_status) rx_ += "*** DISCONNECTED (no answer)\r";
			if (state_ == ST_LISTEN) gqtor_scan_start();
		} else gqtor_call_fallback("no answer to " + std::to_string(gqtor_call_sent_) + " direct GQTor calls");
		return;
	}
	gqtor_send_callframe(false, remote_, 0);
	gqtor_call_sent_++;
	schedule(n_ + samples(kGqCallCycleS), EV_GQTOR_TX, -10, 0);
}

void P2Station::gqtor_call_fallback(const std::string &why)
{
	log("[gqtor] " + why + "; calling with P1");
	gqtor_calling_ = false;
	gqtor_scan_stop();
	state_ = ST_IDLE;
	connect_p1(remote_);
}

// One CALL or ANSWER frame at `rung` (gq_call_rung(), or a fast ANSWER rung) behind a chirp; the frame fills the block.
//   [0..2] "GQC" / "GQA"   [3] version   [4] advice (ANSWER: the rung our CALL measured good for; CALL: 0)
//   [5] n ids, then the ids   then "FROM\0TO\0"   zero padding   [last 2] crc16 ^ kGqCallCrcXor
void P2Station::gqtor_send_callframe(bool answer, const std::string &to, int advice, int rung)
{
	const int k = gqtor_fr_.info_bits(rung), nbytes = k / 8;
	if (nbytes < 24) return;
	std::vector<uint8_t> p(size_t(nbytes), 0);
	p[0] = 'G'; p[1] = 'Q'; p[2] = answer ? 'A' : 'C'; p[3] = kGqCallVer; p[4] = uint8_t(advice);
	const std::vector<int> ids = signum::gqtor::supported_ids(cfg_.gqtor_max);
	size_t i = 5;
	const size_t nid = std::min(ids.size(), size_t(16));
	p[i++] = uint8_t(nid);
	for (size_t j = 0; j < nid; j++) p[i++] = uint8_t(ids[j]);
	auto put = [&](const std::string &s) { for (char c : s.substr(0, 12)) if (i < size_t(nbytes - 3)) p[i++] = uint8_t(c); if (i < size_t(nbytes - 2)) p[i++] = 0; };
	put(cfg_.mycall); put(to);
	const uint16_t crc = uint16_t(crc16_ccitt_reflected(p.data(), size_t(nbytes - 2)) ^ kGqCallCrcXor);
	p[size_t(nbytes - 2)] = uint8_t(crc >> 8); p[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
	std::vector<float> wav = gqtor_fr_.make_tx_multi(rung, std::vector<std::vector<uint8_t>>{gq_bytes_to_bits(p, k)});
	if (wav.empty()) return;
	signum::gqtor::scale_to_peak(wav);
	const int64_t start = n_ + samples(0.05), len = int64_t(wav.size());
	TxBurst tb; tb.start = start; tb.audio = std::move(wav);
	gqtor_tx_end_ = start + int64_t(tb.audio.size());   // the receiver reads its noise floor just after this
	tx_push(std::move(tb));
	gqtor_scan_fed_ = std::max(gqtor_scan_fed_, start + len);   // never scan our own burst
	log(std::string("[gqtor] TX ") + (answer ? "ANSWER" : "CALL") + " " + cfg_.mycall + " -> " + to + (answer ? " (advise rung " + std::to_string(advice) + ")" : "") + (rung != gq_call_rung() ? " at rung " + std::to_string(rung) : ""));
}

// A CRC-checked CALL/ANSWER frame (by = the decoded block's bytes; snr_db its measured SNR). True if it was one.
bool P2Station::gqtor_callframe_rx(const std::vector<uint8_t> &by, double snr_db, int rung)
{
	const int nbytes = gqtor_rx_fr_.info_bits(rung) / 8;
	if (nbytes < 24 || int(by.size()) < nbytes) return false;
	const uint16_t got = uint16_t((uint16_t(by[size_t(nbytes - 2)]) << 8) | by[size_t(nbytes - 1)]);
	if (got != uint16_t(crc16_ccitt_reflected(by.data(), size_t(nbytes - 2)) ^ kGqCallCrcXor)) return false;
	if (by[0] != 'G' || by[1] != 'Q' || (by[2] != 'C' && by[2] != 'A') || by[3] < 1 || by[3] > kGqCallVer) return false;
	const int ver = by[3];
	const bool answer = by[2] == 'A';
	const int advice = by[4];
	size_t i = 5;
	const size_t nid = by[i++];
	std::vector<int> peer;
	for (size_t j = 0; j < nid && i < size_t(nbytes - 2); j++) peer.push_back(by[i++]);
	auto get = [&]() { std::string s; while (i < size_t(nbytes - 2) && by[i] != 0) s += char(by[i++]); if (i < size_t(nbytes - 2)) i++; return s; };
	const std::string from = get(), to = get();
	std::string me = cfg_.mycall;
	if (to != me) {
		log("[gqtor] heard a direct GQTor " + std::string(answer ? "ANSWER" : "CALL") + " " + from + " -> " + to + " (not for us)");
		return true;
	}
	const std::vector<int> mine = signum::gqtor::supported_ids(cfg_.gqtor_max);
	std::vector<int> agreed;
	for (int id : mine) if (std::find(peer.begin(), peer.end(), id) != peer.end()) agreed.push_back(id);
	if (agreed.empty()) { log("[gqtor] direct GQTor call from " + from + ": no shared GQTor ladder; ignored"); return true; }
	if (!answer) {
		if (!cfg_.allow_gqtor) { log("[gqtor] direct GQTor call from " + from + ": GQTor is off here; ignored"); return true; }
		// A CALL for us. Answer it — also when we already answered (the caller missed our ANSWER and called
		// again) and the link has carried nothing yet.
		const bool fresh = state_ == ST_LISTEN && gqtor_scan_ && !gqtor_calling_;
		const bool again = gqtor_direct_ && gqtor_active_ && !master_ && remote_ == from && gqtor_rx_off_ == 0;
		if (!fresh && !again) { log("[gqtor] direct GQTor call from " + from + " while busy; ignored"); return true; }
		const int adv = signum::gqtor::advise_rung(agreed, gq_call_rung(), snr_db);
		log("[gqtor] direct GQTor call from " + from + " (SNR " + std::to_string(int(std::lround(snr_db))) + " dB); answering");
		if (fresh) { remote_ = from; master_ = false; }
		// A strong CALL from a version-2 caller is answered faster: SL8 when the call says SL10 or better holds,
		// SL7 when SL8 does (both several dB inside what the call measured). A repeated CALL means our last
		// ANSWER was missed, so that one goes at SL5. GQTOR_FAST_ANSWER=0: always SL5.
		static const bool fast_on = [] { const char *e = std::getenv("GQTOR_FAST_ANSWER"); return !e || std::atoi(e) != 0; }();
		int arung = gq_call_rung();
		if (fast_on && ver >= 2 && fresh && adv != 0) {
			const auto has = [&](int id) { return std::find(agreed.begin(), agreed.end(), id) != agreed.end(); };
			const int ai = signum::gqtor::rung_index(adv);
			if (has(6) && ai >= signum::gqtor::rung_index(8)) arung = 6;
			else if (has(5) && ai >= signum::gqtor::rung_index(6)) arung = 5;
		}
		gqtor_send_callframe(true, from, adv, arung);
		if (fresh) gqtor_direct_up(peer, false, adv);
		else gqtor_answered_at_ = n_;                    // it is still calling: its 20 s before P1 runs from here
		return true;
	}
	// An ANSWER to our call.
	if (!gqtor_calling_ || state_ != ST_GQCALL || from != remote_) { log("[gqtor] direct GQTor ANSWER from " + from + " that we did not wait for; ignored"); return true; }
	gqtor_ans_advice_ = advice;
	log("[gqtor] " + from + " answered the direct GQTor call (advises rung " + std::to_string(advice) + ")");
	gqtor_direct_up(peer, true, advice);
	return true;
}

// Both ends: the link is up as a GQTor link. caller = we placed the call (we send first, at start_rung).
void P2Station::gqtor_direct_up(const std::vector<int> &peer_ids, bool caller, int start_rung)
{
	gqtor_calling_ = false;
	gqtor_scan_stop();
	const std::vector<int> mine = signum::gqtor::supported_ids(cfg_.gqtor_max);
	std::vector<int> agreed;
	for (int id : mine) if (std::find(peer_ids.begin(), peer_ids.end(), id) != peer_ids.end()) agreed.push_back(id);
	gqtor_take_agreed(agreed);
	gqtor_direct_ = true;
	gqtor_known_add(remote_);
	p3_ = true;                                              // a level-3 link for the host and the encryption layer
	state_ = caller ? ST_ISS : ST_IRS;
	master_ = caller;
	link_status(true, " (GQTor)");
	gqtor_link_ready();                                      // gqtor_mode_ = the entry rung; arms the receiver
	const auto in = [&](int id) { return std::find(agreed.begin(), agreed.end(), id) != agreed.end(); };
	// The advice comes from one CALL burst: never a steady-only rung (SL7b), which needs the steady-channel test
	// over two bursts first (a residential link started on it and decoded nothing, 2026-12-06).
	if (signum::gqtor::steady_only(start_rung)) start_rung = signum::gqtor::next_rung(agreed, start_rung, -1);
	if (in(start_rung)) { gqtor_mode_ = start_rung; gqtor_peer_advice_ = start_rung; }
	gqtor_rx_fed_ = std::max(n_, gqtor_scan_fed_);           // after our own ANSWER burst (send_callframe moved scan_fed past it):
	                                                         // a window that held it locked onto our own chirp
	gqtor_conn_ = true;
	gqtor_active_ = true;
	gqtor_estab_ = !caller;                                  // the answerer has heard the caller; the caller has heard the answer too, but
	gqtor_last_progress_ = n_;                               // its first data burst is what tells the answerer
	gqtor_last_heard_ = n_;
	if (caller) {
		gqtor_estab_ = true;
		gqtor_tx_lead_ = true;
		log("[gqtor] direct GQTor link to " + remote_ + " up; sending first at rung " + std::to_string(gqtor_mode_));
		gqtor_arq_tx(n_ + samples(0.3));
	} else {
		gqtor_answered_at_ = n_; gqtor_caller_heard_ = false;
		log("[gqtor] direct GQTor link from " + remote_ + " up; listening at rung " + std::to_string(gqtor_mode_));
	}
	schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);
}

void P2Station::gqtor_scan_start()
{
	if (gqtor_scan_ || !cfg_.allow_gqtor) return;
	if (gqtor_scan_dec_.valid()) gqtor_scan_dec_.wait();
	gqtor_scan_dec_ = {};
	gqtor_scan_ = true;
	gqtor_scan_fed_ = n_;
	schedule(n_ + samples(0.25), EV_GQTOR_RX, -20, 0);
}

void P2Station::gqtor_scan_stop()
{
	gqtor_scan_ = false;
	if (gqtor_scan_dec_.valid()) gqtor_scan_dec_.wait();
	gqtor_scan_dec_ = {};
}

// The call/answer scanner: decode SL5 bursts from the audio as it comes, looking for CALL/ANSWER frames.
void P2Station::gqtor_scan_poll()
{
	if (!gqtor_scan_) return;
	// Listen ended some other way (a P1 call came in, Listen turned off), or GQTor was turned off: stop.
	if ((!gqtor_calling_ && state_ != ST_LISTEN) || !cfg_.allow_gqtor) { gqtor_scan_stop(); return; }
	if (gqtor_scan_dec_.valid()) {
		if (gqtor_scan_dec_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { schedule(n_ + samples(0.05), EV_GQTOR_RX, -20, 0); return; }
		const signum::gqtor::DecodedBurst br = gqtor_scan_dec_.get();
		gqtor_scan_dec_ = {};
		for (const auto &d : br.blocks) if (d.ok) { gqtor_scan_fed_ = std::max(gqtor_scan_fed_, gqtor_scan_base_ + br.consumed); if (gqtor_callframe_rx(gq_bits_to_bytes(d.info), d.snr_db, br.id ? br.id : gq_call_rung())) break; }
		if (!gqtor_scan_) return;                            // a link came up
	}
	// The caller waiting for an ANSWER, which may come at SL7 or SL8 (well under SL5's 1.5 s): look every 0.3 s
	// over the audio since our CALL (at least a whole SL5 frame of it, so an SL5 ANSWER is never cut), first for
	// a chirp alone (cheap), then decoding at the three ANSWER rungs.
	if (gqtor_calling_) {
		const int64_t need5 = gqtor_rx_fr_.pre_len(gq_call_rung()) + gqtor_rx_fr_.frame_body(gq_call_rung());
		const int64_t minfast = gqtor_rx_fr_.pre_n + gqtor_rx_fr_.frame_body(6) + samples(0.2);
		if (n_ - gqtor_scan_fed_ > int64_t(kRing) - need5) gqtor_scan_fed_ = n_ - (int64_t(kRing) - need5);
		if (n_ - gqtor_scan_fed_ >= minfast && n_ - gqtor_scan_look_ >= samples(0.3)) {
			gqtor_scan_look_ = n_;
			const int64_t from = gqtor_scan_fed_, cnt = n_ - from;
			std::vector<float> snap(static_cast<size_t>(cnt));
			for (int64_t i = 0; i < cnt; i++) snap[size_t(i)] = raw_[size_t((from + i) & (kRing - 1))];
			if (cnt > need5 + samples(0.5)) gqtor_scan_fed_ = n_ - need5;   // keep a whole SL5 frame of overlap
			gqtor_scan_base_ = from;
			std::vector<int> ids{gq_call_rung()};
			const std::vector<int> mine = signum::gqtor::supported_ids(cfg_.gqtor_max);
			for (int id : kGqAnsFast) if (std::find(mine.begin(), mine.end(), id) != mine.end()) ids.push_back(id);
			auto job = [this, ids, snap = std::move(snap)]() {
				signum::gqtor::DecodedBurst r;
				std::vector<float> tmpl = gqtor_rx_fr_.chirp();
				double te = 0; for (float v : tmpl) te += double(v) * v;
				double best = 0; long off = -1;
				const long need_min = gqtor_rx_fr_.pre_n + gqtor_rx_fr_.frame_body(6);
				if (long(snap.size()) < need_min) return r;
				signum::gqtor::chirp_search(snap, tmpl, te, gqtor_rx_fr_.pre_n, long(snap.size()) - need_min, best, off);
				if ((best < signum::gqtor::chirp_gate() || off < 0) && gqtor_rx_fr_.pre_reps(gq_call_rung()) <= 1) return r;   // a train: the full search below
				return signum::gqtor::find_decode_burst_auto(gqtor_rx_fr_, ids, snap, 1);
			};
			if (pool_.size() > 0) gqtor_scan_dec_ = pool_.submit(job).share();
			else {
				const auto br = job();
				for (const auto &d : br.blocks) if (d.ok) { gqtor_scan_fed_ = std::max(gqtor_scan_fed_, from + br.consumed); if (gqtor_callframe_rx(gq_bits_to_bytes(d.info), d.snr_db, br.id ? br.id : gq_call_rung())) break; }
				if (!gqtor_scan_) return;
			}
		}
		schedule(n_ + samples(0.1), EV_GQTOR_RX, -20, 0);
		return;
	}
	const int64_t body = gqtor_rx_fr_.frame_body(gq_call_rung()), need = gqtor_rx_fr_.pre_len(gq_call_rung()) + body;
	if (n_ - gqtor_scan_fed_ > int64_t(kRing) - need) gqtor_scan_fed_ = n_ - (int64_t(kRing) - need);
	if (gqtor_scan_fed_ > n_) gqtor_scan_fed_ = n_;
	// Look once a burst plus half a second has come in; keep one burst-length of overlap so a burst that
	// straddles two looks is caught by the second.
	if (n_ - gqtor_scan_fed_ >= need + samples(0.5)) {
		const int64_t from = gqtor_scan_fed_, cnt = n_ - from;
		std::vector<float> snap(static_cast<size_t>(cnt));
		for (int64_t i = 0; i < cnt; i++) snap[size_t(i)] = raw_[size_t((from + i) & (kRing - 1))];
		gqtor_scan_fed_ = n_ - need;
		gqtor_scan_base_ = from;
		auto job = [this, snap = std::move(snap)]() { return signum::gqtor::find_decode_burst(gqtor_rx_fr_, gq_call_rung(), snap, 1); };
		if (pool_.size() > 0) gqtor_scan_dec_ = pool_.submit(job).share();
		else {
			const auto br = job();
			for (const auto &d : br.blocks) if (d.ok) { gqtor_scan_fed_ = std::max(gqtor_scan_fed_, from + br.consumed); if (gqtor_callframe_rx(gq_bits_to_bytes(d.info), d.snr_db)) break; }
			if (!gqtor_scan_) return;
		}
	}
	schedule(n_ + samples(0.25), EV_GQTOR_RX, -20, 0);
}

}  // namespace fmodem
