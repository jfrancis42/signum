// postoffice.cpp: post offices, an optional central mail host (docs/md/postoffice.md). It extends the mail home of a
// call with several nodes (aliases.cpp) to a node run by someone else.
//
// A post office is a node that offers the service in its signed record ("pof": whom it serves, how long it keeps what
// is not collected, how much per user). A user names one or two post offices in its own record ("po": primary,
// backup). Mail is redirected only when both sides say so. Then:
//   - every station routes mail for the user to one of its post offices (Bundles::choose, before the router);
//   - the post office keeps it in the user's mailbox (the bundle store, the copy queued in the user's own peer folder
//     when there is one) and hands it over at the user's next sync, over whatever link that is;
//   - it tells the source "held" (a receipt status) when it takes custody; the user's own receipt says "delivered";
//   - what is not collected in the retention time is deleted and the source told "undeliverable: not collected";
//   - with two post offices, the one that took it copies it to the other (ordinary sync between them), and the one
//     the user collects from tells the other ("collected", a receipt status), which deletes its copy;
//   - a user's node may send everything it makes through its post office (the smart host, on by default);
//   - a source that has had no word from the post office in po_fallback_s routes directly, when it can (on by default).
//
// Nothing here is a new frame: the redirect is a routing decision each station makes from the signed records, the
// receipts are receipt entries with two more status names, and the only header addition is one byte of flags (tag 9:
// direct, replica) that, like the path, is not signed.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "bundle.hpp"
#include "nodes.hpp"
#include "folder.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <optional>

namespace hfsync {

namespace {

std::string q(const std::string &s) { return jsonm::quote(s); }
std::string i64(int64_t v) { return std::to_string((long long)v); }
std::string up(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && std::isspace((unsigned char)s[a])) a++;
	while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
	return s.substr(a, b - a);
}
bool is_dir(const std::string &p) { struct stat st; return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
bool exists(const std::string &p) { struct stat st; return ::stat(p.c_str(), &st) == 0; }
bool slurp(const std::string &p, std::string &out) { return LimitsStore::slurp(p, out); }
std::string fmt_utc(double t)
{
	char b[40];
	const time_t tt = time_t(t);
	struct tm g;
	gmtime_r(&tt, &g);
	std::strftime(b, sizeof b, "%Y-%m-%d %H:%M UTC", &g);
	return b;
}
bool call_ok(const std::string &c)
{
	if (c.empty() || c.size() > 16) return false;
	for (char x : c) if (!(std::isupper((unsigned char)x) || std::isdigit((unsigned char)x) || x == '/' || x == '-')) return false;
	return true;
}
bool label_ok(const std::string &l)
{
	if (l.empty() || l.size() > 32) return false;
	for (char c : l) if (!(std::isupper((unsigned char)c) || std::isdigit((unsigned char)c) || c == '-' || c == '_')) return false;
	return true;
}
std::vector<std::string> strs(const jsonm::Value *v)
{
	std::vector<std::string> o;
	if (v && v->kind == jsonm::Value::ARR) for (auto &x : v->a) if (x.kind == jsonm::Value::STR) o.push_back(x.s);
	return o;
}
std::string strarr(const std::vector<std::string> &v)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + q(v[i]);
	return j + "]";
}
std::string join(const std::vector<std::string> &v, const char *sep = ", ")
{
	std::string o;
	for (size_t i = 0; i < v.size(); i++) o += (i ? sep : "") + v[i];
	return o;
}
std::string days_s(int d) { return std::to_string(d) + (d == 1 ? " day" : " days"); }
bool has(const std::vector<std::string> &v, const std::string &x) { return std::find(v.begin(), v.end(), x) != v.end(); }
// One entry of an office's list as written: CALL, CALL-2 or @LABEL ("" = not valid)
std::string po_user_norm(const std::string &u0)
{
	const std::string u = up(trim(u0));
	if (!u.empty() && u[0] == '@') return label_ok(u.substr(1)) ? u : std::string();
	return call_ok(u) ? u : std::string();
}

}  // namespace

// ---------------------------------------------------------------- what an office offers

std::string PoOffer::json() const
{
	std::string j = "{\"on\":" + std::string(on ? "1" : "0") + ",\"o\":" + (open ? "1" : "0") + ",\"d\":" + std::to_string(days) + ",\"q\":" + i64(quota) + ",\"u\":[";
	for (size_t i = 0; i < users.size(); i++) j += (i ? "," : "") + q(users[i]);
	return j + "]}";
}

bool PoOffer::from_json(const jsonm::Value &v)
{
	if (v.kind != jsonm::Value::OBJ) return false;
	*this = PoOffer();
	on = v.num("on", 1) != 0;   // (in a record, the key's presence says it is on)
	open = v.num("o") != 0;
	days = int(std::min(365.0, std::max(1.0, v.num("d", 30))));
	quota = int64_t(std::max(0.0, v.num("q", 10e6)));
	for (const std::string &u : strs(v.get("u"))) {
		const std::string n = po_user_norm(u);
		if (!n.empty() && users.size() < PO_MAX_USERS && !has(users, n)) users.push_back(n);
	}
	return true;
}

// ---------------------------------------------------------------- the map's side (Nodes)

bool Nodes::po_serves(const PoOffer &o, const std::string &user, const NodeBody *ub) const
{
	if (!o.on) return false;
	if (o.open) return true;
	if (has(o.users, user) || has(o.users, node_base_call(user))) return true;
	if (ub) for (const NodeLabel &l : ub->labels) if (has(o.users, "@" + l.name)) return true;
	return false;
}

PoView Nodes::post_office(const std::string &dst0) const
{
	PoView v;
	const std::string dst = up(trim(dst0));
	v.user = dst;
	if (dst.empty() || dst[0] == '@') return v;
	if (now_ <= 0) now_ = now();
	auto body_of = [&](const std::string &c) -> const NodeBody * {
		auto it = held_.find(c);
		return it != held_.end() && (c == me || routable(c)) ? &it->second.rec.body : nullptr;
	};
	// whose setting: a call with several nodes, its mail home's (else the newest among its nodes); a node, its own
	const NodeBody *ub = nullptr;
	const CallView cv = call_view(dst);
	if (!cv.members.empty()) {
		int64_t best = -1;
		for (const std::string &m : cv.members) {
			const NodeBody *b = body_of(m);
			const std::vector<std::string> p = m == me ? po : b ? b->po : std::vector<std::string>();
			const int64_t t = m == me ? int64_t(po_t) : b ? b->po_t : -1;
			if (m == cv.home) { v.named = p; ub = b; break; }
			if (t > best) { best = t; v.named = p; ub = b; }
		}
	} else if (dst == me) {
		v.named = po;
		ub = body_of(me);
	} else if (const NodeBody *b = body_of(dst)) {
		v.named = b->po;
		ub = b;
	}
	for (const std::string &p : v.named) {
		if (p == dst || node_base_call(p) == node_base_call(dst)) continue;   // (one's own node is the mail home, not a post office)
		const PoOffer *o = nullptr;
		if (p == me) { if (po_offer.on) o = &po_offer; }
		else if (const NodeBody *b = body_of(p); b && b->has_pof && b->pof.on) o = &b->pof;
		if (!o) { v.note += (v.note.empty() ? "" : "; ") + p + " offers no post office here (no valid record saying so)"; continue; }
		if (!po_serves(*o, dst, ub)) { v.note += (v.note.empty() ? "" : "; ") + p + " does not list " + dst + " among the stations it serves"; continue; }
		if (v.offices.empty()) v.days = o->days;
		v.offices.push_back(p);
	}
	if (!v.named.empty() && v.offices.empty()) v.note += ": mail for " + dst + " is not redirected";
	return v;
}

std::vector<std::string> Nodes::po_users() const
{
	std::vector<std::string> u;
	if (!po_offer.on) return u;
	for (auto &kv : held_) {
		if (kv.first == me || !routable(kv.first) || !has(kv.second.rec.body.po, me)) continue;
		if (po_serves(po_offer, kv.first, &kv.second.rec.body)) u.push_back(kv.first);
	}
	return u;
}

std::string Nodes::set_post_offices(const std::vector<std::string> &offices)
{
	std::vector<std::string> v;
	for (const std::string &x0 : offices) {
		const std::string x = up(trim(x0));
		if (x.empty()) continue;
		if (!call_ok(x)) return x0 + " is not a node name";
		if (x == me) return "this station cannot be its own post office";
		if (node_base_call(x) == node_base_call(me)) return x + " is one of this call's own nodes: that is the mail home, not a post office";
		if (has(v, x)) continue;
		if (int(v.size()) >= PO_MAX) return "at most two post offices: a primary and a backup";
		v.push_back(x);
	}
	po = v;
	po_t = now();
	force_ = true;
	return save_config();
}

std::string Nodes::set_po_offer(const PoOffer &o0)
{
	PoOffer o = o0;
	o.users.clear();
	for (const std::string &u : o0.users) {
		const std::string n = po_user_norm(u);
		if (n.empty()) return u + " is not a call, a node id or an @label";
		if (o.users.size() >= PO_MAX_USERS) return "at most " + std::to_string(PO_MAX_USERS) + " entries";
		if (!has(o.users, n)) o.users.push_back(n);
	}
	if (o.days < 1 || o.days > 365) return "retention: 1 to 365 days";
	if (o.quota < 0) return "the quota cannot be negative";
	po_offer = o;
	force_ = true;
	return save_config();
}

std::string Nodes::po_json() const
{
	const PoView mine = post_office(me);
	const std::vector<std::string> users = po_users();
	char t[48];
	std::snprintf(t, sizeof t, "%.0f", po_t);
	return "{\"named\":" + strarr(po) + ",\"t\":" + t + ",\"offices\":" + strarr(mine.offices) + ",\"note\":" + q(mine.note) + ",\"offer\":{\"on\":" +
	       (po_offer.on ? "true" : "false") + ",\"open\":" + (po_offer.open ? "true" : "false") + ",\"users\":" + strarr(po_offer.users) +
	       ",\"days\":" + std::to_string(po_offer.days) + ",\"quota\":" + i64(po_offer.quota) + "},\"users\":" + strarr(users) + "}";
}

// ---------------------------------------------------------------- the bundles' side

bool Bundles::po_choose(const BundleHeader &h, const std::vector<std::string> &path, HopChoice &out) const
{
	if (!po_view || (bundle_po_flags(h) & BUNDLE_PO_DIRECT) || h.type == "custody") return false;
	const std::string dst = h.dest();
	auto onpath = [&](const std::string &x) { return has(path, x); };
	if (!dst.empty() && dst[0] != '@') {
		const PoView pv = po_view(dst);
		if (!pv.offices.empty()) {
			if (has(pv.offices, me)) {
				// this station is the destination's post office: its mailbox. It goes to the user's own node at the next
				// sync with it, and nowhere else
				out = HopChoice();
				out.mbox = dst;
				std::vector<std::string> nodes = {dst};
				if (call_view) {
					const CallView cv = call_view(dst);
					if (!cv.members.empty()) {
						nodes.clear();
						if (!cv.home.empty()) nodes.push_back(cv.home);
						for (const std::string &m : cv.members) if (!has(nodes, m)) nodes.push_back(m);
					}
				}
				for (const std::string &x : nodes)
					if (x != me && !onpath(x) && is_dir(root + "/" + x)) {
						out.hop = x;
						out.why = "in " + dst + "'s mailbox here (its post office): goes with the next sync with " + x;
						return true;
					}
				out.why = "in " + dst + "'s mailbox here (its post office): waits for " + dst + " to collect it";
				return true;
			}
			std::vector<std::string> t;
			for (const std::string &o : pv.offices) if (!onpath(o) && o != me) t.push_back(o);
			if (!t.empty()) { out = po_toward(h, path, t, dst + "'s post office"); return true; }
			// (every post office is on the path already: on to the destination itself)
		}
	}
	// the smart host: everything made here goes through this station's own post office, which routes it. Not receipts:
	// they go back the way the router finds (to the source's own post office, when it has one), so a receipt for a
	// station only this one links with never waits at an office that has no way to it
	if (po_smarthost && h.src == me && h.path.size() <= 1 && h.type != "receipt") {
		const PoView mine = po_view(me);
		std::vector<std::string> t;
		for (const std::string &o : mine.offices) if (!onpath(o) && o != me && o != dst) t.push_back(o);
		if (!t.empty()) { out = po_toward(h, path, t, "this station's post office"); return true; }
	}
	return false;
}

Bundles::HopChoice Bundles::po_toward(const BundleHeader &h, const std::vector<std::string> &path, const std::vector<std::string> &targets, const std::string &what) const
{
	auto ok = [&](const std::string &x) { return !x.empty() && x != me && !has(path, x); };
	HopChoice best;
	bool have = false;
	std::vector<std::string> whys;
	for (const std::string &t : targets) {
		HopChoice c;
		auto it = routes.find(t);
		if (it != routes.end() && ok(it->second)) { c.hop = it->second; c.why = "by the static route for " + t; }
		else if (route_fn) {
			BundleHeader x = h;
			x.dst = {t};
			c = route_fn(x, path);
		} else if (is_dir(root + "/" + t)) c.hop = t;
		if (!ok(c.hop)) { whys.push_back(t + ": " + (c.why.empty() ? "no route yet" : c.why)); continue; }
		c.po = t;
		if (!have || (c.eta > 0 && (best.eta <= 0 || c.eta < best.eta))) { best = c; have = true; }
	}
	if (!have) {
		auto it = routes.find("*");
		if (it != routes.end() && ok(it->second)) {
			best.hop = it->second;
			best.po = targets[0];
			best.why = "toward " + what + " " + targets[0] + " by the * route";
			return best;
		}
		best.po = targets[0];
		best.why = "waiting for a route to " + what + " " + join(targets, " or ") + " (" + join(whys, "; ") + ")";
		return best;
	}
	best.why = "through " + what + " " + best.po + (best.why.empty() ? std::string() : "; " + best.why);
	return best;
}

bool Bundles::po_enter(BundleRec &r, const std::string &user)
{
	if (seen_.count("c:" + r.h.id.substr(0, 16))) {   // the user took it from its other post office already
		drop_copies(r);
		set_status(r, "delivered", "collected by " + user + " at its other post office already: this copy deleted");
		return false;
	}
	const PoOffer o = po_offer ? po_offer() : PoOffer();
	if (o.quota > 0) {
		int64_t sum = 0;
		for (auto &kv : idx_) if (kv.second.mbox == user && !kv.second.final_() && kv.first != r.h.id) sum += kv.second.h.size;
		if (sum + r.h.size > o.quota) {
			drop_copies(r);
			const std::string why = "undeliverable: " + user + "'s mailbox at " + me + " is full (" + fmt_bytes(double(sum)) + " held, " + fmt_bytes(double(o.quota)) + " allowed)";
			set_status(r, "failed", "refused: " + why);
			if (!r.replica && r.h.src != me && r.wants_receipt()) receipts_out_[r.h.src].push_back(Receipt{r.h.id, "failed", why, int64_t(now_)});
			if (emit) emit("info", "{\"text\":" + q("bundle " + r.h.id.substr(0, 8) + " from " + r.h.src + " refused: " + why) + "}");
			return false;
		}
	}
	r.mbox = user;
	r.mbox_t = now_;
	dirty_ = true;
	if (!r.replica && r.h.src != me && r.wants_receipt())
		receipts_out_[r.h.src].push_back(Receipt{r.h.id, BUNDLE_HELD, "kept " + days_s(o.days), int64_t(now_)});
	if (!r.replica && po_view) {   // the user's other post office gets a copy
		const PoView pv = po_view(user);
		for (const std::string &x : pv.offices)
			if (x != me && !has(r.h.path, x)) { r.rep = x; r.rep_st.clear(); break; }
	}
	return true;
}

bool Bundles::po_keep(BundleRec &r)
{
	if (r.final_()) return false;
	const PoOffer o = po_offer ? po_offer() : PoOffer();
	const double keep = double(std::max(1, o.days)) * 86400;
	if (now_ - r.mbox_t > keep) {
		if (r.rep_st == "queued") ::unlink((out_dir(r.rep, me) + "/" + r.rep_outn).c_str());
		r.rep_st.clear();
		drop_copies(r);
		const std::string why = "undeliverable: not collected in " + days_s(o.days) + " (held at " + me + " for " + r.mbox + ")";
		set_status(r, "expired", why + ": deleted");
		if (!r.replica && r.h.src != me && r.wants_receipt()) receipts_out_[r.h.src].push_back(Receipt{r.h.id, "failed", why, int64_t(now_)});
		return true;
	}
	if (r.rep.empty() || !r.stored) return false;
	// the copy for the user's other post office: written to that office's folder once the two sync (ordinary sync
	// carries it); taken (custody) when the file is gone again
	if (r.rep_st.empty() && is_dir(root + "/" + r.rep)) {
		Bundle b;
		if (!load_bundle(r.h.id, b)) return false;
		b.h.path = r.h.path;
		bundle_set_po_flags(b.h, bundle_po_flags(b.h) | BUNDLE_PO_REPLICA);
		r.rep_outn = std::to_string(r.h.prio) + "-" + r.h.id.substr(0, BUNDLE_NAME_ID) + "-po" + BUNDLE_EXT;
		if (Folder(root + "/" + r.rep).write_atomic(".signum/out/" + me + "/" + r.rep_outn, bundle_encode(b), std::nullopt)) {
			r.rep_st = "queued";
			dirty_ = true;
		}
	} else if (r.rep_st == "queued" && !exists(out_dir(r.rep, me) + "/" + r.rep_outn)) {
		r.rep_st = "done";
		dirty_ = true;
	}
	return false;
}

void Bundles::po_collected(BundleRec &r, const std::string &by)
{
	std::vector<std::string> tell;
	if (!r.rep.empty()) {
		bool handed_on = r.rep_st == "done";
		if (r.rep_st == "queued") {
			State st(root + "/.hf-sync/" + r.rep, r.rep);
			handed_on = st.base.count(".signum/out/" + me + "/" + r.rep_outn) > 0;
			if (!handed_on) ::unlink((out_dir(r.rep, me) + "/" + r.rep_outn).c_str());
		}
		if (handed_on) tell.push_back(r.rep);
		r.rep_st = "done";
	}
	if (r.replica && r.h.path.size() >= 2) {   // the post office that made this copy keeps its own
		const std::string from = r.h.path[r.h.path.size() - 2];
		if (from != me && !has(tell, from)) tell.push_back(from);
	}
	for (const std::string &o : tell) receipts_out_[o].push_back(Receipt{r.h.id, BUNDLE_COLLECTED, "by " + by, int64_t(now_)});
	drop_copies(r);
	set_status(r, "delivered", "collected by " + by + " from its mailbox here " + fmt_utc(now_) + (tell.empty() ? std::string() : "; " + join(tell) + " told to delete its copy"));
}

void Bundles::po_fallback_check(BundleRec &r)
{
	if (!po_fallback || (bundle_po_flags(r.h) & BUNDLE_PO_DIRECT) || r.final_() || r.status == "mailbox") return;
	if (r.status == "custody" && r.custody == r.po) return;   // the post office has it
	if (now_ - double(r.h.created) < po_fallback_s) return;
	double &nx = po_fb_next_[r.h.id];
	if (now_ < nx) return;
	nx = now_ + 600;
	BundleHeader x = r.h;
	bundle_set_po_flags(x, bundle_po_flags(x) | BUNDLE_PO_DIRECT);
	const HopChoice d = choose(x, r.h.path);
	if (d.hop.empty() || d.hop == me) return;   // no direct route either: it keeps waiting for the post office
	Bundle b;
	if (!load_bundle(r.h.id, b)) return;
	bundle_set_po_flags(b.h, bundle_po_flags(b.h) | BUNDLE_PO_DIRECT);
	if (!store(b)) return;
	bundle_set_po_flags(r.h, bundle_po_flags(r.h) | BUNDLE_PO_DIRECT);
	const std::string was = r.po;
	unplace(r);
	r.resends++;
	r.hop.clear();
	place(r);
	po_fb_next_.erase(r.h.id);
	const std::string note = "no word from the post office " + was + " in " + fmt_dur(po_fallback_s) + ": sent directly (the fallback)";
	if (r.status == "queued") set_status(r, "queued", note + "; " + r.detail);
	if (emit) emit("info", "{\"text\":" + q("bundle " + r.h.id.substr(0, 8) + " for " + r.h.dest() + ": " + note) + "}");
}

// At a post office: each user's own folder gets .signum/po/<ME>.json, what waits for it here (count, bytes, the
// oldest), so the user sees it after any sync with this office, even one cut short.
void Bundles::po_status_files()
{
	struct Box { int n = 0; int64_t bytes = 0; double oldest = 0; };
	std::map<std::string, Box> box;
	for (auto &kv : idx_) {
		const BundleRec &r = kv.second;
		if (r.mbox.empty() || r.final_()) continue;
		Box &b = box[r.hop.empty() ? r.mbox : r.hop];
		b.n++;
		b.bytes += r.h.size;
		if (b.oldest <= 0 || r.mbox_t < b.oldest) b.oldest = r.mbox_t;
	}
	const bool offering = po_offer && po_offer().on;
	if (!offering && box.empty()) return;
	for (const std::string &p : peers()) {
		const std::string f = root + "/" + p + "/.signum/po/" + me + ".json";
		auto it = box.find(p);
		if (it == box.end() && !exists(f)) continue;
		const Box b = it == box.end() ? Box() : it->second;
		char t[48];
		std::snprintf(t, sizeof t, "%.0f", b.oldest);
		const std::string j = "{\"v\":1,\"po\":" + q(me) + ",\"user\":" + q(p) + ",\"n\":" + std::to_string(b.n) + ",\"bytes\":" + i64(b.bytes) + ",\"oldest\":" + t + "}\n";
		std::string cur;
		if (slurp(f, cur) && cur == j) continue;
		Folder(root + "/" + p).write_atomic(".signum/po/" + me + ".json", j, std::nullopt);
	}
}

std::string Bundles::set_po(const jsonm::Value &v)
{
	load_config();
	if (const jsonm::Value *x = v.get("smarthost"); x && x->kind == jsonm::Value::BOOL) po_smarthost = x->b;
	if (const jsonm::Value *x = v.get("fallback"); x && x->kind == jsonm::Value::BOOL) po_fallback = x->b;
	if (v.get("fallback_h")) {
		const double h = v.num("fallback_h");
		if (!(h >= 0.1 && h <= 24 * 30)) return "fallback_h: 0.1 to 720 hours";
		po_fallback_s = h * 3600;
	}
	return save_config() ? "" : "cannot write " + dir + "/config.json";
}

std::string Bundles::po_json() const
{
	char b[160];
	std::snprintf(b, sizeof b, "{\"smarthost\":%s,\"fallback\":%s,\"fallback_h\":%g", po_smarthost ? "true" : "false", po_fallback ? "true" : "false", po_fallback_s / 3600);
	std::string j = b;
	// the mailboxes here (as a post office)
	std::map<std::string, std::vector<const BundleRec *>> box;
	for (auto &kv : idx_) if (!kv.second.mbox.empty() && !kv.second.final_()) box[kv.second.mbox].push_back(&kv.second);
	j += ",\"mailboxes\":[";
	bool f = true;
	for (auto &kv : box) {
		int64_t bytes = 0;
		double oldest = 0;
		std::string items;
		for (size_t i = 0; i < kv.second.size(); i++) {
			const BundleRec &r = *kv.second[i];
			bytes += r.h.size;
			if (oldest <= 0 || r.mbox_t < oldest) oldest = r.mbox_t;
			std::snprintf(b, sizeof b, ",\"size\":%lld,\"since\":%.0f,\"created\":%lld", (long long)r.h.size, r.mbox_t, (long long)r.h.created);
			items += (i ? "," : "") + std::string("{\"id\":") + q(r.h.id) + ",\"src\":" + q(r.h.src) + ",\"type\":" + q(r.h.type) + ",\"name\":" + q(r.h.name) + b +
			         ",\"status\":" + q(r.status) + ",\"detail\":" + q(r.detail) + ",\"replica\":" + (r.replica ? "true" : "false") + ",\"rep\":" + q(r.rep) +
			         ",\"rep_st\":" + q(r.rep_st) + "}";
		}
		std::snprintf(b, sizeof b, ",\"n\":%zu,\"bytes\":%lld,\"oldest\":%.0f", kv.second.size(), (long long)bytes, oldest);
		j += (f ? "" : ",") + std::string("{\"user\":") + q(kv.first) + b + ",\"items\":[" + items + "]}";
		f = false;
	}
	// what this station sent toward a post office and is still on its way
	j += "],\"via\":[";
	f = true;
	int k = 0;
	for (auto &kv : idx_) {
		const BundleRec &r = kv.second;
		if (r.role != "source" || r.po.empty() || r.final_() || ++k > 100) continue;
		j += (f ? "" : ",") + std::string("{\"id\":") + q(r.h.id) + ",\"dst\":" + q(r.h.dest()) + ",\"po\":" + q(r.po) + ",\"status\":" + q(r.status) + ",\"detail\":" + q(r.detail) + "}";
		f = false;
	}
	// what this station's post offices said waits there for it (their .signum/po/<PO>.json, as of the last sync)
	j += "],\"held_for_me\":[";
	f = true;
	if (po_view) {
		const PoView mine = po_view(me);
		for (const std::string &o : mine.named) {
			std::string s;
			jsonm::Value v;
			if (!slurp(root + "/" + o + "/.signum/po/" + o + ".json", s) || !jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) continue;
			std::snprintf(b, sizeof b, ",\"n\":%lld,\"bytes\":%lld,\"oldest\":%.0f", (long long)v.num("n"), (long long)v.num("bytes"), v.num("oldest"));
			j += (f ? "" : ",") + std::string("{\"po\":") + q(o) + b + "}";
			f = false;
		}
	}
	return j + "]}";
}

}  // namespace hfsync
