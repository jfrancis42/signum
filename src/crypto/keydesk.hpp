// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// keydesk.hpp: keys ready before THE BAD DAY (docs/md/encryption-keys.md "Before the bad day"). In every build that has
// a key store (all three profiles); the modem's encryption control (crypto_control.hpp) and signum-comms (comms_core.hpp)
// both use it:
//
//   - pre-approve at import: a public key block received out of band (mail, USB, paper) whose fingerprint was compared
//     with its operator by another channel is imported VERIFIED in one explicit step (CRYPTO IMPORT FILE PATH VERIFIED
//     [FP], the GUI's "I compared the fingerprint" tick, the API's "verified":true). Never silently: without the word
//     the key is stored NOT verified, as before; a different key already stored for the call is never replaced here.
//   - rosters: many stations' public keys in one versioned, 8-bit-clean, printable text block
//       -----BEGIN SIGNUM ROSTER-----
//       Roster: CO-ARES                      (a name: letters, digits, . _ -)
//       Version: 1                           (the format)
//       Serial: 3                            (the roster's own issue number: a newer one replaces an older one)
//       Issued: 2026-12-27
//       Fingerprint: 1A2B 3C4D ...           (of the roster, for comparing it by voice; not covered by itself)
//       Station: N0AAA <44 base64 characters of its X25519 public key>
//       ...
//       Signer: <44 base64: the Ed25519 public key of whoever signed it>      (optional)
//       Signature: <88 base64: Ed25519 over the canonical text>             (optional)
//       Check: <8 hex: catches typing and transfer errors>
//       -----END SIGNUM ROSTER-----
//     The canonical text signed and fingerprinted is "Signum roster v1\n" + the Roster, Serial, Issued, Station and
//     Signer lines as written above, each ended "\n". A roster signed by a signer this station trusts (an HQ key whose
//     fingerprint was confirmed out of band: CRYPTO SIGNER TRUST) imports its stations VERIFIED; any other roster
//     imports them NOT verified, unless the operator confirms the roster's own fingerprint (ROSTER IMPORT ... VERIFIED
//     FP). Export of this station's verified peers (and its own key) as a roster, optionally signed with its own signer
//     key (signer.key, made on demand).
//   - the readiness check ("am I ready?"): green / amber / red per item, with what to do (check_json, check_text).
//
// Files it adds to the key directory (keys.hpp): signer.key (this station's Ed25519 roster-signing key, SECRET, 0600),
// signers (trusted signers: NAME KEY SINCE), rosters/NAME.roster (the rosters held), backup (when the private key was
// last exported or the directory backed up: a unix time), roster-serials (the last serial exported per roster name).
#pragma once
#include <array>
#include <functional>
#include <string>
#include <vector>

#include "json_mini.hpp"
#include "keys.hpp"

namespace signum::crypto {

using Sig64 = std::array<uint8_t, 64>;

// ---- Ed25519 (OpenSSL), for roster signatures ---------------------------------------------------------------------
bool ed_public(const Key32 &seed, Key32 &pub);
bool ed_sign(const Key32 &seed, const std::string &msg, Sig64 &sig);
bool ed_verify(const Key32 &pub, const std::string &msg, const Sig64 &sig);

// ---- rosters ------------------------------------------------------------------------------------------------------
struct RosterEntry {
	std::string call;
	Key32 key{};
};
struct Roster {
	std::string name, issued;
	long long serial = 1;
	std::vector<RosterEntry> st;
	bool is_signed = false;
	Key32 signer{};
	Sig64 sig{};
	std::string canonical() const;          // what is signed and fingerprinted
	std::string fingerprint() const;        // SHA-256 of canonical(), the first 16 bytes as 8 groups of 4 hex
	std::string text(const char *eol = "\n") const;   // the whole block
	bool sig_ok() const;                    // signed, and the signature checks against `signer`
};
inline bool valid_roster_name(const std::string &n)
{
	if (n.empty() || n.size() > 40) return false;
	for (char c : n) if (!(std::isalnum(uint8_t(c)) || c == '.' || c == '_' || c == '-')) return false;
	return true;
}
// Every roster block in `text` (CR, LF or CRLF lines; text around them ignored). err: why a started block was refused.
std::vector<Roster> parse_rosters(const std::string &text, std::string *err = nullptr);
// A signer's public key block ("-----BEGIN SIGNUM SIGNER KEY-----", Name:, Fingerprint:, Key:, Check:)
std::string signer_block(const std::string &name, const Key32 &pub);
bool parse_signer_block(const std::string &text, std::string &name, Key32 &pub, std::string *err = nullptr);
// The fingerprint style of keys.hpp for any 32-byte key (an Ed25519 signer key too)
inline std::string fp32(const Key32 &k) { return fingerprint(k); }
// Compare a fingerprint the user typed with one shown: spaces and case ignored; at least `min` characters, a prefix
inline bool fp_matches(const std::string &typed, const std::string &fp, size_t min = 4)
{
	std::string a, b;
	for (char c : typed) if (!std::isspace(uint8_t(c))) a += char(std::toupper(uint8_t(c)));
	for (char c : fp) if (!std::isspace(uint8_t(c))) b += char(std::toupper(uint8_t(c)));
	return a.size() >= min && b.compare(0, a.size(), a) == 0;
}

// ---- the readiness check's view of the station's other lists (the front end: the address book and the map) --------
struct DeskStation {
	std::string call;
	std::string source;     // "address book", "map"
	std::string map_key;    // base64 X25519 key the station's node record advertises ("" = none said)
};
void set_station_source(std::function<std::vector<DeskStation>()> f);

class KeyDesk {
public:
	explicit KeyDesk(KeyStore &ks) : ks_(ks) {}
	std::function<std::string()> mycall;
	std::function<void(const std::string &)> log;
	// What the readiness check simulates (the caller's settings): the switch, the trust policies, post-quantum required,
	// the NOT-AMATEUR acknowledgement stored. air: encryption on the air can be switched on in this build.
	struct Policy {
		std::string level = "off", trust = "tofu", vtrust = "stored";
		bool pq = false, acked = false, air = false;
	};
	std::function<Policy()> policy;

	// Key blocks from text: public keys become known stations (VERIFIED with verified: the operator compared the
	// fingerprints out of band; fp, when given, must match the one public key in the text), a private key this station's
	// key (only with force when it has one), pre-shared keys are stored. "imported: ..." or "ERROR: ...".
	std::string import_text(const std::string &text, const std::string &call, bool force, bool verified = false, const std::string &fp = "");
	// A roster: "" or why not; `out` the per-station result. verified + fp: the operator confirmed the roster's
	// fingerprint out of band (fp at least 8 characters of it).
	std::string import_roster(const std::string &text, bool verified, const std::string &fp, std::string &out);
	// This station's verified peers (all: every known station) and its own key, as a roster; sign: with signer.key
	std::string export_roster(const std::string &name, long long serial, bool sign, bool all, std::string &text);
	std::vector<Roster> rosters() const;
	std::string delete_roster(const std::string &name);
	// This station's signer key (made when missing with create)
	std::string signer_key(bool create, Key32 &pub);
	std::string trust_signer(const std::string &text, const std::string &fp, std::string &out);
	std::string delete_signer(const std::string &name);
	struct Signer { std::string name; Key32 pub{}; long long since = 0; };
	std::vector<Signer> signers() const;
	// The private key was exported or the key directory backed up now
	void note_backup();
	long long backup_time() const;

	// The readiness check
	std::string check_json() const;
	std::string check_text(bool console = true) const;   // one line per item: console: CR LF ended, "*** CRYPTO: " before each; else plain lines (--crypto-check)

	// The console: CRYPTO IMPORT/ROSTER/SIGNER/CHECK/BACKUP (arg: everything after CRYPTO). true when handled.
	bool command(const std::string &arg, std::string &out);
	// The API ({"type":"crypto","op":...}): the reply's fields; true when handled. basic: also the key store's own
	// ops (keygen, export, peer_add, peer_verify, peer_delete, received_*, psk_*), for a core without the modem's
	// encryption control (signum-comms).
	bool request(const jsonm::Value &v, bool basic, std::string &reply);
	// The key store's state as JSON fields (have_key, fingerprint, public_block, peers, received, psks, key_dir, ...)
	std::string keys_json() const;
	// Rosters, signers and the backup time as JSON fields (",\"rosters\":[...],...")
	std::string extra_json() const;

private:
	KeyStore &ks_;
	std::string path(const std::string &f) const { return ks_.dir() + "/" + f; }
	std::string write(const std::string &f, const std::string &t) const;
	bool read(const std::string &f, std::string &t) const;
	std::string signer_seed(Key32 &seed, Key32 &pub) const;   // "" (read), "none" (no file) or why not
};

}  // namespace signum::crypto
