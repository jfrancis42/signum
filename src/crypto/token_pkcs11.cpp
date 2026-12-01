// token_pkcs11.cpp: the PKCS#11 hardware-token backend (token_pkcs11.hpp). dlopen'd at runtime; no build-time
// PKCS#11 library. HARDWARE-UNVERIFIED as shipped — see the header and the 1.7.0 sign-off checklist.
#include "token_pkcs11.hpp"

#include <dlfcn.h>

#include <cstring>
#include <vector>

#include "pkcs11.h"

namespace signum::crypto {

Pkcs11Spec Pkcs11Spec::parse(const std::string &s)
{
	Pkcs11Spec o;
	const size_t q = s.find('?');
	o.module = s.substr(0, q);
	if (q == std::string::npos) return o;
	size_t a = q + 1;
	while (a < s.size()) {
		size_t amp = s.find('&', a);
		if (amp == std::string::npos) amp = s.size();
		const std::string kv = s.substr(a, amp - a);
		const size_t eq = kv.find('=');
		if (eq != std::string::npos) {
			const std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
			if (k == "serial") o.serial = v;
			else if (k == "id") o.id_hex = v;
			else if (k == "label") o.label = v;
		}
		a = amp + 1;
	}
	return o;
}

namespace {

std::vector<uint8_t> unhex(const std::string &h)
{
	std::vector<uint8_t> v;
	for (size_t i = 0; i + 1 < h.size(); i += 2) {
		auto nyb = [](char c) -> int { if (c >= '0' && c <= '9') return c - '0'; c = char(std::tolower((unsigned char)c)); return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
		const int hi = nyb(h[i]), lo = nyb(h[i + 1]);
		if (hi < 0 || lo < 0) break;
		v.push_back(uint8_t(hi << 4 | lo));
	}
	return v;
}

// The station's static key in a PKCS#11 token. One session, the private key found once, the public cached.
class Pkcs11Token : public Token {
public:
	explicit Pkcs11Token(Pkcs11Spec spec) : spec_(std::move(spec)) {}
	~Pkcs11Token() override
	{
		if (fl_ && session_ != CK_INVALID_HANDLE) fl_->C_CloseSession(session_);
		if (fl_) fl_->C_Finalize(nullptr);
		if (dl_) ::dlclose(dl_);
	}

	// Load the module, find the token and the key, read the public value. "" or why not.
	std::string open()
	{
		dl_ = ::dlopen(spec_.module.c_str(), RTLD_NOW | RTLD_LOCAL);
		if (!dl_) return std::string("cannot load the PKCS#11 module ") + spec_.module + ": " + (::dlerror() ? ::dlerror() : "?");
		auto getlist = reinterpret_cast<CK_RV (*)(CK_FUNCTION_LIST_PTR_PTR)>(::dlsym(dl_, "C_GetFunctionList"));
		if (!getlist) return "the module has no C_GetFunctionList (not a PKCS#11 module?)";
		if (getlist(&fl_) != CKR_OK || !fl_) return "C_GetFunctionList failed";
		if (fl_->C_Initialize(nullptr) != CKR_OK) return "C_Initialize failed";
		init_ = true;

		CK_ULONG n = 0;
		if (fl_->C_GetSlotList(CK_TRUE, nullptr, &n) != CKR_OK || n == 0) return "no PKCS#11 token present";
		std::vector<CK_SLOT_ID> slots(n);
		if (fl_->C_GetSlotList(CK_TRUE, slots.data(), &n) != CKR_OK) return "C_GetSlotList failed";

		for (CK_SLOT_ID slot : slots) {
			CK_TOKEN_INFO ti{};
			if (fl_->C_GetTokenInfo(slot, &ti) != CKR_OK) continue;
			if (!spec_.serial.empty()) {
				std::string ser(reinterpret_cast<char *>(ti.serialNumber), sizeof ti.serialNumber);
				while (!ser.empty() && ser.back() == ' ') ser.pop_back();
				if (ser != spec_.serial) continue;
			}
			login_required_ = (ti.flags & CKF_LOGIN_REQUIRED) != 0;
			if (fl_->C_OpenSession(slot, CKF_SERIAL_SESSION, nullptr, nullptr, &session_) != CKR_OK) continue;
			slot_ = slot;
			if (find_key()) { have_slot_ = true; return ""; }
			fl_->C_CloseSession(session_); session_ = CK_INVALID_HANDLE;
		}
		return "no matching private key on any PKCS#11 token (check --key-token id=/label=/serial=)";
	}

	std::string kind() const override { return "pkcs11:" + spec_.module; }
	bool present() const override
	{
		if (!have_slot_) return false;
		CK_TOKEN_INFO ti{};
		return fl_->C_GetTokenInfo(slot_, &ti) == CKR_OK;    // token still in the reader
	}
	bool has_pub() const override { return pub_set_; }
	Key32 static_pub() const override { return pub_; }
	bool needs_unlock() const override { return login_required_; }
	bool needs_touch() const override { return false; }      // touch policy is on the device; ecdh() simply blocks for it
	bool ready() const override { return have_slot_ && present() && (!login_required_ || logged_in_); }
	bool is_duress() const override { return false; }        // duress is a Signum-level phrase, handled above this layer

	TokenUnlock unlock(const std::string &pin) override
	{
		if (!have_slot_) return {false, false, "the token is not open"};
		if (!login_required_) return {true, false, ""};
		const CK_RV r = fl_->C_Login(session_, CKU_USER, reinterpret_cast<CK_UTF8CHAR_PTR>(const_cast<char *>(pin.data())), CK_ULONG(pin.size()));
		if (r == CKR_OK || r == CKR_USER_ALREADY_LOGGED_IN) { logged_in_ = true; return {true, false, ""}; }
		return {false, false, r == CKR_PIN_INCORRECT ? "wrong PIN" : "C_Login failed"};
	}

	// DH(static_private_in_device, peer_pub) via CKM_ECDH1_DERIVE; the derived secret's CKA_VALUE is the shared key.
	bool ecdh(const Key32 &peer_pub, Key32 &out) override
	{
		if (!ready()) return false;
		CK_ECDH1_DERIVE_PARAMS params{};
		params.kdf = CKD_NULL;
		params.ulSharedDataLen = 0;
		params.pSharedData = nullptr;
		params.ulPublicDataLen = CK_ULONG(peer_pub.size());
		params.pPublicData = const_cast<CK_BYTE_PTR>(peer_pub.data());   // raw 32-byte X25519 point (the common form)
		CK_MECHANISM mech{};
		mech.mechanism = CKM_ECDH1_DERIVE;
		mech.pParameter = &params;
		mech.ulParameterLen = sizeof params;

		CK_OBJECT_CLASS kc = CKO_SECRET_KEY;
		CK_KEY_TYPE kt = CKK_GENERIC_SECRET;
		CK_BBOOL yes = CK_TRUE, no = CK_FALSE;
		CK_ULONG vlen = 32;
		CK_ATTRIBUTE tmpl[] = {
		    {CKA_CLASS, &kc, sizeof kc}, {CKA_KEY_TYPE, &kt, sizeof kt},
		    {CKA_TOKEN, &no, sizeof no}, {CKA_SENSITIVE, &no, sizeof no}, {CKA_EXTRACTABLE, &yes, sizeof yes},
		    {CKA_VALUE_LEN, &vlen, sizeof vlen},
		};
		CK_OBJECT_HANDLE derived = CK_INVALID_HANDLE;
		if (fl_->C_DeriveKey(session_, &mech, priv_, tmpl, sizeof tmpl / sizeof tmpl[0], &derived) != CKR_OK) return false;

		CK_ATTRIBUTE val[] = {{CKA_VALUE, out.data(), out.size()}};
		const bool ok = fl_->C_GetAttributeValue(session_, derived, val, 1) == CKR_OK && val[0].ulValueLen == out.size();
		fl_->C_DestroyObject(session_, derived);
		return ok;
	}

private:
	bool find_key()
	{
		CK_OBJECT_CLASS pk = CKO_PRIVATE_KEY;
		std::vector<CK_ATTRIBUTE> t = {{CKA_CLASS, &pk, sizeof pk}};
		std::vector<uint8_t> id = unhex(spec_.id_hex);
		if (!id.empty()) t.push_back({CKA_ID, id.data(), CK_ULONG(id.size())});
		if (!spec_.label.empty()) t.push_back({CKA_LABEL, const_cast<char *>(spec_.label.data()), CK_ULONG(spec_.label.size())});
		if (fl_->C_FindObjectsInit(session_, t.data(), CK_ULONG(t.size())) != CKR_OK) return false;
		CK_OBJECT_HANDLE h = CK_INVALID_HANDLE; CK_ULONG got = 0;
		fl_->C_FindObjects(session_, &h, 1, &got);
		fl_->C_FindObjectsFinal(session_);
		if (got == 0) return false;
		priv_ = h;
		read_pub(id);
		return true;
	}
	// The public value: the matching public key object's CKA_EC_POINT, stripped of an OCTET-STRING wrapper.
	void read_pub(const std::vector<uint8_t> &id)
	{
		CK_OBJECT_CLASS pub = CKO_PUBLIC_KEY;
		std::vector<CK_ATTRIBUTE> t = {{CKA_CLASS, &pub, sizeof pub}};
		if (!id.empty()) t.push_back({CKA_ID, const_cast<uint8_t *>(id.data()), CK_ULONG(id.size())});
		if (fl_->C_FindObjectsInit(session_, t.data(), CK_ULONG(t.size())) != CKR_OK) return;
		CK_OBJECT_HANDLE h = CK_INVALID_HANDLE; CK_ULONG got = 0;
		fl_->C_FindObjects(session_, &h, 1, &got);
		fl_->C_FindObjectsFinal(session_);
		if (got == 0) return;
		uint8_t buf[64]; CK_ATTRIBUTE a[] = {{CKA_EC_POINT, buf, sizeof buf}};
		if (fl_->C_GetAttributeValue(session_, h, a, 1) != CKR_OK) return;
		const CK_ULONG n = a[0].ulValueLen;
		const uint8_t *p = buf; CK_ULONG len = n;
		if (n == 34 && buf[0] == 0x04 && buf[1] == 0x20) { p = buf + 2; len = 32; }   // DER OCTET STRING wrapper
		if (len == 32) { std::memcpy(pub_.data(), p, 32); pub_set_ = true; }
	}

	Pkcs11Spec spec_;
	void *dl_ = nullptr;
	CK_FUNCTION_LIST_PTR fl_ = nullptr;
	bool init_ = false, have_slot_ = false, login_required_ = false, logged_in_ = false, pub_set_ = false;
	CK_SLOT_ID slot_ = 0;
	CK_SESSION_HANDLE session_ = CK_INVALID_HANDLE;
	CK_OBJECT_HANDLE priv_ = CK_INVALID_HANDLE;
	Key32 pub_{};
};

}  // namespace

std::string make_pkcs11_token(const Pkcs11Spec &spec, std::unique_ptr<Token> &out)
{
	if (spec.module.empty()) return "no PKCS#11 module path (use --key-token pkcs11:/path/to/module.so)";
	auto t = std::unique_ptr<Pkcs11Token>(new Pkcs11Token(spec));
	const std::string e = t->open();
	if (!e.empty()) return e;
	out = std::move(t);
	return "";
}

}  // namespace signum::crypto
