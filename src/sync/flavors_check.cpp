// flavors_check.cpp: the build fails if a format's own constant and the registry (src/util/flavors.hpp) differ.
// Change both in the same commit, and follow the checklist in docs/md/compatibility.md. (Formats whose constant is
// local to a .cpp or a modem header are checked by hand: GqCall, Sounding, Tcp, ChatProto, Receipt, WebApi.)
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "../util/flavors.hpp"
#include "bundle.hpp"
#include "compact.hpp"
#include "forms.hpp"
#include "layout.hpp"
#include "mail.hpp"
#include "nodes.hpp"
#include "release.hpp"
#include "spacewx.hpp"
#include "../sched/lqa.hpp"
#include "../sched/schedule.hpp"
#include "../sched/tesla.hpp"
#include "../transport/kiss_arq.hpp"
#include "../transport/probe.hpp"
#include "../crypto/payload_channel.hpp"

namespace {
using signum::flavor::cur;
using signum::flavor::oldest;
using F = signum::flavor::Fmt;
#define SAME(fmt, constant) static_assert(cur(F::fmt) == int(constant), "src/util/flavors.hpp: " #fmt " is not " #constant " (docs/md/compatibility.md)")
SAME(NodeFile, hfsync::NODE_FORMAT);
SAME(NodeSchema, hfsync::NODE_V);
SAME(AliasFile, hfsync::ALIAS_FORMAT);
SAME(AreaFile, hfsync::AREA_FORMAT);
SAME(AreaSchema, hfsync::AREA_V);
SAME(Bundle, hfsync::BUNDLE_FORMAT);
static_assert(oldest(F::Bundle) == hfsync::BUNDLE_FORMAT_JSON, "src/util/flavors.hpp: the oldest bundle format read is BUNDLE_FORMAT_JSON");
SAME(BundleHeader, hfsync::BUNDLE_HEADER_V);
SAME(Receipt, hfsync::BUNDLE_RECEIPT_FORMAT);
SAME(FormDef, hfsync::FORM_SCHEMA);
SAME(FormFill, hfsync::FILL_FORMAT);
SAME(Mail, hfsync::MAIL_FORMAT);
SAME(SpaceWx, hfsync::WX_FORMAT);
SAME(Schedule, signum::sched::kVersion);
SAME(Lqa, signum::sched::kLqaVersion);
SAME(TeslaKeys, signum::tesla::kVersion);
SAME(ReleaseBlob, hfsync::release::BLOB_FORMAT);
SAME(ReleaseCert, hfsync::release::CERT_FORMAT);
SAME(ReleasePiece, hfsync::release::PIECE_FORMAT);
SAME(SyncCompact, hfsync::cx::VERSION);
SAME(SyncLayout, hfsync::layout::VERSION);
SAME(KissArq, signum::transport::kiss::VERSION);
SAME(Probe, signum::transport::probe::kVersion);
SAME(PayloadCrypto, signum::crypto::kPayloadVersion);
#undef SAME
}  // namespace
