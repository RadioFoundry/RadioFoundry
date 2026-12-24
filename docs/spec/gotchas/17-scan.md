<!-- SPDX-License-Identifier: MIT -->

# Gotchas 17: Scan

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**17.1 Scanning DMR direct mode: the carrier is on air every other slot.**
Symptom: the zone scan never held on a DMR call already in progress (HIL). Cause: the noise reading follows
the 30 ms bursts, so the reading at the end of the dwell, or any poll of the probe, often fell between two bursts and
the probe ended at once; and a 700 ms probe was shorter than a late entry that has to wait for a second superframe's LC
(about 1.1 s from the retune). Rule: a carrier seen in the last 150 ms counts; bursts with the channel's color code
extend the probe to 1.5 s (`docs/spec/radio-features.md` 2).

**17.2 A DMR retune without a receiver restart keeps the last transmitter's slot timing.**
Symptom: a field report on an HR_C7000 radio: the scan never stopped on a DMR transmission; FM
scanning worked. Cause: the HR_C6000 boards restart the DMR receiver in their own `rx()` on a new frequency; the
HR_C7000 boards didn't, and that chip keeps the slot timing it took from the last DMR signal it heard. On the next
channel it then decodes nothing from another transmitter until its own stale restart, 390-600 ms later
(`modem-hrc7000.md` 5.3), longer than the 150 ms dwell. With a noise reading that shows the DMR carrier the probe
outlasts it, only later; without one, the stop ends at the dwell on every visit (`radioFeaturesTest`,
`test_scan_dmr_kept_timing`). Rule: the radio core calls `hal_dmr_modem_t.rx_restart` at every new DMR frequency while
the stack runs.

**17.3 A noise reading that doesn't follow a DMR carrier.**
Symptom: with 17.2 fixed, the same radio still never held on a DMR call: on the radio the noise reading
stayed at its idle 65-103 during a call at -41 dBm, where the signal strength rose from -117 dBm. The DMR scan probed
only on the noise reading, so it never saw a carrier within the dwell. Rule: on a DMR channel the scan also counts the
signal strength, past the settle, against its default squelch scale (`RADIO_DMR_SQL_L1_DBM`, 3 dB a level: -100 dBm at the
default level), so a stop probes whichever reading shows the signal (`test_scan_dmr_noise_deaf`). Dual watch's looks at the
other channel in the wait use the same test (`scan_carrier`, `test_dual_wait_dmr`).

**17.4 A strength reading above the DMR scale with no signal.**
Symptom: on one radio the zone scan never reached the DMR test channel during a 7 s call. Its strength
reading isn't calibrated and read -89 to -93 dBm on every empty channel, above the 17.3 scale (-100 dBm at the default
level), so every stop counted a carrier and probed for 700 ms instead of the 150 ms dwell: a sweep of its 14 channels
took about 12 s. Rule: the scale also sits above the floor the scan reads, the lowest strength past the settle on the
last 8 stops, by more than 6 dB plus 3 dB a level by default (`scan_floor`, `RADIO_DMR_SQL_L1_FLOOR_DB`). A board
may override both scales with `board.squelch`. A call 20 dB over that floor
still holds the scan, by the noise reading or by the strength alone (`test_scan_dmr_high_floor`).

**17.5 A steady direct-mode sender joined on a scan stop.**
Symptom: on an HR_C5000 radio the zone scan held on a DMR call from the SDR bench in about half the runs, only
when the call keyed up while the scan sat on its channel. Cause: the bench sends a direct-mode (MS) call on a
steady carrier. Every channel set reset the remembered steady family to BS, so 80 ms into each stop the hunt moved to
BS for its 1.56 s key-up dwell, where the chip finds no MS sync; the 700 ms probe ended first, and the dwell went on
over the next stops on the same frequency. Rule: the steady family is kept across channels, and a carrier already on at
the channel set or a scan step's retune dwells 390 ms (`HUNT_JOIN_US`, `modem-hrc6000.md` 5.3). A joined call in the
other family is then heard from its first voice A after the switch at 470 ms, at most 830 ms into the stop, within the
150 ms dwell and the 700 ms probe (`test_rx_bs_direct_hunt_joined`).
