// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_link.hpp: the GQTor on-air framing + stream sync layer that sits between the rung-aware codec
// (gqtor_codec.hpp, aligned-window encode/decode) and the station's audio stream. The codec has no sync of
// its own, so this adds:
//   * a linear-chirp PREAMBLE in front of each frame (robustly detectable, gives sample timing), and
//   * a streaming receiver that correlates the incoming audio for the preamble, then decodes the frame that
//     follows it with the codec.
// Frames are a FIXED size per mode-id (the full info-bit capacity of that rung's code), so the receiver knows
// the frame length once the mode is negotiated. Self-contained and standalone-testable; the station wiring
// (tx_push on TX, feeding the raw_ ring on RX) is thin on top of this. No OS calls.
#pragma once
#include "knobs.hpp"
#include <array>
#include <deque>
#include <map>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <functional>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "gqtor_codec.hpp"
#include "impulse_blank.hpp"
#include "cw_notch.hpp"
#include "gqtor_fastdsp.hpp"
#include "crc16.hpp"
#include <atomic>
#include <thread>
#include <mutex>

namespace signum::gqtor {

class Framer {
public:
	double fs = 9600.0;
	int pre_n = 960;              // 100 ms preamble
	double f0 = 500.0, f1 = 2500.0;
	Codec codec;

	// The chirp's amplitude. It was the frame's RMS (x sqrt 2): a constant-envelope chirp at the RMS of a frame
	// whose peak is several dB higher wastes that headroom, and the chirp is what finds a burst. Since 2026-12-07
	// (S/N) the chirp goes at the frame's peak: SL3's bursts are found ~3 dB deeper (50 % at 5.5 dB of noise over
	// the peak, was 2.5), SL5's chirp is no longer its limit (found 30/30 at 4 dB over, was 1/30), and links at
	// +-100 Hz / 50 ppm are unchanged. Transmit side only: the receiver's correlation is normalised, so it reads
	// either.
	// GQTOR_TXLVL (2026-12-24, on; 0 = the chirp at the frame's single highest sample): "the frame's peak" is the
	// level scale_to_peak sends at the transmitter's peak, the 99.9th percentile of |sample| over 0.9, and the few
	// frame samples above it are limited to it here. With the chirp at the single highest sample, that one sample set
	// the level of the whole burst again (the chirp is 1-2 % of a burst, so it WAS the 99.9th percentile): the average
	// power of the data moved with the luck of its highest peak, SL11 on a clean 26 dB channel 11.45 to 12.76 dB under
	// the peak from burst to burst, the receiver's S/N with it (15.6 to 16.9 dB), and the bursts at the low end lost
	// blocks (13 of 20) where the others lost none. A frame whose peaks are flat (M-FSK, the heavily clipped rungs:
	// highest sample under the percentile / 0.9) is sent exactly as before.
	static bool txlvl() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_TXLVL"); return !e || std::atoi(e) != 0; }(); return v; }
	static float chirp_amp(std::vector<float> &frame, double /*frms*/)
	{
		float m = 0; for (float v : frame) m = std::max(m, std::fabs(v));
		if (!txlvl() || frame.size() < 1000) return m;
		std::vector<float> a(frame.size()); for (size_t i = 0; i < frame.size(); i++) a[i] = std::fabs(frame[i]);
		const size_t k = size_t(0.999 * double(a.size()));
		std::nth_element(a.begin(), a.begin() + long(k), a.end());
		const float ref = a[k] / 0.9f;
		if (ref <= 0 || ref >= m) return m;
		for (float &v : frame) v = std::max(-ref, std::min(ref, v));
		return ref;
	}

	// A TRAIN of R chirps in front of a burst is found by summing the R correlations (noncoherently: no phase kept
	// across chirps, so an offset or fading costs nothing). It was made for the old OFDM SL1-SL4 floor (retired
	// 2026-12-10); only the M-FSK comparison below still uses it.
	// The M-FSK floor rungs do not need the chirp: the receiver finds a block from its own sync symbols
	// (fsk_decode_burst), which beat a 4-chirp train by ~1 dB at the slowest rung and do not lose it to a 100 Hz
	// offset (idea-5 results). One chirp stays in front (the receiver's burst capture and line memory use it);
	// GQTOR_FLOOR_TRAIN=R sends a train of R for comparison.
	static int floor_train() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_FLOOR_TRAIN"); return e ? std::max(1, std::atoi(e)) : 1; }(); return v; }
	int pre_reps(int id) const { const ModeDef *m = mode(id); return !m ? 1 : is_fsk(*m) ? floor_train() : 1; }   // the MF rungs (GQTOR_FLOOR_TRAIN)
	long pre_len(int id) const { return long(pre_n) * pre_reps(id); }
	long pre_max() const { return long(pre_n) * (mfsk_on() ? floor_train() : 1); }   // the longest preamble any rung may have (link timers)

	// the linear-chirp preamble (unit amplitude)
	std::vector<float> chirp() const
	{
		std::vector<float> c(size_t(pre_n), 0.0f);
		const double T = double(pre_n) / fs, k = (f1 - f0) / T;
		for (int i = 0; i < pre_n; i++) { const double t = double(i) / fs; c[size_t(i)] = float(std::cos(2 * M_PI * (f0 * t + 0.5 * k * t * t))); }
		return c;
	}

	// a transmit waveform: [chirp (scaled to the frame's RMS)] + [codec frame]
	std::vector<float> make_tx(int id, const std::vector<uint8_t> &info)
	{
		std::vector<float> frame = codec.encode(id, info);
		if (frame.empty()) return {};
		double p = 0; for (float v : frame) p += double(v) * v;
		const double frms = std::sqrt(p / double(frame.size()));
		std::vector<float> c = chirp();
		const float a = chirp_amp(frame, frms);                  // the chirp at the frame's peak
		for (float &v : c) v *= a;
		std::vector<float> out;
		out.reserve(c.size() + frame.size());
		out.insert(out.end(), c.begin(), c.end());
		out.insert(out.end(), frame.begin(), frame.end());
		return out;
	}

	// a transmit waveform carrying MANY blocks behind ONE chirp: [chirp] + [block0][block1]... Amortises the
	// 100 ms preamble across the burst (the high-rung throughput win). One info vector per block.
	std::vector<float> make_tx_multi(int id, const std::vector<std::vector<uint8_t>> &infos, int pilotP = 0)
	{
		if (infos.empty()) return {};
		std::vector<float> body;
		const size_t cut = size_t(frame_body(id, pilotP) - pitch(id, pilotP));   // GQTOR_SHPILOT: the trailing pilot row is the next block's lead row
		for (size_t bi = 0; bi < infos.size(); bi++) {
			std::vector<float> f = codec.encode(id, infos[bi], pilotP);
			if (f.empty()) return {};
			if (bi + 1 < infos.size() && cut > 0 && f.size() > cut) f.resize(f.size() - cut);
			body.insert(body.end(), f.begin(), f.end());
		}
		double p = 0; for (float v : body) p += double(v) * v;
		const double frms = std::sqrt(p / double(body.size()));
		std::vector<float> c = chirp();
		const float a = chirp_amp(body, frms);
		for (float &v : c) v *= a;
		std::vector<float> out;
		const int R = pre_reps(id);
		out.reserve(c.size() * size_t(R) + body.size());
		for (int r = 0; r < R; r++) out.insert(out.end(), c.begin(), c.end());
		out.insert(out.end(), body.begin(), body.end());
		return out;
	}

	// number of samples in a frame (chirp + codec body) for a mode-id
	// A block's length in samples (Codec::block_len: from the layout, no encoding). Memoised: the receiver asks
	// for every agreed rung on every poll (per-burst detection). It used to modulate a whole dummy block, which
	// uncached took a full core (2026-12-05) and, the first time, stalled the audio thread 300 ms (2026-12-06).
	// pilotP: 0 = the rung's own pilot spacing, Codec::kDenseP = the dense one (a longer block); | Codec::kLongCP: the
	// long cyclic prefix (GQTOR_LONGCP).
	int frame_body(int id, int pilotP = 0)
	{
		const int slot = id * 4 + (Codec::spacing_part(pilotP) > 0 ? 1 : 0) + (Codec::is_long_cp(pilotP) ? 2 : 0);
		if (id >= 0 && slot < int(body_cache_.size()) && body_cache_[size_t(slot)] >= 0) return body_cache_[size_t(slot)];
		const int n = codec.block_len(id, pilotP);
		if (id >= 0 && slot < int(body_cache_.size())) body_cache_[size_t(slot)] = n;
		return n;
	}
	// the longest a block of this rung can be (dense pilots, and the long prefix when GQTOR_LONGCP is on): for sizing
	// receive windows
	int frame_body_max(int id) { return std::max(frame_body(id), frame_body(id, Codec::kDenseP | (long_cp_on() ? Codec::kLongCP : 0))); }
	// From one block's start to the next block's in a burst. An OFDM block's window (frame_body) ends with its trailing
	// pilot row, which with GQTOR_SHPILOT (Phy::shp_on) is the next block's lead pilot row: the blocks are one row
	// closer than they are long. An M-FSK block, or without the switch: the block's length.
	int pitch(int id, int pilotP = 0)
	{
		const int b = frame_body(id, pilotP);
		const ModeDef *m = mode(id);
		if (!::gqtor::Phy::shp_on() || !m || is_fsk(*m)) return b;
		const int row = Codec::cp_of(pilotP) + ::gqtor::Phy::kBody;
		return b >= 3 * row ? b - row : b;
	}
	// the samples of a burst's nb blocks behind its chirp(s)
	long burst_body(int id, int nb, int pilotP = 0) { return nb <= 0 ? 0 : long(nb - 1) * pitch(id, pilotP) + frame_body(id, pilotP); }
	std::array<int, 256> body_cache_ = [] { std::array<int, 256> a{}; a.fill(-1); return a; }();
	int info_bits(int id) { return codec.info_bits(id); }
};

// Streaming receiver: feed it audio; it finds the chirp by normalized correlation and decodes the frame after.
class StreamRx {
public:
	explicit StreamRx(int mode_id) : id_(mode_id) {}

	void set_mode(int id) { id_ = id; body_ = fr_.frame_body(id); }
	int mode() const { return id_; }

	struct Got { bool ok = false; std::vector<uint8_t> info; long at = 0; };

	// append samples; return the next decoded frame if one completes (call repeatedly to drain).
	Got feed(const float *x, long n)
	{
		buf_.insert(buf_.end(), x, x + n);
		return poll();
	}
	Got poll()
	{
		if (body_ == 0) body_ = fr_.frame_body(id_);
		const long pre = fr_.pre_n, need = pre + body_;
		if (long(buf_.size()) < need) return {};
		// search the chirp start over the region where a full frame still fits
		if (tmpl_.empty()) tmpl_ = fr_.chirp();
		const std::vector<float> &tmpl = tmpl_;
		double te = 0; for (float v : tmpl) te += double(v) * v;
		const long last = long(buf_.size()) - need;
		double best = 0; long bestoff = -1;
		for (long off = 0; off <= last; off++) {
			double dot = 0, be = 0;
			for (long i = 0; i < pre; i++) { const double b = double(buf_[size_t(off + i)]); dot += b * double(tmpl[size_t(i)]); be += b * b; }
			const double nc = (be > 0) ? std::fabs(dot) / std::sqrt(be * te) : 0.0;
			if (nc > best) { best = nc; bestoff = off; }
		}
		if (best < kThresh || bestoff < 0) {
			// no preamble yet; keep a trailing window (a frame might still be arriving), drop the rest
			if (long(buf_.size()) > need + pre) buf_.erase(buf_.begin(), buf_.end() - (need + pre));
			return {};
		}
		const long fstart = bestoff + pre;
		std::vector<float> win(buf_.begin() + fstart, buf_.begin() + fstart + body_);
		auto o = fr_.codec.decode(id_, std::move(win));
		Got g; g.ok = o.ok; g.info = o.info; g.at = bestoff;
		buf_.erase(buf_.begin(), buf_.begin() + (fstart + body_));   // consume through this frame
		return g;
	}

	void reset() { buf_.clear(); }

private:
	static constexpr double kThresh = 0.35;      // normalized-correlation detection threshold
	Framer fr_;
	int id_ = 1, body_ = 0;
	std::vector<float> buf_, tmpl_;
};

// Find the chirp: the offset in [0, last] of the best normalized correlation with `tmpl` (pre samples, energy
// te). Two shortcuts keep this from correlating at every sample of a multi-second snapshot (it cost 330-480 ms
// per burst on the link, 2026-12-05, most of the turnaround): offsets whose window is near-silent are skipped
// (window energy from a prefix sum, no dot product), and the search stops one chirp-length past the first peak
// over the detection threshold — a burst's chirp is at its front, and noise alone scores ~0.03, so the first
// peak over 0.35 is the chirp; its best alignment lies within the next chirp-length.
// The chirp detection bar (normalized correlation). Noise alone peaks near 0.15 over a burst's worth of offsets
// (1/sqrt(960) per offset, ~4.5 sigma at the maximum); the chirp itself reads ~sqrt(S/(S+N)) in the buffer's band,
// 0.31 at -7 dB S/N in 3 kHz. GQTOR_CHIRP_MIN overrides (2026-12-06: being measured).
inline double chirp_min() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_CHIRP_MIN"); return e ? std::atof(e) : 0.35; }(); return v; }

inline void chirp_search(const std::vector<float> &buf, const std::vector<float> &tmpl, double te, long pre, long last,
                         double &best, long &bestoff, double thresh = -1)
{
	best = 0; bestoff = -1;
	if (thresh < 0) thresh = chirp_min();
	if (last < 0) return;
	std::vector<double> cum(buf.size() + 1, 0.0);
	for (size_t i = 0; i < buf.size(); i++) cum[i + 1] = cum[i] + double(buf[i]) * double(buf[i]);
	double emax = 0;
	for (long off = 0; off <= last; off += pre / 4 > 0 ? pre / 4 : 1) emax = std::max(emax, cum[size_t(off + pre)] - cum[size_t(off)]);
	const double efloor = emax * 1e-4;              // 40 dB below the loudest window: silence or the far noise floor
	if (fastdsp_on() && last + 1 >= 2 * pre) {      // the same scan, with each block's dot products by FFT (gqtor_fastdsp.hpp)
		thread_local std::unique_ptr<XcorrPlan> plan; thread_local std::vector<float> plan_t; thread_local long plan_pre = 0;
		if (!plan || plan_pre != pre || plan_t != tmpl) { plan = std::make_unique<XcorrPlan>(tmpl, pre); plan_t = tmpl; plan_pre = pre; }
		thread_local std::vector<cdd> work; thread_local std::vector<double> dots;
		for (long o0 = 0; o0 <= last; o0 += plan->step()) {
			const long cnt = std::min(plan->block(buf, o0, work, dots), last - o0 + 1);
			for (long j = 0; j < cnt; j++) {
				const long off = o0 + j;
				const double be = cum[size_t(off + pre)] - cum[size_t(off)];
				if (be <= efloor) continue;
				const double nc = std::fabs(dots[size_t(j)]) / std::sqrt(be * te);
				if (nc > best) { best = nc; bestoff = off; }
				if (best >= thresh && off > bestoff + pre) return;
			}
		}
		return;
	}
	for (long off = 0; off <= last; off++) {
		const double be = cum[size_t(off + pre)] - cum[size_t(off)];
		if (be <= efloor) continue;
		double dot = 0;
		for (long i = 0; i < pre; i++) dot += double(buf[size_t(off + i)]) * double(tmpl[size_t(i)]);
		const double nc = std::fabs(dot) / std::sqrt(be * te);
		if (nc > best) { best = nc; bestoff = off; }
		if (best >= thresh && off > bestoff + pre) break;
	}
}

// The train search (Framer::pre_reps > 1): the sum of R chirps' |correlation|, normalised so a clean train reads 1.
// Noise alone reads ~0.03 with a spread that shrinks as 1/sqrt(R), so the bar is lower than one chirp's.
inline double train_min() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_TRAIN_MIN"); return e ? std::atof(e) : 0.12; }(); return v; }
inline void chirp_search_train(const std::vector<float> &buf, const std::vector<float> &tmpl, double te, long pre, int R, long last,
                               double &best, long &bestoff)
{
	best = 0; bestoff = -1;
	if (last < 0) return;
	std::vector<double> cum(buf.size() + 1, 0.0);
	for (size_t i = 0; i < buf.size(); i++) cum[i + 1] = cum[i] + double(buf[i]) * double(buf[i]);
	// each chirp-length window's correlation once, then the train sums R of them pre apart
	const long nwin = last + long(R) * pre - pre + 1;
	if (nwin <= 0 || nwin + pre > long(buf.size()) + 1) return;
	std::vector<double> d(size_t(nwin), 0.0);
	for (long off = 0; off < nwin; off++) {
		double dot = 0;
		for (long i = 0; i < pre; i++) dot += double(buf[size_t(off + i)]) * double(tmpl[size_t(i)]);
		d[size_t(off)] = std::fabs(dot);
	}
	for (long off = 0; off <= last; off++) {
		double sd = 0;
		for (int r = 0; r < R; r++) sd += d[size_t(off + long(r) * pre)];
		const double be = cum[size_t(off + long(R) * pre)] - cum[size_t(off)];
		if (be <= 0) continue;
		const double nc = sd / std::sqrt(be * te * double(R));
		if (nc > best) { best = nc; bestoff = off; }
	}
}

// Top-K chirp candidates (2026-12-07, GQTOR_TOPK=K, default 0 = off; Mercury's "a false sync is survivable":
// a CRC failure releases the anchor and the search resumes). A burst whose best chirp correlation is under
// chirp_min() is not thrown away: the K best correlation peaks at least a half chirp apart (all >= GQTOR_TOPK_MIN,
// default 0.15) are each tried as the burst start, the decoder's own checks (LDPC syndrome + the frame CRC the
// station passes as `valid`) being the judge. The cost is up to K extra decodes per sub-threshold burst.
inline int chirp_topk_n() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_TOPK"); return e ? std::max(0, std::atoi(e)) : 0; }(); return v; }
inline double chirp_topk_min() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_TOPK_MIN"); return e ? std::atof(e) : 0.15; }(); return v; }
// the lowest correlation the chirp search may report a find at: chirp_min() normally, the top-K floor with top-K on
inline double chirp_gate() { return chirp_topk_n() > 0 ? std::min(chirp_min(), chirp_topk_min()) : chirp_min(); }
inline long &chirp_forced_off() { static thread_local long v = -1; return v; }   // top-K retry in progress: the offset to take as the chirp
inline std::vector<long> chirp_topk(const std::vector<float> &buf, const std::vector<float> &tmpl, double te, long pre, long last, int K, double minc)
{
	std::vector<long> out;
	if (last < 0 || K <= 0) return out;
	std::vector<double> cum(buf.size() + 1, 0.0), nc(size_t(last + 1), 0.0);
	for (size_t i = 0; i < buf.size(); i++) cum[i + 1] = cum[i] + double(buf[i]) * double(buf[i]);
	double emax = 0;
	for (long off = 0; off <= last; off += pre / 4 > 0 ? pre / 4 : 1) emax = std::max(emax, cum[size_t(off + pre)] - cum[size_t(off)]);
	const double efloor = emax * 1e-4;
	for (long off = 0; off <= last; off++) {
		const double be = cum[size_t(off + pre)] - cum[size_t(off)];
		if (be <= efloor) continue;
		double dot = 0;
		for (long i = 0; i < pre; i++) dot += double(buf[size_t(off + i)]) * double(tmpl[size_t(i)]);
		nc[size_t(off)] = std::fabs(dot) / std::sqrt(be * te);
	}
	const long sep = pre / 2;
	for (int k = 0; k < K; k++) {
		long bo = -1; double bv = minc;
		for (long off = 0; off <= last; off++) {
			if (nc[size_t(off)] <= bv) continue;
			bool ok = true; for (long o : out) if (std::labs(o - off) < sep) { ok = false; break; }
			if (ok) { bv = nc[size_t(off)]; bo = off; }
		}
		if (bo < 0) break;
		out.push_back(bo);
	}
	return out;
}

// Stateless decode of a buffer: find the chirp by normalized correlation and decode the frame after it.
// Returned `consumed` is how many leading samples the caller may drop (through the frame on success, or
// enough to keep only a frame-sized tail on failure). Safe to run on a worker thread with its OWN Framer.
struct Decoded { bool ok = false; std::vector<uint8_t> info; long consumed = 0; double corr = 0; double snr_db = -99; double snr_rob = -99;  int idx = -1; };   // idx: the block's place in its burst (0 = first after the chirp)
// Front-end mitigation before GQTor demod: blank impulsive QRN (time domain) and notch steady narrowband
// QRM / PLC combs (frequency domain). Both conservative and in-place on a COPY (the caller's buffer is const).
// Realistic HF is non-Gaussian — impulses and carriers wreck the LDPC's Gaussian-LLR assumption — so without
// this a rung that decodes to -6 dB in AWGN fails at +26 dB under a powerline comb (atmos finding,
// 2026-12-03). GQTOR_NO_MITIGATE disables it for A/B comparison. Fading needs channel estimation, not this.
inline std::vector<float> rx_mitigate(const std::vector<float> &in)
{
	// Opt-in (GQTOR_MITIGATE): a single-burst sweep through atmos showed only noise-level benefit on
	// the interference presets and the notch costs an FFT per decode (matters on the Pi), so it is OFF by
	// default pending whole-burst / on-air A/B. The dominant realistic killer is fading, not QRM, and that
	// needs channel estimation (denser pilots), not this.
	static const bool on = SIGNUM_KNOB("GQTOR_MITIGATE") != nullptr;
	if (!on || in.empty()) return in;
	std::vector<float> x = in;
	blank_impulses(x.data(), long(x.size()));
	blank_cw(x.data(), long(x.size()));
	return x;
}

// The soft suppressor's grid phase for this decode (2026-12-11; tools/gqtor-replay --phase sets it; set per decode, on
// the decoding thread). soften_impulses fits each 2048-sample stretch on its own and leaves alone a stretch holding a
// step in power (the quiet before a burst, then the chirp; the chirp, louder than the OFDM after it, is a step too),
// so where its grid, counted from the start of the look's window, fell on a burst decided whether the chirp and the
// first block were cleaned at all, and the offset estimate's static weights (cfo_fix) moved with it. Under heavy
// static that alone decided whether a burst decoded: one burst of the simulator's nvis 25 dB (seed 101) decoded from
// 93 of 135 window starts 10 ms apart, not from the other 42. The live receiver looks again at a burst it has not
// decoded from the same window start, so the grid fell the same way at every look and the burst was lost; a look
// again now moves the grid (the station picks the phase), so it does not repeat the same failure. 0: the plain grid.
inline long &blank_phase() { static thread_local long v = 0; return v; }
inline long soften_phased(float *x, long n, long seg = 2048, int iters = 12, float *gout = nullptr)
{
	const long ph = seg > 0 ? blank_phase() % seg : 0;
	if (ph <= 0 || ph >= n) return soften_impulses(x, n, seg, iters, gout);
	return soften_impulses(x, ph, seg, iters, gout) + soften_impulses(x + ph, n - ph, seg, iters, gout ? gout + ph : nullptr);
}

// Frequency offset between the two radios (2026-12-05). Every GQTor row is cyclic — each carrier sits on a
// multiple of 100 Hz and runs on, so a row's last 96 samples repeat its first 24 (the prefix) — and an offset of
// f Hz turns the analytic signal by 2 pi f 96/fs between the two copies. So the correlation of each prefix with its
// copy, summed over every row of the burst, reads f unambiguously within +-50 Hz (half the carrier spacing); it is
// searched over +-40 samples of timing, since under an offset the chirp locks early or late (0.05 ms per Hz). The
// burst is then turned back on the analytic signal. Without this GQTor lost a third of its speed at 2 Hz and
// nearly everything from 5 Hz (the simulator, --freq-offset); two real rigs commonly differ by 5-50 Hz.
// Returns the offset removed (0: none found, or under 0.5 Hz, and buf is untouched).
// GQTOR_CFO_RX (2026-12-17): the offset is not taken out of the audio; the OFDM decoder demodulates at the offset
// instead (Phy::rx_foff), and only the chirp search reads a turned copy. Turning the audio (its analytic signal) turns
// each static crash's Hilbert transform, a 1/t tail, into the samples around it: a crash of one sample becomes a smear
// over the row, which the decoder's static detection (soften_impulses, GQTOR_LSQ) cannot find. Under the simulator's
// NVIS static at 20 dB PEP (SL8, burst decoder) a true offset of 2 Hz took the blocks decoded from 52 % to 8 %, and
// even with no offset the estimate's own error (0.7-1.9 Hz under static) lost whole bursts. Also: under static the
// whole-carrier step is judged on the spectrum of the audio with the static suppressed (a crash is white, and its power
// flattened the band edges the step reads: one burst in six was turned 100 Hz wrong there).
inline bool cfo_rx() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_CFO_RX"); return e ? std::atoi(e) != 0 : true; }(); return v; }
// demod_at (GQTOR_CFO_RX): set true when the offset returned was left in buf, for the decoder to demodulate at (only
// under static: without it turning the audio costs nothing, and demodulating off the 100 Hz grid leaves a small image
// of each carrier in the others, up to ~-25 dB at 25 Hz).
// cp_hint (GQTOR_LONGCP): which cyclic prefix the burst's rows have, from the same prefix correlation read at both row
// lengths (a row of the other length lines up with its copy in only a row or two of the burst): +1 the long one, -1 the
// normal one, 2 a burst but neither clearly better, 0 no burst found. Only read while GQTOR_LONGCP is on.
inline double cfo_fix(Framer &fr, std::vector<float> &buf, bool *demod_at = nullptr, int *cp_hint = nullptr)
{
	if (demod_at) *demod_at = false;
	if (cp_hint) *cp_hint = 0;
	const long n = long(buf.size());
	if (n < fr.pre_n + 4 * ::gqtor::Phy::kStride) return 0;
	std::vector<float> tmpl = fr.chirp();
	double te = 0; for (float v : tmpl) te += double(v) * v;
	double best = 0; long off = -1;
	// a lower bar than the decoder's 0.35: under an offset the chirp correlates more weakly, and a false find
	// costs nothing (the prefixes then do not correlate, below)
	chirp_search(buf, tmpl, te, fr.pre_n, n - fr.pre_n - 4 * ::gqtor::Phy::kStride, best, off, 0.25);
	if (best < 0.25 || off < 0) return 0;
	int nf = 1; while (nf < n) nf <<= 1;
	std::vector<std::complex<double>> Z(static_cast<size_t>(nf), std::complex<double>(0.0, 0.0));
	for (long i = 0; i < n; i++) Z[size_t(i)] = std::complex<double>(double(buf[size_t(i)]), 0.0);
	cwdetail::fft(Z.data(), nf, -1);
	std::vector<double> psd(static_cast<size_t>(nf / 2), 0.0);   // the buffer's spectrum, for the whole-carrier step below
	for (int i = 0; i < nf / 2; i++) psd[size_t(i)] = std::norm(Z[size_t(i)]);
	for (int i = 1; i < nf / 2; i++) Z[size_t(i)] *= 2.0;
	for (int i = nf / 2 + 1; i < nf; i++) Z[size_t(i)] = 0.0;
	cwdetail::fft(Z.data(), nf, +1);
	for (auto &v : Z) v /= double(nf);                       // Z[0..n): the analytic signal
	const int B = ::gqtor::Phy::kBody;
	const long start = off + fr.pre_n;
	// Static (2026-12-06): crash samples dominate the prefix products and the phase read was then nearly random
	// (0 Hz read as -0.6 to -3.4 Hz under the simulator's close-lightning static, and every SL8 block of those bursts
	// failed; with the estimate off they all decoded). Each product is weighted by both samples' chance of being
	// free of static, from the same two-Gaussian fit the decoder's suppressor uses.
	std::vector<float> cw;
	{
		std::vector<float> tmp = buf;
		cw.assign(size_t(n), 1.0f);
		if (soften_phased(tmp.data(), n, 2048, 12, cw.data()) == 0) cw.clear();
		// GQTOR_CFO_RX: under static the whole-carrier step reads the spectrum of the audio with the static suppressed
		if (cfo_rx() && !cw.empty()) {
			std::vector<std::complex<double>> T(static_cast<size_t>(nf), std::complex<double>(0.0, 0.0));
			for (long i = 0; i < n; i++) T[size_t(i)] = std::complex<double>(double(tmp[size_t(i)]), 0.0);
			cwdetail::fft(T.data(), nf, -1);
			for (int i = 0; i < nf / 2; i++) psd[size_t(i)] = std::norm(T[size_t(i)]);
		}
	}
	struct Scan { std::complex<double> g = 0.0; double m = -1, a = 1; long n = 0; bool ok = false; };
	// The products of each sample with its copy B later depend only on the sample, not on the row length or the timing
	// tried, so they are summed once (running sums) and a row's prefix is the difference of two sums: the same totals
	// as summing every product for every (timing, row), ~C times less work (2026-12-17).
	const long t0 = std::max(0L, start - 80);
	std::vector<std::complex<double>> cg(1, 0.0); std::vector<double> ca(1, 0.0);
	if (n - B > t0) {
		cg.reserve(size_t(n - B - t0 + 1)); ca.reserve(size_t(n - B - t0 + 1));
		for (long t = t0; t < n - B; t++) {
			const double wi = cw.empty() ? 1.0 : double(cw[size_t(t + B)]) * double(cw[size_t(t)]);
			cg.push_back(cg.back() + wi * Z[size_t(t + B)] * std::conj(Z[size_t(t)]));
			ca.push_back(ca.back() + wi * std::abs(Z[size_t(t + B)]) * std::abs(Z[size_t(t)]));
		}
	}
	auto scan = [&](int C) {
		const int S = C + B;
		Scan o;
		const long rows = std::min<long>((n - start - 48 - S) / S, long(4.0 * fr.fs / S));   // up to 4 s of rows
		if (rows < 4) return o;
		o.ok = true;
		for (int d = -80; d <= 80; d++) {          // the chirp locks 0.48 samples late or early per Hz: +-80 covers +-160 Hz
			std::complex<double> g = 0.0; double a = 0; long np = 0;
			for (long r = 0; r < rows; r++) {
				const long st = start + r * S + d;
				if (st < 0 || st + B + C > n) continue;
				const size_t i0 = size_t(st - t0), i1 = i0 + size_t(C);
				g += cg[i1] - cg[i0]; a += ca[i1] - ca[i0];
				np += C;
			}
			if (std::abs(g) > o.m) { o.m = std::abs(g); o.g = g; o.a = a; o.n = np; }
		}
		return o;
	};
	Scan sc = scan(::gqtor::Phy::kCP);
	if (long_cp_on()) {   // GQTOR_LONGCP: the long prefix too; the better-correlating one is the burst's
		const Scan sl = scan(long_cp_len());
		const double rn = sc.ok && sc.a > 0 ? sc.m / sc.a : 0.0, rl = sl.ok && sl.a > 0 ? sl.m / sl.a : 0.0;
		static const double kr = [] { const char *e = SIGNUM_KNOB("GQTOR_LONGCP_HINT"); return e ? std::atof(e) : 1.5; }();
		if (cp_hint && std::max(rn, rl) >= 0.05) *cp_hint = rl > kr * rn ? 1 : rn > kr * rl ? -1 : 2;   // 2: a burst, prefix unsure
		if (SIGNUM_KNOB("GQTOR_CFO_DBG")) std::fprintf(stderr, "cfo: prefix coherence normal %.3f long %.3f\n", rn, rl);
		if (rl > rn) sc = sl;
	}
	if (!sc.ok) return 0;
	const std::complex<double> g_best = sc.g; const double m_best = sc.m, a_best = sc.a; const long n_best = sc.n;
	// coherence of the prefixes with their copies: about snr/(1+snr) for a burst, ~1/sqrt(products) for noise
	if (a_best <= 0 || m_best / a_best < 0.05) return 0;
	double f = std::arg(g_best) * fr.fs / (2.0 * M_PI * double(B));
	// 2026-12-07 (S/N): the estimate's own spread, from its coherence rho over N products (about a third of them
	// independent: neighbouring samples of a band-limited signal): sigma_f ~ fs/(2 pi B) / (rho sqrt(2N/3)).
	// Measured on SL3 (2 carriers) at 4 dB of noise above the peak, no real offset: the estimate read -4.6 to
	// +2.5 Hz (rho ~0.11), and applying it lost 7 of 30 blocks that decode uncorrected. The correction is shrunk
	// toward zero by its uncertainty, f (1 - sigma^2/f^2) and 0 under sigma: a confident one applies in full.
	// SL3 at 4 dB over the peak 23 -> 29 of 30 blocks, at 6 dB 4 -> 8; links at +-100 Hz / 50 ppm unchanged (60
	// runs, every one delivered). GQTOR_CFO_DBG=1 prints each estimate.
	{
		const double rho = m_best / a_best;
		const double sig = fr.fs / (2.0 * M_PI * double(B)) / (rho * std::sqrt(2.0 * std::max<long>(n_best, 1) / 3.0));
		f = std::fabs(f) <= sig ? 0.0 : f * (1.0 - sig * sig / (f * f));
		if (SIGNUM_KNOB("GQTOR_CFO_DBG")) std::fprintf(stderr, "cfo: sigma %.2f Hz -> fine %.2f\n", sig, f);
	}
	// The prefixes read the offset only modulo the carrier spacing (100 Hz): 100 Hz looks like 0 with every carrier
	// one slot up. Which whole number of slots (-1, 0, +1: up to +-150 Hz in all) is found from where the band's
	// edges are: the occupied carriers (500-2600 Hz, moved by the offset) stand above the noise next to them.
	// Each edge is scored by the power just inside it over the power just outside, in dB; the best of the three wins.
	{
		const double bin = fr.fs / double(nf);
		// MEDIAN power in the window: a power-line comb line or a carrier near an edge is a few bins, and a mean
		// let one pull the whole-carrier step 100 Hz wrong (the residential preset's direct calls then took 20-110 s)
		auto band = [&](double lo, double hi) {
			const int a = std::max(1, int(lo / bin)), b = std::min(nf / 2 - 1, int(hi / bin));
			if (b < a) return 1e-30;
			std::vector<double> v(psd.begin() + a, psd.begin() + b + 1);
			std::nth_element(v.begin(), v.begin() + long(v.size() / 2), v.end());
			return v[v.size() / 2] + 1e-30;
		};
		const double lo0 = ::gqtor::Phy::kF0 - 50.0, hi0 = ::gqtor::Phy::kF0 + 21 * 100.0 + 50.0;   // 450..2650 Hz
		int best_m = 0; double best_sc = -1e30, sc0 = 0;
		for (int m = -1; m <= 1; m++) {
			const double sh = f + 100.0 * m, lo = lo0 + sh, hi = hi0 + sh;
			const double sc = 10 * std::log10(band(lo + 10, lo + 90) / band(lo - 90, lo - 10)) + 10 * std::log10(band(hi - 90, hi - 10) / band(hi + 10, hi + 90));
			if (m == 0) sc0 = sc;
			if (sc > best_sc) { best_sc = sc; best_m = m; }
		}
		if (best_m != 0 && best_sc - sc0 < 1.5) best_m = 0;   // no clear winner: no whole-carrier step (the usual case)
		if (SIGNUM_KNOB("GQTOR_CFO_DBG")) std::fprintf(stderr, "cfo: fine %.2f Hz coh %.3f step %d (sc %.1f vs %.1f)\n", f, m_best / a_best, best_m, best_sc, sc0);
		f += 100.0 * best_m;
	}
	if (std::fabs(f) < 0.5) return 0;
	const double w = -2.0 * M_PI * f / fr.fs;
	std::complex<double> ph = 1.0, rot = std::polar(1.0, w);
	if (demod_at && cfo_rx() && !cw.empty()) { *demod_at = true; return f; }   // GQTOR_CFO_RX: buf untouched
	for (long i = 0; i < n; i++) {
		buf[size_t(i)] = float((Z[size_t(i)] * ph).real()); ph *= rot;
		if ((i & 4095) == 4095) ph /= std::abs(ph);
	}
	return f;
}

// Burst presence from the burst's band against the band just outside it (2026-12-10, bench: an IC-7300 hearing an
// FT-817 at very low power, replayed with tools/gqtor-replay). The receiver's burst-end test is on the audio's power,
// and a radio's AGC holds that power nearly constant: with the burst on, the IC-7300 turned its gain down and the noise
// outside the burst's band fell 6-13 dB, so the whole audio rose only ~1 dB over the noise (a burst decoding at 9 dB per
// carrier). The power test then fired inside bursts (a look with the chirp found and its first block not yet in: "heard
// but not decoded at any rung"; or one with some blocks in: the rest of the burst stranded behind it, and our reply keyed
// over it), one block early at a burst's end (the AGC's undershoot after the burst, ~20 ms after it: the last block's
// final samples still to come), or not at all after a long burst (the window's mean too little over the floor). The
// contrast does not move with the AGC: ~6 dB in noise, ~19 dB with the burst on, steady through the burst.
// band_contrast_db: power 600-2500 Hz over 150-350 + 2800-3200 Hz (the OFDM band 500-2600 Hz +-100 Hz of offset
// inside the first, outside the second), in dB; nothing outside the band reads +60 dB.
inline double band_contrast_db(const float *x, long n)
{
	constexpr int nf = 1024;
	std::vector<std::complex<double>> Z(size_t(nf), std::complex<double>(0.0, 0.0));
	const long m = std::min<long>(n, nf);
	for (long i = 0; i < m; i++) Z[size_t(i)] = std::complex<double>(double(x[i]) * (0.5 - 0.5 * std::cos(2 * M_PI * double(i) / double(m))), 0.0);
	cwdetail::fft(Z.data(), nf, -1);
	const double bin = 9600.0 / nf;
	// GQTOR_BC_MED (2026-12-24): the MEDIAN bin power of each band instead of its sum. A powerline comb and a carrier
	// are in the burst's band whether a burst is on or not, and the sums then read a quiet band only ~4 dB under a
	// burst (simulator, urban crashes 15 dB PEP, 0.1 s chunks: quiet 11.6 dB, burst 16.0 dB; the test needs 6 dB and
	// said "cannot tell"), so behind an AGC the power test alone judged the burst's end, where it means nothing. The
	// medians do not see lines: quiet 0.8 dB, burst 8.6 dB on the same audio. Guard bands 150-440 and 2680-3200 Hz.
	static const bool med = [] { const char *e = SIGNUM_KNOB("GQTOR_BC_MED"); return !e || std::atoi(e) != 0; }();   // on since 2026-12-24
	if (med) {
		std::vector<double> vi, vo;
		for (int k = 1; k < nf / 2; k++) {
			const double f = k * bin, p = std::norm(Z[size_t(k)]);
			if (f >= 520 && f <= 2580) vi.push_back(p);
			else if ((f >= 150 && f <= 440) || (f >= 2680 && f < 3200)) vo.push_back(p);
		}
		std::nth_element(vi.begin(), vi.begin() + long(vi.size() / 2), vi.end());
		std::nth_element(vo.begin(), vo.begin() + long(vo.size() / 2), vo.end());
		const double mi = vi[vi.size() / 2], mo = vo[vo.size() / 2];
		return 10.0 * std::log10((mi + 1e-30) / (mo + 1e-6 * mi + 1e-30));
	}
	double in = 0, out = 0;
	for (int k = 1; k < nf / 2; k++) {
		const double f = k * bin, p = std::norm(Z[size_t(k)]);
		if (f >= 600 && f < 2500) in += p;
		else if ((f >= 150 && f < 350) || (f >= 2800 && f < 3200)) out += p;
	}
	return 10.0 * std::log10((in + 1e-30) / (out + 1e-6 * in + 1e-30));
}
// cp_presence (2026-12-12): is a GQTor OFDM burst on the air in x[0, n)? Not by its power (under heavy static the
// noise floor rides up to the burst's level and both the burst-end test and carrier sense read a burst "over" while
// the peer still keys: 338 of 341 simplex-simulator collisions on NVIS/noisy urban 25 dB were a reply keyed into the
// peer's burst) but by its structure: every OFDM symbol is 120 samples, a 24-sample cyclic prefix copying the last 24
// of its 96-sample body. The analytic signal (450-2750 Hz, so a frequency offset only turns the correlation's phase)
// correlated with itself 96 samples later, folded on the 120-sample period: OFDM puts the correlation in 24 adjacent
// offsets (the prefix), noise nowhere, a steady line equally in all 120 (subtracted). Samples > 4x the median
// magnitude (static crashes) are left out. Returns the best 24-offset window's |correlation| over its energy:
// ~S/(1+S) for an in-band S/N S, ~0.05-0.15 for noise alone over 0.25-0.5 s. Fewer than 4 symbols: 0.
inline double cp_presence(const float *x, long n)
{
	constexpr int kB = 96, kC = 24, kS = kB + kC;
	if (n < 4 * kS + kB) return 0.0;
	int nf = 1; while (nf < n) nf <<= 1;
	std::vector<std::complex<double>> Z(size_t(nf), std::complex<double>(0.0, 0.0));
	for (long i = 0; i < n; i++) Z[size_t(i)] = std::complex<double>(double(x[i]), 0.0);
	cwdetail::fft(Z.data(), nf, -1);
	const double bin = 9600.0 / nf;
	const int k0b = int(std::ceil(450.0 / bin)), k1b = int(std::floor(2750.0 / bin));
	for (int k = 0; k < nf; k++) if (k < k0b || k > k1b) Z[size_t(k)] = 0.0; else Z[size_t(k)] *= 2.0 / double(nf);
	{	// steady lines: a bin far above the band's median is a carrier, not OFDM (its power swamps the correlation's
		// energy term): zero it and its neighbours
		std::vector<double> m;
		for (int k = k0b; k <= k1b; k++) m.push_back(std::abs(Z[size_t(k)]));
		if (!m.empty()) {
			std::vector<double> t(m);
			std::nth_element(t.begin(), t.begin() + long(t.size() / 2), t.end());
			const double lim = 8.0 * t[t.size() / 2];
			for (int k = k0b; k <= k1b; k++) if (m[size_t(k - k0b)] > lim) for (int j = std::max(k0b, k - 2); j <= std::min(k1b, k + 2); j++) Z[size_t(j)] = 0.0;
		}
	}
	cwdetail::fft(Z.data(), nf, +1);
	std::vector<double> mag(static_cast<size_t>(n));
	for (long i = 0; i < n; i++) mag[size_t(i)] = std::abs(Z[size_t(i)]);
	std::vector<double> sm(mag);
	std::nth_element(sm.begin(), sm.begin() + long(n / 2), sm.end());
	const double clip = 4.0 * sm[size_t(n / 2)];
	// folded on the row length; GQTOR_LONGCP: on the long-prefix row as well (132 samples, its 36-sample prefix), the best of the two
	auto fold = [&](int C) {
		const int S = kB + C;
		std::vector<std::complex<double>> R(size_t(S), std::complex<double>(0.0, 0.0));
		std::vector<double> E(size_t(S), 0.0);
		for (long i = 0; i + kB < n; i++) {
			if (mag[size_t(i)] > clip || mag[size_t(i + kB)] > clip) continue;
			const size_t k = size_t(i % S);
			R[k] += Z[size_t(i)] * std::conj(Z[size_t(i + kB)]);
			E[k] += 0.5 * (std::norm(Z[size_t(i)]) + std::norm(Z[size_t(i + kB)]));
		}
		std::complex<double> rall(0.0, 0.0); for (const auto &r : R) rall += r;
		double best = 0.0;
		for (int k0 = 0; k0 < S; k0++) {
			std::complex<double> rw(0.0, 0.0); double ew = 0.0;
			for (int j = 0; j < C; j++) { const size_t k = size_t((k0 + j) % S); rw += R[k]; ew += E[k]; }
			const std::complex<double> line = (rall - rw) * (double(C) / double(S - C));   // the offset-independent part
			if (ew > 0) best = std::max(best, std::abs(rw - line) / ew);
		}
		return best;
	};
	const double b = fold(kC);
	return long_cp_on() ? std::max(b, fold(long_cp_len())) : b;
}
// Polled by the receiver every 0.03 s over its capture window [fed, n), whose last stretch [tail0, n) the power test
// judges: the contrast of each 0.1 s chunk on a fixed grid of the stream is computed once and kept (a poll costs one
// transform, the tail's). get(i): the sample at stream index i. Of the window's chunks before the tail (our muted
// receiver's left out) the lowest is the noise, the second highest the burst (not the chirp alone; the median was the
// noise when the window held more of the quiet before the chirp than of the burst). state(): +1 the burst is still on
// (the tail >= 6 dB, and >= 40 % of the way, from the noise to the burst); -1 a burst stands in the window and the tail
// is back at the noise (within max(3 dB, 20 %) of the way); 0 cannot tell: fewer than 3 chunks, the burst < 6 dB over
// the noise (a weak burst; no noise chunk; nothing outside the band, as a simulator's band-limited noise: every chunk
// then reads alike), or in between. 0 leaves the power test alone, as before.
struct BurstContrast {
	static constexpr int64_t C = 960;
	std::deque<std::pair<int64_t, double>> c;   // chunk start, contrast (NaN: our muted receiver)
	void clear() { c.clear(); }
	// since: where the last look's audio ended. "Over" (-1) needs burst audio after it: a look that found no chirp
	// (stranded blocks, a collision's remains) leaves the window where it was, and every poll after it then read the
	// same burst "over" again and launched another look (replay: ~25 empty looks after one such stretch).
	template <class Get> int state(Get get, int64_t fed, int64_t tail0, int64_t n, int64_t since = 0, double *dbg = nullptr)
	{
		std::vector<float> w(static_cast<size_t>(C));
		while (!c.empty() && c.front().first < fed - 128 * C) c.pop_front();
		int64_t k = c.empty() ? (fed + C - 1) / C * C : c.back().first + C;
		if (k < fed) k = (fed + C - 1) / C * C;
		for (; k + C <= tail0; k += C) {
			long z = 0;
			for (int64_t i = 0; i < C; i++) { w[size_t(i)] = get(k + i); if (w[size_t(i)] == 0.0f) z++; }
			c.push_back({k, z < C / 10 ? band_contrast_db(w.data(), long(C)) : std::nan("")});
		}
		std::vector<double> v;
		double fresh = -1e9;                          // the most burst-like chunk after `since`
		for (const auto &e : c) if (e.first >= fed && e.first + C <= tail0 && !std::isnan(e.second)) { v.push_back(e.second); if (e.first >= since) fresh = std::max(fresh, e.second); }
		if (v.size() < 3 || n - tail0 < 240) return 0;
		std::sort(v.begin(), v.end());
		const double lo = v.front(), hi = v[v.size() - 2], on = lo + std::max(6.0, 0.4 * (hi - lo));
		w.resize(size_t(n - tail0));
		long zt = 0;
		for (int64_t i = tail0; i < n; i++) { w[size_t(i - tail0)] = get(i); if (w[size_t(i - tail0)] == 0.0f) zt++; }
		if (zt >= long(w.size()) / 10) return 0;      // our muted receiver: the tail says nothing (the power test reads it as quiet, as before)
		const double t = band_contrast_db(w.data(), long(w.size()));
		if (dbg) { dbg[0] = lo; dbg[1] = hi; dbg[2] = t; }
		if (hi - lo < 6.0) return 0;
		if (t >= on) return 1;
		if (t <= lo + std::max(3.0, 0.2 * (hi - lo)) && fresh >= on) return -1;
		return 0;
	}
};
inline bool cs_contrast_on() { static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_CS_CONTRAST"); return !e || std::atoi(e) != 0; }(); return on; }
inline bool burst_contrast_on() { static const bool on = [] { const char *e = SIGNUM_KNOB("GQTOR_BURST_CONTRAST"); return !e || std::atoi(e) != 0; }(); return on; }

// Move a real buffer down by f Hz (the shift cfo_fix applies once it has an estimate).
inline void shift_freq(std::vector<float> &buf, double f, double fs)
{
	const long n = long(buf.size());
	if (n < 2 || std::fabs(f) < 0.05) return;
	int nf = 1; while (nf < n) nf <<= 1;
	std::vector<std::complex<double>> Z(static_cast<size_t>(nf), std::complex<double>(0.0, 0.0));
	for (long i = 0; i < n; i++) Z[size_t(i)] = std::complex<double>(double(buf[size_t(i)]), 0.0);
	cwdetail::fft(Z.data(), nf, -1);
	for (int i = 1; i < nf / 2; i++) Z[size_t(i)] *= 2.0;
	for (int i = nf / 2 + 1; i < nf; i++) Z[size_t(i)] = 0.0;
	cwdetail::fft(Z.data(), nf, +1);
	const double w = -2.0 * M_PI * f / fs;
	std::complex<double> ph = 1.0, rot = std::polar(1.0, w);
	for (long i = 0; i < n; i++) {
		buf[size_t(i)] = float((Z[size_t(i)] / double(nf) * ph).real()); ph *= rot;
		if ((i & 4095) == 4095) ph /= std::abs(ph);
	}
}

// The link's frequency offset (2026-12-06). Two radios' offset is the same burst after burst (it moves by a
// fraction of a Hz as they warm up), but each burst's own estimate is read from that burst alone, and near the
// floor it is off by several Hz (BPSK 1/12 at -7 dB: estimates of -12 to +5 Hz around a true 0; 40 % of blocks
// decoded with them, 85 % with the true offset). The offsets of the last bursts that DECODED are kept; a burst
// that decodes nowhere with its own estimate is tried once more at their median, so the cost is one more decode
// and only on a failure.
struct OffsetMemory {
	std::deque<double> f;
	static constexpr size_t kMax = 6;
	void add(double v) { f.push_back(v); while (f.size() > kMax) f.pop_front(); }
	bool known() const { return f.size() >= 2; }
	double value() const { std::vector<double> v(f.begin(), f.end()); std::nth_element(v.begin(), v.begin() + long(v.size() / 2), v.end()); return v[v.size() / 2]; }
	// The offsets the M-FSK rungs decoded at (2026-12-12): their own search, finer than the OFDM estimate and from the
	// rungs the floor acquisition serves (fsk_decode_burst's anchor, GQTOR_MFSK_ANCHOR). One is enough to anchor on:
	// a wrong anchor costs only the narrowed search, the full search runs as well.
	std::deque<double> ff;
	void add_fsk(double v) { ff.push_back(v); while (ff.size() > kMax) ff.pop_front(); }
	bool fsk_known() const { return !ff.empty(); }
	double fsk_value() const { std::vector<double> v(ff.begin(), ff.end()); std::nth_element(v.begin(), v.begin() + long(v.size() / 2), v.end()); return v[v.size() / 2]; }
	// when the peer's next burst is due (absolute receive-stream indices; lo > hi: unknown) and where the buffer being
	// decoded starts in the stream: set by the station before each look (gqtor_rx_poll)
	long due_lo = 1, due_hi = 0, base = 0;
	// GQTOR_FSK_NOREDO (2026-12-13): the M-FSK candidates that failed, by where they lie in the receive stream, so a
	// later look over the same audio (a look that decoded nothing keeps its audio for the next) does not decode them
	// again (fsk_decode_burst). Only candidates whose whole block was in the buffer; raw and suppressed audio apart.
	// Measured (simulator, 694 windows of noisy urban / NVIS 25 dB replayed, =2): 2,436 of 7,212 candidate decodes were
	// such repeats and none of them decoded. On by default; GQTOR_FSK_NOREDO=0: off (=2: decode anyway and log).
	struct FskFail { int id; long abs; double foff; bool bl; };
	std::deque<FskFail> fsk_fail;
	static int noredo() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_FSK_NOREDO"); return e ? std::atoi(e) : 1; }(); return v; }
	bool fsk_failed(int id, long abs, double foff, bool bl, long sym, double sp) const
	{
		for (const auto &x : fsk_fail) if (x.id == id && x.bl == bl && std::labs(x.abs - abs) < sym / 2 && std::fabs(x.foff - foff) < sp / 2) return true;
		return false;
	}
	void add_fsk_fail(int id, long abs, double foff, bool bl)
	{
		fsk_fail.push_back({id, abs, foff, bl});
		while (fsk_fail.size() > 256) fsk_fail.pop_front();
	}
	// GQTOR_DEAD_MEM (2026-12-14): the OFDM rung tries a look made on a chirp that decoded at no rung, by where the chirp
	// lies in the receive stream, so a later look over the same chirp (the M-FSK keep, the capture cap and a look that
	// decodes nothing all keep the audio) does not decode them again (find_decode_burst_auto). A try counts only when
	// it ended on failed blocks (not at the buffer's end: more audio could still decode it) or the pilot gate refused it.
	// =1 (the default since 2026-12-14): only the fallback rungs' tries are skipped, the most likely rung's two are always
	// made again (a new offset estimate decoded one of them in a replay); =2: none skipped, a repeat that decodes logged;
	// =3: every try; =0: off. With GQTOR_FSK_INCR=3: docs/md/gqtor.md "Decoding less under heavy static".
	struct DeadTry { int id, P, pass, round; };
	struct Dead { long abs = 0; int lines = 0; double cfo = 0; bool bl = false; std::vector<DeadTry> tries; double rho = -1; int gap = 0, pilotP = 0; };
	std::deque<Dead> dead;
	static int dead_mem() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_DEAD_MEM"); return e ? std::atoi(e) : 1; }(); return v; }
	// (GQTOR_DEAD_CFO=<Hz>: only when the look's offset estimate is within that of the earlier one's; GQTOR_DEAD_LINES=1:
	// only with as many steady lines cancelled. Neither by default: under heavy static both vary from look to look.)
	static double dead_cfo_tol() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_DEAD_CFO"); return e ? std::atof(e) : 1e9; }(); return v; }
	static bool dead_lines() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_DEAD_LINES"); return e && std::atoi(e) != 0; }(); return v; }
	const Dead *dead_find(long abs, int lines, double cfo, bool bl) const
	{
		for (const auto &d : dead) if (std::labs(d.abs - abs) <= 24 && (!dead_lines() || d.lines == lines) && d.bl == bl && std::fabs(d.cfo - cfo) <= dead_cfo_tol()) return &d;
		return nullptr;
	}
	// GQTOR_FSK_INCR (2026-12-14): per M-FSK candidate (id, suppressed or raw audio), the stretch of the receive stream
	// its last acquisition that decoded nothing covered. Bit 1: a later look over the same audio acquires only the
	// starts whose block was not yet whole then (the earlier ones were scored then, and failed); bit 2: the candidate is
	// not acquired again until GQTOR_FSK_STEP (default 1/4) of its block of new audio has come. fsk_decode_burst.
	// 3 (both) by default since 2026-12-14; GQTOR_FSK_INCR=0: off.
	struct FskSeen { long base = 0, end = 0; };
	std::map<std::pair<int, bool>, FskSeen> fsk_seen;
	static int fsk_incr() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_FSK_INCR"); return e ? std::atoi(e) : 3; }(); return v; }
	static double fsk_step() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_FSK_STEP"); return e ? std::max(0.0, std::atof(e)) : 0.25; }(); return v; }
	void dead_erase(long abs) { for (auto it = dead.begin(); it != dead.end(); ++it) if (std::labs(it->abs - abs) <= 24) { dead.erase(it); return; } }
	void dead_put(Dead d)
	{
		for (auto it = dead.begin(); it != dead.end(); ++it) if (std::labs(it->abs - d.abs) <= 24) { dead.erase(it); break; }
		dead.push_back(std::move(d));
		while (dead.size() > 4) dead.pop_front();
	}
};

// The M-FSK floor acquisition's prior (2026-12-12, GQTOR_MFSK_ANCHOR=1; off by default, receiver only). At the floor
// one block's 16 sync symbols must stand out of every start and every offset in a ~35 s buffer searched +-150 Hz;
// below ~-22 dB the true start is often not among a look's best few, so the copies memory ARQ would combine
// (ChaseMemory) are never found. The link already knows the peer's offset (OffsetMemory: the last decodes) and may
// know roughly when its burst is due: the acquisition then also searches only there (offset +-GQTOR_ANCHOR_FW Hz,
// default 2.4, a quarter tone at MF1) and those candidates are decoded FIRST, before the full search's (which still
// runs, so nothing that decodes without the anchor stops decoding). Measured: wip/snr-results/lowsnr-acq-2026-12-12.md.
struct FskAnchor { bool f_ok = false; double f = 0; bool t_ok = false; long t_lo = 0, t_hi = 0; };   // t: buffer sample index
inline bool fsk_anchor_on() { static const bool o = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_ANCHOR"); return e && std::atoi(e) != 0; }(); return o; }
inline double fsk_anchor_fw() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_ANCHOR_FW"); return e ? std::max(0.0, std::atof(e)) : 2.4; }(); return v; }

// Transmit level (2026-12-06). Every burst used to be scaled so that its single highest sample hit the peak level,
// so a burst's average power depended on the luck of its data: about +-1.5 dB from burst to burst on the 64- and
// 256-QAM rungs (the simulator, clean 26 dB: an SL11 probe arrived 1.8 dB weaker in one run than in another and lost
// every block; the call's payload changing by one id moved its power enough to start every link a level lower).
// Now the 99.9th percentile of |sample| goes to 90 % of the peak and the few samples above the peak are limited to it,
// as a rig's ALC would: at most 0.1 % of samples, by at most ~1.6 dB, which is below -45 dB of distortion even for
// 256-QAM; the average power is steady and ~1.5 dB higher at the same peak.
inline void scale_to_peak(std::vector<float> &w, float peak = 7000.0f)
{
	if (w.empty()) return;
	float pk = 1e-6f; for (float v : w) pk = std::max(pk, std::fabs(v));
	float g = peak / pk;
	if (w.size() >= 1000) {   // never less than the old scaling: the crest-reduced rungs' peaks are already flat
		std::vector<float> a(w.size()); for (size_t i = 0; i < w.size(); i++) a[i] = std::fabs(w[i]);
		const size_t k = size_t(0.999 * double(a.size()));
		std::nth_element(a.begin(), a.begin() + long(k), a.end());
		if (a[k] > 1e-6f) g = std::max(g, 0.9f * peak / a[k]);
	}
	{ static const bool dbg = SIGNUM_KNOB("GQTOR_TXLVL_DBG") != nullptr;
	  if (dbg && w.size() >= 1000) { std::vector<float> a(w.size()); double e = 0; for (size_t i = 0; i < w.size(); i++) { a[i] = std::fabs(w[i]); e += double(w[i]) * w[i]; }
	    const size_t k = size_t(0.999 * double(a.size())); std::nth_element(a.begin(), a.begin() + long(k), a.end());
	    std::fprintf(stderr, "[txlvl] n %zu pk/p999 %.2f dB rms after %.2f dB under peak (old rule %.2f, p999 rule %.2f)\n", w.size(), 20 * std::log10(pk / a[k]),
	                 -10 * std::log10(e / double(w.size()) * g * g / (double(peak) * peak)), -10 * std::log10(e / double(w.size()) / (double(pk) * pk)), -10 * std::log10(e / double(w.size()) * 0.81 / (double(a[k]) * a[k]))); } }
	for (float &v : w) { v *= g; if (v > peak) v = peak; else if (v < -peak) v = -peak; }
}

// gout (optional): with the soft suppressor, each sample's probability of being free of static (soften_impulses),
// for the decoder's reconstruction demod (GQTOR_LSQ); left empty otherwise.
inline long rx_blank_auto(const std::vector<float> &in, std::vector<float> &out, std::vector<float> *gout = nullptr)
{
	// Impulse blanking, DETECTED per burst (2026-12-05). Samples above 4x the local level (median-based, so the
	// impulses themselves do not raise it; the largest of three neighbouring 20 ms blocks, so the edge of a burst
	// against silence is not taken for an impulse) are zeroed — but only when the burst IS impulsive: on Gaussian
	// noise or an OFDM signal about 0.03 % of samples trip 4x, so blanking is kept only when it removes more than
	// 0.5 % of them. Under the simulator's close-lightning static (8 % of samples, ~3x the signal) the old 8x
	// threshold barely fired; 4x took SL4 under fading static from 76 % to 100 % of blocks and SL6 from 13 % to
	// 30 %, and changed nothing on clean blocks. GQTOR_BLANK=0 never, =1 hard always, =3 hard detected.
	//
	// Since 2026-12-06 the default is the SOFT suppressor (soften_impulses: a two-Gaussian fit per 2048-sample
	// stretch, each sample replaced by its expected clean value). Measured through the burst decoder under the
	// simulator's close-lightning static (8 % of samples, 800x the background), at the same transmit peak: SL5
	// 82 % -> 100 % of blocks at 5 dB below the peak, SL7 40 % -> 100 % at 14 dB, SL8 0 % -> 97 % at 24 dB; and no
	// change on plain noise or light static at any rung. GQTOR_BLANK=3: the old detected hard blanker above.
	static const int mode = [] { const char *e = SIGNUM_KNOB("GQTOR_BLANK"); return e ? std::atoi(e) : 2; }();
	if (mode == 0 || in.empty()) return 0;
	out = in;
	if (mode == 2) {
		if (gout) gout->assign(out.size(), 1.0f);
		const long st = soften_phased(out.data(), long(out.size()), 2048, 12, gout ? gout->data() : nullptr);
		if (st == 0) { out.clear(); if (gout) gout->clear(); return 0; }
		return st * 2048;                                  // samples in the stretches it changed
	}
	const long n = blank_impulses_auto(out.data(), long(out.size()), 4.0, 192, 24, true);
	if (n == 0 || (mode == 3 && double(n) < 0.005 * double(in.size()))) { out.clear(); return 0; }
	return n;
}

inline Decoded find_decode(Framer &fr, int id, const std::vector<float> &buf_in)
{
	const std::vector<float> buf = rx_mitigate(buf_in);
	const long pre = fr.pre_n, body = fr.frame_body(id), need = pre + body;
	Decoded r;
	if (long(buf.size()) < need) return r;
	std::vector<float> tmpl = fr.chirp();
	double te = 0; for (float v : tmpl) te += double(v) * v;
	const long last = long(buf.size()) - need;
	double best = 0; long bestoff = -1;
	chirp_search(buf, tmpl, te, pre, last, best, bestoff);
	r.corr = best;
	if (best < chirp_min() || bestoff < 0) { r.consumed = std::max(0L, long(buf.size()) - need); return r; }
	const long fstart = bestoff + pre;
	std::vector<float> win(buf.begin() + fstart, buf.begin() + fstart + body);
	auto o = fr.codec.decode(id, std::move(win));
	r.ok = o.ok; r.info = o.info; r.consumed = fstart + body;
	return r;
}

// Find the chirp once, then decode up to `maxblocks` consecutive codec blocks after it (multi-block burst).
// `consumed` is how many leading samples to drop. On a bad block decode it stops (go-back-N: the rest will be
// resent behind a fresh chirp). Safe on a worker thread with its own Framer.
struct DecodedBurst { std::vector<Decoded> blocks; long consumed = 0; double corr = 0; int id = 0; int pilotP = 0; double rho = -1; int gap = 0; double sel = -1;
                      long blanked = 0; int lines = 0; double cfo = 0; int chased = 0; bool topk = false;
                      double spread = -1;   // the delay profile's power outside a 2.75 ms window, from the first block's pilots (tcenter_shift; -1: none)
                     long chirp_at = -1; long corr_at = -1; };   // corr_at: where the best correlation (over the bar or not) lies   // chirp_at: where the chirp (a single one, over the bar) begins in the buffer, -1 if none

// Memory ARQ (2026-12-06): the soft bits of blocks that failed, by rung, so a resend that fails alone can be
// decoded summed with an earlier copy (P3's memory ARQ, the reason it held up under heavy static). One per link;
// only the decode thread touches it (one decode in flight at a time).
struct ChaseMemory {
	struct E { int id; std::vector<double> llr; };
	std::deque<E> e;
	static constexpr size_t kMax = 8;
	void add(int id, std::vector<double> llr) { e.push_back({id, std::move(llr)}); while (e.size() > kMax) e.pop_front(); }

	// GQTOR_CHASE2 (fable audit 2, 2026-12-23; 0 = off, the memory above): memory ARQ that knows a resent frame is NOT
	// the same bits. The frame header (p2_station.hpp: gq_head, gq_flags, burst_rem_put) carries fields that belong to
	// the BURST, not the frame: the count of blocks after this one in its burst (byte 0, bits 6-4), "I have heard you"
	// (byte 5, bit 7) and the advice byte (byte 6: rung, dense pilots, long prefix). With selective repeat a resent frame
	// sits at another place in its burst, so its count differs, the frame CRC with it, and about half the parity bits of
	// the codewords that hold the header and the CRC: the plain sum of two "copies" was a sum of two different
	// codewords (3 wins in ~8000 tries over 8 links, fable-audit-2026-12-23.md 2.11).
	// The code and the CRC are linear, so a known header difference d flips a known set of coded bits (the codeword of
	// d and its CRC difference). Each header bit that may differ gives one such pattern (Basis: sig[i] = which of the m
	// header bits flip coded bit i). For a failed block and a stored copy the products of their soft bits are summed
	// by sig value and a Walsh-Hadamard transform gives the correlation under all 2^m header differences at once: the
	// largest, as z = corr / sqrt(sum of squares), is ~N(0,1) (the maximum of 4096 about 4) for another frame or noise
	// and several times GQTOR_CHASE2_Z (default 6.5) for a copy of the same frame, even two copies each well under the
	// rung's threshold. So the memory also knows WHICH stored copies are this frame (all of them are summed, not one at
	// a time), never sums a look at nothing, and never sums two looks at the same audio (abs: the stream position).
	// Not covered: a changed ack field (bytes 3-4: the peer received data of ours between the two sendings).
	// Rungs of one code (Codec::code_key: SL6, SL7 and SL8 differ only in constellation) send the same coded bits for a
	// frame, so a copy sent at one adds to a resend at another: the sender often steps a rung down for the resend.
	struct C { long key; int id, P; long abs, len; float med; std::vector<float> llr; };
	std::deque<C> c;
	struct Basis { int m = 0; std::vector<uint16_t> sig; };   // (m <= 16)
	std::map<long, Basis> basis;
	long c2_tries = 0, c2_match = 0, c2_won = 0, c2_hdr = 0, c2_forgot = 0, c2_settled = 0, c2_refused = 0;   // counters (GQTOR_CHASE2_DBG)
	static int chase2() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE2"); return e ? std::atoi(e) : 1; }(); return v; }
	static double z2_min() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE2_Z"); return e ? std::atof(e) : 6.5; }(); return v; }
	static size_t cap2() { static const size_t v = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE2_CAP"); return e ? size_t(std::max(1, std::atoi(e))) : size_t(64); }(); return v; }
	// GQTOR_CHASE2_AGE: a stored block older than this many seconds of the receive stream is dropped
	static long age2() { static const long v = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE2_AGE"); return long((e ? std::atof(e) : 120.0) * 9600.0); }(); return v; }
	// GQTOR_CHASE2_W: how the copies are weighted in the sum. 0 = as they are; 1 = each brought to the same median size
	// (the soft bits' scale is off by 2-4x either way under static and flutter); 2 = as they are, then the other.
	static int w2() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE2_W"); return e ? std::atoi(e) : 0; }(); return v; }
	static bool dbg2() { static const bool v = SIGNUM_KNOB("GQTOR_CHASE2_DBG") != nullptr; return v; }
	template <class V> static float med_abs(const V &x)
	{
		if (x.empty()) return 1.f;
		std::vector<float> a(x.size()); for (size_t i = 0; i < x.size(); i++) a[i] = std::fabs(float(x[i]));
		std::nth_element(a.begin(), a.begin() + long(a.size() / 2), a.end());
		return std::max(a[a.size() / 2], 1e-9f);
	}
	static void fwht(std::vector<double> &a) { for (size_t h = 1; h < a.size(); h <<= 1) for (size_t i = 0; i < a.size(); i += h << 1) for (size_t j = i; j < i + h; j++) { const double x = a[j], y = a[j + h]; a[j] = x + y; a[j + h] = x - y; } }
	// The header bits that may differ between two sendings of one frame (byte, mask). With GQTOR_REM_WIDE a count of
	// 7 or more blocks to come also fills byte 0's low nibble (in place of the sequence number), so those four bits
	// differ as well whenever either sending sat 7 or more blocks from the end of its burst (fix 350). Without them a
	// copy of such a frame was not known for one and never summed: a resend in a long burst lost its memory ARQ, and
	// with the first block the whole burst (residential 25 dB, seed 9301: 9 of 11 blocks of a burst decoded with
	// GQTOR_REM_WIDE=0, none with it on). GQTOR_CHASE2_REMW_OLD=1: the twelve bits as before.
	static const std::vector<std::array<int, 2>> &hdr_bits()
	{
		static const std::vector<std::array<int, 2>> v = [] {
			std::vector<std::array<int, 2>> h{{0, 0x10}, {0, 0x20}, {0, 0x40}, {5, 0x80}, {6, 0x01}, {6, 0x02}, {6, 0x04}, {6, 0x08}, {6, 0x10}, {6, 0x20}, {6, 0x40}, {6, 0x80}};
			if (burst_rem_wide() && !SIGNUM_KNOB("GQTOR_CHASE2_REMW_OLD")) for (int m : {0x01, 0x02, 0x04, 0x08}) h.push_back({0, m});
			return h;
		}();
		return v;
	}
	const Basis &basis_for(Codec &codec, int id)
	{
		const long key = codec.code_key(id);
		auto it = basis.find(key);
		if (it != basis.end()) return it->second;
		Basis B;
		const int kb = codec.info_bits(id), nb = kb / 8;
		const ModeDef *md = mode(id);
		auto coded = [&](int byte, int mask) {
			std::vector<uint8_t> f(size_t(nb), 0);
			if (byte >= 0) f[size_t(byte)] = uint8_t(mask);
			const uint16_t crc = fmodem::crc16_ccitt_reflected(f.data(), size_t(nb - 2));
			f[size_t(nb - 2)] = uint8_t(crc >> 8); f[size_t(nb - 1)] = uint8_t(crc & 0xff);
			std::vector<uint8_t> bits(size_t(kb), 0);
			for (int i = 0; i < nb * 8; i++) bits[size_t(i)] = (f[size_t(i / 8)] >> (7 - (i % 8))) & 1;
			return codec.coded_bits(id, bits);
		};
		if (md && !is_fsk(*md) && nb >= 10) {
			const auto &hb = hdr_bits();
			const auto c0 = coded(-1, 0);
			B.sig.assign(c0.size(), 0);
			for (const auto &h : hb) {
				const auto c1 = coded(h[0], h[1]);
				for (size_t i = 0; i < c0.size(); i++) if (c0[i] ^ c1[i]) B.sig[i] |= uint16_t(1u << B.m);
				B.m++;
			}
		}
		return basis.emplace(key, std::move(B)).first->second;
	}
	// the best header difference between soft bits a (already divided by their median, limited to +-3) and a stored copy
	static double match(const Basis &B, const std::vector<float> &a, const C &e, int &hyp)
	{
		hyp = 0;
		const size_t n = a.size();
		const float inv = 1.f / e.med;
		double ss = 0;
		if (B.m == 0 || B.sig.size() != n) {
			double acc = 0;
			for (size_t i = 0; i < n; i++) { const double w = double(a[i]) * std::max(-3.f, std::min(3.f, e.llr[i] * inv)); acc += w; ss += w * w; }
			return ss > 0 ? acc / std::sqrt(ss) : 0.0;
		}
		static thread_local std::vector<double> bk;
		bk.assign(size_t(1) << B.m, 0.0);
		for (size_t i = 0; i < n; i++) { const double w = double(a[i]) * std::max(-3.f, std::min(3.f, e.llr[i] * inv)); bk[B.sig[i]] += w; ss += w * w; }
		fwht(bk);
		size_t bi = 0; for (size_t h = 1; h < bk.size(); h++) if (bk[h] > bk[bi]) bi = h;
		hyp = int(bi);
		return ss > 0 ? bk[bi] / std::sqrt(ss) : 0.0;
	}
	struct Try { std::vector<size_t> sel; std::vector<int> hyp; std::vector<double> z; std::vector<float> own; bool built = false; };
	// the hook of one decode (Phy::chase_hook): l0 = the failed block's own soft bits; lc (out) = l0 plus its copies
	bool combine(Codec &codec, int id, long abs, long len, const std::vector<double> &l0, int att, std::vector<double> &lc, Try &t)
	{
		const int wm = w2();
		if (att >= (wm == 2 ? 2 : 1)) return false;
		const Basis &B = basis_for(codec, id);
		const long key = codec.code_key(id);
		const size_t n = l0.size();
		if (att == 0) {
			t = Try(); t.built = true; c2_tries++;
			std::vector<double> S(l0);
			std::vector<float> a(n);
			std::vector<long> at{abs};
			for (int round = 0; round < 6; round++) {
				const float ms = med_abs(S), inv = 1.f / ms;
				for (size_t i = 0; i < n; i++) a[i] = std::max(-3.f, std::min(3.f, float(S[i]) * inv));
				double bz = -1e300; size_t bi = c.size(); int bh = 0;
				for (size_t i = 0; i < c.size(); i++) {
					if (c[i].key != key || c[i].llr.size() != n) continue;
					bool clash = false; for (long x : at) if (std::labs(c[i].abs - x) < len) { clash = true; break; }
					if (clash) continue;
					int h; const double z = match(B, a, c[i], h);
					if (z > bz) { bz = z; bi = i; bh = h; }
				}
				if (dbg2() && round == 0 && bi < c.size()) std::fprintf(stderr, "[chase2] id %d abs %ld: best z %.1f hyp %#x of %zu stored\n", id, abs, bz, bh, c.size());
				if (round == 0) t.own = a;
				if (bi >= c.size() || bz < z2_min()) break;
				t.sel.push_back(bi); t.hyp.push_back(bh); t.z.push_back(bz); at.push_back(c[bi].abs);
				for (size_t i = 0; i < n; i++) S[i] += (B.m && (__builtin_popcount(unsigned(B.sig[i]) & unsigned(bh)) & 1) ? -1.0 : 1.0) * double(c[bi].llr[i]);
			}
			if (t.sel.empty()) return false;
			c2_match++;
		}
		if (!t.built || t.sel.empty()) return false;
		const bool norm = wm == 1 || (wm == 2 && att == 1);
		const double s0 = norm ? 1.0 / double(med_abs(l0)) : 1.0;
		lc.resize(n);
		for (size_t i = 0; i < n; i++) lc[i] = l0[i] * s0;
		for (size_t j = 0; j < t.sel.size(); j++) {
			const C &e = c[t.sel[j]]; const unsigned bh = unsigned(t.hyp[j]);
			const double sc = norm ? 1.0 / double(e.med) : 1.0;
			for (size_t i = 0; i < n; i++) lc[i] += (B.m && (__builtin_popcount(unsigned(B.sig[i]) & bh) & 1) ? -sc : sc) * double(e.llr[i]);
		}
		return true;
	}
	// A sum decoded. If a copy's header difference was read wrong, the decoder may have settled on the COPY's frame
	// or on one that was never sent: the right data under another header (blocks-left count, advice). Only the
	// block's own soft bits know which header it carries: test the decoded codeword against them under every header
	// difference and move the frame to the best one (the code and the frame check are linear: the check bytes move
	// by the same difference, so a frame whose check was wrong stays wrong). The best must beat the runner-up by
	// GQTOR_CHASE2_SETTLE sigma (default 3; 0 = no test at all) on the bits where the two differ, or the decode is
	// refused: a block too weak to name its own header is better sent again.
	// Returns 0 = the header stands, 1 = moved, -1 = refused.
	static double settle_z() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE2_SETTLE"); return e ? std::atof(e) : 3.0; }(); return v; }
	int settle(Codec &codec, int id, std::vector<uint8_t> &info, const Try &t)
	{
		if (settle_z() <= 0) return 0;
		const Basis &B = basis_for(codec, id);
		const auto cw = codec.coded_bits(id, info);
		if (B.m == 0 || B.sig.size() != cw.size() || t.own.size() != cw.size()) return 0;
		std::vector<double> bk(size_t(1) << B.m, 0.0);
		for (size_t i = 0; i < cw.size(); i++) bk[B.sig[i]] += cw[i] ? -double(t.own[i]) : double(t.own[i]);
		fwht(bk);
		size_t bi = 0, b2 = 1;
		for (size_t h = 1; h < bk.size(); h++) if (bk[h] > bk[bi]) bi = h;
		if (bi == 1) b2 = 0;
		for (size_t h = 0; h < bk.size(); h++) if (h != bi && bk[h] > bk[b2]) b2 = h;
		double ss = 0;
		for (size_t i = 0; i < cw.size(); i++) if (__builtin_popcount(unsigned(B.sig[i]) & unsigned(bi ^ b2)) & 1) ss += double(t.own[i]) * double(t.own[i]);
		const double zm = ss > 0 ? (bk[bi] - bk[b2]) / (2 * std::sqrt(ss)) : 0.0;
		if (zm < settle_z()) {
			c2_refused++;
			if (dbg2()) std::fprintf(stderr, "[chase2] id %d: decoded, but its own header is not clear (%.1f sigma, best %#zx): refused\n", id, zm, bi);
			return -1;
		}
		if (bi == 0) return 0;
		const auto &hb = hdr_bits();
		const int nb = int(info.size()) / 8;
		std::vector<uint8_t> f(size_t(nb), 0);
		for (int i = 0; i < nb * 8; i++) if (info[size_t(i)]) f[size_t(i / 8)] |= uint8_t(1 << (7 - (i % 8)));
		const uint16_t c0 = fmodem::crc16_ccitt_reflected(f.data(), size_t(nb - 2));
		for (int j = 0; j < B.m; j++) if (bi >> j & 1) f[size_t(hb[j][0])] ^= uint8_t(hb[j][1]);
		const uint16_t d = uint16_t(c0 ^ fmodem::crc16_ccitt_reflected(f.data(), size_t(nb - 2)));
		f[size_t(nb - 2)] ^= uint8_t(d >> 8); f[size_t(nb - 1)] ^= uint8_t(d & 0xff);
		for (int i = 0; i < nb * 8; i++) info[size_t(i)] = (f[size_t(i / 8)] >> (7 - (i % 8))) & 1;
		c2_settled++;
		if (dbg2()) std::fprintf(stderr, "[chase2] id %d: decoded under another header, moved by %#zx (%.1f sigma)\n", id, bi, zm);
		return 1;
	}
	// the sum decoded (and passed the frame check): its copies are used up
	void won(const Try &t)
	{
		c2_won++; for (int h : t.hyp) if (h) { c2_hdr++; break; }
		std::vector<size_t> s(t.sel); std::sort(s.rbegin(), s.rend());
		for (size_t i : s) if (i < c.size()) c.erase(c.begin() + long(i));
	}
	// a block failed (alone and with its copies): kept. A look at the same audio again replaces the earlier one.
	void store(Codec &codec, int id, int P, long abs, long len, const std::vector<double> &llr)
	{
		for (auto it = c.begin(); it != c.end(); ++it) if (it->id == id && it->P == P && std::labs(it->abs - abs) < len / 4) { c.erase(it); break; }
		for (auto it = c.begin(); it != c.end();) if (abs - it->abs > age2()) it = c.erase(it); else ++it;
		C e; e.key = codec.code_key(id); e.id = id; e.P = P; e.abs = abs; e.len = len; e.llr.assign(llr.begin(), llr.end()); e.med = med_abs(e.llr);
		c.push_back(std::move(e));
		while (c.size() > cap2()) c.pop_front();
	}
	// a block was decoded: its stored copies (whatever header they carry) are dropped
	void forget2(Codec &codec, int id, const std::vector<uint8_t> &info)
	{
		const long key = codec.code_key(id);
		bool any = false; for (const auto &e : c) if (e.key == key) { any = true; break; }
		if (!any) return;
		const auto cw = codec.coded_bits(id, info);
		const Basis &B = basis_for(codec, id);
		std::vector<float> a(cw.size()); for (size_t i = 0; i < cw.size(); i++) a[i] = cw[i] ? -1.f : 1.f;
		for (auto it = c.begin(); it != c.end();) {
			int h;
			if (it->key == key && it->llr.size() == a.size() && match(B, a, *it, h) >= z2_min()) { it = c.erase(it); c2_forgot++; }
			else ++it;
		}
	}

	// Memory ARQ at the TONE level for the M-FSK rungs (2026-12-12, GQTOR_CHASE_TONES=1; off by default, receiver
	// only). Each failed look's candidates keep their tone energies (Mfsk::Out::tx) and where they lie in the receive
	// stream; a block that fails alone is decoded with ALL the stored copies that are copies of it, their tone metrics
	// summed (not one earlier copy, and not bit LLRs: MF1 at -21 dB, two copies, 25 of 50 decoded summed as tones
	// against 5 of 50 as bits; four copies at -22, 50 against 26; wip/snr-results/lowsnr-2026-12-12.md). Which stored
	// copies belong to the block is told by the data itself: the same codeword puts energy in the same tone of every
	// symbol, so a true copy's energies correlate with the block's (z = rho sqrt(len), Mfsk::tone_z) and another
	// block's or noise do not (z ~ N(0,1)); copies are added greedily against the running sum while z >= GQTOR_CHASE_Z
	// (default 3). Two candidates whose audio overlaps (the same block seen by successive looks, which come every
	// quarter block while it sits in the buffer) are never combined: that would count one noise twice.
	struct T { int id; long abs, len, sym; std::vector<float> X; double esn, score; };   // sym: one symbol, samples
	std::deque<T> t;
	long base = 0;                                    // absolute stream index of the buffer being decoded (the station sets it)
	bool tones = false;                               // this memory combines at the tone level whatever GQTOR_CHASE_TONES says
	                                                  // (the call scanner's, GQTOR_CALL_MEM)
	size_t cap = kMaxT;                               // copies kept (the call scanner keeps more: it looks every 0.3 s)
	static constexpr size_t kMaxT = 256;              // ~8 copies x 2 looks x 16 candidates (MF1: 11 kB each)
	static bool tones_on() { static const bool o = [] { const char *v = SIGNUM_KNOB("GQTOR_CHASE_TONES"); return v && std::atoi(v) != 0; }(); return o; }
	static double z_min() { static const double z = [] { const char *v = SIGNUM_KNOB("GQTOR_CHASE_Z"); return v ? std::atof(v) : 3.0; }(); return z; }
	// a failed candidate; the same hypothesis already stored (an earlier look at the same audio finds the same start to
	// within a symbol) keeps the better score. Different starts stay apart: the group never combines overlapping ones.
	void add_t(T x)
	{
		for (auto it = t.begin(); it != t.end(); ++it)
			if (it->id == x.id && std::labs(it->abs - x.abs) < x.sym) { if (it->score >= x.score) return; t.erase(it); break; }
		t.push_back(std::move(x));
		while (t.size() > cap) t.pop_front();
	}
	// the stored copies to combine with a candidate at stream position abs (indices into t, in the order chosen)
	std::vector<size_t> group(int id, long abs, long len, const std::vector<float> &X) const
	{
		std::vector<size_t> sel;
		std::vector<long> at{abs};
		std::vector<double> S(X.size());
		for (size_t i = 0; i < X.size(); i++) S[i] = double(X[i]) - 1.0;
		for (;;) {
			double bz = -1e300; size_t bi = t.size();
			for (size_t i = 0; i < t.size(); i++) {
				if (t[i].id != id || t[i].X.size() != X.size()) continue;
				bool clash = false; for (long a : at) if (std::labs(t[i].abs - a) < len) { clash = true; break; }
				if (clash) continue;
				const double z = ::gqtor::Mfsk::tone_z(S, t[i].X);
				if (z > bz) { bz = z; bi = i; }
			}
			if (bi >= t.size() || bz < z_min()) break;
			sel.push_back(bi); at.push_back(t[bi].abs);
			for (size_t i = 0; i < S.size(); i++) S[i] += double(t[bi].X[i]) - 1.0;
		}
		return sel;
	}
	// a block was decoded: drop every stored copy of it (energy in its tones: z > 5; noise or another block ~N(0,1))
	void forget(int id, const std::vector<int> &data_tones, int M)
	{
		for (auto it = t.begin(); it != t.end();) {
			if (it->id == id && it->X.size() == data_tones.size() * size_t(M)) {
				double acc = 0; for (size_t d = 0; d < data_tones.size(); d++) acc += double(it->X[d * size_t(M) + size_t(data_tones[d])]) - 1.0;
				if (acc / std::sqrt(double(data_tones.size())) > 5.0) { it = t.erase(it); continue; }
			}
			++it;
		}
	}
};   // pilotP: the spacing that decoded (0 = the rung's own); rho/gap: the first block's pilot coherence (Phy::RxOut), set even when nothing decoded   // id = the rung the burst decoded at (for rung-change trial-decode)
// GQTOR_OFDM_FIRST (see find_decode_burst_auto): the station's hint for this decode (thread-local, set on the decoding
// thread like blank_phase): the peer's last burst was at an OFDM rung.
// GQTOR_REM_MISS (2026-12-18): the station's reader of a decoded block's own count of the blocks of its burst after it
// (the frame header's kBurstRemCap field; -1: none, e.g. an ack, or a frame of a peer without it). Thread-local, set by
// the station on the decoding thread for one decode. With it the decoder knows where a burst ends.
inline std::function<int(const std::vector<uint8_t> &, int)> &burst_rem_reader() { static thread_local std::function<int(const std::vector<uint8_t> &, int)> f; return f; }
inline bool rem_miss_on() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_REM_MISS"); return e ? std::atoi(e) != 0 : true; }(); return v; }
inline bool &ofdm_first_hint() { static thread_local bool v = false; return v; }
// GQTOR_LONGCP: this receiver has asked the peer for the long cyclic prefix (thread-local, set by the station on the
// decoding thread like ofdm_first_hint): a burst whose prefix cfo_fix cannot read is tried with that one first.
inline bool &long_cp_asked() { static thread_local bool v = false; return v; }
// The idle call listener's gate (2026-12-14, GQTOR_SCAN_GATE, on by default; =0 off). The station marks its listener's
// looks (scan_look(), thread-local, set on the decoding thread). In them every M-FSK candidate (each call rung,
// suppressed and raw audio) is acquired first and given its presence z (Mfsk::presence_z). Decoded: the first rung's
// best-z candidate and any at GQTOR_SCAN_Z (default 8) or above, at once as they are scored, then the GQTOR_SCAN_TOPK
// (default 1) best of the rest. A fixed z threshold alone lost frames near the floor: under static the look's other
// starts sometimes read z 5-10, and a weak real frame 4. But the real frame is the most frame-like thing in its look,
// so ranking by z keeps it. Measured (docs/md/gqtor.md, "The idle listener's presence gate"): 0 of 153 CALL frames
// lost in replay; idle CPU of two stations on a Pi 4 under heavy static 250-291 % -> 148-169 % with GQTOR_SCAN_GRID.
// GQTOR_CFAR_LOG=1: every candidate's z logged ("[cfar] ..."), decoded or not (replay tooling; computes z in any look).
inline bool &scan_look() { static thread_local bool v = false; return v; }
inline bool scan_gate() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_SCAN_GATE"); return !e || std::atoi(e) != 0; }(); return v; }
inline int scan_topk() { static const int v = [] { const char *e = SIGNUM_KNOB("GQTOR_SCAN_TOPK"); return e ? std::max(0, std::atoi(e)) : 1; }(); return v; }
inline double scan_z() { static const double v = [] { const char *e = SIGNUM_KNOB("GQTOR_SCAN_Z"); return e ? std::atof(e) : 8.0; }(); return v; }
// The plan a gated look decodes by: per (rung, suppressed audio) the acquisition's candidates, their z, and which to decode
struct ScanPlan {
	struct E { int id = 0; bool bl = false; std::vector<::gqtor::Mfsk::Cand> cs; std::vector<double> z, lam, med, sc; std::vector<char> allow; };
	std::vector<E> e;
	const E *find(int id, bool bl) const { for (const auto &x : e) if (x.id == id && x.bl == bl) return &x; return nullptr; }
};
inline const ScanPlan *&scan_plan() { static thread_local const ScanPlan *p = nullptr; return p; }
inline long &scan_base() { static thread_local long v = std::numeric_limits<long>::min(); return v; }   // the look's window start in the stream
// GQTOR_SCAN_GRID (on by default; =0 off): the listener's looks reuse the spectrogram rows of the look before (see
// find_decode_burst_auto)
inline bool scan_grid() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_SCAN_GRID"); return !e || std::atoi(e) != 0; }(); return v; }
// marks the looks on this thread as the idle listener's for the scope (the station's listener job)
struct ScanMark {
	explicit ScanMark(long base) { scan_look() = true; scan_base() = base; }
	~ScanMark() { scan_look() = false; scan_base() = std::numeric_limits<long>::min(); }
	ScanMark(const ScanMark &) = delete; ScanMark &operator=(const ScanMark &) = delete;
};
inline bool cfar_log() { static const bool v = [] { const char *e = SIGNUM_KNOB("GQTOR_CFAR_LOG"); return e && std::atoi(e) != 0; }(); return v; }
inline bool ofdm_first_on() { static const bool o = [] { const char *e = SIGNUM_KNOB("GQTOR_OFDM_FIRST"); return !e || std::atoi(e) != 0; }(); return o; }
// GQTOR_PROF stage timers (thread-local: each decode thread its own)
inline int &prof_depth() { static thread_local int d = 0; return d; }
inline std::array<double, 9> &prof_acc() { static thread_local std::array<double, 9> a{}; return a; }
struct ProfStage {
	int k; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
	explicit ProfStage(int kk) : k(kk) {}
	~ProfStage() { prof_acc()[size_t(k)] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
};
// One burst at an M-FSK floor rung (2026-12-07, S/N floor redesign): no chirp needed. The first block is found from
// its own sync symbols anywhere in the buffer (Mfsk::acquire: the K best starts, GQTOR_MFSK_TOPK, default 3, each
// judged by the LDPC and `valid`, the frame CRC); the blocks after it follow at a block length, each searched
// +-40 samples (clock drift) around the first one's frequency. The strongest failed candidate's soft bits go to
// the chase memory, and a later copy is tried with each.
inline DecodedBurst fsk_decode_burst(Framer &fr, int id, const std::vector<float> &fb, int maxblocks,
                                     const std::function<bool(const std::vector<uint8_t> &, int)> &valid, ChaseMemory *cm,
                                     std::vector<::gqtor::Mfsk::AcqGrid> *grids = nullptr, const FskAnchor *an = nullptr,
                                     OffsetMemory *fm = nullptr, bool fbl = false)
{
	DecodedBurst r; r.id = id;
	const ModeDef *m = mode(id);
	if (!m || !is_fsk(*m)) return r;
	const ::gqtor::Mfsk phy = Codec::fsk_phy(*m);
	const int ncoded = fr.codec.code_n(id);
	const long fbody = fr.frame_body(id);
	if (fbody <= 0 || ncoded <= 0 || long(fb.size()) < fbody) return r;
	static const int K = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_TOPK"); return e ? std::max(1, std::atoi(e)) : 3; }();
	static const bool bd = SIGNUM_KNOB("GQTOR_BLKDBG") != nullptr;
	// the first row on the receive stream's row grid when the rows are kept by stream position (GQTOR_SCAN_GRID)
	const long gab = ::gqtor::Mfsk::abs_base(), gstep = phy.acq_step();
	long gfrom = gab == ::gqtor::Mfsk::kNoAbs ? 0 : ((-gab) % gstep + gstep) % gstep;
	// GQTOR_FSK_INCR (OffsetMemory::FskSeen): only the starts an earlier look could not yet score, and not before a step
	// of new audio has come
	const int incr = fm ? OffsetMemory::fsk_incr() : 0;
	const std::pair<int, bool> skey{id, fbl};
	if (incr) {
		const auto it = fm->fsk_seen.find(skey);
		if (it != fm->fsk_seen.end() && it->second.base <= fm->base && it->second.end > fm->base) {
			const long done_to = std::min(long(fb.size()), it->second.end - fm->base);   // the buffer up to here was acquired before
			if ((incr & 2) && long(fb.size()) - done_to < long(OffsetMemory::fsk_step() * double(fbody))) { r.consumed = std::max(0L, long(fb.size()) - fbody); return r; }
			if (incr & 1) {
				const long m0 = done_to - fbody - 2 * gstep;
				if (m0 > gfrom) gfrom += (m0 - gfrom) / gstep * gstep;   // on the same row grid
			}
		}
	}
	// the spectrogram is shared by every candidate with the same window length (a rung and its short frame)
	// a gated listener look (scan_plan()): its candidates were acquired and judged already
	const ScanPlan::E *pe = scan_plan() ? scan_plan()->find(id, fbl) : nullptr;
	const ::gqtor::Mfsk::AcqGrid *gp = nullptr;
	if (grids && !pe) {
		for (const auto &g : *grids) if (g.N == phy.N && g.ny == long(fb.size()) && g.from == gfrom) gp = &g;
		if (!gp) { ProfStage pg(6); grids->push_back(phy.grid(fb.data(), long(fb.size()), gfrom, phy.fmax)); gp = &grids->back(); }
	}
	// GQTOR_CHASE_CANDS=<n> (tone-level memory only, default = the decoded top K): a failed look also keeps the tone
	// energies of its next best acquisition candidates, undecoded (Mfsk::tones_at), for the memory to choose from: at
	// the depths where copies are combined the true start is often not among a look's best three.
	static const int KX = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE_CANDS"); return e ? std::max(0, std::atoi(e)) : 0; }();
	const int Kacq = cm && (ChaseMemory::tones_on() || cm->tones) ? std::max(K, KX) : K;
	::gqtor::Mfsk::AcqGrid lg;
	if (!gp && !pe) { ProfStage pg(6); lg = phy.grid(fb.data(), long(fb.size()), gfrom, phy.fmax); gp = &lg; }
	auto cs = pe ? pe->cs : [&] { ProfStage pa(7); return phy.acquire(ncoded, *gp, Kacq); }();
	std::vector<::gqtor::Mfsk::Cand> cs_extra;
	if (int(cs.size()) > K) { cs_extra.assign(cs.begin() + K, cs.end()); cs.resize(size_t(K)); }
	// the anchored search's candidates first (FskAnchor), then the full search's that are not the same hypothesis
	if (an && (an->f_ok || an->t_ok) && gp) {
		::gqtor::Mfsk::Win w;
		if (an->f_ok) { w.f_lo = an->f - fsk_anchor_fw(); w.f_hi = an->f + fsk_anchor_fw(); }
		if (an->t_ok) { w.t_lo = an->t_lo; w.t_hi = an->t_hi; }
		auto ca = phy.acquire(ncoded, *gp, Kacq, &w);
		auto same = [&](const ::gqtor::Mfsk::Cand &a, const ::gqtor::Mfsk::Cand &b) { return std::labs(a.start - b.start) < phy.S() / 2 && std::fabs(a.foff - b.foff) < phy.spacing() / 2; };
		std::vector<::gqtor::Mfsk::Cand> head, extra;
		for (size_t i = 0; i < ca.size(); i++) (int(i) < K ? head : extra).push_back(ca[i]);
		auto add = [&](std::vector<::gqtor::Mfsk::Cand> &to, const ::gqtor::Mfsk::Cand &c) {
			for (const auto &x : head) if (same(x, c)) return;
			for (const auto &x : extra) if (same(x, c)) return;
			to.push_back(c);
		};
		for (const auto &c : cs) add(head, c);
		for (const auto &c : cs_extra) add(extra, c);
		cs = std::move(head); cs_extra = std::move(extra);
	}
	if (bd) { double e = 0; for (float v : fb) e += double(v) * v; std::fprintf(stderr, "[blk] fsk id %d: buffer %zu, block %ld, %zu candidates, best score %.2f, rms %.1f\n", id, fb.size(), fbody, cs.size(), cs.empty() ? 0.0 : cs[0].score, std::sqrt(e / double(std::max<size_t>(1, fb.size())))); }
	const bool tc = cm && (ChaseMemory::tones_on() || cm->tones);   // memory ARQ at the tone level (ChaseMemory::T) instead of bit LLR pairs
	std::vector<const std::vector<double> *> prior;
	if (cm && !tc) for (const auto &x : cm->e) if (x.id == id) prior.push_back(&x.llr);
	double fc = 0; long pos = -1;
	std::vector<double> fail_llr;
	std::vector<ChaseMemory::T> fails;
	// the data symbols' tones of a decoded codeword (ChaseMemory::forget)
	auto data_tones = [&](const std::vector<uint8_t> &cw) {
		std::vector<int> d; const std::vector<int> all = phy.tones(cw); const std::vector<char> sm = phy.sync_map(int(all.size()));
		for (size_t s = 0; s < all.size(); s++) if (!sm[s]) d.push_back(all[s]);
		return d;
	};
	// GQTOR_CHASE_ALLBLK=1 (2026-12-13, with the tone-level memory): the blocks of a burst after (and before) the one
	// acquired keep their tones when they fail and are decoded with their stored copies too; before, only a look's
	// acquired candidates did, so a floor burst of 2-3 blocks whose first decoded never combined the others.
	static const bool allblk = [] { const char *e = SIGNUM_KNOB("GQTOR_CHASE_ALLBLK"); return e && std::atoi(e) != 0; }();
	const bool tcb = tc && allblk;
	auto mem_more = [&](Codec::Rx &o, long found) -> bool {       // a block found by the walk: combine, keep, or forget
		if (!tcb || o.tx.empty()) return false;
		bool good = false;
		const std::vector<size_t> g = cm->group(id, cm->base + found, fbody, o.tx);
		if (!g.empty()) {
			std::vector<std::pair<const std::vector<float> *, double>> copies{{&o.tx, o.esn}};
			for (size_t i : g) copies.push_back({&cm->t[i].X, cm->t[i].esn});
			const auto o2 = fr.codec.decode_fsk_tones(id, copies);
			if (bd) std::fprintf(stderr, "[blk] fsk id %d walk tone chase over %zu copies: ok %d\n", id, copies.size(), int(o2.ok));
			if (o2.ok && (!valid || valid(o2.info, id))) {
				o.ok = true; o.info = o2.info; o.cw = o2.cw; good = true; r.chased += int(g.size());
				std::vector<size_t> gs(g); std::sort(gs.rbegin(), gs.rend());
				for (size_t i : gs) cm->t.erase(cm->t.begin() + long(i));
			}
		}
		return good;
	};
	auto mem_after = [&](Codec::Rx &o, long found, bool good) {
		if (!tcb) return;
		if (good && !o.cw.empty()) cm->forget(id, data_tones(o.cw), phy.M);
		if (!good && !o.tx.empty() && found >= 0 && found + fbody <= long(fb.size())) cm->add_t({id, cm->base + found, fbody, long(phy.S()), std::move(o.tx), o.esn, 0.0});
	};
	for (size_t ci = 0; ci < cs.size(); ci++) {
		if (cs[ci].score < 1.0) continue;                  // silence (our own muted receiver): nothing to decode
		// GQTOR_FSK_NOREDO=1: a candidate an earlier look decoded on the same audio and failed is not decoded again
		// (=2: decoded anyway, and the outcome logged, to measure what skipping would lose). OffsetMemory::fsk_fail.
		const int nr = fm ? OffsetMemory::noredo() : 0;
		const long cabs = fm ? fm->base + cs[ci].start : 0;
		const bool seen = nr > 0 && fm->fsk_failed(id, cabs, cs[ci].foff, fbl, phy.S(), phy.spacing());
		if (seen && nr == 1) continue;
		// GQTOR_SCAN_GATE: a listener look's plan says which candidates to decode (GQTOR_CFAR_LOG: z logged)
		double pz = 1e9, plam = 0, pmed = 0, psc = 0;
		if (pe && ci < pe->z.size()) { pz = pe->z[ci]; plam = pe->lam[ci]; pmed = pe->med[ci]; psc = pe->sc[ci]; }
		else if (cfar_log() && gp) pz = phy.presence_z(ncoded, *gp, cs[ci], &plam, &pmed, &psc);
		if (pe && ci < pe->allow.size() && !pe->allow[ci]) {
			if (cfar_log()) std::fprintf(stderr, "[cfar] id %d bl %d cand %zu score %.2f lam %.4f med %.4f sc %.4f z %.2f gated\n", id, int(fbl), ci, cs[ci].score, plam, pmed, psc, pz);
			continue;
		}
		double foff = 0, sy = 0; long found = cs[ci].start;
		ProfStage pd(8);
		auto o = fr.codec.decode_fsk(id, fb.data(), long(fb.size()), cs[ci].start, phy.acq_step() + 2, cs[ci].foff, phy.spacing() / 4 * 1.5, foff, found,
		                             cm && !tc && !prior.empty() ? &prior : nullptr, cm != nullptr, &sy);
		bool good = o.ok && (!valid || valid(o.info, id));
		if (!good && tc && !o.tx.empty()) {
			const std::vector<size_t> g = cm->group(id, cm->base + found, fbody, o.tx);
			if (!g.empty()) {
				std::vector<std::pair<const std::vector<float> *, double>> copies{{&o.tx, o.esn}};
				for (size_t i : g) copies.push_back({&cm->t[i].X, cm->t[i].esn});
				const auto o2 = fr.codec.decode_fsk_tones(id, copies);
				if (bd) std::fprintf(stderr, "[blk] fsk id %d cand %zu tone chase over %zu copies: ok %d\n", id, ci, copies.size(), int(o2.ok));
				if (o2.ok && (!valid || valid(o2.info, id))) {
					o.ok = true; o.info = o2.info; o.cw = o2.cw; good = true; r.chased += int(g.size());
					std::vector<size_t> gs(g); std::sort(gs.rbegin(), gs.rend());
					for (size_t i : gs) cm->t.erase(cm->t.begin() + long(i));
				}
			}
		}
		if (good && tc && !o.cw.empty()) cm->forget(id, data_tones(o.cw), phy.M);
		if (!good && tc && !o.tx.empty()) fails.push_back({id, cm->base + found, fbody, long(phy.S()), std::move(o.tx), o.esn, cs[ci].score});
		if (bd) std::fprintf(stderr, "[blk] fsk id %d cand %zu score %.2f ok %d good %d esn0 %.1f foff %.1f at %ld\n", id, ci, cs[ci].score, int(o.ok), int(good), o.snr_db, foff, found);
		if (cfar_log()) std::fprintf(stderr, "[cfar] id %d bl %d cand %zu score %.2f lam %.4f med %.4f sc %.4f z %.2f good %d esn0 %.1f\n", id, int(fbl), ci, cs[ci].score, plam, pmed, psc, pz, int(good), o.snr_db);
		if (nr == 2 && seen) std::fprintf(stderr, "[redo] fsk id %d abs %ld bl %d good %d\n", id, cabs, int(fbl), int(good));
		if (nr > 0 && !good && !seen && cs[ci].start + fbody <= long(fb.size())) fm->add_fsk_fail(id, cabs, cs[ci].foff, fbl);
		if (good) {
			if (o.chase >= 0) {
				const std::vector<double> *used = prior[size_t(o.chase)];
				for (auto it = cm->e.begin(); it != cm->e.end(); ++it) if (&it->llr == used) { cm->e.erase(it); break; }
				r.chased++;
			}
			Decoded d; d.ok = true; d.info = o.info; d.consumed = found + fbody; d.corr = cs[ci].score; d.snr_db = o.snr_db; d.snr_rob = o.snr_rob; d.idx = 0;
			r.blocks.push_back(std::move(d)); r.corr = cs[ci].score;
			fc = foff; pos = found + fbody; r.cfo = foff;
			break;
		}
		if (ci == 0 && cm && !tc && !o.llr.empty()) fail_llr = std::move(o.llr);
	}
	if (incr) { if (r.blocks.empty()) fm->fsk_seen[skey] = {fm->base, fm->base + long(fb.size())}; else fm->fsk_seen.erase(skey); }
	if (r.blocks.empty()) {
		if (cm && !fail_llr.empty()) cm->add(id, std::move(fail_llr));
		if (tc) {
			for (const auto &c : cs_extra) {
				if (c.score < 1.0) continue;
				double esn = 0; std::vector<float> X = phy.tones_at(ncoded, fb.data(), long(fb.size()), c.start, c.foff, esn);
				fails.push_back({id, cm->base + c.start, fbody, long(phy.S()), std::move(X), esn, c.score});
			}
			for (auto &f : fails) cm->add_t(std::move(f));
		}
		r.consumed = std::max(0L, long(fb.size()) - fbody);
		return r;
	}
	// Blocks BEFORE the one acquired (multi-block bursts, GQTOR_MF_WINDOW): when a look comes late the buffer holds
	// several blocks and the acquisition may lock onto a later one; walk back a block at a time so the earlier ones
	// are not skipped (they would be resent). Stops at the buffer start or after kMiss failures.
	{
		long bpos = pos - 2 * fbody; int bmiss = 0, nb = 0;
		std::vector<Decoded> before;
		while (bpos >= -40 && int(r.blocks.size() + before.size()) < maxblocks) {
			double foff = 0, sy = 0; long found = std::max(0L, bpos);
			auto o = fr.codec.decode_fsk(id, fb.data(), long(fb.size()), std::max(0L, bpos), 40, fc, 4.0, foff, found, nullptr, tcb, &sy);
			if (bd) std::fprintf(stderr, "[blk] fsk id %d back %d ok %d esn0 %.1f at %ld\n", id, ++nb, int(o.ok), o.snr_db, found);
			bool bgood = o.ok && (!valid || valid(o.info, id));
			if (!bgood) bgood = mem_more(o, found);
			mem_after(o, found, bgood);
			if (bgood) {
				Decoded d; d.ok = true; d.info = o.info; d.consumed = found + fbody; d.corr = r.corr; d.snr_db = o.snr_db; d.snr_rob = o.snr_rob; d.idx = -1;
				before.push_back(std::move(d)); bmiss = 0; bpos = found - fbody;
			} else { if (++bmiss >= 2) break; bpos -= fbody; }
		}
		if (!before.empty()) r.blocks.insert(r.blocks.begin(), std::make_move_iterator(before.rbegin()), std::make_move_iterator(before.rend()));
	}
	long end = pos; int miss = 0;
	static const int kMiss = [] { const char *e = SIGNUM_KNOB("GQTOR_MISS"); return e ? std::max(1, std::atoi(e)) : 2; }();
	for (int b = 1; b < maxblocks; b++) {
		if (pos + fbody > long(fb.size()) + 64) break;
		double foff = 0, sy = 0; long found = pos;
		auto o = fr.codec.decode_fsk(id, fb.data(), long(fb.size()), pos, 40, fc, 4.0, foff, found, nullptr, tcb, &sy);
		if (bd) std::fprintf(stderr, "[blk] fsk id %d b %d ok %d esn0 %.1f foff %.1f at %ld (%+ld)\n", id, b, int(o.ok), o.snr_db, foff, found, found - pos);
		bool fgood = o.ok && (!valid || valid(o.info, id));
		if (!fgood) fgood = mem_more(o, found);
		mem_after(o, found, fgood);
		if (!fgood) { if (++miss >= kMiss) break; pos += fbody; continue; }
		miss = 0;
		Decoded d; d.ok = true; d.info = o.info; d.consumed = found + fbody; d.corr = r.corr; d.snr_db = o.snr_db; d.snr_rob = o.snr_rob; d.idx = b;
		r.blocks.push_back(std::move(d));
		pos = found + fbody; end = pos;
	}
	r.pilotP = 0; r.consumed = std::min(end, long(fb.size())); r.rho = 1.0; r.gap = 0;
	return r;
}

// GQTOR_TCENTER (hiphy, 2026-12-13; on by default since 2026-12-17, with GQTOR_CFO_RX): the DFT window is placed on the channel's
// delay spread, not on the path the chirp found. The window starts kCP/2 early (the timing advance), so any path
// within +-1.25 ms of the found one is inside the prefix; a longer spread (the simulator's noisy urban: 2 ms, NVIS:
// 3 ms, real NVIS often 1-3 ms) put the other path partly in the neighbouring symbol, an interference floor no S/N
// removes (NVIS: about 8 dB SINR at any S/N, so nothing above SL8 decoded). The pilot rows of the burst's first block
// give the delay profile (Phy::delay_arc); the window moves by the distance from the profile's centre to the middle of
// the prefix (at most a prefix, and only when the profile stands well clear of the noise). Receiver only.
// (A mode 2, the lead pilot row only, lost everywhere but NVIS on 2026-12-14 and was removed.)
inline bool tcenter_on() { static const bool o = [] { const char *e = SIGNUM_KNOB("GQTOR_TCENTER"); return e ? std::atoi(e) != 0 : true; }(); return o; }
// spread_out (out, when not null): the share of the delay profile's power outside the best 2.75 ms window
// (Phy::delay_arc's outside); left alone when the profile does not stand clear of the noise.
inline long tcenter_shift(Framer &fr, int id, int P, const std::vector<float> &buf, long w0, double *spread_out = nullptr)
{
	const ModeDef *m = mode(id);
	if (!tcenter_on() || !m || is_fsk(*m) || m->carriers < 8 || w0 < 0) return 0;
	::gqtor::Phy ph; ph.nc = m->carriers; ph.pilotP = fr.codec.spacing(id, P); ph.cp = Codec::cp_of(P); ph.dfts = Codec::dfts_of(*m);
	const int nsym = (fr.codec.code_n(id) * std::max(1, fr.codec.cws_of(id)) + m->bits - 1) / m->bits;
	int np; std::vector<int> ppos; std::vector<std::pair<int, int>> dmap; ph.layout(nsym, np, ppos, dmap);
	if (w0 + long(np) * ph.stride() > long(buf.size())) return 0;
	const auto tabsp = ph.table_sp(np * ph.stride(), ::gqtor::Phy::rx_foff()); const auto &tab = *tabsp;
	auto rows_at = [&](long w) {
		std::vector<std::vector<std::complex<double>>> z;
		for (int pp : ppos) {
			std::vector<std::complex<double>> row(static_cast<size_t>(ph.nc));
			for (int k = 0; k < ph.nc; k++) { std::complex<double> a = 0;
				for (int i = 0; i < ::gqtor::Phy::kBody; i++) { const int idx = pp * ph.stride() + ph.cp + i; a += double(buf[size_t(w + idx)]) * std::conj(tab[size_t(k)][size_t(idx)]); }
				row[size_t(k)] = a; }
			for (int k = 0; k < ph.nc; k++) row[size_t(k)] *= std::conj(ph.pilot(k));
			z.push_back(std::move(row));
		}
		return z;
	};
	const auto zp = rows_at(w0);
	double tc = 0, T = 0;
	static const double kmin = [] { const char *e = SIGNUM_KNOB("GQTOR_TCENTER_MIN"); return e ? std::atof(e) : 20.0; }();
	double outside = 0;
	if (::gqtor::Phy::delay_arc(zp, tc, T, 6.0, 1.0, 0.5, &outside) < kmin) return 0;
	if (spread_out) *spread_out = outside;
	double d = tc - 1000.0 * (ph.cp / 2) / ::gqtor::Phy::kFs;   // ms from the prefix's middle
	if (d > 5.0) d -= 10.0;
	const long sh = std::lround(d * ::gqtor::Phy::kFs / 1000.0);
	{ static const bool dbg = SIGNUM_KNOB("GQTOR_TCENTER_DBG") != nullptr; if (dbg) std::fprintf(stderr, "[tc] tc %.2f T %.2f shift %ld\n", tc, T, sh); }
	// GQTOR_TCENTER_DEAD (default 4): a shift of this many samples or fewer is not made. A channel with no delay spread
	// reads +-1-4 samples of jitter, the default window already has kCP/2 of slack each side, and making those shifts
	// cost clean 25 dB 3-4 % on links (20 seeds: +3.2 % +-1.5 % with the dead band; NVIS and residential unchanged
	// within the spread, 40 seeds).
	static const long dead = [] { const char *e = SIGNUM_KNOB("GQTOR_TCENTER_DEAD"); return e ? std::atol(e) : 4L; }();
	if (std::labs(sh) <= dead) return 0;
	const long shc = std::max(-long(ph.cp), std::min(long(ph.cp), sh));
	// GQTOR_TC_VERIFY (2026-12-25; 0 = off): the shift is refused if the pilot rows at the moved window are explained
	// clearly worse by their paths (Phy::delay_paths: the share of the rows' power its peak removal takes out) than at the
	// window as found. A window off the channel puts part of each symbol into its neighbour, power no path explains,
	// so the share is highest where the window holds the channel, for one path or several. The arc above misreads at
	// high S/N: one path's Dirichlet sidelobes read as a 4-6 ms spread, and rows that are not all alike as equal
	// "paths" 2.5 ms apart; on a clean 35 dB channel it moved the window -14 and +20 samples (simulator: the first
	// SL13 burst read 19-25 dB where the rest read 26-27 and the advice dropped the link three rungs; a later SL13
	// burst moved 20 samples was lost whole).
	static const bool verify = [] { const char *e = SIGNUM_KNOB("GQTOR_TC_VERIFY"); return !e || std::atoi(e) != 0; }();
	if (verify && w0 + shc >= 0 && w0 + shc + long(np) * ph.stride() <= long(buf.size())) {
		double q0 = 0, q1 = 0, ta = 0, tb = 0;
		::gqtor::Phy::delay_paths(zp, ta, tb, 1.0, 0.5, &q0);
		::gqtor::Phy::delay_paths(rows_at(w0 + shc), ta, tb, 1.0, 0.5, &q1);
		// GQTOR_TC_VERIFY_TOL (default 0.03): the shift is refused only when it CLEARLY explains less. On NVIS the arc's
		// shifts are mostly right and the share moves a little either way (refused by 0.007-0.02, a link 28 % slower
		// from three such refusals); the misreads on a clean channel lost 0.04-0.33.
		static const double tol = [] { const char *e = SIGNUM_KNOB("GQTOR_TC_VERIFY_TOL"); return e ? std::max(0.0, std::atof(e)) : 0.03; }();
		{ static const bool dbg = SIGNUM_KNOB("GQTOR_TCENTER_DBG") != nullptr; if (dbg) std::fprintf(stderr, "[tc] verify shift %ld: explained %.4f -> %.4f%s\n", shc, q0, q1, q1 >= q0 - tol ? "" : " (not made)"); }
		if (q1 < q0 - tol) return 0;
	}
	return shc;
}

inline DecodedBurst find_decode_burst_auto(Framer &fr, const std::vector<int> &ids, const std::vector<float> &buf_in, int maxblocks,
                                           const std::function<bool(const std::vector<uint8_t> &, int)> &valid = {}, bool dense_first = false,
                                           LineMemory *lm = nullptr, ChaseMemory *cm = nullptr, OffsetMemory *om = nullptr);
inline DecodedBurst find_decode_burst(Framer &fr, int id, const std::vector<float> &buf_in, int maxblocks)
{
	{ const ModeDef *m = mode(id); if (m && is_fsk(*m)) return find_decode_burst_auto(fr, std::vector<int>{id}, buf_in, maxblocks); }
	std::vector<float> buf = rx_mitigate(buf_in);
	const int R = fr.pre_reps(id);
	const long pre = fr.pre_len(id), body = fr.frame_body(id), need = pre + body;
	DecodedBurst r;
	r.cfo = R > 1 ? 0.0 : cfo_fix(fr, buf);   // a train: no offset fix yet (it reads one chirp's prefixes)
	if (body <= 0 || long(buf.size()) < need) return r;
	std::vector<float> tmpl = fr.chirp();
	double te = 0; for (float v : tmpl) te += double(v) * v;
	const long last = long(buf.size()) - need;
	double best = 0; long bestoff = -1;
	if (R > 1) chirp_search_train(buf, tmpl, te, fr.pre_n, R, last, best, bestoff);
	else chirp_search(buf, tmpl, te, pre, last, best, bestoff);
	r.corr = best;
	if (best < (R > 1 ? train_min() : chirp_min()) || bestoff < 0) { r.consumed = std::max(0L, long(buf.size()) - need); return r; }
	long pos = bestoff + pre;
	// Timing advance: demodulate each symbol a little EARLY inside its cyclic prefix. With multipath the chirp
	// can lock onto a later path; the earlier path then reaches into the next symbol and the inter-symbol
	// interference is an error floor that no SNR removes (64-QAM worst). Starting adv samples early keeps every
	// path inside the prefix; the constant phase turn it causes per carrier is taken out by the pilots.
	// Measured 2026-12-05 (atmos residential: 2 paths 1 ms apart, 0.5 Hz): at 22-30 dB SL9 73-77% -> 100% and
	// SL10 50-60% -> 97-100% of blocks; no change on AWGN. Half the prefix: GQTOR_TADV=N overrides (samples).
	static const long adv = [] { const char *e = SIGNUM_KNOB("GQTOR_TADV"); return e ? std::atol(e) : long(::gqtor::Phy::kCP / 2); }();
	for (int b = 0; b < maxblocks; b++) {
		if (pos + body > long(buf.size())) break;
		const long w0 = std::max(0L, pos - adv);
		std::vector<float> win(buf.begin() + w0, buf.begin() + w0 + body);
		auto o = fr.codec.decode(id, std::move(win));
		if (!o.ok) break;   // a bad / non-converged block ends the burst (go-back-N). Do NOT advance `pos` past
		                    // it: that window is noise past the burst, or the NEXT transmission's chirp, which
		                    // must survive for the next decode. Consuming it here stranded the following burst
		                    // (its blocks carry no chirp of their own), which — with every block wrongly reported
		                    // ok — made the receiver eat whole bursts and the ARQ window barely advance.
		Decoded d; d.ok = true; d.info = o.info; d.consumed = pos + body; d.corr = best; d.snr_db = o.snr_db; d.snr_rob = o.snr_rob;
		r.blocks.push_back(std::move(d));
		pos += fr.pitch(id);
	}
	r.consumed = r.blocks.empty() ? pos : r.blocks.back().consumed;   // (the last block's window end: a row past pos with GQTOR_SHPILOT)
	r.id = id;
	return r;
}

// Per-burst rung detection: find the chirp ONCE, then try each candidate rung (in the order given: most likely
// first) on the first block; the first that decodes (LDPC syndrome + the frame CRC upstream) is the rung the
// sender chose, and the rest of the burst is decoded at it. The sender may then pick any agreed rung for any
// burst with no handshake (a SWITCH handshake lost to a fade left the two ends on different rungs, 2026-12-05).
// `valid(info, id)`: the frame check (CRC) a block must also pass for its rung to be accepted — LDPC convergence
// alone let a wrong rung "decode" a block (the codes of neighbouring rungs share structure), 2026-12-05.
// dense_first: try the dense pilot spacing first (the receiver asked for it); the other spacing is tried too, but
// only on the first candidate rung (the peer's last), so a burst that decodes nowhere costs one extra decode.
inline DecodedBurst find_decode_burst_auto(Framer &fr, const std::vector<int> &ids, const std::vector<float> &buf_in, int maxblocks,
                                           const std::function<bool(const std::vector<uint8_t> &, int)> &valid, bool dense_first,
                                           LineMemory *lm, ChaseMemory *cm, OffsetMemory *om)
{
	DecodedBurst r;
	if (ids.empty()) return r;
	static const bool prof = SIGNUM_KNOB("GQTOR_PROF") != nullptr;
	const auto t0 = std::chrono::steady_clock::now();
	int tries = 0;
	// GQTOR_PROF: the look's time by stage (printed by the top-level call; nested calls add to it): lines (chirp
	// pre-search + line canceller), fsk (M-FSK acquisitions and decodes), cfo (offset fix incl. its suppressor fit),
	// blank (the soft suppressor), chirp (search, train, top-K), dec (OFDM block decodes)
	struct Rep { const bool &on; const std::chrono::steady_clock::time_point &t; int &n; size_t len; DecodedBurst &r;
		Rep(const bool &o, const std::chrono::steady_clock::time_point &tt, int &nn, size_t l, DecodedBurst &rr) : on(o), t(tt), n(nn), len(l), r(rr) { prof_depth()++; }
		~Rep() { if (--prof_depth() == 0 && on) { auto &a = prof_acc();
			std::fprintf(stderr, "[gqprof] auto %zu samp, %d decodes, %d blocks, id %d, %.1f ms; lines %.0f fsk %.0f cfo %.0f blank %.0f chirp %.0f dec %.0f; fsk grid %.0f acq %.0f dec %.0f; of %d reuse %.2f\n", len, n, int(r.blocks.size()), r.id,
			             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(), a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], int(ofdm_first_hint()), ::gqtor::Mfsk::grid_reuse_stat());
			a.fill(0.0); } } } rep{prof, t0, tries, buf_in.size(), r};
	if (const char *dd = prof_depth() == 1 ? SIGNUM_KNOB("GQTOR_DUMPDIR") : nullptr) {    // testing: every buffer the decoder sees (not the nested calls'), for offline replay
		static std::atomic<int> dn{0};
		char fn[256]; std::snprintf(fn, sizeof fn, "%s/buf%d-%03d.f32", dd, int(getpid()), dn++);
		if (FILE *f = std::fopen(fn, "wb")) { std::fwrite(buf_in.data(), 4, buf_in.size(), f); std::fclose(f); }
		std::strcat(fn, ".ids");                          // the candidates and the OFDM-first hint, for an offline replay
		if (FILE *f = std::fopen(fn, "w")) { std::fprintf(f, "%d %ld", int(ofdm_first_hint()), om ? om->base : scan_look() && scan_base() != ::gqtor::Mfsk::kNoAbs ? scan_base() : -1L); for (int id : ids) std::fprintf(f, " %d", id); std::fprintf(f, "\n"); std::fclose(f); }
	}
	std::vector<float> raw0 = rx_mitigate(buf_in);
	// Steady lines (a powerline comb, a carrier) out first: the comb otherwise sums to spikes the blanker takes for
	// static, and it biases the offset estimate. They are learned from quiet band audio (LineMemory: the silence
	// before the chirp when there is any, and the >= 0.1 s of quiet after the burst that told the receiver it had
	// ended), and cancelled over the whole buffer before the offset is corrected, which would move them.
	{
		const long n0 = long(raw0.size());
		ProfStage ps(0);
		if (n0 > 4 * 1024 + long(fr.pre_n)) {
			LineMemory local;
			LineMemory &M = lm ? *lm : local;
			std::vector<float> tmpl0 = fr.chirp();
			double te0 = 0; for (float v : tmpl0) te0 += double(v) * v;
			double b0 = 0; long o0 = -1;
			chirp_search(raw0, tmpl0, te0, fr.pre_n, n0 - fr.pre_n, b0, o0);
			if (b0 >= 0.35 && o0 >= 0) {
				const long s0 = o0 + fr.pre_n, s1 = std::min(n0, s0 + 9600);
				// GQTOR_LC_MED (static-x, 2026-12-16): the burst's and the quiet stretch's power as the MEDIAN of the
				// squared samples, not the mean. Under heavy static (noisy urban: a comb, IMD and clipping on the
				// impulses) the mean of either is mostly static, a quiet stretch read over 0.4 of the burst, the
				// memory learned nothing and the comb stayed in (SL6 at 20 dB: 44 % of blocks, 89 % with the median).
				// Links on noisy urban 25 dB +46 % (18 of 22 seeds), the other channels unchanged; default on.
				static const bool lc_med = [] { const char *e = SIGNUM_KNOB("GQTOR_LC_MED"); return e ? std::atoi(e) != 0 : true; }();
				auto pwr = [&](long a, long b) {   // [a, b) inside raw0; an empty stretch reads 0
					a = std::max(0L, a); b = std::min(b, long(raw0.size()));
					if (b <= a) return 0.0;
					if (lc_med) {
						std::vector<double> q(size_t(b - a));
						for (long i = a; i < b; i++) q[size_t(i - a)] = double(raw0[size_t(i)]) * raw0[size_t(i)];
						std::nth_element(q.begin(), q.begin() + long(q.size() / 2), q.end());
						return q[q.size() / 2];
					}
					double p = 0; for (long i = a; i < b; i++) p += double(raw0[size_t(i)]) * raw0[size_t(i)];
					return p / double(std::max(1L, b - a));
				};
				const double sp = pwr(s0, s1);
				// GQTOR_LC_QSHAPE (2026-12-24): behind a radio's AGC the quiet band is not quieter than the burst: the AGC
				// turns the noise up to the level it holds the burst at, the power test below never passed, the memory
				// learned nothing and the comb stayed in (simulator, urban crashes 15 dB PEP behind a slow AGC: one
				// station learned on 43 of 119 looks and never held more than 2 stretches, against 181 of 215 and 95
				// with no AGC). What an AGC cannot change is the SHAPE of the spectrum: a burst stands over the noise
				// between 500 and 2600 Hz and not in the guard bands beside it (330-440 and 2680-2880 Hz), noise does
				// not. The contrast (median bin power inside over median bin power in the guards; medians, so lines do
				// not count) of the stretch against the contrast of the burst's first 1024 samples is the same test as
				// the power one where there is no AGC, and still works behind one. A stretch passes either test.
				static const int lc_qshape = [] { const char *e = SIGNUM_KNOB("GQTOR_LC_QSHAPE"); return e ? std::atoi(e) : 1; }();   // on since 2026-12-24
				static const double lc_qmin = [] { const char *e = SIGNUM_KNOB("GQTOR_LC_QSHAPE_MIN"); return e ? std::atof(e) : 2.5; }();
				// GQTOR_LC_QSHAPE_PEAK (default 20): and only a stretch whose in-band spectrum is flat-ish, its mean bin power
				// at most this many times its median. Noise an AGC has turned up is broadband (about 1.4, a comb's lines
				// add a few); a stretch of an M-FSK burst has its power in a few tones (hundreds to thousands) and its
				// in-band median is low, so without this the shape test read it as quiet, the memory learned the tones as
				// lines and cancelled them (gqtor_mfsk_silence_test, MF5 at noise -30 dB re peak: 14 of 15 decoded).
				static const double lc_qpeak = [] { const char *e = SIGNUM_KNOB("GQTOR_LC_QSHAPE_PEAK"); return e ? std::atof(e) : 20.0; }();
				double peak_last = 0;                        // the last contrast() call's in-band mean / median
				auto contrast = [&](long a, long b) {        // <= 0: cannot tell. Up to 4 spectra of 1024 samples, back from b
					a = std::max(0L, a); b = std::min(b, long(raw0.size()));
					if (b - a < 480) return 0.0;
					const double bin = 9600.0 / 1024.0;
					std::vector<double> in, gd;
					for (int w = 0; w < 4 && b - a >= (w ? 1024 : 480); w++, b -= 1024) {
						const long a1 = std::max(a, b - 1024);
						const std::vector<double> L = linedetail::log_psd(raw0.data() + a1, b - a1, 1024);
						for (int i = 0; i < int(L.size()); i++) {
							const double f = double(i) * bin;
							if (f >= 520.0 && f <= 2580.0) in.push_back(L[size_t(i)]);
							else if ((f >= 330.0 && f <= 440.0) || (f >= 2680.0 && f <= 2880.0)) gd.push_back(L[size_t(i)]);
						}
					}
					if (in.size() < 16 || gd.size() < 16) return 0.0;
					{ double m = 0; for (double v : in) m += std::exp(v); m /= double(in.size()); std::vector<double> t(in);
					  std::nth_element(t.begin(), t.begin() + long(t.size() / 2), t.end()); peak_last = m / std::max(1e-300, std::exp(t[t.size() / 2])); }
					std::nth_element(in.begin(), in.begin() + long(in.size() / 2), in.end());
					std::nth_element(gd.begin(), gd.begin() + long(gd.size() / 2), gd.end());
					return std::exp(in[in.size() / 2] - gd[gd.size() / 2]);
				};
				const double cb = lc_qshape ? contrast(s0, std::min(s1, s0 + 4096)) : 0.0;
				auto quiet = [&](long a, long b) {           // band audio, not the burst and not our muted receiver
					if (b - a < 480) return false;
					const double p = pwr(a, b);
					if (p < 0.4 * sp && p > 1e-5 * sp) return true;
					if (!lc_qshape || cb < lc_qmin || !(p > 1e-5 * sp)) return false;
					const double cq = contrast(a, b);
					if (SIGNUM_KNOB("GQTOR_LCDBG")) std::fprintf(stderr, "[lcdbg] shape: burst %.1f stretch %.1f\n", cb, cq);
					return cq >= 0.5 && cq < 0.4 * cb && peak_last <= lc_qpeak;   // noise reads ~1; under 0.5 is a tone in a guard band
				};
				if (quiet(std::max(0L, o0 - 1024), o0)) M.add(raw0.data() + std::max(0L, o0 - 1024), std::min(1024L, o0));
				const long t0 = std::max(s1, n0 - 1024);
				if (t0 > s0 + 2 * fr.pre_n && quiet(t0, n0)) M.add(raw0.data() + t0, n0 - t0);
				if (SIGNUM_KNOB("GQTOR_LCDBG")) std::fprintf(stderr, "[lcdbg] n %ld chirp %.2f at %ld, memory %d segs, %zu lines\n", n0, b0, o0, M.segs, M.lines(9600.0).size());
			}
			const std::vector<double> fl = M.lines(9600.0);
			// GQTOR_LC_GAIN (2026-12-24): the lines' strength followed through the buffer (the radio's AGC moves it at
			// every burst edge and static crash); see cancel_known_lines. 0 = one amplitude a line, as before.
			static const int lc_gain = [] { const char *e = SIGNUM_KNOB("GQTOR_LC_GAIN"); return e ? std::atoi(e) : 1; }();   // on since 2026-12-24
			static const double lc_gate = [] { const char *e = SIGNUM_KNOB("GQTOR_LC_GAIN_GATE"); return e ? std::atof(e) : 4.0; }();
			int followed = 0;
			if (!fl.empty()) r.lines = cancel_known_lines(raw0.data(), n0, fl, 9600.0, 300.0, 2900.0, lc_gain != 0, lc_gate, &followed);
			if (SIGNUM_KNOB("GQTOR_LCDBG")) std::fprintf(stderr, "[lcdbg] %d lines out, gain followed in %d stretches\n", r.lines, followed);
		}
	}
	const std::vector<float> pre_cfo = om && om->known() ? raw0 : std::vector<float>();
	// M-FSK candidates decode the audio before the OFDM offset fix (that fix reads OFDM cyclic prefixes, and its
	// whole-carrier step could add 100 Hz to a real offset): they search timing and frequency themselves.
	bool any_fsk = false; for (int id : ids) { const ModeDef *m = mode(id); if (m && is_fsk(*m)) any_fsk = true; }
	if (any_fsk) {
		// Each M-FSK candidate costs an acquisition over the whole buffer: at most GQTOR_MFSK_MAXIDS (default 6) of
		// them, in the caller's order (most likely first).
		static const int maxids = [] { const char *e = SIGNUM_KNOB("GQTOR_MFSK_MAXIDS"); return e ? std::max(1, std::atoi(e)) : 6; }();
		std::vector<int> fids, rest;
		for (int id : ids) { const ModeDef *m = mode(id); if (m && is_fsk(*m)) { if (int(fids.size()) < maxids) fids.push_back(id); } else rest.push_back(id); }
		// GQTOR_OFDM_FIRST (2026-12-13): the OFDM candidates first when the peer's last burst was OFDM (the station sets
		// ofdm_first_hint()), the M-FSK acquisitions only when they decode nothing. Measured (GQTOR_PROF, simulator,
		// noisy urban / NVIS 25 dB, 4 links): the M-FSK acquisitions were 75 % of all decode time (149 of 192 s at the
		// data sender, 221 of 308 s at the receiver), ~0.2 s per second of window, and ran on 2/3 to all looks (the short
		// acks of the floor rung next to the lowest OFDM rung are always candidates), so a look holding an OFDM burst
		// that decodes paid for them before its OFDM decode even began. Run first, a decoded OFDM burst returns without
		// them; one that does not decode costs the OFDM path (a few % of the look) before the acquisitions, as before.
		// Not when the peer is at an M-FSK rung (its frames have no chirp, and the OFDM chirp search reads ~0.6 on them).
		// A/B (simulator, 2026-12-13, paired seeds, 60,000 chars in 200 s, a build VM at load 70-90): noisy urban 25 dB
		// 1,542 -> 1,969 cpm (+426 +/- 335, 11 of 16 better), NVIS 25 dB 1,755 -> 2,651 (+896 +/- 330, 11 of 16), clean
		// 14 dB 34,879 -> 38,293 (+3,414 +/- 923, 8 of 8). The data burst's end to its decode, median / p90: noisy urban
		// 1.37 / 6.40 s -> 0.35 / 2.70 s, NVIS 1.38 / 5.44 -> 0.20 / 1.72, clean 14 dB 0.98 / 1.69 -> 0.40 / 0.81.
		// The cost: an M-FSK frame ahead of a decoded OFDM burst in the same window is not looked for (the peer keys
		// once per turn, so two of its transmissions in one window means one was already missed). GQTOR_OFDM_FIRST=0: off.
		DecodedBurst o1; bool have_o1 = false;
		if (ofdm_first_on() && ofdm_first_hint() && !rest.empty()) {
			o1 = find_decode_burst_auto(fr, rest, buf_in, maxblocks, valid, dense_first, nullptr, cm, om);
			if (!o1.blocks.empty()) return o1;
			have_o1 = true;
		}
		std::vector<float> fsk_raw = raw0, fsk_bl;
		// GQTOR_SCAN_GRID (2026-12-14): the acquisition's rows, and the suppressor's stretches, on the receive stream's
		// own grid (Mfsk::GridPrev), so the rows of audio an earlier look already transformed are reused, for the idle
		// call listener's looks (scan_base(): its window's place in the
		// stream), whose window moves a quarter frame a look and so recomputed four fifths of its rows every time.
		const bool sgrid = scan_look() && scan_grid() && !om && !cm && scan_base() != ::gqtor::Mfsk::kNoAbs;
		const bool gabs = sgrid;
		const long sbase = om ? om->base : cm ? cm->base : sgrid ? scan_base() : ::gqtor::Mfsk::kNoAbs;
		struct AbsSet { long old; explicit AbsSet(long v) : old(::gqtor::Mfsk::abs_base()) { ::gqtor::Mfsk::abs_base() = v; } ~AbsSet() { ::gqtor::Mfsk::abs_base() = old; } }
			absset(gabs ? sbase : ::gqtor::Mfsk::kNoAbs);
		// GQTOR_SCAN_GRID: the listener's looks share one row cache whichever pool thread runs them (they never overlap;
		// the lock only keeps a second station in the same process out of it)
		static std::mutex scan_cache_mx; static std::vector<::gqtor::Mfsk::GridPrev> scan_cache;
		std::unique_lock<std::mutex> scan_cache_lk(scan_cache_mx, std::defer_lock);
		if (sgrid) scan_cache_lk.lock();
		struct CacheSet { std::vector<::gqtor::Mfsk::GridPrev> *old; explicit CacheSet(std::vector<::gqtor::Mfsk::GridPrev> *p) : old(::gqtor::Mfsk::prev_cache()) { ::gqtor::Mfsk::prev_cache() = p; }
			~CacheSet() { ::gqtor::Mfsk::prev_cache() = old; } } cacheset(sgrid ? &scan_cache : ::gqtor::Mfsk::prev_cache());
		const bool bl = [&] { ProfStage pb(3);
			const long ph0 = blank_phase();
			if (gabs && sbase != ::gqtor::Mfsk::kNoAbs) blank_phase() = ((-sbase) % 2048 + 2048) % 2048;
			const bool b = rx_blank_auto(fsk_raw, fsk_bl) > 0;
			blank_phase() = ph0; return b; }();
		// the acquisition's prior (GQTOR_MFSK_ANCHOR): the offset the floor rungs last decoded at (else the OFDM rungs'),
		// and when the peer's burst is due, if the station knows
		FskAnchor an; const FskAnchor *anp = nullptr;
		if (om && fsk_anchor_on()) {
			if (om->fsk_known()) { an.f_ok = true; an.f = om->fsk_value(); }
			else if (om->known()) { an.f_ok = true; an.f = om->value(); }
			if (om->due_lo <= om->due_hi) {
				an.t_lo = std::max(0L, om->due_lo - om->base); an.t_hi = om->due_hi - om->base;
				an.t_ok = an.t_hi >= 0 && an.t_lo < long(raw0.size());
			}
			if (an.f_ok || an.t_ok) anp = &an;
		}
		// GQTOR_SCAN_GATE: an idle listener's look acquires every M-FSK candidate first (each spectrogram once, as the
		// loop below would), gives each its presence z, and decodes only the GQTOR_SCAN_TOPK best and those at
		// GQTOR_SCAN_Z or above (those at once, as they are scored), in the usual order. (The listener has no link
		// memories: no anchor, no incremental acquisition, no chase memory, so the candidates are the ones the loop
		// below would find.)
		ScanPlan plan;
		struct PlanSet { explicit PlanSet(const ScanPlan *p) { scan_plan() = p; } ~PlanSet() { scan_plan() = nullptr; } };
		const bool gated = scan_look() && scan_gate() && !cm && !om && !anp;
		if (gated) {
			ProfStage psf(1);
			std::vector<std::pair<double, std::pair<size_t, size_t>>> rank;
			for (int pass = 0; pass < (bl ? 2 : 1); pass++) {
				const std::vector<float> &fb = pass == 0 && bl ? fsk_bl : fsk_raw;
				std::vector<::gqtor::Mfsk::AcqGrid> pg;
				for (int id : fids) {
					const ModeDef *m = mode(id);
					const ::gqtor::Mfsk phy = Codec::fsk_phy(*m);
					const int ncoded = fr.codec.code_n(id);
					const long fbody = fr.frame_body(id);
					ScanPlan::E e; e.id = id; e.bl = pass == 0 && bl;
					if (fbody > 0 && ncoded > 0 && long(fb.size()) >= fbody) {
						static const int K = [] { const char *ev = SIGNUM_KNOB("GQTOR_MFSK_TOPK"); return ev ? std::max(1, std::atoi(ev)) : 3; }();
						const long gab = ::gqtor::Mfsk::abs_base(), gstep = phy.acq_step();
						const long gfrom = gab == ::gqtor::Mfsk::kNoAbs ? 0 : ((-gab) % gstep + gstep) % gstep;
						const ::gqtor::Mfsk::AcqGrid *g = nullptr;
						for (const auto &x : pg) if (x.N == phy.N && x.ny == long(fb.size()) && x.from == gfrom) g = &x;
						if (!g) { ProfStage pgs(6); pg.push_back(phy.grid(fb.data(), long(fb.size()), gfrom, phy.fmax)); g = &pg.back(); }
						{ ProfStage pa(7); e.cs = phy.acquire(ncoded, *g, K); }
						if (int(e.cs.size()) > K) e.cs.resize(size_t(K));
						for (const auto &c : e.cs) {
							double lam = 0, md = 0, sc = 0;
							const double z = c.score < 1.0 ? -1e9 : phy.presence_z(ncoded, *g, c, &lam, &md, &sc);
							e.z.push_back(z); e.lam.push_back(lam); e.med.push_back(md); e.sc.push_back(sc);
						}
						e.allow.assign(e.cs.size(), 0);
						// Decoded at once, before the other rungs are acquired: a candidate at GQTOR_SCAN_Z or above, and the
						// best-z candidate of the first (most likely) rung on the first audio, which is where the ungated loop
						// starts. Waiting for every rung's spectrogram and z first made the look that holds a call 0.25-0.55 s
						// slower than the 0.1 s the first candidate takes (replay), and set-up ~0.5 s later (build VM); a
						// call near the floor (z under 8) was still answered 0.25 s later. The rest are ranked below.
						std::vector<char> now(e.cs.size(), 0);
						size_t ib = e.cs.size();
						for (size_t i = 0; i < e.cs.size(); i++) if (e.cs[i].score >= 1.0 && (ib == e.cs.size() || e.z[i] > e.z[ib])) ib = i;
						if (plan.e.empty() && ib < e.cs.size()) now[ib] = 1;
						for (size_t i = 0; i < e.cs.size(); i++) {
							if (e.z[i] >= scan_z()) now[i] = 1;
							if (!now[i] && e.cs[i].score >= 1.0) rank.push_back({e.z[i], {plan.e.size(), i}});
						}
						ScanPlan one; one.e.push_back(e);
						bool hot = false;
						for (size_t i = 0; i < e.cs.size(); i++) if (now[i]) { one.e[0].allow[i] = 1; hot = true; }
						if (hot) {
							DecodedBurst f2;
							{ const PlanSet ps1(&one); std::vector<::gqtor::Mfsk::AcqGrid> g1; f2 = fsk_decode_burst(fr, id, fb, maxblocks, valid, nullptr, &g1, anp, om, e.bl); }
							if (!f2.blocks.empty()) { f2.lines = r.lines; f2.blanked = e.bl; return f2; }
						}
					}
					plan.e.push_back(std::move(e));
				}
			}
			std::sort(rank.begin(), rank.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
			for (size_t i = 0; i < rank.size(); i++)
				if (int(i) < scan_topk() || rank[i].first >= scan_z()) plan.e[rank[i].second.first].allow[rank[i].second.second] = 1;
		}
		const PlanSet planset(gated ? &plan : nullptr);
		{ ProfStage psf(1);
		for (int pass = 0; pass < (bl ? 2 : 1); pass++) {
			std::vector<::gqtor::Mfsk::AcqGrid> grids;
			grids.reserve(fids.size());                  // fsk_decode_burst keeps pointers into it
			for (int id : fids) {
				DecodedBurst f2 = fsk_decode_burst(fr, id, pass == 0 && bl ? fsk_bl : fsk_raw, maxblocks, valid, pass == 0 ? cm : nullptr, &grids, anp, om, pass == 0 && bl);
				if (!f2.blocks.empty()) { f2.lines = r.lines; f2.blanked = bl && pass == 0; if (om) om->add_fsk(f2.cfo); return f2; }
			}
		} }
		// Nothing at an M-FSK rung: keep the last (longest) M-FSK block's worth of audio for the next look whatever
		// the OFDM candidates consume (their "no chirp" path consumes all but the shortest OFDM block, which threw
		// away a floor ack that had only begun: 2026-12-07 link tests).
		long keep = 0; for (int id : fids) keep = std::max(keep, long(fr.frame_body(id)));
		const long maxc = std::max(0L, long(raw0.size()) - keep);
		if (rest.empty()) { r.id = ids.front(); r.consumed = maxc; return r; }
		DecodedBurst o = have_o1 ? std::move(o1) : find_decode_burst_auto(fr, rest, buf_in, maxblocks, valid, dense_first, nullptr, cm, om);
		if (o.blocks.empty()) o.consumed = std::min(o.consumed, maxc);
		return o;
	}
	bool cfo_at = false;   // GQTOR_CFO_RX: the offset stays in the audio; the OFDM decodes demodulate at it
	int cp_hint = 0;       // GQTOR_LONGCP: the prefix the burst's rows read as having (cfo_fix)
	{ ProfStage pc(2); r.cfo = cfo_fix(fr, raw0, &cfo_at, &cp_hint); }
	// Round 1 only when round 0 decoded nothing and the link's offset differs from this burst's estimate
	const int rounds = !pre_cfo.empty() && std::fabs(om->value() - r.cfo) > 1.0 ? 2 : 1;
	std::vector<std::pair<int, std::vector<double>>> fails0;
	// GQTOR_DEAD_MEM (OffsetMemory::Dead): the tries an earlier look already made, and failed, on this same chirp
	const int dmem = om && chirp_forced_off() < 0 ? OffsetMemory::dead_mem() : 0;
	static const bool ddbg = SIGNUM_KNOB("GQTOR_DEADDBG") != nullptr;
	OffsetMemory::Dead dprev, dnow; bool have_dprev = false, dkeyed = false;
	for (int round = 0; round < rounds; round++) {
	if (round == 1) { raw0 = pre_cfo; if (!cfo_at) shift_freq(raw0, om->value(), fr.fs); r.cfo = om->value(); r.blocks.clear(); }
	const ::gqtor::Phy::RxFoff rxfo(cfo_at ? r.cfo : 0.0);
	const std::vector<float> &raw = raw0;
	std::vector<float> blanked, gbuf;
	const long nblank = [&] { ProfStage pb(3); return rx_blank_auto(raw, blanked, &gbuf); }();
	const std::vector<float> &buf = nblank > 0 ? blanked : raw;
	// GQTOR_CFO_RX: the chirp search reads a copy turned onto the grid (under an offset a chirp locks early or late)
	std::vector<float> acq_turned;
	if (cfo_at && std::fabs(r.cfo) >= 0.05) { acq_turned = buf; shift_freq(acq_turned, r.cfo, fr.fs); }
	const std::vector<float> &abuf = acq_turned.empty() ? buf : acq_turned;
	r.blanked = nblank;
	// the PHY keeps its interpolation retry on bursts with static in them (GQTOR_CE2_SKIP); cleared on every way out
	struct StaticHint { StaticHint(bool v) { ::gqtor::Phy::rx_static() = v; } ~StaticHint() { ::gqtor::Phy::rx_static() = false; } } static_hint(nblank > 0);
	const long pre = fr.pre_n;
	long minbody = 0;
	for (int id : ids) { const long b = std::min(fr.frame_body(id), fr.frame_body(id, Codec::kDenseP)); if (b > 0 && (minbody == 0 || b < minbody)) minbody = b; }
	if (minbody <= 0 || long(buf.size()) < pre + minbody) { r.id = ids.front(); return r; }
	std::vector<float> tmpl = fr.chirp();
	double te = 0; for (float v : tmpl) te += double(v) * v;
	double best = 0; long bestoff = -1;
	{ ProfStage pch(4); chirp_search(abuf, tmpl, te, pre, long(buf.size()) - (pre + minbody), best, bestoff); }
	if (chirp_forced_off() >= 0) { best = std::max(best, chirp_min()); bestoff = chirp_forced_off(); }   // a top-K retry
	r.corr = best; r.id = ids.front();
	r.chirp_at = best >= chirp_min() ? bestoff : -1;
	r.corr_at = bestoff;
	// A slow rung's burst starts with a chirp TRAIN (Framer::pre_reps): searched as one when such a rung is a
	// candidate, and its blocks start after the whole train. A single chirp found inside a train is one of R.
	int trainR = 1; for (int id : ids) trainR = std::max(trainR, fr.pre_reps(id));
	double tbest = 0; long toff = -1;
	if (trainR > 1 && long(buf.size()) >= trainR * pre + minbody)
		ProfStage(4), chirp_search_train(abuf, tmpl, te, pre, trainR, long(buf.size()) - (trainR * pre + minbody), tbest, toff);
	const bool tfound = trainR > 1 && toff >= 0 && tbest >= train_min();
	if ((best < chirp_min() || bestoff < 0) && !tfound && chirp_topk_n() > 0 && chirp_forced_off() < 0) {
		const std::vector<long> offs = chirp_topk(abuf, tmpl, te, pre, long(buf.size()) - (pre + minbody), chirp_topk_n(), chirp_topk_min());
		for (long o : offs) {
			chirp_forced_off() = o;
			DecodedBurst rr = find_decode_burst_auto(fr, ids, buf_in, maxblocks, valid, dense_first, lm, cm, om);
			chirp_forced_off() = -1;
			if (!rr.blocks.empty()) { rr.corr = best; rr.topk = true; return rr; }
		}
	}
	if ((best < chirp_min() || bestoff < 0) && !tfound) { r.consumed = std::max(0L, long(buf.size()) - (pre + minbody)); if (round + 1 < rounds) continue; return r; }
	if (tfound && (best < chirp_min() || bestoff < 0)) { best = tbest; r.corr = tbest; }
	static const long adv0 = [] { const char *e = SIGNUM_KNOB("GQTOR_TADV"); return e ? std::atol(e) : long(::gqtor::Phy::kCP / 2); }();
	long adv = adv0;
	const long start1 = bestoff >= 0 && best >= chirp_min() ? bestoff + pre : -1;
	const long startT = tfound ? toff + long(trainR) * pre : -1;
	if (dmem && round == 0) {
		const long dpos = start1 >= 0 ? start1 : startT;
		if (dpos >= 0) {
			dkeyed = true; dnow.abs = om->base + dpos; dnow.lines = r.lines; dnow.cfo = r.cfo; dnow.bl = nblank > 0;
			if (const OffsetMemory::Dead *d = om->dead_find(dnow.abs, dnow.lines, dnow.cfo, dnow.bl)) { dprev = *d; have_dprev = true; }
			if (ddbg) std::fprintf(stderr, "[dead] chirp at %ld lines %d cfo %.2f bl %d: %s\n", dnow.abs, dnow.lines, dnow.cfo, int(dnow.bl), have_dprev ? "seen" : "new");
		}
	}
	auto dseen = [&](int id, int P, int pass) { if (!have_dprev) return false; for (const auto &t : dprev.tries) if (t.id == id && t.P == P && t.pass == pass && t.round == round) return true; return false; };
	// (=1: the fallback candidates only; the most likely rung's two tries are made again, as a look's new offset estimate
	// can decode them: of 56 chirps looked at again in 4 replayed stations, one did, at that rung. =3: every try. =2: none,
	// and a repeat that decodes is logged.)
	auto dskip = [&](size_t ci, int id, int P, int pass) { return (dmem == 3 || (dmem == 1 && ci >= 2)) && dseen(id, P, pass); };
	std::vector<std::pair<int, int>> cand;                 // (rung, layout: pilot spacing | Codec::kLongCP)
	// GQTOR_LONGCP: the prefix the burst has. Read from the burst (cp_hint) when it can be; otherwise the one this
	// receiver asked the peer for (long_cp_asked(), set by the station) first, and, for a burst whose prefix reads
	// unsure (2), the most likely rung at the other too. Noise (0) gets one prefix: trying both doubled the idle CPU.
	const int cpf = !long_cp_on() ? 0 : cp_hint == 1 ? Codec::kLongCP : cp_hint < 0 ? 0 : long_cp_asked() ? Codec::kLongCP : 0;
	const bool cp_both = long_cp_on() && cp_hint == 2;   // only a burst whose prefix reads unsure; noise (0) gets one
	const int first = (dense_first ? Codec::kDenseP : 0) | cpf, other = (dense_first ? 0 : Codec::kDenseP) | cpf;
	// The most likely rung at both spacings, then every other rung at the asked-for spacing, then at the other.
	// Every rung needs both: a receiver that asked for dense pilots in an ack the sender never heard was left
	// decoding only its first candidate at normal spacing, and so only that rung (a direct-call link stuck at
	// SL5 for 80 s on a clean channel, 2026-12-05).
	for (size_t i = 0; i < ids.size(); i++) {
		cand.push_back({ids[i], first});
		if (i == 0) { cand.push_back({ids[i], other}); if (cp_both) { cand.push_back({ids[i], first ^ Codec::kLongCP}); cand.push_back({ids[i], other ^ Codec::kLongCP}); } }
	}
	for (size_t i = 1; i < ids.size(); i++) cand.push_back({ids[i], other});
	// The timing advance per prefix length (GQTOR_LONGCP: half the long prefix for a long-prefix candidate)
	long adv_l = adv0 + (long_cp_len() - ::gqtor::Phy::kCP) / 2;
	const long adv0_l = adv_l;
	if (tcenter_on())   // GQTOR_TCENTER: the window on the channel's delay spread, from the first OFDM candidate's pilots
		for (const auto &c : cand) { const ModeDef *md = mode(c.first); if (!md || is_fsk(*md)) continue;
			const long st = fr.pre_reps(c.first) > 1 ? startT : start1; if (st < 0) break;
			const bool lc = Codec::is_long_cp(c.second);
			const long a0 = lc ? adv0_l : adv0;
			const long a = a0 - tcenter_shift(fr, c.first, c.second, nblank > 0 ? blanked : raw, st - a0, &r.spread);
			(lc ? adv_l : adv) = a;
			if (cp_both) {   // the other prefix's window too (its own centre)
				const int P2 = c.second ^ Codec::kLongCP; const long b0 = lc ? adv0 : adv0_l;
				(lc ? adv : adv_l) = b0 - tcenter_shift(fr, c.first, P2, nblank > 0 ? blanked : raw, st - b0);
			}
			break; }
	auto adv_of = [&](int P) { return Codec::is_long_cp(P) ? adv_l : adv; };
	// The most likely rung (the first two candidates: its two pilot spacings) may lose a block and go on: a burst
	// near a rung's threshold whose FIRST block failed was lost whole, 17 frames of it, though most of the rest
	// would have decoded (SL10 at clean 20 dB, 2026-12-06). It stops after two failed blocks in a row, and every
	// block after a failure must pass the frame check itself. Other candidates stop at their first failure, which
	// keeps the false-CRC exposure and the decode time of a rung search as before.
	// Memory ARQ: only the most likely rung (its two spacings) keeps and uses earlier copies. A failure is kept once
	// the burst is settled: the failures on the candidate that decoded it, or, when none did, the first candidate's.
	// GQTOR_PAR (2026-12-12): when the most likely rung (the first two candidates) did not decode the first block,
	// the other candidates' first blocks are decoded at once on a few threads, each with its own Codec (Codec::decode
	// changes its Phy's settings; the codes are shared and const). The same decisions, in the same order, sooner: a
	// burst that decodes nowhere tried ~30 rung/spacing/pass combinations one after another, ~1 s on the build VM,
	// and the reply waited for it. GQTOR_PAR=N: N threads (default 3; 0 or 1 = off, as before).
	// A/B on 66 paired links, 25 dB heavy static (cpm, par 3 minus off): noisy urban +347 ± 337, NVIS +642 ± 430,
	// residential +3290 ± 1674; clean 14 dB -492 ± 426 (no clear change). Failed-look decode 2.1 -> 1.5 s median
	// on noisy urban (build VM). Watch the Pi: GQTOR_PAR=1 if it reports CPU BUSY.
	static const int par_n = [] { const char *e = SIGNUM_KNOB("GQTOR_PAR"); int n = e ? std::atoi(e) : 3;
		const int hw = int(std::thread::hardware_concurrency()); if (hw > 0) n = std::min(n, hw); return std::max(1, n); }();
	// GQTOR_RHO_GATE=<rho> (2026-12-13, default 0.45, 0 = off): under static (the suppressor changed something), a candidate whose first
	// block's pilot coherence (Phy::pilot_rho: the pilot rows only, plain demodulation, ~1 % of a decode) is under <rho>
	// is not decoded: no block decoded below ~0.6 in 2 heavy-static links replayed (wip/snr-results/static3-2026-12-13.md),
	// while most of the tries of a look that decodes nothing read 0.1-0.5. Not without static: fast flutter decodes at
	// 0.06-0.4 (the common-gain tracking, gqtor_phy.hpp). The most likely rung (the first two candidates) on the suppressed audio is always decoded,
	// and so is every BPSK rung: SL5 decodes at an Es/N0 near -5 dB, where the pilots' coherence is only ~0.2.
	static const double rho_gate = [] { const char *e = SIGNUM_KNOB("GQTOR_RHO_GATE"); return e ? std::atof(e) : 0.45; }();
	static const bool rho_log = SIGNUM_KNOB("GQTOR_RHO_LOG") != nullptr;
	auto gated = [&](size_t ci, int pass, int id, int P, const std::vector<float> &bf, long st, long bd) {
		if (!(rho_gate > 0 || rho_log) || nblank <= 0 || (pass == 0 && ci < 2)) return false;
		{ const ModeDef *md = mode(id); if (!md || md->bits < 2) return false; }   // BPSK (SL5, SL6): decodes near rho 0.2
		const long w0 = std::max(0L, st - adv_of(P));
		if (w0 + bd > long(bf.size())) return false;
		const double pr = fr.codec.pilot_rho(id, P, bf.data() + w0, size_t(bd));
		if (rho_log) std::fprintf(stderr, "[rhog] id %d P %d pass %d prho %.2f\n", id, P, pass, pr);
		return rho_gate > 0 && pr >= 0 && pr < rho_gate;
	};
	// (Leaving out the second pass, over the audio as it was before the static suppressor, was measured on 2026-12-13:
	// NVIS 25 dB -28 %. Not adopted.)
	ProfStage pdec(5);
	for (int pass = 0; pass < (nblank > 0 ? 2 : 1); pass++) {
	std::vector<Codec::Rx> pre1(cand.size());   // pre-decoded first blocks (GQTOR_PAR)
	std::vector<char> have1(cand.size(), 0), gate1(cand.size(), 0);   // gate1: GQTOR_RHO_GATE judged it absent
	for (size_t ci = 0; ci < cand.size(); ci++) {
		const auto &c = cand[ci];
		const int id = c.first, P = c.second;
		{ const ModeDef *md = mode(id); if (md && is_fsk(*md)) continue; }   // an M-FSK rung: decoded above (fsk_decode_burst)
		const std::vector<float> &buf = pass == 0 && nblank > 0 ? blanked : raw;   // pass 1: the blanker changed something and nothing decoded: try the raw audio
		const long body = fr.frame_body(id, P);
		const long start = fr.pre_reps(id) > 1 ? startT : start1;   // a train rung's blocks follow the whole train
		if (start < 0 || body <= 0 || start + body > long(buf.size())) continue;
		if (dskip(ci, id, P, pass)) { dnow.tries.push_back({id, P, pass, round}); continue; }   // GQTOR_DEAD_MEM: failed on this chirp before
		const bool lenient = ci < 2 && c.first == cand[0].first;
		long pos = start, end = start;
		int miss = 0; bool missed = false;
		int last_rem = -1, until = -1;   // GQTOR_REM_MISS: the last decoded block's count, and the burst's last block it gives (-1 unknown)
		const bool chase = cm && lenient && pass == 0;
		const bool c2 = cm && pass == 0 && ChaseMemory::chase2() > 0;   // GQTOR_CHASE2: every candidate's failed blocks are kept and matched
		if (par_n > 1 && ci >= 2 && !have1[ci] && !chase) {
			// the first candidate past the most likely rung: decode every remaining candidate's first block now
			std::vector<size_t> todo;
			for (size_t cj = ci; cj < cand.size(); cj++) {
				const int idj = cand[cj].first, Pj = cand[cj].second;
				{ const ModeDef *md = mode(idj); if (md && is_fsk(*md)) continue; }
				const long bj = fr.frame_body(idj, Pj), sj = fr.pre_reps(idj) > 1 ? startT : start1;
				if (sj < 0 || bj <= 0 || sj + bj > long(buf.size())) continue;
				if (dskip(cj, idj, Pj, pass)) continue;   // (recorded in the main loop below)
				if (gated(cj, pass, idj, Pj, buf, sj, bj)) { gate1[cj] = 1; continue; }
				todo.push_back(cj);
			}
			if (todo.size() >= 2) {
				std::atomic<size_t> next{0};
				const double rxf = ::gqtor::Phy::rx_foff();
				auto work = [&] {
					const ::gqtor::Phy::RxFoff rxw(rxf);   // GQTOR_CFO_RX: the worker threads demodulate at the same offset
					Codec cx;
					// GQTOR_CHASE2: the failed first blocks' soft bits are wanted (a hook that sums nothing: Phy keeps the
					// estimate's soft bits the memory asks for, GQTOR_CHASE2_L)
					if (c2) ::gqtor::Phy::chase_hook() = [](const std::vector<double> &, int, std::vector<double> &) { return false; };
					for (size_t k; (k = next.fetch_add(1)) < todo.size(); ) {
						const size_t cj = todo[k];
						const int idj = cand[cj].first, Pj = cand[cj].second;
						const long bj = fr.frame_body(idj, Pj), sj = fr.pre_reps(idj) > 1 ? startT : start1;
						const long w0 = std::max(0L, sj - adv_of(Pj));
						std::vector<float> win(buf.begin() + w0, buf.begin() + w0 + bj);
						const float *gw = pass == 0 && nblank > 0 && gbuf.size() >= size_t(w0 + bj) ? gbuf.data() + w0 : nullptr;
						const float *xr = pass == 0 ? raw.data() + w0 : nullptr;
						pre1[cj] = cx.decode(idj, std::move(win), Pj, nullptr, c2, gw, xr);
						have1[cj] = 1;
					}
					if (c2) ::gqtor::Phy::chase_hook() = nullptr;
				};
				const int nt = std::min(par_n, int(todo.size()));
				std::vector<std::thread> th;
				for (int t = 1; t < nt; t++) th.emplace_back(work);
				work();
				for (auto &t : th) t.join();
			}
		}
		if (gate1[ci] || (!have1[ci] && gated(ci, pass, id, P, buf, start, body))) { if (dkeyed) dnow.tries.push_back({id, P, pass, round}); continue; }
		bool failed_out = false;
		std::vector<std::pair<int, std::vector<double>>> fails;
		const long pitch = fr.pitch(id, P);   // block to block (GQTOR_SHPILOT: one pilot row less than a block's window)
		for (int b = 0; b < maxblocks; b++, pos += pitch) {
			if (pos + body > long(buf.size())) break;
			const long w0 = std::max(0L, pos - adv_of(P));
			std::vector<float> win(buf.begin() + w0, buf.begin() + w0 + body);
			std::vector<const std::vector<double> *> prior;
			if (chase && !c2) for (const auto &x : cm->e) if (x.id == id) prior.push_back(&x.llr);
			const float *gw = pass == 0 && nblank > 0 && gbuf.size() >= size_t(w0 + body) ? gbuf.data() + w0 : nullptr;
			const float *xr = pass == 0 ? raw.data() + w0 : nullptr;   // the window before the suppressor (GQTOR_LSQ=3)
			ChaseMemory::Try c2t;
			if (c2) ::gqtor::Phy::chase_hook() = [&](const std::vector<double> &l0, int att, std::vector<double> &lc) { return cm->combine(fr.codec, id, cm->base + w0, body, l0, att, lc, c2t); };
			auto o = (b == 0 && have1[ci]) ? std::move(pre1[ci]) : fr.codec.decode(id, std::move(win), P, chase && !c2 ? &prior : nullptr, chase || c2, gw, xr); tries++;
			if (c2 && b == 0 && have1[ci] && !o.ok && !o.llr.empty()) {   // decoded ahead on a worker: its copies, if the memory holds any
				std::vector<double> lc;
				if (cm->combine(fr.codec, id, cm->base + w0, body, o.llr, 0, lc, c2t)) {
					auto o2 = fr.codec.decode(id, std::vector<float>(buf.begin() + w0, buf.begin() + w0 + body), P, nullptr, true, gw, xr); tries++;
					if (o2.ok) o = std::move(o2);
				}
			}
			if (c2) ::gqtor::Phy::chase_hook() = nullptr;
			{ static const bool bd = SIGNUM_KNOB("GQTOR_BLKDBG") != nullptr; if (bd) std::fprintf(stderr, "[blk] id %d P %d b %d ok %d snr %.1f rob %.1f rho %.2f pass %d\n", id, P, b, int(o.ok), o.snr_db, o.snr_rob, o.rho, pass); }
			if (b == 0 && r.rho < 0) { r.rho = o.rho; r.gap = o.gap; r.pilotP = P; }   // the first try's coherence: the best guess when nothing decodes
			// the first block decides the rung: it must pass the frame check (and so must any after a lost block)
			// (and so must a block decoded only with an earlier copy: that copy may have been another frame)
			if (c2 && o.ok && o.chase == ::gqtor::Phy::kChaseHook && cm->settle(fr.codec, id, o.info, c2t) < 0) o.ok = false;
			const bool good = o.ok && ((o.chase < 0 && !(r.blocks.empty() || missed)) || !valid || valid(o.info, id));
			if (dmem == 2 && good && dseen(id, P, pass)) std::fprintf(stderr, "[dead] a try made before on this chirp decoded: id %d P %d pass %d round %d block %d\n", id, P, pass, round, b);
			if (c2) {
				if (good && o.chase == ::gqtor::Phy::kChaseHook) { cm->won(c2t); r.chased++; }
				if (ChaseMemory::dbg2() && o.chase == ::gqtor::Phy::kChaseHook) std::fprintf(stderr, "[chase2] id %d b %d: %zu copies (z %.1f hyp %#x) decoded, frame check %s\n", id, b, c2t.sel.size(), c2t.z.empty() ? 0.0 : c2t.z[0], c2t.hyp.empty() ? 0 : c2t.hyp[0], good ? "ok" : "FAILED");
				else if (ChaseMemory::dbg2() && !c2t.sel.empty()) std::fprintf(stderr, "[chase2] id %d b %d: %zu copies (z %.1f hyp %#x) did not decode\n", id, b, c2t.sel.size(), c2t.z[0], c2t.hyp[0]);
				if (good) cm->forget2(fr.codec, id, o.info);
				else if (!o.llr.empty()) cm->store(fr.codec, id, P, cm->base + w0, body, o.llr);
			} else
			if (good && o.chase >= 0) {             // decoded with an earlier copy: that copy is used up
				const std::vector<double> *used = prior[size_t(o.chase)];
				for (auto it = cm->e.begin(); it != cm->e.end(); ++it) if (&it->llr == used) { cm->e.erase(it); break; }
				r.chased++;
			}
			if (!good && chase && !c2 && !o.llr.empty()) fails.push_back({id, std::move(o.llr)});
			if (!good) {
				// GQTOR_MISS: failed blocks in a row the most likely rung decodes past (default 2). A fade over the
				// start of a burst (two SL8 blocks are 0.7 s) otherwise threw the whole burst away.
				static const int kMiss = [] { const char *e = SIGNUM_KNOB("GQTOR_MISS"); return e ? std::max(1, std::atoi(e)) : 2; }();
				// GQTOR_REM_MISS: inside the burst its decoded blocks announce, a lost block (a fade, a crash) does not end
				// it: the rest is decoded (each block after a miss still passes the frame check); past it nothing is, unless
				// the count was 7, which means "7 or more" (the field saturates; 22 with GQTOR_REM_WIDE) and leaves the old rule.
				const bool inside = until >= 0 && b < until;
				if (until >= 0 && b > until && last_rem < burst_rem_sat()) { failed_out = true; break; }
				if (!inside && (!lenient || ++miss >= kMiss)) { failed_out = true; break; }
				missed = true;
				continue;
			}
			miss = 0;
			if (rem_miss_on() && burst_rem_reader()) { const int rm = burst_rem_reader()(o.info, id); if (rm >= 0) { last_rem = rm; until = b + rm; } }
			if (r.blocks.empty()) { r.rho = o.rho; r.gap = o.gap; r.sel = o.sel_db; }
			Decoded d; d.ok = true; d.info = o.info; d.consumed = pos + body; d.corr = best; d.snr_db = o.snr_db; d.snr_rob = o.snr_rob; d.idx = b;
			r.blocks.push_back(std::move(d));
			end = pos + body;
		}
		if (!r.blocks.empty()) {
			if (cm) for (auto &f : fails) cm->add(f.first, std::move(f.second));
			if (om) om->add(r.cfo);
			if (dkeyed) om->dead_erase(dnow.abs);
			r.id = id; r.pilotP = P; r.consumed = end; if (pass == 1) r.blanked = 0; return r;
		}
		if (dkeyed && failed_out) dnow.tries.push_back({id, P, pass, round});
		if (ci == 0 && pass == 0 && round == 0) fails0 = std::move(fails);
	}
	}   // pass
	r.consumed = start1 >= 0 ? start1 : startT;   // past the chirp (the first of a train when only the train was found)
	}   // rounds
	if (cm) for (auto &f : fails0) cm->add(f.first, std::move(f.second));   // a chirp was found to get here (fails0 is empty otherwise)
	if (dkeyed) {
		if (r.rho < 0 && have_dprev) { r.rho = dprev.rho; r.gap = dprev.gap; r.pilotP = dprev.pilotP; }   // the first try was skipped: its reading
		dnow.rho = r.rho; dnow.gap = r.gap; dnow.pilotP = r.pilotP;
		om->dead_put(std::move(dnow));
	}
	return r;                                            // the chirp, but no rung decoded its first block: skip past the chirp
}

// Rung-change transition only: try each candidate rung and return the burst that decoded the most blocks (the
// rung the peer is actually transmitting at). Steady state passes a single id, so this is a plain decode then.
// Bounded (2 candidates during a brief transition), so the CRC-16 false-positive exposure is negligible.
inline DecodedBurst find_decode_burst_multi(Framer &fr, const std::vector<int> &ids, const std::vector<float> &buf_in, int maxblocks)
{
	DecodedBurst best;
	int bestok = -1;
	for (int id : ids) {
		DecodedBurst r = find_decode_burst(fr, id, buf_in, maxblocks);
		int ok = 0; for (const auto &b : r.blocks) if (b.ok) ok++;
		if (ok > bestok) { bestok = ok; best = std::move(r); }
	}
	if (best.id == 0 && !ids.empty()) best.id = ids.front();
	return best;
}

}  // namespace signum::gqtor
