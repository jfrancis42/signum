# File sync

Signum has a built-in **file sync** — a folder kept identical at two stations over the radio link, the way a
cloud folder stays the same on two computers, with the HF link as the only path. It is the **Sync** tab in the
web GUI, and it is **wire-compatible with [`hf-sync`](https://github.com/jfrancis42/hf-tools)**: a Signum
station and an `hf-sync` station can keep a folder in step with each other on the air.

It is **per-peer**: one folder per station you sync with, named by that station's call sign:

```
~/.local/state/signum/sync/N0BBB/     at N0GQ: the files shared with N0BBB
~/.local/state/signum/sync/N0AAA/     at N0BBB: the same files, shared with N0AAA
```

Either side may add, change or delete files at any time. A sync calls the other station (or waits for its
call), compares the two folders, moves only what changed — in both directions — and ends.

The radio link is not the only way any more: a sync can also go over TCP (encrypted on the internet, verify mode
on an amateur IP mesh) or AX.25 packet through Dire Wolf. **Signum picks the transport** from the address book and
what it has measured; the Sync tab shows which one carried the sync. See [Transports](transports.md). The folder,
the protocol and resume are the same on all of them.

## The Sync tab

- The **folders** you sync with are listed on the left (one per peer), with their file count and size.
- **Call & sync:** type a call sign and press **Call & sync**. If no link is up, Signum connects on the
  **radio's current frequency** (a `C <callsign>`, exactly like the Chat tab) and syncs. (Calling on a
  frequency designated per station, and a time-of-day schedule the two radios step through together, are
  planned.)
- **On a link that is already up** (a chat with that station, say), **Call & sync** syncs over it: no new call,
  no hang-up first. When the sync ends, the link stays up for the chat. A link with a different station is
  refused (end it first).
- **Listen for sync calls** (ticked by default) lets Signum answer an incoming sync. It answers when the other
  station's sync greeting arrives, not when a link comes up, so it also answers a sync started on a link that is
  already up, and a link that carries a chat or a Pat session gets no sync.
- **Stop** ends the current sync (a dropped sync is safe: no file is half-written).
- While a sync runs, two **progress bars**, **sending** and **receiving** (each shown when this station has
  something to move that way, each against its own total), the **bytes moved and the rate**, an **ETA**, and the
  counts of files sent / received / found locally are shown live. Both bars move on every ARQ cycle: sending
  counts what the link has acknowledged (not what was handed to it), receiving counts what has arrived, part of a
  frame included. They stand still only while the two stations exchange their file lists, before any data moves.
- Below that is a **live list of every file** in the sync, one row each: a direction arrow (↑ send, ↓ receive;
  also delete, new folder, rename), the file name, its size, a **status** (queued → transferring → done, or
  *local* when a copy was already here, *skipped*, *failed*), and a per-file **ETA** projected from the current
  rate. The file being moved is highlighted, so you can watch the sync progress file by file rather than only
  reading a summary at the end.

## How it works, and what it is built for

- **Three-way compare.** Against the last agreed state, edits, new files and deletions go over; a file changed
  at **both** stations since the last sync is never lost — both versions are kept (`name (conflicted copy from
  CALL date).ext`); an edit beats a deletion.
- **Do not send what the other side already has.** The stations first exchange a short list of what changed.
  A file whose content the other station already holds — moved, renamed, reverted, restored — is taken from
  its folder or its **sync cache** by hash, with **no transfer**. An edited file goes as the **difference**
  from the version the other side has (only the changed bytes: a few-byte edit to a 300 KB file moves about
  1.5 KB). That needs the version both stations last agreed on, which each keeps in its sync cache at the end
  of every sync. The rest is **compressed** (zlib or LZMA, whichever is smaller) when that helps.
- **Content, not timestamps.** A file counts as changed only when its content changed; touching a file sends
  nothing. Sub-folders at any depth, empty ones included.
- **Exact files.** Every file is checked end to end by its SHA-256 hash before it replaces anything, and
  written atomically (the reader sees the old file or the new one, never half of it).
- **Links that drop, and resume.** A file is either untouched or completely replaced. What has arrived of a
  file in transfer is kept on disk (`partial/` in the state folder) as it comes; the next sync tells the other
  station how much it holds and the transfer **continues from there** instead of starting again. It is matched
  by content, not by name, so a file moved or renamed in between still resumes. The whole file is checked by
  its hash at the end as always; a partial that does not match costs a resend, never a bad file. Partials
  older than 30 days are thrown away.

The sync cache lives beside the folder (`~/.local/state/signum/sync/.hf-sync/<PEER>/`) and holds content by
hash, so a move, rename, revert or restore never crosses the link again, and an edit goes as a difference. It
is a copy-on-write clone where the file system can (btrfs, XFS: no extra disk space until the file changes),
else a copy; it is limited to 1 GB and 30 days.

**The file work runs off the audio loop.** Scanning and hashing the folder, reading, compressing and
delta-coding what goes out, and writing (with `fsync`) what comes in, the sync state and the cache all run on
a worker thread of the sync's own, at normal priority. The station's audio loop only hands it the received
bytes and takes back the bytes to send and the GUI's events, through queues it never waits on, so a big file
or a slow disk cannot stall the capture (a stall feeds the receiver silence and loses the burst on the air).
The Sync tab's folder list is scanned there too.

**Sync owns the link while it runs.** Do not run it at the same time as Pat (or the Chat tab) on the same
link. It sets automatic changeover (PDuplex 1) while it runs and puts the setting back after. **No
protection:** files and names go over the air as the modem carries them, not encrypted, authenticated only by
the call sign.

## Interop with hf-sync

The on-air protocol is `hf-sync`'s (same framing, three-way merge, delta, compression, resume and session),
verified against the real program: a Signum station and an `hf-sync` station sync a folder either way, in
either role: new files, edits at both ends sent as differences, and a transfer dropped part way, the file moved,
then resumed (each side resumes the other's); the deltas the two make are byte-identical. The two keep
the **same per-peer layout** (so a Signum `~/.local/state/signum/sync` and an `hf-sync` `~/hf-sync` tree can
even be the same directory).

## Options

| Option | Effect |
|---|---|
| `--sync-dir DIR` | where the per-peer folders live (default `$XDG_STATE_HOME/signum/sync`, else `~/.local/state/signum/sync`) |
| `--sync-listen [on\|off]` | accept incoming syncs (default on; the Sync tab toggles it too) |
| `--address-book`, `--tcp-listen`, `--agw`, ... | the other transports: [Transports](transports.md) |

Sync is part of the web GUI, so it needs the WebSocket front end (on by default; `--no-ws` turns it, and the
whole front end, off).
