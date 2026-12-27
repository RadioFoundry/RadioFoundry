<!-- SPDX-License-Identifier: MIT -->

# Gotchas: DMR modem and radio bring-up

What goes wrong when a radio is brought up, and what code has to do so it doesn't. Each section is its own page;
read the one for the subsystem you change. Each entry gives the symptom, the cause, the rule for new code and the chips
it applies to.

Entries name the chips they apply to: HR_C6000 with the AT1846S (STM32F405 or MK22 hosts), HR_C5000 (STM32F405, single
band) and HR_C7000 (C-SKY CK803S SoC). Which radios carry which chips is in [radios.md](radios.md), and what has been
checked on each is in [feature-matrix.md](../feature-matrix.md). A fact about one radio is on its hardware page.
Status words: "on air" means verified with an SDR or a second radio; "built" means compiled and host tested only.

Numbering:

- Code and other pages cite an entry as "gotchas N.M"; the table below gives section N's page.
- Entry numbers never change. A new entry takes the next free number in its section.
- Retired numbers stay unused: 1.9, 2.1, 2.5, 4.2, 4.5-4.7, 7.5, 7.7, 8.9, 10.1, 10.3, 10.4, 11.1a, 11.2, 12.3, 12.4,
  13.2, 13.6 and 13.9 (stale, covered by another spec, or a rule now in AGENTS.md).
- Section 2 also holds 2.6, the HR_C5000's register differences.

| Section | Page |
|---|---|
| 1 | [DMR modem timing: HR_C6000](gotchas/01-hrc6000-timing.md) |
| 2 | [DMR modem timing: HR_C7000](gotchas/02-hrc7000-timing.md) |
| 3 | [TX/RX state and PA handling](gotchas/03-tx-rx-pa.md) |
| 4 | [AMBE codec calling](gotchas/04-codec.md) |
| 5 | [Data bursts, CRCs and rates](gotchas/05-data-bursts.md) |
| 6 | [Privacy](gotchas/06-privacy.md) |
| 7 | [ARS, TMS, LRRP, UDT](gotchas/07-ars-tms-lrrp.md) |
| 8 | [Hotspot / MMDVM](gotchas/08-hotspot.md) |
| 9 | [USB and CDC-NCM](gotchas/09-usb.md) |
| 10 | [Flash and storage](gotchas/10-flash.md) |
| 11 | [Calibration](gotchas/11-calibration.md) |
| 12 | [Memory and RAM limits](gotchas/12-memory.md) |
| 13 | [Build and toolchain](gotchas/13-build.md) |
| 14 | [SFR (single frequency repeater)](gotchas/14-sfr.md) |
| 15 | [Testing practice](#15-testing-practice) (below) |
| 16 | [Input](gotchas/16-input.md) |
| 17 | [Scan](gotchas/17-scan.md) |
| 18 | [Air interface](gotchas/18-air-interface.md) |

## 15. Testing practice

- An SDR with a burst analyzer (timing, sync, color code, frequency offset) caught every timing bug in these pages; host tests
  against independent decoders caught the protocol ones. Keep both.
- On-air debug counters readable over the host protocol, plus runtime switches, test an experiment without a
  reflash.
