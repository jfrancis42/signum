// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor-replay: decode the GQTor bursts in a station's audio recording (SIGNUM_REC_AUDIO, src/audio_rec.hpp:
// 2 channels at 9600 Hz, left = heard, right = sent) off the air, with the receiver's own code
// (find_decode_burst_auto), to find out why a burst the live receiver heard (its chirp) did not decode.
//
//   gqtor-replay FILE.wav [options]
//     --from S --to S       the stretch of the recording to look at (seconds)
//     --ids 3,4,5,...       candidate rungs, most likely first (default: the OFDM ladder 3,4,5,15,6,7,8,9,10,13,14 + the ack)
//     --pre S               audio kept in front of each chirp (default 0.3 s)
//     --len S               window length after the chirp (default: up to our next transmission, at most 10 s)
//     --at S                decode one window that starts at S (seconds) instead of scanning for chirps
//     --cut S               with --at: the window ends at S (seconds): what a look launched then saw
//     --live                replay the live receiver's burst capture (the window start, the floor, the burst-end
//                           test and the cap of P2Station::gqtor_rx_poll) and decode each window it would launch.
//                           A simulation: an approximation of the station (its candidate list is --ids, fixed; no
//                           M-FSK timed looks), and our transmissions (receiver muted) are the recorded ones.
//       --contrast          with --live: the burst-end test's band contrast (BurstContrast, GQTOR_BURST_CONTRAST)
//       --capinc            with --live: a capped look whose chirp came too late is kept (GQTOR_CAP_INCOMPLETE)
//       --hold S            with --live: the burst-end test must hold S seconds before a look (an alternative tried)
//     --mem                 keep the line and offset memories across bursts, as the station does
//     --phase N             the soft suppressor's grid moved N samples (blank_phase; a repeat look moved it in a 2026-12-11 A/B, not adopted)
//
// One line per burst or look: time, chirp correlation, the rung that decoded (or none), blocks decoded, median SNR,
// the offset the decoder corrected. GQTOR_BLKDBG=1 prints every block try (the decoder's own debug line);
// GQREPLAY_POLLS=1 every poll of --live (the power test, the contrast, the decision).
#include "modem/signum/gqtor_link.hpp"
#include "modem/signum/gqtor_compact.hpp"
#include "gqtor_modes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

using namespace signum::gqtor;
using signum::LineMemory;

static constexpr double kFs = 9600.0;

static bool read_wav(const char *path, std::vector<float> &rx, std::vector<float> &tx)
{
	FILE *f = std::fopen(path, "rb");
	if (!f) return false;
	std::vector<uint8_t> h(44);
	if (std::fread(h.data(), 1, 44, f) != 44) { std::fclose(f); return false; }
	std::vector<int16_t> buf(1 << 16);
	size_t n;
	while ((n = std::fread(buf.data(), 2, buf.size(), f)) > 0)
		for (size_t i = 0; i + 1 < n; i += 2) { rx.push_back(float(buf[i])); tx.push_back(float(buf[i + 1])); }
	std::fclose(f);
	return true;
}

static bool valid_frame(const std::vector<uint8_t> &info, int id, Framer &fr)
{
	const std::vector<uint8_t> by = fmodem::gq_unpack(id, info);
	const int nb = fmodem::gq_frame_bytes(id, fr.info_bits(id));
	if (nb < 10 || int(by.size()) < nb) return false;
	const uint16_t got = uint16_t((uint16_t(by[size_t(nb - 2)]) << 8) | by[size_t(nb - 1)]);
	return got == fmodem::crc16_ccitt_reflected(by.data(), size_t(nb - 2));
}

struct Opts {
	double from = 0, to = 1e9, pre = 0.3, len = 0, at = -1, cut = -1;
	std::vector<int> ids;
	bool live = false, mem = false, contrast = false, capinc = false;
	double hold = 0;   // --hold S: the burst-end test must hold this long before a look
	long phase = 0;    // --phase N
};

static std::string describe(const DecodedBurst &br)
{
	int ok = 0; std::vector<double> s;
	for (const auto &d : br.blocks) if (d.ok) { ok++; s.push_back(d.snr_db); }
	std::sort(s.begin(), s.end());
	char b[200];
	std::snprintf(b, sizeof b, "chirp %.2f id %2d blocks %2d snr %5.1f cfo %+6.1f rho %.2f lines %d blanked %ld consumed %.3f s",
	              br.corr, ok ? br.id : 0, ok, s.empty() ? -99.0 : s[(s.size() - 1) / 2], br.cfo, br.rho, br.lines, br.blanked, double(br.consumed) / kFs);
	return b;
}

static DecodedBurst decode(Framer &fr, const Opts &o, const std::vector<float> &w, LineMemory *lm, OffsetMemory *om)
{
	auto valid = [&fr](const std::vector<uint8_t> &info, int id) { return valid_frame(info, id, fr); };
	blank_phase() = o.phase;
	return find_decode_burst_auto(fr, o.ids, w, 12, valid, false, lm, nullptr, om);
}

// The live receiver's burst capture (P2Station::gqtor_rx_poll, defaults: GQTOR_ROBUST_CAP off, the floor
// allowed to rise, GQTOR_FLOOR_SKIP_MS 120), polled every 0.03 s; each launched window is decoded at once and its result
// "collected" after the time the decode took here. The receiver is muted (zeros) while we transmit.
static int live(Framer &fr, const Opts &o, const std::vector<float> &rx_in, const std::vector<std::pair<long, long>> &txs, LineMemory *lmp, OffsetMemory *omp)
{
	const long N = long(rx_in.size());
	std::vector<float> raw(rx_in);
	for (const auto &t : txs) for (long i = t.first; i < std::min(N, t.second); i++) raw[size_t(i)] = 0.0f;
	const std::vector<int> agreed = {19, 20, 21, 3, 4, 5, 15, 6, 7, 8, 9, 10, 13, 14, 16};
	long body = 0, maxbody = 0;
	for (int id : agreed) {
		const long b = fr.frame_body(id);
		if (b > 0 && (body == 0 || b < body)) body = b;
		if (!mf_number(id)) maxbody = std::max<long>(maxbody, fr.frame_body_max(id));
	}
	for (int id : agreed) { const int sid = id + kFskAckOff; if (is_fsk_ack(sid)) { const long b = fr.frame_body(sid); if (b > 0 && b < body) body = b; } }
	const long need = fr.pre_max() + body;
	const long capn = fr.pre_max() + std::max<long>(long(8.0 * kFs), maxbody) + maxbody;
	std::printf("# live: body %ld need %ld cap %ld (%.2f s)\n", body, need, capn, capn / kFs);
	auto pw = [&](long a, long b) { double e = 0; for (long i = a; i < b; i++) e += double(raw[size_t(i)]) * raw[size_t(i)]; return e; };
	long fed = long(o.from * kFs), tx_end = 0, floor_turn = -1, qat = fed;
	for (const auto &t : txs) if (t.second <= fed) tx_end = t.second;
	double floor = 0;
	std::deque<double> qch;
	long busy_until = 0;              // a decode in flight until here
	DecodedBurst pending; long pend_base = 0; bool have_pending = false;
	long first_done = -1, vetoes = 0, asserts = 0, pend_len = 0; bool pend_cap = false;
	BurstContrast bc;
	const long stop = std::min(N, long(o.to * kFs));
	for (long n = fed; n < stop; n += 288) {
		bool in_tx = false;
		for (const auto &t : txs) { if (n >= t.first && n < t.second) in_tx = true; if (t.second <= n) tx_end = std::max(tx_end, t.second); }
		if (have_pending && n >= busy_until) {
			have_pending = false; fed = pend_base + pending.consumed;
			if (o.capinc && pend_cap && pending.blocks.empty() && pending.chirp_at >= 0 && pend_len - (pending.chirp_at + fr.pre_n) < maxbody) {
				fed = pend_base + std::max(0L, pending.chirp_at - 1440); std::printf("  (capped look ends inside a burst: kept from %.3f)\n", fed / kFs);
			}
		}
		if (in_tx || have_pending) continue;
		if (fed > n) fed = n;
		{   // the per-turn floor
			const long q0 = tx_end + 1152, q1 = q0 + 960;
			if (tx_end > 0 && floor_turn != tx_end && n >= q1) {
				floor_turn = tx_end;
				std::vector<double> ce;
				for (long c = q0; c + 240 <= q1; c += 240) { int z = 0; for (long i = c; i < c + 240; i++) if (raw[size_t(i)] == 0.0f) z++; if (z < 24) ce.push_back(pw(c, c + 240) / 240.0); }
				if (ce.size() >= 2) { std::nth_element(ce.begin(), ce.begin() + long(ce.size() / 2), ce.end()); floor = ce[ce.size() / 2]; }
			}
		}
		{   // the quiet chunks of the last 6 s
			while (qat + 960 <= n) {
				int z = 0; for (long i = qat; i < qat + 960; i++) if (raw[size_t(i)] == 0.0f) z++;
				const bool rec = tx_end > 0 && qat + 960 > tx_end && qat < tx_end + 2880;
				if (z < 96 && !rec) { qch.push_back(pw(qat, qat + 960) / 960.0); if (qch.size() > 60) qch.pop_front(); }
				qat += 960;
			}
			if (qch.size() >= 10) {
				std::vector<double> v(qch.begin(), qch.end());
				const size_t k = v.size() / 5;
				std::nth_element(v.begin(), v.begin() + long(k), v.end());
				if (floor > 0 && v[k] < floor) floor = v[k];
				if (floor > 0 && v[k] > floor && v[k] < 3.0 * floor) floor = v[k];
			}
		}
		if (n - fed > need) {   // trim leading quiet
			const long chunk = std::max<long>(240, body / 4);
			double peak = 0;
			for (long c = fed; c + chunk <= n; c += chunk) peak = std::max(peak, pw(c, c + chunk));
			if (peak > 0) {
				long f = fed;
				while (f + chunk <= n - need) {
					const double e = pw(f, f + chunk);
					if (e - floor * chunk > std::max((peak - floor * chunk) / 16.0, 0.35 * floor * chunk)) break;
					f += chunk;
				}
				fed = std::max(fed, f - std::max<long>(chunk, 1440));
			}
		}
		const long avail = n - fed;
		bool done = false; double pall = 0, ptail = 0;
		if (avail >= need) {
			const long tail0 = std::max(fed, n - std::min<long>(body, 960));
			pall = pw(fed, n) / double(avail) - floor;
			ptail = pw(tail0, n) / double(n - tail0) - floor;
			done = pall > std::max(1e-9, 0.15 * floor) && ptail < 0.09 * pall;
			double dbv[3] = {0, 0, 0};
			const bool d0 = done;
			if (o.contrast) {
				const int st = bc.state([&raw](int64_t i) { return raw[size_t(i)]; }, fed, tail0, n, pend_base + pend_len, dbv);
				if (st > 0 && done) { done = false; vetoes++; }
				else if (st < 0 && !done && ptail < 0.09 * std::max(pall, 0.0)) { done = true; asserts++; }
			}
			static const bool pd = std::getenv("GQREPLAY_POLLS") != nullptr;
			if (pd) std::printf("  poll %.3f fed %.3f pall %.0f ptail %.0f energy-done %d contrast lo %.1f hi %.1f tail %.1f -> %d\n", n / kFs, fed / kFs, pall, ptail, int(d0), dbv[0], dbv[1], dbv[2], int(done));
		}
		if (!done) first_done = -1; else if (first_done < 0) first_done = n;
		if (done && n - first_done < long(o.hold * kFs)) done = false;
		const bool cap = avail >= capn;
		if (avail >= need && (done || cap)) {
			std::vector<float> w(raw.begin() + fed, raw.begin() + n);
			const auto t0 = std::chrono::steady_clock::now();
			const DecodedBurst br = decode(fr, o, w, lmp, omp);
			const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
			std::printf("look %9.3f-%9.3f %s floor %.0f pall %.0f ptail %.0f | %s | decode %.2f s\n", fed / kFs, n / kFs, done ? "tail" : "cap ",
			            std::sqrt(floor), pall, ptail, describe(br).c_str(), dt);
			std::fflush(stdout);
			pending = br; pend_base = fed; pend_len = n - fed; pend_cap = !done; have_pending = true; first_done = -1; busy_until = n + long(dt * kFs);
		}
	}
	std::printf("# contrast vetoes %ld, burst ends by contrast %ld\n", vetoes, asserts);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) { std::fprintf(stderr, "usage: gqtor-replay FILE.wav [--from S] [--to S] [--ids a,b] [--pre S] [--len S] [--at S [--cut S]] [--live] [--mem]\n"); return 2; }
	Opts o;
	for (int i = 2; i < argc; i++) {
		const std::string a = argv[i];
		auto num = [&] { return i + 1 < argc ? std::atof(argv[++i]) : 0.0; };
		if (a == "--from") o.from = num();
		else if (a == "--to") o.to = num();
		else if (a == "--pre") o.pre = num();
		else if (a == "--len") o.len = num();
		else if (a == "--at") o.at = num();
		else if (a == "--cut") o.cut = num();
		else if (a == "--live") o.live = true;
		else if (a == "--mem") o.mem = true;
		else if (a == "--hold") o.hold = num();
		else if (a == "--phase") o.phase = long(num());
		else if (a == "--contrast") o.contrast = true;
		else if (a == "--capinc") o.capinc = true;
		else if (a == "--ids" && i + 1 < argc) { o.ids.clear(); for (char *p = std::strtok(argv[++i], ","); p; p = std::strtok(nullptr, ",")) o.ids.push_back(std::atoi(p)); }
	}
	if (o.ids.empty()) o.ids = {3, 4, 5, 15, 6, 7, 8, 9, 10, 13, 14, kAckId};
	std::vector<float> rx, tx;
	if (!read_wav(argv[1], rx, tx)) { std::fprintf(stderr, "cannot read %s\n", argv[1]); return 1; }
	const long N = long(rx.size());
	Framer fr;
	for (int id : o.ids) std::printf("# id %d: block %d samples (%.3f s), dense %d\n", id, fr.frame_body(id), fr.frame_body(id) / kFs, fr.frame_body(id, Codec::kDenseP));
	LineMemory lm; OffsetMemory om;
	LineMemory *lmp = o.mem ? &lm : nullptr; OffsetMemory *omp = o.mem ? &om : nullptr;
	// our transmissions (right channel): [start, end) sample ranges
	std::vector<std::pair<long, long>> txs;
	{
		bool on = false; long a = 0, quiet = 0;
		for (long i = 0; i < N; i++) {
			const bool loud = std::fabs(tx[size_t(i)]) > 50;
			if (loud) { if (!on) { on = true; a = i; } quiet = 0; }
			else if (on && ++quiet > 480) { on = false; txs.push_back({a, i - quiet}); }
		}
		if (on) txs.push_back({a, N});
	}
	auto next_tx = [&](long i) { for (const auto &t : txs) if (t.first > i) return t.first; return N; };
	if (o.at >= 0) {
		const long a = long(o.at * kFs);
		const long b = o.cut > 0 ? long(o.cut * kFs) : std::min(N, std::min(next_tx(a), a + long(10 * kFs)));
		std::vector<float> w(rx.begin() + a, rx.begin() + std::min(N, b));
		const DecodedBurst br = decode(fr, o, w, lmp, omp);
		std::printf("window %.3f-%.3f: %s\n", a / kFs, b / kFs, describe(br).c_str());
		return 0;
	}
	if (o.live) return live(fr, o, rx, txs, lmp, omp);
	// scan: every chirp outside our transmissions
	const std::vector<float> tmpl = fr.chirp();
	double te = 0; for (float v : tmpl) te += double(v) * v;
	long pos = long(o.from * kFs);
	const long stop = std::min(N, long(o.to * kFs));
	while (pos + fr.pre_n * 2 < stop) {
		const long seg_end = std::min(stop, std::min(next_tx(pos), pos + long(20 * kFs)));
		bool in_tx = false; for (const auto &t : txs) if (pos >= t.first && pos < t.second + 2400) { pos = t.second + 2400; in_tx = true; break; }
		if (in_tx) continue;
		if (seg_end - pos < 2 * fr.pre_n) { pos = seg_end + 1; continue; }
		std::vector<float> seg(rx.begin() + pos, rx.begin() + seg_end);
		double best = 0; long off = -1;
		chirp_search(seg, tmpl, te, fr.pre_n, long(seg.size()) - fr.pre_n, best, off);
		if (best < chirp_min() || off < 0) { pos = seg_end; continue; }
		const long c = pos + off;
		const long a = std::max(0L, c - long(o.pre * kFs));
		const long b = o.len > 0 ? std::min(N, c + long(o.len * kFs)) : std::min(next_tx(c), c + long(10 * kFs));
		std::vector<float> w(rx.begin() + a, rx.begin() + b);
		const DecodedBurst br = decode(fr, o, w, lmp, omp);
		// the burst's end, by level: the first 0.1 s after the chirp whose power falls to the noise before the chirp
		std::printf("burst chirp@%9.3f window %.3f-%.3f: %s\n", c / kFs, a / kFs, b / kFs, describe(br).c_str());
		std::fflush(stdout);
		pos = br.blocks.empty() ? c + fr.pre_n : a + br.consumed;
	}
	return 0;
}
