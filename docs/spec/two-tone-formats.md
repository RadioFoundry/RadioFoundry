<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Two-tone paging formats (reference)

Public facts about the two-tone sequential paging formats, collected for [two-tone.md](two-tone.md) (issue #522). The
firmware ships no preset yet; this page is what a preset would be written from. Nothing here is code: the numbers are
frequencies and times a paging system uses.

## 1. Sources and how far each is trusted

| Source | Read how | Used for |
|---|---|---|
| Motorola, *National Service Technician's Guide, Paging Products, Code Plan Guide* (TLE-79, June 1979 revised), scanned at vtda.org | Text layer of a scanned PDF (OCR): the numbers below were read from it, but OCR can drop a decimal point | Timings (section 2), the code-to-tone method (section 4), the tone range |
| General Electric, *LBI-31482* pager maintenance manual, page 6, on manualslib | Page text | Quick-Call II tone tables 3 to 5, the GE format tables (section 5) |
| PGHscanner.com, "Tone Out Codes And Frequencies" (qsl.net/k3fs/tones.html), updated 2011 | Page text | Quick Call I and II tone lists, Plectron and GE code lists |
| Search summaries only, **pages not opened**: a Genave page on Quick Call II, a repeater-builder post, patents US 10939503 and US 4471352 | Summaries | Cautions in section 3 and the tolerance in section 6; treat as leads |

Not read: the Batlabs Quick Call II page (it refused the request). A second primary source for every table is still
wanted before a preset ships (section 7).

## 2. Motorola two-tone sequential timing (TLE-79)

Times are the guide's. "Min" means the guide gives a minimum. The interpage gap is carrier-on silence between pages.

| Model option | Tone A | Tone B | Interpage gap |
|---|---|---|---|
| Tone and voice | 1 s min | 3 s min | 1.3 s min (the figure beside the table shows a 0.7 s space between the page and the voice) |
| Basic tone alert (no battery saver, not sub-audible) | 0.4 s | 0.8 s | 1.3 s min |
| Tone alert with battery saver | 2.7 s | 0.8 s | 1.3 s min |
| Group call | none | 8 s | 3 s min |
| Sub-audible | 7 s | 3 s | 3 s min |

The guide's other figures: a tone-only page takes about 2.5 s, one with a battery saver 4.8 s, a group call 9.3 s. The
audible tones run from 288 Hz to 1433 Hz; 60 of them, in groups 1 to 6, give 3,540 codes. Tone groups 10 and 11 exist
for certain paging terminals.

## 3. Cautions on timing

- The timings above are minimums for a transmitter. A decoder has to accept what real systems send: a repeater-builder
  post (summary only) reports a first tone of about 825 ms followed at once by a 3,000 ms second tone, with pages
  stacked and about 800 ms of carrier drop between them.
- Several sources say there is no silence between tone A and tone B. The decoder's gap parameter allows for either.
- The same patent summary reports a "fast" two-tone format (Reach) at about 100 to 150 ms a tone, and a Motorola timing
  of one second for the first tone and two to three for the second. Neither is read from a primary source.

## 4. Quick-Call II code to tones (TLE-79 and LBI-31482)

A three-digit pager code names the two tones:

1. The first digit gives the tone group for A and for B (table below).
2. The second digit is the tone number within A's group; the third is the tone number within B's group.

| First digit | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 0 |
|---|---|---|---|---|---|---|---|---|---|---|
| Tone A group | 1 | 2 | 1 | 4 | 5 | 2 | 4 | 5 | 2 | 4 |
| Tone B group | 1 | 2 | 2 | 4 | 5 | 1 | 5 | 4 | 4 | 2 |

Worked example from the guide: pager code 635 is tone A group 2 number 3 (669.9 Hz) and tone B group 1 number 5
(433.7 Hz). The guide also describes a four-digit system (the first two digits choose the groups) and code types with a
letter prefix; they use the same tone tables.

## 5. Tone tables

### 5.1 Quick-Call II, groups 1 to 6 (Hz)

| No. | Group 1 | Group 2 | Group 3 | Group 4 | Group 5 | Group 6 |
|---|---|---|---|---|---|---|
| 1 | 349.0 | 600.9 | 296.5 | 339.6 | 584.8 | 1153.4 |
| 2 | 368.5 | 634.5 | 304.7 | 358.6 | 617.4 | 1185.2 |
| 3 | 389.0 | 669.9 | 313.0 or 313.8 (see note) | 378.6 | 651.9 | 1217.8 |
| 4 | 410.8 | 707.3 | 953.7 | 399.8 | 688.3 | 1251.4 |
| 5 | 433.7 | 746.8 | 979.9 | 422.1 | 726.8 | 1285.8 |
| 6 | 457.9 | 788.5 | 1006.9 | 445.7 | 767.4 | 1321.2 |
| 7 | 483.5 | 832.5 | 1034.7 | 470.5 | 810.2 | 1357.6 |
| 8 | 510.5 | 879.0 | 1063.2 | 496.8 | 855.5 | 1395.0 |
| 9 | 539.0 | 928.1 | 1092.4 | 524.6 | 903.2 | 1433.4 |
| 0 | 330.5 | 569.1 | 288.5 | 321.7 | 553.9 | 1122.5 |

Notes on the table:

- Groups 1 and 2 are the maintenance manual's Table 4 (number to frequency). Groups 4 to 6 follow the manual's list
  order, which starts at tone 0, and the worked example for code 098 (tone 9 of group 4 is 524.6 Hz) agrees with it.
- Group 3's rows are **inferred**: its list (288.5, 296.5, 304.7, 313.x, 953.7 and up) is placed in the same order as
  the others. Its filter codes are not numbered like the other groups', and the guide's own Table 3 was not read, so
  check this column before using it.
- **Disagreement:** group 3's fourth tone is 313.0 Hz in the maintenance manual and 313.8 Hz in the web list. Settle it
  from a primary source.
- Groups 10 and 11 (1472.9 to 1881.0 Hz and 1930.2 to 2468.2 Hz, ten tones each in the web list) are for certain
  terminals; not confirmed against a primary source.

### 5.2 GE two-tone (Type 99)

Tone range 517.5 Hz to 967.5 Hz in steps of 15 Hz; a diagonal tone at 742.5 Hz. The designator is a letter and a digit:

| | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 |
|---|---|---|---|---|---|---|---|---|---|---|
| A | 682.5 | 592.5 | 757.5 | 802.5 | 847.5 | 892.5 | 937.5 | 547.5 | 727.5 | 637.5 |
| B | 652.5 | 607.5 | 787.5 | 832.5 | 877.5 | 922.5 | 967.5 | 517.5 | 562.5 | 697.5 |
| C | 667.5 | 712.5 | 772.5 | 817.5 | 862.5 | 907.5 | 952.5 | 532.5 | 577.5 | 622.5 |

The first digit of a three-digit code picks the letters of the two tones:

| First digit | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 |
|---|---|---|---|---|---|---|---|---|---|---|
| Tens and ones group | AA | BA | BB | AB | CC | CA | CB | AC | BC | not used |

The second and third digits are the tone's digit within its letter group; this reading of the table is mine and is not
stated on the page I read.

### 5.3 Quick Call I (Hz)

Three series of twelve tones, listed under the codes CA to PA, CB to PB and CZ to PZ (358.9 Hz is CA; 346.7 Hz is
CZ; the series climb to 1161.4 Hz). The full list is in the PGHscanner page above; copy it only once a primary source
confirms it.

### 5.4 Field reports (test cases, not presets)

Two paging setups reported on the pull request (#1248) by a person who works for two fire departments. Each rests on one
source, so they are host-test cases and not presets.

| Setup | Tone A | Tone B | Gap |
|---|---|---|---|
| Station 1, two tones | 553.9 Hz for 1 s | 810.3 Hz for 3 s | none |
| Station 2, a single tone | 806.4 Hz for 8 s | off | not used |

The second is why a call may have tone B off ([two-tone.md](two-tone.md) 4).

## 6. Tolerance

A patent summary (not opened) says fire-station tone tolerances are generally tight: about ±3 Hz and at most about
±5 Hz. If that holds, **the tolerance is a fixed number of hertz, not a percentage**. At 300 Hz, ±3 Hz is 1 %; at
1400 Hz it is 0.2 %. The closest tones in the Quick-Call II tables are about 8 Hz apart (288.5, 296.5, 304.7 Hz), so a
decoder needs a window well under 8 Hz wide at the low end, which sets how long it must listen (two-tone.md 5).

## 7. Still to do before a preset

| Item | Need |
|---|---|
| Second source for the Quick-Call II tables, including group 3 and 313.0 against 313.8 | A primary or second independent source |
| Groups 10 and 11 | The paging-terminal appendix of the same guide |
| GE digit rule and timing | The rest of the GE manual, or a GE format guide |
| Tolerance | A decoder specification, not a patent summary |
| Reach and other formats | A source for each |
