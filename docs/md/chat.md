# Chat

Signum has a built-in **keyboard-to-keyboard chat** — short text messages between two stations over a radio
link, the way phone texts work. The link is whichever way the station picks to reach the other one, exactly as for
a sync ([Transports](transports.md#which-transport-is-used)): Signum's own HF modem, or an external modem
(VARA-protocol modems such as XARA, ardopcf, a KISS modem, Dire Wolf's AGW port, an SCS PACTOR modem) or TCP. It is the **Chat** tab in the web GUI, and
it is **wire-compatible with [`hf-chat`](https://github.com/jfrancis42/hf-tools)**: a Signum chat user and an
`hf-chat` user can talk to each other on the air.

**Chat is for two stations linked directly to each other.** Both ends are on the same link at the same time: one
radio link, one external-modem link or one TCP link between them. It does **not** go across the network's
store-and-forward paths: a chat cannot hop through a third station, wait in a backbone node, or be routed over
the map the way messages and mail are ([Bundles and messages](bundles.md), [Routing](routing.md)). To reach a
station you have no direct link with, send a message instead; it is routed hop by hop and a receipt comes back.
Chat across store-and-forward links may be considered in a future release; it does not work today.

It is one-to-one: a conversation is with one other station, named by its call sign, kept on disk per station
and reloaded — stop, come back next week, read and continue it. A message you type while no link is up waits
in the queue and goes at the next connect; you never have to be linked to write.

## The Chat tab

- **Conversations** are listed on the left, newest first, with the last message and an unread count. Click one
  to read it.
- **Call a station:** type its call sign — **or click a conversation in the list** — and press **Call**. If no
  link is up, Signum calls it the way a sync would: when the address book names another transport for that
  station (or `--use-modem` forces one, [Forcing a modem](transports.md#forcing-a-modem---use-modem)), the call goes
  over that modem; otherwise Signum connects on the **radio's current frequency** with its own modem (a
  `C <callsign>`), as it always did. Once the link is up, the two stations exchange whatever each has queued. The
  status line says which way the chat went: "linked with N0XYZ via 2300 Hz (N0XYZ via 127.0.0.1:8300)" (a VARA
  HF modem), "via Signum's own modem (P3)"; after the chat, "last chat via ...".
- **Picking a station selects its modem and frequency.** When you type a call (and leave the field) or click a
  conversation, Signum looks up that station's map entry (its [watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day))
  for the current UTC time, chooses the modem it listens on now and tunes the radio to its frequency (rig control
  only: nothing is sent until you press **Call**). The line under the call field says what was chosen and done: "TESTB
  listens now on VARA FM, 145050 kHz (map entry, 14:00-22:00 UTC): radio tuned", or why the radio was not tuned, or
  that the map entry lists nothing for now (then the call goes as above). **Use my own modem and frequency** next to it
  picks the modem and the kHz (and a mode) yourself, to chat on a frequency and modem the map entry does not list; it
  holds for that station until you untick it. [Transports: picking a station](transports.md#picking-a-station-its-map-entry)
  has the rules (`--use-modem` wins over the map entry, your own choice over both; the map entry's modem falls back to
  the usual route when it is not set up or does not connect, your own choice does not; a link already up is never
  retuned). Only **Call** uses the choice: Link Control's Connect and everything automatic keep the usual route.
- **On a link that is already up** (a sync with that station, say, on any transport), **Call** starts the chat
  over it: no new call, no hang-up first. A link with a different station is refused (end it first).
- **Listen for calls** (ticked by default) lets Signum answer an incoming chat and chat with it. It answers
  when the other station's chat greeting arrives, not when a link comes up, so it also answers a chat started on
  a link that is already up, and a link that carries a sync or a Pat session gets no chat. It answers on every
  transport the station has (an external modem's incoming link too), whatever `--use-modem` says.
- **Type a message** in the box and press **Enter** (or **Send**). It is stored at once and sent on the link;
  if no link is up it waits in the queue.
- **Emoji:** the **smiley** button next to **Send** opens an emoji picker like a phone keyboard's (see [Emoji](#emoji)).
- **Hang up** ends the chat gracefully (the acknowledgements are awaited, then the link is dropped).

Each message of yours shows what became of it:

| Status | Meaning |
|---|---|
| **queued** | written, waiting for a link |
| **sent** | handed to the modem on a link |
| **delivered** | the other station stored it and acknowledged it |
| **failed** | it went out on several links and was never acknowledged |

A message from the other station is shown as it arrives.

### Emoji

The **smiley** button next to **Send** opens a panel over the message box, laid out like the emoji keyboard of a phone:

- **Categories** along the top (recently used, smileys, people, animals, food, travel, activities, objects, symbols,
  flags): click one to jump there; the one in view is underlined. All 1,898 emoji of Unicode emoji 15.1.
- **Search:** type in the box at the top. A word matches the emoji's name or any of its keywords ("happy", "lol",
  "+1", "usa"); several words must all match; names that start with what you typed come first. **Enter** inserts the
  first result, the **arrow keys** move through the results.
- **Click an emoji** to put it in the message where the cursor is. The panel stays open for the next one; **Escape**
  or a click anywhere else closes it.
- **Skin tone:** the six dots at the bottom right choose one skin tone for every emoji that takes one (people, hands),
  as Android's keyboard does; the choice and the recently used list are kept in the browser.
- **Nothing from the internet:** the table (`www/emoji-data.js`, about 105 kB, made by `tools/emoji-data.py` from
  Unicode's emoji list and CLDR's English keywords) is loaded the first time the panel opens.
- **An emoji font is needed** on the computer whose browser shows the GUI: Signum ships none. Windows, macOS, iPhone,
  iPad and Android have one built in; on Linux a minimal install may not, and every emoji then shows as an empty box
  (the messages are still sent and received intact). Install one, then restart the browser:
  `sudo apt install fonts-noto-color-emoji` (Debian, Ubuntu, Raspberry Pi OS, Mint),
  `sudo dnf install google-noto-color-emoji-fonts` (Fedora), `sudo pacman -S noto-fonts-emoji` (Arch);
  more in [Install: an emoji font](install.md#an-emoji-font-for-the-gui).
- **On the air an emoji is 4 bytes or more** (UTF-8; a flag 8, a family of three 18), against 1 for a letter: worth
  remembering on a slow link. Signum carries them unchanged; the other station sees them if its browser has an emoji
  font. A terminal or another chat program shows whatever its font makes of them.

## How it works

Chat rides the station's ordinary ARQ link: Signum's own P1/P2/P3 (or GQTor) link, or the reliable byte stream of
another transport (an external modem's ARQ link, Signum's own ARQ over a KISS modem, AX.25 connected mode, TCP),
the same link a sync uses ([Transports](transports.md)). Each message is framed with its own id, numbered, and
**acknowledged** — "delivered" means the other program stored it and said so, not merely that the modem
carried the bytes. A message lost when a link drops stays queued and goes again at the next link; after a few
tries without an acknowledgement it is marked failed. While a chat is up Signum turns on **automatic
changeover** (as the VARA and ARDOP host interfaces do) so the link turns around for the other side's messages
and acknowledgements, and puts the setting back when the chat ends (on another transport the modem turns the link
around by itself: nothing is changed).

Histories are kept per call sign under `$XDG_STATE_HOME/signum/chat` (else `~/.local/state/signum/chat`), one
`chat.jsonl` per peer — the **same format `hf-chat` uses**, so the two programs can share a history directory.
Each record is written and `fsync`'d by a writer thread of its own, in order, so the disk never holds up the
station's audio loop (the history the GUI shows already includes records still on their way to the disk).

**Chat and sync can share a link;** a host program cannot. A chat and a sync with the same station run on one
link side by side (each started on the link the other has up), and the link ends when the last of the two
ends. Do not chat while Pat (or another host program) drives the same link. Chat stays out of the way until
you call someone or a chat greeting arrives, so a Pat session or a manual terminal QSO is untouched by it.

**No protection.** Messages go over the air as the modem carries them: not encrypted and not authenticated
beyond the call sign.

## Interop with hf-chat

The on-air protocol is `hf-chat`'s, so either program can call or answer the other. On the `hf-chat` side,
point it at Signum as its modem — for example an ARDOP link, `hf-chat --modem 'ardop://127.0.0.1:8515?call=N0AAA' N0GQ`
(Signum's [ARDOP host interface](connections.md)) — and chat with a Signum station running the Chat tab, or the
reverse. Both sides see the same queued / sent / delivered / received and the same histories.

## Options

| Option | Effect |
|---|---|
| `--chat-dir DIR` | where the per-call-sign histories live (default `$XDG_STATE_HOME/signum/chat`, else `~/.local/state/signum/chat`) |
| `--chat-listen [on\|off]` | accept incoming chats (default on; the Chat tab toggles it too) |

Chat is part of the web GUI, so it needs the WebSocket front end (it is on by default; `--no-ws` turns the
whole front end, chat included, off).
