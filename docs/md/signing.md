# Signing and what goes out over the air

Signum is built in one of three tiers. The tier decides whether anything Signum sends **over the air** is signed
or encrypted. Internet links are encrypted in every tier.

| Tier | `./configure` | Over the air | Internet links |
|---|---|---|---|
| **Unsigned** (the default; the release packages) | `--no-encryption` (or nothing) | nothing signed, nothing encrypted, no signature checked | encrypted and authenticated (Noise, node keys) |
| **Signing** | `--enable-signing` | records, aliases, bundles, mail, receipts, forms, post-office grants, bulletins and soundings **signed** and checked; nothing encrypted | the same |
| **Encryption** | `--enable-encryption` | as signing, and the link itself can be encrypted ([Encryption](encryption.md), non-amateur use only) | the same |

`--enable-encryption` implies `--enable-signing`. `signum --version` says the tier on its second line, and the
GUI's `hello` message carries it (`"build":{"tier":"unsigned","signing":false,...}`).

**Why unsigned is the default.** A signature is not encryption: anyone can read a signed message. Whether a
digital signature on amateur-band traffic is allowed in the U.S. has not been settled for this project, so the
packages are built without one until it is. "Over the air" means every RF transport: Signum's own HF link
(PACTOR and GQTor), soundings and ALE frames, packet through Dire Wolf, VARA/XARA, and the rf-ip (VARA FM) data
link.

**Internet links stay encrypted in every build.** A TCP link between two Signums ([Transports](transports.md)) is
a Noise XX session authenticated with the node keys, as before; a station that will not encrypt is not taken.
OpenSSL's libcrypto is therefore needed by every build. The node key still exists in an unsigned build: it is
the station's internet-link identity, and its fingerprint is what the address book pins.

## What an unsigned build does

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
  these requests with *"needs a build with signing (./configure --enable-signing)"*.
- **Mail gateways** send outbound mail limited by their allow list only (a signing build also requires a verified
  sender), and inbound mail is delivered marked unsigned.
- **The GUI** hides the Network tab's Grants row and the Soundings tab's signing keys, and says on the Network tab
  that nothing on the map is signed. The trust controls for *internet* peers (Network transports, the address
  book) are unchanged.

## What a signing build does with unsigned objects

A signing build meets unsigned objects from stations running the default packages. The policy is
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
./configure                      # unsigned (the default; the release packages)
./configure --enable-signing     # signed, not encrypted
./configure --enable-encryption  # signed, and encryption for non-amateur use
```

`./configure --help` lists them; [Installing](install.md#configure-options) has the full table, and
[Three packages](install.md#three-packages) the three builds.
