// nodes.hpp: node records, flooded through the mesh by sync, and the labels they carry (docs/md/nodes.md). Each
// station publishes one small signed record about itself: its call, its node key (Ed25519), a sequence number, when
// it was issued and until when it is valid (7 days by default, renewed about daily or on a change), its position (at
// the precision it sends), the labels it offers (@HQ, @internet, ...), its links (peer, transport, channel, measured
// speed, the UTC hours it hears that peer), services and free storage (coarse). Records travel as files in each peer
// folder's `.signum/nodes/`, so sync (and hf-sync, which only carries them) needs nothing new:
//
//   ROOT/<PEER>/.signum/nodes/<ME>.sum             our summary for PEER: every record held here, CALL SEQ BODYHASH
//   ROOT/<PEER>/.signum/nodes/<ME>/<CALL>.rec       a record PEER's summary says it lacks (whole: envelope + body)
//   ROOT/<PEER>/.signum/nodes/<ME>/<CALL>.ren       a renewal: the envelope alone, when PEER already holds the body
//   ROOT/<PEER>/.signum/nodes/<ME>/<CALL>.rev       a revocation (a key withdrawn), flooded on its own
//   ROOT/<PEER>/.signum/nodes/<PEER>[.sum|/]       the same from PEER (read here, never written)
//   ROOT/.hf-sync/nodes/                           this station's store: records/, config.json, pins.json, index.json,
//                                                  refused/, node.key (unless key_file says otherwise)
//
// Summary first: a record goes to a peer only when the peer's summary shows it older (or missing), and only as a
// renewal when the peer already has the same body; once the peer's summary catches up, the file is deleted again,
// so a quiet folder holds the two summaries and nothing else. Never back to the peer it came from.
//
// The file format (8-bit clean, versioned): "SGNR", format 1, kind (1 whole, 2 renewal; bit 7 set: UNSIGNED), the
// envelope's length (u16 BE), the envelope (JSON: v, c call, s seq, i issued, e expires, b the body's SHA-256 as 32
// hex), [whole: the body's length (u32 BE), the body (JSON)], then, unless the kind says UNSIGNED, the Ed25519
// signature (64 bytes) over "signum-node-v1\n" + the envelope's bytes. The body's hash is in the envelope, so a renewal
// (same body, new envelope) carries the same kind of signature. An unsigned record (kind 0x81 or 0x82: a build without
// signing, docs/md/signing.md) has no signature at all: never a blank one, so nothing can be mistaken for the other.
//
// Trust (a build with signing): the first record from a call is trusted on first use and its key pinned. A different key is taken only with
// the old key's signature over the new one (a rotation, in the body); otherwise it is refused, kept aside and
// reported, and only `trust()` (a person) accepts it. A revocation record (signed by the key it revokes) flags that
// key for good. Nothing is dropped silently: every refusal is an event.
// Unsigned records (signing.hpp): a build without signing sends its records unsigned and checks none it receives; the
// key a record carries is then only what it claims (pinned as "unsigned", replaced by a newer record's at will), and
// revocations, rotations and label grants (which are signatures) are not made or acted on. A build with signing takes
// an unsigned record as unverified (refuses it with --unsigned refuse), never for a call whose key it pinned from a
// signed record (that needs a person: trust()), and pins a signed record's key over an unsigned pin.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "ed25519.hpp"
#include "../transport/reach.hpp"
#include "../util/flavors.hpp"
#include "../util/json_mini.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hfsync {

inline const char *NODE_MAGIC = "SGNR";
constexpr int NODE_FORMAT = 1;                 // the binary layout; a station refuses any other
constexpr int NODE_V = 1;                      // the envelope's and the body's schema ("v"): unknown keys are kept (signed bytes)
constexpr int NODE_FULL = 1, NODE_RENEWAL = 2;
constexpr int NODE_UNSIGNED = 0x80;            // the kind's bit 7: no signature follows (signing.hpp)
constexpr size_t NODE_MAX_BYTES = 16384;       // a record larger than this is refused
// (every format's version is also in src/util/flavors.hpp: src/sync/flavors_check.cpp fails the build if they differ)

std::string b64_encode(const uint8_t *p, size_t n);
bool b64_decode(const std::string &s, std::string &out);
std::string key_b64(const ed25519::Pub &k);
bool key_from_b64(const std::string &s, ed25519::Pub &k);
std::string key_fingerprint(const ed25519::Pub &k);   // SHA-256 of the key, the first 8 bytes as 4 groups of 4 hex
std::string node_file_name(const std::string &call);   // a call as a file name ('/' -> '_')

struct NodeLabel {
	std::string name;                          // upper case, without the @
	bool group = false;                        // group (every member) or anycast (one holder: the nearest)
};
// A controlled label is granted: the label's authority signs (label, call, holder key, kind, expiry).
struct NodeGrant {
	std::string label, call;
	std::string holder, by;                    // base64 keys: the holder's node key, the authority's
	bool group = false;
	int64_t exp = 0;
	std::string sig;                           // base64
	std::string covered() const;               // what the signature covers
	std::string json() const;
	bool from_json(const jsonm::Value &v);
	bool valid(int64_t now) const;             // the signature (by `by`) and the expiry; not who `by` is
};
struct NodeLink {
	std::string peer, tr = "signum", ch;       // the neighbour, the transport, a channel (kHz) if known
	double bps = 0;                            // measured bytes/s (rounded: small changes do not reissue the record)
	int64_t at = 0;                            // when it was measured (UTC day)
	uint32_t hours = 0;                        // UTC hours with contacts or heard (bit h): contact history, channel chart
	int64_t last = 0;                          // the last contact (UTC s; in a record, to the day); 0 = not known
	double q = -1;                             // reliability 0..1 (calls that connected x syncs that ended); -1 = not known
};

// The watch plan (docs/md/nodes.md "The watch plan"): which transports and frequencies the station sits on at what UTC
// times of day, and whether it answers calls there. In the record as "w": a list (at most NODE_WATCH_MAX), each
// {"t" transport, "f" kHz (0 or absent: no frequency, or not known), "m" mode, "bw" bandwidth Hz, "s" start and "e"
// end (minutes of the UTC day; absent: 0 and 1440; e < s: past midnight), "d" days (absent: daily; a number: the
// weekdays, bit 0 = Sunday; "YYYY-MM-DD": that date only), "l" 0 (does not answer calls there; absent: it does),
// "o" where it came from (s the schedule, x an external modem, m declared)}. An entry this build cannot read is
// skipped, never the record; unknown keys inside an entry are kept with the body's bytes, as any.
constexpr size_t NODE_WATCH_MAX = 32;
struct NodeWatch {
	std::string tr;                            // the schedule's transport names (signum-hf, vara-fm, ...) or the address book's
	double khz = 0;                            // 0: no frequency, or not known (never a guess)
	std::string mode;                          // a Hamlib mode (PKTUSB, FM), "" = not said
	int bw = 0;                                // bandwidth or passband, Hz (0 = not said)
	int from = 0, to = 1440;                   // minutes of the UTC day; to < from: past midnight
	unsigned mask = 0x7F;                      // the weekdays (bit 0 = Sunday); 0x7F = daily
	int64_t date = -1;                         // a one-off: that UTC day (days since 1970-01-01); -1 = by weekday
	bool listen = true;                        // it answers calls there
	char src = 0;                              // 's' the schedule, 'x' an external modem, 'm' declared, 0 = not said
	std::string json() const;                  // the record's form (short keys, defaults left out)
	bool from_json(const jsonm::Value &v);
	std::string text() const;                  // "vara-fm 145050 00:00-24:00 daily mode=FM" (what --watch takes)
	std::string days_text() const;             // daily, mon,wed,fri, 2026-12-24
	std::string key() const;                   // everything but where it came from (duplicates merge)
	bool active_at(int64_t t) const;           // it holds at UTC time t
};
// One line as --watch, the settings file and the API take it: "TRANSPORT KHZ [HH:MM-HH:MM] [DAYS] [mode=MODE[:BW]]
// [bw=HZ] [listen|nolisten]" (defaults 00:00-24:00, daily, listen). "" = read, else why not.
std::string watch_parse(const std::string &line, NodeWatch &w);

// Post offices (docs/md/postoffice.md): a node that holds mail for other stations until they collect it. What it
// offers, in its record ("pof"): whom it serves (anyone, or listed calls, node ids and @labels), how long it keeps
// what is not collected, and how much it holds per user. A user names one or two post offices in its own record
// ("po", primary first). Both sides must say so (the user names the office AND the office serves the user) before
// any mail is redirected: a stranger cannot pull a station's mail to a node it runs, and an office cannot claim users.
constexpr size_t PO_MAX_USERS = 200;           // calls, node ids and @labels an office lists
constexpr int PO_MAX = 2;                      // a user's post offices: a primary and a backup
struct PoOffer {
	bool on = false;
	bool open = false;                         // serves anyone who names it (else only `users`)
	std::vector<std::string> users;            // CALL, CALL-2 or @LABEL
	int days = 30;                             // retention: what is not collected in this long is deleted, the sender told
	int64_t quota = 10 * 1000 * 1000;          // bytes held per user (0: no limit)
	std::string json() const;                  // {"d":30,"q":10000000,"o":1,"u":[...]} (in the record and the config)
	bool from_json(const jsonm::Value &v);
};
// What a destination's post offices are, as this station sees the map.
struct PoView {
	std::string user;                          // the destination as asked (a node id, or a bare call)
	std::vector<std::string> named;            // what the user's record names (primary first)
	std::vector<std::string> offices;          // those that serve it too (both sides): where its mail goes
	int days = 30;                             // the first office's retention
	std::string note;                          // why a named office is not used
};

// What a node says about itself. Its bytes are signed (through their hash in the envelope), so the bytes as received
// are kept and passed on unchanged; this struct is what this station reads from them.
struct NodeBody {
	int v = NODE_V;
	std::string call;
	ed25519::Pub key{};
	bool has_pos = false;
	double lat = 0, lon = 0;
	std::string prec, grid;                    // the precision it sends (position.md), the locator
	std::vector<NodeLabel> labels;
	std::vector<NodeGrant> grants;
	std::vector<NodeLink> links;
	std::vector<std::string> services;
	int store = -1;                            // free storage: 10^store MB or more (-1: not said)
	bool revoked = false;                      // a revocation: this key is withdrawn (signed by the key itself)
	std::string why;                           // (a revocation's reason)
	bool has_prev = false;                     // a rotation: the previous key and its signature over the new one
	ed25519::Pub prev{};
	ed25519::Sig prev_sig{};
	signum::transport::NodeReach reach;        // how it is reached over the internet ("r": reach.hpp), empty = not said
	std::string net;                           // a training network ("net"; "" = real: docs/md/training.md)
	// One call, several nodes (docs/md/nodes.md "One call, several nodes"): the call key (one Ed25519 key per call,
	// the same file on each of the operator's nodes) signs this node's id and node key ("op"). The mail home ("home",
	// a node id of the same call) with when it was set ("hs"): the newest setting among the call's nodes wins.
	// (In a build without signing the statement is unsigned: "op" carries the call alone, op_signed false. It claims
	// the node is one of the call's; nothing proves it.)
	bool has_op = false;
	bool op_signed = false;
	std::string op_call;
	ed25519::Pub op_key{};
	ed25519::Sig op_sig{};
	std::string home;
	int64_t home_t = 0;
	// Post offices (docs/md/postoffice.md): the ones this node names ("po", primary first, with when it was set:
	// "pot"), and, at an office, what it offers ("pof")
	std::vector<std::string> po;
	int64_t po_t = 0;
	bool has_pof = false;
	PoOffer pof;
	std::vector<NodeWatch> watch;              // the watch plan ("w"): transports and frequencies by UTC time of day
	// Areas (docs/md/routing.md "Areas and the backbone"): the area it is in ("ar", upper case; absent: none, the flat
	// mesh) and whether it is a backbone node ("bb":1, an HF hub that also joins the areas). Both left out when not set,
	// so a record without an area is byte for byte as before. A record with an area floods only within its area, and a
	// backbone node's record among the backbone nodes too (Nodes::in_scope).
	std::string area;
	bool bb = false;
	// How the station is operated ("kd", docs/md/nodes.md "Fixed, portable, mobile"): letters, any combination of f (fixed),
	// p (portable), m (mobile), in that order when we write them; absent: not said. A letter this build does not know
	// is kept when read (a newer build's), and the signed bytes pass on as they came. Left out when empty.
	std::string kd;
	// Emergency power ("e" among the kd letters, docs/md/nodes.md "Emergency power"): in an outage a backup power source
	// is available and likely in use (not that the station runs on it now). Carried as a kd letter so the area
	// summaries and the active list, which copy kd, carry it too, and an older build keeps it (unknown letters are kept).
	// The network flavor and format versions it speaks ("fl", docs/md/compatibility.md): {"n":"alpha-1"} and, only
	// for a format not at its flavor's version, "f":{"bundle":3}. Absent (a build before it was carried): the
	// baseline flavor. A record of another flavor is refused (alpha: force update) and listed (other_flavor_json).
	signum::flavor::Peer flavor;
	std::string fl_json;                       // json(): the "fl" value to write ("" = none; own records: advert_json())

	std::string json() const;
	bool from_json(const std::string &bytes, std::string &err);
	static std::string rotation_covered(const std::string &call, const ed25519::Pub &new_key);
	static std::string op_covered(const std::string &node, const ed25519::Pub &node_key);   // what the call key signs
};

struct NodeEnv {
	int v = NODE_V;
	std::string call;
	int64_t seq = 0, iss = 0, exp = 0;
	std::string body;                          // the body's SHA-256, 32 hex
	std::string net;                           // a training network ("net", signed; "" = real: docs/md/training.md)
	std::string json() const;
	bool from_json(const std::string &bytes, std::string &err);
};

// A position another station's node record carries (for the map: sched/stations.hpp)
struct NodePos { std::string call; double lat = 0, lon = 0; std::string prec, grid; int64_t t = 0; };

struct NodeRecord {
	std::string env_bytes, body_bytes;         // as signed / as hashed (kept byte for byte)
	NodeEnv env;
	NodeBody body;
	ed25519::Sig sig{};
	bool has_body = false;
	bool is_signed = true;                     // false: an unsigned record (kind bit 7), no signature at all

	std::string encode(bool whole) const;
	static bool decode(const std::string &bytes, NodeRecord &r, std::string &err);   // parses (verify() checks)
	// The body's hash, the call in both parts, and, in a build with signing and a signed record, the signature under
	// the body's key (an unsigned record, and anything in a build without signing, is not checked). err: why not.
	bool verify(std::string &err) const;
	std::string hash8() const { return env.body.substr(0, 8); }
	static std::string signed_bytes(const std::string &env_bytes) { return "signum-node-v1\n" + env_bytes; }
};

// What the bundle layer asks to check a bundle's signature (bundles.md "Signatures"): the keys `call` may sign with.
// keys: the pinned key, and a key rotated away while the grace period (key_grace_days) lasts. current: a valid
// (unexpired) record with the pinned key is held, so a signature that fails against these keys is a forgery, not a
// key this station has not heard of yet (after a rotation the source signs with its old key while its records carry
// the rotation, Nodes::bundle_key, so its bundles never overtake the record announcing the new key).
struct SignerKeys {
	bool known = false;                        // a trusted key is pinned for the call
	bool current = false;
	std::vector<ed25519::Pub> keys;
	std::string note;                          // why not known, or not current
};

// What the bundle layer asks: who holds a label, and is it a group. An alias (a distribution list, below) answers as a
// group: its holders are its members, expanded (calls and @labels; the internet addresses in `inet`, which only mail
// reaches).
struct LabelView {
	std::vector<std::string> holders;          // calls (valid, routable records; a controlled label: granted)
	bool group = false;
	std::string note;                          // a mixed claim, for instance
	bool alias = false;                        // an alias's expansion
	std::vector<std::string> inet;             // (an alias) its internet addresses
};

// What the bundle layer asks of a destination for staging and following it (docs/md/routing.md "Portable and mobile
// destinations"): whether it roams (its record, or the active list, says portable or mobile), its area and that area's
// backbone nodes on this station's map, its home (the mail home of a call with several nodes, else its post office),
// and where it was last seen (the station it last had a contact with, from the records and the active list).
struct StageView {
	bool roams = false;
	std::string kind;                          // "portable" or "mobile" (from the record's kd)
	std::string area;
	std::vector<std::string> backbone;         // the area's routable backbone nodes (this station too, when it is one)
	std::string home;                          // "" = none known
	std::string seen_at;                       // "" = not known
	int64_t seen_t = 0;                        // UTC s (to the hour, or the day from a record's link)
};

// A call with more than one node (docs/md/nodes.md "One call, several nodes"): its nodes proven by the call key, and the
// node that takes the mail for the bare call. Empty `members`: not such a call (the call is a node id as before).
struct CallView {
	std::vector<std::string> members;          // node ids (valid records, each signed for by the call key pinned here)
	std::string home;                          // the mail home ("" = none set or not on the map: any member takes it)
	std::string note;
};

// An alias: @NAME, a signed list owned by a call (or a node), flooded beside the node records (one small file per
// alias, the same summary-first flood). Members: call signs, node ids, @labels and @aliases (expanded at the source,
// recursively, with loop and size limits) and internet addresses (reached by mail through an @INTERNET gateway).
// The file: "SGNA", format 1, kind (1 whole, 2 renewal), the envelope (u16 BE length, JSON: v, a name, o owner,
// n the node that signed, s seq, i issued, e expires, b the body's hash, [net]), [whole: the body (u32 BE length,
// JSON: v, a, o, n, k the node's key, m members, d description, f first made, [del 1: withdrawn])], the Ed25519
// signature (64 bytes) over "signum-alias-v1\n" + the envelope; kind bit 7 set (0x81, 0x82): UNSIGNED, no signature
// (a build without signing, signing.hpp), taken as nodes records are.
inline const char *ALIAS_MAGIC = "SGNA";
constexpr int ALIAS_FORMAT = 1;                // the byte after the magic; a station refuses any other
constexpr size_t ALIAS_MAX_BYTES = 8192;
constexpr size_t ALIAS_MAX_MEMBERS = 100;
constexpr int ALIAS_MAX_DEPTH = 6;             // aliases inside aliases, at most this deep
constexpr size_t ALIAS_MAX_EXPANDED = 200;     // destinations one alias may expand to
struct AliasBody {
	int v = 1;
	std::string name, owner, node, desc, net;
	ed25519::Pub key{};
	std::vector<std::string> members;
	int64_t first = 0;
	bool deleted = false;
	std::string json() const;
	bool from_json(const std::string &bytes, std::string &err);
};
struct AliasEnv {
	int v = 1;
	std::string name, owner, node, net;
	int64_t seq = 0, iss = 0, exp = 0;
	std::string body;
	std::string json() const;
	bool from_json(const std::string &bytes, std::string &err);
};
struct AliasRecord {
	std::string env_bytes, body_bytes;
	AliasEnv env;
	AliasBody body;
	ed25519::Sig sig{};
	bool has_body = false;
	bool is_signed = true;                     // false: unsigned (kind bit 7)
	std::string encode(bool whole) const;
	static bool decode(const std::string &bytes, AliasRecord &r, std::string &err);
	bool verify(std::string &err) const;       // hash, names, signature by the body's key (not who the key is; as NodeRecord)
	std::string hash8() const { return env.body.substr(0, 8); }
	static std::string signed_bytes(const std::string &env_bytes) { return "signum-alias-v1\n" + env_bytes; }
};
// An area summary (docs/md/routing.md "Areas and the backbone"): what a backbone node holds of its own area, flooded
// to every station that uses areas, so that together they are the ACTIVE LIST (the one master list of the mesh): per
// station its call, its area, when it was last seen (its record's issue time, to the hour) and its labels. Nothing
// else (no links, frequencies or watch plan: those stay in the area). The file: "SGNS", format 1, kind (1; bit 7 set:
// UNSIGNED, no signature), the document's length (u32 BE), the document (JSON: v, c the backbone node, a its area,
// s seq, i issued, e expires, k its node key, fl its flavor, [net], m members: ["CALL", hours since 1970, "HQ +ALL"]
// with a group label marked "+", the labels left out when none), then the Ed25519 signature (64 bytes) over
// "signum-area-v1\n" + the document. In each peer folder as <ME>/<HUB>.ars, "%HUB SEQ HASH8" in the summary.
inline const char *AREA_MAGIC = "SGNS";
constexpr int AREA_FORMAT = 1;                 // the byte after the magic; a station refuses any other
constexpr int AREA_V = 1;                      // the document's "v": additive only, unknown keys kept (signed bytes)
constexpr size_t AREA_MAX_BYTES = 65536;
constexpr size_t AREA_MAX_MEMBERS = 2000;
std::string area_norm(const std::string &a);   // upper case, 1-16 of A-Z 0-9 - _; "" = not a valid name (or none)
// How a station is operated (nodes.md "Fixed, portable, mobile"): "fixed,portable", "f p", "fpm", "none" -> the letters, always in
// the order f p m ("" = none); err says the word that does not read.
std::string kind_parse(const std::string &spec, std::string &err);
std::vector<std::string> kind_words(const std::string &letters);   // the words of the letters this build knows: fixed, portable, mobile (not e)
inline bool kd_power(const std::string &letters) { return letters.find('e') != std::string::npos; }   // emergency power (nodes.md)
struct AreaMember {
	std::string call;
	int64_t seen = 0;                          // UTC s (carried to the hour)
	std::vector<NodeLabel> labels;
	// Where it was last seen (docs/md/routing.md "Portable and mobile destinations"): the station of this area it last had
	// a contact with, and when (to the hour); its operation letters (f p m). The member's 4th to 6th elements, or, for a
	// station of another area seen here (a visitor, "x"), [call, at, hours, kd]. "" / 0 = not said.
	std::string at;
	int64_t at_t = 0;
	std::string kd;
};
struct AreaSum {
	std::string doc;                           // as signed (kept byte for byte)
	int v = AREA_V;
	std::string call, area, net;
	int64_t seq = 0, iss = 0, exp = 0;
	ed25519::Pub key{};
	signum::flavor::Peer flavor;
	std::vector<AreaMember> members;
	std::vector<AreaMember> visitors;          // ("x") stations of other areas this area's stations had a contact with
	ed25519::Sig sig{};
	bool is_signed = true;
	std::string encode() const;
	static bool decode(const std::string &bytes, AreaSum &s, std::string &err);
	bool verify(std::string &err) const;       // the signature by its own key (not who the key is: Nodes::take_area)
	std::string hash8() const;
	static std::string signed_bytes(const std::string &doc) { return "signum-area-v1\n" + doc; }
	std::string member_key() const;            // the members and their labels, not when they were seen (a change)
};
// One station on the active list, as this station sees it (the union of every valid area summary held).
struct ActiveEntry {
	std::string call, area;
	int64_t seen = 0;
	std::vector<NodeLabel> labels;
	std::vector<std::string> by;               // the backbone nodes whose summaries list it
	std::string at, kd;                        // last seen at (the newest sighting in any summary) and its operation letters
	int64_t at_t = 0;
};

// One member as an alias expands: a destination (a call, a node id or an @label) or an internet address.
struct AliasMember {
	std::string dst;                           // as sent: CALL, CALL-2, @HQ, name@example.org
	std::string kind;                          // call, label, inet
	std::string via;                           // the aliases it came through: "@NETS" or "@NETS > @NM"
};
struct AliasExpansion {
	bool found = false;
	std::string owner;
	std::vector<AliasMember> members;
	std::vector<std::string> notes;            // loops, limits, unknown names
};
std::string alias_member_norm(const std::string &m, std::string &err);   // one member as written: normalised, or "" and why
std::string node_base_call(const std::string &node);                    // "N0GQ-2" -> "N0GQ" (a node id's call)

class Nodes {
public:
	std::string root, me, dir;                 // the sync root; this station; ROOT/.hf-sync/nodes
	// The training network this station is in ("" = real; docs/md/training.md): its records carry it (envelope and
	// body, signed), and a record of another network (at a real station: of any training network) is refused
	std::string net;
	std::string key_file;                      // the node key (base64 of the 32-byte secret, mode 0600); default dir/node.key
	// "node": {"event": new|changed|renewed|expired|removed|refused|key_changed|rotated|revoked|trusted|issued, "call", "detail", ...}
	// "info": {"text"}
	std::function<void(const std::string &kind, const std::string &json)> emit;
	std::function<double()> clock;             // UTC seconds (tests set it); unset: time(nullptr)
	std::string stats_path, book_path;         // the transports' measurements and address book (route.hpp own_links)
	// The internet reach (reach.hpp): ours, for our record (a relay offered adds the label @RELAY), and, after each pass,
	// every other station's from its valid record (call -> reach), for the transports
	std::function<signum::transport::NodeReach()> own_reach;
	std::function<void(std::map<std::string, signum::transport::NodeReach>)> on_reach;
	// after each pass: the positions every other station's routable record carries
	std::function<void(std::vector<NodePos>)> on_positions;

	// config.json (the API edits parts of it)
	double valid_s = 7 * 86400;                // a record's validity
	double renew_s = 86400;                    // reissued this often even if nothing changed
	double min_interval_s = 600;               // at most one record per this long (a change waits), except key events
	double grace_s = 7 * 86400;                // an expired record is shown this long, then removed
	double key_grace_s = 30 * 86400;           // a key rotated away still verifies bundles signed before the rotation
	                                           // this long (key_grace_days; the longest default bundle lifetime)
	std::vector<std::string> services;
	std::vector<std::string> fixed_services;   // offered by the station's services while they run (gateway.hpp): never saved
	std::map<std::string, std::vector<std::string>> controlled;   // label -> authorities (calls, whose pinned key counts, or base64 keys)
	std::vector<NodeGrant> grants;             // grants for labels this station holds
	bool share_position = true;

	// This station's position as it sends it (the program sets it; position.md): have = false says nothing.
	struct Pos { bool have = false; double lat = 0, lon = 0; std::string prec, grid; } pos;

	Nodes(std::string root_, std::string mycall, std::string key_path = "");

	// One pass: take in what peers wrote, check, pin, accept; issue our own record when due; expire; write each peer's
	// summary and what it lacks. labels / groups: what this station holds (the bundle layer's config).
	void process(const std::set<std::string> &labels, const std::set<std::string> &groups);

	LabelView label(const std::string &name) const;   // name without the @, upper case
	std::vector<std::string> neighbours(const std::string &call) const;   // the links its valid record lists
	std::vector<std::string> calls() const;          // every station a record is held for (ours included)
	bool routable(const std::string &call) const;    // a valid, unrevoked, trusted record
	SignerKeys signer(const std::string &call) const;   // the keys to check its bundles against
	const NodeRecord *record(const std::string &call) const;
	std::string state(const std::string &call) const;   // valid, expired, revoked, refused, "" (unknown)

	std::string list_json() const;
	std::string other_flavor_json() const;     // stations whose records were refused for their flavor (compatibility.md)
	std::string config_json() const;
	// A person accepts the key a refused record carries (a key change without the old key's signature). "" = done.
	std::string trust(const std::string &call);
	// As this station (the label's authority): a grant for `call` (holder: its node key, base64; "" = its pinned key).
	std::string make_grant(const std::string &label, const std::string &call, const std::string &holder, double days, bool group, std::string &out);
	std::string add_grant(const std::string &json_text);   // a grant for this station's labels
	std::string set_services(const std::vector<std::string> &s);
	std::string set_controlled(const std::string &label, const std::vector<std::string> &auth);   // auth empty: uncontrolled
	// Our key: rotate (a new key, announced signed by the old one: taken at once), revoke (the key is withdrawn by a
	// revocation signed by itself, which floods on its own, and a new key is made: others accept it by hand).
	std::string rotate_key();
	std::string revoke(const std::string &why);
	const ed25519::Pub &pub() const { return pub_; }
	// The node key, for what the station signs besides its record (the space-weather bulletin): false when there is none
	bool node_key(ed25519::Seed &seed, ed25519::Pub &pub) const { if (!have_key_) return false; seed = seed_; pub = pub_; return true; }
	// The key bundles are signed with: the node key, or, for the hand-over after a rotation (while our records carry
	// the old key's statement), the old one. false when there is none.
	bool bundle_key(ed25519::Seed &seed, ed25519::Pub &pub) const;
	void force_issue() { force_ = true; }      // reissue at the next pass (a change the pass cannot see)

	// ---- one call, several nodes (docs/md/nodes.md "One call, several nodes")
	std::string call_key_file;                 // the call key (default: beside the node key, call.key)
	std::string home;                          // our setting of the call's mail home ("" = none), and when it was set
	double home_t = 0;
	CallView call_view(const std::string &call) const;   // a bare call's proven nodes and its mail home
	std::string operator_of(const std::string &node) const;   // the call a node proves it belongs to, else the node itself
	bool op_proven(const NodeRecord &r) const;   // the record's call-key statement checks against the call key pinned here
	bool have_call_key() const { return have_ck_; }
	std::string call_key_fp() const;
	std::string make_call_key();               // make this call's key here (the first node of a call)
	std::string export_call_key(std::string &out) const;   // its text, to copy to the call's other nodes (a secret)
	std::string import_call_key(const std::string &text);
	std::string forget_call_key();
	std::string set_home(const std::string &node);   // "" = no mail home
	std::string save_config();                 // config.json as it is now ("" = written)

	// ---- post offices (docs/md/postoffice.md; postoffice.cpp)
	std::vector<std::string> po;               // the post offices this station names (primary, backup), and when set
	double po_t = 0;
	PoOffer po_offer;                          // what this station offers as a post office (off by default)
	std::string set_post_offices(const std::vector<std::string> &offices);   // [] = none
	std::string set_po_offer(const PoOffer &o);
	// A destination's post offices: those its record names that serve it too (both signed). Empty offices: its mail
	// is not redirected. A bare call with several nodes: the setting of its mail home (else the newest of its nodes').
	PoView post_office(const std::string &dst) const;
	std::vector<std::string> po_users() const;   // (at an office) the stations that name it and that it serves
	std::string po_json() const;               // this station's side: what it names, what it offers, its users

	// ---- the watch plan (docs/md/nodes.md "The watch plan"): what our record's "w" says, merged in this order (the
	// first of duplicates kept, at most NODE_WATCH_MAX: what is past that is dropped, the schedule's first, and said)
	std::vector<std::string> watch_lines;      // declared by a person (config.json "watch": the GUI, node_watch)
	std::vector<NodeWatch> fixed_watch;        // declared by --watch / the settings file: never saved
	std::vector<NodeWatch> auto_watch;         // the program's: the external modems (x), then the active schedule (s)
	std::string set_watch(const std::vector<std::string> &lines);   // "" = taken and saved, else the first line that does not read
	// {"listen":bool,"modems":[entries],"sched":[entries]} (the front end, now and then): "" = taken
	std::string set_auto_watch(const std::string &json);
	std::vector<NodeWatch> own_watch(size_t &dropped) const;
	std::string watch_json() const;            // the list's "watch": declared, fixed, auto, carried, dropped

	// ---- areas (docs/md/routing.md "Areas and the backbone"; areas.cpp)
	std::string area;                          // config.json "area" ("" = none: the flat mesh, as before)
	bool backbone = false;                     // config.json "backbone"
	std::string fixed_area;                    // --area / the settings file: wins for the run, never saved ("-": none)
	int fixed_backbone = -1;                   // --backbone on|off: 1 / 0 for the run; -1 = the saved setting
	double area_valid_s = 3 * 86400;           // an area summary's validity (renewed daily, or at a change)
	double active_s = 48 * 3600;               // on the active list and seen within this long: "active" (shown)
	std::string kind;                          // config.json "kind": how this station is operated (letters; "" = not said)
	std::string fixed_kind;                    // --station-kind: for the run, never saved ("-": none; "" = the saved one)
	std::string my_kind() const { return fixed_kind.empty() ? kind : fixed_kind == "-" ? std::string() : fixed_kind; }
	std::string set_kind(const std::string &spec);   // the API: saved; "" = taken
	bool emergency_power = false;              // config.json "emergency_power": backup power available in an outage (nodes.md)
	int fixed_power = -1;                      // --emergency-power yes|no: for the run, never saved (-1: the saved one)
	bool my_power() const { return fixed_power >= 0 ? fixed_power == 1 : emergency_power; }
	std::string record_kd() const { return my_kind() + (my_power() ? "e" : ""); }   // the letters our record carries
	std::string set_power(bool on);            // the API: saved; "" = taken
	std::string my_area() const;               // this station's area ("" = none)
	bool my_backbone() const;                  // a backbone node (only with an area)
	std::string set_area(const std::string &area, bool backbone);   // the API: saved; "" = taken
	// Is the record of `call` (body b) passed to `peer`? No area: everywhere (as before). Else only within its area,
	// and a backbone node's among backbone nodes; our own record always (a neighbour learns our area from it).
	bool in_scope(const NodeBody &b, const std::string &call, const std::string &peer) const;
	std::map<std::string, ActiveEntry> active() const;   // the active list: every station some area summary lists
	std::string area_of(const std::string &call) const;   // its record's area if held, else the active list's; "" unknown
	// Where a bundle for a station of another area goes next (routing.md "Areas and the backbone"): a backbone node
	// routes to the destination area's backbone nodes, any other node to its own area's backbone nodes. Empty: not an
	// area route (no area here, the destination's area unknown or ours), with `why` set when the area is known but no
	// way to it is (no backbone node of it held).
	std::vector<std::string> area_gateways(const std::string &dst_area, std::string &why) const;
	std::vector<std::string> backbone_nodes(const std::string &area) const;   // routable records: backbone and of that area
	// Where `call` was last seen: the station with the newest contact with it, from the links of the records held here
	// (both ends), this station's own contacts and the active list (members and visitors). false: not known.
	bool last_seen(const std::string &call, std::string &at, int64_t &t) const;
	StageView stage_view(const std::string &call) const;   // (docs/md/routing.md "Portable and mobile destinations")
	std::string areas_json() const;            // node_list "areas": ours, the backbone, the summaries, the active list

	// ---- aliases (docs/md/nodes.md "Aliases")
	double alias_valid_s = 30 * 86400;         // an alias's validity, renewed every alias_renew_s while its node runs
	double alias_renew_s = 10 * 86400;
	AliasExpansion expand(const std::string &name) const;   // "@NETS" or "NETS": its members, recursively
	bool is_alias(const std::string &name) const;            // a valid alias of that name is held
	std::string alias_set(const std::string &name, const std::vector<std::string> &members, const std::string &desc);
	std::string alias_delete(const std::string &name);
	std::string alias_trust(const std::string &name);   // a person accepts an alias of a new owner (refused) by hand
	std::string aliases_json() const;

	void load();
	void load_config();
	void save();

private:
	struct Held {
		NodeRecord rec;
		std::string from;                      // the peer it came from ("" = ours)
		double recv = 0;                       // when it was taken in (our clock)
		bool told_expired = false;
	};
	struct Pin {
		std::string key;                       // base64
		std::string how;                       // tofu, manual, rotated, own; unsigned (from an unsigned record, or any
		                                       // record in a build without signing: a claim, not a proof)
		double since = 0;
		bool revoked = false;
		std::vector<std::string> old;          // keys it had before (rotated away or revoked)
		std::map<std::string, double> rotated; // a key rotated away (the new record signed over by it) -> when: it
		                                       // still verifies bundles signed before then, for key_grace_s; never revoked
	};
	struct Refused { std::string why, key; double t = 0; };

	std::map<std::string, Held> held_;         // call -> the newest record held
	std::map<std::string, Held> revs_;         // call -> a revocation (flooded beside the record, until it expires)
	std::map<std::string, Pin> pins_;
	std::map<std::string, Refused> refused_;   // call -> the last refused record (refused/<call>.rec)
	struct Other { std::string flavor, why, from; int64_t seq = 0; double t = 0; };
	std::map<std::string, Other> other_;       // call -> its newest record refused for its flavor (not routed to)
	std::map<std::string, std::string> seen_files_;   // path -> content hash already taken in (this run)
	struct AHeld {
		AliasRecord rec;
		std::string from;
		double recv = 0;
		bool told_expired = false;
	};
	struct SHeld { AreaSum s; std::string from; double recv = 0; };
	std::map<std::string, SHeld> sums_;        // backbone node -> its newest area summary held (areas.cpp)
	std::map<std::string, std::string> sum_told_;   // backbone node -> the last refusal said (once per reason)
	struct APin { std::string owner; double since = 0; };
	std::map<std::string, AHeld> aliases_;     // name -> the newest definition held
	std::map<std::string, APin> apins_;        // name -> its owner (first claim)
	std::map<std::string, Refused> arefused_;  // name -> a definition by another owner, refused (why, owner in `key`)
	ed25519::Seed ck_seed_{};
	ed25519::Pub ck_pub_{};
	bool have_ck_ = false;
	std::map<std::string, std::string> op_told_;   // node -> the call key it claimed that was not taken (told once)
	std::map<std::string, double> drop_told_;  // call -> when a rate-limited record was last reported
	size_t watch_told_ = 0;                    // the watch entries dropped, as last said
	ed25519::Seed seed_{};
	ed25519::Pub pub_{};
	bool have_key_ = false;
	std::string rot_prev_, rot_sig_;           // a pending rotation statement (base64) and until when it is carried
	double rot_until_ = 0;
	bool force_ = false, dirty_ = false;
	mutable double now_ = 0;                   // (the pass's clock; list_json reads the clock again)

	double now() const;
	std::vector<std::string> peers() const;
	bool load_key();
	bool save_key(const std::string &path, const ed25519::Seed &s) const;
	std::string authority_key(const std::string &a) const;   // a call's pinned key or a base64 key
	bool label_granted(const NodeRecord &r, const std::string &label, bool &group) const;
	bool forwardable(const Held &h) const;
	void ev(const std::string &event, const std::string &call, const std::string &detail, const std::string &extra = "");
	void ingest(const std::string &peer);
	void take(const std::string &peer, const std::string &bytes, const std::string &file);
	void refuse(const NodeRecord &r, const std::string &peer, const std::string &why, bool key_change);
	void accept(const NodeRecord &r, const std::string &peer, const std::string &how);
	NodeBody own_body(const std::set<std::string> &labels, const std::set<std::string> &groups) const;
	void issue(const NodeBody &b);
	void store_rec(const std::string &sub, const std::string &call, const NodeRecord &r);
	void on_revocation(const NodeRecord &r, const std::string &peer);
	void housekeeping();
	void flood();
	std::string summary() const;
	bool speaks(const std::string &peer, bool &handed_ours) const;
	bool key_retired(const std::string &call, const std::string &key) const;
	std::string held_json(const std::string &call, const Held &h) const;
	// aliases.cpp
	bool load_call_key();
	void load_aliases();
	void save_aliases();
	void ingest_aliases(const std::string &peer);
	void take_alias(const std::string &peer, const std::string &bytes, const std::string &file);
	std::string issue_alias(const std::string &name, const std::vector<std::string> &members, const std::string &desc, bool deleted, bool renewal);
	void renew_aliases();
	void alias_housekeeping();
	bool alias_valid(const std::string &name) const;
	void expand_into(const std::string &name, std::vector<std::string> &stack, AliasExpansion &x) const;
	void op_check(const NodeRecord &r, const std::string &peer);   // pin a call key on first use, tell a mismatch once
	// areas.cpp
	bool areas_on() const;                     // this station uses areas (an area set, or summaries held): it says "+areas"
	void load_areas();
	void ingest_areas(const std::string &peer);
	void take_area(const std::string &peer, const std::string &bytes, const std::string &file);
	void issue_area();
	void area_housekeeping();
	// postoffice.cpp
	bool po_serves(const PoOffer &o, const std::string &user, const NodeBody *ub) const;
	std::string my_operator() const;
};

}  // namespace hfsync
