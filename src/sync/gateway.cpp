// gateway.cpp: the space-weather and mail gateways, and what every station does with their bundles (gateway.hpp,
// docs/md/gateways.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "gateway.hpp"
#include "folder.hpp"
#include "sha256.hpp"
#include "signing.hpp"
#include "../util/json_mini.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>

extern char **environ;

namespace hfsync {

namespace {

std::string q(const std::string &s) { return json_quote_bytes(s); }
std::string lower(std::string s) { for (char &c : s) c = char(std::tolower((unsigned char)c)); return s; }
std::string upper(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && std::isspace((unsigned char)s[a])) a++;
	while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
	return s.substr(a, b - a);
}
bool slurp(const std::string &p, std::string &out)
{
	FILE *f = std::fopen(p.c_str(), "rb");
	if (!f) return false;
	out.clear();
	char b[65536];
	size_t n;
	while ((n = std::fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
	std::fclose(f);
	return true;
}
bool put_file(const std::string &p, const std::string &d, mode_t mode = 0644)
{
	Folder::mkpath(p.substr(0, p.rfind('/')));
	const std::string t = p + ".tmp" + std::to_string(::getpid());
	const int fd = ::open(t.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
	if (fd < 0) return false;
	size_t off = 0;
	while (off < d.size()) {
		const ssize_t w = ::write(fd, d.data() + off, d.size() - off);
		if (w <= 0) { ::close(fd); ::unlink(t.c_str()); return false; }
		off += size_t(w);
	}
	::fsync(fd);
	::close(fd);
	return std::rename(t.c_str(), p.c_str()) == 0;
}
std::vector<std::string> files_in(const std::string &d)
{
	std::vector<std::string> v;
	DIR *dd = ::opendir(d.c_str());
	if (!dd) return v;
	for (dirent *e; (e = ::readdir(dd));) {
		const std::string n = e->d_name;
		if (n.empty() || n[0] == '.') continue;
		struct stat st;
		if (::stat((d + "/" + n).c_str(), &st) == 0 && S_ISREG(st.st_mode)) v.push_back(n);
	}
	::closedir(dd);
	std::sort(v.begin(), v.end());
	return v;
}
double mtime(const std::string &p) { struct stat st; return ::stat(p.c_str(), &st) == 0 ? double(st.st_mtime) : -1; }
std::string utc(double t)
{
	const time_t tt = time_t(t);
	std::tm g{};
	gmtime_r(&tt, &g);
	char b[32];
	std::strftime(b, sizeof b, "%Y-%m-%d %H:%M UTC", &g);
	return b;
}
std::string stamp(double t)
{
	const time_t tt = time_t(t);
	std::tm g{};
	gmtime_r(&tt, &g);
	char b[32];
	std::strftime(b, sizeof b, "%Y%m%d-%H%M%S", &g);
	return b;
}
std::string strs_json(const std::vector<std::string> &v)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + q(v[i]);
	return j + "]";
}
std::vector<std::string> strs(const jsonm::Value *a)
{
	std::vector<std::string> v;
	if (!a) return v;
	if (a->kind == jsonm::Value::STR) { for (const std::string &x : mail_split_list(a->s)) v.push_back(x); return v; }
	if (a->kind == jsonm::Value::ARR) for (const jsonm::Value &x : a->a) if (x.kind == jsonm::Value::STR && !trim(x.s).empty()) v.push_back(trim(x.s));
	return v;
}
std::string rand_hex(int n)
{
	static std::mt19937_64 r(std::random_device{}() ^ uint64_t(::getpid()) ^ uint64_t(::time(nullptr)));
	static const char *d = "0123456789abcdef";
	std::string o;
	for (int i = 0; i < n; i++) o += d[r() & 15];
	return o;
}
bool wild_match(const std::string &pat, const std::string &addr)
{
	const std::string p = lower(trim(pat)), a = lower(addr);
	if (p == "*") return true;
	if (p.size() > 2 && p.compare(0, 2, "*@") == 0) return a.size() > p.size() - 1 && a.compare(a.size() - (p.size() - 1), p.size() - 1, p.substr(1)) == 0;
	return p == a;
}

const double WX_STALE_S = 3 * 3600;   // SWPC data older than this is not published (the flux: 26 h, it changes daily)

}  // namespace

// ---------------------------------------------------------------- curl

int run_curl(const std::vector<std::string> &argv, const std::string &in, std::string &out, std::string &err, double timeout_s)
{
	(void)in;   // (no stdin: what curl needs goes in files, so a curl that exits early cannot raise SIGPIPE here)
	out.clear();
	err.clear();
	int po[2], pe[2];
	if (::pipe2(po, O_CLOEXEC) != 0) return -1;
	if (::pipe2(pe, O_CLOEXEC) != 0) { ::close(po[0]); ::close(po[1]); return -1; }
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&fa, po[1], 1);
	posix_spawn_file_actions_adddup2(&fa, pe[1], 2);
	std::vector<char *> av;
	for (const std::string &a : argv) av.push_back(const_cast<char *>(a.c_str()));
	av.push_back(nullptr);
	pid_t pid = -1;
	const int rc = posix_spawnp(&pid, av[0], &fa, nullptr, av.data(), environ);
	posix_spawn_file_actions_destroy(&fa);
	::close(po[1]);
	::close(pe[1]);
	if (rc != 0) { ::close(po[0]); ::close(pe[0]); err = std::string("cannot run curl: ") + std::strerror(rc); return -1; }
	const auto t0 = std::chrono::steady_clock::now();
	bool killed = false;
	pollfd fds[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
	int open_ = 2;
	while (open_ > 0) {
		const double left = timeout_s - std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		if (left <= 0) { ::kill(pid, SIGKILL); killed = true; break; }
		const int n = ::poll(fds, 2, int(std::min(left, 1.0) * 1000) + 1);
		if (n < 0 && errno != EINTR) break;
		for (int k = 0; k < 2; k++) {
			if (fds[k].fd < 0 || !(fds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
			char b[16384];
			const ssize_t r = ::read(fds[k].fd, b, sizeof b);
			if (r > 0) { (k ? err : out).append(b, size_t(r)); if (out.size() > (16u << 20)) { ::kill(pid, SIGKILL); killed = true; } }
			else if (r == 0 || errno != EINTR) { ::close(fds[k].fd); fds[k].fd = -1; open_--; }
		}
	}
	for (auto &f : fds) if (f.fd >= 0) ::close(f.fd);
	int st = 0;
	while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	if (killed) { err += (err.empty() ? "" : "; ") + std::string("curl took longer than ") + std::to_string(int(timeout_s)) + " s: stopped"; return -2; }
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

// ---------------------------------------------------------------- the mail gateway's settings

MailGwConfig MailGwConfig::load(const std::string &path)
{
	MailGwConfig c;
	std::string s;
	if (!slurp(path, s)) { c.err = "cannot read " + path; return c; }
	jsonm::Value v;
	if (!jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) { c.err = path + ": not a JSON object"; return c; }
	c.domain = lower(trim(v.str("domain")));
	c.plus = lower(trim(v.str("plus")));
	c.smtp = trim(v.str("smtp"));
	if (const jsonm::Value *x = v.get("starttls")) c.starttls = x->kind == jsonm::Value::BOOL ? x->b : c.starttls;
	c.auth_file = trim(v.str("auth_file"));
	c.envelope_from = trim(v.str("envelope_from"));
	for (const std::string &a : strs(v.get("allow"))) c.allow.push_back(upper(a));
	if (const jsonm::Value *x = v.get("allow_any_known")) c.allow_any_known = x->kind == jsonm::Value::BOOL && x->b;
	if (const jsonm::Value *x = v.get("allow_in"))
		if (x->kind == jsonm::Value::OBJ) for (auto &kv : x->o) c.allow_in[upper(kv.first)] = strs(&kv.second);
	if (const jsonm::Value *x = v.get("allow_in_replies")) c.allow_in_replies = !(x->kind == jsonm::Value::BOOL && !x->b);
	if (const jsonm::Value *x = v.get("allow_bounces")) c.allow_bounces = !(x->kind == jsonm::Value::BOOL && !x->b);
	c.maildir = trim(v.str("maildir"));
	if (v.num("poll_s") >= 5) c.poll_s = v.num("poll_s");
	if (v.num("max_out") > 0) c.max_out = int64_t(v.num("max_out"));
	if (v.num("max_in") > 0) c.max_in = int64_t(v.num("max_in"));
	if (v.num("in_attach_max") >= 0) c.in_attach_max = int64_t(v.num("in_attach_max"));
	if (v.get("in_class")) { const int k = int(v.num("in_class")); if (k == 0 || k == 3 || k == 4 || k == 5) c.in_class = k; }
	if (v.num("max_per_day") > 0) c.max_per_day = int(v.num("max_per_day"));
	if (v.num("retry_h") > 0) c.retry_h = v.num("retry_h");
	if (c.domain.empty() || c.domain.find('.') == std::string::npos) c.err = path + ": \"domain\" (the gateway's mail domain, CALL@domain) is needed";
	else if (c.smtp.compare(0, 7, "smtp://") != 0 && c.smtp.compare(0, 8, "smtps://") != 0) c.err = path + ": \"smtp\": smtp://HOST:PORT or smtps://HOST:PORT (the smarthost)";
	else if (!c.auth_file.empty()) {
		std::string a;
		if (!slurp(c.auth_file, a)) c.err = path + ": cannot read the auth_file " + c.auth_file;
	}
	return c;
}

bool MailGwConfig::sender_allowed(const std::string &call) const
{
	return allow_any_known || std::find(allow.begin(), allow.end(), upper(call)) != allow.end();
}

// ---------------------------------------------------------------- the gateway

Gateway::Gateway(std::string root_, std::string mycall, GatewayOpts o) : root(std::move(root_)), me(upper(mycall)), opts(std::move(o))
{
	dir = root + "/.hf-sync/gateway";
	http_get = [](const std::string &url, std::string &body, std::string &err) {
		std::string e;
		const int rc = run_curl({"curl", "-sS", "-f", "-L", "--proto", "=http,https", "--max-time", "30", "--max-filesize", "4000000", "-A", "signum-gateway", url}, "", body, e, 40);
		if (rc == 0) return true;
		err = trim(e).empty() ? "curl exit " + std::to_string(rc) : trim(e);
		return false;
	};
	smtp = [this](const std::string &from, const std::vector<std::string> &rcpt, const std::string &msg, std::string &reply) {
		const std::string tmp = dir + "/mail/tmp";
		Folder::mkpath(tmp);
		const std::string base = tmp + "/" + rand_hex(12);
		if (!put_file(base + ".eml", msg, 0600)) { reply = "cannot write " + base + ".eml"; return 2; }
		std::vector<std::string> a = {"curl", "-sS", "--max-time", "60", "--url", mcfg_.smtp, "--mail-from", from};
		for (const std::string &r : rcpt) { a.push_back("--mail-rcpt"); a.push_back(r); }
		a.push_back("--upload-file");
		a.push_back(base + ".eml");
		if (mcfg_.starttls && mcfg_.smtp.compare(0, 7, "smtp://") == 0) a.push_back("--ssl-reqd");
		if (!mcfg_.auth_file.empty()) {   // the login goes in a file of its own (0600), never on the command line
			std::string s, line;
			slurp(mcfg_.auth_file, s);
			for (size_t i = 0; i <= s.size();) {
				const size_t e = s.find('\n', i);
				line = trim(s.substr(i, e == std::string::npos ? std::string::npos : e - i));
				if (!line.empty() && line[0] != '#') break;
				line.clear();
				if (e == std::string::npos) break;
				i = e + 1;
			}
			std::string esc;
			for (char c : line) { if (c == '"' || c == '\\') esc += '\\'; esc += c; }
			put_file(base + ".cfg", "user = \"" + esc + "\"\n", 0600);
			a.push_back("-K");
			a.push_back(base + ".cfg");
		}
		std::string out, err;
		const int rc = run_curl(a, "", out, err, 75);
		::unlink((base + ".eml").c_str());
		::unlink((base + ".cfg").c_str());
		if (rc == 0) { reply = "accepted by " + mcfg_.smtp; return 0; }
		reply = trim(err).empty() ? "curl exit " + std::to_string(rc) : trim(err);
		// "RCPT failed: 550", "MAIL failed: 553", "Login denied" ... a 5xx from the server is for good, the rest may pass
		for (size_t k = reply.find("failed: "); k != std::string::npos; k = reply.find("failed: ", k + 1))
			if (k + 8 < reply.size() && reply[k + 8] == '5') return 1;
		if (rc == 55 && reply.find(": 5") != std::string::npos) return 1;
		return 2;
	};
	// the newest bulletin known here (every station)
	std::string raw, src;
	if (slurp(root + "/.hf-sync/spacewx/latest.bin", raw) && slurp(root + "/.hf-sync/spacewx/latest.src", src)) {
		std::string err;
		if (wx_decode(raw, wx_, err)) {
			const size_t nl = src.find('\n');
			wx_.src = trim(src.substr(0, nl));
			wx_.verified = nl != std::string::npos && trim(src.substr(nl + 1)) == "verified";
			if (!wx_.verified) wx_.sig_note = "not checked when it arrived";
		}
	}
	if (slurp(dir + "/spacewx/published.bin", raw)) {
		std::string err;
		if (wx_decode(raw, pub_, err)) pub_at_ = mtime(dir + "/spacewx/published.bin");
	}
	load_state();
}

Gateway::~Gateway()
{
	{
		std::lock_guard<std::mutex> g(m_);
		run_ = false;
	}
	cv_.notify_all();
	if (th_.joinable()) th_.join();
}

double Gateway::now() const { return clock ? clock() : double(::time(nullptr)); }

void Gateway::attach(Bundles &b, Nodes &n)
{
	bundles = &b;
	nodes = &n;
	b.handlers[WX_TYPE] = [this](const Bundle &x, const std::string &) { return on_wx(x); };
	b.handlers[MAIL_TYPE] = [this](const Bundle &x, const std::string &ib) { return on_mail(x, ib); };
	// mail for the internet goes out only signed by its source and verified here: an unknown key waits for the
	// source's node record, an unsigned or forged one is refused (bundles.md "Signatures"). A build without signing
	// checks nothing (signing.hpp): its gateway sends for the call a mail claims, limited by the allow list only
	if (signing::built()) b.must_verify[MAIL_TYPE] = [](const BundleHeader &h) { return h.dest() == std::string("@") + MAIL_INTERNET; };
	if (opts.spacewx) {
		b.fixed_groups.insert(WX_LABEL);
		if (std::find(n.fixed_services.begin(), n.fixed_services.end(), "spacewx") == n.fixed_services.end()) n.fixed_services.push_back("spacewx");
		if (!th_.joinable()) {
			run_ = true;
			th_ = std::thread([this] { fetch_loop(); });
		}
	}
	if (!opts.mail.empty()) {
		mcfg_ = MailGwConfig::load(opts.mail);
		if (mcfg_.err.empty()) {
			b.fixed_labels.insert(MAIL_INTERNET);
			if (std::find(n.fixed_services.begin(), n.fixed_services.end(), "mail") == n.fixed_services.end()) n.fixed_services.push_back("mail");
		} else ev("info", "{\"text\":" + q("the mail gateway is off: " + mcfg_.err) + "}");
	}
	b.add_fixed();
}

// ---------------------------------------------------------------- space weather

void Gateway::fetch_loop()
{
	struct Item { const char *name, *path; double every; std::string WxSources::*field; double stale; };
	const Item items[] = {
	    {"10cm-flux", "/products/summary/10cm-flux.json", 3600, &WxSources::flux, 26 * 3600},
	    {"k-index", "/products/noaa-planetary-k-index.json", 900, &WxSources::kp, WX_STALE_S},
	    {"x-ray", "/json/goes/primary/xray-flares-latest.json", 900, &WxSources::flares, WX_STALE_S},
	    {"scales", "/products/noaa-scales.json", 900, &WxSources::scales, WX_STALE_S},
	    {"solar-wind", "/products/summary/solar-wind-speed.json", 900, &WxSources::wind, WX_STALE_S},
	    {"alerts", "/products/alerts.json", 900, &WxSources::alerts, WX_STALE_S},
	};
	const size_t N = sizeof items / sizeof items[0];
	const std::string cd = dir + "/spacewx";
	Folder::mkpath(cd);
	const double scale = std::max(1.0, opts.fetch_s) / 900.0;
	double next[N];
	int fails[N];
	for (size_t i = 0; i < N; i++) {
		fails[i] = 0;
		const double m = mtime(cd + "/" + items[i].name + ".json");
		next[i] = m > 0 ? m + std::max(opts.fetch_s, items[i].every * scale) : 0;   // (a fresh cache from before a restart is used)
	}
	bool first = true;
	for (;;) {
		{
			std::lock_guard<std::mutex> g(m_);
			if (!run_) return;
		}
		{
			std::lock_guard<std::mutex> g(m_);
			if (kick_) for (size_t i = 0; i < N; i++) { next[i] = 0; fails[i] = 0; }
			kick_ = false;
		}
		const double t = double(::time(nullptr));
		bool got = false;
		std::string note;
		for (size_t i = 0; i < N; i++) {
			if (t < next[i]) continue;
			std::string body, err;
			const double every = std::max(opts.fetch_s, items[i].every * scale);
			if (http_get(opts.swpc + items[i].path, body, err) && !body.empty() && body.size() < 4000000) {
				put_file(cd + "/" + items[i].name + ".json", body);
				fails[i] = 0;
				next[i] = t + every;
				got = true;
			} else {
				fails[i]++;
				next[i] = t + std::min(every * double(1 << std::min(fails[i], 4)), 4 * 3600.0);   // back off: 2x, 4x, ... at most 4 h
				note += std::string(note.empty() ? "" : "; ") + items[i].name + ": " + (err.empty() ? std::string("empty") : err.substr(0, 160));
			}
		}
		if (got || first) {
			WxSources s;
			for (size_t i = 0; i < N; i++) {
				const std::string p = cd + "/" + items[i].name + ".json";
				const double m = mtime(p);
				if (m > 0 && t - m < items[i].stale) slurp(p, s.*(items[i].field));
			}
			WxBulletin b;
			const std::string perr = wx_from_swpc(s, t, b);
			if (!perr.empty()) note += std::string(note.empty() ? "" : "; ") + perr;
			const bool stale = t - double(b.t) > WX_STALE_S;   // (SWPC itself has stopped updating)
			if (stale) note += std::string(note.empty() ? "" : "; ") + "SWPC's newest data is " + std::to_string(int((t - double(b.t)) / 60)) + " min old: no bulletin";
			std::lock_guard<std::mutex> g(m_);
			if (!stale && (b.kp3 >= 0 || b.sfi >= 0 || b.xray >= 0)) { next_ = b; ready_ = true; }
			fetch_note_ = note;
			fetch_at_ = t;
		} else if (!note.empty()) {
			std::lock_guard<std::mutex> g(m_);
			fetch_note_ = note;
		}
		first = false;
		double wake = t + 3600;
		for (size_t i = 0; i < N; i++) wake = std::min(wake, next[i]);
		std::unique_lock<std::mutex> g(m_);
		cv_.wait_for(g, std::chrono::duration<double>(std::max(1.0, wake - double(::time(nullptr)))), [this] { return !run_ || kick_; });
		if (!run_) return;
	}
}

void Gateway::fetch_now()
{
	std::lock_guard<std::mutex> g(m_);
	kick_ = true;
	cv_.notify_all();
}

void Gateway::keep_wx(const WxBulletin &b, const std::string &raw, const char *how)
{
	const bool newer = b.t >= wx_.t;
	if (newer) {
		wx_ = b;
		put_file(root + "/.hf-sync/spacewx/latest.bin", raw);
		put_file(root + "/.hf-sync/spacewx/latest.src", b.src + "\n" + (b.verified ? "verified" : "unverified") + "\n");
	}
	ev("spacewx", "{\"event\":" + q(newer ? how : "older") + ",\"bytes\":" + std::to_string(raw.size()) + ",\"bulletin\":" + b.json() + "}");
}

void Gateway::publish(WxBulletin b)
{
	if (!bundles || !nodes) return;
	ed25519::Seed seed;
	ed25519::Pub pub;
	b.src = me;
	std::string payload;
	if (signing::built()) {
		if (!nodes->node_key(seed, pub)) { ev("info", "{\"text\":\"space weather: no node key yet, the bulletin waits\"}"); return; }
		b.verified = true;
		payload = wx_encode(b, me, seed, pub);
		seed.fill(0);
	} else {   // (a build without signing: the bulletin goes out unsigned, format 0x81: signing.hpp)
		b.is_signed = false;
		b.verified = false;
		b.sig_note = "sent unsigned";
		payload = wx_encode_unsigned(b);
	}
	std::string id;
	const std::string err = bundles->submit(std::string("@") + WX_LABEL, WX_TYPE, "", payload, WX_CLASS, "wx", id, int64_t(opts.ttl_s), false, true);
	if (!err.empty()) { ev("info", "{\"text\":" + q("space weather: the bulletin was not sent: " + err) + "}"); return; }
	pub_ = b;
	pub_at_ = now();
	put_file(dir + "/spacewx/published.bin", payload);
	keep_wx(b, payload, "published");
}

std::string Gateway::on_wx(const Bundle &x)
{
	WxBulletin b;
	std::string err;
	if (!wx_decode(x.payload, b, err)) return "not a space-weather bulletin: " + err;
	b.src = x.h.src;
	const NodeRecord *r = nodes ? nodes->record(x.h.src) : nullptr;
	if (!b.is_signed) {   // (unsigned, signing.hpp: taken as unverified, unless a signing build refuses unsigned objects)
		if (signing::refuse_unsigned()) {
			ev("info", "{\"text\":" + q("an unsigned space-weather bulletin from " + x.h.src + " was refused: this station refuses unsigned objects (--unsigned refuse)") + "}");
			return "unsigned: this station refuses unsigned objects";
		}
		b.sig_note = "sent unsigned";
	} else if (!signing::built()) b.sig_note = "not checked: this build checks no signatures";
	else if (r && nodes->routable(x.h.src)) {
		if (!wx_verify(x.payload, x.h.src, r->body.key)) {
			ev("info", "{\"text\":" + q("a space-weather bulletin from " + x.h.src + " was refused: its signature does not match " + x.h.src + "'s node key") + "}");
			return "the bulletin's signature does not match " + x.h.src + "'s node key";
		}
		b.verified = true;
	} else b.sig_note = "not checked: no valid node record for " + x.h.src + " here yet";
	keep_wx(b, x.payload, "received");
	return "";
}

// ---------------------------------------------------------------- mail

void Gateway::mail_ev(const std::string &event, const std::string &src, const std::string &dst, const std::string &subject, const std::string &detail)
{
	ev("mail", "{\"event\":" + q(event) + ",\"src\":" + q(src) + ",\"dst\":" + q(dst) + ",\"subject\":" + q(subject) + ",\"detail\":" + q(detail) + "}");
}

void Gateway::load_state()
{
	std::string s;
	if (!slurp(dir + "/mail/state.json", s)) return;
	jsonm::Value v;
	if (!jsonm::parse(s, v) || v.kind != jsonm::Value::OBJ) return;
	if (const jsonm::Value *r = v.get("replies"))
		for (auto &kv : r->o) for (const std::string &a : strs(&kv.second)) replies_[kv.first].insert(lower(a));
	if (const jsonm::Value *d = v.get("day"))
		for (auto &kv : d->o) if (kv.second.kind == jsonm::Value::ARR && kv.second.a.size() == 2) sent_day_[kv.first] = {int64_t(kv.second.a[0].n), int(kv.second.a[1].n)};
}

void Gateway::save_state() const
{
	std::string j = "{\"replies\":{";
	bool f = true;
	for (auto &kv : replies_) {
		j += (f ? "" : ",") + q(kv.first) + ":" + strs_json(std::vector<std::string>(kv.second.begin(), kv.second.end()));
		f = false;
	}
	j += "},\"day\":{";
	f = true;
	for (auto &kv : sent_day_) { j += (f ? "" : ",") + q(kv.first) + ":[" + std::to_string((long long)kv.second.first) + "," + std::to_string(kv.second.second) + "]"; f = false; }
	put_file(dir + "/mail/state.json", j + "}}");
}

std::string Gateway::deliver_local(const std::string &src, const MailMsg &m, const std::string &id, const std::string &inbox_dir, const std::string &sig)
{
	const double t = now();
	const std::string rel = "mail-" + stamp(m.date > 0 ? double(m.date) : t) + "-" + id.substr(0, 8) + ".eml";
	const std::string text = mail_to_rfc5322(m, src, "signum.invalid", m.date > 0 ? m.date : int64_t(t), id.substr(0, 16) + "@signum.invalid",
	                                         {"X-Signum-Source: " + src, "X-Signum-Bundle: " + id});
	if (!Folder(inbox_dir).write_atomic(rel, text, std::nullopt)) return "cannot write " + inbox_dir + "/" + rel;
	std::vector<std::string> an;
	for (const MailAttachment &a : m.att) an.push_back(a.name);
	std::string to;
	for (const std::string &x : m.to) to += (to.empty() ? "" : ", ") + x;
	const std::string file = inbox_dir.substr(inbox_dir.size() >= root.size() ? root.size() + 1 : 0) + "/" + rel;
	ev("mail", "{\"event\":\"received\",\"id\":" + q(id) + ",\"src\":" + q(src) + ",\"from\":" + q(m.from.empty() ? src : m.from) + ",\"to\":" + q(to) +
	               ",\"subject\":" + q(m.subject) + ",\"text\":" + q(m.body.substr(0, 16384)) + ",\"notes\":" + strs_json(m.notes) + ",\"attachments\":" + strs_json(an) +
	               ",\"file\":" + q(file) + ",\"sig\":" + q(sig) + ",\"date\":" + std::to_string((long long)(m.date > 0 ? m.date : int64_t(t))) + ",\"cc\":" + strs_json(m.cc) + "}");
	return "";
}

std::string Gateway::on_mail(const Bundle &b, const std::string &inbox_dir)
{
	MailMsg m;
	std::string err;
	if (!mail_decode(b.payload, m, err)) return "not a mail: " + err;
	if (b.h.dest() == std::string("@") + MAIL_INTERNET) return outbound(b, m);
	return deliver_local(b.h.src, m, b.h.id, inbox_dir, b.trust);
}

std::string Gateway::outbound(const Bundle &b, const MailMsg &m)
{
	const std::string src = b.h.src;
	auto refuse = [&](const std::string &why) {
		mail_ev("refused", src, "@INTERNET", m.subject, why);
		return why;
	};
	if (opts.mail.empty()) return refuse("refused: " + me + " is not a mail gateway");
	if (!mcfg_.err.empty()) return refuse("refused: the mail gateway at " + me + " is not set up (" + mcfg_.err + ")");
	if (src != me) {
		if (!nodes || !nodes->routable(src)) return refuse("refused: " + src + " has no valid node record at " + me + " (the gateway sends mail only for stations on the map)");
		if (b.trust != "verified" && signing::built())   // (a build without signing checks nothing: the allow list only)
			return refuse("refused: not verified as sent by " + src + " (" + (b.trust.empty() ? std::string("its signature was not checked") : b.trust) +
			              "): the gateway sends only mail signed by its source's node key");
		if (!mcfg_.sender_allowed(src) && !mcfg_.sender_allowed(nodes->operator_of(src))) return refuse("refused: " + src + " may not send mail through " + me + " (its operator allows only some stations)");
	}
	std::vector<std::string> rcpt;
	for (const auto *l : {&m.to, &m.cc, &m.bcc})
		for (const std::string &a : *l) if (mail_is_internet(a)) { const std::string s = mail_addr_spec(a); if (std::find(rcpt.begin(), rcpt.end(), s) == rcpt.end()) rcpt.push_back(s); }
	if (rcpt.empty()) return refuse("refused: no internet address among the recipients");
	if (rcpt.size() > 50) return refuse("refused: more than 50 internet recipients");
	if (m.size() > mcfg_.max_out) return refuse("refused: " + std::to_string(m.size()) + " bytes, more than " + me + " sends (" + std::to_string(mcfg_.max_out) + ")");
	const int64_t day = int64_t(now()) / 86400;
	auto &d = sent_day_[src];
	if (d.first != day) d = {day, 0};
	if (d.second >= mcfg_.max_per_day) return refuse("refused: " + src + " has sent " + std::to_string(d.second) + " mails through " + me + " today (at most " + std::to_string(mcfg_.max_per_day) + ")");
	const std::string msgid = b.h.id.substr(0, 16) + "." + lower(src) + "@" + mcfg_.domain;
	// From: the call (a node of a call with several nodes writes as the call: replies go to its mail home)
	const std::string fromcall = nodes ? nodes->operator_of(src) : src;
	const std::string text = mail_to_rfc5322(m, fromcall, mcfg_.domain, b.h.created, msgid,
	                                         {"X-Signum-Source: " + src, "X-Signum-Gateway: " + me, "X-Signum-Bundle: " + b.h.id});
	const std::string from = mcfg_.envelope_from.empty() ? lower(src) + "@" + mcfg_.domain : mcfg_.envelope_from;
	std::string reply;
	const int rc = smtp ? smtp(from, rcpt, text, reply) : 2;
	std::string to;
	for (const std::string &r : rcpt) to += (to.empty() ? "" : ", ") + r;
	auto remember = [&] {
		d.second++;
		for (const std::string &r : rcpt) { replies_[src].insert(lower(r)); if (fromcall != src) replies_[fromcall].insert(lower(r)); }   // they may write back (allow_in_replies)
		save_state();
	};
	if (rc == 0) {
		remember();
		bundles->handler_note = "sent to the internet by " + me + " at " + utc(now()) + " to " + to;
		mail_ev("sent", src, to, m.subject, reply);
		return "";
	}
	if (rc == 1) return refuse("refused by the mail server at " + me + ": " + reply);
	// the smarthost did not answer, or not yet: the gateway keeps it and tries again
	const std::string base = dir + "/mail/spool/" + b.h.id.substr(0, 16);
	std::string meta = "{\"src\":" + q(src) + ",\"from\":" + q(from) + ",\"rcpt\":" + strs_json(rcpt) + ",\"first\":" + std::to_string((long long)now()) +
	                   ",\"next\":" + std::to_string((long long)(now() + 300)) + ",\"tries\":1,\"last\":" + q(reply) + "}";
	if (!put_file(base + ".eml", text, 0600) || !put_file(base + ".mail", mail_encode(m), 0600) || !put_file(base + ".json", meta, 0600))
		return refuse("the mail server at " + me + " did not take it (" + reply + ") and it cannot be kept to try again");
	remember();
	char h[16];
	std::snprintf(h, sizeof h, "%.0f", mcfg_.retry_h);
	bundles->handler_note = "accepted by " + me + " at " + utc(now()) + "; its mail server did not take it yet (" + reply.substr(0, 120) + "): tried again for up to " + h +
	                        " h, a bounce comes back if it never goes";
	mail_ev("spooled", src, to, m.subject, reply);
	return "";
}

void Gateway::bounce(const std::string &call, const MailMsg &m, const std::string &why)
{
	MailMsg b;
	b.from = "Mail gateway " + me + " <MAILER-DAEMON@" + mcfg_.domain + ">";
	b.to = {call};
	b.subject = "Undeliverable: " + m.subject;
	std::string to;
	for (const auto *l : {&m.to, &m.cc, &m.bcc}) for (const std::string &a : *l) if (mail_is_internet(a)) to += (to.empty() ? "" : ", ") + mail_addr_spec(a);
	b.body = "Your mail to " + to + " could not be delivered by the mail gateway " + me + ":\n\n  " + why + "\n\nIt began:\n\n" + m.body.substr(0, 400);
	b.in_reply_to = m.msgid;
	mail_ev("bounced", call, to, m.subject, why);
	if (call == me) { deliver_local(me, b, rand_hex(32), layout::inbox_dir(root, MAIL_TYPE, me)); return; }
	std::string id;
	const std::string err = bundles ? bundles->submit(call, MAIL_TYPE, "", mail_encode(b), 4, "", id) : "no bundle layer";
	if (!err.empty()) ev("info", "{\"text\":" + q("the bounce for " + call + " was not sent: " + err) + "}");
}

void Gateway::retry_spool()
{
	const std::string sd = dir + "/mail/spool";
	const double t = now();
	for (const std::string &n : files_in(sd)) {
		if (n.size() < 6 || n.compare(n.size() - 5, 5, ".json") != 0) continue;
		const std::string base = sd + "/" + n.substr(0, n.size() - 5);
		std::string s, text, mb;
		jsonm::Value v;
		if (!slurp(base + ".json", s) || !jsonm::parse(s, v) || !slurp(base + ".eml", text)) continue;
		if (v.num("next") > t) continue;
		MailMsg m;
		std::string err;
		slurp(base + ".mail", mb);
		mail_decode(mb, m, err);
		std::vector<std::string> rcpt = strs(v.get("rcpt"));
		std::string reply;
		const int rc = smtp ? smtp(v.str("from"), rcpt, text, reply) : 2;
		auto done = [&] { for (const char *e : {".json", ".eml", ".mail"}) ::unlink((base + e).c_str()); };
		const std::string src = v.str("src");
		if (rc == 0) { done(); mail_ev("sent", src, "", m.subject, "sent after waiting: " + reply); continue; }
		const int tries = int(v.num("tries")) + 1;
		if (rc == 1 || t - v.num("first") > mcfg_.retry_h * 3600) {
			bounce(src, m, rc == 1 ? "refused by the mail server: " + reply : "the mail server did not take it in " + std::to_string(int(mcfg_.retry_h)) + " h (last: " + reply + ")");
			done();
			continue;
		}
		const double wait = std::min(3600.0, 300.0 * double(1 << std::min(tries, 4)));
		put_file(base + ".json", "{\"src\":" + q(src) + ",\"from\":" + q(v.str("from")) + ",\"rcpt\":" + strs_json(rcpt) + ",\"first\":" +
		                             std::to_string((long long)v.num("first")) + ",\"next\":" + std::to_string((long long)(t + wait)) + ",\"tries\":" + std::to_string(tries) +
		                             ",\"last\":" + q(reply) + "}", 0600);
	}
}

bool Gateway::sender_in_ok(const std::string &call, const std::string &from, const std::vector<std::pair<std::string, std::string>> &hdr) const
{
	if (from.empty()) return false;
	auto it = mcfg_.allow_in.find(call);
	if (it != mcfg_.allow_in.end()) for (const std::string &p : it->second) if (wild_match(p, from)) return true;
	auto all = mcfg_.allow_in.find("*");
	if (all != mcfg_.allow_in.end()) for (const std::string &p : all->second) if (wild_match(p, from)) return true;
	if (mcfg_.allow_in_replies) {
		auto r = replies_.find(call);
		if (r != replies_.end() && r->second.count(lower(from))) return true;
	}
	if (mcfg_.allow_bounces) {
		const std::string local = lower(from.substr(0, from.find('@')));
		std::string ct;
		for (auto &h : hdr) if (h.first == "content-type") ct = lower(h.second);
		if ((local == "mailer-daemon" || local == "postmaster") && ct.compare(0, 16, "multipart/report") == 0) return true;
	}
	return false;
}

std::string Gateway::inbound(const std::string &raw, std::vector<std::string> &ids)
{
	MailMsg m;
	std::vector<std::pair<std::string, std::string>> hdr;
	std::string err;
	if (!mail_from_rfc5322(raw, m, hdr, err)) return "not a mail message: " + err;
	const std::string from = mail_addr_spec(m.from);
	// the stations it is for: CALL@domain or plus+CALL@domain, in any address header (the envelope's are added by the
	// delivering MTA: Delivered-To, X-Original-To, Envelope-To)
	std::vector<std::string> calls;
	for (auto &h : hdr) {
		if (h.first != "to" && h.first != "cc" && h.first != "delivered-to" && h.first != "x-original-to" && h.first != "envelope-to") continue;
		for (const std::string &a : mail_split_list(h.second)) {
			const std::string s = mail_addr_spec(a);
			if (s.empty()) continue;
			const size_t at = s.rfind('@');
			if (lower(s.substr(at + 1)) != mcfg_.domain) continue;
			std::string local = lower(s.substr(0, at));
			if (!mcfg_.plus.empty() && local.compare(0, mcfg_.plus.size() + 1, mcfg_.plus + "+") == 0) local = local.substr(mcfg_.plus.size() + 1);
			const std::string c = mail_call_of(local);
			if (!c.empty() && std::find(calls.begin(), calls.end(), c) == calls.end()) calls.push_back(c);
		}
	}
	if (calls.empty()) return "for no station (no CALL@" + mcfg_.domain + " among its recipients)";
	std::string why_all;
	for (const std::string &call : calls) {
		auto no = [&](const std::string &why) {
			why_all += std::string(why_all.empty() ? "" : "; ") + why;
			mail_ev("refused_in", from, call, m.subject, why);
		};
		if (call != me && (!nodes || (!nodes->routable(call) && nodes->call_view(call).members.empty()))) { no(call + " is not on the map here (no valid node record)"); continue; }
		if (!sender_in_ok(call, from, hdr)) { no((from.empty() ? std::string("a sender with no address") : from) + " may not mail " + call + " (not on its allow list)"); continue; }
		MailMsg r = m;
		r.bcc.clear();
		if (int64_t(r.body.size()) > mcfg_.max_in) {
			size_t cut = size_t(mcfg_.max_in);
			while (cut > 0 && ((unsigned char)r.body[cut] >> 6) == 2) cut--;   // (whole characters)
			r.notes.push_back("the text was cut at " + std::to_string(cut) + " of " + std::to_string(r.body.size()) + " bytes by the mail gateway " + me);
			r.body.resize(cut);
		}
		int64_t total = 0;
		for (const MailAttachment &a : r.att) total += int64_t(a.data.size());
		if (!r.att.empty() && total > mcfg_.in_attach_max) {
			const std::string hd = dir + "/mail/held/" + stamp(now()) + "-" + rand_hex(6);
			for (const MailAttachment &a : r.att) {
				put_file(hd + "/" + a.name, a.data, 0600);
				r.notes.push_back("attachment " + a.name + " (" + a.type + ", " + std::to_string(a.data.size()) + " bytes) not sent over the air: held at " + me +
				                  (mcfg_.in_attach_max > 0 ? " (attachments up to " + std::to_string(mcfg_.in_attach_max) + " bytes in all go on)" : ""));
			}
			r.att.clear();
		}
		if (call == me) {
			deliver_local(me, r, rand_hex(32), layout::inbox_dir(root, MAIL_TYPE, me));
			ids.push_back("local");
			continue;
		}
		std::string id;
		const std::string e = bundles ? bundles->submit(call, MAIL_TYPE, "", mail_encode(r), mcfg_.in_class, "", id) : "no bundle layer";
		if (!e.empty()) { no("not sent to " + call + ": " + e); continue; }
		ids.push_back(id);
		mail_ev("inbound", from, call, m.subject, "from the internet, on its way to " + call + (r.notes.empty() ? "" : " (" + r.notes[0] + (r.notes.size() > 1 ? ", ..." : "") + ")"));
	}
	return ids.empty() ? why_all : "";
}

void Gateway::poll_maildir()
{
	if (mcfg_.maildir.empty()) return;
	const std::string nd = mcfg_.maildir + "/new", cd = mcfg_.maildir + "/cur";
	for (const std::string &n : files_in(nd)) {
		const std::string p = nd + "/" + n;
		struct stat st;
		if (::stat(p.c_str(), &st) != 0) continue;
		std::string why;
		std::vector<std::string> ids;
		if (st.st_size > 25 * 1024 * 1024) why = "larger than 25 MB";
		else {
			std::string raw;
			if (!slurp(p, raw)) continue;
			why = inbound(raw, ids);
		}
		if (why.empty()) {
			Folder::mkpath(cd);
			const std::string to = cd + "/" + (n.find(":2,") == std::string::npos ? n + ":2,S" : n);
			if (std::rename(p.c_str(), to.c_str()) != 0) ::unlink(p.c_str());
		} else {
			const std::string rd = dir + "/mail/refused";
			Folder::mkpath(rd);
			std::rename(p.c_str(), (rd + "/" + n).c_str());
			put_file(rd + "/" + n + ".why", why + "\n");
			ev("info", "{\"text\":" + q("inbound mail " + n + " not forwarded: " + why + " (kept in " + rd + ")") + "}");
		}
	}
}

void Gateway::tick()
{
	const double t = now();
	if (opts.spacewx) {
		WxBulletin b;
		bool have = false;
		{
			std::lock_guard<std::mutex> g(m_);
			if (ready_) { b = next_; ready_ = false; have = true; }
		}
		if (have) {
			const bool due = pub_at_ <= 0 || t - pub_at_ >= opts.republish_s || (wx_material_change(pub_, b) && t - pub_at_ >= opts.change_s);
			if (due) publish(b);
		}
	}
	if (mail_on()) {
		if (t >= next_poll_) { next_poll_ = t + mcfg_.poll_s; poll_maildir(); }
		if (t >= next_spool_) { next_spool_ = t + 60; retry_spool(); }
	}
}

// ---------------------------------------------------------------- from this station, and the API

std::string Gateway::mail_send(MailMsg m, int prio, std::vector<std::string> &ids, int64_t ttl)
{
	if (!bundles) return "no call sign set";
	auto norm = [](std::vector<std::string> &l, std::string &err) {
		for (std::string &a : l) {
			a = trim(a);
			if (mail_is_internet(a)) continue;
			const std::string c = mail_call_of(a.size() && a.front() == '@' ? std::string() : a);
			if (c.empty()) { err = "not a call sign or an internet address: " + a; return; }
			a = c;
		}
	};
	std::string err;
	norm(m.to, err);
	norm(m.cc, err);
	norm(m.bcc, err);
	if (!err.empty()) return err;
	if (m.to.empty() && m.cc.empty() && m.bcc.empty()) return "no recipient";
	if (prio != 0 && prio != 3 && prio != 4 && prio != 5) return "class: 0, 3, 4 or 5";
	if (!mail_utf8_ok(m.subject) || !mail_utf8_ok(m.body)) return "the subject and the text must be UTF-8";
	m.date = int64_t(now());
	std::vector<std::string> calls;
	bool inet = false;
	for (const auto *l : {&m.to, &m.cc, &m.bcc})
		for (const std::string &a : *l) {
			if (mail_is_internet(a)) inet = true;
			else if (a != me && std::find(calls.begin(), calls.end(), a) == calls.end()) calls.push_back(a);
		}
	std::string why;
	for (const std::string &c : calls) {   // each station a copy (blind copies: only its own)
		MailMsg x = m;
		x.bcc.clear();
		if (std::find(m.bcc.begin(), m.bcc.end(), c) != m.bcc.end()) x.bcc = {c};
		std::string id;
		const std::string e = bundles->submit(c, MAIL_TYPE, "", mail_encode(x), prio, "", id, ttl);
		if (e.empty()) ids.push_back(id);
		else why += std::string(why.empty() ? "" : "; ") + c + ": " + e;
	}
	if (inet) {
		MailMsg x = m;
		x.bcc.clear();
		for (const std::string &a : m.bcc) if (mail_is_internet(a)) x.bcc.push_back(a);
		const std::string dst = std::string("@") + MAIL_INTERNET;
		if (bundles->labels.count(MAIL_INTERNET)) {   // this station is the gateway: straight out
			Bundle b;
			b.h.src = me;
			b.h.dst = {dst};
			b.h.type = MAIL_TYPE;
			b.h.created = m.date;
			b.h.id = rand_hex(32);
			b.payload = mail_encode(x);
			const std::string e = outbound(b, x);
			if (e.empty()) { ids.push_back(b.h.id); mail_ev("sent_here", me, dst, x.subject, bundles->handler_note); bundles->handler_note.clear(); }
			else why += std::string(why.empty() ? "" : "; ") + "the internet: " + e;
		} else {
			std::string id;
			const std::string e = bundles->submit(dst, MAIL_TYPE, "", mail_encode(x), prio, "", id, ttl);
			if (e.empty()) ids.push_back(id);
			else why += std::string(why.empty() ? "" : "; ") + "the internet: " + e;
		}
	}
	return ids.empty() ? (why.empty() ? std::string("nothing to send") : why) : why;
}

std::string Gateway::status_json() const
{
	std::string fetch_note;
	double fetch_at;
	{
		std::lock_guard<std::mutex> g(const_cast<std::mutex &>(m_));
		fetch_note = fetch_note_;
		fetch_at = fetch_at_;
	}
	const size_t spool = files_in(dir + "/mail/spool").size() / 3, refused = files_in(dir + "/mail/refused").size() / 2;
	std::string j = "{\"me\":" + q(me) + ",\"spacewx\":{\"on\":" + (opts.spacewx ? "true" : "false") + ",\"source\":" + q(opts.swpc) + ",\"fetched\":" +
	                std::to_string((long long)fetch_at) + ",\"problems\":" + q(fetch_note) + ",\"published\":" + std::to_string((long long)pub_at_) +
	                ",\"subscribed\":" + (bundles && bundles->groups.count(WX_LABEL) ? "true" : "false") + "}";
	j += ",\"mail\":{\"on\":" + std::string(mail_on() ? "true" : "false") + ",\"error\":" + q(opts.mail.empty() ? std::string() : mcfg_.err) + ",\"domain\":" + q(mcfg_.domain) +
	     ",\"smtp\":" + q(mcfg_.smtp) + ",\"maildir\":" + q(mcfg_.maildir) + ",\"allow\":" + strs_json(mcfg_.allow) + ",\"allow_any_known\":" +
	     (mcfg_.allow_any_known ? "true" : "false") + ",\"spooled\":" + std::to_string(spool) + ",\"refused_in\":" + std::to_string(refused) + "}}";
	return j;
}

std::string Gateway::request(const std::string &json, std::string &kind)
{
	jsonm::Value v;
	if (!jsonm::parse(json, v) || v.kind != jsonm::Value::OBJ) { kind = "gateway"; return "{\"ok\":false,\"error\":\"bad request\"}"; }
	const std::string op = v.str("op");
	auto spacewx = [&] {
		kind = "spacewx";
		return "{\"event\":\"current\",\"bulletin\":" + (wx_.t > 0 ? wx_.json() : std::string("null")) + ",\"gateway\":" + (opts.spacewx ? "true" : "false") +
		       ",\"subscribed\":" + (bundles && bundles->groups.count(WX_LABEL) ? "true" : "false") + "}";
	};
	if (op == "spacewx") return spacewx();
	if (op == "subscribe") {
		if (!bundles) { kind = "gateway"; return "{\"ok\":false,\"error\":\"no call sign set\"}"; }
		const bool on = v.get("on") && v.get("on")->kind == jsonm::Value::BOOL && v.get("on")->b;
		std::vector<std::string> l(bundles->labels.begin(), bundles->labels.end()), g;
		for (const std::string &x : bundles->groups) if (x != WX_LABEL) g.push_back(x);
		if (on) g.push_back(WX_LABEL);
		const std::string err = bundles->set_labels(l, &g);
		if (nodes) nodes->force_issue();
		if (!err.empty()) { kind = "gateway"; return "{\"ok\":false,\"error\":" + q(err) + "}"; }
		return spacewx();
	}
	if (op == "mail_send") {
		kind = "mail_result";
		MailMsg m;
		m.to = strs(v.get("to"));
		m.cc = strs(v.get("cc"));
		m.bcc = strs(v.get("bcc"));
		m.subject = v.str("subject");
		m.body = v.str("body", v.str("text"));
		m.in_reply_to = v.str("in_reply_to");
		std::vector<std::string> ids;
		const std::string err = mail_send(m, v.get("class") ? int(v.num("class")) : 4, ids);
		return "{\"ok\":" + std::string(ids.empty() ? "false" : "true") + ",\"error\":" + q(err) + ",\"ids\":" + strs_json(ids) + "}";
	}
	kind = "gateway";
	if (op == "spacewx_refresh") {
		if (!opts.spacewx) return "{\"ok\":false,\"error\":\"this station is not a space-weather gateway (--gw-spacewx)\"}";
		fetch_now();
		return status_json();
	}
	if (op == "status") return status_json();
	return "{\"ok\":false,\"error\":" + q("unknown gateway request " + op) + "}";
}

}  // namespace hfsync
