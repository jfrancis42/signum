// areas.cpp: OSPF-style areas and the backbone, beside the node records (nodes.hpp; docs/md/routing.md "Areas and the
// backbone", docs/md/nodes.md "Areas and the active list").
//
// A station may name an area (--area, the Network tab, node_area). Its record then carries the area ("ar") and, at a
// backbone node (--backbone: typically an HF hub), "bb":1. Such a record floods only within its area, and a backbone
// node's among the backbone nodes too (Nodes::in_scope), so a leaf holds the detailed records of its own area and
// nothing of the others (but its direct neighbours' own records, which every station hands its neighbours).
//
// What crosses the areas is the ACTIVE LIST: each backbone node publishes one small signed summary of its area (per
// station: call, when last seen, labels; no links, frequencies or plans), and the summaries flood to every station that
// uses areas. A leaf routes a bundle for another area's station to the nearest backbone node of its own area; a backbone
// node routes it on the backbone records to that area's backbone nodes; there, the area's own records take it on. Labels
// held in other areas are on the active list too, so @HQ stays findable from anywhere.
//
// With no area set, nothing here acts: no "ar" in the record, no "+areas" in the summary, no summaries, no scope.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "os_compat.hpp"
#include "nodes.hpp"
#include "checks.hpp"
#include "folder.hpp"
#include "sha256.hpp"
#include "signing.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hfsync {

namespace {

std::string q(const std::string &s) { return jsonm::quote(s); }
std::string i64(int64_t v) { return std::to_string((long long)v); }
std::string up(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
bool slurp(const std::string &p, std::string &out) { return LimitsStore::slurp(p, out); }
bool put_file(const std::string &p, const std::string &d) { return LimitsStore::write_file(p, d); }
std::string sha_hex(const std::string &d) { Sha256 s; s.update(d); return s.hex(); }
bool ends_with(const std::string &s, const std::string &e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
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
std::vector<std::string> ls_files(const std::string &d)
{
	std::vector<std::string> v;
	DIR *dd = ::opendir(d.c_str());
	if (!dd) return v;
	for (dirent *e; (e = ::readdir(dd));) {
		const std::string n = e->d_name;
		struct stat st;
		if (n[0] == '.' || ::lstat((d + "/" + n).c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
		v.push_back(n);
	}
	::closedir(dd);
	std::sort(v.begin(), v.end());
	return v;
}
std::string strs_json(const std::vector<std::string> &v)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + q(v[i]);
	return j + "]";
}
std::string labels_text(const std::vector<NodeLabel> &ls)   // "HQ +ALL-NM": a group label marked "+"
{
	std::string t;
	for (const NodeLabel &l : ls) t += (t.empty() ? "" : " ") + std::string(l.group ? "+" : "") + l.name;
	return t;
}
std::vector<NodeLabel> labels_from(const std::string &t)
{
	std::vector<NodeLabel> v;
	for (size_t a = 0; a < t.size() && v.size() < 32;) {
		size_t b = t.find(' ', a);
		if (b == std::string::npos) b = t.size();
		std::string w = t.substr(a, b - a);
		const bool g = !w.empty() && w[0] == '+';
		if (g) w = w.substr(1);
		if (label_ok(w)) v.push_back(NodeLabel{w, g});
		a = b + 1;
	}
	return v;
}
constexpr double kSkew = 600;   // (as for records: issued further ahead of our clock than this is refused)

}  // namespace

std::string area_norm(const std::string &a0)
{
	size_t a = 0, b = a0.size();
	while (a < b && std::isspace((unsigned char)a0[a])) a++;
	while (b > a && std::isspace((unsigned char)a0[b - 1])) b--;
	const std::string s = up(a0.substr(a, b - a));
	if (s.empty() || s.size() > 16 || s == "NONE" || s == "-") return "";
	for (char c : s) if (!(std::isupper((unsigned char)c) || std::isdigit((unsigned char)c) || c == '-' || c == '_')) return "";
	return s;
}

// ---------------------------------------------------------------- the summary file

std::string AreaSum::encode() const
{
	std::string o = AREA_MAGIC;
	o += char(AREA_FORMAT);
	o += char(1 | (is_signed ? 0 : 0x80));
	const uint32_t n = uint32_t(doc.size());
	o += char((n >> 24) & 0xFF); o += char((n >> 16) & 0xFF); o += char((n >> 8) & 0xFF); o += char(n & 0xFF);
	o += doc;
	if (is_signed) o.append(reinterpret_cast<const char *>(sig.data()), sig.size());
	return o;
}

bool AreaSum::decode(const std::string &b, AreaSum &s, std::string &err)
{
	s = AreaSum();
	if (b.size() > AREA_MAX_BYTES) { err = "larger than " + std::to_string(AREA_MAX_BYTES) + " bytes"; return false; }
	if (b.size() < 10 || b.compare(0, 4, AREA_MAGIC) != 0) { err = "not an area summary"; return false; }
	if (const std::string w = signum::flavor::check(signum::flavor::Fmt::AreaFile, (unsigned char)b[4]); !w.empty()) { err = w; return false; }
	if (((unsigned char)b[5] & 0x7F) != 1) { err = "an unknown summary kind"; return false; }
	s.is_signed = !((unsigned char)b[5] & 0x80);
	const size_t sn = s.is_signed ? 64 : 0;
	const size_t n = (size_t((unsigned char)b[6]) << 24) | (size_t((unsigned char)b[7]) << 16) | (size_t((unsigned char)b[8]) << 8) | size_t((unsigned char)b[9]);
	if (10 + n + sn != b.size()) { err = "a bad length"; return false; }
	s.doc = b.substr(10, n);
	if (sn) std::memcpy(s.sig.data(), b.data() + 10 + n, 64);
	jsonm::Value v;
	if (!jsonm::parse(s.doc, v) || v.kind != jsonm::Value::OBJ) { err = "the summary is not JSON"; return false; }
	s.v = int(v.num("v", 1));
	s.call = v.str("c");
	s.area = area_norm(v.str("a"));
	s.net = v.str("net");
	s.seq = int64_t(v.num("s", -1));
	s.iss = int64_t(v.num("i"));
	s.exp = int64_t(v.num("e"));
	if (!call_ok(s.call)) { err = "the summary's call sign is missing or not valid"; return false; }
	if (s.area.empty()) { err = "the summary names no area"; return false; }
	if (s.seq < 0) { err = "the summary has no sequence number"; return false; }
	if (!key_from_b64(v.str("k"), s.key)) { err = "the summary has no node key"; return false; }
	s.flavor = signum::flavor::parse(v.get("fl"));
	if (const jsonm::Value *m = v.get("m"); m && m->kind == jsonm::Value::ARR) {
		if (m->a.size() > AREA_MAX_MEMBERS) { err = "more than " + std::to_string(AREA_MAX_MEMBERS) + " members"; return false; }
		for (const jsonm::Value &x : m->a) {   // (a member that does not read is skipped, never the summary)
			if (x.kind != jsonm::Value::ARR || x.a.size() < 2 || x.a[0].kind != jsonm::Value::STR || x.a[1].kind != jsonm::Value::NUM) continue;
			AreaMember e;
			e.call = x.a[0].s;
			if (!call_ok(e.call)) continue;
			e.seen = int64_t(x.a[1].n) * 3600;
			if (x.a.size() > 2 && x.a[2].kind == jsonm::Value::STR) e.labels = labels_from(x.a[2].s);
			// (where it was last seen and how it is operated: routing.md "Portable and mobile destinations")
			if (x.a.size() > 4 && x.a[3].kind == jsonm::Value::STR && x.a[4].kind == jsonm::Value::NUM && call_ok(x.a[3].s)) { e.at = x.a[3].s; e.at_t = int64_t(x.a[4].n) * 3600; }
			if (x.a.size() > 5 && x.a[5].kind == jsonm::Value::STR) e.kd = x.a[5].s.substr(0, 8);
			s.members.push_back(e);
		}
	}
	// stations of other areas this area's stations had a contact with: [call, at, hours, kd]
	if (const jsonm::Value *m = v.get("x"); m && m->kind == jsonm::Value::ARR)
		for (const jsonm::Value &x : m->a) {
			if (s.visitors.size() >= AREA_MAX_MEMBERS) break;
			if (x.kind != jsonm::Value::ARR || x.a.size() < 3 || x.a[0].kind != jsonm::Value::STR || x.a[1].kind != jsonm::Value::STR || x.a[2].kind != jsonm::Value::NUM) continue;
			AreaMember e;
			e.call = x.a[0].s;
			e.at = x.a[1].s;
			if (!call_ok(e.call) || !call_ok(e.at)) continue;
			e.at_t = int64_t(x.a[2].n) * 3600;
			if (x.a.size() > 3 && x.a[3].kind == jsonm::Value::STR) e.kd = x.a[3].s.substr(0, 8);
			s.visitors.push_back(e);
		}
	return true;
}

bool AreaSum::verify(std::string &err) const
{
	if (exp <= iss) { err = "it expires before it was issued"; return false; }
	if (is_signed && signing::built() && !ed25519::verify(key, signed_bytes(doc), sig)) { err = "the signature does not verify"; return false; }
	return true;
}

std::string AreaSum::hash8() const { return sha_hex(doc).substr(0, 8); }

std::string AreaSum::member_key() const
{
	std::string k = area + "\n";
	for (const AreaMember &m : members) k += m.call + " " + labels_text(m.labels) + " " + m.at + " " + m.kd + "\n";   // (a new last-seen node is a change)
	for (const AreaMember &m : visitors) k += "x " + m.call + " " + m.at + " " + m.kd + "\n";
	return k;
}

// ---------------------------------------------------------------- this station's area

std::string kind_parse(const std::string &spec, std::string &err)
{
	bool f = false, p = false, m = false;
	std::string t;
	auto word = [&](std::string w) {
		for (auto &c : w) c = char(std::tolower((unsigned char)c));
		if (w.empty() || w == "none" || w == "-" || w == "unspecified") return true;
		if (w == "fixed" || w == "f") f = true;
		else if (w == "portable" || w == "p") p = true;
		else if (w == "mobile" || w == "m") m = true;
		else if (w.size() > 1 && w.find_first_not_of("fpm") == std::string::npos) { f |= w.find('f') != std::string::npos; p |= w.find('p') != std::string::npos; m |= w.find('m') != std::string::npos; }
		else { err = "\"" + w + "\": fixed, portable, mobile (any of them, with commas) or none"; return false; }
		return true;
	};
	for (const char c : spec + ",") {
		if (c == ',' || c == ' ' || c == '+' || c == '/' || c == ';') { if (!t.empty() && !word(t)) return ""; t.clear(); }
		else t += c;
	}
	std::string o;
	if (f) o += 'f';
	if (p) o += 'p';
	if (m) o += 'm';
	return o;
}

std::vector<std::string> kind_words(const std::string &letters)
{
	std::vector<std::string> w;
	if (letters.find('f') != std::string::npos) w.push_back("fixed");
	if (letters.find('p') != std::string::npos) w.push_back("portable");
	if (letters.find('m') != std::string::npos) w.push_back("mobile");
	return w;
}

std::string Nodes::set_kind(const std::string &spec)
{
	std::string err;
	const std::string k = kind_parse(spec, err);
	if (!err.empty()) return err;
	kind = k;
	force_ = true;
	return save_config();
}

std::string Nodes::set_power(bool on)
{
	emergency_power = on;
	force_ = true;
	return save_config();
}

std::string Nodes::my_area() const { return fixed_area.empty() ? area : fixed_area == "-" ? std::string() : fixed_area; }

bool Nodes::my_backbone() const { return !my_area().empty() && (fixed_backbone >= 0 ? fixed_backbone == 1 : backbone); }

bool Nodes::areas_on() const { return !my_area().empty() || !sums_.empty(); }

std::string Nodes::set_area(const std::string &a, bool bb)
{
	const std::string n = area_norm(a);
	std::string t = a;
	t.erase(std::remove_if(t.begin(), t.end(), [](char c) { return std::isspace((unsigned char)c); }), t.end());
	if (n.empty() && !t.empty() && up(t) != "NONE" && t != "-") return "an area is 1-16 letters, digits, - or _ (or none)";
	area = n;
	backbone = !n.empty() && bb;
	force_ = true;
	return save_config();
}

bool Nodes::in_scope(const NodeBody &b, const std::string &call, const std::string &peer) const
{
	if (b.area.empty() || call == me) return true;   // no area: everywhere, as before; ours: to every neighbour
	// a backbone node's record goes to every station, whatever its area (owner, 2026-12-28): every leaf knows every hub
	// to try when its own fail
	if (b.bb) return true;
	auto it = held_.find(peer);
	if (it == held_.end()) return false;   // (a peer whose record is not here yet: its area is not known; next pass)
	return it->second.rec.body.area == b.area;
}

std::map<std::string, ActiveEntry> Nodes::active() const
{
	std::map<std::string, ActiveEntry> m;
	for (const auto &kv : sums_) {
		const AreaSum &s = kv.second.s;
		if (double(s.exp) <= now_) continue;
		for (const AreaMember &x : s.members) {
			ActiveEntry &e = m[x.call];
			if (e.call.empty() || x.seen > e.seen) { e.call = x.call; e.seen = x.seen; e.area = s.area; e.labels = x.labels; }   // (the newest sighting)
			if (!x.at.empty() && x.at_t > e.at_t) { e.at = x.at; e.at_t = x.at_t; }
			if (!x.kd.empty()) e.kd = x.kd;
			e.by.push_back(s.call);
		}
	}
	// visitors: a station of another area seen at a station of this one (it moves: routing.md "Portable and mobile
	// destinations"). Only where it was seen, and only for a station some area lists as a member
	for (const auto &kv : sums_) {
		const AreaSum &s = kv.second.s;
		if (double(s.exp) <= now_) continue;
		for (const AreaMember &x : s.visitors) {
			auto it = m.find(x.call);
			if (it == m.end()) continue;
			if (x.at_t > it->second.at_t) { it->second.at = x.at; it->second.at_t = x.at_t; }
			if (it->second.kd.empty() && !x.kd.empty()) it->second.kd = x.kd;
		}
	}
	return m;
}

namespace {
// this station's own last contact with a peer (any transport): its contact history (route.cpp note_contact)
int64_t own_contact(const std::string &root, const std::string &peer)
{
	std::string s;
	jsonm::Value v;
	if (!slurp(root + "/.hf-sync/" + peer + "/contacts.json", s) || !jsonm::parse(s, v)) return 0;
	double last = 0;
	if (const jsonm::Value *t = v.get("tr"))
		for (auto &kv : t->o) last = std::max(last, kv.second.num("last"));
	return int64_t(last);
}
}  // namespace

// Sightings are compared to the day: a record carries each link's last contact to the day, so two sightings on the same
// day are a tie, and the tie goes to this station, then to the one listed first (routing.md "Portable and mobile").
bool Nodes::last_seen(const std::string &call, std::string &at, int64_t &t) const
{
	at.clear();
	t = 0;
	int64_t best_day = -1;
	auto offer = [&](const std::string &who, int64_t when) {
		if (who.empty() || who == call || when <= 0) return;
		const int64_t day = when / 86400;
		if (day > best_day || (day == best_day && who == me && at != me)) { best_day = day; at = who; t = when; }
	};
	offer(me, own_contact(root, call));
	for (const auto &kv : held_) {
		if (!routable(kv.first) && kv.first != me) continue;
		const NodeBody &b = kv.second.rec.body;
		for (const NodeLink &l : b.links) {
			if (kv.first == call) offer(l.peer, l.last);
			else if (l.peer == call) offer(kv.first, l.last);
		}
	}
	const auto al = active();
	if (auto e = al.find(call); e != al.end()) offer(e->second.at, e->second.at_t);
	return !at.empty();
}

StageView Nodes::stage_view(const std::string &call) const
{
	StageView v;
	std::string kd;
	if (auto it = held_.find(call); it != held_.end() && double(it->second.rec.env.exp) > now_) kd = it->second.rec.body.kd;
	else {
		const auto al = active();
		if (auto e = al.find(call); e != al.end()) kd = e->second.kd;
	}
	v.roams = kd.find('p') != std::string::npos || kd.find('m') != std::string::npos;
	v.kind = kd.find('m') != std::string::npos ? "mobile" : v.roams ? "portable" : "";
	v.area = area_of(call);
	v.backbone = backbone_nodes(v.area);
	if (!v.area.empty() && my_backbone() && my_area() == v.area) v.backbone.insert(v.backbone.begin(), me);
	const CallView cv = call_view(call);
	if (!cv.home.empty()) v.home = cv.home;
	else {
		const PoView pv = post_office(call);
		if (!pv.offices.empty()) v.home = pv.offices[0];
	}
	last_seen(call, v.seen_at, v.seen_t);
	return v;
}

std::string Nodes::area_of(const std::string &call) const
{
	auto it = held_.find(call);
	if (it != held_.end() && !it->second.rec.body.area.empty()) return it->second.rec.body.area;
	if (it != held_.end()) return "";
	const auto m = active();
	auto e = m.find(call);
	return e == m.end() ? std::string() : e->second.area;
}

std::vector<std::string> Nodes::backbone_nodes(const std::string &a) const
{
	std::vector<std::string> v;
	if (a.empty()) return v;
	for (const auto &kv : held_)
		if (kv.first != me && kv.second.rec.body.bb && kv.second.rec.body.area == a && routable(kv.first)) v.push_back(kv.first);
	return v;
}

std::vector<std::string> Nodes::area_gateways(const std::string &dst_area, std::string &why) const
{
	why.clear();
	const std::string mine = my_area();
	if (mine.empty() || dst_area.empty() || dst_area == mine) return {};
	if (my_backbone()) {
		std::vector<std::string> g = backbone_nodes(dst_area);
		if (g.empty()) why = "no backbone node of area " + dst_area + " is on this station's map (backbone records come over the backbone's links)";
		return g;
	}
	std::vector<std::string> g = backbone_nodes(mine);
	if (g.empty()) why = "outside this area a bundle goes through a backbone node of area " + mine + ", and none is on this station's map yet";
	return g;
}

// ---------------------------------------------------------------- the summaries: in, out, kept

void Nodes::load_areas()
{
	sums_.clear();
	for (const std::string &n : ls_files(dir + "/areas")) {
		if (!ends_with(n, ".ars")) continue;
		std::string b, err;
		AreaSum s;
		if (!slurp(dir + "/areas/" + n, b) || !AreaSum::decode(b, s, err) || !s.verify(err)) continue;
		auto it = sums_.find(s.call);
		if (it != sums_.end() && it->second.s.seq >= s.seq) continue;
		SHeld h;
		h.s = s;
		sums_[s.call] = h;
	}
}

void Nodes::ingest_areas(const std::string &peer)
{
	if (!areas_on()) return;   // (we never said "+areas": nothing of the kind is for us)
	const std::string d = root + "/" + peer + "/.signum/nodes/" + node_file_name(peer);
	for (const std::string &n : ls_files(d)) {
		if (!ends_with(n, ".ars")) continue;
		const std::string p = d + "/" + n;
		struct stat st;
		if (::stat(p.c_str(), &st) != 0) continue;
		if (st.st_size > off_t(AREA_MAX_BYTES)) {
			if (seen_files_[p] != "big") { seen_files_[p] = "big"; ev("refused", "", "an area summary from " + peer + " (" + n + ") is larger than " + std::to_string(AREA_MAX_BYTES) + " bytes: not read"); }
			continue;
		}
		std::string b;
		if (!slurp(p, b)) continue;
		const std::string h = sha_hex(b);
		if (seen_files_[p] == h) continue;
		seen_files_[p] = h;
		take_area(up(peer), b, n);
	}
}

void Nodes::take_area(const std::string &peer, const std::string &bytes, const std::string &file)
{
	AreaSum s;
	std::string err;
	auto refuse = [&](const std::string &who, const std::string &why) {   // (said once per origin and reason, and kept in bad/)
		if (sum_told_[who] == why) return;
		sum_told_[who] = why;
		ev("refused", who, "an area summary " + (who.empty() ? std::string() : "of " + who + " ") + "from " + peer + " was refused: " + why, ",\"from\":" + q(peer) + ",\"reason\":\"area\"");
		put_file(dir + "/bad/" + node_file_name(peer) + "-" + file, bytes);
	};
	if (!AreaSum::decode(bytes, s, err)) { refuse("", err); return; }
	if (s.call == me) return;   // our own, come back
	if (s.net != net) { refuse(s.call, net.empty() ? "it belongs to training network " + s.net : "it is not of this training network (" + net + ")"); return; }
	if (const std::string why = signum::flavor::judge(s.flavor, s.call); !why.empty()) { refuse(s.call, why); return; }
	if (!s.verify(err)) { refuse(s.call, err); return; }
	if (double(s.iss) > now_ + kSkew) { refuse(s.call, "issued ahead of this station's clock"); return; }
	if (double(s.exp) <= now_) return;   // expired on the way
	if (!s.is_signed && signing::refuse_unsigned()) { refuse(s.call, "it is unsigned (this station refuses unsigned objects: --unsigned refuse)"); return; }
	auto it = sums_.find(s.call);
	if (it != sums_.end() && it->second.s.seq >= s.seq) return;   // older or the same (normal in a flood)
	// who the key is: the backbone node's pinned key if its record was ever held here, else the key its earlier
	// summaries carried (trusted on first use, as a record's)
	if (s.is_signed && signing::built()) {
		const std::string k = key_b64(s.key);
		auto p = pins_.find(s.call);
		if (p != pins_.end() && p->second.how != "unsigned" && (p->second.key != k || p->second.revoked)) { refuse(s.call, "signed by another key than the one pinned here for " + s.call); return; }
		if (p == pins_.end() && it != sums_.end() && it->second.s.is_signed && key_b64(it->second.s.key) != k) { refuse(s.call, "signed by another key than its earlier summaries"); return; }
	}
	// a backbone node whose record is held here must say the same area, and be a backbone node
	if (auto r = held_.find(s.call); r != held_.end() && double(r->second.rec.env.exp) > now_ && (r->second.rec.body.area != s.area || !r->second.rec.body.bb)) {
		refuse(s.call, "its node record says " + (r->second.rec.body.bb ? "area " + r->second.rec.body.area : std::string("it is not a backbone node")) + ", the summary area " + s.area);
		return;
	}
	const bool fresh = it == sums_.end();
	SHeld h;
	h.s = s;
	h.from = peer;
	h.recv = now_;
	sums_[s.call] = h;
	sum_told_.erase(s.call);
	put_file(dir + "/areas/" + node_file_name(s.call) + ".ars", s.encode());
	if (fresh && emit)
		emit("info", "{\"text\":" + q("the active list of area " + s.area + " from backbone node " + s.call + " (by " + peer + "): " + std::to_string(s.members.size()) + " station(s)") + "}");
}

void Nodes::issue_area()
{
	const std::string a = my_area();
	auto held = sums_.find(me);
	if (a.empty() || !my_backbone()) {   // not a backbone node (any more): ours is not kept, and expires elsewhere
		if (held != sums_.end()) { ::unlink((dir + "/areas/" + node_file_name(me) + ".ars").c_str()); sums_.erase(held); }
		return;
	}
	AreaSum s;
	s.call = me;
	s.area = a;
	s.net = net;
	s.key = pub_;
	const int64_t hour = int64_t(now_) / 3600 * 3600;
	// where each station was last seen (from the records' links and this station's own contacts, not from other
	// summaries), to the hour: routing.md "Portable and mobile destinations"
	auto sighting = [&](const std::string &call, AreaMember &m) {
		int64_t best = 0;
		auto offer = [&](const std::string &who, int64_t when) {
			if (who.empty() || who == call || when <= best) return;
			best = when;
			m.at = who;
		};
		offer(me, own_contact(root, call));
		for (const auto &kv : held_) {
			if (kv.first != me && !routable(kv.first)) continue;
			for (const NodeLink &l : kv.second.rec.body.links) {
				if (kv.first == call) offer(l.peer, l.last);
				else if (l.peer == call) offer(kv.first, l.last);
			}
		}
		m.at_t = best / 3600 * 3600;
		if (m.at.empty()) m.at_t = 0;
	};
	{
		AreaMember m;
		m.call = me;
		m.seen = hour;
		if (auto o = held_.find(me); o != held_.end()) { m.labels = o->second.rec.body.labels; m.kd = o->second.rec.body.kd; }
		s.members.push_back(m);
	}
	for (const auto &kv : held_) {
		if (kv.first == me || kv.second.rec.body.area != a || !routable(kv.first)) continue;
		AreaMember m;
		m.call = kv.first;
		m.seen = kv.second.rec.env.iss / 3600 * 3600;
		for (const NodeLabel &l : kv.second.rec.body.labels) {   // (only what this station would route to: a controlled label granted)
			bool g = l.group;
			if (label_granted(kv.second.rec, l.name, g)) m.labels.push_back(NodeLabel{l.name, g});
		}
		m.kd = kv.second.rec.body.kd;
		sighting(kv.first, m);
		s.members.push_back(m);
		if (s.members.size() >= AREA_MAX_MEMBERS) break;
	}
	// visitors: a station of no area here or of another (not a backbone node: those are on every map) that a station
	// of this area had a contact with within active_s, where it was seen
	std::set<std::string> in;
	for (const AreaMember &m : s.members) in.insert(m.call);
	std::set<std::string> cand;
	for (const auto &kv : held_) {
		if (kv.first != me && (kv.second.rec.body.area != a || !routable(kv.first))) continue;
		for (const NodeLink &l : kv.second.rec.body.links) if (!in.count(l.peer)) cand.insert(l.peer);
	}
	for (const std::string &c : cand) {
		if (s.visitors.size() >= AREA_MAX_MEMBERS) break;
		auto r = held_.find(c);
		if (r != held_.end() && r->second.rec.body.bb) continue;
		AreaMember m;
		m.call = c;
		sighting(c, m);
		if (m.at.empty() || now_ - double(m.at_t) > active_s + 86400) continue;
		if (r != held_.end()) m.kd = r->second.rec.body.kd;
		s.visitors.push_back(m);
	}
	if (held != sums_.end() && !force_) {
		const AreaSum &o = held->second.s;
		const double age = now_ - double(o.iss);
		const bool changed = o.member_key() != s.member_key() || o.key != s.key || o.is_signed != signing::built();
		const bool due = (changed && age >= min_interval_s) || age >= renew_s || double(o.exp) - now_ < area_valid_s / 2;
		if (!due) return;
	}
	s.seq = std::max<int64_t>(held != sums_.end() ? held->second.s.seq + 1 : 1, int64_t(now_));
	s.iss = int64_t(now_);
	s.exp = int64_t(now_ + area_valid_s);
	std::string m;
	for (size_t i = 0; i < s.members.size(); i++) {
		const AreaMember &x = s.members[i];
		const std::string lt = labels_text(x.labels);
		// [call, hours, labels] as before; then, when known, [.., at, its hours, kd] (an older build reads the first three)
		std::string tail;
		if (!x.at.empty() || !x.kd.empty()) tail = "," + q(x.at) + "," + i64(x.at_t / 3600) + (x.kd.empty() ? std::string() : "," + q(x.kd));
		m += (i ? "," : "") + std::string("[") + q(x.call) + "," + i64(x.seen / 3600) + (lt.empty() && tail.empty() ? std::string() : "," + q(lt)) + tail + "]";
	}
	std::string xv;
	for (size_t i = 0; i < s.visitors.size(); i++) {
		const AreaMember &x = s.visitors[i];
		xv += (i ? "," : "") + std::string("[") + q(x.call) + "," + q(x.at) + "," + i64(x.at_t / 3600) + (x.kd.empty() ? std::string() : "," + q(x.kd)) + "]";
	}
	s.doc = "{\"v\":" + std::to_string(AREA_V) + ",\"c\":" + q(s.call) + ",\"a\":" + q(s.area) + ",\"s\":" + i64(s.seq) + ",\"i\":" + i64(s.iss) + ",\"e\":" + i64(s.exp) +
	        ",\"k\":" + q(key_b64(s.key)) + ",\"fl\":" + signum::flavor::advert_json() + (net.empty() ? std::string() : ",\"net\":" + q(net)) + ",\"m\":[" + m + "]" +
	        (xv.empty() ? std::string() : ",\"x\":[" + xv + "]") + "}";
	s.is_signed = signing::built();
	if (s.is_signed) s.sig = ed25519::sign(seed_, pub_, AreaSum::signed_bytes(s.doc));
	SHeld h;
	h.s = s;
	h.recv = now_;
	sums_[me] = h;
	put_file(dir + "/areas/" + node_file_name(me) + ".ars", s.encode());
	ev("issued", me, "the active list of area " + a + ": " + std::to_string(s.members.size()) + " station(s), sequence " + i64(s.seq), ",\"area\":" + q(a) + ",\"bytes\":" + std::to_string(s.encode().size()));
}

void Nodes::area_housekeeping()
{
	for (auto it = sums_.begin(); it != sums_.end();) {
		if (it->first != me && double(it->second.s.exp) <= now_) {
			::unlink((dir + "/areas/" + node_file_name(it->first) + ".ars").c_str());
			it = sums_.erase(it);
			continue;
		}
		++it;
	}
}

std::string Nodes::areas_json() const
{
	const std::string a = my_area();
	const bool bb = my_backbone();
	const std::vector<std::string> mine = backbone_nodes(a);
	std::string note;
	if (!a.empty() && !bb) {
		if (mine.empty()) note = "no backbone node of area " + a + " is on the map yet: stations of other areas cannot be reached until one is";
		else if (mine.size() == 1) note = "one backbone node of area " + a + " (" + mine[0] + ") carries everything to other areas; a second one, where one can be reached, would be an alternate";
	}
	std::string j = "{\"area\":" + q(a) + ",\"backbone\":" + (bb ? "true" : "false") + ",\"saved_area\":" + q(area) + ",\"saved_backbone\":" + (backbone ? "true" : "false") +
	                ",\"fixed\":" + (!fixed_area.empty() || fixed_backbone >= 0 ? "true" : "false") + ",\"backbone_nodes\":" + strs_json(mine) +
	                ",\"note\":" + q(note) + ",\"active_hours\":" + std::to_string(int(active_s / 3600)) + ",\"summaries\":[";
	bool f = true;
	for (const auto &kv : sums_) {
		const AreaSum &s = kv.second.s;
		j += (f ? "" : ",") + std::string("{\"by\":") + q(s.call) + ",\"area\":" + q(s.area) + ",\"seq\":" + i64(s.seq) + ",\"issued\":" + i64(s.iss) +
		     ",\"expires\":" + i64(s.exp) + ",\"members\":" + std::to_string(s.members.size()) + ",\"bytes\":" + std::to_string(s.encode().size()) +
		     ",\"from\":" + q(kv.second.from) + ",\"valid\":" + (double(s.exp) > now_ ? "true" : "false") + "}";
		f = false;
	}
	j += "],\"active\":[";
	f = true;
	for (const auto &kv : active()) {
		const ActiveEntry &e = kv.second;
		std::vector<std::string> ls;
		for (const NodeLabel &l : e.labels) ls.push_back((l.group ? "+" : "") + l.name);
		j += (f ? "" : ",") + std::string("{\"call\":") + q(e.call) + ",\"area\":" + q(e.area) + ",\"seen\":" + i64(e.seen) +
		     ",\"active\":" + (now_ - double(e.seen) <= active_s ? "true" : "false") + ",\"labels\":" + strs_json(ls) + ",\"by\":" + strs_json(e.by) +
		     ",\"record\":" + (held_.count(e.call) ? "true" : "false") + ",\"at\":" + q(e.at) + ",\"at_t\":" + i64(e.at_t) + ",\"kind\":" + q(e.kd) + "}";
		f = false;
	}
	return j + "]}";
}

}  // namespace hfsync
