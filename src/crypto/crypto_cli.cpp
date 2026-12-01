// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
//
// The functions of crypto_cli.hpp (out of the header, so that they build in parallel).
#include "crypto_cli.hpp"

#include <memory>

#include "otp_pad.hpp"
#include "token_pkcs11.hpp"

namespace signum::crypto {

void crypto_usage(FILE *f)
{
	std::fprintf(f,
	    "  --encryption off|verify|on|otp  off (default, as the reference unit); verify: check the other Signum's\n"
	    "                         key at link start (the same handshake and keys as encryption), then send the\n"
	    "                         data IN CLEAR; no acknowledgement needed; a link where the check cannot be made\n"
	    "                         (the reference unit, an older Signum, an untrusted key) is ended, never\n"
	    "                         continued unverified. on: encrypt links to other Signums (AES-256-GCM over Noise).\n"
	    "                         otp: one-time-pad encryption (information-theoretic; a pad is agreed per link from\n"
	    "                         --pad-dir and marked used; the link ends when the pad runs out). on and otp are\n"
	    "                         ILLEGAL ON THE AMATEUR BANDS (USA: 47 CFR 97.113(a)(4)); NOT compatible with SCS\n"
	    "                         modems' AES; never fall back to clear text (docs/md/encryption.md, docs/md/otp.md).\n"
	    "                         Need --encryption-ack the first time; the acknowledgement is then stored\n"
	    "  --pad-dir DIR          the one-time pads root for --encryption otp (default ~/.config/signum/pads); pads\n"
	    "                         for a station live in DIR/<THEIRCALL>/ (base callsign, no SSID)\n"
	    "  --make-pad PEER        make a one-time pad for PEER from the system CSPRNG, print its id, and exit; with\n"
	    "                         --pad-size BYTES (k/m/g suffix; default 1 MiB) and --pad-id NAME (default the next\n"
	    "                         number). Copy the exact file to PEER out of band (NEVER over the radio); single-use\n"
	    "  --encryption-ack %s   the acknowledgement that this station is not on the amateur bands; stored in the\n"
	    "                         settings file once given (then --encryption on needs no more); --encryption-ack\n"
	    "                         none withdraws it and turns encryption off in the file\n"
	    "  --encryption-trust stored|tofu|verified  encryption's first-contact policy: tofu (default): a new\n"
	    "                         station's key is stored unverified at first contact; stored: only a key already\n"
	    "                         stored here; verified: only keys you verified\n"
	    "  --verify-trust stored|tofu|verified  the same for verify; default stored (only a key already stored)\n"
	    "  --sign on|off          verify: an authentication tag on every record (data still in clear; a bad tag\n"
	    "                         ends the link); off (default): the key is checked at link start only, and a\n"
	    "                         takeover after the check is NOT detected. No extra effect with encryption on\n"
	    "  --encryption-wait S    the capability record and the handshake, each at most S s (10-600, default 60)\n"
	    "  --encryption-compression on|off  compress before encrypting (zstd, Signum to Signum only; default on)\n"
	    "  --key-dir DIR          the encryption keys (default ~/.config/signum/keys); one Signum per\n"
	    "                         directory (it is locked while Signum runs)\n"
	    "  --key-token SPEC       hold this station's static key in a hardware token (encryption/verify only; the\n"
	    "                         private key never enters this process). SPEC: pkcs11:/path/to/module.so[?serial=\n"
	    "                         &id=&label=] (e.g. opensc's opensc-pkcs11.so), mock (a software test double using\n"
	    "                         the key file), or soft/unset (the software key). Needs the opensc package at run\n"
	    "                         time for a real device (docs/md/token.md)\n"
	    "  --token-pin PIN        unlock the token at start (unattended); also the PIN used for the duress\n"
	    "                         substitution. Live unlock instead: CRYPTO UNLOCK <pin> at the console or the GUI\n"
	    "  --duress-phrase PHRASE a second secret: unlocking with it brings the link up normally but COVERTLY flags\n"
	    "                         the peer as 'under duress' (invisible on the air and on your own screen)\n"
	    "  --key-token-fallback none|soft  on a token that will not open: none (default; links needing the static\n"
	    "                         key fail until the token is present — switch to OTP or a pre-shared key) or soft\n"
	    "                         (fall back to the software key, if there is one)\n"
	    "  --keygen               make this station's key pair (if it has none), print the public key, exit\n"
	    "  --show-key             print this station's public key and fingerprint, exit\n", kAck);
}

bool crypto_arg(const std::string &a, const std::function<const char *()> &val, CryptoOptions &o)
{
	auto bad = [&](const char *why) { std::fprintf(stderr, "bad %s (%s)\n", a.c_str(), why); std::exit(2); };
	if (a == "--encryption") { o.encryption = val(); if (o.encryption != "on" && o.encryption != "off" && o.encryption != "verify" && o.encryption != "otp") bad("off, verify, on or otp"); return true; }
	if (a == "--pad-dir") { o.pad_dir = val(); return true; }
	if (a == "--make-pad") { o.make_pad = upper(val()); return true; }
	if (a == "--pad-id") { o.pad_id = val(); return true; }
	if (a == "--pad-size") { const char *v = val(); char *e = nullptr; double n = std::strtod(v, &e); if (e == v) bad("a byte count (k/m/g suffix allowed)"); if (e && (*e == 'k' || *e == 'K')) n *= 1024; else if (e && (*e == 'm' || *e == 'M')) n *= 1024.0 * 1024; else if (e && (*e == 'g' || *e == 'G')) n *= 1024.0 * 1024 * 1024; if (n < 66 || n > 4.0 * 1024 * 1024 * 1024) bad("66 bytes to 4 GiB"); o.pad_size = long(n); return true; }
	if (a == "--verify-trust") { o.vtrust = val(); Trust t; if (!parse_trust(o.vtrust, t)) bad("stored, tofu or verified"); return true; }
	if (a == "--sign") { o.sign = val(); if (o.sign != "on" && o.sign != "off") bad("on or off"); return true; }
	if (a == "--encryption-ack") { o.ack = val(); o.ack_none = upper(o.ack) == "NONE"; if (o.ack_none) o.ack.clear(); return true; }
	if (a == "--encryption-trust") { o.trust = val(); Trust t; if (!parse_trust(o.trust, t)) bad("stored, tofu or verified"); return true; }
	if (a == "--encryption-wait") { const char *v = val(); char *e = nullptr; o.wait_s = std::strtod(v, &e); if (e == v || *e || o.wait_s < 10 || o.wait_s > 600) bad("10-600 s"); return true; }
	if (a == "--encryption-compression") { o.compression = val(); if (o.compression != "on" && o.compression != "off") bad("on or off"); return true; }
	if (a == "--key-dir") { o.key_dir = val(); return true; }
	if (a == "--key-token") { o.key_token = val(); return true; }
	if (a == "--token-pin") { o.token_pin = val(); return true; }
	if (a == "--duress-phrase") { o.duress_phrase = val(); return true; }
	if (a == "--key-token-fallback") { o.token_fallback = val(); if (o.token_fallback != "none" && o.token_fallback != "soft") bad("none or soft"); return true; }
	if (a == "--keygen") { o.keygen = true; return true; }
	if (a == "--show-key") { o.show_key = true; return true; }
	return false;
}

int crypto_setup(const CryptoOptions &o, CryptoControl &c, const std::string &mycall)
{
	// --make-pad PEER: a one-shot, independent of the key store — fill a pad from the system CSPRNG and exit.
	if (!o.make_pad.empty()) {
		otp::PadStore ps(otp::pads_root(o.pad_dir), o.make_pad);
		const std::string id = o.pad_id.empty() ? ps.next_numeric_id() : o.pad_id;
		std::string err;
		const std::string path = ps.make(id, size_t(o.pad_size), err);
		if (path.empty()) { std::fprintf(stderr, "--make-pad %s: %s\n", o.make_pad.c_str(), err.c_str()); return 1; }
		std::printf("made one-time pad %s (%ld bytes) in %s\n", id.c_str(), o.pad_size, ps.dir().c_str());
		std::printf("%s\n", "IMPORTANT: copy this exact file to the other station's pads/<YOURCALL>/ directory by a secure out-of-band channel (NEVER over the radio). Each pad is single-use. Never generate a pad from a password or PRNG.");
		return 0;
	}
	c.keys.set_dir(o.key_dir);
	const std::string le = c.keys.load();
	if (!le.empty()) std::fprintf(stderr, "[crypto] %s\n", le.c_str());
	// One Signum per key directory (docs/md/encryption.md "Files"): the lock is taken here for the whole run
	// (an existing directory, or a new one when encryption is on; --keygen takes it when it writes).
	if (!o.keygen && !o.show_key) {
		const bool want = o.encryption == "on" || o.encryption == "verify" || o.encryption == "otp";
		const std::string lk = c.keys.lock(want);
		if (!lk.empty() && want) {
			std::fprintf(stderr, "Refusing to start: --encryption %s, but %s.\n", o.encryption.c_str(), lk.c_str());
			return 2;
		}
		if (!lk.empty()) std::fprintf(stderr, "[crypto] %s. Encryption cannot be turned on in this run, and its keys cannot be changed.\n", lk.c_str());
	}
	if (o.keygen || o.show_key) {
		if (o.keygen && !c.keys.has_key()) {
			const std::string e = c.keys.generate(false);
			if (!e.empty()) { std::fprintf(stderr, "[crypto] %s\n", e.c_str()); return 1; }
			std::printf("new key pair in %s/station.key (mode 0600)\n", c.keys.dir().c_str());
		} else if (o.keygen) std::printf("this station already has a key pair (%s/station.key); kept\n", c.keys.dir().c_str());
		if (!c.keys.has_key()) { std::fprintf(stderr, "no key pair in %s (signum --keygen)\n", c.keys.dir().c_str()); return 1; }
		std::fputs(c.keys.public_block(mycall).c_str(), stdout);
		return 0;
	}
	parse_trust(o.trust, c.cfg.trust);
	parse_trust(o.vtrust, c.cfg.vtrust);
	c.cfg.sign = o.sign == "on";
	c.cfg.wait_s = o.wait_s;
	c.cfg.compress = o.compression == "on";
	c.cfg.key_token = o.key_token; c.cfg.token_pin = o.token_pin; c.cfg.duress_phrase = o.duress_phrase; c.cfg.token_fallback = o.token_fallback;
	// A hardware token for the static key is used by encryption (on) and the identity check (verify), which run
	// the Noise handshake; OTP does not use it. Build it, unlock it if a PIN was given, and apply the fallback.
	if ((o.encryption == "on" || o.encryption == "verify") && !o.key_token.empty() && o.key_token != "soft") {
		std::unique_ptr<Token> tok;
		std::string terr;
		if (o.key_token.rfind("pkcs11:", 0) == 0)
			terr = make_pkcs11_token(Pkcs11Spec::parse(o.key_token.substr(7)), tok);
		else if (o.key_token == "mock") {
			if (!c.keys.has_key()) terr = "the mock token needs a software key pair first (signum --keygen)";
			else tok.reset(new MockToken(c.keys.me(), o.token_pin, o.duress_phrase));
		} else
			terr = "unknown --key-token backend \"" + o.key_token + "\" (use pkcs11:<module>, mock, or soft)";
		if (!terr.empty()) {
			const bool soft = o.token_fallback == "soft" && c.keys.has_key();
			std::fprintf(stderr, "[crypto] hardware token unavailable: %s.%s\n", terr.c_str(),
			             soft ? " Falling back to the software key (--key-token-fallback soft)."
			                  : " Links that need the static key will fail until the token is present; switch to OTP or a pre-shared key, or --key-token-fallback soft, to keep communicating.");
		} else {
			if (!o.token_pin.empty() && tok->needs_unlock()) {
				const auto u = tok->unlock(o.token_pin);
				if (!u.ok) std::fprintf(stderr, "[crypto] token unlock failed (%s): unlock it at the console or GUI (CRYPTO UNLOCK)\n", u.why.c_str());
				else if (u.is_duress || (!o.duress_phrase.empty() && o.token_pin == o.duress_phrase)) c.cfg.duress_session = true;
			}
			c.keys.set_token(std::move(tok));
			std::printf("[crypto] static key held in token %s (%s); the private key never enters this process\n",
			            c.keys.token()->kind().c_str(), c.keys.token()->ready() ? "ready" : c.keys.token()->needs_unlock() ? "LOCKED — unlock with CRYPTO UNLOCK <pin>" : "present");
		}
	}
	if (o.encryption == "on") {
		if (upper(o.ack) != kAck) {
			std::fprintf(stderr, "%s\n%s\nRefusing to start: --encryption on needs --encryption-ack %s the first time (it is then stored as encryption-ack = %s in the settings file).\n",
			             kLegalWarning, kNotCompatible, kAck, kAck);
			return 2;
		}
		c.cfg.on = true;
		std::printf("[crypto] ENCRYPTION ON. %s\n[crypto] %s\n[crypto] %s\n", kLegalWarning, kNotCompatible, kNoPlainFallback);
		if (!c.keys.has_key() && c.keys.psks().empty())
			std::printf("[crypto] note: no key pair and no pre-shared key yet: every link will be refused until you make one (CRYPTO KEYGEN or CRYPTO PSK GEN)\n");
	} else if (o.encryption == "otp") {
		if (upper(o.ack) != kAck) {
			std::fprintf(stderr, "%s\n%s\nRefusing to start: --encryption otp needs --encryption-ack %s the first time (it is then stored as encryption-ack = %s in the settings file).\n",
			             kLegalWarning, kNotCompatible, kAck, kAck);
			return 2;
		}
		c.cfg.otp = true;
		c.cfg.pad_dir = o.pad_dir;
		std::printf("[crypto] OTP ENCRYPTION ON (one-time pad). %s\n[crypto] %s\n[crypto] %s\n", kLegalWarning, kNotCompatible, kNoPlainFallback);
		std::printf("[crypto] pads in %s/<PEERCALL>/ ; each link agrees an unused pad and marks it used before any data. Make one with: signum --make-pad <peer>\n", otp::pads_root(o.pad_dir).c_str());
	} else if (o.encryption == "verify") {
		c.cfg.verify = true;
		std::printf("[crypto] IDENTITY CHECK ON (verify): the other Signum's key is checked at link start (trust %s), then the data goes IN CLEAR%s; a link where the check cannot be made is ended\n",
		            o.vtrust.c_str(), c.cfg.sign ? ", every record with an authentication tag" : " (checked at link start only: a takeover after the check is not detected)");
		if (!c.keys.has_key() && c.keys.psks().empty())
			std::printf("[crypto] note: no key pair and no pre-shared key yet: every link will be refused until you make one (CRYPTO KEYGEN or CRYPTO PSK GEN)\n");
	}
	return -1;
}

}  // namespace signum::crypto
