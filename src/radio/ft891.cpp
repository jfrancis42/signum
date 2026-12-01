// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of ft891.hpp.
#include "ft891.hpp"
#include "ic7300.hpp"          // detail:: (sysfs helpers), mono(), config_dir(), utc_stamp()

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace radio::ft891 {

namespace {
using radio::ic7300::mono;
// The levels and the width in USB, measured on the bench radio with the Digirig (radio-ft891.md), 2026-11-30:
// SSB OUT LEVEL 30 with the Digirig's capture gain at 0: band noise about -37 dBFS on a noisy 40 m (S-meter 45);
// SSB DATA GAIN 50 (factory) with its playback at 87: TX gain 0 gives 23.5 W with the ALC at rest at 25 W, +1 dB too;
// width index 20: flat within 5 dB from 300 to 2800 Hz, -11 dB at 3000 Hz.
const char *const kSsbOut = "030", *const kSsbGain = "050", *const kWidth = "120";
namespace dt = radio::ic7300::detail;

// Every menu item of Yaesu's FT-891 CAT reference (EX P1, 01-01 to 18-03; doc 1710-B), with the menu's name.
struct MenuName { int n; const char *name; };
const MenuName kMenus[] = {
	    {101, "AGC FAST DELAY"},
	    {102, "AGC MID DELAY"},
	    {103, "AGC SLOW DELAY"},
	    {201, "LCD CONTRAST"},
	    {202, "DIMMER BACKLIT"},
	    {203, "DIMMER LCD"},
	    {204, "DIMMER TX/BUSY"},
	    {205, "PEAK HOLD"},
	    {206, "ZIN LED"},
	    {207, "POP-UP MENU"},
	    {301, "DVS RX OUT LVL"},
	    {302, "DVS TX OUT LVL"},
	    {401, "KEYER TYPE"},
	    {402, "KEYER DOT/DASH"},
	    {403, "CW WEIGHT"},
	    {404, "BEACON INTERVAL"},
	    {405, "NUMBER STYLE"},
	    {406, "CONTEST NUMBER"},
	    {407, "CW MEMORY 1"},
	    {408, "CW MEMORY 2"},
	    {409, "CW MEMORY 3"},
	    {410, "CW MEMORY 4"},
	    {411, "CW MEMORY 5"},
	    {501, "NB WIDTH"},
	    {502, "NB REJECTION"},
	    {503, "NB LEVEL"},
	    {504, "BEEP LEVEL"},
	    {505, "RF/SQL VR"},
	    {506, "CAT RATE"},
	    {507, "CAT TOT"},
	    {508, "CAT RTS"},
	    {509, "MEM GROUP"},
	    {510, "FM SETTING"},
	    {511, "REC SETTING"},
	    {512, "ATAS SETTING"},
	    {513, "QUICK SPL FREQ"},
	    {514, "TX TOT"},
	    {515, "MIC SCAN"},
	    {516, "MIC SCAN RESUME"},
	    {517, "REF FREQ ADJ"},
	    {518, "CLAR SELECT"},
	    {519, "APO"},
	    {520, "FAN CONTROL"},
	    {601, "AM LCUT FREQ"},
	    {602, "AM LCUT SLOPE"},
	    {603, "AM HCUT FREQ"},
	    {604, "AM HCUT SLOPE"},
	    {605, "AM MIC SELECT"},
	    {606, "AM OUT LEVEL"},
	    {607, "AM PTT SELECT"},
	    {701, "CW LCUT FREQ"},
	    {702, "CW LCUT SLOPE"},
	    {703, "CW HCUT FREQ"},
	    {704, "CW HCUT SLOPE"},
	    {705, "CW OUT LEVEL"},
	    {706, "CW AUTO MODE"},
	    {707, "CW BFO"},
	    {708, "CW BK-IN TYPE"},
	    {709, "CW BK-IN DELAY"},
	    {710, "CW WAVE SHAPE"},
	    {711, "CW FREQ DISPLAY"},
	    {712, "PC KEYING"},
	    {713, "QSK DELAY TIME"},
	    {801, "DATA MODE"},
	    {802, "PSK TONE"},
	    {803, "OTHER DISP"},
	    {804, "OTHER SHIFT"},
	    {805, "DATA LCUT FREQ"},
	    {806, "DATA LCUT SLOPE"},
	    {807, "DATA HCUT FREQ"},
	    {808, "DATA HCUT SLOPE"},
	    {809, "DATA IN SELECT"},
	    {810, "DATA PTT SELECT"},
	    {811, "DATA OUT LEVEL"},
	    {812, "DATA BFO"},
	    {901, "FM MIC SELECT"},
	    {902, "FM OUT LEVEL"},
	    {903, "PKT PTT SELECT"},
	    {904, "RPT SHIFT 28MHz"},
	    {905, "RPT SHIFT 50MHz"},
	    {906, "DCS POLARITY"},
	    {1001, "RTTY LCUT FREQ"},
	    {1002, "RTTY LCUT SLOPE"},
	    {1003, "RTTY HCUT FREQ"},
	    {1004, "RTTY HCUT SLOPE"},
	    {1005, "RTTY SHIFT PORT"},
	    {1006, "RTTY POLARITY-R"},
	    {1007, "RTTY POLARITY-T"},
	    {1008, "RTTY OUT LEVEL"},
	    {1009, "RTTY SHIFT FREQ"},
	    {1010, "RTTY MARK FREQ"},
	    {1011, "RTTY BFO"},
	    {1101, "SSB LCUT FREQ"},
	    {1102, "SSB LCUT SLOPE"},
	    {1103, "SSB HCUT FREQ"},
	    {1104, "SSB HCUT SLOPE"},
	    {1105, "SSB MIC SELECT"},
	    {1106, "SSB OUT LEVEL"},
	    {1107, "SSB BFO"},
	    {1108, "SSB PTT SELECT"},
	    {1109, "SSB TX BPF"},
	    {1201, "APF WIDTH"},
	    {1202, "CONTOUR LEVEL"},
	    {1203, "CONTOUR WIDTH"},
	    {1204, "IF NOTCH WIDTH"},
	    {1301, "SCP START CYCLE"},
	    {1302, "SCP SPAN FREQ"},
	    {1401, "QUICK DIAL"},
	    {1402, "SSB DIAL STEP"},
	    {1403, "AM DIAL STEP"},
	    {1404, "FM DIAL STEP"},
	    {1405, "DIAL STEP"},
	    {1406, "AM CH STEP"},
	    {1407, "FM CH STEP"},
	    {1501, "EQ1 FREQ"},
	    {1502, "EQ1 LEVEL"},
	    {1503, "EQ1 BWTH"},
	    {1504, "EQ2 FREQ"},
	    {1505, "EQ2 LEVEL"},
	    {1506, "EQ2 BWTH"},
	    {1507, "EQ3 FREQ"},
	    {1508, "EQ3 LEVEL"},
	    {1509, "EQ3 BWTH"},
	    {1510, "P-EQ1 FREQ"},
	    {1511, "P-EQ1 LEVEL"},
	    {1512, "P-EQ1 BWTH"},
	    {1513, "P-EQ2 FREQ"},
	    {1514, "P-EQ2 LEVEL"},
	    {1515, "P-EQ2 BWTH"},
	    {1516, "P-EQ3 FREQ"},
	    {1517, "P-EQ3 LEVEL"},
	    {1518, "P-EQ3 BWTH"},
	    {1601, "HF SSB PWR"},
	    {1602, "HF AM PWR"},
	    {1603, "HF PWR"},
	    {1604, "50M SSB PWR"},
	    {1605, "50M AM PWR"},
	    {1606, "50M PWR"},
	    {1607, "SSB MIC GAIN"},
	    {1608, "AM MIC GAIN"},
	    {1609, "FM MIC GAIN"},
	    {1610, "DATA MIC GAIN"},
	    {1611, "SSB DATA GAIN"},
	    {1612, "AM DATA GAIN"},
	    {1613, "FM DATA GAIN"},
	    {1614, "DATA DATA GAIN"},
	    {1615, "TUNER SELECT"},
	    {1616, "VOX SELECT"},
	    {1617, "VOX GAIN"},
	    {1618, "VOX DELAY"},
	    {1619, "ANTI VOX GAIN"},
	    {1620, "DATA VOX GAIN"},
	    {1621, "DATA VOX DELAY"},
	    {1622, "ANTI DVOX GAIN"},
	    {1623, "EMERGENCY FREQ"},
	    {1701, "RESET"},
	    {1801, "MAIN VERSION"},
	    {1802, "DSP VERSION"},
	    {1803, "LCD VERSION"},
};

std::string menu_key(int n) { char b[16]; std::snprintf(b, sizeof b, "menu.%04d", n); return b; }
std::string menu_cmd(int n) { char b[16]; std::snprintf(b, sizeof b, "EX%04d", n); return b; }

std::string pick(const std::string &v, std::initializer_list<const char *> names)
{
	if (v.size() != 1 || v[0] < '0' || size_t(v[0] - '0') >= names.size()) return v;
	return names.begin()[v[0] - '0'];
}
int num(const std::string &v) { if (v.empty() || v.find_first_not_of("0123456789") != std::string::npos) return -1; return std::atoi(v.c_str()); }
std::string trim(std::string x) { const size_t a = x.find_first_not_of(" \t\r\n"), z = x.find_last_not_of(" \t\r\n"); return a == std::string::npos ? std::string() : x.substr(a, z - a + 1); }
}  // namespace

// ---- finding ----------------------------------------------------------------------------------------
std::vector<Radio> find(const std::string &root)
{
	using namespace dt;
	std::vector<Radio> out;
	for (const std::string &n : list(root + "/dev/serial/by-id")) {
		if (n.find("CP2105") == std::string::npos || n.find("-if00-") == std::string::npos) continue;
		Radio r;
		r.cat_port = root + "/dev/serial/by-id/" + n;
		r.cat_dev = real(r.cat_port);
		if (r.cat_dev.empty()) continue;
		const std::string usb = usb_device(real(root + "/sys/class/tty/" + base(r.cat_dev) + "/device"));
		if (usb.empty() || slurp(usb + "/idVendor") != "10c4" || slurp(usb + "/idProduct") != "ea70") continue;
		r.serial = slurp(usb + "/serial");
		std::string s = n;
		s.replace(s.find("-if00-"), 6, "-if01-");
		if (!real(root + "/dev/serial/by-id/" + s).empty()) r.std_port = root + "/dev/serial/by-id/" + s;
		out.push_back(r);
	}
	return out;
}

std::vector<Digirig> find_digirigs(const std::string &root)
{
	using namespace dt;
	std::vector<Digirig> out;
	for (const std::string &n : list(root + "/dev/serial/by-id")) {
		if (n.find("-if00-") == std::string::npos || n.find("IC-7300") != std::string::npos) continue;
		Digirig d;
		d.port = root + "/dev/serial/by-id/" + n;
		d.dev = real(d.port);
		if (d.dev.empty()) continue;
		const std::string usb = usb_device(real(root + "/sys/class/tty/" + base(d.dev) + "/device"));
		if (usb.empty() || slurp(usb + "/idVendor") != "10c4" || slurp(usb + "/idProduct") != "ea60") continue;
		const std::string hub = parent(usb);
		for (const std::string &c : list(root + "/sys/class/sound")) {
			if (c.compare(0, 4, "card") != 0) continue;
			const std::string cu = usb_device(real(root + "/sys/class/sound/" + c + "/device"));
			if (cu.empty() || parent(cu) != hub || slurp(cu + "/idVendor") != "0d8c") continue;   // C-Media
			d.card = slurp(root + "/sys/class/sound/" + c + "/id");
			if (!d.card.empty()) { d.alsa = "plughw:CARD=" + d.card; break; }
		}
		if (d.card.empty()) continue;                     // a CP2102N alone is not a Digirig
		d.serial = slurp(usb + "/serial");
		out.push_back(d);
	}
	return out;
}

// ---- CAT --------------------------------------------------------------------------------------------
void Cat::drain() { char d[512]; while (port_.read(d, sizeof d) > 0) {} buf_.clear(); }

bool Cat::next(std::string &frame, double end)
{
	for (;;) {
		const size_t k = buf_.find(';');
		if (k != std::string::npos) { frame = buf_.substr(0, k); buf_.erase(0, k + 1); return true; }
		if (mono() >= end) return false;
		char d[256];
		const ssize_t n = port_.read(d, sizeof d);
		if (n > 0) buf_.append(d, size_t(n)); else ::usleep(1000);
	}
}

bool Cat::query(const std::string &cmd, std::string &answer)
{
	for (int t = 0; t < tries; t++) {
		drain();
		const std::string q = cmd + ";";
		if (port_.write(q.data(), q.size()) != ssize_t(q.size())) return false;
		const double end = mono() + wait_s;
		std::string f;
		while (next(f, end)) {
			if (f == "?") return false;                   // the radio's error: this command is not known (or not now)
			if (f.compare(0, cmd.size(), cmd) == 0) { answer = f; return true; }   // other frames (auto information) are skipped
		}
	}
	return false;
}

bool Cat::value(const std::string &cmd, std::string &v)
{
	std::string a;
	if (!query(cmd, a) || a.compare(0, cmd.size(), cmd) != 0) return false;
	v = a.substr(cmd.size());
	return true;
}

bool Cat::send(const std::string &cmd)
{
	drain();
	const std::string q = cmd + ";";
	if (port_.write(q.data(), q.size()) != ssize_t(q.size())) return false;
	const double end = mono() + 0.06;                    // Hamlib waits 50 ms after a write to this radio
	std::string f;
	while (next(f, end)) if (f == "?") return false;
	return true;
}

bool probe(util::SafePort &p, const std::string &path, Probe &pr, const std::function<void(const std::string &)> &say)
{
	pr = Probe();
	if (!p.open(path, 0, true)) { pr.note = p.note(); return false; }
	if (!p.note().empty() && say) say(p.note());
	Cat c(p);
	c.tries = 2; c.wait_s = 0.3;
	auto ask = [&](const std::string &how) {
		std::string id;
		if (!c.value("ID", id)) return false;
		pr.answered = true; pr.id = id; pr.how = how;
		return true;
	};
	if (!p.at_b0()) {                                     // the open raised the lines already: try the rates (no line moves)
		for (int r : rates()) { p.change_rate(r); if (ask("swept the rates")) { pr.baud = r; break; } }
		p.to_b0();
	} else if (!ask("at the port's present rate")) {
		// The Enhanced (CAT) port's RTS/DTR do not key the radio (keying is on the Standard port and the DATA jack):
		// leaving B0 to sweep the rates is safe here.
		if (say) say("no answer at the port's present rate: setting the port's speed to try each CAT rate");
		bool first = true;
		for (int r : rates()) {
			if (first) { p.leave_b0(r); first = false; } else p.change_rate(r);
			if (ask("swept the rates")) { pr.baud = r; break; }
		}
		p.to_b0();
	}
	if (!pr.answered) { pr.note = "no answer to ID at any CAT rate"; return false; }
	if (pr.id != "0650") { pr.note = "it answers ID" + pr.id + ", not an FT-891 (ID0650)"; pr.answered = false; return false; }
	return true;
}

// ---- the items --------------------------------------------------------------------------------------
const std::vector<Item> &items()
{
	static const std::vector<Item> t = [] {
		std::vector<Item> v;
		auto add = [&](std::string key, std::string name, std::string cmd, bool w = true, std::string sig = "") {
			v.push_back(Item{std::move(key), std::move(name), std::move(cmd), w, std::move(sig)});
		};
		auto menu = [&](int n) -> Item * {
			for (auto &it : v) if (it.key == menu_key(n)) return &it;
			return nullptr;
		};
		// first: what keys the radio (SSB PTT SELECT; its Signum value depends on the keying, wanted())
		add(menu_key(1108), "SSB PTT SELECT", menu_cmd(1108), true, "*");
		for (const auto &m : kMenus) {
			if (m.n == 1108 || m.n == 1701) continue;     // 17-01 RESET: never read, never written
			add(menu_key(m.n), m.name, menu_cmd(m.n), !(m.n == 506 || m.n >= 1800));   // 05-06 CAT RATE, 18-xx versions: recorded only
		}
		// Plain USB, not DATA-USB: in DATA-USB the receive filter is placed by OTHER SHIFT, and the shift moves the
		// carrier too (with +1500 the filter is centred on 1500 Hz audio but the carrier is 1500 Hz below the dial:
		// WWV's 10 MHz carrier came out at 2508 Hz instead of 1008, and gateways had to be dialled at their centre
		// frequency; with 0 the filter sits around 0 Hz). In USB the dial is the carrier, as on an IC-7300 in USB-D,
		// so gateway lists, Pat and rigctld work unchanged (measured on the bench radio, 2026-11-30). The DATA menus
		// are left as they are. The SSB menus for Signum:
		// - SSB MIC SELECT REAR: transmit audio from the DATA jack (the microphone is not used while it is set)
		// - SSB BFO USB: AUTO is LSB on 7 MHz and below
		// - SSB TX BPF 100-3000 Hz: the widest (P3 is about 400-2600 Hz)
		// - SSB OUT LEVEL, SSB DATA GAIN: the receive and transmit audio levels (kSsbOut, kSsbGain)
		// - VOX SELECT MIC: data audio can never trigger VOX
		menu(1105)->signum = "1";
		menu(1107)->signum = "0";
		menu(1109)->signum = "0";
		menu(1106)->signum = kSsbOut;
		menu(1611)->signum = kSsbGain;
		menu(1616)->signum = "0";
		// operating settings (front-panel state): mode after DATA BFO, the width after the mode
		add("mode", "Mode", "MD0", true, "2");
		add("narrow", "NAR (narrow)", "NA0", true, "0");
		// Width: SH01nn (SH00nn is ignored when written); kWidth: measured with band noise (radio-ft891.md)
		add("width", "Width", "SH0", true, kWidth);
		add("ifshift", "IF shift", "IS0", true, "0+0000");
		add("agc", "AGC", "GT0", true, "2");
		add("nb", "NB", "NB0", true, "0");
		add("nb_level", "NB level", "NL0");
		add("dnr", "DNR", "NR0", true, "0");
		add("dnr_level", "DNR level", "RL0");
		add("dnf", "DNF (auto notch)", "BC0", true, "0");
		add("notch", "Notch", "BP00", true, "000");
		add("notch_freq", "Notch frequency", "BP01");
		add("contour", "Contour", "CO00", true, "0000");
		add("contour_freq", "Contour frequency", "CO01");
		add("apf", "APF", "CO02", true, "0000");
		add("apf_freq", "APF frequency", "CO03");
		add("proc", "Speech processor", "PR0", true, "0");
		add("mic_eq", "Parametric MIC EQ", "PR1", true, "0");
		add("proc_level", "Processor level", "PL");
		add("vox", "VOX", "VX", true, "0");
		add("vox_gain", "VOX gain", "VG");
		add("vox_delay", "VOX delay", "VD");
		add("mic_gain", "MIC gain", "MG");
		add("monitor", "Monitor", "ML0", true, "000");
		add("monitor_level", "Monitor level", "ML1");
		add("split", "Split", "ST", true, "0");
		add("squelch", "Squelch", "SQ0", true, "000");
		add("af_gain", "AF gain", "AG0");
		add("rf_gain", "RF gain", "RG0");
		add("ipo", "IPO / AMP", "PA0");
		add("att", "ATT", "RA0");
		add("key_speed", "Key speed", "KS");
		add("key_pitch", "Key pitch", "KP");
		add("keyer", "Keyer", "KR");
		add("bk_delay", "Break-in delay", "SD");
		add("bk_in", "Break-in", "BI");
		add("lock", "Dial lock", "LK");
		// recorded only: never written
		add("freq_a", "VFO-A frequency", "FA", false);
		add("freq_b", "VFO-B frequency", "FB", false);
		add("info_a", "VFO-A status (IF)", "IF", false);
		add("info_b", "VFO-B status (OI)", "OI", false);
		add("tuner", "External tuner (AC)", "AC", false);
		add("mem_ch", "Memory channel", "MC", false);
		for (int ch = 1; ch <= 99; ch++) { char k[24], c[24]; std::snprintf(k, sizeof k, "mem.%03d", ch); std::snprintf(c, sizeof c, "MT%03d", ch); add(k, std::string("Memory channel ") + (k + 4), c, false); }
		// last: the transmit power (written only when asked: wanted())
		add("power", "Power (PC)", "PC", true, "*");
		return v;
	}();
	return t;
}

const Item *item(const std::string &key)
{
	for (const auto &i : items()) if (i.key == key) return &i;
	return nullptr;
}

std::string wanted(const Item &it, Ptt ptt, int power_w)
{
	if (it.key == "menu.1108") return ptt == Ptt::USB ? "1" : "0";
	if (it.key == "power") { if (power_w <= 0 || power_w > 100) return ""; char b[16]; std::snprintf(b, sizeof b, "%03d", power_w); return b; }
	return it.signum;
}

std::string shown(const Item &it, const std::string &v)
{
	const std::string &k = it.key;
	if (k == "menu.0801") return pick(v, {"PSK", "OTHERS"});
	if (k == "menu.0809" || k == "menu.0605" || k == "menu.1105" || k == "menu.0901") return pick(v, {"MIC", "REAR"});
	if (k == "menu.0810" || k == "menu.0607" || k == "menu.0903" || k == "menu.1108") return pick(v, {"DAKY", "RTS", "DTR"});
	if (k == "menu.0712") return pick(v, {"OFF", "DAKY", "RTS", "DTR"});
	if (k == "menu.0812") return pick(v, {"USB", "LSB"});
	if (k == "menu.1107") return pick(v, {"USB", "LSB", "AUTO"});
	if (k == "menu.1109") return pick(v, {"100-3000 Hz", "100-2900 Hz", "200-2800 Hz", "300-2700 Hz", "400-2600 Hz"});
	if (k == "menu.1616") return pick(v, {"MIC", "DATA"});
	if (k == "menu.0506") return pick(v, {"4800", "9600", "19200", "38400"});
	if (k == "menu.0508") return pick(v, {"DISABLE", "ENABLE"});
	if (k == "menu.0806" || k == "menu.0808" || k == "menu.1102" || k == "menu.1104") return pick(v, {"6 dB/oct", "18 dB/oct"});
	if (k == "menu.0805" || k == "menu.1101") { const int n = num(v); return n == 0 ? "OFF" : n > 0 ? std::to_string(100 + 50 * (n - 1)) + " Hz" : v; }
	if (k == "menu.0807" || k == "menu.1103") { const int n = num(v); return n == 0 ? "OFF" : n > 0 ? std::to_string(700 + 50 * (n - 1)) + " Hz" : v; }
	if (k == "menu.0803" || k == "menu.0804") return v + " Hz";
	if (k == "menu.0514") { const int n = num(v); return n == 0 ? "OFF" : n > 0 ? std::to_string(n) + " min" : v; }
	if (k == "mode") {
		static const char *const m[] = {"", "LSB", "USB", "CW", "FM", "AM", "RTTY-LSB", "CW-R", "DATA-LSB", "RTTY-USB", "DATA-FM", "FM-N", "DATA-USB", "AM-N"};
		const char c = v.size() == 1 ? v[0] : 0;
		const int i = c >= '1' && c <= '9' ? c - '0' : c >= 'A' && c <= 'D' ? c - 'A' + 10 : 0;
		return i ? m[i] : v;
	}
	if (k == "agc") return pick(v, {"OFF", "FAST", "MID", "SLOW", "AUTO-FAST", "AUTO-MID", "AUTO-SLOW"});
	if (k == "ipo") return pick(v, {"IPO", "AMP"});
	if (k == "nb" || k == "dnr" || k == "dnf" || k == "proc" || k == "mic_eq" || k == "vox" || k == "split" || k == "lock" || k == "narrow" || k == "att" || k == "keyer" || k == "bk_in")
		return pick(v, {"OFF", "ON"});
	if (k == "notch" || k == "monitor") return v == "000" ? "OFF" : v == "001" ? "ON" : v;
	if (k == "contour" || k == "apf") return v == "0000" ? "OFF" : v == "0001" ? "ON" : v;
	if (k == "power") { const int n = num(v); return n >= 0 ? std::to_string(n) + " W" : v; }
	if (k == "freq_a" || k == "freq_b") { const int n = num(v); if (n >= 0) { char b[32]; std::snprintf(b, sizeof b, "%.3f kHz", n / 1000.0); return b; } }
	if (k == "width") return v.size() == 3 ? "index " + v.substr(1) : v;
	return v;
}

void read_all(Cat &c, Plan &p, const std::function<void(int, int)> &progress)
{
	p.rows.clear();
	std::string tx;
	p.tx_read = c.value("TX", tx);
	p.tx = p.tx_read && tx != "0";
	const auto &all = items();
	int k = 0;
	for (const auto &it : all) {
		Row r;
		r.it = &it;
		r.read = c.value(it.cmd, r.now);
		r.empty = !r.read && it.key.compare(0, 4, "mem.") == 0;
		r.now_s = r.read ? shown(it, r.now) : r.empty ? "(empty)" : "(no answer)";
		r.want = wanted(it, p.ptt, p.power_w);
		if (!r.want.empty() && r.read) {
			r.change = r.now != r.want;
			r.new_s = r.change ? shown(it, r.want) : "(as it is)";
		}
		p.rows.push_back(r);
		if (progress) progress(++k, int(all.size()));
	}
}

// ---- the backup file ----------------------------------------------------------------------------------
std::string backup_path(const std::string &dir, const std::string &serial)
{
	const std::string base = dir + "/ft891-backup-" + serial + "-" + radio::ic7300::utc_stamp(true);
	std::string p = base + ".conf";
	struct stat st{};
	for (char c = 'b'; c <= 'z' && ::stat(p.c_str(), &st) == 0; c++) p = base + c + ".conf";
	return p;
}

std::string write_backup(const Plan &p, const std::string &path, const std::string &why)
{
	for (size_t k = 1; (k = path.find('/', k)) != std::string::npos; k++) ::mkdir(path.substr(0, k).c_str(), 0755);
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	FILE *f = fd < 0 ? nullptr : ::fdopen(fd, "w");
	if (!f) { if (fd >= 0) ::close(fd); return "cannot write " + path + ": " + std::strerror(errno); }
	std::fprintf(f, "# Signum: a Yaesu FT-891's settings, read over CAT %s (%s).\n", radio::ic7300::utc_stamp(false).c_str(), why.c_str());
	std::fprintf(f, "# Put them back with:  signum --restore-ft891-settings %s\n", path.c_str());
	std::fprintf(f, "# Each line: key = the value as the radio's CAT answer holds it (after the command letters); the comment\n");
	std::fprintf(f, "# says what it is. Every menu item but 17-01 RESET, the operating settings, both VFOs and the memory channels.\n");
	std::fprintf(f, "# Lines marked \"never written\" are recorded only: a restore does not touch them.\n");
	std::fprintf(f, "serial = %s\n", p.radio.serial.c_str());
	std::fprintf(f, "port = %s\n", p.radio.cat_port.c_str());
	std::fprintf(f, "id = %s\n", p.probe.id.c_str());
	std::fprintf(f, "baud = %d\n", p.probe.baud);
	for (const auto &r : p.rows) {
		if (!r.read) { std::fprintf(f, "# %s: %s\n", r.it->key.c_str(), r.empty ? "empty" : "no answer"); continue; }
		std::fprintf(f, "%s = \"%s\"    # %s (%s): %s%s\n", r.it->key.c_str(), r.now.c_str(), r.it->name.c_str(), r.it->cmd.c_str(),
		             r.now_s.c_str(), r.it->writable ? "" : " (never written)");
	}
	const bool ok = std::fflush(f) == 0 && ::fsync(fd) == 0;
	std::fclose(f);
	return ok ? "" : "cannot write " + path;
}

bool read_backup(const std::string &path, Backup &b, std::string &err)
{
	FILE *f = std::fopen(path.c_str(), "r");
	if (!f) { err = "cannot read " + path; return false; }
	char line[512];
	int n = 0;
	while (std::fgets(line, sizeof line, f)) {
		n++;
		std::string s = line;
		const size_t eq = s.find('=');
		if (s.empty() || s[0] == '#' || eq == std::string::npos) continue;
		const std::string k = trim(s.substr(0, eq));
		std::string v = trim(s.substr(eq + 1));
		if (!v.empty() && v[0] == '"') {                  // "value" (may hold spaces and '#'), then the comment
			const size_t q = v.find('"', 1);
			if (q == std::string::npos) { b.warnings.push_back(path + ":" + std::to_string(n) + ": unclosed quote (ignored)"); continue; }
			v = v.substr(1, q - 1);
		} else {
			const size_t h = v.find('#');
			if (h != std::string::npos) v = trim(v.substr(0, h));
		}
		if (k == "serial") { b.serial = v; continue; }
		if (k == "port") { b.port = v; continue; }
		if (k == "id") { b.id = v; continue; }
		if (k == "baud") { b.baud = std::atoi(v.c_str()); continue; }
		const Item *it = item(k);
		if (!it) { b.warnings.push_back(path + ":" + std::to_string(n) + ": unknown key " + k + " (ignored)"); continue; }
		if (!it->writable) continue;
		if (v.empty() || v.find_first_of(";?\r\n") != std::string::npos) { b.warnings.push_back(path + ":" + std::to_string(n) + ": bad value for " + k + " (ignored)"); continue; }
		b.values.emplace_back(k, v);
	}
	std::fclose(f);
	if (b.serial.empty()) { err = path + ": no radio serial number in it (not a Signum FT-891 backup?)"; return false; }
	if (b.values.empty()) { err = path + ": no settings in it"; return false; }
	return true;
}

std::vector<std::string> backups()
{
	std::vector<std::string> v;
	const std::string d = radio::ic7300::config_dir();
	static const std::string pre = "ft891-backup-";
	for (const auto &n : dt::list(d)) if (n.compare(0, pre.size(), pre) == 0 && n.size() > pre.size() + 5 && n.substr(n.size() - 5) == ".conf") v.push_back(d + "/" + n);
	std::sort(v.rbegin(), v.rend());
	return v;
}

// ---- writing --------------------------------------------------------------------------------------------
bool put(Cat &c, const Item &it, const std::string &v, std::string &why)
{
	if (!it.writable) { why = "never written"; return false; }
	// AGC: the radio answers the AUTO state it resolved to (4-6); AUTO is written as 4
	std::string w = it.key == "agc" && v.size() == 1 && v[0] >= '4' && v[0] <= '6' ? "4" : v;
	// Width: answered 0nn (the mode's own width) or 1nn (one chosen), but SH00nn is ignored when written: a width other
	// than the mode's own (010) is written as SH01nn and read back as either
	const bool width = it.key == "width" && v.size() == 3;
	if (width && v[0] == '0' && v != "010") w = "1" + v.substr(1);
	for (int t = 0; t < 2; t++) {
		if (!c.send(it.cmd + w)) { why = "the radio refused it (?;)"; continue; }
		std::string back;
		if (!c.value(it.cmd, back)) { why = "written, but no answer to the read-back"; continue; }
		if (back == v || (w == "4" && it.key == "agc" && back.size() == 1 && back[0] >= '4' && back[0] <= '6')) return true;
		if (width && back.size() == 3 && back.substr(1) == v.substr(1)) return true;
		why = "read back " + shown(it, back) + " (" + back + "), not " + shown(it, v) + " (" + v + ")";
	}
	return false;
}

namespace {
void write_list(Cat &c, Plan &plan, const std::vector<std::pair<const Item *, std::string>> &w, Result &res, const Say &say, const char *stage)
{
	for (const auto &x : w) {
		const Row *r = plan.row(x.first->key);
		const std::string from = r && r->read ? r->now_s : "?";
		std::string why;
		res.written++;
		if (put(c, *x.first, x.second, why)) { res.verified++; say(stage, x.first->name + ": " + from + " -> " + shown(*x.first, x.second) + " (read back)", 1); }
		else { res.failed++; say(stage, x.first->name + ": " + why, 0); }
	}
}
}  // namespace

bool examine(util::SafePort &p, const Radio &r, Plan &plan, std::string &err, const Say &say)
{
	const Ptt ptt = plan.ptt;
	const int pw = plan.power_w;
	plan = Plan();
	plan.radio = r; plan.ptt = ptt; plan.power_w = pw;
	if (!probe(p, r.cat_port, plan.probe, [&](const std::string &t) { say("port", t, -1); })) {
		err = "no FT-891 CAT answer on " + r.cat_port + (plan.probe.note.empty() ? "" : ": " + plan.probe.note) + ". Is the radio switched on?";
		return false;
	}
	say("found", "FT-891 (ID" + plan.probe.id + "), CAT " + (plan.probe.baud ? std::to_string(plan.probe.baud) + " Bd" : std::string("at the port's rate")) + " (" + plan.probe.how + ")", 1);
	Cat c(p);
	read_all(c, plan);
	int nr = 0, ne = 0;
	for (const auto &x : plan.rows) { nr += x.read; ne += x.empty; }
	const int want = int(plan.rows.size()) - ne;
	say("read", std::to_string(nr) + " of " + std::to_string(want) + " settings read (" + std::to_string(ne) + " empty memory channels)", nr == want ? 1 : 0);
	if (!plan.tx_read) { err = "the radio did not answer the TX state question (TX;)"; return false; }
	if (plan.tx) { err = "the radio is transmitting: nothing changed (try again when it is not)"; return false; }
	if (const Row *i = plan.row("info_a"); i && i->read && i->now.size() >= 19 && (i->now[17] != '0' || i->now[18] != '0'))
		say("note", "the clarifier (RX or TX) is on: Signum's frequency is the dial's only with it off", 0);
	return true;
}

Result setup(util::SafePort &p, Plan &plan, const Say &say)
{
	Result res;
	const std::string dir = radio::ic7300::config_dir();
	if (dir.empty()) { res.error = "no HOME: nowhere to keep the backup"; return res; }
	for (const auto &r : plan.rows) if (!r.want.empty() && !r.read) { res.error = "could not read " + r.it->name + ": nothing changed (no complete backup)"; return res; }
	res.backup = backup_path(dir, plan.radio.serial);
	const std::string e = write_backup(plan, res.backup, "before Signum's FT-891 set-up");
	if (!e.empty()) { res.error = e + ": nothing changed"; return res; }
	say("backup", res.backup, 1);
	Cat c(p);
	// The items before the mode, then the mode, then the rest read again: the radio keeps some settings per mode
	// (the power: DATA-USB has its own), so what they were in the old mode says nothing.
	std::vector<std::pair<const Item *, std::string>> w;
	bool after_mode = false;
	for (auto &r : plan.rows) {
		if (after_mode && !r.want.empty()) {
			std::string now;
			if (c.value(r.it->cmd, now)) { r.read = true; r.now = now; r.now_s = shown(*r.it, now); r.change = now != r.want; }
		}
		if (r.change) { w.assign(1, {r.it, r.want}); write_list(c, plan, w, res, say, "set"); }
		if (r.it->key == "mode") after_mode = true;
	}
	int bad = 0;
	for (const auto &r : plan.rows) {
		if (r.want.empty()) continue;
		std::string now;
		if (!c.value(r.it->cmd, now) || now != r.want) { bad++; say("check", r.it->name + " reads " + (now.empty() ? "nothing" : shown(*r.it, now)) + " afterwards", 0); }
	}
	res.ok = res.failed == 0 && bad == 0;
	if (!res.ok && res.error.empty()) res.error = std::to_string(res.failed + bad) + " setting(s) not as wanted; the backup puts the radio back as it was";
	return res;
}

Result restore(util::SafePort &p, Plan &plan, const Backup &b, const Say &say)
{
	Result res;
	if (b.serial != plan.radio.serial) { res.error = "the backup is of radio " + b.serial + ", this is radio " + plan.radio.serial; return res; }
	Cat c(p);
	std::vector<std::pair<const Item *, std::string>> w;
	int same = 0;
	for (const auto &it : items())
		for (const auto &kv : b.values)
			if (kv.first == it.key) {
				const Row *r = plan.row(it.key);
				if (r && r->read && r->now == kv.second) { same++; continue; }
				w.emplace_back(&it, kv.second);
			}
	say("restore", std::to_string(same) + " setting(s) already as the backup has them; " + std::to_string(w.size()) + " to write", -1);
	// The speech processor and the MIC EQ are refused (?;) in a DATA mode: written first, while the radio is still in
	// the set-up's USB, and again in their place after the mode only if that failed (the backup's mode may take them)
	std::vector<std::pair<const Item *, std::string>> rest;
	for (const auto &x : w) {
		if (x.first->key == "proc" || x.first->key == "mic_eq") {
			std::string why;
			if (put(c, *x.first, x.second, why)) { res.written++; res.verified++; say("restore", x.first->name + ": -> " + shown(*x.first, x.second) + " (read back)", 1); continue; }
		}
		rest.push_back(x);
	}
	write_list(c, plan, rest, res, say, "restore");
	res.ok = res.failed == 0;
	if (!res.ok) res.error = std::to_string(res.failed) + " setting(s) not restored";
	return res;
}

std::vector<std::pair<std::string, std::string>> signum_settings(const Radio &r, const Digirig *d, Ptt ptt)
{
	std::vector<std::pair<std::string, std::string>> v;
	if (d) {
		v.emplace_back("alsa", d->alsa);
		// the Digirig's C-Media chip, set at every start: its automatic gain control off (it pumps the level a modem
		// measures), the capture gain at 0 and the playback at 87 of 151 (the levels above: kSsbOut, kSsbGain)
		v.emplace_back("alsa-mixer", "Auto Gain Control=off;Mic Capture Volume=0;Speaker Playback Volume=87");
	}
	if (ptt == Ptt::USB && !r.std_port.empty()) v.emplace_back("ptt", "rts:" + r.std_port);
	else if (d) v.emplace_back("ptt", "rts:" + d->port);
	v.emplace_back("tx-gain", "0");
	v.emplace_back("no-autocal", "off");
	// the GUI's radio kHz and Pat's QSY: Signum runs its own rigctld (model 1036, the FT-891's own USB CAT port at
	// 9600) on 127.0.0.1:4532, so no rigctld service is needed; the keying is RTS, so this rigctld does CAT only
	if (!r.std_port.empty()) v.emplace_back("own-rigctld", "1036:" + r.std_port + ":9600:serial_handshake=None");
	v.emplace_back("rig-freq", "127.0.0.1:4532");
	// self-calibration: this radio and the Digirig read 58.7 and 59.2 ms of hardware round trip on two links with a
	// gateway (above the 45 ms default bound, which keeps out another Signum's reading of ~60 ms more than the
	// hardware: such a peer reads ~120 ms here, still refused)
	v.emplace_back("autocal-max-ms", "90");
	return v;
}

std::string warning_text(const Plan &p, const std::string &backup_dir)
{
	std::string s;
	s += "Signum is about to RECONFIGURE this FT-891 (USB serial " + p.radio.serial + ").\n";
	s += "The radio's current values of the settings below will be LOST from the radio.\n";
	s += "Before changing anything, Signum saves ALL of its settings (every menu item, the operating settings,\n";
	s += "both VFOs and the memory channels) to a backup file in " + backup_dir + "/\n";
	s += "(ft891-backup-" + p.radio.serial + "-<time>.conf); `signum --restore-ft891-settings FILE` puts them back.\n";
	s += "It sets the radio to USB with its transmit audio from the rear DATA jack: the microphone is not used\n";
	s += "until SSB MIC SELECT is set back to MIC (or the backup is restored).\n";
	s += std::string("It does not change the frequency") + (p.power_w > 0 ? "; it sets the power to " + std::to_string(p.power_w) + " W" : " or the power") + ", and it does not transmit.\n";
	return s;
}

}  // namespace radio::ft891
