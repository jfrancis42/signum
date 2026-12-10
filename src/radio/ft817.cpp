// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of ft817.hpp. Documented FT-817 CAT only (5-byte frames, verified against Hamlib's
// rigs/yaesu/ft817.c): read freq+mode (0x03), read TX status (0xF7), set mode (0x07). RTS/DTR stay low
// (RTS = PTT). PTT (0x08/0x88) is never sent.
#include "ft817.hpp"

#include "ic7300.hpp"          // config_dir()

#include <dirent.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sys/stat.h>

namespace radio {
namespace ft817 {

namespace {
double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// 4 big-endian packed-BCD bytes -> value; false if any nibble is not a digit (garbage at the wrong baud).
bool bcd_be(const uint8_t *b, uint32_t &out)
{
	uint32_t v = 0;
	for (int i = 0; i < 4; i++) {
		const int hi = b[i] >> 4, lo = b[i] & 0x0F;
		if (hi > 9 || lo > 9) return false;
		v = v * 100 + uint32_t(hi) * 10 + uint32_t(lo);
	}
	out = v;
	return true;
}
}  // namespace

const char *mode_name(uint8_t rb)
{
	const bool nar = rb & 0x80;
	switch (rb & 0x7F) {
	case LSB: return "LSB";
	case USB: return "USB";
	case CW:  return nar ? "CW-N" : "CW";
	case CWR: return nar ? "CW-R-N" : "CW-R";
	case AM:  return nar ? "AM-N" : "AM";
	case WFM: return "WFM";
	case FM:  return nar ? "FM-N" : "FM";
	case DIG: return "DIG";
	case PKT: return "PKT";
	default:  return "?";
	}
}

bool valid_mode(uint8_t rb)
{
	switch (rb & 0x7F) {
	case LSB: case USB: case CW: case CWR: case AM: case WFM: case FM: case DIG: case PKT: return true;
	default: return false;
	}
}

uint8_t set_byte_for(uint8_t rb)
{
	const uint8_t m = rb & 0x7F;
	if (m == FM && (rb & 0x80)) return FMN;    // FM narrow is the only narrow with its own set byte
	return m;
}

// ---- CAT -----------------------------------------------------------------------------------------------
void Cat::drain() { uint8_t d[256]; while (port_.read(d, sizeof d) > 0) {} }

bool Cat::write5(uint8_t p1, uint8_t p2, uint8_t p3, uint8_t p4, uint8_t op)
{
	drain();
	const uint8_t c[5] = {p1, p2, p3, p4, op};
	return port_.write(c, 5) == 5;
}

bool Cat::read_n(uint8_t *out, size_t n, double end)
{
	size_t got = 0;
	while (got < n) {
		const ssize_t r = port_.read(out + got, n - got);
		if (r > 0) got += size_t(r);
		else { if (now_s() >= end) return false; ::usleep(1000); }
	}
	return true;
}

bool Cat::read_freq_mode(uint32_t &hz, uint8_t &mode_byte)
{
	if (!write5(0, 0, 0, 0, 0x03)) return false;
	uint8_t b[5];
	if (!read_n(b, 5, now_s() + wait_s)) return false;
	uint32_t raw;
	if (!bcd_be(b, raw)) return false;         // not BCD: the wrong baud, or no FT-817
	hz = raw * 10;                             // the radio reports in 10 Hz units
	mode_byte = b[4];
	return true;
}

bool Cat::read_tx_status(uint8_t &st)
{
	if (!write5(0, 0, 0, 0, 0xF7)) return false;
	return read_n(&st, 1, now_s() + wait_s);
}

bool Cat::transmitting(bool &tx)
{
	uint8_t st;
	if (!read_tx_status(st)) return false;
	tx = st != 0xFF;                           // Hamlib: anything but 0xFF means the radio is keyed
	return true;
}

bool Cat::set_mode(uint8_t set_byte)
{
	if (!write5(set_byte, 0, 0, 0, 0x07)) return false;
	uint8_t ack;
	read_n(&ack, 1, now_s() + 0.15);           // one ACK byte; its value is undocumented (ignored). A read-back verifies.
	return true;
}

// ---- probe ---------------------------------------------------------------------------------------------
const std::vector<int> &rates() { static const std::vector<int> r = {38400, 9600, 19200, 4800}; return r; }

bool probe(util::SafePort &p, Probe &pr, const std::function<void(const std::string &)> &say)
{
	Cat c(p);
	auto try_here = [&]() {
		uint32_t hz; uint8_t mb;
		if (!c.read_freq_mode(hz, mb) || !valid_mode(mb) || hz < 100000 || hz > 470000000) return false;
		pr.hz = hz; pr.mode_byte = mb; pr.answered = true;
		return true;
	};
	if (say) say("trying the port's current CAT rate");
	if (try_here()) { pr.baud = 0; return true; }
	for (int r : rates()) {
		if (say) say("trying " + std::to_string(r) + " bps (sets the rate, so the radio keys for an instant)");
		p.leave_b0(r);                         // raises RTS ~20 ms (a brief, unmodulated key-up)
		pr.keyed = true;
		const bool ok = try_here();
		p.to_b0();
		if (ok) { pr.baud = r; return true; }
	}
	pr.note = "no FT-817 answered CAT on this port at any rate";
	return false;
}

// ---- the backup file -----------------------------------------------------------------------------------
std::string backup_path(const std::string &dir, const std::string &serial)
{
	char ts[32];
	const std::time_t t = std::time(nullptr);
	std::tm tm{};
	gmtime_r(&t, &tm);
	std::strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", &tm);
	const std::string s = serial.empty() ? "ft817" : serial;
	const std::string base = dir + "/ft817-backup-" + s + "-" + ts;
	std::string path = base + ".conf";
	for (int i = 1; ::access(path.c_str(), F_OK) == 0 && i < 1000; i++)   // more than one in a second: keep them distinct
		path = base + "-" + std::to_string(i) + ".conf";
	return path;
}

std::string write_backup(const Digirig &d, const Probe &pr, const std::string &path, const std::string &why)
{
	::mkdir(path.substr(0, path.rfind('/')).c_str(), 0700);
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	FILE *f = fd < 0 ? nullptr : ::fdopen(fd, "w");
	if (!f) { if (fd >= 0) ::close(fd); return "cannot write " + path; }
	char ts[32];
	const std::time_t t = std::time(nullptr);
	std::tm tm{};
	gmtime_r(&t, &tm);
	std::strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S UTC", &tm);
	std::fprintf(f, "# Signum FT-817 backup -- the CAT-readable state (frequency and mode).\n");
	std::fprintf(f, "# %s\n# %s\n", why.c_str(), ts);
	std::fprintf(f, "# The FT-817's menu settings are not reachable over CAT and are NOT in this file;\n");
	std::fprintf(f, "# see docs/md/radio-ft817.md for the menu items to set by hand.\n");
	std::fprintf(f, "serial = %s\n", d.serial.c_str());
	std::fprintf(f, "cat_baud = %s\n", pr.baud ? std::to_string(pr.baud).c_str() : "current");
	std::fprintf(f, "frequency_hz = %u\n", pr.hz);
	std::fprintf(f, "mode = 0x%02X\n", pr.mode_byte);
	std::fprintf(f, "mode_name = %s\n", mode_name(pr.mode_byte));
	const bool ok = std::fflush(f) == 0 && std::fclose(f) == 0;
	return ok ? "" : ("cannot write " + path);
}

bool read_backup(const std::string &path, Backup &b, std::string &err)
{
	FILE *f = std::fopen(path.c_str(), "r");
	if (!f) { err = "cannot read " + path; return false; }
	char line[256];
	while (std::fgets(line, sizeof line, f)) {
		std::string s(line);
		if (s.empty() || s[0] == '#') continue;
		const size_t eq = s.find('=');
		if (eq == std::string::npos) continue;
		std::string k = s.substr(0, eq), v = s.substr(eq + 1);
		auto trim = [](std::string &x) { while (!x.empty() && (x.back() == '\n' || x.back() == '\r' || x.back() == ' ')) x.pop_back(); size_t i = 0; while (i < x.size() && x[i] == ' ') i++; x.erase(0, i); };
		trim(k); trim(v);
		if (k == "serial") b.serial = v;
		else if (k == "frequency_hz") b.hz = uint32_t(std::strtoul(v.c_str(), nullptr, 10));
		else if (k == "mode") { b.mode_byte = uint8_t(std::strtoul(v.c_str(), nullptr, 0)); b.have_mode = true; }
	}
	std::fclose(f);
	if (!b.have_mode) { err = path + ": no mode in the backup"; return false; }
	if (!valid_mode(b.mode_byte)) b.warnings.push_back(path + ": unknown mode byte in the backup");
	return true;
}

std::vector<std::string> backups()
{
	std::vector<std::string> out;
	const std::string dir = radio::ic7300::config_dir();
	if (DIR *dp = ::opendir(dir.c_str())) {
		while (dirent *e = ::readdir(dp)) {
			const std::string n = e->d_name;
			if (n.compare(0, 13, "ft817-backup-") == 0) out.push_back(dir + "/" + n);
		}
		::closedir(dp);
	}
	return out;
}

// ---- examine / configure / restore ---------------------------------------------------------------------
bool examine(util::SafePort &p, const Digirig &d, Plan &plan, std::string &err, const Say &say)
{
	plan.dig = d;
	p.stop_bits = 2;                            // the FT-817's CAT is 8N2
	if (!p.open(d.port, 0, true)) { err = p.note().empty() ? ("cannot open " + d.port) : p.note(); return false; }
	Probe pr;
	if (!probe(p, pr, [&](const std::string &t) { if (say) say("CAT", t, -1); })) { err = pr.note.empty() ? "no FT-817 answered CAT" : pr.note; return false; }
	plan.probe = pr;
	if (say) say("CAT", std::string("FT-817 answered at ") + (pr.baud ? std::to_string(pr.baud) + " bps" : "the port's current rate") + (pr.keyed ? " (the radio keyed briefly while finding the rate)" : ""), 1);
	Cat c(p);
	bool tx = false;
	plan.tx_read = c.transmitting(tx);
	plan.tx = tx;
	if (say) say("TX", plan.tx_read ? (plan.tx ? "the radio is TRANSMITTING" : "the radio is receiving") : "could not read the TX status", plan.tx ? 0 : 1);
	return true;
}

Result configure(util::SafePort &p, Plan &plan, const std::string &backup_dir, const Say &say)
{
	Result res;
	res.keyed = plan.probe.keyed;
	if (plan.tx_read && plan.tx) { res.error = "the radio is transmitting: unkey it and try again (nothing changed)"; return res; }
	// a backup first (so --restore-ft817-settings can put the mode back)
	const std::string path = backup_path(backup_dir, plan.dig.serial);
	const std::string why = write_backup(plan.dig, plan.probe, path, "before the set-up (--configure-...)");
	if (!why.empty()) { res.error = why; return res; }
	res.backup = path;
	if (say) say("backup", "saved " + path, 1);
	Cat c(p);
	if ((plan.probe.mode_byte & 0x7F) == plan.want_mode) {
		if (say) say("mode", std::string("already ") + mode_name(plan.want_mode), 1);
	} else {
		if (!c.set_mode(plan.want_mode)) { res.error = "could not set the operating mode"; return res; }
		uint32_t hz; uint8_t mb;
		if (!c.read_freq_mode(hz, mb) || (mb & 0x7F) != plan.want_mode) { res.error = std::string("the mode did not read back as ") + mode_name(plan.want_mode); return res; }
		if (say) say("mode", std::string("set to ") + mode_name(plan.want_mode), 1);
	}
	plan.cat_baud = resolve_cat_baud(p, plan.probe);
	if (say) say("CAT rate", std::to_string(plan.cat_baud) + " bps (for the rigctld Signum runs)", 1);
	res.ok = true;
	return res;
}

int resolve_cat_baud(util::SafePort &p, const Probe &pr)
{
	if (pr.baud > 0) return pr.baud;              // the probe already set and confirmed a rate
	Cat c(p);
	for (int r : rates()) {                       // the port's current rate answered (baud 0): find which one it is
		p.leave_b0(r);
		uint32_t hz; uint8_t mb;
		const bool ok = c.read_freq_mode(hz, mb) && valid_mode(mb);
		p.to_b0();
		if (ok) return r;
	}
	return 9600;                                  // a sane modern default if none answered (the radio did earlier)
}

Result restore(util::SafePort &p, Plan &plan, const Backup &b, const Say &say)
{
	Result res;
	res.keyed = plan.probe.keyed;
	if (plan.tx_read && plan.tx) { res.error = "the radio is transmitting: unkey it and try again (nothing changed)"; return res; }
	if ((b.mode_byte & 0x7F) == WFM) { res.error = "the backup's mode is WFM, which cannot be set over CAT; set it on the radio by hand"; return res; }
	Cat c(p);
	const uint8_t sb = set_byte_for(b.mode_byte);
	if (!c.set_mode(sb)) { res.error = "could not set the operating mode"; return res; }
	uint32_t hz; uint8_t mb;
	if (!c.read_freq_mode(hz, mb) || (mb & 0x7F) != (b.mode_byte & 0x7F)) { res.error = std::string("the mode did not read back as ") + mode_name(b.mode_byte); return res; }
	if (say) say("mode", std::string("set back to ") + mode_name(b.mode_byte), 1);
	res.ok = true;
	return res;
}

std::vector<std::pair<std::string, std::string>> signum_settings(const Digirig &d, int cat_baud, bool cat)
{
	std::vector<std::pair<std::string, std::string>> v;
	if (!d.alsa.empty()) {
		v.emplace_back("alsa", d.alsa);
		// The Digirig's C-Media chip, set at every start (it forgets when unplugged): its automatic gain control off and
		// the capture gain at 0. With the AGC on (the chip's default) it raised the gain on the noise between bursts, so
		// each burst arrived clipped: 39 % of a nearby IC-7300's OFDM samples at full scale, the blocks at ~10 dB
		// against 42 dB for the M-FSK call, and a noise floor pumping 25 dB (bench, 2026-12-10). The playback level is
		// left alone: it goes with tx-gain and the radio's ALC (radio-ft817.md).
		v.emplace_back("alsa-mixer", "Auto Gain Control=off;Mic Capture Volume=0");
	}
	if (!d.port.empty()) v.emplace_back("ptt", "rts:" + d.port);   // RTS on the Digirig's port keys the ACC-jack PTT
	// Pat's QSY and the panel frequency: Signum runs its own rigctld (model 1020, the FT-817) for CAT on the same
	// Digirig port the keying uses -- the keying open sits at B0 where the chip keeps rigctld's rate. CAT only (no
	// PTT in rigctld): Signum keys by RTS. The conf matters here more than on the FT-891, whose CAT is on a
	// separate port: on the FT-817 the Digirig's RTS IS the PTT, so rts_state/dtr_state=OFF stop rigctld's open
	// from keying the radio, and serial_handshake=None leaves RTS free for keying (not hardware flow control).
	if (cat && cat_baud > 0 && !d.port.empty()) {
		v.emplace_back("own-rigctld", "1020:" + d.port + ":" + std::to_string(cat_baud) + ":serial_handshake=None,rts_state=OFF,dtr_state=OFF");
		v.emplace_back("rig-freq", "127.0.0.1:4532");
	}
	return v;
}

}  // namespace ft817
}  // namespace radio
