<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# POCSAG receive trial

This clean implementation follows [ITU-R M.584-2](https://www.itu.int/rec/R-REC-M.584/en), Radio-paging code No. 1. See also [sample taps](air-interface.md) and the [operator guide](../user/pocsag.md).

The radio task accepts entry from an idle conventional voice channel or VFO with scan and monitoring off. The trial borrows a flat mono 8 kHz discriminator through board.baseband, with the RF front end in digital receive mode. It never starts a digital voice call. A failed start or sustained synthesizer unlock on a board reporting lock restores the previous tuning. The driver takes one dedicated receive frequency in Hz without applying voice channel steps. The default is 439987500 Hz with no addresses. A saved nonzero frequency takes precedence. During reception the radio task drains at most 512 samples per tick and keeps battery monitoring active. It bypasses voice polling, rejects normal requests including TX, tracks PTT edges, and requires release before accepting a return request. The voice channel record stays unchanged. The debug view adds pager.active, pager.hz and pager.pages. It omits message contents.

The slicer tracks zero crossings at 1,200 bit/s and samples near bit centers. It acquires either polarity from exact sync without requiring the whole preamble. Each batch has 16 words in eight frames. A valid address supplies 18 high RIC bits and its frame supplies three low bits. The decoder checks the BCH(31,21) remainder with generator 0x769 and even parity. It rejects errors without correction. A bad word drops the partial page. A missing batch sync or sample time discontinuity resets acquisition.

All function codes use the same alphanumeric interpretation. Read each payload from bit 30 down to 11 and assemble seven-bit characters least significant bit first across words and batches. NUL or EOT ends text. Only a subsequent valid address or idle commits nonempty text of at most 80 characters. Consecutive identical text on the same RIC is suppressed for 30 seconds after acceptance. Numeric and tone-only pages are outside this trial.

## Local actions

The receiver takes a snapshot of up to eight unique decimal addresses on entry. An empty snapshot forces Monitor and position one (All) without writing settings. Only the temporary monitored queue receives decoded text in that session. An addressed personal page must pass framing, integrity, address, length and duplicate checks before any local action. The newest three messages, their RICs, unread flags and valid position-service UTC fields are appended to the [settings store](settings-store.md). The normal delayed save applies. The newest message replaces the preview. Opening the stored copy or pressing Down on the personal preview clears unread. Deletion requires confirmation and checks the displayed record before shifting older rows.

A blank callback disables automatic return. Otherwise the entire decoded text must equal the codeword after trimming outer ASCII spaces on both strings. Case and internal spaces matter. On a match the radio records the message, releases the tap, restores voice and starts the selected local indications so the retune cannot interrupt them. It ignores repeated PTT-down events until a held PTT is released. The pager does not request a transmission. A normal page stays in receive mode. POCSAG provides no sender authentication. This local convenience cannot authorize anyone or establish identity.

## Local indications

After exact sync and a valid first codeword, before address filtering, the radio task samples the board status while tuned to the pager channel. On DM-32 this reads the FD6818 RSSI register. This is an estimate near the beginning of a batch, subject to sample buffering and receiver calibration. Idle, unrelated and repeated traffic updates the held value. Invalid readings leave the previous value in place. The voice RSSI filter is bypassed. The shared strip uses its usual thresholds. The footer polls for current UTC once per second during paging.

One previously reserved configuration byte holds the play count. Zero or an invalid count selects one. The radio poll schedules the original call alert pattern at least 1.2 seconds apart. A new page replaces the remaining burst. A key cancels only pager audio. The 30-second unread timer starts on the last play, dismissal or first poll with unread messages after restart. It uses elapsed milliseconds and coalesces missed reminders after a gap. It does not wake a powered-off radio. Tone playback waits for idle and yields to voice or TX. Sound, LED and vibration remain separate.

## Local modes and restart

The local registry uses kind 104 (0x68) with no system, no parameters and a receive-only DMR base. The firmware and web editor clear TX permission for this kind. VFO value 5 occupies the existing mode nibble. The receiver parks the selection when disabled or unavailable. The active decoder uses the selected RX frequency for these paths. All board keying goes through the shared inhibit check. The input task distinguishes physical PTT from host requests. A pending callback is RAM-only and identifies one live record. The normal settings journal stores the separate Responded bit and original UTC fields.

The session source is 1 for dedicated paging, 2 for a memory and 3 for VFO. The normal power-down path flushes settings without deregistration in Pager RX. On restart the selection must still agree with the saved context. Return to a memory requires revalidation of its zone, slot, number, mode and frequencies. If no valid return remains, a callback stays in receive-only mode. The LED color byte defaults to green, with 1 for red and 2 for alternating. Unread reminders use each supported enabled indication independently.

Real tap timing, carrier offset, noise, deviation, sensitivity, sustained CPU load, memory headroom, speaker isolation and RF behavior remain unverified. The slicer assumes centered samples. Host vectors exercise the protocol and fake tap only.
