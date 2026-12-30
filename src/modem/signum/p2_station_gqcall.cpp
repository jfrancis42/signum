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

#include "knobs.hpp"
#include "p2_station.hpp"
#include "gqtor_modes.hpp"
#include "gqtor_compact.hpp"

#include <thread>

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

// The compact CALL/ANSWER (S/N floor redesign F2, 2026-12-07), for a call rung whose frame is an M-FSK short frame
// (128 info bits): bit-packed, MSB first:
//   type (1: 0 CALL, 1 ANSWER) | version (2) | advice (5: a rung id) | from (42) | to (42) | ladder (20: bit j-1 = id j
//   advertised) | crc16 ^ kGqCallCrcXor
// Callsigns base 37 (0 = end, 1-10 digits, 11-36 letters), up to 8 characters, least significant character first.
// Version 2 (2026-12-10): base 38, the same plus 37 = '-', so a call with an SSID (N0GQ-1) fits: 38^8 < 2^42. Used only
// when a callsign needs it, so a call between plain callsigns stays version 1 for the pre-release builds; '/' does
// not fit (39^8 > 2^42). Before, a station called with an SSID sent no direct call at all and waited out the four
// call cycles (~60 s) before its P1 call (bench, N0GQ-1 / N0GQ-2).
// The idea of packing two callsigns base-37 into a short robust call frame is from the S/N plan (WSJT-style
// packing); the ladder as a bitmask of the ids, not a list, keeps it to 20 bits.
constexpr int kGqCcVer = 1, kGqCcVerSsid = 2;
bool gq_cc_enc(const std::string &call, uint64_t &v, int base = 37)
{
	if (call.size() > 8) return false;
	v = 0; uint64_t mul = 1;
	for (char ch : call) {
		const char c = char(std::toupper(static_cast<unsigned char>(ch)));
		int d;
		if (c >= '0' && c <= '9') d = 1 + (c - '0'); else if (c >= 'A' && c <= 'Z') d = 11 + (c - 'A');
		else if (c == '-' && base >= 38) d = 37; else return false;
		v += uint64_t(d) * mul; mul *= uint64_t(base);
	}
	return true;
}
// the compact call's version for these two callsigns: 1 (base 37) when both fit, 2 (base 38) for an SSID, 0: none fits
int gq_cc_version(const std::string &a, const std::string &b)
{
	uint64_t x = 0;
	if (gq_cc_enc(a, x, 37) && gq_cc_enc(b, x, 37)) return kGqCcVer;
	if (gq_cc_enc(a, x, 38) && gq_cc_enc(b, x, 38)) return kGqCcVerSsid;
	return 0;
}
// the compact CALL's 20-bit ladder mask: bit j for mode id j + 1 up to 15, j + 2 above (id 16, the OFDM short ACK,
// is always advertised and has no bit), so ids 1-21 fit (MF1-MF5 are 17-21)
int gq_cc_bit(int id) { return id >= 1 && id <= 15 ? id - 1 : id >= 17 && id <= 21 ? id - 2 : -1; }

std::string gq_cc_dec(uint64_t v, int base = 37)
{
	std::string s;
	for (int i = 0; i < 8 && v; i++) { const int d = int(v % uint64_t(base)); v /= uint64_t(base); if (d == 0) break; s += d <= 10 ? char('0' + d - 1) : d <= 36 ? char('A' + d - 11) : '-'; }
	return s;
}
struct BitW { std::vector<uint8_t> b; void put(uint64_t v, int n) { for (int i = n - 1; i >= 0; i--) b.push_back(uint8_t((v >> i) & 1)); } };
uint64_t bits_get(const std::vector<uint8_t> &b, size_t &at, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v = (v << 1) | (at < b.size() ? b[at++] : 0); return v; }
}

// One CALL plus the ANSWER's turnaround and burst, at the call rung: 5 s at SL5; at the M-FSK floor (~9 s bursts)
// two bursts, the scanner's quarter-burst look interval at each end and 3 s of decoding (~25 s). A cycle of 2 b + 3
// re-called just before the ANSWER was decoded and the second CALL collided with the link's first burst.
double P2Station::gq_call_cycle(signum::gqtor::Framer &fr, int rung, double fs)
{
	const double b = double(fr.pre_len(rung) + fr.frame_body(rung)) / fs;
	return std::max(kGqCallCycleS, gq_compact(rung) ? 2.5 * b + 3.0 : 2.0 * b + 3.0);
}

// The answerer's window for a caller that missed its ANSWER: that caller calls on, a call cycle apart, up to its first
// CALL plus tries x cycle (the ANSWER may have been to its first), then calls with P1. One CALL frame and 2 s of slack
// for its hold on top.
double P2Station::gq_ans_wait_s(int crung)
{
	const double cyc = gq_call_cycle(gqtor_fr_, crung, cfg_.fs);
	const double tries = gq_compact(crung) ? double(gq_call_tries()) : 4.0;
	const double frame = double(gqtor_fr_.pre_len(crung) + gqtor_fr_.frame_body(crung)) / cfg_.fs;
	return std::max(kGqCallS, tries * cyc) - cyc + frame + 2.0;
}

void P2Station::gqtor_call_start()
{
	master_ = true;
	state_ = ST_GQCALL;
	gqtor_calling_ = true; gqtor_direct_ = false;
	gqtor_call_sent_ = 0; gqtor_ans_advice_ = 0; gqtor_call_due_ = 0;
	// GQTOR_CALL_TRIES=<n> (default 4): CALLs at an M-FSK call rung (the floor), where one CALL is often not enough.
	const double tries = gq_compact(gq_call_rung()) ? double(gq_call_tries()) : 4.0;
	gqtor_call_until_ = n_ + samples(std::max(cfg_.gqtor_call == 3 ? kGqCallOnlyS : kGqCallS, tries * gq_call_cycle(gqtor_fr_, gq_call_rung(), cfg_.fs)));
	gqtor_scan_start();
	log("calling " + remote_ + " (direct GQTor call" + std::string(cfg_.gqtor_call == 3 ? ", GQTor only" : "") + ")");
	gqtor_call_tick();
}

void P2Station::gqtor_call_tick()
{
	if (!gqtor_calling_ || state_ != ST_GQCALL) return;
	// Every CALL after the first, and the give-up, wait until the scanner has decoded the audio up to the time they
	// were due: an ANSWER heard by then is acted on, not keyed over. Before (answer-loss, 2026-12-17), the next CALL
	// went on its timer while the look holding the ANSWER was still decoding (or not yet launched), and sending it
	// moved the scanner past our own burst: the ANSWER's audio was never decoded, or it decoded after the CALL had
	// keyed and the link's first burst went out over that CALL. Uncontended a look ends within ~0.5 s of the due time;
	// a decoder slowed by the CPU (simulator, six links on two cores: 1 of 20 calls fell back to P1) can hold a CALL
	// up to one call frame.
	if (gqtor_call_sent_ > 0) {
		if (gqtor_call_due_ == 0) gqtor_call_due_ = n_;
		const int64_t hold = std::max(samples(1.0), gqtor_fr_.pre_len(gq_call_rung()) + gqtor_fr_.frame_body(gq_call_rung()));
		if (gqtor_scan_ && gqtor_scan_looked_ < gqtor_call_due_ && n_ - gqtor_call_due_ < hold) { schedule(n_ + samples(0.05), EV_GQTOR_TX, -10, 0); return; }
		if (gqtor_call_due_ != n_ && SIGNUM_KNOB("GQTOR_RXDBG")) log("[gqtor] rxdbg: CALL held " + std::to_string(double(n_ - gqtor_call_due_) / cfg_.fs) + " s for the scanner");
		gqtor_call_due_ = 0;
	}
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
	schedule(n_ + samples(gq_call_cycle(gqtor_fr_, gq_call_rung(), cfg_.fs)), EV_GQTOR_TX, -10, 0);
}

// GQTOR_ANS_REPEAT: our next ANSWER in the caller's next CALL slot (see gqtor_callframe_rx)
void P2Station::gqtor_ans_repeat_tick(int gen)
{
	if (gen != gqtor_ans_gen_ || gqtor_ans_left_ <= 0) return;
	if (!gqtor_direct_ || master_ || !gqtor_conn_ || gqtor_answered_at_ == 0 || gqtor_caller_heard_ || gqtor_rx_off_ != 0) return;
	if (gqtor_on_air()) { schedule(n_ + samples(0.2), EV_GQTOR_TX, -11, gen); return; }
	const int rung = gqtor_call_heard_id_ ? gqtor_call_heard_id_ : gq_call_rung();
	gqtor_ans_left_--;
	log("[gqtor] nothing from " + remote_ + " since our ANSWER: answering again in its next CALL's slot (" + std::to_string(gqtor_ans_left_) + " more)");
	gqtor_send_callframe(true, remote_, std::max(0, gqtor_ans_adv_), rung);
	gqtor_answered_at_ = n_;
	const int g = ++gqtor_ans_gen_;
	if (gqtor_ans_left_ > 0) schedule(n_ + samples(gq_call_cycle(gqtor_fr_, rung, cfg_.fs)), EV_GQTOR_TX, -11, g);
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
	if (signum::gqtor::is_xrung(advice)) advice = signum::gqtor::xrung_base(advice);   // GQTOR_XRUNGS: a CALL frame's advice is an old rung (5 bits in the compact frame)
	if (rung == 0) rung = gq_call_rung();
	const int k = gqtor_fr_.info_bits(rung), nbytes = k / 8;
	std::vector<std::vector<uint8_t>> infos;
	if (gq_compact(rung)) {                                  // the compact CALL/ANSWER (an M-FSK short frame)
		uint64_t f = 0, t = 0;
		const int ccv = gq_cc_version(cfg_.mycall, to), base = ccv == kGqCcVerSsid ? 38 : 37;
		if (k < 128 || ccv == 0 || !gq_cc_enc(cfg_.mycall, f, base) || !gq_cc_enc(to, t, base)) { log("[gqtor] a callsign does not fit the compact call (A-Z, 0-9, '-', up to 8): no direct call"); return; }
		uint32_t mask = 0;
		for (int id : signum::gqtor::supported_ids(cfg_.gqtor_max, cfg_.gqtor_min)) if (gq_cc_bit(id) >= 0) mask |= 1u << gq_cc_bit(id);
		BitW w;
		w.put(answer ? 1 : 0, 1); w.put(uint64_t(ccv), 2); w.put(uint64_t(advice & 31), 5); w.put(f, 42); w.put(t, 42); w.put(mask, 20);
		std::vector<uint8_t> by = gq_to_bytes(w.b);         // 14 bytes
		by.resize(size_t(nbytes), 0);
		const uint16_t crc = uint16_t(crc16_ccitt_reflected(by.data(), size_t(nbytes - 2)) ^ kGqCallCrcXor);
		by[size_t(nbytes - 2)] = uint8_t(crc >> 8); by[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
		infos.push_back(gq_to_bits(by, k));
	}
	if (infos.empty() && nbytes < 24) return;
	// The full-format frame, only when it is the one sent. It was also built, and thrown away, after a compact frame:
	// into a vector of the compact frame's 16 bytes, where the rung list below ran to byte 21, six bytes past its end,
	// on every M-FSK CALL and ANSWER (found with a bounds-checked build, 2026-12-24; inside the allocator's rounding on
	// 64-bit glibc, so it never showed, past it on a 32-bit one).
	if (infos.empty()) {
		std::vector<uint8_t> p(size_t(nbytes), 0);
		p[0] = 'G'; p[1] = 'Q'; p[2] = answer ? 'A' : 'C'; p[3] = kGqCallVer; p[4] = uint8_t(advice);
		const std::vector<int> ids = signum::gqtor::supported_ids(cfg_.gqtor_max, cfg_.gqtor_min);
		size_t i = 5;
		const size_t nid = std::min(ids.size(), size_t(16));   // (nbytes >= 24: bytes 5..21 fit)
		p[i++] = uint8_t(nid);
		for (size_t j = 0; j < nid; j++) p[i++] = uint8_t(ids[j]);
		auto put = [&](const std::string &s) { for (char c : s.substr(0, 12)) if (i < size_t(nbytes - 3)) p[i++] = uint8_t(c); if (i < size_t(nbytes - 2)) p[i++] = 0; };
		put(cfg_.mycall); put(to);
		const uint16_t crc = uint16_t(crc16_ccitt_reflected(p.data(), size_t(nbytes - 2)) ^ kGqCallCrcXor);
		p[size_t(nbytes - 2)] = uint8_t(crc >> 8); p[size_t(nbytes - 1)] = uint8_t(crc & 0xff);
		infos.push_back(gq_bytes_to_bits(p, k));
	}
	TxBurst tb; tb.start = n_ + samples(0.05);
	const int64_t len = gqtor_make_burst(tb, rung, std::move(infos));
	if (len <= 0) return;
	const int64_t start = tb.start;                     // (moved later if made on a worker)
	gqtor_tx_end_ = start + len;                        // the receiver reads its noise floor just after this
	tx_push(std::move(tb));
	gqtor_scan_fed_ = std::max(gqtor_scan_fed_, start + len);   // never scan our own burst
	log(std::string("[gqtor] TX ") + (answer ? "ANSWER" : "CALL") + " " + cfg_.mycall + " -> " + to + (answer ? " (advise rung " + std::to_string(advice) + ")" : "") + (rung != gq_call_rung() ? " at rung " + std::to_string(rung) : ""));
}

// A CRC-checked CALL/ANSWER frame (by = the decoded block's bytes; snr_db its measured SNR). True if it was one.
// Advice measured on an M-FSK CALL, capped at the lowest OFDM rung. Constant-envelope FSK goes through a transmitter
// or receiver that squashes OFDM peaks or adds phase noise unharmed: on the bench (IC-7300 + FT-817, 6 m, 2026-12-10)
// the CALL read 42-48 dB while OFDM blocks read ~10 dB; the caller started its data at the advised SL7-SL10 and the
// answerer sent its ANSWER at SL7 ("fast answer"), and neither decoded: links lost 25-40 s stepping down, or never
// came up. The first OFDM burst's own block SNR advises the climb instead (one burst later on a good channel).
// GQTOR_FSKADV_CAP=0: off.
// (p2_station.hpp) whether the compact direct CALL can carry these two callsigns
bool gq_cc_version_ok(const std::string &a, const std::string &b) { return gq_cc_version(a, b) != 0; }

static int gq_fsk_advice_cap(const std::vector<int> &agreed, int adv)
{
	static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_FSKADV_CAP"); return !e || std::atoi(e) != 0; }();
	if (!on || adv == 0) return adv;
	int low = 0;
	for (int id : agreed) { const auto *b = signum::gqtor::rung_snr(id); if (!signum::gqtor::mf_number(signum::gqtor::fsk_rung_of(id)) && b && b->need_db < 90 && (low == 0 || signum::gqtor::rung_index(id) < signum::gqtor::rung_index(low))) low = id; }
	return low != 0 && signum::gqtor::rung_index(adv) > signum::gqtor::rung_index(low) ? low : adv;
}

bool P2Station::gqtor_callframe_rx(const std::vector<uint8_t> &by, double snr_db, int rung)
{
	if (rung == 0) rung = gq_call_rung();
	const int nbytes = gqtor_rx_fr_.info_bits(rung) / 8;
	if (int(by.size()) < nbytes) return false;
	const bool compact = gq_compact(rung);
	if (!compact && nbytes < 24) return false;
	if (compact && nbytes < 16) return false;
	const uint16_t got = uint16_t((uint16_t(by[size_t(nbytes - 2)]) << 8) | by[size_t(nbytes - 1)]);
	if (got != uint16_t(crc16_ccitt_reflected(by.data(), size_t(nbytes - 2)) ^ kGqCallCrcXor)) return false;
	int ver = 0, advice = 0; bool answer = false;
	std::vector<int> peer;
	std::string from, to;
	if (compact) {
		const std::vector<uint8_t> b = gq_to_bits(by, 112);
		size_t at = 0;
		answer = bits_get(b, at, 1) != 0;
		const int ccv = int(bits_get(b, at, 2));
		if (ccv != kGqCcVer && ccv != kGqCcVerSsid) return false;
		const int base = ccv == kGqCcVerSsid ? 38 : 37;
		ver = 2;                                             // answers like a version-2 call (fast ANSWER rungs allowed)
		advice = int(bits_get(b, at, 5));
		from = gq_cc_dec(bits_get(b, at, 42), base); to = gq_cc_dec(bits_get(b, at, 42), base);
		const uint32_t mask = uint32_t(bits_get(b, at, 20));
		for (int id = 1; id <= 21; id++) if (gq_cc_bit(id) >= 0 && (mask & (1u << gq_cc_bit(id)))) peer.push_back(id);
		// GQTOR_XRUNGS (both ends, test): the mask has no bit for an X rung; a peer that offers the rung below has it
		for (int x = signum::gqtor::kX1; x <= signum::gqtor::kX3; x++)
			if (signum::gqtor::rung_index(x) >= 0 && std::find(peer.begin(), peer.end(), signum::gqtor::xrung_base(x)) != peer.end()) peer.push_back(x);
		peer.push_back(signum::gqtor::kAckId);   // not in the mask: always advertised
	} else {
		if (by[0] != 'G' || by[1] != 'Q' || (by[2] != 'C' && by[2] != 'A') || by[3] < 1 || by[3] > kGqCallVer) return false;
		ver = by[3];
		answer = by[2] == 'A';
		advice = by[4];
		size_t i = 5;
		const size_t nid = by[i++];
		for (size_t j = 0; j < nid && i < size_t(nbytes - 2); j++) peer.push_back(by[i++]);
		auto get = [&]() { std::string s; while (i < size_t(nbytes - 2) && by[i] != 0) s += char(by[i++]); if (i < size_t(nbytes - 2)) i++; return s; };
		from = get(); to = get();
	}
	std::string me = cfg_.mycall;
	if (compact) for (auto &ch : me) ch = char(std::toupper(static_cast<unsigned char>(ch)));
	if (to != me) {
		log("[gqtor] heard a direct GQTor " + std::string(answer ? "ANSWER" : "CALL") + " " + from + " -> " + to + " (not for us)");
		return true;
	}
	const std::vector<int> mine = signum::gqtor::supported_ids(cfg_.gqtor_max, cfg_.gqtor_min);
	const std::vector<int> agreed = signum::gqtor::agree(mine, peer);
	if (agreed.empty()) { log("[gqtor] direct GQTor call from " + from + ": no shared GQTor ladder; ignored"); return true; }
	if (!answer) {
		if (!cfg_.allow_gqtor) { log("[gqtor] direct GQTor call from " + from + ": GQTor is off here; ignored"); return true; }
		// Crossed calls (fix 360, 2026-12-30): we are calling `from` while it calls us. Each used to ignore the other's
		// CALL as "busy" until both gave up (the loopback lost ~45 s: a schedule and an operator called at once). Now
		// the lower call sign drops its own call and answers (if this station takes calls at all); the higher one
		// keeps calling and takes that ANSWER. Both decide the same way from the same two calls.
		if (state_ == ST_GQCALL && gqtor_calling_ && !SIGNUM_KNOB("GQTOR_CROSS_OLD")) {
			std::string a = me, b = from, r = remote_;
			for (auto *x : {&a, &b, &r}) for (auto &ch : *x) ch = char(std::toupper(static_cast<unsigned char>(ch)));
			if (r == b) {
				if (answer_ && a < b) {
					log("[gqtor] " + from + " is calling us while we call it: the lower call sign answers; dropping our call");
					gqtor_calling_ = false; master_ = false;
					state_ = ST_LISTEN;                  // the scanner keeps running; the CALL below is answered as a fresh one
				} else {
					log("[gqtor] " + from + " is calling us while we call it: the lower call sign (" + (a < b ? me + ", which takes no calls" : from) + ") answers; we keep calling");
					return true;
				}
			}
		}
		// A CALL for us. Answer it — also when we already answered (the caller missed our ANSWER and called
		// again) and the link has carried nothing yet.
		const bool fresh = state_ == ST_LISTEN && gqtor_scan_ && !gqtor_calling_;
		const bool again = gqtor_direct_ && gqtor_active_ && !master_ && remote_ == from && gqtor_rx_off_ == 0;
		if (!fresh && !again) { log("[gqtor] direct GQTor call from " + from + " while busy; ignored"); return true; }
		int adv = signum::gqtor::advise_rung(agreed, rung, snr_db, 2.0, false);
		// GQTOR_FSK_NEED=2: the re-measured M-FSK needs advise up to MF3 from the CALL; above it the old needs decide. One CALL
		// frame read in a good fade (NVIS -6 dB) advised MF4 with the new needs, and the link never got a frame through.
		if (signum::gqtor::fsk_need_mode() == 2) {
			constexpr int kMf3 = signum::gqtor::kMfFirstId + 2;
			if (signum::gqtor::mf_number(kMf3) && signum::gqtor::rung_index(adv) > signum::gqtor::rung_index(kMf3)) {
				int old = 0;
				{ signum::gqtor::FskNeedOldScope o; old = signum::gqtor::advise_rung(agreed, rung, snr_db, 2.0, false); }
				const bool has3 = std::find(agreed.begin(), agreed.end(), kMf3) != agreed.end();
				const int capped = signum::gqtor::rung_index(old) >= signum::gqtor::rung_index(kMf3) || !has3 ? old : kMf3;
				if (capped != adv) log("[gqtor] the CALL's advice above MF3 from the old M-FSK needs: rung " + std::to_string(capped) + ", not " + std::to_string(adv));
				adv = capped;
			}
		}
		if (signum::gqtor::is_fsk_call(rung)) {   // measured on an M-FSK CALL: no OFDM advice, and no fast OFDM ANSWER, from it
			const int c = gq_fsk_advice_cap(agreed, adv);
			if (c != adv) log("[gqtor] the CALL came at an M-FSK rung: advising rung " + std::to_string(c) + ", not " + std::to_string(adv) + ", and answering at the CALL's rung");
			adv = c;
		}
		gqtor_call_heard_id_ = rung;                    // answer at the rung the CALL came at (the caller's GQMin)
		log("[gqtor] direct GQTor call from " + from + " (SNR " + std::to_string(int(std::lround(snr_db))) + " dB); answering");
		if (fresh) { remote_ = from; master_ = false; }
		// A strong CALL from a version-2 caller is answered faster: SL8 when the call says SL10 or better holds,
		// SL7 when SL8 does (both several dB inside what the call measured). A repeated CALL means our last
		// ANSWER was missed, so that one goes at SL5.
		int arung = rung;
		if (ver >= 2 && fresh && adv != 0) {
			const auto has = [&](int id) { return std::find(agreed.begin(), agreed.end(), id) != agreed.end(); };
			const int ai = signum::gqtor::rung_index(adv);
			if (has(6) && ai >= signum::gqtor::rung_index(8)) arung = 6;
			else if (has(5) && ai >= signum::gqtor::rung_index(6)) arung = 5;
		}
		// GQTOR_CALL_MEM / GQTOR_ANS_REPEAT: every ANSWER on this call carries the advice of the first, so the caller
		// can combine their copies (the advice of each CALL's own SNR differs from copy to copy near the floor)
		if (!fresh && gqtor_ans_adv_ >= 0 && (gq_call_mem() || gq_ans_repeat())) adv = gqtor_ans_adv_;
		gqtor_send_callframe(true, from, adv, arung);
		if (fresh) { gqtor_direct_up(peer, false, adv); gqtor_ans_adv_ = adv; }
		else gqtor_answered_at_ = n_;                    // it is still calling: its 20 s before P1 runs from here
		// GQTOR_ANS_REPEAT=1 (2026-12-13): at an M-FSK call rung the caller's next CALL comes one call cycle after this
		// one, and if it missed our ANSWER, we may miss that CALL too. Answer again in its slot, one cycle after this
		// ANSWER, until the caller's first burst is heard: at most as many times as it calls (we cannot tell which
		// CALL we heard; the copies are the same frame, so the caller combines them). A CALL decoded meanwhile is
		// answered at once and the repeats realign to it. =<n>: at most n repeats.
		if (gq_ans_repeat() && gq_compact(rung) && arung == rung) {
			if (fresh) gqtor_ans_left_ = gq_ans_repeat() > 1 ? gq_ans_repeat() : gq_call_tries() - 1;
			const int g = ++gqtor_ans_gen_;
			if (gqtor_ans_left_ > 0) schedule(n_ + samples(gq_call_cycle(gqtor_fr_, rung, cfg_.fs)), EV_GQTOR_TX, -11, g);
		}
		return true;
	}
	// An ANSWER to our call.
	if (!gqtor_calling_ || state_ != ST_GQCALL || from != remote_) { log("[gqtor] direct GQTor ANSWER from " + from + " that we did not wait for; ignored"); return true; }
	{ static int miss = [] { const char *e = SIGNUM_KNOB("GQTOR_TEST_ANS_MISS"); return e ? std::atoi(e) : 0; }();
	  if (miss > 0) { miss--; log("[gqtor] test: the ANSWER from " + from + " taken as not heard (GQTOR_TEST_ANS_MISS)"); return true; } }
	log("[gqtor] " + from + " answered the direct GQTor call (advises rung " + std::to_string(advice) + ")");
	// Advice measured on our M-FSK CALL (an older answerer may not have capped it): see gq_fsk_advice_cap.
	if (signum::gqtor::is_fsk_call(gq_call_rung())) {   // (the CALL we sent; the ANSWER itself may come at SL5)
		const int c = gq_fsk_advice_cap(agreed, advice);
		if (c != advice) log("[gqtor] the advice was measured on the M-FSK CALL: starting at rung " + std::to_string(c) + ", not " + std::to_string(advice));
		advice = c;
	}
	gqtor_ans_advice_ = advice;
	gqtor_direct_up(peer, true, advice);
	return true;
}

// Both ends: the link is up as a GQTor link. caller = we placed the call (we send first, at start_rung).
void P2Station::gqtor_direct_up(const std::vector<int> &peer_ids, bool caller, int start_rung)
{
	gqtor_calling_ = false;
	gqtor_scan_stop();
	const std::vector<int> mine = signum::gqtor::supported_ids(cfg_.gqtor_max, cfg_.gqtor_min);
	const std::vector<int> agreed = signum::gqtor::agree(mine, peer_ids);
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
	if (in(start_rung)) { gqtor_mode_ = start_rung; gqtor_peer_advice_ = start_rung; gqtor_peer_rung_ = start_rung; }   // both ends start at it
	// No advice (the CALL was heard too weakly for any rung's margin): with M-FSK floor rungs start at the floor, not
	// at the entry rung (MF5 at -9 dB sent nothing the peer could decode, and the climb down took a minute)
	else if (!agreed.empty() && signum::gqtor::mf_number(agreed.front())) gqtor_mode_ = agreed.front();
	gqtor_rx_fed_ = std::max(n_, gqtor_scan_fed_);           // after our own ANSWER burst (send_callframe moved scan_fed past it):
	                                                         // a window that held it locked onto our own chirp
	gqtor_conn_ = true;
	gqtor_active_ = true;
	gqtor_estab_ = !caller;                                  // the answerer has heard the caller; the caller has heard the answer too, but
	gqtor_last_progress_ = n_;                               // its first data burst is what tells the answerer
	gqtor_last_heard_ = n_;
	gqtor_callee_heard_ = gqtor_callee_burst_ = false; gqtor_direct_up_at_ = n_;
	gqtor_first_rung_ = caller && gq_compact(gq_call_rung()) && signum::gqtor::mf_number(gqtor_mode_) ? gqtor_mode_ : 0;
	if (caller) {
		gqtor_estab_ = true;
		gqtor_tx_lead_ = true;
		log("[gqtor] direct GQTor link to " + remote_ + " up; sending first at rung " + std::to_string(gqtor_mode_));
		// not over a CALL of ours still on the air (an ANSWER decoded after the next CALL keyed, its hold above run out)
		int64_t at = n_ + samples(0.3);
		for (const TxBurst &o : tx_) at = std::max(at, o.start + int64_t(o.len()) + samples(0.3));
		gqtor_arq_tx(at);
	} else {
		gqtor_answered_at_ = n_; gqtor_caller_heard_ = false; gqtor_ans_rearm_at_ = gqtor_ans_undec_at_ = 0;
		// A caller that missed our ANSWER calls on, a call cycle apart, up to its first CALL plus tries x cycle (we
		// may have answered its first), then calls with P1. An undecoded burst keeps us waiting until its last CALL
		// could have been heard (one CALL frame and 2 s of slack for its hold), no longer.
		gqtor_ans_wait_until_ = n_ + samples(gq_ans_wait_s(gqtor_call_heard_id_ ? gqtor_call_heard_id_ : gq_call_rung()));
		log("[gqtor] direct GQTor link from " + remote_ + " up; listening at rung " + std::to_string(gqtor_mode_));
	}
	schedule(n_ + samples(0.1), EV_GQTOR_RX, 0, 0);
}

// A decoded block is a CALL/ANSWER frame by its CRC (XORed with kGqCallCrcXor): the scanner's memory ARQ accepts a
// combined decode only then (GQTOR_CALL_MEM). Runs on the decode worker (gqtor_rx_fr_).
std::function<bool(const std::vector<uint8_t> &, int)> P2Station::gq_callframe_valid()
{
	return [this](const std::vector<uint8_t> &info, int id) {
		const int nbytes = gqtor_rx_fr_.info_bits(id) / 8;
		if (nbytes < 16) return false;
		const std::vector<uint8_t> by = gq_bits_to_bytes(info);
		if (int(by.size()) < nbytes) return false;
		const uint16_t got = uint16_t((uint16_t(by[size_t(nbytes - 2)]) << 8) | by[size_t(nbytes - 1)]);
		return got == uint16_t(crc16_ccitt_reflected(by.data(), size_t(nbytes - 2)) ^ kGqCallCrcXor);
	};
}

void P2Station::gqtor_scan_start()
{
	if (gqtor_scan_ || !cfg_.allow_gqtor) return;
	if (gqtor_scan_dec_.valid()) gqtor_scan_dec_.wait();
	gqtor_scan_dec_ = {};
	gqtor_scan_ = true;
	gqtor_scan_fed_ = n_;
	gqtor_scan_looked_ = gqtor_scan_snap_end_ = n_;
	// GQTOR_CALL_MEM=1 (2026-12-13): the scanner's own tone-level memory ARQ, so a CALL (callee) or an ANSWER (caller)
	// that fails alone is decoded with the stored copies of it (they are the same frame: a CALL never changes, and
	// every ANSWER on a call carries the first one's advice). Fresh for each call or Listen.
	gqtor_scan_cm_.reset();
	if (gq_call_mem()) { gqtor_scan_cm_ = std::make_shared<signum::gqtor::ChaseMemory>(); gqtor_scan_cm_->tones = true; gqtor_scan_cm_->cap = 1024; }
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
		if (!fut_ready(gqtor_scan_dec_, gqtor_scan_dec_n_)) { schedule(n_ + samples(0.05), EV_GQTOR_RX, -20, 0); return; }
		const signum::gqtor::DecodedBurst br = gqtor_scan_dec_.get();
		gqtor_scan_dec_ = {};
		gqtor_scan_looked_ = std::max(gqtor_scan_looked_, gqtor_scan_snap_end_);
		if (gqtor_calling_ && SIGNUM_KNOB("GQTOR_RXDBG")) { int ok = 0; for (const auto &d : br.blocks) ok += d.ok; log("[gqtor] rxdbg: call scan decoded from " + std::to_string(double(gqtor_scan_base_) / cfg_.fs) + " s: blocks " + std::to_string(ok) + " id " + std::to_string(br.id) + " corr " + std::to_string(br.corr)); }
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
			gqtor_scan_base_ = from; gqtor_scan_snap_end_ = from + cnt;
			if (SIGNUM_KNOB("GQTOR_RXDBG")) log("[gqtor] rxdbg: call scan look from " + std::to_string(double(from) / cfg_.fs) + " s, " + std::to_string(double(cnt) / cfg_.fs) + " s of audio");
			std::vector<int> ids{gq_call_rung()};
			const std::vector<int> mine = signum::gqtor::supported_ids(cfg_.gqtor_max, cfg_.gqtor_min);
			for (int id : kGqAnsFast) if (std::find(mine.begin(), mine.end(), id) != mine.end()) ids.push_back(id);
			auto job = [this, ids, cm = gqtor_scan_cm_, from, snap = std::move(snap)]() {
				// GQTOR_TEST_SCAN_DELAY_MS=<ms>: each of the caller's looks for an ANSWER takes this much longer (a slow or busy CPU)
				{ static const int dly = [] { const char *e = SIGNUM_KNOB("GQTOR_TEST_SCAN_DELAY_MS"); return e ? std::atoi(e) : 0; }();
				  if (dly > 0) std::this_thread::sleep_for(std::chrono::milliseconds(dly)); }
				signum::gqtor::DecodedBurst r;
				std::vector<float> tmpl = gqtor_rx_fr_.chirp();
				double te = 0; for (float v : tmpl) te += double(v) * v;
				double best = 0; long off = -1;
				const long need_min = gqtor_rx_fr_.pre_n + gqtor_rx_fr_.frame_body(6);
				if (long(snap.size()) < need_min) return r;
				signum::gqtor::chirp_search(snap, tmpl, te, gqtor_rx_fr_.pre_n, long(snap.size()) - need_min, best, off);
				if ((best < signum::gqtor::chirp_gate() || off < 0) && gqtor_rx_fr_.pre_reps(gq_call_rung()) <= 1 && !gq_compact(gq_call_rung())) return r;   // a train, or an M-FSK call rung (found from its own sync): the full search below
				if (cm) cm->base = long(from);
				return cm ? signum::gqtor::find_decode_burst_auto(gqtor_rx_fr_, ids, snap, 1, gq_callframe_valid(), false, nullptr, cm.get())
				          : signum::gqtor::find_decode_burst_auto(gqtor_rx_fr_, ids, snap, 1);
			};
			if (pool_.size() > 0) { gqtor_scan_dec_n_ = n_; gqtor_scan_dec_ = pool_.submit(job).share(); }
			else {
				const auto br = job();
				gqtor_scan_looked_ = std::max(gqtor_scan_looked_, gqtor_scan_snap_end_);
				for (const auto &d : br.blocks) if (d.ok) { gqtor_scan_fed_ = std::max(gqtor_scan_fed_, from + br.consumed); if (gqtor_callframe_rx(gq_bits_to_bytes(d.info), d.snr_db, br.id ? br.id : gq_call_rung())) break; }
				if (!gqtor_scan_) return;
			}
		}
		schedule(n_ + samples(0.1), EV_GQTOR_RX, -20, 0);
		return;
	}
	const std::vector<int> sids = gq_scan_ids();
	int64_t need = 0; bool compact = false;
	for (int id : sids) { need = std::max<int64_t>(need, gqtor_rx_fr_.pre_len(id) + gqtor_rx_fr_.frame_body(id)); compact = compact || gq_compact(id); }
	if (n_ - gqtor_scan_fed_ > int64_t(kRing) - need) gqtor_scan_fed_ = n_ - (int64_t(kRing) - need);
	if (gqtor_scan_fed_ > n_) gqtor_scan_fed_ = n_;
	// Look once a burst plus half a second has come in; keep one burst-length of overlap so a burst that
	// straddles two looks is caught by the second.
	// An M-FSK call rung (~9 s a frame) is looked for every quarter frame, not every 0.5 s: each look searches the
	// whole snapshot for the frame's sync (Mfsk::acquire), and the overlap of one frame still catches every frame.
	const int64_t step = compact ? std::max<int64_t>(samples(0.5), need / 4) : samples(0.5);
	if (n_ - gqtor_scan_fed_ >= need + step) {
		const int64_t from = gqtor_scan_fed_, cnt = n_ - from;
		std::vector<float> snap(static_cast<size_t>(cnt));
		for (int64_t i = 0; i < cnt; i++) snap[size_t(i)] = raw_[size_t((from + i) & (kRing - 1))];
		gqtor_scan_fed_ = n_ - need;
		gqtor_scan_base_ = from; gqtor_scan_snap_end_ = from + cnt;
		// every CALL frame we accept (signum::gqtor::find_decode_burst_auto tries M-FSK frames from their own sync)
		auto job = [this, sids, cm = gqtor_scan_cm_, from, snap = std::move(snap)]() {
			// this look is the idle listener's (GQTOR_SCAN_GATE: its M-FSK candidates are ranked by presence first),
			// and its window's place in the stream (GQTOR_SCAN_GRID: the rows earlier looks computed are reused).
			// Braces, not parentheses: "ScanMark mark(long(from))" declares a function.
			const signum::gqtor::ScanMark mark{static_cast<long>(from)};
			if (cm) { cm->base = long(from); return signum::gqtor::find_decode_burst_auto(gqtor_rx_fr_, sids, snap, 1, gq_callframe_valid(), false, nullptr, cm.get()); }
			return sids.size() == 1 ? signum::gqtor::find_decode_burst(gqtor_rx_fr_, sids[0], snap, 1) : signum::gqtor::find_decode_burst_auto(gqtor_rx_fr_, sids, snap, 1); };
		if (pool_.size() > 0) { gqtor_scan_dec_n_ = n_; gqtor_scan_dec_ = pool_.submit(job).share(); }
		else {
			const auto br = job();
			gqtor_scan_looked_ = std::max(gqtor_scan_looked_, gqtor_scan_snap_end_);
			for (const auto &d : br.blocks) if (d.ok) { gqtor_scan_fed_ = std::max(gqtor_scan_fed_, from + br.consumed); if (gqtor_callframe_rx(gq_bits_to_bytes(d.info), d.snr_db, br.id ? br.id : gq_call_rung())) break; }
			if (!gqtor_scan_) return;
		}
	}
	schedule(n_ + samples(0.25), EV_GQTOR_RX, -20, 0);
}

}  // namespace fmodem
