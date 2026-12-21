// updates.hpp: signed software updates over the network (docs/md/updates.md). Every station checks update bundles
// it passes on (Bundles::transit_check: never forwards one it cannot verify); a station with --updates other than
// off is a member of @UPDATES, keeps the newest verified manifest, fetches its own package on request (fetch,
// install=auto) or on the operator's click, and installs it only on the operator's click or with install=auto.
//
//   bundle types   upd  the signed manifest (class 2, to the group @UPDATES, superseded by a newer one, 30 days)
//                  upq  a request for pieces of a package (class 2, to the anycast label @UPD-<24 hex of its SHA-256>)
//                  upp  a piece: the package's signed ticket, a Merkle proof and 2^k leaves (class 6)
//   ROOT/.hf-sync/updates/   manifest.sgu, revoked.bin, state.json, install.log,
//                            art/<sha256 hex>/  ticket.bin, have (a byte a leaf), <the package's name>
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "bundle.hpp"
#include "nodes.hpp"
#include "release.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hfsync {

inline const char *UPD_LABEL = "UPDATES";     // the group of the stations that want manifests
inline const char *UPD_MANIFEST = "upd";
inline const char *UPD_PIECE = "upp";
inline const char *UPD_REQUEST = "upq";
constexpr int UPD_MANIFEST_CLASS = 2;
constexpr int UPD_PIECE_CLASS = 6;

struct UpdatesOpts {
	std::string mode = "notify";               // off | notify | fetch | auto (--updates install=auto)
	std::vector<std::string> installer;        // argv; the manifest's and the package's paths are added. Empty: the default
	std::string arch, format;                  // this station's package ("" = what this build and install are)
	std::string running;                       // the version running ("" = SIGNUM_VERSION)
	double rerequest_s = 6 * 3600;             // no new piece in this long: ask again
	double resend_s = 6 * 3600;                // a holder sends the same piece to the same station at most this often
	double manifest_ttl_s = 30 * 86400;
};

class Updates {
public:
	std::string root, me, dir;                 // the sync root, this station, ROOT/.hf-sync/updates
	UpdatesOpts opts;
	release::Trust trust;                      // the roots (compiled in; a test build's --updates-pubkey) + revocations
	bool training = false;                     // training mode: never installs by itself
	Bundles *bundles = nullptr;
	Nodes *nodes = nullptr;
	// "updates" ({"event","detail","state"}), "info" ({text})
	std::function<void(const std::string &kind, const std::string &json)> emit;
	std::function<double()> clock;
	// Runs the installer (argv) and returns its exit status, with its output (stdout and stderr). Default: fork and
	// exec, no shell, 15 minutes at most. Runs on a thread of its own; the result is taken in by tick().
	std::function<int(const std::vector<std::string> &argv, std::string &out)> run;

	Updates(std::string root_, std::string mycall, UpdatesOpts o);
	~Updates();
	Updates(const Updates &) = delete;
	Updates &operator=(const Updates &) = delete;

	static std::string default_arch();         // amd64, arm64, armhf, ... of this build
	static std::string default_format();       // deb when this program was installed by dpkg, else tar

	void attach(Bundles &b, Nodes &n);         // handlers, transit checks, the labels this station holds
	void tick();                               // after each bundle pass: requests due, installs done, auto install
	void collect();                            // an install finished: its result and event (cheap; call often)

	// The API: {"op":"get"|"fetch"|"install"|"publish","dir":...}: the answer (an "updates" event's JSON)
	std::string request(const std::string &json);
	std::string publish(const std::string &dir);   // "" = published, else why not
	std::string fetch();                           // "" = asked (or already here)
	std::string install();                         // "" = started

	std::string state_json() const;
	// for the tests and the handlers
	std::string on_manifest(const Bundle &b);
	std::string on_piece(const Bundle &b);
	std::string on_request(const Bundle &b);
	std::string transit(const Bundle &b) const;
	bool have_release() const { return have_m_; }
	const release::Manifest &manifest() const { return m_; }
	bool package_ready() const;
	std::string package_path() const;          // this station's package file ("" = none)
	std::string manifest_path() const { return dir + "/manifest.sgu"; }

private:
	struct Art {
		release::Artifact a;
		std::string version, ticket;           // the ticket blob ("" until a piece or the publisher brings it)
		std::vector<uint8_t> have;
		int64_t nhave = 0;
		bool whole = false;
		double last_piece = 0, last_request = 0;
		std::string from;                      // the station the last piece came from
	};
	release::Manifest m_;
	std::string mblob_;                        // the manifest blob as verified
	std::string signer_;                       // its signer's fingerprint
	bool have_m_ = false;
	bool fetching_ = false;                    // the operator asked (or the mode says so) for the newest release's package
	std::map<std::string, Art> arts_;          // sha hex -> package (being fetched, or held whole)
	std::map<std::string, std::shared_ptr<release::Tree>> trees_;   // sha hex -> its tree (held whole, serving)
	std::map<std::string, double> sent_;       // "CALL|sha|first leaf" -> when a piece was sent
	struct Inst { std::string version, output; double at = 0; bool ok = false, done = false; int code = 0; };
	Inst inst_;                                // the last install (done = finished)
	std::string auto_tried_;                   // the version install=auto has tried
	void tick_due();                           // (tick: requests due, install=auto)
	std::thread th_;
	mutable std::mutex m_mu_;
	bool installing_ = false;                  // (under m_mu_)
	Inst result_;                              // (under m_mu_)
	bool result_ready_ = false;                // (under m_mu_)

	double now() const;
	std::string running() const;
	std::string art_dir(const std::string &shahex) const { return dir + "/art/" + shahex; }
	const release::Artifact *mine() const;     // this station's package in the newest manifest
	std::string check_manifest(const std::string &blob, release::Manifest &m, std::string &signer) const;
	std::string accept_manifest(const std::string &blob, const char *how);
	void save_revoked() const;
	void load();
	void save_state() const;
	void sync_labels();
	void drop_old();
	std::string store_piece(const release::Piece &p, const std::string &version, const release::Artifact &a, const std::string &from);
	std::string verify_ready(std::string &pkg) const;
	void ev(const std::string &event, const std::string &detail);
	void info(const std::string &text);
	std::string request_missing(Art &x);
};

}  // namespace hfsync
