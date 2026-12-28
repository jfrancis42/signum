// beacon.cpp: station beacons (beacon.hpp, docs/md/beacons.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "beacon.hpp"
#include "transport.hpp"
#include "../knobs.hpp"

#include "os_compat.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <thread>

namespace signum::beacon {

// ---- the format ----------------------------------------------------------------------------------------------------
static const char *kHex = "0123456789ABCDEF";
static int hexval(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

std::string escape(const std::string &v)
{
	std::string o;
	o.reserve(v.size());
	for (char ch : v) {
		const unsigned char c = (unsigned char)ch;
		if (c == '%' || c == '|' || c < 0x20 || c >= 0x7F) { o += '%'; o += kHex[c >> 4]; o += kHex[c & 15]; }
		else o += ch;
	}
	return o;
}

std::string unescape(const std::string &v)
{
	std::string o;
	o.reserve(v.size());
	for (size_t i = 0; i < v.size(); i++) {
		if (v[i] == '%' && i + 2 < v.size() && hexval(v[i + 1]) >= 0 && hexval(v[i + 2]) >= 0) {
			o += char(hexval(v[i + 1]) << 4 | hexval(v[i + 2]));
			i += 2;
		} else o += v[i];   // (a '%' without two hex digits after it is kept as it is)
	}
	return o;
}

bool valid_key(const std::string &k)
{
	if (k.empty() || k.size() > kMaxKey || k[0] < 'a' || k[0] > 'z') return false;
	for (char c : k) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) return false;
	return true;
}

std::string encode(const Fields &f, int version)
{
	std::string o = std::string(kTag) + std::to_string(version);
	for (const auto &kv : f) {
		if (!valid_key(kv.first)) continue;
		const std::string one = "|" + kv.first + "=" + escape(kv.second.substr(0, kMaxValue));
		if (o.size() + one.size() > kMaxInfo) break;   // (the later fields are left out: they are in priority order)
		o += one;
	}
	return o;
}

Parsed parse(const std::string &info0)
{
	Parsed p;
	std::string info = info0;
	while (!info.empty() && (info.back() == '\r' || info.back() == '\n')) info.pop_back();   // (some TNCs end a frame with CR)
	const size_t tl = std::char_traits<char>::length(kTag);
	if (info.compare(0, tl, kTag) != 0) return p;
	size_t i = tl, d = 0;
	while (i < info.size() && std::isdigit((unsigned char)info[i]) && d < 4) { i++; d++; }
	if (d == 0 || (i < info.size() && info[i] != '|')) return p;   // (SGNBX..., SGNB12345: not this format)
	p.version = std::atoi(info.substr(tl, d).c_str());
	if (p.version < 1) return p;
	p.ok = true;
	while (i < info.size()) {   // at a '|'
		size_t j = info.find('|', i + 1);
		if (j == std::string::npos) j = info.size();
		const std::string seg = info.substr(i + 1, j - i - 1);
		i = j;
		if (seg.empty()) continue;   // (a trailing or a doubled '|')
		const size_t eq = seg.find('=');
		const std::string key = eq == std::string::npos ? "" : seg.substr(0, eq);
		if (!valid_key(key)) { p.bad++; continue; }
		const std::string val = unescape(seg.substr(eq + 1));
		bool seen = false;
		for (auto &kv : p.fields) if (kv.first == key) { kv.second = val; seen = true; }
		if (!seen) { if (p.fields.size() >= kMaxFields) { p.bad++; continue; } p.fields.emplace_back(key, val); }
	}
	return p;
}

bool foreign_dest(const std::string &dst)
{
	std::string b = dst.substr(0, dst.find('-'));
	for (char &c : b) c = char(std::toupper((unsigned char)c));
	return b == "BEACON" || b == "ID" || b == "CQ";
}

std::string display(const std::string &s)
{
	std::string o;
	for (size_t i = 0; i < s.size() && o.size() < 400; i++) {
		const unsigned char c = (unsigned char)s[i];
		if (c == '\r' || c == '\n') { o += ' '; continue; }
		if (c >= 0x20 && c < 0x7F) { o += char(c); continue; }
		if (c >= 0xC2 && c <= 0xF4) {   // a whole, valid UTF-8 sequence as it is
			const size_t n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
			bool ok = i + n <= s.size();
			for (size_t k = 1; ok && k < n; k++) ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
			if (ok && n == 3) { const unsigned char d = (unsigned char)s[i + 1]; ok = !(c == 0xE0 && d < 0xA0) && !(c == 0xED && d >= 0xA0); }
			if (ok && n == 4) { const unsigned char d = (unsigned char)s[i + 1]; ok = !(c == 0xF0 && d < 0x90) && !(c == 0xF4 && d >= 0x90); }
			if (ok) { o.append(s, i, n); i += n - 1; continue; }
		}
		o += "\\x"; o += kHex[c >> 4]; o += kHex[c & 15];
	}
	return o;
}

// ---- the scheduler -------------------------------------------------------------------------------------------------
Timing test_timing(Timing t)
{
	const char *k = SIGNUM_KNOB("SIGNUM_TEST_BEACON_INTERVAL_S");
	const double v = k ? std::atof(k) : 0;
	if (v > 0) { t.interval_s = v; t.dither_s = v / 10; t.first_lo = 1; t.first_hi = 3; }
	return t;
}

void Scheduler::start(double now)
{
	if (on_) return;
	on_ = true;
	draw_ = 0;
	next_ = now + uniform(timing.first_lo, timing.first_hi);
}

void Scheduler::retime(double now)
{
	if (!on_ || last_ < 0) return;   // (before the first beacon: the first one stays where it is)
	(void)now;
	next_ = last_ + timing.interval_s + draw_;   // (already past: due at once, sent when the channel is idle)
}

void Scheduler::sent(double now)
{
	last_ = now;
	n_++;
	draw_ = timing.dither_s > 0 ? uniform(-timing.dither_s, timing.dither_s) : 0;
	next_ = now + timing.interval_s + draw_;
}

// ---- the heard list --------------------------------------------------------------------------------------------------
const Heard *HeardList::add(const std::string &src, const std::string &dst, const std::string &info, const std::string &medium,
                            const std::string &via, double khz, bool has_snr, double snr, int64_t t)
{
	const Parsed p = parse(info);
	if (!p.ok && !foreign_dest(dst)) return nullptr;
	if (src.empty()) return nullptr;
	auto it = st.find(src);
	if (it == st.end()) {
		if (st.size() >= kMaxStations) {   // full: the one heard longest ago makes room
			auto old = st.begin();
			for (auto j = st.begin(); j != st.end(); ++j) if (j->second.last < old->second.last) old = j;
			st.erase(old);
		}
		it = st.emplace(src, Heard()).first;
		it->second.call = src;
		it->second.first = t;
	}
	Heard &h = it->second;
	h.last = t;
	h.count++;
	h.dst = dst;
	h.medium = medium;
	h.via = via;
	h.khz = khz;
	h.has_snr = has_snr;
	h.snr = snr;
	h.raw = info.substr(0, 1024);
	// A Signum beacon brings its fields; a foreign frame from a station that has sent Signum beacons too (its TNC's own ID,
	// say) counts as heard but leaves the fields of its last beacon
	if (p.ok) { h.signum = true; h.version = p.version; h.fields = p.fields; }
	h.times.push_back(t);
	while (!h.times.empty() && (h.times.front() < t - 86400 || h.times.size() > kMaxTimes)) h.times.pop_front();
	return &h;
}

int HeardList::expire(int64_t now)
{
	int n = 0;
	const double keep = expire_days * 86400.0;
	for (auto it = st.begin(); it != st.end();) {
		if (double(now - it->second.last) > keep) { it = st.erase(it); n++; continue; }
		auto &tm = it->second.times;
		while (!tm.empty() && tm.front() < now - 86400) tm.pop_front();
		++it;
	}
	return n;
}

static std::string fields_json(const Fields &f, bool escaped)
{
	std::string j = "[";
	for (const auto &kv : f) j += (j.size() > 1 ? "," : "") + std::string("[") + jsonm::quote(kv.first) + "," + jsonm::quote(escaped ? escape(kv.second) : kv.second) + "]";
	return j + "]";
}

static std::string times_json(const std::deque<int64_t> &t)
{
	std::string j = "[";
	for (int64_t x : t) j += (j.size() > 1 ? "," : "") + std::to_string((long long)x);
	return j + "]";
}

static std::string numj(double v, int prec)
{
	char b[48];
	std::snprintf(b, sizeof b, "%.*f", prec, v);
	return b;
}

std::string HeardList::file_json() const
{
	std::string j = "{\"format\":\"signum-beacons\",\"version\":1,\"stations\":[";
	bool first = true;
	for (const auto &kv : st) {
		const Heard &h = kv.second;
		j += std::string(first ? "\n " : ",\n ") + "{\"call\":" + jsonm::quote(h.call) + ",\"signum\":" + (h.signum ? "true" : "false") +
		     ",\"ver\":" + std::to_string(h.version) + ",\"first\":" + std::to_string((long long)h.first) + ",\"last\":" + std::to_string((long long)h.last) +
		     ",\"count\":" + std::to_string(h.count) + ",\"dst\":" + jsonm::quote(h.dst) + ",\"medium\":" + jsonm::quote(h.medium) +
		     ",\"via\":" + jsonm::quote(h.via) + ",\"khz\":" + numj(h.khz, 3) + ",\"snr\":" + (h.has_snr ? numj(h.snr, 1) : std::string("null")) +
		     ",\"fields\":" + fields_json(h.fields, true) + ",\"raw\":" + jsonm::quote(escape(h.raw)) + ",\"times\":" + times_json(h.times) + "}";
		first = false;
	}
	return j + "\n]}\n";
}

bool HeardList::from_file(const std::string &text, std::string &why)
{
	jsonm::Value v;
	if (!jsonm::parse(text, v) || v.kind != jsonm::Value::OBJ) { why = "not JSON"; return false; }
	if (v.str("format") != "signum-beacons") { why = "not a beacon list (format)"; return false; }
	if (v.num("version") != 1) { why = "beacon list version " + numj(v.num("version"), 0) + " (this program reads 1)"; return false; }
	const jsonm::Value *a = v.get("stations");
	if (!a || a->kind != jsonm::Value::ARR) { why = "no stations"; return false; }
	std::map<std::string, Heard> out;
	for (const jsonm::Value &e : a->a) {
		if (e.kind != jsonm::Value::OBJ || e.str("call").empty()) continue;
		Heard h;
		h.call = e.str("call");
		const jsonm::Value *sg = e.get("signum");
		h.signum = sg && sg->kind == jsonm::Value::BOOL && sg->b;
		h.version = int(e.num("ver"));
		h.first = int64_t(e.num("first"));
		h.last = int64_t(e.num("last"));
		h.count = long(e.num("count"));
		h.dst = e.str("dst");
		h.medium = e.str("medium");
		h.via = e.str("via");
		h.khz = e.num("khz");
		const jsonm::Value *sn = e.get("snr");
		h.has_snr = sn && sn->kind == jsonm::Value::NUM;
		h.snr = h.has_snr ? sn->n : 0;
		if (const jsonm::Value *f = e.get("fields"); f && f->kind == jsonm::Value::ARR)
			for (const jsonm::Value &p : f->a)
				if (p.kind == jsonm::Value::ARR && p.a.size() == 2 && p.a[0].kind == jsonm::Value::STR && p.a[1].kind == jsonm::Value::STR && valid_key(p.a[0].s))
					h.fields.emplace_back(p.a[0].s, unescape(p.a[1].s));
		h.raw = unescape(e.str("raw"));
		if (const jsonm::Value *t = e.get("times"); t && t->kind == jsonm::Value::ARR)
			for (const jsonm::Value &x : t->a) if (x.kind == jsonm::Value::NUM && h.times.size() < kMaxTimes) h.times.push_back(int64_t(x.n));
		out[h.call] = std::move(h);
	}
	st.swap(out);
	return true;
}

std::string HeardList::entry_json(const Heard &h, int64_t now)
{
	std::string fl;
	for (const auto &kv : h.fields) if (kv.first == "fl") fl = kv.second;
	return "{\"call\":" + jsonm::quote(h.call) + ",\"signum\":" + (h.signum ? "true" : "false") + ",\"version\":" + std::to_string(h.version) +
	       ",\"first\":" + std::to_string((long long)h.first) + ",\"last\":" + std::to_string((long long)h.last) +
	       ",\"age_s\":" + std::to_string((long long)(now - h.last)) + ",\"count\":" + std::to_string(h.count) + ",\"dst\":" + jsonm::quote(h.dst) +
	       ",\"medium\":" + jsonm::quote(h.medium) + ",\"via\":" + jsonm::quote(h.via) + ",\"khz\":" + (h.khz > 0 ? numj(h.khz, 3) : std::string("null")) +
	       ",\"snr\":" + (h.has_snr ? numj(h.snr, 1) : std::string("null")) + ",\"flags\":" + jsonm::quote(fl) +
	       ",\"fields\":" + fields_json(h.fields, false) + ",\"text\":" + jsonm::quote(display(h.raw)) + ",\"times\":" + times_json(h.times) + "}";
}

std::string HeardList::json(int64_t now) const
{
	std::vector<const Heard *> v;
	for (const auto &kv : st) v.push_back(&kv.second);
	std::sort(v.begin(), v.end(), [](const Heard *a, const Heard *b) { return a->last != b->last ? a->last > b->last : a->call < b->call; });
	std::string j = "[";
	for (const Heard *h : v) j += (j.size() > 1 ? "," : "") + entry_json(*h, now);
	return j + "]";
}

// ---- the service -----------------------------------------------------------------------------------------------------
// The file is written by a thread of its own: the station's loop hands the text over (try_lock: it never waits) and the
// writer puts it in place (a temporary file, then rename)
struct Service::Writer {
	std::mutex m;
	std::condition_variable cv;
	std::string path, text;
	bool have = false, stop = false;
	std::thread th;
	Writer() { th = std::thread([this] { run(); }); }
	~Writer() { finish(); }
	static void write(const std::string &p, const std::string &t)
	{
		const size_t sl = p.rfind('/');
		if (sl != std::string::npos) for (size_t i = 1; i <= sl; i++) if (i == sl || p[i] == '/') ::mkdir(p.substr(0, i).c_str(), 0700);
		const std::string tmp = p + ".~" + std::to_string(::getpid());
		FILE *f = std::fopen(tmp.c_str(), "wb");
		if (!f) return;
		const bool ok = std::fwrite(t.data(), 1, t.size(), f) == t.size();
		if (std::fclose(f) != 0 || !ok) { ::unlink(tmp.c_str()); return; }
		os::rename(tmp.c_str(), p.c_str());
	}
	void run()
	{
		std::unique_lock<std::mutex> g(m);
		for (;;) {
			cv.wait(g, [this] { return have || stop; });
			if (have) {
				const std::string p = path, t = text;
				have = false;
				g.unlock();
				write(p, t);
				g.lock();
			}
			if (stop && !have) return;
		}
	}
	bool put(const std::string &p, const std::string &t)   // false: the writer is busy, try again later
	{
		std::unique_lock<std::mutex> g(m, std::try_to_lock);
		if (!g.owns_lock()) return false;
		path = p; text = t; have = true;
		cv.notify_all();
		return true;
	}
	void finish()
	{
		{ std::lock_guard<std::mutex> g(m); if (stop) return; stop = true; }
		cv.notify_all();
		if (th.joinable()) th.join();
	}
};

Service::Service() = default;
Service::~Service() { stop(); }

int64_t Service::unix_now() const { return wall ? wall() : int64_t(std::time(nullptr)); }

Timing Service::timing() const
{
	Timing t;
	t.interval_s = interval_min * 60.0;
	return test_timing(t);
}

void Service::load()
{
	if (path.empty()) return;
	FILE *f = std::fopen(path.c_str(), "rb");
	if (!f) return;
	std::string text;
	char b[8192];
	size_t n;
	while ((n = std::fread(b, 1, sizeof b, f)) > 0 && text.size() < 16 * 1024 * 1024) text.append(b, n);
	std::fclose(f);
	std::string why;
	if (!heard.from_file(text, why)) { say("beacons: " + path + ": " + why + " (the heard list starts empty; the file is replaced at the next save)"); return; }
	const int gone = heard.expire(unix_now());
	say("beacons: " + std::to_string(heard.st.size()) + " station(s) heard before (" + path + ")" + (gone ? ", " + std::to_string(gone) + " expired" : ""));
}

void Service::save_soon(double now, bool force)
{
	if (path.empty() || (!dirty_ && !force)) return;
	if (!w_) w_.reset(new Writer);
	if (w_->put(path, heard.file_json())) { dirty_ = false; t_saved_ = now; }
}

void Service::stop()
{
	if (w_) { w_->finish(); w_.reset(); }   // (a save handed over is written first)
	if (dirty_ && !path.empty()) { Writer::write(path, heard.file_json()); dirty_ = false; }
}

void Service::attach(const std::vector<std::unique_ptr<transport::Adapter>> &ads, double now)
{
	senders_.clear();
	for (const auto &a : ads) {
		if (a->beacon_medium().empty()) continue;
		auto s = std::make_unique<Sender>();
		s->ad = a.get();
		s->sch.timing = timing();
		if (enabled) s->sch.start(now);
		transport::Adapter *ad = a.get();
		ad->on_ui = [this, ad](const transport::Adapter::UiFrame &f) { heard_frame(*ad, f.dst, f.src, f.info, f.has_snr, f.snr); };
		senders_.push_back(std::move(s));
	}
	now_ = now;
	t_expire_ = now;
}

std::string Service::payload() const
{
	Fields f;
	f.emplace_back("call", mycall ? mycall() : std::string());
	if (!sw.empty()) f.emplace_back("sw", sw);
	if (!station.empty()) f.emplace_back("fl", station);
	return encode(f);
}

void Service::heard_frame(const transport::Adapter &a, const std::string &dst, const std::string &src, const std::string &info, bool has_snr, double snr)
{
	const std::string me = a.beacon_call();
	if (!me.empty() && src == me) return;   // (our own frame, echoed by the modem)
	const bool fresh = heard.st.find(src) == heard.st.end();
	const Heard *h = heard.add(src, dst, info, a.beacon_medium(), a.name(), a.freq_khz, has_snr, snr, unix_now());
	if (!h) return;
	dirty_ = true;
	if (fresh) say("beacon: " + src + " heard for the first time (" + (h->signum ? "Signum beacon" : "a " + dst + " frame, not Signum's") + ", " + a.name() + ")");
	if (emit) emit("heard", HeardList::entry_json(*h, unix_now()));
}

void Service::set_enabled(bool on, double now)
{
	if (on == enabled) return;
	enabled = on;
	for (auto &s : senders_) {
		s->sch.timing = timing();
		if (on) s->sch.start(now); else s->sch.stop();
		s->why.clear();
		s->t_due = 0;
	}
	say(std::string("beacons ") + (on ? "on: every " + std::to_string(interval_min) + " min +/- up to 3 min, the first in a few seconds" : "off"));
	if (emit) emit("state", state_json(now));
}

std::string Service::set_interval(int min, double now)
{
	if (!interval_ok(min)) return "the beacon interval is " + std::to_string(kMinInterval) + " to " + std::to_string(kMaxInterval) + " minutes";
	if (min == interval_min) return "";
	interval_min = min;
	for (auto &s : senders_) { s->sch.timing = timing(); s->sch.retime(now); }
	say("beacon interval " + std::to_string(min) + " min");
	if (emit) emit("state", state_json(now));
	return "";
}

void Service::pump(double now)
{
	now_ = now;
	if (now - t_expire_ >= 60) {
		t_expire_ = now;
		if (heard.expire(unix_now()) > 0) dirty_ = true;
	}
	if (enabled) {
		const std::string call = mycall ? mycall() : std::string();
		for (auto &s : senders_) {
			if (!s->sch.due(now)) continue;
			std::string why;
			if (call.empty() || call == "N0CALL") why = "no call sign set (--call)";
			else if (!s->ad->beacon_idle(now, why)) {}
			else {
				std::string err;
				const std::string p = payload();
				if (s->ad->send_beacon(kDest, p, err)) {
					const double waited = s->t_due > 0 ? now - s->t_due : 0;
					s->sch.sent(now);
					s->last_wall = unix_now();
					s->last_err.clear();
					say("beacon sent through " + s->ad->name() + (waited >= 1 ? " (it waited " + numj(waited, 0) + " s: " + s->why + ")" : "") + ": " + p);
					s->why.clear();
					s->t_due = 0;
					if (emit) emit("sent", "{\"modem\":" + jsonm::quote(s->ad->name()) + ",\"medium\":" + jsonm::quote(s->ad->beacon_medium()) +
					                       ",\"t\":" + std::to_string((long long)s->last_wall) + ",\"payload\":" + jsonm::quote(p) +
					                       ",\"waited_s\":" + numj(waited, 0) + ",\"next_in_s\":" + numj(s->sch.next() - now, 0) + "}");
					continue;
				}
				why = err;
			}
			if (s->t_due == 0) s->t_due = now;
			if (why != s->why) { s->why = why; say("beacon through " + s->ad->name() + " waits: " + why); }
		}
	}
	if (dirty_ && now - t_saved_ >= 30) save_soon(now);
}

std::string Service::state_json(double now) const
{
	const int64_t un = unix_now();
	const Timing tm = timing();
	std::string s = "[";
	for (const auto &x : senders_) {
		s += (s.size() > 1 ? "," : "") + std::string("{\"modem\":") + jsonm::quote(x->ad->name()) + ",\"medium\":" + jsonm::quote(x->ad->beacon_medium()) +
		     ",\"call\":" + jsonm::quote(x->ad->beacon_call()) + ",\"khz\":" + (x->ad->freq_khz > 0 ? numj(x->ad->freq_khz, 3) : std::string("null")) +
		     ",\"sent\":" + std::to_string(x->sch.count()) + ",\"last_sent\":" + (x->last_wall ? std::to_string((long long)x->last_wall) : std::string("null")) +
		     ",\"next_in_s\":" + (enabled && x->sch.on() ? numj(std::max(0.0, x->sch.next() - now), 0) : std::string("null")) +
		     ",\"dither_s\":" + numj(x->sch.last_draw(), 0) + ",\"waiting\":" + (x->why.empty() ? std::string("null") : jsonm::quote(x->why)) +
		     ",\"waiting_s\":" + (x->t_due > 0 ? numj(now - x->t_due, 0) : std::string("null")) + "}";
	}
	s += "]";
	return "{\"on\":" + std::string(enabled ? "true" : "false") + ",\"interval_min\":" + std::to_string(interval_min) +
	       ",\"dither_min\":3,\"interval_s\":" + numj(tm.interval_s, 0) + ",\"dither_s\":" + numj(tm.dither_s, 0) +
	       ",\"test_interval\":" + (tm.interval_s != interval_min * 60.0 ? "true" : "false") +
	       ",\"expire_days\":" + numj(heard.expire_days, 0) + ",\"map_hours\":" + numj(map_hours, 2) + ",\"station\":" + jsonm::quote(station) +
	       ",\"payload\":" + jsonm::quote(payload()) + ",\"now\":" + std::to_string((long long)un) + ",\"senders\":" + s + ",\"stations\":" + heard.json(un) + "}";
}

bool Service::request(const std::string &type, const jsonm::Value &v, std::string &reply, double now)
{
	auto ok = [&](const std::string &text) { reply = "\"ok\":true,\"text\":" + jsonm::quote(text) + ",\"beacon\":" + state_json(now); };
	auto bad = [&](const std::string &text) { reply = "\"ok\":false,\"text\":" + jsonm::quote(text) + ",\"beacon\":" + state_json(now); };
	if (type == "beacon_state") { ok(""); return true; }
	if (type == "beacon_set") {   // {on?, interval_min?, expire_days?, map_hours?, station?}: what is given, all checked first
		const jsonm::Value *on = v.get("on"), *iv = v.get("interval_min"), *ex = v.get("expire_days"), *mh = v.get("map_hours"), *st = v.get("station");
		if (iv && (iv->kind != jsonm::Value::NUM || iv->n != double(int(iv->n)) || !interval_ok(int(iv->n)))) { bad("interval_min: 15 to 60 (minutes)"); return true; }
		if (ex && (ex->kind != jsonm::Value::NUM || ex->n < 1 || ex->n > 3650)) { bad("expire_days: 1 to 3650"); return true; }
		if (mh && (mh->kind != jsonm::Value::NUM || mh->n < 0.1 || mh->n > 24 * 3650)) { bad("map_hours: 0.1 or more"); return true; }
		if (st && (st->kind != jsonm::Value::STR || !(st->s.empty() || st->s == "none" || st->s == "fixed" || st->s == "portable" || st->s == "mobile"))) { bad("station: fixed, portable, mobile or none"); return true; }
		if (on && on->kind != jsonm::Value::BOOL) { bad("on: true or false"); return true; }
		if (iv) set_interval(int(iv->n), now);
		if (ex) { heard.expire_days = ex->n; if (heard.expire(unix_now()) > 0) dirty_ = true; }
		if (mh) map_hours = mh->n;
		if (st) station = st->s == "none" ? "" : st->s;
		if (on) set_enabled(on->b, now);
		if (emit) emit("state", state_json(now));
		ok(enabled ? "beacons on (every " + std::to_string(interval_min) + " min)" : "beacons off");
		return true;
	}
	if (type == "beacon_forget") {   // {call} or {all: true}: from the heard list
		const jsonm::Value *all = v.get("all");
		if (all && all->kind == jsonm::Value::BOOL && all->b) { const size_t n = heard.st.size(); heard.st.clear(); dirty_ = true; save_soon(now, true); ok(std::to_string(n) + " station(s) forgotten"); return true; }
		std::string c = v.str("call");
		for (char &x : c) x = char(std::toupper((unsigned char)x));
		if (!heard.st.erase(c)) { bad("not in the heard list: " + c); return true; }
		dirty_ = true;
		save_soon(now, true);
		ok(c + " forgotten");
		return true;
	}
	return false;
}

std::string Service::console(const std::string &arg0, double now)
{
	std::string arg = arg0;
	while (!arg.empty() && arg.back() == ' ') arg.pop_back();
	std::string w = arg.substr(0, arg.find(' ')), rest = arg.find(' ') == std::string::npos ? "" : arg.substr(arg.find(' ') + 1);
	for (char &c : w) c = char(std::toupper((unsigned char)c));
	const int64_t un = unix_now();
	if (w == "ON" || w == "OFF") { set_enabled(w == "ON", now); w.clear(); }
	else if (w == "INTERVAL") {
		const int m = std::atoi(rest.c_str());
		const std::string e = set_interval(m, now);
		if (!e.empty()) return "*** BEACON: " + e + "\r\n";
		w.clear();
	} else if (w == "LIST") {
		std::vector<const Heard *> v;
		for (const auto &kv : heard.st) v.push_back(&kv.second);
		std::sort(v.begin(), v.end(), [](const Heard *a, const Heard *b) { return a->last > b->last; });
		std::string o = "Heard beacons: " + std::to_string(v.size()) + "\r\n";
		for (const Heard *h : v) {
			const long long age = (long long)(un - h->last);
			char b[64];
			if (age < 5400) std::snprintf(b, sizeof b, "%lld min", age / 60); else if (age < 172800) std::snprintf(b, sizeof b, "%lld h", age / 3600); else std::snprintf(b, sizeof b, "%lld d", age / 86400);
			std::string meta;
			if (h->signum) for (const auto &kv : h->fields) meta += (meta.empty() ? "" : " ") + kv.first + "=" + display(kv.second);
			else meta = "(not Signum) " + display(h->raw);
			o += h->call + "  " + b + " ago  x" + std::to_string(h->count) + "  " + h->medium + (h->khz > 0 ? " " + numj(h->khz, 3) + " kHz" : "") + "  " + meta.substr(0, 160) + "\r\n";
		}
		return o;
	} else if (!w.empty() && w != "STATUS") return "*** BEACON: BEACON [ON|OFF|INTERVAL MIN|LIST|STATUS]\r\n";
	std::string o = std::string("Beacons: ") + (enabled ? "on" : "off") + ", every " + std::to_string(interval_min) + " min +/- up to 3 min; " +
	                std::to_string(heard.st.size()) + " station(s) heard\r\n";
	o += "Payload: " + payload() + "\r\n";
	if (senders_.empty()) o += "No modem here can send a beacon (packet through --kiss-modem or --agw; VARA FM / XARA FM with kiss= on --vara-modem)\r\n";
	for (const auto &x : senders_)
		o += "  " + x->ad->name() + ": " + std::to_string(x->sch.count()) + " sent" +
		     (enabled && x->sch.on() ? ", next in " + numj(std::max(0.0, x->sch.next() - now), 0) + " s" : "") + (x->why.empty() ? "" : " (waits: " + x->why + ")") + "\r\n";
	return o;
}

}  // namespace signum::beacon
