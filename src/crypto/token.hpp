// token.hpp: a holder of the station's long-term X25519 *static* key for the encryption layer (1.7.0 WIP).
// The point of a hardware token (a YubiKey) is that the static PRIVATE scalar can live in the device and never
// enter this process: only the public key and the DH *result* cross the boundary. Noise's handshake uses the
// static key in exactly three DH operations (ES, SE, SS in noise.hpp dh()); those route through ecdh() here,
// while the ephemeral and session keys stay in software. With no token configured the default SoftToken keeps
// the key in the process exactly as before, so nothing changes unless the operator opts in.
//
// Backends: SoftToken (key file, today's behaviour), MockToken (emulates a PIN gate, an optional touch, and a
// duress secret, in software, for testing the UX + duress + fallback without hardware), and Pkcs11Token (the
// real device via a PKCS#11 module; its own file). Design + decisions: memory signum-yubikey-feature.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once
#include <string>

#include "noise.hpp"   // Key32, KeyPair, x25519, wipe

namespace signum::crypto {

// The outcome of trying to make the token ready to do ECDH (unlock / touch). A token that needs nothing is
// ready immediately. is_duress is set when the secret that unlocked it was the configured DURESS secret.
struct TokenUnlock { bool ok = false; bool is_duress = false; std::string why; };

class Token {
public:
	virtual ~Token() = default;
	virtual std::string kind() const = 0;            // "soft", "mock", "pkcs11:<module>"
	virtual bool present() const = 0;                // the token is reachable (a hardware token: plugged in)
	virtual bool has_pub() const = 0;                // the static public key is known (even if the token is absent)
	virtual Key32 static_pub() const = 0;            // the static public key
	virtual bool needs_unlock() const = 0;           // a PIN / pass-phrase is required before ecdh() works
	virtual bool needs_touch() const = 0;            // ecdh() will block for a physical touch
	virtual bool ready() const = 0;                  // present and unlocked: ecdh() can run now
	virtual bool is_duress() const = 0;              // this session was unlocked with the DURESS secret (covert distress)
	virtual TokenUnlock unlock(const std::string &secret) = 0;    // provide the PIN / pass-phrase (or duress)
	// DH(static_private, peer_pub) -> out. false on any failure (absent, locked, refused, low-order point).
	virtual bool ecdh(const Key32 &peer_pub, Key32 &out) = 0;
};

// The key lives in this process (the reference behaviour). No PIN, no touch, no duress. Used when the operator
// has not configured a hardware token, and as the optional software fallback (--key-token-fallback soft).
class SoftToken : public Token {
public:
	explicit SoftToken(const KeyPair &kp) { kp_.priv = kp.priv; kp_.pub = kp.pub; kp_.set = kp.set; }
	std::string kind() const override { return "soft"; }
	bool present() const override { return kp_.set; }
	bool has_pub() const override { return kp_.set; }
	Key32 static_pub() const override { return kp_.pub; }
	bool needs_unlock() const override { return false; }
	bool needs_touch() const override { return false; }
	bool ready() const override { return kp_.set; }
	bool is_duress() const override { return false; }
	TokenUnlock unlock(const std::string &) override { return {kp_.set, false, kp_.set ? "" : "no key"}; }
	bool ecdh(const Key32 &peer_pub, Key32 &out) override { return kp_.set && x25519(kp_.priv, peer_pub, out); }

private:
	KeyPair kp_;
};

// Emulates a hardware token in software: a PIN gate, an optional touch requirement, a duress secret, and a
// "present" flag that a test can toggle to simulate unplugging the key. The key is still in software (it is a
// test double), so this is NOT a security backend — it exists to exercise the unlock/duress/fallback paths and
// the three front ends without a YubiKey. The real device is Pkcs11Token.
class MockToken : public Token {
public:
	MockToken(const KeyPair &kp, std::string pin, std::string duress = "", bool touch = false, bool present = true)
	    : pin_(std::move(pin)), duress_(std::move(duress)), touch_(touch), present_(present)
	{
		kp_.priv = kp.priv; kp_.pub = kp.pub; kp_.set = kp.set;
	}
	void set_present(bool p) { present_ = p; if (!p) unlocked_ = false; }   // simulate (un)plugging
	bool is_duress_session() const { return duress_session_; }

	std::string kind() const override { return "mock"; }
	bool present() const override { return present_; }
	bool has_pub() const override { return kp_.set; }          // the public key is cached: known even when absent
	Key32 static_pub() const override { return kp_.pub; }
	bool needs_unlock() const override { return !pin_.empty(); }
	bool needs_touch() const override { return touch_; }
	bool ready() const override { return present_ && (pin_.empty() || unlocked_); }
	bool is_duress() const override { return duress_session_; }
	TokenUnlock unlock(const std::string &secret) override
	{
		if (!present_) return {false, false, "the token is not present"};
		if (!duress_.empty() && secret == duress_) { unlocked_ = true; duress_session_ = true; return {true, true, ""}; }
		if (secret == pin_) { unlocked_ = true; duress_session_ = false; return {true, false, ""}; }
		return {false, false, "wrong PIN"};
	}
	bool ecdh(const Key32 &peer_pub, Key32 &out) override
	{
		if (!ready()) return false;
		return kp_.set && x25519(kp_.priv, peer_pub, out);
	}

private:
	KeyPair kp_;
	std::string pin_, duress_;
	bool touch_, present_;
	bool unlocked_ = false, duress_session_ = false;
};

}  // namespace signum::crypto
