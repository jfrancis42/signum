// bundle.hpp: store-and-forward on top of sync (docs/md/bundles.md). A bundle is one immutable file: a small
// versioned header (format 2: compact binary; format 1: JSON, still read and passed on as it is) and the payload. Bundles travel as ordinary files in each peer folder's
// `.signum/out/<SENDER>/`, so sync (and hf-sync, which only carries them) needs nothing new; this layer sits above
// sync's sessions and never knows which transport carried a hop.
//
//   ROOT/<PEER>/.signum/out/<ME>/<class>-<id12>.sgb  what this station hands to PEER (the peer's copy of the
//                                                    folder has it after a sync; PEER deletes it once stored)
//   ROOT/<PEER>/.signum/out/<PEER>/...               what PEER handed to this station (read, stored, deleted)
//   ROOT/<PEER>/to/<CALL>/...                        files dropped here become bundles for CALL (moved out)
//   ROOT/<PEER>/.../.signum-dest                     a folder whose files go to the listed destinations
//   ROOT/inbox/<KIND>/<SOURCE>/...                   what arrived for this station, KIND by the bundle's type:
//                                                    messages (msg), mail, forms (form, fill), files (the rest)
//   ROOT/sent/<DEST>/...                             the originals of to/ files (local, never synced)
//   ROOT/.hf-sync/bundles/                           this station's store: store/, index.json, config.json,
//                                                    chunks/, bad/
// (The whole tree, which of it is synced and which is local: layout.hpp, docs/md/sync.md "Folder layout".)
//
// Hop by hop: each station picks the next hop from its own view (choose: a static route for the destination, else
// the router's earliest expected delivery over the network map (route.hpp), else the "*" route, else hold); the path
// vector and the hop limit stop loops. Custody: a station keeps a bundle until the next hop has stored it, which
// that station says by deleting the handed file (the deletion comes back with the next sync; older stations sent a
// custody bundle back, still understood). The source keeps its copy until the destination's receipt
// (one receipt bundle acknowledges many) or expiry. No custody from the next hop (or no receipt, at the source) by
// twice the router's expected time: sent again, by another next hop if there is one (the destination drops
// duplicates by id).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "checks.hpp"
#include "folder.hpp"
#include "layout.hpp"
#include "nodes.hpp"
#include "../util/json_mini.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hfsync {

inline const char *BUNDLE_MAGIC = "SGNB";     // 4 bytes, then the format byte
constexpr int BUNDLE_FORMAT = 3;              // the newest format: the compact header with a destination SET (docs/md/bundles.md
                                              // "One bundle for many destinations"); written only for a bundle with more
                                              // than one destination, so every other bundle stays byte for byte format 2
constexpr int BUNDLE_FORMAT_ONE = 2;          // the compact binary header, one destination: what most bundles are written in
constexpr int BUNDLE_FORMAT_JSON = 1;         // the JSON header: read, and a bundle held in it is passed on in it
constexpr int BUNDLE_HEADER_V = 1;            // the header's schema ("v"): newer ones are read, unknown keys kept
constexpr int64_t BUNDLE_EPOCH = 1767225600;  // format 2's created: u32 seconds since 2026-01-01 00:00 UTC
constexpr size_t BUNDLE_NAME_ID = 12;         // hex digits of the id in a bundle's file name (48 bits; the full id
                                              // when two queued for one neighbour would share them)
#define SIGNUM_BUNDLE_FMT2 1
inline const char *BUNDLE_EXT = ".sgb";
inline const char *BUNDLE_STATUS_EXT = ".signum-status";
inline const char *BUNDLE_INBOX = "inbox";

// (The sync ignore rules this layer adds to every folder, bundle_ignore(), are in checks.hpp.)

// A folder under the sync root that is a peer's folder (not inbox/, sent/ or maps/, not a dot-folder).
inline bool is_peer_dir_name(const std::string &n) { return !n.empty() && n[0] != '.' && !layout::is_local_name(n); }

struct BundleHeader {
	int v = BUNDLE_HEADER_V;
	std::string id;                       // 32 hex: SHA-256 over the fields that never change (bundle_id)
	std::string src;                      // the source call
	std::vector<std::string> dst;         // destinations: call signs or @labels (formats 1 and 2: exactly one; format 3:
	                                      // the whole destination set, 2-255, in the id and the signature as it was made)
	// Format 3: which of dst THIS copy carries (bit i of byte i/8: dst[i]); "" = all. Not in the id or the signature: a
	// station splits a bundle where the routes to its destinations diverge, one copy per next hop, each copy with the
	// destinations that lie that way (docs/md/bundles.md "One bundle for many destinations"). Tag 10.
	std::string dmask;
	// Staging for a portable or mobile destination (docs/md/routing.md "Portable and mobile destinations"): the station
	// this copy is staged at (it waits there until the destination syncs with it: tag 11) and every staging station
	// (tag 12: the destination withdraws the other copies when it takes one). Not in the id or the signature. "" = none.
	std::string stage_at;
	std::vector<std::string> stage_set;
	std::string type = "file";            // file, msg, mail, receipt, custody, ... (unknown types: delivered as files)
	int prio = 4;                         // class 0-6 (checks.hpp, docs/md/sync.md "Priority")
	int64_t created = 0, expires = 0;     // UTC seconds
	int hops = 8;                         // hop limit: the path may hold at most this many stations
	std::vector<std::string> path;        // the stations it has passed, the source first (changes at each hop)
	int64_t size = 0;                     // payload bytes
	std::string hash;                     // the payload's SHA-256, 32 hex
	std::string name;                     // a file's name (relative path, '/'-separated) or ""
	std::string key;                      // supersede key ("" = none): a newer bundle with the same key, source
	                                      // and destination replaces an older one still queued
	std::string nonce;                    // 8 hex, random: two identical messages in one second differ
	int chunk = 0, chunks = 1;            // this chunk's index and the count
	std::string whole_hash;               // with chunks > 1: the whole file's hash and size
	int64_t whole_size = 0;
	std::string sig;                      // the source's signature (bundle_sign): 1 byte, the scheme (1 = Ed25519 by the
	                                      // node key), then 64 bytes; the 1 byte 0 alone: UNSIGNED, said so (a build
	                                      // without signing, signing.hpp); "" = unsigned (an older station, a "wx" bulletin)
	std::map<std::string, std::string> extra;   // other header keys (JSON text): inet, grp, gid, and unknown ones (a newer schema)
	int fmt = BUNDLE_FORMAT;              // the format it is written in: as read (a station passes a bundle on in the
	                                      // format it came in), 2 for a new one
	std::vector<std::pair<uint32_t, std::string>> tags;   // format 2 tags this station does not know: kept, passed on

	std::string json() const;
	bool from_json(const jsonm::Value &v, std::string &err);
	std::string compute_id() const;
	std::string file_name() const;        // "<class>-<id12>.sgb": sync sends by class, then smallest
	// The destination this copy is for: its first carried one (a copy that carries one destination of a set behaves as a
	// bundle for that one destination everywhere: routing, post offices, receipts, the inbox)
	std::string dest() const;
	bool multi() const { return dst.size() > 1; }              // a destination set (format 3)
	std::vector<std::string> carried() const;                  // the destinations this copy carries (dmask over dst)
	void carry(const std::vector<std::string> &d);             // set dmask: these of dst ("" when all)
	bool carries(const std::string &d) const;
	std::string dest_text() const;                             // "N0CCC", "N0CCC, N0DDD", "N0CCC and 4 more"
	bool never() const { return bundle_never(created, expires); }   // kept until delivered or cancelled (expiry.hpp)
	bool inet_ok() const { auto it = extra.find("inet"); return it != extra.end() && it->second == "true"; }   // the sender allowed the internet
};

struct Bundle {
	BundleHeader h;
	std::string payload;
	// What this station found checking the signature (never sent): "verified", "unsigned" (none, or, in a build
	// without signing, any: nothing is checked), "unknown" (no key for the source here yet), "bad"; "" = not checked
	// (no network map attached). Handlers read it (the mail gateway of a signing build sends only "verified").
	std::string trust;
};

// Signatures (docs/md/bundles.md "Signatures"). The source signs, with its node key (Ed25519, nodes.hpp), what never
// changes on the way: "signum-bundle-v1\n", the id's fields (source, destination, type, created, expires, nonce, the
// payload's hash, chunk, supersede key, the whole file's hash, name), the payload's full SHA-256, and the sender's
// own flags (inet, grp, gid). Not the path, the hop limit or the class (stations change them) or unknown keys.
constexpr int BUNDLE_SIG_NONE = 0;            // the scheme "none": the source signs nothing (a build without signing);
                                              // the signature field is this one byte (docs/md/signing.md)
constexpr int BUNDLE_SIG_ED25519 = 1;         // the signature's first byte: the scheme
constexpr size_t BUNDLE_SIG_BYTES = 65;       // scheme + 64
inline bool bundle_is_signed(const BundleHeader &h) { return !h.sig.empty() && (unsigned char)h.sig[0] != BUNDLE_SIG_NONE; }
std::string bundle_signed_bytes(const BundleHeader &h, const std::string &payload);
void bundle_sign(Bundle &b, const ed25519::Seed &seed, const ed25519::Pub &pub);
// Against the keys the source may have signed with (Nodes::signer): "verified", "unsigned", "unknown" or "bad";
// why: the sentence for anything but verified.
std::string bundle_check(const Bundle &b, const SignerKeys &k, std::string &why);
// The training network a bundle belongs to ("" = the real network; docs/md/training.md): header key "net" (format 2
// tag 8), signed with the rest. A station takes in only bundles of its own network.
std::string bundle_net(const BundleHeader &h);
// Types signed some other way, so the header carries no signature: the space-weather bulletin ("wx") signs its payload.
inline bool bundle_signed_inside(const std::string &type) { return type == "wx"; }

// In b.h.fmt: format 2, unless a value does not fit it (then format 1, which holds anything); format 1 if asked.
std::string bundle_encode(const Bundle &b);
// Format 1 or 2: the id is recomputed from the header and the payload (format 2 carries no id, size or hash: they
// follow from the rest) and checked.
bool bundle_decode(const std::string &bytes, Bundle &b, std::string &err);
// A receipt bundle's payload (type receipt): compact binary (byte 1, then each id's first 8 bytes, the status, the
// time, a reason when not delivered); JSON from older stations is read too. Encode: 32-hex ids; decode: 16-hex
// prefixes (32 hex from JSON). at: the station that delivered (JSON only; "" = the receipt's source).
// m: for a bundle with a destination set, the destinations the entry is about (receipt format 2: the members follow the
// status; a member's own receipt names itself, a relay's failure names the copy's members). Empty: the whole bundle.
struct BundleReceipt { std::string id, status, why; int64_t t = 0; std::vector<std::string> m; };
constexpr int BUNDLE_RECEIPT_FORMAT = 2;      // the first byte of a receipt's payload when an entry names members (1 otherwise)
// A receipt status besides delivered and failed: the bundle was refused because its signature did not check (or it
// had none where one is required). Not final at a source that signed the bundle: the same id with a stripped or
// changed signature is someone else's copy, so the source sends again (bundles.md "Signatures").
inline const char *BUNDLE_SIGFAIL = "sigfail";
std::string bundle_receipts_encode(const std::vector<BundleReceipt> &v, int64_t created);
bool bundle_receipts_decode(const std::string &payload, int64_t created, std::vector<BundleReceipt> &v, std::string &at);
std::string bundle_payload_hash(const std::string &p);
// Split into chunks of at most max_payload bytes (one bundle each: their own ids, chunk i/n, the whole's hash).
std::vector<Bundle> bundle_split(const Bundle &whole, int64_t max_payload);
// Put chunks back together (any order); checks the count, the pieces and the whole hash.
bool bundle_join(std::vector<Bundle> parts, Bundle &whole, std::string &err);
int64_t bundle_lifetime(int prio);    // default lifetime by class (seconds)
// When it expires, for people: "2026-12-31 18:00Z", or "never" (expiry.hpp: kept until delivered or cancelled)
std::string bundle_expiry_text(const BundleHeader &h);
// An expiry as a person writes it (expiry.hpp: "23h", "2026-12-31T18:00Z", "never") into a ttl for submit (seconds,
// BUNDLE_TTL_NEVER; "" = the class's lifetime: 0). "" = fine, else why not.
std::string bundle_expire_ttl(const std::string &expire, double now, int64_t &ttl);
// A destination as written by a person: CALL (upper case, A-Z 0-9 / -) or @label. "" = not valid (err says why).
std::string bundle_norm_dest(const std::string &d, std::string &err);
std::string json_value_text(const jsonm::Value &v);   // a parsed value back to JSON text
// A JSON string that keeps every byte (0x80-0xFF as they are, not \u00XX): the header, the index, requests.
std::string json_quote_bytes(const std::string &s);

// Types that never ask for a receipt: broadcast data a newer copy replaces (the space-weather bulletin, "wx"). Custody
// still works hop by hop; the source does not wait for, or resend on, a missing receipt, and no member sends one.
// Software updates (updates.hpp: "upd" the manifest, "upp" a package's piece, "upq" a request for pieces) ask for none
// either: a newer manifest replaces the old one, and a missing piece is asked for again.
// Post offices (docs/md/postoffice.md): a header key "po" (format 2 tag 9, one byte; format 1 "po": the number), not
// signed (it changes on the way, like the path): DIRECT, the sender's fallback (no post office could be reached in
// time: every station routes it to the destination itself); REPLICA, a copy one post office hands to the user's
// other post office (it sends no "held" receipt and makes no copy of its own).
constexpr int BUNDLE_PO_DIRECT = 1, BUNDLE_PO_REPLICA = 2;
int bundle_po_flags(const BundleHeader &h);
void bundle_set_po_flags(BundleHeader &h, int flags);   // 0 removes the key
// The receipt statuses a post office sends besides delivered and failed (code 2 with the name, so an older station
// reads them as "another status"): HELD, it took custody for the user's mailbox (to the source: not final);
// COLLECTED, the user took it from one post office (to the user's other post office: its copy goes).
inline const char *BUNDLE_HELD = "held";
inline const char *BUNDLE_COLLECTED = "collected";
// The receipt status a station sends when it dropped a bundle because the router expects it to arrive after it expires
// ("would arrive too late", docs/md/bundles.md "Expiry"): the source marks it expired, with the reason (an older source
// reads it as another status: failed, with the reason).
inline const char *BUNDLE_LATE = "late";
// The receipt statuses of staging (docs/md/routing.md "Portable and mobile destinations"): STAGED, a backbone node of the
// destination's area staged copies (to the source: not final; why names the staging stations); TAKEN, the destination
// took a staged copy at another station (to each other staging station: its copy goes).
inline const char *BUNDLE_STAGED = "staged";
inline const char *BUNDLE_TAKEN = "taken";

inline bool bundle_no_receipt(const std::string &type) { return type == "wx" || type == "upd" || type == "upp" || type == "upq"; }

// What this station knows about one bundle.
struct BundleRec {
	BundleHeader h;                       // as held here (the path includes this station)
	std::string role;                     // source (made here), transit (passing through), dest (for this
	                                      // station), control (a custody note to a neighbour)
	std::string status;                   // queued, held, handed, custody, delivered, received, expired, failed,
	                                      // superseded, dropped
	std::string detail;                   // the human sentence for the status
	std::string hop;                      // the next hop its copy is queued for / was handed to
	std::vector<std::string> tried;       // every next hop used
	std::vector<std::string> late;        // next hops that did not take it in time: avoided for it while another way exists
	std::string custody;                  // the station that took custody from this one
	double placed = 0, done = 0, updated = 0;   // queued at hop, reached a final status, last change (UTC s)
	std::string origin;                   // source: "PEER/to/CALL/name" or "PEER/dir/name" (.signum-dest) or "api"
	std::string original;                 // source of a to/ file: where its original is kept now
	std::string statusf;                  // source: its status file, relative to the root ("" = none)
	std::string outn;                     // its copy's file name in the next hop's out folder ("" = legacy: class-id.sgb)
	bool stored = false;                  // store/<id>.sgb exists
	int resends = 0;
	// the route when it was placed (route.hpp): expected custody at the next hop and arrival at the destination
	// (UTC s), the expected time back for the receipt (s), the path ("TESTB rf-ip", ...), why it waits
	double eta = 0, hop_eta = 0, back_s = 0;
	std::vector<std::string> route;
	bool internet = false;
	// The signature: at a destination or a transit station, the bundle's own (Bundle::trust); at the source, the
	// receipt's: "verified" when the destination (or a holder of its label) signed it. "" = not checked
	std::string sig;
	std::string sig_why;                  // why not verified
	bool group = false;                   // source of a group label: the parent (never sent itself); its copies carry the members
	std::map<std::string, std::string> members;   // group parent: member -> the copy's bundle id (one copy, a destination set, for
	                                              // the members known at once; another for members that appear later)
	// A destination set (format 3, docs/md/bundles.md "One bundle for many destinations"). key: this record's key in the
	// index (the id; a second copy of the same bundle here: "<id>.<n>"). mstat: at the source, each carried member's
	// status and the sentence (delivered, failed, expired, staged ...; absent: on its way). split: how this station split
	// it ("split here: 2 via A, 3 via B").
	std::string key;
	std::map<std::string, std::pair<std::string, std::string>> mstat;
	std::string split;
	// Post offices (docs/md/postoffice.md). po: the post office it was sent toward (the destination's, or, at the
	// source, this station's own as its smart host). At a post office: mbox, the user whose mailbox holds it, and
	// since when (mbox_t: the retention counts from then); replica, it came as the other post office's copy; rep, the
	// user's other post office this station copies it to, rep_st "" (not yet), queued, done; rep_outn its file name.
	std::string po, mbox, rep, rep_st, rep_outn;
	double mbox_t = 0;
	bool replica = false;

	bool final_() const { return status == "delivered" || status == "expired" || status == "failed" || status == "superseded" || status == "dropped" ||
		                         status == "withdrawn" || status == "merged" || (status == "custody" && !stored); }
	bool wants_receipt() const { return h.type != "receipt" && h.type != "custody" && !bundle_no_receipt(h.type); }
	std::string json() const;             // for the GUI / API
};

class Bundles {
public:
	std::string root, me;                 // the sync root; this station's call (upper case)
	// The training network this station is in ("" = real; docs/md/training.md): every bundle made here carries it, and
	// a bundle of another network (or, at a real station, of any training network) is refused, moved to bad/
	std::string net;
	std::string dir;                      // ROOT/.hf-sync/bundles
	// "bundle" (a status change: one record), "message" (a msg bundle delivered here), "info" ({text})
	std::function<void(const std::string &kind, const std::string &json)> emit;
	// A next-hop choice: hop ("" = hold, me = deliver here), and what the router expects (0 = no estimate).
	struct HopChoice {
		std::string hop, why;             // why: the reason when it holds, or how the hop was chosen
		double eta = 0, hop_eta = 0, back_s = 0;   // arrival at the destination, custody at the hop (UTC s); receipt back (s)
		std::vector<std::string> route;   // "TESTB rf-ip", "TESTD signum"
		bool internet = false;
		std::string po;                   // sent toward this post office (docs/md/postoffice.md)
		std::string mbox;                 // this station is the destination's post office: the user's mailbox
	};
	// Pluggable next hop for tests: "" = hold, me = deliver here (wins over everything when set).
	std::function<std::string(const std::string &dst, const std::vector<std::string> &path)> next_hop_fn;
	// The router (route.hpp Routing::choose), when there is a network map. Unset: a direct peer, else the "*" route.
	std::function<HopChoice(const BundleHeader &h, const std::vector<std::string> &path)> route_fn;
	// The network map (nodes.hpp), when there is one: who holds a label (and is it a group).
	std::function<LabelView(const std::string &label)> label_view;
	// A call with several nodes (nodes.hpp CallView): a bundle for the bare call is delivered at its mail home (or, with
	// none, at whichever of its nodes it reaches), and a receipt from any of its nodes counts as the call's.
	std::function<CallView(const std::string &call)> call_view;
	// Post offices (nodes.hpp PoView, docs/md/postoffice.md): a destination's post offices (both sides signed), and
	// what this station offers as one. Unset: no post offices.
	std::function<PoView(const std::string &dst)> po_view;
	std::function<PoOffer()> po_offer;
	// Pluggable choice among an anycast label's holders: returns the NEXT HOP toward the chosen holder ("" = none now).
	// Unset: the router picks the holder with the earliest expected delivery (route.hpp).
	std::function<std::string(const std::string &label, const LabelView &lv, const std::vector<std::string> &path)> anycast_fn;
	// Delivery hooks per type (forms, mail, wx). Return "" when delivered, else why not (the bundle fails). A handler
	// may set handler_note: it goes with the delivered receipt ("delivered at G ... (sent to the internet ...)").
	std::map<std::string, std::function<std::string(const Bundle &, const std::string &inbox_dir)>> handlers;
	std::string handler_note;
	// Signatures (bundle_attach_keys sets both from the network map). sign_key: this station's node key (false = none:
	// its bundles go unsigned). signer: the keys a source may have signed with (unset: nothing is checked).
	std::function<bool(ed25519::Seed &, ed25519::Pub &)> sign_key;
	std::function<SignerKeys(const std::string &call)> signer;
	// Bundles that must be "verified" before they are delivered here, per type (the mail gateway: outbound mail). An
	// unknown key waits (held, checked again every pass until it expires); an unsigned one is refused.
	std::map<std::string, std::function<bool(const BundleHeader &)>> must_verify;
	// Checks a station makes before it PASSES a bundle of this type on (updates.hpp: a software update is never
	// forwarded unless it verifies here). "" = pass it on; else why not: dropped here, not forwarded, an info event.
	std::map<std::string, std::function<std::string(const Bundle &)>> transit_check;
	std::function<double()> clock;        // UTC seconds (tests set it); unset: time(nullptr)

	// config.json: {"routes":{"CALL":"HOP","@label":"HOP","*":"HOP"},"labels":["HQ"],"expected_s":21600,"hop_limit":8}
	std::map<std::string, std::string> routes;
	std::set<std::string> labels;         // labels this station holds (upper case, without @): anycast
	std::set<std::string> groups;         // group labels this station is a member of (every member gets a copy)
	// Labels this station's services hold (gateway.hpp: @INTERNET, @SPACEWX) while they run: always held, never
	// written to config.json (a station whose gateway is switched off must not keep the label)
	std::set<std::string> fixed_labels, fixed_groups;
	void add_fixed();                     // the fixed ones into labels / groups (load_config does it too)
	double expected_s = 6 * 3600;         // with no router estimate: no custody / receipt by twice this: send again
	double resend_min_s = 600;            // with the router's estimate: the wait is twice its expected time, at least this
	double resend_max_s = 7 * 86400;      // and at most this (doubled again at each resend of the same bundle, up to 16x)
	int internet_min_class = 5;           // the classes the internet may carry (only where an RF path exists too)
	// config.json "late_drop": a bundle the router expects to arrive after it expires is dropped at once, and its sender
	// told "would arrive too late" (no airtime on it); false: it waits for a faster way until it expires
	bool late_drop = true;
	int hop_limit = 8;
	// Post offices (config.json "po_smarthost", "po_fallback", "po_fallback_h"): send everything made here through
	// this station's own post office; route directly when no word came from the post office in po_fallback_s
	bool po_smarthost = true;
	bool po_fallback = true;
	double po_fallback_s = 24 * 3600;
	std::string set_po(const jsonm::Value &v);   // {smarthost, fallback, fallback_h} (each optional)
	// {"smarthost","fallback","fallback_h","mailboxes":[{user,n,bytes,oldest,items}],"via":[...],"held_for_me":[...]}
	std::string po_json() const;

	Bundles(std::string root_, std::string mycall);

	// One pass over everything: take in what neighbours handed over, turn to/ files and .signum-dest folders into
	// bundles, route, expire, send custody notes and receipts. Run before a sync starts (so what is queued goes
	// in it), after one ends, and now and then.
	void process();

	// A bundle from the API: a message (type msg) or a file. id_out: the first bundle's id. "" = ok, else why not.
	// inet_ok: the sender allows the internet even with no RF path (API only; the user never picks a transport)
	// software: the station's own services may use the classes people may not (1, 2, 6)
	std::string submit(const std::string &dst, const std::string &type, const std::string &name, const std::string &payload, int prio,
	                   const std::string &key, std::string &id_out, int64_t ttl = 0, bool inet_ok = false, bool software = false);   // ttl: the lifetime in s (0: by class; BUNDLE_TTL_NEVER: never)
	// ONE bundle for several destinations (calls, anycast @labels; a group label among them stands for its members): it
	// carries the destination set and is split only where the routes to them diverge (docs/md/bundles.md "One bundle for
	// many destinations"). One destination left: as submit. This station and repeats are left out.
	std::string submit_multi(const std::vector<std::string> &dsts, const std::string &type, const std::string &name, const std::string &payload, int prio,
	                         const std::string &key, std::string &id_out, int64_t ttl = 0, bool inet_ok = false, bool software = false);
	// Staging (docs/md/routing.md "Portable and mobile destinations"): a bundle for a portable or mobile station at most this
	// big is staged at every backbone node of its area and its home ("stage_kb" in config.json, default 32 kB; 0: never)
	int64_t stage_max = 32 * 1024;
	// The network map's view of a destination for staging and following it (nodes.hpp StageView; unset: neither)
	std::function<StageView(const std::string &call)> stage_view;
	// A record as the GUI and the API see it: BundleRec::json() and, for a destination set, every copy here, each
	// member's status, the split and the staging ("" = no such record)
	std::string record_json(const std::string &key) const;

	std::string list_json() const;        // {"bundles":[...],"routes":{...},"labels":[...],"me":..}
	std::string config_json() const;
	std::string set_route(const std::string &dst, const std::string &hop);   // hop "" = remove
	std::string set_labels(const std::vector<std::string> &l, const std::vector<std::string> *groups = nullptr);
	std::string next_hop(const std::string &dst, const std::vector<std::string> &path) const;   // (a 1 kB class 4 bundle)
	// The next hop for a bundle: next_hop_fn (tests), here, a static route for the destination (it wins), the router,
	// the "*" route, hold.
	HopChoice choose(const BundleHeader &h, const std::vector<std::string> &path) const;

	// the largest payload one bundle may carry toward hop (its limits: airtime at its speed, hard cap)
	int64_t chunk_limit(const std::string &hop) const;
	// the speed assumed toward hop (bytes/s): measured with it, else the limits' assumed speed
	double rate_toward(const std::string &hop) const;

	// Before sending (the Messages tab, docs/md/gui.md): what a bundle of `size` bytes, class `prio`, for `dst` would
	// do now: the next hop and the router's route and ETA (or why it would wait), the airtime toward the hop, the
	// chunks, a refusal (the daily budget). JSON, nothing is made.
	// ttl as for submit: the preview says when it would expire, and "would arrive too late" when the router expects it
	// after that
	std::string preview_json(const std::string &dst, int64_t size, int prio, bool inet_ok = false, int64_t ttl = 0) const;
	// The sender withdraws a bundle of its own still on its way (a group parent: every member's copy too): its queued
	// copy and the store's are deleted, the status is failed ("cancelled by the sender"). A copy already handed on
	// cannot be called back; the status says so. "" = done, else why not.
	std::string cancel(const std::string &id);

	const std::map<std::string, BundleRec> &records() const { return idx_; }
	const BundleRec *record(const std::string &id) const { auto it = idx_.find(id); return it == idx_.end() ? nullptr : &it->second; }
	bool seen(const std::string &id) const { return seen_.count(id) > 0; }
	void load();
	void save();

private:
	std::map<std::string, BundleRec> idx_;            // id -> record
	std::map<std::string, int64_t> seen_;             // id -> expires: taken in already (duplicates dropped)
	std::map<std::string, std::string> dest_done_;    // .signum-dest: "PEER/path|DST" -> hash already bundled
	std::map<std::string, int64_t> latest_;           // supersede key|src -> created of the newest delivered here
	using Receipt = BundleReceipt;
	std::map<std::string, std::vector<Receipt>> receipts_out_;     // source -> receipts to send
	std::set<std::string> changed_;                   // ids whose status changed in this pass
	std::set<std::string> status_files_;              // origins whose status file needs writing
	std::set<std::string> stub_told_;                 // .signum-dest folders told "not yet" (once per run)
	// destination sets: id -> the destinations taken in here already (a later copy is taken for the others, dropped as a
	// duplicate for these)
	std::map<std::string, std::set<std::string>> taken_;
	bool dirty_ = false;
	double now_ = 0;

	double now() const;
	std::vector<std::string> peers() const;
	std::string store_path(const std::string &id) const { return dir + "/store/" + id + BUNDLE_EXT; }
	std::string out_dir(const std::string &peer, const std::string &from) const { return root + "/" + peer + "/.signum/out/" + from; }
	// its copy's name in the next hop's out folder, set by place (new_out_name: a copy sent again gets a new name,
	// -rN: an unchanged file would lose to the neighbour's earlier deletion). "" (a record from before format 2):
	// class-id[-rN].sgb with the whole id
	static std::string out_name(const BundleRec &r)
	{
		if (!r.outn.empty()) return r.outn;
		return std::to_string(r.h.prio) + "-" + r.h.id + (r.resends ? "-r" + std::to_string(r.resends) : std::string()) + BUNDLE_EXT;
	}
	std::string new_out_name(const BundleRec &r, const std::string &hop) const;
	std::string out_path(const BundleRec &r) const { return out_dir(r.hop, me) + "/" + out_name(r); }
	bool for_me(const std::string &d) const;
	bool is_group(const std::string &d) const;   // "@X": a group label (this station is a member, or the map says so)
	void set_status(BundleRec &r, const std::string &st, const std::string &detail);
	// destination sets (bundle.cpp "destination sets")
	std::string new_key(const std::string &id) const;                 // "<id>" or "<id>.<n>": a record key not yet used
	BundleRec &add_rec(const BundleRec &r);                           // into the index under a new key
	// a receipt entry to `to` about h (a copy of a destination set: about the destinations it carries, or *m)
	void rcpt(const BundleHeader &h, const std::string &to, const std::string &st, const std::string &why, const std::vector<std::string> *m = nullptr);
	void release_store(BundleRec &r);                                 // r's stored copy: deleted when no other record of its id needs it
	void place_multi(BundleRec &r, const std::vector<std::string> &exclude);
	void place_with(BundleRec &r, HopChoice c, const std::string &note);
	HopChoice choose_for(const BundleHeader &h, const std::string &d, const std::vector<std::string> &path) const;
	bool multi_moved(const BundleRec &r, const std::vector<std::string> &path) const;   // a queued copy whose members now go different ways
	void member_final(BundleRec &r);                                  // a source copy whose members all have their answer
	std::string member_state(const std::string &id, const std::string &member) const;
	std::vector<std::string> open_members(const BundleRec &r) const;  // at the source: the carried members with no answer yet
	// staging (docs/md/routing.md "Portable and mobile destinations")
	bool stage_here(const BundleHeader &h, const std::string &d, std::vector<std::string> &set, std::string &why) const;
	void stage(BundleRec &r, const std::vector<std::string> &set, const std::string &why);
	void on_taken(BundleRec &r, const std::string &by, const std::string &why);
	void load_config();
	bool save_config() const;
	void ingest(const std::string &peer);
	void take(const std::string &peer, const std::string &file);
	void take_multi(const std::string &peer, Bundle &b, const std::function<void()> &gone);
	void deliver(BundleRec &r, const Bundle &b, const std::string &from);
	void deliver_whole(const Bundle &b, BundleRec &r, std::vector<std::string> ids);
	void on_custody(const std::string &peer, const Bundle &b);
	void took_custody(BundleRec &r, const std::string &peer);
	void on_receipt(const Bundle &b);
	void check(Bundle &b) const;          // b.trust (and the reason in last_why_)
	mutable std::string last_why_;
	bool needs_verified(const BundleHeader &h) const;
	void refuse_bad(BundleRec &r, const Bundle &b, const std::string &peer);
	void recheck_held(BundleRec &r);      // a bundle for this station waiting for its source's key
	void intake_to(const std::string &peer);
	void intake_dest(const std::string &peer);
	void walk_dest(const std::string &peer, const std::string &rel, const Checks &ck);
	void dest_folder(const std::string &peer, const std::string &rel, const Checks &ck);
	std::string refuse(int64_t size, const std::string &hop) const;
	void finish();
	// post offices (postoffice.cpp)
	bool po_choose(const BundleHeader &h, const std::vector<std::string> &path, HopChoice &out) const;
	HopChoice po_toward(const BundleHeader &h, const std::vector<std::string> &path, const std::vector<std::string> &targets, const std::string &what) const;
	bool po_enter(BundleRec &r, const std::string &user);   // false: refused or collected already (final)
	bool po_keep(BundleRec &r);           // retention and the copy for the other post office; true: it ended
	void po_collected(BundleRec &r, const std::string &by);
	void po_fallback_check(BundleRec &r);
	void po_status_files();
	std::map<std::string, double> po_fb_next_;   // id -> the next fallback check (not saved)
	std::string po_files_;                       // (what po_status_files wrote last, to skip unchanged ones)
	std::string make(const std::string &dst, const std::string &type, const std::string &name, const std::string &payload, int prio,
	                 const std::string &key, const std::string &origin, const std::string &original, std::string &id_out, int hops = 0, int64_t ttl = 0,
	                 const std::map<std::string, std::string> *extra = nullptr);
	void expand_group(BundleRec &parent);     // a child bundle for every member not yet sent to
	void group_status(BundleRec &parent);
	bool store(const Bundle &b);
	bool load_bundle(const std::string &id, Bundle &b) const;
	void place(BundleRec &r, const std::vector<std::string> &exclude = {});
	std::string make_multi(const std::vector<std::string> &dsts, const std::string &type, const std::string &name, const std::string &payload, int prio,
	                       const std::string &key, const std::string &origin, const std::string &original, std::string &id_out, int hops = 0, int64_t ttl = 0,
	                       const std::map<std::string, std::string> *extra = nullptr);
	bool too_late(BundleRec &r, const HopChoice &c);   // expected after it expires: dropped, the sender told (true)
	double resend_after(const BundleRec &r) const;   // how long without custody / a receipt before it goes again
	void unplace(BundleRec &r);
	void drop_copies(BundleRec &r);
	bool handed(const BundleRec &r, std::map<std::string, std::set<std::string>> &cache) const;
	void housekeeping();
	void supersede(const BundleRec &nr);
	void send_notes();
	void gc_out();
	void write_status_files();
};

// Signs with n's node key and checks against n's pins (Nodes::signer): what the program and the tests attach
// (Routing::install calls it).
void bundle_attach_keys(Bundles &b, Nodes &n);

}  // namespace hfsync
