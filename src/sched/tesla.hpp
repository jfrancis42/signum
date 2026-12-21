// tesla.hpp: signed soundings (docs/md/sounding.md "Signed soundings"): TESLA-style delayed key disclosure. Each
// station has a one-way chain of keys, one per 15-minute UTC interval; a sounding carries an 8-byte tag made with
// the key of its interval, and that key is published (in the clear, through sync) only after the interval and a
// margin are over, when it can no longer be used to forge. A receiver holds the sounding as "pending" until the key
// arrives, checks it against the chain's anchor (hashing it down), then checks the tag. Nothing is negotiated on
// the air; keys rotate by themselves (a new chain every 7 days, each 8 days long), and each new chain's anchor is
// authenticated by the chain before it, so after the first anchor is trusted every later one is too.
//
// Primitives: SHA-256 (src/sync/sha256.hpp) and HMAC-SHA256 (RFC 2104) built on it. No new primitive. Nothing
// here encrypts; the tag hides nothing of the frame's meaning (amateur use, 97.113(a)(4): my reading).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../sync/sha256.hpp"
#include "../util/json_mini.hpp"
#include "schedule.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace signum {
namespace tesla {

using Key = std::array<uint8_t, 32>;
constexpr int64_t kInterval = 900;          // s: one key per 15 minutes (UTC, aligned)
constexpr int kChainLen = 768;              // 8 days of intervals
constexpr int64_t kRotate = 7 * 86400;      // a new chain every 7 days: a day of overlap
constexpr int64_t kDisclose = 900;          // a key is published this long after its interval ends
constexpr int kTagBytes = 8;
constexpr const char *kFormat = "signum-keys";
constexpr int kVersion = 1;

inline Key from_hex(const std::string &h, bool &ok)
{
	Key k{};
	ok = h.size() == 64;
	for (size_t i = 0; ok && i < 32; i++) {
		auto v = [&](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
		const int a = v(h[2 * i]), b = v(h[2 * i + 1]);
		if (a < 0 || b < 0) ok = false; else k[i] = uint8_t(a * 16 + b);
	}
	return k;
}
inline std::string hex(const uint8_t *p, size_t n) { static const char *d = "0123456789abcdef"; std::string s; for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; } return s; }
inline std::string hex(const Key &k) { return hex(k.data(), k.size()); }
inline Key sha(const std::string &a, const uint8_t *p, size_t n)
{
	hfsync::Sha256 s;
	s.update(a);
	s.update(p, n);
	bool ok;
	return from_hex(s.hex(), ok);
}
// HMAC-SHA256 (RFC 2104), 32-byte key
inline Key hmac(const Key &k, const uint8_t *m, size_t n)
{
	uint8_t ip[64], op[64];
	for (int i = 0; i < 64; i++) { const uint8_t b = i < 32 ? k[size_t(i)] : 0; ip[i] = b ^ 0x36; op[i] = b ^ 0x5c; }
	hfsync::Sha256 a;
	a.update(ip, 64); a.update(m, n);
	bool ok;
	const Key in = from_hex(a.hex(), ok);
	hfsync::Sha256 b;
	b.update(op, 64); b.update(in.data(), in.size());
	return from_hex(b.hex(), ok);
}
inline Key down(const Key &k) { return sha("signum-tesla-chain-v1", k.data(), k.size()); }   // K(i-1) = H(K(i))
inline Key mac_key(const Key &k) { return sha("signum-tesla-mac-v1", k.data(), k.size()); }   // the tag's key from K(i)

// The tag: HMAC(K'(i), the bytes it covers), first 8 bytes.
inline std::string tag(const Key &ki, const std::string &covered)
{
	const Key t = hmac(mac_key(ki), reinterpret_cast<const uint8_t *>(covered.data()), covered.size());
	return std::string(reinterpret_cast<const char *>(t.data()), kTagBytes);
}

// What a signed SOUND's tag covers (frame version 3, docs/md/sounding.md): the version-1 characters and the key id.
inline std::string sig_covered(const std::string &base, uint8_t key_id) { return "signum-sound-v3|" + base + char(key_id); }

// One chain's public part: its id (the key id byte in the frame), first interval's start, and anchor K(0), which
// commits to every key: K(i) is good iff H^i(K(i)) == K(0).
struct Chain {
	int id = 0;
	int64_t start = 0;                  // unix s, a multiple of kInterval; interval i = [start + i*900, +900)
	Key anchor{};
	int index(int64_t t) const { return t < start ? -1 : int((t - start) / kInterval); }
	bool covers(int64_t t) const { const int i = index(t); return i >= 1 && i < kChainLen; }   // interval 0 is the anchor's
	int64_t disclosed_at(int i) const { return start + int64_t(i + 1) * kInterval + kDisclose; }
	// a candidate K(i): good if it hashes down to the anchor in i steps
	bool check(int i, const Key &k) const
	{
		if (i < 0 || i >= kChainLen) return false;
		Key x = k;
		for (int j = 0; j < i; j++) x = down(x);
		return x == anchor;
	}
};

// Our own chain: the seed K(N-1) is secret (kept 0600 in the state directory); every other key is derived.
struct OwnChain {
	Chain pub;
	Key seed{};                         // K(kChainLen - 1)
	Key key(int i) const { Key k = seed; for (int j = kChainLen - 1; j > i; j--) k = down(k); return k; }
	static OwnChain make(int id, int64_t start, const Key &random_seed)
	{
		OwnChain c;
		c.seed = random_seed;
		c.pub.id = id & 255;
		c.pub.start = start / kInterval * kInterval;
		c.pub.anchor = c.key(0);
		return c;
	}
};

// What a receiver holds of a station: its chains (by id) and the newest key disclosed in each.
struct Peer {
	std::string call;
	std::map<int, Chain> chains;
	std::map<int, std::pair<int, Key>> disclosed;   // chain id -> (i, K(i))
	bool trusted_first = false;                     // the first anchor came by trust on first use
	// a key for interval i of chain id, if the disclosed one reaches it
	bool key_for(int id, int i, Key &k) const
	{
		auto d = disclosed.find(id);
		if (d == disclosed.end() || d->second.first < i) return false;
		k = d->second.second;
		for (int j = d->second.first; j > i; j--) k = down(k);
		return true;
	}
	// a disclosed key: kept if it checks against the chain and is newer than the one held
	bool disclose(int id, int i, const Key &k)
	{
		auto c = chains.find(id);
		if (c == chains.end() || !c->second.check(i, k)) return false;
		auto d = disclosed.find(id);
		if (d == disclosed.end() || d->second.first < i) disclosed[id] = {i, k};
		return true;
	}
};

// A sounding's verdict.
enum class Verdict { UNSIGNED, VERIFIED, PENDING, FAILED, LATE, UNKNOWN };
inline const char *verdict_name(Verdict v)
{
	switch (v) {
	case Verdict::UNSIGNED: return "unsigned";
	case Verdict::VERIFIED: return "verified";
	case Verdict::PENDING: return "pending";
	case Verdict::FAILED: return "failed";
	case Verdict::LATE: return "late";
	default: return "unknown";
	}
}

// The interval a sounding belongs to: its HHMM (the frame's UTC start) on the day that puts it nearest the time it
// was received (a sounding is never from the future, and never more than 12 h old).
inline int64_t sounding_time(int hh, int mm, int64_t received)
{
	const int64_t day = sched::floor_div(received, sched::kDay) * sched::kDay;
	int64_t t = day + hh * 3600 + mm * 60;
	if (t > received + 120) t -= sched::kDay;      // a sounding started yesterday, heard after midnight
	return t;
}

// Check a signed sounding: `covered` the bytes the tag covers, received at `rx` (our clock). With the key not yet
// disclosed: PENDING (check again when it comes); received after the key could be known: LATE (a forgery could
// use it).
inline Verdict verify(const Peer *peer, int id, int64_t t_sound, int64_t rx, const std::string &covered, const std::string &tg)
{
	if (!peer) return Verdict::UNKNOWN;
	auto c = peer->chains.find(id);
	if (c == peer->chains.end()) return Verdict::UNKNOWN;
	const Chain &ch = c->second;
	const int i = ch.index(t_sound);
	if (!ch.covers(t_sound)) return Verdict::FAILED;
	if (rx >= ch.disclosed_at(i)) return Verdict::LATE;   // the key may be public already: a tag proves nothing
	if (rx < t_sound - 300) return Verdict::FAILED;        // claims to be from more than 5 min in our future
	Key k;
	if (!peer->key_for(id, i, k)) return Verdict::PENDING;
	return tag(k, covered) == tg ? Verdict::VERIFIED : Verdict::FAILED;
}

// ---- the key file (`.signum/keys/<CALL>.json` in each peer's sync folder; public) ----
// {"format":"signum-keys","version":1,"call":..,"updated":..,"chains":[{"id","start","anchor"}],
//  "disclosed":[{"id","i","key"}],"links":[{"id","prev","i","tag"}]}
// links: a chain's anchor authenticated by the chain before it: tag = TESLA tag under K_prev(i) over
// "signum-chain-link-v1|<call>|<id>|<start>|<anchor hex>"; a receiver that had the file before K_prev(i) could be
// disclosed accepts the chain once K_prev(i) is.
inline std::string link_text(const std::string &call, const Chain &c)
{
	return "signum-chain-link-v1|" + call + "|" + std::to_string(c.id) + "|" + std::to_string((long long)c.start) + "|" + hex(c.anchor);
}
struct Link { int id = 0, prev = 0, i = 0; std::string tag; };   // tag: 8 bytes

struct KeyFile {
	std::string call;
	int64_t updated = 0;
	std::vector<Chain> chains;
	std::vector<std::tuple<int, int, Key>> disclosed;
	std::vector<Link> links;
	std::string json() const
	{
		std::string j = std::string("{\"format\":\"") + kFormat + "\",\"version\":" + std::to_string(kVersion) + ",\"call\":" + jsonm::quote(call) +
		                ",\"updated\":" + std::to_string((long long)updated) + ",\"chains\":[";
		for (size_t n = 0; n < chains.size(); n++)
			j += std::string(n ? "," : "") + "{\"id\":" + std::to_string(chains[n].id) + ",\"start\":" + std::to_string((long long)chains[n].start) + ",\"anchor\":\"" + hex(chains[n].anchor) + "\"}";
		j += "],\"disclosed\":[";
		for (size_t n = 0; n < disclosed.size(); n++)
			j += std::string(n ? "," : "") + "{\"id\":" + std::to_string(std::get<0>(disclosed[n])) + ",\"i\":" + std::to_string(std::get<1>(disclosed[n])) + ",\"key\":\"" + hex(std::get<2>(disclosed[n])) + "\"}";
		j += "],\"links\":[";
		for (size_t n = 0; n < links.size(); n++)
			j += std::string(n ? "," : "") + "{\"id\":" + std::to_string(links[n].id) + ",\"prev\":" + std::to_string(links[n].prev) + ",\"i\":" + std::to_string(links[n].i) +
			     ",\"tag\":\"" + hex(reinterpret_cast<const uint8_t *>(links[n].tag.data()), links[n].tag.size()) + "\"}";
		return j + "]}\n";
	}
	static bool parse(const std::string &text, KeyFile &out, std::string &why)
	{
		jsonm::Value v;
		if (text.size() > 256 * 1024 || !jsonm::parse(text, v) || v.kind != jsonm::Value::OBJ) { why = "not a JSON object"; return false; }
		if (v.str("format") != kFormat || v.num("version", -1) != kVersion) { why = "not a signum-keys version 1 file"; return false; }
		KeyFile f;
		f.call = sched::upper(v.str("call"));
		if (!sched::call_ok(f.call)) { why = "call: not a call sign"; return false; }
		f.updated = int64_t(v.num("updated"));
		bool ok;
		if (const jsonm::Value *a = v.get("chains")) if (a->kind == jsonm::Value::ARR)
			for (const auto &x : a->a) {
				Chain c; c.id = int(x.num("id")) & 255; c.start = int64_t(x.num("start")); c.anchor = from_hex(x.str("anchor"), ok);
				if (ok && c.start % kInterval == 0) f.chains.push_back(c);
			}
		if (const jsonm::Value *a = v.get("disclosed")) if (a->kind == jsonm::Value::ARR)
			for (const auto &x : a->a) { const Key k = from_hex(x.str("key"), ok); if (ok) f.disclosed.emplace_back(int(x.num("id")) & 255, int(x.num("i")), k); }
		if (const jsonm::Value *a = v.get("links")) if (a->kind == jsonm::Value::ARR)
			for (const auto &x : a->a) {
				const std::string th = x.str("tag");
				if (th.size() != 2 * kTagBytes) continue;
				std::string t;
				for (size_t i = 0; i < th.size(); i += 2) t += char(std::strtol(th.substr(i, 2).c_str(), nullptr, 16));
				f.links.push_back(Link{int(x.num("id")) & 255, int(x.num("prev")) & 255, int(x.num("i")), t});
			}
		out = std::move(f);
		return true;
	}
};

// A receiver's store: one Peer per station, fed with key files as they come (received at `rx`, our clock).
// Pending chain links wait for their key. Returns lines for the log.
struct Store {
	std::map<std::string, Peer> peers;
	std::vector<std::pair<std::string, std::pair<Link, std::pair<Chain, int64_t>>>> pending_links;   // call, link, chain, when the file came
	bool tofu = true;                   // accept a station's first chain unauthenticated (trust on first use)

	std::vector<std::string> feed(const KeyFile &f, int64_t rx)
	{
		std::vector<std::string> log;
		Peer &p = peers[f.call];
		p.call = f.call;
		for (const Chain &c : f.chains) {
			auto have = p.chains.find(c.id);
			if (have != p.chains.end()) {
				if (have->second.anchor != c.anchor || have->second.start != c.start) log.push_back(f.call + ": chain " + std::to_string(c.id) + " differs from the one held: ignored");
				continue;
			}
			if (p.chains.empty() && tofu) { p.chains[c.id] = c; p.trusted_first = true; log.push_back(f.call + ": first chain " + std::to_string(c.id) + " taken on first use"); continue; }
			// a new chain: only through a link from a chain we hold
			bool linked = false;
			for (const Link &l : f.links)
				if (l.id == c.id && p.chains.count(l.prev)) {
					const Chain &prev = p.chains[l.prev];
					if (rx >= prev.disclosed_at(l.i)) { log.push_back(f.call + ": chain " + std::to_string(c.id) + "'s link came too late to prove anything"); continue; }
					pending_links.push_back({f.call, {l, {c, rx}}});
					linked = true;
				}
			if (!linked) log.push_back(f.call + ": chain " + std::to_string(c.id) + " not linked to a chain held: not taken");
		}
		for (const auto &d : f.disclosed)
			if (!p.disclose(std::get<0>(d), std::get<1>(d), std::get<2>(d)) && p.chains.count(std::get<0>(d)))
				log.push_back(f.call + ": a disclosed key does not match chain " + std::to_string(std::get<0>(d)));
		// links whose key is now known
		for (size_t n = 0; n < pending_links.size();) {
			auto &pl = pending_links[n];
			Peer &q = peers[pl.first];
			const Link &l = pl.second.first;
			Key k;
			if (!q.key_for(l.prev, l.i, k)) { n++; continue; }
			const Chain &c = pl.second.second.first;
			if (tag(k, link_text(pl.first, c)) == l.tag) { q.chains[c.id] = c; log.push_back(pl.first + ": chain " + std::to_string(c.id) + " taken (linked from chain " + std::to_string(l.prev) + ")"); }
			else log.push_back(pl.first + ": chain " + std::to_string(c.id) + "'s link does not verify: not taken");
			pending_links.erase(pending_links.begin() + long(n));
		}
		return log;
	}
	const Peer *peer(const std::string &call) const { auto it = peers.find(call); return it == peers.end() ? nullptr : &it->second; }
};

// Our side: the chains to publish at time `now` (the current and, a day before it starts, the next), the keys
// disclosed by now, and the link from each chain to the next. `make_seed` gives fresh random seeds.
struct Signer {
	std::string call;
	std::vector<OwnChain> own;          // oldest first
	// keep chains for now: make the next when the current has less than 2 days left; drop ones fully disclosed
	template <class Seed> bool rotate(int64_t now, Seed make_seed)
	{
		bool changed = false;
		const int64_t al = now / kInterval * kInterval;
		if (own.empty() || own.back().pub.start + kRotate - 86400 <= now) {
			const int64_t st = own.empty() ? al - kInterval : own.back().pub.start + kRotate;   // the first: now is interval 1 (0 is the anchor's)
			own.push_back(OwnChain::make(own.empty() ? 1 : (own.back().pub.id + 1) % 256, st, make_seed()));
			changed = true;
		}
		while (own.size() > 1 && own.front().pub.start + int64_t(kChainLen) * kInterval + kDisclose + 86400 < now) { own.erase(own.begin()); changed = true; }
		return changed;
	}
	// the chain to sign with at t (the newest one covering it)
	const OwnChain *at(int64_t t) const { for (auto it = own.rbegin(); it != own.rend(); ++it) if (it->pub.covers(t)) return &*it; return nullptr; }
	KeyFile file(int64_t now) const
	{
		KeyFile f;
		f.call = call;
		f.updated = now;
		for (size_t n = 0; n < own.size(); n++) {
			const OwnChain &c = own[n];
			f.chains.push_back(c.pub);
			// the newest key whose disclosure time has passed
			int last = -1;
			for (int i = kChainLen - 1; i >= 0 && last < 0; i--) if (c.pub.disclosed_at(i) <= now) last = i;
			if (last >= 0) f.disclosed.emplace_back(c.pub.id, last, c.key(last));
			if (n + 1 < own.size()) {
				// the next chain's link: a key of this chain at least a day after now (not yet disclosed when the file goes)
				const OwnChain &nx = own[n + 1];
				const int i = std::min(kChainLen - 1, c.pub.index(now + 86400));
				if (i > 0 && c.pub.disclosed_at(i) > now) f.links.push_back(Link{nx.pub.id, c.pub.id, i, tag(c.key(i), link_text(call, nx.pub))});
			}
		}
		return f;
	}
	// the secret file (0600, the state directory): every chain's seed
	std::string secret_json() const
	{
		std::string j = "{\"format\":\"signum-keys-secret\",\"version\":1,\"call\":" + jsonm::quote(call) + ",\"chains\":[";
		for (size_t n = 0; n < own.size(); n++)
			j += std::string(n ? "," : "") + "{\"id\":" + std::to_string(own[n].pub.id) + ",\"start\":" + std::to_string((long long)own[n].pub.start) + ",\"seed\":\"" + hex(own[n].seed) + "\"}";
		return j + "]}\n";
	}
	static bool from_secret(const std::string &text, Signer &s)
	{
		jsonm::Value v;
		if (!jsonm::parse(text, v) || v.str("format") != "signum-keys-secret") return false;
		s.call = v.str("call");
		s.own.clear();
		bool ok;
		if (const jsonm::Value *a = v.get("chains")) if (a->kind == jsonm::Value::ARR)
			for (const auto &x : a->a) { const Key k = from_hex(x.str("seed"), ok); if (ok) s.own.push_back(OwnChain::make(int(x.num("id")), int64_t(x.num("start")), k)); }
		return true;
	}
};

// A short fingerprint of a chain's anchor, for the operator to compare by voice or text: 4 groups of 4 hex.
inline std::string fingerprint(const Chain &c)
{
	const Key h = sha("signum-fp-v1", c.anchor.data(), c.anchor.size());
	const std::string x = hex(h.data(), 8);
	return x.substr(0, 4) + "-" + x.substr(4, 4) + "-" + x.substr(8, 4) + "-" + x.substr(12, 4);
}

}  // namespace tesla
}  // namespace signum
