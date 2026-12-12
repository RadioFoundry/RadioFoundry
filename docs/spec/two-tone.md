<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Two-tone decode (selective call)

Status: draft, written before the code. It answers issue #522. Nothing in it is built.

A radio on an analog FM channel stays silent until it hears its own two-tone call: a tone A, then a tone B, each at a
set frequency and for a set time. On a match it alerts and opens the channel to the audio that follows (dispatch
audio). This is how fire and EMS stations are paged. This page covers the receive side. Sending tones is
[radio-features.md](radio-features.md) 4.3 (signaling tones: up to 10 steps, 900 ms in all).

## 1. Scope

| In | Out (own page or issue) |
|---|---|
| Two sequential tones, A then B, or a single tone (B off), decoded on FM audio | 5-tone selective call (ZVEI, CCIR and the like) |
| Mute until a match, then open for a hold time | MDC1200 and Fleetsync (#266, #901) |
| An alert on a match | DTMF (its own receiver) |
| Calls the user types in (frequency and time), a list of up to 16 on one channel, each with a label | Sending a long two-tone page (needs a chain longer than 900 ms) |
| Host tests on synthesized audio | Preset tables (two-tone-formats.md 7) |

## 2. Sources

Only public ones, read for formats and methods; no other firmware was used (`docs/CLEANROOM.md`).

- The Goertzel algorithm: a public signal processing method for the power at one frequency. The DTMF receiver uses it
  with integer arithmetic; the same style applies here.
- ITU-T Recommendation Q.23 for the DTMF pair, the model for the pair-and-timing rules in section 5.
- Vendor guides on sequential two-tone paging: a Motorola code plan guide (1979) and a GE pager manual, read for the
  tone tables and timings. They are listed, with what is and is not confirmed, in
  [two-tone-formats.md](two-tone-formats.md). Until each table has a second source, the firmware ships no preset and
  the user types the frequencies and times.

## 3. Behavior

The mode is a channel option, off by default. While it is on:

1. The speaker stays muted while the channel's carrier is present (squelch open, the channel's receive tone, if any,
   passing). The decoder still gets the received audio.
2. The decoder watches for tone A, then tone B, of any call in the channel's call list (section 5).
3. On a match the radio alerts (section 6), opens the audio and holds it open for a hang time.
4. The channel mutes again when the carrier drops and the hang time ends. A new carrier that has not matched is
   muted again at once, even inside the hang time.

| State | Speaker | Decoder | Leaves when |
|---|---|---|---|
| Idle | muted | off (no carrier) | carrier appears |
| Listening for A | muted | on | A held long enough, or carrier drops |
| Gap | muted | on | B starts in time (else back to Listening) |
| Listening for B | muted | on | B held long enough (match), or it fails |
| Open | open | off | carrier drops and the hang time ends |

A call with tone B off is a single-tone call: it matches when A has been held for its time, so the Gap and Listening for B
states are skipped.

The monitor key opens the speaker by hand at any time, as it does without this mode. A channel with the mode on
holds a scan only after a match (open question 1).

## 4. Parameters

A call is one tone pair with a label. A channel names a **call list** of up to 16 calls (open question 3), so one
channel can watch the many pairs of a shared dispatch frequency (a county channel that pages a dozen or more fire and
EMS stations, each with its own pair) without repeating the frequency in a channel for each. The channel's mode,
alert and hang time apply to the whole list; the rest of the table is per call.

| Field | Proposed range | Meaning |
|---|---|---|
| Tone A frequency | 300.0 to 3000.0 Hz, 0.1 Hz | first tone |
| Tone A time | 100 to 10000 ms, 10 ms | the least time A must last (a sub-audible format's A is 7 s) |
| Tone B frequency | 300.0 to 3000.0 Hz, 0.1 Hz, or off | second tone; off makes the call a single-tone call (B time and gap are then not used) |
| Tone B time | 100 to 10000 ms, 10 ms | the least time B must last (a group-call tone B is 8 s) |
| Gap | 0 to 500 ms | the most silence or noise between A and B |
| Tolerance | 1 to 10 Hz, 1 Hz | how far a tone may sit from its frequency (a number of hertz, not a percentage: [two-tone-formats.md](two-tone-formats.md) 6) |
| Label | up to 12 characters | the station or department the pair belongs to, shown on a match (section 6) |
| Alert | off, beep, the signaling tone chain | what sounds on a match (open question 8) |
| Hang time | 1 to 120 s | how long the channel stays open after the carrier drops |

The ranges are proposals to settle on the bench. The published formats range from 0.4 s and 0.8 s to 1 s and 3 s or more
([two-tone-formats.md](two-tone-formats.md) 2). The decoder asks for the **least** time of each, so a longer tone
also matches.

## 5. Detection

Method: per tone, Goertzel filters at the tone's frequency and a little above and below it (the tolerance), over blocks
of received audio.

| Part | Rule |
|---|---|
| Rate | the board's received-audio rate (`hal_afsk_t` `rx_rate_hz`); integer arithmetic, no libm |
| Block | 100 to 300 ms, set per call from its tolerance and tone spacing (see the notes), in two banks half a block apart so a tone is seen by one bank whole; not 25 ms |
| Tone present | the centre filter beats both flanking filters, and the tone holds a minimum share of the block's energy (rejects speech and noise) |
| A held | present for the least time of A, with at most one block missing; counted in blocks, so the block must be well under the shortest least time |
| Gap | silence or another tone for at most the gap, then B must start |
| B held | the same rule as A for the time of B |
| Match | A held, then the gap, then B held; with B off, A held |

Notes:

- A tone is rejected when the centre filter does not beat the flanking ones, so a tone off by more than the tolerance
  does not count. The flanking offset is the tolerance in hertz.
- Block length bounds how close a tone can be told from a near one: a filter over a block of T seconds is about 1/T
  hertz wide. The published formats need much more than a speech or DTMF block ([two-tone-formats.md](two-tone-formats.md) 6):
  tolerances of a few hertz and tones 8 Hz apart at the low end mean a window of about 0.15 to 0.3 s. A 25 ms block (40 Hz) cannot
  tell neighbors apart.
- A long block against a short tone: at 0.15 to 0.3 s a basic tone A of 0.4 s fills two blocks at most, and a fast
  format of 100 to 150 ms a tone fits none. A call's least tone time must be at least about two blocks; the editor refuses a call
  where the tolerance asks for more (open question 4). Fast formats have a wide frequency spread and can use a short block.
- Only the active channel's list is run, in two stages. While listening for A, the filters cover the A tones of the
  list (one set of three per distinct tone: the centre and the two flanks). When an A is held, the B stage runs only the
  B tones of the calls with that A, from the same pool of filter states. Two calls may share a tone A or a tone B; the
  B stage then tells them apart. The editor refuses two calls with the same pair, and warns when two different tones of
  one list sit closer than twice the tolerance.
- With the proposed limit of 16 calls, at most 16 distinct A tones, that is 48 filters a bank. A match returns the
  call's index, which gives its label.
- A single-tone call has no second tone to confirm it, so its least time is the only guard against a false match. The
  editor refuses a single-tone call whose tone is also the A of another call in the list (it would fire on a pair's
  first tone) and warns on a short least time (the value is settled on the bench, open question 9).
- A speech burst can look like a tone for a block or two. The least times of section 4 and the energy share keep it
  from matching; the false-match rate is a bench measurement (section 9).

## 6. After a match

| Part | Rule |
|---|---|
| Alert | the configured sound on the speaker, played as the channel opens |
| Display | the matched call's label on the activity line, held until the hang time ends. A second call that matches while the channel is open replaces the label (and plays the alert again) |
| Debug link | a count of matches and the last call matched |
| Open channel | audio is passed as for an unmuted FM reception; a channel with "no beep" has no alert |

## 7. Cost (estimates)

The DTMF receiver in #1133 (open) is the nearest measured case: eight Goertzel filters, two banks, **+424 B of RAM and
+2,596 B of flash** on one radio, by its author. A two-tone decoder has more filters but fewer states per filter and
no digit table.

| Part | Estimate | Basis |
|---|---|---|
| RAM | 0.5 to 1 KB with staggered blocks; about 3.5 KB more with a sliding window (a ring buffer of the audio) | filter states, the call table's working copy and, if used, 2 B a sample for the window (200 ms at 8 kHz) |
| Flash | 2 to 3 KB | decoder, state machine, settings and one editor screen, without translations |
| Settings | one record family in the settings area, a few bytes per call | [codeplug-settings.md](codeplug-settings.md) 3.2 |
| Call list, 16 calls | RAM: about 0.8 KB of filter states (3 filters x 8 B x 2 banks, 48 B per distinct A tone), 0.6 KB over a list of 4 calls, which needs about 0.2 KB. Settings: about 24 B a call (11 B of numbers, a 12-character label), 384 B for 16. Flash: 0.5 to 1 KB more for the list, the labels and the editor table | the filter states are shared by the A and B stages; one list per channel at most |

These are not measurements. The feature gets a `CONFIG_` switch (`docs/build-config.md`), off where a board has no RAM
to spare, and the PR states its size as the contributing guide asks.

## 8. Dependencies and open items

- **Received audio.** The decoder needs the board's received FM audio as PCM (`hal_afsk_t` `rx_start`, `rx_read`). A
  board that can't sample it can't have this feature (`BOARD_UNSUPPORTED`, not "not written"). #1133 (open) moves
  that path into a shared receiver so several decoders can use it. This work builds on it once it merges, or on the
  existing path if the maintainers prefer.
- **Format sources.** [two-tone-formats.md](two-tone-formats.md) lists what is read and what is not. Each format still
  needs a second source for its tone table, timing and tolerance before it becomes a preset. Until then no preset.

### Open questions

1. **Scan.** A scan stops on any carrier. Should a channel with this mode hold the scan until a match, or skip a
   carrier that does not match?
2. **Dual watch.** Does a pane with the mode muted still count as busy?
3. **Where a channel names its call list.** Options: a spare channel-record field holding a list number (check
   [open-firmware-cps.md](open-firmware-cps.md) 7.3.3 for room), or a table in the settings area keyed by channel
   number. A field in the channel record changes the layout every tool shares. Either way, may several channels use
   one list (no copies of a county list in each channel), or is a list kept per channel?
4. **Block length and short tones.** Resolution needs 0.15 to 0.3 s, a sliding window needs a ring buffer of the audio (about 3.2 KB
   for 200 ms at 8 kHz) while staggered blocks need none but coarsen the timing. Which one? And how are fast formats
   served (a shorter block and a wider tolerance per call)?
5. **Group-call tone.** Many systems add a long group tone after the pair. In scope for a later step?
6. **Decode while transmitting.** Not planned: the receiver is off while keyed.
7. **How many calls on a channel.** 16 is proposed, from a request for a county dispatch channel that pages a dozen
   or more stations. A system with more may exist: is 16 enough, and is the RAM above acceptable on the smallest
   board?
8. **Alert per call or per list.** One alert for the list is the cheapest; a different beep per call (to tell the
   stations apart by ear) costs a byte a call and a bit of editor space.
9. **More calls, more false matches.** Each added call is one more pair to match by chance, so the false-match test
   (section 9) is run at the full list size, and the limit may drop if the rate is not zero. A single-tone call is the
   most exposed, with no second tone: how short may its least time be?

## 9. Tests

| Test | How |
|---|---|
| Host: decode | Synthesized tone pairs at several rates and frequencies, through the `rx_read` path |
| Host: edge cases | Frequency off by the tolerance (pass) and beyond it (fail); two tones 8 Hz apart (the closest in the Quick-Call II tables) told apart; one block lost inside a tone; too short a tone; B late; A repeated; noise only |
| Host: false match | Speech-like synthetic audio and white noise, many hours of samples; the count must be zero (no recordings are committed: `AGENTS.md` rule 2) |
| Host: single tone | A call with B off matches after A's least time and not before; a shorter tone, a tone off by more than the tolerance and speech-like audio do not match; a single-tone call and a pair in one list that share a tone are refused |
| Host: call list | 16 calls on one channel: each pair matches its own call and label; two calls with the same A are told apart by B; two tones closer than twice the tolerance are flagged; the same pair twice is refused; a second call matching during the hang time replaces the label |
| Host: state | Carrier drop during A, during the gap, during B and during the hang time |
| Debug link | The view keys of section 6, so a HIL test can read them |
| HIL (opt-in) | A tone source feeds the receiver; the test reads the match count. Needs a PC sound card or a second radio, never run without `--allow-rf` for the transmit side |
