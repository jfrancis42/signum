// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// gqtor-corpus: replay a recorded corpus of GQTor link-receiver decodes (GQTOR_CORPUS, src/modem/signum/
// gqtor_corpus.hpp) through the receiver's own code, so two receiver variants decode exactly the same audio
// (docs/md/simulators.md "Decoder A/B on recorded bursts"; tools/gqtor_ab.py compares two replays).
//
//   gqtor-corpus [options] STATION_PREFIX...      e.g.  corpus/nvis10-s7401/TESTB  (the files PREFIX.rxin[.zst], ...)
//     -j N          N stations replayed at once (default 1); each station's looks run in order on one fresh thread
//     --rx SUFFIX   decode PREFIX.rxin.SUFFIX[.zst] instead of PREFIX.rxin (the same link re-run through the channel,
//                   e.g. at another S/N: tools/gqtor_ab.py rechannel); the looks' windows and the mute stay the same
//     --check       compare every look's result with what the station decoded (the "E" lines): with the station's
//                   own environment every look must match; prints the mismatches and their count
//     --limit N     the first N looks of each station only
//     --resynth SUF instead of a replay: the station's own sent bursts made again with this environment, into
//                   PREFIX.tx.SUF (a transmit-side A/B; see resynth_station)
//
// Every look's decode is one line on stdout, in station then look order (so two runs with the same environment
// give the same bytes whatever -j is):
//   R <prefix> <seq> base <b> len <l> id <id> consumed <c> corr <x> blocks <n> ok <k> idx:consumed:hex ...
// and a last line "# looks N decodes-ms T mismatches M" (mismatches only with --check).
// The decode is P2Station::gqtor_rx_poll's: find_decode_burst_auto with the station's candidates, its frame check
// (the frame CRC; a repeated CALL on a direct link), the burst-remainder reader, the OFDM-first and long-prefix
// hints, the window's stream position, and the line, chase and offset memories carried from look to look as the
// station carried them (a fresh set at each link reset). What it cannot replay: the station's reaction to a
// different decode (the next window, the candidates, the rung): the windows are the recorded ones.
#include "modem/signum/gqtor_link.hpp"
#include "modem/signum/gqtor_compact.hpp"
#include "modem/signum/gqtor_corpus.hpp"
#include "gqtor_modes.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <sys/stat.h>

using namespace signum::gqtor;

static bool exists(const std::string &p) { struct stat st; return ::stat(p.c_str(), &st) == 0; }

// a corpus file, plain or zstd-compressed (PATH.zst, read through the zstd command)
static bool slurp(const std::string &path, std::vector<char> &out)
{
	out.clear();
	FILE *f = nullptr; bool pipe = false;
	if (exists(path)) f = std::fopen(path.c_str(), "rb");
	else if (exists(path + ".zst")) { f = ::popen(("zstd -dcq '" + path + ".zst'").c_str(), "r"); pipe = true; }
	if (!f) return false;
	char b[1 << 16]; size_t n;
	while ((n = std::fread(b, 1, sizeof b, f)) > 0) out.insert(out.end(), b, b + n);
	if (pipe) return ::pclose(f) == 0;
	std::fclose(f);
	return true;
}

struct Look {
	long seq = -1; long long n = 0, base = 0, len = 0; int maxb = 0, gen = 0; unsigned flags = 0; std::vector<int> cands;
	bool have_e = false; std::string e_id, e_consumed, e_ok;   // the station's result, for --check
};

static bool parse_looks(const std::vector<char> &txt, std::vector<Look> &looks, std::string &err)
{
	std::map<long, size_t> at;
	std::istringstream in(std::string(txt.begin(), txt.end()));
	std::string line;
	while (std::getline(in, line)) {
		if (line.size() < 2) continue;
		std::istringstream ls(line);
		std::string k, w; long s; ls >> k >> s;
		if (k == "B") {
			Look L; L.seq = s;
			while (ls >> w) {
				if (w == "n") ls >> L.n; else if (w == "base") ls >> L.base; else if (w == "len") ls >> L.len;
				else if (w == "maxb") ls >> L.maxb; else if (w == "gen") ls >> L.gen; else if (w == "flags") ls >> L.flags;
				else if (w == "cands") { int c; while (ls >> c) L.cands.push_back(c); }
			}
			at[s] = looks.size(); looks.push_back(L);
		} else if (k == "E") {
			auto it = at.find(s);
			if (it == at.end()) { err = "E line without B: " + line; return false; }
			Look &L = looks[it->second];
			L.have_e = true;
			std::string id, cons, rest;
			while (ls >> w) {
				if (w == "id") ls >> L.e_id; else if (w == "consumed") ls >> L.e_consumed;
				else if (w == "ok") { size_t n; ls >> n; std::getline(ls, rest); L.e_ok = rest; break; }
				else ls >> w;   // corr / rho / blocks values: not compared (corr and rho are printed rounded)
			}
		}
	}
	return true;
}

// one station's looks, in order, on the calling thread (fresh: no thread-local left by another station)
static std::string replay_station(const std::string &prefix, const std::string &rxsuf, bool check, long limit, long &nlooks, long &mism, double &ms_total, std::string &err)
{
	std::vector<char> rxb, mub, lkb;
	const std::string rxp = prefix + ".rxin" + (rxsuf.empty() ? "" : "." + rxsuf);
	if (!slurp(rxp, rxb)) { err = "cannot read " + rxp; return ""; }
	if (!slurp(prefix + ".mute", mub)) { err = "cannot read " + prefix + ".mute"; return ""; }
	if (!slurp(prefix + ".looks", lkb)) { err = "cannot read " + prefix + ".looks"; return ""; }
	const size_t N = std::min(rxb.size() / 2, mub.size());
	std::vector<float> raw(N);
	{
		const int16_t *r = reinterpret_cast<const int16_t *>(rxb.data());
		for (size_t i = 0; i < N; i++) raw[i] = mub[i] ? 0.0f : float(r[i]);
	}
	std::vector<Look> looks;
	if (!parse_looks(lkb, looks, err)) return "";
	Framer fr;
	std::shared_ptr<signum::LineMemory> lm; std::shared_ptr<ChaseMemory> cm; std::shared_ptr<OffsetMemory> om;
	int gen = -1;
	std::string out;
	char b[512];
	for (const Look &L : looks) {
		if (limit >= 0 && L.seq >= limit) break;
		if (L.gen != gen || !lm) { gen = L.gen; lm = std::make_shared<signum::LineMemory>(); cm = std::make_shared<ChaseMemory>(); om = std::make_shared<OffsetMemory>(); }
		if (L.base < 0 || L.len <= 0 || size_t(L.base + L.len) > N) { err = "look " + std::to_string(L.seq) + " outside the recording"; return ""; }
		std::vector<float> sn(raw.begin() + L.base, raw.begin() + L.base + L.len);
		const bool autod = L.flags & 1, wd = L.flags & 2, wl = L.flags & 4, ofirst = L.flags & 8, brem = L.flags & 16, direct = L.flags & 32;
		const int call_rung = int(L.flags >> 8);   // the station's gq_call_rung()
		const auto t0 = std::chrono::steady_clock::now();
		DecodedBurst r;
		{
			blank_phase() = 0; ofdm_first_hint() = ofirst; long_cp_asked() = wl;
			if (!autod) r = find_decode_burst_multi(fr, L.cands, sn, L.maxb);
			else {
				auto callv = [&fr](const std::vector<uint8_t> &info, int id) {   // P2Station::gq_callframe_valid
					const int nbytes = fr.info_bits(id) / 8;
					if (nbytes < 16) return false;
					const std::vector<uint8_t> by = fmodem::gq_to_bytes(info);
					if (int(by.size()) < nbytes) return false;
					const uint16_t got = uint16_t((uint16_t(by[size_t(nbytes - 2)]) << 8) | by[size_t(nbytes - 1)]);
					return got == uint16_t(fmodem::crc16_ccitt_reflected(by.data(), size_t(nbytes - 2)) ^ 0x5A5A);
				};
				auto valid = [&fr, direct, call_rung, callv](const std::vector<uint8_t> &info, int id) {   // gqtor_rx_poll's frame check
					if (direct && (id == call_rung || is_fsk_call(id)) && callv(info, id)) return true;
					const std::vector<uint8_t> by = fmodem::gq_unpack(id, info);
					const int nb = fmodem::gq_frame_bytes(id, fr.info_bits(id));
					if (nb < 10 || int(by.size()) < nb) return false;
					const uint16_t got = uint16_t((uint16_t(by[size_t(nb - 2)]) << 8) | by[size_t(nb - 1)]), want = fmodem::crc16_ccitt_reflected(by.data(), size_t(nb - 2));
					return got == want;
				};
				if (brem) burst_rem_reader() = [&fr](const std::vector<uint8_t> &info, int id) -> int {   // gqtor_rx_poll's RemReader
					if (fmodem::gq_compact(id) || id == kAckId) return -1;
					const std::vector<uint8_t> by = fmodem::gq_unpack(id, info);
					const int nb = fmodem::gq_frame_bytes(id, fr.info_bits(id));
					if (nb < 8 || int(by.size()) < nb) return -1;
					const int kind = (by[5] >> 5) & 3;
					if (kind != 0 && kind != 3) return -1;   // kGqData, kGqPing
					if (fmodem::crc16_ccitt_reflected(by.data(), size_t(nb - 2)) != uint16_t((uint16_t(by[size_t(nb - 2)]) << 8) | by[size_t(nb - 1)])) return -1;
					return burst_rem_get(by[0]);
				};
				om->base = long(L.base); cm->base = long(L.base);
				r = find_decode_burst_auto(fr, L.cands, sn, L.maxb, valid, wd, lm.get(), cm.get(), om.get());
				burst_rem_reader() = nullptr;
			}
			blank_phase() = 0; ofdm_first_hint() = false; long_cp_asked() = false;
		}
		ms_total += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		nlooks++;
		std::string oks; size_t nok = 0;
		for (const auto &d : r.blocks) if (d.ok) { nok++; oks += " " + std::to_string(d.idx) + ":" + std::to_string(d.consumed) + ":" + Corpus::hex(d.info); }
		std::snprintf(b, sizeof b, "R %s %ld base %lld len %lld id %d consumed %ld corr %.4f blocks %zu ok %zu", prefix.c_str(), L.seq, L.base, L.len, r.id, r.consumed, r.corr, r.blocks.size(), nok);
		out += b; out += oks; out += "\n";
		if (check && L.have_e) {
			const bool same = L.e_id == std::to_string(r.id) && L.e_consumed == std::to_string(r.consumed) && L.e_ok == oks;
			if (!same) {
				mism++;
				std::snprintf(b, sizeof b, "# MISMATCH %s %ld: station id %s consumed %s ok%s | replay id %d consumed %ld ok%s\n", prefix.c_str(), L.seq,
				              L.e_id.c_str(), L.e_consumed.c_str(), L.e_ok.substr(0, 60).c_str(), r.id, r.consumed, oks.substr(0, 60).c_str());
				out += b;
			}
		}
	}
	return out;
}

// --resynth SUFFIX: every GQTor burst the station sent (PREFIX.txlog) made again from its frames with this process's
// environment (a transmit-side switch such as GQTOR_CLIP_LO), as P2Station::gqtor_make_burst and play() made it,
// and put in place of the recorded one: PREFIX.tx.SUFFIX. tools/gqtor_ab.py rechannel --tx SUFFIX then runs the
// same channel (fades, noise) on it, so the peer's looks decode the new waveform. With the station's own
// environment every burst comes out sample for sample as recorded ("same as recorded" counts them).
static std::string resynth_station(const std::string &prefix, const std::string &suf, std::string &err)
{
	std::vector<char> txb, lg;
	if (!slurp(prefix + ".tx", txb)) { err = "cannot read " + prefix + ".tx"; return ""; }
	if (!slurp(prefix + ".txlog", lg)) { err = "cannot read " + prefix + ".txlog"; return ""; }
	std::vector<int16_t> tx(txb.size() / 2);
	std::memcpy(tx.data(), txb.data(), tx.size() * 2);
	Framer fr;
	long n = 0, same = 0;
	std::istringstream in(std::string(lg.begin(), lg.end()));
	std::string line;
	while (std::getline(in, line)) {
		std::istringstream ls(line);
		std::string k, w; long long first = 0, start = 0, len = 0; int id = 0, pilot = 0; size_t nf = 0;
		ls >> k >> first >> w >> start >> w >> len >> w >> id >> w >> pilot >> w >> nf;
		if (k != "T") continue;
		std::vector<std::vector<uint8_t>> infos;
		for (size_t f = 0; f < nf; f++) {
			std::string h; ls >> h;
			const size_t sl = h.find('/');
			const size_t nb = sl == std::string::npos ? h.size() * 4 : size_t(std::atol(h.c_str() + sl + 1));
			std::vector<uint8_t> bits(nb, 0);
			for (size_t i = 0; i < nb; i++) { const char c = h[i / 4]; const int v = c <= '9' ? c - '0' : c - 'a' + 10; bits[i] = uint8_t((v >> (3 - int(i % 4))) & 1); }
			infos.push_back(std::move(bits));
		}
		std::vector<float> y = fr.make_tx_multi(id, infos, pilot);
		signum::gqtor::scale_to_peak(y);
		y.resize(size_t(len), 0.0f);
		bool eq = true;
		for (long long i = std::max(0LL, first - start); i < len; i++) {
			const long long at = start + i;
			if (at < 0 || at >= (long long)tx.size()) continue;
			const int16_t v = int16_t(std::max(-32767.0f, std::min(32767.0f, y[size_t(i)])));
			if (tx[size_t(at)] != v) eq = false;
			tx[size_t(at)] = v;
		}
		n++; same += eq;
	}
	const std::string out = prefix + ".tx." + suf;
	FILE *f = std::fopen(out.c_str(), "wb");
	if (!f || std::fwrite(tx.data(), 2, tx.size(), f) != tx.size()) { err = "cannot write " + out; if (f) std::fclose(f); return ""; }
	std::fclose(f);
	return "# resynth " + prefix + ": bursts " + std::to_string(n) + " same as recorded " + std::to_string(same) + "\n";
}

int main(int argc, char **argv)
{
	int jobs = 1; std::string rxsuf, resyn; bool check = false; long limit = -1;
	std::vector<std::string> pre;
	for (int i = 1; i < argc; i++) {
		const std::string a = argv[i];
		if (a == "-j" && i + 1 < argc) jobs = std::max(1, std::atoi(argv[++i]));
		else if (a == "--rx" && i + 1 < argc) rxsuf = argv[++i];
		else if (a == "--check") check = true;
		else if (a == "--limit" && i + 1 < argc) limit = std::atol(argv[++i]);
		else if (a == "--resynth" && i + 1 < argc) resyn = argv[++i];
		else if (a == "-h" || a == "--help" || a[0] == '-') {
			std::fprintf(stderr, "usage: gqtor-corpus [-j N] [--rx SUFFIX] [--check] [--limit N] [--resynth SUFFIX] STATION_PREFIX...\n");
			return a[0] == '-' && a != "-h" && a != "--help" ? 2 : 0;
		}
		else pre.push_back(a);
	}
	if (pre.empty()) { std::fprintf(stderr, "gqtor-corpus: no station given (--help)\n"); return 2; }
	struct Res { std::string out, err; long looks = 0, mism = 0; double ms = 0; };
	std::vector<Res> res(pre.size());
	std::atomic<size_t> next{0};
	std::vector<std::thread> ws;
	for (int w = 0; w < jobs; w++)
		ws.emplace_back([&] {
			for (;;) {
				const size_t i = next++;
				if (i >= pre.size()) return;
				// a fresh thread per station: the decoder's thread-local state starts as the station's did
				std::thread t([&, i] { Res &r = res[i]; r.out = !resyn.empty() ? resynth_station(pre[i], resyn, r.err) : replay_station(pre[i], rxsuf, check, limit, r.looks, r.mism, r.ms, r.err); });
				t.join();
			}
		});
	for (auto &t : ws) t.join();
	long looks = 0, mism = 0; double ms = 0; int bad = 0;
	for (const Res &r : res) {
		std::fwrite(r.out.data(), 1, r.out.size(), stdout);
		if (!r.err.empty()) { std::fprintf(stderr, "gqtor-corpus: %s\n", r.err.c_str()); bad++; }
		looks += r.looks; mism += r.mism; ms += r.ms;
	}
	std::printf("# looks %ld decodes-ms %.0f%s\n", looks, ms, check ? (" mismatches " + std::to_string(mism)).c_str() : "");
	return bad ? 1 : 0;
}
