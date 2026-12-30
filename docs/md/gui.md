# The GUI and the TUI

Signum has two front panels that show the same thing: a browser GUI and a
terminal front panel (TUI). Both talk to Signum over its WebSocket port, so
any number of them can be open at once, on this computer or (if you allow it)
from another one. Signum runs the same with none open.

![The GUI during a P3 link](../images/gui-status-link.png)

## Opening the GUI

Start Signum (`signum-start ...` or `signum ...`) and open

**http://127.0.0.1:8770/**

in any current browser on the same computer. The page loads nothing from the
internet; it works offline.

- `--ws ADDR:PORT` moves it (e.g. `--ws 127.0.0.1:9000`).
- By default Signum listens only on `127.0.0.1`, this computer. To open the
  GUI from another computer, either use an SSH tunnel
  (`ssh -L 8770:127.0.0.1:8770 radio-pi`, then http://127.0.0.1:8770/ on your
  own machine) or listen on the network with logins
  ([Logins and security](connections.md#logins-and-security)).
- `--no-ws` turns the GUI, the WebSocket API and the TUI's connection off.

Every tab can be opened directly by its name at the end of the address: `#status`, `#config`, `#terminal`,
`#log`, `#chat`, `#msgs` (Messages), `#sync`, `#sched` (Schedule), `#sound` (Soundings), `#net` (Network),
`#forms` (http://127.0.0.1:8770/#terminal). The comms tabs are hidden in `signum-modem` and in modem-only mode.

## The title bar

| Item | What it shows |
|---|---|
| **Signum · CALL**, **P1/P2/P3** | the program, your call sign and the modes |
| **CPU temp** | the computer's CPU temperature in °C and °F, with a lamp: green under 70 °C, amber from 70 °C, red from 80 °C. `--.-` and the lamp dark when the system does not report a temperature |
| **Computer** lamp | CPU health: green OK, yellow BUSY, red and blinking STARVED. Hover over it (or tap it) for the reason. See [CPU health](performance.md#cpu-health-ok-busy-starved) |
| **GPS** lamp | only when `--gps` is on: red no GPS, yellow a receiver but no lock, green locked (from gpsd). See [`--gps`](options.md#audio-and-radio) |
| **GPS readouts** | a compact row of seven-segment windows under the clocks, shown only while gpsd is there (the GPS lamp yellow or green). It is on by default: Signum reads gpsd at `127.0.0.1:2947` (`--gps HOST:PORT` another, `--gps off` none); the readouts are a display only, the station's position comes from gpsd only with **Position from GPS** on (below). With no gpsd, `--gps off` or under `--no-gps-position`, the row is not shown at all and the panel keeps its height. It does not flash with a slow or flaky gpsd: it appears after gpsd has been there 2 s and goes only after 30 s without it, and a fix that drops out keeps its last values for 10 s. Left to right: the **fix** (`no` with no fix, `2d`, `3d`, `dGPS` for a differential fix: gpsd's DGPS or RTK status), the **satellites used** (gpsd's SKY reports; dashes if not known), the **grid**: the 8-character Maidenhead locator (`DM79PI95`; a fourteen-segment window, since seven segments cannot draw M, K, V, W or X), **latitude** and **longitude** in decimal degrees to four places (`39.5254`, `-104.7675`; south and west negative), **speed**, **course** (degrees true, three digits) and **altitude**, from gpsd on the same connection as the lamp (no second gpsd connection). Dashes where gpsd gave no value: a stopped receiver has no course, a 2D fix has no altitude. Units: **imperial** by default (mph, ft), **metric** (km/h, m) with `--gps-units metric`, the Configure tab's **GPS units** (Display card), or the API (`position_set {key:"units", value:"metric"}`); the choice is kept in the settings file as `gps-units`. **Position from GPS** (Configure tab, Display card; `--position-from-gps on|off`, the settings file's `position-from-gps`, `position_set {key:"from_gps", value:"on"}`): off by default; on, gpsd's fix is also this station's position (map entry, soundings). Updates about once a second, as gpsd reports |
| **t ... s** | Signum's own clock: seconds of audio since it started |
| **About** | version, build date and licence |
| connection pill | `connected`, or `disconnected · retrying` while the page cannot reach Signum (it reconnects by itself) |

## The front panel

The front panel is modelled on a hardware modem's: lamps, seven-segment
readouts, a two-line display and one button. Every lamp is always in the
same place with the same label; only lamps light up or go dark, and values
change only inside their windows. Explanations are in tooltips: hover over
any part.

**Folding the panel:** the small button in the panel's top-left corner folds it to its top row of lamps:
Channel (free/busy), Link (connect/call, send/change-over, traffic/error, TX), RX audio and, when
shown, the far end's lamps, plus the Crypto lamps (armed, key, secure, verified) while encryption is
switched on at any level but off, or a wrol-xara modem's encryption is in use. The display, the mode lamps, the readouts, the GPS row and the Disconnect
button are hidden until you press it again. The choice applies to the panel for other modems too and
is kept in this browser.

The panel uses the window's width to stay short. At 1640 px and wider, every lamp, including the whole
mode row (P1, P2, P3, L/S and the GQTor levels on one line), sits beside the display. From 1101 to 1639 px the
mode row still sits beside the display, under the other lamps, its GQTor levels on a second line, so the Crypto
lamps under the display never make the panel taller. Under 1100 px the panel is one column, with the PACTOR and
GQTor halves of the mode row on two lines when the window is too narrow for one; on a phone it splits into three
lines (P1 P2, P3 L/S, GQTor).

**Display** (two lines of dot matrix): Signum's status text, such as
`---STBY---` (standby), `CALL N0BBB` (calling) or `P3 N0BBB` (linked in P3),
and below it `OUTGOING` (we called), `INCOMING` (they called), or our own call
in standby.

**Lamps:**

| Group | Lamp | Meaning |
|---|---|---|
| Channel | **Free / Busy** | in standby: green while the channel is free, red while someone is on it (the busy detector). Red for about 4 s after start-up. Dark during a link |
| Link | **Connect / Call** | green: linked; red: calling |
| Link | **Send / Chg-over** | green while we hold the sending direction; red during a changeover |
| Link | **Traffic / Error** | green: a packet with data received or acknowledged; red: nothing decoded |
| Link | **TX** | the transmitter is keyed |
| Crypto | **Armed** | green: encryption, or the identity check without encryption (verify), is on for this run (also in standby, so you see it before calling; the tooltip says which); dark: off. While Armed is dark, Key, Secure and Verified stay dark too: an unencrypted link's capability exchange (for plaintext compression) and a received key waiting for review are not encryption |
| Crypto | **Key / Fail** | blinking amber: the encryption set-up is running (capability records, then the handshake); green: session keys agreed (verify: the other station's identity checked); red: the set-up FAILED (the link is ended, nothing was sent in clear or unverified; stays red after the link until the next link starts); steady amber: a public key received over the air waits for review (Configure tab) |
| Crypto | **Secure** | green: this link's traffic is encrypted; dark: no encrypted session (a verified link with verify is dark too: its data goes in clear) |
| Crypto | **Verified** | green: the other station's key is verified (you compared the fingerprint or the SAS), or it proved it holds the pre-shared key set for that station alone; amber (labelled Unverified): not verified (first contact, a key accepted unverified, or the shared `*` pre-shared key); dark: no encrypted session |
| Peer | **Signum** | green: the other station is a Signum: it sent Signum's peer marker or its encryption record on this link (the tooltip names its version). Lit with the marker on or off here |
| Peer | **Other** | amber: the peer marker is on here and the other station has sent 64 characters with no marker: **not a Signum with its marker on**, most likely the reference unit or another P1/P2/P3 modem. Inferred, not proven: an older Signum or one with its marker off looks the same. Turns to Signum if a marker comes later |
| Mode · speed level | **P1** `100 200`, **P2** `1 2 3 4`, **P3** `1 2 3 4 5 6` | the mode in use lights green, its speed level amber ([Modes and speed levels](modes.md)). Two rows of speed lamps: **TX** on top, the level this station sends at; **RX** below, the level the other station sends at. In P3 each direction picks its own level from how well the far end hears it, so the rows often differ. P2 keeps one level: its TX row shows the level last sent at, or now expected. The mode lamp sits once, between the rows |
| Mode · speed level | **GQ** and its level columns | the **GQ** lamp lights green when the link has upgraded to GQTor; beside it, in the same row as the P1/P2/P3 lamps, a column per GQTor level (TX lamp over RX lamp, like P1-P3's), labelled **F1-F5** (the M-FSK floor MF1-MF5) and **5-14** (SL5-SL14), light the level in use amber (hover or tap a lamp for its full name). On the 3.5" LCD panel the TX/RX level readouts show the GQTor level instead (`F3`, `14`); `signum-tui` has a **GQTor** readout with the full name (`MF3`, `SL8`, `---` off GQTor) |
| Mode · speed level | **L/S** | one per row, after the P3 lamps: green, long packets that way; red, short packets; dark in standby, during the P1 phase and on a P1 link |
| RX audio | **Low** | amber: the receive audio is too quiet (RMS under -60 dBFS): turn the radio's audio output or the sound card's capture level up |
| RX audio | **OK** | green: the receive audio level is fine |
| RX audio | **High / Clip** | amber (High): peaks above -3 dBFS, little headroom left: turn it down a little; red (Clip): samples at full scale in the last 2 s, the sound card is overloaded and the signal distorted: turn it down. Details below, [Receive audio level](#receive-audio-level) |
| Far end | **OK** | green: the other station received our last packet |
| Far end | **Repeat** | red: the other station did not get our last packet and asks for it again (or a speed change did not work and the link goes back) |
| Far end | **Faster** | green: it received the packet and asks for the next speed level up: it hears us well (P1: 200 Bd) |
| Far end | **Slower** | amber: it has been missing packets and asks for a lower speed level; the packet goes again, slower (P1: 100 Bd) |
| Far end | **Long/short** | amber: it received the packet and asks to switch between long and short packets (P2, P3; the L/S lamp on the TX row then shows which we send) |

The **Crypto** lamps are one row under the Display. The **Crypto** group is there only in a build with encryption (the page adds it when Signum
says it has encryption); a build without encryption (the configure default) has no Crypto group at all, and its panel is
exactly as it was before the group existed. With the switch off (the release packages' default) the group is there
and dark: Armed lights only once encryption or verify is switched on. Each Crypto lamp's tooltip has the detail: the method
(Noise pattern and keys), the SAS, the failure reason, the other station's key and what to do. On a
phone, tap a lamp to see its tooltip (tap again, or anywhere else, to close it); this works for the
Computer lamp too. More in [Encryption](encryption.md#the-front-panels-crypto-lamps).
An external modem's panel (KISS, VARA, ARDOP, ...) gets a Crypto group too while the switch is on or verify and
Signum's payload encryption protects its links: Key, Secure and Verified follow that layer. The Chat and Sync tabs
say which kind protects the link they run on (`encrypted: Signum payload (AES-256-GCM) inside the modem's link`,
`encrypted by the modem (wrol-xara)`, ...): [Over every modem](encryption.md#over-every-modem-native-or-payload).

The **Far end** lamps show how the other station hears us: while we send, it answers every packet with a short
control signal, and the lamps show what its last answer meant, in words. They are dark while we receive, in
standby, and in a cycle where no answer was heard (our receiving problem, or its; the Traffic/Error lamp is then
red). OK lights with Faster and with Long/short (those answers also take the packet); Repeat lights with Slower.
Signum reads the same answers as the reference unit (P2 and P3 use one set of five control signals, P1 its own
four); which signal means what depends on the one before it (two take turns as "received": the same one twice
asks for a repeat), so the panel shows the meaning Signum took, not the signal. In the two-column panel (wider
than 1100 px) they are one row over the Peer lamps; in the one-column panel a box in the lamp block.

The **RX audio** lamps are a small box in the lamp block: left of the Mode group, or beside the Link group,
depending on the width.

The **Peer** lamps sit in the third row, left of the S/N window, in every build. Both are dark in
standby, on a P1 link (P1 has no room for the marker) and until the other station is known; they never
move between standby and a link. More: [The peer marker](connections.md#the-peer-marker-is-the-other-station-a-signum).

**Readouts** (seven-segment, dark outside a link). The row of link readouts (Link time to Offset Hz) is the
**advanced panel**: hidden unless Configure, **Display**, **Advanced panel** is On (default off, kept per browser).
S/N dB, Radio kHz and the clocks are always shown.

| Readout | Meaning |
|---|---|
| **Link time** | how long the link has been up |
| **Chars in** | characters received |
| **Chars out** | characters sent and acknowledged |
| **Char/min in** | characters a minute received, over the last minute of the link (from its start while it is shorter) |
| **Char/min out** | characters a minute sent and acknowledged, over the last minute (the old total, in plus out, is gone: the two directions run at different speeds) |
| **To send** | characters queued and not yet acknowledged |
| **Quality %** | good packets among the last 16 checked (P2 and P3); `---` on P1 and before the first check |
| **Offset Hz** | the other station's frequency offset from ours |
| **S/N dB** | the received signal-to-noise ratio, in a 3 kHz bandwidth, over the last 10 s; `--` when not measurable (standby, nothing from the other station in the last 10 s, below about -5 dB, or, while we send, no noise reference yet or one older than 15 minutes); `99` when the gaps between its bursts are digital silence (a test link: no noise to measure). Lit in standby too (as `--`). Below, [Received S/N](#received-sn) |
| **Radio kHz** | the radio's frequency, from the rig control the PTT uses (`--ptt rig:HOST:PORT`, rigctld): read every 2 s in standby, never during a call or a link (the last reading stays); `------` with no rig control, or when it does not answer. Read only: Signum never sets anything on the radio. 2 decimals below 10 MHz, 1 below 100 MHz |

The S/N and Radio kHz windows sit beside the Peer lamps in the two-column panel and at the end of the readouts
row in the one-column panel. Nothing moves between standby and a link: every window keeps its width (the Link time
keeps its colons dark).

### Received S/N

Signum measures the S/N from the link's own cycle. An ARQ link alternates the other station's bursts (its
packets while we receive, its control signals while we send), our own transmissions (not measured) and short
quiet gaps. The audio is cut into 10 ms frames; for each, the power in the band 300-2700 Hz and over the whole
audio band. Frames during our transmission and for 20 ms after it are left out. Over the last 10.24 s the
frames fall into two groups by their band power (smoothed over 30 ms): the other station's bursts and the quiet
gaps; frames at a burst's edge are left out. Then:

- noise density = the mean band power of the quiet frames / the band's noise bandwidth (2.4 kHz, computed from the filter);
- signal = the mean power of the burst frames minus that of the quiet frames, over the whole band (so the
  band's edges do not cut the signal);
- **S/N = signal / (noise density × 3000 Hz)**: the usual "S/N in 3 kHz", as the emulator gates define their
  noise. In a 2.5 kHz bandwidth it would read 0.8 dB more.

Means are trimmed by 10 % at each end.

**While we send** an ARQ link has no gaps: on air each 1.25 s cycle is about 1 s of our packet, about 70 ms of silence
while the radio's receiver comes back, and about 0.2 s of the other station's control signal, and our next packet follows
at once. The silence is not noise (the radio's audio is near zero there, far below the band noise), and there is no other
quiet time. So Signum keeps a **noise reference** from the times it can measure the noise, and measures the other
station's signal against it:

- **Idle in standby** (no call, no link): the audio in 1-second blocks; the reference is the block at the lower quartile
  of the last 30 (a signal now and then raises a block, not the quartile); at least 5 s of listening.
- **The gaps of a link while we receive**: the quiet group above; the newest measurement is the reference (a receive
  phase of the link refreshes it).
- **Age:** the reference is used for **15 minutes**; after that the S/N shows `--` until a new one is measured (the HF noise
  changes with the band, the time of day and the antenna's surroundings; this is a judgement, not a measurement). Its age
  and where it came from are in the S/N window's tooltip (nothing on the panel changes); the panel JSON has `snr_src`,
  `snr_ref_s` and `snr_ref_kind` (src/web/README.md).
- While we send (more than half of the last 10 s is our own transmission) frames count as noise only from 150 ms after our
  transmission (on air the audio was back 70 ms after it; 150 ms covers it with a margin), so the radio's silence never
  counts as noise. Our signal's own frames may start 20 ms after it. Receiving, the guard stays 20 ms.
- The other station's signal is then taken from the frames not in the radio's silence (above 12 dB under the reference, five
  in a row): signal = their mean whole-band power minus the reference's, over the reference's noise density in 3 kHz.
  Below -5 dB it is `--`. If that window also has real gaps (noise-only frames, bimodality D of 5 or more) only the upper
  group counts as signal. Silence 30 dB or more under the reference never counts as noise, receiving either.

**It is an estimate.** The radio's AGC lowers the receiver's gain while it hears a signal, so the noise in the link
can be far below the noise measured in standby (on air: the band noise fell by 15 dB or more between standby and the
link's gaps). A sender that measures against the standby reference therefore reads **low** until the link has had a
receive phase, whose gaps give a reference taken under the link's own AGC. The tooltip says which one is in use
("idle in standby" or "in this link's gaps"). Fading and a changing AGC also move the real noise between the
reference and now, in either direction.

It is measured only; nothing in the modem uses it (decode results are
the same with it).

**Accuracy** [measured, 2026-11-22]: against links with known white noise,

| Test | Range | Result |
|---|---|---|
| synthetic bursts in the P2, P3 and P1 cycles | 0-30 dB | worst error 0.3 dB; 40 dB reads above 36 |
| two Signum stations in lockstep, P2 and P3, receiving and sending | 0-27 dB | median error -0.8 to +0.8 dB, worst 1.7 dB |
| synthetic sending cycle as on air (our packet, 70 ms of silence, 0.2 s of the other station's signal, no gap), noise reference from 10 s of standby | 0-20 dB | worst error 0.3 dB |
| the reference unit's emulator sending to Signum, the gates' noise scenarios (`SNR_LOG=1`), truth from the unit's measured transmit RMS and the noise added | -3 to 11 dB | P1 0.0 dB reads +0.2; P2 3.0 reads 3.2; P3 5.6 reads 6.2, 11.3 reads 12.1; P2 -3.0 reads -2.1 (and `--` in 9 of 12 readings: at the edge of what can be told apart) |

While we send, the reading is the other station's control signals, and some stations send those louder than
their data (the reference unit: about 3.5 dB), so the reading can step at a changeover. The measurement assumes
the noise is the same in the gaps as under the bursts: noise that comes with the other station's own signal
(its transmitter's noise floor) counts as signal. Fading over a few seconds spreads the readings; the 10 s
window smooths it. Below about -5 dB the two groups are no longer told apart and the readout shows `--`.

### Receive audio level

From the sound card's input samples, while we are not transmitting: the peak and the RMS of each second, the peak
held for 2 s, against full scale (32768, 0 dBFS; a sine at full scale has an RMS of -3 dBFS). Its tooltip shows both.

- **Clip** (red): a sample at 32000 or more (-0.2 dBFS) in the last 2 s. The converter is at its limit: clipped
  peaks spread the signal across the band and break the phase of P2 and P3.
- **High** (amber): a peak above -3 dBFS. P3 peaks run several dB above its RMS (it is many carriers), and
  fading or the radio's AGC swing them by more: under 3 dB of headroom, the next strong signal clips.
- **OK** (green): between.
- **Low** (amber): RMS under -60 dBFS (about 33 of 32767). The sound card's own noise (around -80 to -90 dBFS on
  a USB codec) and its 16-bit steps then come within 20-30 dB of the band noise and cost S/N on weak signals.

A good setting: band noise around -40 to -30 dBFS (RMS) with the radio's AGC on; a strong P3 signal then still
peaks under -3 dBFS.
The GUI has no tuning bar (removed in 3.0.0-pre4: it never visibly did anything): the **Offset Hz** readout
shows the other station's frequency offset during a link. A small offset is normal and followed automatically.
After a sudden jump of the other station's frequency during a link (a retune), Signum measures the new offset and
follows it within about two failed packets, up to about ±70 Hz on P3 data and ±90-100 Hz on P2. (The TUI keeps its
tuning row.)

**Clocks:** **UTC** and **Local** time, 24-hour, from the browser's own
clock (they run even while the connection is down). "Local" is the
browser's time zone, which differs from the station's when you open the GUI
from elsewhere; the tooltip names it.

**Disconnect button:** one press is an orderly disconnect (`D`): Signum
sends what is queued, then ends the link. Its lamp is lit while that
disconnect is in progress; a second press then drops the link at once (`DD`).
It also stops a call in progress. With no link and no call it does nothing.

### The panel for other modems

When Signum talks to a modem other than its own (`--vara-modem`, `--ardop-modem`, `--kiss-modem`, `--agw`,
`--scs-modem`, and the internet), the front panel shows that modem instead, with whatever lamps it can honestly
light. This panel is the one exception to modelling a physical panel: its layout is the modem's, and it is built once
for each modem the station connects to (again only if the modem turns out to be a different one, for instance when
the modem behind a `--vara-modem` port answers `VERSION` as something else). After that only lamps and windows
change. Every lamp and window has a tooltip: what it means, where the information comes from, and, as its first line
("Now: ..."), what it shows at the moment or why a window shows dashes.

**Which modem it shows:** the one carrying the current link, so `signum-all` switches to the external modem's panel
during a link over it and back to its own panel afterwards. With no link, the one picked in the small selector at the
top right of the panel (kept in the browser, separately for each set of modems, so a pick made on one loopback does
not follow you to another on the same port), unless a modem is forced: then the forced one (the Configure tab's
**Modem for chat and sync**, `--use-modem`, which `signum-loopback MODEM` sets; the selector is hidden
while it is). With nothing picked or forced, Signum's own modem where the build has one, else the first radio modem
configured. The comms build (`signum-comms`) has no modem of its own: it always shows this panel, and with
no external modem set up the panel is dark and its display says `NO MODEM SET UP`, with a note on how to set one up
([Transports](transports.md)). The modem build is unchanged.

**The display** shows `STBY` and the modem's name with our call below it, `CALL N0BBB` while calling, `LINK N0BBB`
(ardopcf: its state, `ISS N0BBB`; PACTOR: `P3 N0BBB`) with `OUTGOING` or `INCOMING` during a link, and `NO MODEM` on
the second line while Signum is not connected to it.

**The windows every modem has**, from Signum's own count of the link (never from the modem), dark outside a link:
Link time, Chars in, Chars out (characters the transport counts as delivered: given to the modem and no longer in its
buffer, or acknowledged by Signum's own ARQ; each modem's tooltip says which), Char/min in and Char/min out (over the
last minute of the link, from its start while it is shorter, as on Signum's own panel) and To send (given and not yet
delivered). The **Data** lamps In and Out flash when those counts grow.

**The Disconnect button** works as on Signum's own panel: one press ends the link in order (the chat and the sync each
finish their own end, then the modem disconnects), its lamp lit yellow until the link is down; a second press while the
lamp is lit (or within 2 s) cuts the link at once. It ends whatever that modem's link carries (a chat, a sync, the
keyboard link). With no link on that modem it does nothing. API: `link_end` (`hard`).

A window with no number for this link shows dashes; the lamps a modem cannot report are not on its panel at all.

**VARA-protocol modems** (XARA, VARA, Mercury, Data2G, Aether, Ion HF, VardeFM, wrol-xara; from the modem's command
port):

| Lamp / window | Meaning | Source |
|---|---|---|
| Modem / Ident / Lost | connected and identified / waiting for `VERSION` / not connected (reason in the tooltip) | the ports, `VERSION` |
| Alive | an `IAMALIVE` line in the last 3 minutes | `IAMALIVE` (XARA, Data2G, Aether, Ion HF, VardeFM send it) |
| Registered | VARA and XARA only: the modem said `REGISTERED`, a licensed copy (other modems say it only to acknowledge `MYCALL`, so they have no such lamp) | `REGISTERED` |
| Listen | Signum told it to answer calls | `LISTEN ON` sent |
| Free / Busy | the modem's busy detector; dark until its first report | `BUSY ON` / `BUSY OFF` |
| Connect / Call | link up / call in progress | `CONNECTED` / `DISCONNECTED` |
| Pending | a call is being heard (10 s at most) | `PENDING` / `CANCELPENDING` |
| TX | the modem keys the transmitter | `PTT ON` / `PTT OFF` |
| Key, Secure, Verified (wrol-xara only) | its own encryption: set-up running (amber), agreed (green) or failed (red); link encrypted; peer key verified (green) or not (amber); the SAS and the peer's key in the Verified tooltip; dark when the link is not encrypted | `CRYPTO STATUS` and its `CRYPTO` lines |
| S/N dB | the modem's own S/N | `SN` lines (XARA, VARA, Data2G, Aether send them; Mercury and Ion HF are asked every 5 s during a link; VardeFM reports none) |
| Level | speed level (Mercury: its mode code) | `BITRATE (n)` (none from VardeFM or Ion HF) |
| Bit/s TX, Bit/s RX | the bit rate of the last frames sent / received | `BITRATE ... TX/RX` (Mercury writes no direction: the PTT at that moment is taken as the direction, an inference) |
| Bandw. Hz | the link's bandwidth | the `CONNECTED` line (VARA FM's `NARROW`/`WIDE` in the tooltip) |
| Modem buf | bytes the modem still has to send | `BUFFER` |

**ardopcf** (`--ardop-modem`; it reports no S/N, speed level or repeats during a link): Modem / Ident / Lost, Listen,
Free / Busy (its `BUSY TRUE/FALSE`, only outside a link), Connect / Call, Send (`NEWSTATE ISS`) / Chg-over
(`IRStoISS`), Receive (`IRS`), Idle (`IDLE`), Pending, TX (`PTT TRUE`); windows Bandw. Hz (from `CONNECTED`), Modem buf
(`BUFFER`) and Turns (how often the sending side changed).

**KISS modems** (`--kiss-modem`: modem73, Dire Wolf, TNCs; KISS reports nothing back, so there is no TX, S/N or busy
lamp, and the link is Signum's own ARQ): Modem / Opening / Lost (the port), Listen, Heard (any decoded frame, a flash),
Connect / Call, Frame out (a frame handed to the modem: not the transmitter), Frame in (a frame of our link), Waiting
(a POLL out, waiting for the answer), Resent and Timeout (3 s each); windows Rate B/s and Latency s (Signum's fit of
the round trips; dashes until measured), In flight, Frames out, Resent and Timeouts.

**Dire Wolf through AGW** (`--agw`; no TX, S/N or audio level over AGW): Modem / Lost, Listen (our call registered),
Heard (any frame Dire Wolf decodes on the channel), Connect / Call, Frame in (an I frame from the other station),
Unacked (Dire Wolf's `Y` count above 0), Reject (REJ or SREJ, 3 s), Not ready (RNR until RR), Poll (a P=1 frame from
the other station, 3 s); windows Unacked (`Y`), To air (`y`: frames waiting for the transmitter), Frames in, Repeats in
(an N(S) seen again) and Rejects. The frame lamps come from Dire Wolf's monitoring (`m`), which Signum turns on.

**SCS PACTOR modems** (`--scs-modem`; no TX and no S/N in host mode): Modem / Starting / Lost, Listen, Free / Busy (the
status byte in standby), Connect / Call, Send (ISS) / Chg-over (OVER), Traffic / Error / Request (the status byte's
state), Break-in (4 s after Signum asks for one), P1 to P4 (the PACTOR level); windows Level and Speed lvl (the status
block), Unsent, Unacked and Tries (its `L` answer) and Break-ins.

**The internet** (no radio): Listen (a `--tcp-listen` socket), Relay (registered with a relay), Connect / Call, and
Key, Secure and Verified from the link's own session (internet: always encrypted; rf-ip: signed, in clear).

## Status tab

![Status tab](../images/gui-status-idle.png)

- **Link control:** type a call sign and press **Connect** (the same as
  `C CALL`). Disconnecting is the front panel's button. The call goes the way a chat or a sync would: over an external
  modem or TCP when that is the way to the station (or the Configure tab's **Modem for chat and sync** forces one),
  else on Signum's own modem as before ([The keyboard link over the transports](transports.md#the-keyboard-link-over-the-transports)).
- **Computer** card (CPU health): **State**, **Why** (what was late in the
  last minute), **Here** (standing causes on this computer: no real-time
  priority, a CPU clock that cannot be held up or that Signum is told not to hold (`--cpu-clock off`), other load), **What to do**,
  **Fallback** (CPU-bound work `CPUadapt` leaves out while the computer is
  short: [CPUadapt](performance.md#adaptive-cpu-features-cpuadapt)).
- **Decoding** card, for the current or last link (a dash where nothing was measured):
  - **Margin**: how much time was left before our answer was due when the
    last received packet's decode finished. Green is comfortable, yellow is
    under 8 ms, red `late` means it was not done in time (the packet counts
    as failed and is sent again).
  - **Median** (last 32) and **Lowest** margin.
  - **Late**: decodes not done in time (with SL1 tries and break-ins).
  - **Back-off**: `not above SLn (the computer)` when this computer was too
    slow for higher P3 levels and Signum held the link lower.
- **Encryption** card (only in a build with encryption): this link's encryption or identity check: state (off, on, verify,
  setting up, **ENCRYPTED**, **IDENTITY VERIFIED · data in clear**, or **FAILED** with the reason; the link was ended, nothing was sent in
  clear), station, method, SAS, the other station's key, held data, traffic, keys received over the
  air waiting. Buttons: **Their key: mark verified…** and **Replace stored key…** (after a link failed
  because the other station presented a key other than the stored one). Every row in
  [Encryption](encryption.md#in-the-gui). On a link made by signum-chat or signum-sync, the protection is the one chosen in that
  program, which overrides the Configure tab's Encryption setting for that link (its tooltip says so).
- **Software update** card: never shown (software updates are turned off in every build; a `make UPDATES=yes`
  developer build only). It showed, once a verified release was known or something was installed: the newest release
  verified against the project's release key, this computer's package (not fetched, fetching n/m pieces with the
  expected airtime, ready), the last install. Buttons: **Fetch**, **Install…** (asks first) and **Publish a
  release…** (a folder holding `signum-VERSION.sgu` and its packages). The Configure tab shows a one-line banner
  while a newer verified release is available. Nothing installs unless you click Install or the station runs
  `--updates install=auto`: [Software updates](updates.md).
- **Waterfall · receive audio:** what the modem hears. **Span** (0-4000,
  300-2700 or 1000-2000 Hz), **Range** (20-90 dB of contrast), **Speed**
  (slow, normal, fast). The station's two FSK tones are marked. While we
  transmit, the waterfall shows our own transmitted audio (scaled to its own
  peak, so you see the signal's shape) instead of the black of a receiver the
  radio mutes; a red mark at the left edge marks those rows.
  **Listen** streams the received audio to this browser (Opus) so you can
  hear the band from anywhere the GUI reaches — press it once to start, again
  to stop. Nothing is sent until you do, and the decoder is built into the
  page, so it works offline. Latency is a fraction of a second (a small jitter
  buffer); it is for monitoring, not for a second decoder.
- **Links · this run:** each link since Signum started, newest first: when,
  station, role (caller or callee), mode, best and last level, duration,
  characters in and out. This list is this run only, but every link is also
  appended to the persistent [station log](options.md#logging-and-events)
  (`~/.local/state/signum/stationlog.jsonl`, on unless `--station-log off`),
  which does survive restarts.
- **Received text and commands:** received link text; the line below sends
  either a **terminal command** (e.g. `MYcall`, `MYLevel 2`, `C N0CALL`, `D`)
  or, switched to **Send text**, text for the link. In Listen mode, other
  stations' QSOs appear here too (in purple).

## Configure tab

![Configure tab](../images/gui-config.png)

The first card, **Training**, switches this station into [training mode](training.md) (a separate network,
no radio) and back; each way asks you to type a word (`TRAINING`, `REAL`) and restarts Signum. In training every
screen carries a striped **TRAINING: NAME** banner (printed too) and the GUI turns purple.

Every user setting Signum has is on this tab (the command-line options and
the setting commands; only the test options and the actions such as `C` and
`D` are not). Each field has its range, its default and a one-line hint.
Each card says when its settings apply:

- **applies at once** (live): the change is made at once, exactly as the same
  terminal command would, and every open GUI, the TUI and the serial port see
  it. Live settings are not saved by themselves (as on the reference unit):
  the next start begins again from the defaults, the settings file and the
  command line. **Keep live settings at next start** (top of the tab) writes
  the live settings that have a start-up option into the settings file.
- **applies at next start**: the setting cannot change while Signum runs (the
  sound card, the ports, ...). It is saved in the
  [settings file](options.md#the-settings-file) as you change it, and the
  next start uses it. Below each such field, **now:** shows what this run
  uses. Emptying a field (or choosing its default) removes it from the file.
  The command line overrides the file.

**Station** (at once):

| Setting | Command / option | Range | Default |
|---|---|---|---|
| Callsign | `MYcall`, `--call` | a call sign | N0CALL |
| Highest level | `MYLevel`, `--mylevel` | P1, P2, P3, GQTor (4): the highest mode offered or accepted | P3 |
| GQTor | `GQTor` | Off / On: the same switch as Highest level GQTor | Off |
| GQTor chat mode | `GQChat` | Off / On: hold an upgraded link at a robust, low-latency rung; set it before the link upgrades | Off |
| GQTor call | `GQCall`, `--gqtor-call` | Off / Known / Always / Only: how a call is placed with GQTor on (Only: GQTor calls, never P1) | Known |
| GQTor fastest rung | `GQMax` | 0 (no cap) or SL5-SL14: the fastest GQTor rung offered, from the next link | 0 |
| GQTor slowest rung | `GQMIn`, `--gqtor-min` | MF1-MF5, or 6 = none (the ladder starts at SL5): the slowest GQTor rung offered and called at, from the next link | 3 (MF3) |
| GQTor ARQ window | `GQWindow` | 1-32 (a debug knob); the command takes 0 = automatic, by rung | auto |
| Tones (Hz) | `TOnes`, `MARk`, `SPAce`, `--tones` | 300-3000; **TONES 4** = 1400 / 1600 Hz, the standard | 1400 / 1600 |
| Connect text | `CMsg` | 0-2: the text sent when we are called and the link is P3; 0 = none | 1 |

**Compression** (all three side by side):

| Setting | Command / option | Range | Default |
|---|---|---|---|
| PACTOR compression | `MOde` | ASCII, Huffman, PMC: the compression every PACTOR station (SCS included) understands; at once | PMC |
| Signum compression, plain links | `--plaintext-compression`, `CRYPTO PLAINCOMPRESS` | On / Off: zstd with an English dictionary on an unencrypted P2/P3 link between two Signums with it on (it replaces PACTOR's on that link); from the next link. In every build | On |
| Signum compression, encrypted links | `--encryption-compression`, `CRYPTO COMPRESS` | On / Off: the same, before encrypting; from the next link. In a build with encryption only | On |

In a build without encryption the card says that Signum's own compression needs `./configure --enable-encryption`.

**Display** (this browser only):

| Setting | Range | Default |
|---|---|---|
| Advanced panel | On / Off: the front panel's row of readouts (Link time, Chars in and out, Char/min in and out, To send, Quality %, Offset Hz); Off keeps the panel shorter. Kept in the browser (local storage), not in the settings file | Off |

**Listen & unproto:**

| Setting | Command / option | Range | Default | Applies |
|---|---|---|---|---|
| Listen mode | `Listen`, `--listen` | Off / On: other stations' QSOs decoded while idle (Off saves about a fifth of a Raspberry Pi 4 core while idle) | On (the reference unit's) | at once |
| Unproto repetitions | `U *n` | 1-5: how often each unproto packet is sent | 2 | at once |
| P3 unproto in Listen | `--p3-unproto-rx` | Off / On: Listen mode also prints P3 unproto (the reference unit cannot) | Off | next start |

**Peer marker** (from the next link):

| Setting | Command / option | Range | Default | Applies |
|---|---|---|---|---|
| Signum peer marker | `PEERmark`, `--peer-marker` | On / Off: a short system sequence on each P2/P3 link (never P1) that the reference unit skips silently, so that two Signums recognise each other (the Peer lamps); Off sends nothing extra | On (the owner's choice; the reference unit has none) | at the next link |

**ALC warning** (at once):

| Setting | Command / option | Range | Default | Applies |
|---|---|---|---|---|
| Warn when the radio's ALC acts | `ALCwarn`, `--alc-warn` | On / Off: while we send on a P2/P3 link, read the radio's ALC meter through rigctld (`--ptt rig:`) and warn once per link when it squashes the PSK peaks; Off reads nothing. Warns only, never changes the TX gain or power | On | at once |

The warning shows on the Status tab's **Drive (ALC)** card (this link: State, Highest ALC, Bursts over, and the worst one's mode, level and TX gain; always the same four rows, so nothing moves) and in the log as `[alc]`. It is not on the front panel. [ALC warning](radio-ic7300.md#alc-warning).

**Link parameters** (at once, or after the current link):

| Setting | Command / option | Range | Default | Effect |
|---|---|---|---|---|
| Timeout | `MAXErr` | 30-255 | 70 | bad cycles in a row before a link (or a call) is given up; 255 = never |
| TX delay | `TXDelay` | 1-31 (× 5 ms) | 4 (20 ms) | the FSK lead-in after keying |
| PSK level | `PSKAmpl` | 10-1000 mV | 140 | the output level ([Audio levels](radio-setup.md#audio-levels)) |
| TX gain | `--tx-gain` | -40 to 20 dB | 0 | on top of PSKAmpl (Signum's own) |
| Key-down watchdog | `--max-key` | 1-600 s | 90 | the key is dropped after this long keyed without a break |
| Auto break-in | `PDuplex`, `--pduplex` | Off / On | Off | Every mode. Off (the reference unit): text you type while receiving waits until the sender hands over or you press Ctrl-Y, and while sending Signum hands over only on Ctrl-Y. On: Signum breaks in by itself whenever text is waiting and hands over by itself whenever its text has run out ([Modes](modes.md#how-a-link-works-arq)). Turn it on for a station that answers calls unattended ([gateways and listeners](connections.md#running-a-gateway-or-peer-to-peer-listener-set-pduplex-1)) |
| Auto break-in hold | `PDTimer`, `--pdtimer` | 2-30 s | 12 | with auto break-in on: after the other station broke in, ours waits this long for its changeover |

**Tuning tone** (`TUnetone`, `--tune-tone`, `--tune-method`, `--tune-hz`, `--tune-db`, Signum's own; at once; [Tuning tone](radio-setup.md#tuning-tone)):

| Setting | Range | Default | Effect |
|---|---|---|---|
| Method | Auto / Tone / Radio | Auto | Auto: the radio's own tuner cycle through rigctld when the PTT is `rig:` and the rig supports TUNE, else the tone; Tone: always the tone; Radio: the radio's tune, the tone (reason in the log) when it cannot. The radio's tune transmits at the radio's RF POWER, not at the data level ([the radio's own tune cycle](radio-setup.md#the-radios-own-tune-cycle---tune-method)) |
| Duration | 0-10 s | 0 (off) | tuning before each new call we place: the tone's length, or the longest wait for the radio's tune cycle |
| Frequency | 300-2700 Hz | 1500 | the tone's frequency |
| Level | -30 to 0 dB | 0 | against the data level; 0 = the power of the P1 call packets |

While the tone sounds the TX lamp is lit; the **Disconnect** button stops it at once and the
call is not made.

**CPU & performance:**

| Setting | Command / option | Values | Default | Applies |
|---|---|---|---|---|
| Adaptive CPU features | `CPUadapt`, `--cpu-adaptive` | Adaptive / Off; the hint shows how far long P3 packets are used on this computer ([CPUadapt](performance.md#adaptive-cpu-features-cpuadapt)) | Adaptive | at once |
| CPU clock | `--cpu-clock` | auto / max / off ([CPU clock](performance.md#cpu-clock)) | auto | next start |

**Host interface** (at once; for host programs and the converse-mode keys):

| Setting | Command | Range | Default |
|---|---|---|---|
| Host-mode channel | `PTChn` | 1-31 | 4 (Pat sets 31) |
| Status reports | `STatus` | 0-2; 2 = the status byte sent by itself on every change | 1 |
| Escape key | `ESCchr` | ASCII code | 27 (Esc) |
| QRT key | `QRTChr` | ASCII code | 4 (Ctrl-D) |
| Break-in key | `BKchr` | ASCII code | 25 (Ctrl-Y) |
| Changeover key | `CHOchr` | ASCII code | 25 (Ctrl-Y) |

![Configure tab: next-start settings](../images/gui-config-start.png)

**Radio & audio** (next start): **Sound card** (`--alsa`), **PTT** (`--ptt`:
`rts:TTY`, `dtr:TTY`, `civ:TTY:ADDR[:BAUD]`, `rig[:HOST[:PORT]]`, `none`;
[PTT](radio-setup.md#ptt)).

**Icom IC-7300** (in the Radio & audio card; [Zero-effort
set-up](radio-ic7300.md#zero-effort-set-up)):

- **Set up my IC-7300…** opens a dialog. It looks for IC-7300s on USB at once
  and reads their settings (nothing is changed): the radio's serial number,
  port, sound card, CI-V address and rate, and a table of every setting with
  its present value and what Signum sets (changes in yellow). With more than
  one radio, choose one by its serial number. Under the table a red box holds
  the warning: the radio is about to be reconfigured, its present values will
  be lost from it, a backup is saved first and can be restored, the transmit
  power and frequency are not changed. **Reconfigure the radio** stays
  disabled until you tick **I understand my radio's current configuration
  will be lost**. Then each setting appears as it is written and read back
  (ok / FAIL), and at the end the backup file's name and the Sound card and
  PTT lines written to the settings file (they apply at the next start).
  **Back up only** saves a backup without changing anything; **Look again**
  repeats the search. If the radio does not answer at its port's present
  rate, a second checkbox lets Signum set the port's speed to find it
  (RTS/DTR rise for about a millisecond).
- **Set up my IC-7300 for an external modem…** is the same dialog for a
  hardware modem on the radio's ACC socket instead of Signum on USB (DATA MOD
  = ACC, USB SEND and USB Keying OFF, ACC MOD Level 50 %; the table's last column is headed
  "External modem"). It does not write the settings file, and says so:
  Signum cannot key the radio until **Set up my IC-7300…** is run again.
  Each set-up brings the radio back from the other
  ([Using the radio with an external modem](radio-ic7300.md#using-the-radio-with-an-external-modem-instead)).
- **Restore IC-7300 settings…** lists the backup files (newest first; radio
  serial number, number of settings). Choose one: the warning appears, tick
  the box, **Restore these settings**. A backup taken by **Set IC-7300 power**
  puts RF POWER and the USB MOD Level back too (its warning says so).
- **IC-7300 power**: the wanted P2/P3 peak power in watts and **Set IC-7300
  power** (`--ic7300-power`, `ICPower`). It reads the radio and sets the drive
  and RF POWER: the TX gain the model names for that peak, chosen so that the ALC
  stays at rest even on a hot radio (20 W gives -7 dB, 25 W -7.5 dB), the USB MOD Level back
  to 100 % if it differs, and RF POWER a limit just above the peaks, so the ALC
  stays at rest. The TX gain applies at once and is saved in the settings
  file; the answer (setting, peaks, P1 power, TX gain old → new, assumptions)
  appears under the button. A model, never a transmission: measuring on the
  air is `signum --ic7300-power W --measure` with Signum stopped (it needs
  the sound card the running Signum holds)
  ([Setting the power](radio-ic7300.md#setting-the-power)).

The station holds its transmitter unkeyed while the dialog works with the
radio (opening the radio's port clears its RTS and DTR lines, which the PTT
uses too), and every IC-7300 action refuses while a link is up.

**Timing calibration** (next start; [Timing calibration](radio-setup.md#timing-calibration)):
calibration file (`--cal`), no self-calibration (`--no-autocal`),
self-calibration state (`--autocal-state`), hardware round trip max
(`--autocal-max-ms`, 1-1000 ms, default 45), sound card rate error
(`--audio-ppm`, -2000 to 2000 ppm), timing override (`--rt-latency`, 0-2 s,
advanced), playback buffer (`--prime-ms`, 5-500 ms, default automatic 20-40, advanced).

**Connections & logins** (next start; [Connecting programs](connections.md)):
serial port (`--pty`, an absolute path or `none`), telnet port (`--telnet`,
0 = off) and address (`--telnet-bind`), telnet password (`--telnet-auth`),
VARA port (`--vara`, 0 = off), address (`--vara-bind`) and PTT messages
(`--vara-ptt`), the same for the ARDOP interface (`--ardop`, `--ardop-bind`,
`--ardop-ptt`), an external SCS modem (`--scs-modem`), Prometheus metrics
(`--metrics`), MQTT (`--mqtt`, `--mqtt-id`, `--mqtt-topic`, `--mqtt-user`,
`--mqtt-pass`),
GUI / WebSocket address (`--ws`), no GUI / WebSocket (`--no-ws`), GUI login
(`--web-auth`), WebSocket login (`--ws-auth`), GUI directory (`--gui`), quiet
(`--quiet`). Passwords are never shown again: the field says "set (hidden)"
or "open", and **Clear** removes it. At the top of the card, in the comms
packages, **Modem for chat and sync** (`--use-modem`: auto, Signum's own modem, or
one of the external modems and TCP this station has) applies **at once**, not at
the next start ([Forcing a modem](transports.md#forcing-a-modem---use-modem)).

The other transports (`--tcp-listen`, `--tcp-port`, `--tcp-lan`, `--lan-sync`,
`--address-book`, `--agw`, `--vara-modem`, `--ardop-modem`, `--kiss-modem`) are
set on the command line or in the settings file, not on this tab
([Command-line options](options.md#transports)); the area, the backbone setting
and the watch plan are on the [Network tab](#network-tab).

**Kept for compatibility** (no effect in Signum): `MAXUp` 2-30 (4), `MAXDown`
2-30 (5), `MAXTry` 1-9 (2), `MAXSum` 5-60 (30), `FSKAmpl` 10-1000 mV (60).
Host programs send them; Signum keeps and reports them but follows the
reference firmware's own speed rules, and the FSK level follows the PSK level.

**Encryption** (seven cards, only in a build with encryption, as the release packages since 3.0.0-pre5;
[Encryption](encryption.md#in-the-gui) describes every control): the switch's state ("Available, but OFF" until
switched on), the legal warning and the statement that it is not compatible with SCS
modems; **the switch** now and at next start, Off / Signing / Verify / On… / OTP… ([Signing](signing.md#the-switch):
Signing signs records, bundles and bulletins without touching links, no dialog); encryption now and at next start (the first time each asks for the acknowledgement `NOT-AMATEUR`, which is then stored; Withdraw acknowledgement takes it back),
the identity check without encryption (Protection Verify, `--encryption verify`), sign every record (`--sign`, default off) (the two Signum compression switches are on the Configure tab's **Compression** card),
post-quantum (`--encryption-pq`, shown in an encryption build unless built `--no-pqc`, default off), trust (`--encryption-trust`, and `--verify-trust` for verify), set-up timeout
(`--encryption-wait`), key directory (`--key-dir`, next start); this station's key pair (generate,
copy, save, send over the air, export the private key); import of key blocks (with **I compared the fingerprint
with its owner**: pre-approved, stored verified at once); known stations
(verify by fingerprint, replace a changed key, export, delete, add) and keys received over the air (review, accept,
reject); pre-shared keys (generate, set, from a passphrase, export, delete); **Readiness** (green / amber / red per
item and per known station: would a link work if encryption were switched on now, and what to do; **Check again**,
**I backed up the keys**); **Rosters** (import a roster, trust a signer key by its fingerprint, export this station's
verified stations as a roster, signed or not, this station's signer key, the rosters held and the trusted signers;
[Rosters](encryption-keys.md#rosters)). In signum-comms the cards show the switch (Off / Signing), the keys, Readiness
and Rosters, and none of the link-protection controls. With the switch off, the Network tab's signing fields (Grants,
the Soundings tab's signing keys) give way to a line saying signing is off, as in a build without signing.

**Settings file:** the file this run uses (none with `--no-config`), whether
it was read at this start, and the order (the file first, then the command
line). An answer that refuses a value (out of range, a malformed address) is
shown below it and nothing is written.

### Sounds

The Configure tab's **Sounds** card gives the GUI audio cues, short tones made in the browser (no sound
files). Each one is on or off by itself, all are on by default, and a **Play** button beside each one lets
you hear it. The settings and the volume are kept in that browser, not by the station, so each computer
or browser can have its own.

| Cue | When |
|---|---|
| Incoming chat connection | another station links to this one for chat (not your own call) |
| Chat message received | a chat line arrives |
| Chat message acknowledged | a chat line you sent is delivered |
| Incoming sync connection | another station calls this one to sync (not your own call) |
| Sync finished | a sync, either way round, has ended |
| Mail received | an e-mail through a mail gateway arrives in the Messages inbox |
| Message received | a Signum message arrives in the Messages inbox |
| File received | a file sent to this station arrives in the Messages inbox |

A cue plays only in an open page. Browsers play no sound in a page until it has had a click or a key
press, so a page that was just opened, or reloaded, stays silent until you click in it once.

## Terminal tab

![Terminal tab](../images/gui-terminal.png)

The command interpreter, exactly as on the serial port: the `cmd:` prompt,
every [console command](commands.md), `C CALL` to connect, then converse
(type text to send it).

- Click into the terminal and type. **Esc** gives one command line during a
  link, **Ctrl-D** an orderly disconnect (QRT), **Ctrl-Y** a break-in while
  receiving or a changeover while sending; the buttons do the same. In
  every mode text typed while receiving waits for the other station's
  changeover or Ctrl-Y, unless Auto break-in is on ([Modes](modes.md#how-a-link-works-arq)).
- **Local echo** (on by default, remembered by the browser): the
  interpreter does not echo what you type, so the page shows it itself.
- **Clear** empties the screen.

## Log tab

Signum's log, the same lines it writes to its terminal or log file (the last
500 lines are kept). **follow** keeps the newest line in view; **Clear**
empties the view.

## Messages tab

Messages and mail in one place. You write the message; the network finds the way. Each message is a
[bundle](bundles.md): it goes from station to station over whatever links exist (radio first; the internet only
where [routing](routing.md) allows it), and a receipt comes back when it is delivered. You never choose a
transport or a next hop here.

**New message.**

| Field | |
|---|---|
| **To** | a call sign, an `@label`, or an internet address (`Bob <bob@example.org>`; internet mail goes through a [mail gateway](gateways.md#mail---gw-mail-file), which is still in development: incomplete and untested). Several: a comma between. As you type, the stations and labels on the network map are suggested (Up/Down, Enter or Tab picks one). An internet address goes as mail through the nearest mail gateway (`@INTERNET`, [gateways.md](gateways.md#mail---gw-mail-file)); the line under the field names the gateways on the map, and warns when there is none (the mail then waits at this station until one appears). An `@alias` ([nodes.md](nodes.md#aliases-distribution-lists)) is suggested with its owner and how many stations and internet addresses it holds; a call with several nodes with the node its mail goes to |
| **Subject** | optional for a station. With a subject (or an attachment) a station gets it as mail (a `.eml` file), without one as a plain message (fewer bytes on the air). An `@label` always gets a plain message, the subject as its first line |
| **Text** | the message |
| **Priority** | routine (the default), priority, emergency (goes before everything else), bulk (after everything else; the only class that may take the internet as a head start where a radio path exists too). The [classes](bundles.md#how-it-works) 4, 3, 0 and 5 |
| **Expires** | when the network stops trying and deletes every copy: **by priority** (the default: the priority's lifetime, 30 days for routine, 14 for priority, 7 for emergency; shown beside it), **after…** a duration (`12h`, `2d`, `1w`, `1d12h`), **at…** a date and time (in your local time; sent as UTC, shown beside it), or **never** (kept until delivered or cancelled). A date already past is refused at Send. The Route line warns when the network expects it to arrive after that ("would arrive too late": it would be dropped at once, not sent). [Bundles: Expiry](bundles.md#expiry) |
| **Attach** | one file, up to 600 KB (bigger: a sync folder's `to/CALL/`, [bundles.md](bundles.md#sending-something)). To a station or an internet address it travels inside the mail; to an `@label` as a file bundle beside the message |
| **Route** | the router's answer before you send, per recipient: the way (`via TESTB rf-ip → TESTG rf-ip`) and the expected delivery time; with an attachment the airtime toward the next hop and the parts it is split into; or why it would wait (*held: no route to N0XYZ yet*, *no mail gateway on the map yet*: it is kept and goes as soon as a way exists, until its lifetime ends), or a refusal (more airtime than the daily budget, [sync.md](sync.md#what-is-sent-and-what-is-not)). An alias is shown expanded: each member with what it is (station, internet address by mail, through which nested alias) and its own route and expected time, and notes for loops or members dropped |

**Sent.** Each message with its status, live: *queued* (goes with the next sync with the next station), *on its
way via TESTB* (with the expected time), *held* (and why), *delivered at 2026-12-21 14:02Z (verified)* (the
receipt came back, signed by the destination: [signatures](bundles.md#signatures)), *expired, not delivered*,
*failed* (and why), *expired early: it would arrive too late* (the network expected it after its expiry and spent no
airtime on it). Each shows when it **expires** (or *never*) and its **age**. A message for several recipients, or a file in several parts, shows each. Mail to an alias
lists **each member** with its own status (*TESTC: delivered ... (verified)*, *bob@example.org (internet, by
mail): on its way*). A message for several stations goes as ONE bundle ([bundles.md](bundles.md#one-bundle-for-many-destinations)):
its line says *one copy for 4 destinations via TESTHA*, then each destination with its own answer; where a station
on the way split it, *split here: 2 via TESTA, 3 via TESTB*; for a portable or mobile member, *staged at TESTHB1,
TESTHB2 (mobile destination TESTB2)* and, once it took a copy, *delivered at TESTHB2; staged copies at TESTHB1
withdrawn* ([routing.md](routing.md#portable-and-mobile-destinations)). The Sync tab's bundle list says the same per
copy, and a staging station's copy ends as *withdrawn*. **Cancel**
withdraws what is still on its way (a copy already handed to the next station cannot be called back, and may
still be delivered); **Send again** sends a failed or expired message again as a new one (with an attachment:
write it again and attach the file, which is not kept here).

The Sync tab's **Messages and outbox** list shows every bundle still on its way with its age and when it expires.

**Inbox.** What arrived for this station: messages, mail (from stations, and from the internet through a
gateway: *from bob@example.org, by TESTG*) and files sent to it. Unread ones are bold, and the tab's badge counts
them; opening one marks it read. Each shows its signature: **verified** (signed by the sending station's node
key, and it checks), **not verified** (no key for that station here yet, or not signed), **signature failed**
(it may not be from that station). Mail from the internet is verified as brought in by the gateway; the internet
sender itself cannot be checked. In [training mode](training.md) every message of the training network is marked
TRAINING, and so is the compose form. **Reply** fills in the recipient and `Re:` subject, **Forward** the
text; **Conversation** under a message lists the others with the same correspondent and subject, both ways.

**Attachments.** A received mail lists its attachments, each with **View** (opens it in a new browser tab:
pictures, PDF and plain text show there; anything else downloads) and **Save** (downloads it under its own name).
A received file has the same two buttons. They read the kept `.eml` or file on the station (up to 3 MB through
the page; a bigger one is named with its path under the sync folder). A Winlink form's attachment
(`RMS_Express_Form_*.xml`) also has **Form**: its values shown with the labels of this station's adapted form,
and **Fill in … with these** to open that form in the Forms tab with them ([Winlink Standard
Forms](forms.md#arriving-from-outside-the-xml-read-back)); the form's own viewer is never run.

**Folders, as in a mail client.** **Inbox** and **Sent**, plus **Archive** and **Trash**, which hold both
directions. **Archive** takes an item out of the Inbox or Sent and keeps it (archived items are kept when the
lists are trimmed to their newest 2,000). **Delete** moves it to the **Trash**; from there **Restore** puts it
back, and **Delete for good** removes it together with its kept file under `inbox/` (a sent item's record only:
what was sent stays sent). The Trash empties itself after 30 days, or at once with **Empty Trash**. Every item in
a list has a tick box; ticked items get the buttons above the list (Archive, Delete, Mark read/unread, Restore,
Delete for good), and the top box ticks them all. Items in the Trash do not count as unread.

The list is the station's, not the browser's: every page open on the station sees the same, read marks
included. It is kept in `.hf-sync/bundles/messages.json` under the sync folder; the messages themselves are in
`inbox/messages/<SENDER>/` (`msg-...txt`), `inbox/mail/<SENDER>/` (`mail-...eml`) and `inbox/files/<SENDER>/` (files under their names; [Folder layout](sync.md#folder-layout)). WebSocket requests: `msg_list`,
`msg_send`, `msg_preview`, `msg_read`, `msg_cancel`, `msg_resend`, `msg_delete`, `msg_attachment`, `msg_move`, `msg_purge`,
`msg_empty_trash` ([src/web/README.md](../../src/web/README.md)).

## Forms tab

The form library, the form to fill in, and the reports ([Forms](forms.md)). Above the library:

| Control | |
|---|---|
| **New form**, **Import…** (and **Edit as new version** in a form) | make or load a definition ([The definition](forms.md#the-definition)) |
| **Update Forms** | download Winlink's current Standard Forms over this station's internet connection and adapt them ([Winlink Standard Forms](forms.md#winlink-standard-forms)); never over the radio. Beside it the status: the step while it runs, then the version installed, when, and how many were adapted fully, approximately or failed (hover: the ones that failed and why), or why it failed |
| search box | filters the library by title, name or folder |

The library is grouped: **Made here**, **Received**, **Winlink Standard Forms** (folded by Winlink's folders).
A form adapted only approximately is marked *approx.*; one with a second definition of the same name and
version from another station is marked (*1 other*; [Versions and the issue time](forms.md#versions-and-the-issue-time)).
An adapted Winlink form shows where it is from, how well it was adapted and the notes, and has **Winlink copy**:
the message Winlink Express and Pat expect for the answers in the form (text and `RMS_Express_Form` XML, each
with a Save button). Each received or sent report of such a form has **Winlink** for the same. The destination
box takes a call, an `@label` (a group gives every member a copy) or an internet address (`name@domain`,
`CALL@winlink.org`), which sends the report as mail through a mail gateway, an adapted Winlink form in Winlink's
format.

## Network tab

The network map as a table: every station's signed [node record](nodes.md) and every
[alias](nodes.md#aliases-distribution-lists), and the settings for what this station owns. Nothing here is
edited as JSON. It works with no internet: everything comes from the records that sync brought.

- **Find** filters both tables by call, label, service, alias or member; **show** picks every node, valid only,
  expired or revoked, calls with several nodes, gateways and relays, nodes with labels, or this station's call.
- **Nodes**: node name (with *✓ N0GQ* when its call key checks), labels, position (at the precision it was sent),
  links, services, valid until (and expired or revoked), trust and key fingerprint. A call with several nodes gets
  a heading line (*N0GQ · 2 nodes · mail home N0GQ-2*) with its nodes under it. A click shows everything the
  record says, links with speed and reliability included (a LAN link says *LAN: part of the mesh*, an internet one
  *internet: an accelerator only*), the **LAN** addresses it is called at beside the **Internet** ones, and its **watch plan** (UTC): each transport and
  frequency, the times and days, whether it answers calls there, where the entry came from, and *now* on the ones
  that hold at the moment. Find also matches a transport or a frequency in a plan. On the Soundings map, a station
  known only from its record shows the transports and frequencies it is listening on now beside its labels.
- A node's area shows beside its name (*area B · backbone*).
- **Active list** (shown when this station has an area or holds the list): every station of every area that a
  backbone node's summary lists: call, area, when it was last seen, its labels and which backbone nodes list it.
  A station not seen within 48 hours is greyed (*quiet*); *record held* marks one this station also holds the
  record of. The heading counts the stations and how many are active.
- **Aliases**: name, owner, members, what it expands to (*2 station(s), 1 internet*) and valid until. A click
  shows the full expansion and any notes, and **Write to @NAME** opens the Messages tab.
- **raw JSON**: the selected record or alias as signed (envelope and body), read only.
- **New alias**, or a click on one of ours, opens the editor: the name, what it is for, and the members as chips.
  The member field suggests calls, `@labels` and `@aliases` from the map; Enter adds what is typed (an internet
  address too). Adding an internet address shows a warning that every station on the map can read it, and
  Publish asks again. **Withdraw** retires the alias. Another owner's alias opens read only.
- **This station**: our **labels** (`HQ, ALL-NM (group)`), **services**, whether our record carries the
  **position**, the **watch** plan we declare (one entry per line, as `--watch` takes it:
  `vara-fm 145050 00:00-24:00 daily`; **Set watch**; the line under it lists what the record also carries from
  `--watch`, the external modems and the active schedule, and anything left out over the limit of 32;
  [The watch plan](nodes.md#the-watch-plan-modems-and-frequencies-by-time-of-day)), the **area** and whether this
  station is a **backbone node** (**Set area**; empty = none, the flat mesh; the line beside it says what is in force
  for the run when `--area` / `--backbone` set it, this area's backbone nodes on the map, and, as information only,
  when there is one or none; [Areas and the backbone](routing.md#areas-and-the-backbone)), **Power** (a checkbox: emergency power available in an outage, shown as a lightning mark after the call on the map and in the node list; saved at once; [Emergency power](nodes.md#emergency-power)), **Operation** (checkboxes fixed, portable, mobile, any combination or none; **Set**; shown as F / P / M tags after the call in the node list and on the Soundings map, in full in Details; [Fixed, portable, mobile](nodes.md#fixed-portable-mobile)), the **call key** (Make, Import, Export with a confirmation: it is a secret; Forget), the **mail
  home** for a call with several nodes, and **grants** (make one as a label's authority; add one we were given).
- **This station → Post office** ([post offices](postoffice.md)): the primary and an optional backup office,
  **send all mail through it** (the smart host), **route directly after N h with no word from it** (the fallback),
  **Set**, and **Collect now** (a sync with the office). The line under it says whether the office is in use (both
  records agree) or why not, and what each office said waits there for us at the last sync.
- **This station → Offer one**: make this station a post office: for anyone who names it or for listed calls,
  node ids and `@labels`, the retention in days and the quota in MB a user; **Save**. While it is on, a
  **Mailboxes** table lists every user served: messages held, bytes, the oldest, and copies from the other office
  (hover a row for each message).
- In the Messages tab, a message held at the recipient's post office shows *held at the post office HQ-1:
  delivered when N0XYZ collects it*.
- A warning line, with the tab's badge counting it, lists what waits for a person: a changed node key
  (**Accept this key**), a node under another call key (**Accept this call key**), an alias defined by someone
  other than the owner pinned here (**Accept**). It also lists each station whose record was refused for its
  network flavor ("N0XYZ runs alpha-2, this station alpha-1: update this station"). Nothing can be accepted
  there: one of the two stations has to be updated ([Compatibility](compatibility.md)). A station's details
  show the flavor its record names under **Flavor**.

At phone width the details and the editor go under the tables.

## Chat, Sync, Schedule and Soundings tabs

Each has its own page; what is new in 3.0.0-pre5 is listed here.

- **Chat** ([Chat](chat.md)): Call & chat goes over whichever transport reaches the station, as a sync does; the
  status line says which ("linked with N0XYZ via ...", then "last chat via ..."). With the switch on, the line also
  says how the link is protected. The **smiley** button next to **Send** opens an emoji picker: categories, search by
  name or keyword, a skin tone, recently used ([Emoji](chat.md#emoji)). The notices in the conversation (linked with,
  chat ended and the like) show the time they happened, as the chat lines do.
- **Chat and Sync: the station's map entry.** Picking a station (typing its call and leaving the field, clicking a
  conversation or a folder) selects the modem and tunes the radio from its map entry for the current UTC time; a line
  under the call field says what was chosen and done ("TESTB listens now on KISS, 145050 kHz (map entry, 00:00-24:00
  UTC): radio tuned", in yellow when the radio was not tuned or the tuning failed). **Use my own modem and frequency**
  opens a modem list, a kHz field and an optional mode, applied with **Use**, for that station until unticked
  ([Transports: picking a station](transports.md#picking-a-station-its-map-entry)).
- **Sync** ([File sync](sync.md)): the status says which transport carried the sync, and the **Messages and
  outbox** list shows each bundle on its way with its route and expected time ([Routing](routing.md#what-you-see)).
- **Schedule** ([Scheduler](schedule.md)): the editor's **transport** column (with an external transport, `sound`
  and `probe` entries are a connectivity probe), the ALE box, and **Link probe** (below).
- **Soundings** ([Soundings](sounding.md), [Positions](position.md)): the channel chart, with probe rows marked by
  transport, and the offline map; a station known only from its record shows beside its labels the transports and
  frequencies its watch plan says it listens on now.
- **Beacons** ([Beacons](beacons.md)): **send beacons** and the interval (15-60 min) apply at once and are kept for
  the next start; the line beside them says, per modem, how many were sent, when the next is due or what it waits
  for, and the payload. **Heard in the last 24 h**: one row per station, a mark at each time it was heard (orange: a
  Signum beacon, grey: another program's ID or beacon). **Stations heard**: call, last heard, count, the map entry's
  letters (F P M, the lightning mark for emergency power; "not Signum" for a foreign frame), every other field the
  beacon carried (unknown ones too), the medium and modem, kHz, S/N (none of today's modems gives one), first heard,
  **Forget**. The Configure tab's **Beacons** card has the same switch and interval plus the expiry and the map
  hours. On the **Soundings** map a station heard within the map hours whose map entry has a position is an orange
  triangle labelled "beacon N min ago". Hidden in modem only and in `signum-modem`; `signum-comms` has the tab but no
  map.

## Link probe (Schedule tab)

Under the ALE box on the Schedule tab, **Link probe** runs the connectivity check of
[Probes over external modems and IP](sounding.md#probes-over-external-modems-and-ip) by hand: pick the transport
(VARA, ARDOP, AX.25, KISS, SCS or TCP), type the station in the call box (a call, a list, `@LABEL` or `*`), and press
**Probe link**. The result (answered with the round trip and what the modem reported, or the reason for the failure)
is added to the lines under the box, and the Soundings tab's chart shows it as *answered/sent* per UTC hour (green
after an answer, red after a failure, details in the tooltip) in a row marked with the transport. The schedule editor
has a **transport** column: with an external transport, `sound` and `probe` entries are the same probe.

## Logins

When Signum runs with `--web-auth USER:PASS`, the browser asks for that user
and password (HTTP Basic). With `--ws-auth USER:PASS`, the page shows a
**WebSocket login** box. See
[Logins and security](connections.md#logins-and-security).

## The TUI (terminal front panel)

![The TUI](../images/tui.png)

```
signum-tui [ws://HOST:PORT/] [--auth USER:PASS]
```

`signum-start` runs it for you. On its own, from the source tree it is
`tui/signum-tui`; installed, `/usr/local/share/signum/tui/signum-tui`.
The default address is `ws://127.0.0.1:8770/`. It needs only Python 3
(curses); it works over SSH.

It shows the same front panel in character cells (display, readouts, lamps,
tuning row, Disconnect button), the CPU temperature and CPU health on the top
line (with the reason and what to do on two lines below while it is not OK),
the received text, and a command line (`cmd>`) that you edit locally. The `PEER` lamps (Signum,
Other) are beside the second row of readouts. In a build with encryption
an `ENCRYPTION` line under the tuning row shows its state ([Encryption](encryption.md#in-the-gui));
the `CRYPTO` commands work on the command line.

| Type | Does |
|---|---|
| a command and Enter | a terminal command (`MYcall`, `MYLevel 2`, `CPUadapt 0`, `C N0CALL`, `D`) |
| `>text` | sends `text` on the link |
| `/c CALL` | connect |
| Ctrl-D | the Disconnect button (`D`; again while in progress, `DD`) |
| `/d`, `/dd` | disconnect, disconnect at once |
| PgUp, PgDn | scroll the received text |
| Up, Down | command history |
| `/q` or Ctrl-C | quit (under `signum-start` this also stops Signum) |

`signum-tui --once` prints one frame as plain text and exits (for scripts).

For a small screen on the computer itself (a 3.5" LCD on a Raspberry Pi) there is a
cut-down front panel as well: [The LCD front panel](lcd.md).
