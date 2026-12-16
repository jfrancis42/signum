// Streaming two-tone FSK discriminator. Portable C++17, no heap, no FFT:
// suitable for a host build and for the ESP32 (hardware FPU). For a mark/space
// pair centred at fc with shift Hz, each input sample yields a soft value whose
// sign tracks which tone is present (positive toward the higher tone).
//
// Chain: quadrature downmix by fc (NCO) -> FIR low-pass (cutoff ~= shift) ->
// quadrature FM discriminator d = I[n]Q[n-1] - Q[n]I[n-1] (multiply-only;
// proportional to the instantaneous frequency offset from fc).
//
// This replaces the prototype's FFT-Hilbert demod with an equivalent streaming
// form. The protocol's shift polarity inverts each packet; the receiver handles that
// downstream by trying both bit polarities, so this stage needs no AFC sign.
#pragma once

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cmath>
#include <cstddef>
#include "knobs.hpp"

namespace fmodem {

// 2026-12-07 (S/N idea 16): an impulse limiter for the FSK receivers. FSK has a constant envelope, so a
// sample far above the running level is noise (a static crash) and is clipped to k x that level before the
// tones are measured. The level is a slow mean of |x| that ignores what it clips, so a crash cannot pull
// it up. Receive-only (nothing on the air changes). On by default at k = 3; P1_CLIP=k sets k, P1_CLIP=0 turns
// it off. Measured on P1 links in the simulator (4 seeds a channel): NVIS static at 15 dB, links made 1 -> 4
// of 4 and ~0 -> 70 % of the text delivered; noisy urban 15 dB 58 -> 320 characters a minute; residential
// 10 dB 783 -> 1062; clean 6 dB unchanged (1565 / 1568). On atmos 0.2.0's crash-shaped static (4 seeds):
// nvis_crashes 15 dB +40 %, urban_crashes 15 dB +87 %, both at 25 dB unchanged (+1 / +2 %).
struct ImpulseLimiter {
	double lvl = 1000.0;                            // running mean |x| (int16 scale)
	static double k() { static const double v = [] { const char *e = SIGNUM_KNOB("P1_CLIP"); return e ? std::atof(e) : 3.0; }(); return v; }
	float operator()(float x)
	{
		const double kk = k();
		if (kk <= 0) return x;
		const double c = kk * 1.25 * lvl;           // 1.25 mean|x| ~ the RMS of noise
		const double a = std::fabs(double(x));
		lvl += 0.0005 * (std::min(a, c) - lvl);
		if (lvl < 1.0) lvl = 1.0;
		return a > c ? float(x > 0 ? c : -c) : x;
	}
};

template <int MaxTaps = 129>
class FskDiscriminator {
public:
	FskDiscriminator(float sample_rate, float center_hz, float shift_hz)
		: fs_(sample_rate)
	{
		// NCO phase increment for the downmix.
		dphi_ = -2.0f * float(M_PI) * center_hz / fs_;
		// Low-pass cutoff a little above the shift keeps both tones after the
		// downmix (they sit at +-shift/2) while rejecting the sum image.
		design_lowpass(shift_hz * 1.25f);
	}

	// Push one input sample; returns the soft discriminator output.
	float process(float x)
	{
		// Downmix to complex baseband.
		const float c = std::cos(phase_), s = std::sin(phase_);
		phase_ += dphi_;
		if (phase_ < -2.0f * float(M_PI)) phase_ += 2.0f * float(M_PI);
		const float i_in = x * c, q_in = x * s;

		// FIR low-pass on each arm (shared taps and position, separate lines).
		i_bufs_[pos_] = i_in;
		q_bufs_[pos_] = q_in;
		float acc_i = 0.0f, acc_q = 0.0f;
		int idx = pos_;
		for (int k = 0; k < ntaps_; k++) {
			acc_i += taps_[k] * i_bufs_[idx];
			acc_q += taps_[k] * q_bufs_[idx];
			if (--idx < 0) idx = ntaps_ - 1;
		}
		if (++pos_ >= ntaps_) pos_ = 0;

		// Quadrature FM discriminator (multiply-only).
		const float d = acc_i * q_prev_ - acc_q * i_prev_;
		i_prev_ = acc_i;
		q_prev_ = acc_q;
		return d;
	}

	int taps() const { return ntaps_; }

private:
	void design_lowpass(float cutoff_hz)
	{
		ntaps_ = MaxTaps;
		const float fc = cutoff_hz / fs_;            // normalised (cycles/sample)
		const int M = ntaps_ - 1;
		float sum = 0.0f;
		for (int n = 0; n < ntaps_; n++) {
			const float k = n - M / 2.0f;
			// Windowed sinc, Hamming window.
			const float sinc = (k == 0.0f) ? 2.0f * fc
			                               : std::sin(2.0f * float(M_PI) * fc * k) / (float(M_PI) * k);
			const float w = 0.54f - 0.46f * std::cos(2.0f * float(M_PI) * n / M);
			taps_[n] = sinc * w;
			sum += taps_[n];
		}
		for (int n = 0; n < ntaps_; n++) taps_[n] /= sum;   // unity DC gain
	}

	float fs_, dphi_, phase_ = 0.0f;
	int ntaps_ = 0, pos_ = 0;
	std::array<float, MaxTaps> taps_{};
	std::array<float, MaxTaps> i_bufs_{}, q_bufs_{};
	float i_prev_ = 0.0f, q_prev_ = 0.0f;
};

}  // namespace fmodem
