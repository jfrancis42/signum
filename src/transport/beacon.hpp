// beacon.hpp: station beacons (docs/md/beacons.md). A beacon is ONE connectionless broadcast frame, never a link: a
// station says it is there, every 15 to 60 minutes, and every station that hears it keeps a list of who was heard,
// when, how often, on which modem, and what the beacon said.
//
// Three parts, all free of I/O and of any clock of their own (every call is given the time), so the unit test drives
// them in simulated time:
//
//   format     the payload, version 1: "SGNB1" then "|key=value" fields, %XX escaping (below). Transport-neutral: nothing
//              in it is about packet or FM, so an HF sender added later carries the same bytes.
//   Scheduler  when the next beacon is due on one modem: the first a few seconds after beacons are switched on, then the
//              interval +/- a fresh random 0..3 minutes, counted from the time the last beacon really went out (a beacon
//              deferred for a busy channel or a link pushes the next one back with it). Never aligned to clock times.
//   HeardList  every station heard: Signum beacons parsed, and foreign UI frames to BEACON, ID or CQ kept as raw text.
//              First and last heard, count, the modem and frequency, the latest fields, the times heard in the last 24 h
//              (the GUI's chart). Kept in STATE/beacons.json; an entry not heard for expire_days (30) is dropped.
//
// The Service (beacon.cpp) joins them to the station's modems through the four Adapter calls in transport.hpp
// (beacon_medium, beacon_idle, send_beacon, on_ui). Today the packet modems (KISS, Dire Wolf's AGW) and VARA FM / XARA FM
// (through the modem's KISS port, kiss= on --vara-modem) implement them. HF beacons are a possible later addition and
// are NOT implemented: no HF modem sends one (owner, 2026-12-28).
//
// The payload (version 1; the spec is docs/md/beacons.md "The beacon frame"):
//
//   SGNB1|call=N0GQ-7|sw=signum 3.0.0|fl=fixed
//
//   - "SGNB" and the format version in decimal digits. A later version keeps the "|key=value" framing, so an older
//     station still shows every field; a change that cannot keep it uses another tag.
//   - fields: "|" key "=" value. key: 1-16 of a-z 0-9 _ . - (first a letter); a key once (a parser keeps the last).
//   - value escaping: '%' '|' every byte below 0x20, 0x7F and every byte 0x80-0xFF are sent as %XX (two upper-case hex
//     digits), so the frame on the air is printable 7-bit ASCII and a plain packet monitor shows it as text; UTF-8 round
//     trips byte for byte. A parser is lenient: it takes raw bytes (8-bit clean) except '|', decodes %XX, and keeps a
//     '%' that is not followed by two hex digits as it is.
//   - unknown keys are kept and shown: a newer station's metadata appears on an older one with no code change.
//   - version 1 sends call, sw and (if set) fl. Reserved for later versions, NOT sent today (privacy: position is never in
//     a v1 beacon, and --no-gps-position must keep it so): lat, lon (decimal degrees, WGS84, south and west negative),
//     grid (Maidenhead), prec (the precision word of position.md), alt (m), temp (deg C), hum (%), pres (hPa), wind (m/s),
//     wdir (deg), batt (V), txt (free text), node (a node id).
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include "../util/json_mini.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace signum::transport { class Adapter; }

namespace signum::beacon {

using Fields = std::vector<std::pair<std::string, std::string>>;   // in the order sent

constexpr const char *kTag = "SGNB";
constexpr int kVersion = 1;
constexpr size_t kMaxInfo = 256;        // the info field a beacon may fill (Dire Wolf's and most TNCs' PACLEN)
constexpr size_t kMaxFields = 32, kMaxKey = 16, kMaxValue = 200;
constexpr const char *kDest = "BEACON"; // the AX.25 destination of a Signum beacon

// ---- the format ----------------------------------------------------------------------------------------------------
std::string escape(const std::string &v);    // %XX for '%', '|', < 0x20, 0x7F, >= 0x80
std::string unescape(const std::string &v);  // lenient (above)
bool valid_key(const std::string &k);
// "SGNB<version>" + fields. Fields with an invalid key are left out; "" when nothing fits in kMaxInfo.
std::string encode(const Fields &f, int version = kVersion);

struct Parsed {
	bool ok = false;                     // a Signum beacon (the tag and a version)
	int version = 0;
	Fields fields;                       // decoded values, in the order received (a repeated key: the last, at its first place)
	int bad = 0;                         // fields that were not key=value with a valid key (skipped)
	std::string get(const std::string &k) const { for (const auto &kv : fields) if (kv.first == k) return kv.second; return ""; }
};
Parsed parse(const std::string &info);
// A frame worth keeping though it is not Signum's: a UI frame to BEACON, ID or CQ (any SSID) from another program.
bool foreign_dest(const std::string &dst);
// The info field as text for a display: printable ASCII and valid UTF-8 as they are, any other byte as \xHH, CR/LF as " ".
std::string display(const std::string &info);

// ---- the scheduler -------------------------------------------------------------------------------------------------
struct Timing {
	double interval_s = 30 * 60;         // the configured interval (15-60 min)
	double dither_s = 180;               // +/- this, a fresh uniform draw every cycle
	double first_lo = 5, first_hi = 30;  // the first beacon this long after beacons are switched on
};
constexpr int kMinInterval = 15, kMaxInterval = 60, kDefaultInterval = 30;   // minutes
inline bool interval_ok(int min) { return min >= kMinInterval && min <= kMaxInterval; }
// The test knob SIGNUM_TEST_BEACON_INTERVAL_S (docs/md/development.md): an interval in seconds, its dither a tenth of it,
// the first beacon 1-3 s after start. Unset or not a number > 0: `t` as given.
Timing test_timing(Timing t);

class Scheduler {
public:
	explicit Scheduler(uint32_t seed = std::random_device{}()) : rng_(seed) {}
	Timing timing;
	bool on() const { return on_; }
	void start(double now);              // switched on: the first beacon first_lo..first_hi s from now
	void stop() { on_ = false; next_ = 0; }
	// The interval changed: the next beacon counts from the last one sent with the new interval (from now if none yet)
	void retime(double now);
	bool due(double now) const { return on_ && now >= next_; }
	// A beacon went out at `now`: the next is interval +/- dither after it
	void sent(double now);
	double next() const { return next_; }
	double last_sent() const { return last_; }
	double last_draw() const { return draw_; }   // the dither of the current cycle, s (for the status and the test)
	long count() const { return n_; }
private:
	std::mt19937 rng_;
	bool on_ = false;
	double next_ = 0, last_ = -1, draw_ = 0;
	long n_ = 0;
	double uniform(double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng_); }
};

// ---- the heard list --------------------------------------------------------------------------------------------------
struct Heard {
	std::string call;                    // the AX.25 source: the station's legal ID (key of the list)
	bool signum = false;                 // a Signum beacon (parsed); false: a foreign frame (raw text only)
	int version = 0;                     // its beacon format version
	int64_t first = 0, last = 0;         // unix s
	long count = 0;
	std::string dst;                     // the destination it was sent to (BEACON, ID, CQ, ...)
	std::string medium, via;             // where it was last heard: "ax25" / "kiss" / "vara-fm", and the modem ("ax25 127.0.0.1:8000")
	double khz = 0;                      // the modem's freq=, 0 = not known
	bool has_snr = false;
	double snr = 0;
	Fields fields;                       // the latest beacon's fields (decoded)
	std::string raw;                     // the latest info field as received (bytes)
	std::deque<int64_t> times;           // heard in the last 24 h, oldest first, at most kMaxTimes
};
constexpr size_t kMaxTimes = 500, kMaxStations = 2000;

class HeardList {
public:
	double expire_days = 30;             // an entry not heard for this long is dropped
	std::map<std::string, Heard> st;     // by call
	// One frame heard at unix time t. Returns the entry (null: not kept: neither a Signum beacon nor to BEACON/ID/CQ)
	const Heard *add(const std::string &src, const std::string &dst, const std::string &info, const std::string &medium,
	                 const std::string &via, double khz, bool has_snr, double snr, int64_t t);
	int expire(int64_t now);             // entries dropped; also trims every times ring to the last 24 h
	std::string file_json() const;       // STATE/beacons.json (format signum-beacons v1; values stored escaped: byte exact)
	bool from_file(const std::string &text, std::string &why);
	static std::string entry_json(const Heard &h, int64_t now);   // the API's view of one entry
	std::string json(int64_t now) const; // every entry, newest first
};

// ---- the service: the scheduler per modem, the list, the API ---------------------------------------------------------
class Service {
public:
	// settings (command line, settings file, API)
	bool enabled = false;                // --beacon on|off (default off)
	int interval_min = kDefaultInterval; // --beacon-interval MIN (15-60)
	double map_hours = 3;                // --beacon-map-hours H: the map drops a beacon station not heard this long
	// the fl field: the letters of this station's map entry (nodes.md "Fixed, portable, mobile", "Emergency power"): f p m,
	// e = emergency power; set with --station-kind / --emergency-power or the Nodes tab. Unset or "": no fl field
	std::function<std::string()> flags;
	std::string sw;                      // the software field (set by the station: "signum 3.0.0")
	HeardList heard;                     // heard.expire_days: --beacon-expire DAYS (default 30)

	std::string path;                    // STATE/beacons.json ("" = not kept)
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	std::function<void(const std::string &event, const std::string &json)> emit;   // "heard", "sent", "state"
	std::function<int64_t()> wall;       // unix s (tests set it); unset: time(nullptr)

	Service();
	~Service();
	Service(const Service &) = delete;
	Service &operator=(const Service &) = delete;
	void load();                         // the heard list from `path`
	void stop();                         // the last save, the writer joined
	// The modems: a scheduler for each one that can beacon (beacon_medium() != ""), its on_ui set
	void attach(const std::vector<std::unique_ptr<transport::Adapter>> &ads, double now);
	void pump(double now);               // now: monotonic s (transport::mono_now)
	void set_enabled(bool on, double now);
	std::string set_interval(int min, double now);   // "" or why not
	std::string payload() const;         // what our beacon says now
	std::string state_json(double now) const;        // the settings, each sender, the heard list
	// The WebSocket requests beacon_state, beacon_set, beacon_forget: true when it was one; reply = the fields after type/id
	bool request(const std::string &type, const jsonm::Value &v, std::string &reply, double now);
	std::string console(const std::string &arg, double now);   // the BEACON command (docs/md/commands.md)
	void heard_frame(const transport::Adapter &a, const std::string &dst, const std::string &src, const std::string &info, bool has_snr, double snr);

private:
	struct Sender {
		transport::Adapter *ad = nullptr;
		Scheduler sch;
		std::string why;                 // why the last due beacon waits ("" = none waiting)
		double t_due = 0;                // when it first was due and waited (0: not waiting)
		int64_t last_wall = 0;           // unix s of the last beacon sent
		std::string last_err;
	};
	std::vector<std::unique_ptr<Sender>> senders_;
	double now_ = 0;                     // the last pump's time (for on_ui, which has none)
	bool dirty_ = false;
	double t_saved_ = 0, t_expire_ = 0;
	struct Writer;                       // a background thread writes the file: the loop never blocks on the disk
	std::unique_ptr<Writer> w_;
	int64_t unix_now() const;
	Timing timing() const;
	void save_soon(double now, bool force = false);
	void say(const std::string &l) const { if (log) log(l); }
};

}  // namespace signum::beacon
