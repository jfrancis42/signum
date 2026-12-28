// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// KeyDesk (keydesk.hpp): pre-approve at import, rosters, signers, the readiness check.
#include "os_compat.hpp"
#include "keydesk.hpp"
#include "../sync/signing.hpp"

#include <dirent.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>

namespace signum::crypto {

// ---- Ed25519 ----------------------------------------------------------------------------------------------------
bool ed_public(const Key32 &seed, Key32 &pub)
{
	EVP_PKEY *k = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed.data(), 32);
	size_t n = 32;
	const bool ok = k && EVP_PKEY_get_raw_public_key(k, pub.data(), &n) == 1 && n == 32;
	EVP_PKEY_free(k);
	return ok;
}

bool ed_sign(const Key32 &seed, const std::string &msg, Sig64 &sig)
{
	EVP_PKEY *k = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed.data(), 32);
	EVP_MD_CTX *c = EVP_MD_CTX_new();
	size_t n = 64;
	const bool ok = k && c && EVP_DigestSignInit(c, nullptr, nullptr, nullptr, k) == 1 &&
	                EVP_DigestSign(c, sig.data(), &n, reinterpret_cast<const unsigned char *>(msg.data()), msg.size()) == 1 && n == 64;
	EVP_MD_CTX_free(c);
	EVP_PKEY_free(k);
	return ok;
}

bool ed_verify(const Key32 &pub, const std::string &msg, const Sig64 &sig)
{
	EVP_PKEY *k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pub.data(), 32);
	EVP_MD_CTX *c = EVP_MD_CTX_new();
	const bool ok = k && c && EVP_DigestVerifyInit(c, nullptr, nullptr, nullptr, k) == 1 &&
	                EVP_DigestVerify(c, sig.data(), 64, reinterpret_cast<const unsigned char *>(msg.data()), msg.size()) == 1;
	EVP_MD_CTX_free(c);
	EVP_PKEY_free(k);
	return ok;
}

static bool unb64_64(const std::string &s, Sig64 &out)
{
	std::string t;
	for (char c : s) if (!std::isspace(uint8_t(c))) t += c;
	if (t.size() != 88 || t[87] != '=' || t[86] != '=') return false;
	unsigned char o[67];
	if (EVP_DecodeBlock(o, reinterpret_cast<const unsigned char *>(t.data()), int(t.size())) != 66) return false;
	std::memcpy(out.data(), o, 64);
	return true;
}

static std::vector<std::string> text_lines(const std::string &text)
{
	std::vector<std::string> lines;
	std::string l;
	for (char c : text) { if (c == '\r' || c == '\n') { lines.push_back(l); l.clear(); } else l += c; }
	lines.push_back(l);
	return lines;
}
static std::string trim(std::string s)
{
	while (!s.empty() && std::isspace(uint8_t(s.back()))) s.pop_back();
	size_t i = 0;
	while (i < s.size() && std::isspace(uint8_t(s[i]))) i++;
	return s.substr(i);
}
static std::string date_of(long long t)
{
	if (t <= 0) return "";
	const time_t tt = time_t(t);
	struct tm g{};
#ifdef _WIN32
	gmtime_s(&g, &tt);
#else
	gmtime_r(&tt, &g);
#endif
	char b[16];
	std::strftime(b, sizeof b, "%Y-%m-%d", &g);
	return b;
}

// ---- rosters ------------------------------------------------------------------------------------------------------
std::string Roster::canonical() const
{
	std::string c = "Signum roster v1\nRoster: " + name + "\nSerial: " + std::to_string(serial) + "\nIssued: " + issued + "\n";
	for (const auto &e : st) c += "Station: " + e.call + " " + b64(e.key.data(), 32) + "\n";
	if (is_signed) c += "Signer: " + b64(signer.data(), 32) + "\n";
	return c;
}

std::string Roster::fingerprint() const
{
	const std::string c = canonical();
	const Key32 h = sha256(reinterpret_cast<const uint8_t *>(c.data()), c.size());
	std::string s;
	for (int i = 0; i < 16; i += 2) { if (i) s += ' '; s += hex(h.data() + i, 2, true); }
	return s;
}

static std::string roster_check(const std::string &canon, const Roster &r)
{
	std::string b = canon;
	if (r.is_signed) b += "Signature: " + b64(r.sig.data(), 64) + "\n";
	return tagged_hash_hex("Signum key check v1ROSTER", reinterpret_cast<const uint8_t *>(b.data()), b.size(), 4);
}

std::string Roster::text(const char *eol) const
{
	std::string s = std::string("-----BEGIN SIGNUM ROSTER-----") + eol;
	s += "Roster: " + name + eol + "Version: 1" + eol + "Serial: " + std::to_string(serial) + eol + "Issued: " + issued + eol;
	s += "Fingerprint: " + fingerprint() + eol;
	for (const auto &e : st) s += "Station: " + e.call + " " + b64(e.key.data(), 32) + eol;
	if (is_signed) s += "Signer: " + b64(signer.data(), 32) + eol + "Signature: " + b64(sig.data(), 64) + eol;
	s += "Check: " + roster_check(canonical(), *this) + eol;
	s += std::string("-----END SIGNUM ROSTER-----") + eol;
	return s;
}

bool Roster::sig_ok() const { return is_signed && ed_verify(signer, canonical(), sig); }

std::vector<Roster> parse_rosters(const std::string &text, std::string *err)
{
	std::vector<Roster> out;
	const auto lines = text_lines(text);
	for (size_t i = 0; i < lines.size(); i++) {
		if (trim(lines[i]) != "-----BEGIN SIGNUM ROSTER-----") continue;
		Roster r;
		std::string check, why;
		bool ended = false, have_sig = false, have_signer = false, v1 = false;
		size_t j = i + 1;
		for (; j < lines.size() && j < i + 20000; j++) {
			const std::string m = trim(lines[j]);
			if (m == "-----END SIGNUM ROSTER-----") { ended = true; break; }
			const size_t c = m.find(':');
			if (c == std::string::npos) continue;
			const std::string f = m.substr(0, c), v = trim(m.substr(c + 1));
			if (f == "Roster") r.name = v;
			else if (f == "Version") v1 = v == "1";
			else if (f == "Serial") { char *e = nullptr; r.serial = std::strtoll(v.c_str(), &e, 10); if (!e || *e || r.serial < 0) why = "a bad Serial line"; }
			else if (f == "Issued") r.issued = v;
			else if (f == "Station") {
				const size_t sp = v.find(' ');
				RosterEntry e;
				e.call = upper(trim(v.substr(0, sp)));
				if (sp == std::string::npos || !valid_call(e.call) || !unb64_32(trim(v.substr(sp + 1)), e.key)) { why = "a damaged Station line: " + v.substr(0, 60); continue; }
				r.st.push_back(e);
			} else if (f == "Signer") have_signer = unb64_32(v, r.signer);
			else if (f == "Signature") have_sig = unb64_64(v, r.sig);
			else if (f == "Check") check = v;
		}
		if (!ended) { if (err) *err = "a roster block without its END line"; continue; }
		i = j;
		if (!v1) { if (err) *err = "a roster of a format version this Signum does not read (Version: 1 expected)"; continue; }
		if (!valid_roster_name(r.name)) { if (err) *err = "a roster without a valid Roster: name (letters, digits, . _ -)"; continue; }
		if (!why.empty()) { if (err) *err = "roster " + r.name + ": " + why; continue; }
		if (have_sig != have_signer) { if (err) *err = "roster " + r.name + ": a Signer line without its Signature (or the other way round)"; continue; }
		r.is_signed = have_sig;
		if (check != roster_check(r.canonical(), r)) { if (err) *err = "roster " + r.name + ": the Check does not match (a typing or transfer error)"; continue; }
		out.push_back(r);
	}
	return out;
}

std::string signer_block(const std::string &name, const Key32 &pub)
{
	std::string s = "-----BEGIN SIGNUM SIGNER KEY-----\n";
	if (!name.empty()) s += "Name: " + name + "\n";
	s += "Fingerprint: " + fp32(pub) + "\n";
	s += "Comment: an Ed25519 key that signs rosters (not secret). Trust it only after comparing the fingerprint with its owner.\n";
	s += "Key: " + b64(pub.data(), 32) + "\n";
	s += "Check: " + block_check("SIGNER KEY", pub) + "\n";
	s += "-----END SIGNUM SIGNER KEY-----\n";
	return s;
}

bool parse_signer_block(const std::string &text, std::string &name, Key32 &pub, std::string *err)
{
	const auto lines = text_lines(text);
	for (size_t i = 0; i < lines.size(); i++) {
		if (trim(lines[i]) != "-----BEGIN SIGNUM SIGNER KEY-----") continue;
		std::string key, check, nm;
		bool ended = false;
		for (size_t j = i + 1; j < lines.size() && j < i + 12; j++) {
			const std::string m = trim(lines[j]);
			if (m == "-----END SIGNUM SIGNER KEY-----") { ended = true; break; }
			const size_t c = m.find(':');
			if (c == std::string::npos) continue;
			const std::string f = m.substr(0, c), v = trim(m.substr(c + 1));
			if (f == "Name") nm = v; else if (f == "Key") key = v; else if (f == "Check") check = v;
		}
		if (!ended) continue;
		Key32 k;
		if (!unb64_32(key, k)) { if (err) *err = "a signer key block with a damaged Key line"; return false; }
		if (check != block_check("SIGNER KEY", k)) { if (err) *err = "a signer key block whose Check does not match (a typing or transfer error)"; return false; }
		name = nm; pub = k;
		return true;
	}
	if (err && err->empty()) *err = "no -----BEGIN SIGNUM SIGNER KEY----- block found";
	return false;
}

// ---- the station source (the front end's address book and map) -------------------------------------------------
namespace {
std::mutex g_src_m;
std::function<std::vector<DeskStation>()> g_src;
}
void set_station_source(std::function<std::vector<DeskStation>()> f)
{
	std::lock_guard<std::mutex> l(g_src_m);
	g_src = std::move(f);
}
static std::vector<DeskStation> station_source()
{
	std::function<std::vector<DeskStation>()> f;
	{ std::lock_guard<std::mutex> l(g_src_m); f = g_src; }
	return f ? f() : std::vector<DeskStation>{};
}

// ---- files --------------------------------------------------------------------------------------------------------
std::string KeyDesk::write(const std::string &f, const std::string &t) const
{
	const std::string le = ks_.ensure_lock();
	if (!le.empty()) return le;
	const std::string p = path(f), tmp = p + ".new";
	const size_t sl = f.find('/');
	if (sl != std::string::npos) { const std::string d = path(f.substr(0, sl)); if (::mkdir(d.c_str(), 0700) != 0 && errno != EEXIST) return "cannot create " + d + ": " + std::strerror(errno); }
	const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) return "cannot write " + tmp + ": " + std::strerror(errno);
	os::fchmod(fd, 0600);
	size_t o = 0;
	while (o < t.size()) { const ssize_t k = os::write(fd, t.data() + o, t.size() - o); if (k <= 0) { os::close(fd); return "cannot write " + tmp; } o += size_t(k); }
	::fsync(fd);
	os::close(fd);
	if (os::rename(tmp.c_str(), p.c_str()) != 0) return "cannot replace " + p + ": " + std::strerror(errno);
	return "";
}

bool KeyDesk::read(const std::string &f, std::string &t) const
{
	t.clear();
	FILE *fp = std::fopen(path(f).c_str(), "rb");
	if (!fp) return false;
	char b[4096];
	size_t n;
	while ((n = std::fread(b, 1, sizeof b, fp)) > 0 && t.size() < (4u << 20)) t.append(b, n);
	std::fclose(fp);
	return true;
}

void KeyDesk::note_backup()
{
	const std::string e = write("backup", std::to_string((long long)std::time(nullptr)) + "\n");
	if (!e.empty() && log) log("the time of this backup was not recorded (" + e + ")");
}

long long KeyDesk::backup_time() const
{
	std::string t;
	return read("backup", t) ? std::atoll(t.c_str()) : 0;
}

// ---- import (pre-approve) -----------------------------------------------------------------------------------------
std::string KeyDesk::import_text(const std::string &text, const std::string &call, bool force, bool verified, const std::string &fp)
{
	std::string perr;
	const auto bl = parse_blocks(text, &perr);
	if (bl.empty()) return "ERROR: " + (perr.empty() ? std::string("no SIGNUM key block found") : perr);
	int npub = 0;
	for (const auto &b : bl) npub += b.kind == "PUBLIC KEY";
	if (!fp.empty()) {
		if (npub != 1) return "ERROR: a fingerprint to confirm needs exactly one public key in the text (it holds " + std::to_string(npub) + ")";
		for (const auto &b : bl)
			if (b.kind == "PUBLIC KEY" && !fp_matches(fp, fingerprint(b.key), 4))
				return "ERROR: the fingerprint you confirmed (" + fp + ") is not the key's (" + fingerprint(b.key) + "): nothing was imported";
	}
	std::string r;
	for (const auto &b : bl) {
		std::string e;
		if (b.kind == "PUBLIC KEY") {
			const std::string c = b.name.empty() ? upper(call) : b.name;
			const Peer *p = c.empty() ? nullptr : ks_.peer_exact(c);
			if (c.empty()) e = "a public key block without a Call line (give the call)";
			else if (verified && p && p->pub != b.key)
				e = "a different key is stored for " + c + " (" + fingerprint(p->pub) + ", this block: " + fingerprint(b.key) +
				    "): not replaced. If its operator really changed the key, delete the stored one (CRYPTO PEER DELETE " + c + ") and import again";
			else {
				e = ks_.add_peer(c, b.key, verified);
				if (e.empty()) r += "public key of " + c + " (" + fingerprint(b.key) + (verified ? ", VERIFIED: you compared the fingerprint); " : ", NOT verified); ");
				if (e.empty() && verified && log) log("imported " + c + "'s public key " + fingerprint(b.key) + " as VERIFIED (pre-approved: the fingerprint was compared out of band)");
			}
		} else if (b.kind == "PRIVATE KEY") {
			if (ks_.has_key() && !force) e = "this station already has a key pair (import the private key with force to replace it)";
			else { e = ks_.set_private(b.key); if (e.empty()) r += "this station's key pair (" + fingerprint(ks_.me().pub) + "); "; }
		} else {
			if (b.name.empty()) e = "a pre-shared key block without a Name line";
			else { e = ks_.set_psk(b.name, b.key); if (e.empty()) r += "pre-shared key " + b.name + " (id " + psk_id(b.key) + "); "; }
		}
		if (!e.empty()) return "ERROR: " + e + (r.empty() ? "" : " (already imported: " + r + ")");
	}
	return "imported: " + r;
}

// ---- signers ------------------------------------------------------------------------------------------------------
std::vector<KeyDesk::Signer> KeyDesk::signers() const
{
	std::vector<Signer> v;
	std::string t;
	if (!read("signers", t)) return v;
	for (const auto &l : text_lines(t)) {
		if (l.empty() || l[0] == '#') continue;
		std::vector<std::string> f;
		size_t i = 0;
		while (i < l.size()) { while (i < l.size() && l[i] == ' ') i++; size_t j = l.find(' ', i); if (j == std::string::npos) j = l.size(); if (j > i) f.push_back(l.substr(i, j - i)); i = j; }
		Signer s;
		if (f.size() >= 2 && valid_roster_name(f[0]) && unb64_32(f[1], s.pub)) { s.name = f[0]; s.since = f.size() > 2 ? std::atoll(f[2].c_str()) : 0; v.push_back(s); }
	}
	return v;
}

static std::string signers_file(const std::vector<KeyDesk::Signer> &v)
{
	std::string t = "# Signum: trusted roster signers (NAME KEY SINCE). A roster signed by one of these imports its stations VERIFIED.\n";
	for (const auto &s : v) t += s.name + " " + b64(s.pub.data(), 32) + " " + std::to_string(s.since) + "\n";
	return t;
}

std::string KeyDesk::signer_seed(Key32 &seed, Key32 &pub) const
{
	std::string t;
	if (!read("signer.key", t)) return "none";
	bool got = false;
	for (const auto &l : text_lines(t)) {
		const std::string m = trim(l);
		if (m.compare(0, 4, "Key:") == 0) got = unb64_32(trim(m.substr(4)), seed) && ed_public(seed, pub);
	}
	wipe(&t[0], t.size());
	return got ? "" : "signer.key is damaged";
}

std::string KeyDesk::signer_key(bool create, Key32 &pub)
{
	{
		Key32 seed{};
		const std::string e = signer_seed(seed, pub);
		wipe(seed.data(), 32);
		if (e != "none") return e;
	}
	if (!create) return "this station has no signer key (CRYPTO SIGNER KEYGEN makes one)";
	Key32 seed;
	if (!random_bytes(seed.data(), 32) || !ed_public(seed, pub)) return "the random number generator failed";
	const std::string blk = "-----BEGIN SIGNUM SIGNER PRIVATE KEY-----\nComment: SECRET. Anyone with this block can sign rosters in this station's name.\nKey: " +
	                        b64(seed.data(), 32) + "\n-----END SIGNUM SIGNER PRIVATE KEY-----\n";
	wipe(seed.data(), 32);
	const std::string e = write("signer.key", blk);
	if (e.empty() && log) log("a new roster signer key, fingerprint " + fp32(pub));
	return e;
}

std::string KeyDesk::trust_signer(const std::string &text, const std::string &fp, std::string &out)
{
	std::string name, err;
	Key32 pub;
	if (!parse_signer_block(text, name, pub, &err)) return err;
	if (!fp_matches(fp, fp32(pub), 8))
		return "trusting a signer pre-approves every roster it signs: confirm its fingerprint, at least its first 8 characters, as read to you by its owner "
		       "by another channel (this block's is " + fp32(pub) + ")";
	if (name.empty()) name = "signer";
	std::string nm;
	for (char c : name) nm += valid_roster_name(std::string(1, c)) ? c : '_';
	if (!valid_roster_name(nm)) nm = "signer";
	auto v = signers();
	v.erase(std::remove_if(v.begin(), v.end(), [&](const Signer &s) { return s.name == nm || s.pub == pub; }), v.end());
	v.push_back({nm, pub, (long long)std::time(nullptr)});
	const std::string e = write("signers", signers_file(v));
	if (e.empty()) {
		out = "trusted signer " + nm + " (" + fp32(pub) + "): rosters it signs now import their stations VERIFIED";
		if (log) log(out);
	}
	return e;
}

std::string KeyDesk::delete_signer(const std::string &name)
{
	auto v = signers();
	const size_t n = v.size();
	v.erase(std::remove_if(v.begin(), v.end(), [&](const Signer &s) { return s.name == name; }), v.end());
	if (v.size() == n) return "no trusted signer named " + name;
	return write("signers", signers_file(v));
}

// ---- rosters held -------------------------------------------------------------------------------------------------
std::vector<Roster> KeyDesk::rosters() const
{
	std::vector<Roster> v;
	DIR *d = ::opendir(path("rosters").c_str());
	if (!d) return v;
	std::vector<std::string> names;
	while (struct dirent *e = ::readdir(d)) {
		const std::string n = e->d_name;
		if (n.size() > 7 && n.compare(n.size() - 7, 7, ".roster") == 0) names.push_back(n);
	}
	::closedir(d);
	std::sort(names.begin(), names.end());
	for (const auto &n : names) {
		std::string t;
		if (!read("rosters/" + n, t)) continue;
		for (auto &r : parse_rosters(t)) v.push_back(r);
	}
	return v;
}

std::string KeyDesk::delete_roster(const std::string &name)
{
	if (!valid_roster_name(name)) return "not a roster name: " + name;
	const std::string le = ks_.ensure_lock();
	if (!le.empty()) return le;
	if (std::remove(path("rosters/" + name + ".roster").c_str()) != 0) return "no roster named " + name;
	return "";
}

std::string KeyDesk::import_roster(const std::string &text, bool verified, const std::string &fp, std::string &out)
{
	std::string err;
	const auto rs = parse_rosters(text, &err);
	if (rs.empty()) return err.empty() ? "no -----BEGIN SIGNUM ROSTER----- block found" : err;
	out.clear();
	for (const auto &r : rs) {
		// who vouches for it: a trusted signer (its signature checked), or the operator who compared its fingerprint
		std::string by;
		bool ok_signer = false;
		if (r.is_signed) {
			if (!r.sig_ok()) return "roster " + r.name + ": the signature does NOT verify (changed after it was signed, or damaged): nothing imported";
			for (const auto &s : signers()) if (s.pub == r.signer) { ok_signer = true; by = "signed by the trusted signer " + s.name; }
			if (!ok_signer) by = "signed by an UNTRUSTED signer " + fp32(r.signer) + " (CRYPTO SIGNER TRUST to trust it)";
		}
		const bool op_ok = verified && fp_matches(fp, r.fingerprint(), 8);
		if (verified && !op_ok)
			return "roster " + r.name + ": to import it as verified, confirm the roster's fingerprint (at least its first 8 characters) as read to you by its issuer by another channel; this roster's is " + r.fingerprint();
		if (op_ok) by = by.empty() ? "its fingerprint confirmed by you" : by + ", its fingerprint confirmed by you";
		const bool ver = ok_signer || op_ok;
		// an older serial than the one held under the same name is refused (a roster never goes back by accident)
		for (const auto &h : rosters())
			if (h.name == r.name && h.serial > r.serial)
				return "roster " + r.name + " serial " + std::to_string(r.serial) + " is older than the one held (serial " + std::to_string(h.serial) + "): not imported (CRYPTO ROSTER DELETE " + r.name + " first to go back)";
		int added = 0, same = 0, upgraded = 0, mismatch = 0;
		std::string mm;
		const std::string me = mycall ? upper(mycall()) : "";
		for (const auto &e : r.st) {
			if (ks_.has_key() && e.key == ks_.me().pub) { same++; continue; }   // our own entry
			if (!me.empty() && e.call == me) { mismatch++; mm += e.call + " (this station: the roster has another key than ours, " + fingerprint(e.key) + "); "; continue; }
			const Peer *p = ks_.peer_exact(e.call);
			if (p && p->pub != e.key) { mismatch++; mm += e.call + " (stored " + fingerprint(p->pub) + ", roster " + fingerprint(e.key) + "); "; continue; }
			const bool was = p && p->verified;
			const std::string ae = ks_.add_peer(e.call, e.key, ver);
			if (!ae.empty()) return "roster " + r.name + ": " + e.call + ": " + ae;
			if (!p) added++; else if (ver && !was) upgraded++; else same++;
		}
		const std::string we = write("rosters/" + r.name + ".roster", r.text());
		if (!we.empty()) return we;
		out += "roster " + r.name + " serial " + std::to_string(r.serial) + " (" + std::to_string(r.st.size()) + " stations, " + (r.is_signed || op_ok ? by : "unsigned") + "): " +
		       std::to_string(added) + " added, " + std::to_string(upgraded) + " now verified, " + std::to_string(same) + " already held" +
		       (ver ? ", all VERIFIED" : ", NOT verified (no trusted signer, fingerprint not confirmed)") +
		       (mismatch ? "; " + std::to_string(mismatch) + " NOT taken because another key is stored: " + mm + "compare with the operators" : std::string()) + ". ";
		if (log) log(out);
	}
	return "";
}

std::string KeyDesk::export_roster(const std::string &name_in, long long serial, bool sign, bool all, std::string &text)
{
	Roster r;
	r.name = name_in.empty() ? (mycall ? upper(mycall()) : std::string("ROSTER")) : name_in;
	if (!valid_roster_name(r.name)) return "a roster name: letters, digits, . _ - (up to 40)";
	// the serial: given, else one more than this name's last export here (roster-serials: NAME SERIAL lines) or the
	// roster of that name held here
	std::string ser;
	read("roster-serials", ser);
	std::string kept;
	r.serial = serial > 0 ? serial : 1;
	for (size_t a = 0; a < ser.size();) {
		size_t b = ser.find('\n', a);
		if (b == std::string::npos) b = ser.size();
		const std::string ln = ser.substr(a, b - a);
		a = b + 1;
		const size_t sp = ln.find(' ');
		if (sp == std::string::npos) continue;
		if (ln.substr(0, sp) == r.name) { if (serial <= 0) r.serial = std::max(r.serial, std::atoll(ln.c_str() + sp + 1) + 1); }
		else kept += ln + "\n";
	}
	if (serial <= 0) for (const auto &h : rosters()) if (h.name == r.name) r.serial = std::max(r.serial, h.serial + 1);
	r.issued = date_of((long long)std::time(nullptr));
	const std::string me = mycall ? upper(mycall()) : "";
	if (ks_.has_key() && valid_call(me)) r.st.push_back({me, ks_.me().pub});
	for (const auto &p : ks_.peers()) if (all || p.second.verified) r.st.push_back({p.first, p.second.pub});
	if (r.st.empty()) return "nothing to export: no key pair and no verified station";
	if (sign) {
		Key32 pub, seed{};
		std::string e = signer_key(true, pub);
		if (e.empty()) e = signer_seed(seed, pub);
		if (!e.empty()) { wipe(seed.data(), 32); return e; }
		r.is_signed = true;
		r.signer = pub;
		const bool ok = ed_sign(seed, r.canonical(), r.sig);
		wipe(seed.data(), 32);
		if (!ok) return "the signature failed";
	}
	text = r.text();
	const std::string we = write("roster-serials", kept + r.name + " " + std::to_string(r.serial) + "\n");
	if (!we.empty() && log) log("roster " + r.name + ": the serial was not recorded (" + we + "): give the next export a serial by hand");
	return "";
}

// ---- the readiness check ------------------------------------------------------------------------------------------
namespace {
struct Item { std::string id, state, what, text, todo; };
struct Row {
	std::string call, fp, psk, roster, map, would, why, state, received;
	bool verified = false;
	std::set<std::string> sources;
};
int rank(const std::string &s) { return s == "red" ? 2 : s == "amber" ? 1 : 0; }
std::string mode_str(mode_t m) { char b[8]; std::snprintf(b, sizeof b, "%03o", unsigned(m & 0777)); return b; }
}

static void readiness(const KeyStore &ks, const KeyDesk &desk, const KeyDesk::Policy &pol, std::vector<Item> &items, std::vector<Row> &rows, std::string &overall)
{
	using namespace hfsync;
	const bool air = signing::air_encryption(), cap = signing::capable(), enc = signing::can_encrypt();
	// the build
	if (air) items.push_back({"build", "green", "this build", std::string("can sign and encrypt (") + signing::tier() + " tier, " + signing::openssl_version() + ")", ""});
	else if (enc) items.push_back({"build", "green", "this build", "signum-comms: signs, and encrypts its links over the external modems (Signum's payload encryption, or the modem's own on wrol-xara: --encryption on) or checks the other Signum's key (verify). Its internet links are always encrypted", ""});
	else if (cap) items.push_back({"build", "red", "this build", "CANNOT ENCRYPT: built with signing only (./configure --enable-signing)", "install a release package (3.0.0-pre5 or later: encryption built in, off until switched on) or ./configure --enable-encryption"});
	else items.push_back({"build", "red", "this build", "CANNOT SIGN OR ENCRYPT: built with ./configure --no-encryption", "install a release package (3.0.0-pre5 or later: signing and encryption built in, off until switched on) or ./configure --enable-encryption"});
	// post-quantum
	if (signing::pqc_built() && signing::pqc_works()) items.push_back({"pqc", "green", "post-quantum", "hybrid X25519 + ML-KEM-768 available (ML-KEM keys are made fresh for every link: nothing to store or exchange)", ""});
	else if (signing::pqc_built()) items.push_back({"pqc", "red", "post-quantum", "built in, but the libcrypto this program runs with has no ML-KEM-768 (" + signing::openssl_version() + ")", "use the release package (OpenSSL 3.5 linked in) or an OpenSSL 3.5+ library"});
	else if (enc) items.push_back({"pqc", "amber", "post-quantum", "not in this build (--no-pqc): classical X25519 only", "a release package has it"});
	// the switch
	const std::string lv = pol.level;
	if (lv == "off") items.push_back({"switch", "amber", "the switch", cap ? "OFF (the default): nothing is signed or encrypted on the air; everything below is what switching on would find" : "this build has no switch", cap ? std::string("on the day: --encryption ") + (air ? "on (or signing, verify)" : "signing") + ", console CRYPTO " + (air ? "ON" : "SIGNING") + ", or the GUI's Encryption card" : ""});
	else items.push_back({"switch", "green", "the switch", signing::level_text(), ""});
	// the links over the external modems (VARA, ARDOP, KISS, AGW, SCS: docs/md/encryption.md "Over every modem")
	if (enc) {
		if (lv == "on" || lv == "verify")
			items.push_back({"extmodem", "green", "external modems", lv == "on" ? "every link over an external modem is encrypted: the modem's own encryption on wrol-xara, Signum's payload encryption on the others (both stations need it on); never in clear" : "every link over an external modem checks the other Signum's key (Signum's payload identity check); the data goes in clear", ""});
		else if (lv == "otp")
			items.push_back({"extmodem", "amber", "external modems", "no link over an external modem is made: the one-time pad runs on Signum's own HF link only", "for links over VARA, ARDOP or packet modems: --encryption on (Signum's payload encryption there)"});
	}
	if (air && !pol.acked) items.push_back({"ack", "amber", "acknowledgement", "the NOT-AMATEUR acknowledgement is not stored: switching encryption on asks for it once", "give it when you switch on (only where encryption is lawful: never on the amateur bands)"});
	else if (air) items.push_back({"ack", "green", "acknowledgement", "NOT-AMATEUR is stored: encryption switches on at once", ""});
	// own keys
	if (!ks.has_key() && ks.psks().empty()) items.push_back({"key", "red", "this station's key pair", "NONE, and no pre-shared key: every encrypted or verified link would be refused", "CRYPTO KEYGEN (GUI: Generate key pair), then give the public key to your partners before the day"});
	else if (!ks.has_key()) items.push_back({"key", "amber", "this station's key pair", "none (pre-shared keys only)", "CRYPTO KEYGEN, so partners can verify this station by its key"});
	else items.push_back({"key", "green", "this station's key pair", fingerprint(ks.me().pub), ""});
	// permissions and the lock
	struct stat sd{}, sf{};
	if (::stat(ks.dir().c_str(), &sd) != 0) items.push_back({"perms", ks.has_key() ? "red" : "amber", "key directory", ks.dir() + " does not exist yet", "it is made (mode 0700) with the first key"});
#ifdef _WIN32
	else items.push_back({"perms", "amber", "key directory", ks.dir() + ": on Windows its protection is the folder's NTFS permissions (your user profile), not checked here", "keep it in your own profile, never on a shared drive"});
	(void)sf;
#else
	else {
		std::string bad;
		if (sd.st_mode & 077) bad += ks.dir() + " is mode " + mode_str(sd.st_mode) + " (want 700); ";
		for (const char *f : {"station.key", "psk", "peers", "signer.key"}) {
			const std::string p = ks.dir() + "/" + f;
			if (::stat(p.c_str(), &sf) == 0 && (sf.st_mode & 077)) bad += std::string(f) + " is mode " + mode_str(sf.st_mode) + " (want 600); ";
		}
		if (bad.empty()) items.push_back({"perms", "green", "key directory", ks.dir() + " (0700, files 0600)", ""});
		else items.push_back({"perms", "red", "key directory", "readable by others: " + bad, "chmod 700 " + ks.dir() + " && chmod 600 " + ks.dir() + "/*"});
	}
#endif
	if (!ks.locked() && !ks.lock_error().empty()) items.push_back({"lock", "red", "key directory lock", ks.lock_error(), "give each Signum its own --key-dir"});
	// the backup
	const long long bt = desk.backup_time(), now = (long long)std::time(nullptr);
	if (!ks.has_key()) {}
	else if (bt <= 0) items.push_back({"backup", "amber", "backup of the private key", "no backup recorded", "export the private key (CRYPTO MYKEY PRIVATE, GUI Export private key...) to a USB stick or paper kept apart; after copying the key directory by hand: CRYPTO BACKUP DONE"});
	else if (now - bt > 365LL * 86400) items.push_back({"backup", "amber", "backup of the private key", "last recorded " + date_of(bt) + ", over a year ago", "check that the backup still exists and still reads"});
	else items.push_back({"backup", "green", "backup of the private key", "last recorded " + date_of(bt), ""});
	// rosters and signers
	const auto rs = desk.rosters();
	const auto sg = desk.signers();
	{
		std::string t;
		for (const auto &r : rs) {
			bool trusted = false;
			for (const auto &s : sg) trusted = trusted || (r.is_signed && s.pub == r.signer);
			t += r.name + " serial " + std::to_string(r.serial) + " (" + std::to_string(r.st.size()) + " stations, " + (trusted ? "signed by a trusted signer" : r.is_signed ? "signed by an untrusted signer" : "unsigned") + "); ";
		}
		items.push_back({"rosters", "green", "rosters", rs.empty() ? "none held (optional: a group's roster pre-approves many stations at once)" : t, ""});
	}
	// per station: the known stations, keys waiting, the rosters, the address book, the map
	std::map<std::string, Row> m;
	for (const auto &p : ks.peers()) m[p.first].sources.insert("known");
	for (const auto &p : ks.received()) m[p.first].sources.insert("received");
	for (const auto &p : ks.psks()) if (p.first != "*") m[p.first].sources.insert("psk");
	std::map<std::string, std::vector<std::pair<std::string, Key32>>> rk;   // call -> (roster, key)
	for (const auto &r : rs) for (const auto &e : r.st) { if (ks.has_key() && e.key == ks.me().pub) continue; rk[e.call].push_back({r.name, e.key}); m[e.call].sources.insert("roster " + r.name); }
	std::map<std::string, std::string> mapk;
	for (const auto &d : station_source()) {
		const std::string c = upper(d.call);
		if (!valid_call(c)) continue;
		m[c].sources.insert(d.source);
		if (!d.map_key.empty()) mapk[c] = d.map_key;
	}
	const std::string trust = pol.trust;
	for (auto &kv : m) {
		Row &w = kv.second;
		w.call = kv.first;
		const Peer *p = ks.peer(w.call);
		const Key32 *ps = ks.psk(w.call);
		const bool own_psk = ks.psks().count(upper(w.call)) || ks.psks().count(KeyStore::base_call(w.call));
		w.psk = own_psk && ps ? psk_id(*ps) : ps ? "* " + psk_id(*ps) : "";
		if (p) { w.fp = fingerprint(p->pub); w.verified = p->verified; }
		auto rc = ks.received().find(upper(w.call));
		if (rc != ks.received().end()) w.received = fingerprint(rc->second.pub);
		std::string rdiff;
		for (const auto &x : rk[w.call]) { if (!p) w.roster = "only in roster"; else if (x.second == p->pub) { if (w.roster.empty()) w.roster = "same"; } else { w.roster = "differs"; rdiff += x.first + " has " + fingerprint(x.second) + "; "; } }
		auto mk = mapk.find(w.call);
		if (mk == mapk.end()) mk = mapk.find(KeyStore::base_call(w.call));
		Key32 mkey{};
		const bool have_map = mk != mapk.end() && unb64_32(mk->second, mkey);
		if (have_map) w.map = !p ? "only on the map" : mkey == p->pub ? "same" : "differs";
		// what a link would do if encryption were switched on now (the encryption trust policy)
		std::string st = "green";
		if (!ks.has_key() && !ps) { w.would = "refused"; w.why = "this station has no key pair and no pre-shared key"; st = "red"; }
		else if (p && w.map == "differs") { w.would = "refused"; w.why = "its map entry advertises another key (" + fingerprint(mkey) + ") than the one stored: a link to the station that holds that key fails as a changed key; compare with its operator"; st = "red"; }
		else if (p && w.roster == "differs") { w.would = "work"; w.why = "the key stored here is used, but a roster disagrees (" + rdiff + "): compare with its operator"; st = "red"; }
		else if (p && p->verified) { w.would = "work"; w.why = own_psk ? "verified key and a pre-shared key" : "verified key"; }
		else if (p && trust == "verified") { w.would = "refused"; w.why = "its key is NOT verified and trust is verified-only: compare the fingerprint, then CRYPTO PEER VERIFY " + w.call; st = "red"; }
		else if (p) { w.would = "work"; w.why = "its key is stored but NOT verified: compare the fingerprint with its operator (CRYPTO PEER VERIFY " + w.call + ")"; st = "amber"; }
		else if (!w.received.empty()) { w.would = "ask"; w.why = "a key received over the air waits for you (" + w.received + "): compare it, then CRYPTO ACCEPT " + w.call + " VERIFIED"; st = "amber"; }
		else if (own_psk) { w.would = "work"; w.why = "pre-shared key " + w.psk + " (no station key stored)"; st = "amber"; }
		else if (ps && trust == "tofu") { w.would = "work"; w.why = "only the shared '*' key: it does not show which station this is; first contact stores its key unverified"; st = "amber"; }
		else if (trust == "tofu") { w.would = "work"; w.why = "first contact: its key would be stored unverified at the first link (an impostor on that link is not detected): import or verify its key before the day"; st = "amber"; }
		else { w.would = "refused"; w.why = "no key stored for it and trust is " + trust + "-only: import its key (or a roster) before the day"; st = "red"; }
		if (pol.pq && st == "green") w.why += "; post-quantum required: it must require it too";
		w.state = st;
		rows.push_back(w);
	}
	if (rows.empty()) items.push_back({"stations", ks.has_key() ? "amber" : "red", "stations", "no station known yet (no stored key, roster, address-book line or map entry)", "import your partners' keys or a roster before the day"});
	int worst = 0;
	for (const auto &i : items) worst = std::max(worst, rank(i.state));
	for (const auto &r : rows) worst = std::max(worst, rank(r.state));
	overall = worst == 2 ? "red" : worst == 1 ? "amber" : "green";
}

std::string KeyDesk::check_json() const
{
	const Policy pol = policy ? policy() : Policy{hfsync::signing::level()};
	std::vector<Item> items;
	std::vector<Row> rows;
	std::string overall;
	readiness(ks_, *this, pol, items, rows, overall);
	auto q = [](const std::string &s) { return jsonm::quote(s); };
	std::string j = "{\"overall\":" + q(overall) + ",\"level\":" + q(pol.level) + ",\"trust\":" + q(pol.trust) + ",\"items\":[";
	for (size_t i = 0; i < items.size(); i++)
		j += (i ? "," : "") + std::string("{\"id\":") + q(items[i].id) + ",\"state\":" + q(items[i].state) + ",\"what\":" + q(items[i].what) + ",\"text\":" + q(items[i].text) + ",\"todo\":" + q(items[i].todo) + "}";
	j += "],\"stations\":[";
	for (size_t i = 0; i < rows.size(); i++) {
		const Row &r = rows[i];
		std::string src;
		for (const auto &s : r.sources) src += (src.empty() ? "" : ",") + q(s);
		j += (i ? "," : "") + std::string("{\"call\":") + q(r.call) + ",\"sources\":[" + src + "],\"fingerprint\":" + q(r.fp) + ",\"verified\":" + (r.verified ? "true" : "false") +
		     ",\"received\":" + q(r.received) + ",\"psk\":" + q(r.psk) + ",\"roster\":" + q(r.roster) + ",\"map\":" + q(r.map) + ",\"would\":" + q(r.would) + ",\"why\":" + q(r.why) + ",\"state\":" + q(r.state) + "}";
	}
	return j + "]}";
}

std::string KeyDesk::check_text(bool console) const
{
	const Policy pol = policy ? policy() : Policy{hfsync::signing::level()};
	std::vector<Item> items;
	std::vector<Row> rows;
	std::string overall;
	readiness(ks_, *this, pol, items, rows, overall);
	auto up = [](std::string s) { for (auto &c : s) c = char(std::toupper(uint8_t(c))); return s; };
	auto ln = [console](const std::string &t) { return console ? "*** CRYPTO: " + t + "\r\n" : t + "\n"; };
	std::string o = ln("readiness: " + up(overall) + " (if encryption were switched on now, trust " + pol.trust + ")");
	for (const auto &i : items) o += ln(up(i.state) + "  " + i.what + ": " + i.text + (i.todo.empty() ? "" : " -> " + i.todo));
	for (const auto &r : rows)
		o += ln(up(r.state) + "  " + r.call + ": a link would " + (r.would == "ask" ? "ASK" : r.would == "refused" ? "be REFUSED" : "work") + ": " + r.why +
		        (r.fp.empty() ? "" : " [key " + r.fp + (r.verified ? ", verified" : ", not verified") + "]"));
	return o;
}

// ---- JSON for the status ------------------------------------------------------------------------------------------
std::string KeyDesk::keys_json() const
{
	auto q = [](const std::string &s) { return jsonm::quote(s); };
	std::string j = ",\"key_dir\":" + q(ks_.dir()) + ",\"key_dir_locked\":" + (ks_.locked() ? "true" : "false") + ",\"key_dir_error\":" + q(ks_.locked() ? "" : ks_.lock_error()) +
	                ",\"have_key\":" + (ks_.has_key() ? "true" : "false") + ",\"fingerprint\":" + q(ks_.has_key() ? fingerprint(ks_.me().pub) : "") +
	                ",\"public_block\":" + q(ks_.has_key() ? ks_.public_block(mycall ? mycall() : "") : "");
	j += ",\"peers\":[";
	bool first = true;
	for (auto &p : ks_.peers()) { j += (first ? "" : ",") + std::string("{\"call\":") + q(p.first) + ",\"fingerprint\":" + q(fingerprint(p.second.pub)) + ",\"verified\":" + (p.second.verified ? "true" : "false") + ",\"since\":" + std::to_string(p.second.since) + "}"; first = false; }
	j += "],\"received\":[";
	first = true;
	for (auto &p : ks_.received()) { j += (first ? "" : ",") + std::string("{\"call\":") + q(p.first) + ",\"fingerprint\":" + q(fingerprint(p.second.pub)) + ",\"when\":" + std::to_string(p.second.since) + "}"; first = false; }
	j += "],\"psks\":[";
	first = true;
	for (auto &p : ks_.psks()) { j += (first ? "" : ",") + std::string("{\"name\":") + q(p.first) + ",\"id\":" + q(psk_id(p.second)) + "}"; first = false; }
	return j + "]";
}

std::string KeyDesk::extra_json() const
{
	auto q = [](const std::string &s) { return jsonm::quote(s); };
	std::string j = ",\"rosters\":[";
	const auto sg = signers();
	bool first = true;
	for (const auto &r : rosters()) {
		std::string by;
		for (const auto &s : sg) if (r.is_signed && s.pub == r.signer) by = s.name;
		j += (first ? "" : ",") + std::string("{\"name\":") + q(r.name) + ",\"serial\":" + std::to_string(r.serial) + ",\"issued\":" + q(r.issued) + ",\"stations\":" + std::to_string(r.st.size()) +
		     ",\"signed\":" + (r.is_signed ? "true" : "false") + ",\"signer\":" + q(r.is_signed ? fp32(r.signer) : "") + ",\"trusted_by\":" + q(by) + ",\"fingerprint\":" + q(r.fingerprint()) + "}";
		first = false;
	}
	j += "],\"signers\":[";
	first = true;
	for (const auto &s : sg) { j += (first ? "" : ",") + std::string("{\"name\":") + q(s.name) + ",\"fingerprint\":" + q(fp32(s.pub)) + ",\"since\":" + std::to_string(s.since) + "}"; first = false; }
	Key32 sp{}, seed{};
	const bool have_signer = signer_seed(seed, sp).empty();
	wipe(seed.data(), 32);
	j += "],\"signer_key\":" + q(have_signer ? fp32(sp) : "") + ",\"backup\":" + std::to_string(backup_time());
	return j;
}

// ---- the console --------------------------------------------------------------------------------------------------
static std::vector<std::string> split_words(const std::string &arg)
{
	std::vector<std::string> w;
	size_t i = 0;
	while (i < arg.size()) {
		while (i < arg.size() && arg[i] == ' ') i++;
		size_t j = arg.find(' ', i);
		if (j == std::string::npos) j = arg.size();
		if (j > i) w.push_back(arg.substr(i, j - i));
		i = j;
	}
	return w;
}

// The text of a file named at the end of a command, with the trailing keywords taken off: "FILE path [VERIFIED [FP]] [FORCE]"
static bool file_arg(const std::string &arg, size_t from_word, std::string &text, bool &verified, std::string &fp, bool &force, std::string &err)
{
	auto w = split_words(arg);
	if (w.size() <= from_word) { err = "give a file"; return false; }
	size_t end = w.size();
	verified = force = false;
	fp.clear();
	// PATH [VERIFIED [FP ...]] [FORCE]: a fingerprint is typed as shown, in groups ("1A2B 3C4D"), so every word after
	// VERIFIED but FORCE is the fingerprint
	while (end > from_word + 1 && upper(w[end - 1]) == "FORCE") { force = true; end--; }
	for (size_t k = end; k-- > from_word + 1;)
		if (upper(w[k]) == "VERIFIED") {
			verified = true;
			for (size_t j = k + 1; j < end; j++) { if (upper(w[j]) == "FORCE") force = true; else fp += w[j]; }
			end = k;
			break;
		}
	// the path: the words from from_word to end, as typed (it may hold spaces)
	size_t at = 0;
	for (size_t k = 0; k < from_word; k++) at = arg.find(w[k], at) + w[k].size();
	at = arg.find(w[from_word], at);
	size_t stop = at;
	for (size_t k = from_word; k < end; k++) stop = arg.find(w[k], stop) + w[k].size();
	const std::string p = arg.substr(at, stop - at);
	FILE *f = std::fopen(p.c_str(), "rb");
	if (!f) { err = "cannot read " + p; return false; }
	char b[4096];
	size_t n;
	text.clear();
	while ((n = std::fread(b, 1, sizeof b, f)) > 0 && text.size() < (4u << 20)) text.append(b, n);
	std::fclose(f);
	return true;
}

bool KeyDesk::command(const std::string &arg_in, std::string &out)
{
	std::string arg = arg_in;
	while (!arg.empty() && arg.back() == ' ') arg.pop_back();
	const auto w = split_words(arg);
	if (w.empty()) return false;
	const std::string s0 = upper(w[0]), s1 = w.size() > 1 ? upper(w[1]) : "";
	auto ok = [](const std::string &t) { return "*** CRYPTO: " + t + "\r\n"; };
	auto err = [](const std::string &t) { return "*** ERROR: CRYPTO: " + t + "\r\n"; };
	auto crlf = [](const std::string &t) { std::string o; for (char c : t) { if (c == '\n') o += "\r\n"; else o += c; } return o; };
	if (s0 == "CHECK") { out = check_text(); return true; }
	if (s0 == "BACKUP") {
		if (s1 != "DONE") { const long long t = backup_time(); out = ok(t > 0 ? "last backup recorded " + date_of(t) + " (CRYPTO BACKUP DONE records one now)" : "no backup recorded (CRYPTO MYKEY PRIVATE exports the private key; CRYPTO BACKUP DONE after copying the key directory by hand)"); return true; }
		note_backup();
		out = ok("backup recorded " + date_of((long long)std::time(nullptr)));
		return true;
	}
	if (s0 == "IMPORT") {
		if (s1 != "FILE" || w.size() < 3) { out = err("IMPORT FILE PATH [VERIFIED [FP]] [FORCE] (VERIFIED: you compared the fingerprints with the operators by another channel)"); return true; }
		std::string t, fp, e;
		bool ver = false, force = false;
		if (!file_arg(arg, 2, t, ver, fp, force, e)) { out = err(e); return true; }
		const std::string r = import_text(t, "", force, ver, fp);
		wipe(&t[0], t.size());
		out = r.compare(0, 5, "ERROR") == 0 ? err(r.substr(7)) : ok(r);
		return true;
	}
	if (s0 == "SIGNER") {
		if (s1 == "KEYGEN" || s1 == "SHOW" || s1.empty()) {
			Key32 pub;
			const std::string e = signer_key(s1 == "KEYGEN", pub);
			out = e.empty() ? ok("this station's roster signer key, fingerprint " + fp32(pub)) + crlf(signer_block(mycall ? upper(mycall()) : "", pub)) : err(e);
			return true;
		}
		if (s1 == "LIST") {
			std::string t;
			for (const auto &s : signers()) t += ok("trusted signer " + s.name + "  " + fp32(s.pub) + "  since " + date_of(s.since));
			out = t.empty() ? ok("no trusted signers") : t;
			return true;
		}
		if (s1 == "TRUST") {
			// SIGNER TRUST FILE PATH FP: the fingerprint is required (trusting a signer approves everything it signs)
			if (w.size() < 5 || upper(w[2]) != "FILE") { out = err("SIGNER TRUST FILE PATH FP (FP: the signer's fingerprint as its owner read it to you, at least 8 characters)"); return true; }
			const std::string fpw = w.back();
			std::string t, fp, e;
			bool ver = false, force = false;
			if (!file_arg(arg.substr(0, arg.rfind(fpw)), 3, t, ver, fp, force, e)) { out = err(e); return true; }
			std::string r;
			e = trust_signer(t, fpw, r);
			out = e.empty() ? ok(r) : err(e);
			return true;
		}
		if (s1 == "DELETE" && w.size() > 2) { const std::string e = delete_signer(w[2]); out = e.empty() ? ok("signer " + w[2] + " no longer trusted") : err(e); return true; }
		out = err("SIGNER [SHOW] | KEYGEN | LIST | TRUST FILE PATH FP | DELETE NAME");
		return true;
	}
	if (s0 == "ROSTER") {
		if (s1 == "IMPORT") {
			if (w.size() < 4 || upper(w[2]) != "FILE") { out = err("ROSTER IMPORT FILE PATH [VERIFIED FP] (FP: the roster's fingerprint as its issuer read it to you)"); return true; }
			std::string t, fp, e, r;
			bool ver = false, force = false;
			if (!file_arg(arg, 3, t, ver, fp, force, e)) { out = err(e); return true; }
			e = import_roster(t, ver, fp, r);
			out = e.empty() ? ok(r) : err(e);
			return true;
		}
		if (s1 == "EXPORT") {
			// ROSTER EXPORT [NAME] [SIGN] [ALL]
			std::string name;
			bool sign = false, all = false;
			for (size_t k = 2; k < w.size(); k++) { const std::string u = upper(w[k]); if (u == "SIGN") sign = true; else if (u == "ALL") all = true; else name = w[k]; }
			std::string t;
			const std::string e = export_roster(name, 0, sign, all, t);
			out = e.empty() ? ok(std::string("this station and its ") + (all ? "known" : "verified") + " stations as a roster" + (sign ? " (signed)" : "") + "; print it, mail it, carry it:") + crlf(t) : err(e);
			return true;
		}
		if (s1 == "LIST" || s1.empty()) {
			std::string t;
			const auto sg = signers();
			for (const auto &r : rosters()) {
				std::string by;
				for (const auto &s : sg) if (r.is_signed && s.pub == r.signer) by = s.name;
				t += ok("roster " + r.name + " serial " + std::to_string(r.serial) + ", issued " + r.issued + ", " + std::to_string(r.st.size()) + " stations, " +
				        (!by.empty() ? "signed by trusted " + by : r.is_signed ? "signed by untrusted " + fp32(r.signer) : std::string("unsigned")) + ", fingerprint " + r.fingerprint());
			}
			out = t.empty() ? ok("no rosters held") : t;
			return true;
		}
		if (s1 == "SHOW" && w.size() > 2) {
			for (const auto &r : rosters()) if (r.name == w[2]) { out = crlf(r.text()); return true; }
			out = err("no roster named " + w[2]);
			return true;
		}
		if (s1 == "DELETE" && w.size() > 2) { const std::string e = delete_roster(w[2]); out = e.empty() ? ok("roster " + w[2] + " deleted (the keys it brought stay under Known stations)") : err(e); return true; }
		out = err("ROSTER [LIST] | IMPORT FILE PATH [VERIFIED FP] | EXPORT [NAME] [SIGN] [ALL] | SHOW NAME | DELETE NAME");
		return true;
	}
	return false;
}

// ---- the API ------------------------------------------------------------------------------------------------------
bool KeyDesk::request(const jsonm::Value &v, bool basic, std::string &reply)
{
	const std::string op = v.str("op");
	auto q = [](const std::string &s) { return jsonm::quote(s); };
	auto done = [&](const std::string &e, const std::string &good, const std::string &extra = "") {
		reply = "\"ok\":" + std::string(e.empty() ? "true" : "false") + ",\"text\":" + q(e.empty() ? good : e) + extra;
		return true;
	};
	auto flag = [&](const char *k) { const jsonm::Value *x = v.get(k); return x && x->kind == jsonm::Value::BOOL && x->b; };
	const std::string call = upper(v.str("call")), name = upper(v.str("name"));
	if (op == "check") return done("", "", ",\"check\":" + check_json());
	if (op == "backup_done") { note_backup(); return done("", "backup recorded"); }
	if (op == "import") {
		const std::string r = import_text(v.str("text"), call, flag("force"), flag("verified"), v.str("fingerprint"));
		return r.compare(0, 5, "ERROR") == 0 ? done(r.substr(7), "") : done("", r);
	}
	if (op == "roster_import") { std::string r; const std::string e = import_roster(v.str("text"), flag("verified"), v.str("fingerprint"), r); return done(e, r); }
	if (op == "roster_export") {
		std::string t;
		const std::string e = export_roster(v.str("name"), (long long)v.num("serial", 0), flag("sign"), flag("all"), t);
		return done(e, "roster made", e.empty() ? ",\"roster\":" + q(t) : "");
	}
	if (op == "roster_show") { for (const auto &r : rosters()) if (r.name == v.str("name")) return done("", "", ",\"roster\":" + q(r.text())); return done("no roster named " + v.str("name"), ""); }
	if (op == "roster_delete") return done(delete_roster(v.str("name")), "roster deleted");
	if (op == "signer_keygen" || op == "signer_show") {
		Key32 pub;
		const std::string e = signer_key(op == "signer_keygen", pub);
		return done(e, "signer key " + (e.empty() ? fp32(pub) : ""), e.empty() ? ",\"fingerprint\":" + q(fp32(pub)) + ",\"block\":" + q(signer_block(mycall ? upper(mycall()) : "", pub)) : "");
	}
	if (op == "signer_trust") { std::string r; const std::string e = trust_signer(v.str("text"), v.str("fingerprint"), r); return done(e, r); }
	if (op == "signer_delete") return done(delete_signer(v.str("name")), "signer no longer trusted");
	if (!basic) return false;
	// the key store's own ops, for a core without the modem's encryption control (signum-comms)
	if (op == "keygen") { const std::string e = ks_.generate(flag("force")); return done(e, "new key pair", e.empty() ? ",\"fingerprint\":" + q(fingerprint(ks_.me().pub)) : ""); }
	if (op == "export") {
		const std::string what = v.str("what", "public");
		if (what == "public") return ks_.has_key() ? done("", "", ",\"block\":" + q(ks_.public_block(mycall ? mycall() : ""))) : done("no key pair", "");
		if (what == "private") { if (!ks_.has_key()) return done("no key pair", ""); note_backup(); return done("", "", ",\"block\":" + q(ks_.private_block())); }
		if (what == "peer") { const Peer *p = ks_.peer(call); return p ? done("", "", ",\"block\":" + q(make_block({"PUBLIC KEY", call, p->pub}))) : done("no known key for " + call, ""); }
		if (what == "psk") { for (auto &p : ks_.psks()) if (p.first == name) return done("", "", ",\"block\":" + q(make_block({"PRE-SHARED KEY", name, p.second}))); return done("no pre-shared key named " + name, ""); }
		return done("what: public, private, peer or psk", "");
	}
	if (op == "peer_add") { Key32 k; if (!unb64_32(v.str("key"), k)) return done("key: 44 base64 characters", ""); return done(ks_.add_peer(call, k, flag("verified")), call + " added"); }
	if (op == "peer_verify") {
		const Peer *p = ks_.peer(call);
		const bool want = !v.has("verified") || flag("verified");
		if (p && want && !v.str("fingerprint").empty() && !fp_matches(v.str("fingerprint"), fingerprint(p->pub), 4)) return done("the key stored for " + call + " (" + fingerprint(p->pub) + ") is not the key you are verifying: nothing was marked verified", "");
		const Key32 k = p ? p->pub : Key32{};
		return done(ks_.verify_peer(call, want, p ? &k : nullptr), call + (want ? " verified" : " not verified"));
	}
	if (op == "peer_delete") return done(ks_.delete_peer(call), call + " deleted");
	if (op == "received_accept") return done(ks_.accept_received(call, flag("verified")), call + " accepted");
	if (op == "received_reject") return done(ks_.reject_received(call), call + " dropped");
	if (op == "psk_gen" || op == "psk_set" || op == "psk_phrase") {
		Key32 k;
		if (op == "psk_gen" && !random_bytes(k.data(), 32)) return done("the random generator failed", "");
		if (op == "psk_set" && !unb64_32(v.str("key"), k)) return done("key: 44 base64 characters", "");
		if (op == "psk_phrase") { const std::string p = v.str("phrase"); if (p.size() < 20) return done("a passphrase of at least 20 characters", ""); if (!psk_from_phrase(p, k)) return done("the key derivation failed", ""); }
		const std::string e = ks_.set_psk(name, k);
		return done(e, "pre-shared key " + name, e.empty() ? ",\"psk_id\":" + q(psk_id(k)) : "");
	}
	if (op == "psk_delete") return done(ks_.delete_psk(name), name + " deleted");
	return false;
}

}  // namespace signum::crypto
