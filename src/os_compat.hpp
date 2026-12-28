// os_compat.hpp: the operating-system layer of the network side (docs/md/install.md "Windows (signum-comms only)").
//
// The signum-comms package also builds for Windows (MinGW-w64: README.md, .github/workflows/release.yml). This is the
// one place that knows the difference, so the logic files carry no `#ifdef _WIN32` of their own:
//
//   * On POSIX every name below is the C library's own (`using ::close;`): nothing is wrapped, nothing changes.
//   * On Windows the same names (os::socket, os::send, os::poll, os::close, os::read, os::write, os::fcntl ...) are
//     implemented over Winsock and the C runtime (src/os_compat.cpp). A socket is an `int` as on POSIX (the Winsock
//     handle with the bit SOCK_TAG set, so os::close/read/write know a socket from a file), errors arrive in errno
//     (EAGAIN, EINPROGRESS, ECONNRESET ...) and not in WSAGetLastError(), MSG_NOSIGNAL and SOCK_CLOEXEC are 0.
//   * The things POSIX does with a different call are functions of this layer on both systems: run a program and
//     collect its output (run_process), random bytes, free disk space, the global IPv6 addresses, the file's
//     facts and times (stat_file), listing a folder (list_dir), replacing a file (replace_file), long paths.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

// ---- names POSIX has and the Windows headers lack ---------------------------------------------------------------
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif
#ifndef SOCK_NONBLOCK
#define SOCK_NONBLOCK 0
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0x40000000          // (os::recv polls first: never blocks)
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x10000000            // (only for os::fcntl on a socket)
#endif
#ifndef F_GETFL
#define F_GETFL 3
#define F_SETFL 4
#define F_GETFD 1
#define F_SETFD 2
#define FD_CLOEXEC 1
#endif
#ifndef SIGHUP
#define SIGHUP 1
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) (false)
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif

#ifndef SHUT_RD
#define SHUT_RD SD_RECEIVE
#define SHUT_WR SD_SEND
#define SHUT_RDWR SD_BOTH
#endif
// windows.h defines these as macros, and the code uses them as names
#undef far
#undef near
#undef small
#undef IN
#undef OUT
#undef ERROR
#undef DELETE
#undef interface

constexpr int SOCK_TAG = 0x40000000;   // a socket's fd: the Winsock handle | SOCK_TAG

// the POSIX time functions the C runtime has under other names
inline struct tm *gmtime_r(const time_t *t, struct tm *out) { return ::gmtime_s(out, t) == 0 ? out : nullptr; }
inline struct tm *localtime_r(const time_t *t, struct tm *out) { return ::localtime_s(out, t) == 0 ? out : nullptr; }
inline time_t timegm(struct tm *t) { return ::_mkgmtime(t); }
inline int setenv(const char *k, const char *v, int) { return ::_putenv_s(k, v); }
inline int unsetenv(const char *k) { return ::_putenv_s(k, ""); }
inline int mkdir(const char *p, int) { return ::mkdir(p); }                 // (the mode means nothing here)
inline int lstat(const char *p, struct stat *st) { return ::stat(p, st); }
inline int fsync(int fd) { return ::_commit(fd); }
#endif   // _WIN32

#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace os {

#ifdef _WIN32
constexpr bool is_windows = true;     // (the synced folder's file names are translated: src/sync/winnames.hpp)
#else
constexpr bool is_windows = false;
#endif
std::string fold_case(const std::string &s);   // a name as the file system compares it (Windows: the system's own rules; else ASCII)

#ifdef _WIN32
// The sockets and the file descriptors, as one set of POSIX-shaped calls (src/os_compat.cpp).
int socket(int domain, int type, int protocol);
int bind(int fd, const sockaddr *a, socklen_t l);
int listen(int fd, int backlog);
int accept(int fd, sockaddr *a, socklen_t *l);
int accept4(int fd, sockaddr *a, socklen_t *l, int flags);
int connect(int fd, const sockaddr *a, socklen_t l);
ssize_t send(int fd, const void *b, size_t n, int flags);
ssize_t sendto(int fd, const void *b, size_t n, int flags, const sockaddr *a, socklen_t l);
ssize_t recv(int fd, void *b, size_t n, int flags);
int setsockopt(int fd, int level, int opt, const void *v, socklen_t l);
int getsockopt(int fd, int level, int opt, void *v, socklen_t *l);
int getsockname(int fd, sockaddr *a, socklen_t *l);
int getpeername(int fd, sockaddr *a, socklen_t *l);
int shutdown(int fd, int how);
int poll(pollfd *p, unsigned long n, int timeout_ms);
int fcntl(int fd, int cmd, int arg = 0);
int close(int fd);
ssize_t read(int fd, void *b, size_t n);
ssize_t write(int fd, const void *b, size_t n);
int rename(const char *from, const char *to);       // over an existing file, as POSIX does (Windows' own rename refuses)
inline int fchmod(int, int) { return 0; }             // (a Windows file's access is its folder's)
inline int symlink(const char *, const char *) { return -1; }   // (no links here: a moved folder leaves none behind)
int getaddrinfo(const char *host, const char *port, const addrinfo *hints, addrinfo **res);
inline void freeaddrinfo(addrinfo *r) { ::freeaddrinfo(r); }
#else
using ::accept;
using ::bind;
using ::close;
using ::connect;
using ::fcntl;
using ::freeaddrinfo;
using ::getaddrinfo;
using ::getpeername;
using ::getsockname;
using ::getsockopt;
using ::listen;
using ::poll;
using ::fchmod;
using ::read;
using ::recv;
using ::rename;
using ::symlink;
using ::send;
using ::sendto;
using ::setsockopt;
using ::shutdown;
using ::socket;
using ::write;
#ifdef __linux__
using ::accept4;
#else
inline int accept4(int fd, sockaddr *a, socklen_t *l, int) { return ::accept(fd, a, l); }
#endif
#endif

// ---- what POSIX does with other calls ---------------------------------------------------------------------------

// The program (argv[0] found on the PATH) run with no stdin; its stdout in out and its stderr in err (merge_err: both
// in out, err left empty), each collected up to max_out bytes. Killed after timeout_s. Returns its exit status,
// -1 it could not be run (err says why), -2 it was killed for the time.
int run_process(const std::vector<std::string> &argv, std::string &out, std::string &err, double timeout_s, bool merge_err = false, size_t max_out = 16u << 20);

// A program started and not waited for (--on-event): argv[0] is found on the PATH. reap_children() collects the
// finished ones (POSIX; nothing to do on Windows).
bool spawn_detached(const std::vector<std::string> &argv);
// A program kept running in the background and stopped by us (the station's own rigctld): spawn_child returns a handle
// (> 0; POSIX: the pid, in its own process group and stopped when we die, stdin/out/err on /dev/null), 0 on failure.
// child_exited reaps it without waiting; stop_child asks it to end, waits about a second, then kills it.
int spawn_child(const std::vector<std::string> &argv);
bool child_exited(int handle);
void stop_child(int handle);
void reap_children();
// fnmatch(pattern, name, 0) == 0: * ? [..] and backslash escapes, '*' also matches '/', case-sensitive. POSIX: the C
// library's; Windows has none: glob_match is the same rules in code (compiled everywhere, so a test can set the two side by side)
bool fnmatch(const std::string &pattern, const std::string &name);
bool glob_match(const std::string &pattern, const std::string &name);
// pread/pwrite at an offset on a file descriptor
ssize_t pread(int fd, void *buf, size_t n, int64_t off);
ssize_t pwrite(int fd, const void *buf, size_t n, int64_t off);

// The signals that end the program: SIGINT, SIGTERM (and SIGHUP on POSIX; on Windows Ctrl+Break and the console's
// close, logoff and shutdown events) call `handler(signal)`. A write to a closed socket is an error, never a signal.
void install_stop_signals(void (*handler)(int));
bool process_exists(long pid);                          // is there a process with this id (any user's on POSIX, ours on Windows)
bool random_bytes(void *buf, size_t n);                 // the system's random numbers
double free_bytes(const std::string &path);              // the free space where path is (an unprivileged user's), -1 unknown
std::vector<std::string> global_v6_addresses();         // this machine's global (2000::/3) IPv6 addresses
std::vector<std::string> local_addresses();             // every unicast address of this machine (IPv4 and IPv6, numeric, no zone)
std::string exe_path();                                 // this program's file, "" unknown

// Called first thing in main(). Windows: points the variables the code reads for a user's folders where Windows keeps
// them (HOME = %USERPROFILE%, XDG_CONFIG_HOME = %APPDATA%, XDG_STATE_HOME = %LOCALAPPDATA%, only the ones not set),
// so settings and keys are in %APPDATA%\signum and the state is in %LOCALAPPDATA%\signum. POSIX: nothing.
void init_environment();
void line_buffered_stdout();                             // stdout flushed at every line (Windows: not at all buffered, and UTF-8)

// Holds an exclusive lock on the open file for the life of the process; false when another process holds it.
bool lock_exclusive(int fd);

// An absolute path (POSIX: starts with '/'; Windows: also C:\ and C:/ and \\server)
inline bool is_absolute(const std::string &p)
{
	if (p.empty()) return false;
	if (p[0] == '/') return true;
#ifdef _WIN32
	if (p[0] == '\\') return true;
	if (p.size() >= 2 && p[1] == ':') return true;
#endif
	return false;
}

// ---- files: the facts the sync needs, the same on both systems ---------------------------------------------------
struct FileStat {
	bool exists = false, is_dir = false, is_file = false, is_link = false;
	int64_t size = 0;
	int64_t mtime_ns = 0;                                // since 1970
};
FileStat stat_file(const std::string &path);             // does not follow a link
// The names in a folder (not "." and ".."), UTF-8, unsorted; false if it cannot be read.
bool list_dir(const std::string &path, std::vector<std::string> &names);
// Sets the modification time (and the access time to now). false on failure.
bool set_mtime(const std::string &path, int64_t mtime_ns);
// Moves src over dst (which may exist) as one step. On Windows a file another program holds open cannot be replaced:
// it is tried again for about a second, then false with busy (when given) set. Errors are in errno.
bool replace_file(const std::string &src, const std::string &dst, bool *busy = nullptr);
// A file removed. On Windows a file held open elsewhere is `busy`.
bool remove_file(const std::string &path, bool *busy = nullptr);
bool make_dir(const std::string &path);                  // one folder; true if it exists afterwards
bool remove_dir(const std::string &path);
bool path_exists(const std::string &path);
// fopen with a UTF-8 name (the C runtime's narrow fopen is the ANSI code page on Windows)
std::FILE *fopen_utf8(const std::string &path, const char *mode);
// (On Windows every path given to these functions is made absolute and handed to the system in its `\\?\` form:
// names longer than MAX_PATH work, and a name Windows would take for a device (CON, NUL ...) or trim (a trailing dot
// or space) is the file it is.)

}   // namespace os
