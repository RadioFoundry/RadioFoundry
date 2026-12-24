<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# MD-UV380 bring-up checklist

The MD-UV380 port (`make BOARD=mduv380`, and `POWER=10w` for a 10 W radio) builds, passes its host tests and runs on radios
(community testers). This page is the order to try it in, what each stage proves, and what to change when
it doesn't work. The stage numbers match the unknowns table in [hardware-mduv380.md](../spec/hardware-mduv380.md)
section 14. Every row names the knob in the source that the likely failure points at.

The radio is a TYT MD-UV380, MD-UV390 or Retevis RT3S, with or without GPS. The port is the UV380 board family's code
(`boards/uv380_family`, shared with the DM-1701) with this radio's data in `boards/mduv380/board.c` (`uvf_variant`,
`uvf_key_matrix`). Most stages check one entry of that data.

The bench is remote: nobody presses keys or looks at the screen. Every check below reads something over the debug
link (`tools/rfoundry_debug.py`) or on the SDR bench, and the diagnostics page lines (`diag`) carry the raw readings.

The feature checklist, with every feature's required HIL tests and the last recorded result, is
`tools/bringup.py list --radio mduv380`. `tools/bringup.py run --radio mduv380` records a run
([tests/hil/README.md](../../tests/hil/README.md#bring-up-mode)). This page keeps the hardware steps and what to
change when one fails.

## Status

Runs on radios (community testers). First recorded run: by a community tester on a Retevis RT3S GPS, build a4b7d594
([the record](results/mduv380/)), with the radio-only tests of stages 1-4 below:

| Result | Tests | Why |
|---|---|---|
| Passed | 108 | |
| Skipped | 275 | 257 need an option this run didn't give (208 of them `--allow-rf`, because the radio transmits), 11 are for another radio, 4 need a part this build or platform lacks, 3 need satellite data on the radio |
| Failed | 6 | 5 are required tests that couldn't run without their setup: an ID database in format N, a P25 trunked channel, a roaming zone, a Tier III site (2 tests). The sixth, `test_theme_is_kept`, had a fault of its own; fixed, it passed in the second recorded run (66b3a6bc) |

The keys, the encoder, the pot ends and the GPS sentences were checked by hand
([hardware-mduv380.md](../spec/hardware-mduv380.md) section 14). Nothing has run against the SDR bench or on air yet
(stages 5-9), so FM and DMR voice stay untested there. The codec builds were checked on a host:
TYT 19.26; TYT 19.74 and 219.74, 5 W and 10 W; TYT and Retevis 18.11 and 18.16; Retevis RT3S 19.06 and 219.60. A
first DMR test should use a 19.26 file and one whose code goes to the start of sector 10 (RT3S 219.60, any 219.74,
S19.74).

## Chinese image

`LANG_ZH` is no longer unsupported on this board: the 160 px class moves its words up to the 8x16 font while a wide
language is in use, so a 16 px CJK glyph fits on the 160x128 panel ([UI spec](../spec/ui.md) 2.5). The `chinese` ci
extra in `boards/mduv380/board.toml` builds `CONFIG_LANG_ZH=y CONFIG_LANG_DEFAULT_ZH=y` beside Spanish in the 720 KB
region. That is a compile check, not a radio check.

| Feature | Record |
|---|---|
| `lang_zh`, `lang_default_zh` | off in the default build; no bring-up record. Untested on a radio |

No Chinese image has run on this radio yet. A run needs a Chinese image and a check that a list, a menu label,
the status strip and the About page draw whole glyphs with no cropped rows, and that Home still draws without its zone
line. Until then nothing claims a pass ([features.toml](../../tests/hil/features.toml)).

## 144 MHz and M17 voice

A build with `CONFIG_M17_VOICE=y` runs the processor at 144 MHz and has the over-temperature monitor
([hardware-mduv380.md](../spec/hardware-mduv380.md) section 2). **Untested on a radio**: no image at 144 MHz has run on
an MD-UV380. The clock, timer and display bus code is the DM-1701's, where the profile runs.

| Feature | Record |
|---|---|
| 144 MHz clock profile | built, and its register values host tested; no bring-up record |
| `thermal` | off in the default build; no bring-up record |
| `m17`, `m17_voice` | off in the default build; no bring-up record |

A first run needs a check that the radio boots, that `board.sysclk_hz` reads 144000000 and `board.clock` isn't `hsi`,
that the display, keys and backlight work as at 72 MHz, that FM and DMR still receive, and that `sensor.<i>.dc` reads a
plausible temperature. Then an M17 voice call each way.

## YSF, a community tester

`CONFIG_YSF=y` builds at `de2f8fb1` and `376fab18`, without `AIR_RX_ADAPT`, reported on #999 (EA4IWR, 2026-11-27
and 28):

| Radio | Checks | Result |
|---|---|---|
| Retevis RT3S, 5 W | DN receive from a commercial mobile; transmit at 50 mW into a dummy load (RTL-SDR, `tools/bench/ysftool.py`); a stored channel through an MMDVM hotspot to a reflector's parrot; Rooms through a hotspot (Refresh, Disconnect, Connect by ID, Search over three pages) | all passed: 0 FICH and DCH failures, inner to outer 0.336, deviation 2-3 % under the DM-1701's |
| TYT MD-UV390 Plus 10 W (`POWER=10w`) | through the same hotspot's parrot at 50 mW | 7 answers, 0 FICH, DCH or CSD failures |

Untested in these runs: a repeater, `AIR_RX_ADAPT`.

## YSF, the soft modem's receive options

One 5 W radio and an HR_C7000 radio (the DM-32UV) beside it, reading the same SDR transmission at 435 MHz, with
`AIR_RX_ADAPT` on (air-interface.md 6.3). Eight hours: 1,931 calls of 89 frames for each radio.

| Check | HR_C6000 | HR_C7000 |
|---|---|---|
| All 50 CTCSS tones at 650 Hz deviation: the right tone first | 299 of 300 calls | 298 of 298 |
| The same: calls cut short, FICH failures, DCH failures | 0, 0, 0 | 0, 0, 0 |
| The same: corrected FEC bits a frame, options off (50 calls) and on | 10.7, 0.8 | 21.2, 4.0 |
| Clean calls: a tone picked | 0 of 672 | 17 of 670, all in the last 0.3 s |
| 40 minutes of receiver noise: frames, calls, tones, codes | 0 | 0 |
| 67 and 100 Hz at 800 Hz deviation: calls cut short | 0 of 12 | 2 of 24 |

The overnight build lacked the last fix (the equalizer starting over with the notch). It was then run on both radios:
all 50 tones, 10 calls with 127.3 Hz and a repeater's deviation, 17 clean calls each. Nothing was cut short and no tone
was picked wrongly. The last row is that build. A repeater that sends a tone was received by ear.

The clean calls leave out the 6 of each radio at the weakest level (amplitude 0.25), where no tone was picked.

DCS codes alone (023, 125, 365, 754, each also inverted) at 650 Hz deviation, 40 calls for each radio: 5 calls on the
HR_C6000 and 8 on the HR_C7000, all with 125 or 365, picked a CTCSS tone that wasn't sent. Each of them received 87 to
89 of 89 frames, with one FICH failure in the 13 together. DCS under C4FM is expected to be
extremely rare and may not occur on the air at all (air-interface.md 6.3), so this is left as it is.

Receive path, share of the CPU (`airp.rx_work_us` / `airp.rx_span_us`), during a call:

| Options | HR_C6000 (from flash) | HR_C7000 |
|---|---:|---:|
| off | 27 % | 17 % |
| on, no tone | 40 % | 25 % |
| on, a tone notched | 41 % | 25 % |

Untested: an HR_C6000 radio with the PLUS 10 W board and these options.

At 1000 Hz tone deviation calls are still cut short; at 300 Hz, 189.9 and 206.5 Hz can move to 199.5 Hz, with no FICH
failure.

## 0. Before anything

1. Back up the radio: the codeplug with the stock CPS, then the whole SPI flash and the internal flash through the
   stub (`rfoundry backup`). The factory calibration is in the SPI flash security registers; RadioFoundry only reads it.
2. Build: `make BOARD=mduv380` (5 W) or `make BOARD=mduv380 POWER=10w` (10 W). With a supported TYT or Retevis
   file in `codecs/` ([codec-mduv380.md](../spec/codec-mduv380.md), "Stock files"), the build also writes `_codec.bin`
   with the codec merged in.
3. Flash with `rfoundry flash` through the TYT bootloader (PTT and SK1 held at power on) or the web flasher.

## 1. It boots

| Check | Pass | If not |
|---|---|---|
| USB enumerates as `RadioFoundry MD-UV380` | the debug link answers `info` | HSE mode (unknown 1): `diag` line "hse": `ext` or `xtal` says which started; `HSI` means neither (`boards/uv380_family/system_uvf.c`) |
| Boot reason, crash log empty | `rfoundry_debug.py crash` empty | `tools/crash_decode.py` on the report |

## 2. Display

| Check | Pass | If not |
|---|---|---|
| Panel type | `diag` "panel type" 0-3 | unknown 2: the factory byte (security register 3, 0x1D) maps through `uvf_variant.panel_type` / `panel_rgb` |
| Picture upright, not mirrored, colors right | the screen capture (`rfoundry_debug.py screen`) matches the gallery | the MADCTL of the type (`drivers/display/st7735`), `madctl_xor` in `display_uvf.c` |
| All 128 rows | no blank or wrapped band at the bottom | `UVF_LCD_HIDDEN_ROWS` (board.mk) |
| Backlight dims | the brightness setting changes the current draw | PD8 (5 W) / PC6 (10 W): `pins.h` |

## 3. Keys, channel knob, power, flash

| Check | Pass | If not |
|---|---|---|
| Each key reports the right name | the debug link's key view, with each key pressed by the HIL key test or a helper at the radio | unknown 4: `uvf_key_matrix` in `boards/mduv380/board.c`; `diag` shows raw rows |
| Encoder: clockwise is the next channel | `rfoundry_debug.py` encoder counters | unknown 5: the decoder's rest state (`input_uvf.c`) |
| Battery voltage within 0.1 V of a meter | `diag` "bat raw" | unknown 6: `uvf_variant.bat_mul` / `bat_div` |
| Volume 0 at the stop, 100 at the top | `diag` "vol raw" at both ends | unknown 7: `vol_min`, `vol_break`, `vol_max` |
| SPI flash JEDEC 0xEF4018 | `info` | `docs/spec/flash-parts.md` (parts accepted), `drivers/flash/flash_parts.h` (known families) |
| Calibration read | `diag` "cal" factory or working | the k factors `uvf_variant.cal_k`, the reader `calibration_uvf.c` |

## 4. AT1846S, HR_C6000

| Check | Pass | If not |
|---|---|---|
| Both chips answer | `diag` "C6000 4:10=80", "errs 0" | `radio_uvf.c` bus set-up (the same pins as the DM-1701) |

## 5. FM receive

`tests/hil` FM receive cases on the test frequency against the SDR bench (`--fm-mhz`).

## 6. FM transmit (dummy load)

The lowest power first. `tests/hil` FM transmit cases with `--allow-rf`.

| Check | Pass | If not |
|---|---|---|
| Carrier on frequency, deviation | the bench's FM check | the TX offset in `radio_uvf.c`, the calibration's I/Q rows |
| Power per level | a power meter at each level, both band edges | unknown 10: `uvf_variant.upper`, `cal_k` |

## 7. DMR receive

The codec needs the merged image (`_codec.bin`). `diag` DMR counters, `tests/hil` DMR receive cases from the bench HAT.

## 8. DMR transmit (dummy load, then a hotspot or repeater)

| Check | Pass | If not |
|---|---|---|
| The bench decodes our bursts and voice | `tests/hil -m radio_tx` DMR cases | unknown 9: AT1846S 0x44 AF gain; unknown 12: the codec descriptor (`vocoder_mduv380.c` profile) |

## 9. GPS

G models only. `diag` and the APRS position: the module is powered on PA9 for 5 s at start-up, kept on when NMEA is
heard on USART1 (PA10, 9600 baud), switched off otherwise (unknown 8, `boards/mduv380/board.c`).

## 10. After the bench

Record each result in [hardware-mduv380.md](../spec/hardware-mduv380.md) (unknowns table) and in this page's Status,
and move the radio's `[status]` in `boards/mduv380/board.toml` on.
