# Compatibility between releases: formats and the network flavor

Stations of different Signum releases meet on the same network. They exchange node records, bundles,
receipts, forms, schedules, channel charts and soundings, and they run handshakes (sync and chat HELLO, the
KISS link, the TCP transport). Each of these is a **format** with a version. This page lists every format and
its version, and says what a station does with a version it cannot read. It also sets out the rules for
changing a format, now in alpha and after the first real release.

All of it is in one registry in the code, `src/util/flavors.hpp`. The `src/sync/flavors_check.cpp` file makes
the build fail when a format's own constant (`NODE_FORMAT`, `BUNDLE_FORMAT`, ...) and the registry disagree.

## The network flavor

The **network flavor** is one name for the whole set of formats. Every build up to and including 3.0.0-pre5
speaks **`alpha-1`**. A station carries its flavor in three places:

- **Its node record**: the body key `fl`, for example `"fl":{"n":"alpha-1"}`. When a format is not at the
  version its flavor implies, it is listed too: `"fl":{"n":"alpha-1","f":{"bundle":3}}`. A normal build lists
  none, so the key costs about 20 bytes.
- **The sync and chat HELLO**: `"fl":"alpha-1"`. hf-sync and hf-chat ignore the key. In compact sync the key
  travels in the HELLO's tail, as any field of a later version does.
- **The web API's hello**: `"flavor":"alpha-1"` and `"compat"`, which holds the policy and every format's
  version (current and oldest read). `node_list` returns the same table as `compat`, too.

A record or HELLO that names no flavor came from a build before the flavor was carried, which is `alpha-1`
(the baseline in the code, `kBaseline`). Adding the flavor therefore broke nothing.

## What a station does with another flavor

While in alpha the policy is **force update**: stations of different flavors refuse each other and say why.
Nothing is dropped silently.

- **A node record of another flavor** is refused. The station reports it once per change as a `refused` node
  event with `"reason":"flavor"`: "the record of N0XYZ from N0ABC was refused: N0XYZ runs alpha-2, this
  station alpha-1: update this station". It lists the station in `node_list` → `other_flavor` (call, its flavor,
  ours, the reason, which peer brought it, when). It shows the same line in the warnings on the **Network** tab.
  If a record of that station is already held, the station stops routing to it (state `other_flavor`). The
  station's details then show **Flavor** with the reason. The refused record is not passed on.
  - A record naming a format version outside what this build reads is refused the same way, for example
    "N0XYZ writes bundle format 3, newer than this station reads (up to 2): update this station".
  - A revocation (a withdrawn key) is honoured whatever the flavor.
- **A sync HELLO of another flavor** ends the link. The refusing side logs "network flavor: N0XYZ runs alpha-2,
  this station alpha-1: update this station". Its ERROR carries its own flavor, so the other side says the same
  from its end ("network flavor: N0ABC runs alpha-1, this station alpha-2: update that station"); an older build
  reads only the text, "the other side stopped: N0ABC runs network flavor alpha-1 and refuses alpha-2: update one
  of them". A HELLO that names no flavor (hf-sync, or a Signum before pre5) is judged by `proto` alone, so plain
  file sync with hf-sync stays open.
- **A chat HELLO of another flavor** ends the session the same way ("network flavor: ...").
- **A binary format byte this build does not read** is refused with a reason that names the side to update, for
  example "bundle format 3 is newer than this station reads (1-2): the sender runs a newer Signum; update this
  station". This applies to node records, aliases and bundles.

"Update this station" or "update that station" is chosen by comparing the numbers (`alpha-2` > `alpha-1`).
When two names do not compare, the message says "update one of them".

To try it, start one station with `SIGNUM_TEST_FLAVOR=alpha-2`. It then speaks that flavor in its records, its
HELLOs and the API. `SIGNUM_TEST_FORMATS=bundle=3` makes a station claim other format versions. Both are test
knobs (`signum --list-knobs`).

## Every format

`cur` is the version this build writes and `oldest` the oldest it reads. The *name* is how the format appears
in `fl.f` and in `compat`. "Unknown version" is what this build does today when it meets a version it does not
know.

| Format (name) | cur | oldest | Defined in | Version carried as | Unknown version | Unknown keys / tags |
|---|---|---|---|---|---|---|
| Node record file (`node`) | 1 | 1 | `src/sync/nodes.hpp` `NODE_FORMAT` | `SGNR`, then this byte | refused, said why, kept in `bad/` | — |
| Node record schema (`node_v`) | 1 | 1 | `nodes.hpp` `NODE_V` | envelope and body `"v"` | read (additive only) | kept: the signed bytes pass on as they came |
| Alias file (`alias`) | 1 | 1 | `nodes.hpp` `ALIAS_FORMAT` | `SGNA`, then this byte | refused, said why | — |
| Alias schema (`alias_v`) | 1 | 1 | `nodes.hpp` `AliasBody::v` | envelope and body `"v"` | read | kept when relayed; lost when the owner reissues |
| Area summary (`area`) | 1 | 1 | `nodes.hpp` `AREA_FORMAT` | `SGNS`, then this byte | refused, said why, kept in `bad/` | — |
| Area summary schema (`area_v`) | 1 | 1 | `nodes.hpp` `AREA_V` | document `"v"` | read (additive only) | kept: the signed bytes pass on as they came |
| Bundle (`bundle`) | 3 | 1 | `src/sync/bundle.hpp` `BUNDLE_FORMAT` | `SGNB`, then this byte (1 JSON header, 2 compact, 3 compact with a destination set: written only for one, since pre5; [bundles.md](bundles.md#one-bundle-for-many-destinations)) | refused, said why ("bundle format 3 is not known here") | — (passed on in the format it came in; a single-destination bundle is still format 2, byte for byte) |
| Bundle header (`bundle_v`) | 1 | 1 | `bundle.hpp` `BUNDLE_HEADER_V` | header `"v"` | read (not compared) | kept and passed on (format 1: re-serialised; format 2: unknown tags kept) |
| Receipt (`receipt`) | 2 | 1 | `bundle.hpp` `BUNDLE_RECEIPT_FORMAT` | first byte: 1, or 2 when an entry names the destinations of a set it is about (since pre5); `{`: the older JSON form | not read (the source sends again) | ignored |
| Custody (`custody`) | 1 | 1 | `bundle.cpp` (type `custody`) | none: JSON `{"ids":[...]}` | — | ignored |
| Form definition (`form`) | 1 | 1 | `src/sync/forms.hpp` `FORM_SCHEMA` | `"signum_form"` | refused, said why | kept: the definition's bytes as they came |
| Form fill-in (`fill`) | 1 | 1 | `forms.hpp` `FILL_FORMAT` | first byte | refused, said why | — |
| Mail (`mail`) | 1 | 1 | `src/sync/mail.hpp` `MAIL_FORMAT` | first byte | refused, said why | tags kept (re-emitted at the end) |
| Space weather (`spacewx`) | 1 | 1 | `src/sync/spacewx.hpp` `WX_FORMAT` | first byte (0x81 unsigned) | refused, said why | tags skipped; the bulletin passes on raw |
| Schedule (`schedule`) | 1 | 1 | `src/sched/schedule.hpp` `kVersion` | `"format":"signum-schedule","version"` | refused, said why | dropped (fixed fields) |
| Channel chart / LQA (`lqa`) | 2 | 1 | `src/sched/lqa.hpp` `kLqaVersion` | `"format":"signum-lqa","version"` (written as 1 until a probe is in the chart) | refused, said why | kept: relayed as the bytes came (since pre5) |
| Sounding keys (`keys`) | 1 | 1 | `src/sched/tesla.hpp` `kVersion` | `"format":"signum-keys","version"` | refused, said why | — (own file only) |
| Release file (`release`) | 1 | 1 | `src/sync/release.hpp` `BLOB_FORMAT` | `SGNU`, kind, then this byte | refused, said why | manifest tags skipped |
| Release certificate (`release_cert`) | 1 | 1 | `release.hpp` `CERT_FORMAT` | first byte | refused | — |
| Release piece (`release_piece`) | 1 | 1 | `release.hpp` `PIECE_FORMAT` | first byte | refused | — |
| Package request (`release_req`) | 1 | 1 | `src/sync/updates.cpp` (`upq`) | first byte | refused | — |
| Sync protocol (`sync`) | 1 | 1 | `src/sync/session.hpp` | HELLO `"proto"`, `"fl"` | link ended, said why | HELLO keys ignored (compact: kept in the tail) |
| Compact sync (`sync_cx`) | 1 | 1 | `src/sync/compact.hpp` `cx::VERSION` | HELLO `"cx"` (offered); first byte of each PACK | not offered: plain JSON; a PACK of another version ends the link | — |
| Sync folder layout (`sync_lay`) | 1 | 1 | `src/sync/layout.hpp` `VERSION` | HELLO `"lay"` (offered) | the lower of the two is used | — |
| Chat protocol (`chat`) | 1 | 1 | `src/chat/session.hpp` `Options::proto` | HELLO `"proto"`, `"fl"` | session ended: "protocol mismatch: update both" | ignored |
| KISS link (`kiss_arq`) | 1 | 1 | `src/transport/kiss_arq.hpp` `VERSION` | `SK`, then this byte | a CONN of another version refused (reason 3, logged) | bytes after `mtu` ignored |
| TCP transport (`tcp`) | 1 | 1 | `src/transport/tcp.cpp` (preamble) | `'P'` `SGNT`, then this byte; prologue `Signum transport v1` | refused, the peer told why | unknown flag bits and trailing bytes ignored |
| Relay (`relay`) | 1 | 1 | `src/transport/relay.cpp` | none: inside a TCP channel (flag 4), ASCII verbs | an unknown verb refused, said why | — |
| Capabilities, FE1 (`caps`) | 1 | 1 | `src/peer_caps.cpp` `caps_body` | `FE` + a digit; versions inside tags (`e1 a1 o1`) | a newer digit read | tags skipped |
| Link encryption (`link_crypto`) | 1 | 1 | `src/crypto/link_crypto.hpp` | prologue `Signum encryption v1` / `verify v1`; caps `e`/`a`/`o` | no common version: link ended, said why | — |
| Payload encryption over external modems (`payload`) | 1 | 1 | `src/crypto/payload_channel.hpp` `kPayloadVersion` | marker `ESC SIGNUM-SEC/1 CR`, the `P` preamble's first byte; prologue `Signum payload v1` / `verify v1` | link ended, both ends told why | 3.0.0-pre5 |
| GQTor direct call (`gqcall`) | 2 | 1 | `src/modem/signum/p2_station_gqcall.cpp` `kGqCallVer` | `GQC`/`GQA`, then this byte; the compact call has 2 bits | a newer call frame ignored (not decoded) | trailing padding ignored |
| Sounding (`sounding`) | 3 | 1 | `src/modem/signum/sounding.hpp` `kSoundVersion3` | byte 1 of the frame | not reported (dropped) | — |
| Connectivity probe (`probe`) | 1 | 1 | `src/transport/probe.hpp` `kVersion` | byte 5 of the frame, after the 4-byte magic `A5 3C 50 52` | no ACK: the caller records a failed probe | — (a frame is fixed) |
| Web API (`ws`) | 1 | 1 | `src/web/frontend.cpp` `hello` | hello `"proto"`, `"flavor"`, `"compat"` | clients do not check it yet | clients read the keys they know |

**Not in the table:** files that never leave the station: `contacts.json` (`v` 1, not checked),
`messages.json`, `index.json`, the post office's report (`po/*.json`, written by each office for its own
users), `fills.json` and the partial-transfer metadata. Routing data travels inside node records (links, `n`).
Gateways have no format of their own: they carry `wx` and `mail` bundles. The delta encoding (ops `C`/`L`) and
the compression method names (`none`, `zlib`, `lzma`) have no version field: changing either needs a new HELLO
offer (as `cx` and `lay` are offered).

## The alpha rule (now)

While Signum is in alpha, any format can change at any time. Everyone updates.

1. A change that an older build of the same flavor **cannot read, or would read wrongly**, bumps the flavor:
   `kNetwork` in `src/util/flavors.hpp` goes from `alpha-1` to `alpha-2`. Add a line to [releases](releases.md)
   saying so. Stations of the old flavor then refuse the new one with a clear message, and the operators update.
2. A purely additive change does not bump the flavor: a new optional JSON key that older builds ignore and pass
   on, or a new tag that older builds skip. Bump the format's own `_v`/schema number if readers need to tell.
3. Keep `kBaseline` at `alpha-1` for good. It names what a station that says nothing speaks.

## After the first release (what a release must guarantee)

Once a real release is out, stations of different releases must work together. Each release then guarantees:

- **Every format is versioned.** Nothing goes on the wire without a version that a reader can check: a byte
  after a magic, a `"v"`, a HELLO offer. The rows above that say "none" get one before that format next changes.
- **Unknown keys and tags are kept and passed on.** A station relays what it does not understand byte for byte
  (node records, aliases, bundles, form definitions, channel charts and bulletins already do). Where a station
  re-serialises today (schedules; an alias body its owner reissues; mail tags, which keep their content but not
  their order), that is fixed before the format changes.
- **An accept-older window.** Each format's `oldest` stays at least one release behind `cur` (N-1): a new
  release reads what the previous one writes. A station writes the newest version that both sides read. Sync
  `cx` and `lay` already work this way, and so does the bundle format (it reads 1 and 2 and passes each on as it
  came).
- **A deprecation path.** An old version is announced as deprecated in one release (still read, never written),
  and removed from `oldest` in a later one. The refusal message then names the side to update.

The code has the hook for this, stubbed: `Policy::Window` in `flavors.hpp` makes `judge()` accept a peer of
another flavor name whose listed formats are all within `[oldest, cur]` here, and refuse with the format named
otherwise. `translate()` (turn a version this build no longer writes into one it reads) returns "not
translated". Neither is built or used yet. While `kPolicy` is `ForceUpdate`, the flavor name decides.
One limit to fix when the window is built: a record lists only formats that differ from its flavor's versions.
A station cannot know the versions of a flavor newer than its own, so a release on the window policy must
list every format it writes (`advert_json()`), at a cost of about 300 bytes per record.

## Checklist: changing a format

1. Can an older build of this flavor read the new form correctly, ignoring what it does not know?
   - **Yes (additive):** bump the format's schema number only if a reader needs to tell. Do not bump the flavor.
   - **No:** bump the format's version (its constant and its line in `src/util/flavors.hpp`), **and** bump
     `kNetwork` (alpha). After the first release: raise `cur` and keep `oldest` where it is (read the old form, see
     the deprecation path above).
2. Change the constant in the format's own code and its line in `flavors.hpp` in the same commit. The build
   fails otherwise (`src/sync/flavors_check.cpp`; formats whose constant lives in a `.cpp` or modem header,
   such as `gqcall`, `sounding`, `tcp`, `chat` and `ws`, are checked by hand).
3. Make the reader refuse a version it cannot read with `signum::flavor::check()`, which words the reason and
   names the side to update. Never drop one silently.
4. Keep unknown keys: pass received bytes on as they came, and do not re-serialise them.
5. Add a test: the new version round-trips, an older build's bytes still read (or are refused with the reason),
   unknown keys pass on (`tests/flavors_test.cpp` has the patterns).
6. Update this page's table and [releases](releases.md).

See also [Node records](nodes.md), [Routing](routing.md), [Bundles](bundles.md), [File sync](sync.md) and the web
API ([src/web/README.md](../../src/web/README.md)).
