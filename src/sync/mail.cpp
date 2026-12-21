// mail.cpp: mail as bundles; RFC 5322 out and in (mail.hpp, docs/md/gateways.md).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "mail.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>

namespace hfsync {

namespace {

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
std::string s8(const std::string &s) { const std::string x = s.substr(0, 255); return std::string(1, char(x.size())) + x; }

std::string lower(std::string s) { for (char &c : s) c = char(std::tolower((unsigned char)c)); return s; }
std::string upper(std::string s) { for (char &c : s) c = char(std::toupper((unsigned char)c)); return s; }
std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && std::isspace((unsigned char)s[a])) a++;
	while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
	return s.substr(a, b - a);
}
// a header value with no line breaks (nothing a sender writes can add a header line)
std::string one_line(const std::string &s)
{
	std::string o;
	for (char c : s) {
		const bool brk = c == '\r' || c == '\n' || c == '\0';
		if (!brk) o += c;
		else if (!o.empty() && o.back() != ' ') o += ' ';
	}
	return trim(o);
}
bool ascii(const std::string &s) { for (unsigned char c : s) if (c >= 0x80) return false; return true; }

const char *B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string fmt_date(int64_t t)
{
	const time_t tt = time_t(t);
	std::tm g{};
	gmtime_r(&tt, &g);
	char b[64];
	std::strftime(b, sizeof b, "%a, %d %b %Y %H:%M:%S +0000", &g);
	return b;
}

// Content-Type / Content-Disposition: the value and its parameters (lower-case names; RFC 2231 name*= undone)
struct HdrVal { std::string v; std::map<std::string, std::string> p; };
HdrVal parse_params(const std::string &s)
{
	HdrVal h;
	size_t i = 0;
	auto tok = [&](bool value) {
		while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
		std::string o;
		if (value && i < s.size() && s[i] == '"') {
			i++;
			while (i < s.size() && s[i] != '"') { if (s[i] == '\\' && i + 1 < s.size()) i++; o += s[i++]; }
			if (i < s.size()) i++;
			return o;
		}
		while (i < s.size() && s[i] != ';' && (value || s[i] != '=')) o += s[i++];
		return trim(o);
	};
	h.v = lower(tok(true));
	while (i < s.size()) {
		if (s[i] == ';') { i++; continue; }
		const std::string k = lower(tok(false));
		if (i < s.size() && s[i] == '=') { i++; h.p[k] = tok(true); }
		else if (!k.empty()) h.p[k] = "";
		else i++;
	}
	for (const char *n : {"filename", "name"}) {   // RFC 2231: name*=UTF-8''%E2%82%AC.pdf
		auto it = h.p.find(std::string(n) + "*");
		if (it == h.p.end()) continue;
		const std::string &v = it->second;
		const size_t a = v.find('\''), b = a == std::string::npos ? a : v.find('\'', a + 1);
		const std::string cs = a == std::string::npos ? "us-ascii" : v.substr(0, a);
		std::string raw = b == std::string::npos ? v : v.substr(b + 1), d;
		for (size_t k = 0; k < raw.size(); k++) {
			if (raw[k] == '%' && k + 2 < raw.size() && std::isxdigit((unsigned char)raw[k + 1]) && std::isxdigit((unsigned char)raw[k + 2])) {
				d += char(std::stoi(raw.substr(k + 1, 2), nullptr, 16));
				k += 2;
			} else d += raw[k];
		}
		h.p[n] = mail_to_utf8(d, cs);
	}
	return h;
}

struct Part {
	std::vector<std::pair<std::string, std::string>> hdr;   // lower-case name, raw (unfolded) value
	std::string body;                                        // as in the message (still transfer-encoded)
	std::string get(const std::string &n) const { for (auto &h : hdr) if (h.first == n) return h.second; return ""; }
};

// headers (unfolded) and the body; lines may end in CRLF or LF
void split_part(const std::string &text, Part &p)
{
	size_t i = 0;
	std::string cur;
	auto flush = [&] {
		if (cur.empty()) return;
		const size_t c = cur.find(':');
		if (c != std::string::npos && c > 0) p.hdr.push_back({lower(trim(cur.substr(0, c))), trim(cur.substr(c + 1))});
		cur.clear();
	};
	while (i < text.size()) {
		size_t e = text.find('\n', i);
		if (e == std::string::npos) e = text.size();
		std::string line = text.substr(i, e - i);
		if (!line.empty() && line.back() == '\r') line.pop_back();
		i = e + 1;
		if (line.empty()) { flush(); p.body = i < text.size() ? text.substr(i) : std::string(); return; }
		if ((line[0] == ' ' || line[0] == '\t') && !cur.empty()) cur += " " + trim(line);
		else { flush(); cur = line; }
	}
	flush();
}

std::string decode_body(const Part &p)
{
	const std::string cte = lower(trim(p.get("content-transfer-encoding")));
	if (cte == "base64") return mail_b64_decode(p.body);
	if (cte == "quoted-printable") return mail_qp_decode(p.body);
	return p.body;
}

std::string crlf_to_lf(const std::string &s)
{
	std::string o;
	o.reserve(s.size());
	for (size_t i = 0; i < s.size(); i++) if (!(s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n')) o += s[i];
	return o;
}

struct Walk {
	std::string plain, html;
	std::vector<MailAttachment> att;
	int depth = 0;
};

void walk(const Part &p, Walk &w, bool in_alt = false)
{
	if (w.depth > 12) return;
	const HdrVal ct = parse_params(p.get("content-type").empty() ? "text/plain; charset=us-ascii" : p.get("content-type"));
	const HdrVal cd = parse_params(p.get("content-disposition"));
	const bool attach = cd.v == "attachment";
	if (ct.v.compare(0, 10, "multipart/") == 0) {
		auto it = ct.p.find("boundary");
		if (it == ct.p.end() || it->second.empty()) { w.plain += crlf_to_lf(p.body); return; }
		const std::string d = "--" + it->second;
		std::vector<std::string> parts;
		size_t i = 0;
		bool started = false;
		std::string cur;
		while (i <= p.body.size()) {
			size_t e = p.body.find('\n', i);
			if (e == std::string::npos) e = p.body.size();
			std::string line = p.body.substr(i, e - i);
			const std::string raw = e < p.body.size() ? p.body.substr(i, e - i + 1) : line;
			if (!line.empty() && line.back() == '\r') line.pop_back();
			i = e + 1;
			if (line.compare(0, d.size(), d) == 0) {
				const std::string rest = trim(line.substr(d.size()));
				if (started) parts.push_back(cur);
				cur.clear();
				started = true;
				if (rest == "--") break;
				continue;
			}
			if (started) cur += raw;
			if (e >= p.body.size()) break;
		}
		if (started && !cur.empty()) parts.push_back(cur);
		std::vector<Part> ps(parts.size());
		for (size_t k = 0; k < parts.size(); k++) {
			// (the line break before a boundary belongs to the boundary)
			std::string &x = parts[k];
			if (!x.empty() && x.back() == '\n') x.pop_back();
			if (!x.empty() && x.back() == '\r') x.pop_back();
			split_part(x, ps[k]);
		}
		w.depth++;
		if (ct.v == "multipart/alternative") {
			int best = -1;
			for (size_t k = 0; k < ps.size(); k++) {   // text/plain wins, then html, then the first
				const std::string t = parse_params(ps[k].get("content-type")).v;
				if (t == "text/plain" || t.empty()) { best = int(k); break; }
			}
			if (best < 0) for (size_t k = 0; k < ps.size(); k++) if (parse_params(ps[k].get("content-type")).v.compare(0, 10, "multipart/") == 0) { best = int(k); break; }
			if (best < 0 && !ps.empty()) best = 0;
			if (best >= 0) walk(ps[size_t(best)], w, true);
		} else for (const Part &x : ps) walk(x, w);
		w.depth--;
		return;
	}
	const std::string data = decode_body(p);
	const std::string cs = ct.p.count("charset") ? ct.p.at("charset") : "us-ascii";
	if (!attach && ct.v == "text/plain") { if (!w.plain.empty()) w.plain += "\n\n"; w.plain += crlf_to_lf(mail_to_utf8(data, cs)); return; }
	if (!attach && ct.v == "text/html") { if (in_alt || w.plain.empty()) { w.html += crlf_to_lf(mail_to_utf8(data, cs)); return; } }
	MailAttachment a;
	a.type = ct.v.empty() ? "application/octet-stream" : ct.v;
	a.name = cd.p.count("filename") ? cd.p.at("filename") : ct.p.count("name") ? ct.p.at("name") : "";
	a.name = mail_header_decode(a.name);
	if (a.name.empty()) a.name = ct.v == "message/rfc822" ? "message.eml" : "attachment-" + std::to_string(w.att.size() + 1);
	for (char &c : a.name) if (c == '/' || c == '\\' || (unsigned char)c < 0x20) c = '_';
	a.data = data;
	w.att.push_back(a);
}

}  // namespace

// ---------------------------------------------------------------- the payload

int64_t MailMsg::size() const
{
	int64_t n = int64_t(body.size());
	for (const MailAttachment &a : att) n += int64_t(a.data.size());
	return n;
}

std::string mail_encode(const MailMsg &m)
{
	std::string o(1, char(MAIL_FORMAT));
	for (const std::string &x : m.to) tag(o, 1, x);
	for (const std::string &x : m.cc) tag(o, 2, x);
	for (const std::string &x : m.bcc) tag(o, 3, x);
	if (!m.from.empty()) tag(o, 4, m.from);
	if (!m.subject.empty()) tag(o, 5, m.subject);
	if (m.date > 0) { std::string v; put_var(v, uint64_t(m.date)); tag(o, 6, v); }
	if (!m.msgid.empty()) tag(o, 7, m.msgid);
	if (!m.in_reply_to.empty()) tag(o, 8, m.in_reply_to);
	if (!m.reply_to.empty()) tag(o, 9, m.reply_to);
	if (!m.body.empty()) tag(o, 10, m.body);
	for (const MailAttachment &a : m.att) tag(o, 11, s8(a.name) + s8(a.type) + a.data);
	for (const std::string &x : m.notes) tag(o, 12, x);
	for (auto &u : m.unknown) tag(o, u.first, u.second);
	return o;
}

bool mail_decode(const std::string &p, MailMsg &m, std::string &err)
{
	m = MailMsg{};
	if (p.empty()) { err = "an empty mail"; return false; }
	if ((unsigned char)p[0] != MAIL_FORMAT) { err = "mail format " + std::to_string((unsigned char)p[0]) + " is not known here"; return false; }
	size_t i = 1;
	while (i < p.size()) {
		uint64_t t, n;
		if (!get_var(p, i, p.size(), t) || !get_var(p, i, p.size(), n) || n > p.size() - i) { err = "a damaged mail (tag at byte " + std::to_string(i) + ")"; return false; }
		const std::string v = p.substr(i, size_t(n));
		i += size_t(n);
		size_t j = 0;
		uint64_t x = 0;
		switch (t) {
		case 1: m.to.push_back(v); break;
		case 2: m.cc.push_back(v); break;
		case 3: m.bcc.push_back(v); break;
		case 4: m.from = v; break;
		case 5: m.subject = v; break;
		case 6: if (get_var(v, j, v.size(), x)) m.date = int64_t(x); break;
		case 7: m.msgid = v; break;
		case 8: m.in_reply_to = v; break;
		case 9: m.reply_to = v; break;
		case 10: m.body = v; break;
		case 11: {
			MailAttachment a;
			if (v.empty()) break;
			size_t k = 0;
			const size_t n1 = (unsigned char)v[k++];
			if (k + n1 > v.size()) { err = "a damaged attachment"; return false; }
			a.name = v.substr(k, n1);
			k += n1;
			if (k >= v.size()) { m.att.push_back(a); break; }
			const size_t n2 = (unsigned char)v[k++];
			if (k + n2 > v.size()) { err = "a damaged attachment"; return false; }
			a.type = v.substr(k, n2);
			k += n2;
			a.data = v.substr(k);
			m.att.push_back(a);
			break;
		}
		case 12: m.notes.push_back(v); break;
		default: m.unknown.push_back({uint32_t(t), v}); break;
		}
	}
	return true;
}

// ---------------------------------------------------------------- addresses

std::string mail_addr_spec(const std::string &a0)
{
	std::string a = trim(a0);
	const size_t l = a.rfind('<'), r = a.rfind('>');
	if (l != std::string::npos && r != std::string::npos && r > l) a = trim(a.substr(l + 1, r - l - 1));
	if (a.size() > 254) return "";
	const size_t at = a.rfind('@');
	if (at == std::string::npos || at == 0 || at + 1 >= a.size()) return "";
	for (unsigned char c : a) if (c <= 0x20 || c == '<' || c == '>' || c == ',' || c == ';' || c == '"' || c == '(' || c == ')' || c == '\\' || c >= 0x7F) return "";
	return a.substr(0, at) + "@" + lower(a.substr(at + 1));
}

bool mail_is_internet(const std::string &a)
{
	const std::string s = mail_addr_spec(a);
	if (s.empty()) return false;
	const std::string d = s.substr(s.rfind('@') + 1);
	return d.find('.') != std::string::npos && d.front() != '.' && d.back() != '.';
}

std::vector<std::string> mail_split_list(const std::string &h)
{
	std::vector<std::string> v;
	std::string cur;
	bool quo = false;
	int ang = 0, par = 0;
	for (size_t i = 0; i < h.size(); i++) {
		const char c = h[i];
		if (c == '\\' && quo && i + 1 < h.size()) { cur += c; cur += h[++i]; continue; }
		if (c == '"' && !par) quo = !quo;
		else if (!quo && c == '<') ang++;
		else if (!quo && c == '>' && ang) ang--;
		else if (!quo && c == '(') par++;
		else if (!quo && c == ')' && par) par--;
		if ((c == ',' || c == ';') && !quo && !ang && !par) { if (!trim(cur).empty()) v.push_back(trim(cur)); cur.clear(); continue; }
		cur += c;
	}
	if (!trim(cur).empty()) v.push_back(trim(cur));
	return v;
}

std::string mail_call_of(const std::string &l)
{
	// as a bundle destination is written (bundle_norm_dest): A-Z 0-9 / -, here 3-16 long with a letter, starting with
	// a letter or digit. Not a check that the call is real: the gateway sends only to stations on its map.
	const std::string c = upper(l);
	if (c.size() < 3 || c.size() > 16 || !std::isalnum((unsigned char)c[0])) return "";
	bool alpha = false;
	for (char x : c) {
		if (std::isalpha((unsigned char)x)) alpha = true;
		else if (!std::isdigit((unsigned char)x) && x != '-' && x != '/') return "";
	}
	return alpha ? c : "";
}

// ---------------------------------------------------------------- encodings

std::string mail_b64_encode(const std::string &d, size_t line)
{
	std::string o;
	size_t col = 0;
	for (size_t i = 0; i < d.size(); i += 3) {
		const uint32_t n = (uint32_t((unsigned char)d[i]) << 16) | (i + 1 < d.size() ? uint32_t((unsigned char)d[i + 1]) << 8 : 0) |
		                   (i + 2 < d.size() ? uint32_t((unsigned char)d[i + 2]) : 0);
		o += B64[(n >> 18) & 63];
		o += B64[(n >> 12) & 63];
		o += i + 1 < d.size() ? B64[(n >> 6) & 63] : '=';
		o += i + 2 < d.size() ? B64[n & 63] : '=';
		col += 4;
		if (line && col >= line && i + 3 < d.size()) { o += "\r\n"; col = 0; }
	}
	return o;
}

std::string mail_b64_decode(const std::string &s)
{
	std::string o;
	uint32_t acc = 0;
	int bits = 0;
	for (unsigned char c : s) {
		const char *p = c ? std::strchr(B64, c) : nullptr;
		if (c == '=') break;
		if (!p) continue;
		acc = (acc << 6) | uint32_t(p - B64);
		bits += 6;
		if (bits >= 8) { bits -= 8; o += char((acc >> bits) & 0xFF); }
	}
	return o;
}

std::string mail_qp_decode(const std::string &s)
{
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] != '=') { o += s[i]; continue; }
		if (i + 1 < s.size() && (s[i + 1] == '\n' || (s[i + 1] == '\r' && i + 2 < s.size() && s[i + 2] == '\n'))) { i += s[i + 1] == '\r' ? 2 : 1; continue; }   // soft break
		if (i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) { o += char(std::stoi(s.substr(i + 1, 2), nullptr, 16)); i += 2; continue; }
		o += '=';
	}
	return o;
}

std::string mail_qp_encode(const std::string &s)
{
	// lines of at most 76 characters; CRLF line ends
	std::string o, line;
	auto put = [&](const std::string &t) {
		if (line.size() + t.size() > 75) { o += line + "=\r\n"; line.clear(); }
		line += t;
	};
	const std::string x = crlf_to_lf(s);
	for (size_t i = 0; i < x.size(); i++) {
		const unsigned char c = (unsigned char)x[i];
		if (c == '\n') {
			if (!line.empty() && (line.back() == ' ' || line.back() == '\t')) { const char t = line.back(); line.pop_back(); char b[4]; std::snprintf(b, sizeof b, "=%02X", (unsigned char)t); put(b); }
			o += line + "\r\n";
			line.clear();
			continue;
		}
		if ((c >= 33 && c <= 126 && c != '=') || c == ' ' || c == '\t') {
			if (c == '.' && line.empty()) { put("=2E"); continue; }   // (no line starts with a dot: nothing for SMTP to escape)
			put(std::string(1, char(c)));
		} else { char b[4]; std::snprintf(b, sizeof b, "=%02X", c); put(b); }
	}
	return o + line;
}

bool mail_utf8_ok(const std::string &s)
{
	for (size_t i = 0; i < s.size();) {
		const unsigned char c = (unsigned char)s[i];
		const int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
		if (n < 0 || (n == 1 && c < 0xC2) || c > 0xF4) return false;
		for (int k = 1; k <= n; k++) if (i + size_t(k) >= s.size() || ((unsigned char)s[i + size_t(k)] >> 6) != 2) return false;
		i += size_t(n) + 1;
	}
	return true;
}

std::string mail_to_utf8(const std::string &s, const std::string &cs0)
{
	const std::string cs = lower(trim(cs0));
	if (cs == "utf-8" || cs == "utf8") return mail_utf8_ok(s) ? s : mail_to_utf8(s, "iso-8859-1");
	if ((cs == "us-ascii" || cs == "ascii" || cs.empty()) && ascii(s)) return s;
	if (cs != "iso-8859-1" && cs != "latin1" && cs != "windows-1252" && cs != "cp1252" && cs != "iso-8859-15" && mail_utf8_ok(s)) return s;
	// ISO-8859-1 (windows-1252's printable 0x80-0x9F taken as the same code points: close enough for text)
	std::string o;
	for (unsigned char c : s) {
		if (c < 0x80) o += char(c);
		else { o += char(0xC0 | (c >> 6)); o += char(0x80 | (c & 0x3F)); }
	}
	return o;
}

std::string mail_header_decode(const std::string &v)
{
	std::string o;
	size_t i = 0;
	bool last_word = false;
	std::string gap;
	while (i < v.size()) {
		const size_t a = v.find("=?", i);
		if (a == std::string::npos) { o += gap + v.substr(i); gap.clear(); break; }
		const size_t q1 = v.find('?', a + 2), q2 = q1 == std::string::npos ? q1 : v.find('?', q1 + 1), e = q2 == std::string::npos ? q2 : v.find("?=", q2 + 1);
		if (e == std::string::npos) { o += gap + v.substr(i); gap.clear(); break; }
		const std::string between = v.substr(i, a - i);
		// whitespace between two encoded words is dropped (RFC 2047 6.2)
		if (!(last_word && trim(between).empty())) o += between;
		std::string cs = v.substr(a + 2, q1 - a - 2);
		const size_t star = cs.find('*');
		if (star != std::string::npos) cs.resize(star);   // (RFC 2231 language)
		const char enc = char(std::toupper((unsigned char)v[q1 + 1]));
		std::string t = v.substr(q2 + 1, e - q2 - 1), d;
		if (enc == 'B') d = mail_b64_decode(t);
		else { for (char &c : t) if (c == '_') c = ' '; d = mail_qp_decode(t); }
		o += mail_to_utf8(d, cs);
		last_word = true;
		i = e + 2;
	}
	return o;
}

std::string mail_header_encode(const std::string &v)
{
	if (ascii(v)) return v;
	// encoded words of at most 45 bytes of UTF-8 each (whole characters), separated by a folding space
	std::string o;
	size_t i = 0;
	while (i < v.size()) {
		size_t n = std::min<size_t>(45, v.size() - i);
		while (n > 0 && i + n < v.size() && ((unsigned char)v[i + n] >> 6) == 2) n--;   // never split a character
		if (n == 0) n = 1;
		if (!o.empty()) o += "\r\n ";
		o += "=?UTF-8?B?" + mail_b64_encode(v.substr(i, n), 0) + "?=";
		i += n;
	}
	return o;
}

std::string mail_html_text(const std::string &h)
{
	std::string o;
	bool skip = false;   // inside <style> or <script>
	for (size_t i = 0; i < h.size();) {
		if (h[i] == '<') {
			const size_t e = h.find('>', i);
			if (e == std::string::npos) break;
			const std::string t = lower(h.substr(i + 1, e - i - 1));
			const std::string name = t.substr(0, t.find_first_of(" \t\r\n/", t[0] == '/' ? 1 : 0));
			if (name == "style" || name == "script") skip = true;
			if (name == "/style" || name == "/script") skip = false;
			if (name == "br" || name == "/p" || name == "/div" || name == "/tr" || name == "/li" || name == "/h1" || name == "/h2" || name == "/h3") o += "\n";
			if (name == "li") o += "- ";
			i = e + 1;
			continue;
		}
		if (skip) { i++; continue; }
		if (h[i] == '&') {
			const size_t e = h.find(';', i);
			if (e != std::string::npos && e - i <= 8) {
				const std::string ent = h.substr(i + 1, e - i - 1);
				std::string r;
				if (ent == "amp") r = "&";
				else if (ent == "lt") r = "<";
				else if (ent == "gt") r = ">";
				else if (ent == "quot") r = "\"";
				else if (ent == "apos" || ent == "#39") r = "'";
				else if (ent == "nbsp") r = " ";
				else if (ent.size() > 1 && ent[0] == '#') {
					long cp = ent[1] == 'x' || ent[1] == 'X' ? std::strtol(ent.c_str() + 2, nullptr, 16) : std::strtol(ent.c_str() + 1, nullptr, 10);
					if (cp > 0 && cp < 0x110000) {
						if (cp < 0x80) r = char(cp);
						else if (cp < 0x800) { r += char(0xC0 | (cp >> 6)); r += char(0x80 | (cp & 63)); }
						else if (cp < 0x10000) { r += char(0xE0 | (cp >> 12)); r += char(0x80 | ((cp >> 6) & 63)); r += char(0x80 | (cp & 63)); }
						else { r += char(0xF0 | (cp >> 18)); r += char(0x80 | ((cp >> 12) & 63)); r += char(0x80 | ((cp >> 6) & 63)); r += char(0x80 | (cp & 63)); }
					}
				}
				if (!r.empty()) { o += r; i = e + 1; continue; }
			}
		}
		const char c = h[i] == '\r' || h[i] == '\n' || h[i] == '\t' ? ' ' : h[i];
		if (!(c == ' ' && !o.empty() && (o.back() == ' ' || o.back() == '\n'))) o += c;
		i++;
	}
	// no more than one empty line in a row, no spaces at line ends
	std::string r;
	int nl = 0;
	for (char c : o) {
		if (c == '\n') { while (!r.empty() && r.back() == ' ') r.pop_back(); if (++nl <= 2) r += c; }
		else { if (!(c == ' ' && nl > 0)) { nl = 0; r += c; } }
	}
	return trim(r);
}

// ---------------------------------------------------------------- RFC 5322 out

namespace {
std::string fmt_addr(const std::string &e, const std::string &domain)
{
	std::string spec = mail_addr_spec(e);
	if (spec.empty()) {   // a call sign: at the gateway's domain
		const std::string c = mail_call_of(trim(e));
		return c.empty() ? std::string() : c + " <" + c + "@" + domain + ">";
	}
	std::string name;
	const size_t l = e.rfind('<');
	if (l != std::string::npos) name = one_line(e.substr(0, l));
	if (name.size() >= 2 && name.front() == '"' && name.back() == '"') name = name.substr(1, name.size() - 2);
	if (name.empty()) return spec;
	if (!ascii(name)) return mail_header_encode(name) + " <" + spec + ">";
	std::string qn;
	bool special = false;
	for (char c : name) { if (std::strchr("()<>[]:;@\\,.\"", c)) special = true; if (c == '"' || c == '\\') qn += '\\'; qn += c; }
	return (special ? "\"" + qn + "\"" : name) + " <" + spec + ">";
}
std::string addr_list(const std::vector<std::string> &v, const std::string &domain)
{
	std::string o;
	for (const std::string &e : v) {
		const std::string a = fmt_addr(e, domain);
		if (a.empty()) continue;
		o += (o.empty() ? "" : ",\r\n ") + a;
	}
	return o;
}
std::string text_part(const std::string &body, std::string &cte)
{
	bool long_line = false;
	size_t col = 0;
	for (char c : body) { if (c == '\n') col = 0; else if (++col > 900) long_line = true; }
	if (ascii(body) && !long_line && body.find("\n.") == std::string::npos && (body.empty() || body[0] != '.')) {
		cte = "7bit";
		std::string o;
		for (char c : crlf_to_lf(body)) { if (c == '\n') o += "\r\n"; else o += c; }
		return o;
	}
	cte = "quoted-printable";
	return mail_qp_encode(body);
}
}  // namespace

std::string mail_to_rfc5322(const MailMsg &m, const std::string &src, const std::string &domain, int64_t date, const std::string &msgid,
                            const std::vector<std::string> &extra)
{
	std::string h;
	const std::string from = m.from.empty() ? src + " <" + src + "@" + domain + ">" : fmt_addr(one_line(m.from), domain);
	h += "From: " + from + "\r\n";
	if (!m.to.empty()) h += "To: " + addr_list(m.to, domain) + "\r\n";
	if (!m.cc.empty()) h += "Cc: " + addr_list(m.cc, domain) + "\r\n";
	if (!m.reply_to.empty()) h += "Reply-To: " + fmt_addr(one_line(m.reply_to), domain) + "\r\n";
	h += "Subject: " + mail_header_encode(one_line(m.subject)) + "\r\n";
	h += "Date: " + fmt_date(m.date > 0 ? m.date : date) + "\r\n";
	h += "Message-ID: <" + one_line(msgid) + ">\r\n";
	if (!m.in_reply_to.empty()) {
		std::string r = one_line(m.in_reply_to);
		if (r.front() != '<') r = "<" + r + ">";
		h += "In-Reply-To: " + r + "\r\nReferences: " + r + "\r\n";
	}
	for (const std::string &x : extra) h += one_line(x) + "\r\n";
	h += "MIME-Version: 1.0\r\n";
	std::string body = m.body;
	if (!m.notes.empty()) {
		body += "\n\n--\n";
		for (const std::string &n : m.notes) body += n + "\n";
	}
	std::string cte;
	const std::string tp = text_part(body, cte);
	if (m.att.empty()) return h + "Content-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: " + cte + "\r\n\r\n" + tp + "\r\n";
	const std::string bd = "signum-" + msgid.substr(0, std::min<size_t>(16, msgid.find('@'))) + "-mixed";
	std::string o = h + "Content-Type: multipart/mixed; boundary=\"" + bd + "\"\r\n\r\nThis is a MIME message.\r\n";
	o += "--" + bd + "\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: " + cte + "\r\n\r\n" + tp + "\r\n";
	for (const MailAttachment &a : m.att) {
		std::string n = one_line(a.name);
		std::string disp;
		if (ascii(n)) {
			std::string qn;
			for (char c : n) { if (c == '"' || c == '\\') qn += '\\'; qn += c; }
			disp = "attachment; filename=\"" + qn + "\"";
		} else {
			std::string pe;
			for (unsigned char c : n) {
				if (std::isalnum(c) || c == '.' || c == '-' || c == '_') pe += char(c);
				else { char b[4]; std::snprintf(b, sizeof b, "%%%02X", c); pe += b; }
			}
			disp = "attachment; filename*=UTF-8''" + pe;
		}
		std::string type = one_line(a.type);
		if (type.empty() || type.find('/') == std::string::npos) type = "application/octet-stream";
		o += "--" + bd + "\r\nContent-Type: " + type + "\r\nContent-Disposition: " + disp + "\r\nContent-Transfer-Encoding: base64\r\n\r\n" +
		     mail_b64_encode(a.data) + "\r\n";
	}
	return o + "--" + bd + "--\r\n";
}

// ---------------------------------------------------------------- RFC 5322 in

int64_t mail_parse_date(const std::string &d0)
{
	std::string d = trim(d0);
	const size_t c = d.find(',');
	if (c != std::string::npos && c < 6) d = trim(d.substr(c + 1));
	int day, Y, h, mi, s = 0;
	char mon[8] = {0}, zone[16] = {0};
	int n = std::sscanf(d.c_str(), "%d %3s %d %d:%d:%d %15s", &day, mon, &Y, &h, &mi, &s, zone);
	if (n < 6) {
		n = std::sscanf(d.c_str(), "%d %3s %d %d:%d %15s", &day, mon, &Y, &h, &mi, zone);
		if (n < 5) return 0;
		s = 0;
	}
	static const char *M = "JanFebMarAprMayJunJulAugSepOctNovDec";
	const char *p = std::strstr(M, mon);
	if (!p || mon[0] == 0 || (p - M) % 3) return 0;
	if (Y < 100) Y += Y < 50 ? 2000 : 1900;
	std::tm t{};
	t.tm_year = Y - 1900;
	t.tm_mon = int((p - M) / 3);
	t.tm_mday = day;
	t.tm_hour = h;
	t.tm_min = mi;
	t.tm_sec = s;
	int64_t v = int64_t(timegm(&t));
	const std::string z = zone;
	int off = 0;
	if (!z.empty() && (z[0] == '+' || z[0] == '-') && z.size() >= 5) off = (std::atoi(z.substr(1, 2).c_str()) * 60 + std::atoi(z.substr(3, 2).c_str())) * (z[0] == '-' ? -1 : 1);
	else {
		static const std::map<std::string, int> zs = {{"EST", -300}, {"EDT", -240}, {"CST", -360}, {"CDT", -300}, {"MST", -420}, {"MDT", -360}, {"PST", -480}, {"PDT", -420}};
		auto it = zs.find(upper(z));
		if (it != zs.end()) off = it->second;
	}
	return v - int64_t(off) * 60;
}

bool mail_from_rfc5322(const std::string &text, MailMsg &m, std::vector<std::pair<std::string, std::string>> &hdr, std::string &err)
{
	m = MailMsg{};
	hdr.clear();
	Part top;
	split_part(text, top);
	if (top.hdr.empty()) { err = "no header lines"; return false; }
	for (auto &h : top.hdr) hdr.push_back({h.first, mail_header_decode(h.second)});
	auto get = [&](const char *n) { for (auto &h : hdr) if (h.first == n) return h.second; return std::string(); };
	auto list = [&](const char *n) {
		std::vector<std::string> v;
		for (auto &h : hdr) if (h.first == n) for (const std::string &x : mail_split_list(h.second)) v.push_back(one_line(x));
		return v;
	};
	m.from = one_line(get("from"));
	m.to = list("to");
	m.cc = list("cc");
	m.subject = one_line(get("subject"));
	m.date = mail_parse_date(get("date"));
	std::string id = one_line(get("message-id"));
	if (id.size() > 2 && id.front() == '<' && id.back() == '>') id = id.substr(1, id.size() - 2);
	m.msgid = id;
	std::string irt = one_line(get("in-reply-to"));
	if (irt.size() > 2 && irt.front() == '<') irt = irt.substr(1, irt.find('>') == std::string::npos ? std::string::npos : irt.find('>') - 1);
	m.in_reply_to = irt;
	m.reply_to = one_line(get("reply-to"));
	Walk w;
	walk(top, w);
	m.body = !w.plain.empty() ? w.plain : mail_html_text(w.html);
	while (!m.body.empty() && (m.body.back() == '\n' || m.body.back() == ' ')) m.body.pop_back();
	m.att = w.att;
	if (m.from.empty()) { err = "no From: line"; return false; }
	return true;
}

}  // namespace hfsync
