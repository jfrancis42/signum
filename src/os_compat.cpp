// os_compat.cpp: the operating-system layer (src/os_compat.hpp). The POSIX half is the code that used to sit in the
// logic files, moved here as it was; the Windows half is Winsock and the Win32 calls.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "os_compat.hpp"

#include <algorithm>
#include <csignal>
#include <chrono>
#include <cstring>
#include <ctime>

#ifndef _WIN32
#include <dirent.h>
#include <fnmatch.h>
#include <ifaddrs.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/statvfs.h>
#include <sys/wait.h>
extern char **environ;
#else
#include <bcrypt.h>
#include <iphlpapi.h>
#include <map>
#include <mutex>
#include <set>
#endif

namespace os {

#ifndef _WIN32
std::string fold_case(const std::string &s)
{
	std::string o = s;
	for (char &c : o) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
	return o;
}
#endif

// shell-style matching (what fnmatch(3) does with flags 0)
static bool glob_at(const char *p, const char *s)
{
	for (; *p; p++, s++) {
		if (*p == '*') {
			while (p[1] == '*') p++;
			if (!p[1]) return true;
			for (const char *t = s;; t++) { if (glob_at(p + 1, t)) return true; if (!*t) return false; }
		}
		if (!*s) return false;
		if (*p == '?') continue;
		if (*p == '[') {
			const char *q = p + 1;
			bool neg = false, ok = false;
			if (*q == '!' || *q == '^') { neg = true; q++; }
			bool first = true;
			while (*q && (*q != ']' || first)) {
				first = false;
				char lo = *q;
				if (lo == '\\' && q[1]) lo = *++q;
				if (q[1] == '-' && q[2] && q[2] != ']') {
					char hi = q[2];
					if ((unsigned char)*s >= (unsigned char)lo && (unsigned char)*s <= (unsigned char)hi) ok = true;
					q += 3;
				} else { if (*s == lo) ok = true; q++; }
			}
			if (!*q) { if (*s != '[') return false; continue; }   // no closing bracket: a plain '['
			if (ok == neg) return false;
			p = q;
			continue;
		}
		if (*p == '\\' && p[1]) p++;
		if (*p != *s) return false;
	}
	return !*s;
}
bool glob_match(const std::string &pattern, const std::string &name) { return glob_at(pattern.c_str(), name.c_str()); }

// =====================================================================================================================
#ifndef _WIN32
// ---------------------------------------------------------------------------------------------------- POSIX

int run_process(const std::vector<std::string> &argv, std::string &out, std::string &err, double timeout_s, bool merge_err, size_t max_out)
{
	out.clear();
	err.clear();
	if (argv.empty()) return -1;
	int po[2], pe[2] = {-1, -1};
	if (::pipe2(po, O_CLOEXEC) != 0) return -1;
	if (!merge_err && ::pipe2(pe, O_CLOEXEC) != 0) { ::close(po[0]); ::close(po[1]); return -1; }
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&fa, po[1], 1);
	posix_spawn_file_actions_adddup2(&fa, merge_err ? po[1] : pe[1], 2);
	std::vector<char *> av;
	for (const std::string &a : argv) av.push_back(const_cast<char *>(a.c_str()));
	av.push_back(nullptr);
	pid_t pid = -1;
	const int rc = posix_spawnp(&pid, av[0], &fa, nullptr, av.data(), environ);
	posix_spawn_file_actions_destroy(&fa);
	::close(po[1]);
	if (!merge_err) ::close(pe[1]);
	if (rc != 0) { ::close(po[0]); if (!merge_err) ::close(pe[0]); err = std::string("cannot run ") + argv[0] + ": " + std::strerror(rc); return -1; }
	const auto t0 = std::chrono::steady_clock::now();
	bool killed = false;
	pollfd fds[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
	int open_ = merge_err ? 1 : 2;
	while (open_ > 0) {
		const double left = timeout_s - std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		if (left <= 0) { ::kill(pid, SIGKILL); killed = true; break; }
		const int n = ::poll(fds, 2, int(std::min(left, 1.0) * 1000) + 1);
		if (n < 0 && errno != EINTR) break;
		for (int k = 0; k < 2; k++) {
			if (fds[k].fd < 0 || !(fds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
			char b[16384];
			const ssize_t r = ::read(fds[k].fd, b, sizeof b);
			if (r > 0) {
				std::string &dst = k ? err : out;
				if (dst.size() < max_out) dst.append(b, size_t(r));
				if (out.size() > max_out) { ::kill(pid, SIGKILL); killed = true; }
			} else if (r == 0 || errno != EINTR) { ::close(fds[k].fd); fds[k].fd = -1; open_--; }
		}
	}
	for (auto &f : fds) if (f.fd >= 0) ::close(f.fd);
	int st = 0;
	while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	if (killed) return -2;
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

bool spawn_detached(const std::vector<std::string> &argv)
{
	if (argv.empty()) return false;
	const pid_t p = ::fork();
	if (p < 0) return false;
	if (p == 0) {
		std::vector<char *> av;
		for (const auto &a : argv) av.push_back(const_cast<char *>(a.c_str()));
		av.push_back(nullptr);
		::execvp(av[0], av.data());
		std::_Exit(127);                                 // exec failed
	}
	return true;
}
void reap_children() { while (::waitpid(-1, nullptr, WNOHANG) > 0) {} }
int spawn_child(const std::vector<std::string> &argv)
{
	if (argv.empty()) return 0;
	const pid_t pid = ::fork();
	if (pid < 0) return 0;
	if (pid == 0) {
		::setpgid(0, 0);
#ifdef __linux__
		::prctl(PR_SET_PDEATHSIG, SIGTERM);          // dies with us (a crashed station leaves nothing holding the port)
#endif
		int dn = ::open("/dev/null", O_RDWR); if (dn >= 0) { ::dup2(dn, 0); ::dup2(dn, 1); ::dup2(dn, 2); }
		std::vector<char *> av; for (auto &s : argv) av.push_back(const_cast<char *>(s.c_str())); av.push_back(nullptr);
		::execvp(av[0], av.data());
		::_exit(127);
	}
	return int(pid);
}
bool child_exited(int h) { return h > 0 && ::waitpid(h, nullptr, WNOHANG) == h; }
void stop_child(int h)
{
	if (h <= 0) return;
	::kill(h, SIGTERM);
	for (int i = 0; i < 20 && ::waitpid(h, nullptr, WNOHANG) == 0; i++) ::usleep(50000);
	::kill(h, SIGKILL);
	for (int i = 0; i < 40 && ::waitpid(h, nullptr, WNOHANG) == 0; i++) ::usleep(50000);   // (reaped: no zombie)
}
bool fnmatch(const std::string &pattern, const std::string &name) { return ::fnmatch(pattern.c_str(), name.c_str(), 0) == 0; }
ssize_t pread(int fd, void *buf, size_t n, int64_t off) { return ::pread(fd, buf, n, off_t(off)); }
ssize_t pwrite(int fd, const void *buf, size_t n, int64_t off) { return ::pwrite(fd, buf, n, off_t(off)); }

void install_stop_signals(void (*handler)(int))
{
	for (int s : {SIGINT, SIGTERM, SIGHUP}) std::signal(s, handler);
	std::signal(SIGPIPE, SIG_IGN);
}
bool process_exists(long pid) { return !(::kill(pid_t(pid), 0) != 0 && errno == ESRCH); }

bool random_bytes(void *buf, size_t n)
{
	const int fd = ::open("/dev/urandom", O_RDONLY);
	if (fd < 0) return false;
	size_t got = 0;
	while (got < n) {
		const ssize_t k = ::read(fd, static_cast<char *>(buf) + got, n - got);
		if (k <= 0) { ::close(fd); return false; }
		got += size_t(k);
	}
	::close(fd);
	return true;
}

double free_bytes(const std::string &path)
{
	struct statvfs sv;
	if (::statvfs(path.c_str(), &sv) != 0) return -1;
	return double(sv.f_bavail) * double(sv.f_frsize);
}

std::vector<std::string> global_v6_addresses()
{
	std::vector<std::string> r;
	ifaddrs *ifa = nullptr;
	if (::getifaddrs(&ifa) != 0) return r;
	for (ifaddrs *i = ifa; i; i = i->ifa_next) {
		if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET6) continue;
		const in6_addr &a = reinterpret_cast<sockaddr_in6 *>(i->ifa_addr)->sin6_addr;
		if ((a.s6_addr[0] & 0xE0) != 0x20) continue;
		char b[INET6_ADDRSTRLEN];
		if (::inet_ntop(AF_INET6, &a, b, sizeof b) && std::find(r.begin(), r.end(), b) == r.end()) r.push_back(b);
	}
	::freeifaddrs(ifa);
	return r;
}

std::vector<std::string> local_addresses()
{
	std::vector<std::string> r;
	ifaddrs *ifa = nullptr;
	if (::getifaddrs(&ifa) != 0) return r;
	for (ifaddrs *i = ifa; i; i = i->ifa_next) {
		if (!i->ifa_addr) continue;
		char b[INET6_ADDRSTRLEN] = "";
		if (i->ifa_addr->sa_family == AF_INET) ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(i->ifa_addr)->sin_addr, b, sizeof b);
		else if (i->ifa_addr->sa_family == AF_INET6) ::inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6 *>(i->ifa_addr)->sin6_addr, b, sizeof b);
		if (b[0] && std::find(r.begin(), r.end(), b) == r.end()) r.push_back(b);
	}
	::freeifaddrs(ifa);
	return r;
}

std::string exe_path()
{
	char exe[4096];
	const ssize_t k = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
	return k > 0 ? std::string(exe, size_t(k)) : std::string();
}

void init_environment() {}
void line_buffered_stdout() { std::setvbuf(stdout, nullptr, _IOLBF, 0); }

bool lock_exclusive(int fd) { return ::flock(fd, LOCK_EX | LOCK_NB) == 0; }

FileStat stat_file(const std::string &path)
{
	FileStat f;
	struct stat st;
	if (::lstat(path.c_str(), &st) != 0) return f;
	f.exists = true;
	f.is_link = S_ISLNK(st.st_mode);
	f.is_dir = S_ISDIR(st.st_mode);
	f.is_file = S_ISREG(st.st_mode);
	f.size = int64_t(st.st_size);
	f.mtime_ns = int64_t(st.st_mtim.tv_sec) * 1000000000LL + int64_t(st.st_mtim.tv_nsec);
	return f;
}

bool list_dir(const std::string &path, std::vector<std::string> &names)
{
	DIR *d = ::opendir(path.c_str());
	if (!d) return false;
	for (dirent *e; (e = ::readdir(d));) {
		const std::string n = e->d_name;
		if (n != "." && n != "..") names.push_back(n);
	}
	::closedir(d);
	return true;
}

bool set_mtime(const std::string &path, int64_t mtime_ns)
{
	struct timespec ts[2];
	ts[0].tv_sec = ::time(nullptr); ts[0].tv_nsec = 0;
	ts[1].tv_sec = time_t(mtime_ns / 1000000000LL); ts[1].tv_nsec = long(mtime_ns % 1000000000LL);
	return ::utimensat(AT_FDCWD, path.c_str(), ts, 0) == 0;
}

bool replace_file(const std::string &src, const std::string &dst, bool *busy)
{
	if (busy) *busy = false;
	return std::rename(src.c_str(), dst.c_str()) == 0;
}
bool remove_file(const std::string &path, bool *busy)
{
	if (busy) *busy = false;
	return ::unlink(path.c_str()) == 0;
}
bool make_dir(const std::string &path) { return ::mkdir(path.c_str(), 0755) == 0 || errno == EEXIST; }
bool remove_dir(const std::string &path) { return ::rmdir(path.c_str()) == 0; }
bool path_exists(const std::string &path) { return ::access(path.c_str(), F_OK) == 0; }
std::FILE *fopen_utf8(const std::string &path, const char *mode) { return std::fopen(path.c_str(), mode); }

// =====================================================================================================================
#else
// ---------------------------------------------------------------------------------------------------- Windows

namespace {

std::wstring widen(const std::string &s)
{
	if (s.empty()) return std::wstring();
	int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
	if (n <= 0) {   // not UTF-8 (a name in the ANSI code page): take it as that
		n = ::MultiByteToWideChar(CP_ACP, 0, s.data(), int(s.size()), nullptr, 0);
		std::wstring w(size_t(n), L'\0');
		if (n > 0) ::MultiByteToWideChar(CP_ACP, 0, s.data(), int(s.size()), &w[0], n);
		return w;
	}
	std::wstring w(size_t(n), L'\0');
	::MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
	return w;
}
std::string narrow(const std::wstring &w)
{
	if (w.empty()) return std::string();
	const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
	std::string s(size_t(n), '\0');
	if (n > 0) ::WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &s[0], n, nullptr, nullptr);
	return s;
}

std::wstring command_line(const std::vector<std::string> &argv)
{
	// each argument quoted the way CommandLineToArgvW reads it back
	std::wstring cl;
	for (const std::string &a : argv) {
		if (!cl.empty()) cl += L' ';
		const std::wstring w = widen(a);
		if (!w.empty() && w.find_first_of(L" \t\"") == std::wstring::npos) { cl += w; continue; }
		cl += L'"';
		size_t bs = 0;
		for (wchar_t c : w) {
			if (c == L'\\') { bs++; continue; }
			if (c == L'"') { cl.append(bs * 2 + 1, L'\\'); cl += L'"'; }
			else { cl.append(bs, L'\\'); cl += c; }
			bs = 0;
		}
		cl.append(bs * 2, L'\\');
		cl += L'"';
	}
	return cl;
}

// WSAStartup once, before main (a static object of this file), WSACleanup at exit
struct WsaInit {
	WsaInit() { WSADATA d; ::WSAStartup(MAKEWORD(2, 2), &d); }
	~WsaInit() { ::WSACleanup(); }
} wsa_init;

int map_wsa_error(int e)
{
	switch (e) {
	case WSAEWOULDBLOCK: return EAGAIN;
	case WSAEINPROGRESS: return EINPROGRESS;
	case WSAEALREADY: return EALREADY;
	case WSAEINTR: return EINTR;
	case WSAECONNRESET: return ECONNRESET;
	case WSAECONNABORTED: return ECONNABORTED;
	case WSAECONNREFUSED: return ECONNREFUSED;
	case WSAETIMEDOUT: return ETIMEDOUT;
	case WSAEHOSTUNREACH: return EHOSTUNREACH;
	case WSAENETUNREACH: return ENETUNREACH;
	case WSAENETDOWN: return ENETDOWN;
	case WSAEADDRINUSE: return EADDRINUSE;
	case WSAEADDRNOTAVAIL: return EADDRNOTAVAIL;
	case WSAENOTCONN: return ENOTCONN;
	case WSAEISCONN: return EISCONN;
	case WSAEINVAL: return EINVAL;
	case WSAEACCES: return EACCES;
	case WSAEMSGSIZE: return EMSGSIZE;
	case WSAENOBUFS: return ENOBUFS;
	case WSAESHUTDOWN: return EPIPE;
	case WSAEAFNOSUPPORT: return EAFNOSUPPORT;
	case WSAENOTSOCK: return ENOTSOCK;
	case WSAEBADF: return EBADF;
	default: return EIO;
	}
}
int fail() { errno = map_wsa_error(::WSAGetLastError()); return -1; }

inline bool is_sock(int fd) { return fd >= 0 && (fd & SOCK_TAG) != 0; }
inline SOCKET raw(int fd) { return SOCKET(fd & ~SOCK_TAG); }
inline int tag(SOCKET s) { return int(s) | SOCK_TAG; }

}  // namespace

int socket(int domain, int type, int protocol)
{
	const SOCKET s = ::socket(domain, type & ~(SOCK_CLOEXEC | SOCK_NONBLOCK), protocol);
	if (s == INVALID_SOCKET) return fail();
	::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
	if (type & SOCK_NONBLOCK) { u_long one = 1; ::ioctlsocket(s, FIONBIO, &one); }
	return tag(s);
}
int bind(int fd, const sockaddr *a, socklen_t l) { return ::bind(raw(fd), a, l) == 0 ? 0 : fail(); }
int listen(int fd, int backlog) { return ::listen(raw(fd), backlog) == 0 ? 0 : fail(); }
int accept(int fd, sockaddr *a, socklen_t *l)
{
	const SOCKET s = ::accept(raw(fd), a, l);
	if (s == INVALID_SOCKET) return fail();
	::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
	return tag(s);
}
int accept4(int fd, sockaddr *a, socklen_t *l, int flags)
{
	const int s = accept(fd, a, l);
	if (s >= 0 && (flags & SOCK_NONBLOCK)) { u_long one = 1; ::ioctlsocket(raw(s), FIONBIO, &one); }
	return s;
}
int connect(int fd, const sockaddr *a, socklen_t l)
{
	if (::connect(raw(fd), a, l) == 0) return 0;
	const int e = ::WSAGetLastError();
	if (e == WSAEWOULDBLOCK) { errno = EINPROGRESS; return -1; }   // (what POSIX says of a connect still going on)
	errno = map_wsa_error(e);
	return -1;
}
ssize_t send(int fd, const void *b, size_t n, int)
{
	const int r = ::send(raw(fd), static_cast<const char *>(b), int(std::min<size_t>(n, 1u << 30)), 0);
	return r == SOCKET_ERROR ? fail() : r;
}
ssize_t sendto(int fd, const void *b, size_t n, int, const sockaddr *a, socklen_t l)
{
	const int r = ::sendto(raw(fd), static_cast<const char *>(b), int(std::min<size_t>(n, 1u << 30)), 0, a, l);
	return r == SOCKET_ERROR ? fail() : r;
}
ssize_t recv(int fd, void *b, size_t n, int flags)
{
	if (flags & MSG_DONTWAIT) {   // Winsock has no such flag: ask first
		WSAPOLLFD p{raw(fd), POLLRDNORM, 0};
		const int k = ::WSAPoll(&p, 1, 0);
		if (k == 0) { errno = EAGAIN; return -1; }
		if (k < 0) return fail();
	}
	const int r = ::recv(raw(fd), static_cast<char *>(b), int(std::min<size_t>(n, 1u << 30)), 0);
	return r == SOCKET_ERROR ? fail() : r;
}
int setsockopt(int fd, int level, int opt, const void *v, socklen_t l) { return ::setsockopt(raw(fd), level, opt, static_cast<const char *>(v), l) == 0 ? 0 : fail(); }
int getsockopt(int fd, int level, int opt, void *v, socklen_t *l)
{
	const int r = ::getsockopt(raw(fd), level, opt, static_cast<char *>(v), l);
	if (r != 0) return fail();
	if (level == SOL_SOCKET && opt == SO_ERROR && *l >= int(sizeof(int))) { int &e = *static_cast<int *>(v); if (e) e = map_wsa_error(e); }
	return 0;
}
int getsockname(int fd, sockaddr *a, socklen_t *l) { return ::getsockname(raw(fd), a, l) == 0 ? 0 : fail(); }
int getpeername(int fd, sockaddr *a, socklen_t *l) { return ::getpeername(raw(fd), a, l) == 0 ? 0 : fail(); }
int shutdown(int fd, int how) { return ::shutdown(raw(fd), how) == 0 ? 0 : fail(); }
int getaddrinfo(const char *host, const char *port, const addrinfo *hints, addrinfo **res)
{
	return ::getaddrinfo(host, port, hints, res);
}

// pollfd is Winsock's (a SOCKET and no int): translate the callers' tagged ints, and hand back only sockets
int poll(pollfd *p, unsigned long n, int timeout_ms)
{
	std::vector<WSAPOLLFD> w(n);
	for (unsigned long i = 0; i < n; i++) {
		const long long f = static_cast<long long>(p[i].fd);
		w[i].fd = (f < 0 || !(f & SOCK_TAG)) ? INVALID_SOCKET : SOCKET(f & ~SOCK_TAG);
		w[i].events = p[i].events;
		w[i].revents = 0;
	}
	if (n == 0) { if (timeout_ms > 0) ::Sleep(DWORD(timeout_ms)); return 0; }
	// (WSAPoll with nothing but invalid sockets fails: wait the time out instead)
	bool any = false;
	for (auto &x : w) if (x.fd != INVALID_SOCKET) any = true;
	if (!any) { if (timeout_ms > 0) ::Sleep(DWORD(timeout_ms)); return 0; }
	const int r = ::WSAPoll(w.data(), ULONG(n), timeout_ms);
	if (r == SOCKET_ERROR) return fail();
	for (unsigned long i = 0; i < n; i++) p[i].revents = w[i].revents;
	return r;
}

int fcntl(int fd, int cmd, int arg)
{
	if (!is_sock(fd)) return 0;
	if (cmd == F_SETFL) { u_long on = (arg & O_NONBLOCK) ? 1 : 0; return ::ioctlsocket(raw(fd), FIONBIO, &on) == 0 ? 0 : fail(); }
	return 0;   // (F_GETFL: no flags worth knowing; F_SETFD: no exec inheritance, done at creation)
}

int close(int fd)
{
	if (is_sock(fd)) return ::closesocket(raw(fd)) == 0 ? 0 : fail();
	return ::_close(fd);
}
ssize_t read(int fd, void *b, size_t n)
{
	if (is_sock(fd)) return recv(fd, b, n, 0);
	return ::_read(fd, b, unsigned(std::min<size_t>(n, 1u << 30)));
}
ssize_t write(int fd, const void *b, size_t n)
{
	if (is_sock(fd)) return send(fd, b, n, 0);
	return ::_write(fd, b, unsigned(std::min<size_t>(n, 1u << 30)));
}

int rename(const char *from, const char *to)
{
	bool busy = false;
	if (replace_file(from, to, &busy)) return 0;
	return -1;                       // (errno is set)
}

// ---- processes

int run_process(const std::vector<std::string> &argv, std::string &out, std::string &err, double timeout_s, bool merge_err, size_t max_out)
{
	out.clear();
	err.clear();
	if (argv.empty()) return -1;
	SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
	HANDLE ro = nullptr, wo = nullptr, re = nullptr, we = nullptr;
	if (!::CreatePipe(&ro, &wo, &sa, 0)) return -1;
	::SetHandleInformation(ro, HANDLE_FLAG_INHERIT, 0);
	if (!merge_err) {
		if (!::CreatePipe(&re, &we, &sa, 0)) { ::CloseHandle(ro); ::CloseHandle(wo); return -1; }
		::SetHandleInformation(re, HANDLE_FLAG_INHERIT, 0);
	}
	HANDLE nul = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
	STARTUPINFOW si{};
	si.cb = sizeof si;
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdInput = nul;
	si.hStdOutput = wo;
	si.hStdError = merge_err ? wo : we;
	std::wstring cl = command_line(argv);
	PROCESS_INFORMATION pi{};
	const BOOL ok = ::CreateProcessW(nullptr, &cl[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
	const DWORD cerr = ::GetLastError();
	::CloseHandle(wo);
	if (we) ::CloseHandle(we);
	if (nul != INVALID_HANDLE_VALUE) ::CloseHandle(nul);
	if (!ok) {
		::CloseHandle(ro);
		if (re) ::CloseHandle(re);
		err = "cannot run " + argv[0] + ": Windows error " + std::to_string(unsigned(cerr));
		return -1;
	}
	// two pipes, no overlapped I/O: a thread reads the second
	std::string err_buf;
	HANDLE err_thread = nullptr;
	struct Rd { HANDLE h; std::string *s; size_t max; } rd{re, &err_buf, max_out};
	if (re) err_thread = ::CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
		Rd *r = static_cast<Rd *>(p);
		char b[16384];
		DWORD n;
		while (::ReadFile(r->h, b, sizeof b, &n, nullptr) && n > 0) if (r->s->size() < r->max) r->s->append(b, n);
		return 0;
	}, &rd, 0, nullptr);
	const auto t0 = std::chrono::steady_clock::now();
	bool killed = false;
	// the output side polled (PeekNamedPipe) so the time limit is kept
	for (;;) {
		DWORD avail = 0;
		if (!::PeekNamedPipe(ro, nullptr, 0, nullptr, &avail, nullptr)) break;   // the child closed it
		if (avail > 0) {
			char b[16384];
			DWORD n = 0;
			if (!::ReadFile(ro, b, DWORD(std::min<size_t>(sizeof b, avail)), &n, nullptr) || n == 0) break;
			if (out.size() < max_out) out.append(b, n);
			if (out.size() > max_out) { ::TerminateProcess(pi.hProcess, 1); killed = true; break; }
			continue;
		}
		if (::WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
			// exited: what is left in the pipe is read at the next turn; stop when it is empty
			if (!::PeekNamedPipe(ro, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) break;
		}
		if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > timeout_s) { ::TerminateProcess(pi.hProcess, 1); killed = true; break; }
	}
	::WaitForSingleObject(pi.hProcess, killed ? 2000 : INFINITE);
	DWORD code = 1;
	::GetExitCodeProcess(pi.hProcess, &code);
	::CloseHandle(pi.hProcess);
	::CloseHandle(pi.hThread);
	::CloseHandle(ro);
	if (err_thread) { ::WaitForSingleObject(err_thread, 2000); ::CloseHandle(err_thread); ::CloseHandle(re); err = err_buf; }
	return killed ? -2 : int(code);
}

bool spawn_detached(const std::vector<std::string> &argv)
{
	if (argv.empty()) return false;
	std::wstring cl = command_line(argv);
	STARTUPINFOW si{};
	si.cb = sizeof si;
	PROCESS_INFORMATION pi{};
	if (!::CreateProcessW(nullptr, &cl[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
	::CloseHandle(pi.hProcess);
	::CloseHandle(pi.hThread);
	return true;
}
void reap_children() {}

// the children kept by spawn_child: handle -> process handle
static std::mutex g_child_mu;
static std::map<int, HANDLE> g_children;
static int g_child_next = 1;
int spawn_child(const std::vector<std::string> &argv)
{
	if (argv.empty()) return 0;
	std::wstring cl = command_line(argv);
	STARTUPINFOW si{};
	si.cb = sizeof si;
	PROCESS_INFORMATION pi{};
	if (!::CreateProcessW(nullptr, &cl[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &si, &pi)) return 0;
	::CloseHandle(pi.hThread);
	std::lock_guard<std::mutex> g(g_child_mu);
	const int h = g_child_next++;
	g_children[h] = pi.hProcess;
	return h;
}
bool child_exited(int h)
{
	std::lock_guard<std::mutex> g(g_child_mu);
	auto it = g_children.find(h);
	if (it == g_children.end()) return true;
	if (::WaitForSingleObject(it->second, 0) != WAIT_OBJECT_0) return false;
	::CloseHandle(it->second);
	g_children.erase(it);
	return true;
}
void stop_child(int h)
{
	std::lock_guard<std::mutex> g(g_child_mu);
	auto it = g_children.find(h);
	if (it == g_children.end()) return;
	::TerminateProcess(it->second, 1);   // (a console program with no window to ask: ended at once)
	::WaitForSingleObject(it->second, 2000);
	::CloseHandle(it->second);
	g_children.erase(it);
}

bool fnmatch(const std::string &pattern, const std::string &name) { return glob_match(pattern, name); }

ssize_t pread(int fd, void *buf, size_t n, int64_t off)
{
	const HANDLE h = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
	OVERLAPPED ov{};
	ov.Offset = DWORD(uint64_t(off) & 0xFFFFFFFFu);
	ov.OffsetHigh = DWORD(uint64_t(off) >> 32);
	DWORD got = 0;
	if (!::ReadFile(h, buf, DWORD(n), &got, &ov)) return ::GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
	return got;
}
ssize_t pwrite(int fd, const void *buf, size_t n, int64_t off)
{
	const HANDLE h = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
	OVERLAPPED ov{};
	ov.Offset = DWORD(uint64_t(off) & 0xFFFFFFFFu);
	ov.OffsetHigh = DWORD(uint64_t(off) >> 32);
	DWORD put = 0;
	if (!::WriteFile(h, buf, DWORD(n), &put, &ov)) return -1;
	return put;
}

static void (*g_stop_handler)(int) = nullptr;
static BOOL WINAPI console_event(DWORD ev)
{
	if (!g_stop_handler) return FALSE;
	g_stop_handler(ev == CTRL_C_EVENT ? SIGINT : ev == CTRL_BREAK_EVENT ? SIGBREAK : SIGTERM);
	if (ev == CTRL_CLOSE_EVENT || ev == CTRL_LOGOFF_EVENT || ev == CTRL_SHUTDOWN_EVENT) ::Sleep(4000);   // (the system ends us when this returns: the program is given time to save)
	return TRUE;
}
void install_stop_signals(void (*handler)(int))
{
	g_stop_handler = handler;
	std::signal(SIGINT, handler);
	std::signal(SIGTERM, handler);
	std::signal(SIGBREAK, handler);
	::SetConsoleCtrlHandler(console_event, TRUE);
}
bool process_exists(long pid)
{
	const HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
	if (!h) return ::GetLastError() != ERROR_INVALID_PARAMETER;   // (access denied: it is there)
	DWORD code = 0;
	const bool alive = ::GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
	::CloseHandle(h);
	return alive;
}

bool random_bytes(void *buf, size_t n) { return ::BCryptGenRandom(nullptr, static_cast<PUCHAR>(buf), ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0; }

double free_bytes(const std::string &path)
{
	ULARGE_INTEGER avail{}, total{}, freeb{};
	if (!::GetDiskFreeSpaceExW(widen(path).c_str(), &avail, &total, &freeb)) return -1;
	return double(avail.QuadPart);
}

std::vector<std::string> global_v6_addresses()
{
	std::vector<std::string> r;
	ULONG sz = 16384;
	std::vector<char> buf(sz);
	ULONG rc = ::GetAdaptersAddresses(AF_INET6, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &sz);
	if (rc == ERROR_BUFFER_OVERFLOW) { buf.resize(sz); rc = ::GetAdaptersAddresses(AF_INET6, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &sz); }
	if (rc != NO_ERROR) return r;
	for (auto *a = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()); a; a = a->Next)
		for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
			if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET6) continue;
			const in6_addr &ad = reinterpret_cast<sockaddr_in6 *>(u->Address.lpSockaddr)->sin6_addr;
			if ((ad.s6_addr[0] & 0xE0) != 0x20) continue;
			char b[INET6_ADDRSTRLEN];
			if (::inet_ntop(AF_INET6, const_cast<in6_addr *>(&ad), b, sizeof b) && std::find(r.begin(), r.end(), b) == r.end()) r.push_back(b);
		}
	return r;
}

std::vector<std::string> local_addresses()
{
	std::vector<std::string> r;
	ULONG sz = 16384;
	std::vector<char> buf(sz);
	ULONG rc = ::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &sz);
	if (rc == ERROR_BUFFER_OVERFLOW) { buf.resize(sz); rc = ::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &sz); }
	if (rc != NO_ERROR) return r;
	for (auto *a = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()); a; a = a->Next)
		for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
			if (!u->Address.lpSockaddr) continue;
			char b[INET6_ADDRSTRLEN] = "";
			if (u->Address.lpSockaddr->sa_family == AF_INET)
				::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(u->Address.lpSockaddr)->sin_addr, b, sizeof b);
			else if (u->Address.lpSockaddr->sa_family == AF_INET6)
				::inet_ntop(AF_INET6, const_cast<in6_addr *>(&reinterpret_cast<sockaddr_in6 *>(u->Address.lpSockaddr)->sin6_addr), b, sizeof b);
			if (b[0] && std::find(r.begin(), r.end(), b) == r.end()) r.push_back(b);
		}
	return r;
}

std::string fold_case(const std::string &s)
{
	const std::wstring w = widen(s);
	if (w.empty()) return s;
	std::wstring o(w.size(), L'\0');
	const int n = ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, w.data(), int(w.size()), &o[0], int(o.size()), nullptr, nullptr, 0);
	return n > 0 ? narrow(o.substr(0, size_t(n))) : s;
}

std::string exe_path()
{
	wchar_t b[MAX_PATH * 4];
	const DWORD n = ::GetModuleFileNameW(nullptr, b, DWORD(sizeof b / sizeof b[0]));
	std::string p = n > 0 ? narrow(std::wstring(b, n)) : std::string();
	for (char &c : p) if (c == '\\') c = '/';
	return p;
}

// the process environment's value of a variable (a Win32 call: these are system variables, not Signum knobs)
static std::wstring win_env(const char *name)
{
	wchar_t b[MAX_PATH * 4];
	const DWORD n = ::GetEnvironmentVariableW(widen(name).c_str(), b, DWORD(sizeof b / sizeof b[0]));
	return n > 0 && n < DWORD(sizeof b / sizeof b[0]) ? std::wstring(b, n) : std::wstring();
}
static void set_dir_env(const char *name, const char *from)
{
	if (!win_env(name).empty()) return;
	const std::wstring e = win_env(from);
	if (e.empty()) return;
	std::string d = narrow(e);
	for (char &c : d) if (c == '\\') c = '/';
	::_putenv_s(name, d.c_str());
}
void line_buffered_stdout()
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);      // (the C runtime has no line buffering: a log line must not wait in a buffer)
	::SetConsoleOutputCP(CP_UTF8);                 // station names, file names and the log are UTF-8
}
void init_environment()
{
	set_dir_env("HOME", "USERPROFILE");
	set_dir_env("XDG_CONFIG_HOME", "APPDATA");
	set_dir_env("XDG_STATE_HOME", "LOCALAPPDATA");
}

bool lock_exclusive(int fd)
{
	const HANDLE h = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
	if (h == INVALID_HANDLE_VALUE) return false;
	OVERLAPPED ov{};
	return ::LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov) != 0;
}

// ---- files

// the path as the system should be given it: absolute, backslashes, the \\?\ prefix
static std::wstring wpath(const std::string &path)
{
	std::wstring w = widen(path);
	if (w.compare(0, 4, L"\\\\?\\") == 0) return w;
	const DWORD n = ::GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
	if (n == 0) return w;
	std::wstring full(n, L'\0');
	const DWORD m = ::GetFullPathNameW(w.c_str(), n, &full[0], nullptr);
	full.resize(m);
	for (wchar_t &c : full) if (c == L'/') c = L'\\';
	if (full.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + full.substr(2);
	if (full.size() >= 2 && full[1] == L':') return L"\\\\?\\" + full;
	return full;
}

static int64_t ft_ns(const FILETIME &f)
{
	const uint64_t t = (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime;   // 100 ns since 1601
	return (int64_t(t) - 116444736000000000LL) * 100;
}

FileStat stat_file(const std::string &path)
{
	FileStat f;
	WIN32_FILE_ATTRIBUTE_DATA d;
	if (!::GetFileAttributesExW(wpath(path).c_str(), GetFileExInfoStandard, &d)) return f;
	f.exists = true;
	f.is_link = (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
	f.is_dir = !f.is_link && (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	f.is_file = !f.is_link && !f.is_dir;
	f.size = (int64_t(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
	f.mtime_ns = ft_ns(d.ftLastWriteTime);
	return f;
}

bool list_dir(const std::string &path, std::vector<std::string> &names)
{
	WIN32_FIND_DATAW fd;
	const HANDLE h = ::FindFirstFileExW((wpath(path) + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (h == INVALID_HANDLE_VALUE) return false;
	do {
		const std::wstring n = fd.cFileName;
		if (n != L"." && n != L"..") names.push_back(narrow(n));
	} while (::FindNextFileW(h, &fd));
	::FindClose(h);
	return true;
}

bool set_mtime(const std::string &path, int64_t mtime_ns)
{
	const HANDLE h = ::CreateFileW(wpath(path).c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	const uint64_t t = uint64_t(mtime_ns / 100 + 116444736000000000LL);
	FILETIME ft{DWORD(t & 0xFFFFFFFFu), DWORD(t >> 32)};
	const bool ok = ::SetFileTime(h, nullptr, nullptr, &ft) != 0;
	::CloseHandle(h);
	return ok;
}

static void set_errno_from_win(DWORD e)
{
	switch (e) {
	case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: errno = ENOENT; break;
	case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: errno = EACCES; break;
	case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: errno = EEXIST; break;
	case ERROR_DIR_NOT_EMPTY: errno = ENOTEMPTY; break;
	case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: errno = ENOSPC; break;
	case ERROR_FILENAME_EXCED_RANGE: errno = ENAMETOOLONG; break;
	default: errno = EIO;
	}
}
static bool is_busy_error(DWORD e) { return e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION || e == ERROR_ACCESS_DENIED; }

bool replace_file(const std::string &src, const std::string &dst, bool *busy)
{
	if (busy) *busy = false;
	const std::wstring s = wpath(src), d = wpath(dst);
	DWORD e = 0;
	for (int i = 0; i < 6; i++) {   // a file another program holds open: a moment, six tries
		if (::MoveFileExW(s.c_str(), d.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
		e = ::GetLastError();
		if (!is_busy_error(e)) break;
		::Sleep(200);
	}
	set_errno_from_win(e);
	if (busy && is_busy_error(e)) *busy = true;
	return false;
}
bool remove_file(const std::string &path, bool *busy)
{
	if (busy) *busy = false;
	const std::wstring w = wpath(path);
	DWORD e = 0;
	for (int i = 0; i < 6; i++) {
		if (::DeleteFileW(w.c_str())) return true;
		e = ::GetLastError();
		if (e == ERROR_ACCESS_DENIED) {   // a read-only file: the sync may delete what its peer deleted
			const DWORD a = ::GetFileAttributesW(w.c_str());
			if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY)) { ::SetFileAttributesW(w.c_str(), a & ~DWORD(FILE_ATTRIBUTE_READONLY)); continue; }
		}
		if (!is_busy_error(e)) break;
		::Sleep(200);
	}
	set_errno_from_win(e);
	if (busy && is_busy_error(e)) *busy = true;
	return false;
}
bool make_dir(const std::string &path)
{
	if (::CreateDirectoryW(wpath(path).c_str(), nullptr)) return true;
	return ::GetLastError() == ERROR_ALREADY_EXISTS;
}
bool remove_dir(const std::string &path) { return ::RemoveDirectoryW(wpath(path).c_str()) != 0; }
bool path_exists(const std::string &path) { return ::GetFileAttributesW(wpath(path).c_str()) != INVALID_FILE_ATTRIBUTES; }
std::FILE *fopen_utf8(const std::string &path, const char *mode)
{
	return ::_wfopen(wpath(path).c_str(), widen(mode).c_str());
}
#endif

}   // namespace os
