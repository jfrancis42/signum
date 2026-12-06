// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// simplex-sim: a proper SIMPLEX (half-duplex) audio channel between two Signum FIFO-link instances, for
// testing on one computer without radios. It stands in for a pair of radios on ONE frequency, and models
// the three things a single-frequency link does that a cross-wired full-duplex loopback (snd-aloop, or the
// older tools/hfsim-bridge) does NOT:
//
//   1. KEYING. A station is "on the air" only while its transmit audio is non-silent (VOX, with a short
//      hang). In FIFO/lockstep mode Signum writes silence between overs, so the modem's own PTT gating
//      defines who is keyed — we just read it off the TX stream.
//   2. RX MUTE WHILE KEYED. A real transceiver cannot hear the band while it is transmitting on the same
//      frequency, so a keyed station's receiver gets silence. You cannot talk and listen at once.
//   3. COLLISIONS. If both ends key at the same time, each is muted and neither decodes — the real failure
//      mode that a full-duplex bridge hides, and the one that stresses an ARQ layer's turn-taking.
//
// This is the tool to use instead of radios for anything that depends on turn-taking: ARQ cadence, the
// GQTor connect-time upgrade, break-in, busy detection. For a clean cross-connect with no keying model,
// signum-loopback (snd-aloop) is simpler; for the old always-on two-channel full-duplex path, hfsim-bridge.
//
// ATMOSPHERE (optional). Built plain, the channel is clean apart from an optional white-noise floor set by
// --snr (S/N in a 3 kHz band, decode_equiv convention). Built with -DSIGNUM_HFSIM against atmos
// (./configure --enable-hfsim), --preset adds realistic fading, Doppler, QRM and QRN; the forward and
// return paths get INDEPENDENT channel instances, because a real ionospheric path is not reciprocal.
//
// Wiring (FIFO lockstep, exactly as tools/hfsim-bridge and signum's --audio-in/--audio-out): each station,
// every sample, ticks, writes one TX sample, then blocking-reads one RX sample. This process sits in the
// middle of both stations at once (a single loop, so the coupled keyed/muted/collision decision is made
// per block for both ends together) and PRE-FILLS each RX FIFO with `latency` silence so neither station
// blocks on its first read (the lockstep deadlock break).
//
// Build (plain):  g++ -std=c++17 -O2 tools/simplex-sim.cpp -o simplex-sim -pthread
// Build (atmos):  g++ -std=c++17 -O2 -DSIGNUM_HFSIM -I ~/Dropbox/build/atmos/include
//                     tools/simplex-sim.cpp -o simplex-sim -pthread  (./configure --enable-hfsim)
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

#ifdef SIGNUM_HFSIM
#include "hfsim/hfchan.hpp"
#include "hfsim/hfstream.hpp"
#endif

static std::atomic<bool> g_stop{false};

// Read exactly n*2 bytes (n int16 samples) from a FIFO; false on EOF/peer-gone.
static bool read_block(int fd, int16_t *buf, int n, const char *tag)
{
	size_t need = size_t(n) * 2, got = 0;
	while (got < need) {
		ssize_t r = ::read(fd, reinterpret_cast<char *>(buf) + got, need - got);
		if (r <= 0) { std::fprintf(stderr, "[simplex-sim] %s: peer gone\n", tag); return false; }
		got += size_t(r);
	}
	return true;
}
static bool write_block(int fd, const int16_t *buf, int n, const char *tag)
{
	size_t need = size_t(n) * 2, put = 0;
	while (put < need) {
		ssize_t w = ::write(fd, reinterpret_cast<const char *>(buf) + put, need - put);
		if (w <= 0) { std::fprintf(stderr, "[simplex-sim] %s: write gone\n", tag); return false; }
		put += size_t(w);
	}
	return true;
}

// peak |sample| of an int16 block, for VOX keying
static int block_peak(const int16_t *b, int n)
{
	int p = 0;
	for (int i = 0; i < n; i++) { int a = b[i] < 0 ? -b[i] : b[i]; if (a > p) p = a; }
	return p;
}

// --- one propagation direction: clean (+ optional built-in AWGN) or, with -DSIGNUM_HFSIM, a full channel.
// process() always runs (even when the carried signal is silence) so the fading clock advances in real
// time regardless of who is keyed. Output is float at the same `scale` the caller uses for int16<->float.
struct Direction {
	double fs, scale, snr;
	std::mt19937_64 rng;
	double last_sigma = 0;   // reuse the last active-signal noise sigma through silent blocks (constant floor)
#ifdef SIGNUM_HFSIM
	bool use_chan = false;
	hfsim::Stream stream;
	Direction(double fs_, double scale_, double snr_, uint64_t seed, const hfsim::Channel &ch, bool chan)
	    : fs(fs_), scale(scale_), snr(snr_), rng(seed), use_chan(chan), stream(ch, seed) {}
	Direction(double fs_, double scale_, double snr_, uint64_t seed, const hfsim::Channel &ch, bool chan, size_t lookahead)
	    : Direction(fs_, scale_, snr_, seed, ch, chan) { stream.lookahead = lookahead; }
#else
	Direction(double fs_, double scale_, double snr_, uint64_t seed)
	    : fs(fs_), scale(scale_), snr(snr_), rng(seed) {}
#endif
	void set_snr(double s_) {
		snr = s_;
#ifdef SIGNUM_HFSIM
		stream.ch.snr_db = s_;
#endif
	}
	// the floor's reference signal power (float units, at the channel's input): >0 = a fixed floor
	double ref_power = 0;
	void set_ref(double p) {
		ref_power = p;
#ifdef SIGNUM_HFSIM
		stream.ch.noise_ref_power = p;
#endif
	}
	// the RMS that structured interference (carriers, combs) and the front end's clip are set against: >0 = fixed
	void set_interf(double rms) {
#ifdef SIGNUM_HFSIM
		stream.ch.interf_ref_rms = rms;
#else
		(void)rms;
#endif
	}
	// in/out float buffers of length n; `in` is what left the transmitter (or silence), `out` what arrives.
	void process(float *buf, int n)
	{
#ifdef SIGNUM_HFSIM
		if (use_chan) { stream.process(buf, buf, size_t(n)); return; }
#endif
		if (snr >= 90) return;   // clean
		// decode_equiv/channel.hpp AWGN convention: sigma^2 = Ps*(fs/2)/3000*10^(-snr/10), Ps over nonzero
		double ps = 0; long m = 0;
		for (int i = 0; i < n; i++) if (buf[i] != 0.f) { ps += double(buf[i]) * buf[i]; m++; }
		double sigma;
		if (ref_power > 0) sigma = std::sqrt(ref_power * (fs / 2) / 3000.0 * std::pow(10.0, -snr / 10.0));   // fixed floor
		else if (m) { sigma = std::sqrt(ps / m * (fs / 2) / 3000.0 * std::pow(10.0, -snr / 10.0)); last_sigma = sigma; }
		else sigma = last_sigma;   // silent block: keep the floor the last signal set
		if (sigma <= 0) return;
		std::normal_distribution<double> g(0.0, sigma);
		for (int i = 0; i < n; i++) buf[i] += float(g(rng));
	}
};

// --- what the two RADIOS do to a transmission, before the band (2026-12-05): a frequency offset between them
// (each rig's dial and reference differ: a few Hz with TCXOs, 50+ Hz without), and a difference between the two
// sound-card clocks (tens of ppm). The offset shifts the analytic signal (a 127-tap Hilbert FIR, the real part
// delayed to match) by f Hz. The clock difference is a fractional delay that grows by ppm*1e-6 samples per sample
// while the station is keyed and restarts at key-up: inside a burst the receiver sees the content stretched or
// squeezed, which is what a clock error does; between bursts the receiver re-syncs on the next chirp anyway.
struct Radio {
	double fs, f_off, ppm;
	static constexpr int kTaps = 127, kMid = kTaps / 2;
	std::vector<double> hil, hist;                 // Hilbert taps, input history
	int hpos = 0;
	double ph = 0;
	std::vector<double> dl; long dw = 0;           // delay line (clock difference)
	double delay = 0;
	bool was_keyed = false;
	Radio(double fs_, double f_, double ppm_) : fs(fs_), f_off(f_), ppm(ppm_), hil(kTaps, 0.0), hist(kTaps, 0.0), dl(4096, 0.0)
	{
		for (int k = 0; k < kTaps; k++) {
			const int m = k - kMid;
			if (m % 2 == 0) continue;
			const double w = 0.54 - 0.46 * std::cos(2 * M_PI * k / (kTaps - 1));   // Hamming
			hil[size_t(k)] = 2.0 / (M_PI * m) * w;
		}
	}
	bool active() const { return f_off != 0 || ppm != 0; }
	void process(float *buf, int n, bool keyed)
	{
		if (!active()) return;
		if (keyed && !was_keyed) delay = 0;
		was_keyed = keyed;
		const double base = 8.0;                   // so the delay can move either way
		for (int i = 0; i < n; i++) {
			double x = buf[i];
			if (ppm != 0) {                        // fractional delay, cubic (Catmull-Rom)
				dl[size_t(dw & 4095)] = x;
				const double d = base + delay;
				const double pos = double(dw) - d;
				const long i0 = long(std::floor(pos));
				const double t = pos - double(i0);
				auto at = [&](long j) { return dl[size_t(j & 4095)]; };
				const double p0 = at(i0 - 1), p1 = at(i0), p2 = at(i0 + 1), p3 = at(i0 + 2);
				x = p1 + 0.5 * t * (p2 - p0 + t * (2 * p0 - 5 * p1 + 4 * p2 - p3 + t * (3 * (p1 - p2) + p3 - p0)));
				dw++;
				if (keyed) delay += ppm * 1e-6;
				if (delay > 6.0) delay = 6.0; else if (delay < -6.0) delay = -6.0;
			}
			if (f_off != 0) {                      // single-sideband shift of the analytic signal
				hist[size_t(hpos)] = x;
				double q = 0;
				for (int k = 0; k < kTaps; k++) q += hil[size_t(k)] * hist[size_t((hpos - k + kTaps) % kTaps)];
				const double re = hist[size_t((hpos - kMid + kTaps) % kTaps)];
				hpos = (hpos + 1) % kTaps;
				x = re * std::cos(ph) - q * std::sin(ph);
				ph += 2 * M_PI * f_off / fs;
				if (ph > M_PI) ph -= 2 * M_PI;
			}
			buf[i] = float(x);
		}
	}
};

// --- the RECEIVING rig (2026-12-05): its SSB filter, its AGC, and real recorded band noise. atmos's own SsbFilter
// and Agc reset their state on every call (batch use) and its streaming path applies neither, so these keep state
// across blocks. The filter is 4th order (two high-pass and two low-pass biquads, Q 0.8, as atmos's). The AGC
// follows the envelope (attack ~1.5 ms, decay 100 ms "fast" or 500 ms "slow") toward a fixed level, so it pumps on
// static crashes and recovers after the station's own transmission (a muted receiver), as a rig's does. The
// recorded noise (raw s16le mono at the simulator's rate, looped) is scaled against the measured signal power by
// the same S/N-in-3-kHz convention as --snr.
struct Rig {
	struct Bq { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
		double step(double x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; } };
	static Bq biquad(double f, double fs, double Q, bool low) {
		const double w = 2 * M_PI * f / fs, c = std::cos(w), al = std::sin(w) / (2 * Q), a0 = 1 + al; Bq q;
		if (low) { q.b0 = (1 - c) / 2 / a0; q.b1 = (1 - c) / a0; q.b2 = q.b0; }
		else     { q.b0 = (1 + c) / 2 / a0; q.b1 = -(1 + c) / a0; q.b2 = q.b0; }
		q.a1 = -2 * c / a0; q.a2 = (1 - al) / a0; return q;
	}
	bool ssb = false; Bq hp1, hp2, lp1, lp2;
	int agc = 0; double env = 0, att = 0, dec = 0, target = 0.25;
	const std::vector<int16_t> *noise = nullptr; size_t npos = 0; double nsnr = 99, nrms = 1, sig_p = 0; double fs = 9600;
	void set_ssb(double lo, double hi, double fs_) { fs = fs_; ssb = true; hp1 = hp2 = biquad(lo, fs, 0.8, false); lp1 = lp2 = biquad(hi, fs, 0.8, true); }
	void set_agc(int mode, double fs_) { fs = fs_; agc = mode; att = 1.0 - std::exp(-1.0 / (0.0015 * fs)); dec = 1.0 - std::exp(-1.0 / ((mode == 1 ? 0.1 : 0.5) * fs)); }
	bool active() const { return ssb || agc || noise; }
	// tx: what the far transmitter put on the air this block (to measure the signal power); y: what arrives
	void process(const float *tx, float *y, int n, bool far_keyed)
	{
		if (noise && !noise->empty()) {
			if (far_keyed) { double p = 0; for (int i = 0; i < n; i++) p += double(tx[i]) * tx[i]; p /= n; sig_p = sig_p > 0 ? 0.995 * sig_p + 0.005 * p : p; }
			if (sig_p > 0) {
				const double g = std::sqrt(sig_p * (fs / 2) / 3000.0 * std::pow(10.0, -nsnr / 10.0)) / nrms;
				for (int i = 0; i < n; i++) { y[i] += float(g * (*noise)[npos]); if (++npos >= noise->size()) npos = 0; }
			}
		}
		for (int i = 0; i < n; i++) {
			double v = y[i];
			if (ssb) v = lp2.step(lp1.step(hp2.step(hp1.step(v))));
			if (agc) { const double a = std::fabs(v); env += (a > env ? att : dec) * (a - env); v *= target / (env + 1e-4); }
			y[i] = float(v);
		}
	}
};

int main(int argc, char **argv)
{
	std::string aout, ain, bout, bin, pname = "clean";
	double snr = 99, scale = 8000.0, fs = 9600, hang_s = 0.02;
	int blk = 64, latency = -1, keythresh = 500;
	uint64_t seed = 0xC0FFEE;
	// Channel overrides on top of a preset (the atmosphere only): isolate one impairment at a time.
	bool no_multipath = false, no_qrn = false, no_cw = false, no_comb = false;
	double doppler = -1, qrn_eps = -1, qrn_gamma = 0;
	std::vector<std::pair<double, double>> cws;   // extra in-band carriers: (Hz, amplitude x signal RMS)
	int lookahead = 128;
	double f_off = 0, ppm = 0;
	double pep_snr = -999;
	bool rel_noise = false;                       // --rel-noise: the old noise floor, set against each block's own power                        // --pep-snr: noise against each transmitter's PEAK (a PEP-limited rig)
	double ssb_lo = 0, ssb_hi = 0, noise_snr = 99; int agc_mode = 0; std::string noise_file;   // the receiving rig                    // radio frequency offset (Hz) and clock difference (ppm), A->B; B->A gets the opposite                          // samples: the channel's Hilbert lookahead (atmos Stream; see --help)
	auto need = [&](int &i) -> const char * { if (i + 1 >= argc) { std::fprintf(stderr, "missing value after %s\n", argv[i]); std::exit(2); } return argv[++i]; };
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a == "--a-out") aout = need(i);
		else if (a == "--a-in") ain = need(i);
		else if (a == "--b-out") bout = need(i);
		else if (a == "--b-in") bin = need(i);
		else if (a == "--preset") pname = need(i);
		else if (a == "--snr") snr = std::atof(need(i));
		else if (a == "--scale") scale = std::atof(need(i));
		else if (a == "--block") blk = std::atoi(need(i));
		else if (a == "--latency") latency = std::atoi(need(i));
		else if (a == "--hang") hang_s = std::atof(need(i));
		else if (a == "--key-threshold") keythresh = std::atoi(need(i));
		else if (a == "--seed") seed = std::strtoull(need(i), nullptr, 0);
		else if (a == "--no-multipath") no_multipath = true;
		else if (a == "--no-qrn") no_qrn = true;
		else if (a == "--no-cw") no_cw = true;
		else if (a == "--no-comb") no_comb = true;
		else if (a == "--doppler") doppler = std::atof(need(i));
		else if (a == "--freq-offset") f_off = std::atof(need(i));
		else if (a == "--ppm") ppm = std::atof(need(i));
		else if (a == "--pep-snr") pep_snr = std::atof(need(i));
		else if (a == "--rel-noise") rel_noise = true;
		else if (a == "--ssb") { const char *v = need(i); if (std::sscanf(v, "%lf,%lf", &ssb_lo, &ssb_hi) != 2) { std::fprintf(stderr, "--ssb LO,HI (Hz)\n"); return 2; } }
		else if (a == "--agc") { const std::string v = need(i); agc_mode = v == "fast" ? 1 : v == "slow" ? 2 : 0; if (!agc_mode) { std::fprintf(stderr, "--agc fast|slow\n"); return 2; } }
		else if (a == "--noise-file") noise_file = need(i);
		else if (a == "--noise-snr") noise_snr = std::atof(need(i));
		else if (a == "--qrn") { const char *v = need(i); if (std::sscanf(v, "%lf,%lf", &qrn_eps, &qrn_gamma) != 2) { std::fprintf(stderr, "--qrn EPS,GAMMA\n"); return 2; } }
		else if (a == "--cw") { const char *v = need(i); double hz, amp; if (std::sscanf(v, "%lf,%lf", &hz, &amp) != 2) { std::fprintf(stderr, "--cw HZ,AMP\n"); return 2; } cws.push_back({hz, amp}); }
		else if (a == "--lookahead") lookahead = std::atoi(need(i));
		else if (a == "-h" || a == "--help") {
			std::printf(
			    "usage: simplex-sim --a-out F --a-in F --b-out F --b-in F [options]\n"
			    "  one simplex (half-duplex) channel joining two signum FIFO-link stations.\n"
			    "  --a-out/--b-out  the station's TX FIFO (we read it)\n"
			    "  --a-in/--b-in    the station's RX FIFO (we write it)\n"
			    "  --preset P       clean (default) or, with the atmosphere built in,\n"
			    "                   quiet_rural|residential|noisy_urban|polar_flutter|nvis\n"
			    "  --snr dB         white-noise floor, S/N in 3 kHz (default none); a preset sets its own\n"
			    "  --hang S         VOX hang after TX goes silent (default 0.02 s)\n"
			    "  --key-threshold N   TX |sample| above which a station counts as keyed (default 500)\n"
			    "  --block N        samples per step (default 64)   --latency N  pre-fill silence (default 2*block)\n"
			    "  --scale S        int16<->float divisor (default 8000)   --seed H  RNG seed\n"
			    "  atmosphere overrides (on top of --preset, which may be clean):\n"
			    "  --no-multipath   no fading paths   --doppler HZ  every path's Doppler spread\n"
			    "  --freq-offset HZ the two radios differ by HZ (A->B +HZ, B->A -HZ); any build\n"
			    "  --ppm N          the two sound-card clocks differ by N ppm (A->B +N, B->A -N); any build\n"
			    "  --pep-snr dB     S/N in 3 kHz against each transmitter's PEAK, as a rig limited to its PEP sees it\n"
			    "                   (overrides --snr: a mode with a higher peak-to-average gets less average power)\n"
			    "  --rel-noise      the old noise floor: set against each block's own received power (it follows\n"
			    "                   a fade and vanishes between transmissions); default: a fixed floor\n"
			    "  --ssb LO,HI      each receiver's SSB filter (4th order, e.g. 300,2700); any build\n"
			    "  --agc fast|slow  each receiver's AGC (decay 100 ms / 500 ms); any build\n"
			    "  --noise-file F   add real recorded band noise (raw s16le mono at the sim rate, looped)\n"
			    "  --noise-snr dB   its level: S/N in 3 kHz against the signal (default 15)\n"
			    "  --qrn EPS,GAMMA  impulsive noise (Class-A: fraction EPS of samples GAMMA x the floor power)   --no-qrn\n"
			    "  --cw HZ,AMP      add a steady carrier (AMP x the signal RMS; repeatable)   --no-cw  drop the preset's\n"
			    "  --no-comb        drop the preset's power-line comb (it is anchored to the SIGNAL RMS, so it stays\n"
			    "                   ~11 dB below the signal whatever the SNR)\n"
			    "  --lookahead N    the channel's Hilbert lookahead, samples of added delay (default 128; 0 = the old\n"
			    "                   zero-delay transform, which distorts ~27 dB below the signal whenever it fades)\n");
			return 0;
		} else { std::fprintf(stderr, "simplex-sim: unknown arg %s\n", a.c_str()); return 2; }
	}
	if (aout.empty() || ain.empty() || bout.empty() || bin.empty()) {
		std::fprintf(stderr, "usage: simplex-sim --a-out F --a-in F --b-out F --b-in F [options]  (--help)\n");
		return 2;
	}
	if (latency < 0) latency = 2 * blk;

	bool atmos = (pname != "clean");
#ifndef SIGNUM_HFSIM
	if (no_multipath || no_qrn || no_cw || no_comb || doppler >= 0 || qrn_eps >= 0 || !cws.empty() || lookahead != 128) atmos = true;   // overrides need the channel too
	if (atmos) {
		std::fprintf(stderr, "simplex-sim: preset '%s' needs the atmosphere, which this build does not have.\n"
		                     "  Rebuild with the atmos: ./configure --enable-hfsim (or -DSIGNUM_HFSIM).\n"
		                     "  Plain builds model a clean simplex channel; add a noise floor with --snr.\n", pname.c_str());
		return 2;
	}
#endif

#ifdef SIGNUM_HFSIM
	auto mkchan = [&](const std::string &name) -> hfsim::Channel {
		if (name == "clean") { hfsim::Channel c; c.fs = fs; c.prop.fs = fs; c.snr_db = snr; return c; }
		hfsim::Channel c;
		if (name == "quiet_rural") c = hfsim::Channel::quiet_rural(fs);
		else if (name == "residential") c = hfsim::Channel::residential(fs);
		else if (name == "noisy_urban") c = hfsim::Channel::noisy_urban(fs);
		else if (name == "polar_flutter") c = hfsim::Channel::polar_flutter(fs);
		else if (name == "nvis") c = hfsim::Channel::nvis_nearby_storm(fs);
		else { std::fprintf(stderr, "simplex-sim: unknown preset '%s'\n", name.c_str()); std::exit(2); }
		if (snr < 90) c.snr_db = snr;   // explicit --snr overrides the preset's S/N
		return c;
	};
	auto mkchan_ovr = [&](const std::string &name) -> hfsim::Channel {
		hfsim::Channel c = mkchan(name);
		if (no_multipath) c.prop.paths.clear();
		if (doppler >= 0) for (auto &p : c.prop.paths) p.doppler_hz = doppler;
		if (no_qrn) c.impulse = hfsim::ImpulsiveNoise(0.0, 0.0);
		if (qrn_eps >= 0) c.impulse = hfsim::ImpulsiveNoise(qrn_eps, qrn_gamma);
		if (no_cw) c.cw.clear();
		if (no_comb) c.comb.clear();
		for (auto &w : cws) c.cw.push_back(hfsim::CwCarrier{w.first, w.second});
		return c;
	};
	const bool ovr = no_multipath || no_qrn || no_cw || no_comb || doppler >= 0 || qrn_eps >= 0 || !cws.empty();
	if (ovr) atmos = true;                       // an override on the clean preset still needs the channel
	hfsim::Channel chAB = mkchan_ovr(pname), chBA = mkchan_ovr(pname);
	Direction dirAB(fs, scale, snr, seed, chAB, atmos, size_t(std::max(0, lookahead)));                                   // A -> B
	Direction dirBA(fs, scale, snr, seed ^ 0x9E3779B97F4A7C15ull, chBA, atmos, size_t(std::max(0, lookahead)));           // B -> A
#else
	Direction dirAB(fs, scale, snr, seed);                                                // A -> B
	Direction dirBA(fs, scale, snr, seed ^ 0x9E3779B97F4A7C15ull);                        // B -> A
#endif

	Radio radAB(fs, f_off, ppm), radBA(fs, -f_off, -ppm);
	std::vector<int16_t> noise_pcm;
	if (!noise_file.empty()) {
		FILE *nf = std::fopen(noise_file.c_str(), "rb");
		if (!nf) { std::perror(noise_file.c_str()); return 1; }
		int16_t b2[4096]; size_t got;
		while ((got = std::fread(b2, 2, 4096, nf)) > 0) noise_pcm.insert(noise_pcm.end(), b2, b2 + got);
		std::fclose(nf);
		if (noise_pcm.size() < size_t(fs)) { std::fprintf(stderr, "%s: under a second of audio\n", noise_file.c_str()); return 1; }
		if (noise_snr >= 90) noise_snr = 15;
	}
	Rig rigA, rigB;                                // A's receiver and B's
	for (Rig *r : {&rigA, &rigB}) {
		r->fs = fs;
		if (ssb_hi > ssb_lo && ssb_lo > 0) r->set_ssb(ssb_lo, ssb_hi, fs);
		if (agc_mode) r->set_agc(agc_mode, fs);
		if (!noise_pcm.empty()) {
			r->noise = &noise_pcm; r->nsnr = noise_snr;
			double p = 0; for (int16_t v : noise_pcm) p += double(v) * v; r->nrms = std::sqrt(p / double(noise_pcm.size())) + 1e-9;
		}
	}
	rigB.npos = noise_pcm.size() / 2;              // the two receivers hear different stretches of the recording
	if (rigA.active()) std::fprintf(stderr, "[simplex-sim] receivers: ssb %s, agc %s, recorded noise %s\n", ssb_hi > 0 ? "on" : "off", agc_mode == 1 ? "fast" : agc_mode == 2 ? "slow" : "off", noise_pcm.empty() ? "none" : noise_file.c_str());
	if (radAB.active()) std::fprintf(stderr, "[simplex-sim] radios: frequency offset %.1f Hz, clock difference %.1f ppm\n", f_off, ppm);

	// Open order mirrors signum and hfsim-bridge: read each station's TX (O_RDONLY) first — this unblocks
	// the station's blocking open of its --audio-out — then open each station's RX for writing.
	const int aout_fd = ::open(aout.c_str(), O_RDONLY);
	const int bout_fd = ::open(bout.c_str(), O_RDONLY);
	const int ain_fd = ::open(ain.c_str(), O_WRONLY);
	const int bin_fd = ::open(bin.c_str(), O_WRONLY);
	if (aout_fd < 0 || bout_fd < 0 || ain_fd < 0 || bin_fd < 0) { std::perror("simplex-sim open"); return 1; }

	std::vector<int16_t> zero(size_t(latency), 0);
	(void)!::write(ain_fd, zero.data(), zero.size() * 2);
	(void)!::write(bin_fd, zero.data(), zero.size() * 2);

	std::fprintf(stderr, "[simplex-sim] SIMPLEX preset=%s snr=%s block=%d latency=%d hang=%.0fms — one half-duplex channel\n",
	             pname.c_str(), snr < 90 ? std::to_string(snr).c_str() : "none", blk, latency, hang_s * 1000);

	const bool fulldup = std::getenv("SIMPLEX_FULLDUPLEX") != nullptr;   // debug: bypass keying/mute
	std::vector<int16_t> atx(blk), btx(blk), arx(blk), brx(blk);
	std::vector<float> af(blk), bf(blk), af_tx(blk), bf_tx(blk);
	const int hang_blocks = std::max(1, int(std::lround(hang_s * fs / blk)));
	int a_hang = 0, b_hang = 0;
	long collisions = 0, step = 0;
	double a_pw = 0, b_pw = 0; long a_n = 0, b_n = 0; int a_tpk = 0, b_tpk = 0;
	double a_ema = 0, b_ema = 0, a_psum = 0, a_pcnt = 0, b_psum = 0, b_pcnt = 0;   // --pep-snr: each transmitter's recent keyed power   // each transmitter's keyed power and peak
	long arx_nz = 0, brx_nz = 0; int arx_pk = 0, brx_pk = 0;   // RX energy delivered each way
	// compact keying timeline on stderr: '.' idle, 'A'/'B' one keyed, 'X' collision (both keyed)
	const long report_every = std::lround(fs / blk);   // ~1 s
	char last_state = 0;

	while (!g_stop.load()) {
		if (!read_block(aout_fd, atx.data(), blk, "A-TX")) break;
		if (!read_block(bout_fd, btx.data(), blk, "B-TX")) break;

		// keying with hang: keyed now if TX is loud, or within the hang tail of the last loud block
		const bool a_loud = block_peak(atx.data(), blk) > keythresh;
		const bool b_loud = block_peak(btx.data(), blk) > keythresh;
		if (a_loud) a_hang = hang_blocks; else if (a_hang > 0) a_hang--;
		if (b_loud) b_hang = hang_blocks; else if (b_hang > 0) b_hang--;
		const bool a_keyed = a_loud || a_hang > 0;
		const bool b_keyed = b_loud || b_hang > 0;
		if (a_keyed && b_keyed) collisions++;
		if (a_loud) for (int i = 0; i < blk; i++) { a_pw += double(atx[i]) * atx[i]; a_n++; const int v = atx[i] < 0 ? -atx[i] : atx[i]; if (v > a_tpk) a_tpk = v; }
		if (b_loud) for (int i = 0; i < blk; i++) { b_pw += double(btx[i]) * btx[i]; b_n++; const int v = btx[i] < 0 ? -btx[i] : btx[i]; if (v > b_tpk) b_tpk = v; }
		// The noise floor is FIXED (2026-12-06): set against a reference power, not each block's own received
		// power, which made the noise follow a fade (a flat fade never lowered the S/N) and vanish between
		// transmissions (a receiver tracking its noise floor saw digital silence). --snr: the reference is the far
		// transmitter's mean keyed power over the run so far, so the AVERAGE S/N is as asked and the floor settles
		// within the first bursts (a 2 s EMA moved the floor by up to 4 dB between bursts of different rungs, which
		// no band does and which a receiver's floor tracker rightly found confusing). --pep-snr: a tone at the
		// transmitter's peak, so a burst with lower peaks (more average power at the same peak) gets the same
		// noise. --rel-noise: the old per-block reference.
		if (!rel_noise) {
			auto upd = [&](bool loud, const int16_t *tx, double &mean, double &sum, double &cnt) {
				if (!loud) return;
				double p = 0; for (int i = 0; i < blk; i++) p += double(tx[i]) * tx[i];
				sum += p; cnt += blk; mean = sum / cnt;
			};
			upd(a_loud, atx.data(), a_ema, a_psum, a_pcnt); upd(b_loud, btx.data(), b_ema, b_psum, b_pcnt);
			const double s2 = 1.0 / (double(scale) * double(scale));
			// Carriers and comb lines are "AMP x the signal RMS": the far transmitter's mean keyed RMS over the run,
			// not each block's (2026-12-06: per block, a "steady" line rose and fell with every fade and symbol, so a
			// receiver's line canceller, which works on real steady lines, found nothing it could fit).
			if (a_ema > 0) dirAB.set_interf(std::sqrt(a_ema * s2));
			if (b_ema > 0) dirBA.set_interf(std::sqrt(b_ema * s2));
			if (pep_snr > -900) {
				if (a_tpk > 0) { dirAB.set_snr(pep_snr); dirAB.set_ref(0.5 * double(a_tpk) * a_tpk * s2); }
				if (b_tpk > 0) { dirBA.set_snr(pep_snr); dirBA.set_ref(0.5 * double(b_tpk) * b_tpk * s2); }
			} else {
				if (a_ema > 0) dirAB.set_ref(a_ema * s2);
				if (b_ema > 0) dirBA.set_ref(b_ema * s2);
			}
		}
		// "on air" = this station's TX reaches the channel; "muted" = its RX is deaf while it transmits.
		// Simplex ties them together (keyed => on air AND muted). The fulldup debug path decouples them:
		// everyone is on air and nobody is muted, i.e. the old always-on full-duplex cross-connect.
		const bool a_onair = fulldup || a_keyed, b_onair = fulldup || b_keyed;
		const bool a_muted = !fulldup && a_keyed, b_muted = !fulldup && b_keyed;

		for (int i = 0; i < blk; i++) {   // what each transmitter puts on the air this block (silence if not keyed)
			af[i] = a_onair ? float(atx[i]) / float(scale) : 0.f;
			bf[i] = b_onair ? float(btx[i]) / float(scale) : 0.f;
		}
		double _apre = 0, _atxpk = 0; { static const bool ldbg = std::getenv("SIMPLEX_LEVELDBG") != nullptr; if (ldbg && a_onair) { for (int i = 0; i < blk; i++) { double a = std::fabs((double)af[i]); if (a > _apre) _apre = a; double t = std::fabs((double)atx[i]); if (t > _atxpk) _atxpk = t; } } }
		std::copy(af.begin(), af.end(), af_tx.begin()); std::copy(bf.begin(), bf.end(), bf_tx.begin());   // what went on the air
		radAB.process(af.data(), blk, a_onair);   // the radios' offset / clock difference, before the band
		radBA.process(bf.data(), blk, b_onair);
		dirAB.process(af.data(), blk);   // A's signal propagates toward B (always, to advance the fade clock)
		dirBA.process(bf.data(), blk);   // B's signal propagates toward A
		{ static const bool ldbg = std::getenv("SIMPLEX_LEVELDBG") != nullptr; static int _dn = 0; if (ldbg && a_onair && _dn < 30) { double post = 0; for (int i = 0; i < blk; i++) { double a = std::fabs((double)af[i]); if (a > post) post = a; } std::fprintf(stderr, "[lvl atxpk=%.0f af_pre=%.3f af_post=%.3f ->int16=%.0f]\n", _atxpk, _apre, post, post * scale); _dn++; } }

		// the receiving rigs: recorded noise, SSB filter, AGC (run every block, so their state follows real time)
		if (rigA.active()) {
			std::vector<float> ain_f(bf.begin(), bf.end()), bin_f(af.begin(), af.end());
			rigB.process(af_tx.data(), bin_f.data(), blk, a_onair);
			rigA.process(bf_tx.data(), ain_f.data(), blk, b_onair);
			std::copy(bin_f.begin(), bin_f.end(), af.begin());
			std::copy(ain_f.begin(), ain_f.end(), bf.begin());
		}
		// receiver mute: a keyed station hears nothing of the band; otherwise it hears the arriving signal
		for (int i = 0; i < blk; i++) {
			double vb = b_muted ? 0.0 : double(af[i]) * scale;   // B's RX = A's signal via the A->B channel
			double va = a_muted ? 0.0 : double(bf[i]) * scale;   // A's RX = B's signal via the B->A channel
			brx[i] = int16_t(std::max(-32767.0, std::min(32767.0, vb)));
			arx[i] = int16_t(std::max(-32767.0, std::min(32767.0, va)));
			if (brx[i]) { brx_nz++; int p = brx[i] < 0 ? -brx[i] : brx[i]; if (p > brx_pk) brx_pk = p; }
			if (arx[i]) { arx_nz++; int p = arx[i] < 0 ? -arx[i] : arx[i]; if (p > arx_pk) arx_pk = p; }
		}
		if (!write_block(ain_fd, arx.data(), blk, "A-RX")) break;
		if (!write_block(bin_fd, brx.data(), blk, "B-RX")) break;

		char st = (a_keyed && b_keyed) ? 'X' : a_keyed ? 'A' : b_keyed ? 'B' : '.';
		if (st != last_state) {
			static const bool keylog = std::getenv("SIMPLEX_KEYLOG") != nullptr;
			static long last_change = 0;
			if (keylog) std::fprintf(stderr, "\n[key t=%.3f] %c->%c (prev %.3fs)", double(step) * blk / fs, last_state ? last_state : '.', st, double(step - last_change) * blk / fs);
			last_change = step;
			std::fputc(st, stderr); std::fflush(stderr); last_state = st;
		}
		if (++step % report_every == 0) { std::fputc('|', stderr); std::fflush(stderr); }
		if (step % (report_every * 5) == 0 && a_n && b_n)   // each transmitter's peak-to-average so far
			std::fprintf(stderr, "[TX peak/avg A %.1f dB B %.1f dB]", 10 * std::log10(double(a_tpk) * a_tpk / (a_pw / a_n)), 10 * std::log10(double(b_tpk) * b_tpk / (b_pw / b_n)));
		if (step % (report_every * 5) == 0)   // every ~5 s: cumulative RX energy delivered each way
			std::fprintf(stderr, "[t=%lds RXdelivered A:nz=%ld pk=%d B:nz=%ld pk=%d coll=%ld]",
			             step / report_every, arx_nz, arx_pk, brx_nz, brx_pk, collisions);
	}
	if (a_n && b_n) std::fprintf(stderr, "\n[simplex-sim] transmitters (keyed): A rms %.0f peak %d (peak/avg %.1f dB), B rms %.0f peak %d (peak/avg %.1f dB)",
	                             std::sqrt(a_pw / a_n), a_tpk, 10 * std::log10(double(a_tpk) * a_tpk / (a_pw / a_n)),
	                             std::sqrt(b_pw / b_n), b_tpk, 10 * std::log10(double(b_tpk) * b_tpk / (b_pw / b_n)));
	std::fprintf(stderr, "\n[simplex-sim] done (%ld collision-blocks over %ld); RX delivered: A nz=%ld pk=%d  B nz=%ld pk=%d\n",
	             collisions, step, arx_nz, arx_pk, brx_nz, brx_pk);
	return 0;
}
