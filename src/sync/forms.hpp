// forms.hpp: forms on top of the bundle layer (docs/md/forms.md). A form definition (a small, versioned JSON file:
// name, version, fields, a default destination and class) is sent once; a station that fills it in ships only a
// compact binary fill-in (the form's name, version and a 4-byte tag of the definition, the sender, the time, a
// position, and the answers by field index: a choice as its index, a multiple choice as a bitmask, text as UTF-8).
// Both travel as bundles (types "form", "fill" and "formreq"), so the user names a destination (a call or an
// @label) and nothing else: which links carry them is the bundle layer's business.
//
//   ROOT/.hf-sync/forms/lib/<name>/v<N>.json   the library: every version kept (old fill-ins stay readable)
//   ROOT/.hf-sync/forms/fills.json             the fill-ins sent and received (raw bytes, decoded on demand)
//   ROOT/.hf-sync/forms/meta.json              where each form was sent (the stations expected to answer)
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../util/json_mini.hpp"
#include "nodes.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hfsync {

class Bundles;

constexpr int FORM_SCHEMA = 1;          // "signum_form": the definition's schema; a newer one is refused (said why)
constexpr int FILL_FORMAT = 1;          // the fill-in's first byte
constexpr size_t FORM_MAX_BYTES = 16384;   // a definition larger than this is refused
constexpr int FORM_MAX_FIELDS = 64;
constexpr int FORM_TEXT_MAX = 4096;     // a text answer's hard limit (bytes), whatever the form says

struct FormField {
	std::string id;                     // short, stable across versions: [a-z0-9_], 1-16 (results match on it)
	std::string kind;                   // text, one (pick only one), many (pick any), number, position
	std::string label, help;
	bool required = false;
	int max = 0;                        // text: the longest answer in bytes (0: FORM_TEXT_MAX)
	int lines = 1;                      // text: lines shown when filling in
	std::vector<std::string> choices;   // one, many
	std::vector<std::string> colors;    // one: a colour per choice ("#rrggbb"), optional
	bool has_min = false, has_max = false;
	double min = 0, maxv = 0;           // number
	int decimals = 0;                   // number: digits after the point (0-6); the value is sent as an integer
	std::string unit;                   // number
	std::string about = "place";        // position: "place" (somewhere else) or "station" (where the filler is)
};

struct FormDef {
	std::string name;                   // [a-z0-9][a-z0-9_-]{0,31}
	int version = 0;                    // 1-65535
	std::string title, publisher, description;
	std::string dest;                   // the default destination: a call or @label ("" = none, the user names one)
	int prio = 4;                       // the default class: 0, 3, 4 or 5
	int64_t ttl = 0;                    // a fill-in's lifetime (0: by class)
	double repeat_h = 0;                // a reminder every N hours (0: none)
	bool on_change = false;             // a repeating report sent when an answer changes
	bool supersede = false;             // a newer report from a station replaces its older one still on the way
	std::vector<FormField> fields;
	std::string text;                   // the definition, byte for byte as stored and sent
	std::string hash;                   // SHA-256 of text, 64 hex
	std::string tag() const;            // the first 4 bytes of the hash (raw): names exactly one definition
	int field_index(const std::string &id) const;
	std::string summary_json() const;   // for the library list
};

// Parse and check a definition. "" = good, else the first problem, said plainly ("field 2 (power): ...").
std::string form_parse(const std::string &text, FormDef &d);

struct FillPos {
	bool have = false;
	double lat = 0, lon = 0;
	std::string grid;                   // a locator instead of lat/lon (4, 6 or 8 characters)
	std::string prec;                   // the precision it was rounded to (ll2..ll5, grid4, grid6, "" exact)
};
struct FillAnswer {
	bool set = false;
	int choice = -1;                    // one
	uint64_t mask = 0;                  // many
	std::string text;                   // text
	double num = 0;                     // number
	FillPos pos;                        // position
};
struct FillIn {
	std::string form;                   // the form's name
	int version = 0;
	std::string tag;                    // 4 raw bytes: the definition's hash
	std::string sender;
	int64_t t = 0;                      // when it was filled in (UTC s)
	FillPos pos;                        // where the sender is (its position at its precision), if it shares one
	std::map<int, FillAnswer> answers;  // field index -> answer (unanswered fields are absent)
	std::string rest;                   // the answer bytes, before decoding against the definition
};

// The compact encoding (docs/md/forms.md "The fill-in, byte by byte"). Encode checks the answers against the
// definition (required fields, choices, lengths, ranges, UTF-8); "" = good.
std::string fill_encode(const FillIn &f, const FormDef &d, std::string &out);
// The head alone (form, version, tag, sender, time, position): readable without the definition.
bool fill_decode_head(const std::string &bytes, FillIn &f, std::string &err);
// The whole fill-in, its answers read against the definition (the tag must match).
bool fill_decode(const std::string &bytes, const FormDef &d, FillIn &f, std::string &err);
// The answers from the API's JSON ({"power":"on","needs":["water"],"notes":"...","people":12,"where":"DM79nj"},
// by field id; a choice by its text or its index) into a fill-in; "" = good.
std::string fill_from_json(const jsonm::Value &answers, const FormDef &d, FillIn &f);
// One answer as JSON for the GUI / API (choice text, list of texts, number, text, position).
std::string answer_json(const FormField &fd, const FillAnswer &a);
// "#rrggbb" for choice i of a pick-one field: the form's colour, else a fixed palette
std::string choice_color(const FormField &fd, int i);

class Forms {
public:
	std::string root, me, dir;          // the sync root; this station; ROOT/.hf-sync/forms
	Bundles *bundles = nullptr;
	std::function<void(const std::string &kind, const std::string &json)> emit;   // "form" (an event), "info"
	std::function<Nodes::Pos()> my_pos;                       // this station's position as it shares it
	std::function<const NodeRecord *(const std::string &call)> record_of;   // node records (positions)
	std::function<LabelView(const std::string &label)> label_view;          // who holds a label
	std::function<double()> clock;      // UTC seconds (tests); unset: time(nullptr)

	Forms(std::string root_, std::string mycall);
	void attach(Bundles &b);            // the handlers for "form", "fill" and "formreq"; after each pass: flush()

	// the library
	std::string save(const std::string &text, const std::string &from, std::string &name_out, int &version_out);
	const FormDef *get(const std::string &name, int version = 0) const;   // version 0: the newest
	std::string remove(const std::string &name, int version);   // version 0: every version

	// the API (answers as JSON objects; err "" = ok)
	std::string list_json() const;                           // {"forms":[...],"fills":[...],"me":...}
	std::string get_json(const std::string &name, int version) const;   // the definition, its text, our last answers
	std::string send_def(const std::string &name, int version, const std::string &dst, std::string &id_out);
	std::string fill(const std::string &name, int version, const jsonm::Value &answers, const std::string &dst, int prio,
	                 std::string &id_out, std::string &bytes_out);
	// results: one form (every version, matched by field id), some fields, a window: since (UTC s; 0 = all) and
	// latest (one report per station, the newest) or every report
	std::string results_json(const std::string &name, const std::vector<std::string> &fields, int64_t since, bool latest_only) const;
	std::string csv(const std::string &name) const;          // every report, one row each

	void flush();                       // what the handlers queued (form requests, definitions asked for): sent now
	void load();
	void save_state() const;

	struct Fill {                       // one fill-in, sent or received
		std::string id;                 // the bundle's id (local: "local-<n>")
		std::string dir;                // "in" or "out"
		std::string src, dst;
		int64_t t = 0, got = 0;         // filled in; taken in here
		std::string form;
		int version = 0;
		std::string bytes;              // the fill-in as it travelled
		std::string status;             // in: "ok", "needs form", "bad"; out: the bundle's (read live)
		std::string detail;
		std::string sig;                // in: the bundle's signature as checked here (Bundle::trust: "verified", "unsigned",
		                                // "unknown"; "" = not checked)
	};
	const std::vector<Fill> &fills() const { return fills_; }

private:
	std::map<std::string, std::map<int, FormDef>> lib_;      // name -> version -> definition
	std::vector<Fill> fills_;
	std::map<std::string, std::vector<std::string>> sent_to_;   // form name -> destinations it was sent to
	std::set<std::string> asked_;       // "SRC|name|version": a definition already asked for
	struct Pending { std::string dst, type, name, payload; int prio; std::string key; };
	std::vector<Pending> out_;
	int local_n_ = 0;

	double now() const;
	void load_lib();
	std::string on_form(const std::string &src, const std::string &payload);
	std::string on_fill(const std::string &id, const std::string &src, const std::string &payload, const std::string &sig = "");
	std::string on_request(const std::string &src, const std::string &payload);
	bool decode(const Fill &f, FillIn &out, const FormDef **def, std::string &why) const;
	std::string fill_json(const Fill &f) const;
	std::string bundle_status(const std::string &id, std::string &detail) const;
	bool for_me(const std::string &dst) const;
	std::vector<std::string> expected(const std::string &name) const;
	void event(const std::string &what, const std::string &src, const std::string &name, int version, const std::string &detail, const std::string &more = "");
};

}  // namespace hfsync
