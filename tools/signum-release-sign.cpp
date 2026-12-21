// signum-release-sign: the release key's tool (docs/md/updates.md). Run the key-holding commands (keygen, certify,
// sign) on an OFFLINE computer; verify runs anywhere, and is what the root install helper (dist/signum-update-install)
// uses to check a package again before dpkg sees it.
//
//   signum-release-sign keygen -o release.key            a new release key (0600); prints the public key + fingerprint
//   signum-release-sign pub release.key                  the public key and fingerprint of a key file
//   signum-release-sign certify --key OLD.key --new NEW.key|HEX -o new.cert
//                                                        rotation: the old key vouches for the new one
//   signum-release-sign manifest --version V [--min V] [--notes TEXT] [--revoke HEX]... FILE...
//                                                        a manifest (JSON) for the release files, to stdout
//   signum-release-sign sign MANIFEST.json --key K [--cert C]... -o OUT.sgu
//                                                        sign it: the manifest and one ticket per package
//   signum-release-sign newer A B                         exit 0 when version A is newer than B (anything not a version: oldest)
//   signum-release-sign verify FILE.sgu [--artifact PKG]... [--print]
//                                                        check against the compiled-in release key (exit 0 = good);
//                                                        --print: one line per package checked, "VERSION ARCH FORMAT NAME"
// A build made with UPDATES_TEST=yes also takes --pubkey HEX|FILE (a test trust root); other builds refuse it.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "sync/release.hpp"
#include "util/json_mini.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace hfsync;
using namespace hfsync::release;

namespace {

int usage()
{
	std::fprintf(stderr,
	             "usage: signum-release-sign keygen -o FILE | pub KEYFILE | certify --key OLD --new NEW|HEX -o CERT |\n"
	             "       manifest --version V [--min V] [--notes TEXT] [--revoke HEX]... FILE... |\n"
	             "       sign MANIFEST.json --key KEY [--cert CERT]... -o OUT.sgu | verify FILE.sgu [--artifact PKG]... [--print]\n"
	             "(docs/md/updates.md)\n");
	return 2;
}

bool slurp(const std::string &p, std::string &out)
{
	std::FILE *f = std::fopen(p.c_str(), "rb");
	if (!f) return false;
	out.clear();
	char b[65536];
	size_t n;
	while ((n = std::fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
	std::fclose(f);
	return true;
}

bool write_new(const std::string &p, const std::string &d, mode_t mode, bool exclusive)
{
	const int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | (exclusive ? O_EXCL : O_TRUNC), mode);
	if (fd < 0) return false;
	size_t o = 0;
	while (o < d.size()) {
		const ssize_t w = ::write(fd, d.data() + o, d.size() - o);
		if (w <= 0) { ::close(fd); return false; }
		o += size_t(w);
	}
	return ::close(fd) == 0;
}

// A key file: the seed as 64 hex on the first line that is not a # comment.
bool read_seed(const std::string &p, ed25519::Seed &s)
{
	std::string t;
	if (!slurp(p, t)) { std::fprintf(stderr, "cannot read %s\n", p.c_str()); return false; }
	struct stat st{};
	if (::stat(p.c_str(), &st) == 0 && (st.st_mode & 077)) std::fprintf(stderr, "warning: %s can be read by others\n", p.c_str());
	size_t i = 0;
	while (i < t.size()) {
		size_t e = t.find('\n', i);
		if (e == std::string::npos) e = t.size();
		std::string l = t.substr(i, e - i);
		i = e + 1;
		while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
		if (l.empty() || l[0] == '#') continue;
		Key k;
		if (!key_from_hex(l, k)) break;
		std::memcpy(s.data(), k.data(), 32);
		return true;
	}
	std::fprintf(stderr, "%s: not a release key file (64 hex digits)\n", p.c_str());
	return false;
}

// A public key: 64 hex, or a file holding them (a key file's public half is derived).
bool read_pub(const std::string &a, Key &k)
{
	if (key_from_hex(a, k)) return true;
	std::string t;
	if (!slurp(a, t)) return false;
	while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
	if (key_from_hex(t, k)) return true;
	ed25519::Seed s;
	if (!read_seed(a, s)) return false;
	k = ed25519::public_key(s);
	s.fill(0);
	return true;
}

std::string base(const std::string &p) { const size_t s = p.rfind('/'); return s == std::string::npos ? p : p.substr(s + 1); }
std::string dirof(const std::string &p) { const size_t s = p.rfind('/'); return s == std::string::npos ? "." : p.substr(0, s); }

int keygen(const std::string &out)
{
	ed25519::Seed s;
	std::FILE *r = std::fopen("/dev/urandom", "rb");
	if (!r || std::fread(s.data(), 1, s.size(), r) != s.size()) { std::fprintf(stderr, "cannot read /dev/urandom\n"); if (r) std::fclose(r); return 1; }
	std::fclose(r);
	const Key pub = ed25519::public_key(s);
	const std::string text = "# Signum release key (SECRET: keep it offline). Public key: " + key_hex(pub) + "\n" +
	                         key_hex(s) + "\n";
	s.fill(0);
	if (!write_new(out, text, 0600, true)) { std::fprintf(stderr, "cannot create %s (it must not exist yet)\n", out.c_str()); return 1; }
	std::printf("secret key:  %s (mode 0600; keep it offline, with a backup)\npublic key:  %s\nfingerprint: %s\n", out.c_str(), key_hex(pub).c_str(), fingerprint(pub).c_str());
	std::printf("Put the public key in src/sync/release_key.hpp (SIGNUM_RELEASE_KEYS) and the fingerprint in docs/md/updates.md.\n");
	return 0;
}

int cmd_manifest(int argc, char **argv)
{
	std::string version, minv, notes;
	std::vector<std::string> revoke, files;
	for (int i = 2; i < argc; i++) {
		const std::string a = argv[i];
		auto val = [&]() -> std::string { if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", a.c_str()); std::exit(2); } return argv[++i]; };
		if (a == "--version") version = val();
		else if (a == "--min") minv = val();
		else if (a == "--notes") notes = val();
		else if (a == "--revoke") revoke.push_back(val());
		else if (!a.empty() && a[0] == '-') return usage();
		else files.push_back(a);
	}
	if (!version_ok(version)) { std::fprintf(stderr, "--version: a version such as 2.11.0\n"); return 2; }
	if (!minv.empty() && !version_ok(minv)) { std::fprintf(stderr, "--min: a version\n"); return 2; }
	if (notes.size() > MAX_NOTES) { std::fprintf(stderr, "--notes: at most %zu bytes\n", MAX_NOTES); return 2; }
	if (files.empty()) { std::fprintf(stderr, "no release files named\n"); return 2; }
	std::string j = "{\n  \"version\": " + jsonm::quote(version) + ",\n  \"date\": " + std::to_string((long long)::time(nullptr)) + ",\n  \"min_version\": " + jsonm::quote(minv) +
	                ",\n  \"notes\": " + jsonm::quote(notes) + ",\n  \"revoke\": [";
	for (size_t i = 0; i < revoke.size(); i++) {
		Key k;
		if (!key_from_hex(revoke[i], k)) { std::fprintf(stderr, "--revoke: 64 hex digits\n"); return 2; }
		j += std::string(i ? ", " : "") + jsonm::quote(key_hex(k));
	}
	j += "],\n  \"packages\": [";
	for (size_t i = 0; i < files.size(); i++) {
		std::string arch, fmt;
		const std::string n = base(files[i]);
		if (!guess_arch_format(n, arch, fmt)) { std::fprintf(stderr, "%s: not a Signum .deb or tarball name (arch unknown)\n", n.c_str()); return 2; }
		j += std::string(i ? "," : "") + "\n    {\"file\": " + jsonm::quote(files[i]) + ", \"name\": " + jsonm::quote(n) + ", \"arch\": " + jsonm::quote(arch) + ", \"format\": " + jsonm::quote(fmt) + "}";
	}
	std::printf("%s\n  ]\n}\n", j.c_str());
	return 0;
}

int cmd_sign(int argc, char **argv)
{
	std::string mf, keyf, out;
	std::vector<std::string> certs;
	for (int i = 2; i < argc; i++) {
		const std::string a = argv[i];
		auto val = [&]() -> std::string { if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", a.c_str()); std::exit(2); } return argv[++i]; };
		if (a == "--key") keyf = val();
		else if (a == "--cert") certs.push_back(val());
		else if (a == "-o") out = val();
		else if (!a.empty() && a[0] == '-') return usage();
		else mf = a;
	}
	if (mf.empty() || keyf.empty() || out.empty()) return usage();
	std::string t;
	jsonm::Value v;
	if (!slurp(mf, t) || !jsonm::parse(t, v) || v.kind != jsonm::Value::OBJ) { std::fprintf(stderr, "%s: not a manifest (JSON)\n", mf.c_str()); return 1; }
	Manifest m;
	m.version = v.str("version");
	m.min_version = v.str("min_version");
	m.notes = v.str("notes");
	m.date = int64_t(v.num("date", double(::time(nullptr))));
	if (const jsonm::Value *r = v.get("revoke"))
		for (const jsonm::Value &x : r->a) { Key k; if (!key_from_hex(x.s, k)) { std::fprintf(stderr, "revoke: 64 hex digits\n"); return 1; } m.revoked.push_back(k); }
	if (const jsonm::Value *p = v.get("packages"))
		for (const jsonm::Value &x : p->a) {
			std::string f = x.str("file");
			if (!f.empty() && f[0] != '/') f = dirof(mf) + "/" + f;
			Artifact a;
			const std::string e = artifact_from_file(f, x.str("name", base(f)), x.str("arch"), x.str("format"), a);
			if (!e.empty()) { std::fprintf(stderr, "%s: %s\n", f.c_str(), e.c_str()); return 1; }
			m.arts.push_back(a);
		}
	std::string err;
	if (!manifest_parse(manifest_body(m), m, err)) { std::fprintf(stderr, "the manifest: %s\n", err.c_str()); return 1; }
	std::vector<Cert> cs;
	for (const std::string &c : certs) {
		std::string b;
		Cert x;
		if (!slurp(c, b) || b.size() != CERT_BYTES || !cert_decode(b, 0, x) || !cert_check(x)) { std::fprintf(stderr, "%s: not a valid key certificate\n", c.c_str()); return 1; }
		cs.push_back(x);
	}
	ed25519::Seed s;
	if (!read_seed(keyf, s)) return 1;
	const Key pub = ed25519::public_key(s);
	if (!cs.empty() && cs.back().key != pub) { s.fill(0); std::fprintf(stderr, "the last certificate is not for this key\n"); return 1; }
	for (const Key &k : m.revoked) if (k == pub) { s.fill(0); std::fprintf(stderr, "the manifest revokes its own signing key\n"); return 1; }
	std::string o = blob_sign(KIND_MANIFEST, manifest_body(m), cs, s);
	for (const Artifact &a : m.arts) o += blob_sign(KIND_TICKET, ticket_body(m.version, a), cs, s);
	s.fill(0);
	if (!write_new(out, o, 0644, false)) { std::fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
	std::printf("%s: Signum %s, %zu package(s), %zu bytes; signed by %s\n", out.c_str(), m.version.c_str(), m.arts.size(), o.size(), fingerprint(pub).c_str());
	return 0;
}

int cmd_verify(int argc, char **argv)
{
	std::string f;
	std::vector<std::string> arts;
	bool print = false;
	Trust t;
	t.roots = compiled_roots();
	for (int i = 2; i < argc; i++) {
		const std::string a = argv[i];
		auto val = [&]() -> std::string { if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", a.c_str()); std::exit(2); } return argv[++i]; };
		if (a == "--artifact") arts.push_back(val());
		else if (a == "--print") print = true;
		else if (a == "--pubkey") {
			const std::string p = val();
#ifdef SIGNUM_UPDATES_TEST
			Key k;
			if (!read_pub(p, k)) { std::fprintf(stderr, "--pubkey: 64 hex or a file\n"); return 2; }
			t.roots = {k};
			t.test = true;
			std::fprintf(stderr, "TEST TRUST ROOT %s (a test build)\n", fingerprint(k).c_str());
#else
			(void)p;
			std::fprintf(stderr, "--pubkey: refused: this build verifies only against the release key compiled into it (a test build: make UPDATES_TEST=yes)\n");
			return 2;
#endif
		} else if (!a.empty() && a[0] == '-') return usage();
		else f = a;
	}
	if (f.empty()) return usage();
	std::string b, err;
	if (!slurp(f, b)) { std::fprintf(stderr, "cannot read %s\n", f.c_str()); return 1; }
	Blob mb;
	size_t used = 0;
	if (!blob_decode(b, 0, mb, used, err) || mb.kind != KIND_MANIFEST) { std::fprintf(stderr, "%s: %s\n", f.c_str(), err.empty() ? "does not start with a manifest" : err.c_str()); return 1; }
	Manifest m;
	if (!manifest_parse(mb.body, m, err)) { std::fprintf(stderr, "%s: %s\n", f.c_str(), err.c_str()); return 1; }
	const std::string ve = blob_verify(mb, t, m.revoked);
	if (!ve.empty()) { std::fprintf(stderr, "%s: REFUSED: %s\n", f.c_str(), ve.c_str()); return 1; }
	if (!print) std::printf("Signum %s: signed by %s, verified%s\n", m.version.c_str(), fingerprint(mb.signer).c_str(), t.test ? " (TEST ROOT)" : "");
	// the tickets after it must match the manifest's packages
	size_t at = used;
	int tickets = 0;
	while (at < b.size()) {
		Blob tb;
		std::string tv;
		Artifact ta;
		if (!blob_decode(b, at, tb, used, err) || tb.kind != KIND_TICKET) { std::fprintf(stderr, "%s: a damaged ticket: %s\n", f.c_str(), err.c_str()); return 1; }
		at += used;
		Trust t2 = t;
		for (const Key &k : m.revoked) t2.revoked.insert(k);
		const std::string e = blob_verify(tb, t2);
		if (!e.empty() || !ticket_parse(tb.body, tv, ta, err) || tv != m.version) { std::fprintf(stderr, "%s: a ticket REFUSED: %s\n", f.c_str(), e.empty() ? "it does not match the manifest" : e.c_str()); return 1; }
		bool found = false;
		for (const Artifact &x : m.arts) found = found || (x.sha == ta.sha && x.name == ta.name && x.size == ta.size && x.root == ta.root && x.arch == ta.arch && x.format == ta.format);
		if (!found) { std::fprintf(stderr, "%s: a ticket for a package the manifest does not list\n", f.c_str()); return 1; }
		tickets++;
	}
	if (!print) {
		for (const Artifact &a : m.arts) std::printf("  %s  %s %s  %lld bytes  sha256 %s\n", a.name.c_str(), a.arch.c_str(), a.format.c_str(), (long long)a.size, hex(a.sha).c_str());
		std::printf("  %d ticket(s)\n", tickets);
	}
	for (const std::string &p : arts) {
		std::string d;
		if (!slurp(p, d)) { std::fprintf(stderr, "cannot read %s\n", p.c_str()); return 1; }
		const std::string h = sha256(d);
		const Artifact *hit = nullptr;
		for (const Artifact &a : m.arts) if (a.sha == h && a.size == int64_t(d.size())) hit = &a;
		if (!hit) { std::fprintf(stderr, "%s: REFUSED: not a package of this release (SHA-256 %s)\n", p.c_str(), hex(h).c_str()); return 1; }
		if (print) std::printf("%s %s %s %s\n", m.version.c_str(), hit->arch.c_str(), hit->format.c_str(), hit->name.c_str());
		else std::printf("%s: verified, %s\n", p.c_str(), hit->name.c_str());
	}
	return 0;
}

}  // namespace

int main(int argc, char **argv)
{
	if (argc < 2) return usage();
	const std::string c = argv[1];
	if (c == "keygen") {
		if (argc != 4 || std::strcmp(argv[2], "-o") != 0) return usage();
		return keygen(argv[3]);
	}
	if (c == "pub") {
		if (argc != 3) return usage();
		Key k;
		if (!read_pub(argv[2], k)) return 1;
		std::printf("public key:  %s\nfingerprint: %s\n", key_hex(k).c_str(), fingerprint(k).c_str());
		return 0;
	}
	if (c == "certify") {
		std::string old, nw, out;
		for (int i = 2; i + 1 < argc; i += 2) {
			const std::string a = argv[i];
			if (a == "--key") old = argv[i + 1];
			else if (a == "--new") nw = argv[i + 1];
			else if (a == "-o") out = argv[i + 1];
			else return usage();
		}
		if (old.empty() || nw.empty() || out.empty()) return usage();
		Key nk;
		if (!read_pub(nw, nk)) { std::fprintf(stderr, "--new: a key file or 64 hex\n"); return 1; }
		ed25519::Seed s;
		if (!read_seed(old, s)) return 1;
		const Cert ct = cert_make(nk, int64_t(::time(nullptr)), s);
		s.fill(0);
		if (!write_new(out, cert_encode(ct), 0644, false)) { std::fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
		std::printf("%s: %s vouches for %s\n", out.c_str(), fingerprint(ct.issuer).c_str(), fingerprint(nk).c_str());
		return 0;
	}
	if (c == "manifest") return cmd_manifest(argc, argv);
	if (c == "sign") return cmd_sign(argc, argv);
	if (c == "verify") return cmd_verify(argc, argv);
	if (c == "newer") {   // exit 0 when A is a newer version than B (2.11.0 > 2.11.0-pre2 > 2.10.0): the helper's check
		if (argc != 4) return usage();
		return version_ok(argv[2]) && version_cmp(argv[2], argv[3]) > 0 ? 0 : 1;
	}
	if (c == "--version") { std::printf("signum-release-sign %s\n", SIGNUM_VERSION); return 0; }
	return usage();
}
