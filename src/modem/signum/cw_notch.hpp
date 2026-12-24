// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// cw_notch.hpp: conservative frequency-domain canceller for steady narrowband QRM (a tuner birdie, a
// heterodyne, an unmodulated carrier sitting in the passband). The second of the two biggest real-world
// receive levers found while developing GQTor (the first is time-domain impulse blanking, impulse_blank.hpp);
// back-ported so P2/P3 benefit too.
//
// The safety problem: the modem's OWN carriers are constant-envelope tones, so a magnitude-steadiness test
// would notch them. The discriminator is SPECTRAL SHARPNESS. A true CW advances in phase at a fixed rate, so
// in a high-resolution FFT of the whole window its energy collapses into one (or two) bins — a sharp spike far
// above its neighbors. A DPSK/QAM data carrier changes phase every symbol, spreading its energy across roughly
// the symbol-rate bandwidth (tens to ~a hundred bins here), so it forms a broad lump, never a sharp isolated
// spike. We notch only bins that are both globally huge AND a sharp local outlier, so the modem's own spread
// carriers are left alone. Conservative gates (k_global, k_local) keep clean and fading signals untouched
// (verified: no change to the station decode suite when enabled).
//
// Operates in place on real audio; returns the number of spectral bins notched. No OS calls, no deps.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <vector>

namespace signum {

namespace cwdetail {
// Iterative radix-2 Cooley-Tukey FFT, in place; n must be a power of two. sign=-1 forward, +1 inverse
// (inverse is unnormalized; the caller divides by n).
inline void fft(std::complex<double> *a, int n, int sign)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) std::swap(a[i], a[j]);
	}
	for (int len = 2; len <= n; len <<= 1) {
		const double ang = double(sign) * 2.0 * M_PI / double(len);
		const std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (int i = 0; i < n; i += len) {
			std::complex<double> w(1.0, 0.0);
			for (int k = 0; k < len / 2; k++) {
				const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * w;
				a[i + k] = u + v;
				a[i + k + len / 2] = u - v;
				w *= wl;
			}
		}
	}
}
}  // namespace cwdetail

// k_global: a candidate bin must exceed k_global * (global median magnitude). k_local: and exceed k_local *
// (median of a nearby band, offset from the bin so a broad carrier lump does not raise its own local floor).
// Both deliberately high so only an unmistakable birdie is removed. half_band is the local-median half-width
// in bins; guard bins immediately around the candidate are skipped so a 1-2 bin spike does not measure itself.
// keep_bin (optional): called with each candidate's frequency in Hz (needs fs > 0); a bin is notched only
// when it returns true. The station's automatic mode uses it to require that the tone was also there while
// the other station was silent (see cw_present_in).
inline long blank_cw(float *x, long n, double fs = 0.0, double k_global = 12.0, double k_local = 6.0,
                     int half_band = 64, int guard = 3, const std::function<bool(double)> &keep_bin = nullptr)
{
	if (n < 256 || k_global <= 0 || k_local <= 0) return 0;
	int nf = 1;
	while (nf < n) nf <<= 1;                                  // zero-pad up to a power of two
	std::vector<std::complex<double>> A(size_t(nf), std::complex<double>(0.0, 0.0));
	for (long i = 0; i < n; i++) A[size_t(i)] = std::complex<double>(double(x[i]), 0.0);
	cwdetail::fft(A.data(), nf, -1);

	const int half = nf / 2;                                  // real input: analyse bins 0..nf/2 (conjugate symmetric)
	std::vector<double> mag(size_t(half + 1), 0.0);
	for (int i = 0; i <= half; i++) mag[size_t(i)] = std::abs(A[size_t(i)]);

	std::vector<double> sorted(mag.begin(), mag.end());
	std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
	const double gmed = sorted[sorted.size() / 2];
	if (gmed <= 0.0) return 0;
	const double gthr = k_global * gmed;

	// scratch for the local-band median
	std::vector<double> band;
	band.reserve(size_t(2 * half_band));
	std::vector<char> notch(size_t(half + 1), 0);
	for (int i = 1; i <= half; i++) {                         // skip DC
		if (mag[size_t(i)] < gthr) continue;                 // not globally huge -> not a birdie
		band.clear();
		for (int d = guard + 1; d <= half_band; d++) {
			if (i - d >= 1) band.push_back(mag[size_t(i - d)]);
			if (i + d <= half) band.push_back(mag[size_t(i + d)]);
		}
		if (band.empty()) continue;
		std::nth_element(band.begin(), band.begin() + band.size() / 2, band.end());
		const double lmed = band[band.size() / 2];
		if (mag[size_t(i)] > k_local * lmed && (!keep_bin || (fs > 0 && keep_bin(double(i) * fs / double(nf)))))
			notch[size_t(i)] = 1;                             // sharp local outlier -> a real CW
	}

	long bins = 0;
	for (int i = 1; i <= half; i++) {
		if (!notch[size_t(i)]) continue;
		bins++;
		A[size_t(i)] = std::complex<double>(0.0, 0.0);
		if (i != half) A[size_t(nf - i)] = std::complex<double>(0.0, 0.0);   // mirror bin (keep real)
	}
	if (bins == 0) return 0;

	cwdetail::fft(A.data(), nf, +1);
	const double inv = 1.0 / double(nf);
	for (long i = 0; i < n; i++) x[i] = float(A[size_t(i)].real() * inv);
	return bins;
}

// Is a steady tone at hz present in x[0..n) (a stretch where the other station is silent)? Goertzel power at
// hz against the median of the same measurement at offsets 40..200 Hz either side. A data carrier whose
// phase happened to stay still for one window looks exactly like a CW inside that window (and the notch
// would remove the whole carrier); only a real interferer is also there in the gap before the packet.
inline bool cw_present_in(const float *x, long n, double fs, double hz, double ratio = 10.0)
{
	if (n < 64 || fs <= 0) return false;
	auto pw = [&](double f) {
		const double w = 2.0 * M_PI * f / fs, c = 2.0 * std::cos(w);
		double s1 = 0, s2 = 0;
		for (long i = 0; i < n; i++) { const double s0 = double(x[i]) + c * s1 - s2; s2 = s1; s1 = s0; }
		return s1 * s1 + s2 * s2 - c * s1 * s2;
	};
	const double p = pw(hz);
	std::vector<double> ref;
	for (double d = 40; d <= 200; d += 40) { if (hz - d > 50) ref.push_back(pw(hz - d)); if (hz + d < fs / 2 - 50) ref.push_back(pw(hz + d)); }
	if (ref.empty()) return false;
	std::nth_element(ref.begin(), ref.begin() + ref.size() / 2, ref.end());
	const double r = ref[ref.size() / 2];
	return p > ratio * std::max(r, 1e-20);
}

// Steady-line canceller (2026-12-05): subtracts powerline-comb lines, birdies and idle carriers from a whole
// receive buffer, by least squares, before anything else looks at it. Lines are FOUND in audio that holds no
// wanted signal, so the modem's own pilots — which make spectral lines of their own inside a burst — are never
// taken for interference. Each line found is then pinned over the WHOLE buffer (a steady tone keeps its phase;
// the data averages out: over 4 s its projection is ~45 dB below a line of the carrier's own strength) by phase
// differences of adjacent segments, coarse to fine, fitted (amplitude and phase) and subtracted. Under the
// simulator's urban comb (lines every 120 Hz, the strongest as strong as a GQTor carrier) the comb summed to a
// spike every 8.3 ms that the impulse blanker then mistook for static.
//
// WHERE the lines are found (2026-12-06): first in the silence just before the peer's chirp. On a live link that
// silence does not exist — our receiver is muted while our own PTT is held, and the peer's reply arrives right
// after — so the buffer there is digital zero and the canceller found nothing on any burst. LineMemory instead
// learns from every stretch of quiet band audio it is given (the receiver waits through >= 0.1 s of it after each
// of the peer's bursts to see the burst end) and averages them: powerline lines are steady for minutes.

namespace linedetail {
// Hann-windowed power spectrum of x[0..len) (len <= nf, zero-padded), log power per bin (nf/2 bins). Samples over
// 8x the median magnitude are zeroed first: static in a quiet stretch otherwise raises every bin and buries lines.
inline std::vector<double> log_psd(const float *x, long len, int nf)
{
	std::vector<double> mag(static_cast<size_t>(len));
	for (long i = 0; i < len; i++) mag[size_t(i)] = std::fabs(double(x[i]));
	std::vector<double> srt = mag;
	std::nth_element(srt.begin(), srt.begin() + long(srt.size() / 2), srt.end());
	const double lim = 8.0 * std::max(srt[srt.size() / 2], 1e-9);
	std::vector<std::complex<double>> A(static_cast<size_t>(nf), std::complex<double>(0.0, 0.0));
	for (long i = 0; i < len; i++) {
		const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * double(i) / double(len));
		A[size_t(i)] = std::complex<double>(mag[size_t(i)] > lim ? 0.0 : double(x[i]) * w, 0.0);
	}
	cwdetail::fft(A.data(), nf, -1);
	std::vector<double> L(size_t(nf / 2));
	for (int i = 0; i < nf / 2; i++) L[size_t(i)] = std::log(std::norm(A[size_t(i)]) + 1e-30);
	return L;
}
}  // namespace linedetail

// Lines in a log power spectrum: local maxima standing k_ln (natural log of a power ratio) above the median bin
// between f_lo and f_hi, strongest first, at most maxlines; frequencies by a parabola on the log spectrum.
inline std::vector<double> lines_in_psd(const std::vector<double> &L, double bin, double k_ln = 2.303, int maxlines = 32,
                                        double f_lo = 300.0, double f_hi = 2900.0)
{
	const int nb = int(L.size());
	const int b_lo = std::max(2, int(f_lo / bin)), b_hi = std::min(nb - 2, int(f_hi / bin));
	if (b_hi <= b_lo + 8) return {};
	std::vector<double> srt(L.begin() + b_lo, L.begin() + b_hi);
	std::nth_element(srt.begin(), srt.begin() + long(srt.size() / 2), srt.end());
	const double thr = srt[srt.size() / 2] + k_ln;
	std::vector<std::pair<double, double>> pk;
	for (int i = b_lo; i < b_hi; i++) {
		const double b = L[size_t(i)];
		if (b < thr || b < L[size_t(i - 1)] || b < L[size_t(i + 1)]) continue;
		const double a = L[size_t(i - 1)], c = L[size_t(i + 1)], den = a - 2.0 * b + c;
		const double d = den != 0.0 ? 0.5 * (a - c) / den : 0.0;
		pk.push_back({b, (double(i) + std::max(-0.5, std::min(0.5, d))) * bin});
	}
	std::sort(pk.begin(), pk.end(), [](const auto &u, const auto &v) { return u.first > v.first; });
	if (int(pk.size()) > maxlines) pk.resize(size_t(maxlines));
	std::vector<double> f; for (const auto &p : pk) f.push_back(p.second);
	return f;
}

// Learns steady lines from quiet band audio: the average (in log power, so one burst of static cannot swamp it)
// of the spectra of every quiet stretch added. Not thread-safe; one decode at a time uses it.
struct LineMemory {
	static constexpr int kNf = 1024;
	std::vector<double> lpsd;
	int segs = 0;
	void add(const float *x, long len)
	{
		if (len < 480) return;
		if (len > kNf) { x += len - kNf; len = kNf; }
		long zeros = 0; for (long i = 0; i < len; i++) zeros += x[i] == 0.0f;
		if (zeros * 20 > len) return;                         // muted (our own transmission), not the band
		const std::vector<double> L = linedetail::log_psd(x, len, kNf);
		if (segs == 0) lpsd = L;
		else for (size_t i = 0; i < lpsd.size(); i++) lpsd[i] = 0.75 * lpsd[i] + 0.25 * L[i];
		segs++;
	}
	std::vector<double> lines(double fs, int maxlines = 32) const
	{
		if (segs == 0) return {};
		return lines_in_psd(lpsd, fs / double(kNf), 2.303, maxlines);
	}
};

// Pins each line near the given frequencies over x[0..n) and subtracts it. Returns the number removed.
//
// follow_gain (GQTOR_LC_GAIN, 2026-12-24): the lines' strength followed through the buffer. A line is steady on the
// band, not in the audio: the radio's AGC turns its gain down when the peer's burst arrives, up again in the quiet
// after it, and down at every static crash, with a recovery of 0.1-0.5 s, and every line goes up and down with it.
// One amplitude a line over the whole buffer then fits none of it: behind the simulator's AGC the comb of the
// urban presets stayed in (urban crashes at 15 dB PEP: 52 % of the text delivered without an AGC, 23 % behind a slow
// one, 31 % behind a fast one; with the comb and carrier taken out of the preset the AGC cost nothing).
// The gain is common to all lines, so it is read from all of them at once: with m(t) the sum of the lines as fitted
// (one amplitude each), g = sum y m / sum m^2 over a stretch is the least-squares gain of that stretch. Stretches
// are cut where the gain steps (the 50 ms before against the 50 ms after, 4 sigma) and are at most 0.2 s long;
// within each the gain is a straight line in time. What is subtracted is then g(t) m(t) instead of m(t).
// It is used only when it takes out clearly more than chance would (each fitted number must be worth `gate` times
// the audio's own power in one sample); otherwise the audio is exactly as the plain canceller left it.
// *followed (optional): set to the number of stretches when the gain was followed, else 0.
inline int cancel_known_lines(float *x, long n, const std::vector<double> &freqs, double fs, double f_lo = 300.0, double f_hi = 2900.0,
                              bool follow_gain = false, double gate = 4.0, int *followed = nullptr)
{
	if (followed) *followed = 0;
	if (n < 4096 || freqs.empty()) return 0;
	// Sum of x[i] e^{-j 2 pi f i / fs} over [s, s+len), phase referenced to i = 0.
	auto proj = [&](long s, long len, double f) {
		const double w = -2.0 * M_PI * f / fs;
		std::complex<double> ph = std::polar(1.0, w * double(s)), rot = std::polar(1.0, w), acc = 0.0;
		for (long i = 0; i < len; i++) {
			acc += double(x[s + i]) * ph; ph *= rot;
			if ((i & 4095) == 4095) ph /= std::abs(ph);
		}
		return acc;
	};
	const double bin = fs / 1024.0;
	// Samples that are exactly zero are our receiver muted while we transmitted (the band is never digital
	// silence): they are left out of the fit and left zero. Fitting over them diluted every line by the muted
	// share of the buffer — a third muted left each line only ~9 dB down (2026-12-06).
	long live = 0; for (long i = 0; i < n; i++) live += x[i] != 0.0f;
	if (live < 4096) return 0;
	int removed = 0;
	std::vector<float> orig, m;   // follow_gain: the audio as it came, and the sum of the lines taken out
	if (follow_gain) { orig.assign(x, x + n); m.assign(static_cast<size_t>(n), 0.0f); }
	for (double f : freqs) {
		for (double secs : {0.2, 0.5, 2.0, 1e9}) {         // coarse to fine: unambiguous to fs / (2 L)
			const long L = std::min(long(secs * fs), n / 2), m2 = n / 2;
			if (L < 256) break;
			const auto z1 = proj(m2 - L, L, f), z2 = proj(m2, L, f);
			f += std::arg(z2 * std::conj(z1)) * fs / (2.0 * M_PI * double(L));
			if (L == n / 2) break;
		}
		if (f < f_lo - bin || f > f_hi + bin) continue;
		const std::complex<double> z = proj(0, n, f) * (2.0 / double(live));   // x ~ Re(z e^{j w i}) for the line
		const double w = 2.0 * M_PI * f / fs;
		std::complex<double> ph = 1.0, rot = std::polar(1.0, w);
		for (long i = 0; i < n; i++) {
			if (x[i] != 0.0f) { const float v = float((z * ph).real()); x[i] -= v; if (follow_gain) m[size_t(i)] += v; }
			ph *= rot;
			if ((i & 4095) == 4095) ph /= std::abs(ph);
		}
		removed++;
	}
	if (!follow_gain || removed == 0) return removed;
	// --- the lines' common gain through the buffer
	const long H = 48, nj = n / H;                          // 5 ms
	if (nj < 40) return removed;
	// the audio's own power (median based: static does not count), and static left out of the sums
	double sig2;
	{
		std::vector<float> q; q.reserve(static_cast<size_t>(live));
		for (long i = 0; i < n; i++) if (orig[size_t(i)] != 0.0f) q.push_back(orig[size_t(i)] * orig[size_t(i)]);
		std::nth_element(q.begin(), q.begin() + long(q.size() / 2), q.end());
		sig2 = double(q[q.size() / 2]) / 0.4549;
	}
	const double lim2 = 36.0 * sig2;                        // 6 sigma
	std::vector<double> c(static_cast<size_t>(nj), 0.0), e(static_cast<size_t>(nj), 0.0);
	for (long j = 0; j < nj; j++) {
		double cj = 0, ej = 0;
		for (long i = j * H; i < (j + 1) * H; i++) {
			const double y = orig[size_t(i)], mm = m[size_t(i)];
			if (y == 0.0 || y * y > lim2) continue;
			cj += y * mm; ej += mm * mm;
		}
		c[size_t(j)] = cj; e[size_t(j)] = ej;
	}
	std::vector<double> C(static_cast<size_t>(nj + 1), 0.0), E(static_cast<size_t>(nj + 1), 0.0);
	for (long j = 0; j < nj; j++) { C[size_t(j + 1)] = C[size_t(j)] + c[size_t(j)]; E[size_t(j + 1)] = E[size_t(j)] + e[size_t(j)]; }
	if (E[size_t(nj)] <= 0) return removed;
	// where the gain steps: the 50 ms before a hop against the 50 ms after it, in sigmas of that difference
	const long Wn = 10;
	std::vector<double> t(static_cast<size_t>(nj), 0.0);
	for (long j = Wn; j + Wn <= nj; j++) {
		const double el = E[size_t(j)] - E[size_t(j - Wn)], er = E[size_t(j + Wn)] - E[size_t(j)];
		if (el <= 0 || er <= 0) continue;
		const double gl = (C[size_t(j)] - C[size_t(j - Wn)]) / el, gr = (C[size_t(j + Wn)] - C[size_t(j)]) / er;
		t[size_t(j)] = std::fabs(gr - gl) / std::sqrt(sig2 * (1.0 / el + 1.0 / er));
	}
	std::vector<long> cut{0};
	for (long j = Wn; j + Wn <= nj; j++) {
		if (t[size_t(j)] < 4.0) continue;
		bool mx = true;
		for (long k = std::max(Wn, j - Wn / 2); k <= std::min(nj - Wn, j + Wn / 2); k++) if (t[size_t(k)] > t[size_t(j)] || (t[size_t(k)] == t[size_t(j)] && k < j)) mx = false;
		if (mx) cut.push_back(j);
	}
	cut.push_back(nj);
	// the stretches: between the steps, at most 0.2 s each; a straight line in time on each (weighted least squares)
	struct Piece { long j0, j1; double a, b; };             // g = a + b (j + 0.5 - jm), jm the middle
	std::vector<Piece> pc;
	const long maxlen = 40;
	for (size_t k = 0; k + 1 < cut.size(); k++) {
		const long len = cut[k + 1] - cut[k], parts = std::max(1L, (len + maxlen - 1) / maxlen);
		for (long q = 0; q < parts; q++) pc.push_back({cut[k] + len * q / parts, cut[k] + len * (q + 1) / parts, 1.0, 0.0});
	}
	double gainE = 0; int K = 0;
	for (Piece &P : pc) {
		const double jm = 0.5 * double(P.j0 + P.j1);
		double s0 = 0, s1 = 0, s2 = 0, r0 = 0, r1 = 0;
		for (long j = P.j0; j < P.j1; j++) { const double d = double(j) + 0.5 - jm; s0 += e[size_t(j)]; s1 += e[size_t(j)] * d; s2 += e[size_t(j)] * d * d; r0 += c[size_t(j)]; r1 += c[size_t(j)] * d; }
		if (s0 <= 0) continue;
		const double det = s0 * s2 - s1 * s1;
		if (P.j1 - P.j0 >= 6 && det > 1e-9 * s0 * s2) { P.a = (r0 * s2 - r1 * s1) / det; P.b = (s0 * r1 - s1 * r0) / det; K += 2; }
		else { P.a = r0 / s0; P.b = 0; K += 1; }
		for (long j = P.j0; j < P.j1; j++) {              // what following the gain takes out beyond the plain fit
			const double g = std::max(0.0, std::min(30.0, P.a + P.b * (double(j) + 0.5 - jm)));
			gainE += 2.0 * c[size_t(j)] * (g - 1.0) - e[size_t(j)] * (g * g - 1.0);
		}
	}
	if (K == 0 || !(gainE > gate * double(K) * sig2)) return removed;
	for (const Piece &P : pc) {
		const double jm = 0.5 * double(P.j0 + P.j1);
		const long i1 = P.j1 == nj ? n : P.j1 * H;
		for (long i = P.j0 * H; i < i1; i++) {
			if (orig[size_t(i)] == 0.0f) continue;
			const double g = std::max(0.0, std::min(30.0, P.a + P.b * ((double(i) + 0.5) / double(H) - jm)));
			x[i] = float(double(orig[size_t(i)]) - g * double(m[size_t(i)]));
		}
	}
	if (followed) *followed = int(pc.size());
	return removed;
}

// The gap form: lines found in x[0..gap_n), which must hold no wanted signal, then cancelled over x[0..n).
inline int cancel_lines(float *x, long n, long gap_n, double fs, double k = 10.0, int maxlines = 24,
                        double f_lo = 300.0, double f_hi = 2900.0)
{
	if (gap_n < 1024 || n < 4 * gap_n || fs <= 0) return 0;
	int nf = 1024;
	while (nf * 2 <= gap_n && nf < 4096) nf <<= 1;
	const std::vector<double> L = linedetail::log_psd(x + gap_n - nf, nf, nf);
	return cancel_known_lines(x, n, lines_in_psd(L, fs / double(nf), std::log(k), maxlines, f_lo, f_hi), fs, f_lo, f_hi);
}

}  // namespace signum
