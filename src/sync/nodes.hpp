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
// The file format (8-bit clean, versioned): "SGNR", format 1, kind (1 whole, 2 renewal), the envelope's length (u16
// BE), the envelope (JSON: v, c call, s seq, i issued, e expires, b the body's SHA-256 as 32 hex), [whole: the body's
// length (u32 BE), the body (JSON)], the Ed25519 signature (64 bytes) over "signum-node-v1\n" + the envelope's bytes.
// The body's hash is in the envelope, so a renewal (same body, new envelope) carries the same kind of signature.
//
// Trust: the first record from a call is trusted on first use and its key pinned. A different key is taken only with
// the old key's signature over the new one (a rotation, in the body); otherwise it is refused, kept aside and
// reported, and only `trust()` (a person) accepts it. A revocation record (signed by the key it revokes) flags that
// key for good. Nothing is dropped silently: every refusal is an event.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "ed25519.hpp"
#include "../transport/reach.hpp"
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
constexpr size_t NODE_MAX_BYTES = 16384;       // a record larger than this is refused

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

	std::string json() const;
	bool from_json(const std::string &bytes, std::string &err);
	static std::string rotation_covered(const std::string &call, const ed25519::Pub &new_key);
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

struct NodeRecord {
	std::string env_bytes, body_bytes;         // as signed / as hashed (kept byte for byte)
	NodeEnv env;
	NodeBody body;
	ed25519::Sig sig{};
	bool has_body = false;

	std::string encode(bool whole) const;
	static bool decode(const std::string &bytes, NodeRecord &r, std::string &err);   // parses (verify() checks)
	// The body's hash, the call in both parts, the signature under the body's key. err: why not.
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

// What the bundle layer asks: who holds a label, and is it a group.
struct LabelView {
	std::vector<std::string> holders;          // calls (valid, routable records; a controlled label: granted)
	bool group = false;
	std::string note;                          // a mixed claim, for instance
};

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
		std::string how;                       // tofu, manual, rotated, own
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
	std::map<std::string, std::string> seen_files_;   // path -> content hash already taken in (this run)
	std::map<std::string, double> drop_told_;  // call -> when a rate-limited record was last reported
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
};

}  // namespace hfsync
