// serial_port.hpp: one real serial port (an RS-232 or USB serial adapter: /dev/ttyUSB0, /dev/serial/by-id/..., COM3,
// \\.\COM10), opened with the settings it is given and read and written without blocking. Used by the external SCS
// modem transport (scs_modem.hpp); docs/md/transports.md "An external SCS modem (PACTOR)".
//
//   POSIX (Linux, the BSDs, macOS): termios, in serial_port.cpp; Windows: CreateFile + DCB + COMMTIMEOUTS, the same file
//   under _WIN32. Nothing else in Signum touches a serial port through this.
//
// The settings string (the part of --scs-modem before the modem's own words):
//   [scs:]PORT[,SPEED][,FRAME][,FLOW][,dtr=on|off][,rts=on|off]
//     SPEED  one of 300 600 1200 2400 4800 9600 19200 38400 57600 115200 230400 460800 921600 (default 115200)
//     FRAME  data bits 5-8, parity N E O M S (none, even, odd, mark, space), stop bits 1 or 2: 8N1 (default), 7E1, 8N2 ...
//     FLOW   none (default), rtscts (hardware), xonxoff (software)
//     dtr, rts  the line's state after opening (default on; rts= is refused with rtscts, which drives RTS itself)
// Words may come in any order after PORT; a word this parser does not know is handed back (the caller's own settings).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace signum::serial {

struct Settings {
	enum Flow { NONE, RTSCTS, XONXOFF };
	std::string port;                    // as given (a device path, COM3, \\.\COM10)
	int baud = 115200;
	int data_bits = 8;                   // 5-8
	char parity = 'N';                   // N E O M S
	int stop_bits = 1;                   // 1 or 2
	Flow flow = NONE;
	bool dtr = true, rts = true;
	bool rts_given = false;
	std::string str() const;             // the canonical string: "/dev/ttyUSB0,115200,8N1,none,dtr=on,rts=on"
	std::string frame() const;           // "8N1"
};

bool standard_baud(int b);
// "" or what is wrong. rest: the words that are not the port's (key=value settings of the caller), in order.
std::string parse(const std::string &spec, Settings &s, std::vector<std::string> *rest = nullptr);
// Whether two port names are the same device (symbolic links followed on POSIX; COM3 = \\.\COM3 on Windows).
bool same_device(const std::string &a, const std::string &b);

class Port {
public:
	Port() = default;
	Port(const Port &) = delete;
	Port &operator=(const Port &) = delete;
	~Port() { close(); }
	// "" or why the port could not be opened with these settings (nothing is left open then).
	std::string open(const Settings &s);
	void close();
	bool is_open() const;
	// Without blocking: the bytes read (0: none waiting), or -1 on an error (the port is gone: err()).
	long read(char *buf, size_t n);
	// Without blocking (a few ms at most on Windows): the bytes taken (perhaps fewer than n), or -1 on an error.
	long write(const char *p, size_t n);
	const std::string &err() const { return err_; }
	bool is_tty_pty() const { return pty_; }   // a pseudo-terminal (tests): its modem lines are not real

private:
#ifdef _WIN32
	void *h_ = nullptr;                  // HANDLE (INVALID_HANDLE_VALUE kept as nullptr)
#else
	int fd_ = -1;
#endif
	bool pty_ = false;
	std::string err_;
};

}  // namespace signum::serial
