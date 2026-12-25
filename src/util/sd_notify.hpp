// sd_notify.hpp: the systemd notify protocol, without libsystemd — a datagram to $NOTIFY_SOCKET. Used for the
// self-healing watchdog: READY=1 once set up, then WATCHDOG=1 heartbeats from the audio loop. If the loop
// stalls (a wedged sound card: the process is alive but no longer processing), the heartbeats stop and a
// service with `Type=notify` + `WatchdogSec=` is restarted by systemd. No-op when not run under systemd
// (NOTIFY_SOCKET unset), so it is harmless everywhere. docs/md/running.md, dist/signum.service.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "os_compat.hpp"
#ifndef _WIN32
#include <sys/un.h>
#endif
#include <unistd.h>

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include "knobs.hpp"

namespace signum {

// Send a state string ("READY=1", "WATCHDOG=1", "STOPPING=1", ...) to systemd. Safe to call from any thread.
inline void sd_notify(const char *state)
{
#ifdef _WIN32
	(void)state;                                         // (no systemd)
#else
	const char *path = SIGNUM_KNOB("NOTIFY_SOCKET");
	if (!path || !*path) return;                         // not run under systemd Type=notify
	const int fd = os::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0) return;
	sockaddr_un a{};
	a.sun_family = AF_UNIX;
	const size_t n = std::strlen(path);
	if (n == 0 || n >= sizeof a.sun_path) { os::close(fd); return; }
	std::memcpy(a.sun_path, path, n + 1);
	socklen_t len;
	if (a.sun_path[0] == '@') { a.sun_path[0] = '\0'; len = socklen_t(offsetof(sockaddr_un, sun_path) + n); }  // abstract socket
	else len = socklen_t(offsetof(sockaddr_un, sun_path) + n + 1);
	(void)!os::sendto(fd, state, std::strlen(state), MSG_NOSIGNAL, reinterpret_cast<sockaddr *>(&a), len);
	os::close(fd);
#endif
}

}  // namespace signum
