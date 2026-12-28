# Example: a message auto-responder

A station that answers simple questions by itself: send it `WX` and the newest weather reading comes back,
`PROP` and you get the latest space weather, `PING` and it tells you how long your message took. Useful at an
unattended relay or a remote site, and as a starting point for any "ask the station" service.

`examples/auto-responder/auto-responder.py` (installed as
`/usr/share/signum/examples/auto-responder/auto-responder.py`) connects to a station's WebSocket API, watches its
Messages inbox, and answers by keyword. Python 3.7 or later, standard library only (the script carries a small
WebSocket client of its own). It needs the full suite: `signum-all` or `signum-comms`, not `signum-modem`, which has no
messages.

## The keywords

The keyword is the first word of the subject, or of the text when there is no subject. Case and trailing
punctuation do not matter (`wx`, `Wx please`, `PROP?`).

| Keyword | The answer |
|---|---|
| `HELP` | the list of keywords |
| `WX` | the newest reading in `--wx-dir`, in one line: `WX nyc at 2026-12-22 20:00:00Z: 3.1 C / 37.6 F, 1012.4 hPa, RH 65%, wind 12.0 km/h NW, rain 0.0 mm/h`. The files are those of the [weather station example](example-weather-station.md) (`wx-*.json`, searched under the folder) |
| `PROP` | the newest [space-weather bulletin](gateways.md#space-weather---gw-spacewx) this station holds: `PROP SFI 145, Kp 2.33 (24 h max 4.33), X-ray C1.2, last flare M1.0 2 h ago, R1 S0 G0, wind 420 km/s; alerts WARK04 (observed 80 s ago, bulletin from N0HQ)`. A station that does not receive `@SPACEWX` answers `PROP: no space-weather data at N0HQ (it does not receive @SPACEWX)` |
| `PING` | `PONG from N0HQ at 20:41:11Z; your message took 7 s` |

Anything else gets no answer (`--help-on-unknown` answers it with the HELP line instead). Every answer starts
with `[auto]`. It goes back to the sender as an ordinary message (`msg_send`, class 4 unless `--class`), so it
waits for the next link to that station, like any other. A message with a subject is mail, and is answered as
mail (`[auto] Re: ...`).

## How it works

```
a station                                          this station
  "WX"  ------------ message ------------------->   inbox: the msg_in event
                                                     auto-responder.py: a keyword? allowed?
        <----------- "[auto] WX nyc at ..." ------   msg_send (to the sender, in_reply_to its id)
```

It uses the [WebSocket API](../../src/web/README.md): `subscribe` to the `sync` stream (where every message
event comes; it is not in a client's default streams), the `msg_in` event for each item that arrives in the
inbox, `msg_send` to answer, and `spacewx_get` for `PROP`.

## No reply loops

Two automatic stations must never end up answering each other. It never answers:

- its own messages, or anything from an internet address (mail through `@INTERNET`) or with no sender;
- files (only messages and mail);
- anything whose subject or first line starts with `[auto]` (every answer it sends does, so two copies of this
  script ignore each other) or `Auto:`, whose subject contains `[auto]`, or that says `Auto-Submitted:`;
- more than `--per-sender` answers (default 3) to one station in `--window` minutes (default 60), or more than
  `--max-per-hour` (default 20) in all. This also stops a loop with a responder that marks nothing.

Receipts and custody notes are not messages in Signum: they update a sent item's status and never reach the
inbox, so there is nothing to answer. Messages already in the inbox when it starts are left alone; one that
arrives while it is stopped is not answered later. The rate limits are kept in memory and start over when it
restarts.

Every decision is logged, one line each:

```
2026-12-22 20:41:11Z msg 45c3e03f from N0FLD: PING: answered: [auto] PONG from N0HQ at 20:41:11Z; your message took 7 s
2026-12-22 20:41:11Z msg 9dff1f27 from N0FLD: not answered: 3 answers to N0FLD in the last 60 min already
2026-12-22 20:41:11Z msg a6707cb8 from N0FLD: not answered: an automatic message
2026-12-22 20:41:11Z msg b423136e from N0FLD: not answered: no keyword ('HELLO')
```

`--dry-run` logs what it would answer and sends nothing: run it that way first.

## Automatic control: the rules (U.S.)

An answer this script queues is sent by Signum on the next link that carries traffic to that station. If nobody
is at the station when that happens (a scheduled sync, or this station answering a call), the transmission is
under **automatic control**. In the US, 47 CFR 97.221 allows automatic control of an RTTY or data station on HF
**only inside the automatic-control segments** of 97.221(b) (on 80-10 m: 3585-3600, 7100-7105, 10140-10150,
14095-14099.5, 14100.5-14112, 18105-18110, 21090-21100, 24925-24930 and 28120-28189 kHz); on 6 m and up anywhere
data is allowed. Outside them an automatic station may answer a station under local or remote control only at
500 Hz or less (97.221(c)), and Signum's links are wider. Otherwise a **control operator must be present** at
the control point while it transmits. The scheduler's rule checks apply this to scheduled calls
([The U.S. rule checks](schedule.md#the-us-rule-checks---rules-us-the-default),
[attended and unattended](schedule.md#control-attended-and-unattended)); they do not know about this script, so
choose the frequencies the station links on accordingly. This is the scheduler page's reading of Part 97, not
legal advice. Over the internet and other non-radio links the amateur rules do not apply.

## Running it

```
auto-responder.py --wx-dir ~/.local/state/signum/sync/FIELD1/shared/weather/nyc --log ~/.local/state/signum/auto-responder.log
```

- `--url ws://HOST:PORT/` (default `ws://127.0.0.1:8770/`), `--auth USER:PASS` (or `SIGNUM_WS_AUTH`) for a
  station with `--ws-auth`.
- `--wx-dir DIR`: where the weather readings are, for example the folder a field station's readings arrive in
  at HQ ([Example: a weather station](example-weather-station.md#3-at-hq)). Without it `WX` answers "no
  weather data at this station".
- `--per-sender N`, `--window MIN`, `--max-per-hour N`, `--class 3|4|5`, `--help-on-unknown`, `--dry-run`,
  `--log FILE`.

It reconnects by itself when Signum restarts. To keep it running, a systemd user unit:

```ini
# ~/.config/systemd/user/auto-responder.service
[Unit]
Description=Signum message auto-responder
[Service]
ExecStart=/usr/share/signum/examples/auto-responder/auto-responder.py --wx-dir %h/.local/state/signum/sync/FIELD1/shared/weather/nyc
Restart=on-failure
[Install]
WantedBy=default.target
```

`systemctl --user enable --now auto-responder` (and `loginctl enable-linger` so it runs without a login); the log
is then in `journalctl --user -u auto-responder`.

To add a keyword, add a branch where the answer is chosen in `main()` and a line to `HELP`. Keep answers to one
line: every byte goes over the air.

## Trying it without radios

`signum-loopback-default` runs two stations on one computer ([Two Signums on one
machine](running.md#two-signums-on-one-machine)). Start the responder against station A
(`--url ws://127.0.0.1:8771/`), and in B's Messages tab write to TESTA: `PING`, `wx`, `hello`. After a sync
(Sync tab, or the API's `sync_call`) A's log shows what it answered and why not; after the next sync the answers
are in B's inbox. Run a second copy against B to see the two ignore each other's answers.
