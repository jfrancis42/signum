// aliases.cpp: aliases (distribution lists) and calls with several nodes, beside the node records (nodes.hpp,
// docs/md/nodes.md "Aliases" and "One call, several nodes").
//
// An alias is one small signed file per name, flooded with the node records (the same summary-first flood: "@NAME SEQ
// HASH" lines in the summary, NAME.ali or a renewal NAME.aln in a peer's folder). Its owner is the call that made it
// (or the node, for a call with one node and no call key); the first owner seen is pinned, and only a definition signed
// by a node of that owner is taken after that. A person may accept another owner by hand (alias_trust).
//
// A call with several nodes: each node keeps its own node id (CALL, CALL-2, CALL-HOME: the call sign it runs under) and
// node key; the call key, one per call and the same file on each of the operator's nodes, signs each node's id and key
// in its record. A station pins the call key on first use, like a node key; a node whose statement checks against it
// is one of that call's nodes. The bare call then means the call: mail to it goes to the node the owner marked as the
// mail home (the newest setting among its nodes), else to any of its nodes.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "nodes.hpp"
#include "checks.hpp"
#include "folder.hpp"
#include "mail.hpp"
#include "sha256.hpp"
#include "signing.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace hfsync {

namespace {

std::string qb(const std::string &s)
{
	std::string o = "\"";
	for (char ch : s) {
		const unsigned char c = (unsigned char)ch;
		if (c == '"') o += "\\\"";
		else if (c == '\\') o += "\\\\";
		else if (c < 0x20 || c == 0x7F) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
		else o += char(c);
	}
	return o + "\"";
}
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
bool slurp(const std::string &p, std::string &out) { return LimitsStore::slurp(p, out); }
bool put_file(const std::string &p, const std::string &d) { return LimitsStore::write_file(p, d); }
std::string sha_hex(const std::string &d) { Sha256 s; s.update(d); return s.hex(); }
bool ends_with(const std::string &s, const std::string &e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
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
std::string strs_json(const std::vector<std::string> &v, bool bytes)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + (bytes ? qb(v[i]) : q(v[i]));
	return j + "]";
}
std::vector<std::string> strs(const jsonm::Value *v)
{
	std::vector<std::string> o;
	if (v && v->kind == jsonm::Value::ARR) for (auto &x : v->a) if (x.kind == jsonm::Value::STR) o.push_back(x.s);
	return o;
}
bool call_ok(const std::string &c)
{
	if (c.empty() || c.size() > 16) return false;
	for (char x : c) if (!(std::isupper((unsigned char)x) || std::isdigit((unsigned char)x) || x == '/' || x == '-')) return false;
	return true;
}
bool name_ok(const std::string &l)
{
	if (l.empty() || l.size() > 32) return false;
	for (char c : l) if (!(std::isupper((unsigned char)c) || std::isdigit((unsigned char)c) || c == '-' || c == '_')) return false;
	return true;
}
std::string norm_name(std::string l)
{
	l = up(trim(l));
	if (!l.empty() && l[0] == '@') l = l.substr(1);
	return name_ok(l) ? l : std::string();
}
bool reserved(const std::string &n) { return n == "INTERNET" || n == "SPACEWX" || n == "RELAY"; }
std::string sig_b64(const ed25519::Sig &g) { return b64_encode(g.data(), g.size()); }
bool random_seed(ed25519::Seed &s)
{
	const int fd = ::open("/dev/urandom", O_RDONLY);
	if (fd < 0) return false;
	size_t got = 0;
	while (got < s.size()) {
		const ssize_t n = ::read(fd, s.data() + got, s.size() - got);
		if (n <= 0) { ::close(fd); return false; }
		got += size_t(n);
	}
	::close(fd);
	return true;
}
std::string fmt_utc(double t)
{
	char b[40];
	const time_t tt = time_t(t);
	struct tm g;
	gmtime_r(&tt, &g);
	std::strftime(b, sizeof b, "%Y-%m-%d %H:%M UTC", &g);
	return b;
}
constexpr double kSkew = 600;
constexpr double kMaxLife = 400 * 86400.0;
const char *kCallKeyHeader = "signum-call-key 1";
// the text of a call key file: the header, the call, the 32-byte secret in base64
bool call_key_text(const std::string &t, std::string &call, ed25519::Seed &s)
{
	std::vector<std::string> l;
	size_t a = 0;
	while (a <= t.size()) {
		size_t e = t.find('\n', a);
		if (e == std::string::npos) e = t.size();
		std::string x = trim(t.substr(a, e - a));
		if (!x.empty()) l.push_back(x);
		a = e + 1;
	}
	std::string b;
	if (l.size() < 3 || l[0] != kCallKeyHeader || !call_ok(up(l[1])) || !b64_decode(l[2], b) || b.size() != 32) return false;
	call = up(l[1]);
	std::memcpy(s.data(), b.data(), 32);
	return true;
}

}  // namespace

std::string node_base_call(const std::string &node)
{
	const size_t d = node.find('-');
	return d == std::string::npos ? node : node.substr(0, d);
}

std::string alias_member_norm(const std::string &m0, std::string &err)
{
	const std::string m = trim(m0);
	if (m.empty()) { err = "an empty member"; return ""; }
	if (m.size() > 254) { err = "a member longer than 254 bytes"; return ""; }
	if (m[0] == '@') {
		const std::string n = norm_name(m);
		if (n.empty()) { err = m + ": an @label or @alias is @ and 1-32 letters, digits, - or _"; return ""; }
		return "@" + n;
	}
	if (m.find('@') != std::string::npos) {
		if (!mail_is_internet(m)) { err = m + " is not an internet address"; return ""; }
		return mail_addr_spec(m);
	}
	const std::string c = up(m);
	if (!call_ok(c)) { err = m + " is not a call sign, an @label or an internet address"; return ""; }
	return c;
}

// ---------------------------------------------------------------- the alias file

std::string AliasBody::json() const
{
	std::string j = "{\"v\":" + std::to_string(v) + ",\"a\":" + qb(name) + ",\"o\":" + qb(owner) + ",\"n\":" + qb(node) + ",\"k\":" + qb(key_b64(key));
	if (!net.empty()) j += ",\"net\":" + qb(net);
	if (deleted) return j + ",\"f\":" + i64(first) + ",\"del\":1}";
	j += ",\"m\":" + strs_json(members, true);
	if (!desc.empty()) j += ",\"d\":" + qb(desc);
	return j + ",\"f\":" + i64(first) + "}";
}

bool AliasBody::from_json(const std::string &bytes, std::string &err)
{
	jsonm::Value v;
	if (!jsonm::parse(bytes, v) || v.kind != jsonm::Value::OBJ) { err = "the body is not JSON"; return false; }
	*this = AliasBody();
	this->v = int(v.num("v", 1));
	name = v.str("a");
	owner = v.str("o");
	node = v.str("n");
	net = v.str("net");
	desc = v.str("d");
	first = int64_t(v.num("f"));
	deleted = v.num("del") != 0;
	if (!name_ok(name)) { err = "the alias's name is missing or not valid"; return false; }
	if (!call_ok(owner) || !call_ok(node)) { err = "the alias's owner or node is missing or not valid"; return false; }
	if (!key_from_b64(v.str("k"), key)) { err = "the alias has no node key"; return false; }
	const jsonm::Value *m = v.get("m");
	if (m && m->kind == jsonm::Value::ARR && m->a.size() > ALIAS_MAX_MEMBERS) { err = "more than " + std::to_string(ALIAS_MAX_MEMBERS) + " members"; return false; }
	for (const std::string &x : strs(m)) {
		std::string e;
		const std::string n = alias_member_norm(x, e);
		if (n.empty()) { err = "a member that is not valid: " + e; return false; }
		members.push_back(n);
	}
	if (desc.size() > 200) { err = "a description over 200 bytes"; return false; }
	return true;
}

std::string AliasEnv::json() const
{
	return "{\"v\":" + std::to_string(v) + ",\"a\":" + qb(name) + ",\"o\":" + qb(owner) + ",\"n\":" + qb(node) + ",\"s\":" + i64(seq) + ",\"i\":" + i64(iss) +
	       ",\"e\":" + i64(exp) + ",\"b\":" + qb(body) + (net.empty() ? std::string() : ",\"net\":" + qb(net)) + "}";
}

bool AliasEnv::from_json(const std::string &bytes, std::string &err)
{
	jsonm::Value v;
	if (!jsonm::parse(bytes, v) || v.kind != jsonm::Value::OBJ) { err = "the envelope is not JSON"; return false; }
	this->v = int(v.num("v", 1));
	name = v.str("a");
	owner = v.str("o");
	node = v.str("n");
	seq = int64_t(v.num("s", -1));
	iss = int64_t(v.num("i"));
	exp = int64_t(v.num("e"));
	body = v.str("b");
	net = v.str("net");
	if (!name_ok(name) || !call_ok(owner) || !call_ok(node)) { err = "the envelope's name, owner or node is missing or not valid"; return false; }
	if (seq < 0 || body.size() != 32) { err = "the envelope has no sequence number or body hash"; return false; }
	return true;
}

std::string AliasRecord::encode(bool whole) const
{
	std::string o = ALIAS_MAGIC;
	o += char(1);
	o += char((whole ? 1 : 2) | (is_signed ? 0 : NODE_UNSIGNED));
	o += char((env_bytes.size() >> 8) & 0xFF);
	o += char(env_bytes.size() & 0xFF);
	o += env_bytes;
	if (whole) {
		const uint32_t n = uint32_t(body_bytes.size());
		o += char((n >> 24) & 0xFF); o += char((n >> 16) & 0xFF); o += char((n >> 8) & 0xFF); o += char(n & 0xFF);
		o += body_bytes;
	}
	if (is_signed) o.append(reinterpret_cast<const char *>(sig.data()), sig.size());
	return o;
}

bool AliasRecord::decode(const std::string &b, AliasRecord &r, std::string &err)
{
	r = AliasRecord();
	if (b.size() > ALIAS_MAX_BYTES) { err = "larger than " + std::to_string(ALIAS_MAX_BYTES) + " bytes"; return false; }
	if (b.size() < 8 || b.compare(0, 4, ALIAS_MAGIC) != 0) { err = "not an alias"; return false; }
	if ((unsigned char)b[4] != 1) { err = "alias format " + std::to_string((unsigned char)b[4]) + " is not known here"; return false; }
	const int kind = (unsigned char)b[5] & ~NODE_UNSIGNED;
	r.is_signed = !((unsigned char)b[5] & NODE_UNSIGNED);
	if (kind != 1 && kind != 2) { err = "an unknown alias file kind"; return false; }
	const size_t sn = r.is_signed ? 64 : 0;   // (an unsigned alias has no signature: signing.hpp)
	size_t i = 6;
	const size_t en = (size_t((unsigned char)b[i]) << 8) | size_t((unsigned char)b[i + 1]);
	i += 2;
	if (i + en + sn > b.size()) { err = "a bad envelope length"; return false; }
	r.env_bytes = b.substr(i, en);
	i += en;
	if (kind == 1) {
		if (i + 4 + sn > b.size()) { err = "a bad body length"; return false; }
		const size_t bn = (size_t((unsigned char)b[i]) << 24) | (size_t((unsigned char)b[i + 1]) << 16) | (size_t((unsigned char)b[i + 2]) << 8) | size_t((unsigned char)b[i + 3]);
		i += 4;
		if (i + bn + sn != b.size()) { err = "a bad body length"; return false; }
		r.body_bytes = b.substr(i, bn);
		i += bn;
		r.has_body = true;
	} else if (i + sn != b.size()) { err = "a bad renewal length"; return false; }
	if (sn) std::memcpy(r.sig.data(), b.data() + i, 64);
	if (!r.env.from_json(r.env_bytes, err)) return false;
	if (r.has_body && !r.body.from_json(r.body_bytes, err)) return false;
	return true;
}

bool AliasRecord::verify(std::string &err) const
{
	if (!has_body) { err = "no body"; return false; }
	if (sha_hex(body_bytes).substr(0, 32) != env.body) { err = "the body does not match its hash"; return false; }
	if (body.name != env.name || body.owner != env.owner || body.node != env.node) { err = "the envelope and the body name different aliases or owners"; return false; }
	if (env.exp <= env.iss) { err = "it expires before it was issued"; return false; }
	if (is_signed && signing::built() && !ed25519::verify(body.key, signed_bytes(env_bytes), sig)) { err = "the signature does not verify"; return false; }
	return true;
}

// ---------------------------------------------------------------- one call, several nodes

bool Nodes::load_call_key()
{
	have_ck_ = false;
	std::string t, c;
	if (!slurp(call_key_file, t)) return false;
	if (!call_key_text(t, c, ck_seed_)) {
		if (emit) emit("info", "{\"text\":" + q("the call key " + call_key_file + " cannot be read: this node does not say it is one of " + node_base_call(me) + "'s") + "}");
		return false;
	}
	if (c != node_base_call(me)) {
		if (emit) emit("info", "{\"text\":" + q("the call key " + call_key_file + " is " + c + "'s, not " + node_base_call(me) + "'s: not used") + "}");
		return false;
	}
	ck_pub_ = ed25519::public_key(ck_seed_);
	have_ck_ = true;
	return true;
}

std::string Nodes::call_key_fp() const { return have_ck_ ? key_fingerprint(ck_pub_) : std::string(); }

static bool write_secret(const std::string &path, const std::string &text)
{
	Folder::mkpath(path.substr(0, path.rfind('/')));
	const std::string tmp = path + ".tmp";
	const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) return false;
	const bool ok = ::write(fd, text.data(), text.size()) == ssize_t(text.size()) && ::fsync(fd) == 0;
	::close(fd);
	if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
	return true;
}

std::string Nodes::make_call_key()
{
	if (have_ck_) return "this node already has " + node_base_call(me) + "'s call key (" + call_key_fp() + ")";
	ed25519::Seed s;
	if (!random_seed(s)) return "no random numbers (/dev/urandom)";
	const std::string call = node_base_call(me);
	if (!write_secret(call_key_file, std::string(kCallKeyHeader) + "\n" + call + "\n" + b64_encode(s.data(), s.size()) + "\n")) return "cannot write " + call_key_file;
	ck_seed_ = s;
	ck_pub_ = ed25519::public_key(s);
	have_ck_ = true;
	s.fill(0);
	force_ = true;
	ev("call_key", call, "this node made " + call + "'s call key " + call_key_fp() + ": copy it to the call's other nodes (each with its own SSID or node name)");
	return "";
}

std::string Nodes::export_call_key(std::string &out) const
{
	if (!have_ck_) return "this node has no call key (make one, or import it from the call's first node)";
	out = std::string(kCallKeyHeader) + "\n" + node_base_call(me) + "\n" + b64_encode(ck_seed_.data(), ck_seed_.size()) + "\n";
	return "";
}

std::string Nodes::import_call_key(const std::string &text)
{
	std::string c;
	ed25519::Seed s;
	if (!call_key_text(text, c, s)) return "not a call key (it starts with \"" + std::string(kCallKeyHeader) + "\", then the call, then the key)";
	if (c != node_base_call(me)) return "it is " + c + "'s call key; this node's call is " + node_base_call(me) + " (node id " + me + ")";
	if (have_ck_ && ed25519::public_key(s) == ck_pub_) return "";
	if (!write_secret(call_key_file, std::string(kCallKeyHeader) + "\n" + c + "\n" + b64_encode(s.data(), s.size()) + "\n")) return "cannot write " + call_key_file;
	ck_seed_ = s;
	ck_pub_ = ed25519::public_key(s);
	have_ck_ = true;
	s.fill(0);
	force_ = true;
	ev("call_key", c, "this node now holds " + c + "'s call key " + call_key_fp() + ": its next record says it is one of " + c + "'s nodes");
	return "";
}

std::string Nodes::forget_call_key()
{
	if (!have_ck_) return "this node has no call key";
	std::rename(call_key_file.c_str(), (call_key_file + ".old").c_str());
	have_ck_ = false;
	ck_seed_.fill(0);
	force_ = true;
	ev("call_key", node_base_call(me), "this node no longer holds the call key (kept as " + call_key_file + ".old): its next record no longer says it is one of the call's nodes");
	return "";
}

std::string Nodes::set_home(const std::string &node0)
{
	const std::string node = up(trim(node0));
	if (!node.empty()) {
		if (!have_ck_) return "a mail home is for a call with several nodes: make or import the call key first";
		if (!call_ok(node) || node_base_call(node) != node_base_call(me)) return node0 + " is not a node of " + node_base_call(me);
	}
	home = node;
	home_t = now();
	force_ = true;
	return put_file(dir + "/config.json", config_json()) ? "" : "cannot write " + dir + "/config.json";
}

std::string Nodes::save_config() { return put_file(dir + "/config.json", config_json()) ? "" : "cannot write " + dir + "/config.json"; }

std::string Nodes::my_operator() const { return have_ck_ ? node_base_call(me) : me; }

bool Nodes::op_proven(const NodeRecord &r) const
{
	const NodeBody &b = r.body;
	if (!b.has_op || b.op_call != node_base_call(r.env.call)) return false;
	// a build without signing proves nothing: the claim is taken as made (signing.hpp); its own, when it holds the call key
	if (!signing::built()) return r.env.call == me ? have_ck_ : true;
	if (!r.is_signed || !b.op_signed) return false;
	if (!ed25519::verify(b.op_key, NodeBody::op_covered(r.env.call, b.key), b.op_sig)) return false;
	if (r.env.call == me) return have_ck_ && b.op_key == ck_pub_;
	auto p = pins_.find("=" + b.op_call);
	return p != pins_.end() && !p->second.revoked && p->second.key == key_b64(b.op_key);
}

void Nodes::op_check(const NodeRecord &r, const std::string &peer)
{
	const NodeBody &b = r.body;
	const std::string node = r.env.call;
	if (!b.has_op || node == me) return;
	if (!signing::built() || !r.is_signed || !b.op_signed) return;   // (unsigned: a claim, no call key to pin)
	if (b.op_call != node_base_call(node) || !ed25519::verify(b.op_key, NodeBody::op_covered(node, b.key), b.op_sig)) {
		if (op_told_[node] != "bad") {
			op_told_[node] = "bad";
			ev("refused", node, node + "'s record says it is a node of " + b.op_call + ", but the call key's signature does not check: it is not counted as " + b.op_call + "'s (from " + peer + ")");
		}
		return;
	}
	const std::string pk = "=" + b.op_call, k = key_b64(b.op_key);
	auto p = pins_.find(pk);
	if (p == pins_.end()) {
		Pin n;
		n.key = k;
		n.how = "tofu";
		n.since = now_;
		pins_[pk] = n;
		dirty_ = true;
		ev("call_key", b.op_call, b.op_call + "'s call key " + key_fingerprint(b.op_key) + " pinned (trusted on first use, from " + node + "'s record by " + peer + ")");
		return;
	}
	if (p->second.key == k) { op_told_.erase(node); return; }
	if (op_told_[node] == k) return;
	op_told_[node] = k;
	dirty_ = true;
	ev("key_changed", b.op_call, node + " says it is a node of " + b.op_call + " under another call key (" + key_fingerprint(b.op_key) + ") than the one pinned here: it is not counted as " +
	                                 b.op_call + "'s. Accept the new call key by hand only if you know the operator changed it (from " + peer + ")");
}

CallView Nodes::call_view(const std::string &call0) const
{
	CallView cv;
	const std::string call = up(call0);
	if (call.empty() || call[0] == '@' || call.find('-') != std::string::npos) return cv;
	if (now_ <= 0) now_ = now();
	std::vector<std::pair<int64_t, std::string>> homes;
	bool bare_seen = false, bare_proven = false;
	if (node_base_call(me) == call) {
		if (me == call) bare_seen = true;
		if (have_ck_) {
			cv.members.push_back(me);
			if (me == call) bare_proven = true;
			if (!home.empty()) homes.push_back({int64_t(home_t), home});
		}
	}
	for (auto &kv : held_) {
		if (kv.first == me || node_base_call(kv.first) != call || !routable(kv.first)) continue;
		if (kv.first == call) bare_seen = true;
		if (!op_proven(kv.second.rec)) continue;
		if (kv.first == call) bare_proven = true;
		cv.members.push_back(kv.first);
		const NodeBody &b = kv.second.rec.body;
		if (!b.home.empty() && node_base_call(b.home) == call) homes.push_back({b.home_t, b.home});
	}
	// a node that IS the bare call and does not prove it holds the call key: the call is that node, as before (no other
	// key may take its mail by claiming the call)
	if (bare_seen && !bare_proven) { cv.members.clear(); return cv; }
	if (cv.members.empty()) return cv;
	std::sort(homes.begin(), homes.end());
	if (!homes.empty()) {
		const std::string h = homes.back().second;
		if (std::find(cv.members.begin(), cv.members.end(), h) != cv.members.end()) cv.home = h;
		else cv.note = "the mail home " + h + " is not on the map: any of " + call + "'s nodes takes the mail";
	}
	if (cv.home.empty() && std::find(cv.members.begin(), cv.members.end(), call) != cv.members.end()) cv.home = call;
	if (cv.home.empty() && cv.note.empty()) cv.note = "no mail home set: the nearest of " + call + "'s nodes takes the mail";
	return cv;
}

std::string Nodes::operator_of(const std::string &node) const
{
	if (node == me) return my_operator();
	auto it = held_.find(node);
	if (it == held_.end() || !routable(node) || !op_proven(it->second.rec)) return node;
	const std::string c = it->second.rec.body.op_call;
	return call_view(c).members.empty() ? node : c;
}

// ---------------------------------------------------------------- aliases: the store

void Nodes::load_aliases()
{
	aliases_.clear();
	apins_.clear();
	arefused_.clear();
	std::string s;
	jsonm::Value ix;
	const bool have_ix = slurp(dir + "/aliases.json", s) && jsonm::parse(s, ix) && ix.kind == jsonm::Value::OBJ;
	for (const std::string &n : ls_files(dir + "/aliases")) {
		std::string b, err;
		AliasRecord r;
		if (!ends_with(n, ".ali") || !slurp(dir + "/aliases/" + n, b) || !AliasRecord::decode(b, r, err) || !r.verify(err)) continue;
		AHeld h;
		h.rec = r;
		if (have_ix) if (const jsonm::Value *m = ix.get("held")) if (const jsonm::Value *e = m->get(r.env.name)) {
			h.from = e->str("from");
			h.recv = e->num("recv");
			h.told_expired = e->get("told") && e->get("told")->b;
		}
		aliases_[r.env.name] = h;
	}
	if (have_ix) {
		if (const jsonm::Value *m = ix.get("pins")) for (auto &kv : m->o) apins_[kv.first] = APin{kv.second.str("owner"), kv.second.num("since")};
		if (const jsonm::Value *m = ix.get("refused")) for (auto &kv : m->o) arefused_[kv.first] = Refused{kv.second.str("why"), kv.second.str("owner"), kv.second.num("t")};
	}
	for (auto &kv : aliases_) if (!apins_.count(kv.first)) apins_[kv.first] = APin{kv.second.rec.env.owner, kv.second.recv};
}

void Nodes::save_aliases()
{
	Folder::mkpath(dir);
	char b[64];
	std::string j = "{\"format\":1,\"held\":{";
	bool f = true;
	for (auto &kv : aliases_) {
		std::snprintf(b, sizeof b, "%.0f", kv.second.recv);
		j += (f ? "" : ",") + qb(kv.first) + ":{\"from\":" + qb(kv.second.from) + ",\"recv\":" + b + ",\"told\":" + (kv.second.told_expired ? "true" : "false") + "}";
		f = false;
	}
	j += "},\"pins\":{";
	f = true;
	for (auto &kv : apins_) {
		std::snprintf(b, sizeof b, "%.0f", kv.second.since);
		j += (f ? "" : ",") + qb(kv.first) + ":{\"owner\":" + qb(kv.second.owner) + ",\"since\":" + b + "}";
		f = false;
	}
	j += "},\"refused\":{";
	f = true;
	for (auto &kv : arefused_) {
		std::snprintf(b, sizeof b, "%.0f", kv.second.t);
		j += (f ? "" : ",") + qb(kv.first) + ":{\"why\":" + qb(kv.second.why) + ",\"owner\":" + qb(kv.second.key) + ",\"t\":" + b + "}";
		f = false;
	}
	put_file(dir + "/aliases.json", j + "}}");
}

bool Nodes::alias_valid(const std::string &name) const
{
	auto it = aliases_.find(name);
	if (it == aliases_.end() || it->second.rec.body.deleted) return false;
	if (double(it->second.rec.env.exp) <= (now_ > 0 ? now_ : now())) return false;
	auto p = apins_.find(name);
	return p == apins_.end() || p->second.owner == it->second.rec.env.owner;
}

bool Nodes::is_alias(const std::string &name0) const
{
	const std::string n = norm_name(name0);
	return !n.empty() && alias_valid(n);
}

// ---------------------------------------------------------------- aliases: taking them in

void Nodes::ingest_aliases(const std::string &peer)
{
	const std::string d = root + "/" + peer + "/.signum/nodes/" + node_file_name(peer);
	for (const std::string &n : ls_files(d)) {
		if (!(ends_with(n, ".ali") || ends_with(n, ".aln"))) continue;
		const std::string p = d + "/" + n;
		struct stat st;
		if (::stat(p.c_str(), &st) != 0) continue;
		if (st.st_size > off_t(ALIAS_MAX_BYTES)) {
			if (seen_files_[p] != "big") { seen_files_[p] = "big"; ev("refused", "", "an alias file from " + peer + " (" + n + ") is larger than " + std::to_string(ALIAS_MAX_BYTES) + " bytes: not read"); }
			continue;
		}
		std::string b;
		if (!slurp(p, b)) continue;
		const std::string h = sha_hex(b);
		if (seen_files_[p] == h) continue;
		seen_files_[p] = h;
		take_alias(peer, b, n);
	}
}

void Nodes::take_alias(const std::string &peer, const std::string &bytes, const std::string &file)
{
	AliasRecord r;
	std::string err;
	const std::string path = root + "/" + peer + "/.signum/nodes/" + node_file_name(peer) + "/" + file;
	auto bad = [&](const std::string &who, const std::string &why) {
		ev("refused", who, "an alias from " + peer + " (" + file + ") was refused: " + why, ",\"from\":" + q(peer));
		put_file(dir + "/bad/" + node_file_name(peer) + "-alias-" + file, bytes);
	};
	if (!AliasRecord::decode(bytes, r, err)) { bad("", "it cannot be read: " + err); return; }
	const std::string name = r.env.name, at = "@" + name;
	if (r.env.net != net || (r.has_body && r.body.net != net)) { bad(at, net.empty() ? "it belongs to a training network and this is a real station" : "it is not of this training network (" + net + ")"); return; }
	auto it = aliases_.find(name);
	if (!r.has_body) {   // a renewal: the body held here, with a new envelope
		if (it == aliases_.end() || it->second.rec.env.body != r.env.body) return;   // (the whole file comes with a later sync)
		r.body_bytes = it->second.rec.body_bytes;
		r.body = it->second.rec.body;
		r.has_body = true;
	}
	if (!r.verify(err)) { bad(at, err); return; }
	if (!r.is_signed && signing::refuse_unsigned()) { bad(at, "unsigned (this station refuses unsigned objects: --unsigned refuse)"); return; }
	const bool unsig = !r.is_signed || !signing::built();   // nothing proves who made it (signing.hpp)
	if (double(r.env.iss) > now_ + kSkew) { bad(at, "issued " + fmt_utc(double(r.env.iss)) + ", ahead of this station's clock"); return; }
	if (double(r.env.exp - r.env.iss) > kMaxLife) { bad(at, "valid for more than 400 days"); return; }
	if (reserved(name)) { bad(at, "@" + name + " is a service label (a gateway's), never an alias"); return; }
	if (double(r.env.exp) <= now_) return;
	if (it != aliases_.end() && it->second.rec.env.seq >= r.env.seq) return;
	const std::string node = r.env.node, owner = r.env.owner;
	if (node == me) {
		if (r.body.key == pub_) return;   // (our own, come back)
		bad(at, "signed by another key in the name of this station (" + me + ")");
		return;
	}
	// the node that signed it: its key as pinned here (or rotated away within the grace period), its record known.
	// Unsigned: only that its record is held, and (a signing build) that the node's key was not pinned from a signed one.
	const SignerKeys sk = signer(node);
	auto np = pins_.find(node);
	if (unsig ? np == pins_.end() : !sk.known) {
		seen_files_.erase(path);   // (looked at again at the next pass: the node's record is usually on its way)
		if (drop_told_.find("@?" + name) == drop_told_.end()) {
			drop_told_["@?" + name] = now_;
			if (emit) emit("info", "{\"text\":" + q("the alias @" + name + " from " + peer + " waits for " + node + "'s node record (" + (unsig ? "no node record for " + node + " here yet" : sk.note) + ")") + "}");
		}
		return;
	}
	if (unsig && signing::built() && np->second.how != "unsigned") { bad(at, "unsigned, in the name of " + node + ", whose key is pinned here from a signed record"); return; }
	if (!unsig && std::find(sk.keys.begin(), sk.keys.end(), r.body.key) == sk.keys.end()) { bad(at, "not signed by " + node + "'s node key"); return; }
	if (owner != node && operator_of(node) != owner) { bad(at, node + " is not proven to be one of " + owner + "'s nodes (no call key statement that checks here)"); return; }
	auto pin = apins_.find(name);
	if (pin != apins_.end() && pin->second.owner != owner) {
		const bool again = arefused_.count(name) && arefused_[name].key == owner;
		arefused_[name] = Refused{"@" + name + " is " + pin->second.owner + "'s here; this definition is " + owner + "'s", owner, now_};
		put_file(dir + "/aliases-refused/" + name + ".ali", r.encode(true));
		dirty_ = true;
		save_aliases();
		if (!again)
			ev("refused", at, "@" + name + " from " + peer + " is defined by " + owner + ", but " + pin->second.owner + " claimed it first here: refused. Accept it by hand (alias_trust) only if " +
			                      owner + " now owns it", ",\"from\":" + q(peer) + ",\"owner\":" + q(owner));
		return;
	}
	// rate limit, as for records
	if (it != aliases_.end() && double(it->second.rec.env.exp) > now_ && now_ - it->second.recv < min_interval_s / 2) { seen_files_.erase(path); return; }
	const bool fresh = it == aliases_.end();
	const bool same = !fresh && it->second.rec.env.body == r.env.body;
	AHeld h;
	h.rec = r;
	h.from = peer;
	h.recv = now_;
	aliases_[name] = h;
	if (pin == apins_.end()) apins_[name] = APin{owner, now_};
	arefused_.erase(name);
	put_file(dir + "/aliases/" + name + ".ali", r.encode(true));
	dirty_ = true;
	save_aliases();
	const std::string extra = ",\"seq\":" + i64(r.env.seq) + ",\"expires\":" + i64(r.env.exp) + ",\"from\":" + q(peer) + ",\"owner\":" + q(owner);
	if (r.body.deleted) ev("deleted", at, owner + " withdrew @" + name + " (by " + peer + ")", extra);
	else if (fresh) ev("new", at, "the alias @" + name + " of " + owner + " (" + std::to_string(r.body.members.size()) + " member(s), by " + peer + "), valid until " + fmt_utc(double(r.env.exp)), extra);
	else if (same) ev("renewed", at, "renewed, valid until " + fmt_utc(double(r.env.exp)), extra);
	else ev("changed", at, "a new definition of @" + name + " (" + std::to_string(r.body.members.size()) + " member(s), by " + peer + ")", extra);
}

// ---------------------------------------------------------------- aliases: ours

std::string Nodes::issue_alias(const std::string &name, const std::vector<std::string> &members, const std::string &desc, bool deleted, bool renewal)
{
	ed25519::Seed seed;
	ed25519::Pub pub;
	if (!bundle_key(seed, pub)) return "no node key";
	if (now_ <= 0) now_ = now();
	auto it = aliases_.find(name);
	AliasRecord r;
	if (renewal && it != aliases_.end()) {
		r.body_bytes = it->second.rec.body_bytes;
		r.body = it->second.rec.body;
		if (r.body.key != pub) renewal = false;   // (our key changed: a whole new definition)
	}
	if (!renewal) {
		r.body.name = name;
		r.body.owner = my_operator();
		r.body.node = me;
		r.body.key = pub;
		r.body.net = net;
		r.body.members = deleted ? std::vector<std::string>() : members;
		r.body.desc = deleted ? std::string() : desc;
		r.body.deleted = deleted;
		r.body.first = it != aliases_.end() && it->second.rec.body.first > 0 ? it->second.rec.body.first : int64_t(now_);
		r.body_bytes = r.body.json();
	}
	r.has_body = true;
	r.env.name = name;
	r.env.owner = r.body.owner;
	r.env.node = me;
	r.env.net = net;
	r.env.seq = std::max<int64_t>(it != aliases_.end() ? it->second.rec.env.seq + 1 : 1, int64_t(now_));
	r.env.iss = int64_t(now_);
	r.env.exp = int64_t(now_ + alias_valid_s);
	r.env.body = sha_hex(r.body_bytes).substr(0, 32);
	r.env_bytes = r.env.json();
	r.is_signed = signing::built();   // (a build without signing: unsigned, signing.hpp)
	if (r.is_signed) r.sig = ed25519::sign(seed, pub, AliasRecord::signed_bytes(r.env_bytes));
	seed.fill(0);
	if (r.encode(true).size() > ALIAS_MAX_BYTES) return "the alias would be larger than " + std::to_string(ALIAS_MAX_BYTES) + " bytes: fewer or shorter members";
	AHeld h;
	h.rec = r;
	h.recv = now_;
	aliases_[name] = h;
	apins_[name] = APin{r.env.owner, now_};
	arefused_.erase(name);
	put_file(dir + "/aliases/" + name + ".ali", r.encode(true));
	dirty_ = true;
	save_aliases();
	ev("issued", "@" + name, std::string(deleted ? "withdrawn" : renewal ? "renewed" : "a new definition") + ", sequence " + i64(r.env.seq) + ", valid until " + fmt_utc(double(r.env.exp)),
	   ",\"bytes\":" + std::to_string(r.encode(true).size()));
	return "";
}

std::string Nodes::alias_set(const std::string &name0, const std::vector<std::string> &members0, const std::string &desc)
{
	if (!have_key_) return "no node key";
	now_ = now();
	const std::string name = norm_name(name0);
	if (name.empty()) return "an alias is @ and 1-32 letters, digits, - or _";
	if (reserved(name)) return "@" + name + " is a gateway's service label: pick another name";
	auto it = aliases_.find(name);
	auto pin = apins_.find(name);
	const std::string mine = my_operator();
	if (pin != apins_.end() && pin->second.owner != mine && (it == aliases_.end() || !it->second.rec.body.deleted || double(it->second.rec.env.exp) > now_))
		return "@" + name + " belongs to " + pin->second.owner + ": only its owner may change it";
	if (it == aliases_.end() || it->second.rec.body.deleted) {
		// a new name: not one a station already holds as a label (the alias would hide it at every source that knows it)
		std::vector<std::string> holders;
		for (auto &kv : held_) {
			if (!routable(kv.first)) continue;
			for (const NodeLabel &l : kv.second.rec.body.labels) if (l.name == name) holders.push_back(kv.first);
		}
		if (!holders.empty()) return "@" + name + " is a label held by " + holders[0] + (holders.size() > 1 ? " and " + std::to_string(holders.size() - 1) + " other(s)" : "") + ": pick another name";
	}
	if (desc.size() > 200) return "the description is longer than 200 bytes";
	std::vector<std::string> m;
	for (const std::string &x : members0) {
		if (trim(x).empty()) continue;
		std::string e;
		const std::string n = alias_member_norm(x, e);
		if (n.empty()) return e;
		if (n == "@" + name) return "@" + name + " cannot list itself";
		if (std::find(m.begin(), m.end(), n) == m.end()) m.push_back(n);
	}
	if (m.empty()) return "an alias needs at least one member";
	if (m.size() > ALIAS_MAX_MEMBERS) return "at most " + std::to_string(ALIAS_MAX_MEMBERS) + " members";
	const std::string e = issue_alias(name, m, trim(desc), false, false);
	if (e.empty()) save();
	return e;
}

std::string Nodes::alias_delete(const std::string &name0)
{
	now_ = now();
	const std::string name = norm_name(name0);
	auto it = aliases_.find(name);
	if (name.empty() || it == aliases_.end()) return "no alias " + name0;
	if (it->second.rec.env.owner != my_operator()) return "@" + name + " belongs to " + it->second.rec.env.owner + ": only its owner may withdraw it";
	if (it->second.rec.body.deleted) return "";
	// a withdrawal floods like a definition (for its validity), so every station stops using the name
	return issue_alias(name, {}, "", true, false);
}

std::string Nodes::alias_trust(const std::string &name0)
{
	const std::string name = norm_name(name0);
	auto it = arefused_.find(name);
	if (name.empty() || it == arefused_.end()) return "no refused definition of @" + name0;
	std::string b, err;
	AliasRecord r;
	if (!slurp(dir + "/aliases-refused/" + name + ".ali", b) || !AliasRecord::decode(b, r, err) || !r.verify(err)) return "the refused definition cannot be read: " + err;
	now_ = now();
	apins_[name] = APin{r.env.owner, now_};
	arefused_.erase(it);
	::unlink((dir + "/aliases-refused/" + name + ".ali").c_str());
	AHeld h;
	h.rec = r;
	h.recv = now_;
	aliases_[name] = h;
	put_file(dir + "/aliases/" + name + ".ali", r.encode(true));
	save_aliases();
	ev("trusted", "@" + name, "@" + name + " is now " + r.env.owner + "'s here (accepted by hand)");
	return "";
}

void Nodes::renew_aliases()
{
	const std::string mine = my_operator();
	std::vector<std::string> due;
	for (auto &kv : aliases_) {
		const AliasRecord &r = kv.second.rec;
		if (r.env.owner != mine) continue;
		const double age = now_ - double(r.env.iss), left = double(r.env.exp) - now_;
		// the node that signed it renews it; another node of the same call only when it is about to lapse (that node gone)
		const bool signer_here = r.env.node == me;
		if (r.body.deleted) continue;
		if ((signer_here && (age >= alias_renew_s || left < alias_valid_s / 2)) || (!signer_here && left < alias_valid_s / 4 && left > 0)) due.push_back(kv.first);
	}
	for (const std::string &n : due) issue_alias(n, {}, "", false, true);
}

void Nodes::alias_housekeeping()
{
	bool ch = false;
	for (auto it = aliases_.begin(); it != aliases_.end();) {
		AHeld &h = it->second;
		const double exp = double(h.rec.env.exp);
		if (exp + grace_s <= now_) {
			::unlink((dir + "/aliases/" + it->first + ".ali").c_str());
			ev("removed", "@" + it->first, std::string(h.rec.body.deleted ? "withdrawn" : "expired") + " " + fmt_utc(exp) + ": removed; the name is free again");
			apins_.erase(it->first);
			it = aliases_.erase(it);
			ch = true;
			continue;
		}
		if (exp <= now_ && !h.told_expired) {
			h.told_expired = true;
			ch = true;
			if (!h.rec.body.deleted) ev("expired", "@" + it->first, "expired " + fmt_utc(exp) + " (not renewed by " + h.rec.env.owner + "): no longer expanded");
		}
		++it;
	}
	if (ch) save_aliases();
}

// ---------------------------------------------------------------- aliases: expansion

void Nodes::expand_into(const std::string &name, std::vector<std::string> &stack, AliasExpansion &x) const
{
	auto it = aliases_.find(name);
	if (it == aliases_.end()) return;
	std::string via;
	for (size_t i = 0; i < stack.size(); i++) via += (i ? " > @" : "@") + stack[i];
	auto add = [&](const std::string &dst, const char *kind) {
		for (const AliasMember &m : x.members) if (m.dst == dst) return;   // (once, by the first way it was reached)
		if (x.members.size() >= ALIAS_MAX_EXPANDED) {
			const std::string n = "more than " + std::to_string(ALIAS_MAX_EXPANDED) + " destinations: the rest left out";
			if (std::find(x.notes.begin(), x.notes.end(), n) == x.notes.end()) x.notes.push_back(n);
			return;
		}
		x.members.push_back(AliasMember{dst, kind, via});
	};
	for (const std::string &m : it->second.rec.body.members) {
		if (m.empty()) continue;
		if (m[0] == '@') {
			const std::string n = m.substr(1);
			if (alias_valid(n)) {
				if (std::find(stack.begin(), stack.end(), n) != stack.end()) { x.notes.push_back("a loop: " + via + " > @" + n + " (skipped)"); continue; }
				if (int(stack.size()) >= ALIAS_MAX_DEPTH) { x.notes.push_back(via + " > @" + n + ": aliases nested deeper than " + std::to_string(ALIAS_MAX_DEPTH) + " (skipped)"); continue; }
				stack.push_back(n);
				expand_into(n, stack, x);
				stack.pop_back();
				continue;
			}
			// a label: anycast is one destination (the nearest holder); a group is its members, each a destination
			const LabelView lv = label(n);
			if (lv.group) {
				if (lv.holders.empty()) x.notes.push_back(m + " (in " + via + "): a group with no member on the map yet");
				const std::string v0 = via;
				via += " > " + m;
				for (const std::string &h : lv.holders) add(h, "call");
				via = v0;
				continue;
			}
			if (lv.holders.empty()) x.notes.push_back(m + " (in " + via + "): no station on the map holds it yet; it waits until one does");
			add(m, "label");
		} else if (m.find('@') != std::string::npos) add(m, "inet");
		else {
			add(m, "call");
		}
	}
}

AliasExpansion Nodes::expand(const std::string &name0) const
{
	AliasExpansion x;
	const std::string name = norm_name(name0);
	if (name.empty() || !alias_valid(name)) return x;
	x.found = true;
	x.owner = aliases_.at(name).rec.env.owner;
	std::vector<std::string> stack{name};
	expand_into(name, stack, x);
	return x;
}

std::string Nodes::aliases_json() const
{
	const std::string mine = my_operator();
	std::string j = "{\"list\":[";
	bool f = true;
	for (auto &kv : aliases_) {
		const AliasRecord &r = kv.second.rec;
		const bool exp = double(r.env.exp) <= now_;
		const std::string st = r.body.deleted ? "withdrawn" : exp ? "expired" : "valid";
		std::string ex = "[", notes = "[";
		if (st == "valid") {
			const AliasExpansion x = expand(kv.first);
			for (size_t i = 0; i < x.members.size(); i++)
				ex += (i ? "," : "") + std::string("{\"dst\":") + q(x.members[i].dst) + ",\"kind\":" + q(x.members[i].kind) + ",\"via\":" + q(x.members[i].via) + "}";
			for (size_t i = 0; i < x.notes.size(); i++) notes += (i ? "," : "") + q(x.notes[i]);
		}
		std::vector<std::string> clash;
		for (auto &h : held_) {
			if (!routable(h.first)) continue;
			for (const NodeLabel &l : h.second.rec.body.labels) if (l.name == kv.first) clash.push_back(h.first);
		}
		j += (f ? "" : ",") + std::string("{\"name\":") + q(kv.first) + ",\"owner\":" + q(r.env.owner) + ",\"node\":" + q(r.env.node) + ",\"seq\":" + i64(r.env.seq) +
		     ",\"issued\":" + i64(r.env.iss) + ",\"expires\":" + i64(r.env.exp) + ",\"first\":" + i64(r.body.first) + ",\"state\":" + q(st) + ",\"members\":" +
		     strs_json(r.body.members, false) + ",\"desc\":" + q(r.body.desc) + ",\"mine\":" + (r.env.owner == mine ? "true" : "false") + ",\"from\":" + q(kv.second.from) +
		     ",\"bytes\":" + std::to_string(r.encode(true).size()) + ",\"key\":" + q(key_fingerprint(r.body.key)) + ",\"expanded\":" + ex + "],\"notes\":" + notes +
		     "],\"label_holders\":" + strs_json(clash, false) + ",\"raw_env\":" + q(r.env_bytes) + ",\"raw_body\":" + q(r.body_bytes) + "}";
		f = false;
	}
	j += "],\"refused\":[";
	f = true;
	for (auto &kv : arefused_) {
		char b[40];
		std::snprintf(b, sizeof b, "%.0f", kv.second.t);
		j += (f ? "" : ",") + std::string("{\"name\":") + q(kv.first) + ",\"owner\":" + q(kv.second.key) + ",\"why\":" + q(kv.second.why) + ",\"t\":" + b + "}";
		f = false;
	}
	return j + "]}";
}

}  // namespace hfsync
