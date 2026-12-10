// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// tools/radio_model.hpp: what the two RADIOS do to a contact, as opposed to the band. Header-only and free of any
// Signum or atmos dependency, so the same models serve tools/simplex-sim (signum-simplex) and in-process lockstep
// tests (#include "../tools/radio_model.hpp"). Every model is a streaming filter over float blocks that keeps its
// state between calls, and each is a no-op until configured (active() false), so a default-constructed one changes
// nothing.
//
//   Radio       the two radios' frequency difference, their sound-card clock difference, and their oscillators'
//               phase noise (2026-12-05; phase noise 2026-12-10)
//   TxChain     the transmitter's power stage: ALC / PA soft compression of the signal's ENVELOPE (2026-12-10)
//   Rig         the receiving rig: SSB filter, AGC, recorded band noise (2026-12-05; AGC decay/knee 2026-12-10)
//   TrRecovery  the receiver's T/R recovery after its own transmission: muted, then attenuated (2026-12-10)
//   KeyUp       the radio starts radiating some time after it is keyed (2026-12-10)
//   BurstDelay  a burst reaches the air later than the modem meant (a late burst build) (2026-12-10)
//
// The 2026-12-10 models come from the first on-air bench (IC-7300 + FT-817, 6 m, feet apart), which loopback
// testing had never shown: an M-FSK call read 42-54 dB while OFDM blocks decoded at ~10-16 dB on the same path; the
// FT-817 heard ~5 dB low for ~100 ms after its own transmission, and the IC-7300 lost about a third of its samples
// in that time; the two dials differed by ~40 Hz at 50 MHz.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <random>
#include <vector>

namespace simrig {

// A 127-tap Hamming-windowed Hilbert FIR: step(x) returns the analytic sample (re, im) of the input kMid samples
// ago (the real part delayed to match). 63 samples of delay (6.6 ms at 9600 Hz).
struct Hilbert {
	static constexpr int kTaps = 127, kMid = kTaps / 2;
	std::vector<double> h, hist;
	int pos = 0;
	Hilbert() : h(kTaps, 0.0), hist(kTaps, 0.0)
	{
		for (int k = 0; k < kTaps; k++) {
			const int m = k - kMid;
			if (m % 2 == 0) continue;
			const double w = 0.54 - 0.46 * std::cos(2 * M_PI * k / (kTaps - 1));
			h[size_t(k)] = 2.0 / (M_PI * m) * w;
		}
	}
	void step(double x, double &re, double &im)
	{
		hist[size_t(pos)] = x;
		double q = 0;
		for (int k = 0; k < kTaps; k++) q += h[size_t(k)] * hist[size_t((pos - k + kTaps) % kTaps)];
		re = hist[size_t((pos - kMid + kTaps) % kTaps)];
		im = q;
		pos = (pos + 1) % kTaps;
	}
};

// --- the two radios, between the transmitter's audio and the band (2026-12-05). A frequency offset between them
// (each rig's dial and reference differ: a few Hz with TCXOs, 50+ Hz without), a difference between the two sound-card
// clocks (tens of ppm), and (2026-12-10) the oscillators' PHASE NOISE. The offset shifts the analytic signal by f Hz.
// The clock difference is a fractional delay that grows by ppm*1e-6 samples per sample while the station is keyed and
// restarts at key-up. Phase noise is a Wiener (random-walk) phase with a Lorentzian line of pn_hz (3 dB full width):
// phase variance 2*pi*pn_hz per second. Both oscillators of a path (the sender's and the receiver's) add their
// linewidths, so one value per direction covers both. A real synthesizer's phase noise is not Lorentzian (it has a
// flat floor and a close-in skirt), but it is the close-in wander that rotates an OFDM block's carriers between its
// pilots, and that is what the Wiener model gives.
struct Radio {
	double fs, f_off, ppm, pn_hz = 0;
	Hilbert hil;
	double ph = 0, pn = 0;
	std::vector<double> dl; long dw = 0;
	double delay = 0;
	bool was_keyed = false;
	std::mt19937_64 rng{0x5EED};
	std::normal_distribution<double> g{0.0, 1.0};
	Radio(double fs_, double f_, double ppm_, double pn_ = 0, uint64_t seed = 0x5EED)
	    : fs(fs_), f_off(f_), ppm(ppm_), pn_hz(pn_), dl(4096, 0.0), rng(seed) {}
	bool active() const { return f_off != 0 || ppm != 0 || pn_hz > 0; }
	void process(float *buf, int n, bool keyed)
	{
		if (!active()) return;
		if (keyed && !was_keyed) delay = 0;
		was_keyed = keyed;
		const double base = 8.0;
		const double pn_sd = pn_hz > 0 ? std::sqrt(2 * M_PI * pn_hz / fs) : 0;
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
			if (f_off != 0 || pn_hz > 0) {         // single-sideband shift (and phase wander) of the analytic signal
				double re, q;
				hil.step(x, re, q);
				const double p = ph + pn;
				x = re * std::cos(p) - q * std::sin(p);
				ph += 2 * M_PI * f_off / fs;
				if (ph > M_PI) ph -= 2 * M_PI; else if (ph < -M_PI) ph += 2 * M_PI;
				if (pn_sd > 0) { pn += pn_sd * g(rng); if (pn > M_PI) pn -= 2 * M_PI; else if (pn < -M_PI) pn += 2 * M_PI; }
			}
			buf[i] = float(x);
		}
	}
};

// --- the transmitter's power stage (2026-12-10): an ALC / PA that compresses the ENVELOPE of the SSB signal, as an RF
// amplifier does (AM/AM, Rapp model: out = A / (1 + (A/sat)^(2p))^(1/2p), smooth for p ~ 1-2, a hard clip as p grows).
// It is applied to the analytic signal, so a constant-envelope burst (M-FSK, the chirp) passes undistorted and only
// changes level, while an OFDM burst's peaks are squashed into in-band intermodulation that no S/N improves: on the
// bench the M-FSK call read 42-54 dB where OFDM blocks decoded at ~10-16 dB. `drive_db` is how far the transmitter is
// driven past saturation: sat sits drive_db below the loudest envelope this transmitter's audio has had so far (a rig
// whose drive is set so that its peaks, or its loudest mode, push the ALC). drive 0 dB still compresses the peaks
// ~3 dB (p = 1) / ~1.5 dB (p = 2); 6 dB squashes a 9 dB peak-to-average OFDM burst to ~4 dB. Optional AM/PM
// (`ampm_deg`: phase shift at saturation, scaled by (A/sat)^2 and capped there) adds the phase distortion a real PA has.
// The output keeps the input's scale up to sat (it is not normalised back up).
struct TxChain {
	double drive_db = -999, rapp_p = 2, ampm_deg = 0;
	double sat_fixed = 0;   // >0: an absolute saturation envelope (float units) instead of the running-peak rule
	double peak = 0;        // the loudest input envelope so far (while keyed)
	Hilbert hil;
	bool active() const { return drive_db > -900; }
	double sat() const { return sat_fixed > 0 ? sat_fixed : peak * std::pow(10.0, -drive_db / 20.0); }
	void process(float *buf, int n, bool keyed)
	{
		if (!active()) return;
		for (int i = 0; i < n; i++) {
			double re, im;
			hil.step(buf[i], re, im);
			const double a = std::sqrt(re * re + im * im);
			if (keyed && a > peak) peak = a;
			const double s = sat();
			if (a <= 1e-12 || s <= 0) { buf[i] = float(re); continue; }
			const double r = a / s;
			const double ga = 1.0 / std::pow(1.0 + std::pow(r, 2 * rapp_p), 1.0 / (2 * rapp_p));
			double y = re * ga;
			if (ampm_deg != 0) {
				const double phi = ampm_deg * M_PI / 180.0 * std::min(1.0, r * r);
				y = ga * (re * std::cos(phi) - im * std::sin(phi));
			}
			buf[i] = float(y);
		}
	}
};

// --- the RECEIVING rig (2026-12-05): its SSB filter, its AGC, and real recorded band noise. atmos's own SsbFilter and
// Agc reset their state on every call (batch use) and its streaming path applies neither, so these keep state across
// blocks. The filter is 4th order (two high-pass and two low-pass biquads, Q 0.8, as atmos's). The AGC follows the
// envelope (attack ~1.5 ms, decay 100 ms "fast", 500 ms "slow", or agc_decay seconds) toward a fixed level, so it
// pumps on static crashes and recovers after a strong signal, as a rig's does. Without a knee it raises the gain
// without limit between transmissions (the noise floor is brought up to the signal's level); with `agc_knee_db`
// (2026-12-10) it does not act on anything more than that far below the far transmitter's level (`agc_ref`, its mean
// keyed RMS at the channel's input, set by the caller), so a strong burst pulls the gain down and between bursts it
// recovers by at most the knee over the decay time: the noise floor between bursts moves, as on the bench. The
// recorded noise (raw s16le mono at the simulator's rate, looped) is scaled against the measured signal power by the
// same S/N-in-3-kHz convention as --snr.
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
	double agc_knee_db = 0, agc_ref = 0;   // knee: 0 = none (the gain follows the envelope all the way down)
	const std::vector<int16_t> *noise = nullptr; size_t npos = 0; double nsnr = 99, nrms = 1, sig_p = 0; double fs = 9600;
	double ref_p = 0;   // >0: the recording's level is set against this fixed power (the --pep-snr / --snr reference)
	void set_ssb(double lo, double hi, double fs_) { fs = fs_; ssb = true; hp1 = hp2 = biquad(lo, fs, 0.8, false); lp1 = lp2 = biquad(hi, fs, 0.8, true); }
	// mode 1 fast (100 ms), 2 slow (500 ms), 3 custom (decay_s)
	void set_agc(int mode, double fs_, double decay_s = 0.5)
	{
		fs = fs_; agc = mode; att = 1.0 - std::exp(-1.0 / (0.0015 * fs));
		const double d = mode == 1 ? 0.1 : mode == 2 ? 0.5 : decay_s;
		dec = 1.0 - std::exp(-1.0 / (d * fs));
	}
	bool active() const { return ssb || agc || noise; }
	// the AGC's current gain (linear; diagnostics)
	double agc_gain() const { const double k = agc_knee_db > 0 && agc_ref > 0 ? agc_ref * std::pow(10.0, -agc_knee_db / 20.0) : 0; return target / (k > 0 ? std::max(env, k) : env + 1e-4); }
	// tx: what the far transmitter put on the air this block (to measure the signal power); y: what arrives
	void process(const float *tx, float *y, int n, bool far_keyed)
	{
		if (noise && !noise->empty()) {
			if (far_keyed && ref_p <= 0) { double p = 0; for (int i = 0; i < n; i++) p += double(tx[i]) * tx[i]; p /= n; sig_p = sig_p > 0 ? 0.995 * sig_p + 0.005 * p : p; }
			const double rp = ref_p > 0 ? ref_p : sig_p;
			if (rp > 0) {
				const double g = std::sqrt(rp * std::pow(10.0, -nsnr / 10.0)) / nrms;   // nrms: its RMS in 300-3300 Hz
				for (int i = 0; i < n; i++) { y[i] += float(g * (*noise)[npos]); if (++npos >= noise->size()) npos = 0; }
			}
		}
		const double knee = agc_knee_db > 0 && agc_ref > 0 ? agc_ref * std::pow(10.0, -agc_knee_db / 20.0) : 0;
		for (int i = 0; i < n; i++) {
			double v = y[i];
			if (ssb) v = lp2.step(lp1.step(hp2.step(hp1.step(v))));
			if (agc) { const double a = std::fabs(v); env += (a > env ? att : dec) * (a - env); v *= target / (knee > 0 ? std::max(env, knee) : env + 1e-4); }
			y[i] = float(v);
		}
	}
};

// --- the receiver's T/R recovery after its OWN transmission (2026-12-10). A transceiver switching back to receive
// is not instantly at full sensitivity: on the bench the FT-817 heard ~5 dB low for the first ~100 ms, and the
// IC-7300 lost about a third of its samples in the first 100 ms. For `ms` after the station's keying ends, the first
// `mute_frac` of that window is silent and the rest `atten_db` down, then full gain. (The real shape is not known in
// detail: a contiguous unmute delay then a step is the simplest reading of those two observations.) Apply it to the
// receiver's audio after everything else; `own_keyed` is this station's keying (with the simulator's VOX hang).
struct TrRecovery {
	double fs = 9600, ms = 0, atten_db = 0, mute_frac = 0;
	long since = 1L << 40;
	bool was_keyed = false;
	bool active() const { return ms > 0 && (atten_db > 0 || mute_frac > 0); }
	void process(float *buf, int n, bool own_keyed)
	{
		if (!active()) return;
		if (was_keyed && !own_keyed) since = 0;
		was_keyed = own_keyed;
		if (own_keyed) return;
		const long len = long(ms * 1e-3 * fs), mute = long(mute_frac * double(len));
		const float g = float(std::pow(10.0, -atten_db / 20.0));
		for (int i = 0; i < n; i++, since++) {
			if (since >= len) break;
			buf[i] = since < mute ? 0.f : buf[i] * g;
		}
	}
	bool recovering() const { return since < long(ms * 1e-3 * fs); }
};

// --- key-up delay (2026-12-10): the radio starts radiating `ms` after it is keyed. The modem's audio for that time is
// lost (the start of the burst is cut), while the station already counts as transmitting (its receiver is muted).
// Signum's FIFO link carries no PTT line, so "keyed" is the simulator's VOX edge: the cut is measured from the first
// loud block of a transmission.
struct KeyUp {
	double fs = 9600, ms = 0;
	long since = 1L << 40;
	bool was_keyed = false;
	bool active() const { return ms > 0; }
	void process(float *buf, int n, bool keyed)
	{
		if (!active()) return;
		if (keyed && !was_keyed) since = 0;
		was_keyed = keyed;
		const long len = long(ms * 1e-3 * fs);
		for (int i = 0; i < n; i++, since++) if (since < len) buf[i] = 0.f;
	}
};

// --- a late burst (2026-12-10): each transmission reaches the air `max_ms` (or, with `jitter`, a random 0..max_ms)
// later than the modem wrote it, as when its burst is still being made when it is due. Works on the modem's TX stream
// before anything else: at the first non-silent block after `hang_ms` of silence it inserts the delay; the silence
// after the burst is shortened to catch up, so the stream's latency returns to zero between bursts. The modem itself
// does not know: its own timers run as if it had sent on time, which is the case this models (a sender's late start
// that the receiver's timing must absorb). Signum's own async burst build already starts a burst its measured make
// time late (150 ms before the first is measured) in real time; this adds a delay on top, e.g. a slower computer.
struct BurstDelay {
	double fs = 9600, max_ms = 0, hang_ms = 50;
	bool jitter = false;
	std::deque<int16_t> q;
	long silent = 1L << 40;
	std::mt19937_64 rng{0xB0057};
	bool active() const { return max_ms > 0; }
	void process(int16_t *buf, int n)
	{
		if (!active()) return;
		bool any = false;
		for (int i = 0; i < n; i++) if (buf[i] != 0) { any = true; break; }
		if (any) {
			if (silent > long(hang_ms * 1e-3 * fs)) {
				const double d = jitter ? std::uniform_real_distribution<double>(0.0, max_ms)(rng) : max_ms;
				q.insert(q.end(), size_t(d * 1e-3 * fs), int16_t(0));
			}
			silent = 0;
			q.insert(q.end(), buf, buf + n);
		} else {
			silent += n;
			if (q.size() < size_t(n)) q.insert(q.end(), size_t(n) - q.size(), int16_t(0));   // drop the rest: catch up
		}
		for (int i = 0; i < n; i++) { buf[i] = q.front(); q.pop_front(); }
	}
};

}  // namespace simrig
