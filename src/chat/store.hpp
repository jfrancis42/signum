// store.hpp: the chat message store — one conversation per peer call sign, persisted append-only to
// chat.jsonl, reloaded on start. Statuses: queued -> sent -> delivered/failed (outgoing); received
// (incoming). A message typed while no link is up waits queued and goes at the next connect.
//
// The on-disk format matches hf-tools/chat (hf_chat/store.py): JSONL of {"e":"msg",...} / {"e":"status",...}
// / {"e":"read",...} records, so the two programs can share a history directory. Spec: research/chat-interop.md.
//
// The store is used from the station's audio loop, which must never wait on the disk: a record is applied in
// memory at once and appended (with fsync, ~12 ms each on minime) by a writer thread of its own (Writer below),
// in order. A load reads the file and then the records still waiting to be written (applying a record twice
// changes nothing), so it always sees every record written before it.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../util/json_mini.hpp"

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>

#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace chat {

inline const char *QUEUED = "queued", *SENT = "sent", *DELIVERED = "delivered", *FAILED = "failed", *RECEIVED = "received";
constexpr size_t MAX_TEXT = 1000;        // UTF-8 bytes per message; longer is split by the caller

// A message id: the time in milliseconds (11 hex) + 3 random bytes (6 hex), as hf-chat makes them.
inline std::string new_id()
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	const uint64_t ms = uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec / 1000000);
	unsigned char r[3] = {0, 0, 0};
	if (int fd = ::open("/dev/urandom", O_RDONLY); fd >= 0) { (void)!::read(fd, r, 3); ::close(fd); }
	char b[32];
	std::snprintf(b, sizeof b, "%011llx%02x%02x%02x", (unsigned long long)ms, r[0], r[1], r[2]);
	return b;
}

inline double now_s()
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return double(ts.tv_sec) + double(ts.tv_nsec) / 1e9;
}

// The chat files' writer: appends each record to its file, fsync'd, in the order given, on a thread of its own
// (normal priority). A record stays in the queue until it is on disk, so pending() lists every record not yet
// readable from the file. Drained at exit.
class Writer {
public:
	static Writer &get() { static Writer w; return w; }

	void append(const std::string &path, const std::string &record)
	{
		{
			std::lock_guard<std::mutex> g(m_);
			q_.emplace_back(path, record);
			if (!th_.joinable()) th_ = std::thread([this] { loop(); });
		}
		cv_.notify_one();
	}
	// the records for `path` not yet written (take this BEFORE reading the file: a record is in one or the other)
	std::vector<std::string> pending(const std::string &path)
	{
		std::vector<std::string> out;
		std::lock_guard<std::mutex> g(m_);
		for (const auto &r : q_) if (r.first == path) out.push_back(r.second);
		return out;
	}
	// wait until everything given so far is on disk (tests, shutdown)
	void drain()
	{
		std::unique_lock<std::mutex> g(m_);
		done_cv_.wait(g, [this] { return q_.empty(); });
	}
	~Writer()
	{
		{ std::lock_guard<std::mutex> g(m_); stop_ = true; }
		cv_.notify_one();
		if (th_.joinable()) th_.join();
	}

private:
	std::mutex m_;
	std::condition_variable cv_, done_cv_;
	std::deque<std::pair<std::string, std::string>> q_;
	std::thread th_;
	bool stop_ = false;

	void loop()
	{
		{ sched_param sp{}; pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp); }   // never the audio loop's SCHED_FIFO
		for (;;) {
			std::pair<std::string, std::string> r;
			{
				std::unique_lock<std::mutex> g(m_);
				cv_.wait(g, [this] { return !q_.empty() || stop_; });
				if (q_.empty()) return;  // stopping, and everything is written
				r = q_.front();
			}
			write_now(r.first, r.second);
			{
				std::lock_guard<std::mutex> g(m_);
				q_.pop_front();
				if (q_.empty()) done_cv_.notify_all();
			}
		}
	}

	static void write_now(const std::string &path, const std::string &record)
	{
		mkpath(path.substr(0, path.rfind('/')));
		FILE *f = std::fopen(path.c_str(), "a+");
		if (!f) return;
		// a torn last line (a crash mid-write): end it so this record starts on its own
		if (std::fseek(f, 0, SEEK_END) == 0 && std::ftell(f) > 0) {
			std::fseek(f, -1, SEEK_END);
			if (std::fgetc(f) != '\n') std::fputc('\n', f);
		}
		std::fputs(record.c_str(), f);
		std::fputc('\n', f);
		std::fflush(f);
		::fsync(::fileno(f));
		std::fclose(f);
	}

public:
	static void mkpath(const std::string &p)
	{
		std::string cur;
		for (size_t i = 0; i <= p.size(); i++) {
			if (i == p.size() || p[i] == '/') {
				if (!cur.empty() && cur != ".") ::mkdir(cur.c_str(), 0755);
				if (i < p.size()) cur.push_back('/');
			} else cur.push_back(p[i]);
		}
	}
};

struct Message {
	std::string id, text;
	std::string dir;                     // "out" (this station wrote it) or "in"
	double ts = 0;                       // the author's clock (UTC seconds)
	std::string status = QUEUED;
	double at = 0;                       // when this station stored it / last changed its status
	int attempts = 0;                    // links it went out on without an ACK (out)
	std::string note;
	int seq = 0;                         // position in the conversation

	// The JSON object sent to the GUI / WebSocket.
	std::string json() const
	{
		char tb[64], ab[64];
		std::snprintf(tb, sizeof tb, "%.3f", ts);
		std::snprintf(ab, sizeof ab, "%.3f", at);
		return "{\"id\":" + jsonm::quote(id) + ",\"dir\":" + jsonm::quote(dir) + ",\"text\":" + jsonm::quote(text) +
		       ",\"ts\":" + tb + ",\"status\":" + jsonm::quote(status) + ",\"at\":" + ab + ",\"attempts\":" +
		       std::to_string(attempts) + ",\"seq\":" + std::to_string(seq) + "}";
	}
};

class Conversation {
public:
	std::string peer, dir;               // dir = the directory holding this peer's chat.jsonl
	int torn = 0;                        // unreadable lines found at load (a crash while writing)
	double last_read = 0;

	Conversation(std::string peer_, std::string dir_) : peer(std::move(peer_)), dir(std::move(dir_)) {}

	std::string path() const { return dir + "/chat.jsonl"; }

	Conversation &load()
	{
		msgs_.clear();
		by_id_.clear();
		seen_in_.clear();
		torn = 0;
		last_read = 0;
		const std::vector<std::string> pend = Writer::get().pending(path());   // (before the file: see Writer)
		FILE *f = std::fopen(path().c_str(), "r");
		if (!f) { apply_all(pend); return *this; }
		std::string line;
		int c;
		auto flush = [&] {
			while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) line.pop_back();
			if (!line.empty()) {
				jsonm::Value v;
				if (jsonm::parse(line, v) && v.kind == jsonm::Value::OBJ) apply(v);
				else torn++;
			}
			line.clear();
		};
		while ((c = std::fgetc(f)) != EOF) {
			if (c == '\n') flush();
			else line.push_back(char(c));
		}
		flush();
		std::fclose(f);
		apply_all(pend);
		return *this;
	}

	Message *get(const std::string &id)
	{
		auto it = by_id_.find(id);
		return it == by_id_.end() ? nullptr : it->second;
	}
	bool have_incoming(const std::string &id) const { return seen_in_.count(id) != 0; }

	std::vector<Message *> queued()
	{
		std::vector<Message *> out;
		for (auto &m : msgs_) if (m->dir == "out" && m->status == QUEUED) out.push_back(m.get());
		return out;
	}
	std::vector<Message *> unacked()
	{
		std::vector<Message *> out;
		for (auto &m : msgs_) if (m->dir == "out" && m->status == SENT) out.push_back(m.get());
		return out;
	}
	const std::vector<std::unique_ptr<Message>> &all() const { return msgs_; }
	int unread() const
	{
		int n = 0;
		for (auto &m : msgs_) if (m->dir == "in" && m->at > last_read) n++;
		return n;
	}

	// A message this station wrote (queued until a link is up). Empty id returned if the text is empty/too long.
	Message *add_out(const std::string &text, double now = -1)
	{
		if (text.empty() || text.find_first_not_of(" \t\r\n") == std::string::npos) return nullptr;
		if (text.size() > MAX_TEXT) return nullptr;
		const double t = now < 0 ? now_s() : now;
		const std::string id = new_id();
		char tb[64];
		std::snprintf(tb, sizeof tb, "%.3f", t);
		write(std::string("{\"e\":\"msg\",\"id\":") + jsonm::quote(id) + ",\"dir\":\"out\",\"text\":" + jsonm::quote(text) +
		      ",\"ts\":" + tb + ",\"status\":\"queued\",\"at\":" + tb + ",\"attempts\":0}");
		return get(id);
	}

	// A message from the other station. nullptr: seen before (a duplicate).
	Message *add_in(const std::string &id, const std::string &text, double ts, double now = -1)
	{
		if (seen_in_.count(id)) return nullptr;
		const double t = now < 0 ? now_s() : now;
		char tsb[64], ab[64];
		std::snprintf(tsb, sizeof tsb, "%.3f", ts);
		std::snprintf(ab, sizeof ab, "%.3f", t);
		write(std::string("{\"e\":\"msg\",\"id\":") + jsonm::quote(id) + ",\"dir\":\"in\",\"text\":" + jsonm::quote(text) +
		      ",\"ts\":" + tsb + ",\"status\":\"received\",\"at\":" + ab + "}");
		return get(id);
	}

	Message *set_status(const std::string &id, const std::string &status, int attempts = -1, const std::string &note = "", double now = -1)
	{
		Message *m = get(id);
		if (!m) return nullptr;
		if (m->status == status && (attempts < 0 || attempts == m->attempts) && note == m->note) return m;
		const double t = now < 0 ? now_s() : now;
		char ab[64];
		std::snprintf(ab, sizeof ab, "%.3f", t);
		write(std::string("{\"e\":\"status\",\"id\":") + jsonm::quote(id) + ",\"status\":" + jsonm::quote(status) +
		      ",\"attempts\":" + std::to_string(attempts < 0 ? m->attempts : attempts) + ",\"note\":" + jsonm::quote(note) +
		      ",\"at\":" + ab + "}");
		return m;
	}

	void mark_read(double now = -1)
	{
		const double t = now < 0 ? now_s() : now;
		char ab[64];
		std::snprintf(ab, sizeof ab, "%.3f", t);
		write(std::string("{\"e\":\"read\",\"at\":") + ab + "}");
	}

private:
	std::vector<std::unique_ptr<Message>> msgs_;
	std::unordered_map<std::string, Message *> by_id_;
	std::set<std::string> seen_in_;

	void apply(const jsonm::Value &e)
	{
		const std::string kind = e.str("e");
		if (kind == "msg") {
			const std::string id = e.str("id");
			if (id.empty() || by_id_.count(id)) return;
			auto m = std::make_unique<Message>();
			m->id = id;
			m->dir = e.str("dir");
			m->text = e.str("text");
			m->ts = e.num("ts");
			m->status = e.str("status", QUEUED);
			m->at = e.num("at", m->ts);
			m->attempts = int(e.num("attempts", 0));
			m->note = e.str("note");
			m->seq = int(msgs_.size()) + 1;
			Message *p = m.get();
			msgs_.push_back(std::move(m));
			by_id_[id] = p;
			if (p->dir == "in") seen_in_.insert(id);
		} else if (kind == "status") {
			Message *m = get(e.str("id"));
			if (m) {
				m->status = e.str("status", m->status);
				m->attempts = int(e.num("attempts", m->attempts));
				m->note = e.str("note");
				m->at = e.num("at", m->at);
			}
		} else if (kind == "read") {
			last_read = std::max(last_read, e.num("at"));
		}
	}

	// Apply one JSON record to the in-memory state, and hand it to the writer (appended, fsync'd, off this thread).
	void write(const std::string &record)
	{
		Writer::get().append(path(), record);
		jsonm::Value v;
		if (jsonm::parse(record, v) && v.kind == jsonm::Value::OBJ) apply(v);
	}

	void apply_all(const std::vector<std::string> &records)
	{
		for (const std::string &r : records) {
			jsonm::Value v;
			if (jsonm::parse(r, v) && v.kind == jsonm::Value::OBJ) apply(v);
		}
	}

	static void mkpath(const std::string &p) { Writer::mkpath(p); }
};

}  // namespace chat
