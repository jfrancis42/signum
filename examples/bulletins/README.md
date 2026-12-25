# A daily bulletin to every member

Sends the day's bulletin (a text file, a folder of dated files, or NOAA's public space-weather text) to a group label such as `@ALL-CLUB`. Store-and-forward carries a copy to every member; the newest bulletin replaces yesterday's everywhere.

Python 3.7 or later, standard library only. It needs the full suite (`signum-all` or `signum-comms`; `signum-modem` has no network features).

**Files**

- `bulletin.py`: the sender (outbox mode, or API mode with a real lifetime)

**Quick start** (`--help` lists every option)

```
bulletin.py --to @ALL-CLUB --from ~/club/bulletins --peer N0AAA          # daily, on its own timer
bulletin.py --to @ALL-CLUB --from ~/club/today.txt --peer N0AAA --once
```

The full guide, with setup, details and caveats: [docs/md/example-bulletins.md](../../docs/md/example-bulletins.md) (also a chapter of the user guide PDF).
