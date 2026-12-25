// serial_port.cpp: a real serial port, POSIX (termios) or Windows (Win32 comm API) (serial_port.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "serial_port.hpp"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace signum::serial {

static std::string lower(std::string s) { for (char &c : s) c = char(std::tolower((unsigned char)c)); return s; }

static const int kBauds[] = {300, 600, 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600};

bool standard_baud(int b)
{
	for (int x : kBauds) if (x == b) return true;
	return false;
}

std::string Settings::frame() const { return std::to_string(data_bits) + parity + std::to_string(stop_bits); }

std::string Settings::str() const
{
	return port + "," + std::to_string(baud) + "," + frame() + "," + (flow == RTSCTS ? "rtscts" : flow == XONXOFF ? "xonxoff" : "none") +
	       ",dtr=" + (dtr ? "on" : "off") + (flow == RTSCTS ? "" : std::string(",rts=") + (rts ? "on" : "off"));
}

std::string parse(const std::string &spec0, Settings &s, std::vector<std::string> *rest)
{
	std::string spec = spec0;
	if (lower(spec.substr(0, 4)) == "scs:") spec.erase(0, 4);
	std::vector<std::string> w;
	size_t i = 0;
	while (i <= spec.size()) {
		size_t j = spec.find(',', i);
		if (j == std::string::npos) j = spec.size();
		w.push_back(spec.substr(i, j - i));
		i = j + 1;
	}
	if (w.empty() || w[0].empty()) return "the serial port is missing (e.g. /dev/ttyUSB0 or COM3)";
	s.port = w[0];
	for (char c : s.port)
		if ((unsigned char)c < 0x20) return "the serial port name has a control character in it";
	bool have_baud = false, have_frame = false, have_flow = false;
	for (size_t k = 1; k < w.size(); k++) {
		const std::string &x = w[k];
		const std::string lx = lower(x);
		if (x.empty()) return "an empty setting (two commas) in " + spec0;
		if (x.find_first_not_of("0123456789") == std::string::npos) {
			if (have_baud) return "two speeds given (" + x + ")";
			const long b = std::atol(x.c_str());
			if (!standard_baud(int(b)) || x.size() > 7)
				return "speed " + x + " is not a standard rate (300 600 1200 2400 4800 9600 19200 38400 57600 115200 230400 460800 921600)";
			s.baud = int(b);
			have_baud = true;
		} else if (x.size() == 3 && x[0] >= '5' && x[0] <= '8' && std::strchr("NEOMSneoms", x[1]) && (x[2] == '1' || x[2] == '2')) {
			if (have_frame) return "two frame settings given (" + x + ")";
			s.data_bits = x[0] - '0';
			s.parity = char(std::toupper((unsigned char)x[1]));
			s.stop_bits = x[2] - '0';
			have_frame = true;
		} else if (lx == "none" || lx == "rtscts" || lx == "xonxoff") {
			if (have_flow) return "two flow-control settings given (" + x + ")";
			s.flow = lx == "rtscts" ? Settings::RTSCTS : lx == "xonxoff" ? Settings::XONXOFF : Settings::NONE;
			have_flow = true;
		} else if (lx.compare(0, 4, "dtr=") == 0 || lx.compare(0, 4, "rts=") == 0) {
			const std::string v = lx.substr(4);
			if (v != "on" && v != "off") return x + ": on or off";
			if (lx[0] == 'd') s.dtr = v == "on";
			else { s.rts = v == "on"; s.rts_given = true; }
		} else if (rest && x.find('=') != std::string::npos) {
			rest->push_back(x);
		} else {
			return "unknown serial setting \"" + x + "\" (a speed such as 115200, a frame such as 8N1, none|rtscts|xonxoff, dtr=on|off, rts=on|off)";
		}
	}
	if (s.flow == Settings::RTSCTS && s.rts_given) return "rts= cannot be set with rtscts (hardware flow control drives RTS itself)";
	return "";
}

#ifdef _WIN32
// ---- Windows ---------------------------------------------------------------------------------------------------
static std::string win_name(const std::string &p)
{
	if (p.compare(0, 4, "\\\\.\\") == 0 || p.compare(0, 4, "//./") == 0) return p;
	return "\\\\.\\" + p;   // COM1..COM9 open without it, COM10 and above only with it: always add it
}

static std::string win_err(DWORD e)
{
	char b[256] = "";
	const DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, b, sizeof b, nullptr);
	std::string s(b, n);
	while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '.')) s.pop_back();
	return s.empty() ? "error " + std::to_string(unsigned(e)) : s;
}

bool same_device(const std::string &a, const std::string &b) { return lower(win_name(a)) == lower(win_name(b)); }

std::string Port::open(const Settings &s)
{
	close();
	const std::string name = win_name(s.port);
	HANDLE h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
	if (h == INVALID_HANDLE_VALUE) {
		const DWORD e = GetLastError();
		return err_ = s.port + ": " + (e == ERROR_ACCESS_DENIED ? std::string("in use by another program (or no permission)") : win_err(e));
	}
	DCB d;
	std::memset(&d, 0, sizeof d);
	d.DCBlength = sizeof d;
	if (!GetCommState(h, &d)) { const DWORD e = GetLastError(); CloseHandle(h); return err_ = s.port + ": not a serial port (" + win_err(e) + ")"; }
	d.BaudRate = DWORD(s.baud);
	d.ByteSize = BYTE(s.data_bits);
	d.Parity = BYTE(s.parity == 'E' ? EVENPARITY : s.parity == 'O' ? ODDPARITY : s.parity == 'M' ? MARKPARITY : s.parity == 'S' ? SPACEPARITY : NOPARITY);
	d.StopBits = BYTE(s.stop_bits == 2 ? TWOSTOPBITS : ONESTOPBIT);
	d.fBinary = TRUE;
	d.fParity = s.parity != 'N';
	d.fOutxCtsFlow = s.flow == Settings::RTSCTS;
	d.fOutxDsrFlow = FALSE;
	d.fDsrSensitivity = FALSE;
	d.fDtrControl = s.dtr ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
	d.fRtsControl = s.flow == Settings::RTSCTS ? RTS_CONTROL_HANDSHAKE : s.rts ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
	d.fOutX = d.fInX = s.flow == Settings::XONXOFF;
	d.fTXContinueOnXoff = TRUE;
	d.XonChar = 0x11;
	d.XoffChar = 0x13;
	d.XonLim = 512;
	d.XoffLim = 512;
	d.fErrorChar = FALSE;
	d.fNull = FALSE;
	d.fAbortOnError = FALSE;
	if (!SetCommState(h, &d)) { const DWORD e = GetLastError(); CloseHandle(h); return err_ = s.port + ": the settings " + s.str() + " were refused (" + win_err(e) + ")"; }
	SetupComm(h, 65536, 65536);
	COMMTIMEOUTS t;
	std::memset(&t, 0, sizeof t);
	t.ReadIntervalTimeout = MAXDWORD;    // with both read totals 0: a read returns at once with what is there
	t.ReadTotalTimeoutMultiplier = 0;
	t.ReadTotalTimeoutConstant = 0;
	t.WriteTotalTimeoutMultiplier = 0;
	t.WriteTotalTimeoutConstant = 20;    // a write held by flow control gives up after 20 ms, taking what it could
	if (!SetCommTimeouts(h, &t)) { const DWORD e = GetLastError(); CloseHandle(h); return err_ = s.port + ": " + win_err(e); }
	PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT);
	h_ = h;
	pty_ = false;
	err_.clear();
	return "";
}

void Port::close()
{
	if (h_) CloseHandle(static_cast<HANDLE>(h_));
	h_ = nullptr;
}

bool Port::is_open() const { return h_ != nullptr; }

long Port::read(char *buf, size_t n)
{
	if (!h_) return -1;
	DWORD got = 0;
	if (!ReadFile(static_cast<HANDLE>(h_), buf, DWORD(n), &got, nullptr)) {
		DWORD errs = 0;
		COMSTAT cs;
		if (ClearCommError(static_cast<HANDLE>(h_), &errs, &cs)) return 0;   // a line error (framing, overrun): the bytes are lost, the port is fine
		err_ = win_err(GetLastError());
		return -1;
	}
	return long(got);
}

long Port::write(const char *p, size_t n)
{
	if (!h_) return -1;
	DWORD put = 0;
	if (!WriteFile(static_cast<HANDLE>(h_), p, DWORD(n), &put, nullptr)) {
		const DWORD e = GetLastError();
		if (e == ERROR_TIMEOUT || e == ERROR_SEM_TIMEOUT) return long(put);
		err_ = win_err(e);
		return -1;
	}
	return long(put);
}

#else
// ---- POSIX -----------------------------------------------------------------------------------------------------
static speed_t speed_of(int b)
{
	switch (b) {
	case 300: return B300;
	case 600: return B600;
	case 1200: return B1200;
	case 2400: return B2400;
	case 4800: return B4800;
	case 9600: return B9600;
	case 19200: return B19200;
	case 38400: return B38400;
	case 57600: return B57600;
	case 115200: return B115200;
#ifdef B230400
	case 230400: return B230400;
#endif
#ifdef B460800
	case 460800: return B460800;
#endif
#ifdef B921600
	case 921600: return B921600;
#endif
	default: return B0;
	}
}

bool same_device(const std::string &a, const std::string &b)
{
	if (a == b) return true;
	char ra[PATH_MAX], rb[PATH_MAX];
	return ::realpath(a.c_str(), ra) && ::realpath(b.c_str(), rb) && std::strcmp(ra, rb) == 0;
}

std::string Port::open(const Settings &s)
{
	close();
	const speed_t sp = speed_of(s.baud);
	if (sp == B0) return err_ = s.port + ": speed " + std::to_string(s.baud) + " is not available on this system";
	const int fd = ::open(s.port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		const int e = errno;
		return err_ = s.port + ": " + std::strerror(e) + (e == EACCES ? " (add this user to the dialout group: sudo usermod -aG dialout $USER, then log in again)" : "");
	}
	if (!::isatty(fd)) { ::close(fd); return err_ = s.port + ": not a serial port (a terminal device is needed)"; }
	// one program per port: a second Signum, Pat, or a terminal program opening it too would corrupt both
	if (::ioctl(fd, TIOCEXCL) != 0 && errno != ENOTTY && errno != EINVAL) { const int e = errno; ::close(fd); return err_ = s.port + ": " + std::strerror(e); }
	termios t;
	if (::tcgetattr(fd, &t) != 0) { const int e = errno; ::close(fd); return err_ = s.port + ": " + std::strerror(e); }
	::cfmakeraw(&t);
	t.c_cflag &= ~tcflag_t(CSIZE | PARENB | PARODD | CSTOPB);
#ifdef CRTSCTS
	t.c_cflag &= ~tcflag_t(CRTSCTS);
#endif
#ifdef CMSPAR
	t.c_cflag &= ~tcflag_t(CMSPAR);
#endif
	t.c_cflag |= CLOCAL | CREAD;
	t.c_cflag |= s.data_bits == 5 ? CS5 : s.data_bits == 6 ? CS6 : s.data_bits == 7 ? CS7 : CS8;
	if (s.parity == 'E') t.c_cflag |= PARENB;
	else if (s.parity == 'O') t.c_cflag |= PARENB | PARODD;
	else if (s.parity == 'M' || s.parity == 'S') {
#ifdef CMSPAR
		t.c_cflag |= PARENB | CMSPAR | (s.parity == 'M' ? PARODD : 0);
#else
		::close(fd);
		return err_ = s.port + ": mark and space parity are not available on this system";
#endif
	}
	if (s.parity != 'N') t.c_iflag |= INPCK;   // check parity (a bad byte reads as NUL: the host mode's CRC catches it)
	if (s.stop_bits == 2) t.c_cflag |= CSTOPB;
	if (s.flow == Settings::RTSCTS) {
#ifdef CRTSCTS
		t.c_cflag |= CRTSCTS;
#else
		::close(fd);
		return err_ = s.port + ": hardware flow control is not available on this system";
#endif
	}
	t.c_iflag &= ~tcflag_t(IXON | IXOFF | IXANY);
	if (s.flow == Settings::XONXOFF) t.c_iflag |= IXON | IXOFF;
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;
	::cfsetispeed(&t, sp);
	::cfsetospeed(&t, sp);
	if (::tcsetattr(fd, TCSANOW, &t) != 0) { const int e = errno; ::close(fd); return err_ = s.port + ": the settings " + s.str() + " were refused (" + std::strerror(e) + ")"; }
	termios back;
	if (::tcgetattr(fd, &back) == 0 && (::cfgetospeed(&back) != sp || (back.c_cflag & CSIZE) != (t.c_cflag & CSIZE))) {
		::close(fd);
		return err_ = s.port + ": the driver did not take " + s.str() + " (speed or data bits)";
	}
	// the modem lines: DTR (and RTS without hardware flow control) as asked. A pseudo-terminal (tests) has none.
	int bits = TIOCM_DTR;
	pty_ = false;
	if (::ioctl(fd, s.dtr ? TIOCMBIS : TIOCMBIC, &bits) != 0) pty_ = errno == ENOTTY || errno == EINVAL;
	if (s.flow != Settings::RTSCTS) { bits = TIOCM_RTS; (void)::ioctl(fd, s.rts ? TIOCMBIS : TIOCMBIC, &bits); }
	::tcflush(fd, TCIOFLUSH);
	fd_ = fd;
	err_.clear();
	return "";
}

void Port::close()
{
	if (fd_ >= 0) ::close(fd_);
	fd_ = -1;
}

bool Port::is_open() const { return fd_ >= 0; }

long Port::read(char *buf, size_t n)
{
	if (fd_ < 0) return -1;
	const ssize_t r = ::read(fd_, buf, n);
	if (r > 0) return long(r);
	if (r == 0) return 0;   // (VMIN 0: nothing there; a pty whose other end closed reads EIO below)
	if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
	err_ = std::strerror(errno);
	return -1;
}

long Port::write(const char *p, size_t n)
{
	if (fd_ < 0) return -1;
	const ssize_t r = ::write(fd_, p, n);
	if (r >= 0) return long(r);
	if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
	err_ = std::strerror(errno);
	return -1;
}
#endif

}  // namespace signum::serial
