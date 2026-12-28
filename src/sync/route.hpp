// route.hpp: routing for bundles (docs/md/routing.md). Each station decides the next hop for each bundle it holds,
// from its own current view: a graph of stations and links built from the valid, trusted node records (nodes.hpp)
// plus its own measured links (contacts by transport and UTC hour, the transport Hub's call statistics, the radio
// link's measured speed, the channel chart's heard hours, the scheduler's sync entries).
//
// The cost is the EXPECTED DELIVERY TIME: for each hop, the time of the next contact with that neighbour (the time by
// which one is more likely than not, from the hours contacts happen, how recent and how reliable they are, and this
// station's scheduled syncs) plus the transfer time at the link's speed.
// The search is a time-dependent Bellman-Ford bounded by the bundle's remaining hop limit (the graphs are small: tens
// of stations, a hop limit of 8), so the bound is exact, and the path vector's stations are never used (no loops).
// The idea of earliest-delivery routing over contact windows is contact graph routing (space DTN); contact
// likelihood that grows with use and decays with silence is the idea of PRoPHET (RFC 6693). Ideas credited, no code
// taken from either.
//
// The internet is never the only thing joining two parts of the mesh: an internet edge may carry a bundle only when a
// mesh path to the same destination exists too, and only for the bulk classes (the internet is a bulk
// accelerator), unless the sender marked the bundle internet-ok (API only). The mesh graph's islands are shown.
// The mesh is every RF link AND every LAN link (owner, 2026-12-27: "lan links count as part of the mesh"): an
// operator's own LAN or VPN between two Signum instances (N0BBB-1 on packet, N0BBB-2 on HF) may be the only bridge
// between two parts of the mesh, as an RF link may. Only the public internet is held to the accelerator rule.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "bundle.hpp"
#include "nodes.hpp"
#include "../sched/schedule.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hfsync {

// RF or not, by transport name: Signum's radio link, AX.25, the amateur IP meshes and VARA are RF; the internet is not;
// a transport this station does not know is treated as not RF (it can never make an RF path).
bool transport_rf(const std::string &tr);
// Part of the mesh: RF, or a LAN link ("lan": a TCP link of class lan, reach.hpp). Never the public internet.
bool transport_mesh(const std::string &tr);
double transport_prior_bps(const std::string &tr);   // before anything is measured (transports.md's priors)
double transport_setup_s(const std::string &tr);     // calling, connecting, the sync's greeting: per contact

// Where this station's own measurements are (all optional).
struct LinkSources {
	std::string stats_path;            // the transport Hub's statistics (transport.hpp; "PEER KIND ADDR CALLS ...")
	std::string book_path;             // the address book (transports listed for a peer, not yet used)
};

// This station's own links, one per (peer, transport), from every measurement it has. for_record: what goes into its
// node record (only links something proved; last contact to the day, reliability to 10 %); otherwise every way it
// knows, the address book's included, to the second.
std::vector<NodeLink> own_links(const std::string &root, const std::string &me, const LinkSources &src, double now, bool for_record);

// A sync with `peer` ended (either side called): the contact history this station's routing learns from
// (ROOT/.hf-sync/<PEER>/contacts.json: per transport, contacts and lost ones, the last, the speed, the UTC hours).
void note_contact(const std::string &root, const std::string &peer, const std::string &tr, bool rf, int64_t bytes, double secs, bool lost, double now);

struct RouteParams {
	int horizon_h = 168;               // contacts looked for this far ahead (7 days); beyond: unreachable for the ETA
	double fresh_s = 86400;            // a link heard from within this long is fully trusted
	double half_life_s = 3 * 86400;    // after that, its contact likelihood halves every this long (quiet, dormant)
	double gone_s = 21 * 86400;        // and after this long it is gone: no longer an edge
	double p_in = 0.9;                 // the chance of a contact in an hour this link has had contacts in
	double p_out = 0.03;               // in another hour (a link with an hour pattern)
	double p_any = 0.5;                // in any hour, for a link with no hour pattern known
	double unknown_fresh = 0.5;        // a link with no contact time known (a peer folder, an address book entry)
	double confidence = 0.5;           // a hop's contact time: when a contact is this likely (0.5: the median)
	int internet_min_class = 5;        // the classes the internet may carry (with an RF path too): 5 bulk, 6 background
	double airtime_s = 600;            // an RF hop whose transfer at its speed is longer than this cannot carry the bundle
};

struct RouteHop {
	std::string from, to, tr;
	bool rf = true;                    // part of the mesh (RF or a LAN link): not the internet
	double contact = 0, arrive = 0;    // the expected contact (UTC s) and the expected custody there
};

struct RoutePath {
	bool ok = false;
	std::string target;                // the station reached (a label: the holder)
	double eta = 0;                    // expected arrival at the target (UTC s)
	std::vector<RouteHop> hops;
	bool internet = false;             // a hop is the internet (not RF, not a LAN)
	std::string hop() const { return hops.empty() ? std::string() : hops[0].to; }
	std::string text() const;          // "TESTB (rf-ip) -> TESTD (signum)"
	std::string json(double now) const;
};

class Router {
public:
	RouteParams P;
	std::string me;
	double now = 0;
	// this station's scheduled syncs: the next one with `peer` after t (UTC s), or -1
	std::function<double(const std::string &peer, double t)> sched_next;

	struct Edge {
		std::string from, to;
		NodeLink l;                    // as measured here (own) or as the record says
		bool own = false, mirrored = false;
		bool rf = true;                // amateur RF: its airtime limits what it carries
		bool mesh = true;              // part of the mesh (RF or LAN): may be the only link; else the internet
		double rate = 0;               // bytes/s used (measured, else the transport's prior)
	};
	struct Query {
		std::string src;               // "" = me
		int64_t size = 1024;
		int prio = 4;
		bool inet_ok = false;          // the sender allowed the internet (API only)
		std::vector<std::string> avoid;   // the path vector: never through these
		int hops = 8;                  // stations the path may still add
		std::string first;             // only paths whose first hop is this station ("" = any)
	};

	void reset(const std::string &me_, double now_);
	void add(const std::string &from, const NodeLink &l, bool own);
	void finish();                     // a link reported by one end only works both ways: mirrored
	void set_transit(const std::string &call) { transit_.insert(call); known_.insert(call); }
	void set_dead(const std::string &call) { dead_.insert(call); }   // an expired or revoked record: off the map

	// The best path to one of `targets` under the internet rules. why: when none, why not (the user is told).
	RoutePath route(const Query &q, const std::vector<std::string> &targets, std::string &why) const;
	// The best path with a fixed graph choice (rf_only), no rules: the building block.
	RoutePath best(const Query &q, const std::vector<std::string> &targets, bool rf_only) const;

	double contact(const Edge &e, double t) const;   // the next contact at or after t (the median time)
	double p_hour(const Edge &e, int hour) const;
	double freshness(const Edge &e) const;
	bool gone(const Edge &e) const;

	const std::set<std::string> &known() const { return known_; }
	bool dead(const std::string &c) const { return dead_.count(c) > 0; }
	const std::map<std::string, std::vector<Edge>> &edges() const { return adj_; }
	// Islands of the mesh graph (RF and LAN links; every known station, gone links left out), this station's first.
	std::vector<std::vector<std::string>> islands() const;
	std::set<std::string> reachable(bool rf_only) const;   // from me, within the horizon's links

private:
	std::map<std::string, std::vector<Edge>> adj_;
	std::set<std::string> transit_, known_, dead_;
	bool usable(const Edge &e, bool rf_only) const;
};

// The glue: builds the graph each pass from the node records and this station's own links, answers the bundle
// layer's next-hop questions (Bundles::route_fn), and reports the route table, the partitions and changes.
class Routing {
public:
	Bundles &b;
	Nodes &n;
	Router r;
	LinkSources src;
	std::vector<signum::sched::Entry> sched;   // the active schedule's sync entries (the front end sets them)
	// "route": {"event": reachable|internet_only|unreachable, "dst", "detail"}
	std::function<void(const std::string &kind, const std::string &json)> emit;

	Routing(Bundles &bundles, Nodes &nodes);
	void install();                    // b.route_fn = this; the router's parameters from the bundles' config
	void rebuild();                    // the graph, now (each pass, before the bundles are routed)
	Bundles::HopChoice choose(const BundleHeader &h, const std::vector<std::string> &path);
	void after_pass();                 // reachability changes: events
	std::string table_json();          // destination -> next hop, ETA, transport class
	std::string partitions_json();
	std::string explain_json(const std::string &id);
	std::string set_schedule(const std::string &json);   // {"entries":[sync entries as schedule.hpp writes them]}

private:
	double built_ = -1;
	std::map<std::string, std::string> state_;   // destination -> rf | internet_only | unreachable (the last told)
	bool state_loaded_ = false;
	std::string state_file() const;
	std::string reach_class(const std::string &dst, std::string &detail);
	Router::Query query(const BundleHeader &h, const std::vector<std::string> &path) const;
	std::vector<std::string> destinations(bool remote = true) const;   // remote: with other areas' (the active list)
};

}  // namespace hfsync
