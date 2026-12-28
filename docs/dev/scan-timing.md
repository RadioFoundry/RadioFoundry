<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Measuring a board's scan timing

A scan stop's times are defaults that each board sets from a measurement on the SDR bench. This page is how to measure
them for a board: a step of every radio's bring-up ([Adding a Radio](adding-a-radio.md#bring-up-order)), and the
`scan_timing` row of its checklist (`tools/bringup.py list --radio <b>`). The scan itself is in [radio-features.md](../spec/radio-features.md) 2.

## The times

| Define | Default | What it is | Who needs it |
|---|---|---|---|
| `SCAN_SETTLE_MS` | 50 | after a retune, readings this long belong to the last stop and are ignored | every mode |
| `RADIO_SCAN_DWELL_MS` | 150 | an empty stop, settle included: how long the scan listens before it moves on | every mode: the slowest sets it |
| `RADIO_SCAN_FM_PROBE_MS` | 350 | a carrier on an FM channel that needs a tone: the wait for the tone decode | CTCSS, DCS |
| `RADIO_SCAN_DMR_PROBE_MS` | 700 | a carrier on a DMR channel: the wait for sync and the call | DMR |
| `RADIO_SCAN_AIR_PROBE_MS` | 700 | the same on P25, NXDN and YSF | P25, NXDN, YSF |

The defaults are in `core/radio/radio_sm.h` and `core/radio/scan.h`, each under `#ifndef`. A board sets its own in its
`board.mk`:

```make
MCU_DEFS   += -DSCAN_SETTLE_MS=45 -DRADIO_SCAN_DWELL_MS=75
```

A time left out keeps the default. The dwell is the board's, not the stored `scan_dwell_ms` setting, so a measured
value also reaches radios whose settings were saved before it. It is for scan stops only: dual watch on one receiver
keeps its own, `RADIO_DUAL_DWELL_MS` (the board's dwell or 150 ms, whichever is longer;
[radio-features.md](../spec/radio-features.md) 2.1), and the bench's dwell doesn't reach it either.

- **One dwell serves every mode.** An empty stop costs the dwell whatever its mode, so the dwell is the raw scan rate:
  1000 / dwell stops per second, rounded up to the next 25 ms poll. 55, 60 and 75 ms cost the same.
- **A probe runs only on a carrier** that isn't a call yet. It doesn't change the empty scan's rate; a shorter one
  passes a busy channel that isn't ours sooner.

## What a good value is

A set of times passes when, over every mode the board has:

- every call is caught on its own channel,
- the silent bench stops nothing (no false stops) and no call stops the scan on another channel (no wrong stops),
- at least three in four calls are held on the scan's **first visit** to the channel after the key-up.

The first-visit rule is what keeps a value honest. A stop too short to hear the call (a tone not decoded yet) still
catches it on the next round, so a scan with too short a dwell or probe "works" while the user waits a round longer.

The recommendation is the least value that passed plus 10%, rounded up to 5 ms. It can be slower than the default where
the board's receiver decodes more slowly.

## Steps

The bench, its frequencies and `--allow-rf` are as in [tests/hil/README.md](../../tests/hil/README.md). The bench
zone and its channels are the harness's own entries, taken back at the end of every run
([The HIL zone](../../tests/hil/README.md)): the user's zones and channels aren't touched.

1. **Build and flash a bench build**: `make BOARD=<b> CONFIG_SCAN_BENCH=y`. It adds the bench hooks: the stop's times
   set live over the debug link (SCAN op 20, timing) and the view keys the tool reads, on the radio's own clock. A
   default build has none of them.
2. **Run the search**:

   ```
   python3 tools/bench/scan_tune.py --allow-rf --bench-api <host> --radio-port <port> --squelch 5 \
       --max-minutes 300 --out <dir>
   ```

   It writes a bench zone on the rig's transmit frequencies (`tx_mhz`, read as the HIL reads it: `--tx-mhz`,
   `$RFOUNDRY_HIL_TX_MHZ` or the rig's file) in the bench's span of the radio's band, a few channels of each mode the
   radio has (`--modes`; `--freqs` picks some of them), and checks each frequency is clear with the bench silent.
   Each channel is then checked parked with a call. A channel that fails there, or stops the scan on the wrong
   channel, is moved to another clear transmit frequency and the run starts again. Then:

   - **Baseline**: every mode at the defaults. A mode that misses there is slower than the defaults assume: its probe
     may climb above the default.
   - **Search**: each time on each mode it serves, alone, the others as they stand. From where it stands toward its
     floor (the fastest it could be) in steps doubling while calls are caught; at the first miss the edge is halved
     down to 5 ms. A probe that misses at its start climbs, doubling, until calls are caught, then halves down. Passes
     repeat, each from the last answer, until no time moves more than 10 ms: the times interact (a shorter settle
     leaves the dwell more of the stop). The dwell is never tried under the settle in force: the radio would stretch
     it to the settle.
   - **Check**: the recommended set, twice the calls.

   A call the bench failed to send is sent again and never counted as a miss. The run sets the radio's scan resume to
   carrier and the priority channel off, and puts the user's back at the end.

   Three calls per set (`--reps`) is a coarse sieve: one call decides a set. Use 5 or more for the modes that matter
   most, and let step 5 decide.

   About 2 to 3 hours for four modes. `results.jsonl` in `--out` keeps every set as it runs.
3. **Read the result**: the table at the end gives, per time, the least that worked, the recommendation, the floor
   and the default; per mode, the calls caught, the share held on the first visit, the trip and the stops per second.
   The **trip** is from the scan reaching the call's channel to its hold: what the receiver and the times decide. The
   wait for the scan to come round is left out (it is the zone's length and where the scan was).
4. **Put the values in the board's `board.mk`** with a comment on what set them (which mode needed the dwell, for
   instance). A recommendation equal to the default is left out.
5. **Soak them**: on the bench build, `scan_tune.py ... --check` runs the board's values and the defaults on the same
   image, the same channels and calls: the comparison for the pull request.
6. **Confirm on a default build**: `make BOARD=<b>`, flashed, then the HIL test:

   ```
   python3 -m pytest tests/hil -k test_scan_timing --allow-rf --allow-codeplug-write --bench-api <host> \
       --tx-mhz <MHz,MHz,...>
   ```

   The zone's channels are the rig's transmit frequencies (`--tx-mhz`, or `tx_mhz` in the rig's file) in the bench's
   span, the clear ones: at least two. With fewer than one per mode the modes take turns, a zone at a time. Record it
   with `tools/bringup.py run --radio <b> --feature scan_timing -- <the same options>`.

   On a default build the scan is watched from `zone_pos` and `scan_phase` on the host's clock: catches and wrong
   stops are exact, the trip is to a poll and the stop rate is a lower bound. A stop shorter than a poll is told from
   the positions passed over, so a visit that missed the call still counts against the first-visit share.

## The pull request

State, from the runs above:

- the raw scan rate, defaults against the board's (stops per second with nothing heard) and the ratio,
- per mode: calls caught, held on the first visit, the median trip, for both,
- faster sets that caught every call but too few on the first visit, if the search found any,
- the size against main ([contributing.md](contributing.md)): the defines change constants only,
- the modes the board doesn't have, and times not searched.

## Options

| Option | |
|---|---|
| `--modes fm,ctcss,dmr,dmr_rpt,p25,nxdn` | the zone's modes in turn over its channels. `ysf` too, with `--callsign` (its calls carry one). P25, NXDN and YSF need a valid codeplug settings area: a tag in an area the radio didn't have can't be taken back ([codeplug-settings.md](../spec/codeplug-settings.md) 6) |
| `--test-modes` | key only these modes' channels |
| `--set dwell=55,70,85` | run these sets as they are (the cartesian product of the lists), no search with `--no-descend` |
| `--check` | the board's values, and the defaults beside them on a bench build; no search |
| `--fm-signal speech` | FM calls carry the test speech (`tests/data/voice`). A steady tone holds the receiver's noise reading over the squelch line on some receivers, which no talker does |
| `--first-visit 0.75` | the share of calls held on the first visit for a set to pass |
| `--max-minutes` | the watchdog: the run ends cleanly, codeplug back, after this |
