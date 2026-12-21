// mail.hpp: mail as bundles (docs/md/gateways.md). A mail is a bundle of type "mail" whose payload is a compact,
// versioned encoding of the parts a person reads (no RFC 5322 header block on the air): the recipients, the
// subject, the body as UTF-8 text, attachments only where they were allowed. Mail between Signum stations goes to the
// call; mail for the internet goes to the anycast label @INTERNET (the nearest mail gateway), which turns it into an
// RFC 5322 message and sends it by SMTP. Mail from the internet for CALL@<the gateway's domain> comes back as a mail
// bundle from the gateway to CALL.
//
// The payload, byte by byte: 1 (the format), then tags to the end, each a varint tag, a varint length and the value:
//   1 to, 2 cc, 3 bcc (each repeatable: a call sign, or an internet address "Name <a@b>")   4 from (internet mail:
//   the original sender)   5 subject   6 date (varint, UTC s; absent: the bundle's created)   7 message-id
//   8 in-reply-to   9 reply-to   10 the body (UTF-8)   11 an attachment (name: length byte + bytes; type: length
//   byte + bytes; the rest: the data)   12 a note from a gateway ("attachment x.pdf, 2.1 MB, not sent: ...")
// An unknown tag is kept and passed on (a newer station's).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hfsync {

constexpr int MAIL_FORMAT = 1;
inline const char *MAIL_TYPE = "mail";
inline const char *MAIL_INTERNET = "INTERNET";   // the anycast label of the mail gateways

struct MailAttachment {
	std::string name, type, data;
};

struct MailMsg {
	std::vector<std::string> to, cc, bcc;      // call signs ("N0CCC") or internet addresses ("Bob <bob@example.org>")
	std::string from;                          // internet mail: who sent it ("" for mail a station wrote)
	std::string subject, msgid, in_reply_to, reply_to;
	int64_t date = 0;                          // UTC s (0: the bundle's created)
	std::string body;                          // UTF-8 text
	std::vector<MailAttachment> att;
	std::vector<std::string> notes;            // what a gateway did to it (attachments left out, a body cut)
	std::vector<std::pair<uint32_t, std::string>> unknown;   // tags this station does not know: kept

	int64_t size() const;                      // body + attachments, bytes
};

std::string mail_encode(const MailMsg &m);
bool mail_decode(const std::string &payload, MailMsg &m, std::string &err);

// Addresses.
bool mail_is_internet(const std::string &a);   // "x@y.z" (with a dot in the domain) in any of its written forms
std::string mail_addr_spec(const std::string &a);   // "Bob <Bob@Example.ORG>" -> "Bob@example.org" ("" when none)
std::vector<std::string> mail_split_list(const std::string &header);   // "a@b, \"Smith, J\" <j@c>" -> each
std::string mail_call_of(const std::string &local);   // a local part that is a call sign (upper case) or ""

// RFC 5322 out (CRLF line ends, MIME, UTF-8 headers RFC 2047-encoded). src: the station that wrote it (its From:
// when m.from is empty: "SRC <SRC@domain>"); calls among the recipients are written CALL@domain; bcc never appears.
// date: UTC s. extra: header lines added as they are ("X-Signum-Gateway: N0GQ").
std::string mail_to_rfc5322(const MailMsg &m, const std::string &src, const std::string &domain, int64_t date, const std::string &msgid,
                            const std::vector<std::string> &extra);
// RFC 5322 in: headers (unfolded, RFC 2047 decoded), the text body (text/plain preferred; HTML turned into text
// when there is nothing else; quoted-printable and base64 undone; ISO-8859-1 and windows-1252 made UTF-8), every
// other part as an attachment. hdr: every header (lower-case name, decoded value), for the gateway's checks.
bool mail_from_rfc5322(const std::string &text, MailMsg &m, std::vector<std::pair<std::string, std::string>> &hdr, std::string &err);
int64_t mail_parse_date(const std::string &d);   // an RFC 5322 Date: header -> UTC s (0 when not one)

// Pieces (also for the tests)
std::string mail_b64_encode(const std::string &d, size_t line = 76);
std::string mail_b64_decode(const std::string &s);   // lenient: skips whitespace and junk
std::string mail_qp_decode(const std::string &s);
std::string mail_qp_encode(const std::string &s);
std::string mail_header_decode(const std::string &v);   // RFC 2047 encoded words -> UTF-8
std::string mail_header_encode(const std::string &v);   // UTF-8 -> RFC 2047 (B) when not plain ASCII
std::string mail_to_utf8(const std::string &s, const std::string &charset);
std::string mail_html_text(const std::string &html);
bool mail_utf8_ok(const std::string &s);

}  // namespace hfsync
