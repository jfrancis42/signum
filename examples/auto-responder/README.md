# A message auto-responder

Answers messages by keyword: HELP, WX (the newest weather reading), PROP (space weather) and PING. It never answers itself, internet addresses or other automatic messages, and limits how often it answers each sender, so two responders cannot loop. Read the guide page's notes on automatic control before running it unattended on the air.

Python 3.7 or later, standard library only. It needs the full suite (`signum-all` or `signum-comms`; `signum-modem` has no network features).

**Files**

- `auto-responder.py`: the responder (connects to the station's WebSocket API)

**Quick start** (`--help` lists every option)

```
auto-responder.py --wx-dir ~/.local/state/signum/sync/FIELD1/shared/weather/nyc
auto-responder.py --dry-run                # log what it would answer, send nothing
```

The full guide, with setup, details and caveats: [docs/md/example-auto-responder.md](../../docs/md/example-auto-responder.md) (also a chapter of the user guide PDF).
