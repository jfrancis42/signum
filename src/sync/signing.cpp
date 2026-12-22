// signing.cpp: the build's tier (signing.hpp, docs/md/signing.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "signing.hpp"

#include <atomic>

namespace hfsync {
namespace signing {

namespace {
std::atomic<bool> g_refuse{false};
}

bool built()
{
#ifdef SIGNUM_SIGNING
	return true;
#else
	return false;
#endif
}

const char *tier()
{
#if defined(SIGNUM_CRYPTO) && !defined(SIGNUM_NO_CRYPTO)
	return "encryption";
#elif defined(SIGNUM_SIGNING)
	return "signing";
#else
	return "unsigned";
#endif
}

bool refuse_unsigned() { return built() && g_refuse.load(); }
void set_refuse_unsigned(bool on) { g_refuse = on; }

std::string needs_signing(const std::string &what)
{
	return what + " needs a build with signing (./configure --enable-signing): this build signs nothing it sends over the air";
}

}  // namespace signing
}  // namespace hfsync
