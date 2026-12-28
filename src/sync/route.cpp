// route.cpp: the router (route.hpp, docs/md/routing.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "route.hpp"
#include "../training.hpp"
#include "checks.hpp"
#include "folder.hpp"
#include "../sched/lqa.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>

namespace hfsync {

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double kContactHalfLife = 14 * 86400.0;   // a contact's weight in its UTC hour halves every 14 days

std::string q(const std::string &s) { return jsonm::quote(s); }
std::string up(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
bool slurp(const std::string &p, std::string &out) { return LimitsStore::slurp(p, out); }
bool put_file(const std::string &p, const std::string &d) { return LimitsStore::write_file(p, d); }
bool is_dir(const std::string &p) { struct stat st; return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
// a call without its SSID (the transport Hub keeps its statistics by the station, not the SSID)
std::string base_call(const std::string &c) { const std::string u = up(c); const size_t k = u.find('-'); return k == std::string::npos ? u : u.substr(0, k); }
// a call sign as the node records take one (A-Z 0-9 / -)
bool call_like(const std::string &c)
{
	if (c.empty() || c.size() > 16) return false;
	for (char x : c) if (!(std::isupper((unsigned char)x) || std::isdigit((unsigned char)x) || x == '/' || x == '-')) return false;
	return true;
}
int utc_hour(double t) { const int64_t s = int64_t(std::floor(t)); return int(((s % 86400) + 86400) % 86400 / 3600); }

std::vector<std::string> peer_dirs(const std::string &root)
{
	std::vector<std::string> v;
	DIR *d = ::opendir(root.c_str());
	if (!d) return v;
	for (dirent *e; (e = ::readdir(d));) {
		const std::string n = e->d_name;
		if (!is_peer_dir_name(n) || !is_dir(root + "/" + n)) continue;
		if (call_like(up(n))) v.push_back(up(n));
	}
	::closedir(d);
	std::sort(v.begin(), v.end());
	v.erase(std::unique(v.begin(), v.end()), v.end());
	return v;
}

// a measured speed, rounded to steps of about a third (so small changes do not reissue the record)
double round_bps(double b)
{
	if (!(b > 0)) return 0;
	const double r = std::pow(10.0, std::round(std::log10(b) * 8.0) / 8.0);
	return r >= 100 ? std::round(r / 10) * 10 : std::round(r);
}

std::string strarr(const std::vector<std::string> &v)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + q(v[i]);
	return j + "]";
}

}  // namespace

// ---------------------------------------------------------------- transports

bool transport_rf(const std::string &tr)
{
	static const char *rf[] = {"signum", "signum-hf", "ax25", "ax25-1200", "ax25-9600", "rf-ip", "vara-fm", "vara-hf", "ardop", "pactor", "kiss", "robust-packet"};
	for (const char *x : rf) if (tr == x) return true;
	if (signum::training::sim_kind(tr)) return true;   // training's simulated transports count as RF (training.md)
	return false;   // internet, tcp, lan, and anything not known here: never part of an RF path
}

bool transport_mesh(const std::string &tr) { return tr == "lan" || transport_rf(tr); }

double transport_prior_bps(const std::string &tr)
{
	if (const signum::training::Profile *p = signum::training::profile(tr)) {   // at the training speed dial
		const double f = signum::training::mode().factor;
		return f > 0 ? p->prior_rf_bps * f : 1e6;
	}
	if (tr == "internet" || tr == "tcp" || tr == "rf-ip" || tr == "lan") return 200000;
	if (tr == "ax25-9600") return 700;
	if (tr == "ax25" || tr == "ax25-1200") return 90;
	if (tr == "vara-fm") return 1000;
	if (tr == "vara-hf") return 150;
	if (tr == "ardop") return 40;   // ardopcf: a guess until measured (500 Hz about 40 B/s on a loopback, 2000 Hz about 140 B/s)
	if (tr == "pactor") return 150;   // an external SCS modem: a guess until measured (P3 a few hundred B/s at best)
	if (tr == "kiss") return 150;     // a KISS modem under Signum's own link: from 1200 bd packet to modem73's fast modes; a guess
	return 150;   // Signum's radio link, and anything else
}

double transport_setup_s(const std::string &tr)
{
	if (const signum::training::Profile *p = signum::training::profile(tr)) {
		const double f = signum::training::mode().factor;
		return f > 0 ? p->setup_s / f : 1;
	}
	if (tr == "internet" || tr == "tcp" || tr == "rf-ip" || tr == "lan") return 5;
	if (tr.compare(0, 4, "ax25") == 0 || tr == "vara-fm") return 30;
	return 90;   // an HF call: the call, the link's setup, the sync's greeting and plan
}

// ---------------------------------------------------------------- contacts and own links

void note_contact(const std::string &root, const std::string &peer, const std::string &tr, bool rf, int64_t bytes, double secs, bool lost, double now)
{
	if (peer.empty() || tr.empty() || !call_like(up(peer))) return;
	const std::string p = root + "/.hf-sync/" + up(peer) + "/contacts.json";
	jsonm::Value v;
	std::string s;
	if (slurp(p, s)) jsonm::parse(s, v);
	struct C { double n = 0, lost = 0, last = 0, bps = 0, ht = 0; bool rf = true; double h[24] = {}; };
	std::map<std::string, C> m;
	if (const jsonm::Value *t = v.get("tr"))
		for (auto &kv : t->o) {
			C c;
			c.n = kv.second.num("n");
			c.lost = kv.second.num("lost");
			c.last = kv.second.num("last");
			c.bps = kv.second.num("bps");
			c.ht = kv.second.num("ht");
			c.rf = !kv.second.get("rf") || kv.second.get("rf")->b;
			if (const jsonm::Value *h = kv.second.get("h"); h && h->kind == jsonm::Value::ARR)
				for (size_t i = 0; i < 24 && i < h->a.size(); i++) c.h[i] = h->a[i].n;
			m[kv.first] = c;
		}
	C &c = m[tr];
	c.rf = rf;
	c.n += 1;
	if (lost) c.lost += 1;
	if (!lost || bytes > 0) {   // a contact that moved something (or ended normally) counts for its hour
		const double f = c.ht > 0 ? std::pow(0.5, std::max(0.0, now - c.ht) / kContactHalfLife) : 1.0;
		for (double &w : c.h) w *= f;
		c.h[utc_hour(now)] += 1;
		c.ht = now;
		c.last = now;
	}
	if (bytes >= 4096 && secs > 0.5) {
		const double r = double(bytes) / secs;
		c.bps = c.bps > 0 ? 0.7 * c.bps + 0.3 * r : r;
	}
	std::string j = "{\"v\":1,\"tr\":{";
	bool first = true;
	for (auto &kv : m) {
		char b[200];
		std::snprintf(b, sizeof b, "{\"n\":%.0f,\"lost\":%.0f,\"last\":%.0f,\"bps\":%.1f,\"ht\":%.0f,\"rf\":%s,\"h\":[", kv.second.n, kv.second.lost, kv.second.last, kv.second.bps,
		              kv.second.ht, kv.second.rf ? "true" : "false");
		j += (first ? "" : ",") + q(kv.first) + ":" + b;
		for (int i = 0; i < 24; i++) { char x[24]; std::snprintf(x, sizeof x, "%s%.3f", i ? "," : "", kv.second.h[i]); j += x; }
		j += "]}";
		first = false;
	}
	Folder::mkpath(root + "/.hf-sync/" + up(peer));
	put_file(p, j + "}}\n");
}

std::vector<NodeLink> own_links(const std::string &root, const std::string &me, const LinkSources &src, double now, bool for_record)
{
	struct Acc {
		NodeLink l;
		double calls = 0, failed = 0, syncs = 0, lost = 0;
		bool evidence = false, listed = false, contacts = false;
	};
	// the transport Hub's statistics (calls this station placed) and the address book, read once
	struct Stat { std::string peer, kind; double calls, failed, syncs, lost, rate, last; };
	std::vector<Stat> stats;
	std::string t;
	if (!src.stats_path.empty() && slurp(src.stats_path, t)) {
		size_t a = 0;
		while (a < t.size()) {
			size_t e = t.find('\n', a);
			if (e == std::string::npos) e = t.size();
			const std::string line = t.substr(a, e - a);
			a = e + 1;
			if (line.empty() || line[0] == '#') continue;
			char peer[64], kind[16], addr[256];
			Stat s{};
			int c = 0, f = 0, y = 0, l = 0;
			if (std::sscanf(line.c_str(), "%63s %15s %255s %d %d %d %d %lf %lf", peer, kind, addr, &c, &f, &y, &l, &s.rate, &s.last) == 9) {
				s.peer = up(peer);   // (per node; a line from before 3.0.0-pre5: the bare call)
				s.kind = kind;
				s.calls = c; s.failed = f; s.syncs = y; s.lost = l;
				stats.push_back(s);
			}
		}
	}
	std::vector<std::pair<std::string, std::string>> book;   // (base call, kind)
	if (!src.book_path.empty() && slurp(src.book_path, t)) {
		size_t a = 0;
		while (a < t.size()) {
			size_t e = t.find('\n', a);
			if (e == std::string::npos) e = t.size();
			std::string line = t.substr(a, e - a);
			a = e + 1;
			const size_t h = line.find('#');
			if (h != std::string::npos) line.erase(h);
			char call[64], kind[16], addr[256];
			const int nw = std::sscanf(line.c_str(), "%63s %15s %255s", call, kind, addr);
			if (nw < 2) continue;
			std::string k = kind;
			if ((k == "internet" || k == "lan") && nw == 3 && !signum::training::on()) {   // its class, as the address book reads it (reach.hpp)
				const char *rest = std::strstr(line.c_str(), addr) + std::strlen(addr);
				std::string opts = rest;
				for (char &ch : opts) if (ch == '\t' || ch == '\r' || ch == '\n') ch = ' ';
				k = signum::transport::tcp_kind(k, addr, opts);
			}
			book.emplace_back(up(call), k);
		}
	}
	const Limits lim = LimitsStore(root + "/.hf-sync/limits.json").get("signum");
	std::vector<NodeLink> out;
	for (const std::string &P : peer_dirs(root)) {
		if (P == up(me)) continue;
		std::map<std::string, Acc> acc;
		auto get = [&](const std::string &tr) -> Acc & { Acc &a = acc[tr]; a.l.peer = P; a.l.tr = tr; return a; };
		// 1. this station's own contact history with P (every sync, whoever called)
		std::string s;
		jsonm::Value v;
		if (slurp(root + "/.hf-sync/" + P + "/contacts.json", s) && jsonm::parse(s, v))
			if (const jsonm::Value *tr = v.get("tr"))
				for (auto &kv : tr->o) {
					Acc &a = get(kv.first);
					const jsonm::Value &x = kv.second;
					a.syncs += x.num("n");
					a.lost += x.num("lost");
					a.l.last = std::max<int64_t>(a.l.last, int64_t(x.num("last")));
					if (x.num("bps") > 0) { a.l.bps = x.num("bps"); a.l.at = int64_t(x.num("last")); }
					const double f = x.num("ht") > 0 ? std::pow(0.5, std::max(0.0, now - x.num("ht")) / kContactHalfLife) : 1.0;
					if (const jsonm::Value *h = x.get("h"); h && h->kind == jsonm::Value::ARR)
						for (size_t i = 0; i < 24 && i < h->a.size(); i++) if (h->a[i].n * f >= 0.3) a.l.hours |= 1u << i;
					a.evidence = a.evidence || a.l.last > 0;
					a.contacts = true;
				}
		// 2. the calls this station placed (the transport Hub)
		for (const Stat &x : stats) {
			if (x.peer != P && x.peer != base_call(P)) continue;
			Acc &a = get(x.kind);
			a.calls += x.calls;
			a.failed += x.failed;
			if (!a.contacts) {
				a.syncs += x.syncs;
				a.lost += x.lost;
				if (x.calls > x.failed && x.syncs > 0) a.l.last = std::max<int64_t>(a.l.last, int64_t(x.last));
			}
			if (a.l.bps <= 0 && x.rate > 0) { a.l.bps = x.rate; a.l.at = int64_t(x.last); }
			a.evidence = a.evidence || x.calls > x.failed || x.syncs > x.lost;
		}
		// 3. the radio link's measured speed with P (the core's counters), and the channel chart's heard hours
		Checks c(root + "/" + P, root + "/.hf-sync/" + P, lim);
		c.load();
		if (c.peer_rate > 0) {
			Acc &a = get("signum");
			a.l.bps = c.peer_rate;
			a.l.at = int64_t(c.peer_rate_at);
			a.l.last = std::max<int64_t>(a.l.last, int64_t(c.peer_rate_at));
			a.evidence = true;
		}
		signum::sched::Chart ch;
		std::string why;
		if (slurp(root + "/" + P + "/.signum/lqa/" + up(me) + ".json", s) && signum::sched::Chart::from_json(s, ch, why)) {
			double best = 0;
			uint32_t hours = 0;
			int64_t last = 0;
			std::string chs;
			for (auto &kv : ch.cells) {
				const signum::sched::Cell &cell = kv.second;
				if (cell.from != P || cell.w < 0.1 || cell.transport != "signum-hf") continue;
				hours |= 1u << cell.hour;
				last = std::max(last, cell.last_t);
				if (cell.w > best) { best = cell.w; char kb[32]; std::snprintf(kb, sizeof kb, "%.1f", cell.khz); chs = kb; }
			}
			if (hours) {
				Acc &a = get("signum");
				a.l.hours |= hours;
				a.l.ch = chs;
				a.l.last = std::max(a.l.last, last);   // heard on the air: the RF path is alive
				a.evidence = true;
			}
		}
		// 4. the address book: a way the operator says P is reached (an edge here, not yet in the record)
		for (auto &b : book) if (b.first == P || b.first == base_call(P)) get(b.second).listed = true;
		// a peer folder and nothing else known: Signum's radio link, as before (unproven: this station's own view
		// only, never in its record)
		if (acc.empty()) get("signum");
		for (auto &kv : acc) {
			Acc &a = kv.second;
			NodeLink l = a.l;
			// reliability: calls that connected and syncs that ended normally, each against a prior of four successes
			// and one failure (a link that worked once is taken as working; a few failures pull it down, many decide
			// it), each only when there is something to count
			if (a.calls + a.syncs > 0)
				l.q = (a.calls > 0 ? (a.calls - a.failed + 4) / (a.calls + 5) : 1.0) * (a.syncs > 0 ? (a.syncs - a.lost + 4) / (a.syncs + 5) : 1.0);
			if (for_record) {
				// the record says only what was proved (a contact, a measured speed, heard on the air): a link only
				// listed, only tried, or only a folder stays out of it, so no station claims an RF link it never had;
				// speed to a third, last contact to the day, reliability to 10 %
				if (!a.evidence) continue;
				l.bps = round_bps(l.bps);
				l.at = l.bps > 0 ? int64_t(l.at / 86400) * 86400 : 0;
				l.last = l.last > 0 ? int64_t(l.last / 86400) * 86400 : 0;
				if (l.q >= 0) l.q = std::round(l.q * 10) / 10;
			}
			out.push_back(l);
		}
	}
	return out;
}

// ---------------------------------------------------------------- the path

std::string RoutePath::text() const
{
	std::string s;
	for (size_t i = 0; i < hops.size(); i++) s += (i ? " -> " : "") + hops[i].to + " (" + hops[i].tr + ")";
	return s;
}

std::string RoutePath::json(double now) const
{
	char b[160];
	std::snprintf(b, sizeof b, "{\"ok\":%s,\"eta\":%.0f,\"eta_s\":%.0f,\"internet\":%s,\"target\":", ok ? "true" : "false", eta, ok ? std::max(0.0, eta - now) : -1.0,
	              internet ? "true" : "false");
	std::string j = b + q(target) + ",\"hops\":[";
	for (size_t i = 0; i < hops.size(); i++) {
		const RouteHop &h = hops[i];
		std::snprintf(b, sizeof b, ",\"rf\":%s,\"contact_s\":%.0f,\"arrive_s\":%.0f}", h.rf ? "true" : "false", std::max(0.0, h.contact - now), std::max(0.0, h.arrive - now));
		j += (i ? "," : "") + std::string("{\"from\":") + q(h.from) + ",\"to\":" + q(h.to) + ",\"transport\":" + q(h.tr) + b;
	}
	return j + "]}";
}

// ---------------------------------------------------------------- the graph

void Router::reset(const std::string &me_, double now_)
{
	me = up(me_);
	now = now_;
	adj_.clear();
	transit_.clear();
	known_.clear();
	dead_.clear();
	known_.insert(me);
}

void Router::add(const std::string &from0, const NodeLink &l, bool own)
{
	const std::string from = up(from0), to = up(l.peer);
	if (from.empty() || to.empty() || from == to) return;
	Edge e;
	e.from = from;
	e.to = to;
	e.l = l;
	e.l.peer = to;
	e.own = own;
	e.rf = transport_rf(l.tr);
	e.mesh = transport_mesh(l.tr);
	e.rate = l.bps > 0 ? l.bps : transport_prior_bps(l.tr);
	known_.insert(from);
	known_.insert(to);
	for (Edge &x : adj_[from])
		if (x.to == to && x.l.tr == l.tr) {
			if (x.own && !own) return;                          // our own measurement wins over a record
			if (own == x.own && x.l.last >= l.last) return;     // else the newer
			x = e;
			return;
		}
	adj_[from].push_back(e);
}

// One TCP link between two stations may be classed differently at its two ends (each end classes its own side: an
// address it called, the listener it answered on). It counts as part of the mesh only when neither end calls it the
// internet: a LAN link the far end sees as the internet is the internet (the safe side of the rule).
static bool tcp_family(const std::string &tr) { return tr == "lan" || tr == "internet" || tr == "tcp"; }

void Router::finish()
{
	for (auto &kv : adj_)
		for (Edge &e : kv.second) {
			if (e.l.tr != "lan") continue;
			auto it = adj_.find(e.to);
			if (it != adj_.end())
				for (const Edge &x : it->second)
					if (x.to == e.from && (x.l.tr == "internet" || x.l.tr == "tcp") && !gone(x)) e.mesh = false;
		}
	std::vector<Edge> add_;
	for (auto &kv : adj_)
		for (const Edge &e : kv.second) {
			if (e.mirrored) continue;
			bool back = false;
			auto it = adj_.find(e.to);
			// (a TCP link the far end reports under the other class is the same link: not mirrored again)
			if (it != adj_.end()) for (const Edge &x : it->second) if (x.to == e.from && (x.l.tr == e.l.tr || (tcp_family(x.l.tr) && tcp_family(e.l.tr)))) back = true;
			if (back) continue;
			Edge m = e;   // a sync goes both ways: the link as the other end would see it
			m.from = e.to;
			m.to = e.from;
			m.l.peer = e.from;
			m.own = false;
			m.mirrored = true;
			add_.push_back(m);
		}
	for (Edge &m : add_) adj_[m.from].push_back(m);
}

double Router::freshness(const Edge &e) const
{
	if (e.l.last <= 0) return P.unknown_fresh;
	const double age = now - double(e.l.last);
	if (age <= P.fresh_s) return 1.0;
	return std::pow(0.5, (age - P.fresh_s) / P.half_life_s);
}

bool Router::gone(const Edge &e) const { return e.l.last > 0 && now - double(e.l.last) > P.gone_s; }

double Router::p_hour(const Edge &e, int hour) const
{
	const double base = e.l.hours == 0 ? P.p_any : (e.l.hours & (1u << hour)) ? P.p_in : P.p_out;
	const double rel = e.l.q >= 0 ? e.l.q : 0.8;
	return std::min(0.99, base * freshness(e) * rel);
}

// The time of the next contact at or after t, as the time by which a contact is more likely than not (the median;
// P.confidence): hour by hour, the chance of a contact in that hour (taken at its start; in t's own hour at t), and
// each of this station's scheduled syncs with the peer as a contact with the link's reliability. A median rather
// than an expectation: chained expectations land between the hourly windows (an expected arrival at 10:40 misses a
// window that the likely arrival, at 10:05, meets), the median follows the windows. Monotone in t (FIFO), so the
// search over it is exact. Not reached within the horizon: twice the horizon (still finite: ranks last).
double Router::contact(const Edge &e, double t) const
{
	std::vector<std::pair<double, double>> ev;   // (time, chance)
	const double h0 = std::floor(t / 3600) * 3600;
	for (int k = 0; k < P.horizon_h; k++) {
		const double at = k == 0 ? t : h0 + 3600.0 * k;
		ev.emplace_back(at, p_hour(e, utc_hour(at)));
	}
	if (e.own && sched_next) {
		const double rel = e.l.q >= 0 ? e.l.q : 0.8;
		double x = t - 1;
		for (int i = 0; i < 64; i++) {
			x = sched_next(e.to, x);
			if (x < 0 || x > t + 3600.0 * P.horizon_h) break;
			ev.emplace_back(x, rel * freshness(e));
		}
		std::sort(ev.begin(), ev.end());
	}
	double surv = 1;
	for (const auto &x : ev) {
		surv *= 1 - x.second;
		if (1 - surv >= P.confidence) return x.first;
	}
	return t + 3600.0 * P.horizon_h * 2;
}

bool Router::usable(const Edge &e, bool rf_only) const
{
	if (rf_only && !e.mesh) return false;   // (the "RF-only" graph is the mesh: RF and LAN links)
	if (gone(e) || dead_.count(e.to) || dead_.count(e.from)) return false;
	return true;
}

namespace {
struct Lab { double t = INF, contact = 0; const Router::Edge *e = nullptr; bool carry = false; };
}

RoutePath Router::best(const Query &qq, const std::vector<std::string> &targets, bool rf_only) const
{
	RoutePath out;
	const std::string src = qq.src.empty() ? me : up(qq.src);
	std::set<std::string> avoid;
	for (const std::string &a : qq.avoid) if (up(a) != src) avoid.insert(up(a));
	// L[k][v]: the earliest expected arrival at v over at most k hops, and the hop that gave it (carry: the same as
	// L[k-1][v]). Exact for the hop limit; the layers stop early when nothing improves.
	const int Hmax = std::max(1, std::min(qq.hops, 16));
	std::vector<std::map<std::string, Lab>> L(1);
	L[0][src].t = now;
	for (int k = 1; k <= Hmax; k++) {
		L.push_back(L[size_t(k) - 1]);
		for (auto &kv : L[size_t(k)]) kv.second.carry = true;
		bool changed = false;
		for (auto &kv : L[size_t(k) - 1]) {
			const std::string &u = kv.first;
			if (u != src && !transit_.count(u)) continue;   // only a Signum station passes a bundle on
			if (kv.second.carry) continue;                  // unchanged since the layer before: relaxed already
			auto it = adj_.find(u);
			if (it == adj_.end()) continue;
			for (const Edge &e : it->second) {
				if (e.to == src || avoid.count(e.to) || !usable(e, rf_only)) continue;
				if (k == 1 && !qq.first.empty() && e.to != up(qq.first)) continue;
				const double xfer = double(qq.size) / e.rate;
				// an RF hop further on whose airtime at its speed is over the limit could not carry it (the first hop
				// is fine: the source cuts chunks to fit it)
				if (k > 1 && e.rf && xfer > P.airtime_s) continue;
				const double c = contact(e, kv.second.t);
				const double ta = c + transport_setup_s(e.l.tr) + xfer;
				Lab &d = L[size_t(k)][e.to];
				if (ta < d.t - 1e-6) { d.t = ta; d.contact = c; d.e = &e; d.carry = false; changed = true; }
			}
		}
		if (!changed) break;
	}
	const int H = int(L.size()) - 1;
	// the best target
	std::string tbest;
	double tb = INF;
	for (const std::string &t0 : targets) {
		const std::string t = up(t0);
		if (t == src || avoid.count(t) || dead_.count(t)) continue;
		auto it = L[size_t(H)].find(t);
		if (it != L[size_t(H)].end() && it->second.t < tb) { tb = it->second.t; tbest = t; }
	}
	if (tbest.empty() || !(tb < INF)) return out;
	out.ok = true;
	out.target = tbest;
	out.eta = tb;
	std::string v = tbest;
	int k = H;
	while (v != src && k > 0) {
		const Lab &lab = L[size_t(k)].at(v);
		if (lab.carry) { k--; continue; }
		RouteHop h;
		h.from = lab.e->from;
		h.to = v;
		h.tr = lab.e->l.tr;
		h.rf = lab.e->mesh;
		h.contact = lab.contact;
		h.arrive = lab.t;
		out.internet = out.internet || !h.rf;
		out.hops.insert(out.hops.begin(), h);
		v = lab.e->from;
		k--;
	}
	return out;
}

RoutePath Router::route(const Query &qq, const std::vector<std::string> &targets, std::string &why) const
{
	const bool allow_inet = qq.inet_ok || qq.prio >= P.internet_min_class;
	// per target: the RF-only path, and (for the bulk classes) the full graph's, only where an RF path exists too
	RoutePath bestp;
	bool any_full = false;
	for (const std::string &t : targets) {
		const RoutePath rf = this->best(qq, {t}, true);
		RoutePath p = rf;
		if (rf.ok && allow_inet) {
			const RoutePath full = this->best(qq, {t}, false);
			if (full.ok && full.eta < rf.eta - 1) p = full;
		} else if (!rf.ok) {
			const RoutePath full = this->best(qq, {t}, false);
			if (full.ok) {
				any_full = true;
				if (qq.inet_ok) p = full;   // the sender allowed the internet alone (API only)
			}
		}
		if (p.ok && (!bestp.ok || p.eta < bestp.eta)) bestp = p;
	}
	if (bestp.ok) return bestp;
	const std::string what = targets.size() == 1 ? targets[0] : "any of them";
	if (any_full)
		why = what + " is reachable only through the internet: it waits for an RF or LAN path (the internet only speeds up bulk files where one "
		             "exists, and is never the only link)";
	else if (targets.size() == 1 && !known_.count(up(targets[0])))
		why = "no route to " + what + " yet: not on the network map";
	else
		why = "no route to " + what + " yet (no RF or LAN path within the hop limit, avoiding the stations it has passed)";
	return bestp;
}

std::vector<std::vector<std::string>> Router::islands() const
{
	std::map<std::string, std::set<std::string>> g;
	for (const std::string &k : known_) if (!dead_.count(k)) g[k];
	for (auto &kv : adj_)
		for (const Edge &e : kv.second)
			if (usable(e, true)) { g[e.from].insert(e.to); g[e.to].insert(e.from); }
	std::set<std::string> seen;
	std::vector<std::vector<std::string>> out;
	auto walk = [&](const std::string &s) {
		std::vector<std::string> comp, st = {s};
		seen.insert(s);
		while (!st.empty()) {
			const std::string u = st.back();
			st.pop_back();
			comp.push_back(u);
			for (const std::string &v : g[u]) if (seen.insert(v).second) st.push_back(v);
		}
		std::sort(comp.begin(), comp.end());
		out.push_back(comp);
	};
	if (g.count(me)) walk(me);
	for (auto &kv : g) if (!seen.count(kv.first)) walk(kv.first);
	return out;
}

std::set<std::string> Router::reachable(bool rf_only) const
{
	std::set<std::string> r;
	Query qq;
	qq.hops = 16;
	for (const std::string &k : known_)
		if (k != me && !dead_.count(k) && this->best(qq, {k}, rf_only).ok) r.insert(k);
	return r;
}

// ---------------------------------------------------------------- the glue

Routing::Routing(Bundles &bundles, Nodes &nodes) : b(bundles), n(nodes) {}

void Routing::install()
{
	b.route_fn = [this](const BundleHeader &h, const std::vector<std::string> &path) { return choose(h, path); };
	bundle_attach_keys(b, n);   // the same map's keys: bundles signed with the node key, checked against the pins
}

void Routing::rebuild()
{
	const double now = b.clock ? b.clock() : double(std::time(nullptr));
	r.reset(b.me, now);
	r.P.internet_min_class = b.internet_min_class;
	r.P.airtime_s = LimitsStore(b.root + "/.hf-sync/limits.json").get("signum").airtime_s;
	r.set_transit(r.me);
	for (const std::string &c : n.calls()) {
		if (c == r.me) continue;
		const std::string st = n.state(c);
		if (st == "expired" || st == "revoked") { r.set_dead(c); continue; }
		if (!n.routable(c)) continue;
		r.set_transit(c);
		if (const NodeRecord *rec = n.record(c))
			for (const NodeLink &l : rec->body.links) r.add(c, l, false);
	}
	for (const NodeLink &l : own_links(b.root, b.me, src, now, false)) r.add(r.me, l, true);
	if (!sched.empty()) {
		std::vector<signum::sched::Entry> es = sched;
		r.sched_next = [es](const std::string &peer, double t) {
			double best = -1;
			for (const signum::sched::Entry &e : es) {
				if (!e.on || up(e.peer) != peer) continue;
				const int64_t x = e.next_after(int64_t(t));
				if (x >= 0 && (best < 0 || double(x) < best)) best = double(x);
			}
			return best;
		};
	} else r.sched_next = nullptr;
	r.finish();
	built_ = now;
}

Router::Query Routing::query(const BundleHeader &h, const std::vector<std::string> &path) const
{
	Router::Query qq;
	qq.size = std::max<int64_t>(256, h.size + 512);   // (the header and the sync's framing)
	qq.prio = h.prio;
	qq.inet_ok = h.inet_ok();
	qq.avoid = path;
	qq.hops = std::max(1, h.hops - int(std::max<size_t>(1, h.path.size())));
	return qq;
}

Bundles::HopChoice Routing::choose(const BundleHeader &h, const std::vector<std::string> &path)
{
	Bundles::HopChoice c;
	const double now = b.clock ? b.clock() : double(std::time(nullptr));
	if (built_ < 0 || now - built_ > 5 || now < built_) rebuild();
	const std::string dst = h.dest();
	std::vector<std::string> targets;
	std::string label;
	// areas (routing.md "Areas and the backbone"): a destination in another area goes to backbone nodes (`fallback`:
	// tried when no holder on this station's map is reachable; for a call, the only targets), told in `via_area`
	std::vector<std::string> fallback;
	std::string via_area, area_why;
	auto on_path = [&](const std::string &x) { return std::find(path.begin(), path.end(), x) != path.end(); };
	auto gateways = [&](const std::string &who) {   // the backbone nodes that take a bundle for `who` on, if it is elsewhere
		const std::string da = n.area_of(who);
		std::string aw;
		const std::vector<std::string> g = n.area_gateways(da, aw);
		if (!aw.empty() && area_why.empty()) area_why = who + " is in area " + da + ": " + aw;
		for (const std::string &x : g)
			if (!on_path(x) && std::find(fallback.begin(), fallback.end(), x) == fallback.end()) { fallback.push_back(x); if (via_area.empty()) via_area = da; }
		return !g.empty() || !aw.empty();
	};
	if (!dst.empty() && dst[0] == '@') {
		label = dst.substr(1);
		const LabelView lv = n.label(label);
		if (lv.group) { c.why = dst + " is a group label: its copies are made at the source"; return c; }
		if (b.anycast_fn) {   // the hook: someone else picks among the holders
			c.hop = b.anycast_fn(label, lv, path);
			c.why = "the anycast choice for " + dst;
			return c;
		}
		for (const std::string &x : lv.holders) {
			if (on_path(x)) continue;
			if (!n.record(x) && gateways(x)) continue;   // (a holder in another area, from the active list)
			targets.push_back(x);
		}
		if (targets.empty() && fallback.empty()) { c.why = area_why.empty() ? "no holder of " + dst + " known yet" : area_why; return c; }
	} else if (const CallView cv = n.call_view(dst); !cv.members.empty()) {
		// a call with several nodes: its mail home, else the nearest of its nodes (docs/md/nodes.md)
		if (!cv.home.empty()) targets.push_back(cv.home);
		else for (const std::string &x : cv.members) if (std::find(path.begin(), path.end(), x) == path.end()) targets.push_back(x);
		if (targets.empty()) { c.why = "no node of " + dst + " to go to"; return c; }
		label = "";
	} else {
		const std::string st = n.state(dst);
		if (st == "expired" || st == "revoked") { c.why = dst + "'s node record has " + (st == "expired" ? "expired" : "been revoked") + ": off the map"; return c; }
		// not on this station's map: a station of another area (the active list) goes through the backbone
		if (st.empty() && gateways(dst)) {
			if (fallback.empty()) { c.why = !area_why.empty() ? area_why : dst + " is in another area, and every backbone node toward it is already on the bundle's path"; return c; }
		} else targets.push_back(dst);
	}
	const Router::Query qq = query(h, path);
	std::string why;
	RoutePath p;
	if (!targets.empty()) p = r.route(qq, targets, why);
	bool by_area = false;
	if (!p.ok && !fallback.empty()) {
		std::string w2;
		p = r.route(qq, fallback, w2);
		by_area = p.ok;
		if (!p.ok) why = (label.empty() ? dst : "@" + label) + " is in area " + via_area + ": " + (n.my_backbone() ? "no way to its backbone node(s) " : "no way to a backbone node ") + "yet: " + w2;
	}
	if (!p.ok) { c.why = why; return c; }
	c.hop = p.hop();
	c.eta = p.eta;
	c.hop_eta = p.hops.empty() ? p.eta : p.hops[0].arrive;
	c.internet = p.internet;
	for (const RouteHop &x : p.hops) c.route.push_back(x.to + " " + x.tr);
	if (by_area) {
		c.why = (label.empty() ? dst : "@" + label) + " is in area " + via_area + ": " +
		        (n.my_backbone() ? "over the backbone to area " + via_area + "'s backbone node " + p.target : "through backbone node " + p.target + " of area " + n.my_area()) +
		        (p.eta > now ? " (there in about " + fmt_dur(p.eta - now) + ")" : std::string());
		// the delivery itself is not known here (the rest of the way is in the other area's records): no estimate, so the
		// source waits for the receipt as with no router (twice expected_s), not twice the way to the backbone node
		c.eta = 0;
	} else if (!label.empty()) c.why = "the nearest holder of @" + label + ": " + p.target;
	// the receipt's way back (class 1, RF only): for how long the source waits for it
	Router::Query bq;
	bq.src = p.target;
	bq.size = 768;
	bq.prio = 1;
	bq.hops = b.hop_limit;
	const RoutePath back = r.best(bq, {r.me}, true);
	c.back_s = back.ok ? std::max(0.0, back.eta - now) : 0;
	return c;
}

std::vector<std::string> Routing::destinations(bool remote) const
{
	std::vector<std::string> v;
	for (const std::string &k : r.known()) if (k != r.me && !r.dead(k)) v.push_back(k);
	std::set<std::string> labels;
	for (const std::string &c : n.calls()) {
		if (c == r.me || !n.routable(c)) continue;
		if (const NodeRecord *rec = n.record(c))
			for (const NodeLabel &l : rec->body.labels) if (!l.group) labels.insert("@" + l.name);
	}
	// areas: the stations of other areas on the active list, and their labels (the route table; not the reachability
	// events, which stay about this station's own map)
	if (remote && !n.my_area().empty())
		for (const auto &kv : n.active()) {
			if (kv.first == r.me || n.record(kv.first) || r.known().count(kv.first)) continue;
			v.push_back(kv.first);
			for (const NodeLabel &l : kv.second.labels) if (!l.group) labels.insert("@" + l.name);
		}
	for (const std::string &l : labels) v.push_back(l);
	return v;
}

std::string Routing::reach_class(const std::string &dst, std::string &detail)
{
	BundleHeader h;
	h.dst = {dst};
	h.size = 1024;
	h.prio = 4;
	h.hops = b.hop_limit;
	h.path = {r.me};
	const Bundles::HopChoice c = choose(h, h.path);
	if (!c.hop.empty()) {
		detail = "via " + c.hop + (c.eta > 0 ? ", expected in about " + fmt_dur(c.eta - r.now) : std::string());
		return "rf";
	}
	detail = c.why;
	return c.why.find("only through the internet") != std::string::npos ? "internet_only" : "unreachable";
}

std::string Routing::table_json()
{
	rebuild();
	std::string j = "{\"me\":" + q(r.me) + ",\"t\":" + std::to_string((long long)r.now) + ",\"routes\":[";
	bool first = true;
	for (const std::string &d : destinations()) {
		BundleHeader h;
		h.dst = {d};
		h.size = 1024;
		h.prio = 4;
		h.hops = b.hop_limit;
		h.path = {r.me};
		const Bundles::HopChoice c = choose(h, h.path);
		std::string cls = !c.hop.empty() ? "rf" : c.why.find("only through the internet") != std::string::npos ? "internet_only" : "unreachable";
		char e[96];
		std::snprintf(e, sizeof e, ",\"eta\":%.0f,\"eta_s\":%.0f", c.eta, c.eta > 0 ? std::max(0.0, c.eta - r.now) : -1.0);
		j += std::string(first ? "" : ",") + "{\"dst\":" + q(d) + ",\"hop\":" + q(c.hop) + e + ",\"class\":" + q(cls) + ",\"path\":" + strarr(c.route) + ",\"why\":" + q(c.why);
		// a bulk file (class 5): the internet as a head start where an RF path exists
		h.prio = 5;
		h.size = 256 * 1024;
		const Bundles::HopChoice k = choose(h, h.path);
		if (!k.hop.empty() && k.internet) {
			std::snprintf(e, sizeof e, ",\"eta_s\":%.0f", std::max(0.0, k.eta - r.now));
			j += ",\"bulk\":{\"hop\":" + q(k.hop) + e + ",\"path\":" + strarr(k.route) + "}";
		}
		j += "}";
		first = false;
	}
	return j + "]}";
}

std::string Routing::partitions_json()
{
	rebuild();
	const auto isl = r.islands();
	const std::set<std::string> rf = r.reachable(true), full = r.reachable(false);
	std::vector<std::string> inet_only, unreachable;
	for (const std::string &k : r.known()) {
		if (k == r.me || r.dead(k)) continue;
		if (rf.count(k)) continue;
		(full.count(k) ? inet_only : unreachable).push_back(k);
	}
	std::string j = "{\"me\":" + q(r.me) + ",\"islands\":[";
	for (size_t i = 0; i < isl.size(); i++) j += (i ? "," : "") + strarr(isl[i]);
	j += "],\"split\":" + std::string(isl.size() > 1 ? "true" : "false") + ",\"internet_only\":" + strarr(inet_only) + ",\"unreachable\":" + strarr(unreachable);
	std::string note;
	if (!inet_only.empty()) {
		note = "reachable only through the internet (no RF path; bundles for them wait):";
		for (const std::string &x : inet_only) note += " " + x;
	}
	if (!unreachable.empty()) {
		note += std::string(note.empty() ? "" : ". ") + "unreachable:";
		for (const std::string &x : unreachable) note += " " + x;
	}
	return j + ",\"note\":" + q(note) + "}";
}

std::string Routing::explain_json(const std::string &id)
{
	const BundleRec *rec = b.record(id);
	if (!rec) return "{\"id\":" + q(id) + ",\"error\":\"no such bundle here\"}";
	rebuild();
	const Bundles::HopChoice c = b.choose(rec->h, rec->h.path);
	char e[160];
	std::snprintf(e, sizeof e, ",\"eta\":%.0f,\"eta_s\":%.0f,\"hop_eta_s\":%.0f,\"internet\":%s", rec->eta, rec->eta > 0 ? rec->eta - r.now : -1.0,
	              rec->hop_eta > 0 ? rec->hop_eta - r.now : -1.0, rec->internet ? "true" : "false");
	std::string j = "{\"id\":" + q(id) + ",\"dst\":" + q(rec->h.dest()) + ",\"status\":" + q(rec->status) + ",\"hop\":" + q(rec->hop) + e +
	                ",\"route\":" + strarr(rec->route) + ",\"path\":" + strarr(rec->h.path) + ",\"tried\":" + strarr(rec->tried) + ",\"detail\":" + q(rec->detail);
	std::snprintf(e, sizeof e, ",\"eta_s\":%.0f,\"internet\":%s", c.eta > 0 ? c.eta - r.now : -1.0, c.internet ? "true" : "false");
	j += ",\"now\":{\"hop\":" + q(c.hop) + e + ",\"route\":" + strarr(c.route) + ",\"why\":" + q(c.why) + "}";
	return j + "}";
}

std::string Routing::state_file() const { return b.root + "/.hf-sync/route/state.json"; }

void Routing::after_pass()
{
	if (!state_loaded_) {
		state_loaded_ = true;
		std::string s;
		jsonm::Value v;
		if (slurp(state_file(), s) && jsonm::parse(s, v))
			for (auto &kv : v.o) if (kv.second.kind == jsonm::Value::STR) state_[kv.first] = kv.second.s;
	}
	rebuild();
	struct stat st;
	const bool baseline = state_.empty() && ::stat(state_file().c_str(), &st) != 0;
	std::map<std::string, std::string> now_state;
	bool changed = false;
	for (const std::string &d : destinations(false)) {
		std::string detail;
		const std::string cls = reach_class(d, detail);
		now_state[d] = cls;
		auto it = state_.find(d);
		const std::string was = it == state_.end() ? std::string() : it->second;
		if (cls == was) continue;
		changed = true;
		if (baseline || (was.empty() && cls != "rf")) continue;   // (the first look: no events; a newcomer: told when it is reachable)
		const std::string ev = cls == "rf" ? "reachable" : cls;
		if (emit) emit("route", "{\"event\":" + q(ev) + ",\"dst\":" + q(d) + ",\"was\":" + q(was) + ",\"detail\":" + q(detail) + "}");
	}
	for (auto &kv : state_)
		if (!now_state.count(kv.first)) {   // gone from the map altogether
			changed = true;
			if (kv.second != "unreachable" && emit)
				emit("route", "{\"event\":\"unreachable\",\"dst\":" + q(kv.first) + ",\"was\":" + q(kv.second) + ",\"detail\":\"no longer on the network map\"}");
		}
	if (changed || baseline) {
		state_ = now_state;
		std::string j = "{";
		bool f = true;
		for (auto &kv : state_) { j += (f ? "" : ",") + q(kv.first) + ":" + q(kv.second); f = false; }
		Folder::mkpath(b.root + "/.hf-sync/route");
		put_file(state_file(), j + "}\n");
	}
}

std::string Routing::set_schedule(const std::string &json)
{
	jsonm::Value v;
	if (!jsonm::parse(json, v) || v.kind != jsonm::Value::OBJ) return "bad schedule";
	std::vector<signum::sched::Entry> es;
	if (const jsonm::Value *a = v.get("entries"); a && a->kind == jsonm::Value::ARR)
		for (const jsonm::Value &x : a->a) {
			signum::sched::Entry e;
			std::string why;
			if (signum::sched::entry_from(x, e, why) && e.action == signum::sched::Action::SYNC) es.push_back(e);
		}
	sched = es;
	built_ = -1;
	return "";
}

}  // namespace hfsync
