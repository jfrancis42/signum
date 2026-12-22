# Software updates over the network

> **Turned off in every build (2026-12-22).** The owner decided against passing software updates over the
> network. The code is kept, but no build takes, delivers or passes on an update bundle (manifests, pieces and
> requests are refused, also in transit), the `--updates` options are taken and ignored, the API's `updates_*`
> requests answer *"software updates are turned off in this build"*, the GUI shows no Software update card, and
> `signum-release-sign` and the root helper are neither built by `make` nor installed (`make release-tools`
> builds the tool). The release workflow no longer signs releases for the network. A developer build with
> `make UPDATES=yes` brings it all back as described below; nothing released is built that way.

A station cut off from the internet can get a new Signum release over the network, by radio or internet hops,
like any other [bundle](bundles.md). Nobody can push code through it: a release is installed only if it is
signed by the **release key**, a key held offline by the project owner that is not any station's node key, and
even then **never automatically** unless the operator asked for that.

This is the network's highest-risk feature (a bad update to remote, unattended stations is the worst failure the
network could have), so everything below is built to refuse first.

## What the operator sees

`--updates` chooses what this station does (command line only, never a Configure field and never settable through
the WebSocket API):

| `--updates` | |
|---|---|
| `off` | nothing: no manifests are wanted. The station still **carries** update bundles for others, and checks them before it does (below) |
| `notify` (default) | the newest verified release is shown (Status tab, Software update card, and a banner on the Configure tab): "Signum 2.11.0 is available, verified, 4.1 MB". The operator clicks **Fetch**, then **Install** |
| `fetch` | as `notify`, and this station's package is fetched by itself as soon as the release is known; **Install** is still a click |
| `install=auto` | as `fetch`, and the verified package is installed by itself (an unattended station; explicit opt-in). Never in [training mode](training.md) |

The Software update card shows: the version running, the newest verified release (its date, size, the short notes), the
package for this station (`amd64`/`arm64`, `.deb` or tarball), how much of it is here and from where, the
expected airtime ("about 11 hours of airtime at 104 B/s toward N0BBB: the internet is preferred where there is
one"), and what was installed and how it went. Events: `updates` on the WebSocket, `update <event> <version>
<detail>` through `--on-event` / MQTT, `{"type":"update",...}` in the station log.

**On HF a package is big.** A 4 MB `.deb` at 100 B/s is about 11 hours of airtime, at 20 B/s more than two days.
Packages are class 6 (background) bundles: they go after everything else, and the [router](routing.md) uses an
internet hop as a head start wherever one exists. Each station fetches only its own architecture and format.

## Trust: the release key

- **The trust root is compiled in** (`src/sync/release_key.hpp`): one or more Ed25519 public keys. The source
  ships with a **placeholder** (all zeros): a build with the placeholder refuses every manifest ("no release key
  is installed in this build"), so the feature does nothing until the owner installs the real key.
- **The release key is not a node key.** A station's node key signs its bundles and records; it can never sign a
  release. A stolen node key gives no way in.
- **Key rotation.** The owner makes a new key and signs it with the old one (`signum-release-sign certify`): a
  key certificate. A manifest signed by the new key carries the chain of certificates from a compiled-in root to
  it (at most 4), so stations built with only the old key accept it. New releases then compile in the new key.
- **Revocation.** Every manifest carries a revocation list (public keys). A station keeps every revocation it
  has seen in a verified manifest, for good (`.hf-sync/updates/revoked.bin`), and from then on refuses anything
  signed by, or certified through, a revoked key, the compiled-in root included. A manifest may not revoke a key
  on its own chain.
- **What revocation cannot do (honest limits).** If the compiled-in root key itself is stolen, the thief can
  sign releases and certify keys until a manifest from the owner revoking it reaches the station; a station that
  has seen that revocation is safe for good, one that has not is not. Keep the key offline. A thief with the
  root could also revoke the owner's newer keys (a denial, not code execution): the fix then is a release with a
  new compiled-in root, installed by hand.

### What the owner does once

1. On an offline computer: `signum-release-sign keygen -o release.key`. It writes the secret key (mode 0600) and
   prints the public key (64 hex) and its fingerprint. Keep `release.key` offline, with a backup.
2. Put the public key in `src/sync/release_key.hpp` (`SIGNUM_RELEASE_KEYS`, replacing the placeholder) and its
   fingerprint in this page (below), commit. Every build from then on verifies against it.
3. At each release: download the release's `.deb` and tarball files, then offline
   `signum-release-sign manifest --version 2.11.0 --notes "..." signum_2.11.0_*.deb signum-2.11.0-linux-*.tar.gz > m.json`
   and `signum-release-sign sign m.json --key release.key -o signum-2.11.0.sgu`, and upload `signum-2.11.0.sgu`
   to the release. **Signing offline is the recommendation.**
4. Optional, not recommended: put the key in the GitHub secret `SIGNUM_RELEASE_KEY` (the 64 hex of the seed); the
   release workflow then signs and uploads the `.sgu` itself. Without the secret those steps are skipped and the
   release is made exactly as before. A key in CI is a key on someone else's computer.

The release key's fingerprint: **not yet made** (placeholder).

## Getting a release onto the network

Someone with the release files (from GitHub, a USB stick) publishes them from any station: the Software update card's
**Publish** field, or `updates_publish` with a folder holding the `.sgu` and the packages it lists. The station
verifies the manifest and every package's SHA-256 first, keeps the packages, and sends the manifest to `@UPDATES`.

## How it travels

- **The manifest** is a small bundle of type `upd`, class 2, to the group label `@UPDATES` (every station with
  `--updates` other than `off` is a member); it lives 30 days, a newer one supersedes it, and a member that
  appears before it expires gets a copy too. About 300-600 bytes.
- **A package** is fetched on request: the station sends a small `upq` request to the anycast label
  `@UPD-<first 24 hex of the package's SHA-256>`, which every station holding the whole verified package holds,
  so the router picks the nearest holder. The holder answers with **pieces** (type `upp`, class 6), each as big as
  one transfer toward the next hop may be. Missing pieces are asked for again (6 hours without progress). A
  station that has the whole package becomes a holder itself, so a package spreads like a cache.
- **Every piece checks on its own, at every station.** The package is cut into 1024-byte leaves under a Merkle
  tree (SHA-256); the signed **ticket** for the package (its name, architecture, format, size, SHA-256, leaf size
  and Merkle root, signed by the release key) and the proof from the piece to the root travel in every piece.
  A station passing a piece on (even with `--updates off`) checks the ticket's signature and the proof first.

**A station never forwards an update it cannot verify.** In transit: a manifest whose signature fails, or that is
older than the newest verified one this station knows (a replay), and a piece whose ticket or proof fails, are
dropped and never passed on, with an `info` event saying so. A piece the bundle layer had to split in chunks (only
on links slower than about 6 B/s) cannot be checked in transit and is dropped too.

## Downgrade and replay

- A manifest for a version **older than or the same as** the one running is never offered.
- The newest verified version only goes up: an older manifest arriving later (a replay) is refused, here and in
  transit. The order is numeric (`2.10.0` > `2.9.0`; `2.11.0-pre2` < `2.11.0`).
- `min_version`: a station running something older than the manifest's minimum is told to install an
  intermediate release by hand; it does not install automatically.

## Installing

Install = verify again (the manifest's signature with the revocations known now, the ticket, the package's
SHA-256 over the file, the version above the running one, the architecture), then the installer gets two
paths: the manifest and the package. Nothing else from any bundle is ever run.

The installer (`--updates-installer`, default `sudo -n /usr/share/signum/signum-update-install`) is the only
privileged part, about 60 lines of shell, and **it does not trust its caller**: as root it copies both files into
a directory only root can write, verifies them again with the installed `signum-release-sign` (the same compiled
key), checks the version is newer than the one dpkg has and the architecture is the machine's, then runs `dpkg -i`
(a `.deb`) or the tarball's own `install.sh` (a tarball), and asks systemd to restart `signum.service` 30 s
later, if there is one. A compromised `signum` user can therefore only install genuine, newer releases.

To allow it, one sudoers line (the package installs it as an example only, not active):

```
# /etc/sudoers.d/signum-updates   (visudo -f /etc/sudoers.d/signum-updates)
signum ALL=(root) NOPASSWD: /usr/share/signum/signum-update-install
```

(`/usr/local/share/...` for a tarball install.) Without it the install fails with sudo's message, and the card
says how to install by hand: `sudo dpkg -i <the verified file>`.

## The test key, and why `--updates-pubkey` is refused

`--updates-pubkey FILE` replaces the trust root with a test key. A normal build refuses the option and does not
start: if it were honoured, anyone who can change the command line, the environment or a settings file the GUI
writes could swap the trust root, and an install would then run their package through the sudo line. It works
only in a build made with `make UPDATES_TEST=yes` (`-DSIGNUM_UPDATES_TEST`), which says "TEST TRUST ROOT" in the
card, the log and the API; release packages are never built that way. `signum-release-sign --pubkey` is gated the
same way. Even in a test build, the root helper uses the installed `signum-release-sign`, so a test key still
cannot install anything through it.

## Files

`ROOT/.hf-sync/updates/` under the sync root: `manifest.sgu` (the newest verified manifest), `revoked.bin`,
`state.json` (what was fetched and installed), `art/<sha256>/` (`ticket.bin`, `data`, `have`: a package being
fetched or held whole), `install.log`.

## The formats (8-bit clean, versioned)

Numbers big-endian; varint as in bundles (7 bits a byte, low first).

**A signed blob** (manifest or ticket): `SGNU`, the kind (1 manifest, 2 ticket), the format (1), the body's length
(varint), the body (tags: varint tag, varint length, value; an unknown tag is skipped), then the signature block:
the number of certificates (1 byte), each 133 bytes (format 1, the new key 32, issued 4: seconds since 2026-01-01,
the issuer's key 32, the issuer's signature 64 over `signum-release-key-v1\n` + new key + issued), the signing
key (32) and the signature (64) over `signum-update-v1\n` + kind + the body.

**The manifest's tags**: 1 version, 2 date (varint, UTC s), 3 minimum version, 4 notes (at most 1000 bytes), 5 a
package (repeatable; its own tags: 1 name, 2 architecture, 3 format, 4 size, 5 SHA-256 32 bytes, 6 leaf size,
7 Merkle root 32 bytes), 6 a revoked key (32 bytes, repeatable). **A ticket's**: 1 version, then a package's tags
1-7 as above.

**The Merkle tree**: leaf = SHA-256(0x00 + the leaf's bytes), node = SHA-256(0x01 + left + right), over the
leaves padded to a power of two with SHA-256(0x02).

**A piece** (`upp`): format 1, the ticket's length (varint) and the ticket, the level k (1 byte: the piece covers
2^k leaves), the first leaf (varint, a multiple of 2^k), the number of proof hashes (1 byte) and each (32), then
the leaves' bytes. **A request** (`upq`): format 1, the package's SHA-256 (32), the number of ranges (varint),
each a first leaf and a count (varints).

## API

| WebSocket request | |
|---|---|
| `updates_get` | the state: an `updates` event |
| `updates_fetch` | fetch this station's package of the newest verified release now |
| `updates_install` | install it (it must be whole and verified) |
| `updates_publish` `dir` | publish the `.sgu` and packages in a folder of this computer |

The `updates` event: `mode`, `running`, `arch`, `format`, `test_root`, `root_installed`, `release` (version, date,
notes, min_version, signer, packages), `package` (name, size, have, pieces, state, airtime_s, holders), `installed`
(version, at, ok, output), `detail`.
