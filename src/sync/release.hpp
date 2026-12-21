// release.hpp: signed software releases (docs/md/updates.md): the release key's signed blobs (a manifest, a package's
// ticket), key certificates (rotation), revocations, the Merkle tree that lets every piece of a package be checked on
// its own, and the piece and request payloads. Used by Signum (updates.hpp) and by signum-release-sign
// (tools/signum-release-sign.cpp). Nothing here touches the network or the disk except artifact_from_file.
//
// A signed blob, byte by byte (8-bit clean, versioned):
//   4   "SGNU"            1  the kind: 1 manifest, 2 ticket            1  the format: 1
//   varint  the body's length, then the body (tags: varint tag, varint length, value; unknown tags skipped)
//   1   the number of certificates (at most 4), each 133 bytes: format 1, the new key (32), issued (u32 BE, s since
//       2026-01-01), the issuer's key (32), the issuer's signature (64) over "signum-release-key-v1\n" + key + issued
//   32  the signing key        64  its signature over "signum-update-v1\n" + kind + body
// The chain: the first certificate's issuer is a trusted root, each next one's issuer is the key the one before
// certified, and the signing key is the last certified key (or a root itself, with no certificates). No key on the
// chain may be revoked.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "ed25519.hpp"

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace hfsync {
namespace release {

using Key = ed25519::Pub;
constexpr int KIND_MANIFEST = 1;
constexpr int KIND_TICKET = 2;
constexpr int BLOB_FORMAT = 1;
constexpr int CERT_FORMAT = 1;
constexpr size_t CERT_BYTES = 133;
constexpr int MAX_CERTS = 4;
constexpr int LEAF = 1024;                         // the leaf size the signing tool uses
constexpr int64_t MAX_SIZE = 64ll * 1024 * 1024;   // the largest package accepted
constexpr size_t MAX_NOTES = 1000;
constexpr int64_t EPOCH = 1767225600;              // 2026-01-01 00:00 UTC

// ---- bytes
std::string sha256(const std::string &data);                         // 32 raw bytes
std::string hex(const std::string &raw);                             // lowercase
std::string unhex(const std::string &h);                             // "" when not hex of even length
std::string key_hex(const Key &k);
bool key_from_hex(const std::string &h, Key &k);
std::string fingerprint(const Key &k);                               // "ab12 cd34 ... " (SHA-256 of the key, 16 bytes)
bool key_zero(const Key &k);

// ---- versions: "2.11.0", "2.11.0-pre2" (a pre-release sorts before its release)
bool version_ok(const std::string &v);
int version_cmp(const std::string &a, const std::string &b);         // <0, 0, >0

// ---- certificates
struct Cert {
	Key key{}, issuer{};
	int64_t issued = 0;                                              // UTC s
	ed25519::Sig sig{};
};
Cert cert_make(const Key &newkey, int64_t issued, const ed25519::Seed &issuer_seed);
std::string cert_encode(const Cert &c);
bool cert_decode(const std::string &b, size_t at, Cert &c);
bool cert_check(const Cert &c);                                     // the issuer's signature

// ---- the package and its manifest
struct Artifact {
	std::string name, arch, format;                                  // "signum_2.11.0_amd64.deb", "amd64", "deb" | "tar"
	int64_t size = 0;
	std::string sha;                                                 // SHA-256, 32 raw bytes
	int leaf = LEAF;
	std::string root;                                                // the Merkle root, 32 raw bytes
	int64_t leaves() const { return size <= 0 ? 1 : (size + leaf - 1) / leaf; }
	std::string label() const;                                       // "UPD-" + the first 24 hex of sha, upper case
	std::string json() const;
};
struct Manifest {
	std::string version, min_version, notes;
	int64_t date = 0;
	std::vector<Artifact> arts;
	std::vector<Key> revoked;
	std::string json() const;
};
std::string manifest_body(const Manifest &m);
bool manifest_parse(const std::string &body, Manifest &m, std::string &err);
std::string ticket_body(const std::string &version, const Artifact &a);
bool ticket_parse(const std::string &body, std::string &version, Artifact &a, std::string &err);

// ---- signed blobs
struct Blob {
	int kind = 0;
	std::string body;
	std::vector<Cert> certs;
	Key signer{};
	ed25519::Sig sig{};
	std::string bytes;                                               // as encoded (what is sent)
};
std::string blob_sign(int kind, const std::string &body, const std::vector<Cert> &certs, const ed25519::Seed &seed);
// One blob from bytes[at...]; used: how many bytes it took (a .sgu file is a manifest followed by its tickets).
bool blob_decode(const std::string &bytes, size_t at, Blob &b, size_t &used, std::string &err);

// What a station trusts: the roots (compiled in, or a test build's --updates-pubkey) and every key revoked so far.
struct Trust {
	std::vector<Key> roots;
	std::set<Key> revoked;
	bool test = false;                                               // a test root (a test build only)
};
// The compiled-in roots (release_key.hpp), the placeholder left out: empty = no key installed in this build.
std::vector<Key> compiled_roots();
// "" = signed by a trusted key over a chain with no revoked key; else why not. extra_revoked: the blob's own
// revocations (a manifest's) taken into account too.
std::string blob_verify(const Blob &b, const Trust &t, const std::vector<Key> &extra_revoked = {});

// ---- the Merkle tree (docs/md/updates.md): leaf = H(0 + bytes), node = H(1 + l + r), padding H(2)
std::string leaf_hash(const char *p, size_t n);
struct Tree {
	int depth = 0;
	int64_t n = 0;                                                   // real leaves
	std::vector<std::vector<std::string>> lv;                        // lv[0] the padded leaves ... lv[depth] = {root}
	std::string root() const { return lv.empty() ? std::string() : lv.back()[0]; }
};
Tree tree_build(const std::string &data, int leaf);
int tree_depth(int64_t leaves);
std::vector<std::string> tree_proof(const Tree &t, int k, int64_t start);
// The root of the subtree of 2^k leaves from `start` (the leaves' bytes; past the end: padding), then the path up.
bool piece_check(const std::string &root, int64_t leaves_total, int leaf, int k, int64_t start, const std::string &data, const std::vector<std::string> &proof);

// ---- payloads carried by bundles
constexpr int PIECE_FORMAT = 1;
struct Piece {
	std::string ticket;                                              // the ticket blob's bytes
	int k = 0;
	int64_t start = 0;
	std::vector<std::string> proof;
	std::string data;
};
std::string piece_encode(const Piece &p);
bool piece_decode(const std::string &b, Piece &p, std::string &err);
struct Request {
	std::string sha;                                                 // 32 raw bytes
	std::vector<std::pair<int64_t, int64_t>> ranges;                 // first leaf, count
};
std::string request_encode(const Request &r);
bool request_decode(const std::string &b, Request &r, std::string &err);

// A whole piece checked against everything: the ticket signed (t), the ticket's version, the proof. "" = good.
// version_out / art_out: the ticket's.
std::string piece_verify(const Piece &p, const Trust &t, std::string &version_out, Artifact &art_out);

// A package file into an Artifact (size, SHA-256, Merkle root). "" = read, else why not.
std::string artifact_from_file(const std::string &path, const std::string &name, const std::string &arch, const std::string &format, Artifact &a);
// "signum_2.11.0_amd64.deb" -> amd64 deb; "signum-2.11.0-linux-arm64.tar.gz" -> arm64 tar. false = not one of ours.
bool guess_arch_format(const std::string &name, std::string &arch, std::string &format);

}  // namespace release
}  // namespace hfsync
