# Signing and what goes out over the air

Two things decide what Signum sends **over the air**: the **build tier** (what the program *can* do, fixed when it
is built) and **the switch** (what it *does*, at run time, **off by default** in every build). Internet links are
encrypted in every tier, whatever the switch says.

| Tier | `./configure` | Can, over the air | Internet links |
|---|---|---|---|
| **Unsigned** | `--no-encryption` (or nothing: the configure default) | nothing: nothing signed, nothing encrypted, no signature checked, ever | encrypted and authenticated (Noise, node keys) |
| **Signing** | `--enable-signing` | records, aliases, bundles, mail, receipts, forms, post-office grants, bulletins and soundings **signed** and checked; nothing encrypted | the same |
| **Encryption** (the release packages since 3.0.0-pre5) | `--enable-encryption` | as signing, and the link itself can be encrypted ([Encryption](encryption.md), non-amateur use only); the keys, rosters and readiness check ([Before the bad day](encryption-keys.md#before-the-bad-day)) | the same |

`--enable-encryption` implies `--enable-signing`. `signum --version` says the tier and the switch's default on its
second line and the OpenSSL it runs with (and post-quantum) on its third; the GUI's `hello` message carries them
(`"build":{"tier":"encryption","signing":false,"can_sign":true,"level":"off","openssl":"...","pqc":true,...}`).

## The switch

| `--encryption` (settings file `encryption`, console `CRYPTO`, the Configure tab's Encryption card) | Over the air |
|---|---|
| `off` (**the default**) | nothing signed or encrypted, no signature checked: **exactly what an unsigned build does** (the next section) |
| `signing` | records, aliases, bundles, mail, receipts, forms, post-office grants, bulletins and soundings signed and checked (as a signing build always did); links neither checked nor encrypted |
| `verify`, `on`, `otp` (an encryption build) | signing, and the link protection of [Encryption](encryption.md): the identity check, encryption, one-time-pad encryption, on Signum's own link and (since 3.0.0-pre5) on every link over an external modem ([Over every modem](encryption.md#over-every-modem-native-or-payload): the modem's own encryption on wrol-xara, Signum's payload encryption elsewhere; `otp` refuses those links). `on` and `otp` need the `NOT-AMATEUR` acknowledgement as before |

What a build takes: an unsigned build `off` only (`--encryption signing` is refused, saying why); a signing build
`off|signing`; signum-comms built with encryption `off|signing|verify|on` (verify and on protect its links over the external
modems; `otp` is Signum's own link's); an encryption build with a modem all five. Signing itself signs the records,
not the link, so it is the same over every transport. The switch acts at once (`CRYPTO SIGNING`, `CRYPTO OFF`, the GUI): this
station's node record is re-signed (or sent unsigned) at its next send, and records, bundles and bulletins are
signed and checked from then on. Two things follow it only at the next start: a mail gateway's "verified sender"
rule and an rf-ip listener's preamble (`V` or `R`), both set when they start.

**Upgrading an encryption build of your own:** before 3.0.0-pre5 such a build signed everything whatever
`encryption` said; now `encryption = off` (or no line) means **unsigned**. To keep signing, write
`encryption = signing` (or `verify` / `on`).

**Why off is the default.** A signature is not encryption: anyone can read a signed message. Whether a
digital signature on amateur-band traffic is allowed in the U.S. has not been settled for this project, so the
packages sign nothing until the operator switches signing on. "Over the air" means every RF transport: Signum's own HF link
(PACTOR and GQTor), soundings and ALE frames, packet through Dire Wolf, VARA/XARA, and the rf-ip (VARA FM) data
link.

**Internet links stay encrypted in every build.** A TCP link between two Signums ([Transports](transports.md)) is
a Noise XX session authenticated with the node keys, as before; a station that will not encrypt is not taken.
OpenSSL's libcrypto is therefore needed by every build. The node key still exists in an unsigned build: it is
the station's internet-link identity, and its fingerprint is what the address book pins.

## What an unsigned build (or the switch off) does

- **Sends** every node record, alias, bundle (messages, mail, files, receipts, forms, post-office traffic),
  space-weather bulletin and sounding **unsigned and marked unsigned** (the formats below), so a receiving
  station never mistakes "no signature" for "a signature lost on the way".
- **Takes** both signed and unsigned objects and checks **no** signature. A signed object from a signing station
  is read and used; its signature is not looked at (so it is marked *not verified*, never *verified*).
- **Keys are claims.** The key in a station's record is the newest one heard (`how: "unsigned"`); a newer record
  with another key replaces it, with a `changed` event. There is no key pinning to break and nothing to accept by
  hand.
- **Does not do** what only a signature can prove: key rotation, revocation (a revocation it hears is ignored and
  noted once, because an unsigned one proves nothing and this build cannot check a signed one), label grants and
  controlled labels (every label is open), the call key that vouches for a call's several nodes (`op` is sent as an
  unsigned claim `{"c":CALL}`), signed soundings (`--sound-sign on` is ignored with a warning). The API answers
  these requests with *"needs a build with signing (./configure --enable-signing)"*, or, in a build that can sign,
  *"needs signing switched on (--encryption signing, ...)"*.
- **Mail gateways** send outbound mail limited by their allow list only (a signing build also requires a verified
  sender), and inbound mail is delivered marked unsigned.
- **The GUI** hides the Network tab's Grants row and the Soundings tab's signing keys, and says on the Network tab
  that nothing on the map is signed. The trust controls for *internet* peers (Network transports, the address
  book) are unchanged.

## What a signing build does with unsigned objects

(Here and below, "a signing build" is a build that can sign, with the switch at `signing` or more.) A signing build
meets unsigned objects from stations running the default packages. The policy is
`--unsigned accept|refuse` (settings file `unsigned = accept|refuse`; default `accept`):

| | `accept` (default) | `refuse` |
|---|---|---|
| an unsigned node record or alias | taken, marked `"signed":false, "verified":false`; the key it carries is a claim (`how: "unsigned"`), not a signing key: bundles from that call are *unsigned*, never *verified* | refused, with a `refused` event |
| an unsigned bundle (message, mail, file, form) for this station | delivered, marked `unsigned` (as an older station's unsigned bundle always was) | refused (`failed`), a *signature failed* receipt to the source |
| an unsigned receipt | used | ignored |
| an unsigned space-weather bulletin | shown, *sent unsigned* | refused |
| an unsigned rf-ip (VARA FM) link | taken, no handshake | refused at the preamble |
| mail that must be verified (a mail gateway) | refused as unsigned, as before | refused |
| bundles passing through to someone else | forwarded | forwarded (the destination decides) |

In every case a signing build **never lets an unsigned record replace a key it pinned from a signed record**:
that record is refused as a key change, and a person accepts it by hand (**Accept this key** on the Network tab,
`node_trust`) if the station really moved to an unsigned build. The other way round is automatic: a signed
record over a key pinned from an unsigned one upgrades the pin to first-contact trust (`tofu`), with an event.
Unsigned revocations are ignored. Grants and controlled labels need signed records.

Soundings are outside this policy: an unsigned sounding is the existing version 2 frame, which every build
decodes, shown with no signature verdict as before ([Soundings](sounding.md#signed-soundings)).

## On the wire

Every unsigned form is explicit, 8-bit clean and versioned; none is a signed object with its signature dropped
silently.

| Object | Signed (format as before) | Unsigned |
|---|---|---|
| node record (`SGNR`) and alias (`SGNA`) | kind byte 1 or 2, then a 64-byte Ed25519 signature at the end | kind byte with **bit 7 set** (0x81, 0x82), **no** signature bytes |
| node body `op` (one call, several nodes) | `{"c":CALL,"k":KEY,"s":SIG}` | `{"c":CALL}` (a claim) |
| bundle (compact format 2, tag 3) | scheme byte 1 + 64-byte signature | the sig field is **one byte 0** (`BUNDLE_SIG_NONE`): unsigned by choice. A bundle with no sig field at all is an older station's and is read the same way |
| space-weather bulletin | format 1 + signature | format **0x81**, no signature |
| sounding | version 3 (TESLA, signed) | version 2 (unsigned), as before |
| rf-ip (VARA FM data) | preamble mode `V`, Noise XX handshake, AEAD tags | preamble mode **`R`**: no handshake, no tags; preamble flag bit 4 (16) = "this station accepts unsigned rf-ip" |

A station of an older release reads none of the new unsigned forms (it sees an unknown record kind, bulletin
format or rf-ip mode, and refuses it as before); everything it signs is read by every tier.

## Building

```
./configure                      # unsigned (the configure default)
./configure --enable-signing     # can sign, not encrypt (the switch: off|signing)
./configure --enable-encryption  # can sign and encrypt for non-amateur use (the release packages)
./configure --enable-encryption --with-openssl=DIR   # as the release: OpenSSL 3.5's libcrypto.a linked in
```

`./configure --help` lists them; [Installing](install.md#configure-options) has the full table, and
[Three packages](install.md#three-packages) the three builds.
