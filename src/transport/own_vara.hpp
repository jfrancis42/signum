// own_vara.hpp: where this station's own VARA-style SERVER interface (--vara, src/vara.hpp: for Pat and Winlink
// Express to drive Signum) listens, so the VARA CLIENT transport (--vara-modem, vara_modem.hpp: Signum driving an
// external VARA modem) can refuse to be pointed at it: that would be Signum calling itself. 0 = no server.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include "os_compat.hpp"
#include <unistd.h>

#include <string>

namespace signum {
inline int own_vara_port = 0;                        // the server's command port (data: port + 1)
inline std::string own_vara_bind = "127.0.0.1";      // its bind address
// The same for the ARDOP-style server (--ardop, src/ardop.hpp) and --ardop-modem (ardop_modem.hpp). 0 = no server.
inline int own_ardop_port = 0;
inline std::string own_ardop_bind = "127.0.0.1";
// The same for the host interface on a pty (--pty: Signum EMULATING an SCS modem), so that --scs-modem (Signum driving
// an external SCS modem, scs_modem.hpp) can refuse to be pointed at it. "" = no pty.
inline std::string own_host_pty;

// Could the server listen on `port` and `port + 1` at `bind`? (The default --vara port, 8300, soft-fails when a VARA
// modem already has it: then there is no server there for --vara-modem to clash with.)
inline bool vara_ports_free(const std::string &bind, int port)
{
	for (int p : {port, port + 1}) {
		const int fd = os::socket(AF_INET, SOCK_STREAM, 0);
		if (fd < 0) return true;
		int one = 1;
		os::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port = htons(uint16_t(p));
		const bool ok = ::inet_pton(AF_INET, bind.c_str(), &a.sin_addr) == 1 && os::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0;
		os::close(fd);
		if (!ok) return false;
	}
	return true;
}
}
