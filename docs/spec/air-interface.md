<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Air interface

The air interface carries channel symbols with time stamps between a radio's modem hardware and the core. It knows
no mode. A digital mode the core frames itself (P25, [p25.md](p25.md)) describes what it needs as a profile, and
every layer below works from that profile. Built with the modes on it: `CONFIG_P25`, `CONFIG_NXDN` ([nxdn.md](nxdn.md)),
`CONFIG_YSF` ([ysf.md](ysf.md); [build-config.md](../build-config.md): `CONFIG_AIR` is derived from them). Which
radios have a provider: [feature-matrix.md](../feature-matrix.md).

State: host tested. The HR_C6000 provider is also checked on air both ways with C4FM
([modem-hrc6000.md](modem-hrc6000.md) 10.5). A provider answers a fit with `AIR_FIT_UNTESTED` until its board says
it has been checked.

## 1. Layers

| Layer | File | What it does |
|---|---|---|
| Mode | `core/p25/`, `core/nxdn/` | units, FEC, calls; an `air_mode_t` (profile, frame geometry, hooks) |
| Session | `core/air/air_session.c` | one mode on one provider: open, close, receive to the framer, a transmission from the first symbol to its end (section 7) |
| Framer | `core/air/air_framer.c` | sync search, levels, frames cut from the symbol stream, coasting; symbols packed into transmit chunks (section 5) |
| Provider | `board_t.air` (`hal/hal_air.h`) | symbols in air order with time stamps (section 3). A modem chip in its physical layer mode, or the soft modem on sample taps |
| Soft modem | `core/air/air_softmodem.c` | discriminator samples to symbols, for a provider that receives through a tap (section 6) |
| Sample taps | `board_t.baseband` (`hal/hal_baseband.h`) | the discriminator read by the MCU, samples from the MCU to the modulator (section 6) |

Both `board_t.air` and `board_t.baseband` are optional and independent: a board gives the symbol interface, the
taps, both or neither. The core uses `board_t.air`; a board whose chip has no symbol pipe for a direction builds its
provider from the taps and the soft modem.

FEC shared by the modes is in `core/fec/` (Reed-Solomon over GF(64), Golay, Hamming, BCH(63,16), the trellis codes, the
rate 1/2 convolutional codes of constraint length 5 with a Viterbi decoder).

## 2. Symbols and profiles

A symbol is a dibit everywhere: `01` = +3, `00` = +1, `10` = -1, `11` = -3, packed four to a byte, the first on air
in bits 7-6 of byte 0. A 2-level mode uses `01` and `11`. Received symbols can carry a soft value each: a signed
byte, `AIR_SOFT_OUTER` (96) for a +3 symbol at the profile's deviation.

`air_profile_t` is everything a provider needs to know about a mode:

| Field | Meaning |
|---|---|
| `sym_rate`, `levels` | symbols per second (6000, 4800, 2400, 1200), 2 or 4 levels |
| `shape`, `shape_param` | transmit pulse: root raised cosine, C4FM, Gaussian, square, or a differential phase step of n x pi/4 (H-DQPSK, receive only); roll-off or BT x 100 |
| `dev_outer_hz` | deviation of the outer symbol; the inner one is a third of it |
| `timing`, `slot_syms` | continuous, or TDMA with this many symbols per slot |
| `bw` | channel bandwidth the mode wants |
| `sync[]` | the fixed patterns the mode puts on air, most useful first: symbols, length (8 to 24), errors tolerated, where the frame starts relative to the pattern, whether it is only at the start of a transmission |
| `sync_every_syms` | the longest run of symbols between two 24-symbol patterns inside a transmission; 0 when none recurs |
| `sync_any_syms` | the longest run between two patterns of any length (a mode whose recurring sync is shorter than 24 symbols); 0 = `sync_every_syms`. The soft modem holds its timing this long. Once two syncs came a whole multiple of it apart, only syncs at the next multiples get the sync fit's looser limit |
| `sync_period_syms` | symbols from one sync to the next when every unit is that long; 0 when there is no fixed period. The soft modem may search only near those boundaries while locked |
| `id` | which standard profile this is (`AIR_PROFILE_xxx` in `hal/hal_air.h`); 0 on a bench or host-built profile |
| `idle` | four dibits a provider sends when a continuous transmission runs dry |

## 3. The provider (`hal_air_t`)

One session at a time, `open` to `close`. The core stops the board's DMR stack before `open` and starts it again
after `close`; the board's RF side is already tuned and in its digital mode.

| Call | Meaning |
|---|---|
| `fit(profile)` | what the provider gives this profile: `AIR_FIT_xxx` bits (section 4), 0 = can't |
| `open(profile, cb, ctx)` | start receiving; events go to `cb` at task level, never from an interrupt |
| `close()` | back to how the board was: FM and DMR work again without a restart |
| `rx_restart()` | drop what the receiver holds and search again (after a retune) |
| `tx_queue(chunk)`, `tx_space()` | queue `tx_chunk_syms` symbols; how many chunks the queue takes now |
| `tx_begin()` | start modulating the oldest queued chunk. At least one chunk is queued and `hal_radio_t.tx()` was called first |
| `tx_end()` | no more chunks will come: the newest queued one is the last |
| `tx_abort()` | stop at once and drop the queue |
| `now_us()` | the clock of every time stamp here: free running microseconds |
| `slot_clock()`, `slot_slew()` | TDMA providers: the latest slot boundary, and stretching the next slot |
| `rx_load(work_us, span_us)` | optional: what receive costs the MCU since `open`: the time the provider spent turning samples into symbols, and the time of signal they covered. NULL when a chip does that work; false when a chip does it for the profile that is open |
| `tx_settle_ms()` | optional: the air time of a transmission before its first queued symbol, for a provider that sends idle symbols while the carrier settles. A voice path skips that much of the microphone, so its queue holds the speech that follows. NULL: none. P25 keeps 120 ms of it, so the queue rides out a pause of the encoder |

Constants a provider states: `tx_chunk_syms`, `tx_queue_depth`, `tx_lead_ms` (how far ahead of the air the queue
must be kept) and `time_accuracy_us`.

Events:

| Event | Meaning |
|---|---|
| `AIR_EV_RX` | a chunk of received symbols: time of symbol 0, 1 to 144 symbols, hard dibits, soft values if the fit says so, where the provider's own correlator saw a sync (a hint), flags: a gap before it, timing coasting, no signal, a TDMA slot start |
| `AIR_EV_TX_STARTED` | the first queued symbol is on air, with its time |
| `AIR_EV_TX_SPACE` | a chunk left the queue |
| `AIR_EV_TX_UNDERRUN` | the queue ran dry before the last chunk: idle symbols went out |
| `AIR_EV_TX_DONE` | the provider stopped transmitting: the last chunk has left the air, the abort is through, or the provider's path failed and ended the transmission early; receiving again. `arg` gives the end reason (`air_tx_end_reason_t`; `AIR_TX_END_STALLED`: the path failed) |
| `AIR_EV_SLOT` | TDMA: a slot boundary, with its counter and time |

The provider reports `AIR_TX_END_DRAINED` (1) on a confirmed tail after the last chunk. An owner stop (abort,
suspend, or close) reports `AIR_TX_END_ABORTED` (2) when it ends an active transmission. The transmit watchdog or a
missed PA key reports `AIR_TX_END_STALLED` (3). The first stop sets the reason, and a missed key takes precedence
over a later tail. Providers that supply no reason report `AIR_TX_END_UNKNOWN` (0). Close discards pending
callbacks, and abort may simply drop chunks queued before key-up.

A chunk starts wherever the provider's record does, never at a frame boundary. The framer finds the frames.

What every provider keeps while a session is open:

1. Raw receive never reaches the speaker. `open` fails when the board can't guarantee that.
2. The microphone, tones and beeps never reach the modulator.
3. It keys the transmitter only inside the core's permission: between `hal_radio_t.tx()` (the core's inhibit, band
   and power checks) and `tx_off()`, which the core calls at `AIR_EV_TX_DONE`. Never by itself.
4. `close` restores the board.

## 4. Fit

| Bit | Meaning |
|---|---|
| `AIR_FIT_RX`, `AIR_FIT_TX` | the direction works for this profile |
| `AIR_FIT_SOFT` | a soft value per received symbol |
| `AIR_FIT_SHAPE_APPROX` | the transmit pulse is the provider's own, not the profile's |
| `AIR_FIT_DEV_APPROX` | transmit deviation off by more than a tenth |
| `AIR_FIT_RATE_DOUBLED` | the profile runs at half the provider's rate: the framer sends each symbol twice |
| `AIR_FIT_NEEDS_SYNC` | receive starts only at a 24-symbol pattern: no late entry on shorter syncs |
| `AIR_FIT_TDMA` | slot clock and per-slot keying |
| `AIR_FIT_FULL_DUPLEX` | receives while it transmits |
| `AIR_FIT_UNTESTED` | from register facts, never checked on air on this board |

A provider with a correlator of its own takes the first patterns of the profile it can use (24 symbols, all outer,
not start-only). A provider that receives only while it sees such patterns compares `sync_every_syms` with what it
can coast.

## 5. The framer

Receive:

| Step | Rule |
|---|---|
| Search | the last 24 symbols against every pattern of the profile, each within its error limit |
| Levels | with soft values, a least squares fit of the pattern's levels gives the signal's level and offset; a match that does not lie on a line is noise. Symbols whose sign is not the pattern's (within its error limit) are left out of the fit: a phase step that wraps reads as the opposite outer symbol. Not in a pattern under 16 symbols, which data would match too often, nor in one flagged `AIR_SYNC_FIT_ALL`: a profile sets it on patterns that only the fit tells apart (M17's link setup and BERT preambles differ in two signs). The frame's symbols are sliced again with those levels |
| Head | a mode with units of different lengths gives a head hook: it sees the first symbols behind a sync, confirms the unit (or says it is none: the search goes on, replaying what it held) and gives its length |
| A symbol lost or gained | a 24-symbol sync one symbol before or after the one due is the same transmission: the frame starts again at that sync. A receiver that sets its symbol timing at the start of a call can move by a symbol there. Hard symbols only; a shorter sync appears in payload too often |
| Frames | a frame is handed over whole, or in pieces when it is longer than the mode's buffer. A pattern may sit inside its frame (a negative start offset): the framer keeps history for it |
| Prior frame | a mode with an `rx_prior` hook and a history buffer (`air_framer_prior`) gets, at each lock, the frame's worth of symbols before the locked frame: a call's first frame whose sync was lost. NXDN reads the LICH, SACCH and FACCH1 of that frame, and the call layer uses them only with a confirmed frame, for a call not yet started: a header starts the call, a superframe's first SACCH counts as its first part |
| Coasting | a frame whose sync is missed is placed by counting, up to the mode's limit; then the mode is told the signal is lost |
| Gaps | a chunk that says symbols were lost, or no signal, ends the lock |

Transmit: the mode sends everything on air as symbols, its preamble and end marker included. The framer packs them
into the provider's chunks, doubles them for `AIR_FIT_RATE_DOUBLED`, and fills the last chunk with idle symbols
where the provider needs whole chunks.

## 6. Sample taps and the soft modem

`hal_baseband_t` describes a board's taps: rate (8 kHz or more), band, scale in counts per kHz when known, start,
read or write, stop, and the sample clock. The isolation rules of section 3 hold while a tap runs.

A receive tap gives the deviation (a flat discriminator) or its derivative: a slope tap (`rx_slope_hz` not 0), whose
samples rise 6 dB an octave across its band, as an FM chip's demodulator output for a DMR baseband can. Its scale is
never taken as known: the level is tracked.

A receive path that loses the top of the band (a steep filter just past the tap's `rx_hi_hz`) smears each symbol into
the next. The board gives its measured inverse as `rx_eq`: up to `AIR_SOFTMODEM_EQ_MAX` (8) taps at the tap's rate,
Q14, 1 at 1 kHz, tap `rx_eq_at` time 0, the taps' magnitudes summing to under 4.0. The table stays fixed for the
board, as `tx_eq` does for transmit.

A transmit tap names its path's low end for the soft modem to undo: high-pass corners within a few milliseconds by a
low-end filter on the symbol levels (`tx_lf`), and one first-order corner with a longer time constant (an AC-coupled
line input) by an integrator on them (`tx_hp_dhz`), which leaks at `tx_hp_hold_dhz` so a long run of one level stays
bounded.

`air_softmodem` turns a receive tap into the receive half of a provider, for any 2- or 4-level profile the tap's band
carries (`air_softmodem_rx_fit`: the band's -3 dB edge must reach 0.55 of the symbol rate, 31/60 for H-DQPSK, and, for
four levels, down to a hundredth of it; on a slope tap a fiftieth, from the tap's low edge or the integrator's corner,
whichever is higher).

| Step | What |
|---|---|
| Integrator | slope taps only. The tap's offset comes off first (an average over 1024 samples, which starts at 16 and doubles, so a signal from the first sample is not lost while it settles), then a leaky sum: it loses 1/2^k a sample, k the power of two that puts the corner nearest `rx_slope_hz` (k = 7 at 16 kHz and 25 Hz: about 20 Hz). The sum is shifted back to 16 bits by the samples a symbol takes |
| High-pass undo | flat taps behind a first-order high-pass (`rx_hp_hz`) only. The tap's offset comes off first, as on a slope tap, then each sample gets its leaky sum times 2 pi `rx_hp_hz` / rate added. Locked, the sum leaks near `AIR_SOFTMODEM_HP_UNDO_HZ` (5 Hz); unlocked, 8 times faster, so the noise ahead of a call leaves no wander on its first frames |
| Equalizer | taps with `rx_eq` only, after the slope or high-pass stage: each sample is replaced by the dot product of the taps and the last `rx_eq_n` samples, newest first. The symbol times account for the `rx_eq_at` samples of delay |
| Offset | a slow average of the input is taken off; it holds while a signal is locked |
| Resampling | a polyphase interpolator (12 phases, 8 taps) to five samples per symbol |
| Receive filter | an integrate and dump over one symbol for C4FM, square and differential phase pulses (on a phase pulse the sum of the frequency over a symbol is its phase step), a shorter one otherwise. A root raised cosine profile whose pulse carries the shaper (`air_profile_t.shaper`, NXDN) gets TS 1-A 3.5's filter instead: 31 taps over three symbols each side, a least-squares fit of root raised cosine 0.2 times `pi f T / sin(pi f T)`, which leaves the 3.4 pulse about 0.5% of a level of interference at 82% of the box's noise bandwidth. At 4800 symbols/s on a tap with an `rx_eq` table the short integrate and dump stays: simulated on the boards' measured paths, the filter behind their tables costs up to 3 dB of range |
| Sync fit | the newest symbol-spaced samples are fitted to each pattern (level and offset, least squares). Where the error passes through a minimum, that sample is a symbol center, and a parabola through its neighbors places the center between samples. The error there must be under the limit of 92 (160 while the tone notch runs). At 5 samples a symbol the nearest sample can be a tenth of a symbol off, which alone costs a clean 10 symbol sync a third to all of the limit of 92. So its own error may be 48 over that limit, but not on top of the 160, nor once two syncs came whole sync spacings apart, at any other place while the lock holds: only data can match there. A profile without a sync spacing keeps the 92 anywhere in a lock |
| Gates | the fit runs only for patterns that pass their own gate, and only on the samples where one does (a few percent of noise or data). Step gate: per sample phase the modem keeps one bit per symbol (this sample was above the one a symbol before), and a pattern can start its own fit when the steps of four levels or more among its last 17 symbols are all there but one. Two missing steps cost a fit of 24 symbols at least 113 at its sample: over the limit of 92, so there the gate changes no output, but under the 140 a sample may have and the 160 of the tone notch. There the gate is the stricter of the two, for matches that are rare. Sign gate and equal pairs: below |
| Search window | a profile with `sync_period_syms` and a lock on a sync fits again only from two symbols before the next one is due. A peak started just before that does not carry on through the middle of the frame. Without a lock, or with no period, every sample can be fitted |
| Lock release | the lock ends when no sync has come within twice the profile's spacing (4800 symbols with none) plus two sync lengths, or on a step in the level (Level) |
| Output | symbols leave from the far end of a delay line 26 symbols long, sampled on the latest sync's timing and scaled by its level and offset, so a sync is sampled on the timing it gave |
| Two-sided sum | slope taps only. Three quarters of each symbol's value come from both halves of the integral, averaged: the sum up to the symbol, at a corner a 64th of the symbol rate (75 Hz at 4800 symbols a second), and the sum from it to 26 symbols ahead (the delay line holds them), taken off. The noise the integrator lifts below that corner, most of what a slope tap leaves, comes in from two independent halves, and the corner takes it; the signal adds up in both. The other quarter is the line's own sum: it keeps more of the signal's low end, and still holds a symbol whose look-ahead runs past the end of the signal. On recordings of a slope tap this halves the symbol errors |
| Baseline | slope taps only. The integrator's leak is a high-pass near 20 Hz, which a run of one level sags through. Each symbol's distance from the level it is nearest is averaged over about 4 symbols and taken off the next, which also takes out the slow wander the integrator makes of noise at the bottom of the band. A symbol half a level or more past an outer level counts double: no symbol is sent there, so its distance is the baseline's own. Without that weight, a baseline one level off slices every inner symbol one level wrong at no distance, and the inner symbols hold it there |
| Level | a tap of known scale starts at the profile's deviation. A tap of unknown scale follows the input's average magnitude until a sync gives the level, and the averages hold while that lock stands. They start fast and slow down. When a fast average of the magnitude is off the held one by half or double — a carrier after discriminator noise, or the carrier leaving — the lock is dropped and both averages start fast again. A chance sync must not keep the noise level across that step: the next sync would be fitted on a clipped or starved line. The fast average and the start are sized in symbols, not samples: about 10, rounded to a power of two samples when the receiver opens (16 samples at 8 kHz for 4800 symbols/s, 32 at 16 kHz, 128 at 48 kHz). A profile under 4800 symbols/s starts, and runs the fast average until a first sync, at half that window, so the level has settled when a call's first sync is over. While a sync's lock stands the average runs over twice that window (about 20 symbols): a run of inner symbols in a frame is not a step. A fixed 16 samples would be 1.6 symbols at 48 kHz, short enough for two inner symbols to read as a halving and drop the lock every frame |

An all-outer sync pattern with fewer than four large steps also needs an exact sign match relative to the
tracked offset. The eight-symbol gate keeps that sign history for each phase and rebuilds it when a sync
changes the offset or rescales the line. For a long all-outer pattern that passes the step gate, disjoint
pairs of equal expected levels bound the least-squares error. The squared difference in each pair contributes
at least half that amount to the error. If their total rules out a fit, the modem skips it. This matters on
alternating preambles, which regularly pass the step-direction check. The pair check is compiled with M17 only
(`AIR_SOFTMODEM_PAIR_GATE`): a build without it finds the same syncs and runs more fits. The samples on either side of a timing
candidate still use the full fit to locate the peak.

Search calls per second, over 600 seconds of fixed-seed Gaussian noise at 300 counts RMS, with an 8 kHz tap and unknown
scale, in an M17 build (`airSoftmodemTest` checks that no profile fits more than 15 % of the filtered samples of
noise). The P25 figure with the checks is higher than with a tighter pair limit (1,505): the limit follows the error a
sample may have between the symbol centers, so the check skips no sample that the fit would take.

| Profile | Step gate alone | With sign and pair checks |
|---|---:|---:|
| P25 | 2,174 | 1,966 |
| NXDN 4800 | 1,227 | 1,227 |
| NXDN 9600 | 2,518 | 2,518 |
| YSF | 532 | 532 |
| M17 | 22,614 | 1,045 |

Between syncs the timing and offset hold, and so does the level until the magnitude steps as the table says. Two crystal clocks do not move a fifth of a symbol in a second, so
a mode whose syncs recur gets every frame on fresh timing. Chunks say `AIR_CHUNK_FREE_RUN` when no sync was seen
within the profile's spacing, and `AIR_CHUNK_GAP` after a hole in the samples (the modem starts over).

Cost: 3.6 KB of code and about 460 bytes of state, which the provider places (the C-SKY boards lay it over the slot engine's TX state: a build asserts that it fits). The transmit half is in section 6.2.

### 6.1 A provider on a tap alone

A board with no modem chip to run a session on, only a receive tap, uses `air_tap` (`core/air/air_tap.h`): a
`hal_air_t` around the soft modem.

| Part | What |
|---|---|
| Setup | the board gives the tap, the soft modem's memory, flags added to every fit (`AIR_FIT_UNTESTED` until the tap is checked on air) and an optional lock |
| Fit | the soft modem's: `AIR_FIT_RX` and `AIR_FIT_SOFT`, and `AIR_FIT_TX` when the board gives a transmit tap and the transmitter's memory and the profile fits that tap (section 6.2). Without `AIR_FIT_TX` the engines refuse a transmit (`TXDENY_AIR_NO_TX`), and a trunked system is followed listen-only |
| Poll | `air_tap_poll`, from a task of the board's, often enough that the tap never fills (every 2 ms is usual): it reads the tap 32 samples at a time and runs the soft modem, so the session's events, the framer and the mode's receive hooks run on that task's stack. A poll works 1 ms, or up to 4 ms while the tap holds more than 8 ms of samples, so a soft modem that takes up to about two thirds of real time keeps up. A read that does not start where the last ended counts an overrun, and the modem starts over |
| Lock | held around a poll's work and around open and close, so a close on another task waits for the soft modem to finish |
| Rules 1 and 2 | the board's: the tap's `rx_start` fails unless the raw receive path is kept from the speaker, and from `tx_start` to `tx_stop` nothing but `tx_write` reaches the modulator |
| Counts | `rx_counts` (reads as `halves`, overruns, chunks) and `rx_load` (time in the soft modem against the time the samples span) |

No RTOS call is made in it, so the host test runs it as the board does. A board with no PCM path to a vocoder gets
the voice frames to no sink: the engines decode headers, link control and data and drop the voice.

The work is per filtered sample, 24,000 a second at 4800 symbols, so that path decides the load. Its rules are in
`core/dsp/fxp.h`, with the kernels the signal code shares (the interpolator's dot product, exact scaling in 32-bit
steps, 64-bit products for the voice codecs), each in plain C and with a core's own instructions where they help:

| Rule | Why |
|---|---|
| No 64-bit product, no divide, no `%` on a ring index | a library call or a divide instruction per sample on a core without a long multiply |
| `int` or `unsigned` counters and indexes | a narrower one costs an extend on every step on some cores |
| The interpolator's input history is one ring, read a tap at a time | the state in a slot engine's span has no room for a second copy (16 bytes), so the dot product is a plain loop over the ring and gives up the paired multiplies of `fxp_dot16_8` |
| Fits restricted to patterns that pass their own gates | an alternating preamble can repeatedly pass the step gate for a long pattern |
| The interpolator's phase and its remainder are locals, set from the position at each call | the state has no bytes for them, and the phase still takes no divide per sample |

Measured on the `hrc7000` platform, before the receive options of 6.3 and the single input ring (no paired multiplies, no long multiply without its HI/LO unit) with an 8 kHz
tap and the P25 profile, receiving noise: 8.5 % of the CPU (`rx_load`), against 33 % with the fit at every sample,
a 64-bit gain product and ring indexes by `%`. The HI/LO unit's multiply-accumulate would save one instruction in
eight of the dot product and is not used: the context switch does not save HI and LO. Open: a provider that knows
the channel is empty (`AIR_CHUNK_NO_SIGNAL`) could stop feeding the modem.

### 6.2 Transmit on a tap

`air_softmodem_tx` turns symbols into samples for a transmit tap. Each symbol's level goes through the tap's low-end
filter (`tx_lf`, which undoes high-pass corners below the band, so a run of one level holds), then through one
polyphase table: the profile's pulse convolved with the tap's equalizer (`tx_eq`) and scaled to `tx_counts_per_khz`.
The table is built once per transmission.

| Fit (`air_softmodem_tx_fit`) | What the tap must give |
|---|---|
| Calls | `tx_start`, `tx_write`, `tx_stop`, and `tx_counts_per_khz` not 0 |
| Profile | 2 or 4 levels, continuous timing, a pulse the transmitter has (C4FM, NXDN's, root raised cosine without a shaper: 0.2 for YSF and, in a build with M17, 0.5) |
| Rate | `tx_rate_hz` 5 or 10 samples a symbol |
| Band | `tx_hi_hz` at least 0.55 of the symbol rate; `tx_lo_hz` at most a hundredth of it (four levels) or a twentieth (two) |
| Filters | `tx_eq` up to 255 taps; `tx_lf` at the symbol rate or twice it, within the transmitter's history |

`air_tap` runs the transmitter on the same poll as receive:

| Step | What |
|---|---|
| Queue | 4 chunks of 48 symbols; `tx_lead_ms` 20 |
| Begin | `tx_begin` stops the receive tap (a board may share its memory with the transmit side), writes the first 30 ms of samples, then calls `tx_start`. From that call the board clocks the samples out at `tx_rate_hz` on its `now_us` clock |
| Settle | `tx_settle_ms` (0: none): the profile's idle symbols go out that long before the first queued symbol, for a path whose deviation ramps up after key-up. `AIR_EV_TX_STARTED` gives the first queued symbol's time, after them |
| Fill | each poll writes samples until the tap is 30 ms ahead of `now_us`. A queue that runs dry sends idle symbols once the tap is less than 8 ms ahead, with `AIR_EV_TX_UNDERRUN`. A poll that finds the tap behind its clock moves the time base on and reports an underrun |
| End | after the last chunk, the transmitter's tail (the pulse's look-ahead), then `tx_stop` once `now_us` is `tx_delay_us` past the last sample's time; receive starts again and `AIR_EV_TX_DONE` follows |
| Failure | `tx_failed` (NULL: never) true at a poll: the path stopped taking samples, so the carrier would go out unmodulated. The tap calls `tx_stop` at once, receive starts again and `AIR_EV_TX_DONE` follows with `AIR_TX_END_STALLED`. The radio core switches the transmitter off and refuses PTT (`TXDENY_REFUSED`) until it is released. A chip provider (HR_C6000, HR_C7000) whose slot clock stalls ends the same way. Counted in `p25.tx_failed` and `nxdn.tx_failed` and `ysf.tx_failed`; M17 refuses PTT the same way |

The board's `now_us` is the sample clock: a board whose output is taken in blocks by another processor counts the
samples taken, so the tap's time follows what left, not what was written. `tx_delay_us` covers the way from that
clock to the air (a buffer in the path after it), so `tx_stop` doesn't cut the last symbols.

### 6.3 Adaptive receive options

A mode may ask the soft modem for more than the plain receiver, in its profile's `rx_opts`. A mode that asks for
nothing (P25, NXDN) gets the plain receiver, symbol for symbol.

| | |
|---|---|
| Switch | `CONFIG_AIR_RX_ADAPT`, turned on by a mode that asks; needs an air-framed mode and `CONFIG_SUBTONE` (the tone and code lists, `core/radio/tones.h`) |
| Boards | HR_C7000 and HR_C6000 radios; what is tested on each: [feature-matrix.md](../feature-matrix.md) |
| State | Lent by the mode's engine for its session (`air_softmodem_lend`, about 1.6 KB). The soft modem grows by a pointer |
| Per-sample path | 32 bits, no divide (section 6). The equalizer divides once a symbol, the DCS search once a word |
| Coefficients | Worked out in integers at open and at a pick (a series cosine). No floating point |
| Code in RAM | The per-sample and per-symbol functions are `RFOUNDRY_HOT_CODE`: in RAM where the platform gives a section for code (about 1.1 KB on HR_C7000) |
| Bench | `air_softmodem_adapt_off` turns an option off from the next symbol; `air_softmodem_adapt_get` gives what runs |

**`AIR_RX_EQ`: equalizer**

| | |
|---|---|
| Filter | 7 taps a symbol apart, on the soft values: the symbols before from its own memory, those after from the line, with the high-pass undo's baseline off them as off the symbol |
| Taps | Flat taps only: a slope tap's line holds sums, so the symbols ahead can't be read off it, and a profile's `AIR_RX_EQ` is dropped there |
| Adaptation | Decision-directed normalized LMS towards the level decided, step 2^-6, only within the sync spacing of the last sync |
| Limits | Center tap held within 0.7-1.2. A side tap past 0.5 resets all taps to a pass-through |
| Reset | Each new lock starts from a pass-through, and so does a notch just set: what the taps learned under a strong tone is wrong without it |

**`AIR_RX_TONE`: CTCSS notch**

| | |
|---|---|
| Input | Each symbol's slicing error, before the equalizer, counted only where its neighborhood (the symbol and the two decided around it) differs from the same place a frame (the sync spacing) earlier. The errors' slow mean comes off first; coasting gives zeros |
| Search | A second-order CIC keeping one sample in four, then a Goertzel filter per standard CTCSS tone (`tones_ctcss`, 67.0-254.1 Hz) over blocks of six frames: 1.7 Hz bins, neighbors 2.9 Hz apart. 50 updates every 4 symbols. The CIC's droop is weighed into each tone's gain |
| Pick | Power 10 times the mean of the others (neighbors left out) in two blocks; a block where none passes leaves the count. The first pick may take one block at 30 times, if also 4 times every other tone. A tone at half the winner's frequency with a sixteenth of its power or more is taken instead, and its harmonic counts neither in the mean nor among the other tones (a 100 Hz tone shows its second harmonic as strong as itself). A pick is confirmed, and stays until the reset, once a block's mean square error is at most 0.7 of the block's that picked it; until then only another tone, not a neighbor, replaces it, and only a stronger one if the error fell at all by 3 % (the half of the picked tone's frequency is held to no such rule). A block votes only if its tone's amplitude in the slicing error is at least 2 soft units (a level is 32): on a clean signal the error is so small that a line costing no symbol can still stand 10 times over the rest |
| Notch | On the input samples: zeros at the tone's exact frequency, poles inside at Q 20, unity gain at DC. Run as differences from a double zero and pole at DC, 20 bits each: 49 dB off a 69.3 Hz tone. The output may reach twice the samples' range inside the loop and is clipped after it, so peaks near full scale don't put the tone back |
| Sync | A sync is taken up to a fit error of 160 (256 x the mean square distance from the fitted line, in levels) while the notch runs (asked for, its memory lent, not turned off on the bench), 92 otherwise: a tone is part of that distance until it is taken out |
| Reset | The search and the notch start over when the session opens and after 2 s with no sync (the signal gone: a repeater's tone goes with its carrier), counted across lost samples; locks and resets keep them |
| Limits | On a radio's recordings without a tone, no block passed 9. What a notch leaves of a tone sent through a receiver is more than of the same tone added after it. At 800 Hz tone deviation, 100 Hz can be found seconds late, the call in pieces until then; at 300 Hz, 189.9 and 206.5 Hz can move to 199.5 Hz |

**`AIR_RX_DCS`: DCS remover**

| | |
|---|---|
| Average | The input samples averaged by their place in the 23-bit word (184 bins, 8 a bit; each bin x += (in - x) / 16 a visit). The word repeats every 171 ms; the 4FSK doesn't |
| Read | Once a word, after four: the bins' mean off, each bit summed at the best of 8 offsets, the 23 bits tested as a cyclic Golay(23,12) codeword (either generator, any rotation, not all zeros or ones) |
| Lock | A standard code's codeword locks, only while the receiver is locked to a signal (on noise alone a few words' average can pass for a codeword); three words that are not unlock. The code is reported once it has been read twice; until then one word that isn't it ends the lock. Lost samples unlock it (the word's place moved; the averages stay and follow it). Forgotten with the tone after 2 s with no sync |
| Removal | While locked, the word read times one bit's shape (at each of the 8 places in a bit, the mean of the 23 bits' bins, each with its bit's sign), interpolated between bins, off each sample before the CTCSS notch |
| Code | Read as a standard code (`tones_dcs`) from any rotation; an inverted code reads as its pair (023 inverted is 047) |
| Occurrence | Expected to be extremely rare, and may not occur on the air at all: no repeater that sends DCS under C4FM is on record here. Every DCS result is from a model or a bench signal |
| Limits | With only a DCS code under the signal, the tone search can pick a CTCSS tone that isn't there: 13 of 80 bench calls at 650 Hz deviation, all with 125 or 365 (192.8 or 210.7 Hz, some then 199.5 Hz), 87 to 89 of 89 frames received in each. Left as it is, for how rare the case is |

**Modeled channel** (`airSoftmodemTest`, a C4FM profile at 4800 symbols/s, 8 kHz tap), symbol errors:

| Channel | Plain | With the option |
|---|---|---|
| Upper band cut to 2.4 kHz, noise (equalizer) | 3.07 % | 0.02 % |
| Upper band cut to 2.2 kHz, noise (equalizer) | 8.6 % | 1.2 % |
| 127.3 Hz tone, 0.4 of a level, noise (notch) | 0.62 % | 0.29 % |
| DCS 023, half a level, noise (DCS remover) | 18.7 % | 8.3 % |
| The same, after 42 ms of lost samples (DCS remover) | 15.8 % | 9.1 % |

Every standard tone is found as itself at 0.2 and at 0.4 of a level. A tone at 0.02 of a level on a clean signal is not picked. With only a CTCSS tone, no DCS code is reported; with only a DCS code and no signal under it, none either.

## 7. The session

`air_session` runs one mode on one provider. Two tasks use it:

| Task | Does |
|---|---|
| The radio core's | opens and closes; primes a transmission (the mode queues its first symbols), calls `hal_radio_t.tx()`, then `air_session_tx_go`; at `AIR_TX_DONE` calls `tx_off()` and clears |
| The provider's | delivers events: received chunks go to the framer and on to the mode's hooks; once a transmission runs, `tx_fill` asks the mode for more symbols whenever a chunk has left the queue |

Before `air_session_tx_go` only the radio core's task touches the transmit side, after it only the provider's.
A mode that has nothing ready in `tx_fill` adds nothing and is asked again one chunk later; it must add something
before the queue falls under the provider's lead, or the provider sends idle symbols and reports an underrun.

A transmission ends the reception in hand, as the receiver hears nothing meanwhile: at `AIR_EV_TX_STARTED` the mode's
`rx_lost` is called, in the provider's task, and at `AIR_EV_TX_DONE` once more for anything taken in between. A far
end still sending after it is a new reception, joined late.

Transmit states are idle, priming, on, ending (the last symbol is queued), and done.
The session stores the provider's reason in `tx_end_reason` before publishing `AIR_TX_DONE` and keeps it through
`air_session_tx_clear`. A fresh prime resets the reason to unknown. A refused start can set done with no provider
event. The owner switches the board transmitter off for every done state. For packet success it must additionally
require a confirmed drain, no underrun, and completion of the board's `tx_off()`.

In the radio core each mode on the air interface fills one table of these steps (`radio_air_ops_t`,
`core/radio/radio_air.h`: running, no TX, prepare, go, stop, abort, state, clear), so PTT, the time-out and the
release are one path for every mode. A mode whose session opened with `AIR_FIT_RX` and no `AIR_FIT_TX` refuses PTT
before anything is queued: `tx_deny=air_no_tx` ("This mode: receive only"). A tune starts the mode's engine
(`radio_sm.c` `air_begin`); a start that fails (the provider's open refused while another user holds its audio path,
or no memory) is tried again every second (`AIR_BEGIN_RETRY_MS`) while the channel stays and nothing else has taken
the modem. Until one succeeds PTT is refused as on a channel with no engine. A board whose modem runs a software
version that can't carry the air modes' voice (`board_t.modem_version_unsupported`) refuses PTT the same way:
`tx_deny=modem_version` ("Unsupported baseband version").

### 7.1 The shared voice engine

NXDN and YSF run their engines on `air_voice` (`core/air/air_voice.h`): the session, the call in hand and whether it
plays, the view the radio core reads (published under a sequence count), and transmit, where `tx_fill` takes the
encoder's voice frames into the mode's call layer and sends silence once the encoder falls behind the provider's lead.
A mode gives what differs:

| The mode gives | NXDN | YSF |
|---|---|---|
| Its call layer's transmit steps (`air_voice_tx_ops_t`: ready, symbols, sent, done, voice, end) | `nxdn_call_tx_*` | `ysf_call_tx_*` |
| Which calls play (`air_voice_rx_fields(..., play)`) | RAN, group or unit, the traffic key | the DG-ID, DN voice only |
| What a transmission sends (before `air_voice_tx_prime`) | the VCALL | the header's fields, or a room command |
| Its typed hooks, called on the event `air_voice` returns (start, update, end) | `nxdn_engine_hooks_t` | `ysf_engine_hooks_t` |

On the radio core's side both use `radio_air_voice.c`: the DMR side's voice path as sink and source, the engine's
memory (`radio_air_engine_get`) and the counters every such mode keeps (`radio_air_counts_t`). P25's engine is not on
it yet.

## 8. Users

| User | State |
|---|---|
| P25 Phase 1 conventional voice | written, host tested ([p25.md](p25.md)) |
| NXDN conventional voice, 4800 and 9600 bit/s | written, host tested, in the radio core ([nxdn.md](nxdn.md) 6), on `air_voice` (7.1) |
| YSF DN voice | written, host tested, in the radio core ([ysf.md](ysf.md)), on `air_voice` (7.1) |
| M17 conventional (stream, packet, BERT) | frame codec written, host tested ([m17.md](m17.md)) |
| A DMR engine on symbols | not written. The interface carries TDMA (slot length, slot events, the slot clock, per-slot transmit chunks, syncs inside the burst); today's DMR runs on the modem chip's own layer 2 |
| 2-level modes | carried (the dibit map, the soft modem's fit) |
| AFSK (APRS) | not a symbol mode: its tones ride the audio band. The sample taps can feed a demodulator for it; nothing uses them for that yet |

## 9. Bench access

`CONFIG_BENCH_DIAG` adds, with P25, NXDN or YSF, debug link commands that open a session and move raw symbols and tap
samples, for bench tests ([debuglink.md](debuglink.md)). Off by default. While the bench holds the modem, PTT is refused with
`tx_deny=bench` ("Air bench: PTT off").

## 10. Tests

| Test | Covers |
|---|---|
| `tests/host/fecTest.c` | the shared codes against the standard's matrices |
| `tests/host/airFramerTest.c` | sync search, levels, head hook, pieces, history, coasting, transmit packing |
| `tests/host/airRxWorkTest.c` | 256-sample receive workload ceilings, the M17 sign table, and text delivery at two deviations with or without the first preamble half |
| `tests/host/airSoftmodemTest.c` | the soft modem on a modeled tap: every tap phase, 8 to 48 kHz, scale and offset errors, noise, other pulse shapes, a P25 call end to end, step gate equivalence (the same output with the gate and with every sample fitted), and a noise fit rate below 15% for each shipped profile |
| `tests/host/airRxChannelTest.c` | P25, NXDN 4800 and 9600 and YSF through a modeled radio (built again as `airRxChannelTestM17`, with M17): FM with noise, a frequency offset or Rayleigh fading, a channel filter, a discriminator and an audio path that loses the top of the band, in calls that start from no carrier. Frames lost at each point (a frame placed by counting from the last sync counts, as the engines decode it) against a limit, so a change that costs range, offset or fade margin fails |
| `tests/host/airTapTest.c` | `air_tap` on a modeled slope tap at 16 kHz (band-limited, differentiated, offset, discriminator and tap noise): P25 and NXDN 4800 symbol error rates, P25 with a slope tap's wander under 150 Hz, a P25 call through the framer, the fit, open, close, restart, a hole in the samples, the lock, a tap of the wrong polarity. Transmit: a P25 stream received back without errors, event order and times, a delayed path (`tx_delay_us`), settling symbols (`tx_settle_ms`), a failing path (`tx_failed`), an underrun |
| `tests/host/airSoftmodemLevelTest.c` | the soft modem with no level published: P25 and NXDN through a slope tap at 8, 16, 24 and 48 kHz, symbol errors and syncs found, and the fast average's window in symbols |
| `tests/host/fxpTest.c` | the shared fixed-point kernels against wide arithmetic |
| `tests/host/p25EngineTest.c` | the session under two P25 engines on made-up providers |
| `tests/host/nxdnEngineTest.c` | the session under two NXDN engines; an NXDN call through the soft modem at 2400 and 4800 symbols/s, and with a 2 kHz tone on the tap; false syncs in noise and in random data, also with every third sync broken |
