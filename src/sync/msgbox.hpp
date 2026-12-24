// msgbox.hpp: what the Messages tab (docs/md/gui.md) shows, kept beside the bundle store: the messages, mail and
// files that arrived for this station (with the signature mark, read or not, training), and what was sent from the
// tab (to whom, the subject and text, the bundles that carry it). The status of a sent item is not kept here: it is
// the bundle layer's (bundle.hpp), joined at list time by the bundle ids. One small file, ROOT/.hf-sync/bundles/
// messages.json; the messages themselves stay where the bundle layer and the mail handler wrote them (inbox/<messages|mail|files>/<SRC>/, layout.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hfsync {

class MsgBox {
public:
	struct In {                           // something that arrived for this station
		std::string id;                   // its bundle's id (mail: the mail bundle's)
		std::string kind;                 // msg, mail or file
		std::string src;                  // the station that sent it (internet mail: the gateway)
		std::string from;                 // who wrote it: the call, or the internet address
		std::string to, cc, subject, text, file;   // file: relative to the sync root (inbox/<kind>/SRC/...)
		std::string sig, sig_why;         // verified / unknown / unsigned / bad ("" = not checked)
		std::string net;                  // a training network's name ("" = real traffic)
		std::vector<std::string> attachments, notes;
		double t = 0;                     // when it was written (the bundle's created, the mail's date)
		double got = 0;                   // when it arrived here
		int prio = 4;
		bool read = false;
		std::string box;                  // the folder: "" (Inbox), "archive" or "trash"
		double moved = 0;                 // when it went there (the Trash empties itself after TRASH_DAYS)
		std::string json() const;
	};
	struct Out {                          // something sent from the Messages tab
		std::string sid;                  // the first bundle's id: the item's handle
		std::string kind;                 // msg, mail or file (several kinds: the first)
		std::vector<std::string> to;      // the recipients as written
		std::string subject, text, attach, in_reply_to;
		int64_t attach_size = 0;
		int prio = 4;
		std::string expire;               // its expiry as written (expiry.hpp: "2d", "2026-12-31T18:00Z", "never"; "" = by class)
		double t = 0;
		std::vector<std::string> ids;     // every bundle that carries it (chunks, a copy per recipient)
		std::string resent_as;            // sent again as this item
		std::string net;
		std::string box;                  // "" (Sent), "archive" or "trash"
		double moved = 0;
		// an @alias in `to`, expanded at the source (nodes.hpp): each member, how it was reached and the bundle that
		// carries it (internet addresses share the one mail bundle to @INTERNET), so each member's status shows
		struct Member { std::string to, kind, via, id; };
		std::vector<Member> members;
		std::string json(const std::function<std::string(const std::string &id)> &rec) const;   // rec: a bundle's record JSON ("" = none)
	};

	std::string root, dir, file;          // the sync root; ROOT/.hf-sync/bundles; DIR/messages.json
	std::string net;                      // the training network now ("" = real)
	size_t keep = 2000;                   // the newest kept of each list

	explicit MsgBox(std::string root_);
	void load();
	bool save() const;

	// From the events (sync_iface.hpp): a msg bundle delivered here (bundle event "message"), mail delivered here
	// (gateway event "mail" received), a bundle record that changed (a file delivered here: "bundle"). The new item's
	// JSON, or "" when it is not new.
	std::string on_message(const std::string &json);
	std::string on_mail(const std::string &json);
	std::string on_bundle(const std::string &json);

	void add_sent(const Out &o);
	Out *sent(const std::string &sid);
	// read marks: ids ("" items: every one); "" = done, else why not
	std::string set_read(const std::vector<std::string> &ids, bool read);
	std::string remove(const std::string &id);   // from either list (the files stay)
	// A mail client's folders (docs/md/gui.md): move received (in) and sent (out) items to "" (back to Inbox/Sent),
	// "archive" or "trash"; purge deletes them for good, with a received item's kept file (inbox/...); empty_trash
	// purges the Trash. Trash older than TRASH_DAYS goes by itself (load, add). "" = done, else why not.
	static constexpr double TRASH_DAYS = 30;
	std::string move(const std::vector<std::string> &in, const std::vector<std::string> &out, const std::string &to);
	std::string purge(const std::vector<std::string> &in, const std::vector<std::string> &out);
	int empty_trash();
	int unread() const;

	// {"inbox":[...],"sent":[...],"unread":N}: newest first
	std::string json(const std::function<std::string(const std::string &id)> &rec, size_t max_in = 200, size_t max_out = 150) const;

	const std::vector<In> &inbox() const { return in_; }
	const std::vector<Out> &outbox() const { return out_; }

private:
	std::vector<In> in_;                  // oldest first
	std::vector<Out> out_;
	bool has(const std::string &kind, const std::string &id) const;
	void unlink_kept(const In &x) const;
	void trim();                          // the keep limits (archived items kept first) and the Trash's age
	std::string add_in(In x);
};

// An attachment from the GUI: standard base64 (whitespace skipped). false: not base64.
bool msg_b64_decode(const std::string &in, std::string &out);
std::string msg_b64_encode(const std::string &in);
// A MIME type for an attachment's name (the common ones; else application/octet-stream).
std::string msg_mime_type(const std::string &name);

}  // namespace hfsync
