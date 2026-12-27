<!-- SPDX-License-Identifier: MIT -->

# Gotchas 18: Air interface

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**18.1 Short all-outer sync patterns let noise through the step gate.**
M17's eight-symbol sync patterns have only two or three large steps, so their step gate alone starts a fit on
about 95% of filtered samples in Gaussian noise. That fit rate can starve the idle task on a receiver using the
soft modem. Require every symbol-spaced sample to have the expected sign relative to the tracked offset when an
all-outer pattern has fewer than four large steps in the step gate. The sign check works before a reliable level
is available. See [air-interface.md](../air-interface.md#6-sample-taps-and-the-soft-modem).

**18.2 A noise sync holds its level, and the link setup never matches.**
Symptom: with no traffic the receiver counts short syncs, and a packet from a transmitter whose voice
shows its callsign never counts a link setup. Cause: discriminator noise is a different magnitude from
the carrier. A chance sync froze the soft modem's level at the noise, so the carrier clipped or starved
on that line. The link-setup word needs its real steps to start a fit; the short syncs are gated on sign
and still match. Rule: a fast average of the magnitude keeps running while locked, and a step of half or
double drops the lock and starts the level averages again
([air-interface.md](../air-interface.md#6-sample-taps-and-the-soft-modem)).

**18.3 The copy ring can overrun while a preamble repeatedly passes the step gate.**
An 8 kHz copy half holds 256 samples. At 72 MHz the 32 ms half gives the modem task 2,304,000 cycles. Before
the fix, the longest measured call with noise was 37.4 ms and the longest with a text packet was 59.4 ms.
The alternating preamble opened the gate for a long sync at hundreds of sample phases, and each gate hit
started fits for every pattern. Framer sync checks and replays also ran in the same call.

The modem now fits only the patterns that pass their own gates. An equal-level pair bound rejects fits that
cannot reach the required error. The framer filters candidates by sign before checking the full pattern.
In the Cortex-M4 instruction model, the busiest text half is about 620,000 cycles (26.9%). Noise peaks at
558,000 cycles (24.2%) and averages 326,000 (14.2%). The budget is 30% for the busiest half and 15% on average
in noise. Confirm timing and the ring overrun count on a radio, since the model omits interrupts, task
scheduling, and flash stalls. See [m17.md](../m17.md).

**18.4 M17 addresses from 40^9 up are not base-40 text.**
Symptom: a destination `#ABC` (a room) showed as the callsign `ABC`. Cause: the decoder read every value as nine
base-40 digits, but 40^9 and above are hash, reserved and extended addresses (M17 A.3). Rule: classify with
`m17_addr_category` first. Only the standard category and the hash addresses inside the extended one (shown with a leading `#`) have text; a
hash address is never a source, so an own or received SRC goes through `m17_addr_encode_station` or a standard check
([m17.md](../m17.md#7-addresses-callsigns)).

**18.5 M17's PRBS9 has a fixed phase.**
Symptom: a BERT frame from a conforming transmitter and ours differ from the first bit, and nothing fails on air
because the receiver locks from the bits it gets. Cause: the sequence started from the all-ones register. M17 G.1
fixes it: cell 1 = 1 and the first 32 bits `0x08C272AC`, which is register `0x110` in `m17_bert.h`'s convention
(`M17_PRBS9_SEED`). A new generator is judged against those 32 bits, not against its own receiver
([m17.md](../m17.md#81-bert)).
