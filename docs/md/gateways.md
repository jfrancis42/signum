# Gateway services

A station with an internet connection can offer services to the stations that only have radio. Each service is a
**label** on the [network map](nodes.md), a **request bundle** to it and a **reply bundle** back. The user never
picks a transport: the [router](routing.md) carries the bundles over whatever links exist. Two services are
built, each off until its option is given:

| Option | Label | What it does |
|---|---|---|
| `--gw-spacewx on\|URL` | `@SPACEWX` (group) | fetches NOAA SWPC space weather and sends a small signed bulletin to every station that subscribes |
| `--gw-mail FILE` | `@INTERNET` (anycast) | **in development: incomplete and untested.** Sends stations' mail to the internet by SMTP, and brings mail for `CALL@domain` back over the air |

Both appear in the gateway's node record (services `spacewx`, `mail`). The labels are not written to the
station's label settings, so turning the option off removes them.

## Space weather (`--gw-spacewx`)

**At the gateway.** It reads six small public files from `services.swpc.noaa.gov` (no key needed): the 10.7 cm
solar flux, planetary Kp, the latest X-ray flares, the NOAA R/S/G scales, the solar wind speed, and the alerts.
Each file is read at most every 15 minutes (the flux hourly), kept under `.hf-sync/gateway/spacewx/`, and backed
off after a failure (2x, 4x, ... up to 4 h). SWPC data more than 3 hours old is not published (26 h for the
flux, which SWPC updates three times a day). `--gw-spacewx URL` reads the same paths from another server, such
as a mirror or a test server.

A bulletin is published every 2.5 hours, or within 30 minutes of a material change: Kp up or down by one (or a 24 h
maximum of 4 or more moving), a new alert, the X-ray class changing letter at C or above, a new M or X flare, an
R/S/G scale changing, or the flux changing by 5. It goes to `@SPACEWX` as a class 2 bundle of type `wx`. It lives 3 hours, and supersedes the earlier bulletin
still queued anywhere, so only the newest travels. There is no receipt and the source does not resend it: the
next bulletin replaces it.

**The bulletin** is binary, about 50 bytes plus a 64-byte Ed25519 signature made with the gateway's node key.
Receivers check the signature against the gateway's node record. It holds:

- the observation time;
- the SFI;
- Kp now with its age, and the 24 h maximum;
- yesterday's A index;
- the current X-ray class;
- the last flare's class and age;
- R/S/G;
- the solar wind speed;
- the alerts, warnings and watches of the last 24 h as SWPC codes, for example `WARK04` ("warning: Kp 4
  expected").

Unknown fields are skipped, so the format can grow. Real data on 2026-12-21: `SFI 82, Kp 1 (24 h max 3), A 6,
X-ray B1.4, last flare B2.7 61 h ago, R0 S0 G0, wind 353 km/s`: 48 bytes and the signature.

**At a receiver.**
- Tick **receive space weather** on the Soundings tab, or send `spacewx_subscribe`. This joins the `@SPACEWX`
  group, and the station's next record says so.
- The newest bulletin is shown on one line at the top of the Soundings tab; hover over it for the alerts.
- It is kept in `.hf-sync/spacewx/`.
- It raises the event `spacewx received <source> <text>` (`--on-event`, MQTT, the station log).
- A bulletin whose signature fails is refused. One from a station whose record is not known yet is shown as
  "not checked".

The [scheduler](schedule.md) does not use the bulletin yet. Signum has no propagation predictor that takes space
weather; the bulletin is there for the operator and for scripts (the API and the event).

## Mail (`--gw-mail FILE`)

**Still in development: the mail gateway is incomplete and untested** (no real mail server has been used in
either direction yet). Do not rely on it for real traffic. Mail between Signum stations does not use it.

This gateway is internet e-mail (SMTP/IMAP), not Winlink. Winlink goes through Pat or Winlink Express over
Signum's modem; a built-in Winlink client is a future goal, which also needs the Winlink team's approval
([What's new: a full Winlink client](whats-new-3.md#future-a-full-winlink-client)).

**Sending.**
- The Messages API's `mail_send` takes `to`, `cc`, `bcc`, `subject` and `body`.
- An internet address (`name@domain`) makes one bundle of type `mail` to `@INTERNET`. A call sign in the list
  gets its own copy as an ordinary bundle.
- The nearest gateway takes the internet copy and sends it to its smarthost by SMTP through `curl`, `From:
  CALL@domain`.
- The sender's bundle is marked delivered. Its receipt says "sent to the internet by GW at <time>", or "accepted
  by GW; its mail server did not take it yet" when the smarthost is down.
- A spooled message is tried again for 48 h, and then comes back as a bounce from `MAILER-DAEMON`. A permanent
  refusal (5xx) on the first try fails the bundle with the server's answer; one on a retry bounces at once.
- A refusal at the gateway fails the bundle, with the reason in the receipt.

**Receiving.**
- The gateway reads a local Maildir every `poll_s` (default 60 s, at least 5). Use fetchmail, mbsync or the MTA's own delivery to fill it.
  IMAP is not built in.
- A message for `CALL@domain` or `plus+CALL@domain` (in To, Cc, Delivered-To, X-Original-To or Envelope-To)
  becomes a mail bundle to CALL, class 4 by default.
- Only the plain text is kept. HTML-only mail is turned into text, and character sets are converted to UTF-8.
- Text over `max_in` is cut, with a note.
- Attachments over `in_attach_max` (default 0: all) are held at the gateway under
  `.hf-sync/gateway/mail/held/`, with a note to the receiver.
- At the receiver, the mail is written as an `.eml` file under `inbox/mail/<SOURCE>/` (the station that sent it: the gateway for internet mail; [Folder layout](sync.md#folder-layout)) and raised as a `mail received`
  event.
- Taken messages move to the Maildir's `cur/`. Refused ones go to `.hf-sync/gateway/mail/refused/` with a `.why`
  file.

**Never an open relay.** The gateway sends for a station only when all of these hold:

- it has a valid node record for the station (it is on the map);
- the mail bundle is **signed by that station's node key and verified** here ([signatures](bundles.md#signatures)),
  so no other station can send mail under an allowed call. Mail from a station whose key is not known yet waits
  at the gateway for its record (checked every pass until the bundle expires); unsigned mail is refused ("not
  signed"), and a bad signature is refused ("signature failed"), the station it claims to be from told by a
  failed receipt;
- the operator allows it: `allow` (a list of calls) or `allow_any_known: true`. A node of a call with several
  nodes ([nodes.md](nodes.md#one-call-several-nodes)) counts as its call when its call key checks: `allow: ["N0GQ"]`
  covers `N0GQ-2`, and its mail goes out `From:` the call (`N0GQ+signum@...`), so replies reach the call's mail home.

The sender's bundle shows `delivered (verified)` when the receipt comes back signed by the gateway (a holder of
`@INTERNET` on the map).

Inbound mail is accepted only from:

- addresses the station has written to through this gateway (`allow_in_replies`, on by default);
- patterns in `allow_in`, such as `{"N0GQ": ["*@example.org"]}`;
- bounces (`allow_bounces`).

There is also a daily cap per station (`max_per_day`, 50). The inbound checks read the message's `From:`, which anyone on the
internet can forge, so let the MTA in front of the Maildir reject mail that fails SPF/DMARC; Signum does not
check them.

```json
{"domain": "gw.example.org", "plus": "signum", "smtp": "smtp://smtp.example.org:587", "starttls": true,
 "auth_file": "/etc/signum/smtp-login", "envelope_from": "signum@example.org",
 "allow": ["N0GQ", "N0BBB"], "allow_any_known": false, "allow_in": {"N0GQ": ["*@example.org"]},
 "maildir": "/var/mail/signum/Maildir", "poll_s": 60, "max_out": 262144, "max_in": 16384,
 "in_attach_max": 0, "in_class": 4, "max_per_day": 50, "retry_h": 48}
```

`auth_file` holds one line, `user:password` (mode 0600). It is handed to curl in a temporary config file, never
on its command line. `smtps://` gives TLS from the start; `smtp://` with `starttls` requires STARTTLS.

**Amateur rules, briefly.**
- The gateway's operator is the control operator for what it puts on the air, so the allow list is theirs to
  keep.
- Nothing is encrypted on RF. Only the internet hop (STARTTLS/TLS to the smarthost) is.
- Business or pecuniary content is the users' responsibility, as with any amateur message system.
- Mail goes out under the station's own call, `CALL@domain`, never under the gateway's.

## API and events

| WebSocket request | Answer (a `sync` event) |
|---|---|
| `spacewx_get` | `spacewx`: `{"event":"current","bulletin":{...},"gateway":bool,"subscribed":bool}` |
| `spacewx_subscribe` `on` | `spacewx` as above |
| `mail_send` `to`, `cc`, `bcc`, `subject`, `body`, `class` | `mail_result`: `ok`, `error`, `ids` |
| `gateway_status` | `gateway`: what this station offers, SWPC fetch state, the mail spool and refusals |

Events by themselves: `spacewx` (`published`, `received`) and `mail` (`received`, `sent`, `spooled`, `refused`,
`refused_in`, `inbound`, `bounced`), also as `--on-event` / MQTT `spacewx <event> <source> <text>` and `mail
<event> <source> <destination> <subject>`.

## The same pattern for other services (not built)

Each is a label in the gateway's record, a request bundle to the label (anycast, so the nearest gateway answers),
and a reply bundle back to the source, with the same allow-list and receipt rules as mail.

- **Winlink gateway proxy** (`@WINLINK`). The request is a mail bundle addressed to a Winlink address. The
  gateway submits it to a CMS by B2F over telnet (Pat as a library or a subprocess) under the user's own call,
  and polls the CMS for that call.
  Open questions:
  - Winlink requires the user's own password, so the gateway would hold it. Per-user secure login, or only for
    stations that trust that gateway?
  - Is a third-party gateway like this within Winlink's terms?
  - Polling for many calls.
- **Web and AI queries** (`@WEB`, `@AI`). The request is a URL or a question with a size cap. The reply is text
  only, cut to fit the class.
  Open questions:
  - Who pays for the AI calls, and the daily caps.
  - Content on amateur frequencies: the gateway operator answers for what goes out. Filters, or a whitelist of
    sites?
  - Caching identical requests.
  - No encryption, so no logins.
- **SMS and Signal bridges** (`@SMS`, `@SIGNAL`). Like mail, with a phone number as the recipient and replies
  matched by number.
  Open questions:
  - The phone side needs an account per gateway, and replies must be tied to the right station: one shared
    number with a prefix, or a number per station?
  - Abuse: anyone with the number can put text on the air through the gateway, so allow lists per station are
    needed.

Shared open questions:
- Every bundle is signed by its source's node key ([signatures](bundles.md#signatures)), and the mail gateway
  sends only mail whose signature it verified. New services should do the same (`Bundles::must_verify` for
  their request type). What a signature cannot prove: that the person at the station is who the call belongs
  to. A stolen node key signs like the real one until the station revokes it ([nodes.md](nodes.md)).
- `@SPACEWX` copies are made at the source, one per member. Each member is listed in the gateway's records, so
  this scales to tens of subscribers, not thousands; a true flood is in the bundle plan.
