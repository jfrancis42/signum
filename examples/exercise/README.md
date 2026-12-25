# Exercise traffic for drills and training

Plays a scenario's messages, files, forms and form reports into Signum stations one step at a time (each Enter, or every `--auto` minutes), so a drill has realistic traffic. `--reset` clears everything so the exercise can run again from the start. The sample scenario, EXERCISE SPRING STORM 27, is a three-day Colorado blizzard: a county EOC in Kiowa, a shelter and a fire station in Elizabeth, an ARES team at Agate. Every message is marked EXERCISE.

Python 3.7 or later, standard library only. It needs the full suite (`signum-all` or `signum-comms`; `signum-modem` has no network features).

**Files**

- `exercise.py`: the player
- `spring-storm.json`: the sample scenario (also a valid training-network scenario)

**Quick start** (`--help` lists every option)

```
signum-training start --dir ~/drill --scenario spring-storm.json   # a 4-station network on one computer
exercise.py spring-storm.json --training ~/drill
exercise.py spring-storm.json --training ~/drill --reset
```

The full guide, with setup, details and caveats: [docs/md/example-exercise.md](../../docs/md/example-exercise.md) (also a chapter of the user guide PDF).
