// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor_corpus.hpp: GQTOR_CORPUS=DIR (testing, 2026-12-20) records what a station's GQTor link receiver decoded,
// so that two receiver variants can later decode exactly the same audio (tools/gqtor-corpus.cpp, docs/md/
// simulators.md "Decoder A/B on recorded bursts"). For a deterministic simulator link (signum --det-ctl) only:
// every file is indexed by the station's sample clock, which only det mode makes repeatable.
//
// DIR/<CALL>.rxin  int16 per sample: what the station was given (the channel's output, before its own mute)
// DIR/<CALL>.mute  one byte per sample: 1 = the station's receiver was muted (it heard 0.0)
// DIR/<CALL>.tx    int16 per sample: what the station sent (both .tx files re-run the channel: simplex-sim on files)
// DIR/<CALL>.looks one line per link-receiver decode (P2Station::gqtor_rx_poll), at its launch ("B") and with its
//                  result ("E"): the window, the candidates and every input of find_decode_burst_auto besides the
//                  audio, and what it decoded (the A/B's fidelity check: a baseline replay must give the same)
// DIR/<CALL>.txlog one line per GQTor burst put on the air: its first sample, length, rung, layout and every frame's
//                  info bits (hex): the ground truth for the peer's corpus
// The decoder input itself is the slice [base, base + len) of rxin with the mute applied: the station's raw_
// ring holds exactly float(rxin) or 0.0 (P2Station::tick_timed). One file each, written as the link runs.
#pragma once
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace signum::gqtor {

struct CorpusTruth { int id = 0, pilotP = 0; std::vector<std::vector<uint8_t>> infos; bool logged = false; };

// One per process (the station's host rebuilds its P2Station when some settings change, station.hpp build(), and the
// new one counts its samples from 0 again): every P2Station records through a CorpusTap, which adds the samples
// recorded before it was made to its sample indices and its own serial number to its memory generations.
class Corpus {
public:
	static Corpus &get() { static Corpus c; return c; }
	int64_t samples() const { return nsamp_; }
	int attach() { return serial_++; }
	// opened at the first sample (the call sign is known by then); off for good when GQTOR_CORPUS is unset
	bool on(const char *dir, const std::string &call)
	{
		if (state_ == 0) {
			state_ = -1;
			if (dir && *dir) {
				const std::string p = std::string(dir) + "/" + (call.empty() ? std::string("STATION") : call);
				rxin_ = std::fopen((p + ".rxin").c_str(), "wb"); mute_ = std::fopen((p + ".mute").c_str(), "wb");
				tx_ = std::fopen((p + ".tx").c_str(), "wb"); looks_ = std::fopen((p + ".looks").c_str(), "w");
				txlog_ = std::fopen((p + ".txlog").c_str(), "w");
				if (rxin_ && mute_ && tx_ && looks_ && txlog_) state_ = 1;
				else std::fprintf(stderr, "GQTOR_CORPUS: cannot write %s.*\n", p.c_str());
			}
		}
		return state_ > 0;
	}
	bool active() const { return state_ > 0; }
	void sample(int16_t rxin, bool muted, int16_t tx)
	{
		buf_rx_.push_back(rxin); buf_mu_.push_back(uint8_t(muted)); buf_tx_.push_back(tx); nsamp_++;
		if (buf_rx_.size() >= 9600) flush_audio();
	}
	// a link decode launched: returns its sequence number (the "E" line carries it too)
	long look_begin(int64_t n, int64_t base, int64_t len, int maxb, int gen, unsigned flags, const std::vector<int> &cands)
	{
		std::lock_guard<std::mutex> lk(mu_);
		const long s = seq_++;
		std::fprintf(looks_, "B %ld n %lld base %lld len %lld maxb %d gen %d flags %u cands", s, (long long)n, (long long)base, (long long)len, maxb, gen, flags);
		for (int c : cands) std::fprintf(looks_, " %d", c);
		std::fprintf(looks_, "\n");
		return s;
	}
	struct Blk { int idx; long consumed; double snr; std::vector<uint8_t> info; };
	void look_end(long s, int id, long consumed, double corr, double rho, size_t nblocks, const std::vector<Blk> &ok)
	{
		std::lock_guard<std::mutex> lk(mu_);
		std::fprintf(looks_, "E %ld id %d consumed %ld corr %.4f rho %.4f blocks %zu ok %zu", s, id, consumed, corr, rho, nblocks, ok.size());
		for (const auto &b : ok) std::fprintf(looks_, " %d:%ld:%s", b.idx, b.consumed, hex(b.info).c_str());
		std::fprintf(looks_, "\n");
		std::fflush(looks_);
	}
	void burst(int64_t first, int64_t start, int64_t len, const CorpusTruth &t)
	{
		std::lock_guard<std::mutex> lk(mu_);
		std::fprintf(txlog_, "T %lld start %lld len %lld id %d pilot %d frames %zu", (long long)first, (long long)start, (long long)len, t.id, t.pilotP, t.infos.size());
		for (const auto &f : t.infos) std::fprintf(txlog_, " %s", hex(f).c_str());
		std::fprintf(txlog_, "\n");
		std::fflush(txlog_);
	}
	~Corpus()
	{
		flush_audio();
		for (FILE *f : {rxin_, mute_, tx_, looks_, txlog_}) if (f) std::fclose(f);
	}
	// info bits (one per byte) as hex, 4 bits a digit, MSB first; a partial last digit is padded with zeros
	static std::string hex(const std::vector<uint8_t> &bits)
	{
		static const char *d = "0123456789abcdef";
		std::string s; s.reserve(bits.size() / 4 + 2);
		for (size_t i = 0; i < bits.size(); i += 4) {
			int v = 0;
			for (size_t k = 0; k < 4; k++) v = (v << 1) | (i + k < bits.size() ? (bits[i + k] & 1) : 0);
			s += d[v];
		}
		s += "/" + std::to_string(bits.size());
		return s;
	}

private:
	void flush_audio()
	{
		if (state_ <= 0) return;
		std::fwrite(buf_rx_.data(), 2, buf_rx_.size(), rxin_); std::fwrite(buf_mu_.data(), 1, buf_mu_.size(), mute_);
		std::fwrite(buf_tx_.data(), 2, buf_tx_.size(), tx_);
		buf_rx_.clear(); buf_mu_.clear(); buf_tx_.clear();
		std::fflush(rxin_); std::fflush(mute_); std::fflush(tx_);
	}
	int state_ = 0;
	FILE *rxin_ = nullptr, *mute_ = nullptr, *tx_ = nullptr, *looks_ = nullptr, *txlog_ = nullptr;
	std::vector<int16_t> buf_rx_, buf_tx_; std::vector<uint8_t> buf_mu_;
	std::mutex mu_;
	long seq_ = 0;
	int64_t nsamp_ = 0;
	int serial_ = 0;
};

// A P2Station's handle on the process's Corpus (see above): its sample indices and memory generations made global.
class CorpusTap {
public:
	bool on(const char *dir, const std::string &call)
	{
		if (c_) return true;
		if (!Corpus::get().on(dir, call)) return false;
		c_ = &Corpus::get(); off_ = c_->samples(); serial_ = c_->attach();
		return true;
	}
	bool active() const { return c_ != nullptr; }
	void sample(int16_t rxin, bool muted, int16_t tx) { c_->sample(rxin, muted, tx); }
	long look_begin(int64_t n, int64_t base, int64_t len, int maxb, int gen, unsigned flags, const std::vector<int> &cands)
	{ return c_->look_begin(n + off_, base + off_, len, maxb, serial_ * 1000 + gen, flags, cands); }
	void look_end(long s, int id, long consumed, double corr, double rho, size_t nblocks, const std::vector<Corpus::Blk> &ok)
	{ c_->look_end(s, id, consumed, corr, rho, nblocks, ok); }
	void burst(int64_t first, int64_t start, int64_t len, const CorpusTruth &t) { c_->burst(first + off_, start + off_, len, t); }

private:
	Corpus *c_ = nullptr;
	int64_t off_ = 0;
	int serial_ = 0;
};

}   // namespace signum::gqtor
