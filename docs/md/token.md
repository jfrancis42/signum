# Hardware tokens (YubiKey) for the station key

Signum can hold this station's long-term **static key** in a hardware token (a YubiKey, or any PKCS#11
device) instead of a file on disk. The private key then never leaves the device: the Noise handshake
asks the token to do the three key operations that use the static key, and only the *public* key and
the *result* of each operation ever cross into Signum. A stolen disk image, a backup leak, or malware
on the box cannot copy the key, and the token can require a PIN and a physical touch before it will
act.

This is part of the optional encryption build (`./configure --enable-encryption`) and works with
[encryption](encryption.md) and the [identity check (verify)](encryption.md#verify-identity-check-without-encryption).
It does **not** apply to [OTP](otp.md), which has no key pair (its secret is the pad). It changes
nothing unless you turn it on with `--key-token`.

> **A token is only as good as your fallback. Read "If you lose the token" below before you rely on
> one.** A key you cannot use is the same as no key — and the whole point of a hardware key is that it
> cannot be copied, so there is no spare unless you made one. Never configure a token without a way to
> keep communicating when it is lost, broken, or left at home.

## If you lose the token (the fallback — set this up first)

Because the private key cannot be extracted, losing the token means losing that key. Signum gives you
several ways to make sure that never means losing the ability to communicate. Choose at least one
**before** you depend on a token:

- **Keep OTP pads or a pre-shared key with your regular contacts.** [OTP](otp.md) and
  [pre-shared keys](encryption-keys.md) do not use the station key at all, so a lost token does not
  touch them. If your YubiKey fails, switch that link to `--encryption otp` or let it fall back to the
  PSK, and you are on the air with the same contact. This is the recommended fallback.
- **`--key-token-fallback soft`** keeps a software key pair as a backup: if the token will not open at
  start-up, Signum uses the software key instead and warns you. This never locks you out, but the
  backup key *is* on disk (the thing a token avoids), so it suits an **unattended or gateway** station
  more than a high-assurance manned one. The default, `none`, does **not** fall back: links that need
  the static key fail until the token is present (you switch to OTP or a PSK meanwhile).
- **Keep a spare, enrolled token.** The same private key cannot be copied onto a second device, but you
  can keep a *second* token with its *own* key pair that your contacts have also verified in advance,
  and switch `--key-token` to it if the first is lost. Treat it like a spare house key.
- **Operator's choice, per station.** None of this is forced. A manned station can run token-only
  (`--key-token-fallback none`) for maximum assurance; a remote gateway can run
  `--key-token-fallback soft` so it never goes silent. Decide per station.

If every one of these is unavailable, a lost token means that identity can no longer make encrypted or
verified links until you enrol a new key and your contacts re-verify it — exactly as if you had lost a
software key with no backup. Do not let that be a surprise.

## Duress: a covert distress signal

A second secret, the **duress phrase**, lets you bring a link up that looks completely normal to anyone
watching you — a coercer standing over your shoulder sees an ordinary encrypted contact — while the
*other* station is silently told you are **under duress**.

- Configure it with `--duress-phrase PHRASE` (and, for a hardware token, `--token-pin PIN` so Signum can
  unlock the device for you when you give the duress phrase).
- Unlock the link with the duress phrase instead of your normal PIN — at the console `CRYPTO UNLOCK
  <phrase>`, or in the GUI. The link comes up and carries your real data; the console and GUI say only
  "token unlocked", exactly as a normal unlock would. **Nothing on your own screen reveals the signal.**
- The far station shows a loud **PEER UNDER DURESS** alarm on its GUI, TUI and LCD, and logs it. The
  marker rides *inside* the encrypted channel, so an eavesdropper on the air sees nothing unusual —
  just an encrypted link like any other.
- The data you send under duress is genuine; the signal only tells the other operator to treat the
  contact as coerced. By convention they do **not** acknowledge it on the air.

Duress needs Signum at both ends (the reference unit and other modems cannot show it). With a hardware
token, the duress phrase works only when Signum holds the token PIN (`--token-pin`), because it unlocks
the device on your behalf; with the software or `mock` backends it needs no stored PIN.

## Setting it up

**Packages:** a real device is reached through a **PKCS#11 module**. The standard one is OpenSC:

| Distro | Package |
|--------|---------|
| Debian, Ubuntu, Raspberry Pi OS, Linux Mint | `opensc` |
| Fedora | `opensc` |
| Arch, Manjaro | `opensc` |

It provides `opensc-pkcs11.so` (commonly at `/usr/lib/opensc-pkcs11.so` or
`/usr/lib/<arch>/opensc-pkcs11.so`). Signum itself needs no PKCS#11 library to build — it loads the
module at run time — so this package is only needed on a station that actually uses a token. Nothing
extra is needed to *build* Signum beyond the usual encryption prerequisites ([Installing](install.md)).

**Enrol a key on the token** with the device's own tools (for a YubiKey, `ykman`/`yubico-piv-tool` for
PIV, or `gpg --card-edit` for the OpenPGP applet). Signum needs an **X25519** (Curve25519) key that can
do ECDH — on a YubiKey this is the OpenPGP applet's cv25519 key (firmware 5.2+) or a PIV slot on
firmware 5.7+. Export its public key and give it to your contacts to verify, exactly as with a software
key ([Encryption keys](encryption-keys.md)).

**Point Signum at it:**

```
signum --encryption on --key-token pkcs11:/usr/lib/opensc-pkcs11.so \
       --token-pin 123456 --key-dir ~/.config/signum/keys --call N0GQ ...
```

- `--key-token pkcs11:<module>[?serial=<s>&id=<hex>&label=<l>]` — the module path, with optional
  selectors when the token holds more than one key or more than one token is plugged in.
- `--token-pin PIN` unlocks the token at start for an **unattended** station; a manned station can omit
  it and unlock live with `CRYPTO UNLOCK <pin>` at the console or the GUI (nothing is stored).
- `--key-token-fallback none|soft` — the fallback above (default `none`).
- `--duress-phrase PHRASE` — optional, as above.
- `--key-token mock` is a **software test double** that uses your ordinary key file but exercises the
  PIN, touch and duress paths — handy for trying the workflow without a device.

## What you see

- **GUI, TUI, LCD**: an encrypted link whose key is in a token shows **"key in token"**; the token's
  state (present, locked, ready) is on the Encryption card. If the peer signals duress, all three show
  a red **PEER UNDER DURESS** alarm. Your own duress, by design, shows nothing locally.

## The limits (be honest with yourself)

- The token protects the **long-term identity key**. The per-session keys that actually encrypt the
  traffic must live in memory while the link is up; the token does not change that.
- Touch-to-handshake is great for a station you are sitting at and wrong for an unattended gateway that
  nobody can reach to tap — set the touch policy on the device accordingly.
- It does not make encryption legal on the amateur bands. The `NOT-AMATEUR` acknowledgement and the
  never-clear-text rule apply exactly as without a token ([Encryption](encryption.md)).

See also [Encryption](encryption.md), [Encryption keys](encryption-keys.md), [OTP](otp.md) and
[Command-line options](options.md).
