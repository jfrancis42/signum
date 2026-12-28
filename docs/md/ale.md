# ALE: calling on the best channel, and probing paths

**ALE** (automatic link establishment) is how a station picks the channel to call
on, calls there, and finds out whether the path works, without an operator trying
frequencies by hand. Signum's ALE is its own, built from the parts it already
has. It is not MIL-STD-188-141 ALE and does not talk to radios that use it.

- the [narrow sounding mode](sounding.md): a 150 Hz frame, decodable near
  -21 dB S/N, followed by the CW ID;
- the [scheduler](schedule.md): where each station listens, and when, on a UTC
  timetable that travels by sync;
- the [channel chart](schedule.md#the-channel-chart-lqa): what each station has
  received, by station, channel and UTC hour, also exchanged by sync.

Two things use them:

| | What it does | Ends with |
|---|---|---|
| **ALE call** | picks the best channel the other station will be on, calls it there (CALL), and on its answer (ACK) starts the link | a sync with it on that channel |
| **Probe** | checks one path, both ways, at one frequency and time: PROBE, ACK, REPORT | both stations know how each hears the other; no link |

Probes can go in a schedule (action `probe`), so a station can check its paths
to other stations on different bands at different times of day, unattended
where the rules allow it. The results feed the next ALE call's channel choice.

ALE frames carry no signature in any build; in a build with signing, the sounding keys that sign soundings do
not sign ALE frames either ([Signing](signing.md)).

## The frames

All four are frames of the [sounding waveform](sounding.md), with the same
24-byte payload as a sounding (one code length for the receiver to search),
plain ASCII, and the sender's call in CW at 20 wpm after the frame. About 34 s
each.

| Type | Payload (24 bytes) | Meaning |
|---|---|---|
| `C` CALL | TO (10), FROM (10), channel id (4) | "TO, this is FROM, on channel CHAN: answer, a link follows" |
| `P` PROBE | TO (10), FROM (10), channel id (4) | "TO, this is FROM: answer; no link follows" |
| `A` ACK | TO (10), FROM (10), S/N (4) | "TO, this is FROM: I heard you at S/N dB" |
| `R` REPORT | TO (10), FROM (10), S/N (4) | "TO, this is FROM: I heard your ACK at S/N dB" |

Calls are space-padded on the right, A-Z 0-9 `/` and one `-` before an SSID. The
S/N is a signed whole number of dB in 2500 Hz (`-17`, `+3`), from the receiver's
measurement of the frame it answers. The frames are 8-bit clean underneath
(type, version, payload, CRC-16) like every sounding frame. A receiver with
`SOUNDRx` on decodes all of them. Those not addressed to it are logged and go in
its chart: hearing a station call someone else still measures the path.

## The probe

1. A sends **PROBE** to B.
2. B, which hears it, answers with **ACK** carrying how it heard A.
3. A sends **REPORT** carrying how it heard B's ACK.

Afterwards both stations have the path **both ways**: how A hears B, and how B
hears A. HF paths are not reciprocal, because each end's noise is its own. Each
station logs the result, for example `TESTB heard us at -14 dB; we heard it at -9 dB (7102 kHz)`,
sends an `ale` event, and keeps both numbers:

- what it received goes in its own chart (as with any sounding);
- what the other station told it (the ACK's or the REPORT's S/N) goes in
  `ale-reported.json` in the state folder, and counts as "how it hears us" in
  the next channel choice, until that station's own chart arrives by sync.

A probe needs no link and no sync. It takes about 2 minutes: three 34 s frames
and the decode delays.

By hand: the Schedule tab's ALE card (call, optional kHz, **Probe**),
`SCHED PROBE CALLSIGN [KHZ]`, or the API's `sched_probe`. In a schedule: an entry
with `action` `probe`, `peer` the station, and `khz` (or 0 for the current
scheduled frequency). A probe at a frequency of its own is an excursion, and
the radio goes back afterwards, as a sync's does. For a path survey, put probe
entries at different frequencies and times in a schedule:

```json
{"id": "p40", "days": "daily", "at": "14:00", "khz": 7102,  "action": "probe", "peer": "N0GQ-2", "control": "unattended"},
{"id": "p30", "days": "daily", "at": "14:10", "khz": 10145, "action": "probe", "peer": "N0GQ-2", "control": "unattended"},
{"id": "p20", "days": "daily", "at": "14:20", "khz": 14097, "action": "probe", "peer": "N0GQ-2", "control": "unattended"}
```

The probed station must be listening there at that time (its own schedule, or
the same one adopted) with `SOUNDRx` on (a `listen` entry turns it on).

## The ALE call

`SCHED ALE CALLSIGN` (`SCHED ALE CALLSIGN ?` lists the channels without calling), the
ALE card's **Call & sync**, the API's `sched_ale_call`, or a schedule's `sync`
entry with `"ale": true` (and `khz` 0).

1. **Where will it be?** The station's own schedule, if one has come by sync
   (the newest revision whose owner is that station). Otherwise ours, because a
   net that shares one adopted plan moves in step. Each frequency it puts the
   station on in the next 30 minutes is a candidate, from when the station gets
   there to when it leaves. A slot with less than 150 s left is passed over for
   the next one. With no schedule at all, the radio's current frequency is the
   only candidate.
2. **Which first?** For each candidate, for the hour of the call:
   - **we hear it:** our chart's mean S/N from that station on that frequency;
   - **it hears us:** its chart's entry for us there, else what it reported in an
     ACK or REPORT.

   With no sample in that hour, the frequency's mean over all hours counts,
   3 dB down. The worse of the two directions ranks the channel. If only one is
   known it counts 3 dB down, and if neither is known the channel goes last.
   Ties go to the soonest. At most 4 channels are tried.
3. **Each channel in turn:**
   - wait for the station's slot (up to 30 minutes ahead), plus 5 s for its
     radio to move;
   - change frequency (and tune, if the entry says so);
   - send the CALL, then listen 110 s for the ACK.
   
   On the ACK, the sync call goes out on that channel, as a scheduled sync's
   does. Before the call, our chart goes into the station's sync folder, so the
   sync carries it, and both charts then hold both directions. With no ACK, the
   next channel is tried. The result names every channel tried and what
   happened, for example `14097 (no answer), 10145 (ACK, heard us at -12 dB)`.
4. After the sync, the radio goes back to the current scheduled frequency.

**The called station** answers a CALL with an ACK only if it can take the link
that follows:

- it is not running an entry of its own;
- it answers calls;
- under the U.S. rules (below), the link is allowed there.

Then it stays where it is: its schedule's frequency changes wait until the link
ends, for 5 minutes at most. A CALL it does not answer is logged with the
reason, for example `ALE CALL from TESTA not answered: ... [97.221(b)]`.

## The rules (U.S., `--rules us`, the default)

The frames are the sounding waveform (149 Hz occupied, publicly documented, CW
ID). See the [sounding](sounding.md#the-rules-this-is-designed-to-us-47-cfr-part-97)
and [scheduler](schedule.md#the-us-rule-checks---rules-us-the-default) pages.
For ALE:

| | Checked as |
|---|---|
| a CALL (and the link after it) | a sync: the link's 200-2800 Hz must fit a data segment, and inside the 97.221(b) segments when unattended |
| a PROBE, its ACK and its REPORT | narrow (the sounding's audio ± 100 Hz): a data segment; unattended, inside the 97.221(b) segments |
| the ACK to a CALL | the link it invites: answered unattended only inside the 97.221(b) segments, attended (presence confirmed) in any data segment |

An ALE call or a probe started by hand is the operator's own act. A scheduled
one follows the entry's `control` (attended: only while presence is confirmed).
With `--rules none` the operator answers for every transmission.

## Events

- `--on-event` and `--mqtt`: `ale <call|probe|report> <call> <khz> <text>` for
  an ALE frame addressed to us: answered, not answered (and why), or a probe's
  result. The scheduler's own `schedule <entry> <action> <khz> <result>` covers
  the caller's side.
- WebSocket: `{"type":"sched","event":"ale",...}`; `sched_ale_plan` answers with
  the ranked channels ([API](../../src/web/README.md#schedule)).
- The log: `[ale] TX ...` for each frame sent, `[sound] RX CALL/PROBE/ACK/REPORT ...`
  for each decoded, `[sched] ...` for the decisions.

## Limits (this version)

- **Testing:** tested on two stations over the sound-card loopback with dummy
  rigs (no radio, no fading): a call answered on the first channel, a call
  passed to the second channel when the first was refused by the rules, and a
  probe both ways. Not yet tried on the air.
- **Time:** an ALE call costs about 2.5 minutes per channel tried (CALL 34 s,
  the decode delays, the ACK 34 s), plus the wait for the station's slot. A
  scan plan needs slots of at least 3 minutes.
- **One call at a time:** an ALE call or a probe occupies the scheduler like a
  sync. Entries that fall due meanwhile wait (and are skipped after their
  grace).
- **Signum's own modem only:** ALE (CALL, PROBE, ACK, REPORT) is the waveform of `signum-hf`. Over an external modem or
  TCP the equivalent is the connect-and-ACK [probe](sounding.md#probes-over-external-modems-and-ip); its chart cells
  are never read as HF channel evidence by ALE.
- **Sync only:** an ALE call ends in a sync. A chat or terminal link after an
  ALE call is not offered yet.
- **Clocks:** slot timing assumes both computers keep UTC to within a few
  seconds: NTP with internet, NTP fed by a GPS through gpsd without
  (`signum-gps-time-setup`). Stations whose clocks drift apart miss each other
  near channel changes ([Schedule: clocks](schedule.md#every-stations-clock-must-be-right)).

See also: [Soundings](sounding.md), [Scheduler](schedule.md), [File sync](sync.md).
