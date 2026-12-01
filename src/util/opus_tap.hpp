// opus_tap.hpp: RX-audio monitoring (feature 4). Encodes the modem's received audio (9600 Hz mono) to Opus so
// the web GUI can listen to the radio from anywhere. Upsamples 9600 -> 48 kHz with the modem's own resampler,
// buffers into 20 ms frames, and Opus-encodes each; the frontend sends each packet as one binary WebSocket
// frame (a WebSocket is TCP, so there is no loss or reordering to conceal — the browser just needs a small
// jitter buffer). The source audio is <= ~4.8 kHz, so the encoder is capped to WIDEBAND and a low bitrate.
//
// Only runs while someone is listening (the frontend gates it on a subscriber), so it costs nothing otherwise.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <opus/opus.h>

#include <cstdint>

#include "../modem/signum/resample5.hpp"

namespace signum {

class OpusTap {
public:
	static constexpr int kRate = 48000;    // Opus is fed at 48 kHz (a native Opus rate; the decoder outputs 48 kHz)
	static constexpr int kChan = 1;
	static constexpr int kFrame = 960;     // 20 ms at 48 kHz
	static constexpr int kInputRate = 9600;

	~OpusTap() { if (enc_) opus_encoder_destroy(enc_); }

	bool init(int bitrate = 20000)
	{
		int err = 0;
		enc_ = opus_encoder_create(kRate, kChan, OPUS_APPLICATION_AUDIO, &err);
		if (err != OPUS_OK || !enc_) { enc_ = nullptr; return false; }
		opus_encoder_ctl(enc_, OPUS_SET_BITRATE(bitrate));
		opus_encoder_ctl(enc_, OPUS_SET_VBR(1));
		opus_encoder_ctl(enc_, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_WIDEBAND));   // content is <= ~4.8 kHz
		opus_encoder_ctl(enc_, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
		n_ = 0;
		return true;
	}
	bool ok() const { return enc_ != nullptr; }

	// Feed received samples at 9600 Hz; emit(packet, len) is called for each finished 20 ms Opus packet.
	template <class F>
	void feed(const int16_t *rx, size_t n, F &&emit)
	{
		if (!enc_ || !rx) return;
		int16_t up5[5];
		for (size_t i = 0; i < n; i++) {
			rs_.up(float(rx[i]), up5);
			for (int k = 0; k < 5; k++) {
				buf_[n_++] = up5[k];
				if (n_ == kFrame) {
					unsigned char pkt[4000];
					const int len = opus_encode(enc_, buf_, kFrame, pkt, int(sizeof pkt));
					n_ = 0;
					if (len > 1) emit(pkt, size_t(len));   // len == 1 is a DTX/empty packet: skip
				}
			}
		}
	}

	// The JSON "hello" the frontend sends once when a client starts listening.
	static const char *hello_json()
	{
		return "{\"type\":\"rxaudio_info\",\"codec\":\"opus\",\"rate\":48000,\"channels\":1,\"frame_ms\":20}";
	}

private:
	OpusEncoder *enc_ = nullptr;
	fmodem::Resample5 rs_;
	int16_t buf_[kFrame];
	int n_ = 0;
};

}  // namespace signum
