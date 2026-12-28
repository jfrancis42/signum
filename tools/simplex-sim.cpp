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
// signum-loopback-default (snd-aloop) is simpler; for the old always-on two-channel full-duplex path, hfsim-bridge.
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
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <complex>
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
#include "radio_model.hpp"
#include <csignal>
#include <ctime>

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

// The radios (frequency offset, clock difference, phase noise), the transmitter's compression, the receiving rig
// (SSB filter, AGC, recorded noise), T/R recovery, key-up delay and late bursts: tools/radio_model.hpp, shared with
// in-process tests.
using simrig::Radio;
using simrig::Rig;

// A noise recording: a WAV (PCM 16/24/32-bit or IEEE float, any rate; the first channel) resampled to fs with a
// windowed-sinc low-pass at 0.45 fs, or raw s16le mono already at fs. Returned as int16 at full scale.
static std::vector<int16_t> load_noise(const std::string &path, double fs, std::string &err)
{
	std::vector<int16_t> out;
	FILE *f = std::fopen(path.c_str(), "rb");
	if (!f) { err = std::strerror(errno); return out; }
	std::vector<uint8_t> d; { uint8_t b[65536]; size_t g; while ((g = std::fread(b, 1, sizeof b, f)) > 0) d.insert(d.end(), b, b + g); }
	std::fclose(f);
	auto u16 = [&](size_t o) { return uint32_t(d[o]) | uint32_t(d[o + 1]) << 8; };
	auto u32 = [&](size_t o) { return u16(o) | u16(o + 2) << 16; };
	if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) != 0 || std::memcmp(d.data() + 8, "WAVE", 4) != 0) {
		out.resize(d.size() / 2);
		for (size_t i = 0; i < out.size(); i++) out[i] = int16_t(u16(2 * i));
		return out;
	}
	int fmt = 0, ch = 0, bits = 0; double rate = 0; size_t data = 0, dlen = 0;
	for (size_t o = 12; o + 8 <= d.size();) {
		const size_t len = u32(o + 4);
		if (!std::memcmp(d.data() + o, "fmt ", 4) && len >= 16) {
			fmt = int(u16(o + 8)); ch = int(u16(o + 10)); rate = u32(o + 12); bits = int(u16(o + 22));
			if (fmt == 0xFFFE && len >= 26) fmt = int(u16(o + 32));   // WAVE_FORMAT_EXTENSIBLE: the sub-format
		} else if (!std::memcmp(d.data() + o, "data", 4)) { data = o + 8; dlen = std::min(len, d.size() - data); break; }
		o += 8 + len + (len & 1);
	}
	if (!data || ch < 1 || rate <= 0) { err = "not a WAV file I can read (no fmt/data chunk)"; return out; }
	if (!((fmt == 1 && (bits == 16 || bits == 24 || bits == 32)) || (fmt == 3 && bits == 32))) { err = "WAV format " + std::to_string(fmt) + "/" + std::to_string(bits) + " bits not supported"; return out; }
	const size_t bps = size_t(bits / 8), n = dlen / (bps * size_t(ch));
	std::vector<double> x(n);
	for (size_t i = 0; i < n; i++) {
		const size_t o = data + i * bps * size_t(ch);
		if (fmt == 3) { float v; std::memcpy(&v, d.data() + o, 4); x[i] = v; }
		else if (bits == 16) x[i] = int16_t(u16(o)) / 32768.0;
		else if (bits == 24) x[i] = double(int32_t((uint32_t(d[o]) << 8) | (uint32_t(d[o + 1]) << 16) | (uint32_t(d[o + 2]) << 24)) / 256) / 8388608.0;
		else x[i] = double(int32_t(u32(o))) / 2147483648.0;
	}
	std::vector<double> y;
	if (std::fabs(rate - fs) < 0.5) y = x;
	else {
		const double ratio = rate / fs, fc = 0.45 * std::min(1.0, fs / rate) * 2;   // cutoff, in cycles per input sample x2
		const int L = int(std::ceil(16.0 / fc));
		const size_t m = size_t(double(n) / ratio);
		y.resize(m);
		for (size_t j = 0; j < m; j++) {
			const double t = double(j) * ratio; const long c = long(t);
			double acc = 0;
			for (long k = c - L + 1; k <= c + L; k++) {
				if (k < 0 || k >= long(n)) continue;
				const double u = t - double(k), a = M_PI * fc * u;
				const double sinc = std::fabs(u) < 1e-9 ? 1.0 : std::sin(a) / a;
				const double w = 0.5 + 0.5 * std::cos(M_PI * u / L);   // Hann over +-L
				acc += x[size_t(k)] * fc * sinc * w;
			}
			y[j] = acc;
		}
	}
	double pk = 0; for (double v : y) pk = std::max(pk, std::fabs(v));
	const double g = pk > 0 ? 30000.0 / pk : 1.0;   // its level is set later against the signal: use the int16 range
	out.resize(y.size());
	for (size_t i = 0; i < y.size(); i++) out[i] = int16_t(std::lrint(y[i] * g));
	std::fprintf(stderr, "[simplex-sim] noise file: %s, %.0f Hz, %d ch, %zu s -> %zu samples at %.0f Hz\n", path.c_str(), rate, ch, size_t(double(n) / rate), out.size(), fs);
	return out;
}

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
	double ssb_lo = 0, ssb_hi = 0, noise_snr = 99; int agc_mode = 0; std::string noise_file, noise_start;   // the receiving rig                    // radio frequency offset (Hz) and clock difference (ppm), A->B; B->A gets the opposite                          // samples: the channel's Hilbert lookahead (atmos Stream; see --help)
	// 2026-12-10, from the first on-air bench: per-direction S/N, per-station radio errors, the transmitter's
	// compression, the receiver's T/R recovery and AGC knee, key-up delay, late bursts (tools/radio_model.hpp)
	double snr_ab = -999, snr_ba = -999, pep_ab = -999, pep_ba = -999;
	double freq_a = 0, freq_b = 0, pn_dir = 0, pn_a = 0, pn_b = 0;
	double drive[2] = {-999, -999}, rapp[2] = {2, 2}, ampm = 0;
	double tr_ms[2] = {0, 0}, tr_db[2] = {0, 0}, tr_frac[2] = {0, 0};
	double keyup_ms[2] = {0, 0}, late_ms[2] = {0, 0}; bool late_jit[2] = {false, false};
	double agc_decay = 0, agc_knee = 0;
	// the real-radio signal path (--radio PRESET and --radio-* parts; simrig::RadioPath), per transmitting station
	std::string radio_preset[2] = {"", ""};
	double r_comp[2][3] = {{0, 0, 0}, {0, 0, 0}}, r_gate[2][4] = {{0, 0, 0, 0}, {0, 0, 0, 0}}, r_exp[2][2] = {{0, 0}, {0, 0}}, r_noise[2] = {-999, -999};
	bool r_comp_set[2] = {false, false}, r_gate_set[2] = {false, false}, r_exp_set[2] = {false, false}, r_wander_set[2] = {false, false};
	double r_wander[2][2] = {{0, 0}, {0, 0}};
	std::string r_filter[2] = {"", ""};
	if (const char *e = std::getenv("SIMPLEX_RADIO")) radio_preset[0] = radio_preset[1] = e;   // the same as --radio E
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
		else if (a == "--noise-start") noise_start = need(i);
		else if (a == "--qrn") { const char *v = need(i); if (std::sscanf(v, "%lf,%lf", &qrn_eps, &qrn_gamma) != 2) { std::fprintf(stderr, "--qrn EPS,GAMMA\n"); return 2; } }
		else if (a == "--cw") { const char *v = need(i); double hz, amp; if (std::sscanf(v, "%lf,%lf", &hz, &amp) != 2) { std::fprintf(stderr, "--cw HZ,AMP\n"); return 2; } cws.push_back({hz, amp}); }
		else if (a == "--lookahead") lookahead = std::atoi(need(i));
		else if (a == "--snr-ab") snr_ab = std::atof(need(i));
		else if (a == "--snr-ba") snr_ba = std::atof(need(i));
		else if (a == "--pep-snr-ab") pep_ab = std::atof(need(i));
		else if (a == "--pep-snr-ba") pep_ba = std::atof(need(i));
		else if (a == "--freq-a") freq_a = std::atof(need(i));
		else if (a == "--freq-b") freq_b = std::atof(need(i));
		else if (a == "--phase-noise") pn_dir = std::atof(need(i));
		else if (a == "--phase-noise-a") pn_a = std::atof(need(i));
		else if (a == "--phase-noise-b") pn_b = std::atof(need(i));
		else if (a == "--tx-ampm") ampm = std::atof(need(i));
		else if (a == "--agc-decay") agc_decay = std::atof(need(i));
		else if (a == "--agc-knee") agc_knee = std::atof(need(i));
		else if (a.rfind("--tx-drive", 0) == 0 || a.rfind("--tr-recovery", 0) == 0 || a.rfind("--keyup", 0) == 0 || a.rfind("--tx-late", 0) == 0 || a.rfind("--radio", 0) == 0) {
			// per station: --X (both), --X-a, --X-b
			std::string base = a; int lo = 0, hi = 1;
			if (base.size() > 2 && base.compare(base.size() - 2, 2, "-a") == 0) { base.resize(base.size() - 2); hi = 0; }
			else if (base.size() > 2 && base.compare(base.size() - 2, 2, "-b") == 0) { base.resize(base.size() - 2); lo = 1; }
			const char *v = need(i);
			for (int k = lo; k <= hi; k++) {
				if (base == "--tx-drive") { double d, p = 2; if (std::sscanf(v, "%lf,%lf", &d, &p) < 1) { std::fprintf(stderr, "%s DB[,P]\n", a.c_str()); return 2; } drive[k] = d; rapp[k] = p; }
				else if (base == "--tr-recovery") { double m = 0, d = 0, f = 0; if (std::sscanf(v, "%lf,%lf,%lf", &m, &d, &f) < 2) { std::fprintf(stderr, "%s MS,DB[,FRAC]\n", a.c_str()); return 2; } tr_ms[k] = m; tr_db[k] = d; tr_frac[k] = f; }
				else if (base == "--keyup") keyup_ms[k] = std::atof(v);
				else if (base == "--tx-late") { const std::string sv = v; late_ms[k] = std::atof(v); late_jit[k] = sv.find(",j") != std::string::npos; }
				else if (base == "--radio") radio_preset[k] = v;
				else if (base == "--radio-comp") { if (std::sscanf(v, "%lf,%lf,%lf", &r_comp[k][0], &r_comp[k][1], &r_comp[k][2]) != 3) { std::fprintf(stderr, "%s ATT_MS,DEC_MS,DEPTH\n", a.c_str()); return 2; } r_comp_set[k] = true; }
				else if (base == "--radio-gate") { if (std::sscanf(v, "%lf,%lf,%lf,%lf", &r_gate[k][0], &r_gate[k][1], &r_gate[k][2], &r_gate[k][3]) != 4) { std::fprintf(stderr, "%s ATT_MS,DEC_MS,THR_DB,N\n", a.c_str()); return 2; } r_gate_set[k] = true; }
				else if (base == "--radio-expand") { if (std::sscanf(v, "%lf,%lf", &r_exp[k][0], &r_exp[k][1]) != 2) { std::fprintf(stderr, "%s THR_DB,N\n", a.c_str()); return 2; } r_exp_set[k] = true; }
				else if (base == "--radio-noise") r_noise[k] = std::atof(v);
				else if (base == "--radio-wander") { if (std::sscanf(v, "%lf,%lf", &r_wander[k][0], &r_wander[k][1]) != 2) { std::fprintf(stderr, "%s DB,HZ\n", a.c_str()); return 2; } r_wander_set[k] = true; }
				else if (base == "--radio-filter") r_filter[k] = v;
				else { std::fprintf(stderr, "simplex-sim: unknown arg %s\n", a.c_str()); return 2; }
			}
		}
		else if (a == "-h" || a == "--help") {
			std::printf(
			    "usage: simplex-sim --a-out F --a-in F --b-out F --b-in F [options]\n"
			    "  one simplex (half-duplex) channel joining two signum FIFO-link stations.\n"
			    "  --a-out/--b-out  the station's TX FIFO (we read it)\n"
			    "  --a-in/--b-in    the station's RX FIFO (we write it)\n"
			    "  --preset P       clean (default) or, with the atmosphere built in,\n"
			    "                   quiet_rural|residential|noisy_urban|polar_flutter|nvis\n"
			    "                   (newer atmos: also nvis_crashes|urban_crashes)\n"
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
			    "  --noise-file F   real recorded band noise, looped: a WAV (16/24/32-bit PCM or float, any rate,\n"
			    "                   first channel, resampled) or raw s16le mono at the sim rate. Alone it REPLACES\n"
			    "                   the synthetic noise floor, at the --pep-snr / --snr level\n"
			    "  --noise-snr dB   keep the synthetic floor and add the recording on top at this S/N (3 kHz)\n"
			    "  --noise-start S  where each receiver starts in the recording: 'seed' = a point drawn from --seed for\n"
			    "                   each (paired seeds then hear different noise), or seconds for A (B half the file\n"
			    "                   later); default A at 0 and B half the file later, whatever the seed\n"
			    "  --qrn EPS,GAMMA  impulsive noise (Class-A: fraction EPS of samples GAMMA x the floor power)   --no-qrn\n"
			    "  --cw HZ,AMP      add a steady carrier (AMP x the signal RMS; repeatable)   --no-cw  drop the preset's\n"
			    "  --no-comb        drop the preset's power-line comb (it is anchored to the SIGNAL RMS, so it stays\n"
			    "                   ~11 dB below the signal whatever the SNR)\n"
			    "  --lookahead N    the channel's Hilbert lookahead, samples of added delay (default 128; 0 = the old\n"
			    "                   zero-delay transform, which distorts ~27 dB below the signal whenever it fades)\n"
			    "  real-radio behaviour (any build; off by default; X-a / X-b = station A / B only, X = both):\n"
			    "  --snr-ab dB / --snr-ba dB          S/N of the A->B / B->A direction (default --snr)\n"
			    "  --pep-snr-ab dB / --pep-snr-ba dB  the same against the transmitter's peak (default --pep-snr)\n"
			    "  --freq-a HZ / --freq-b HZ  each radio's frequency error; adds (A - B) to --freq-offset\n"
			    "  --phase-noise HZ   oscillator phase noise on each direction (Wiener, Lorentzian linewidth HZ)\n"
			    "  --phase-noise-a/-b HZ  one station's oscillator: added to both directions (its TX and its RX)\n"
			    "  --tx-drive[-a|-b] DB[,P]  the transmitter's ALC/PA compresses the envelope (Rapp, smoothness P,\n"
			    "                   default 2), saturating DB below the loudest envelope it has sent: OFDM peaks\n"
			    "                   distort, a constant-envelope M-FSK burst does not\n"
			    "  --tx-ampm DEG    the compression's AM/PM: phase shift at saturation (with --tx-drive)\n"
			    "  --tr-recovery[-a|-b] MS,DB[,FRAC]  after its own transmission the receiver is muted for FRAC of\n"
			    "                   MS ms, then DB dB low for the rest (FT-817 ~100,5; IC-7300 ~100,0,0.33)\n"
			    "  --agc-decay S    each receiver's AGC with this decay (implies --agc)\n"
			    "  --agc-knee DB    the AGC ignores anything DB below the far transmitter's level, so its gain\n"
			    "                   rises by at most DB between bursts (default: no knee, unlimited)\n"
			    "  --keyup[-a|-b] MS  the radio radiates MS ms after it is keyed: the start of each burst is cut\n"
			    "  --tx-late[-a|-b] MS[,j]  each burst goes on the air MS ms late (,j: a random 0..MS)\n"
			    "  the radios' own signal path, fitted to the 2026-12-15 bench (any build; off by default; applied to\n"
			    "  what each station radiates; -a / -b = what station A / B sends; env SIMPLEX_RADIO=P = --radio P):\n"
			    "  --radio[-a|-b] P   bench: A sends like the IC-7300, B like the FT-817 (as each was heard);\n"
			    "                   ic7300 / ft817: that radio's path; none: off. The parts below override a preset's\n"
			    "  --radio-comp[-a|-b] ATT,DEC,DEPTH  envelope-following gain (ALC/AGC): attack/decay ms, depth 0..1\n"
			    "  --radio-gate[-a|-b] ATT,DEC,THR,N  downward expander on the detected envelope, THR dB below the peak\n"
			    "  --radio-expand[-a|-b] THR,N        the same on the instantaneous envelope (AM/AM expansion)\n"
			    "  --radio-wander[-a|-b] DB,HZ        a slow random gain: rms DB, bandwidth HZ (one pole)\n"
			    "  --radio-noise[-a|-b] DB            noise carried on the transmission, DB re its mean power (e.g. -20)\n"
			    "  --radio-filter[-a|-b] F            the path's measured filter: ic7300 | ft817 | none\n");
			return 0;
		} else { std::fprintf(stderr, "simplex-sim: unknown arg %s\n", a.c_str()); return 2; }
	}
	if (aout.empty() || ain.empty() || bout.empty() || bin.empty()) {
		std::fprintf(stderr, "usage: simplex-sim --a-out F --a-in F --b-out F --b-in F [options]  (--help)\n");
		return 2;
	}
	if (latency < 0) latency = 2 * blk;
	if (snr_ab < -900) snr_ab = snr;
	if (snr_ba < -900) snr_ba = snr;
	if (pep_ab < -900) pep_ab = pep_snr;
	if (pep_ba < -900) pep_ba = pep_snr;
	if (agc_decay > 0 && !agc_mode) agc_mode = 3;
	f_off += freq_a - freq_b;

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
	auto mkchan = [&](const std::string &name, double snr) -> hfsim::Channel {
		// clean: no static either. hfsim::Channel's default ImpulsiveNoise is (0.02, 100), so until 2026-12-18 an
		// override on the clean preset (--no-cw, --cw, --doppler, ...), which turns the channel on, silently added
		// impulses on 2 % of the samples at 20 dB over the floor; --qrn still sets them explicitly.
		if (name == "clean") { hfsim::Channel c; c.fs = fs; c.prop.fs = fs; c.snr_db = snr; c.impulse = hfsim::ImpulsiveNoise(0.0, 0.0); return c; }
		hfsim::Channel c;
		if (name == "quiet_rural") c = hfsim::Channel::quiet_rural(fs);
		else if (name == "residential") c = hfsim::Channel::residential(fs);
		else if (name == "noisy_urban") c = hfsim::Channel::noisy_urban(fs);
		else if (name == "polar_flutter") c = hfsim::Channel::polar_flutter(fs);
		else if (name == "nvis") c = hfsim::Channel::nvis_nearby_storm(fs);
#ifdef HFSIM_HAS_PRESET_BY_NAME
		else if (hfsim::Channel::by_name(name, fs, c)) {}   // atmos presets added since (nvis_crashes, urban_crashes, ...)
#endif
		else { std::fprintf(stderr, "simplex-sim: unknown preset '%s'\n", name.c_str()); std::exit(2); }
		if (snr < 90) c.snr_db = snr;   // explicit --snr overrides the preset's S/N
		return c;
	};
	auto mkchan_ovr = [&](const std::string &name, double snr) -> hfsim::Channel {
		hfsim::Channel c = mkchan(name, snr);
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
	hfsim::Channel chAB = mkchan_ovr(pname, snr_ab), chBA = mkchan_ovr(pname, snr_ba);
	Direction dirAB(fs, scale, snr_ab, seed, chAB, atmos, size_t(std::max(0, lookahead)));                                   // A -> B
	Direction dirBA(fs, scale, snr_ba, seed ^ 0x9E3779B97F4A7C15ull, chBA, atmos, size_t(std::max(0, lookahead)));           // B -> A
#else
	Direction dirAB(fs, scale, snr_ab, seed);                                             // A -> B
	Direction dirBA(fs, scale, snr_ba, seed ^ 0x9E3779B97F4A7C15ull);                     // B -> A
#endif

	const double pn = pn_dir + pn_a + pn_b;          // both oscillators of a path add their linewidths
	Radio radAB(fs, f_off, ppm, pn, seed ^ 0xA5A5), radBA(fs, -f_off, -ppm, pn, seed ^ 0x5A5A);
	simrig::TxChain txA, txB;                      // A's transmitter, B's
	simrig::TrRecovery trA, trB;                   // A's receiver after A's own transmission, B's
	simrig::KeyUp kuA, kuB;
	simrig::BurstDelay lateA, lateB;
	simrig::RadioPath rpA, rpB;                    // what A radiates, what B radiates (--radio)
	for (int k = 0; k < 2; k++) {
		simrig::RadioPath &rp = k ? rpB : rpA;
		rp.fs = fs; rp.rng.seed(seed ^ (0x7AD1ull * (k + 3)));
		const std::string &p = radio_preset[k];
		if (p == "bench") simrig::bench_radio(rp, k == 0);
		else if (p == "ic7300" || p == "ft817") simrig::bench_radio(rp, p == "ic7300");
		else if (!p.empty() && p != "none") { std::fprintf(stderr, "simplex-sim: --radio %s: unknown (bench, ic7300, ft817, none)\n", p.c_str()); return 2; }
		if (r_comp_set[k]) { rp.c_att_ms = r_comp[k][0]; rp.c_dec_ms = r_comp[k][1]; rp.c_depth = r_comp[k][2]; }
		if (r_gate_set[k]) { rp.e_att_ms = r_gate[k][0]; rp.e_dec_ms = r_gate[k][1]; rp.e_thr_db = r_gate[k][2]; rp.e_n = r_gate[k][3]; }
		if (r_exp_set[k]) { rp.x_thr_db = r_exp[k][0]; rp.x_n = r_exp[k][1]; }
		if (r_noise[k] > -900) rp.n_db = r_noise[k];
		if (r_wander_set[k]) { rp.w_db = r_wander[k][0]; rp.w_hz = r_wander[k][1]; }
		if (r_filter[k] == "ic7300" || r_filter[k] == "ft817") rp.set_filter(simrig::bench_filter(r_filter[k] == "ic7300"));
		else if (r_filter[k] == "none") rp.fir.clear();
		else if (!r_filter[k].empty()) { std::fprintf(stderr, "simplex-sim: --radio-filter %s: unknown (ic7300, ft817, none)\n", r_filter[k].c_str()); return 2; }
		if (rp.active())
			std::fprintf(stderr, "[simplex-sim] %c radio path: compressor %s, wander %s, gate %s, expansion %s, carried noise %s, filter %s\n", char('A' + k),
			             rp.comp() ? (std::to_string(rp.c_att_ms) + "/" + std::to_string(rp.c_dec_ms) + " ms depth " + std::to_string(rp.c_depth)).c_str() : "off",
			             rp.wander() ? (std::to_string(rp.w_db) + " dB at " + std::to_string(rp.w_hz) + " Hz").c_str() : "off",
			             rp.gate() ? (std::to_string(rp.e_thr_db) + " dB below peak, n " + std::to_string(rp.e_n)).c_str() : "off",
			             rp.expand() ? (std::to_string(rp.x_thr_db) + " dB below peak, n " + std::to_string(rp.x_n)).c_str() : "off",
			             rp.n_db > -900 ? (std::to_string(rp.n_db) + " dB").c_str() : "off", rp.fir.empty() ? "off" : "measured");
	}
	{
		simrig::TxChain *tx[2] = {&txA, &txB}; simrig::TrRecovery *tr[2] = {&trA, &trB};
		simrig::KeyUp *ku[2] = {&kuA, &kuB}; simrig::BurstDelay *lt[2] = {&lateA, &lateB};
		for (int k = 0; k < 2; k++) {
			tx[k]->drive_db = drive[k]; tx[k]->rapp_p = rapp[k]; tx[k]->ampm_deg = ampm;
			tr[k]->fs = fs; tr[k]->ms = tr_ms[k]; tr[k]->atten_db = tr_db[k]; tr[k]->mute_frac = tr_frac[k];
			ku[k]->fs = fs; ku[k]->ms = keyup_ms[k];
			lt[k]->fs = fs; lt[k]->max_ms = late_ms[k]; lt[k]->jitter = late_jit[k]; lt[k]->rng.seed(seed ^ (0x1111ull * (k + 1)));
			const char st = char('A' + k);
			if (tx[k]->active()) std::fprintf(stderr, "[simplex-sim] %c transmitter: compression, saturates %.1f dB below its loudest envelope (Rapp p %.1f, AM/PM %.0f deg)\n", st, drive[k], rapp[k], ampm);
			if (tr[k]->active()) std::fprintf(stderr, "[simplex-sim] %c receiver: T/R recovery %.0f ms (first %.0f%% muted, then %.1f dB down)\n", st, tr_ms[k], tr_frac[k] * 100, tr_db[k]);
			if (ku[k]->active()) std::fprintf(stderr, "[simplex-sim] %c radio: radiates %.0f ms after key-up\n", st, keyup_ms[k]);
			if (lt[k]->active()) std::fprintf(stderr, "[simplex-sim] %c bursts: %s%.0f ms late\n", st, late_jit[k] ? "up to " : "", late_ms[k]);
		}
	}
	if (snr_ab != snr_ba || pep_ab != pep_ba) std::fprintf(stderr, "[simplex-sim] asymmetric: A->B %s %.1f dB, B->A %s %.1f dB\n", pep_ab > -900 ? "pep-snr" : "snr", pep_ab > -900 ? pep_ab : snr_ab, pep_ba > -900 ? "pep-snr" : "snr", pep_ba > -900 ? pep_ba : snr_ba);
	std::vector<int16_t> noise_pcm;
	// --noise-file alone: the recording IS the band's noise (the synthetic floor is off) at the --pep-snr / --snr
	// level. With --noise-snr it is added on top of the synthetic floor at its own level.
	const bool rec_only = !noise_file.empty() && noise_snr >= 90;
	if (!noise_file.empty()) {
		std::string err;
		noise_pcm = load_noise(noise_file, fs, err);
		if (!err.empty()) { std::fprintf(stderr, "%s: %s\n", noise_file.c_str(), err.c_str()); return 1; }
		if (noise_pcm.size() < size_t(fs)) { std::fprintf(stderr, "%s: under a second of audio\n", noise_file.c_str()); return 1; }
		if (rec_only) noise_snr = pep_snr > -900 ? pep_snr : snr < 90 ? snr : 15;
	}
	Rig rigA, rigB;                                // A's receiver and B's
	for (Rig *r : {&rigA, &rigB}) {
		r->fs = fs;
		if (ssb_hi > ssb_lo && ssb_lo > 0) r->set_ssb(ssb_lo, ssb_hi, fs);
		if (agc_mode) { r->set_agc(agc_mode, fs, agc_decay); r->agc_knee_db = agc_knee; }
		if (!noise_pcm.empty()) {
			r->noise = &noise_pcm; r->nsnr = noise_snr;
			// S/N "in 3 kHz": the recording's power in a 3 kHz band (300-3300 Hz, 4th order each side), not its
			// total, which a rig's SSB filter squeezes into ~2.4 kHz (scaling by the total would leave it ~3 dB
			// louder in-band than asked). For white noise this equals the synthetic floor's (fs/2)/3000 rule.
			static double band_rms = -1;
			if (band_rms < 0) {
				Rig::Bq h1 = Rig::biquad(300, fs, 0.707, false), h2 = h1, l1 = Rig::biquad(3300, fs, 0.707, true), l2 = l1;
				double p = 0;
				for (int16_t v : noise_pcm) { const double y = l2.step(l1.step(h2.step(h1.step(v)))); p += y * y; }
				// the filter's noise bandwidth is not exactly 3000 Hz: correct by it (exact for white noise)
				double enbw = 0;
				for (int k = 1; k < 4800; k++) {
					const double f = (fs / 2) * k / 4800.0, w = 2 * M_PI * f / fs;
					auto mag2 = [&](const Rig::Bq &q) {
						const std::complex<double> z1 = std::polar(1.0, -w), z2 = z1 * z1;
						return std::norm((q.b0 + q.b1 * z1 + q.b2 * z2) / (1.0 + q.a1 * z1 + q.a2 * z2));
					};
					enbw += mag2(h1) * mag2(h1) * mag2(l1) * mag2(l1) * (fs / 2) / 4800.0;
				}
				band_rms = std::sqrt(p / double(noise_pcm.size()) * 3000.0 / enbw) + 1e-9;
				std::fprintf(stderr, "[simplex-sim] noise file: 300-3300 Hz measuring filter, noise bandwidth %.0f Hz\n", enbw);
			}
			r->nrms = band_rms;
		}
	}
	if (rec_only) {                                // the recording alone: each receiver at its own direction's level
		rigB.nsnr = pep_ab > -900 ? pep_ab : snr_ab < 90 ? snr_ab : 15;
		rigA.nsnr = pep_ba > -900 ? pep_ba : snr_ba < 90 ? snr_ba : 15;
	}
	rigB.npos = noise_pcm.size() / 2;              // the two receivers hear different stretches of the recording
	if (!noise_pcm.empty() && !noise_start.empty()) {
		const size_t L = noise_pcm.size();
		if (noise_start == "seed") {               // 2026-12-18: paired seeds hear different stretches of the recording
			std::mt19937_64 nr(seed ^ 0x0153A11Dull);
			rigA.npos = size_t(nr() % L); rigB.npos = size_t(nr() % L);
		} else {
			rigA.npos = size_t(std::max(0.0, std::atof(noise_start.c_str())) * fs) % L;
			rigB.npos = (rigA.npos + L / 2) % L;
		}
		std::fprintf(stderr, "[simplex-sim] noise file: A starts at %.1f s, B at %.1f s of %.1f s\n", double(rigA.npos) / fs, double(rigB.npos) / fs, double(L) / fs);
	}
	if (rigA.active()) std::fprintf(stderr, "[simplex-sim] receivers: ssb %s, agc %s, recorded noise %s\n", ssb_hi > 0 ? "on" : "off", agc_mode == 1 ? "fast" : agc_mode == 2 ? "slow" : agc_mode == 3 ? "custom" : "off", noise_pcm.empty() ? "none" : noise_file.c_str());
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
	{   // SIGTERM/SIGINT end the loop (the blocked FIFO read returns EINTR) so the summary below is printed
		struct sigaction sa; std::memset(&sa, 0, sizeof sa);
		sa.sa_handler = [](int) { g_stop.store(true); };
		sigaction(SIGTERM, &sa, nullptr); sigaction(SIGINT, &sa, nullptr);
	}
	std::vector<int16_t> atx(blk), btx(blk), arx(blk), brx(blk);
	std::vector<float> af(blk), bf(blk), af_tx(blk), bf_tx(blk), ain_f(blk), bin_f(blk);
	const int hang_blocks = std::max(1, int(std::lround(hang_s * fs / blk)));
	int a_hang = 0, b_hang = 0;
	long collisions = 0, coll_episodes = 0, step = 0;
	// each transmitter's keyed power and peak AS RADIATED (after its compression and key-up cut), int16 units
	double a_pw = 0, b_pw = 0; long a_n = 0, b_n = 0; double a_tpk = 0, b_tpk = 0;
	double a_ema = 0, b_ema = 0, a_psum = 0, a_pcnt = 0, b_psum = 0, b_pcnt = 0;   // mean keyed power over the run
	long arx_nz = 0, brx_nz = 0; int arx_pk = 0, brx_pk = 0;   // RX energy delivered each way
	// compact keying timeline on stderr: '.' idle, 'A'/'B' one keyed, 'X' collision (both keyed)
	const long report_every = std::lround(fs / blk);   // ~1 s
	char last_state = 0;
	const double s2 = 1.0 / (double(scale) * double(scale));
	const bool ldbg = std::getenv("SIMPLEX_LEVELDBG") != nullptr;
	int ldbg_n = 0;

	while (!g_stop.load()) {
		if (!read_block(aout_fd, atx.data(), blk, "A-TX")) break;
		if (!read_block(bout_fd, btx.data(), blk, "B-TX")) break;
		lateA.process(atx.data(), blk);   // a late burst (--tx-late): before anything sees it
		lateB.process(btx.data(), blk);

		// keying with hang: keyed now if TX is loud, or within the hang tail of the last loud block
		const bool a_loud = block_peak(atx.data(), blk) > keythresh;
		const bool b_loud = block_peak(btx.data(), blk) > keythresh;
		if (a_loud) a_hang = hang_blocks; else if (a_hang > 0) a_hang--;
		if (b_loud) b_hang = hang_blocks; else if (b_hang > 0) b_hang--;
		const bool a_keyed = a_loud || a_hang > 0;
		const bool b_keyed = b_loud || b_hang > 0;
		if (a_keyed && b_keyed) collisions++;
		// "on air" = this station's TX reaches the channel; "muted" = its RX is deaf while it transmits.
		// Simplex ties them together (keyed => on air AND muted). The fulldup debug path decouples them:
		// everyone is on air and nobody is muted, i.e. the old always-on full-duplex cross-connect.
		const bool a_onair = fulldup || a_keyed, b_onair = fulldup || b_keyed;
		const bool a_muted = !fulldup && a_keyed, b_muted = !fulldup && b_keyed;

		for (int i = 0; i < blk; i++) {   // what each transmitter is given this block (silence if not keyed)
			af[i] = a_onair ? float(atx[i]) / float(scale) : 0.f;
			bf[i] = b_onair ? float(btx[i]) / float(scale) : 0.f;
		}
		txA.process(af.data(), blk, a_onair);   // the power stage's compression (--tx-drive), always run (fixed delay)
		txB.process(bf.data(), blk, b_onair);
		rpA.process(af.data(), blk, a_onair);   // the radio's own signal path (--radio): envelope gain, carried noise, filter
		rpB.process(bf.data(), blk, b_onair);
		kuA.process(af.data(), blk, a_onair);   // the radio not radiating yet after key-up (--keyup)
		kuB.process(bf.data(), blk, b_onair);
		if (a_loud) for (int i = 0; i < blk; i++) { const double v = double(af[i]) * scale; a_pw += v * v; a_n++; if (std::fabs(v) > a_tpk) a_tpk = std::fabs(v); }
		if (b_loud) for (int i = 0; i < blk; i++) { const double v = double(bf[i]) * scale; b_pw += v * v; b_n++; if (std::fabs(v) > b_tpk) b_tpk = std::fabs(v); }
		// The noise floor is FIXED (2026-12-06): set against a reference power, not each block's own received
		// power, which made the noise follow a fade (a flat fade never lowered the S/N) and vanish between
		// transmissions (a receiver tracking its noise floor saw digital silence). --snr: the reference is the far
		// transmitter's mean keyed power over the run so far, so the AVERAGE S/N is as asked and the floor settles
		// within the first bursts (a 2 s EMA moved the floor by up to 4 dB between bursts of different rungs, which
		// no band does and which a receiver's floor tracker rightly found confusing). --pep-snr: a tone at the
		// transmitter's peak, so a burst with lower peaks (more average power at the same peak) gets the same
		// noise. --rel-noise: the old per-block reference. Both are measured on what is RADIATED (after --tx-drive).
		// Each direction has its own S/N (--snr-ab / --snr-ba, --pep-snr-ab / --pep-snr-ba).
		if (!rel_noise) {
			auto upd = [&](bool loud, const float *tx, double &mean, double &sum, double &cnt) {
				if (!loud) return;
				double p = 0; for (int i = 0; i < blk; i++) { const double v = double(tx[i]) * scale; p += v * v; }
				sum += p; cnt += blk; mean = sum / cnt;
			};
			upd(a_loud, af.data(), a_ema, a_psum, a_pcnt); upd(b_loud, bf.data(), b_ema, b_psum, b_pcnt);
			// Carriers and comb lines are "AMP x the signal RMS": the far transmitter's mean keyed RMS over the run,
			// not each block's (2026-12-06: per block, a "steady" line rose and fell with every fade and symbol, so a
			// receiver's line canceller, which works on real steady lines, found nothing it could fit).
			if (a_ema > 0) dirAB.set_interf(std::sqrt(a_ema * s2));
			if (b_ema > 0) dirBA.set_interf(std::sqrt(b_ema * s2));
			auto setdir = [&](Direction &d, Rig &r, double pep, double mean, double tpk) {
				if (pep > -900) { if (tpk > 0) { d.set_snr(rec_only ? 99 : pep); d.set_ref(0.5 * tpk * tpk * s2); r.ref_p = 0.5 * tpk * tpk * s2; } }
				else if (mean > 0) { if (rec_only) d.set_snr(99); d.set_ref(mean * s2); r.ref_p = mean * s2; }   // (until 2026-12-18 --snr kept the synthetic floor under the recording)
			};
			setdir(dirAB, rigB, pep_ab, a_ema, a_tpk);
			setdir(dirBA, rigA, pep_ba, b_ema, b_tpk);
		}
		if (a_ema > 0) rigB.agc_ref = std::sqrt(a_ema * s2);   // the AGC knee's reference (--agc-knee)
		if (b_ema > 0) rigA.agc_ref = std::sqrt(b_ema * s2);
		double l_pre = 0;
		if (ldbg && a_onair) for (int i = 0; i < blk; i++) l_pre = std::max(l_pre, std::fabs(double(af[i])));
		std::copy(af.begin(), af.end(), af_tx.begin()); std::copy(bf.begin(), bf.end(), bf_tx.begin());   // what went on the air
		radAB.process(af.data(), blk, a_onair);   // the radios' offset / clock difference / phase noise, before the band
		radBA.process(bf.data(), blk, b_onair);
		dirAB.process(af.data(), blk);   // A's signal propagates toward B (always, to advance the fade clock)
		dirBA.process(bf.data(), blk);   // B's signal propagates toward A
		if (ldbg && a_onair && ldbg_n < 30) {
			double post = 0; for (int i = 0; i < blk; i++) post = std::max(post, std::fabs(double(af[i])));
			std::fprintf(stderr, "[lvl af_pre=%.3f af_post=%.3f ->int16=%.0f]\n", l_pre, post, post * scale); ldbg_n++;
		}

		// the receiving rigs: recorded noise, SSB filter, AGC (run every block, so their state follows real time)
		if (rigA.active()) {
			std::copy(bf.begin(), bf.end(), ain_f.begin()); std::copy(af.begin(), af.end(), bin_f.begin());
			rigB.process(af_tx.data(), bin_f.data(), blk, a_onair);
			rigA.process(bf_tx.data(), ain_f.data(), blk, b_onair);
			std::copy(bin_f.begin(), bin_f.end(), af.begin());
			std::copy(ain_f.begin(), ain_f.end(), bf.begin());
		}
		trA.process(bf.data(), blk, a_keyed);   // A's receiver recovering from A's own transmission (--tr-recovery)
		trB.process(af.data(), blk, b_keyed);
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
			if (keylog) {   // t: channel time; w: wall clock (Unix seconds), to line the timeline up with a test's own clock
				struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
				std::fprintf(stderr, "\n[key t=%.3f w=%.3f] %c->%c (prev %.3fs)", double(step) * blk / fs, double(ts.tv_sec) + ts.tv_nsec * 1e-9, last_state ? last_state : '.', st, double(step - last_change) * blk / fs);
			}
			last_change = step;
			if (st == 'X') coll_episodes++;
			std::fputc(st, stderr); std::fflush(stderr); last_state = st;
		}
		if (++step % report_every == 0) { std::fputc('|', stderr); std::fflush(stderr); }
		if (step % (report_every * 5) == 0 && a_n && b_n)   // each transmitter's peak-to-average so far
			std::fprintf(stderr, "[TX peak/avg A %.1f dB B %.1f dB]", 10 * std::log10(a_tpk * a_tpk / (a_pw / a_n)), 10 * std::log10(b_tpk * b_tpk / (b_pw / b_n)));
		if (step % (report_every * 5) == 0)   // every ~5 s: cumulative RX energy delivered each way
			std::fprintf(stderr, "[t=%lds RXdelivered A:nz=%ld pk=%d B:nz=%ld pk=%d coll=%ld (%ld times, %.1f s)]",
			             step / report_every, arx_nz, arx_pk, brx_nz, brx_pk, collisions, coll_episodes, double(collisions) * blk / fs);
	}
	if (a_n && b_n) std::fprintf(stderr, "\n[simplex-sim] transmitters (keyed, as radiated): A rms %.0f peak %.0f (peak/avg %.1f dB), B rms %.0f peak %.0f (peak/avg %.1f dB)",
	                             std::sqrt(a_pw / a_n), a_tpk, 10 * std::log10(a_tpk * a_tpk / (a_pw / a_n)),
	                             std::sqrt(b_pw / b_n), b_tpk, 10 * std::log10(b_tpk * b_tpk / (b_pw / b_n)));
	std::fprintf(stderr, "\n[simplex-sim] done (%ld collision-blocks over %ld); RX delivered: A nz=%ld pk=%d  B nz=%ld pk=%d\n",
	             collisions, step, arx_nz, arx_pk, brx_nz, brx_pk);
	std::fprintf(stderr, "[simplex-sim] both keyed at once: %ld times, %.2f s in all\n", coll_episodes, double(collisions) * blk / fs);
	return 0;
}
