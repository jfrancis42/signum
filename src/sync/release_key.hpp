// release_key.hpp: the TRUST ROOT of software updates (docs/md/updates.md): the release-signing public keys compiled
// into Signum. Only a manifest or ticket signed by one of these keys (or by a key they certified, release.hpp) is ever
// accepted, and only an accepted package is ever installed.
//
// THE OWNER INSTALLS THE REAL KEY HERE, ONCE: on an offline computer `signum-release-sign keygen -o release.key`,
// then replace the placeholder below with the 64 hex digits it prints as "public key", and put its fingerprint in
// docs/md/updates.md. Keep release.key offline.
//
// The placeholder (all zeros) is not a key: a build with it refuses every manifest ("no release key is installed in
// this build"). Never put a test key here: tests set their own root in code, and a test build takes --updates-pubkey
// (make UPDATES_TEST=yes only).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

// One or more keys, comma-separated string literals of 64 hex digits (more than one: during a hand-over, or a spare
// kept offline elsewhere).
#define SIGNUM_RELEASE_KEYS "0000000000000000000000000000000000000000000000000000000000000000"
