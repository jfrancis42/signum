// ft891.hpp: set-up of a Yaesu FT-891 for Signum, with its audio and keying through a Digirig on the
// radio's rear DATA jack (docs/md/radio-ft891.md).
//
//   find()      the radios: the FT-891's own USB port is a CP2105 (10c4:ea70) with two serial ports, the
//               Enhanced one (interface 0) for CAT and the Standard one (interface 1, RTS/DTR keying). Which
//               CP2105 is an FT-891 is known only once it answers ID0650 (probe()). The Digirig: a CP2102N
//               (10c4:ea60, not an IC-7300's) with a C-Media sound card behind the same USB hub (the Digirig's
//               own hub inside it); its serial port's RTS drives the PTT line of its audio cable
//   Cat         Yaesu's text CAT over the Enhanced port, opened by util::SafePort (RTS and DTR low throughout,
//               used and left at B0): "XX...;" commands. A setting is not answered (an error is "?;"), so
//               every write is read back
//   probe()     the CAT rate (menu 05-06): the port's present rate first, then the others
//   plan()      everything read: all 158 menu items but 17-01 RESET (never sent), the operating settings, both
//               VFOs and the 99 memory channels: the full backup. What Signum sets (Ptt::DIGIRIG or Ptt::USB)
//   setup()     the backup file first, then each write read back and compared
//   restore()   a backup file written back: every menu item and operating setting that differs, each read back
//
// Never written by the set-up or a restore: the frequency (FA, FB), the memory channels, the CAT rate (05-06:
// the link would be lost mid-way), the version items (18-xx) and RESET (17-01). The set-up writes the
// transmit power (PC) only when asked (--ft891-power W). Nothing here keys the radio: no TX1 or MX1 is ever
// sent; the TX state is read first, and a radio that is transmitting is left alone.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../util/serial_safe.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace radio {
namespace ft891 {

// ---- finding the radios ---------------------------------------------------------------------------
struct Radio {
	std::string cat_port;    // /dev/serial/by-id/...CP2105...-if00-port0 (the Enhanced port: CAT)
	std::string cat_dev;     // /dev/ttyUSBn
	std::string std_port;    // /dev/serial/by-id/...CP2105...-if01-port0 (the Standard port: RTS/DTR keying)
	std::string serial;      // the CP2105's USB serial number ("00BF7F7C"): names the radio in backups
};
struct Digirig {
	std::string port;        // /dev/serial/by-id/...CP2102N...-if00-port0 (RTS = PTT)
	std::string dev;
	std::string serial;      // the CP2102N's USB serial number
	std::string card;        // the C-Media card's ALSA id ("Device")
	std::string alsa;        // plughw:CARD=<card>
};

// Every CP2105 (a possible FT-891) and every Digirig on this computer. root: a prefix for /dev and /sys (tests).
std::vector<Radio> find(const std::string &root = "");
std::vector<Digirig> find_digirigs(const std::string &root = "");

// ---- CAT -------------------------------------------------------------------------------------------
class Cat {
public:
	explicit Cat(util::SafePort &p) : port_(p) {}
	double wait_s = 0.4;      // per try
	int tries = 3;
	// A query ("MD0", no ';'): the radio's answer without the ';'. False: no answer, or "?;".
	bool query(const std::string &cmd, std::string &answer);
	// A query whose answer starts with the command: the rest (the value). "EX0801" -> "1".
	bool value(const std::string &cmd, std::string &v);
	// A setting ("MD0C", no ';'): sent, not answered (false: the radio said "?;" or the write failed).
	bool send(const std::string &cmd);

private:
	util::SafePort &port_;
	std::string buf_;
	void drain();
	bool next(std::string &frame, double end);
};

// The FT-891's CAT RATE choices (menu 05-06), the factory value first.
inline const std::vector<int> &rates() { static const std::vector<int> r = {4800, 9600, 19200, 38400}; return r; }

struct Probe {
	bool answered = false;
	int baud = 0;
	std::string id;           // "0650"
	std::string how, note;
};
// Open the CAT port (lines low, B0) and find the rate at which it answers ID0650. The port stays open at B0.
bool probe(util::SafePort &p, const std::string &path, Probe &pr, const std::function<void(const std::string &)> &say = nullptr);

// ---- the items -------------------------------------------------------------------------------------
enum class Ptt { DIGIRIG, USB };   // SSB PTT SELECT: DAKY (the rear DATA jack's PTT pin: the Digirig) or RTS (the radio's Standard USB port)

struct Item {
	std::string key;          // in the backup file: "menu.0801", "mode", ...
	std::string name;         // as the radio's menu or manual calls it
	std::string cmd;          // read: cmd + ';', answer cmd + value; write: cmd + value + ';'
	bool writable = true;     // false: recorded only, never written (frequency, memories, versions, CAT rate)
	std::string signum;       // what the set-up writes ("" = left as it is)
};

// Every item, in the order a set-up or restore writes them: SSB PTT SELECT first (what keys the radio), the
// menu items (SSB BFO before the mode), the mode, the width (after the mode), the rest, and the power last.
const std::vector<Item> &items();
const Item *item(const std::string &key);
// What a set-up writes to an item for this keying ("" = not written).
std::string wanted(const Item &it, Ptt ptt, int power_w);
// The value shown to a person ("1" -> "OTHERS" for DATA MODE, ...); the raw value when there is no name for it.
std::string shown(const Item &it, const std::string &v);

struct Row {
	const Item *it = nullptr;
	bool read = false;        // the radio answered (an empty memory channel answers "?;": read = false, empty = true)
	bool empty = false;
	std::string now, want, now_s, new_s;
	bool change = false;
};

struct Plan {
	Radio radio;
	Probe probe;
	Ptt ptt = Ptt::DIGIRIG;
	int power_w = 0;          // --ft891-power W (0: the power is left as it is)
	std::vector<Row> rows;
	bool tx = false, tx_read = false;
	int changes() const { int n = 0; for (const auto &r : rows) n += r.change; return n; }
	const Row *row(const std::string &key) const { for (const auto &r : rows) if (key == r.it->key) return &r; return nullptr; }
};

using Say = std::function<void(const std::string &stage, const std::string &text, int ok)>;   // ok: 1 good, 0 bad, -1 information

void read_all(Cat &c, Plan &p, const std::function<void(int, int)> &progress = nullptr);

// ---- the backup file -------------------------------------------------------------------------------
std::string backup_path(const std::string &dir, const std::string &serial);
std::string write_backup(const Plan &p, const std::string &path, const std::string &why);
struct Backup {
	std::string serial, port, id;
	int baud = 0;
	std::vector<std::pair<std::string, std::string>> values;   // writable items only, in the file's order
	std::vector<std::string> warnings;
};
bool read_backup(const std::string &path, Backup &b, std::string &err);
std::vector<std::string> backups();

// ---- writing --------------------------------------------------------------------------------------
struct Result {
	bool ok = false;
	int written = 0, verified = 0, failed = 0;
	std::string backup, error;
};
// One item: written, then read back and compared (one more try on a mismatch).
bool put(Cat &c, const Item &it, const std::string &v, std::string &why);

bool examine(util::SafePort &p, const Radio &r, Plan &plan, std::string &err, const Say &say);
Result setup(util::SafePort &p, Plan &plan, const Say &say);
Result restore(util::SafePort &p, Plan &plan, const Backup &b, const Say &say);

// What Signum's settings for this radio get (radio-ft891.conf).
std::vector<std::pair<std::string, std::string>> signum_settings(const Radio &r, const Digirig *d, Ptt ptt);

std::string warning_text(const Plan &p, const std::string &backup_dir);

}  // namespace ft891
}  // namespace radio
