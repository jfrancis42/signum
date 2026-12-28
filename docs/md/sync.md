# File sync

Signum has a built-in **file sync** — a folder kept identical at two stations over the radio link, the way a
cloud folder stays the same on two computers, with the HF link as the only path. It is the **Sync** tab in the
web GUI, and it is **wire-compatible with [`hf-sync`](https://github.com/jfrancis42/hf-tools)**: a Signum
station and an `hf-sync` station can keep a folder in step with each other on the air.

It is **per-peer**: one folder per station you sync with, named by that station's call sign:

```
~/signum/N0BBB/     at N0GQ: the files shared with N0BBB
~/signum/N0AAA/     at N0BBB: the same files, shared with N0AAA
```

Either side may add, change or delete files at any time. A sync calls the other station (or waits for its
call), compares the two folders, moves only what changed — in both directions — and ends.

The radio link is not the only way any more: a sync can also go over TCP (encrypted on the internet, verify mode
on an amateur IP mesh, a LAN link between your own Signums), AX.25 packet through Dire Wolf, a KISS modem or TNC, an
external VARA-protocol modem (XARA, Mercury, Data2G, ...), ardopcf or an SCS PACTOR modem. **Signum picks the
transport** from the address book and what it has measured (`--use-modem` forces one); the Sync tab shows which one
carried the sync. See [Transports](transports.md). The folder,
the protocol and resume are the same on all of them.

## Where the sync folders are

The sync root is **`~/signum`** (Windows `%USERPROFILE%\signum`): the folder you work in, easy to find and to back up,
holds one folder per station you sync with, `inbox/`, `sent/`, `maps/` and, hidden, `.hf-sync/` (Signum's own
bookkeeping). `--sync-dir DIR` puts it elsewhere. Chat, keys, schedules, the channel chart and the logs stay in the
state folder (`~/.local/state/signum`, `--state-dir`).

- **A station that kept its sync folders in `~/.local/state/signum/sync`** (every version before 3.0.0-pre5): the
  first start without `--sync-dir` that finds no `~/signum` moves the folder there (one rename, never a copy; mode
  0700), leaves `~/.local/state/signum/sync` as a link to it, and logs one `[sync]` line. If the rename fails (another
  file system), the old folder is used as it is, the reason is logged, and nothing is copied: move it by hand with
  Signum stopped. While another Signum holds the state folder nothing moves.
- **Both exist:** `~/signum` is used and the log says once that the old `sync/` is not.
- **`~/signum` exists and is something else** (not empty, and without `.hf-sync/`, `inbox/`, `sent/` or `maps/`):
  Signum does not adopt it: the sync folders stay in `STATE/sync` and the log says so and how to set `--sync-dir`.
- **A named state folder** (`--state-dir DIR`, and a [training](training.md) node) keeps its sync folders inside it,
  `DIR/sync`, so that two Signums on one machine do not share one sync root. Give each its own, or `--sync-dir`.
- The `signum-loopback` test stations keep theirs in `~/signum-loopback/MODE/A` and `/B`, not in `~/signum`, where
  a folder would look like a peer folder.

## Folder layout

The sync root has a designated, versioned layout (layout 1). Signum makes every **mandatory folder** at start-up,
again before every sync and every 10 minutes, so a folder you delete comes back; a file where a folder belongs is
left alone and reported once in the Sync tab. The Sync tab shows the same tree as a short legend.

```
~/signum/          the sync root (--sync-dir)
  N0BBB/                             SYNCED with N0BBB (one folder per neighbour)
    shared/                            ordinary two-way shared files: the place for new files
    to/<CALL>/  to/@LABEL/             the outbox: a file dropped here is routed to CALL or the label (bundles.md)
    .signum/out/                       bundles handed to N0BBB, and from N0BBB (bundles.md)
    .signum/nodes/                     node records, the network map's source (nodes.md)
    .signum/lqa/                       sounding charts (sched.md)
    .signum/schedule/                  schedules offered to N0BBB
    .signum/keys/                      TESLA key files
  inbox/                             LOCAL, never synced: what arrived for this station, by type
    messages/<SENDER>/                 text messages (msg-DATE-ID.txt)
    mail/<SENDER>/                     mail (mail-DATE-ID.eml; internet mail: the gateway is the sender)
    files/<SENDER>/                    files, under their own names (sub-folders kept)
    forms/<SENDER>/                    a readable copy of each form and report that came (forms.md)
  sent/<DEST>/                       LOCAL: the originals of files sent from to/, with the date in the name
  maps/                              LOCAL, built by Signum, read-only for you: network.json (the node records held here)
  .hf-sync/                          LOCAL: internal state (sync state and cache per neighbour, bundle store, forms, ...)
```

**The sender is a sub-folder** (`inbox/files/N0AAA/report.pdf`), not part of the file name, so a file keeps its
own name and its sub-folders, and everything from one station is in one place. `inbox/`, `sent/` and `maps/` are
never peers' folders (these names are reserved: a station cannot be called INBOX, SENT or MAPS), so they are never
synced.

**The mandatory folders are not exchanged between two Signums.** Both offer the layout in the sync greeting (HELLO
`"lay":1`, negotiated like compact mode: `hf-sync` ignores the key); when both did, the folders of the list above
are left out of the manifest and out of the plan entirely, at both ends. Each side treats them as existing, so a
deleted one is never turned into a delete at the other end; it is simply made again here. Bytes, both directions:

| Two Signums (one small file each way on the first sync) | compact, layout off | compact, layout on | no compact, layout off | no compact, layout on |
|---|---|---|---|---|
| the first sync of two fresh folders | 614 | 515 | 1081 | 932 |
| a quiet sync | 449 | 453 | 957 | 872 |
| the first sync after an upgrade (both ends make the 5 new folders) | 579 | 509 | 1069 | 928 |

The folders themselves save about 100 bytes on a first sync and 70 after an upgrade, and nothing on a quiet sync:
an agreed folder that has not changed was never named in a manifest. There the layout costs 4 bytes (the
caller's greeting carries `"lay":1`, the callee's compact greeting a flag and the version). The caller's
greeting goes before it knows whom it reaches, so its first manifest still names the folders; at the end of every
sync under the layout both ends hold them as agreed, so later manifests name them only if one changed. Without
compact, the answering station now also waits for the caller's greeting before its own (as it already did in
compact mode), so a quiet sync's caller sends no plan check and no "have" list: that, not the folders, is the 85
bytes there.

**With `hf-sync` (or an older Signum)** they go as ordinary folders, exactly as before. A Signum keeps a
mandatory folder the other side deleted (the plan's delete is acknowledged, the folder stays, the Sync tab says
so) and it goes back to the other side at the next sync. Off: `SIGNUM_SYNC_NO_LAYOUT=1` (the folders are still
made, only the negotiation is off).

**From an older Signum (migration).** At the first start the files in the old places are moved, once, and each
move is a line of `.hf-sync/layout.log` (the Sync tab gets one line with the count):

- `inbox/<SENDER>/msg-*.txt` to `inbox/messages/<SENDER>/`, `inbox/<SENDER>/mail-*.eml` to `inbox/mail/<SENDER>/`,
  everything else in `inbox/<SENDER>/` to `inbox/files/<SENDER>/` (sub-folders kept; a name already taken gets
  ` (2)`); the Messages tab's items are pointed at the new paths;
- `.hf-sync/bundles/sent/` to `sent/` (the bundles' "the original is kept at" follows).

**Your own files in a peer folder stay where they are.** Moving them into `shared/` would look like a rename or a
delete to the other station (and to `hf-sync`), so loose files at the top of `N0BBB/` keep syncing in place;
`shared/` is only where new files go. Move them yourself when both ends are ready.

## The Sync tab

- The **folders** you sync with are listed on the left (one per peer), with their file count and size.
- **Call & sync:** type a call sign and press **Call & sync**. If no link is up, Signum calls the station the
  way it calls for a chat ([Transports](transports.md#which-transport-is-used)): over the modem its map entry gives
  for now (below), else the address book's or `--use-modem`'s, else on the **radio's current frequency** with its
  own modem (a `C <callsign>`, exactly like the Chat tab), and syncs.
- **Picking a station** (typing its call and leaving the field, or clicking its folder) selects the modem and tunes
  the radio from that station's map entry (its [watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day))
  for the current UTC time, as the Chat tab does; the line under the call field says what was chosen and done, and
  **Use my own modem and frequency** sets them yourself for that station. Nothing is sent until **Call & sync**, the
  only call that uses the choice: scheduled syncs and the automatic LAN sync with that station keep the usual route.
  [Transports: picking a station](transports.md#picking-a-station-its-map-entry).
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

The sync cache lives beside the folder (`~/signum/.hf-sync/<PEER>/`) and holds content by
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

## What is sent, and what is not

One 10 MB phone photo dropped into a sync folder would keep an HF link busy for hours and everything else
waiting behind it. So every file that changed since the last sync is **checked before anything uses airtime**,
at every sync, every 10 minutes while no sync runs, and whenever the Sync tab asks. **Nothing is dropped or
ignored silently, and your file is never changed or deleted.** Each changed file gets one of four outcomes:

| Outcome | When | What happens |
|---|---|---|
| **send** | it fits the limits | it goes, in the send order below |
| **waiting** for a faster link | under the hard cap, but longer than the **airtime limit** (10 min) at the link's speed | not sent now; it goes **by itself** at a later sync when it fits (the link is faster, the limit higher); **Send anyway** sends it now |
| **held**: needs a decision | over the **hard cap** (1 MB on Signum's HF link), or a **video** (`.mp4`, `.mov`, `.mkv`, ...) | not sent until you decide |
| **ignored** by rule | it matches an ignore rule | never sent, and listed with the rule that matched |

**The speed** a file's airtime is figured at: the **link's measured speed** when a link with that station is up
and has carried something (bytes acknowledged out plus bytes in, over the seconds it had something to move: idle
turns count, so it errs on the slow side); else the speed **measured on the last links with that station** (kept
per folder); else an **assumed speed** (100 bytes/s, a setting) until a first link is measured. The airtime of a
file that compresses (text) is figured on its compressed size, as the sync sends it. The hard cap is on the
file's own size, whatever the speed, because the speed can drop part way.

**Ignore rules:** built in, `.DS_Store`, `Thumbs.db`, `desktop.ini`, `~$*` (Office lock files), `*.swp`, `*~`,
`*.crdownload` and `*.part` (partial downloads); and the folder's own **`.signumignore`**, one rule a line,
gitignore style: `*.log`, `drafts/`, `/notes.txt` (`#` comments). The rules are the sync's own patterns
(hf-sync's: matched against the whole path and against each part of it, `*` crossing `/`), so a few gitignore
features are not there: `!` (negation) and backslash escapes are refused, with the line named in the Sync
tab; a trailing `/` also matches a file of that name; a rule anchored with `/` but without another `/` in it
(`/notes.txt`) matches that name in any sub-folder too. The rules go to the other station in the sync's
greeting, so **both** stations leave those paths alone: an ignored file is neither sent nor deleted nor
overwritten, at either end. `.signumignore` is a file in the folder like any other, so it syncs too.

**What the other station sees:** a held or waiting file is simply **not offered** (the other station, Signum or
`hf-sync`, needs nothing new). A file the two stations had agreed on before and that has since grown past a limit
is offered **at the agreed version**: the other station sees no change and keeps its copy (it is never deleted or
overwritten because of a limit here). Its new version goes once it fits or you choose Send anyway. A Signum also
tells the other Signum why: the reasons ride in the sync's greeting, and the other station's Sync tab shows
"N0GQ holds back 2 files: IMG_1234.HEIC 9.8 MB held (over its size limit); ..." (`hf-sync` ignores them).

**Where you hear about it:**

- the **Sync tab**: a badge on the tab with the number of held and waiting files; for the folder chosen on the
  left, a line with the counts and the speed used (and where it came from), then a row per held or waiting file
  with the reason, the size and the estimated airtime, and the actions; under it, the files to be sent at the next
  sync **in their send order**, and the files ignored by rule with the rule;
- a **warning** when the files to send and the waiting ones add up to more airtime than the **daily budget**
  (2 h): "about 3 h 20 min of airtime queued for this station: more than the day's budget of 2 h 00 min";
- a line at the **start and the end of every sync** ("2 files not sent: IMG_1234.HEIC 9.8 MB held (over the size
  limit, about 2 h 10 min); clip.mov 3.1 MB held (video)");
- an **event** the first time a file (that version of it) is held or waiting: `--on-event` and `--mqtt` event
  `sync-held <peer> <path> <size> <held|waiting> <cap|type|airtime>`, so a notifier can tell you at once;
- the **station log**: a `{"type":"sync_held",...}` line for that event, and a `{"type":"sync_not_sent",...}` line
  at the end of a sync that left files out.

**Your decisions** (buttons on each row; the WebSocket `sync_action`):

- **Send anyway**: sends that version at the next sync, after you confirm the airtime. A new version is checked
  again. **Undo** takes it back.
- **Leave held**: keeps it held and stops the reminders for that version (the default is the same, with the
  reminders).
- **Never sync this file** / **Never sync `*.ext`**: adds `/path` or `*.ext` to the folder's `.signumignore`.
- **Radio copy…** (a held or waiting photo: JPEG, PNG, WebP, HEIC; a Signum built with `--enable-images`): a
  small copy beside it, below.
- **Priority**: the file's class (below).
- **Folder policy** (under **Limits and folder policy**): `ask` (the default: hold and tell), `strict` (hold, no
  conversion offers), `auto` (make a 640 px radio copy of every held or waiting photo by itself, before the sync,
  reported in the list; the original stays held). A folder may also carry a `.signum-sync` file with `policy = strict`; the Sync tab's
  choice wins over it. The same file may say `prune = 30d` ([Pruning old files](#pruning-old-files)).

**The limits** (**Limits and folder policy** on the Sync tab; the WebSocket `sync_limits`): airtime per file
(10 min), the hard cap (1 MB), the daily budget (120 min) and the assumed speed (100 bytes/s). They are kept per
transport in `~/signum/.hf-sync/limits.json` (today one transport, `signum`, Signum's own HF
link). A change is applied at once: every folder is checked again.

**Where the decisions live:** `.hf-sync/<PEER>/checks.json` beside the folder (this station's decisions, the
measured speed of the last links with that station); the folder itself is never written except `.signumignore`
when you choose Never sync.

### Radio copies of photos

A 10 MB phone photo is hours on HF; a 640 px copy of it is 30-60 kB, a few minutes. **Radio copy…** on a held or
waiting photo shows a preview first, nothing written: the copy's name, size in pixels, bytes and airtime at the
present speed. Choose the longest side (320, 480, 640 the default, 800, 1024 or 1280 px), JPEG or WebP (when built
with libwebp) and the quality (40, 60 the default, 75); **Make the copy** writes it.

- The copy is `NAME.radio.jpg` (or `.webp`) beside the original, and it is synced like any other file.
- **Every piece of metadata is removed**: the pixels are decoded and encoded again, so no EXIF, GPS position, camera
  serial, XMP, colour profile, comment or thumbnail reaches the copy. A phone photo carries the exact place it was
  taken; on an amateur link anyone can read it.
- The photo is turned upright (its EXIF orientation) before scaling; a transparent PNG is put on white.
- **The original is never changed or deleted.** It stays held (Leave held, so it no longer reminds); Send anyway
  still sends it later, on a faster link.
- Making it again replaces the copy made before. A file of that name that this station did not make is never
  replaced: the action says so.
- Folder policy `strict` offers no copies; `auto` makes them itself (640 px JPEG, quality 60).

Inputs: JPEG always; PNG, WebP and HEIC when `configure` found libpng, libwebp and libheif (HEIC, the iPhone's
format, also needs libheif's HEVC decoder, Debian `libheif-plugin-libde265`). **Built only with
`./configure --enable-images`** ([Installing](install.md)): the released packages are built without it, so they
show no Radio copy button. The WebSocket: `sync_action` `radio_copy` with `path`, `px`, `format`, `quality`, and
`confirm: true` to write (without it: a preview); the `action` event's `result` has `copy`, `bytes`, `w`, `h`,
`airtime`, `made`.

### Priority: what goes first

The send order is the sending station's own choice, so nothing on the air changes and `hf-sync` needs nothing:
the files go **by class, then smallest first** (before, smallest first over everything). The classes:

| Class | What | Set by |
|---|---|---|
| 0 | emergency | you |
| 1 | network control: everything under `.signum/` in a folder | the software |
| 2 | propagation data | the software |
| 3 | priority | you |
| 4 | routine (the default) | you |
| 5 | bulk | you |
| 6 | background | the software |

A folder may carry a **`.signum-priority`** file: `class = 3` for the whole folder, and `PATTERN = N` lines by
pattern (the same patterns as `.signumignore`; the last matching line wins), for example `reports/* = 3`,
`*.zip = 5`. One file can be marked in the Sync tab (its row's class menu). A person may set 0, 3, 4 or 5.
Only the order is applied today: a sync that has started is not interrupted by a more urgent file.

The same lines say **when a file sent as a bundle expires** (a file dropped in `to/`, or in a `.signum-dest`
folder): `expire=` (a duration, a UTC date/time, or `never`) and `renew=` (replaced every N), after the class or
instead of it, `to/@ALL-CLUB/bulletin-* = 5 renew=7d`, `to/HQ-1/sitrep-* = 0 expire=6h`, `to/N0CCC/archive/* =
expire=never`; a line `expire = 10d` (or `class = 4 expire=10d`) for the rest of the folder. A plain synced file never
expires ([below](#pruning-old-files) for its counterpart). The values and what happens: [Bundles:
Expiry](bundles.md#expiry).

### Pruning old files

A bundle expires; a plain shared folder keeps everything until someone deletes it. For a folder that only ever
gains files (daily reports, weather charts, logs), **`prune = 30d`** in its `.signum-sync` (a duration: `12h`,
`30d`, `8w`; at least 1 h; `never` or no line: no pruning) deletes every file in it **older than that**, by the time
it was last changed:

- at this station, every 10 minutes and before each sync with that peer; the other station has the same
  `.signum-sync` (it is synced) and prunes its copy too, and the next sync carries each deletion the usual way, so
  the file goes **at both ends** (an `hf-sync` station, which does not prune, loses it by that deletion). A file's
  time travels with it, so both stations agree how old it is.
- **never silently**: each deletion is a line in the folder's **`.signum-prune.signum-status`** (local, never synced;
  the last 500 kept: when, what, its time) and an `info` event in the Sync tab's log.
- never pruned: the folder's own files (any name or folder starting with `.`: `.signum/`, `.signum-sync`,
  `.signum-priority`, `.signum-dest`, `.signumignore`), the outbox `to/` and every `.signum-dest` folder (their files
  are bundles, with an [expiry](bundles.md#expiry) of their own), status files, ignored files, and
  directories (an emptied one stays).

A file copied in with an old time of its own (`cp -p`, an unpacked archive) is pruned at the next look: give it the
present time (`touch`) to keep it.

## Beyond the stations you sync with: bundles

A folder can also carry files and messages **through** a station to one you do not sync with: drop a file in
`to/<CALL>/` in any folder, give a folder a `.signum-dest` file, or send a message from the Sync tab's
**Messages and outbox**. They travel as bundles, station to station, with custody, a receipt back, expiry and
chunking: [Bundles](bundles.md). For sync itself this adds three things: files under `to/` are never synced as
plain files (the rule `to/*`), status files `*.signum-status` stay at this station (both listed under Ignored,
rule source "bundles"), and the bundle files in `.signum/out/` go by the class in their names (`0-...` first),
not all as class 1. Arrivals land in `inbox/<type>/<SOURCE>/` under the sync root, which is not a peer's folder ([Folder layout](#folder-layout)).

## Windows file names

The names in a sync are the same everywhere: a station sees a file by its real name, whatever system holds it. Windows
cannot hold every name a Linux file system can, so **`signum-comms` for Windows translates names at the disk, and only
there** ([Installing: Windows](install.md#windows-signum-comms-only)). Nothing about it is stored in the sync folder or
sent to a peer; it is a rule applied when a file is written or the folder is read, and it is reversible:

| Real name | On the Windows disk |
|---|---|
| a character from `<` `>` `:` `"` `/` `\` `|` `?` `*`, or a control character | `%XX`, its byte in hex: `a:b?.txt` is `a%3Ab%3F.txt` |
| `%` | always `%25`: `100%.txt` is `100%25.txt`, so a real `a%3Ab.txt` can never be read as `a:b.txt` |
| `CON`, `PRN`, `AUX`, `NUL`, `COM1`-`COM9`, `LPT1`-`LPT9`, with any extension (`con.txt`) | the first letter as `%XX` (`%43ON.txt`) |
| a name ending in a dot or a space | that last character as `%XX` |

A name already on the Windows disk that is not what this rule would write (a Windows-made `100%.txt`) is taken as it
stands. A name that looks like an escape of another (a Windows-made `a%3Ab.txt`) is read as the decoded name: the one
case where the rule is not a perfect round trip, and a rare one.

**Two names that differ only in case** (`Readme.txt` and `readme.TXT`) are one name to Windows. The first to arrive keeps
its name; the second is kept as `Readme (2).txt` (then `(3)`...), and a small map from that disk name to the real name
is kept in the **state** folder (`.hf-sync/winnames/` beside the sync folder; never synced, never in the settings), so
peers still see `Readme.txt`. The map is keyed by the disk path, not by the content hash: a content hash stops
matching as soon as the file is edited. **Every collision is reported**: a line in the sync log and an `info` event
for the GUI's sync status, naming both names; nothing is ever dropped without saying so.

**Long paths** (over 260 characters) work: the program uses the `\\?\` form of every path. **A file another program
has open** cannot be replaced or deleted on Windows; the sync says so (`... is open in another program ...`),
leaves it, tries again at the next sync, and the sync does not fail because of it.

## Interop with hf-sync

The on-air protocol is `hf-sync`'s (same framing, three-way merge, delta, compression, resume and session),
verified against the real program: a Signum station and an `hf-sync` station sync a folder either way, in
either role: new files, edits at both ends sent as differences, and a transfer dropped part way, the file moved,
then resumed (each side resumes the other's); the deltas the two make are byte-identical. The two keep
the **same per-peer layout** (so a Signum `~/signum` and an `hf-sync` `~/hf-sync` tree can
even be the same directory).

The checks above add nothing to the protocol `hf-sync` has to know: held files are left out of the file list,
ignore rules travel in the greeting's ignore list `hf-sync` already honours, and the reasons ride in an extra
greeting field that `hf-sync` ignores.

The greeting also carries Signum's **network flavor** (`"fl":"alpha-1"`, since 3.0.0-pre5). A Signum of
another flavor ends the sync and says why ("network flavor: N0XYZ runs alpha-2, this station alpha-1: update
this station"). A greeting without it (`hf-sync`, an older Signum) is judged by the protocol number alone, so
hf-sync is never refused for it. [Compatibility](compatibility.md) has every format's version and the rules for
changing one.

### Compact mode (Signum to Signum)

Between two Signums the same protocol goes in a compact binary form, about **half the bytes** of a sync with
nothing to send, and a half to a third of what each small file costs on top of that. Nothing changes with `hf-sync` or an older Signum: they
get exactly today's frames.

| Both directions, bytes | hf-sync protocol | compact |
|---|---|---|
| a sync with nothing to send | 957 | 450 |
| one 39-byte file | 1268 | 599 |
| ten 39-byte files | 3958 | 1434 |
| first sync of 20 small files | 6388 | 1804 |
| a one-line edit of a 6 kB file (a delta) | 1281 | 609 |
| one 35-byte form report end to end (bundle out, receipt back, deletions; 3 syncs) | 3880 | 1900 |

The link's own compression changes these little (GQTor's text stream, or a P2/P3 link's plaintext
compression): most control frames are already deflated one by one, or too short to shrink, so the link took at
most 13 % off the old protocol (ten small files) and added a few bytes to a quiet sync; it takes a similar share
off the compact form. On a plain P2/P3 link (PACTOR Huffman, a byte >= 0x80 costs about two) the compact form
saves the same half (1601 -> 785 bytes for a quiet sync).

**Negotiation.** A Signum adds `"cx":1` to its greeting (HELLO); `hf-sync` reads every greeting field with a
default and ignores ones it does not know. The answering station waits for the caller's greeting before it sends
its own (it is started by that greeting anyway); when the caller offered `cx`, its whole side is compact. The
caller cannot know whom it reaches, so its greeting and file list are always today's JSON; from the answer on,
both sides are compact. Off: `SIGNUM_SYNC_NO_COMPACT=1` (today's protocol with everyone). If the caller's
greeting never arrives, the answering station greets anyway after 90 s, in JSON.

**What goes away.** Fields the receiver never reads (`app`, `role`, `methods`, the answering side's date) or
already has from the plan (a transfer's path, hash, size and time); hashes as 16 raw bytes instead of 32 hex
characters in quotes; numbers as varints; paths in a list sharing the previous path's prefix; the plan check
cut to its first 64 bits; and several messages in one frame (one 15-byte frame header instead of one each).
The opening padding stays: 12 carriage returns before the first frame that absorb lost leading bytes and a
connect text on modems that have them (VARA), 12 bytes not worth a stalled sync.

**Frame layout.** Everything after negotiation travels in frames of the new type 15, `PACK` (same marker,
header and CRCs as every sync frame, one sequence number, so a gap is asked for again as always):

    PACK payload   VERSION(1) = 1, then messages: TYPE(1) LEN(varint) BODY
    TYPE           bits 0-6 the frame type it stands for; bit 7 set: BODY is the JSON payload as in a frame
                   of its own (a message the compact layout cannot carry; nothing is lost to the compact form)

Primitives: `u` LEB128 varint; `s` = `u` length + bytes; `H` = one byte L (0 null, 1..127 text of L bytes,
`0x80|n` n raw bytes standing for a 2n-character lowercase hex string); `P` = a path as `u` bytes shared with
the previous one + `s` the rest; `M` = an mtime, `u` (ms << 1) when it is a whole number of ms, else `u` 1 and
the 8-byte double.

| Message | Body |
|---|---|
| HELLO | flags (fresh, dry_run, delta, ignore list = the receiver's own, tail follows, layout follows), `s` call, `u` session, `u` max_size, [`u` n × `s` ignore], `u` n × partial (`H` file, `H` payload, `u` have), [`u` the layout version: only to a station that offered `lay`], [`s` tail: the other fields as JSON, e.g. held files] |
| MANIFEST | flags (full, gone follows, base follows), `H` digest, `u` n × file (`P`, `H` hash, `u` size, `M`), [`u` n × `P` gone], [`u` n × base (`P`, `H` hash or null, `u` session)] |
| NEEDFULL | `H` digest |
| PLANCHK | `H` the digest's first 16 hex characters, `u` ops |
| FILE | `u` op, flags (method none/zlib/lzma/named, payload hash = file hash, base follows), [`s` method], `u` payload, [`H` payload hash], `u` start, [`H` base] |
| DATA | `u` op, `u` offset, the bytes |
| FEND, ACK | `u` op |
| NAK | `u` op, retry (1), `s` why |
| SKIP | `u` op, `s` why |
| BYE | `u` sent, `u` received |
| HAVE | `u` n, then the op indices as differences |

RESEND and ERROR stay JSON frames of their own. A PACK of another version is refused with ERROR, so a later
version is a new number offered in `cx`, never a silent change. Code: `src/sync/compact.hpp`.

## Options

| Option | Effect |
|---|---|
| `--sync-dir DIR` | where the per-peer folders live (default `~/signum`) |
| `--sync-listen [on\|off]` | accept incoming syncs (default on; the Sync tab toggles it too) |
| `--address-book`, `--tcp-listen`, `--agw`, ... | the other transports: [Transports](transports.md) |

Sync is part of the web GUI, so it needs the WebSocket front end (on by default; `--no-ws` turns it, and the
whole front end, off).
