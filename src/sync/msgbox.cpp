// msgbox.cpp: the Messages tab's index (msgbox.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#include "msgbox.hpp"

#include "bundle.hpp"
#include "folder.hpp"
#include "../util/json_mini.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

#include <unistd.h>

namespace hfsync {

namespace {

std::string q(const std::string &s) { return json_quote_bytes(s); }

std::string arr(const std::vector<std::string> &v)
{
	std::string j = "[";
	for (size_t i = 0; i < v.size(); i++) j += (i ? "," : "") + q(v[i]);
	return j + "]";
}

std::vector<std::string> strs(const jsonm::Value *a)
{
	std::vector<std::string> v;
	if (a && a->kind == jsonm::Value::ARR)
		for (auto &x : a->a) if (x.kind == jsonm::Value::STR) v.push_back(x.s);
	return v;
}

std::string num(double x)
{
	char b[40];
	std::snprintf(b, sizeof b, "%.0f", x);
	return b;
}


const size_t TEXT_MAX = 32768;   // the text kept in the index (the whole message is in its file)
const size_t LIST_TEXT_MAX = 8192;  // and in the list the page gets

}  // namespace

std::string MsgBox::In::json() const
{
	return "{\"id\":" + q(id) + ",\"kind\":" + q(kind) + ",\"src\":" + q(src) + ",\"from\":" + q(from) + ",\"to\":" + q(to) + ",\"cc\":" + q(cc) +
	       ",\"subject\":" + q(subject) + ",\"text\":" + q(text) + ",\"file\":" + q(file) + ",\"sig\":" + q(sig) + ",\"sig_why\":" + q(sig_why) +
	       ",\"net\":" + q(net) + ",\"attachments\":" + arr(attachments) + ",\"notes\":" + arr(notes) + ",\"t\":" + num(t) + ",\"got\":" + num(got) +
	       ",\"prio\":" + std::to_string(prio) + ",\"read\":" + (read ? "true" : "false") + ",\"box\":" + q(box) + ",\"moved\":" + num(moved) + "}";
}

std::string MsgBox::Out::json(const std::function<std::string(const std::string &id)> &rec) const
{
	std::string j = "{\"sid\":" + q(sid) + ",\"kind\":" + q(kind) + ",\"to\":" + arr(to) + ",\"subject\":" + q(subject) + ",\"text\":" + q(text) +
	                ",\"attach\":" + q(attach) + ",\"attach_size\":" + std::to_string((long long)attach_size) + ",\"in_reply_to\":" + q(in_reply_to) +
	                ",\"prio\":" + std::to_string(prio) + ",\"expire\":" + q(expire) + ",\"t\":" + num(t) + ",\"ids\":" + arr(ids) + ",\"resent_as\":" + q(resent_as) + ",\"net\":" + q(net) + ",\"box\":" + q(box) + ",\"moved\":" + num(moved);
	if (!members.empty()) {
		j += ",\"members\":[";
		for (size_t i = 0; i < members.size(); i++)
			j += (i ? "," : "") + std::string("{\"to\":") + q(members[i].to) + ",\"kind\":" + q(members[i].kind) + ",\"via\":" + q(members[i].via) + ",\"id\":" + q(members[i].id) + "}";
		j += "]";
	}
	if (rec) {
		j += ",\"recs\":[";
		bool f = true;
		for (const std::string &id : ids) {
			const std::string r = rec(id);
			if (r.empty()) continue;
			j += (f ? "" : ",") + r;
			f = false;
		}
		j += "]";
	}
	return j + "}";
}

MsgBox::MsgBox(std::string root_) : root(std::move(root_)), dir(root + "/.hf-sync/bundles"), file(dir + "/messages.json") { load(); }

void MsgBox::load()
{
	in_.clear();
	out_.clear();
	std::ifstream f(file, std::ios::binary);
	if (!f) return;
	std::stringstream ss;
	ss << f.rdbuf();
	jsonm::Value v;
	if (!jsonm::parse(ss.str(), v) || v.kind != jsonm::Value::OBJ) return;
	if (const jsonm::Value *a = v.get("inbox"))
		for (const jsonm::Value &x : a->a) {
			In i;
			i.id = x.str("id");
			i.kind = x.str("kind");
			i.src = x.str("src");
			i.from = x.str("from");
			i.to = x.str("to");
			i.cc = x.str("cc");
			i.subject = x.str("subject");
			i.text = x.str("text");
			i.file = x.str("file");
			i.sig = x.str("sig");
			i.sig_why = x.str("sig_why");
			i.net = x.str("net");
			i.attachments = strs(x.get("attachments"));
			i.notes = strs(x.get("notes"));
			i.t = x.num("t");
			i.got = x.num("got");
			i.prio = int(x.num("prio", 4));
			i.read = x.get("read") && x.get("read")->b;
			i.box = x.str("box");
			i.moved = x.num("moved");
			in_.push_back(i);
		}
	if (const jsonm::Value *a = v.get("sent"))
		for (const jsonm::Value &x : a->a) {
			Out o;
			o.sid = x.str("sid");
			o.kind = x.str("kind");
			o.to = strs(x.get("to"));
			o.subject = x.str("subject");
			o.text = x.str("text");
			o.attach = x.str("attach");
			o.attach_size = int64_t(x.num("attach_size"));
			o.in_reply_to = x.str("in_reply_to");
			o.prio = int(x.num("prio", 4));
			o.expire = x.str("expire");
			o.t = x.num("t");
			o.ids = strs(x.get("ids"));
			o.resent_as = x.str("resent_as");
			o.net = x.str("net");
			o.box = x.str("box");
			o.moved = x.num("moved");
			if (const jsonm::Value *m = x.get("members"); m && m->kind == jsonm::Value::ARR)
				for (const jsonm::Value &e : m->a) o.members.push_back(Out::Member{e.str("to"), e.str("kind"), e.str("via"), e.str("id")});
			out_.push_back(o);
		}
	const size_t n = in_.size() + out_.size();
	trim();
	if (in_.size() + out_.size() != n) save();
}

void MsgBox::trim()
{
	const double old = double(std::time(nullptr)) - TRASH_DAYS * 86400;
	for (const In &x : in_) if (x.box == "trash" && x.moved > 0 && x.moved < old) unlink_kept(x);
	in_.erase(std::remove_if(in_.begin(), in_.end(), [&](const In &x) { return x.box == "trash" && x.moved > 0 && x.moved < old; }), in_.end());
	out_.erase(std::remove_if(out_.begin(), out_.end(), [&](const Out &x) { return x.box == "trash" && x.moved > 0 && x.moved < old; }), out_.end());
	// over the keep limit: the oldest not archived go first (an archive is kept)
	auto cap = [&](auto &v) {
		size_t over = v.size() > keep ? v.size() - keep : 0;
		for (auto it = v.begin(); over && it != v.end();) if (it->box != "archive") { it = v.erase(it); over--; } else ++it;
	};
	cap(in_);
	cap(out_);
}

void MsgBox::unlink_kept(const In &x) const
{
	// only a file this station wrote under inbox/ (never anything a path could point elsewhere)
	if (x.file.empty() || x.file.find("..") != std::string::npos || x.file.compare(0, 6, "inbox/") != 0) return;
	::unlink((root + "/" + x.file).c_str());
}

std::string MsgBox::move(const std::vector<std::string> &in, const std::vector<std::string> &out, const std::string &to)
{
	if (to != "" && to != "archive" && to != "trash") return "no folder " + to + " (\"\", archive or trash)";
	const double t = double(std::time(nullptr));
	int n = 0;
	for (In &x : in_) if (std::find(in.begin(), in.end(), x.id) != in.end()) { x.box = to; x.moved = t; if (to == "trash") x.read = true; n++; }
	for (Out &x : out_) if (std::find(out.begin(), out.end(), x.sid) != out.end()) { x.box = to; x.moved = t; n++; }
	if (!n) return "none of them is in the list";
	save();
	return "";
}

std::string MsgBox::purge(const std::vector<std::string> &in, const std::vector<std::string> &out)
{
	const size_t n = in_.size() + out_.size();
	for (const In &x : in_) if (std::find(in.begin(), in.end(), x.id) != in.end()) unlink_kept(x);
	in_.erase(std::remove_if(in_.begin(), in_.end(), [&](const In &x) { return std::find(in.begin(), in.end(), x.id) != in.end(); }), in_.end());
	out_.erase(std::remove_if(out_.begin(), out_.end(), [&](const Out &x) { return std::find(out.begin(), out.end(), x.sid) != out.end(); }), out_.end());
	if (in_.size() + out_.size() == n) return "none of them is in the list";
	save();
	return "";
}

int MsgBox::empty_trash()
{
	std::vector<std::string> in, out;
	for (const In &x : in_) if (x.box == "trash") in.push_back(x.id);
	for (const Out &x : out_) if (x.box == "trash") out.push_back(x.sid);
	if (in.empty() && out.empty()) return 0;
	purge(in, out);
	return int(in.size() + out.size());
}

bool MsgBox::save() const
{
	std::string j = "{\"v\":1,\"inbox\":[";
	for (size_t i = 0; i < in_.size(); i++) j += (i ? ",\n" : "\n") + in_[i].json();
	j += "],\"sent\":[";
	for (size_t i = 0; i < out_.size(); i++) j += (i ? ",\n" : "\n") + out_[i].json(nullptr);
	j += "]}\n";
	Folder::mkpath(dir);
	return Folder(dir).write_atomic("messages.json", j, std::nullopt);
}

bool MsgBox::has(const std::string &kind, const std::string &id) const
{
	for (const In &x : in_) if (x.kind == kind && x.id == id) return true;
	return false;
}

std::string MsgBox::add_in(In x)
{
	if (x.text.size() > TEXT_MAX) x.text = x.text.substr(0, TEXT_MAX) + "\n[... the whole text is in " + x.file + "]";
	x.got = double(std::time(nullptr));   // (wall time: hfsync::now_s is monotonic)
	if (x.t <= 0) x.t = x.got;
	if (x.net.empty()) x.net = net;
	in_.push_back(x);
	trim();
	save();
	return x.json();
}

std::string MsgBox::on_message(const std::string &json)
{
	jsonm::Value v;
	if (!jsonm::parse(json, v) || v.kind != jsonm::Value::OBJ) return "";
	In x;
	x.id = v.str("id");
	if (x.id.empty() || has("msg", x.id)) return "";
	x.kind = "msg";
	x.src = x.from = v.str("src");
	x.to = v.str("dst");
	x.text = v.str("text");
	x.file = v.str("file");
	x.sig = v.str("sig");
	x.t = v.num("created");
	x.prio = int(v.num("prio", 4));
	return add_in(x);
}

std::string MsgBox::on_mail(const std::string &json)
{
	jsonm::Value v;
	if (!jsonm::parse(json, v) || v.kind != jsonm::Value::OBJ || v.str("event") != "received") return "";
	In x;
	x.id = v.str("id");
	if (x.id.empty() || has("mail", x.id)) return "";
	x.kind = "mail";
	x.src = v.str("src");
	x.from = v.str("from", x.src);
	x.to = v.str("to");
	const std::vector<std::string> cc = strs(v.get("cc"));
	for (const std::string &c : cc) x.cc += (x.cc.empty() ? "" : ", ") + c;
	x.subject = v.str("subject");
	x.text = v.str("text");
	x.file = v.str("file");
	x.sig = v.str("sig");
	x.t = v.num("date");
	x.attachments = strs(v.get("attachments"));
	x.notes = strs(v.get("notes"));
	return add_in(x);
}

std::string MsgBox::on_bundle(const std::string &json)
{
	jsonm::Value v;
	if (!jsonm::parse(json, v) || v.kind != jsonm::Value::OBJ) return "";
	if (v.str("role") != "dest" || v.str("type") != "file" || v.str("status") != "delivered") return "";
	// "delivered here: inbox/files/SRC/name (signed by ..., verified)": the file as written (a name taken gets " (2)")
	std::string d = v.str("detail");
	const std::string pre = "delivered here: ";
	if (d.compare(0, pre.size(), pre) != 0) return "";
	d = d.substr(pre.size());
	const std::string src = v.str("src");
	const std::string mark = " (signed by " + src + ", verified)";
	const size_t m = d.rfind(" (");
	std::string path = d;
	if (d.size() >= mark.size() && d.compare(d.size() - mark.size(), mark.size(), mark) == 0) path = d.substr(0, d.size() - mark.size());
	else if (m != std::string::npos && d.find("not verified as from", m) != std::string::npos) path = d.substr(0, m);
	const double created = v.num("created");
	for (const In &x : in_) if (x.kind == "file" && x.src == src && x.file == path && x.t == created) return "";   // (another chunk of it)
	In x;
	x.id = v.str("id");
	x.kind = "file";
	x.src = x.from = src;
	x.to = v.str("dst");
	x.file = path;
	x.subject = v.str("name");
	x.sig = v.str("sig");
	x.sig_why = v.str("sig_why");
	x.t = created;
	x.prio = int(v.num("prio", 4));
	const jsonm::Value *c = v.get("chunk");
	int64_t size = int64_t(v.num("size"));
	if (c && c->kind == jsonm::Value::ARR && c->a.size() == 2 && c->a[1].n > 1) size = 0;   // (a chunk's size is not the file's)
	x.text = size > 0 ? std::to_string((long long)size) + " bytes" : "";
	return add_in(x);
}

void MsgBox::add_sent(const Out &o)
{
	Out x = o;
	if (x.text.size() > TEXT_MAX) x.text = x.text.substr(0, TEXT_MAX);
	if (x.net.empty()) x.net = net;
	out_.push_back(x);
	trim();
	save();
}

MsgBox::Out *MsgBox::sent(const std::string &sid)
{
	for (Out &o : out_) if (o.sid == sid) return &o;
	return nullptr;
}

std::string MsgBox::set_read(const std::vector<std::string> &ids, bool read)
{
	bool any = false;
	for (In &x : in_)
		if (ids.empty() || std::find(ids.begin(), ids.end(), x.id) != ids.end()) {
			if (x.read != read) any = true;
			x.read = read;
		}
	if (any) save();
	return "";
}

std::string MsgBox::remove(const std::string &id)
{
	const size_t n = in_.size() + out_.size();
	in_.erase(std::remove_if(in_.begin(), in_.end(), [&](const In &x) { return x.id == id; }), in_.end());
	out_.erase(std::remove_if(out_.begin(), out_.end(), [&](const Out &x) { return x.sid == id; }), out_.end());
	if (in_.size() + out_.size() == n) return "no message " + id + " in the list";
	save();
	return "";
}

int MsgBox::unread() const
{
	int n = 0;
	for (const In &x : in_) n += (x.read || !x.box.empty()) ? 0 : 1;   // (unread in the Inbox)
	return n;
}

std::string MsgBox::json(const std::function<std::string(const std::string &id)> &rec, size_t max_in, size_t max_out) const
{
	// (the list stays small enough for one WebSocket message: a long text is cut here, whole in its file)
	auto cut = [](std::string s, const std::string &file) {
		if (s.size() <= LIST_TEXT_MAX) return s;
		size_t n = LIST_TEXT_MAX;
		while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;   // (not inside a UTF-8 character)
		return s.substr(0, n) + "\n[... cut here; the whole text is in " + (file.empty() ? std::string("its file") : file) + "]";
	};
	std::string j = "{\"inbox\":[";
	size_t k = 0;
	size_t ki = 0, ka = 0, kt = 0;   // per folder: the newest max_in of each
	for (auto it = in_.rbegin(); it != in_.rend(); ++it) {
		size_t &c = it->box.empty() ? ki : it->box == "archive" ? ka : kt;
		if (c >= max_in) continue;
		c++;
		In x = *it;
		x.text = cut(x.text, x.file);
		j += (k ? "," : "") + x.json();
		k++;
	}
	j += "],\"sent\":[";
	k = 0;
	size_t si = 0, sa = 0, st = 0;
	for (auto it = out_.rbegin(); it != out_.rend(); ++it) {
		size_t &c = it->box.empty() ? si : it->box == "archive" ? sa : st;
		if (c >= max_out) continue;
		c++;
		Out x = *it;
		x.text = cut(x.text, "");
		j += (k ? "," : "") + x.json(rec);
		k++;
	}
	return j + "],\"unread\":" + std::to_string(unread()) + "}";
}

std::string msg_b64_encode(const std::string &in)
{
	static const char *T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string o;
	o.reserve((in.size() + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < in.size(); i += 3) {
		const unsigned v = (unsigned((unsigned char)in[i]) << 16) | (unsigned((unsigned char)in[i + 1]) << 8) | unsigned((unsigned char)in[i + 2]);
		o += T[v >> 18]; o += T[(v >> 12) & 63]; o += T[(v >> 6) & 63]; o += T[v & 63];
	}
	if (i < in.size()) {
		unsigned v = unsigned((unsigned char)in[i]) << 16;
		if (i + 1 < in.size()) v |= unsigned((unsigned char)in[i + 1]) << 8;
		o += T[v >> 18]; o += T[(v >> 12) & 63];
		o += i + 1 < in.size() ? T[(v >> 6) & 63] : '=';
		o += '=';
	}
	return o;
}

bool msg_b64_decode(const std::string &in, std::string &out)
{
	out.clear();
	unsigned v = 0;
	int bits = 0, pad = 0;
	for (char ch : in) {
		const unsigned char c = (unsigned char)ch;
		int d;
		if (c >= 'A' && c <= 'Z') d = c - 'A';
		else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
		else if (c >= '0' && c <= '9') d = c - '0' + 52;
		else if (c == '+') d = 62;
		else if (c == '/') d = 63;
		else if (c == '=') { pad++; continue; }
		else if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
		else return false;
		if (pad) return false;   // (nothing after the padding)
		v = (v << 6) | unsigned(d);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out += char((v >> bits) & 0xFF);
		}
	}
	return pad <= 2;
}

std::string msg_mime_type(const std::string &name)
{
	const size_t dot = name.rfind('.');
	std::string e = dot == std::string::npos ? std::string() : name.substr(dot + 1);
	for (char &c : e) c = char(std::tolower((unsigned char)c));
	static const char *const M[][2] = {{"txt", "text/plain"}, {"csv", "text/csv"}, {"htm", "text/html"}, {"html", "text/html"}, {"jpg", "image/jpeg"},
	                                   {"jpeg", "image/jpeg"}, {"png", "image/png"}, {"gif", "image/gif"}, {"webp", "image/webp"}, {"pdf", "application/pdf"},
	                                   {"zip", "application/zip"}, {"json", "application/json"}, {"xml", "application/xml"}};
	for (auto &m : M) if (e == m[0]) return m[1];
	return "application/octet-stream";
}

}  // namespace hfsync
