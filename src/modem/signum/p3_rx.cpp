// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of p3_rx.hpp (out of the header, so that they build in parallel).
#include <algorithm>
#include <array>
#include "p3_rx.hpp"
#include "p3_lines.hpp"
#include "knobs.hpp"

namespace fmodem::p3 {

LvSync sync_level(int level, const float *x, long n, double fs, double t0, double search_ms, double df)
{
	const Layout &L = layout(level);
	const bool flat = !L.narrow;
	auto resid_at = [&](double t, bool odd) {
		double r = 1;
		if (flat) demod_flat(level, x, n, fs, t, df, &r, 12);
		else demod_lv(level, x, n, fs, t, odd, df, &r, 12);
		return r;
	};
	LvSync s; s.t = t0;
	const double step = fs / 9600 * 2, span = search_ms * 1e-3 * fs;
	if (search_ms > 4.0) {
		// Fix 219: beyond +-4 ms (the receiver re-acquiring after misses) the coarse grid is coarser in
		// proportion and then refined twice (about the work of +-2 ms). Up to +-4 ms: as before.
		const double cs = step * std::floor(search_ms / 2.0);
		for (int odd = 0; odd < (flat ? 1 : 2); odd++) {
			for (double dt = -span; dt <= span + 1e-9; dt += cs) {
				const double r = resid_at(t0 + dt, odd);
				if (r < s.r) { s.r = r; s.t = t0 + dt; s.odd = odd; }
			}
			for (const double w : {cs, step}) {
				const double c = s.t;
				for (double dt = -w; dt <= w + 1e-9; dt += w / 4) {
					const double r = resid_at(c + dt, odd);
					if (r < s.r) { s.r = r; s.t = c + dt; s.odd = odd; }
				}
			}
		}
		return s;
	}
	for (int odd = 0; odd < (flat ? 1 : 2); odd++) {
		for (double dt = -span; dt <= span + 1e-9; dt += step) {
			const double r = resid_at(t0 + dt, odd);
			if (r < s.r) { s.r = r; s.t = t0 + dt; s.odd = odd; }
		}
		for (double dt = -step; dt <= step + 1e-9; dt += step / 4) {
			const double r = resid_at(s.t + dt, odd);
			if (r < s.r) { s.r = r; s.t = s.t + dt; s.odd = odd; }
		}
	}
	return s;
}

LvRx finish_level(int level, const float *x, long n, double fs, const LvSync &s, double df,
                         std::vector<std::complex<double>> *dd0, std::vector<std::complex<double>> *dd1,
                         const FlatPlan *plan, FlatZ *zf_out)
{
	LvRx out; out.level = level;
	const Layout &L = layout(level);
	const bool flat = !L.narrow;
	const double best_t = s.t; const bool best_odd = s.odd;
	out.t0 = best_t; out.resid = s.r;
	std::vector<double> st(size_t(L.nwords()), 0.0), wt(size_t(L.nwords()), 0.0);
	// soft bits weighted by each word's |differential product| (normalised;
	// 2026-10-18: SL3 at noise 2800 4 -> 21 of 60 single copies). P3_NO_WT=1: off.
	static const bool use_wt = SIGNUM_KNOB("P3_NO_WT") == nullptr;
	// 2026-12-07 (S/N idea 13): P3_WT_CAP=C normalises the weights to their MEDIAN and caps each at C times it.
	// The weight is |z_p| |z_p-1|, so a static crash, which inflates |z|, gave the most corrupted words the
	// MOST weight (and pulled the mean up, shrinking every clean word's). Receive-only: nothing on the air
	// changes. Off by default until measured.
	static const double wt_cap = [] { const char *e = SIGNUM_KNOB("P3_WT_CAP"); return e ? std::atof(e) : 0.0; }();
	auto norm_wt = [&]() {
		if (wt_cap > 0) {
			std::vector<double> v; for (double x : wt) if (x > 0) v.push_back(x);
			if (v.empty()) return;
			std::nth_element(v.begin(), v.begin() + long(v.size() / 2), v.end());
			const double med = v[v.size() / 2];
			if (med <= 0) return;
			for (double &x : wt) x = std::min(x / med, wt_cap);
			return;
		}
		double m = 0; int c = 0; for (double v : wt) if (v > 0) { m += v; c++; } if (c) for (double &v : wt) v /= (m / c);
	};
	std::vector<std::array<std::complex<double>, 18>> zf;
	Lv23Rx guess[2]; bool have_guess[2] = {false, false};   // P3_VFB: each map's failed Viterbi output
	// a plan made while the packet arrived (fix 152), if it is for this level, timing and offset
	const bool planned = plan && plan->ok && plan->level == level && plan->t0 == best_t && plan->df == df && plan->fs == fs && plan->p1 < 0 && !plan->lng;
	if (flat) zf = planned ? demod_flat_run(*plan, x, n) : demod_flat(level, x, n, fs, best_t, df);
	if (flat && lines_on()) cancel_lines(zf, L);       // fix 342: steady carriers under the tones taken out
	struct KeepZ { FlatZ *o; FlatZ &z; ~KeepZ() { if (o) *o = std::move(z); } } keep_z{flat ? zf_out : nullptr, zf};   // fix 343 (at every return)
	// memory ARQ: this copy's differential products for both maps, from the
	// same demodulation (no second solve; 2026-10-18: a second one doubled
	// the decode time of failed packets on the air)
	if (dd0 && dd1) {
		dd0->assign(size_t(L.nwords()), {0, 0}); dd1->assign(size_t(L.nwords()), {0, 0});
		if (flat) {
			for (int p = 1; p < L.npulses(); p++)
				for (int j = 0; j < L.carriers(p); j++)
					for (int odd = 0; odd < 2; odd++) {
						const int k = L.carrier(p, j, odd);
						(odd ? *dd1 : *dd0)[size_t(L.word_index(p, j))] = zf[size_t(p)][size_t(k)] * std::conj(zf[size_t(p - 1)][size_t(k)]);
					}
		}
	}
	for (int odd = 0; odd < 2; odd++) {
		if (!flat && odd != best_odd) continue;
		if (flat) {
			for (int p = 1; p < L.npulses(); p++)
				for (int j = 0; j < L.carriers(p); j++) {
					const int k = L.carrier(p, j, odd);
					const std::complex<double> pr = zf[size_t(p)][size_t(k)] * std::conj(zf[size_t(p - 1)][size_t(k)]);
					double s2 = -std::arg(pr) / (2 * M_PI) * 16;
					st[size_t(L.word_index(p, j))] = s2 < 0 ? s2 + 16 : s2;
					wt[size_t(L.word_index(p, j))] = std::abs(pr);
				}
		} else {
			auto z = demod_lv(level, x, n, fs, best_t, odd, df);
			for (int p = 1; p < L.npulses(); p++)
				for (int j = 0; j < L.carriers(p); j++) {
					st[size_t(L.word_index(p, j))] = lv_step(z, L, p, j, odd);
					const int k = L.carrier(p, j, odd);
					int jp = -1;
					for (int q = 0; q < L.carriers(p - 1); q++) if (L.carrier(p - 1, q, odd) == k) jp = q;
					wt[size_t(L.word_index(p, j))] = jp >= 0 ? std::abs(z[size_t(p)][size_t(j)]) * std::abs(z[size_t(p - 1)][size_t(jp)]) : 0.0;
				}
			if (dd0 && dd1) {                          // narrow (SL2): this map from z, the other one demodulated
				for (int om = 0; om < 2; om++) {
					const bool m = om ? !odd : odd;
					const auto zz = om ? demod_lv(level, x, n, fs, best_t, m, df) : z;
					auto &d = m ? *dd1 : *dd0;
					for (int p = 1; p < L.npulses(); p++)
						for (int j = 0; j < L.carriers(p); j++) {
							const int k = L.carrier(p, j, m);
							int jp = -1;
							for (int q = 0; q < L.carriers(p - 1); q++) if (L.carrier(p - 1, q, m) == k) jp = q;
							if (jp >= 0) d[size_t(L.word_index(p, j))] = zz[size_t(p)][size_t(j)] * std::conj(zz[size_t(p - 1)][size_t(jp)]);
						}
				}
			}
		}
		norm_wt();
		const double *w = use_wt ? wt.data() : nullptr;
		const Lv23Rx r = level == 6 ? sl6_decode(st.data(), w) : level == 4 ? lv4_decode(st.data(), w) : lv23_decode(level, st.data(), -1, w);
		if (!r.ok && flat && !last_try().data.empty()) { guess[odd] = last_try(); have_guess[odd] = true; }
		if (r.ok) {
			out.ok = true; out.odd = odd; out.data = r.data; out.status = r.status; out.agree = r.agree;
			// the residual frequency offset, from the steps against the words that
			// were sent (re-encoded from the decoded data; no decision ambiguity)
			const auto w = encode_level(level, r.data.data(), r.status);
			std::complex<double> acc = 0;
			for (size_t j = 0; j < w.size() && j < st.size(); j++) acc += std::polar(1.0, 2 * M_PI * (st[j] - double(w[j])) / 16.0);
			out.step_bias = 16.0 * std::arg(acc) / (2 * M_PI);
			return out;
		}
	}
	// P3_VFB=<rounds> (fable audit 2, 2026-12-23; 0 = off): a flat-level packet that failed is detected again with the
	// Viterbi decoder's own output as the phase reference. The plain detector reads each step against the one pulse
	// before it. The failed decode's best guess, re-encoded, says how every pulse of a tone is turned against its
	// neighbours (most of its words are right even when the CRC is not), so for the step into pulse p the pulses
	// before p-1, turned forward to p-1, and the pulses after p, turned back to p, are more copies of the same two
	// phasors: B = sum g^i z_(p-1-i) turned, A = sum g^i z_(p+i) turned, and the step is read from A conj(B). The
	// guess for the step at p itself is not in either sum. g (P3_VFB_G, default 0.2) is the memory. It is small on
	// purpose: about one word in nine of a failed packet's guess is wrong, a wrong neighbour does damage in
	// proportion to g, and each neighbour is a whole extra look at the step even at a small weight (waterfall,
	// 2026-12-23: 0.7 recovered nothing, 0.2 about 1 dB at SL3, SL4, SL5 and SL6). Each round decodes with the Viterbi decoder again and feeds its output to the
	// next. Receive side only; runs only after the standard decode failed. The idea: multiple-symbol differential
	// detection with decision feedback (Divsalar and Simon 1990; Adachi and Sawahashi 1993), here with the decoder's
	// decisions and both directions; the implementation is our own.
	static const int vfb = [] { const char *e = SIGNUM_KNOB("P3_VFB"); return e ? std::atoi(e) : 2; }();
	static const double vfb_g = [] { const char *e = SIGNUM_KNOB("P3_VFB_G"); return e ? std::atof(e) : 0.2; }();
	// P3_VFB_C=1: each link of the reference chain is weighted by how well the plain step agrees with the guess there
	// (cos of the difference, none below 0): where the guess is wrong the plain step mostly says so, and the chain
	// is cut instead of turned the wrong way.
	// P3_VFB_MAPS=1: only the carrier map whose failed decode agreed better with itself (the other one is noise on
	// a real packet); 2: both. A level 2/3 guess is decoded again with its own template only. Both keep the number
	// of extra frame checks, and so of chance passes, small: one per round.
	static const int vfb_c = [] { const char *e = SIGNUM_KNOB("P3_VFB_C"); return e ? std::atoi(e) : 0; }();
	static const int vfb_maps = [] { const char *e = SIGNUM_KNOB("P3_VFB_MAPS"); return e ? std::atoi(e) : 1; }();
	if (vfb > 0 && flat) {
		const int NP = L.npulses();
		for (int odd = 0; odd < 2; odd++) {
			if (!have_guess[odd]) continue;
			if (vfb_maps < 2 && have_guess[1 - odd] && guess[1 - odd].agree > guess[odd].agree) continue;
			// P3_VFB_HDR: only where this level's header is there. The header words are known (four templates, by the
			// packet counter); their steps against the nearest template, common rotation removed, score 1 on a clean
			// packet and about 1/sqrt(words) on noise.
			double hdr = 0;
			{
				static const auto tm = [] { std::array<std::array<std::vector<uint8_t>, 4>, 7> t; const std::vector<uint8_t> z(512, 0);
				                            for (int lv : {3, 4, 6})
				                                for (int c = 0; c < 4; c++) t[size_t(lv)][size_t(c)] = encode_level(lv, z.data(), uint8_t(c));
				                            return t; }();
				const int h0 = L.carriers(0), h1 = level == 3 ? lv23::kHdr3 : level == 4 ? lv4::kHdr4 : 162;
				// (st holds this map's steps only for the map decoded last: read them from zf)
				for (int c = 0; c < 4; c++) {
					const auto &w = tm[size_t(level)][size_t(c)];
					std::complex<double> acc = 0; int nw = 0;
					for (int p = 1; p < L.npulses(); p++)
						for (int j = 0; j < L.carriers(p); j++) {
							const int wi = L.word_index(p, j);
							if (wi < h0 || wi >= h1) continue;
							const int k = L.carrier(p, j, odd);
							const std::complex<double> pr = zf[size_t(p)][size_t(k)] * std::conj(zf[size_t(p - 1)][size_t(k)]);
							const double a = std::abs(pr);
							if (a > 0) acc += pr / a * std::polar(1.0, 2 * M_PI * double(w[size_t(wi)]) / 16.0);
							nw++;
						}
					if (nw) hdr = std::max(hdr, std::abs(acc) / nw);
				}
			}
			if (hdr < vfb_hdr(level)) continue;
			if (vfb_dbg()) std::fprintf(stderr, "[vfb] SL%d guess agree %.4f hdr %.4f\n", level, guess[odd].agree, hdr);
			Lv23Rx g = guess[odd];
			for (int round = 0; round < vfb; round++) {
				const auto wg = encode_level(level, g.data.data(), g.status);
				// per tone: the word (if any) that steps into each pulse
				std::vector<std::array<int, 18>> wi(static_cast<size_t>(NP));
				for (auto &a : wi) a.fill(-1);
				for (int p = 1; p < NP; p++)
					for (int j = 0; j < L.carriers(p); j++) { const int idx = L.word_index(p, j); if (idx < int(wg.size())) wi[size_t(p)][size_t(L.carrier(p, j, odd))] = idx; }
				std::fill(st.begin(), st.end(), 0.0); std::fill(wt.begin(), wt.end(), 0.0);
				std::vector<std::complex<double>> F(static_cast<size_t>(NP)), G(static_cast<size_t>(NP));
				std::vector<double> nf(static_cast<size_t>(NP)), ng(static_cast<size_t>(NP)), cf(static_cast<size_t>(NP));
				for (int k = 0; k < 18; k++) {
					auto turn = [&](int p) { return std::polar(1.0, -2 * M_PI * double(wg[size_t(wi[size_t(p)][size_t(k)])]) / 16.0); };   // z_p against z_(p-1)
					// the weight of the link into pulse p
					for (int p = 1; p < NP; p++) {
						cf[size_t(p)] = 0;
						if (wi[size_t(p)][size_t(k)] < 0) continue;
						cf[size_t(p)] = vfb_g;
						if (vfb_c) {
							const std::complex<double> pr = zf[size_t(p)][size_t(k)] * std::conj(zf[size_t(p - 1)][size_t(k)]) * std::conj(turn(p));
							const double a = std::abs(pr);
							cf[size_t(p)] = a > 0 ? vfb_g * std::max(0.0, pr.real() / a) : 0.0;
						}
					}
					for (int p = 0; p < NP; p++) {
						const double c = p > 0 ? cf[size_t(p)] : 0.0;
						F[size_t(p)] = zf[size_t(p)][size_t(k)] + (c > 0 ? c * F[size_t(p - 1)] * turn(p) : std::complex<double>(0, 0));
						nf[size_t(p)] = 1.0 + (c > 0 ? c * nf[size_t(p - 1)] : 0.0);
					}
					for (int p = NP - 1; p >= 0; p--) {
						const double c = p + 1 < NP ? cf[size_t(p + 1)] : 0.0;
						G[size_t(p)] = zf[size_t(p)][size_t(k)] + (c > 0 ? c * G[size_t(p + 1)] * std::conj(turn(p + 1)) : std::complex<double>(0, 0));
						ng[size_t(p)] = 1.0 + (c > 0 ? c * ng[size_t(p + 1)] : 0.0);
					}
					for (int p = 1; p < NP; p++) {
						const int idx = wi[size_t(p)][size_t(k)];
						if (idx < 0) continue;
						const std::complex<double> pr = (G[size_t(p)] / ng[size_t(p)]) * std::conj(F[size_t(p - 1)] / nf[size_t(p - 1)]);
						double s2 = -std::arg(pr) / (2 * M_PI) * 16; if (s2 < 0) s2 += 16;
						st[size_t(idx)] = s2; wt[size_t(idx)] = std::abs(pr);
					}
				}
				norm_wt();
				const double *w = use_wt ? wt.data() : nullptr;
				const Lv23Rx r = level == 6 ? sl6_decode(st.data(), w) : level == 4 ? lv4_decode(st.data(), w) : lv23_decode(level, st.data(), g.status & 3, w);
				if (r.ok) {
					out.ok = true; out.odd = odd; out.data = r.data; out.status = r.status; out.agree = r.agree;
					// the offset from the plain steps against the words that were sent
					const auto w2 = encode_level(level, r.data.data(), r.status);
					std::complex<double> acc = 0;
					for (int p = 1; p < NP; p++)
						for (int j = 0; j < L.carriers(p); j++) {
							const int k = L.carrier(p, j, odd); const size_t wx = size_t(L.word_index(p, j));
							if (wx >= w2.size()) continue;
							const std::complex<double> pr = zf[size_t(p)][size_t(k)] * std::conj(zf[size_t(p - 1)][size_t(k)]);
							if (std::abs(pr) > 0) acc += (pr / std::abs(pr)) * std::polar(1.0, 2 * M_PI * double(w2[wx]) / 16.0);
						}
					out.step_bias = -16.0 * std::arg(acc) / (2 * M_PI);
					if (vfb_dbg()) std::fprintf(stderr, "[vfb] SL%d decoded in round %d (guess agree %.4f hdr %.4f)\n", level, round + 1, guess[odd].agree, hdr);
					return out;
				}
				if (last_try().data.empty() || (last_try().data == g.data && last_try().status == g.status)) break;   // the same guess again: no further round can differ
				g = last_try();
			}
		}
	}
	// P3_DFDD=<lambda> (fable audit, 2026-12-23; 0 = off): a second decode of a flat-level packet that failed, with
	// decision-feedback differential detection. The plain detector reads each phase step against ONE pulse, the one
	// before, so the reference is as noisy as the pulse itself (differential DQPSK costs ~2-3 dB against a known
	// phase). A tone's channel hardly moves over a few 10 ms pulses, so the earlier pulses, each turned forward by
	// the steps already decided (nearest of the four the transmitter uses), are the same reference again: ref_p =
	// z_p + lambda ref_(p-1) e^(-j step_p), and the step into p+1 is read against ref_p. lambda is the memory (0.6:
	// about 2.5 pulses). Receive side only: nothing on the air changes, and it runs only after the standard decode
	// has failed. The idea is decision-feedback differential detection (Adachi and Sawahashi; Edbauer); the
	// implementation is our own.
	static const double dfdd = [] { const char *e = SIGNUM_KNOB("P3_DFDD"); return e ? std::atof(e) : 0.0; }();
	if (dfdd > 0 && flat) {
		for (int odd = 0; odd < 2; odd++) {
			std::fill(st.begin(), st.end(), 0.0); std::fill(wt.begin(), wt.end(), 0.0);
			std::array<std::complex<double>, 18> ref; std::array<double, 18> ws; std::array<int, 18> last;
			for (int k = 0; k < 18; k++) { ref[size_t(k)] = zf[0][size_t(k)]; ws[size_t(k)] = 1.0; last[size_t(k)] = 0; }
			for (int p = 1; p < L.npulses(); p++)
				for (int j = 0; j < L.carriers(p); j++) {
					const int k = L.carrier(p, j, odd);
					if (last[size_t(k)] != p - 1) { ref[size_t(k)] = zf[size_t(p - 1)][size_t(k)]; ws[size_t(k)] = 1.0; }   // a pulse without a word on this tone: start again
					const std::complex<double> pr = zf[size_t(p)][size_t(k)] * std::conj(ref[size_t(k)]);
					double s2 = -std::arg(pr) / (2 * M_PI) * 16; if (s2 < 0) s2 += 16;
					st[size_t(L.word_index(p, j))] = s2;
					wt[size_t(L.word_index(p, j))] = std::abs(pr) / ws[size_t(k)];
					const double sh = 2.0 + 4.0 * double(int(std::floor(s2 / 4.0)) & 3);          // nearest of 2, 6, 10, 14
					ref[size_t(k)] = zf[size_t(p)][size_t(k)] + dfdd * ref[size_t(k)] * std::polar(1.0, -2 * M_PI * sh / 16.0);
					ws[size_t(k)] = 1.0 + dfdd * ws[size_t(k)];
					last[size_t(k)] = p;
				}
			norm_wt();
			const double *w = use_wt ? wt.data() : nullptr;
			const Lv23Rx r = level == 6 ? sl6_decode(st.data(), w) : level == 4 ? lv4_decode(st.data(), w) : lv23_decode(level, st.data(), -1, w);
			if (r.ok) {
				out.ok = true; out.odd = odd; out.data = r.data; out.status = r.status; out.agree = r.agree;
				// the offset from the plain steps against the words that were sent, as above
				const auto w2 = encode_level(level, r.data.data(), r.status);
				std::complex<double> acc = 0;
				for (int p = 1; p < L.npulses(); p++)
					for (int j = 0; j < L.carriers(p); j++) {
						const int k = L.carrier(p, j, odd); const size_t wi = size_t(L.word_index(p, j));
						if (wi >= w2.size()) continue;
						const std::complex<double> pr = zf[size_t(p)][size_t(k)] * std::conj(zf[size_t(p - 1)][size_t(k)]);
						if (std::abs(pr) > 0) acc += (pr / std::abs(pr)) * std::polar(1.0, 2 * M_PI * double(w2[wi]) / 16.0);
					}
				out.step_bias = -16.0 * std::arg(acc) / (2 * M_PI);
				return out;
			}
		}
	}
	return out;
}

void level_diffs(int level, const float *x, long n, double fs, const LvSync &s, double df,
                        std::vector<std::complex<double>> &d0, std::vector<std::complex<double>> &d1)
{
	const Layout &L = layout(level);
	d0.assign(size_t(L.nwords()), {0, 0}); d1.assign(size_t(L.nwords()), {0, 0});
	if (!L.narrow) {
		auto zf = demod_flat(level, x, n, fs, s.t, df);
		if (lines_on()) cancel_lines(zf, L);            // fix 342
		for (int p = 1; p < L.npulses(); p++)
			for (int j = 0; j < L.carriers(p); j++)
				for (int odd = 0; odd < 2; odd++) {
					const int k = L.carrier(p, j, odd);
					(odd ? d1 : d0)[size_t(L.word_index(p, j))] = zf[size_t(p)][size_t(k)] * std::conj(zf[size_t(p - 1)][size_t(k)]);
				}
		return;
	}
	for (int odd = 0; odd < 2; odd++) {
		const auto z = demod_lv(level, x, n, fs, s.t, odd, df);
		auto &d = odd ? d1 : d0;
		for (int p = 1; p < L.npulses(); p++)
			for (int j = 0; j < L.carriers(p); j++) {
				const int k = L.carrier(p, j, odd);
				int jp = -1;
				for (int q = 0; q < L.carriers(p - 1); q++) if (L.carrier(p - 1, q, odd) == k) jp = q;
				if (jp >= 0) d[size_t(L.word_index(p, j))] = z[size_t(p)][size_t(j)] * std::conj(z[size_t(p - 1)][size_t(jp)]);
			}
	}
}

std::vector<std::complex<double>> vfb_products(const Layout &L, const FlatZ &zf, bool odd, const std::vector<uint8_t> &wg, double bias, double mem)
{
	const int NP = std::min(L.npulses(), int(zf.size()));
	std::vector<std::complex<double>> d(size_t(L.nwords()), std::complex<double>(0, 0));
	// per pulse and tone: the word (if any) that steps into the pulse
	std::vector<std::array<int, 18>> wi(static_cast<size_t>(NP));
	for (auto &a : wi) a.fill(-1);
	for (int p = 1; p < NP; p++)
		for (int j = 0; j < L.carriers(p); j++) { const int idx = L.word_index(p, j); if (idx < int(wg.size())) wi[size_t(p)][size_t(L.carrier(p, j, odd))] = idx; }
	std::array<std::complex<double>, 16> rot;                       // z_p against z_(p-1), by the word
	for (int w = 0; w < 16; w++) rot[size_t(w)] = std::polar(1.0, -2 * M_PI * (double(w) + bias) / 16.0);
	std::vector<std::complex<double>> F(static_cast<size_t>(NP)), G(static_cast<size_t>(NP));
	std::vector<double> nf(static_cast<size_t>(NP)), ng(static_cast<size_t>(NP));
	for (int k = 0; k < 18; k++) {
		for (int p = 0; p < NP; p++) {
			const int idx = p > 0 ? wi[size_t(p)][size_t(k)] : -1;
			F[size_t(p)] = zf[size_t(p)][size_t(k)]; nf[size_t(p)] = 1.0;
			if (idx >= 0) { F[size_t(p)] += mem * F[size_t(p - 1)] * rot[size_t(wg[size_t(idx)] & 15)]; nf[size_t(p)] += mem * nf[size_t(p - 1)]; }
		}
		for (int p = NP - 1; p >= 0; p--) {
			const int idx = p + 1 < NP ? wi[size_t(p + 1)][size_t(k)] : -1;
			G[size_t(p)] = zf[size_t(p)][size_t(k)]; ng[size_t(p)] = 1.0;
			if (idx >= 0) { G[size_t(p)] += mem * G[size_t(p + 1)] * std::conj(rot[size_t(wg[size_t(idx)] & 15)]); ng[size_t(p)] += mem * ng[size_t(p + 1)]; }
		}
		for (int p = 1; p < NP; p++) {
			const int idx = wi[size_t(p)][size_t(k)];
			if (idx >= 0) d[size_t(idx)] = (G[size_t(p)] / ng[size_t(p)]) * std::conj(F[size_t(p - 1)] / nf[size_t(p - 1)]);
		}
	}
	return d;
}

double level_hdr_score(int level, const std::vector<std::complex<double>> &d)
{
	if (level != 3 && level != 4 && level != 6) return 0;
	static const auto tm = [] { std::array<std::array<std::vector<uint8_t>, 4>, 7> t; const std::vector<uint8_t> z(512, 0);
	                            for (int lv : {3, 4, 6})
	                                for (int c = 0; c < 4; c++) t[size_t(lv)][size_t(c)] = encode_level(lv, z.data(), uint8_t(c));
	                            return t; }();
	const Layout &L = layout(level);
	const size_t h0 = size_t(L.carriers(0)), h1 = std::min(d.size(), size_t(level == 3 ? lv23::kHdr3 : level == 4 ? lv4::kHdr4 : 162));
	double best = 0;
	for (int c = 0; c < 4; c++) {
		const auto &w = tm[size_t(level)][size_t(c)];
		std::complex<double> acc = 0; int nw = 0;
		for (size_t i = h0; i < h1; i++) {
			const double a = std::abs(d[i]);
			if (a > 0) acc += d[i] / a * std::polar(1.0, 2 * M_PI * double(w[i]) / 16.0);
			nw++;
		}
		if (nw) best = std::max(best, std::abs(acc) / nw);
	}
	return best;
}

Lv23Rx decode_level_diffs(int level, const std::vector<std::complex<double>> &d, int counter)
{
	static const bool use_wt = SIGNUM_KNOB("P3_NO_WT") == nullptr;
	std::vector<double> st(d.size(), 0.0), wt(d.size(), 1.0);
	double m = 0; int c = 0;
	for (size_t i = 0; i < d.size(); i++) {
		const double v = -std::arg(d[i]) / (2 * M_PI) * 16; st[i] = v < 0 ? v + 16 : v;
		if (std::abs(d[i]) > 0) { m += std::abs(d[i]); c++; }
	}
	if (c) for (size_t i = 0; i < d.size(); i++) wt[i] = std::abs(d[i]) / (m / c);
	const double *w = use_wt && c ? wt.data() : nullptr;
	return level == 6 ? sl6_decode(st.data(), w) : level == 4 ? lv4_decode(st.data(), w) : lv23_decode(level, st.data(), counter, w);
}

}  // namespace fmodem::p3
