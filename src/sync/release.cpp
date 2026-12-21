// release.cpp: signed software releases (release.hpp, docs/md/updates.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "release.hpp"
#include "release_key.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace hfsync {
namespace release {

namespace {

const char *SIGN_CTX = "signum-update-v1\n";
const char *CERT_CTX = "signum-release-key-v1\n";
const char *MAGIC = "SGNU";

void put_var(std::string &o, uint64_t v) { while (v >= 0x80) { o += char(0x80 | (v & 0x7F)); v >>= 7; } o += char(v); }
bool get_var(const std::string &b, size_t &i, size_t end, uint64_t &v)
{
	v = 0;
	for (int s = 0; s < 64; s += 7) {
		if (i >= end) return false;
		const unsigned char c = (unsigned char)b[i++];
		v |= uint64_t(c & 0x7F) << s;
		if (!(c & 0x80)) return true;
	}
	return false;
}
void tag(std::string &o, uint32_t t, const std::string &v) { put_var(o, t); put_var(o, v.size()); o += v; }
std::string var(uint64_t v) { std::string o; put_var(o, v); return o; }
std::string kstr(const Key &k) { return std::string(reinterpret_cast<const char *>(k.data()), k.size()); }
void u32(std::string &o, uint32_t v) { o += char(v >> 24); o += char(v >> 16); o += char(v >> 8); o += char(v); }
uint32_t get_u32(const std::string &b, size_t i) { return (uint32_t((unsigned char)b[i]) << 24) | (uint32_t((unsigned char)b[i + 1]) << 16) | (uint32_t((unsigned char)b[i + 2]) << 8) | uint32_t((unsigned char)b[i + 3]); }

// Walk the tags of [i, end): f(tag, value). false = damaged.
template <class F> bool tags(const std::string &b, size_t i, size_t end, F f)
{
	while (i < end) {
		uint64_t t, n;
		if (!get_var(b, i, end, t) || !get_var(b, i, end, n) || n > end - i) return false;
		f(t, b.substr(i, size_t(n)));
		i += size_t(n);
	}
	return true;
}
bool num_of(const std::string &v, int64_t &x)
{
	size_t j = 0;
	uint64_t u;
	if (!get_var(v, j, v.size(), u) || j != v.size() || u > uint64_t(INT64_MAX)) return false;
	x = int64_t(u);
	return true;
}

std::string q(const std::string &s)
{
	std::string o = "\"";
	for (unsigned char c : s) {
		if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
		else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
		else o += char(c);
	}
	return o + "\"";
}

bool safe_name(const std::string &n)
{
	if (n.empty() || n.size() > 200 || n[0] == '.') return false;
	for (unsigned char c : n) if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-' || c == '~' || c == '+')) return false;
	return true;
}

std::string artifact_tags(const Artifact &a)
{
	std::string o;
	tag(o, 1, a.name);
	tag(o, 2, a.arch);
	tag(o, 3, a.format);
	tag(o, 4, var(uint64_t(a.size)));
	tag(o, 5, a.sha);
	tag(o, 6, var(uint64_t(a.leaf)));
	tag(o, 7, a.root);
	return o;
}
// The package's tags 1-7 from (tag, value) pairs: false when one is wrong.
struct ArtParse {
	Artifact a;
	int seen = 0;
	bool bad = false;
	void on(uint64_t t, const std::string &v)
	{
		int64_t x = 0;
		switch (t) {
		case 1: a.name = v; seen |= 1; break;
		case 2: a.arch = v; seen |= 2; break;
		case 3: a.format = v; seen |= 4; break;
		case 4: if (num_of(v, x)) { a.size = x; seen |= 8; } else bad = true; break;
		case 5: if (v.size() == 32) { a.sha = v; seen |= 16; } else bad = true; break;
		case 6: if (num_of(v, x) && x >= 64 && x <= (1 << 20)) { a.leaf = int(x); seen |= 32; } else bad = true; break;
		case 7: if (v.size() == 32) { a.root = v; seen |= 64; } else bad = true; break;
		default: break;
		}
	}
	std::string err() const
	{
		if (bad || seen != 127) return "a package entry is incomplete or damaged";
		if (!safe_name(a.name)) return "a package name that is not a plain file name";
		if (a.size <= 0 || a.size > MAX_SIZE) return "a package size out of range";
		if (a.format != "deb" && a.format != "tar") return "a package format that is not deb or tar";
		if (a.arch.empty() || a.arch.size() > 16) return "a bad architecture";
		return "";
	}
};

}  // namespace

// ---------------------------------------------------------------- bytes

std::string sha256(const std::string &d)
{
	unsigned char o[32];
	unsigned int n = 0;
	if (EVP_Digest(d.data(), d.size(), o, &n, EVP_sha256(), nullptr) != 1 || n != 32) return std::string(32, '\0');
	return std::string(reinterpret_cast<char *>(o), 32);
}

std::string hex(const std::string &raw)
{
	static const char *hx = "0123456789abcdef";
	std::string o;
	for (unsigned char c : raw) { o += hx[c >> 4]; o += hx[c & 15]; }
	return o;
}

std::string unhex(const std::string &h)
{
	if (h.size() % 2) return "";
	std::string o;
	for (size_t i = 0; i < h.size(); i += 2) {
		auto d = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
		const int a = d(h[i]), b = d(h[i + 1]);
		if (a < 0 || b < 0) return "";
		o += char(a * 16 + b);
	}
	return o;
}

std::string key_hex(const Key &k) { return hex(kstr(k)); }
bool key_from_hex(const std::string &h0, Key &k)
{
	std::string h;
	for (char c : h0) if (!std::isspace((unsigned char)c)) h += c;
	const std::string r = unhex(h);
	if (r.size() != 32) return false;
	std::memcpy(k.data(), r.data(), 32);
	return true;
}
bool key_zero(const Key &k) { for (uint8_t c : k) if (c) return false; return true; }
std::string fingerprint(const Key &k)
{
	const std::string h = hex(sha256(kstr(k)).substr(0, 16));
	std::string o;
	for (size_t i = 0; i < h.size(); i += 4) o += (i ? " " : "") + h.substr(i, 4);
	return o;
}

// ---------------------------------------------------------------- versions

namespace {
bool split_version(const std::string &v, std::vector<long> &n, std::string &pre)
{
	n.clear();
	pre.clear();
	const size_t dash = v.find('-');
	const std::string main = v.substr(0, dash);
	if (dash != std::string::npos) pre = v.substr(dash + 1);
	if (main.empty() || main.size() > 32 || pre.size() > 32) return false;
	size_t i = 0;
	while (i < main.size()) {
		size_t j = i;
		while (j < main.size() && std::isdigit((unsigned char)main[j])) j++;
		if (j == i || j - i > 9) return false;
		n.push_back(std::stol(main.substr(i, j - i)));
		if (j == main.size()) break;
		if (main[j] != '.') return false;
		i = j + 1;
		if (i == main.size()) return false;
	}
	if (dash != std::string::npos) {
		if (pre.empty()) return false;
		for (unsigned char c : pre) if (!std::isalnum(c) && c != '.') return false;
	}
	return n.size() >= 2 && n.size() <= 4;
}
}  // namespace

bool version_ok(const std::string &v) { std::vector<long> n; std::string p; return split_version(v, n, p); }

int version_cmp(const std::string &a, const std::string &b)
{
	std::vector<long> na, nb;
	std::string pa, pb;
	const bool oa = split_version(a, na, pa), ob = split_version(b, nb, pb);
	if (!oa || !ob) return oa == ob ? 0 : oa ? 1 : -1;   // (a version that is not one sorts lowest)
	for (size_t i = 0; i < std::max(na.size(), nb.size()); i++) {
		const long x = i < na.size() ? na[i] : 0, y = i < nb.size() ? nb[i] : 0;
		if (x != y) return x < y ? -1 : 1;
	}
	if (pa.empty() != pb.empty()) return pa.empty() ? 1 : -1;   // 2.11.0 > 2.11.0-pre2
	// pre-releases: letters as text, a trailing number numerically (pre9 < pre10)
	auto tail = [](const std::string &s, std::string &head) { size_t i = s.size(); while (i > 0 && std::isdigit((unsigned char)s[i - 1])) i--; head = s.substr(0, i); return i < s.size() && s.size() - i <= 9 ? std::stol(s.substr(i)) : -1L; };
	std::string ha, hb;
	const long ta = tail(pa, ha), tb = tail(pb, hb);
	if (ha != hb) return ha < hb ? -1 : 1;
	return ta == tb ? 0 : ta < tb ? -1 : 1;
}

// ---------------------------------------------------------------- certificates

Cert cert_make(const Key &newkey, int64_t issued, const ed25519::Seed &seed)
{
	Cert c;
	c.key = newkey;
	c.issued = issued;
	c.issuer = ed25519::public_key(seed);
	std::string m = CERT_CTX + kstr(newkey);
	u32(m, uint32_t(std::max<int64_t>(0, issued - EPOCH)));
	c.sig = ed25519::sign(seed, c.issuer, m);
	return c;
}

std::string cert_encode(const Cert &c)
{
	std::string o;
	o += char(CERT_FORMAT);
	o += kstr(c.key);
	u32(o, uint32_t(std::max<int64_t>(0, c.issued - EPOCH)));
	o += kstr(c.issuer);
	o.append(reinterpret_cast<const char *>(c.sig.data()), c.sig.size());
	return o;
}

bool cert_decode(const std::string &b, size_t at, Cert &c)
{
	if (b.size() < at + CERT_BYTES || (unsigned char)b[at] != CERT_FORMAT) return false;
	std::memcpy(c.key.data(), b.data() + at + 1, 32);
	c.issued = EPOCH + int64_t(get_u32(b, at + 33));
	std::memcpy(c.issuer.data(), b.data() + at + 37, 32);
	std::memcpy(c.sig.data(), b.data() + at + 69, 64);
	return true;
}

bool cert_check(const Cert &c)
{
	std::string m = CERT_CTX + kstr(c.key);
	u32(m, uint32_t(std::max<int64_t>(0, c.issued - EPOCH)));
	return ed25519::verify(c.issuer, m, c.sig);
}

// ---------------------------------------------------------------- manifest and ticket

std::string Artifact::label() const
{
	std::string h = hex(sha).substr(0, 24);
	for (char &c : h) c = char(std::toupper((unsigned char)c));
	return "UPD-" + h;
}

std::string Artifact::json() const
{
	return "{\"name\":" + q(name) + ",\"arch\":" + q(arch) + ",\"format\":" + q(format) + ",\"size\":" + std::to_string((long long)size) + ",\"sha256\":" + q(hex(sha)) +
	       ",\"leaf\":" + std::to_string(leaf) + ",\"label\":" + q(label()) + "}";
}

std::string Manifest::json() const
{
	std::string j = "{\"version\":" + q(version) + ",\"date\":" + std::to_string((long long)date) + ",\"min_version\":" + q(min_version) + ",\"notes\":" + q(notes) + ",\"packages\":[";
	for (size_t i = 0; i < arts.size(); i++) j += (i ? "," : "") + arts[i].json();
	j += "],\"revoked\":[";
	for (size_t i = 0; i < revoked.size(); i++) j += (i ? "," : "") + q(key_hex(revoked[i]));
	return j + "]}";
}

std::string manifest_body(const Manifest &m)
{
	std::string o;
	tag(o, 1, m.version);
	tag(o, 2, var(uint64_t(std::max<int64_t>(0, m.date))));
	if (!m.min_version.empty()) tag(o, 3, m.min_version);
	if (!m.notes.empty()) tag(o, 4, m.notes.substr(0, MAX_NOTES));
	for (const Artifact &a : m.arts) tag(o, 5, artifact_tags(a));
	for (const Key &k : m.revoked) tag(o, 6, kstr(k));
	return o;
}

bool manifest_parse(const std::string &body, Manifest &m, std::string &err)
{
	m = Manifest{};
	std::string bad;
	const bool ok = tags(body, 0, body.size(), [&](uint64_t t, const std::string &v) {
		int64_t x = 0;
		switch (t) {
		case 1: m.version = v; break;
		case 2: if (num_of(v, x)) m.date = x; else bad = "a damaged date"; break;
		case 3: m.min_version = v; break;
		case 4: m.notes = v; break;
		case 5: {
			ArtParse p;
			if (!tags(v, 0, v.size(), [&](uint64_t u, const std::string &w) { p.on(u, w); })) { bad = "a damaged package entry"; break; }
			const std::string e = p.err();
			if (!e.empty()) bad = e;
			else m.arts.push_back(p.a);
			break;
		}
		case 6: if (v.size() == 32) { Key k; std::memcpy(k.data(), v.data(), 32); m.revoked.push_back(k); } else bad = "a damaged revocation"; break;
		default: break;   // a newer manifest's tag (signed, so not someone else's): skipped
		}
	});
	if (!ok) { err = "a damaged manifest"; return false; }
	if (!bad.empty()) { err = bad; return false; }
	if (!version_ok(m.version)) { err = "the version is not one (" + m.version.substr(0, 40) + ")"; return false; }
	if (!m.min_version.empty() && !version_ok(m.min_version)) { err = "the minimum version is not one"; return false; }
	if (m.notes.size() > MAX_NOTES) { err = "the notes are too long"; return false; }
	if (m.arts.empty()) { err = "no packages"; return false; }
	return true;
}

std::string ticket_body(const std::string &version, const Artifact &a)
{
	std::string o;
	tag(o, 100, version);   // (tag 100: the version, so tags 1-7 are the package's as in the manifest)
	o += artifact_tags(a);
	return o;
}

bool ticket_parse(const std::string &body, std::string &version, Artifact &a, std::string &err)
{
	ArtParse p;
	version.clear();
	if (!tags(body, 0, body.size(), [&](uint64_t t, const std::string &v) { if (t == 100) version = v; else p.on(t, v); })) { err = "a damaged ticket"; return false; }
	err = p.err();
	if (!err.empty()) return false;
	if (!version_ok(version)) { err = "the ticket's version is not one"; return false; }
	a = p.a;
	return true;
}

// ---------------------------------------------------------------- blobs

std::string blob_sign(int kind, const std::string &body, const std::vector<Cert> &certs, const ed25519::Seed &seed)
{
	std::string o = MAGIC;
	o += char(kind);
	o += char(BLOB_FORMAT);
	put_var(o, body.size());
	o += body;
	o += char(certs.size());
	for (const Cert &c : certs) o += cert_encode(c);
	const Key pub = ed25519::public_key(seed);
	o += kstr(pub);
	const ed25519::Sig s = ed25519::sign(seed, pub, std::string(SIGN_CTX) + char(kind) + body);
	o.append(reinterpret_cast<const char *>(s.data()), s.size());
	return o;
}

bool blob_decode(const std::string &b, size_t at, Blob &x, size_t &used, std::string &err)
{
	x = Blob{};
	if (b.size() < at + 6 || b.compare(at, 4, MAGIC) != 0) { err = "not a signed release file (SGNU)"; return false; }
	x.kind = (unsigned char)b[at + 4];
	if ((unsigned char)b[at + 5] != BLOB_FORMAT) { err = "release file format " + std::to_string((unsigned char)b[at + 5]) + " is not known here"; return false; }
	if (x.kind != KIND_MANIFEST && x.kind != KIND_TICKET) { err = "an unknown kind of release file"; return false; }
	size_t i = at + 6;
	uint64_t n;
	if (!get_var(b, i, b.size(), n) || n > b.size() - i || n > (1u << 20)) { err = "a damaged length"; return false; }
	x.body = b.substr(i, size_t(n));
	i += size_t(n);
	if (i >= b.size()) { err = "cut short"; return false; }
	const size_t nc = (unsigned char)b[i++];
	if (nc > size_t(MAX_CERTS)) { err = "too many key certificates"; return false; }
	for (size_t k = 0; k < nc; k++) {
		Cert c;
		if (!cert_decode(b, i, c)) { err = "a damaged key certificate"; return false; }
		x.certs.push_back(c);
		i += CERT_BYTES;
	}
	if (b.size() < i + 96) { err = "cut short (the signature)"; return false; }
	std::memcpy(x.signer.data(), b.data() + i, 32);
	std::memcpy(x.sig.data(), b.data() + i + 32, 64);
	i += 96;
	used = i - at;
	x.bytes = b.substr(at, used);
	return true;
}

std::vector<Key> compiled_roots()
{
	std::vector<Key> out;
	static const char *keys[] = {SIGNUM_RELEASE_KEYS};
	for (const char *h : keys) {
		Key k;
		if (h && key_from_hex(h, k) && !key_zero(k)) out.push_back(k);
	}
	return out;
}

std::string blob_verify(const Blob &b, const Trust &t, const std::vector<Key> &extra)
{
	if (t.roots.empty()) return "no release key is installed in this build (src/sync/release_key.hpp): nothing can be verified";
	std::set<Key> rev = t.revoked;
	for (const Key &k : extra) rev.insert(k);
	auto is_root = [&](const Key &k) { return std::find(t.roots.begin(), t.roots.end(), k) != t.roots.end(); };
	std::vector<Key> chain;
	if (b.certs.empty()) {
		if (!is_root(b.signer)) return "signed by a key that is not the release key (" + fingerprint(b.signer) + ")";
		chain.push_back(b.signer);
	} else {
		if (!is_root(b.certs[0].issuer)) return "the key certificate chain does not start at the release key";
		chain.push_back(b.certs[0].issuer);
		for (size_t i = 0; i < b.certs.size(); i++) {
			if (i > 0 && b.certs[i].issuer != b.certs[i - 1].key) return "the key certificate chain is broken";
			if (!cert_check(b.certs[i])) return "a key certificate's signature does not check";
			chain.push_back(b.certs[i].key);
		}
		if (b.signer != b.certs.back().key) return "signed by a key the certificates do not name";
	}
	for (const Key &k : extra)
		for (const Key &c : chain)
			if (k == c) return "it revokes a key on its own chain";
	for (const Key &k : chain)
		if (rev.count(k)) return "signed through a revoked key (" + fingerprint(k) + ")";
	if (!ed25519::verify(b.signer, std::string(SIGN_CTX) + char(b.kind) + b.body, b.sig)) return "the signature does not match (damaged or changed)";
	return "";
}

// ---------------------------------------------------------------- Merkle

std::string leaf_hash(const char *p, size_t n)
{
	std::string d(1, '\0');
	d.append(p, n);
	return sha256(d);
}
static std::string node_hash(const std::string &l, const std::string &r) { return sha256(std::string(1, '\1') + l + r); }
static const std::string &pad_hash() { static const std::string h = sha256(std::string(1, '\2')); return h; }

int tree_depth(int64_t leaves)
{
	int d = 0;
	while ((int64_t(1) << d) < leaves) d++;
	return d;
}

Tree tree_build(const std::string &data, int leaf)
{
	Tree t;
	t.n = data.empty() ? 1 : int64_t((data.size() + size_t(leaf) - 1) / size_t(leaf));
	t.depth = tree_depth(t.n);
	const int64_t w = int64_t(1) << t.depth;
	t.lv.resize(size_t(t.depth) + 1);
	t.lv[0].reserve(size_t(w));
	for (int64_t i = 0; i < w; i++) {
		if (i < t.n) {
			const size_t off = size_t(i) * size_t(leaf);
			t.lv[0].push_back(leaf_hash(data.data() + std::min(off, data.size()), std::min(size_t(leaf), data.size() - std::min(off, data.size()))));
		} else t.lv[0].push_back(pad_hash());
	}
	for (int j = 1; j <= t.depth; j++)
		for (size_t i = 0; i < t.lv[size_t(j) - 1].size(); i += 2) t.lv[size_t(j)].push_back(node_hash(t.lv[size_t(j) - 1][i], t.lv[size_t(j) - 1][i + 1]));
	return t;
}

std::vector<std::string> tree_proof(const Tree &t, int k, int64_t start)
{
	std::vector<std::string> p;
	for (int j = k; j < t.depth; j++) p.push_back(t.lv[size_t(j)][size_t((start >> j) ^ 1)]);
	return p;
}

bool piece_check(const std::string &root, int64_t total, int leaf, int k, int64_t start, const std::string &data, const std::vector<std::string> &proof)
{
	const int depth = tree_depth(total);
	if (k < 0 || k > depth || start < 0 || start >= total || (start & ((int64_t(1) << k) - 1)) || int(proof.size()) != depth - k) return false;
	const int64_t w = int64_t(1) << k;
	const int64_t real = std::min(w, total - start);
	// every leaf is full but the package's last, which may be short: the bytes must be exactly what these leaves hold
	// (the last leaf's length is not known here without the size; the caller checks it against the ticket's size)
	if (int64_t(data.size()) > real * leaf || int64_t(data.size()) <= (real - 1) * leaf) return false;
	std::vector<std::string> h;
	for (int64_t i = 0; i < w; i++) {
		if (i < real) {
			const size_t off = size_t(i) * size_t(leaf);
			h.push_back(leaf_hash(data.data() + off, std::min(size_t(leaf), data.size() - off)));
		} else h.push_back(pad_hash());
	}
	while (h.size() > 1) {
		std::vector<std::string> u;
		for (size_t i = 0; i < h.size(); i += 2) u.push_back(node_hash(h[i], h[i + 1]));
		h.swap(u);
	}
	std::string x = h[0];
	for (int j = k; j < depth; j++) {
		const std::string &s = proof[size_t(j - k)];
		if (s.size() != 32) return false;
		x = ((start >> j) & 1) ? node_hash(s, x) : node_hash(x, s);
	}
	return x == root;
}

// ---------------------------------------------------------------- payloads

std::string piece_encode(const Piece &p)
{
	std::string o;
	o += char(PIECE_FORMAT);
	put_var(o, p.ticket.size());
	o += p.ticket;
	o += char(p.k);
	put_var(o, uint64_t(p.start));
	o += char(p.proof.size());
	for (const std::string &h : p.proof) o += h;
	o += p.data;
	return o;
}

bool piece_decode(const std::string &b, Piece &p, std::string &err)
{
	p = Piece{};
	size_t i = 1;
	uint64_t n, s;
	if (b.empty() || (unsigned char)b[0] != PIECE_FORMAT) { err = "piece format not known here"; return false; }
	if (!get_var(b, i, b.size(), n) || n > b.size() - i) { err = "a damaged piece"; return false; }
	p.ticket = b.substr(i, size_t(n));
	i += size_t(n);
	if (i >= b.size()) { err = "a damaged piece"; return false; }
	p.k = (unsigned char)b[i++];
	if (p.k > 40 || !get_var(b, i, b.size(), s) || s > uint64_t(1) << 40 || i >= b.size()) { err = "a damaged piece"; return false; }
	p.start = int64_t(s);
	const size_t np = (unsigned char)b[i++];
	if (np > 48 || b.size() - i < np * 32) { err = "a damaged piece (proof)"; return false; }
	for (size_t k = 0; k < np; k++) { p.proof.push_back(b.substr(i, 32)); i += 32; }
	p.data = b.substr(i);
	return true;
}

std::string request_encode(const Request &r)
{
	std::string o;
	o += char(1);
	o += r.sha;
	put_var(o, r.ranges.size());
	for (auto &x : r.ranges) { put_var(o, uint64_t(x.first)); put_var(o, uint64_t(x.second)); }
	return o;
}

bool request_decode(const std::string &b, Request &r, std::string &err)
{
	r = Request{};
	if (b.size() < 34 || b[0] != 1) { err = "not a package request"; return false; }
	r.sha = b.substr(1, 32);
	size_t i = 33;
	uint64_t n;
	if (!get_var(b, i, b.size(), n) || n > 4096) { err = "a damaged request"; return false; }
	for (uint64_t k = 0; k < n; k++) {
		uint64_t a, c;
		if (!get_var(b, i, b.size(), a) || !get_var(b, i, b.size(), c) || a > (uint64_t(1) << 40) || c > (uint64_t(1) << 40)) { err = "a damaged request"; return false; }
		r.ranges.push_back({int64_t(a), int64_t(c)});
	}
	return true;
}

std::string piece_verify(const Piece &p, const Trust &t, std::string &version, Artifact &a)
{
	Blob b;
	size_t used = 0;
	std::string err;
	if (!blob_decode(p.ticket, 0, b, used, err)) return "its ticket: " + err;
	if (b.kind != KIND_TICKET || used != p.ticket.size()) return "its ticket is not a ticket";
	const std::string v = blob_verify(b, t);
	if (!v.empty()) return "its ticket: " + v;
	if (!ticket_parse(b.body, version, a, err)) return "its ticket: " + err;
	const int64_t n = a.leaves();
	if (!piece_check(a.root, n, a.leaf, p.k, p.start, p.data, p.proof)) return "the piece does not match its package's Merkle root (damaged or changed)";
	// the bytes up to the package's end exactly: a full leaf everywhere but the last
	const int64_t last = std::min(n, p.start + (int64_t(1) << p.k));
	const int64_t want = std::min<int64_t>(a.size, last * a.leaf) - p.start * a.leaf;
	if (int64_t(p.data.size()) != want) return "the piece's length does not match its package";
	return "";
}

std::string artifact_from_file(const std::string &path, const std::string &name, const std::string &arch, const std::string &format, Artifact &a)
{
	std::FILE *f = std::fopen(path.c_str(), "rb");
	if (!f) return "cannot read " + path;
	std::string d;
	char buf[65536];
	size_t n;
	while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
		d.append(buf, n);
		if (int64_t(d.size()) > MAX_SIZE) { std::fclose(f); return path + " is bigger than " + std::to_string(MAX_SIZE >> 20) + " MB"; }
	}
	std::fclose(f);
	if (d.empty()) return path + " is empty";
	a = Artifact{};
	a.name = name;
	a.arch = arch;
	a.format = format;
	a.size = int64_t(d.size());
	a.sha = sha256(d);
	a.leaf = LEAF;
	a.root = tree_build(d, a.leaf).root();
	ArtParse p;
	p.a = a;
	p.seen = 127;
	return p.err();
}

bool guess_arch_format(const std::string &n, std::string &arch, std::string &format)
{
	auto ends = [&](const std::string &s) { return n.size() >= s.size() && n.compare(n.size() - s.size(), s.size(), s) == 0; };
	if (ends(".deb")) {
		const size_t u = n.rfind('_');
		if (u == std::string::npos) return false;
		arch = n.substr(u + 1, n.size() - 4 - u - 1);
		format = "deb";
		return !arch.empty();
	}
	if (ends(".tar.gz")) {
		const size_t d = n.rfind("-linux-");
		if (d == std::string::npos) return false;
		arch = n.substr(d + 7, n.size() - 7 - d - 7);
		format = "tar";
		return !arch.empty();
	}
	return false;
}

}  // namespace release
}  // namespace hfsync
