# GQTor (ALPHA)

> **Alpha quality.** GQTor is new in Signum 2.0.0 and is **experimental**.
> It is **disabled by default** and is **not yet verified on the air** — the
> performance figures below are design targets from modelling and simulation,
> not measured on-air results. Enable it only for testing, and expect it to
> change. It is **Signum-to-Signum only** and always falls back to P1/P2/P3
> with any other station, so turning it on cannot break compatibility.

## What GQTor is

GQTor is a fourth mode alongside P1, P2 and P3. P1/P2/P3 stay bit-compatible
with the reference hardware; GQTor deliberately drops that constraint — so it
is used **only when both ends are Signum** — to go faster and to stay alive in
worse conditions than the PACTOR family can. The two stations detect each other
as Signum and negotiate the best mode and speed they share; against a hardware
modem (or an older Signum without GQTor) they simply use P1/P2/P3 as before.

What it adds over P3:

- **Modern LDPC error-correction coding** (stronger than the classic
  convolutional code), with **incremental-redundancy ARQ** (a retransmission
  sends fresh parity rather than a plain repeat).
- **Higher-order modulation** (up to 64-QAM) for speed when conditions allow,
  and a very robust low end for when they don't.
- **Per-carrier adaptive bit-loading** — more bits on strong carriers, fewer or
  none on faded ones.
- **Built-in interference mitigation**: time-domain **impulse blanking** for
  lightning/atmospheric (QRN) and man-made impulse noise, and per-carrier
  **carrier cancellation** (an automatic notch) for steady carriers and QRM.
  These are the single biggest real-world robustness wins.
- **Modern compression** of the payload (shared with Signum's other modes).
- A **wide adaptive speed ladder** that the link climbs and descends with
  conditions, from a "get-through-no-matter-what" floor to a high-speed ceiling.

## Enabling it

GQTor is **off by default**. Turn it on only when you want to test it.

- **Console / terminal:** `GQTor 1` enables it, `GQTor 0` disables it (the
  default). When enabled, a Signum-to-Signum link may step up to GQTor; with any
  other station the link stays P1/P2/P3.
- **Web GUI:** a **GQTor** toggle on the Configure tab (also **off by default**).
- **`mylevel`** caps the GQTor speed level exactly as it does for PACTOR — set it
  to hold the link at or below a chosen level.

## Speed levels

Like PACTOR, GQTor presents a set of speed levels **SL1 … SL _N_** in the console,
GUI and LCD. The levels are negotiated: two Signums agree on the set they both
support, so an older and a newer Signum interoperate on the levels they share.
The link adapts automatically (fastest level the channel will carry; backs off on
failures), or you can cap it with `mylevel`.

## Performance (projected — design targets, not yet on-air-verified)

| | throughput |
|---|---|
| **Floor** ("get through") | very slow, but reaches toward **JS8Call-class** sensitivity |
| **Typical** | adapts with conditions; targets **~2× PACTOR-4** on good paths |
| **Ceiling** | gross **~10–12 kbps** (excellent conditions); **~19–20 kbps** effective on compressible traffic with compression |

These are modelling/simulation targets. Real HF is always worse than simulation;
on-air figures will be published once measured. (For context, Signum's P3 measures
about 3.1 kbps on a clean link.)

## How it was developed — the HF channel simulator

Real HF conditions — impulsive/atmospheric noise, man-made interference,
multipath, fading, receiver front-end effects — are, without exception, worse
than any Gaussian or textbook channel model. To design GQTor against realistic
conditions, Signum's author built a dedicated **realistic HF channel simulator**:

> **hf-channel-sim** — <https://github.com/jfrancis42/hf-channel-sim>

Testing GQTor's receiver against it surfaced design changes that clean-channel
testing never would — most notably that soft-decision decoding collapses under
realistic lightning QRN unless the receiver blanks the impulses first, and that
a single strong carrier can kill a link unless the receiver cancels it per
carrier. Both are now core parts of GQTor. The simulator is an independent,
open project usable by any HF-DSP work.

## Compatibility and legality

- **Compatibility:** GQTor never goes on the air with a non-Signum station. It is
  negotiated only between GQTor-capable Signums and otherwise falls back to
  P1/P2/P3. Different Signum versions interoperate on the speed levels they share.
- **Legality:** GQTor's data waveform stays within a standard SSB bandwidth
  (≤ 2.8 kHz), within the current U.S. HF data-emission bandwidth limit. As with
  any mode, operate within your licence and local regulations. Encryption, where
  built in, remains **not for amateur use** (see [Encryption](encryption.md)).

See also: [modes](modes.md), [performance](performance.md),
[connections](connections.md).
