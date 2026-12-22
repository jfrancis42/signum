// p2_station_sound.cpp: soundings (2026-12-20; docs/md/sounding.md, the waveform in sounding.hpp).
//
// A sounding is one plain-ASCII frame ("SOUND: this station, at this grid, is available on this channel, call it")
// in a 150 Hz wide constant-envelope 16-FSK group, then the call sign in CW at 20 wpm on the same audio centre.
// It is sent only when the operator asks (SOUND, --sound-once): there is no schedule and no unattended sounding
// here (a later phase, with the rule checks it needs). Refused during a link or a call, while our own audio is
// still going out, and while the channel is busy.
//
// SOUNDRx: in standby, every quarter frame (~7 s) the last frame plus a quarter frame of audio is searched for
// soundings on a decode thread. A decoded sounding (CRC and field checks passed) is reported once, with what it
// measured of the channel (S/N in 2500 Hz, offset, drift, fading rate, S4) for the log, the GUI, --on-event/MQTT
// and the station log (take_soundings(), core_impl.cpp).

#include "p2_station.hpp"

#include <ctime>

namespace fmodem {

std::string P2Station::sound_send(const std::string &chan_arg)
{
	namespace snd = signum::sound;
	if (link_up_ || !standby() || gqtor_calling_) return "not in standby (a link or a call is on)";
	for (const auto &b : tx_) if (n_ < b.start + int64_t(b.len())) return "our transmitter is busy";
	if (busy_.busy()) return "the channel is busy";
	snd::Frame f;
	f.call = cfg_.mycall;
	f.grid = cfg_.sound_grid;
	if (!cfg_.sound_lat.empty() && !cfg_.sound_lon.empty()) { f.version = 2; f.grid.clear(); f.lat = cfg_.sound_lat; f.lon = cfg_.sound_lon; }   // a position: version 2
	f.chan = chan_arg.empty() ? cfg_.sound_chan : chan_arg;
	for (auto &c : f.chan) c = char(std::toupper(uint8_t(c)));
	const std::time_t t = std::time(nullptr);
	std::tm g{};
	gmtime_r(&t, &g);
	f.hh = g.tm_hour; f.mm = g.tm_min;
	std::string why;
	std::string text = snd::frame_text(f, &why);
	if (text.empty()) return why;
	// signed (docs/md/sounding.md "Signed soundings"): version 1's fields + the trailer; a position goes as its
	// 6-character locator (the front end keeps sound_grid set for that)
	if (cfg_.sound_signer && !cfg_.sound_grid.empty()) {
		snd::Frame s1 = f;
		s1.version = 1; s1.lat.clear(); s1.lon.clear(); s1.grid = cfg_.sound_grid;
		const std::string base = snd::frame_text(s1);
		const std::string sig = base.empty() ? std::string() : cfg_.sound_signer(base, int64_t(t));
		if (sig.size() == size_t(snd::kSigBytes)) {
			s1.version = 3; s1.sig = sig;
			const std::string signed_text = snd::frame_text(s1);
			if (!signed_text.empty()) { text = signed_text; f = s1; }
		}
	}
	const snd::Params p = sound_params();
	TxBurst tb;
	tb.start = n_ + samples(0.05);
	tb.audio = snd::make_tx(text, f.call, p);
	for (auto &v : tb.audio) v *= 7000.0f;             // the GQTor level (constant envelope: peak = RMS x 1.41)
	tb.shifted = true;                                 // our own centre: not moved to a peer's offset
	sound_tx_end_ = tb.start + int64_t(tb.audio.size());
	const double secs = double(tb.audio.size()) / cfg_.fs;
	tx_push(std::move(tb));
	char m[200];
	std::snprintf(m, sizeof m, "[sound] TX \"%s\"%s at %.0f Hz, %.1f s with the CW ID", snd::base_text(text).c_str(), f.version == 3 ? " (signed)" : "", p.centre, secs);
	log(m);
	return "";
}

// An ALE frame (CALL or ACK) and the CW ID, in the sounding's waveform: the same checks as a sounding (standby, our
// transmitter free, the channel not busy: an ACK goes out on a channel the caller just left quiet).
std::string P2Station::ale_send(char type, const std::string &to, const std::string &chan, int snr)
{
	namespace snd = signum::sound;
	if (link_up_ || !standby() || gqtor_calling_) return "not in standby (a link or a call is on)";
	for (const auto &b : tx_) if (n_ < b.start + int64_t(b.len())) return "our transmitter is busy";
	if (busy_.busy()) return "the channel is busy";
	snd::Frame f;
	f.type = type;
	f.call = cfg_.mycall;
	f.to = to;
	f.chan = chan;
	f.snr = std::max(-99, std::min(99, snr));
	std::string why;
	const std::string text = snd::frame_text(f, &why);
	if (text.empty()) return why;
	const snd::Params p = sound_params();
	TxBurst tb;
	tb.start = n_ + samples(0.05);
	tb.audio = snd::make_tx(text, f.call, p);
	for (auto &v : tb.audio) v *= 7000.0f;
	tb.shifted = true;
	sound_tx_end_ = tb.start + int64_t(tb.audio.size());
	const double secs = double(tb.audio.size()) / cfg_.fs;
	tx_push(std::move(tb));
	char m[200];
	std::snprintf(m, sizeof m, "[ale] TX %s \"%s\" at %.0f Hz, %.1f s with the CW ID", type == 'C' ? "CALL" : type == 'P' ? "PROBE" : type == 'R' ? "REPORT" : "ACK", text.c_str(), p.centre, secs);
	log(m);
	return "";
}

// The CW ID alone (the scheduler's tune with no transmission of ours after it: 97.119), 20 wpm at hz.
std::string P2Station::cwid_send(double hz)
{
	namespace snd = signum::sound;
	if (link_up_ || !standby() || gqtor_calling_) return "not in standby (a link or a call is on)";
	for (const auto &b : tx_) if (n_ < b.start + int64_t(b.len())) return "our transmitter is busy";
	if (snd::id_call(cfg_.mycall).empty()) return "no call sign";
	TxBurst tb;
	tb.start = n_ + samples(0.05);
	tb.audio = snd::make_cwid(cfg_.mycall, hz, 20);
	for (auto &v : tb.audio) v *= 7000.0f;
	tb.shifted = true;
	sound_tx_end_ = tb.start + int64_t(tb.audio.size());
	tx_push(std::move(tb));
	log("[sound] TX CW ID " + snd::id_call(cfg_.mycall) + " at " + std::to_string(int(std::lround(hz))) + " Hz");
	return "";
}

void P2Station::sound_poll()
{
	namespace snd = signum::sound;
	if (sound_dec_.valid()) {
		if (sound_dec_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
		const auto hs = sound_dec_.get();
		sound_dec_ = {};
		for (auto h : hs) {
			h.start += sound_base_;                        // absolute
			bool seen = false;
			for (int64_t s : sound_seen_) if (std::llabs(s - h.start) < 4800) seen = true;
			if (seen) continue;
			sound_seen_.push_back(h.start);
			while (sound_seen_.size() > 16) sound_seen_.pop_front();
			log("[sound] RX " + snd::describe(h));
			sound_heard_.push_back(h);
		}
	}
	if (!cfg_.sound_rx || !standby() || link_up_ || gqtor_calling_ || sound_dec_.valid() || n_ < sound_next_) return;
	const snd::Params p = sound_params();
	const int64_t flen = snd::frame_len_max(p), step = snd::frame_len(p) / 4;   // the longest frame size (version 2), looked for every 8 s
	// Looks every 8 s (a quarter of a version-1 frame) over the longest frame and 8.5 s: every whole frame is inside one.
	const int64_t cnt = std::min<int64_t>(flen + step + samples(0.5), int64_t(kRing) - 1);
	if (n_ < cnt) { sound_next_ = cnt; return; }                 // the first look holds the audio from the start
	sound_next_ = n_ + step;
	if (n_ - cnt < sound_tx_end_ - flen / 2) return;              // mostly our own sounding
	std::vector<float> snap(static_cast<size_t>(cnt));
	const int64_t from = n_ - cnt;
	for (int64_t i = 0; i < cnt; i++) snap[size_t(i)] = raw_[size_t((from + i) & (kRing - 1))];
	sound_base_ = from;
	auto job = [p, sig = cfg_.sound_rx_signed, snap = std::move(snap)]() { return snd::scan(snap.data(), long(snap.size()), p, 3, 1.0, 0, sig); };
	if (pool_.size() > 0) sound_dec_ = pool_.submit(job).share();
	else {
		std::promise<std::vector<snd::Heard>> pr;
		pr.set_value(job());
		sound_dec_ = pr.get_future().share();
	}
}

}  // namespace fmodem
