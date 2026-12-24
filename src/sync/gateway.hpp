// gateway.hpp: services a station with the internet offers the network, and what every station does with them
// (docs/md/gateways.md). Each is a label, a request bundle and (where there is one) a reply bundle, carried by the
// bundle layer like anything else, so the user never picks a transport.
//
//   --gw-spacewx  fetch NOAA SWPC's space weather (at most every 15 minutes, cached, backing off on failure) and
//                 publish a signed bulletin (spacewx.hpp, about 105 bytes) of type "wx", class 2, to the group
//                 @SPACEWX: every member gets it; a newer one supersedes it; it lives 3 hours. The station holds
//                 @SPACEWX itself and says "spacewx" in its node record.
//   --gw-mail     mail bundles for @INTERNET (the nearest gateway) go out by SMTP through a configured smarthost, only
//                 from stations with a valid node record that the operator allows; mail arriving in a Maildir for
//                 CALL@<domain> (or <plus>+CALL@<domain>) from senders CALL allows comes back as a mail bundle to CALL.
//                 The station holds @INTERNET and says "mail" in its record.
// Every station: receives "wx" bulletins (keeps the newest, checks the signature against the source's node key) and
// "mail" bundles (written as an .eml file in inbox/mail/<SOURCE>/, and a "mail" event).
//
//   ROOT/.hf-sync/gateway/spacewx/   the SWPC files as last fetched (cache), published.bin
//   ROOT/.hf-sync/spacewx/           latest.bin, latest.src: the newest bulletin received (every station)
//   ROOT/.hf-sync/gateway/mail/      state.json (replies allowed, counts), spool/ (waiting for the smarthost),
//                                    refused/ (inbound mail not forwarded), held/ (attachments not sent)
//
// Network work (the HTTP fetches) runs on a thread of its own; SMTP runs in the bundle pass (with time limits) so the
// receipt says what happened. Both go through curl(1), the one tool that does HTTPS and SMTP with STARTTLS and
// authentication (no TLS library linked here).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "bundle.hpp"
#include "mail.hpp"
#include "nodes.hpp"
#include "spacewx.hpp"

#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace hfsync {

struct GatewayOpts {
	bool spacewx = false;                       // --gw-spacewx
	std::string swpc = "https://services.swpc.noaa.gov";   // where SWPC's files are (a mirror, a test server)
	double fetch_s = 900;                       // at most one fetch round in this long (15 minutes; tests: less)
	double ttl_s = 3 * 3600;                    // a bulletin's lifetime
	double republish_s = 150 * 60;              // a new bulletin at least this often (before the last expires)
	double change_s = 30 * 60;                  // a material change goes at once, but not twice in this long
	std::string mail;                           // --gw-mail FILE: the mail gateway's settings ("" = off)
};

// The mail gateway's settings (the --gw-mail file, JSON).
struct MailGwConfig {
	std::string domain;                         // CALL@domain (inbound), and the From: of outbound mail
	std::string plus;                           // also <plus>+CALL@domain ("" = not)
	std::string smtp;                           // the smarthost: smtp://host:port or smtps://host:port
	bool starttls = true;                       // smtp://: STARTTLS required (off only for a local test server)
	std::string auth_file;                      // "user:password" (the first line that is not a # comment); "" = none
	std::string envelope_from;                  // the SMTP sender ("" = CALL@domain)
	std::vector<std::string> allow;             // stations that may send through this gateway
	bool allow_any_known = false;               // ... or any station with a valid node record
	std::map<std::string, std::vector<std::string>> allow_in;   // CALL -> internet senders it takes mail from ("*@example.org")
	bool allow_in_replies = true;               // whoever a station mailed may write back
	bool allow_bounces = true;                  // delivery reports (multipart/report from mailer-daemon/postmaster)
	std::string maildir;                        // polled for inbound mail ("" = no inbound)
	double poll_s = 60;
	int64_t max_out = 256 * 1024;               // the largest outbound mail (bytes: body + attachments)
	int64_t max_in = 16 * 1024;                 // the longest inbound text sent on (the rest cut, with a note)
	int64_t in_attach_max = 0;                  // inbound attachments sent on up to this many bytes in all (0: none)
	int in_class = 4;
	int max_per_day = 50;                       // outbound mails per station per day
	double retry_h = 48;                        // a mail the smarthost did not take: tried again this long, then bounced
	std::string err;                            // why the file could not be used ("" = fine)
	static MailGwConfig load(const std::string &path);
	bool sender_allowed(const std::string &call) const;
};

// curl(1) as a child process: argv (argv[0] = "curl"), what to give it on stdin; its stdout and stderr; the exit code
// (-1: could not run; -2: killed after timeout_s).
int run_curl(const std::vector<std::string> &argv, const std::string &in, std::string &out, std::string &err, double timeout_s);

class Gateway {
public:
	std::string root, me, dir;                  // the sync root; this station; ROOT/.hf-sync/gateway
	GatewayOpts opts;
	Bundles *bundles = nullptr;
	Nodes *nodes = nullptr;
	// "spacewx" (a bulletin: published or received), "mail" (an event: received, sent, spooled, refused, inbound,
	// bounced, ...), "info" ({text})
	std::function<void(const std::string &kind, const std::string &json)> emit;
	std::function<double()> clock;              // UTC seconds (tests); unset: time(nullptr)
	// The network, replaceable for tests (default: curl). http_get: the body of a URL. smtp: one message to its
	// recipients; returns 0 sent, 1 refused for good (5xx), 2 try again later; reply: the server's words.
	std::function<bool(const std::string &url, std::string &body, std::string &err)> http_get;
	std::function<int(const std::string &from, const std::vector<std::string> &rcpt, const std::string &msg, std::string &reply)> smtp;

	Gateway(std::string root_, std::string mycall, GatewayOpts o);
	~Gateway();
	Gateway(const Gateway &) = delete;
	Gateway &operator=(const Gateway &) = delete;

	// The handlers for "wx" and "mail"; the labels and services this station's gateways hold; the fetch thread.
	void attach(Bundles &b, Nodes &n);
	// After each bundle pass: publish a bulletin that is due, read the Maildir, try the spool again.
	void tick();

	// The API (sync_iface.hpp "gateway"): {"op":"spacewx"|"subscribe"|"mail_send"|"status",...}. kind_out: the event
	// the answer goes as ("spacewx", "mail_result", "gateway").
	std::string request(const std::string &json, std::string &kind_out);

	// Mail from this station: recipients are call signs or internet addresses; one bundle per call, one to @INTERNET
	// for every internet address. ids: the bundles made. "" = sent on its way, else why not.
	std::string mail_send(MailMsg m, int prio, std::vector<std::string> &ids, int64_t ttl = 0);   // ttl: as Bundles::submit's

	// What arrives (also for the tests)
	std::string on_wx(const Bundle &b);
	std::string on_mail(const Bundle &b, const std::string &inbox_dir);
	// One inbound message (the bytes of a file in the Maildir): forwarded to its stations, or refused (why). For tests too.
	std::string inbound(const std::string &raw, std::vector<std::string> &ids);

	bool have_wx() const { return wx_.t > 0; }
	// fetch SWPC's files now, past any back-off (the operator's "refresh"; a test going on line)
	void fetch_now();
	const WxBulletin &wx() const { return wx_; }
	std::string status_json() const;
	const MailGwConfig &mail_config() const { return mcfg_; }

private:
	// space weather
	WxBulletin wx_;                             // the newest known here (published or received)
	WxBulletin pub_;                            // the last this station published
	double pub_at_ = 0;
	std::thread th_;
	std::mutex m_;
	std::condition_variable cv_;
	bool run_ = false;
	bool kick_ = false;
	bool ready_ = false;                        // (under m_) a bulletin from the fetch thread
	WxBulletin next_;                           // (under m_)
	std::string fetch_note_;                    // (under m_) the last round's problems
	double fetch_at_ = 0;                       // (under m_)
	void fetch_loop();
	void publish(WxBulletin b);
	void keep_wx(const WxBulletin &b, const std::string &raw, const char *how);
	// mail
	MailGwConfig mcfg_;
	double next_poll_ = 0, next_spool_ = 0;
	std::map<std::string, std::set<std::string>> replies_;   // CALL -> internet addresses it has mailed
	std::map<std::string, std::pair<int64_t, int>> sent_day_;   // CALL -> (UTC day, mails sent that day)
	bool mail_on() const { return !opts.mail.empty() && mcfg_.err.empty(); }
	std::string outbound(const Bundle &b, const MailMsg &m);
	bool sender_in_ok(const std::string &call, const std::string &from, const std::vector<std::pair<std::string, std::string>> &hdr) const;
	void poll_maildir();
	void retry_spool();
	void bounce(const std::string &call, const MailMsg &m, const std::string &why);
	std::string deliver_local(const std::string &src, const MailMsg &m, const std::string &id, const std::string &inbox_dir, const std::string &sig = "");
	void load_state();
	void save_state() const;
	void ev(const std::string &kind, const std::string &json) { if (emit) emit(kind, json); }
	void mail_ev(const std::string &event, const std::string &src, const std::string &dst, const std::string &subject, const std::string &detail);
	double now() const;
};

}  // namespace hfsync
