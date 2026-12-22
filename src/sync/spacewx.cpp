// spacewx.cpp: the space-weather bulletin (spacewx.hpp, docs/md/gateways.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "spacewx.hpp"
#include "../util/json_mini.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>

namespace hfsync {

namespace {

constexpr int64_t WX_EPOCH = 1767225600;   // 2026-01-01 00:00 UTC (bundle format 2's)
const char *WX_SIGN_CTX = "signum-wx-v1\n";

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
std::string u16(int v) { std::string o; o += char((v >> 8) & 0xFF); o += char(v & 0xFF); return o; }
int clampi(double v, int lo, int hi) { return int(std::max<double>(lo, std::min<double>(hi, std::lround(v)))); }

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

std::string kp_text(int k3)
{
	char b[16];
	std::snprintf(b, sizeof b, "%.2f", k3 / 3.0);
	std::string s = b;   // 2.33, 2.67, 3.00 -> "3"
	if (s.size() > 3 && s.compare(s.size() - 3, 3, ".00") == 0) s.resize(s.size() - 3);
	return s;
}

double num_of(const jsonm::Value *v)
{
	if (!v) return NAN;
	if (v->kind == jsonm::Value::NUM) return v->n;
	if (v->kind == jsonm::Value::STR && !v->s.empty()) { char *e = nullptr; const double d = std::strtod(v->s.c_str(), &e); return e && *e == 0 ? d : NAN; }
	return NAN;
}

std::string age_text(int min)
{
	if (min < 90) return std::to_string(min) + " min ago";
	return std::to_string((min + 30) / 60) + " h ago";
}

}  // namespace

int64_t wx_parse_time(const std::string &s)
{
	int Y, M, D, h = 0, m = 0, sec = 0;
	if (std::sscanf(s.c_str(), "%d-%d-%d%*[T ]%d:%d:%d", &Y, &M, &D, &h, &m, &sec) < 3) return 0;
	if (Y < 2000 || M < 1 || M > 12 || D < 1 || D > 31) return 0;
	std::tm t{};
	t.tm_year = Y - 1900;
	t.tm_mon = M - 1;
	t.tm_mday = D;
	t.tm_hour = h;
	t.tm_min = m;
	t.tm_sec = sec;
	return int64_t(timegm(&t));
}

int wx_xray_code(double flux)
{
	if (!(flux > 0) || !std::isfinite(flux)) return -1;
	int l = int(std::floor(std::log10(flux))) + 8;   // 1e-8 A, 1e-7 B, 1e-6 C, 1e-5 M, 1e-4 X
	if (l < 0) return 0;                              // below A1.0: A0.x
	if (l > 4) l = 4;
	const double mag = flux / std::pow(10.0, l - 8);
	int m10 = clampi(mag * 10, 0, 8191);
	if (m10 >= 100 && l < 4) { l++; m10 = clampi(flux / std::pow(10.0, l - 8) * 10, 0, 8191); }   // (9.96 rounds to 10.0: the next letter)
	return (l << 13) | m10;
}

int wx_xray_code(const std::string &c)
{
	static const char *L = "ABCMX";
	if (c.size() < 2) return -1;
	const char *p = std::strchr(L, std::toupper((unsigned char)c[0]));
	if (!p || !*p) return -1;
	char *e = nullptr;
	const double mag = std::strtod(c.c_str() + 1, &e);
	if (e == c.c_str() + 1 || !(mag >= 0)) return -1;
	return (int(p - L) << 13) | clampi(mag * 10, 0, 8191);
}

std::string wx_xray_text(int code)
{
	if (code < 0) return "";
	static const char *L = "ABCMX??";
	char b[24];
	std::snprintf(b, sizeof b, "%c%.1f", L[std::min(6, code >> 13)], (code & 8191) / 10.0);
	return b;
}

std::string wx_alert_text(const std::string &c)
{
	if (c.size() != 6) return "";
	const std::string k = c.substr(0, 3), w = c.substr(3);
	const std::string kind = k == "ALT" ? "alert" : k == "WAR" ? "warning" : k == "WAT" ? "watch" : k == "SUM" ? "summary" : "";
	if (kind.empty()) return "";
	auto digit = [](char x) { return x >= '0' && x <= '9'; };
	if (w[0] == 'K' && digit(w[1]) && digit(w[2])) {   // K04..K09: geomagnetic K-index of n (K05 = G1 ... K09 = G5)
		const int n = (w[1] - '0') * 10 + (w[2] - '0');
		std::string g = n >= 5 ? " (G" + std::to_string(n - 4) + ")" : "";
		return kind + ": Kp " + std::to_string(n) + (k == "WAR" ? " expected" : "") + g;
	}
	if (w[0] == 'A' && digit(w[1]) && digit(w[2])) {   // WATA20/30/50/99: geomagnetic storm G1/G2/G3/G4+ predicted
		const int n = (w[1] - '0') * 10 + (w[2] - '0');
		const char *g = n == 20 ? "G1" : n == 30 ? "G2" : n == 50 ? "G3" : n == 99 ? "G4 or more" : nullptr;
		if (g) return kind + ": geomagnetic storm " + g + " predicted";
	}
	if (w == "XMF") return kind + ": X-ray flux above M5 (R2)";
	if (w == "XM5") return kind + ": X-ray flare M5 or more (R2)";
	if (w[0] == 'X' && digit(w[1]) && digit(w[2])) return kind + ": X-ray flare X" + std::to_string((w[1] - '0') * 10 + (w[2] - '0')) + " or more";
	if (w == "PX1") return kind + ": protons 10 MeV above 10 pfu (S1)";
	if (w == "PX2") return kind + ": protons 10 MeV above 100 pfu (S2)";
	if (w == "PX3") return kind + ": protons 10 MeV above 1000 pfu (S3)";
	if (w == "PC0") return kind + ": protons 100 MeV above 1 pfu";
	if (w == "EF3") return kind + ": electrons 2 MeV above 1000 pfu";
	if (w == "TP2") return kind + ": type II radio emission (a CME is likely)";
	if (w == "TP4") return kind + ": type IV radio emission";
	if (w == "SUD" || w == "SUI") return kind + ": geomagnetic sudden impulse";
	if (w == "10R") return kind + ": 10 cm radio burst";
	return "";
}

// ---------------------------------------------------------------- encoding

std::string wx_body(const WxBulletin &b, int format)
{
	std::string o;
	o += char(format);
	const uint32_t t = uint32_t(std::max<int64_t>(0, b.t - WX_EPOCH));
	o += char(t >> 24); o += char(t >> 16); o += char(t >> 8); o += char(t);
	if (b.sfi >= 0) tag(o, 1, var(uint64_t(b.sfi)));
	if (b.kp3 >= 0) tag(o, 2, std::string(1, char(b.kp3)) + var(uint64_t(std::max(0, b.kp_age_min))));
	if (b.kpmax3 >= 0) tag(o, 3, std::string(1, char(b.kpmax3)));
	if (b.a >= 0) tag(o, 4, var(uint64_t(b.a)));
	if (b.xray >= 0) tag(o, 5, u16(b.xray));
	if (b.flare >= 0) tag(o, 6, u16(b.flare) + var(uint64_t(std::max(0, b.flare_age_min))));
	if (b.r >= 0 || b.s >= 0 || b.g >= 0) tag(o, 7, u16((std::max(0, b.r) & 7) | ((std::max(0, b.s) & 7) << 3) | ((std::max(0, b.g) & 7) << 6)));
	if (b.wind >= 0) tag(o, 8, var(uint64_t(b.wind)));
	for (const WxAlert &a : b.alerts) {
		if (a.code.empty() || a.code.size() > 32) continue;
		tag(o, 9, std::string(1, char(a.code.size())) + a.code + var(uint64_t(std::max(0, a.age_min))));
	}
	return o;
}

std::string wx_encode(const WxBulletin &b, const std::string &src, const ed25519::Seed &seed, const ed25519::Pub &pub)
{
	const std::string body = wx_body(b);
	const ed25519::Sig s = ed25519::sign(seed, pub, WX_SIGN_CTX + src + "\n" + body);
	return body + std::string(reinterpret_cast<const char *>(s.data()), s.size());
}

std::string wx_encode_unsigned(const WxBulletin &b) { return wx_body(b, WX_FORMAT_UNSIGNED); }

bool wx_verify(const std::string &p, const std::string &src, const ed25519::Pub &pub)
{
	if (p.size() < 5 + 64 || (unsigned char)p[0] != WX_FORMAT) return false;
	ed25519::Sig s;
	std::memcpy(s.data(), p.data() + p.size() - 64, 64);
	return ed25519::verify(pub, WX_SIGN_CTX + src + "\n" + p.substr(0, p.size() - 64), s);
}

bool wx_decode(const std::string &p, WxBulletin &b, std::string &err)
{
	b = WxBulletin{};
	if (p.size() < 5) { err = "too short for a bulletin"; return false; }
	if ((unsigned char)p[0] != WX_FORMAT && (unsigned char)p[0] != WX_FORMAT_UNSIGNED) { err = "bulletin format " + std::to_string((unsigned char)p[0]) + " is not known here"; return false; }
	b.is_signed = (unsigned char)p[0] == WX_FORMAT;
	if (b.is_signed && p.size() < 5 + 64) { err = "too short for a bulletin"; return false; }
	b.t = WX_EPOCH + ((int64_t((unsigned char)p[1]) << 24) | (int64_t((unsigned char)p[2]) << 16) | (int64_t((unsigned char)p[3]) << 8) | int64_t((unsigned char)p[4]));
	const size_t end = p.size() - (b.is_signed ? 64 : 0);
	size_t i = 5;
	while (i < end) {
		uint64_t t, n;
		if (!get_var(p, i, end, t) || !get_var(p, i, end, n) || n > end - i) { err = "a damaged tag"; return false; }
		const std::string v = p.substr(i, size_t(n));
		i += size_t(n);
		size_t j = 0;
		uint64_t x = 0;
		auto u16at = [&](size_t k) { return v.size() >= k + 2 ? (int((unsigned char)v[k]) << 8) | int((unsigned char)v[k + 1]) : -1; };
		switch (t) {
		case 1: if (get_var(v, j, v.size(), x)) b.sfi = int(std::min<uint64_t>(x, 100000)); break;
		case 2: if (!v.empty()) { b.kp3 = (unsigned char)v[0]; j = 1; if (get_var(v, j, v.size(), x)) b.kp_age_min = int(std::min<uint64_t>(x, 1u << 20)); } break;
		case 3: if (!v.empty()) b.kpmax3 = (unsigned char)v[0]; break;
		case 4: if (get_var(v, j, v.size(), x)) b.a = int(std::min<uint64_t>(x, 100000)); break;
		case 5: b.xray = u16at(0); break;
		case 6: b.flare = u16at(0); j = 2; if (b.flare >= 0 && get_var(v, j, v.size(), x)) b.flare_age_min = int(std::min<uint64_t>(x, 1u << 20)); break;
		case 7: { const int s = u16at(0); if (s >= 0) { b.r = s & 7; b.s = (s >> 3) & 7; b.g = (s >> 6) & 7; } break; }
		case 8: if (get_var(v, j, v.size(), x)) b.wind = int(std::min<uint64_t>(x, 100000)); break;
		case 9: {
			if (v.empty()) break;
			const size_t n8 = (unsigned char)v[0];
			if (n8 + 1 > v.size()) break;
			WxAlert a;
			a.code = v.substr(1, n8);
			j = 1 + n8;
			if (get_var(v, j, v.size(), x)) a.age_min = int(std::min<uint64_t>(x, 1u << 20));
			b.alerts.push_back(a);
			break;
		}
		default: break;   // a newer station's tag: skipped
		}
	}
	if (b.kp3 > 27) b.kp3 = -1;
	if (b.kpmax3 > 27) b.kpmax3 = -1;
	return true;
}

// ---------------------------------------------------------------- reading

std::string WxBulletin::text() const
{
	std::vector<std::string> p;
	if (sfi >= 0) p.push_back("SFI " + std::to_string(sfi));
	if (kp3 >= 0) p.push_back("Kp " + kp_text(kp3) + (kpmax3 >= 0 ? " (24 h max " + kp_text(kpmax3) + ")" : ""));
	else if (kpmax3 >= 0) p.push_back("Kp 24 h max " + kp_text(kpmax3));
	if (a >= 0) p.push_back("A " + std::to_string(a));
	if (xray >= 0) p.push_back("X-ray " + wx_xray_text(xray));
	if (flare >= 0) p.push_back("last flare " + wx_xray_text(flare) + " " + age_text(flare_age_min));
	if (r >= 0) p.push_back("R" + std::to_string(r) + " S" + std::to_string(std::max(0, s)) + " G" + std::to_string(std::max(0, g)));
	if (wind >= 0) p.push_back("wind " + std::to_string(wind) + " km/s");
	std::string o;
	for (size_t i = 0; i < p.size(); i++) o += (i ? ", " : "") + p[i];
	return o.empty() ? "no data" : o;
}

std::string WxBulletin::json() const
{
	char b[96];
	std::string j = "{\"t\":" + std::to_string((long long)t) + ",\"src\":" + q(src) + ",\"signed\":" + (is_signed ? "true" : "false") + ",\"verified\":" + (verified ? "true" : "false") + ",\"sig_note\":" + q(sig_note);
	auto num = [&](const char *k, int v) { j += std::string(",\"") + k + "\":" + (v >= 0 ? std::to_string(v) : std::string("null")); };
	num("sfi", sfi);
	if (kp3 >= 0) { std::snprintf(b, sizeof b, ",\"kp\":%.2f,\"kp_age_min\":%d", kp3 / 3.0, kp_age_min); j += b; } else j += ",\"kp\":null";
	if (kpmax3 >= 0) { std::snprintf(b, sizeof b, ",\"kp_max24\":%.2f", kpmax3 / 3.0); j += b; } else j += ",\"kp_max24\":null";
	num("a", a);
	j += ",\"xray\":" + (xray >= 0 ? q(wx_xray_text(xray)) : std::string("null"));
	j += ",\"flare\":" + (flare >= 0 ? q(wx_xray_text(flare)) : std::string("null")) + ",\"flare_age_min\":" + std::to_string(flare_age_min);
	num("r", r);
	num("s", s);
	num("g", g);
	num("wind", wind);
	j += ",\"alerts\":[";
	for (size_t i = 0; i < alerts.size(); i++)
		j += (i ? "," : "") + std::string("{\"code\":") + q(alerts[i].code) + ",\"age_min\":" + std::to_string(alerts[i].age_min) + ",\"text\":" + q(wx_alert_text(alerts[i].code)) + "}";
	return j + "],\"text\":" + q(text()) + "}";
}

std::string wx_from_swpc(const WxSources &s, double now, WxBulletin &b)
{
	b = WxBulletin{};
	std::string errs;
	auto bad = [&](const char *what) { errs += std::string(errs.empty() ? "" : "; ") + what; };
	int64_t newest = 0;
	jsonm::Value v;
	auto parse = [&v](const std::string &t) { v = jsonm::Value{}; return jsonm::parse(t, v); };   // (parse() adds to what v holds)
	if (!s.flux.empty()) {   // [{"flux":82,"time_tag":"2026-12-20T20:00:00"}]
		if (parse(s.flux) && v.kind == jsonm::Value::ARR && !v.a.empty()) {
			const double f = num_of(v.a[0].get("flux"));
			if (f > 0 && f < 10000) { b.sfi = int(std::lround(f)); newest = std::max(newest, wx_parse_time(v.a[0].str("time_tag"))); }
			else bad("10cm-flux: no flux");
		} else bad("10cm-flux: not the expected JSON");
	}
	if (!s.kp.empty()) {   // [{"time_tag","Kp":2.33,"a_running":9,...}, ...] (older: array of arrays with a header row)
		if (parse(s.kp) && v.kind == jsonm::Value::ARR && !v.a.empty()) {
			struct K { int64_t t; double kp, a; };
			std::vector<K> ks;
			for (const jsonm::Value &e : v.a) {
				K k{0, NAN, NAN};
				if (e.kind == jsonm::Value::OBJ) { k.t = wx_parse_time(e.str("time_tag")); k.kp = num_of(e.get("Kp")); k.a = num_of(e.get("a_running")); }
				else if (e.kind == jsonm::Value::ARR && e.a.size() >= 3) { k.t = wx_parse_time(e.a[0].s); k.kp = num_of(&e.a[1]); k.a = num_of(&e.a[2]); }
				if (k.t > 0 && k.kp >= 0 && k.kp <= 9) ks.push_back(k);
			}
			std::sort(ks.begin(), ks.end(), [](const K &x, const K &y) { return x.t < y.t; });
			if (!ks.empty()) {
				const K &last = ks.back();
				b.kp3 = clampi(last.kp * 3, 0, 27);
				b.kp_age_min = int(std::max<double>(0, now - double(last.t)) / 60);
				int mx = -1;
				for (const K &k : ks) if (double(k.t) > now - 86400 - 3 * 3600) mx = std::max(mx, clampi(k.kp * 3, 0, 27));
				b.kpmax3 = mx;
				// the A index of the last whole UTC day: the mean of its eight 3-hour ap values (as WWV gives it)
				const int64_t day0 = (int64_t(now) / 86400 - 1) * 86400;
				double sum = 0;
				int n = 0;
				for (const K &k : ks) if (k.t >= day0 && k.t < day0 + 86400 && k.a >= 0) { sum += k.a; n++; }
				if (n >= 6) b.a = int(std::lround(sum / n));
				newest = std::max(newest, last.t);
			} else bad("noaa-planetary-k-index: no Kp values");
		} else bad("noaa-planetary-k-index: not the expected JSON");
	}
	if (!s.flares.empty()) {   // [{"time_tag","current_class":"B1.2","max_time","max_class":"B2.7",...}]
		if (parse(s.flares) && v.kind == jsonm::Value::ARR && !v.a.empty() && v.a[0].kind == jsonm::Value::OBJ) {
			const jsonm::Value &e = v.a[0];
			b.xray = wx_xray_code(e.str("current_class"));
			b.flare = wx_xray_code(e.str("max_class"));
			const int64_t mt = wx_parse_time(e.str("max_time"));
			if (b.flare >= 0 && mt > 0) b.flare_age_min = int(std::max<double>(0, now - double(mt)) / 60);
			else b.flare = -1;
			newest = std::max(newest, wx_parse_time(e.str("time_tag")));
			if (b.xray < 0) bad("xray-flares-latest: no current class");
		} else bad("xray-flares-latest: not the expected JSON");
	}
	if (!s.scales.empty()) {   // {"0": {"R":{"Scale":"0"},"S":{"Scale":"0"},"G":{"Scale":"0"}}, "1": ..., "-1": ...}
		if (parse(s.scales) && v.kind == jsonm::Value::OBJ && v.get("0")) {
			const jsonm::Value &z = *v.get("0");
			auto sc = [&](const char *k) { const jsonm::Value *x = z.get(k); const double d = x ? num_of(x->get("Scale")) : NAN; return d >= 0 && d <= 5 ? int(d) : -1; };
			b.r = sc("R");
			b.s = sc("S");
			b.g = sc("G");
			newest = std::max(newest, wx_parse_time(z.str("DateStamp") + "T" + z.str("TimeStamp")));
		} else bad("noaa-scales: not the expected JSON");
	}
	if (!s.wind.empty()) {   // [{"proton_speed":358,"time_tag":"2026-12-21T10:06:00Z"}]
		if (parse(s.wind) && v.kind == jsonm::Value::ARR && !v.a.empty()) {
			const double w = num_of(v.a[0].get("proton_speed"));
			if (w > 0 && w < 5000) { b.wind = int(std::lround(w)); newest = std::max(newest, wx_parse_time(v.a[0].str("time_tag"))); }
		} else bad("solar-wind-speed: not the expected JSON");
	}
	if (!s.alerts.empty()) {   // [{"product_id","issue_datetime","message":"Space Weather Message Code: WARK04\r\n..."}]
		if (parse(s.alerts) && v.kind == jsonm::Value::ARR) {
			struct A { int64_t t; bool cancel; };
			std::map<std::string, A> last;   // code -> the newest message about it
			for (const jsonm::Value &e : v.a) {
				const std::string m = e.str("message");
				const size_t k = m.find("Message Code:");
				if (k == std::string::npos) continue;
				size_t c = k + 13;
				while (c < m.size() && m[c] == ' ') c++;
				std::string code;
				while (c < m.size() && std::isalnum((unsigned char)m[c]) && code.size() < 16) code += m[c++];
				const int64_t t = wx_parse_time(e.str("issue_datetime"));
				if (code.empty() || t <= 0 || double(t) < now - 86400) continue;
				const bool cancel = m.find("CANCEL") != std::string::npos;
				auto it = last.find(code);
				if (it == last.end() || it->second.t < t || (it->second.t == t && cancel)) last[code] = A{t, cancel};
			}
			std::vector<std::pair<int64_t, std::string>> l;
			for (auto &kv : last) if (!kv.second.cancel) l.push_back({kv.second.t, kv.first});
			std::sort(l.rbegin(), l.rend());   // newest first
			for (size_t i = 0; i < l.size() && i < 8; i++) b.alerts.push_back(WxAlert{l[i].second, int(std::max<double>(0, now - double(l[i].first)) / 60)});
		} else bad("alerts: not the expected JSON");
	}
	b.t = newest > 0 ? std::min<int64_t>(newest, int64_t(now)) : int64_t(now);
	// ages are kept against the observation time (what the receiver adds its own age of the bulletin to)
	const int shift = int((int64_t(now) - b.t) / 60);
	if (shift > 0) {
		b.kp_age_min = std::max(0, b.kp_age_min - shift);
		b.flare_age_min = std::max(0, b.flare_age_min - shift);
		for (WxAlert &a : b.alerts) a.age_min = std::max(0, a.age_min - shift);
	}
	return errs;
}

bool wx_material_change(const WxBulletin &a, const WxBulletin &b)
{
	if ((a.kp3 < 0) != (b.kp3 < 0) || std::abs(a.kp3 - b.kp3) >= 3) return true;   // a whole Kp
	if (a.kpmax3 != b.kpmax3 && b.kpmax3 >= 12) return true;                         // a 24 h max of Kp 4 or more moved
	if (a.r != b.r || a.s != b.s || a.g != b.g) return true;
	if ((a.sfi < 0) != (b.sfi < 0) || std::abs(a.sfi - b.sfi) >= 5) return true;
	if ((a.xray >> 13) != (b.xray >> 13) && std::max(a.xray, b.xray) >= (2 << 13)) return true;   // the X-ray letter, from C up
	if (b.flare >= (3 << 13) && (a.flare != b.flare)) return true;                    // a new M or X flare
	for (const WxAlert &x : b.alerts) {
		bool had = false;
		for (const WxAlert &y : a.alerts) had = had || y.code == x.code;
		if (!had) return true;                                                        // a new alert
	}
	return false;
}

}  // namespace hfsync
