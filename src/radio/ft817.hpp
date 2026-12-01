// ft817.hpp: set-up of a Yaesu FT-817 / FT-817ND / FT-818 for Signum, with CAT, audio and RTS keying all
// through a Digirig on the radio's rear ACC jack (docs/md/radio-ft817.md). DOCUMENTED CAT ONLY.
//
// The FT-817 has no USB of its own: its CAT is the Digirig's serial port (TXD/RXD), its PTT is that same
// port's RTS line, and its audio is the Digirig's C-Media sound card. So "the radio" IS the Digirig here
// (unlike the FT-891, which has its own CP2105). The set-up talks the 5-byte Yaesu CAT (4 parameter bytes
// + 1 opcode, 8N2) with RTS/DTR held LOW the whole time -- RTS is the PTT, so reading settings must never
// key the radio. The FT-817's menu settings are NOT reachable over documented CAT; the set-up reads the
// frequency and mode (the CAT-visible state), sets the operating mode to DIG, and the by-hand menu items
// (DIG MODE = USER-U, the data levels) are listed in docs/md/radio-ft817.md.
//
// Changing a USB serial port's baud rate raises RTS for ~20 ms (the kernel), which on this wiring keys the
// radio briefly. So the set-up tries CAT at the port's CURRENT rate first (no key-up) and only probes the
// four CAT rates if that fails, reporting that the radio keyed. Nothing here ever sends PTT (0x08/0x88).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include "ft891.hpp"                 // Digirig + find_digirigs(): the FT-817 is reached through the Digirig
#include "../util/serial_safe.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace radio {
namespace ft817 {

using Digirig = ft891::Digirig;
inline std::vector<Digirig> find_digirigs(const std::string &root = "") { return ft891::find_digirigs(root); }

// FT-817 mode codes. The SET byte (opcode 0x07) and the READ byte (opcode 0x03, & 0x7F) share codes for
// LSB..PKT; FM-narrow is set with 0x88, and WFM (0x06) is read-only (it cannot be set).
enum Mode : uint8_t { LSB = 0x00, USB = 0x01, CW = 0x02, CWR = 0x03, AM = 0x04, WFM = 0x06, FM = 0x08, FMN = 0x88, DIG = 0x0A, PKT = 0x0C };
const char *mode_name(uint8_t read_byte);     // a read byte (mode in & 0x7F, 0x80 = narrow)
bool valid_mode(uint8_t read_byte);           // the mode part is one Signum knows (used to validate a CAT answer)
uint8_t set_byte_for(uint8_t read_byte);      // the SET byte that reproduces a read byte (handles FM-narrow)

// ---- the 5-byte CAT -------------------------------------------------------------------------------------
class Cat {
public:
	explicit Cat(util::SafePort &p) : port_(p) {}
	double wait_s = 0.4;
	bool read_freq_mode(uint32_t &hz, uint8_t &mode_byte);   // 0x03 -> 4 BCD (x10 Hz) + mode byte
	bool read_tx_status(uint8_t &st);                        // 0xF7 -> 1 byte (0xFF = receive)
	bool transmitting(bool &tx);                             // a good read: tx = (st != 0xFF)
	bool set_mode(uint8_t set_byte);                         // 0x07 (writes 5 bytes, reads the ACK byte)

private:
	util::SafePort &port_;
	void drain();
	bool write5(uint8_t p1, uint8_t p2, uint8_t p3, uint8_t p4, uint8_t op);
	bool read_n(uint8_t *out, size_t n, double end);
};

// ---- probing the CAT rate ------------------------------------------------------------------------------
const std::vector<int> &rates();              // {38400, 9600, 19200, 4800}: common first

struct Probe {
	bool answered = false;
	bool keyed = false;        // a rate had to be set, which raised RTS for an instant (the radio keyed)
	int baud = 0;              // 0 = the port's current rate answered; else the rate found
	uint32_t hz = 0;
	uint8_t mode_byte = 0;
	std::string note;
};
// The port must be open (8N2, at B0). Tries the current rate, then each of rates(). Leaves the port at B0.
bool probe(util::SafePort &p, Probe &pr, const std::function<void(const std::string &)> &say = nullptr);

// ---- the backup file (frequency + mode: the state CAT can read) ----------------------------------------
std::string backup_path(const std::string &dir, const std::string &serial);
std::string write_backup(const Digirig &d, const Probe &pr, const std::string &path, const std::string &why);
struct Backup {
	std::string serial;
	uint32_t hz = 0;
	uint8_t mode_byte = 0;
	bool have_mode = false;
	std::vector<std::string> warnings;
};
bool read_backup(const std::string &path, Backup &b, std::string &err);
std::vector<std::string> backups();

// ---- the plan and the actions --------------------------------------------------------------------------
using Say = std::function<void(const std::string &stage, const std::string &text, int ok)>;   // ok: 1 good, 0 bad, -1 info

struct Plan {
	Digirig dig;
	Probe probe;
	uint8_t want_mode = DIG;   // the set-up sets the operating mode to DIG
	bool tx = false, tx_read = false;
	int cat_baud = 0;          // the radio's CAT rate as a number (for the own-rigctld line), resolved by configure()
};

struct Result {
	bool ok = false;
	bool keyed = false;
	std::string backup, error;
};

// Open the Digirig port (8N2), probe CAT, read the TX status (the keyed guard) and freq+mode. false: no radio.
bool examine(util::SafePort &p, const Digirig &d, Plan &plan, std::string &err, const Say &say);
// Write a backup first, then set the operating mode to DIG and read it back to confirm. Never transmits.
Result configure(util::SafePort &p, Plan &plan, const std::string &backup_dir, const Say &say);
// Put a backup's mode back on the radio (its frequency is shown, not changed). Never transmits.
Result restore(util::SafePort &p, Plan &plan, const Backup &b, const Say &say);

// The radio's CAT rate as a number. If the probe already found it (set a rate), that; otherwise the port's
// current rate is identified by trying each known rate (a few brief key-ups). Leaves the port at B0.
int resolve_cat_baud(util::SafePort &p, const Probe &pr);

// Signum's settings for this radio (radio-ft817.conf): alsa = the Digirig's card, ptt = rts:<the port> (keying is
// always the Digirig's RTS). With cat and a CAT rate, Signum also runs its own rigctld for the frequency (Pat's
// QSY and the panel): own-rigctld = 1020:<port>:<baud>:... and rig-freq = 127.0.0.1:4532.
std::vector<std::pair<std::string, std::string>> signum_settings(const Digirig &d, int cat_baud = 0, bool cat = false);

}  // namespace ft817
}  // namespace radio
