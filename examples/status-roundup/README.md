# A station status round-up

HQ sends a *Station status* form (power, water, communications, people, a note) to a group label, then collects the answers as they come back: one summary line per report ("12 of 15 answered, 3 on generator") and a CSV file at the end. `collect` only summarises what has already arrived.

Python 3.7 or later, standard library only. It needs the full suite (`signum-all` or `signum-comms`; `signum-modem` has no network features).

**Files**

- `status-roundup.py`: HQ's side: send the form, watch and summarise the reports
- `station-status.json`: the form definition (edit the questions freely)

**Quick start** (`--help` lists every option)

```
status-roundup.py send --to @ALL-NM --wait 120 --csv ~/status.csv
status-roundup.py collect --since 6 --csv ~/status.csv
```

The full guide, with setup, details and caveats: [docs/md/example-status-roundup.md](../../docs/md/example-status-roundup.md) (also a chapter of the user guide PDF).
