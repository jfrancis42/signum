// bundle.hpp: store-and-forward on top of sync (docs/md/bundles.md). A bundle is one immutable file: a small
// versioned header (JSON, 8-bit clean) and the payload. Bundles travel as ordinary files in each peer folder's
// `.signum/out/<SENDER>/`, so sync (and hf-sync, which only carries them) needs nothing new; this layer sits above
// sync's sessions and never knows which transport carried a hop.
//
//   ROOT/<PEER>/.signum/out/<ME>/<class>-<id>.sgb    what this station hands to PEER (the peer's copy of the
//                                                    folder has it after a sync; PEER deletes it once stored)
//   ROOT/<PEER>/.signum/out/<PEER>/...               what PEER handed to this station (read, stored, deleted)
//   ROOT/<PEER>/to/<CALL>/...                        files dropped here become bundles for CALL (moved out)
//   ROOT/<PEER>/.../.signum-dest                     a folder whose files go to the listed destinations
//   ROOT/inbox/<SOURCE>/...                          what arrived for this station
//   ROOT/.hf-sync/bundles/                           this station's store: store/, index.json, config.json,
//                                                    sent/ (the originals of to/ files), chunks/, bad/
//
// Hop by hop: each station picks the next hop from its own view (next_hop: a direct peer, else a static route,
// else hold); the path vector and the hop limit stop loops. Custody: a station keeps a bundle until the next hop
// says it has stored it (a small custody bundle back). The source keeps its copy until the destination's receipt
// (one receipt bundle acknowledges many) or expiry; no receipt by twice the expected delivery time: sent again,
// by another next hop if there is one (the destination drops duplicates by id).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "checks.hpp"
#include "folder.hpp"
#include "nodes.hpp"
#include "../util/json_mini.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hfsync {

inline const char *BUNDLE_MAGIC = "SGNB";     // 4 bytes, then the format byte, then the header length (u32 BE)
constexpr int BUNDLE_FORMAT = 1;              // the binary layout; a station refuses any other
constexpr int BUNDLE_HEADER_V = 1;            // the header's schema ("v"): newer ones are read, unknown keys kept
inline const char *BUNDLE_EXT = ".sgb";
inline const char *BUNDLE_STATUS_EXT = ".signum-status";
inline const char *BUNDLE_INBOX = "inbox";

// (The sync ignore rules this layer adds to every folder, bundle_ignore(), are in checks.hpp.)

// A folder under the sync root that is a peer's folder (not the inbox, not a dot-folder).
inline bool is_peer_dir_name(const std::string &n) { return !n.empty() && n[0] != '.' && n != BUNDLE_INBOX; }

struct BundleHeader {
	int v = BUNDLE_HEADER_V;
	std::string id;                       // 32 hex: SHA-256 over the fields that never change (bundle_id)
	std::string src;                      // the source call
	std::vector<std::string> dst;         // destinations: call signs or @labels (format 1: exactly one)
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
	std::string sig;                      // reserved: a signature (empty in format 1)
	std::map<std::string, std::string> extra;   // unknown header keys, kept as JSON text (a newer schema)

	std::string json() const;
	bool from_json(const jsonm::Value &v, std::string &err);
	std::string compute_id() const;
	std::string file_name() const;        // "<class>-<id>.sgb": sync sends by class, then smallest
	std::string dest() const { return dst.empty() ? std::string() : dst[0]; }
};

struct Bundle {
	BundleHeader h;
	std::string payload;
};

std::string bundle_encode(const Bundle &b);
bool bundle_decode(const std::string &bytes, Bundle &b, std::string &err);
std::string bundle_payload_hash(const std::string &p);
// Split into chunks of at most max_payload bytes (one bundle each: their own ids, chunk i/n, the whole's hash).
std::vector<Bundle> bundle_split(const Bundle &whole, int64_t max_payload);
// Put chunks back together (any order); checks the count, the pieces and the whole hash.
bool bundle_join(std::vector<Bundle> parts, Bundle &whole, std::string &err);
int64_t bundle_lifetime(int prio);    // default lifetime by class (seconds)
// A destination as written by a person: CALL (upper case, A-Z 0-9 / -) or @label. "" = not valid (err says why).
std::string bundle_norm_dest(const std::string &d, std::string &err);
std::string json_value_text(const jsonm::Value &v);   // a parsed value back to JSON text
// A JSON string that keeps every byte (0x80-0xFF as they are, not \u00XX): the header, the index, requests.
std::string json_quote_bytes(const std::string &s);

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
	std::string custody;                  // the station that took custody from this one
	double placed = 0, done = 0, updated = 0;   // queued at hop, reached a final status, last change (UTC s)
	std::string origin;                   // source: "PEER/to/CALL/name" or "PEER/dir/name" (.signum-dest) or "api"
	std::string original;                 // source of a to/ file: where its original is kept now
	std::string statusf;                  // source: its status file, relative to the root ("" = none)
	bool stored = false;                  // store/<id>.sgb exists
	int resends = 0;
	bool group = false;                   // source of a group label: the parent (never sent itself); one child per member
	std::map<std::string, std::string> members;   // group parent: member -> its child bundle's id

	bool final_() const { return status == "delivered" || status == "expired" || status == "failed" || status == "superseded" || status == "dropped" ||
		                         (status == "custody" && !stored); }
	bool wants_receipt() const { return h.type != "receipt" && h.type != "custody"; }
	std::string json() const;             // for the GUI / API
};

class Bundles {
public:
	std::string root, me;                 // the sync root; this station's call (upper case)
	std::string dir;                      // ROOT/.hf-sync/bundles
	// "bundle" (a status change: one record), "message" (a msg bundle delivered here), "info" ({text})
	std::function<void(const std::string &kind, const std::string &json)> emit;
	// Pluggable next hop: "" = hold, me = deliver here. Unset: next_hop_default (direct peer, a label's holder, a
	// neighbour the destination's node record lists, static route, hold).
	std::function<std::string(const std::string &dst, const std::vector<std::string> &path)> next_hop_fn;
	// The network map (nodes.hpp), when there is one: who holds a label (and is it a group), and the neighbours a
	// station's node record lists. Unset: labels go by static routes only.
	std::function<LabelView(const std::string &label)> label_view;
	std::function<std::vector<std::string>(const std::string &call)> neighbours_of;
	// Pluggable choice among an anycast label's holders ("" = none of them now). Unset: anycast_default.
	std::function<std::string(const std::string &label, const LabelView &lv, const std::vector<std::string> &path)> anycast_fn;
	// Delivery hooks per type (mail, forms later). Return "" when delivered, else why not (the bundle fails).
	std::map<std::string, std::function<std::string(const Bundle &, const std::string &inbox_dir)>> handlers;
	std::function<double()> clock;        // UTC seconds (tests set it); unset: time(nullptr)

	// config.json: {"routes":{"CALL":"HOP","@label":"HOP","*":"HOP"},"labels":["HQ"],"expected_s":21600,"hop_limit":8}
	std::map<std::string, std::string> routes;
	std::set<std::string> labels;         // labels this station holds (upper case, without @): anycast
	std::set<std::string> groups;         // group labels this station is a member of (every member gets a copy)
	double expected_s = 6 * 3600;         // the expected delivery time; no receipt by twice this: send again
	int hop_limit = 8;

	Bundles(std::string root_, std::string mycall);

	// One pass over everything: take in what neighbours handed over, turn to/ files and .signum-dest folders into
	// bundles, route, expire, send custody notes and receipts. Run before a sync starts (so what is queued goes
	// in it), after one ends, and now and then.
	void process();

	// A bundle from the API: a message (type msg) or a file. id_out: the first bundle's id. "" = ok, else why not.
	std::string submit(const std::string &dst, const std::string &type, const std::string &name, const std::string &payload, int prio,
	                   const std::string &key, std::string &id_out, int64_t ttl = 0);   // ttl: the lifetime in s (0: by class)

	std::string list_json() const;        // {"bundles":[...],"routes":{...},"labels":[...],"me":..}
	std::string config_json() const;
	std::string set_route(const std::string &dst, const std::string &hop);   // hop "" = remove
	std::string set_labels(const std::vector<std::string> &l, const std::vector<std::string> *groups = nullptr);
	std::string next_hop(const std::string &dst, const std::vector<std::string> &path) const;
	std::string next_hop_default(const std::string &dst, const std::vector<std::string> &path) const;
	// The anycast choice: a holder we sync with (the fastest measured), else a holder with a static route, else a
	// holder whose record lists a station we sync with as its neighbour, else "" (the label's static route, or hold).
	std::string anycast_default(const std::string &label, const LabelView &lv, const std::vector<std::string> &path) const;

	// the largest payload one bundle may carry toward hop (its limits: airtime at its speed, hard cap)
	int64_t chunk_limit(const std::string &hop) const;

	const std::map<std::string, BundleRec> &records() const { return idx_; }
	bool seen(const std::string &id) const { return seen_.count(id) > 0; }
	void load();
	void save();

private:
	std::map<std::string, BundleRec> idx_;            // id -> record
	std::map<std::string, int64_t> seen_;             // id -> expires: taken in already (duplicates dropped)
	std::map<std::string, std::string> dest_done_;    // .signum-dest: "PEER/path|DST" -> hash already bundled
	std::map<std::string, int64_t> latest_;           // supersede key|src -> created of the newest delivered here
	std::map<std::string, std::vector<std::string>> custody_out_;   // peer -> ids to confirm
	struct Receipt { std::string id, status, why; int64_t t; };
	std::map<std::string, std::vector<Receipt>> receipts_out_;     // source -> receipts to send
	std::set<std::string> changed_;                   // ids whose status changed in this pass
	std::set<std::string> status_files_;              // origins whose status file needs writing
	std::set<std::string> stub_told_;                 // .signum-dest folders told "not yet" (once per run)
	bool dirty_ = false;
	double now_ = 0;

	double now() const;
	std::vector<std::string> peers() const;
	std::string store_path(const std::string &id) const { return dir + "/store/" + id + BUNDLE_EXT; }
	std::string out_dir(const std::string &peer, const std::string &from) const { return root + "/" + peer + "/.signum/out/" + from; }
	// a copy sent again gets a new name (-rN): an unchanged file would lose to the neighbour's earlier deletion
	static std::string out_name(const BundleRec &r) { return r.resends ? std::to_string(r.h.prio) + "-" + r.h.id + "-r" + std::to_string(r.resends) + BUNDLE_EXT : r.h.file_name(); }
	std::string out_path(const BundleRec &r) const { return out_dir(r.hop, me) + "/" + out_name(r); }
	bool for_me(const std::string &d) const;
	void set_status(BundleRec &r, const std::string &st, const std::string &detail);

	void load_config();
	bool save_config() const;
	void ingest(const std::string &peer);
	void take(const std::string &peer, const std::string &file);
	void deliver(BundleRec &r, const Bundle &b, const std::string &from);
	void deliver_whole(const Bundle &b, BundleRec &r, std::vector<std::string> ids);
	void on_custody(const std::string &peer, const Bundle &b);
	void on_receipt(const Bundle &b);
	void intake_to(const std::string &peer);
	void intake_dest(const std::string &peer);
	void walk_dest(const std::string &peer, const std::string &rel, const Checks &ck);
	void dest_folder(const std::string &peer, const std::string &rel, const Checks &ck);
	std::string refuse(int64_t size, const std::string &hop) const;
	void finish();
	std::string make(const std::string &dst, const std::string &type, const std::string &name, const std::string &payload, int prio,
	                 const std::string &key, const std::string &origin, const std::string &original, std::string &id_out, int hops = 0, int64_t ttl = 0,
	                 const std::map<std::string, std::string> *extra = nullptr);
	void expand_group(BundleRec &parent);     // a child bundle for every member not yet sent to
	void group_status(BundleRec &parent);
	bool store(const Bundle &b);
	bool load_bundle(const std::string &id, Bundle &b) const;
	void place(BundleRec &r, const std::vector<std::string> &exclude = {});
	void unplace(BundleRec &r);
	void drop_copies(BundleRec &r);
	bool handed(const BundleRec &r, std::map<std::string, std::set<std::string>> &cache) const;
	void housekeeping();
	void supersede(const BundleRec &nr);
	void send_notes();
	void gc_out();
	void write_status_files();
	std::string control(const std::string &dst, const std::string &type, const std::string &payload);
};

}  // namespace hfsync
