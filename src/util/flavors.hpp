// flavors.hpp: the one registry of every on-the-wire and synced format, its version, and the network "flavor"
// (docs/md/compatibility.md).
//
// Every format two stations exchange (a node record, a bundle, a fill-in, the sync HELLO, the KISS ARQ header, the
// web API, ...) is listed here once: its name, the version this build writes (`cur`) and the oldest version it
// still reads (`oldest`). The format's own code keeps its constant (NODE_FORMAT, BUNDLE_FORMAT, ...);
// src/sync/flavors_check.cpp static_asserts each against this table, so the table cannot drift from the code
// (a few constants local to a .cpp or a modem header are checked by hand: see that file).
//
// The network flavor (kNetwork, "alpha-1") names the whole set. While Signum is in alpha the rule is simple:
// a change that an older build cannot read bumps the flavor (alpha-1 -> alpha-2), and stations of different
// flavors refuse each other with a clear reason ("N0XYZ runs alpha-2, this station alpha-1: update this
// station"): everyone updates. The flavor travels in every node record (body key "fl"), in the sync and chat
// HELLO ("fl") and in the web API's hello ("flavor", "compat").
//
// After the first real release the policy becomes per format (accept N-1, translate, or degrade): judge()
// already sees each peer format version; Policy::Window and translate() are the hook, stubbed, not built.
//
// Header-only (no Makefile change), no dependencies beyond json_mini and knobs.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "json_mini.hpp"
#include "../knobs.hpp"

#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace signum::flavor {

// The network flavor this build speaks. Bump on ANY change an older build of the same flavor cannot read or
// would misread (docs/md/compatibility.md "The alpha rule"); add a line to docs/md/releases.md when you do.
inline constexpr const char *kNetwork = "alpha-1";
// What a record or handshake that names no flavor is taken as: every build before the flavor was carried
// (3.0.0-pre4 and earlier) speaks alpha-1. Never change this value.
inline constexpr const char *kBaseline = "alpha-1";

// alpha: flavors must match (force update). Window: after the first release, accept a peer whose formats are
// all within [oldest, cur] here, whatever its flavor name (stubbed: not built, see judge()).
enum class Policy { ForceUpdate, Window };
inline constexpr Policy kPolicy = Policy::ForceUpdate;

enum class Fmt : int {
	// synced and flooded objects
	NodeFile, NodeSchema, AliasFile, AliasSchema, AreaFile, AreaSchema, Bundle, BundleHeader, Receipt, Custody, FormDef, FormFill, Mail, SpaceWx,
	Schedule, Lqa, TeslaKeys, ReleaseBlob, ReleaseCert, ReleasePiece, ReleaseRequest,
	// protocols and handshakes
	SyncProto, SyncCompact, SyncLayout, ChatProto, KissArq, Tcp, Relay, Caps, LinkCrypto, PayloadCrypto, GqCall, Sounding, Probe, WebApi,
	COUNT
};

struct Format {
	Fmt id;
	const char *name;      // as it appears in a node record's "fl":{"f":{...}} and the API
	int cur;               // the version this build writes
	int oldest;            // the oldest version this build reads (alpha: usually cur)
	const char *where;     // where it is defined
	const char *carried;   // how the version is signalled on the wire
	const char *unknown;   // what this build does today with an unknown version
};

// One line per format, in Fmt order (checked below). Keep docs/md/compatibility.md's table in step.
inline constexpr Format kFormats[] = {
	{Fmt::NodeFile, "node", 1, 1, "src/sync/nodes.hpp NODE_FORMAT", "SGNR, then this byte", "refused and reported (event refused, bad/)"},
	{Fmt::NodeSchema, "node_v", 1, 1, "src/sync/nodes.hpp NODE_V", "envelope and body \"v\"", "read (additive only); unknown keys kept: the signed bytes pass on as they came"},
	{Fmt::AliasFile, "alias", 1, 1, "src/sync/nodes.hpp ALIAS_FORMAT", "SGNA, then this byte", "refused and reported"},
	{Fmt::AliasSchema, "alias_v", 1, 1, "src/sync/nodes.hpp AliasBody::v", "envelope and body \"v\"", "read (additive only); unknown keys kept when relayed, lost when the owner reissues"},
	{Fmt::AreaFile, "area", 1, 1, "src/sync/nodes.hpp AREA_FORMAT", "SGNS, then this byte", "refused and reported (event refused, bad/)"},
	{Fmt::AreaSchema, "area_v", 1, 1, "src/sync/nodes.hpp AREA_V", "document \"v\"", "read (additive only); unknown keys kept: the signed bytes pass on as they came"},
	{Fmt::Bundle, "bundle", 3, 1, "src/sync/bundle.hpp BUNDLE_FORMAT", "SGNB, then this byte (1 JSON header, 2 compact, 3 compact with a destination set: written only for one)", "refused and reported; passed on in the format it came in"},
	{Fmt::BundleHeader, "bundle_v", 1, 1, "src/sync/bundle.hpp BUNDLE_HEADER_V", "header \"v\"", "read (additive only); unknown keys and tags kept and passed on"},
	{Fmt::Receipt, "receipt", 2, 1, "src/sync/bundle.hpp BUNDLE_RECEIPT_FORMAT", "first byte (1; 2 when an entry names the members of a destination set; a '{': the older JSON form)", "not read (the receipt is lost; the source resends)"},
	{Fmt::Custody, "custody", 1, 1, "src/sync/bundle.cpp (type custody)", "none: JSON {\"ids\":[...]}", "unknown keys ignored"},
	{Fmt::FormDef, "form", 1, 1, "src/sync/forms.hpp FORM_SCHEMA", "definition \"signum_form\"", "refused, said why; the definition's bytes kept as they came"},
	{Fmt::FormFill, "fill", 1, 1, "src/sync/forms.hpp FILL_FORMAT", "first byte", "refused, said why"},
	{Fmt::Mail, "mail", 1, 1, "src/sync/mail.hpp MAIL_FORMAT", "first byte", "refused, said why; unknown tags kept"},
	{Fmt::SpaceWx, "spacewx", 1, 1, "src/sync/spacewx.hpp WX_FORMAT", "first byte (0x81: unsigned)", "refused, said why; unknown tags skipped"},
	{Fmt::Schedule, "schedule", 1, 1, "src/sched/schedule.hpp kVersion", "\"format\":\"signum-schedule\",\"version\"", "refused, said why; unknown keys dropped"},
	{Fmt::Lqa, "lqa", 2, 1, "src/sched/lqa.hpp kLqaVersion", "\"format\":\"signum-lqa\",\"version\" (1 until a probe is in the chart)", "refused, said why; relayed charts re-serialised (unknown keys lost)"},
	{Fmt::TeslaKeys, "keys", 1, 1, "src/sched/tesla.hpp kVersion", "\"format\":\"signum-keys\",\"version\"", "refused, said why"},
	{Fmt::ReleaseBlob, "release", 1, 1, "src/sync/release.hpp BLOB_FORMAT", "SGNU, kind, then this byte", "refused, said why; unknown manifest tags skipped"},
	{Fmt::ReleaseCert, "release_cert", 1, 1, "src/sync/release.hpp CERT_FORMAT", "first byte", "refused"},
	{Fmt::ReleasePiece, "release_piece", 1, 1, "src/sync/release.hpp PIECE_FORMAT", "first byte", "refused"},
	{Fmt::ReleaseRequest, "release_req", 1, 1, "src/sync/updates.cpp (upq)", "first byte", "refused"},
	{Fmt::SyncProto, "sync", 1, 1, "src/sync/session.hpp (HELLO)", "HELLO \"proto\"; \"fl\" the flavor", "link ended, said why (protocol, or flavor mismatch)"},
	{Fmt::SyncCompact, "sync_cx", 1, 1, "src/sync/compact.hpp cx::VERSION", "HELLO \"cx\" (offered), first byte of each PACK", "not offered: JSON; a PACK of another version ends the link"},
	{Fmt::SyncLayout, "sync_lay", 1, 1, "src/sync/layout.hpp VERSION", "HELLO \"lay\" (offered)", "the lower of the two used"},
	{Fmt::ChatProto, "chat", 1, 1, "src/chat/session.hpp Options::proto", "HELLO \"proto\"; \"fl\" the flavor", "session ended: protocol (or flavor) mismatch"},
	{Fmt::KissArq, "kiss_arq", 1, 1, "src/transport/kiss_arq.hpp VERSION", "SK, then this byte", "CONN of another version refused (reason 3, logged)"},
	{Fmt::Tcp, "tcp", 1, 1, "src/transport/tcp.cpp (preamble)", "'P' SGNT, then this byte; prologue \"Signum transport v1\"", "refused, the peer told why"},
	{Fmt::Relay, "relay", 1, 1, "src/transport/relay.cpp", "none: inside a tcp channel (flag 4); ASCII verbs", "unknown verb refused, said why"},
	{Fmt::Caps, "caps", 1, 1, "src/peer_caps.cpp caps_body (FE1)", "\"FE\" + digit; protocol versions inside tags (e1 a1 o1)", "newer digit read; unknown tags skipped"},
	{Fmt::LinkCrypto, "link_crypto", 1, 1, "src/crypto/link_crypto.hpp", "prologue \"Signum encryption v1\" / \"verify v1\"; caps e/a/o", "no common version: link ended, said why"},
	{Fmt::PayloadCrypto, "payload", 1, 1, "src/crypto/payload_channel.hpp kPayloadVersion", "marker ESC SIGNUM-SEC/1 CR, 'P' preamble's first byte; prologue \"Signum payload v1\"", "link ended, both ends told why"},
	{Fmt::GqCall, "gqcall", 2, 1, "src/modem/signum/p2_station_gqcall.cpp kGqCallVer", "GQC/GQA, then this byte; compact call 2 bits", "a newer call frame ignored (not decoded)"},
	{Fmt::Sounding, "sounding", 3, 1, "src/modem/signum/sounding.hpp kSoundVersion3", "byte 1 of the frame", "not reported (dropped)"},
	{Fmt::Probe, "probe", 1, 1, "src/transport/probe.hpp kVersion", "byte 5 of the frame, after the 4-byte magic A5 3C 50 52", "no ACK: the caller records a failed probe (\"no PROBE-ACK\")"},
	{Fmt::WebApi, "ws", 1, 1, "src/web/frontend.cpp hello", "hello \"proto\"; \"flavor\"", "clients do not check it yet"},
};
inline constexpr int kCount = int(sizeof(kFormats) / sizeof(kFormats[0]));
static_assert(kCount == int(Fmt::COUNT), "flavors.hpp: one kFormats line per Fmt");

constexpr bool in_order(int i = 0) { return i == kCount || (int(kFormats[i].id) == i && in_order(i + 1)); }
static_assert(in_order(), "flavors.hpp: kFormats must be in Fmt order");

constexpr const Format &info(Fmt f) { return kFormats[int(f)]; }
constexpr int cur(Fmt f) { return info(f).cur; }
constexpr int oldest(Fmt f) { return info(f).oldest; }
constexpr bool reads(Fmt f, int v) { return v >= oldest(f) && v <= cur(f); }

inline const Format *by_name(const std::string &n)
{
	for (const Format &x : kFormats) if (n == x.name) return &x;
	return nullptr;
}

// ---------------------------------------------------------------- this station

// The flavor this station speaks: kNetwork, or SIGNUM_TEST_FLAVOR (a test pretends to be another release).
inline std::string mine()
{
	const char *e = SIGNUM_KNOB("SIGNUM_TEST_FLAVOR");
	return e && *e ? std::string(e) : std::string(kNetwork);
}

// The format versions this station claims: cur, or SIGNUM_TEST_FORMATS ("bundle=3,node_v=2": a test pretends
// to write another version of those formats).
inline std::map<std::string, int> my_formats()
{
	std::map<std::string, int> m;
	for (const Format &x : kFormats) m[x.name] = x.cur;
	if (const char *e = SIGNUM_KNOB("SIGNUM_TEST_FORMATS")) {
		std::string s = e;
		for (size_t a = 0; a < s.size();) {
			size_t b = s.find(',', a);
			if (b == std::string::npos) b = s.size();
			const std::string kv = s.substr(a, b - a);
			const size_t eq = kv.find('=');
			if (eq != std::string::npos && eq > 0) m[kv.substr(0, eq)] = std::atoi(kv.c_str() + eq + 1);
			a = b + 1;
		}
	}
	return m;
}

// What a node record carries ("fl"): the flavor, and only the formats whose version is not the one this
// flavor implies (none in a normal build): {"n":"alpha-1"} or {"n":"alpha-1","f":{"bundle":3}}.
inline std::string advert_json()
{
	std::string j = "{\"n\":" + jsonm::quote(mine());
	std::string f;
	for (const auto &kv : my_formats()) {
		const Format *x = by_name(kv.first);
		if (x && x->cur == kv.second) continue;
		f += (f.empty() ? "" : ",") + jsonm::quote(kv.first) + ":" + std::to_string(kv.second);
	}
	if (!f.empty()) j += ",\"f\":{" + f + "}";
	return j + "}";
}

// The whole table, for the API (node_list "flavor", the web hello): flavor, policy, every format.
inline std::string status_json()
{
	const std::map<std::string, int> m = my_formats();
	std::string j = "{\"flavor\":" + jsonm::quote(mine()) + ",\"build_flavor\":" + jsonm::quote(kNetwork) +
	                ",\"policy\":" + jsonm::quote(kPolicy == Policy::ForceUpdate ? "force-update" : "window") + ",\"formats\":{";
	bool first = true;
	for (const Format &x : kFormats) {
		auto it = m.find(x.name);
		j += std::string(first ? "" : ",") + jsonm::quote(x.name) + ":{\"cur\":" + std::to_string(it == m.end() ? x.cur : it->second) +
		     ",\"oldest\":" + std::to_string(x.oldest) + "}";
		first = false;
	}
	return j + "}}";
}

// ---------------------------------------------------------------- another station

struct Peer {
	std::string flavor = kBaseline;            // what it says it speaks (none said: the baseline)
	bool said = false;                         // it said one (false: an older build, or not a Signum)
	std::map<std::string, int> formats;        // only those it listed (the others: its flavor's)
};

// A record's "fl" (or a HELLO's): {"n":..., "f":{...}}, or a bare string. Absent: the baseline.
inline Peer parse(const jsonm::Value *v)
{
	Peer p;
	if (!v) return p;
	if (v->kind == jsonm::Value::STR && !v->s.empty()) { p.flavor = v->s; p.said = true; return p; }
	if (v->kind != jsonm::Value::OBJ) return p;
	const std::string n = v->str("n");
	if (!n.empty()) { p.flavor = n; p.said = true; }
	if (const jsonm::Value *f = v->get("f"); f && f->kind == jsonm::Value::OBJ)
		for (const auto &kv : f->o) if (kv.second.kind == jsonm::Value::NUM) p.formats[kv.first] = int(kv.second.n);
	return p;
}

// "alpha-3" -> ("alpha", 3); anything else: (text, -1)
inline std::pair<std::string, int> split(const std::string &f)
{
	const size_t d = f.rfind('-');
	if (d == std::string::npos || d + 1 >= f.size()) return {f, -1};
	for (size_t i = d + 1; i < f.size(); i++) if (f[i] < '0' || f[i] > '9') return {f, -1};
	return {f.substr(0, d), std::atoi(f.c_str() + d + 1)};
}

// Which side should update, in words: "update this station", "update that station" or "update one of them".
inline std::string who_updates(const std::string &theirs, const std::string &ours)
{
	const auto a = split(theirs), b = split(ours);
	if (a.first == b.first && a.second >= 0 && b.second >= 0) return a.second > b.second ? "update this station" : "update that station";
	return "update one of them";
}

// The post-release hook (not built): turn a format version this build no longer writes into one it reads.
// Returns false: nothing translated (the caller refuses). docs/md/compatibility.md "After the first release".
inline bool translate(Fmt, int /*from*/, std::string & /*bytes*/) { return false; }

// Whether this station takes what `who` sent: "" yes, else why not, in words a person can act on.
inline std::string judge(const Peer &p, const std::string &who)
{
	const std::string me = mine();
	if (kPolicy == Policy::ForceUpdate && p.flavor != me)
		return who + " runs " + p.flavor + (p.said ? "" : " (it names no flavor: an older build)") + ", this station " + me + ": " + who_updates(p.flavor, me);
	// (the same flavor; or, after the first release, Policy::Window: each format it names must be one we read)
	for (const auto &kv : p.formats) {
		const Format *x = by_name(kv.first);
		if (!x) continue;   // a format this build does not have: nothing here reads it
		if (kv.second > x->cur)
			return who + " writes " + kv.first + " format " + std::to_string(kv.second) + ", newer than this station reads (up to " + std::to_string(x->cur) + "): update this station";
		if (kv.second < x->oldest)
			return who + " writes " + kv.first + " format " + std::to_string(kv.second) + ", older than this station reads (from " + std::to_string(x->oldest) + "): update that station";
	}
	return "";
}

// One version number seen inside a format (a record's format byte, a header's "v"): "" read, else why not.
inline std::string check(Fmt f, int v)
{
	if (reads(f, v)) return "";
	const Format &x = info(f);
	return std::string(x.name) + " format " + std::to_string(v) + " is " + (v > x.cur ? "newer" : "older") + " than this station reads (" +
	       std::to_string(x.oldest) + (x.oldest == x.cur ? "" : "-" + std::to_string(x.cur)) + "): the sender runs " +
	       (v > x.cur ? "a newer" : "an older") + " Signum; update " + (v > x.cur ? "this station" : "that station");
}

}  // namespace signum::flavor
