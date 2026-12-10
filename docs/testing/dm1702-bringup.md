<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# DM-1702 bring-up checklist

The Baofeng DM-1702 port (`make BOARD=dm1702`) runs on the owner's radio: FM, DMR, P25 and NXDN receive and transmit
with voice, and APRS, GPS, the data flash and USB work (Status below). This page is what was checked and how, what is
still untested, and what to change when a step fails.

Hardware facts: [hardware-dm1702.md](../spec/hardware-dm1702.md) (pins in 7 and 14.5, the board view's keys in 14.4,
open questions in 12). The image starts the clocks as [stm32f4-startup.md](../spec/stm32f4-startup.md) describes, and
the board view is the `board` section of the [debug link](../spec/debuglink.md).

The feature checklist, with every feature's required HIL tests and the last recorded result, is
`tools/bringup.py list --radio dm1702`. `tools/bringup.py run --radio dm1702` records a run
([tests/hil/README.md](../../tests/hil/README.md#bring-up-mode)). The checks below were made by hand and through the
debug link before the first recorded run; they are the board's seed record
([results/dm1702/seed.json](results/dm1702/seed.json), [format](results/README.md#seed-record)).

## Status

| Area | State | Evidence |
|---|---|---|
| Boot, clocks | works | 8 MHz HSE crystal (measured at boot by the first images, fixed in `board.mk` since b39883ba), PLL at 168 MHz |
| USB, debug link | works | OTG_FS on PA11/PA12, a CDC serial port; `rfoundry_debug.py view` answers |
| Display | works | ST7735S on the FSMC; orientation, colors and offsets confirmed by eye |
| Keys | works | every keypad key, SK1, SK2 and the orange top key (PB10) confirmed by the owner. PTT on PE11 or PE12 with pull-ups, as the stock firmware reads it (hardware-dm1702.md 15.15); the side PTT pulls PE11 low on this unit |
| Backlight, LED | works | backlight PD8; LED green PE0, red PE1, each seen by the owner |
| Battery | **works** | PA1 through the divider, 3066 from a meter at two charge levels (8.06 V and 7.92 V, within 0.2 % of both); warnings at 6.8 V (low) and 6.4 V (critical, transmit refused) (section 5) |
| Data flash (settings, codeplug) | **works** | W25Q128 on SPI1 (PB3/PB4/PB5, CS PD7); our areas at 0xD00000-0xF5FFFF, writes refused below 0xD00000 (`flash_dm1702.c`). First boot: `storage.region=ours`, ownership mark written; a VFO frequency and squelch step survived a power cycle (`settings.load=loaded`). Open-firmware CPS: radio info (type 6, flash 0x4018), qdmr's regions read (125 KB in about 6 s) and written with two test channels and a zone (33 sector commits, verified, nothing refused, `codeplug.source=open-firmware`), all through `tools/cps_client.py --offset 0xD00000`; afterwards the stock codeplug, font, recording tables and the sector below the floor read the same as the pre-RadioFoundry backup |
| Volume knob | **working** | PA0 with PE13 high; the on-screen bar follows the knob (no audio path to set yet) |
| FM receive (AT1846S) | **works** | 445.250 MHz, a low-power handheld a few meters away: `rf.rssi` from about 53 (idle, receive path on) to 127 (the scale's top), noise from about 65 to 8, the squelch flag and PB1 set; the squelch opened and closed the speaker on its own with every burst, and the owner heard the audio. 144.525 MHz the same way: `rf.rssi` from about 55 to 124, noise from about 65 to 8, the squelch opening and closing with every burst. CTCSS receive on 144.525 MHz with 100.0 Hz: with the tone every burst set the match flag and opened the speaker; without it the carrier was seen in 25 samples and the speaker never opened. DCS 023 normal the same way: with the code the match flag set and the speaker opened on every burst (26 of 27 samples, the other a burst's turn-off code); without it 23 carrier samples and the speaker never opened. RSSI to dBm is not calibrated |
| APRS (AFSK) | transmit and receive **work** | transmit: the MCU's tones through the HR_C6000's MOD1 offset, decoded off air with a valid FCS; receive: the HR_C6000's FM copy, three frames from an SDR decoded (below) |
| FM sub-audio | CTCSS and DCS **work** both ways | transmit checked on an SDR (DCS normal and inverted with its turn-off tail, CTCSS 100.0 Hz); DCS receive opened on its code and stayed shut on another (below) |
| FM transmit tones | **work**: the 1750 Hz burst, DTMF, the roger beep | the AT1846S's tone generator in place of the microphone, as the stock firmware sends its start tone (below) |
| Transmit (FM) | **works** (low power) | in the default image (`TX=n` builds a receive-only one). First run in a bring-up image (`build/dm1702-tx`): seven key-ups on 144.525 MHz from the debug link's PTT, then three from the PTT button (PE11) (TX limit to that frequency, 15 s time-out): transmit state, PC4/PC5 high, PC6 low, PA4 at the calibrated low-power drive, the AT1846S at 0x4046, all back to receive at key-down; the UV-K5 nearby showed the carrier every time and heard the voice (a howl when close; louder with the HR_C6000 mic gain 0xE4 raised from 0x08 to 0x0F live). The PA drive comes from the radio's own calibration block (found and parsed at start-up, `board.tx.cal`); refused on a missing, erased or implausible calibration and above a drive cap; no DCS; high power in the default image (`TX_HIGH=n` leaves it out), not yet tried on FM. Voice level and deviation not judged (needs a second listener or a deviation meter) |
| DMR (HR_C6000) | receive and transmit with voice **work**, low and high power (in the default image, the codec merged with `--stock`) | group calls from a duplex hotspot decoded and played; private calls to BrandMeister's Parrot through the hotspot, woken from idle, played back (below). Transmit needed a Freq trim |
| P25 (air interface) | **works** both ways, voice (default image) | through the duplex hotspot: the hotspot's P25 BER test decoded our transmission (0.84 %), Parrot (TG 10) played back, a replayed network call decoded and played (below) |
| NXDN (air interface) | **works** both ways at 4800 bit/s, voice (default image); 9600 bit/s both ways against the SDR (below) | transmit through the chip's physical layer mode: the hotspot's NXDN BER test decoded it with no errors and MMDVMHost took the call; receive through the chip's FM copy and the soft modem, the voice through the prompt tone FIFO: the Parrot's reply played clean (below) |
| Audio | **works** | FM receive from the AT1846S's own output with the stock firmware's register state (hardware-dm1702.md 15.12), amplifier PB9/PB8, PE15 high; the knob sets the AT1846S volume. Key beeps: PCM over I2S3 into the HR_C6000's codec (15.13; `audio.blocks` counting, no late or dropped blocks), heard on the radio once the chip's 0x10 lost its FM bit (with it set only pops); FM hiss still heard with it clear. An earlier silent run was a broken speaker joint, so the silent results before it don't count |
| GPS | **works** | the ATGM336H on USART1 RX (PA10) at 9600 baud, its supply on PD9 (hardware-dm1702.md 15.19): detected and NMEA flowing indoors; outdoors a fix with 10 satellites, the position right (the owner) |
| Voice prompts | **work** | a phrase pack in the data flash's last 640 KB (0xF60000), written with `tools/voice_pack.py write` over the fast CPS protocol; spoken through the beep path (below) |
| VOX | **works** | the level from the HR_C6000's mic PCM over I2S (the stock VOX pin, PA3, follows the speaker); keyed on the voice, not on key presses or beeps (below) |

## 0. Before anything

1. Enter update mode with the stock bootloader: switch off, hold **#** and switch on with the volume knob; the screen
   stays black (hardware-dm1702.md 7). This is the way back to the stock firmware from any step below.
2. Build: `make BOARD=dm1702` (`build/dm1702/rfoundry_dm1702.bin`). The image starts at sector 2; the bootloader and its
   configuration block below it are never written.

Nothing in this image transmits: every band in `board.c` is receive only, and the radio interface tunes nothing.

## 1. It boots

| Look for | Proves | If not |
|---|---|---|
| The screen flashes once at power-on, then the Home screen | clocks, the RTOS, the display reset on PD13 | `board_early_init` (`board.c`), `display_dm1702.c` |
| USB enumerates (it needs the PLL's 48 MHz) | the HSE and the PLL | `HSE_VALUE` in `board.mk`, `clock_crystal` in `board.c` |

## 2. USB and the debug link

| Look for | Proves | If not |
|---|---|---|
| A CDC serial port appears; `tools/rfoundry_debug.py ping` answers | OTG_FS on PA11/PA12 | `USB_PINS=pb14` (`board.mk`, the OTG_HS core's PHY) |
| `tools/rfoundry_debug.py view --section board` lists the keys of hardware-dm1702.md 14.4 | the board view | `view_line` in `board.c` |

## 3. Display and keys

| Look for | Proves | If not |
|---|---|---|
| Picture the right way up, colors right, no stray rows or columns at the edges | MADCTL, color order, offsets | `LCD_MADCTL_XOR`, `LCD_INVERT`, `LCD_COL_OFFSET`, `LCD_ROW_OFFSET` in `board.mk` |
| `board.lcd.wait_ms` small, `tries=1` | the panel answers after the reset pulse | `display_dm1702.c` |
| Each key moves the UI; `board.keypad` shows its bit while held | the matrix: strobes PA6, PD2, PD3, return lines D0-D5 and D7 | `input_dm1702.c`, the matrix in hardware-dm1702.md 14.5 |
| SK1 and SK2 register like the keypad's keys | the side keys on strobe PD3 (D5, D7) | the key map in `board.c` |
| PTT shows as a key and nothing transmits | PE12, the receive-only bands | `PIN_PTT` in `pins.h` |
| The orange top key shows as `input.raw_keys` bit 19 and steps the power level | PB10, active low | `PIN_KEY_TOP` in `pins.h` |

## 4. Backlight and LED

| Look for | Proves | If not |
|---|---|---|
| The backlight lights with the screen | PD8, active high | `display_dm1702.c`, `PIN_BACKLIGHT` in `pins.h` |
| Each color lights when driven, orange with both (the owner saw all three) | PE0 green, PE1 red, active high | `power_dm1702.c`, `pins.h` |

## 5. Battery

The battery is read on PA1 (ADC1 IN1) with VREFINT (IN17) in one ADC1 scan; PA1 is an analog input and nothing else.
The divider ratio is `BATT_DIV_X1000 = 3066`, from meter readings at two charge levels while `board.battery.pin_mv`
averaged three readings (receiving, speaker off): 8.06 V over 2624 (3072) and 7.92 V over 2588 (3060). The
warnings are on: `battery_low_mv` 6800 and `battery_critical_mv` 6400 in `board.c`, 3.4 V and 3.2 V a cell (our
choice; the spec gives no levels).

The board view shows the readings:

| Key | Meaning |
|---|---|
| `board.battery.adc` | `<raw>,vrefint=<n>`: PA1's and VREFINT's raw 12-bit averages |
| `board.battery.pin_mv` | `<pin mV>,mv=<battery mV>,div_x1000=<ratio>`: PA1 in mV (raw x 1210 / vrefint), the battery through the current ratio, unaveraged, and the ratio |

To check or redo the calibration (a different pack, say):

1. Measure the pack's voltage with a meter at its contacts while the radio runs, and read `board.battery.pin_mv` at
   the same time: `tools/rfoundry_debug.py view --section board`.
2. `BATT_DIV_X1000` = meter mV x 1000 / `pin_mv` (for example 7950 mV over 2650 mV gives 3000).
3. Build with it, `make BOARD=dm1702 BATT_DIV_X1000=<n>`, and check `mv` against the meter at a second charge level.
   Once two levels agree, put the value in `board.mk`.

At rest PA1 read about 3291 of 4095 with VREFINT at 1482, so about 2.69 V by VREFINT's typical 1.21 V.

## DMR receive (2026-11-20)

Bring-up image `make BOARD=dm1702 CONFIG_DMR=y BUILD=build/dm1702-dmr`, the VFO on a duplex Pi-Star hotspot's
transmit frequency (UHF), color code 1, slot 2, the hotspot linked to a busy BrandMeister talkgroup.

- The HR_C6000 interrupts on PC0-PC2 work as 15.13 gives them. With nothing on air the timeslot interrupt is silent;
  it runs every 30 ms once the chip has a DMR signal's timing.
- Group calls decoded: voice, LC headers and terminators with the right color code and base-station sync, the caller
  and talkgroup in the call view, late entry too.
- Found on the way: the volume hook wrote the FM volume into the AT1846S's 0x44, which in DMR is the baseband level
  into the HR_C6000 (the driver's DMR table: 0x07EF). With the FM value (0x0ABF) the chip found no sync at -35 dBm.
  The hook leaves 0x44 alone in DMR now.
- Voice: the codec merged into the image from the stock readout (`rfoundry flash IMAGE --board dm1702 --stock
  dm1702-app-V02.02.023.bin`; hardware-dm1702.md 8.2). The firmware found it (`dmr.codec=1`), and group calls played
  clearly: over a thousand frames per call with a handful concealed.
- A call plays only when it is to the talk target, the RX group list or with monitor on (the core's listen rules):
  the VFO's TG 9 didn't hear TG 91 until the target was set to it.
- Volume: the knob sets the HR_C6000's PCM gain (0x37, -31 to +12 dB) for DMR voice and beeps. At 0x00 (the stock FM
  value) the knob didn't reach DMR voice, and talkers played from quiet to too loud.

## DMR transmit (2026-11-20)

Image `make BOARD=dm1702 CONFIG_DMR=y TX=y BUILD=build/dm1702-dmrtx`, the codec merged, low power, TX limit to the
hotspot's receive frequency (433.725 MHz), 15 s time-out; a split channel through the same duplex Pi-Star hotspot,
color code 1, slot 2, private call to 9990 (Parrot).

- Each burst is keyed from PC2 (15.17): the AT1846S to TX 600 us after it, the PA 400 us later, dropped 32.5 ms after
  PC2. `pa_lead_us` (PC2 to the next timeslot interrupt) moved 1.1 ms for 22 steps of HR_C6000 0x12, so a step is
  about 50 us here; with the shared 0x0C the burst sits inside that window with margin, and the stock 0x3C lines up
  with the stock window the same way. A larger 0x12 changed nothing.
- On air the wake-ups went out but the hotspot almost never answered: one "Downlink Activate" in its log in about 36
  bursts, and no voice decoded while it was up for other traffic.
- The cause was the carrier: about 500 Hz low. Sweeping the hotspot's RXOffset found it: nothing at 0, +-1000,
  +-2000, +-3000 or +-3500 Hz, wake-up and Parrot at -500. An MMDVM hotspot's window is only about +-450 Hz (the
  DM-1701 notes saw the same), so 1 kHz steps can miss it. The calibration's two-point bias and offsets (0x47 / 0x48,
  0x02 / 0x04) are written as the stock firmware writes them.
- Fix: the Freq trim (Settings > Advanced) on this radio. The board retunes the AT1846S by it, receive and transmit,
  FM and DMR, in 62.5 Hz steps. At +1.2 ppm, with the hotspot back at its own offset, the radio woke it and Parrot
  played back; no refusals.
- The AT1846S gain registers (0x41, 0x42, 0x44) are no longer touched for DMR transmit: the stock firmware doesn't,
  and the 4FSK goes in through the HR_C6000's two-point outputs, not the AT1846S audio path. DMR entry writes the stock
  0x26-0x29 block (7D 40 7D 40).
- High power (the default image, `build/dm1702`; DMR, `TX=y` and `TX_HIGH=y` are now its defaults): 5 W picked in
  quick settings, keyed from another room with the 180 s time-out back, private call to Parrot: the hotspot woke and
  Parrot played back. No power meter on the bench, so the level itself is unmeasured.

## P25 (2026-11-21)

Default image (`CONFIG_P25` follows `CONFIG_DMR`); the board's air interface is the HR_C6000's physical layer mode
(`stm32_hrc_air`, modem-hrc6000.md 10). The correlator receives P25 (no FM copy tap on this board, so NXDN would be
transmit only). The same hotspot as for DMR (433.725 MHz in, 438.725 MHz out), P25 enabled with NAC 293 (hex), the
VFO in P25, low power, Freq trim +1.2 ppm.

- Transmit is keyed like a DMR burst (the AT1846S 600 us after the switch, the PA 400 us later) but held for the
  whole transmission, with no drop timer; the switch back to receive ramps it down. A missed AT1846S write retries
  instead of losing the key-up. Keys counted one per transmission, none skipped.
- The calibration's modulation pair is equal (0x45 = 0x46 = 0x2F here), not about 0.51 apart as on the board the
  driver's numbers come from; the driver scales both (0x2E for C4FM) and that is right on this radio.
- Off air: MMDVMCal's P25 BER test on the hotspot decoded a 4 s transmission, 23 frames, 238 errors in 28359 bits
  (0.84 %), the terminator received. Through MMDVMHost: "received RF voice transmission from N0CALL to TG 10,
  3.8 seconds, BER 0.5 %", and Parrot played back.
- Receive: a network call recorded at the hotspot and replayed into it (`tools/bench/mmdvm_net_replay.py`) decoded
  in the P25 mode: 2 calls, 18 units, 144 voice frames, 6 bad. A capture of the same call (`air rx`, `CONFIG_AIR_RAW`)
  decoded offline with `p25tool.py decode --air-jsonl`: NID errors 0-7, voice about 3.5 % of the bits corrected. The
  soft levels sit unevenly (the inner symbols nearer zero on one side), so the slicer is worth a look.
- The first attempts failed only on the NAC: `rfoundry_debug.py radio p25 nac=293` takes decimal (0x125), while
  Pi-Star's 293 is hex. Both ends then dropped every frame silently: the hotspot logged nothing, the radio counted 44
  syncs and no units. Give NACs with `0x` (`nac=0x293`); the view prints them in decimal (659).
- A deviation sweep (the pair 0.7-1.8 times) and a carrier sweep (0x04 over its range) while keyed decoded nothing
  either, for the same reason; they show nothing about tolerances.

## NXDN (2026-11-21)

Default image (`CONFIG_NXDN`); the same provider as P25. The hotspot as for P25, NXDN on, RAN 1; the radio at 4800
bit/s (MMDVM's rate), RAN 1, TG 10, unit ID the owner's NXDN ID. Its correlator can't take NXDN's 10-symbol sync,
so NXDN is received through the chip's FM copy (fit 0x27; 0x22, transmit only, without it).

- Transmit, off air: MMDVMCal's NXDN BER test decoded a 4 s transmission, 50 frames, 0 errors in 9400 bits, the
  release frame received.
- MMDVMHost first dropped every call without a word: with its NXDN `SelfOnly=1` and no NXDN ID of its own (only the
  DMR ID in its configuration), it refuses our unit ID. Its modem trace showed the frames it got; they decode whole
  with `nxdntool.py decode` (header, group 41280 to 10, 25 voice frames, release, nothing corrected). With
  `SelfOnly=0`: "received RF end of transmission from N0CALL to TG 10, 3.1 seconds, BER: 0.0%", and the Parrot
  answered.
- Receive was tried through the chip's FM copy (`air_tap`, `board.baseband`, modem-hrc6000.md 10.6): the Parrot's
  replies decoded (3 calls, 77 frames, 268 voice frames, no LICH failure, no FEC bit corrected) and the core played
  them with the amplifier on, decoded PCM peaks about 2800, but nothing came out of the speaker. In the copy's set-up
  the chip is in FM (0x10 = 0x80), where the codec's line out carries only the chip's own FM receive path
  (modem-hrc6000.md 8, codec in FM mode): beeps were silent too, 0x36 = 0x02 gave the receiver's hiss and still no
  beep, and 0xE3 bits 7-6 (all four values) changed nothing. This radio's speaker hangs off that line out (FM audio
  takes its own route from the AT1846S, PE15).
- An ADC instead (it would leave the chip out of FM): no receive audio reaches the MCU, the stock firmware reads none
  (hardware-dm1702.md 15.18). Bench, ADC1 at about 10 conversions a second: PA3 rises with the speaker (the VOX detector, a smoothed level: 545-744 counts on
  monitor noise, sd 50), PB1 goes high with the AT1846S squelch, no other free channel follows the signal. The
  codec's inputs, through the audio probe (`CONFIG_AUDIO_PROBE`, the board's audio tap), with the hotspot's signal
  and without: LINEIN1 is the microphone (about 4700 rms while the speaker played, acoustic), MIC_P / MIC_N and
  LINEIN2 show 2-20 counts of AC either way. LINEIN2 rails at full scale for a few seconds after it is switched on
  (a DC step through the codec's high-pass), then settles near 0.
- The way without one: the prompt tone FIFO, the stock firmware's tone path (15.13), reaches the line out with the
  chip in FM too. Probe tones (`aprobe music`, 0x06 bit 1 set) were heard with 0x10 = 0x6E and with 0x10 = 0x80;
  0x37 didn't change their level (-31 and +12 dB sounded the same). So the board takes the FM copy again (`air_tap`)
  and sets `prompt_speaker`: while the copy runs, the speaker PCM goes through the FIFO, scaled by the volume
  (modem-hrc6000.md 10.6).
- First run broken: the playback started too early (96 samples queued, gaps every 20 ms), then the FIFO task ran
  below the soft modem's (refills up to 28 ms late against an 8 ms FIFO), then the CPU: the configuration port ran at
  500 kHz (1000 ns half periods), so a 64-byte block took 1-2 ms of bit-banging, a third of the CPU at 8000 samples a
  second; the audio task dropped blocks (`audio.dropped` 15) and voice frames (`voice.rx_overflows` 8).
- The port's speed: after the chip's power-on init, reads of nine registers and write-backs of 0x37 were clean at
  every half period from 700 ns down to 80 ns (180 reads and 60 write-backs each). At power-up a few MHz didn't
  answer, so the port starts at 1000 ns and goes to 250 ns (about 2 MHz) once the init has run. With that the
  Parrot's reply played clean, volume on the knob: 196 voice frames, none bad, no block dropped, no frame lost.
- 9600 bit/s: MMDVM runs NXDN at 4800 bit/s only, so 9600 was checked against the SDR (NXDN 9600, below).

## FM transmit tones (2026-11-21)

Default image (`CONFIG_FM_TX_TONES`, `CONFIG_DTMF`). The stock firmware's start tone and keyed sidetone routines
(hardware-dm1702.md 15.12, 15.14) give the recipe: the AT1846S's tone generator (tone 1 0x35 and tone 2 0x36 in 0.1
Hz, single tone mode in 0x79 bits 15-14, the TX voice select 0x3A bits 14-12 = 001 for tone 1, 011 for both) with the
HR_C6000's FM transmit path (0x60 = 0x80, the microphone) closed meanwhile. Morse keying (`tx_tone_key`) sets the
voice select to 000 between elements, a silent carrier. The sidetone (`tx_tone_side`) loops the tone back in the
AT1846S (0x57 bit 0), passes it through the HR_C6000 (0x36 = 0x02) and keeps the amplifier on. The tone deviation is
the stock firmware's (0x59 left as the key-up wrote it).

On air, 433.725 MHz at low power into the UV-K5 nearby (TX limit to that frequency):

- The 1750 Hz burst (`rfoundry_debug.py radio burst on 2000`, then 4000): a steady tone on the UV-K5 each time; the
  radio keyed and returned to receive. No tone on the radio's own speaker: the core turns the sidetone on only for a
  signaling start tone, not for the burst.
- DTMF: PTT held, 1, 5, # on the keypad: the UV-K5 played each digit's pair.
- The roger beep (`radio set roger_beep 1`): heard at PTT release.
- Not tried: the CW ID (keyed by the hotspot's SFR mode), the sidetone of a signaling start tone, the deviation of
  any tone (no meter).

## APRS transmit (2026-11-21)

Default image (`CONFIG_APRS_AFSK`). The test call N0CALL-7 (`aprs call`, RAM only), the APRS frequency 433.725 MHz
(region custom, the TX limit to it), status packets (`aprs status TEXT`); afterwards back to region NA.

- First through the AT1846S's tone generator, retuned from TIM6 at each symbol (`dm1702_rf_isr_write` on tone 1,
  0x35): 365 writes a frame, none refused, the longest 241 us. On a phone's waterfall the frame was one line at 2200
  Hz, the first symbol's tone. Toggling 0x35 from the debug link during a 1750 Hz burst: every 500 ms both tones
  showed, every 100 ms or faster one. The generator doesn't follow retunes this fast; steady tones (1750 Hz, DTMF) are
  fine.
- Then through the HR_C6000's MOD1 offset (0x04, `platform/stm32f4/hrc_afsk`): a probe tone through 0x04 while keyed
  (`aprobe mod`, about 24,500 writes a second) was a clean tone on the UV-K5 at 60 steps, and 600-3000 Hz at 40 steps
  all came through. The module writes 9600 samples a second (eight a symbol at 1200 baud) from TIM6, the longest
  interrupt 27 us, none refused; the microphone (LINEIN1) is off for the frame. 50 steps at level 50.
- Off air: a HackRF at 433.525 MHz, 2.304 Msps, through `tools/aprs_afsk_check.py --rate 2304000 --offset 200000`:
  `N0CALL-7>APRDFX,WIDE1-1,WIDE2-1:>RadioFoundry HackRF test 1`, FCS valid; TXDELAY 44 flags (293 ms); deviation
  2414 Hz peak, mark 1300 Hz, space 2300 Hz, twist -5.0 dB (the pre-emphasis the module gives); phase residual 10.0
  degrees rms over 369 tone changes (1 % over 45).
- Two phone apps listening through the UV-K5's speaker decoded nothing, from either path; one showed the 1200 Hz tone
  well under the 2200 Hz one. The SDR check decoded the first frame it saw.

## APRS receive (2026-11-21)

Default image (`CONFIG_APRS_RX`). In this radio's FM set-up the AT1846S doesn't feed the HR_C6000: with the FM copy set
up by hand in FM (0x10 = 0x80, 0x34 = 0, 0x81 bit 1), the receive RAM showed the same noise (sd 40-80) with the
hotspot's P25 replay on the channel as without, where in the DMR set-up the copy swings by thousands. So the board's
AFSK receive path (`hal_afsk_t.rx_start`, aprs.md 5.3) puts the chips in the DMR set-up on the core's FM channel while
it runs, takes the copy (`stm32_hrc_baseband`, 8 kHz) for the demodulator, and goes back to FM when the core stops it,
moves the frequency, asks for DMR or keys up. FM audio is silent meanwhile (the speaker's route is the codec's, and the
squelch no longer switches the amplifier); beeps still play through the prompt FIFO.

- A HackRF sent three frames on 433.725 MHz at its lowest TX gain (`N0CALL-1>APZRFT:>RadioFoundry receive test`, 300
  ms of flags, 1.4 / 2.5 kHz mark / space deviation, I/Q made with `aprs_afsk_check.py`'s frame and AFSK builders) to
  the radio listening there (APRS region custom, VFO on the frequency, `aprs.rx_listening=1`): `rx_frames=3`,
  `rx_hdlc_frames=3`, `stations=1`, `rx_bad=0`; one FCS error counted besides (noise between the frames).

## SDR checks (2026-11-21)

A HackRF One beside the radio: received at 433.525 MHz, 2.304 Msps, the channel 200 kHz up (`hackrf_transfer -r`),
checked with `tools/sdr_fm_check.py --rate 2304000 --offset 200000`, and for P25 and NXDN demodulated to a 16 kHz
discriminator with `sdr_fm_check.demodulate` and decoded with `p25tool.py disc` / `nxdntool.py disc --rate 16000
--full 8000`. The radio keyed from the debug link (`radio burst`, PTT, DTMF), 433.725 MHz, 12.5 kHz. Carrier offsets are
the HackRF's own error plus the radio's (+230 to +340 Hz), so not a measurement of the radio.

| Check | 1 W | 5 W |
|---|---|---|
| FM 1750 Hz burst | 2456 Hz peak (after the fix below) | 2455 Hz peak |
| DTMF `15#` | decoded, 200 ms digits, 2430 Hz peak, twist +9 dB on the carrier (+4.6 dB after de-emphasis) | not run |
| P25 voice call | 19 units, 153 voice frames, none bad, no bit corrected, outer 1742 Hz (96.8 %) | the same, outer 1746 Hz (97.0 %) |
| NXDN voice call (4800 bit/s) | 40 frames, 152 voice frames, no failure, no bit corrected | the same |

- The transmit tones went out at 3.27 kHz peak with the stock tone deviation (0x59 = 0x40 in the voice field) on a 12.5
  kHz channel. The board now writes 0x30 for the tone on 12.5 kHz (2.46 kHz) and keeps 0x40 on 25 kHz, and puts 0x59
  back when the tone ends.
- Level, the HackRF without its antenna (its LNA 32, VGA 30): 1 W -22.3 dBFS, 5 W -19.3 dBFS, 3 dB apart where 1 to 5 W
  is 7 dB. Not a power measurement (near field, an uncalibrated receiver); open until a wattmeter.
- P25 receive from a clean signal: a call made with `p25tool.py gen` (22 units, 180 random voice frames) and `p25tool.py
  mod`, FM modulated to I/Q and sent from the HackRF on 438.725 MHz: at its lowest TX gain 22 of 22 units, 180 of 180
  voice frames, 3 bad, 52 bits corrected (0.2 %); 10 dB up 21 units, 180 voice frames, none bad, 24 bits (0.1 %). The
  3.5 % corrected in the hotspot's calls is the hotspot's signal.

## DCS (2026-11-21)

Transmit in the stock order of 15.14 step 9: 0x4E to the no-tone value, the driver's `at1846s_set_tx_tone` (0x4A
0x3480, the code word bit reversed into 0x4B / 0x4C, 0x4E's selection), then 0x4E written 0x2082 and its final value
(0x2482 normal, 0x2582 inverted) as the stock firmware does; 0x59 takes the calibration's DCS deviation. The turn-off
tail is the driver's `at1846s_tx_tail` (0x4E back to the CTCSS selection, which sends 0x4A's 134.4 Hz) through
`hal_radio_t.tx_tail`.

SDR (as in the SDR checks above), the VFO's TX tone set from the debug link (`radio tone tx dcs 19`, 023 as its 3-bit
octal groups):
- DCS 023 normal: D023N, +-272 Hz, 68 word matches; tail 134.4 Hz for 0.32 s, ending 0.02 s before the carrier.
- DCS 023 inverted: D023I (the checker names it D047N, the same word), +-274 Hz; the same tail.
- CTCSS 100.0 Hz: 100.00 Hz, 381 Hz peak.
- Receive: the two recordings sent back from the HackRF (its center 200 kHz under the radio's 438.725 MHz) with the
  VFO's RX tone DCS 023N: the 023N one opened the squelch for its length, the 023I one never did; with no RX tone the
  023I one opened it.

## Battery save and VOX (2026-11-21)

- Battery save (`hal_radio_t.rx_sleep`, FM only): the AT1846S idle and the band's receive path (PA2 / PA5) off,
  woken with the last `rx()`. With `rx_save` on and a 5 s idle time the receiver cycled asleep and awake
  (`rx_sleeping`), and an FM transmission replayed from the HackRF while it cycled woke it and held the squelch open
  for its 2.2 s.
- VOX: PA3 (the stock firmware's VOX detector, hardware-dm1702.md 15.18) went into the ADC scan as the microphone
  level (`hal_power_t.mic_level`, 0 while the speaker plays, as the stock check). Squelch closed, amplifier off: 5-9
  counts quiet (level 20-27), at most about 20 counts with the owner talking loudly close to the radio (level 35),
  where the stock thresholds start at 244. Speaker noise had put it at 545-744. So VOX stays out (`BOARD_NOT_WRITTEN`)
  until it is known what feeds PA3 or what the stock firmware switches on for VOX.

## Scan and dual watch (2026-11-21)

The HackRF replaying an FM recording (2 s with 100 Hz CTCSS, the first second silent) at its lowest TX gain:
- VFO scan 438.650-438.800 MHz (`radio scan-vfo`): about four channels a second; on the signal it held on 438.725 MHz
  with the squelch open and resumed when it ended.
- Dual watch, the VFO (438.725 MHz) and the zone's FM channel (144.525 MHz) (`radio scan dual 0`, one receiver
  alternating): the signal on 144.525 MHz held it on B for the 2.3 s, on 438.725 MHz on A; both resumed after.

## GPS, USB network and the VOX source (2026-11-21)

- GPS: PA10 (USART1 RX) sat low and silent under RadioFoundry; the stock firmware powers the module from PD9 (high =
  on, 15.19). With the shared receiver (`platform/stm32f4/gps_uart`, 9600 baud, a 5 s listen with the module powered,
  then PD9 by the setting): `pos.gps_present=1`, `gps_heard=1`, NMEA flowing, no fix under the barn's metal roof. The
  module keeps the stock firmware's PCAS configuration, so nothing is sent to it. Outdoors: a fix with 10 satellites,
  the position right (the owner's check on the radio).
- USB network (`board.netif` = the shared NCM adapter): `radio usb network` re-enumerated it as 1FC9:0096; on
  Windows it took its DHCP address (12.48.81.186, the radio 12.48.81.187, from the DMR ID) and served the status page
  (HTTP 200 every time, 70-90 ms through TCP's retransmits) and the debug link over UDP (1-18 ms). But 45 % of ICMP
  pings and 30 % of debug link UDP pings were lost; the counters show `netif.tx_busy` about six retries a sent frame
  and `rx_dropped` rising: the shared driver (`drivers/usb/usb_ncm.c`) holds one transmit frame and refuses the next
  while the endpoint is busy. `radio usb serial` over the network brought the serial port back. The owner saw USB
  drop and come back several times around the switches.
  With Linux as the host instead (the adapter passed through to WSL2, `cdc_ncm`, 12.48.81.186/31 set by hand) the
  same radio and image lost nothing: 70/70 ICMP pings (3-170 ms), 20/20 debug link UDP pings (4-20 ms), the status
  page 3/3 (about 80 ms), and over a 50-ping run `tx_stalls` and `rx_dropped` didn't move (`tx_busy` once). So the
  loss is between Windows' NCM driver and the adapter, not in the radio's driver; it needs a look from the Windows
  side (a capture with USBPcap) and another radio's figure on Windows. Passing the adapter through usbipd takes
  `--auto-attach` and the interface set up before it arrives: the adapter re-enumerates when the host sends nothing
  for 5 s after configuring it (`COLD_BOOT_QUIET_MS`), and goes back to serial after two tries.
- VOX: with monitor noise on the speaker PA3 read 35-43 counts in the ADC scan (5-7 quiet); with the amplifier muted
  from the debug link (PB8 high) it fell to 5-9 at once, and rose again unmuted. So PA3 follows the sound after the
  amplifier (the speaker line, or the microphone hearing the speaker); loud speech gave about 20. VOX stays out.
- The flash stub: the stub's host tools (`stub/f4stub.py`, the web flasher's `f4stub.js`) took 0x0800C000 as every
  radio's application base and sector 3 as the commit sector. They now take the base from the board's record and commit
  in the sector it starts, sector 2 here (self-tests for a sector 2 board in both). The board record: id 6 (8 since
  2026-12-10, when the AT-D578UV took 6), SPI1 mode 0 at 4.5 MHz, the `PIN_FLASH_*` pins, the 8 MHz crystal, base
  0x08008000; `HSE_VALUE` is 8000000 now, with the PLL plan the measuring start-up chose (M 8, N 336, P 2, Q 7). On the
  radio (b39883ba, flashed through the vendor update): USB and the debug link up on the fixed clock. `stubtool.py
  --rfoundry-enter --board dm1702 --progmem` loaded the stub over the debug link (USB adopted), took the record (SPI
  flash 16 MB, JEDEC ef4018) and read the 1 MB program flash in 5 s, the application byte for byte the flashed image.
  `rfoundry flash --route stub`, no keys held: an image differing in one constant (`BATT_DIV_X1000` 3067) went in with 3
  sectors written, 5 unchanged, verified by CRC, in 5 s, and the board view showed `div_x1000=3067` after the restart;
  the normal image back the same way (4 s, 3066). Not known: whether the vendor bootloader stays in its update mode with
  the commit word erased (an install cut short); # at power-on reaches it either way.

## Voice prompts (2026-11-22)

- The area: the data flash's last 640 KB, 0xF60000-0xFFFFFF (`flash_dm1702.c`, `voice_addr`), above the codeplug and
  below nothing of the stock firmware's. `cps_fast` INFO reports it at offset 0x260000 from `openfw_eeprom`.
- The pack: `voice_pack.py build --engine sapi` (Windows' own voice through `powershell.exe`, from WSL), 38 of 38
  phrases, 18.6 s of speech, 74831 bytes. `voice_pack.py write --port /dev/ttyACM0`: 19 blocks written, the CRCs read
  back the same; the radio opened it again at the end of the session (`voice.pack=1`, `voice.phrases=38`,
  `voice.why=0`), no restart needed.
- On the radio (2be841cf, installed through the stub): Settings > Sound > Voice prompts on said "voice prompts on";
  channel and zone changes with the keys and VFO frequency steps were spoken; PTT during a sentence stopped it (the
  owner: "all works"). Speak status (long USER_3, and the Actions) said the channel, mode, power and battery; a scan's
  stops were not spoken. The level is the beep level; at 8 kHz it sounds like a phone line, as expected.
- RAM: the player takes about 700 bytes; about 1 KB of the DM-1702's RAM is left spare with it built.

## VOX (2026-11-22)

- The source: PA3 follows the speaker (above). With the audio probe (`CONFIG_AUDIO_PROBE`, a bench image without USB
  network mode for RAM) the codec's mic PCM over I2S carried the voice in receive: left channel 50-130 rms quiet,
  700-1700 talking, 1200-2500 loud, peaks 150-450 quiet and 2000-8200 talking.
- The meter (603943da, `platform/stm32f4/hrc/i2s_pcm.c`): started by the first `vox.level` read, level 35-37 in quiet;
  stopped by itself after 50 halves (1 s) with no reader; the audio stream untouched (`audio.blocks` 0).
- On air, FM at low power, VOX on every FM channel at sensitivity 5 (threshold 60): quiet read 33-52 and never keyed;
  talking read 58-78 and keyed within a quarter second, unkeyed about 1.5 s after (ten key-ups). Key presses keyed it
  too (the click next to the microphone, the key beep): the core now waits 1 s after a key edge, a key press or a
  beep (a33c8207). Retest: presses at level 64 didn't key, the voice did, a press while keyed kept it keyed (the
  owner: "everything works"). Digit keys pressed during a VOX transmission sent their touch tones, as with PTT; touch tones are PTT's
  only since (the owner's choice, host-tested).

## The orange top key (2026-11-22)

- Not in the matrix: `board.keypad` stayed `00,00,00,00` over 228 reads while the owner pressed it five times, the
  no-strobe read included.
- `tools/stm32_gpio_probe.py watch` (every GPIO input, 60 s, five presses held about 2 s): apart from the GPS (PA10),
  the I2S clocks and data (PA15, PC10, PC12) and PB0, only PB10 and PB11 moved. PB10 went low for as long as the key
  was held (2.13, 1.90, 1.72, 1.61 s, and shorter taps); PB11 dipped for about 0.35 s at most presses. PB10 is the key
  (an earlier survey found it held high from outside); PB11 is left alone.
- Read as `KEY_TOP` (PB10, active low, internal pull-up added): `input.raw_keys` 0x00080000 while held, and each press
  stepped the power level 1 W / 5 W (the owner). Held 1.5 s it is emergency, not tried (it can transmit).

## The knob's power switch (2026-11-22)

- With USB attached, the knob turned off twice: the radio went dark at once each time (the debug link gone), and came
  back on switching on. The battery sense read 8.05-8.08 V up to the last reading (every 150-200 ms), the pot at its
  bottom (41-61 counts): no dip to catch. So the switch cuts the whole supply, USB doesn't hold the radio up, and there
  is no power hold or "switched off" reading; `switch_on` stays always true. Settings written within 2 s of the
  switch-off (`SETTINGS_SAVE_DELAY_MS`) are lost, as on any power cut.

## NXDN 9600 (2026-11-22)

MMDVM has no 9600 bit/s NXDN, so against the HackRF (as in the SDR checks above), the radio on the VFO, RAN 1, TG 10,
1 W (e1bd3acc plus the top key; the NXDN code is the default image's).

- Transmit: `radio nxdn rate=9600`, 4 s from the debug link's PTT on 433.725 MHz, `nxdn.tx_syms` 19992 (4998 symbols a
  second), no underrun. The HackRF's capture (433.525 MHz, 2.304 Msps, the channel 200 kHz up), demodulated to a 16 kHz
  discriminator with `sdr_fm_check.demodulate` and decoded with `nxdntool.py disc --9600 --rate 16000 --full 8000`:
  104 frames, no LICH lost, 204 voice frames, no SACCH or FACCH1 failure, no bit corrected, RAN 1, group 10, the
  release decoded. Deviation from the symbol centres (resampled to 10 samples a symbol): outer 2.50 kHz, inner 0.80
  kHz (TS 1-A: 2.4 and 0.8 kHz), ratio 3.11; a rough figure from one capture (the HackRF overloaded at 2 dBFS).
- Receive: a call from `nxdntool.py gen --9600` (RAN 1, unit 4321 to group 10, 120 voice frames, 61 frames), shaped
  with `nxdntool.py mod --9600 --rate 48000`, FM modulated to I/Q 200 kHz from the tuner and sent from the HackRF at its
  lowest gain on 438.725 MHz (checked first by decoding the I/Q file back: 61 of 61 frames). The radio: `rx_calls` +1,
  `frames` 61, `voice` 120, src 4321, dst 10, RAN 1, no LICH, SACCH or FACCH1 failure, no bit corrected. Sent again
  and watched: `state=rx`, `nxdn.rx=1`, `nxdn.played=1` while it ran (the made-up voice frames played as noise), both
  cleared at its end. Not heard from a second radio at 9600: none on the bench speaks it.

## Upstream main and PRs merged (2026-11-22)

`dm1702-upstream`: main (75 commits) and PRs #957, #896, #869, #669, #805, #561, #526. On the radio:

- Boots; voice pack open (38 phrases); key beeps, voice prompts (channel change, Speak status) and VOX keying heard and
  working (the owner). The VOX meter runs in main's reworked I2S driver.
- DMR, the talk permit before keying (#561, `CAP_BEEP_NOT_ON_AIR`): at first silent, since `tx()` turned the amplifier
  off when it armed the keying; in DMR the PCM route alone decides it now. Heard before keying, and the Parrot's
  playback has no permit in it (the owner).
- NXDN 9600 receive through main's prompt FIFO, speech from `tests/data/voice/ten_second_countdown.ambe` via the
  HackRF: the voice heard and the knob setting its level (the FIFO gain, `stm32_i2s_pcm_fifo_gain_db`). 270 frames, no
  LICH, SACCH or FACCH1 failure. Runs that decoded nothing were the HackRF warming up: 3 kHz low by then (a call sent
  1.5 and 3 kHz high decoded, 1.5 and 3 kHz low didn't).
- Satellite TLE tracking (main's): 1.3 KB of main RAM. The main stack's reserve, `_Min_Heap_Size` (4 KB, nothing uses
  the C library's heap) on top of `_Min_Stack_Size` (2 KB), is 1 KB on this board (`memory.ld`): the main stack used
  about 300 bytes (`tasks.irq_free` 6784 of 7108 before, 5464 of 5764 after), and the stack check passes. The store's 12
  KB is in the gap between the journal and the open-firmware flash image (0xD1C000). The ISS's TLE installed with
  `tools/satellite_tle.py install`, read back verified (1/10); heap free 2.35 KB in NXDN.
- GPS and NXDN: in NXDN mode the GPS doesn't get a fix; in FM, DMR and P25 it does at once (the owner, outdoors,
  2026-11-22). A fix already held survives a switch into NXDN (from P25 it held), so it is a moderate desense, enough to
  stop acquisition. NXDN receives through the HR_C6000's FM copy and the soft modem; that path, not main's prompt FIFO
  (no change with the FIFO idle), nor the configuration bus's edges (PE2-PE4 at the slowest output speed, live: no
  change), is the source. Not yet compared with the pre-merge build. Get the fix in another mode first
- NXDN 4800 through the hotspot (its NXDN `SelfOnly=1`, the owner's NXDN ID set there): RAN 1, unit 41280 to TG 10, the
  Parrot's reply played back clean through main's prompt FIFO (the owner). With #865 merged: the talk permit heard
  before keying, the Parrot's playback without it; no end-of-call tone in NXDN (DMR's only, as built).
- The RTOS heap: NXDN then DMR ran it out (main's FIFO feeder and ring kept, about 1.9 KB, plus DMR's soft combiner,
  about 2 KB) and the radio restarted 15 times (crash kind 3, `dmr`). The FIFO's memory goes back to the heap when its
  path ends now, the combiner is taken only with room to spare, and satellite TLE is off on this radio: free 2.5 KB in
  NXDN and 2.35 KB in DMR with the combiner held, no restart.

## Open items

- qdmr (2026-11-22, `openfw_wire_image`): the radio now answers qdmr's addresses from the image, at 0xD00000; a read at
  wire 0 and one at 0xD00000 give the same 1,179,648 bytes. Debian's dmrconf 0.12.1 then stops at "Cannot decode zone at
  index 1", as it did on the image placed by hand: its version, not the addresses. With a dmrconf 0.15.1 built from source the read failed on the erased in-use tables (hundreds of
  0xFF channels, then zone 1): the CPS now presents them as the radio reads them (`codeplug_bitmap_overlay`), and
  `dmrconf -D ttyACM0 -R openuv380 -y read` decodes the whole codeplug (the radio ID, TG 9, the two test channels, the
  zone). A write from dmrconf (one channel renamed) read back equal, and the radio showed the new name; the original
  written back the same way. Before:
  qdmr couldn't program the radio directly: its OpenUV380 driver reads and writes the open-firmware image at flash address 0, the stock codeplug here (a `dmrconf read` came back undecodable, "Cannot decode zone at index 0"; the radio refuses the writes). The route is qdmr YAML through the Codeplug Editor (23-radios.md, programming), or `tools/cps_client.py --offset 0xD00000` with a DFU (`tools/codeplug_port.py`). Debian's dmrconf 0.12.1 didn't decode this image either once wrapped at the right addresses (zone 1), older than the 0.15 the layout follows. Translating qdmr's addresses in the radio would make qdmr work directly, at the cost of raw reads of the stock area through that protocol.
- RSSI calibration (dBm): needs a signal of known level.
- The high power level: 5 W read only 3 dB over 1 W on the SDR (above); a wattmeter would settle it.
- DMR transmit: a repeater, and whether the stock firmware's carrier is as low on this radio (it would say
  whether the offset is the unit's or ours).
- USB network mode on Windows: about a third of the packets lost; none with a Linux host (below).
- The flash stub: what the vendor bootloader does with the commit word erased (an install cut short).
