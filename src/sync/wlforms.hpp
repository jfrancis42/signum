// wlforms.hpp: the Winlink Standard Forms (docs/md/forms.md "Winlink Standard Forms"). Each station downloads the
// current set itself (Update Forms: the same source Pat uses, api.getpat.io), keeps the original files, and adapts
// every template into a Signum form definition, so on the Signum network only the compact report travels. When such
// a form leaves the Signum network (an internet address, through a mail gateway; or copied out for Pat / Winlink
// Express) it is turned back into what Winlink programs expect: the message text from the template, and the
// RMS_Express_Form_<display form>.xml attachment with the answers. An incoming RMS_Express_Form_*.xml is read back and
// matched to the adapted form (best effort).
//
// Nothing of Winlink's forms is shipped with Signum: their licence is not stated in the download. The format knowledge
// (template keywords, insertion tags, the XML layout, the update endpoint) comes from Pat (github.com/la5nta/pat,
// MIT, internal/forms/): ideas only, reimplemented here.
//
// The forms' JavaScript is NEVER run: the input form's HTML is read as text (its input, select, textarea and label
// elements) to choose each field's kind and choices. What a script would fill in (a hidden field with no fixed value)
// becomes an ordinary text field, and the form is then marked "adapted (approximate)".
//
//   ROOT/.hf-sync/forms/winlink/files/          the unpacked Standard Forms (the originals: the round trip, display)
//   ROOT/.hf-sync/forms/winlink/state.json      the installed version, the last update, its counts and problems
//   ROOT/.hf-sync/forms/winlink/seq             the message sequence number (<SeqNum>, SeqInc:)
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../util/json_mini.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hfsync {

struct FormDef;

constexpr int WL_ADAPTER = 1;            // the adapter's revision: part of every adapted form's version number
inline const char *WL_ORIGIN = "winlink-standard";
inline const char *WL_LATEST_URL = "https://api.getpat.io/v1/forms/standard-templates/latest";

// ---- a zip archive (stored and deflate entries only; every name checked; never more than the limits)
struct ZipEntry { std::string name, data; int64_t mtime = 0; };
// "" = good. Names with "..", a leading "/" or "\" or a drive are refused (zip-slip); directories are skipped.
std::string zip_read(const std::string &zip, std::vector<ZipEntry> &out, size_t max_total = 64u << 20, size_t max_files = 5000);

// ---- the template (.txt)
struct WlTemplate {
	std::string input, display, reply;   // Form: <input>,<display>  ReplyTemplate: <reply>  (as written)
	std::string to, cc, subject;
	std::vector<std::pair<std::string, std::string>> defs;   // Def: name=value (in order)
	bool seqinc = false;
	std::vector<std::string> vars;       // <var X> in first-seen order (as written; matched without case)
	bool is_template = false;            // it has Form: or Msg:
};
WlTemplate wl_parse_template(const std::string &text);
// The text as UTF-8 (a byte-order mark dropped; Windows-1252 made UTF-8 when it is not UTF-8 already)
std::string wl_text_utf8(const std::string &raw);

// ---- the input form's HTML, read as text (never run)
struct WlControl {
	std::string name;                    // as written (matched without case)
	std::string type;                    // text, textarea, select, radio, checkbox, hidden
	std::vector<std::string> options;    // select (option values), radio and checkbox (their values)
	std::string value;                   // value="" (inputs), the text (textarea)
	std::string label, title, placeholder;
	int maxlength = 0, rows = 0;
	bool required = false, readonly = false, hidden = false, multiple = false, js_options = false;
};
// controls by lower-case name, in document order (order: the names in order)
void wl_scan_html(const std::string &html, std::map<std::string, WlControl> &ctl, std::vector<std::string> &order);

// ---- adapting one template
struct WlAdapted {
	std::string rel;                     // the template's path in the set ("ICS USA Forms/ICS213 General Message.txt")
	std::string name;                    // the Signum form's name
	std::string text;                    // the definition (JSON)
	std::string status;                  // "full", "approximate", "failed", "skipped" (not a template)
	std::vector<std::string> notes;      // why approximate / failed
	int fields = 0;
};
// find: a referenced file's contents by name, as Pat resolves it (beside the template, then anywhere in the set,
// without case, guessing .html/.0/.txt). std_version "1.1.23.0", issued (UTC s): when the set was published.
WlAdapted wl_adapt(const std::string &rel, const std::string &raw, const std::string &name,
                   const std::function<bool(const std::string &ref, std::string &data, std::string &found)> &find,
                   const std::string &std_version, int64_t issued);
// The form version for a Standard Forms version: (B*1000 + C)*10 + WL_ADAPTER for "A.B.C.D" (1.1.23.0 -> 10231).
int wl_form_version(const std::string &std_version);
int wl_version_cmp(const std::string &a, const std::string &b);   // <0, 0, >0 ("1.1.23.0" against "1.1.22.0")

// ---- a whole set (the unpacked files): adapt every template. Names are made unique, deterministically.
struct WlSetResult {
	std::string version;                 // Standard_Forms_Version.dat
	int64_t issued = 0;
	std::vector<WlAdapted> forms;
	int full = 0, approx = 0, failed = 0, skipped = 0;
};
WlSetResult wl_adapt_set(const std::map<std::string, std::string> &files, const std::string &version_hint);

// ---- the round trip out: a Winlink message from a definition and answers
struct WlContext {
	std::string call;                    // the sender (MsgSender, Callsign, senders_callsign)
	int64_t t = 0;                       // when it was filled in (UTC s)
	bool have_pos = false;
	double lat = 0, lon = 0;
	std::string grid;                    // the locator to give (grid_square, <GridSquare>)
	std::string program = "Signum";      // ProgramVersion, rms_express_version
	long seq = 0;                        // <SeqNum>
};
struct WlMessage {
	std::string to, cc, subject, body;   // body: "\n" line ends, as Pat builds it
	std::string xml_name, xml;           // "" when the template has no display form
	std::vector<std::pair<std::string, std::string>> extra;   // attached_textN / attached_fileN attachments: name, text
	std::map<std::string, std::string> values;                // what went into the XML (lower-case names)
	long seq = 0;                                             // the sequence number after the template's SeqInc: / SeqSet: (to keep)
};
// Is this definition an adapted Winlink form? (its "winlink" block, with the template)
bool wl_is_winlink(const FormDef &d);
// values: by field id, as text (a choice's text; a multiple choice's first; a number as written). "" = good.
std::string wl_render(const FormDef &d, const std::map<std::string, std::string> &values, const WlContext &cx, WlMessage &out);

// ---- the round trip in: an RMS_Express_Form XML
struct WlXml {
	std::map<std::string, std::string> params;                // form_parameters (lower-case names)
	std::vector<std::pair<std::string, std::string>> vars;    // variables, as written
};
bool wl_xml_parse(const std::string &xml, WlXml &out, std::string &err);
bool wl_is_form_xml_name(const std::string &attachment_name);   // RMS_Express_Form_*.xml (any case)

// ---- Update Forms: the download, in a thread of its own (the sync worker never waits on it)
struct WlUpdateJob;
class WlUpdater {
public:
	std::string dir;                     // ROOT/.hf-sync/forms/winlink
	// the network (default: curl, gateway.hpp run_curl): a URL's body into a file; "" = good
	std::function<std::string(const std::string &url, const std::string &file, size_t max_bytes)> fetch;

	explicit WlUpdater(std::string dir_);
	~WlUpdater();
	// start: url of the "latest" JSON ("" = Pat's); force: adapt again even when the version is the installed one.
	// "" = started; else why not (one is running).
	std::string start(const std::string &url, bool force);
	bool running() const;
	// A finished job, once: its adapted forms (to go in the library) and the status. false: nothing new.
	bool collect(WlSetResult &res, std::string &status_json);
	std::string status_json() const;     // {"state":..., "version":..., "installed":..., "last_update":..., counts, errors}
	// Adapt the installed files again (no download): for a new Signum's adapter, or after the library lost them
	std::string readapt(WlSetResult &res);
	// Every file of the installed set by its path (the originals), and one by path
	std::vector<std::string> files() const;
	bool file(const std::string &rel, std::string &data) const;
	std::string installed_version() const;
	long next_seq(int inc);              // SeqInc: the number after incrementing (inc 0: the current one)

private:
	std::shared_ptr<WlUpdateJob> job_;
	std::thread th_;
	mutable std::mutex m_;
	void save_state(const std::string &json) const;
};

}  // namespace hfsync
