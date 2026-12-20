<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# MD-UV380 bring-up checklist

The MD-UV380 port (`make BOARD=mduv380`, and `POWER=10w` for an MD-UV390 Plus 10 W) builds, passes its host tests and runs on radios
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

Runs on radios (community testers). The codec builds were checked on a host: TYT 19.26; TYT 19.74 and
219.74, 5 W and 10 W; TYT and Retevis 18.11 and 18.16; Retevis RT3S 19.06 and 219.60. A first DMR test
should use a 19.26 file and one whose code goes to the start of sector 10 (RT3S 219.60, any 219.74, S19.74).

## Chinese image

`LANG_ZH` is no longer unsupported on this board: the 160 px class moves its words up to the 8x16 font while a wide
language is in use, so a 16 px CJK glyph fits on the 160x128 panel ([UI spec](../spec/ui.md) 2.5). The `chinese` ci
extra in `boards/mduv380/board.toml` builds `CONFIG_LANG_ZH=y CONFIG_LANG_DEFAULT_ZH=y` beside Spanish in the 720 KB
region. That is a compile check, not a radio check.

| Feature | Record |
|---|---|
| `lang_zh`, `lang_default_zh` | off in the default build; no bring-up record. Untested on a radio |

Nothing on this radio has run yet (Status above). A run needs a Chinese image and a check that a list, a menu label,
the status strip and the About page draw whole glyphs with no cropped rows, and that Home still draws without its zone
line. Until then nothing claims a pass ([features.toml](../../tests/hil/features.toml)).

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
2. Build: `make BOARD=mduv380` (5 W) or `make BOARD=mduv380 POWER=10w` (Plus 10 W). With a supported TYT or Retevis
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
| SPI flash JEDEC 0xEF4018 | `info` | `flash_uvf.c` (`device`) |
| Calibration read | `diag` "cal" factory or working | the k factors `uvf_variant.cal_k`, the reader `calibration_uvf.c` |
| 10 W marker | read security register 3 byte 0x1C on a 5 W and on a Plus 10 W radio (`rfoundry backup` keeps the security registers); the diagnostics warning "This firmware may be for another version of this radio" and `board.variant_mismatch=1` mean a 5 W image read 0xF4 (a 10 W image never warns). The radio transmits either way | unknown 3: the marker is unconfirmed, and one 5 W radio reads 0xF4 (#773), so the byte only warns; a second marker is needed |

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

## TYT MD-UV390 5 W bench candidate

RadioFoundry groups the standard MD-UV390 and MD-UV390 Plus 5 W under
`BOARD=mduv380 POWER=5w`. Verify the model and **5 W** output on the label
behind the battery and confirm the board revision and bootloader layout
before considering installation. Stop if uncertain. The software marker
alone is unreliable. Other power variants can swap the backlight and PA
select pins.

    make -C tests/host pager-uv390-test
    make BOARD=mduv380 POWER=5w CONFIG_POCSAG=y CONFIG_P25_TRUNK=n CONFIG_P25_PHASE2=n BUILD=build/pager-uv390-5w build/pager-uv390-5w/rfoundry_mduv380.bin stack-check

This raw STM32 image starts at 0x0800C000 with a 720 KiB budget. It has
no vendor package or codec. Pager decoding needs no voice codec. Digital
voice audio remains unverified. The HR_C6000 baseband tap supplies 8 kHz
mono in 256-sample halves (32 ms each). Check for overruns under UI and
storage load. The 5 W path allows 2 ms timestamp jitter between blocks.
The UHF synthesizer represents 439.98750 MHz exactly.

### Owner receive-only checks after independent installation review

1. With transmission physically inhibited, configure a personal RIC and
   Time RX. Hold 0 from idle FM and digital voice separately. Verify the
   frequency, then use red Back to check the previous selection and audio.
2. Browse past POCSAG with Star in Quick VFO. Check entry only on apply,
   and check a POCSAG memory at its own frequency. Verify no TX indication.
3. Observe known local traffic. Compare sync, text, timestamps and held
   signal against a reference. Toggle Monitor and use Star for All/Self.
   Other RICs should stay separate and silent.
4. Check green OK, Down, deletion and cancel, clock and footer clipping.
   Verify Sound, red/green/alternating LEDs and unread reminders separately.
   Vibration is unavailable. Check settings and inbox after restart.

## TYT MD-UV390 Plus 10 W bench candidate

Use the separate 10 W target only for an MD-UV390 Plus marked **Output: 10 W**
behind the battery. Plus alone, CPS type 6 and the security register marker
cannot establish compatibility. A 10 W image may give no mismatch warning.
If the label, hardware revision or bootloader layout is uncertain, stop
and verify the board against docs/spec/hardware-mduv380.md first.

    make -C tests/host pager-uv390-test
    make BOARD=mduv380 POWER=10w CONFIG_POCSAG=y CONFIG_P25_TRUNK=n CONFIG_P25_PHASE2=n BUILD=build/pager-uv390-plus-10w build/pager-uv390-plus-10w/rfoundry_mduv380-10w.bin stack-check

The 10 W build uses PC6 for backlight, PD8 for PA band selection and its
own volume and RF power coefficients. Preserve the unit's calibration and
settings backup. Never copy another radio's calibration. The pager shares
the 8 kHz HR_C6000 FM copy path and settings format with the 5 W build.
The raw image has no stock wrapper or voice codec. No 10 W hardware tests
have been performed for this candidate.

After independent installation review, with transmission physically inhibited,
check the support screen for MD-UV380 10W and verify backlight and volume
operation. Stop on any unexpected behavior. Repeat the receive-only checks
above, including FM and digital return, Quick VFO, memory frequency, All/Self,
Time RX, unread reminders and reboot persistence. Compare reception against
the verified 5 W receiver on the same frequency. Check for dropped blocks
during saves and LCD activity. Do not use PTT to test the variant.
