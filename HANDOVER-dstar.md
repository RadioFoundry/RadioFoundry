<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# D-STAR branch handover (2026-12-23)

Working notes, like `TESTPLAN-dstar.md`: this file leaves the branch before the pull request.

Branch `feature/dstar-integration`, local only. Head: the commit that adds this file, on top of
`WIP (not tested): D-STAR end padding, transmit trim, header polarity rule`, `4d333a925` (YSF guard) and `1441e283e`
(review fixes).

## The five fixes

| Fix | State |
|---|---|
| Padding after the end pattern | In the WIP commit. `DSTAR_END_PAD_BITS` 48, sent as **1100 repeated, not 1010**: 1010 followed by a repeated end pattern is a long preamble and an inverted frame sync, and the new polarity rule then takes it as a start (`test_end_repeated` failed with 1010). `dstarTest` (0 failures) and `dstartool.py --self-test` (ok) passed on base `9b1daad7a`; not run after the merge with `1441e283e`, where `frame_done` and `test_end_in_data_place` touch the same place. The merge conflict in `tests/host/dstarTest.c` was resolved by hand and only syntax-checked. |
| Transmit skip over preamble and header | In the WIP commit: `imbeVoiceTxTrim(keep)` in `core/imbe/imbeVoice.c`, called once from `v_tx` in `core/radio/radio_dstar.c` (`tx_first` in `radio_dstar_run_t`, `TX_KEEP` 2). On base `9b1daad7a` the simulation gave encoded 75, skipped 6, taken 68, dropped 0, filler 0. The test expectations were then corrected (`imbeVoiceTest` counts relative to the trim, `radioCoreTest` `tx_skipped >= 4`) and **the rerun was stopped before it finished**. |
| Header-sync rule in place of the 192-bit guard | In the WIP commit: `known` polarity in `dstar_rx_t`, a polarity no header confirmed needs 48 bits of preamble (`LONG_PREAMBLE_BITS`); `end_guard` removed. Tests `test_end_repeated` (tail joined in the known polarity) and `test_polarity_first`. Passed on base `9b1daad7a`, not rerun on the head. |
| YSF guard in `core/ui/ui_svc_radio.c` | Committed, `4d333a925`. Not built with `CONFIG_DSTAR=y CONFIG_YSF=n` yet (md380, and that recipe on dm1701 and mduv380). |
| `tx_slots` in the `dstar` section | **Not done.** The counter lives in the hrc7000 air driver; core reaches a provider only through `hal_air_t`, whose one counter hook is `rx_counts` (`air_rx_counts_t`). A new field there costs RAM in the tap and SCT providers and flash with D-STAR off. It also would not have caught the lost end: the last chunk was written, its last ms was cut. Proposed instead, at no cost: the HIL transmit test checks the `tx_syms` delta against 640 + 15 + 660 + (n - 1) * 96 + 72 + 48 + 48 and `tx_underruns` 0. Decide. |

`docs/spec/dstar.md` is **not updated** for the padding, the trim or the polarity rule; section 3.4 still describes the
192-bit guard. `docs/spec/debuglink.md` and the user docs need no change for these.

Scratch copies: worktree `/home/jab/src/RadioFoundry-dstar-wip` (branch `wip/dstar-fixes`, uncommitted, the same
changes on `9b1daad7a`).

## Open review items (none changed)

- **2400 mode `voice_bad` / `voice_bit_errors` never count.** Traced: `radio_dstar.c` calls `imbeVoiceRxFrame(f, 0)`
  and `codec_dec` passes NULL for the FEC result of `mbe2400_dec_frame`, which is where the Golay words are checked
  (audio callback). `rx_bad` and `rx_bit_errors` are written by the provider's task in `imbeVoiceRxFrame`. Direction
  (unverified): in 2400 mode make the audio callback their only writer (take `errs` from `mbe2400_dec_frame`, count
  with `MBE2400_ERRS_BAD` / `_C0` + `_C1`) and skip the task-side counting when `half`. Needs a host case in
  `imbeVoice2400Test`. Until then "0 voice bit errors" on air means nothing.
- `text()` in `radio_dstar.c` duplicates `dstar_field_text()` in `dstar_frame.c`: not traced.
- `RADIO_SCAN_AIR_PROBE_MS` 700 ms against a late entry needing 420 to 840 ms: not traced; propose only.
- `TESTPLAN-dstar.md` (and this file) fail `tools/check_generic.py`; both leave the branch before the PR.
- `voice_mic_peak` about 2410, constant: measured after the mic limiter by its comment; not confirmed on a radio.

## Follow-up note for an issue: hrc7000 air driver cuts the last chunk's tail

Not part of this PR. `drivers/modem/hrc7000/hrc7000_air.c` sends 144-symbol chunks per 30 ms slot; after the LAST
chunk it writes an idle half and calls `tx_stop` at the next boundary, and the PA goes off at once. On air (DB25-D,
D-STAR echo runs, the coordinator's measurements): transmissions whose `tx_syms mod 144` was 139 lost their end
pattern at the hotspot, those with 91 ended cleanly, 8 of 8 as predicted (the remainders cycle 139, 91, 43). So the
last few ms of the last chunk are not radiated. The padding above works around it for D-STAR; P25, NXDN and YSF on
that driver lose their last ms the same way. Fix direction (unverified): hold the carrier one more half (TAIL)
before `tx_stop`.

## Builds and measurements

All at `9b1daad7a` unless noted, zero warnings, from `/home/jab/src/RadioFoundry-dstar-ref`:

| Board | D-STAR on | D-STAR off | main |
|---|---|---|---|
| dm32 | flash 873848, RAM 193048 | 850232 / 192696 | 850004 / 192696 |
| db25d | 843272 / 182824 | 819752 / 182472 | 819520 / 182472 |
| d578uv | 574204 / 97872 (of 98032) | not built | not built |
| md380 | link failed (YSF guard, fixed since, not rebuilt) | not built | not built |

Stack check passed on dm32 and db25d. Not built at any recent head: gd88, rt10, dm1801pro, dm36, md9600, d578uva on;
mduv380 and dm1701 with `CONFIG_DSTAR=y CONFIG_YSF=n`; dm1701 and md380 off.

Images in `build/dstar-test/` (see `SHA256SUMS` there): db25d at `9b1daad7a`, `5b3ae7559`, `3eb719d00`; dm32 at
`9b1daad7a`, `3eb719d00`; md380 at `3eb719d00`. None holds the fixes above.

## Never run

- Any host test on this head; the full host suite last passed at `6e12dc553`.
- `tools/ci.sh` (any step), `check_doc_links`, `i18n --check`, `check_protocol_ids` on this head.
- The UI gallery PNGs (`make -C tests/host ui-gallery`).
- Bench HIL with RF by this agent; dm32 and md380 on a radio at all.

## Next steps, in order

0. **Owner's first item on resume: dual watch and large text.** The UI rework moved D-STAR's call lines onto
   `air_call` / `air_call_line`, so both must be verified and covered by tests.
   - **Owner's direction (2026-12-23):** dual watch and large text handle D-STAR the way they handle DMR, P25,
     NXDN and YSF, by the same method as far as possible: the same call-line helpers, the same fields and the same
     layout rules, with D-STAR feeding them. No D-STAR-only layout or drawing path. Read how each of those modes is
     drawn in dual watch and in large text first, and trace every reader before changing a shared helper.
     Diagnostic detail that D-STAR shows and the other modes do not may be dropped where it is not needed for the
     radio to work (for example RPT1/RPT2 or the own-echo mark on these two views); the caller and what PTT will
     send stay. The D-STAR page keeps RPT1/RPT2 and the message, as the owner decided earlier. List in the commit
     what was dropped and where.
   - Dual watch (`core/ui/ui_dual*`): a D-STAR channel on either side, receiving and sending: caller and suffix,
     message, own echo, the for-now UR and route. Check the reads of the 10-byte view plus `radio_dstar_heard()`
     from the dual-watch status copy (`heard_gen` / `tx_gen` redraw), and that the other side's mode is not
     disturbed.
   - Large text (the big font setting) on every panel size: the D-STAR Home and activity lines and the D-STAR
     page's "Heard CALL/SFX via RPT1 > RPT2 message" line (wrap or clip, no `sbuf_t` overflow), 128x64 one-row
     panels included.
   - Add `uiFlowTest` flows for each (D-STAR in dual watch, D-STAR with large text) on every panel the test
     covers, and regenerate only the gallery PNGs that should change.
   - What exists now (found by grep, not verified by running): `ui_dual*.c` has only the mode mapping
     (`CODEPLUG_KIND_DSTAR` to `RADIO_MODE_DSTAR`), one mode test and the "D-STAR call" value label; no D-STAR
     caller, message, echo or for-now text is drawn there by D-STAR code. `uiFlowTest` has the single-watch flows
     ("D ..." rows: page, echo, unlink, link, caller while receiving, via repeater, transmitting, no callsign) and
     `dstar_heard_checks` for the page's heard line. No flow puts D-STAR in dual watch and none sets large text
     with D-STAR, so the gap is all of the three points above.
1. `make -C tests/host -j2 dstarTest dstarEngineTest imbeVoiceTest imbeVoice2400Test radioCoreTestDstar
   radioCoreTestAirDstar`, run them, `python3 tools/bench/dstartool.py --self-test`. Fix, then split the WIP commit
   into three (padding with dstartool; trim; polarity rule), each with its spec text in `docs/spec/dstar.md`.
2. Build md380 with D-STAR on (YSF off there) to confirm `4d333a925`.
3. Decide `tx_slots` against the `tx_syms` HIL check; add the check to `tests/hil/test_dstar.py`.
4. The 2400-mode counters, then the other review items.
5. Full host suite; one db25d image from the head (`img2.sh` pattern: separate checkout, output to
   `build/dstar-test/db25d`), update `SHA256SUMS` and `TESTPLAN-dstar.md`.
6. Remaining boards on and off, size table against main, dm32 re-measured.
7. Gallery, scoped CI steps, own review pass.

## To remove when done

- `git worktree remove /home/jab/src/RadioFoundry-dstar-ref` (detached at `9b1daad7a`, has build trees).
- `git worktree remove --force /home/jab/src/RadioFoundry-dstar-wip` and `git branch -D wip/dstar-fixes`.
- `/home/jab/src/RadioFoundry-dstar-baseline` (PR #809 baseline, read-only) once no longer needed.
- Old images in `build/dstar-test/` once replaced.
