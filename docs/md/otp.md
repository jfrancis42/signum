# One-time-pad encryption (OTP)

Signum can encrypt an ARQ link with a **one-time pad** instead of its usual
[AES encryption](encryption.md). A one-time pad is a file of truly random bytes that both stations
hold; the data is combined with the pad and sent, and only someone with the *same* pad can read it.
Used correctly it is **information-theoretically secure** — the ciphertext gives an eavesdropper no
way to recover the message no matter how much computing power they have — which is a stronger
guarantee than any ordinary cipher. Used *incorrectly* it is worthless, so read the warnings below in
full before you use it.

OTP is off by default and, like AES encryption, is only in the program when it was built with
`./configure --enable-encryption` ([Building with it](encryption.md#building-with-it)).

> **WARNING: encryption is illegal on the amateur radio bands.** In the USA, 47 CFR 97.113(a)(4)
> forbids messages encoded to obscure their meaning, and most other countries have the same rule.
> Use OTP only where the law and your licence allow it (licensed commercial or government channels,
> for example), never on amateur frequencies. Turning it on asks for the `NOT-AMATEUR`
> acknowledgement, exactly as AES encryption does. You alone are responsible for using it lawfully.

> **Signum to Signum only.** OTP is not compatible with SCS modems' AES or any other modem.

## Read this first — the warnings that make or break OTP

A one-time pad's security rests entirely on a few rules. Signum enforces the ones it can, but two of
them are in **your** hands:

- **Never generate a pad from a password, a pass-phrase, a conventional cipher, or an ordinary
  (non-cryptographic) random number generator.** Doing so throws away the information-theoretic
  security and turns OTP into a weak stream cipher that is *easier* to break than AES. Use real
  entropy: a hardware random generator, dice, or at minimum the operating system's cryptographic
  generator. `signum --make-pad` uses the system CSPRNG (`getrandom`), which is the minimum
  acceptable source; for the highest assurance, supply your own pad from a hardware source.
- **A pad is single-use and pad reuse is catastrophic.** If the same pad bytes ever encrypt two
  different messages, an eavesdropper can recover both with no key at all. Signum never reuses a pad:
  it splits each pad so the two directions use disjoint halves, marks a pad used (durably, before any
  data) the moment a link agrees on it, and refuses a pad that is already used. **Do not defeat this**
  by copying "used" pads back, sharing one pad among more than two stations, or editing the
  bookkeeping.
- **Protect the pad like the secret it is.** Anyone who has a copy of the pad can read every message
  it protects. Guard the pad files and the medium you exchange them on as carefully as you would a
  key to a safe. A copied pad is a compromised link.
- **Exchange pads out of band only.** Carry them on a USB stick, hand them over in person, use an
  already-secure channel — **never send a pad over the radio** or over any channel you are trying to
  protect with it.
- **OTP hides the message, not the fact of it.** That a contact happened, when, with whom, and
  (despite compression) roughly how long it was, are all still visible. OTP protects content, not
  metadata.

## How Signum's OTP works

- **Pads live per peer.** A pad for station `W1AW` is a file in `~/.config/signum/pads/W1AW/`
  (the base callsign, no SSID). Both stations keep identical copies of the same pad files — the same
  random bytes — in their own `pads/<the other station>/` directory. The pad's **name is its id**;
  it can be a number, a word, anything.
- **Two halves, one per direction.** Each pad file is split in half. The station whose callsign sorts
  lower transmits from the first half and the other from the second, so the two directions never use
  the same bytes (the "two-time pad" that would break everything). Both stations work this out the
  same way with no negotiation.
- **A pad is agreed per link.** When a link comes up, the caller proposes its lowest-numbered unused
  pad; the other station accepts it if it, too, holds it unused, or refuses and the caller offers the
  next one. On agreement **both stations mark the pad used — on disk, fsync'd — before any data is
  sent**, so a crash can only waste a pad, never cause it to be reused. A pad that is already used is
  always refused, even if the other station asks for it.
- **Each record is encrypted and authenticated.** The data is compressed (zstd, as the AES path
  does — doubly worth it because pad is scarce), combined with the pad, and carries a one-time
  (Wegman-Carter) authentication tag so that any tampering, reordering, or replay ends the link
  instead of being passed on. The tag is itself one-time, keeping the information-theoretic
  guarantee.
- **When the pad runs out, the link ends.** Signum watches the remaining pad and ends the link
  cleanly between records when it is nearly gone. **It never falls back to clear text** — the only
  unencrypted bytes on an OTP link are the modem's own link-control and teardown framing, exactly as
  with AES. If the pad is missing, exhausted, refused, or a record fails its tag, the link **fails**;
  nothing is ever sent or passed on in clear ([The rule: never clear text](encryption.md#the-rule-never-clear-text)).

## Making and exchanging pads

Make a pad for a station:

```
signum --make-pad W1AW                 # a 1 MiB pad, next-numbered id, in ~/.config/signum/pads/W1AW/
signum --make-pad W1AW --pad-size 8m   # 8 MiB
signum --make-pad W1AW --pad-id trip1  # a chosen id instead of a number
signum --make-pad W1AW --pad-dir /mnt/pads   # a different pads root
```

Each pad holds roughly its own size in traffic, split between the two directions, minus a little
overhead. An 8 MiB pad carries on the order of a few MiB each way — size it for how much you expect
to send before you can exchange fresh pads.

Then **copy the exact file** to the other station, out of band, into *their*
`pads/<your callsign>/` directory under the same id. Both stations must hold byte-for-byte identical
pad files. You can also bring your own pad: any file of real random bytes works; its id is its
filename.

Turn OTP on:

```
signum --encryption otp --encryption-ack NOT-AMATEUR --call N0GQ ...
```

The acknowledgement is stored in the settings file after the first time, exactly as for AES
encryption, so later starts need only `--encryption otp`. At the console: `CRYPTO OTP NOT-AMATEUR`
(then `CRYPTO OFF`); in the GUI: the **OTP…** button on the Encryption card.

## Watching the pad: `signum-pad-watch`

A link fails the moment a pad runs out, so you want to make and swap fresh pads **before** that happens.
`signum-pad-watch` (installed beside `signum`) reports how much unused pad is left for each station, and warns
when one is low. It only reads the pad directory — it never transmits and never touches a pad.

```
signum-pad-watch                      # a table: remaining, ~tx (one direction), unused pads, used, next id
signum-pad-watch --low 1M             # exit non-zero and flag every peer under 1 MiB of pad
signum-pad-watch --low 1M --quiet     # print nothing unless a peer is low — for a cron job or systemd timer
signum-pad-watch --low 1M --run NOTIFY  # for each low peer run: NOTIFY <PEER> <bytes> <human>
```

`--run` is how you wire a low-pad warning to your own notifier (Signal, e-mail, MQTT, …): the command is run
once per low peer with the call sign and the bytes remaining as arguments. Point it at the same pads root
Signum uses — the default is taken, or pass `--pad-dir` / set `$SIGNUM_PAD_DIR`. Remember a pad is split in
two, so the **~tx** column (half the remaining) is what you can still send in one direction.

## What you see

All three front ends show the OTP state next to the usual encryption display:

- **GUI** ([The GUI](gui.md)): the Encryption card shows `OTP ENCRYPTED`, the agreed pad id, and how
  much of this station's pad is left (a percentage that turns to a warning as it nears empty); the
  front-panel Armed and Secure lamps are green on an OTP link (there is no SAS or key-to-verify — pad
  possession is the authentication).
- **TUI** and **LCD** ([The LCD front panel](lcd.md)): the encryption line/window shows `OTP`, the
  pad id and the percentage remaining, `SETTING UP` while a pad is being agreed, and `FAILED`
  (pad out, refused, or a bad tag) when a link ends.

## Options and commands

- `--encryption otp` — turn OTP on (needs `--encryption-ack NOT-AMATEUR` the first time).
- `--pad-dir DIR` — the pads root (default `~/.config/signum/pads`; also `$SIGNUM_PAD_DIR`).
- `--make-pad PEER` with `--pad-size BYTES` (k/m/g suffix; default 1 MiB) and `--pad-id NAME` —
  make a pad and exit.
- `CRYPTO OTP NOT-AMATEUR` / `CRYPTO OFF` at the console; the GUI's **OTP…** button.

See also [Encryption](encryption.md) (the AES mode, the shared "never clear text" rule, and building
with encryption) and [Command-line options](options.md).
