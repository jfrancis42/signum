// updates.cpp: signed software updates over the network (updates.hpp, docs/md/updates.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "updates.hpp"
#include "folder.hpp"
#include "../util/json_mini.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#ifndef SIGNUM_VERSION
#define SIGNUM_VERSION "dev"
#endif
#ifndef SIGNUM_DATADIR
#define SIGNUM_DATADIR "/usr/local/share/signum"
#endif

namespace hfsync {

namespace {

std::string q(const std::string &s) { return jsonm::quote(s); }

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

bool put_file(const std::string &p, const std::string &d)
{
	Folder::mkpath(p.substr(0, p.rfind('/')));
	const std::string t = p + ".tmp";
	std::FILE *f = std::fopen(t.c_str(), "wb");
	if (!f) return false;
	const bool ok = std::fwrite(d.data(), 1, d.size(), f) == d.size();
	if (std::fclose(f) != 0 || !ok) { ::unlink(t.c_str()); return false; }
	return std::rename(t.c_str(), p.c_str()) == 0;
}

std::vector<std::string> list_dir(const std::string &d)
{
	std::vector<std::string> v;
	DIR *x = ::opendir(d.c_str());
	if (!x) return v;
	for (dirent *e; (e = ::readdir(x));) if (e->d_name[0] != '.') v.push_back(e->d_name);
	::closedir(x);
	std::sort(v.begin(), v.end());
	return v;
}

void rm_rf(const std::string &p)
{
	struct stat st{};
	if (::lstat(p.c_str(), &st) != 0) return;
	if (S_ISDIR(st.st_mode)) {
		DIR *x = ::opendir(p.c_str());
		if (x) {
			for (dirent *e; (e = ::readdir(x));) {
				const std::string n = e->d_name;
				if (n != "." && n != "..") rm_rf(p + "/" + n);
			}
			::closedir(x);
		}
		::rmdir(p.c_str());
	} else ::unlink(p.c_str());
}

std::string upd_mb(double b)
{
	char s[32];
	if (b >= 1e6) std::snprintf(s, sizeof s, "%.1f MB", b / 1e6);
	else std::snprintf(s, sizeof s, "%.0f kB", std::max(1.0, b / 1e3));
	return s;
}
std::string upd_dur(double s)
{
	char b[48];
	if (s < 90) std::snprintf(b, sizeof b, "%.0f s", s);
	else if (s < 5400) std::snprintf(b, sizeof b, "%.0f minutes", s / 60);
	else if (s < 2 * 86400) std::snprintf(b, sizeof b, "%.1f hours", s / 3600);
	else std::snprintf(b, sizeof b, "%.1f days", s / 86400);
	return b;
}

// fork and exec, no shell; stdout and stderr together; killed after timeout_s
int run_child(const std::vector<std::string> &argv, std::string &out, double timeout_s)
{
	out.clear();
	if (argv.empty()) return -1;
	int pfd[2];
	if (::pipe(pfd) != 0) return -1;
	const pid_t pid = ::fork();
	if (pid < 0) { ::close(pfd[0]); ::close(pfd[1]); return -1; }
	if (pid == 0) {
		::dup2(pfd[1], 1);
		::dup2(pfd[1], 2);
		::close(pfd[0]);
		::close(pfd[1]);
		const int nul = ::open("/dev/null", O_RDONLY);
		if (nul >= 0) { ::dup2(nul, 0); ::close(nul); }
		std::vector<char *> a;
		for (const std::string &s : argv) a.push_back(const_cast<char *>(s.c_str()));
		a.push_back(nullptr);
		::execvp(a[0], a.data());
		std::fprintf(stderr, "cannot run %s: %s\n", a[0], std::strerror(errno));
		::_exit(127);
	}
	::close(pfd[1]);
	const double t0 = double(::time(nullptr));
	char b[4096];
	for (;;) {
		pollfd p{pfd[0], POLLIN, 0};
		const int r = ::poll(&p, 1, 1000);
		if (r > 0) {
			const ssize_t n = ::read(pfd[0], b, sizeof b);
			if (n <= 0) break;
			if (out.size() < 65536) out.append(b, size_t(n));
		}
		if (double(::time(nullptr)) - t0 > timeout_s) { ::kill(pid, SIGKILL); out += "\n(killed after " + std::to_string(int(timeout_s)) + " s)"; break; }
	}
	::close(pfd[0]);
	int st = 0;
	while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	return WIFEXITED(st) ? WEXITSTATUS(st) : -2;
}

}  // namespace

Updates::Updates(std::string root_, std::string mycall, UpdatesOpts o) : root(std::move(root_)), me(std::move(mycall)), opts(std::move(o))
{
	dir = root + "/.hf-sync/updates";
	trust.roots = release::compiled_roots();
	if (opts.arch.empty()) opts.arch = default_arch();
	if (opts.format.empty()) opts.format = default_format();
	run = [](const std::vector<std::string> &argv, std::string &out) { return run_child(argv, out, 900); };
}

Updates::~Updates()
{
	if (th_.joinable()) th_.join();
}

std::string Updates::default_arch()
{
#if defined(__x86_64__)
	return "amd64";
#elif defined(__aarch64__)
	return "arm64";
#elif defined(__arm__)
	return "armhf";
#elif defined(__i386__)
	return "i386";
#else
	return "unknown";
#endif
}

std::string Updates::default_format()
{
	char exe[4096] = {0};
	const ssize_t k = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
	struct stat st{};
	if (k > 0 && std::string(exe, size_t(k)) == "/usr/bin/signum" && ::stat("/var/lib/dpkg/info/signum.list", &st) == 0) return "deb";
	return "tar";
}

double Updates::now() const { return clock ? clock() : double(::time(nullptr)); }
std::string Updates::running() const { return opts.running.empty() ? std::string(SIGNUM_VERSION) : opts.running; }

void Updates::info(const std::string &text) { if (emit) emit("info", "{\"text\":" + q(text) + "}"); }
void Updates::ev(const std::string &event, const std::string &detail)
{
	if (emit) emit("updates", "{\"event\":" + q(event) + ",\"detail\":" + q(detail) + ",\"state\":" + state_json() + "}");
}

const release::Artifact *Updates::mine() const
{
	if (!have_m_) return nullptr;
	for (const release::Artifact &a : m_.arts)
		if (a.arch == opts.arch && a.format == opts.format) return &a;
	return nullptr;
}

// ---------------------------------------------------------------- state on disk

void Updates::load()
{
	std::string b;
	if (slurp(dir + "/revoked.bin", b))
		for (size_t i = 0; i + 32 <= b.size(); i += 32) { release::Key k; std::memcpy(k.data(), b.data() + i, 32); trust.revoked.insert(k); }
	if (slurp(manifest_path(), b)) {
		release::Manifest m;
		std::string sg;
		if (check_manifest(b, m, sg).empty()) { m_ = m; mblob_ = b; signer_ = sg; have_m_ = true; }
	}
	if (slurp(dir + "/state.json", b)) {
		jsonm::Value v;
		if (jsonm::parse(b, v)) {
			if (const jsonm::Value *i = v.get("installed")) {
				inst_.version = i->str("version");
				inst_.output = i->str("output");
				inst_.at = i->num("at");
				inst_.ok = i->get("ok") && i->get("ok")->b;
				inst_.code = int(i->num("code"));
				inst_.done = !inst_.version.empty();
			}
			auto_tried_ = v.str("auto_tried");
			fetching_ = v.get("fetching") && v.get("fetching")->b;
		}
	}
	for (const std::string &h : list_dir(dir + "/art")) {
		Art x;
		std::string t;
		if (!slurp(art_dir(h) + "/ticket.bin", t)) continue;
		release::Blob tb;
		size_t used = 0;
		std::string err;
		if (!release::blob_decode(t, 0, tb, used, err) || tb.kind != release::KIND_TICKET || !release::blob_verify(tb, trust).empty() ||
		    !release::ticket_parse(tb.body, x.version, x.a, err) || release::hex(x.a.sha) != h) {
			rm_rf(art_dir(h));
			continue;
		}
		x.ticket = t;
		std::string hv;
		slurp(art_dir(h) + "/have", hv);
		x.have.assign(size_t(x.a.leaves()), 0);
		for (size_t i = 0; i < x.have.size() && i < hv.size(); i++) x.have[i] = hv[i] ? 1 : 0;
		x.nhave = std::count(x.have.begin(), x.have.end(), 1);
		struct stat st{};
		x.whole = x.nhave == x.a.leaves() && ::stat((art_dir(h) + "/" + x.a.name).c_str(), &st) == 0 && st.st_size == x.a.size;
		arts_[h] = x;
	}
}

void Updates::save_revoked() const
{
	std::string b;
	for (const release::Key &k : trust.revoked) b.append(reinterpret_cast<const char *>(k.data()), 32);
	put_file(dir + "/revoked.bin", b);
}

void Updates::save_state() const
{
	put_file(dir + "/state.json", "{\"installed\":{\"version\":" + q(inst_.version) + ",\"at\":" + std::to_string((long long)inst_.at) + ",\"ok\":" + (inst_.ok ? "true" : "false") +
	                                  ",\"code\":" + std::to_string(inst_.code) + ",\"output\":" + q(inst_.output) + "},\"auto_tried\":" + q(auto_tried_) +
	                                  ",\"fetching\":" + (fetching_ ? "true" : "false") + "}\n");
}

// ---------------------------------------------------------------- attach

void Updates::attach(Bundles &b, Nodes &n)
{
	bundles = &b;
	nodes = &n;
	Folder::mkpath(dir + "/art");
	load();
	b.handlers[UPD_MANIFEST] = [this](const Bundle &x, const std::string &) { return on_manifest(x); };
	b.handlers[UPD_PIECE] = [this](const Bundle &x, const std::string &) { return on_piece(x); };
	b.handlers[UPD_REQUEST] = [this](const Bundle &x, const std::string &) { return on_request(x); };
	// every station checks what it passes on, whatever its own --updates
	for (const char *t : {UPD_MANIFEST, UPD_PIECE}) b.transit_check[t] = [this](const Bundle &x) { return transit(x); };
	if (opts.mode != "off") b.fixed_groups.insert(UPD_LABEL);
	sync_labels();
	if (opts.mode == "off") return;
	if (trust.roots.empty()) info("software updates: no release key is installed in this build: no update can be verified, so none is offered");
	if (trust.test) info("software updates: TEST TRUST ROOT " + release::fingerprint(trust.roots[0]) + " (a test build): never use this build for a real station");
}

// The anycast labels: one per package held whole (of the newest manifest only)
void Updates::sync_labels()
{
	if (!bundles) return;
	std::set<std::string> want;
	for (auto &kv : arts_) if (kv.second.whole) want.insert(kv.second.a.label());
	bool changed = false;
	for (auto it = bundles->fixed_labels.begin(); it != bundles->fixed_labels.end();) {
		if (it->compare(0, 4, "UPD-") == 0 && !want.count(*it)) {
			bundles->labels.erase(*it);
			it = bundles->fixed_labels.erase(it);
			changed = true;
		} else ++it;
	}
	for (const std::string &l : want)
		if (bundles->fixed_labels.insert(l).second) changed = true;
	bundles->add_fixed();
	if (changed && nodes) nodes->force_issue();
}

// Packages of releases older than the newest verified manifest: deleted (never served, never installed)
void Updates::drop_old()
{
	if (!have_m_) return;
	for (auto it = arts_.begin(); it != arts_.end();) {
		if (release::version_cmp(it->second.version, m_.version) < 0) {
			rm_rf(art_dir(it->first));
			trees_.erase(it->first);
			it = arts_.erase(it);
		} else ++it;
	}
}

// ---------------------------------------------------------------- manifests

std::string Updates::check_manifest(const std::string &blob, release::Manifest &m, std::string &signer) const
{
	release::Blob b;
	size_t used = 0;
	std::string err;
	if (!release::blob_decode(blob, 0, b, used, err)) return err;
	if (b.kind != release::KIND_MANIFEST || used != blob.size()) return "not a manifest";
	if (!release::manifest_parse(b.body, m, err)) return err;
	const std::string v = release::blob_verify(b, trust, m.revoked);
	if (!v.empty()) return v;
	signer = release::fingerprint(b.signer);
	return "";
}

std::string Updates::transit(const Bundle &x) const
{
	if (x.h.chunks > 1) return "a software update split in chunks cannot be checked in transit";
	if (x.h.type == UPD_MANIFEST) {
		release::Manifest m;
		std::string sg;
		const std::string e = check_manifest(x.payload, m, sg);
		if (!e.empty()) return "software update manifest refused: " + e;
		if (have_m_ && release::version_cmp(m.version, m_.version) < 0)
			return "software update manifest for " + m.version + ", older than " + m_.version + " already verified here (a replay?)";
		return "";
	}
	if (x.h.type == UPD_PIECE) {
		release::Piece p;
		std::string err, v;
		release::Artifact a;
		if (!release::piece_decode(x.payload, p, err)) return "software update piece refused: " + err;
		const std::string e = release::piece_verify(p, trust, v, a);
		if (!e.empty()) return "software update piece refused: " + e;
		if (have_m_ && release::version_cmp(v, m_.version) < 0) return "a piece of " + v + ", older than " + m_.version + " already verified here";
		return "";
	}
	return "";
}

std::string Updates::accept_manifest(const std::string &blob, const char *how)
{
	release::Manifest m;
	std::string sg;
	const std::string e = check_manifest(blob, m, sg);
	if (!e.empty()) {
		ev("refused", "a manifest was refused: " + e);
		return "refused: " + e;
	}
	if (have_m_) {
		const int c = release::version_cmp(m.version, m_.version);
		if (c < 0) {
			ev("refused", "a manifest for " + m.version + " was refused: " + m_.version + " is already verified here (an older manifest: a replay?)");
			return "refused: older than " + m_.version + " already verified here";
		}
		if (c == 0 && blob == mblob_) return "";   // (a second copy)
	}
	// revocations: kept for good, from now on
	bool nr = false;
	for (const release::Key &k : m.revoked) nr = trust.revoked.insert(k).second || nr;
	if (nr) save_revoked();
	if (!put_file(manifest_path(), blob)) return "cannot write " + manifest_path();
	const bool newer = !have_m_ || release::version_cmp(m.version, m_.version) > 0;
	m_ = m;
	mblob_ = blob;
	signer_ = sg;
	have_m_ = true;
	if (newer) fetching_ = opts.mode == "fetch" || opts.mode == "auto";
	drop_old();
	sync_labels();
	save_state();
	const release::Artifact *a = mine();
	std::string d;
	if (release::version_cmp(m.version, running()) <= 0) d = "Signum " + m.version + " (verified) is not newer than this station's " + running() + ": nothing to do";
	else {
		d = "Signum " + m.version + " is available, verified (signed by " + sg + ")";
		d += a ? ", " + upd_mb(double(a->size)) + " for " + a->arch + " " + a->format : ", but it has no package for " + opts.arch + " " + opts.format;
		if (!m.min_version.empty() && release::version_cmp(running(), m.min_version) < 0)
			d += "; it needs " + m.min_version + " or newer first (this station runs " + running() + "): install that by hand";
	}
	ev(newer ? "available" : "manifest", d + " (" + how + ")");
	if (newer && fetching_ && a && release::version_cmp(m.version, running()) > 0) fetch();
	return "";
}

std::string Updates::on_manifest(const Bundle &b)
{
	if (opts.mode == "off") return "";   // (not a member: a copy addressed here anyway is taken and ignored)
	const std::string e = accept_manifest(b.payload, ("from " + b.h.src).c_str());
	return e;
}

// ---------------------------------------------------------------- publishing

std::string Updates::publish(const std::string &from)
{
	if (opts.mode == "off") return "software updates are off here (--updates off): this station cannot publish one";
	if (!bundles) return "no call sign set";
	std::string best, bestv, err;
	for (const std::string &n : list_dir(from)) {
		if (n.size() < 4 || n.compare(n.size() - 4, 4, ".sgu") != 0) continue;
		std::string b;
		if (!slurp(from + "/" + n, b)) continue;
		release::Blob mb;
		size_t used = 0;
		release::Manifest m;
		std::string sg;
		if (!release::blob_decode(b, 0, mb, used, err)) { err = n + ": " + err; continue; }
		const std::string e = check_manifest(b.substr(0, used), m, sg);
		if (!e.empty()) { err = n + ": " + e; continue; }
		if (best.empty() || release::version_cmp(m.version, bestv) > 0) { best = n; bestv = m.version; }
	}
	if (best.empty()) return err.empty() ? "no .sgu file in " + from : err;
	std::string b;
	slurp(from + "/" + best, b);
	release::Blob mb;
	size_t used = 0;
	release::blob_decode(b, 0, mb, used, err);
	const std::string mblob = b.substr(0, used);
	release::Manifest m;
	std::string sg;
	check_manifest(mblob, m, sg);
	if (have_m_ && release::version_cmp(m.version, m_.version) < 0) return "Signum " + m_.version + " is already verified here: " + m.version + " is older";
	// every package: its ticket (verified, matching the manifest) and its file (the same SHA-256, size, Merkle root)
	std::map<std::string, std::string> tickets;   // sha -> ticket
	size_t at = used;
	release::Trust t2 = trust;
	for (const release::Key &k : m.revoked) t2.revoked.insert(k);
	while (at < b.size()) {
		release::Blob tb;
		std::string tv;
		release::Artifact ta;
		if (!release::blob_decode(b, at, tb, used, err) || tb.kind != release::KIND_TICKET) return best + ": a damaged ticket";
		const std::string tk = b.substr(at, used);
		at += used;
		const std::string e = release::blob_verify(tb, t2);
		if (!e.empty()) return best + ": a ticket refused: " + e;
		if (!release::ticket_parse(tb.body, tv, ta, err) || tv != m.version) return best + ": a ticket that does not match the manifest";
		tickets[ta.sha] = tk;
	}
	int found = 0;
	std::vector<std::pair<std::string, Art>> add;
	for (const release::Artifact &a : m.arts) {
		auto tk = tickets.find(a.sha);
		if (tk == tickets.end()) return best + ": no ticket for " + a.name;
		const std::string p = from + "/" + a.name;
		struct stat st{};
		if (::stat(p.c_str(), &st) != 0) continue;   // (a package not at hand: others can still fetch it from a holder elsewhere)
		release::Artifact f;
		const std::string e = release::artifact_from_file(p, a.name, a.arch, a.format, f);
		if (!e.empty()) return e;
		if (f.sha != a.sha || f.size != a.size || f.root != a.root) return a.name + " does not match the signed manifest (SHA-256 " + release::hex(f.sha) + "): refused";
		Art x;
		x.a = a;
		x.version = m.version;
		x.ticket = tk->second;
		x.have.assign(size_t(a.leaves()), 1);
		x.nhave = a.leaves();
		x.whole = true;
		add.push_back({release::hex(a.sha), x});
		found++;
	}
	const std::string ae = accept_manifest(mblob, "published here");
	if (!ae.empty()) return ae;
	for (auto &kv : add) {
		const std::string d = art_dir(kv.first);
		std::string data;
		slurp(from + "/" + kv.second.a.name, data);
		if (!put_file(d + "/" + kv.second.a.name, data) || !put_file(d + "/ticket.bin", kv.second.ticket) || !put_file(d + "/have", std::string(kv.second.have.size(), '\1')))
			return "cannot write " + d;
		arts_[kv.first] = kv.second;
	}
	sync_labels();
	std::string id;
	const std::string se = bundles->submit(std::string("@") + UPD_LABEL, UPD_MANIFEST, "", mblob, UPD_MANIFEST_CLASS, "upd", id, int64_t(opts.manifest_ttl_s), true, true);
	if (!se.empty()) return "the manifest could not be sent: " + se;
	ev("published", "Signum " + m.version + " published to @" + std::string(UPD_LABEL) + " (" + std::to_string(found) + " of " + std::to_string(m.arts.size()) +
	                    " packages held here for others to fetch)");
	return "";
}

// ---------------------------------------------------------------- fetching

std::string Updates::fetch()
{
	if (opts.mode == "off") return "software updates are off here (--updates off)";
	const release::Artifact *a = mine();
	if (!a) return have_m_ ? "Signum " + m_.version + " has no package for " + opts.arch + " " + opts.format : "no verified release is known yet";
	if (release::version_cmp(m_.version, running()) <= 0) return "this station runs " + running() + " already";
	if (!fetching_) { fetching_ = true; save_state(); }
	const std::string h = release::hex(a->sha);
	Art &x = arts_[h];
	if (x.have.empty()) {
		x.a = *a;
		x.version = m_.version;
		x.have.assign(size_t(a->leaves()), 0);
		Folder::mkpath(art_dir(h));
	}
	if (x.whole) return "";
	return request_missing(x);
}

std::string Updates::request_missing(Art &x)
{
	release::Request r;
	r.sha = x.a.sha;
	for (int64_t i = 0; i < int64_t(x.have.size()) && r.ranges.size() < 256;) {
		if (x.have[size_t(i)]) { i++; continue; }
		int64_t j = i;
		while (j < int64_t(x.have.size()) && !x.have[size_t(j)]) j++;
		r.ranges.push_back({i, j - i});
		i = j;
	}
	if (r.ranges.empty()) return "";
	std::string id;
	const std::string e = bundles->submit("@" + x.a.label(), UPD_REQUEST, "", release::request_encode(r), 2, "upq:" + release::hex(x.a.sha), id, 7 * 86400, true, true);
	x.last_request = now();
	if (!e.empty()) return "the request could not be sent: " + e;
	ev("fetching", "asked for " + std::to_string(int64_t(x.have.size()) - x.nhave) + " of " + std::to_string(x.have.size()) + " pieces of " + x.a.name);
	return "";
}

std::string Updates::on_request(const Bundle &b)
{
	release::Request r;
	std::string err;
	if (!release::request_decode(b.payload, r, err)) return err;
	const std::string h = release::hex(r.sha);
	auto it = arts_.find(h);
	if (it == arts_.end() || !it->second.whole || it->second.ticket.empty()) return "this station does not hold that package (any more)";
	Art &x = it->second;
	std::shared_ptr<release::Tree> &tr = trees_[h];
	std::string data;
	if (!slurp(art_dir(h) + "/" + x.a.name, data) || int64_t(data.size()) != x.a.size) return "the package here is missing or damaged";
	if (!tr) tr = std::make_shared<release::Tree>(release::tree_build(data, x.a.leaf));
	// as big a piece as one transfer toward the next hop may carry (no chunks: each piece must check in transit)
	BundleHeader hh;
	hh.src = me;
	hh.dst = {b.h.src};
	hh.type = UPD_PIECE;
	hh.prio = UPD_PIECE_CLASS;
	hh.path = {me};
	const std::string hop = bundles->choose(hh, hh.path).hop;
	const int64_t lim = bundles->chunk_limit(hop);
	const int64_t over = int64_t(x.ticket.size()) + 32 * tr->depth + 64;
	int k = 0;
	while (k < tr->depth && (int64_t(x.a.leaf) << (k + 1)) + over <= lim) k++;
	const int64_t n = x.a.leaves(), w = int64_t(1) << k;
	int sent = 0, skipped = 0;
	std::set<int64_t> blocks;
	for (auto &rg : r.ranges) {
		const int64_t a0 = std::max<int64_t>(0, rg.first), a1 = std::min(n, rg.first + rg.second);
		for (int64_t i = a0 - (a0 % w); i < a1; i += w) blocks.insert(i);
	}
	const double t = now();
	for (int64_t s : blocks) {
		const std::string key = b.h.src + "|" + h + "|" + std::to_string(s);
		auto st = sent_.find(key);
		if (st != sent_.end() && t - st->second < opts.resend_s) { skipped++; continue; }
		release::Piece p;
		p.ticket = x.ticket;
		p.k = k;
		p.start = s;
		p.proof = release::tree_proof(*tr, k, s);
		const int64_t off = s * x.a.leaf, end = std::min<int64_t>(x.a.size, (s + w) * x.a.leaf);
		p.data = data.substr(size_t(off), size_t(end - off));
		std::string id;
		const std::string e = bundles->submit(b.h.src, UPD_PIECE, "", release::piece_encode(p), UPD_PIECE_CLASS, "", id, 14 * 86400, true, true);
		if (!e.empty()) return "a piece could not be sent: " + e;
		sent_[key] = t;
		sent++;
	}
	info("software update: " + std::to_string(sent) + " piece(s) of " + x.a.name + " sent to " + b.h.src + (skipped ? " (" + std::to_string(skipped) + " sent recently, not again yet)" : ""));
	return "";
}

std::string Updates::store_piece(const release::Piece &p, const std::string &version, const release::Artifact &a, const std::string &from)
{
	const std::string h = release::hex(a.sha);
	auto it = arts_.find(h);
	if (it == arts_.end() || it->second.version != version) return "a piece of a package this station did not ask for";
	Art &x = it->second;
	if (x.a.sha != a.sha || x.a.size != a.size || x.a.root != a.root || x.a.name != a.name || x.a.leaf != a.leaf) return "its ticket does not match the manifest";
	if (x.whole) return "";
	const std::string path = art_dir(h) + "/" + x.a.name;
	Folder::mkpath(art_dir(h));
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT, 0644);
	if (fd < 0) return "cannot write " + path;
	const ssize_t w = ::pwrite(fd, p.data.data(), p.data.size(), off_t(p.start * x.a.leaf));
	::close(fd);
	if (w != ssize_t(p.data.size())) return "cannot write " + path;
	if (x.ticket.empty()) { x.ticket = p.ticket; put_file(art_dir(h) + "/ticket.bin", p.ticket); }
	const int64_t end = std::min<int64_t>(x.a.leaves(), p.start + (int64_t(1) << p.k));
	for (int64_t i = p.start; i < end; i++) if (!x.have[size_t(i)]) { x.have[size_t(i)] = 1; x.nhave++; }
	put_file(art_dir(h) + "/have", std::string(x.have.begin(), x.have.end()));
	x.last_piece = now();
	x.from = from;
	if (x.nhave < x.a.leaves()) {
		ev("progress", x.a.name + ": " + std::to_string(x.nhave) + " of " + std::to_string(x.a.leaves()) + " kB pieces here (from " + from + ")");
		return "";
	}
	// whole: the file's SHA-256 against the signed one, then this station holds it for others
	std::string d;
	if (!slurp(path, d) || int64_t(d.size()) < x.a.size) return "cannot read " + path;
	if (int64_t(d.size()) > x.a.size) { if (::truncate(path.c_str(), off_t(x.a.size)) != 0) return "cannot truncate " + path; d.resize(size_t(x.a.size)); }
	if (release::sha256(d) != x.a.sha) {
		std::fill(x.have.begin(), x.have.end(), 0);
		x.nhave = 0;
		put_file(art_dir(h) + "/have", std::string(x.have.size(), '\0'));
		ev("refused", x.a.name + ": the whole file does not match its SHA-256 (it should not happen: every piece checked): fetched again");
		return "";
	}
	x.whole = true;
	sync_labels();
	ev("fetched", "Signum " + version + ": " + x.a.name + " is here, verified, " + upd_mb(double(x.a.size)) + ": ready to install");
	return "";
}

std::string Updates::on_piece(const Bundle &b)
{
	release::Piece p;
	std::string err, v;
	release::Artifact a;
	if (!release::piece_decode(b.payload, p, err)) return "refused: " + err;
	const std::string e = release::piece_verify(p, trust, v, a);
	if (!e.empty()) { ev("refused", "a piece from " + b.h.src + " was refused: " + e); return "refused: " + e; }
	const std::string s = store_piece(p, v, a, b.h.src);
	return s;
}

// ---------------------------------------------------------------- installing

bool Updates::package_ready() const
{
	const release::Artifact *a = mine();
	if (!a) return false;
	auto it = arts_.find(release::hex(a->sha));
	return it != arts_.end() && it->second.whole;
}

std::string Updates::package_path() const
{
	const release::Artifact *a = mine();
	return a ? art_dir(release::hex(a->sha)) + "/" + a->name : std::string();
}

// Everything again, from the files on disk: the manifest's signature (revocations as known now), newer than what
// runs, the minimum version, this station's package, its ticket, its SHA-256 over the file.
std::string Updates::verify_ready(std::string &pkg) const
{
	std::string blob;
	if (!slurp(manifest_path(), blob)) return "no verified release is known";
	release::Manifest m;
	std::string sg;
	const std::string e = check_manifest(blob, m, sg);
	if (!e.empty()) return "the manifest no longer verifies: " + e;
	if (release::version_cmp(m.version, running()) <= 0) return "Signum " + m.version + " is not newer than " + running() + " (never installed: no downgrades)";
	if (!m.min_version.empty() && release::version_cmp(running(), m.min_version) < 0) return "Signum " + m.version + " needs " + m.min_version + " or newer first: install that by hand";
	const release::Artifact *a = nullptr;
	for (const release::Artifact &x : m.arts) if (x.arch == opts.arch && x.format == opts.format) a = &x;
	if (!a) return "no package for " + opts.arch + " " + opts.format;
	const std::string h = release::hex(a->sha);
	auto it = arts_.find(h);
	if (it == arts_.end() || !it->second.whole) return "the package is not here yet (fetch it first)";
	std::string t;
	release::Blob tb;
	size_t used = 0;
	std::string tv, err;
	release::Artifact ta;
	if (!slurp(art_dir(h) + "/ticket.bin", t) || !release::blob_decode(t, 0, tb, used, err) || !release::blob_verify(tb, trust).empty() || !release::ticket_parse(tb.body, tv, ta, err) ||
	    tv != m.version || ta.sha != a->sha || ta.size != a->size || ta.name != a->name)
		return "the package's ticket does not verify";
	pkg = art_dir(h) + "/" + a->name;
	std::string d;
	if (!slurp(pkg, d)) return "the package is not here yet";
	if (int64_t(d.size()) != a->size || release::sha256(d) != a->sha) return "the package file does not match its SHA-256: not installed";
	return "";
}

std::string Updates::install()
{
	{
		std::lock_guard<std::mutex> g(m_mu_);
		if (installing_) return "an install is running";
	}
	std::string pkg;
	const std::string e = verify_ready(pkg);
	if (!e.empty()) { ev("install_refused", e); return e; }
	std::vector<std::string> argv = opts.installer;
	if (argv.empty()) {
		// the helper beside this program (<prefix>/bin/signum -> <prefix>/share/signum/), as the sudoers line names it
		std::string helper = std::string(SIGNUM_DATADIR) + "/signum-update-install";
		char exe[4096] = {0};
		const ssize_t k = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
		if (k > 0) {
			std::string p(exe, size_t(k));
			p = p.substr(0, p.rfind('/'));
			p = p.substr(0, p.rfind('/')) + "/share/signum/signum-update-install";
			struct stat st{};
			if (::stat(p.c_str(), &st) == 0) helper = p;
		}
		argv = {"sudo", "-n", helper};
	}
	argv.push_back(manifest_path());
	argv.push_back(pkg);
	if (th_.joinable()) th_.join();
	{
		std::lock_guard<std::mutex> g(m_mu_);
		installing_ = true;
		result_ready_ = false;
	}
	const std::string v = m_.version;
	const double t = now();
	ev("installing", "installing Signum " + v + ": " + argv[0] + " ... " + pkg);
	auto runner = run;
	th_ = std::thread([this, argv, v, t, runner] {
		Inst r;
		r.version = v;
		r.at = t;
		r.code = runner ? runner(argv, r.output) : -1;
		r.ok = r.code == 0;
		r.done = true;
		std::lock_guard<std::mutex> g(m_mu_);
		result_ = r;
		result_ready_ = true;
		installing_ = false;
	});
	return "";
}

// ---------------------------------------------------------------- the pass

void Updates::tick()
{
	collect();
	if (opts.mode == "off" || !have_m_) return;
	tick_due();
}

// a finished install's result: shown at once (the worker loop calls this every few seconds, not only per bundle pass)
void Updates::collect()
{
	Inst r;
	bool got = false;
	{
		std::lock_guard<std::mutex> g(m_mu_);
		if (result_ready_) { r = result_; result_ready_ = false; got = true; }
	}
	if (got) {
		if (th_.joinable()) th_.join();
		inst_ = r;
		save_state();
		std::FILE *f = std::fopen((dir + "/install.log").c_str(), "a");
		if (f) { std::fprintf(f, "%lld %s exit %d\n%s\n", (long long)r.at, r.version.c_str(), r.code, r.output.c_str()); std::fclose(f); }
		std::string tail = r.output;
		while (!tail.empty() && (tail.back() == '\n' || tail.back() == ' ')) tail.pop_back();
		if (tail.size() > 300) tail = "..." + tail.substr(tail.size() - 300);
		if (r.ok) ev("installed", "Signum " + r.version + " installed" + (tail.empty() ? "" : ": " + tail) + "; it runs from the next start of Signum");
		else ev("install_failed", "installing Signum " + r.version + " failed (exit " + std::to_string(r.code) + ")" + (tail.empty() ? "" : ": " + tail) +
		                           "; by hand: sudo dpkg -i " + package_path());
	}
}

void Updates::tick_due()
{
	const release::Artifact *a = mine();
	if (!a || release::version_cmp(m_.version, running()) <= 0) return;
	auto it = arts_.find(release::hex(a->sha));
	if (fetching_ && (it == arts_.end() || !it->second.whole)) {
		if (it == arts_.end()) fetch();
		else {
			const double last = std::max(it->second.last_piece, it->second.last_request);
			if (now() - last >= opts.rerequest_s) request_missing(it->second);
		}
	}
	// install=auto: once per version (a failure waits for the operator), never in training mode
	if (opts.mode != "auto" || training || !package_ready() || auto_tried_ == m_.version || (inst_.done && inst_.ok && inst_.version == m_.version)) return;
	{
		std::lock_guard<std::mutex> g(m_mu_);
		if (installing_) return;
	}
	auto_tried_ = m_.version;
	save_state();
	install();
}

// ---------------------------------------------------------------- the API

std::string Updates::state_json() const
{
	bool installing;
	{
		std::lock_guard<std::mutex> g(m_mu_);
		installing = installing_;
	}
	std::string j = "{\"mode\":" + q(opts.mode) + ",\"running\":" + q(running()) + ",\"arch\":" + q(opts.arch) + ",\"format\":" + q(opts.format) +
	                ",\"training\":" + (training ? "true" : "false") + ",\"test_root\":" + (trust.test ? "true" : "false") +
	                ",\"root_installed\":" + (trust.roots.empty() ? "false" : "true") + ",\"revoked\":" + std::to_string(trust.revoked.size()) + ",\"release\":";
	if (have_m_) {
		j += m_.json();
		j.pop_back();
		j += ",\"signer\":" + q(signer_) + ",\"newer\":" + (release::version_cmp(m_.version, running()) > 0 ? "true" : "false") + "}";
	} else j += "null";
	j += ",\"package\":";
	const release::Artifact *a = mine();
	if (a) {
		auto it = arts_.find(release::hex(a->sha));
		const bool whole = it != arts_.end() && it->second.whole;
		const int64_t have = it == arts_.end() ? 0 : it->second.nhave;
		std::string state = whole ? "ready" : it != arts_.end() && fetching_ ? "fetching" : "not fetched";
		if (installing) state = "installing";
		// the airtime: toward the next hop to the nearest holder, at that link's speed
		double air = -1, rate = 0;
		std::string hop;
		std::vector<std::string> holders;
		if (bundles && !whole) {
			const LabelView lv = bundles->label_view ? bundles->label_view(a->label()) : LabelView{};
			for (const std::string &x : lv.holders) if (x != me) holders.push_back(x);
			BundleHeader h;
			h.src = me;
			h.dst = {"@" + a->label()};
			h.type = UPD_REQUEST;
			h.prio = UPD_PIECE_CLASS;
			h.path = {me};
			if (!holders.empty()) hop = bundles->choose(h, h.path).hop;
			if (!hop.empty() && hop != me) { rate = bundles->rate_toward(hop); if (rate > 0) air = double(a->size - std::min<int64_t>(a->size, have * a->leaf)) * 1.05 / rate; }
		}
		std::string hs = "[";
		for (size_t i = 0; i < holders.size(); i++) hs += (i ? "," : "") + q(holders[i]);
		hs += "]";
		std::string air_text;
		if (air >= 0) {
			char b[64];
			std::snprintf(b, sizeof b, "%.0f B/s", rate);
			air_text = "about " + upd_dur(air) + " of airtime at " + b + " toward " + hop + (air > 6 * 3600 ? ": on HF a package takes long; an internet hop is used wherever one exists" : "");
		}
		j += "{\"name\":" + q(a->name) + ",\"size\":" + std::to_string((long long)a->size) + ",\"sha256\":" + q(release::hex(a->sha)) + ",\"pieces\":" + std::to_string((long long)a->leaves()) +
		     ",\"have\":" + std::to_string((long long)have) + ",\"state\":" + q(state) + ",\"from\":" + q(it == arts_.end() ? std::string() : it->second.from) +
		     ",\"holders\":" + hs + ",\"hop\":" + q(hop) + ",\"airtime_s\":" + std::to_string((long long)std::llround(air)) + ",\"airtime\":" + q(air_text) +
		     ",\"path\":" + q(whole ? package_path() : std::string()) + "}";
	} else j += "null";
	j += ",\"installed\":";
	if (inst_.done) {
		j += "{\"version\":" + q(inst_.version) + ",\"at\":" + std::to_string((long long)inst_.at) + ",\"ok\":" + (inst_.ok ? "true" : "false") + ",\"code\":" + std::to_string(inst_.code) +
		     ",\"output\":" + q(inst_.output.size() > 2000 ? inst_.output.substr(inst_.output.size() - 2000) : inst_.output) + "}";
	} else j += "null";
	j += ",\"installing\":" + std::string(installing ? "true" : "false");
	std::string held = "[";
	bool f = true;
	for (auto &kv : arts_) if (kv.second.whole) { held += std::string(f ? "" : ",") + q(kv.second.a.name); f = false; }
	return j + ",\"held\":" + held + "]}";
}

std::string Updates::request(const std::string &json)
{
	jsonm::Value v;
	if (!jsonm::parse(json, v) || v.kind != jsonm::Value::OBJ) return "{\"event\":\"result\",\"ok\":false,\"detail\":\"bad request\",\"state\":" + state_json() + "}";
	const std::string op = v.str("op");
	std::string err;
	if (op == "get" || op.empty()) {}
	else if (op == "fetch") err = fetch();
	else if (op == "install") err = install();
	else if (op == "publish") err = publish(v.str("dir"));
	else err = "unknown updates request " + op;
	return "{\"event\":\"result\",\"op\":" + q(op) + ",\"ok\":" + (err.empty() ? "true" : "false") + ",\"detail\":" + q(err) + ",\"state\":" + state_json() + "}";
}

}  // namespace hfsync
