# Node records and labels

Every Signum station that syncs publishes a **node record**. This is one small signed file that says who the
station is and what it offers:

- its call and node key;
- its position, at the precision its soundings carry;
- the labels it holds (`@HQ`, `@internet`, ...);
- the stations it links with, and how fast;
- its services and a rough figure for free storage.

Records travel through the mesh the way [sync](sync.md) carries any file. Each station keeps the newest record
from every other station. Together they are the network map. [Bundles](bundles.md) use that map to deliver to an
`@label`, or to a station two or more hops away with no static route set.

Nothing here changes the sync protocol. Records are plain files under `.signum/nodes/` in the per-peer folder,
so an hf-sync peer carries them like any other file, unread.

## What a record holds

| Field | |
|---|---|
| call | the station |
| key | its **node key**: Ed25519, made on first start in `~/.local/state/signum/keys/node.key` (mode 0600). It is a key of its own, because the station's encryption key (X25519) cannot sign and the sounding keys (TESLA) are hash chains |
| sequence, issued, valid until | the sequence starts at the issue time, so a rebuilt station still counts up; valid 7 days |
| position | what the soundings carry ([position.md](position.md): `none`, a locator, or lat/lon to the precision set) |
| labels | each label is anycast or group, and may carry a grant (see below) |
| links | each station this one has had a contact with, per transport (Signum on HF, AX.25, rf-ip, the internet, ...): channel, the measured speed, the UTC hours contacts happened or it was heard in (the contact history and the channel chart), the day of the last contact (`ls`) and the link's reliability in percent (`q`). Only proved links: a peer folder or an address book entry alone is not listed. What the [router](routing.md) builds its map from |
| reach (`r`) | how it is reached over the internet ([transports.md](transports.md#getting-through-nat-direct-addresses-and-relays)): `tk` its transport key (X25519, base64: what a relay checks its clients against), `a` the addresses it can be called at directly (at most 8), `ro` the address of the relay it offers (it then also holds `@RELAY`), `via` the relays it is registered with (at most 4). A part that does not check is left out, never the whole record |
| services, storage | what it offers (free text, for example `relay`, `internet`, `winlink`; a [gateway](gateways.md) adds `spacewx` and `mail`, with the labels `@SPACEWX` and `@INTERNET`, while its option is on), and free disk space to the nearest power of ten |

The format is `SGNR`, format 1. It has three parts:

1. an envelope, as JSON: call, sequence, issued, expires, and the body's hash;
2. the body, as JSON;
3. an Ed25519 signature over the envelope.

Every field is 8-bit clean. Unknown JSON keys are kept and passed on unchanged, so a newer station's record
survives an older one. A whole record is about 400 bytes.

**A renewal is only the envelope** (about 175 bytes): a new sequence number and expiry over the same body hash.
A station reissues its record:

- when something in it changes (labels, links, position, services; a link only when it changes noticeably:
  another hour or speed, reliability by a quarter, the last contact by three days);
- every day otherwise;
- at most once in 10 minutes, unless the change is a key event.

## How records move: summary first

There are two kinds of file in each per-peer folder:

- `.signum/nodes/<ME>.sum` is a **summary**: one line per record held, giving the origin, the sequence and a
  short hash, plus a line for each revocation.
- `.signum/nodes/<ME>/<CALL>.rec` (a whole record), `.ren` (a renewal) or `.rev` (a revocation) are the records
  themselves.

Before each sync, a station compares the peer's summary with what it holds. It writes only the records the peer
lacks or holds an older copy of. It never writes one the peer itself sent. Once the peer's summary shows it has
them, the station deletes those files.

A quiet pair of stations therefore trades two small summaries, which sync sends as deltas. After a renewal they
trade one envelope each.

A peer that writes no summary (hf-sync, an older Signum) gets every record once. After that it gets only this
station's own record.

When a record arrives, the station acts on it before the bundle pass:

- **Newer** (a higher sequence) replaces the copy held. An event `new`, `changed` or `renewed` follows.
- **Older or equal** is ignored.
- **Unsigned, a bad signature, or a body that does not match its hash** is refused. The record is kept in
  `.hf-sync/nodes/bad/` and an event `refused` says why. A refused record is never dropped silently.
- **Issued more than 10 minutes in the future, or valid for more than 400 days**, is refused.
- **A second newer record from the same origin within 5 minutes** waits for a later pass. This is the rate
  limit: one bad station cannot flood the mesh.

**Expiry.** A record past its valid-until date is dropped from routing and labels, and listed as `expired`
(greyed on the map). An event `expired` follows. It is not passed on. After 7 more days it is removed (event
`removed`).

A [training node](training.md)'s record carries `"net"` (its training network) in the envelope and in the body,
both signed; a station takes in only records of its own network (a real station: those without `net`), and moves
any other to `bad/` with an event saying why. A real record's bytes are unchanged.

## Trust: keys are pinned

- **First use.** The first record seen from a call is trusted on first use, and its key is pinned
  (`.hf-sync/nodes/pins.json`).
- **A different key without the old key's signature** is refused. Signum raises a `key_changed` event, shows a
  warning in the Soundings tab, and lists the record under `refused`. The old record stays in use.
  - A person can accept the new key with `node_trust` (the **Accept this key** button).
  - A record that claims this station's own call under another key is always refused.
- **Rotation** (`node_key`, `action: rotate`): the new record carries the old key and the old key's signature
  over the new one. Every station takes it at once.
  - The node key also signs the station's [bundles](bundles.md#signatures). While its records carry the rotation
    statement (their validity, 7 days by default), the station goes on signing bundles with the **old** key
    (kept as `node.key.old`), so no bundle overtakes the record announcing the new key; then it uses the new one.
  - A station that took the rotation keeps the old key in `pins.json` (`rotated`: key and when) and accepts
    bundles signed with it for `key_grace_days` (30 by default), then refuses them. Keep `key_grace_days` at
    least as long as records are valid.
- **Revocation** (`action: revoke`): the station signs a revocation record with the old key. It is a separate
  file that floods on its own for a year. A new key is made at the same time.
  - Stations that receive the revocation stop trusting the old key: anything signed by it is refused from then
    on, bundles included (no grace period for a revoked key). Until a person accepts the new key, the station's
    bundles are "unknown key" there: delivered marked, and mail for a gateway waits.
  - The new key is treated as a key change. Each station's operator accepts it by hand, because whoever stole
    the old key could also sign a "revocation".
  - The revoked key is kept as `node.key.revoked` beside the new one.

## Labels

A label names a role rather than a station. It is either anycast or group:

- **Anycast** (`@HQ`): any one station that holds it. A bundle goes to the best holder.
- **Group** (`@ALL-NM`): every station that holds it. The source sends a copy to each member. Each member takes
  a message only once, even if two copies reach it. A station that joins the group before the bundle expires
  also gets a copy. The source shows `@ALL-NM: 3 member(s): 2 delivered, 1 on the way`.

A station sets its own labels in the Soundings tab (**Nodes**, `HQ, ALL-NM (group)`) or with `node_labels_set`.
It holds them and delivers bundles addressed to them.

**Controlled labels.** By default anyone may claim any label. A station can make a label **controlled** with
`node_controlled`, naming its **authorities**. An authority is a call (that station's pinned key counts) or a
base64 public key. A claim to a controlled label then counts only if it carries a **grant**:

- An authority makes a grant with `node_grant` (label, holder's call or key, days).
- The holder adds it with `node_labels_set` (`grants`) or `node_grant_add`.

Control is each station's own setting. Two stations may disagree about who holds `@HQ`.

**Choosing an anycast holder**: the [router](routing.md#the-next-hop) takes the holder with the earliest expected
delivery over the map, not the nearest by hops (a static route for the label still wins). `Bundles::anycast_fn`
stays as one replaceable function: set, it decides instead. With no holder reachable: the label's own static
route, `*`, or hold until the map changes.

A bundle for a call sign with no route works the same way: it goes through a peer that the destination's record
lists as a neighbour.

## Settings and API

`.hf-sync/nodes/config.json` under the sync root:

```json
{"valid_days": 7, "renew_hours": 24, "min_interval_s": 600, "grace_days": 7, "key_grace_days": 30, "share_position": true,
 "services": ["relay"], "controlled": {"HQ": ["N0GQ"]}, "grants": ["..."]}
```

`grace_days`: how long an expired record is still listed. `key_grace_days`: how long a rotated-away key still
verifies bundles.

The labels themselves live with the bundles (`.hf-sync/bundles/config.json`, `labels` and `groups`).
`share_position: false` keeps the position out of the record even when soundings carry one.

| WebSocket request | Fields | |
|---|---|---|
| `node_list` | | a `sync` event `nodes`: `me`, `key`, `config`, `nodes`, `refused`, `revocations`, `labels`. Each node has `call`, `state` (valid, expired, revoked), `seq`, `issued`, `expires`, `from`, `age`, `key`, `trust` (own, tofu, rotated, manual), `pos`, `labels`, `links` (each with `peer`, `transport`, `bps`, `hours`, `last`, `q`, `rf`), `services`, `store` and `bytes`. Each label lists its `holders` and whether it is a `group` |
| `node_labels_set` | `labels`, `groups` (lists), optionally `services`, `grants` | the labels this station holds; the record is reissued at once |
| `node_trust` | `call` | accept a refused (changed) key by hand |
| `node_grant` | `label`, `call` or `key`, `days`, `group` | as an authority: make a grant (answered with `grant`) |
| `node_grant_add` | `grant` | add a grant for a label this station holds |
| `node_services` | `services` | |
| `node_controlled` | `label`, `authorities` (empty: uncontrolled) | |
| `node_key` | `action` (`rotate`, `revoke`), `why`, `confirm: true` | |

Each request is answered with `node_result` (`ok`, `error`) and then `nodes`.

**Events** go to the `sync` stream as `node` (`event`, `call`, `detail`). Every one except `issued` and
`renewed` also goes to `--on-event` / `--mqtt` as `node <event> <call> <detail>` and to the station log. The
events are `new`, `changed`, `expired`, `removed`, `refused`, `key_changed`, `rotated`, `revoked` and `trusted`.

**In the GUI**, the Soundings tab shows:

- on the map, stations known only from their record, as purple squares (grey when expired) with their labels;
- a **Nodes** table: call, labels, last update, valid until, links, trust and key fingerprint;
- a warning line, with an **Accept this key** button, for each refused key change.

## Not yet

- **Group copies** are made only at the source. A relay passes each copy on like any bundle.
- **Speed by hour** is not in the record. A link carries the heard-hours mask from the channel chart and one
  measured speed.
- **First contact** with a Signum peer sends every record once, before its summary is known.
- **Regions** and summaries of summaries (for a large mesh) are not built.
