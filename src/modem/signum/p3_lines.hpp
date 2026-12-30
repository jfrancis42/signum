// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// P3 receive: steady carriers under the packet's tones, taken out of the demodulated pulses (fix 342).
//
// A P3 tone carries phase steps of scrambled, coded data, so the row of its pulses z_0 .. z_(N-1) is white: its
// spectrum ALONG THE PACKET is flat. A steady carrier in the tone's filter (a mains or switching-supply comb line,
// a tuner-upper, a birdie) is not: it adds a phasor that turns by the same angle from pulse to pulse, a single line
// in that spectrum, at (carrier - tone) x 10 ms turns per pulse. The line is found, fitted and subtracted. The
// audio spectrum cannot tell a carrier ON a tone from the tone; this spectrum can, because the tone is modulated
// and the carrier is not. Two detections:
//   - joint: the tones' spectra added up. A comb with the tones' own spacing (or a divisor of it: 60 and 120 Hz
//     mains combs against P3's 120 Hz grid) puts its lines at the SAME place in every tone, so lines too weak to
//     see in one tone are seen in the sum;
//   - single: one strong line in one tone (a lone carrier).
// The thresholds keep the chance of a false line near 1 in 1000 packets, and a false line costs one tone a few
// percent of its power. Receive side only: nothing on the air changes. P3_LINES_OLD=1: off.
#pragma once

#include <array>
#include <complex>
#include <vector>

namespace fmodem::p3 {

struct Layout;

struct LineStats { int joint = 0, single = 0; double worst = 0; };   // lines taken out; the strongest one's share of its tone's power

// rows: the pulses of each tone (rows[k][p], p = 0 .. np-1; an empty row: tone not used). The lines are measured on
// pulses p0 .. np-1 (the data pulses: the header's words are fixed and may hold lines of their own) and subtracted
// from every pulse.
LineStats cancel_lines(std::vector<std::vector<std::complex<double>>> &rows, int p0);

// The same on a flat level's demodulation (demod_flat's result), for the tones the layout's data pulses use.
LineStats cancel_lines(std::vector<std::array<std::complex<double>, 18>> &zf, const Layout &L);

bool lines_on();        // P3_LINES_OLD not set
bool lines_dbg();       // P3_LINES_DBG

}  // namespace fmodem::p3
