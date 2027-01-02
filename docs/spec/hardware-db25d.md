<!-- SPDX-License-Identifier: MIT -->
# Radioddity DB25-D PRO hardware

This page holds the facts a firmware needs to bring up the DB25-D PRO mobile: SoC, memory, pins,
the two RF chips, display, storage, calibration, the PC link and the update path. The survey entry, with sources for
the model and FCC facts, is in [radios.md](radios.md). The HR_C7000 itself (UARTs, timers, ADC, DAC, PIC, GPIO) is in
[hardware-dm32.md](hardware-dm32.md) and its modem in [modem-hrc7000.md](modem-hrc7000.md); this page only says
where the DB25-D differs.

Values marked `(measured)` were checked on a DB25-D PRO (firmware 909E.D6x.EARSAB.020) on 2026-10-16 or later, or on the
SDR bench. `(datasheet)` is from a chip data sheet or the HR_C7000 user guide. `(unverified)` is not confirmed on a
radio or in a datasheet.

| Section | Contents |
|---|---|
| 1-2 | Models, memory, clocks |
| 3 | Pin map: buses, RF switching, keys, hand microphone |
| 4 | RF chain: the two RF chips, register values, TX and RX sequences, DMR path |
| 5-6 | Display, storage, calibration |
| 7 | PC link, update and recovery |
| 8 | Codec |
| 9-10 | How RadioFoundry uses it, open questions |

---

## 1. Models and batches

| Item | Finding |
|---|---|
| SoC | One HR_C7000 (CK803S core), marked "HR_C7000 D56323MP1" |
| Boards (PRO) | Control "CDR300UV-MCU-BT-AI-TDA-1.0", display "C7DR300UV-TFT-51M-FD-2.0", RX "C7DR300UV-RX-BT-AD-3.0", TX "C7DR300UV-TX-RD35-BT-AD-3.5" |
| One image for every board | The firmware identifies both RF chips at boot (section 4.2) and writes two letters after the "D" of its version string |
| Batch codes | D64, D66, D6T: FD6818 main transceiver (2021-2023), LO 0x7813, FD6818 or AT1141 (4.8). **DBB: two BK4819, the PRO** |
| Minimum vendor firmware on a PRO | The 2024-05-09 build is the first that knows the BK4819. Older vendor firmware must never be loaded on a PRO |

## 2. Memory and image

| Item | Finding |
|---|---|
| Program flash | XIP at 0x03000000. Boya, 2 MB (JEDEC ID 68 40 15), 4 KB sectors. QE (status register 2 bit 1) is set: the application sets it before it switches the controller to quad mode (measured) |
| Loader | 0x03000000-0x0300BFFF (48 KB, 36 KB used), the vendor IAP loader. It's never in an update package (measured) |
| Application | Linked at **0x0300C000**; the loader jumps to its first byte. Raw image: no header, no checksum, no encryption. On a normal power-on the loader starts it only if its first 4 bytes are **2C 11 01 C0** (the entry of the vendor application, `lrw r1, ...; mtcr r1, psr`), else it stays in update mode; right after an update it starts it without looking (measured) |
| RadioFoundry's layout | The BL2 (boot/db25d, [boot/README.md](../../boot/README.md)) in the 4 KB sector at 0x0300C000, carrying that signature; the application from 0x0300D000 (measured) |
| Clocks | The loader leaves the PLL at 72 MHz (24 MHz × 24 / 2 / 4), APB 36 MHz, on both paths into the application. The vendor application never writes the clock manager, so it runs on those. RadioFoundry re-programs the PLL to the DM-32's 168 MHz CPU / 84 MHz APB (section 2.1) (measured) |
| Start-up state | PSR 0x80000100, SP 0x50000, VBR 0x10000, cache set as on the DM-32 |
| SRAM | 0x10000-0x57FFF as on the DM-32. The vendor application uses 0x10000-0x525E0 |
| Modem SRAM | The vendor application copies its modem and vocoder tables to 0x18000800-0x18004F90 |

### 2.1 Clocks in RadioFoundry

| Item | Setting |
|---|---|
| Switch | `DB25D_FULL_CLOCK=1` (default, `board.mk`): CPU / AHB 168 MHz, APB 84 MHz as on the DM-32 (hardware-dm32.md 1.1). `DB25D_FULL_CLOCK=0`: no PLL change, 72 / 36 MHz as the loader leaves them. Both builds define `HRC_LOADER_CPU_HZ` = 72 MHz, which the stub hand-over uses (measured) |
| Limits | The user guide (4.2.2.2) gives CPU and AHB up to 192 MHz, APB up to 96 MHz (typical 120 / 60). 168 / 84 is inside them. The NAND takes 133 MHz, the ST7735S writes at up to 15 MHz (datasheet) |
| Start-up | The loader runs the CPU from the BPLL, which must not be reprogrammed under it. `hrc_clock_init` (RAM code, interrupts off, before the vector table is set up) saves CLK_MGR 0x010 / 0x024 / 0x028, sets the SoC clock select (CLK_MGR_CTRL bit 3) to the oscillator, clears the BPLL configure bit (bit 1), writes the 24 MHz / 1 × 28 / 2 / 2 word, USB / SDIO dividers and AHB:APB = 1:2 as the DM-32 does, sets bit 1 again, waits 100 us for the lock flag, then clears bit 3. The APLL (modem clock, bit 0) is left alone. If the PLL never locks within 2 s, the saved words go back. The XIP flash is switched to quad mode at divider 2 before, as on the DM-32; its SCLK follows the AHB clock (measured) |
| Timers, UART, SSI | All derive from `HRC_APB_HZ` at build time: timer 2 (microseconds), the tick, the one-shots, UART divisor 46 for 115200 (0.9 % slow; 20 at 36 MHz is 2.3 % slow), NAND SPI0 divider 4 (21 MHz, 9 MHz at 36), display SPI2 divider 6 (14 MHz, 6 MHz at 36) (measured) |
| Bit-banged display | Each phase of the clock line is written `hrc_bitbang_repeat(APB)` times (3 at 84 MHz, 2 at 36), so the phases stay over about 30 ns. Used only when the ADC 2 strap reads 50 or more (3.1) (measured) |
| Not clock dependent | The BK4819 3-wire bus, key scan, APC ramp and TX settling use `hal_delay_us` (timer 2). ADC conversions run from the 24 MHz oscillator (user guide clock tree: oscillator / 10); the ADC and UART wait loops are counted, and are shorter in wall time at 168 MHz, still several ms (measured) |
| Modem | The modem and codec clocks come from the APLL and the oscillator, not the BPLL (user guide clock tree), and `hrc_clock_init` doesn't touch them; the DMR code's assumptions are the DM-32's, which are 168 / 84 (datasheet) |
| Hand-over | `enter_stub` and `hrc_restart` (the REBOOT path) call `hrc_clock_restore_loader()` first: SoC clock to the oscillator, the saved CLK_MGR words back, lock, SoC clock to the PLL, so the loader (which finds the clock manager as it left it, a soft reset only resets the CPU side) and the runtime stub see the clocks they expect (the universal stub measures timer 2 anyway and gets the rates in CONFIG, 7; it measured 35.6 MHz). Before it the UART drains; after it the divisor is set for 36 MHz (20). A power cycle resets the clock manager (hard reset), and the BL2 (boot/db25d) runs before any RadioFoundry code, so the power-on stage catch always sees the loader's clocks even if RadioFoundry hangs at 168 MHz (measured) |

Check the clock on a radio: the debug link's `uptime_ms` has to advance one second per second (timer 2 counts APB cycles, so a
wrong APB shows at once) and the host link has to answer at 115200 (the UART divisor assumes 84 MHz).

## 3. Pin map

GPIO index as on the DM-32: 0-31 PTA, 32-63 PTB, 64-95 PTC. Levels are "high = on" unless stated.

### 3.1 Buses

| Bus | Pins | Protocol |
|---|---|---|
| Display | PTC2 (66) reset, PTC3 (67) CS, PTC4 (68) SCL, PTC6 (70) D/C (low = command); data on PTC7 (71) or PTC8 (72) | 4-wire serial, 8 bits MSB first, data set while SCL is low and taken on the rising edge. ADC channel 2 is a board strap. Reading ≥ 50: bit-banged GPIO, data on PTC7. Below 50: the SPI2 controller (0x140E0000), SCLK on PTC4 (IO_DIPLEX2 [6:5] = 1) and MOSI on **PTC8** (IO_DIPLEX2 [12:11] = 1); CS, D/C and reset stay GPIO.  The owner's radio reads about 2 (SPI2) (measured) |
| SPI NAND | SPI0 (0x140A0000), CS PTA18 (18) by GPIO | Mode 0, 8-bit frames, BAUDR 4 (21 MHz) |
| RF chips | SCLK PTB16 (48), SDIO PTB24 (56) bidirectional, SEN main PTB25 (57), SEN LO PTC20 (84) | 3-wire, as the DM-32's FD6818: 8-bit address (bit 7 = read), 16 data bits, MSB first. One lock around every access |
| RF chip lines | PTB27 (59) input with interrupt; PTB26 (58) input | ? (interrupt / sub-audio detect, status) |
| FM broadcast (RDA5802N) | Bit-banged I2C, SCL PTA7 (7), SDA PTA8 (8), 7-bit address 0x11 | |
| RTC | SoC I2C2, address 0x70 | |
| PC link | **UART1** (0x14040000), RXD PTA9 (9), TXD PTA10 (10), 115200 8N1. The vendor application's debug output goes to the same port.  RadioFoundry's host port, where a CPU fault's trace lines appear ([crash-log.md](crash-log.md) 2.3) | |
| GPS | UART2 (0x14050000, interrupt source 11), 9600 8N1 receive only; RXD pad PTA11 (IO_DIPLEX0 bit 11 = 0, HR_C7000 user guide 4.4.4.4); power PTB17 (49), **high = on**, confirmed on the radio 2026-10-17 (RadioFoundry's single constant is `GPS_POWER_ON_LEVEL` in `boards/db25d/pins.h`). Module: the green daughter board (CC1157G) | (measured) |

The DM-32's programming cable is on UART0. The DB25-D never uses UART0.

### 3.2 RF switching and the PA

| Pin | Use |
|---|---|
| PTC19 (83) | RX front end, on in both RX paths |
| PTB4 (36) / PTA25 (25) | RX path VHF / UHF |
| PTB3 (35) / PTA26 (26) | TX path (PA select) VHF / UHF |
| PTA23 (23) | High in RX, low in TX |
| PTB2 (34), PTA27 (27) | Low in RX. TX supply, **one pin per band**, raised 200 us into TX: UHF PTA27 high with PTB2 driven low, VHF PTB2 high with PTA27 driven low |
| DAC A | RX front-end tuning: the calibration value for the RX frequency, written at each receive set-up (6.4) |
| DAC B | PA power control. Ramped over 180 steps of 4 us at the start and end of each burst |
| DAC C | 1762 (0x06E2) at init, as on the DM-32; 1780 at each receive set-up |
| DAC init | IO_DIPLEX2 bits 27–29 cleared (all three outputs on their pins), PD_MODE_EN = 0, PD_CTRL = 0 (all channels on), every data register 0, then DAC C |

To TX: RX paths off, 50 us, tune, the page's TX-on delay, PA select of the band (UHF PTA26 high and PTB3 low, VHF the
reverse) with PTA23 low, 200 us, the band's TX supply, then the PA ramp up (4.4). To RX: the main chip to its RX state, the page's TX-off delay, the ramp down, both supplies and both PA selects low, PTA23 high, 300 us, the retune, the RX path of
the band, the band flags (4.3, register 0x33), 200 us.

The switch and supply pins are GPIOs: IO_DIPLEX1 bits 9–18 (PTA23–PTA27; bits 11 and 12 are the speaker enables, 3.3), 23–24 (PTA30) and 27–29 (PTB2–PTB4), IO_DIPLEX2 bits 22–23 (PTC18, PTC19). These are the reset values; RadioFoundry sets them in `io_init`, since a loader that left a pad on its peripheral would leave the RX or TX path dead.

Transmitter safe state (`board_rf_safe`, [crash-log.md](crash-log.md) 8), at every fault, reset and stub entry and first
in `main()`: TX supplies PTA27 and PTB2 low, PA selects PTA26 and PTB3 low, DAC B 0 and powered down, PTA23 high; on
the fault and reset paths also the modem's FM_PTT and LAYER2_TXRX_CTRL 0. The BL2 (`boot/db25d`) drives the
same pins (not the DAC) first, before it reads the power key; `boards/db25d/tests/bootDb25dTest.c` (`test_tx_off`) tests it. The BK4819s keep their state until the next start. Found on the
radio (2026-10-21): a fault while transmitting, then the soft reset, left the PA keyed at about 15 W of supply draw with
the radio stopped before the display was lit, until a power cycle; that fault is why `board_rf_safe` exists. The fault trace goes out on UART1, and was checked on the radio on 2026-10-21. A watchdog restart reports the cause `warm`.

### 3.3 Keys, encoder, power, LEDs, audio

| Pin | Use |
|---|---|
| PTB18, PTB20, PTB21, PTB22, PTB23 (50, 52-55) | Key matrix drive lines, idle high, driven low one at a time |
| PTB9, PTB10, PTB11 (41-43) | Key matrix sense lines, low = closed. PTB9 and PTB10 also carry one key each wired straight to ground (low with every drive line high) |
| PTA9 (9) | Also read as a GPIO by the key code: the mic connector's line that carries PTT and the radio's RXD. RadioFoundry counts a low PTA9 as PTT only 50 ms or more after the last good UART byte and held low that way for 20 ms with no flagged character, which starts the hold over (`drivers/input/sharedptt`, [gotchas](gotchas/16-input.md) 16.2), then on three scans in a row; the diagnostics line `mic` ends with `ign N`, the low scans ignored. The gate also needs PTA9 to have idled high for 100 ms, after the lines settle in the key scan's first 250 ms, before a low counts, as PTC11 does: a line a mic or cable holds low from power-on never keys (issue #716), and after 2 s shows as a stuck line. Some hand mics pull PTA9 low for PTT. A good byte just before the low (the contact's bounce, or a mic's own byte) is no reason to refuse the press; only a byte and a send of the radio's own since the last high read are ([gotchas](gotchas/16-input.md) 16.5). The interrupt edge on this pin gives the same rule, a press is a fall from idle high. The three-scan filter alone let debug link polling key the radio; with the gate, 30 s of polling gave `ign 5` and no PTT press (2026-10-19, measured) |
| PTC11 (75) | Hand mic PTT: high at idle, low while held. The pad has a pull-up, IOMGR_REN1 bit 9 (the LCD_DB4 pad; 0 = on), and IO_DIPLEX2 bit 15 = 1 selects the GPIO; RadioFoundry sets both in `io_init` (`board.c`). Before the pull-up was on, the line floated: with no mic in the front jack the line read low from power-on and never changed (0 edges in 25 s, cable in or out), which keyed the radio at every start without a mic (issue #230), and a mic without its own pull-up never read high, so its PTT never keyed. With the pull-up the line should read high with an empty jack too (not yet checked on a radio). RadioFoundry counts a low PTC11 as PTT only once the line has read high for 100 ms, after the key scan's first 250 ms (`drivers/input/plugptt`), so a line held low from power-on never keys. Diagnostics line `mic`: `mic AC a L/N c L/N ign N`, where A and C are 1 once PTA9 and PTC11 are armed, L is the line's level and N its edges. On the radio (2026-10-27, before the pull-up): no mic at power-on, no key-up (PTC11 not armed); mic plugged in, armed, PTT keys and releases. The mic's digit and P keys change neither PTA9 nor PTC11 at a 10 ms scan; how they reach the radio is open (measured) |
| PTB5 / PTB8 (37 / 40) | Rotary encoder A / B, GPIO B interrupt. PTB5 changes once per click and is the line counted; PTB8 gives the direction. On a D64 the knob rests with PTB8 low and PTB5 at either level (issue #1944). The key scan watches it for a lost interrupt and serves the bank itself if one is lost (`platform/hrc7000/gpio_watch.c`, [gotchas](gotchas/16-input.md) 16.4; state in the debug link view, [debuglink.md](debuglink.md) 3.7) |
| PTB12 (44) | Power key sense, low = pressed. No pad pull is set for it |
| PTB13 (45) | Power latch, high = stay on: set by the BL2 once the power key is down or the start is a restart, cleared to switch off (Power switch, below) |
| PTA16 (16) | LCD backlight: PWM1 output (IO_DIPLEX0 bit 18 clear) (datasheet) |
| PTA17 (17) | Unused, set high at init |
| PTB0, PTB1 (32, 33) | Status LEDs, high = on: PTB0 green, PTB1 red (measured) |
| PTB14, PTB15 (46, 47) | Audio path selects: audio on = PTB14 high, PTB15 low; off = PTB14 low, PTB15 high |
| PTA15, PTA24 (15, 24) | Speaker enables, low = on: PTA24 the body speaker, PTA15 the hand mic speaker (RJ-45 pin 8). Both high when audio is off. IO_DIPLEX1 bits 11 and 12 set (GPIO) for PTA24; PTA15 is also PWM0's pad, so `io_init` sets IO_DIPLEX0 bit 17 to keep it a GPIO whatever the loader left. **PTA24 low is needed for either speaker**: PTA15 low alone, with PTA24 high, is silent, so the body speaker's enable gates both. The bring-up (#57) recorded PTA15 low darkening the backlight; re-measured 2026-12-10 on the owner's radio it does not, at any brightness (measured, 3.3a) |
| PTC18 (82) | Speaker source: high next to every main-chip AF on and side tone (analog squelch open, tone burst), low for the modem's audio (DMR call start, beeps, call end). Taken to select the main chip's AF (high) or the modem's line out (low) for the amplifier. RadioFoundry drives it low in DMR, high otherwise |
| PTA19 (19) | FM broadcast audio enable |
| ADC 2 | Board ID: display bus mode |
| ADC 6 | RSSI (squelch and channel busy) |
| ADC 0, ADC 7 | Neither is shown to be the supply, and no supply-voltage read is known. ADC 7 is a hysteresis input that drives an output of the LO chip (register 0x33, 4.3): below 465 the output goes high, above 527 low, in between it stays. The pin is 2 on a BK4819 LO, 4 on the FD6818 and AT1141. What ADC 7 measures and what the output drives are unknown (unverified). At a 13.5 V supply: ADC 0 reads 0, ADC 2 about 0, ADC 6 594 (no signal), ADC 7 742 (measured). ADC 7 follows the transmitter's load, not a slow temperature curve: keyed into a dummy load at the lowest power it fell from 726 to 559 in 1 s, below 465 in 3 s and to 425 by 10 s, and was back at 670 about 1 s after the transmission ended (measured). RadioFoundry reads it at every status poll, transmitting too (`radio_db25d.c`, `db25d_lo_aux`) |

**Power switch.** The supply stays connected, so a start isn't always the power key. The BL2 (`boot/db25d`) decides,
after it has driven the transmitter off. It reads the key first, so a press starts the radio whatever the kept memory
holds:

| The BL2 finds | It does |
|---|---|
| PTB12 low for 2000 reads in a row (`KEY_SETTLE`, a short press): the key is down | Drives PTB13 high, without reading the restart cause's words. The pin is never driven low on the way |
| PTB12 high at one of those reads, and a restart: the start-up's `magic` still in the restart cause's words at 0x18007EF0, or their `soft` marked ([crash-log.md](crash-log.md) 1.3). RadioFoundry has run since the supply came up, or software asked for this reset (a reboot, a stub's reset after an install) | Drives PTB13 high at once |
| PTB12 high, no restart: the supply was connected with the key up | Drives PTB13 low and waits for the key as in the first row, feeding the watchdog the loader may have left running. A shorter run of lows starts the count again |

Only then does it offer the stub handshake and start the application (7). `io_init` and `db25d_power.init()` drive
PTB13 high again, the level it already has. A radio on a switched supply (a vehicle's ignition) therefore no longer
starts with the supply, as it doesn't with the stock firmware. There is no setting for it.

Switching off (the key held 2 s, or Auto power off): `db25d_power.latch(false)` doesn't return. It holds the
scheduler, clears the restart cause's words, turns the transmitter off, mutes both speakers, turns the LEDs off and
drives PTB13 low. The words are cleared because a supply dip can start the SoC again with the key up before the memory
has lost them (a vehicle's starter, issue #2512), and the BL2 would take that start for a restart. Then it waits,
feeding the watchdog ([crash-log.md](crash-log.md) 1.1), for the key to be let go and pressed again (low on 5 polls
10 ms apart), and restarts the radio with the key still down, so the BL2 holds the latch as at any press. The reset is
marked as software's (`power_key`), which holds the latch even if the key is let go before the BL2 reads it. The
start that follows reports the cause `power`, since the words were cleared. The function never returns, so no path
carries on with the words cleared: if the restart itself doesn't happen, the mark is taken back and the radio stays
off.

The words are the crash log's, but the BL2 goes by them in every build. With `CONFIG_CRASH_LOG` off,
`db25d_power.init()` stamps `magic` at each start and the standby marks `soft` itself, so a reboot, a watchdog
restart and the standby's press come back as they do with the crash log.

`boards/db25d/tests/bootDb25dTest.c` tests the BL2's part on the host, `db25dPowerTest.c` the standby and the words,
with the crash log and without. Reported by an owner: a BL2 that drove PTB13
high first thing started the radio the moment the supply was connected, so the SoC runs with the key up. Checked on a
radio (2027-01-01, and again on 2027-01-02 with the BL2 reading the key before the words):

- Switched off, then the supply disconnected and connected again with the key up: the radio stays off until the key
  is pressed. That start reports `power`.
- An install's restart and the debug link's reboot come back without a press. The reboot reports `software`,
  `debuglink` and `warm` 1, so the IAP loader left the restart cause's words alone.
- Switched off, then the supply taken away and returned in under a second with the key up (2027-01-02, the BL2
  still reading the words first): the radio stays off.
- A watchdog reset (the debug link's `watchdog test irq-off`, 2027-01-02) comes back without a press and reports
  `warm`.
- The supply taken away with the radio on, for under a second and for 5 s (2027-01-02): the radio stays off until the
  key is pressed, and that start reports `power`. The memory had lost the words by then.
- A build without the crash log (2027-01-02): an install's restart, the debug link's reboot and the watchdog reset
  come back without a press, a press starts the radio after switching off, and it stays off when the supply is
  connected with the key up.
- Auto power off (30 min, 2027-01-02): the radio switches itself off and stays off, without "Couldn't switch off". A
  press starts it, and that start reports `power`.
- With `KEY_SETTLE` at 20000 a press had to last about a second; at 2000 a short press starts the radio, and the
  radio still stays off when the supply is connected with the key up, tried several times (2027-01-02). The time a
  read takes isn't measured.

Unverified on the radio:

- Whether PTB13 low takes the SoC's supply away. If it does, the wait after switching off ends with the supply and the
  next press is a start with the key down.
- That every build of the IAP loader leaves the restart cause's words alone, as the one on that radio does. If a
  loader clears them, every restart with the key up waits for the power key: a
  reboot, an install's restart, the watchdog.
- A supply dip too short for the memory to lose the words (a vehicle's starter may be one). A radio that was on
  then starts again on its own, as the BL2 takes it for a restart.

**Speaker volume.** The BK4819 init (table in 4.3) writes register 0x48 as 0xB3BF and then 0xB3B3 near the end, so the AF
DAC gain nibble ends at 3. Neither ADC 0 nor ADC 7 is a volume knob, and the VOL/SQL key may be a squelch key rather than
volume (unverified). RadioFoundry gives the radio a volume of its own: 16 steps (`RADIO_VOLUME_MAX`) on the AF DAC gain nibble (bits 3:0, the public BK4819 meaning), with the other fields of 0x48 left at 0xB3B3's upper bits. Step 0 is mute (register 0x47 to its mute word, and the chip's output off); steps 1..16 give nibble 0..15, the table being `nibble = (step - 1) * DB25D_VOL_GAIN_TOP / 15` in `radio_db25d.c` (`DB25D_VOL_GAIN_TOP` is 15; lower it if the top steps distort). Nibble 3 is step 4; the default step 8 gives nibble 7. The dB per nibble step, and whether the top steps distort the speaker, are not measured (unverified). The debug link can set a step (`radio-features.md` 4.2). In DMR the chip's
output is the modem's input (4.5): it gets the digital gain word 0xB174 (nibble 4) and the volume step comes back when the radio
returns to FM. DMR voice and beeps leave the modem's codec line out instead (4.5), so the same step also sets the HR_C7000 line out
gain (GCR_DACL, `hrc7000_volume_db`): 0 dB at the default step 8, 3 dB less a step below it (step 1 is -21 dB) and up to
`DB25D_PCM_VOL_TOP_DB` (12 dB) at step 16; step 0 keeps the amplifier off. The radio sets `volume_pcm`, so beeps play at
`beep_level` and the volume scales them on the way out. The board also gives the radio core the line out gain as its curve
(`volume_db10`), so above step 7 each beep is played softer by the gain added over step 7's (`radio-features.md` 4):
at step 16 the beep is 15 dB below `beep_level`. The speaker volume itself never changes for a beep. The curve is the
register's nominal dB, not measured at the speaker (unverified): if the line out gains less than that, beeps at the top
steps sound softer than at step 7, never louder.

Switching the amplifier on (PTA24 low) pops, whatever the order of the other speaker pins (measured). So the board
gives the radio core an amplifier hang (`hal_audio_t.speaker_warm`, `speaker_hang_s` 5 s, `radio-features.md` 4):
after a key, PTT, reception or beep, PTA24 stays low with the source muted (PTB15 high) for 5 s, and the beeps and
calls in that time play without the enable's pop. Only the first sound after a quiet spell still pops. On the radio
the debug link's `beep.warm` went to 1 on a key and on a beep and back to 0 after 5 s, and the warm beeps carried no
pop at the amplifier's turn-on (measured; `test_speaker_beeps`, a microphone at the speaker).

### 3.3a Hand microphone speaker

The speaker in a speaker microphone is on RJ-45 pin 8, enabled by PTA15 low. Settings > Sound > Hand mic speaker
turns it on beside the body speaker (`hal_radio_t.speaker_select`, [radio-features.md](radio-features.md) 4.2a); off
is the default and the behavior of every build before it. The board switches PTA15 in `speaker_pins()` next to
PTA24, so it follows the amplifier hang and pops no more often than the body speaker does.

Measured on the owner's radio 2026-12-10, FM squelch opened with the monitor key, a speaker microphone in the front
RJ-45 and the programming cable in the side jack:

| PTA24 | PTA15 | Heard |
|---|---|---|
| low | high | the body speaker only |
| low | low | both, the hand mic speaker loud |
| high | low | nothing |
| high | high | nothing |

So PTA15 adds the hand mic speaker and never moves the audio: with both low both play, and there is no pin known to
mute the body speaker, so "hand mic only" is not offered.

**The backlight.** The bring-up left this speaker off because PTA15 low was recorded as darkening the LCD backlight
(#57). It does not on the owner's radio: with the backlight held on as a static GPIO at full (IO_DIPLEX0 bit 18 set,
PTA16 high) PTA15 low changed nothing, and with PWM1 driving PTA16 the duty made no difference to the brightness
either, from 10 % to 90 %. The pad's mux was already a GPIO (IO_DIPLEX0 read 0x800FF1E0, bit 17 set), so the GPIO
writes always reached the pin (measured). Whether another radio of this model behaves differently is not known.

The front keys are power (PTB12), P1, P2, P3, VOL/SQL, TONE/T.SEL, B/E and the encoder push; there's no separate
Menu/OK key (measured). Their matrix positions, found by pressing each key on the radio, with the key code the vendor firmware uses
for the same position:

| Drive \ sense | PTB9 | PTB10 | PTB11 |
|---|---|---|---|
| PTB18 | - (9) | - (10) | - (11) |
| PTB20 | - (15) | - (16) | - (17) |
| PTB21 | - (27) | P1 (24) | P2 (25) |
| PTB22 | P3 (26) | VOL/SQL (28) | TONE/T.SEL (29) |
| PTB23 | B/E (6) | Encoder push (5) | - (17) |
| Direct (every drive line high) | - (25) | - (24) | none |

Row PTB18 appears twice in the key scan, so key codes 12-14 can't occur.
The hand mic's keys don't use the matrix (3.4).

### 3.4 Hand microphone

The 16-key hand mic has its own MCU. Its PTT is a plain contact on PTC11 (3.3). Its keys are serial: while a key
is held the mic sends three ASCII bytes, "K" and the key number as two digits, on PTA9 at 115200 baud 8N1, every few
milliseconds (a frame takes about 300 us). Nothing is sent when the key is let go. PTA9 is also the PC link's RXD, so
the host UART receives the frames. With the programming cable in the side jack, the hand mic's microphone and its
speaker still work (DMR, owner's radio, 2026-12-11).

| Key | 0-9 | * (DWN) | # (UP) | P4 | P5 | P6 | P7 |
|---|---|---|---|---|---|---|---|
| Number | 00-09 | 10 | 11 | 12 | 13 | 14 | 18 |

Numbers 15-17 weren't seen (measured).

**What each key does** (`boards/db25d/board.c`). The digits are the keypad's, so a mic gives this radio the number
keys its front panel lacks; each sends its own DTMF digit while PTT is held on FM (`keymap_entry_t.dtmf` 0,
[radio-features.md](radio-features.md) 3.7).

| Key | Tap | Hold |
|---|---|---|
| 0-9 | the digit (`ACT_DIGIT_0`..`9`) | the same |
| `*` | Down (`ACT_NAV_DOWN`) | Quick (`ACT_QUICK` held) |
| `#` | Up (`ACT_NAV_UP`) | the talk target picker on a DMR channel, Context on any other (`ACT_CONTEXT` held) |
| P4, P5 | OK (`ACT_SELECT`), Back (`ACT_BACK`) | the same |
| P6, P7 | Quick, Context | the same |

The radio has no arrow keys, so `*` and `#` step a list on a tap. Held, they are Quick and Context, what `*` and `#`
mean on every keypad. The UI's general rule makes a held QUICK the key lock and a held CONTEXT the talk target picker
only; this radio is a mobile with no key lock (`board.no_key_lock`, [ui.md](ui.md)), so the UI takes a held `*` as
the Quick menu and a held `#` as the talk target picker on a DMR channel and Context on any other. With P4 and P5 as
OK and Back and P6 and P7 as Quick and Context on a press, the whole UI can be worked one-handed from the microphone:
digits, Up, Down, OK, Back, Quick, Context and the talk target without reaching for the front panel. Neither key
repeats: a repeating key sends its *long* action again on every repeat tick (`core/input/input_engine.c`), which would
reopen Quick or the picker over and over, so a long list is stepped with taps or the front knob. Settings > Key lock
is dimmed, and OK on it says "Not on this radio".

All four programmable keys are reassignable in Settings > Keys and the codeplug
(`board_t.side_keys`, `core/input/keyassign.h`): P4, P5, P6 and P7, beside the body's P3 and TONE. P6 and P7 keep
Quick and Context as their defaults; the body's P1 and P2 give the menus those whatever the mic keys are set to.

## 4. RF chain

### 4.1 Architecture (PRO)

Superheterodyne with a **51.550 MHz IF** (manual section 18.2). One BK4819 is the receiver and transmitter
("main"), the other is the local oscillator ("LO"):

| State | Main BK4819 | LO BK4819 |
|---|---|---|
| RX on f | Tuned to 51.550 MHz, RX state | Synthesizer at **f + 51.550 MHz** (high side): frequency in 0x38 / 0x39, state 0x30 = TX enable value so its output stage drives the mixer, level in 0x36 |
| TX on f | Tuned to f, TX state | Off (0x30 = 0, 0x37 = 0x1D00) |

Analog FM is modulated and demodulated by the main BK4819, not by the HR_C7000, which stays out of its FM modem mode
except for APRS tones and APRS receive (4.9, 4.10).

### 4.2 Chip identification

The firmware reads register 0 of each chip at boot and writes the letters into its version string:

| Register 0 | Main transceiver (letter) | LO (letter) |
|---|---|---|
| 0x6818 (FD6818) | '6' | '6' |
| 0x7813 (seen only as the LO, 4.8) | '4' | '4' |
| 0x1846 | 'A' | - |
| 0x1100 (AT1141 PLL) | - | 'T' |
| 0x4819 (BK4819) | 'B' | 'B' |
| other | soft reset and read again | same |

RadioFoundry finds the pair in the shared superhet layer (`drivers/rf/superhet/superhet_chips.c`). A 0x7813 main
transceiver gets the FD6818's main set; no DB25-D with one has been seen, so that path is untested. 0x1846 is not
driven. A radio with a pair not driven here neither receives nor transmits. Such a radio refuses every key-up with the
TX deny tone and, with `CONFIG_DMR` (the default), still plays its beeps through the modem: the DMR glue is attached
before the chip check.

The debug link's CHIP_REG ([debuglink.md 3.24](debuglink.md#324-chip_reg)) reaches the main transceiver as chip 0 and
the LO as chip 1, page 0, registers 0x00-0x7F: `rfoundry_debug.py reg 0 0x0C` reads the main chip's squelch and
sub-audio status.

### 4.3 BK4819 registers (address: value, in order)

The register meanings are the BK4819's public ones; the values are what the vendor firmware writes.

| Register | Meaning |
|---|---|
| 0x00 | bit 15 soft reset |
| 0x30 | Enables. **Main chip** (bit 9 set in every state): 0x0200 idle, 0xBFF1 RX, 0xC3FE TX (VCO calibration, PLL / VCO, PA gain, mic ADC, TX DSP), 0xC3FA TX with the mic ADC (bit 2) off for a tone, 0x0302 during init. **LO chip** (bit 9 never set): 0x0000 idle, 0xC1FE its carrier-only transmitter stage |
| 0x33 | GPIO outputs: bits 14:8 disable an output, bits 6:0 its level. Pin p is bits 14 - p and 6 - p; written only when the value changes. The band flags, high for VHF (as GPIO3 on the older batches, 4.8): **LO chip pin 1 is the RX band** (bits 13 and 5), set before every LO tune; **main chip pin 2 is the TX band** (bits 12 and 4), set at every receive set-up and TX prepare. With the LO flag low, VHF receive is about 45 dB deaf: builds that never drove it read -124 dBm on 2 m with UHF working (issue #299). On the bench a VHF carrier read -119 dBm without the LO flag and -75 dBm with it, and the VHF noise floor rose from -124 to -105 dBm (UHF, unchanged, -53 dBm from the same source). The main flag alone changed nothing on receive. RadioFoundry: `db25d_lo_tune`, `db25d_main_band` |
| 0x36 | PA bias and gain. Both chips: 0xBF (level 15 of 15), written once at detection / init and never changed, in TX too: the main chip drives the PA at 0xBF |
| 0x37 | Power-up of the LDOs, bandgap and crystal (0x1D0F normal, 0x1D00 off) |
| 0x38 / 0x39 | Frequency, 10 Hz units, low / high 16 bits |
| 0x43 | Receive filter bandwidth: 0x3028 and 0x4048 (wide / narrow) (unverified). The channel set writes 0x30 = 0x0200, 0x52 = 0x028F, then 0x43 and 0x4F together: 0x3028 with 0x3332, or 0x4048 with 0x3D3C |
| 0x47 | AF output select. The vendor word is 0x6042 \| select << 8 \| (1 on a digital channel): 0x6042 muted, 0x6142 FM audio on, 0x6342 side tone, 0x6143 AF on in digital. RadioFoundry's FM uses 0x6140 (bit 1 clear, heard working) |
| 0x65 / 0x67 | Noise / RSSI indicators (as the FD6818, [hardware-dm32.md](hardware-dm32.md) 8.4) |

**Main chip init:** 00:8000, 00:0000, 33:0003, 34:0000, 35:0000, 37:1D0F, 47:6042, 13:03BE, 12:037B, 11:027B,
10:007A, 14:0019, 49:2A38, 7B:8420, 7D:E950, 48:B3BF, 1F:5454, 3E:A037, 3F:07EE, 2A:4F18, 28:6B00, 53:C074, 40:352A,
29:AB24, 4B:7126, 4E:6F15, 4F:3332, 27:A430, 48:B3B3, 37:1D9F, 30:0302, 47:6042, 30:0200, 33:0000, 30:0200, 47:6042,
30:0200, 37:1D0F, 7D:E34A.

**LO chip init:** the same up to 37:1D9F, except 4F:2F2E; then 30:0302, 47:6042, 30:0000, 33:0000, 30:0000, 47:6042,
30:0000, 37:1D0F, 51:0000, 40:0000, 73 |= 0x0010 (read, bit 4 set, written back: AFC off), 47:6943,
7E:3006, 43:4048, 47:6042, then **36:00BF**: an output level of 15 on a 0-15 scale, written as level x 63 / 15 with
bit 7 set.

**LO tune to f_LO:** 30:0000, 38 / 39 = f_LO / 10 Hz, 37:1D0F, 30:0000, 30:C1FE.

**LO off** (in TX, and while idle): 30:0000 only. 0x37, 0x36 and the frequency stay.

**Analog mode set, main chip** (on entering an analog channel): 2A:4F18, 73 bit 4 cleared (AFC on; a digital channel sets it), 47 select 0
(6042), 7E:302E, 2B:C000, 50:3B18. The mode set doesn't restore 0x27, 0x40, 0x43, 0x48 or 0x51 after a digital channel; the channel set
rewrites 0x43 / 0x4F, the TX and sub-audio set 0x40 / 0x51, and 0x27 = 0x0430 and 0x48 = 0xB174 stay. RadioFoundry puts back the values it had.

**Digital mode set, main chip** (on entering a digital channel, 4.5): 2A:4711, 51:0000, 73 bit 4 set (AFC off), 52:028F, 47:6943,
7E:3006, 43:4444, 40:0000, 27:0430, 2B:8707, 48:B174, 47:6143.

### 4.4 FM transmit

The main chip transmits on f itself (4.1). The RF record carries the PA drive, the modulation pair
and the two TX delays per frequency (6.4); only the PA drive and the delays act on the BK4819 path. The modulation
pair and the TX center go to the C7000 modem's DMR registers, and the modem is never in FM mode
(4.1), so analog deviation on this board comes from the chip's own registers: 0x40 (written before each transmission,
0x34D0 or 0x34A8 with a sub-audio tone), microphone gain 0x7D = 0xE34A, the same for 12.5 and 25 kHz (unverified).

TX on f (the order the radio's firmware uses; RadioFoundry differs where noted):

| Step | Action |
|---|---|
| 0 | Still receiving: main chip 0x40 = 0x34D0 and 0x51 = 0x1050 with no sub-audio; with CTCSS 0x40 = 0x34A8, 0x51 = 0x9045 and 0x07 = Hz x 20.64888 truncated (100.0 Hz = 2064); with DCS 0x40 = 0x34A8, 0x07 = 0x0AD7, 0x51 and the code (4.7) |
| 1 | RadioFoundry only: main chip AF muted, then the "audio off" pins: PTB14 low, PTB15 high, PTA24 high (3.3). The first RadioFoundry build raised PTB14 here and the speaker popped at key-up (measured); whether this order removes the pop and still passes the microphone is not yet checked |
| 2 | RX front end (PTC19), UHF RX (PTA25) and VHF RX (PTB4) off |
| 3 | 50 us |
| 4 | Main chip: 38 / 39 = f / 10 Hz (truncated), 37:1D0F, 30:0200, 30:C3FE (RadioFoundry writes the idle word before the frequency, not after). Then the LO chip 30:0000 only. 0x36 stays 0xBF |
| 5 | The page's TX-on delay for f (1 us UHF, 1000 us VHF on the first unit). There is no other wait. RadioFoundry adds 3 ms (`TX_SETTLE_MS`) for the VCO calibration: no measurement says it can go, and a PA that comes up before the PLL has settled puts a carrier off frequency |
| 6 | DAC B powered up at 0 (powered only for a transmission), PA select of the band (UHF PTA26 high, PTB3 low; VHF PTB3 high, PTA26 low), PTA23 low, 200 us, the band's single TX supply (UHF PTA27 high, PTB2 low; VHF PTB2 high, PTA27 low). DMR bursts: PTA23 low 200 us before the first drive, the PA select 30 us before it, the TX supply with it (4.5) |
| 7 | DAC B ramps from 0 to the drive in 180 steps of 4 us |

TX end: the main chip to its RX state on the TX frequency (47:6042, 50:3B18, 70:0, 37:1D0F, 30:0200, 30:BFF1), the page's
TX-off delay (1700 us UHF, 1600 us VHF), the ramp back down, DAC B 0, both TX supplies and both PA selects low, PTA23
high, 300 us. Then the receive set-up (4.1): the main chip back to the IF, the LO re-enabled (37:1D0F, 30:0000,
30:C1FE, its frequency not rewritten), 300 us, the RX path of the band, 200 us. RadioFoundry then powers DAC B down. 0x36 and 0x40 stay as they
are (0x40 only matters in TX, unverified).

The ramp is a 180-entry table in the radio's firmware; RadioFoundry uses a smoothstep over the same 180
steps. `DB25D_TX_DRIVE_PCT` defaults to 100 (the page's value, the PA measured working); the high and low power levels are table
0x045 and 0x056.

Five power levels: 2 ("L") is table 0x056 and 4 ("H") table 0x045. Levels 0 and 1 are parts of the low table's
drive, level 3 is halfway between the tables. The parts come from an FM drive sweep on the SDR bench (dummy load, dB
relative to "L"):

| Band | Level 0 | Level 1 | Level 0, dB | Level 1, dB | PA turn-on |
|---|---|---|---|---|---|
| VHF: 136.5, 140.5, 155.5, 165.5, 173.5 MHz | 88 % | 94 % | -2.6 to -8.2 | -1.2 to -3.4 | under 60 % at 136.5 MHz, 72-80 % from 155.5 MHz up |
| UHF: 400.5, 420.5, 440.5, 460.5 MHz | 85 % | 92 % | -3.7 to -6.2 | -1.6 to -2.7 | under 60 % |

The parts are fixed, so the margin over turn-on (8-16 % of the drive on VHF) holds for this radio only.

The earlier parts, 75 % and 87 %, gave no output at 173.5 MHz and 19 dB under "L" at 155.5 MHz. Two points don't
follow the table on the bench radio. Near 145.5 MHz "L" itself reads up to 20 dB under its neighbors, and no part
under 100 % keys there. At 479.5 MHz the PA's output drops 4 dB between drive 950 and 1000, so "L" (1019) reads 1.6 dB
under level 1. Watts are not measured ([power-calibration.md](../testing/power-calibration.md)).

**FM TX tone** (`tx_tone` / `tx_tone_key`: the 1750 Hz burst, roger beep, CW ID, a test tone). Single tone, in TX
with the main chip at 0xC3FE:

| Step | Registers |
|---|---|
| Tone on | 47:6342 (AF select 3, the side tone), 70:B000 (tone 1 on, gain 0x30 in bits 14:8), 50:BB18, 37:1D0F, 30:0200, 30:C3FA (microphone ADC off), 71 = Hz x 10.3244 truncated (1750 Hz = 18067), 50:3B18 |
| Key up (silent carrier) | 70:0; the chip stays at 0xC3FA, so the microphone is still out (RadioFoundry's choice, unverified) |
| Key down | 70 as for tone on (RadioFoundry's choice, unverified) |
| Tone off | 47:6042, 50:3B18, 70:0, 37:1D0F, 30:0200, 30:C3FE, 40:34A8 |
| End of the transmission | The same without 30:C3FE: it ends in 30:BFF1 (TX end above), so a tone never survives a transmission |

0x50 bit 15 is not left set after the sequence; whether that bit mutes the tone as well as the microphone is
unverified, so RadioFoundry doesn't keep it.

**DTMF** (`tx_dtmf`, `radio-features.md` 3.7; `bk4819_dtmf_start`). One digit: as tone on, with 70:9090
(tone 1 and tone 2 on, gain 0x10 each), 71 = the low tone's word and 72 = the high tone's (Hz x
10.32444 rounded, 1633 Hz = 16860) and 40:348A, at 0xC3FA. RadioFoundry retunes 71 / 72 for the next digit without
leaving 0xC3FA; tone off is the single tone's (40 back to 34A8). On air (SDR bench): about 1.6 kHz peak deviation at
12.5 kHz and 3.3 kHz at 25 kHz; the tones go through the microphone's pre-emphasis, so the high tone reads 3.6 to 7.0 dB
over the low one on the carrier and +0.7 to +2.3 dB after a receiver's de-emphasis (`radio-features.md` 3.7).

The level is `DB25D_TX_TONE_GAIN` (radio_db25d.c, default 0x30). Measure the deviation of the 1750 Hz
burst on the SDR bench (`rfoundry_debug.py burst on`, FM channel) and scale the gain; the target is about 60 % of the nominal
deviation (1.5 kHz on 12.5 kHz). The first on-air run of the earlier sequence (0xC1FE, 0x50 bit 15 set) gave no modulation;
the corrections above are not yet measured on air.

### 4.5 DMR: the main chip and the modem

RadioFoundry's DMR (`CONFIG_DMR=y`, on by default; `boards/db25d/dmr_db25d.c`) receives and transmits (`DB25D_DMR_TX`, on by default, below). The HR_C7000 runs the DMR layer 2 as on
the DM-32UV ([modem-hrc7000.md](modem-hrc7000.md)). This section is the main chip's digital set-up and what RadioFoundry does.

**Channel type.** Byte 6 of the channel record: 2 is digital (the BK4819 digital set below, no bandwidth, sub-audio or squelch,
the modem's WORK_MODE bit 7 cleared, the DMR microphone gain from the settings), 1 is analog (bandwidth, sub-audio, squelch)
(names unverified).

**Sequence for a digital channel** (the receive set-up of 6.4, in order):

| Step | Action |
|---|---|
| 1 | DAC B 0, both TX supplies low, RX path pins (3.2) |
| 2 | Modem SIG_CENTER and RF_MOD_BIAS_CTRL from the page (4.6), DAC A = RX tune, DAC C = 1780 |
| 3 | Main chip: 30:0200, 52:028F, then **the digital mode set** (only when the previous channel was analog): 2A:4711, 51:0000, 73 bit 4 set (AFC off), 52:028F, 47:6943, 7E:3006, 43:4444, 40:0000, 27:0430, 2B:8707, 48:B174, 47:6143 |
| 4 | Main chip RX tune as for FM: 38 / 39 = 51.55 MHz, 37:1D0F, 30:0200, 30:BFF1 |
| 5 | LO band flag, LO tune to f + 51.55 MHz (4.3), RX path of the band, the main chip's band flag (0x33, 4.3) |

Nothing on the LO chip changes for digital. No switch pin moves for receive; the only audio pins are the speaker ones below.

**Modem.** The DMR initialization runs once, at start-up, in every mode. The vendor firmware's values and RadioFoundry's:

| Register | Vendor firmware | RadioFoundry |
|---|---|---|
| RF_MODE (0x104) | Built by read-modify-write from the reset value 0x10E0: b7 cleared, b25 and b24 set (AF receive with averaging), **AF gain 0x4C** (4.75) in b23:16, TX mode 3, RX mode 0, b15 = a flag the RF record build sets (the LO is high side; the start-up builds a record before this, so b15 = 1), b11 set (dual receive; cleared only for a channel value of 2 or 3, unverified), b31 / b29 only in a test mode. Result **0x034C9860** | Same word (`DB25D_DMR_RF_MODE`). The shared start-up value 0x03269860 ([modem-hrc7000.md](modem-hrc7000.md) 2) differs only in the gain (0x26) |
| RF_CONTROL (0x110) | Reset 0x00040A0A ORed with 0x1512: 0x00041F1A | Same |
| DAC_CONTROL (0x070) | Reset ORed with b31, b5 cleared: 0x80000016 | 0x8000001B (b2 and the reserved b3 / b0 differ) |
| ADC_CONTROL, 0x168, RF_RECV_DELAY, RX / TX_IF_FREQ, THRESHOLD, sync words, CRC masks, LAYER2_SLOT_PRE, interrupt mask | As modem-hrc7000.md 4 (0x41C3 ORed, 0x14, 0x36B0, 0xBB800, 0x0978786F, ...) | Same |
| Sync enables (b31 of the sync words) | MS and BS; TDMA 1 / 2 only for the direct-mode channel value | All four |
| DEV_LIMITER | Never written | Its reset value |

No other AF level, DC offset or deviation register is written for receive.

**The modem's input.** The main chip's AF output (0x47 select 1, AF DAC gain 0x48) goes to the modem's AF ADC (the only AF
left on in digital; nothing mutes 0x47 on a digital channel, unverified). AF level: 0x48 = 0xB174 (nibble 4, RX gain field
0x17), the AF filters 0x2B = 0x8707.

**Speaker.** Decoded voice leaves the modem's codec line out. The call start drives PTC18 low and runs the audio-on pins (PTB14
high, PTB15 low, speaker enables, 3.3); the call end runs audio off. The CPU-fed speaker buffer is not used; beeps go through the prompt path (AUDIO_CONTROL b7). PTC18 is high for the main chip's audio (3.3).

RadioFoundry (`bk4819_dmr_rx_enter`, `db25d_dmr_enter`, tests/host/bk4819Test.c):

| Item | RadioFoundry |
|---|---|
| Main chip | The digital set (4.3), in its order, on entering DMR, with the bandwidth word below. Leaving: the analog set, then 0x27 and 0x48 as they were |
| Bandwidth | 0x43 = 0x4440: the digital set's 0x4444 without bit 2, the 6 dB gain right after the FM demodulator. With that gain the 4FSK's outer symbols clipped once the carrier was about 1 kHz off, and the modem lost sync: the radio received from -800 to +1000 Hz off frequency. Without the gain, from -2500 to +2500 Hz (the bench's limit), with the same sensitivity |
| AF gain | `DB25D_DMR_AF_GAIN` (default 8; 4 in the digital set) over the 0xB174 word, whatever the volume step: it makes up the 6 dB after the demodulator's limit. A volume of 0 entering DMR left the modem with no input before this |
| AF output | 0x47 = 0x6143 for as long as the radio is in DMR |
| RF_MODE | `DB25D_DMR_RF_MODE` (default 0x034C9860), written after the DMR entry |
| PTC18 | Low in DMR, high in FM; `DB25D_DMR_SPK_SWITCH=1` keeps it high |
| Speaker in DMR | The PCM stream (`db25d_speaker_pcm`, from the modem's playback callback) turns the amplifier on and PTC18 low, as `audio()` does for an open squelch. The radio core never opens the squelch path for DMR voice, so before this every call played into a muted amplifier; beeps went silent the same way |
| Voice-access slot | `HRC7000_RX_NEXT_SLOT_XOR=0` (the driver's default since 2026-10-22; it was 1): the flag (modem-hrc7000.md 5.3) belongs on the slot LAYER2_STATUS b30 shows at this board's RX timeslot interrupt. With 1 the chip never wrote received voice to its voice RAM: every frame was the same stale bytes, decoded to silence (peak 6 of 32767) with every counter clean. With 0, bench speech decodes with peaks near 16,000 (measured, 2026-10-17) |

Radio results before the digital set (bench MS voice, the test frequency, CC 2): RF_MODE 0x03269860 gave no sync; 0x03261860 (b15 clear) gave
sync, the right color code and slot, but no usable burst; a larger AF gain held sync on noise. The PHASE_OUT range read exactly 32 times
the RF_MODE gain field (saturated), so on this board it doesn't measure the AF level (measured).

With the set and word above (2026-10-16, same bench call, 191 bursts): 180 voice bursts, 8 LC headers, 3 terminators, CC 2,
no CRC errors, the call decoded (source, the test talkgroup, group), and 540 of 540 AMBE frames with none lost or concealed (measured). With
the BK4819 digital set, b15 set is right; b15 clear (0x034C1860) syncs but deframes no usable burst.

The diagnostics page (CONFIG_DIAG) lists the modem counters after the TX line 11 and the storage lines 12-16 (from line 12 when
`CONFIG_NAND_STORAGE` is off): ticks, slot interrupts, bursts by type, CRC errors, and last the codec in the slot with the AF phase
range (HR_C7000 PHASE_OUT, 0x128).

**DMR transmit.** On by default (`DB25D_DMR_TX=1`); `DB25D_DMR_TX=0` builds receive only, and then `tx()` refuses in DMR
mode. Checked on the SDR bench 2026-10-16 (measured): a 3 s key-up on the test frequency, low power into a dummy load, decoded by the
bench modem as one call from the radio's ID to the test talkgroup (3 LC headers, 54 voice bursts, terminator, 162 AMBE frames with 12 FEC
bits corrected); the diagnostics line showed 57 bursts keyed and ended, each ended by the RF RX interrupt, none late. Analog FM transmit is 4.4. How a burst is keyed:

| Item | Sequence |
|---|---|
| 4FSK path | **Single-point modulation on the reference oscillator.** The modem runs in two-point mode (RF_MODE b6:5 = 3) but only its MOD1 output is used: RF_MOD_BIAS_CTRL b15:8 (MOD2 amplitude) is 0, b7:0 (MOD1 amplitude) is the page's modulation byte for the TX frequency (6.4), and MOD1 drives the control pin of the TCXO both BK4819s run from (the DC level of 4.6). The HR_C7000 user guide describes this case (single-point modulation with an RF chip that has no modulation input). The deviation therefore scales with the carrier frequency, which is why the page holds the modulation byte per frequency point (datasheet) |
| RF_MODE | Built bit by bit at DMR set-up: bit 7 (TX symbol mapping inverted) **cleared**, bits 25 and 24 set (AF receive with averaging), AF gain field 0x4C, TX mode 3, RX mode 0, bit 15 (RX IQ inverted) set when the LO is on the high side (always here), bit 11 (dual receive) set except for two values of a setting. With the reset value 0x10E0 that gives 0x034C9860. The shared start-up value 0x03269860 ([modem-hrc7000.md](modem-hrc7000.md) 2) differs only in the AF gain (0x26) |
| RF_CONTROL | The reset value (0x00040A0A) OR-ed with 0x1500 and 0x12: 0x00041F1A, the DM-32UV's value (RF TX interrupt 3.1 ms before the burst, RF RX interrupt 2.6 ms before the next slot). With one value of a setting byte, 0x00041A1A instead (datasheet) |
| Main chip, digital channel | The channel set (0x30 = 0x0200, 0x52 = 0x028F) calls the mode routine with "digital" when the channel's type is 2: 0x2A = 0x4711, 0x51 = 0, 0x73 bit 4 set (AFC off), 0x52 = 0x028F, 0x47 = 0x6943, 0x7E = 0x3006, 0x43 = 0x4444, **0x40 = 0x0000 (TX deviation off)**, 0x27 = 0x0430, 0x2B = 0x8707, 0x48 = 0xB174, 0x47 = 0x6143 (AF on, bit 0 = digital). Only on a change of mode. The receive table above is the same set |
| Main chip in TX | 0x30 = 0xC3FE (microphone ADC on), 0x36 = 0xBF as always. With 0x40 = 0 the microphone doesn't reach the carrier: the BK4819 sends a plain carrier that the TCXO modulates |
| Per-burst switch | **Every burst runs the whole analog TX sequence.** The RF TX and RF RX interrupt handlers only post to a task ("rfint", priority 15 of the RTOS) and record which one fired. On a digital channel the task runs TX on (3.2: RX paths off, 50 us, main chip to f, LO 0x30 = 0, the page's TX-on delay, PA select, 200 us, TX supply, DAC B ramp up) at the RF TX interrupt, and TX off (the page's TX-off delay, ramp down, supplies and PA selects off, PTA23 high, 300 us, main chip to the IF and the LO on again, 300 us, the RX path, 200 us) at the RF RX interrupt. So the radio receives between its bursts, on the RX frequency |
| Burst timing | TX on starts 3.1 ms before the slot; with the UHF page values (1 us TX-on delay) the PA is fully up about 1.1 ms later. TX off starts at the RF RX interrupt, 30.5 ms after the RF TX interrupt; with the page's 1700 us TX-off delay (UHF) the ramp down starts 32.2 ms after the RF TX interrupt and ends about 0.2 ms before the next slot. Waits of 50 us and more are timer waits that let other tasks run; shorter ones spin |
| Retune per burst | Main chip: 0x38 / 0x39 = f, 0x37 = 0x1D0F, 0x30 = 0x0200, 0x30 = 0xC3FE; back: 0x38 / 0x39 = 51.55 MHz, 0x37, 0x30 = 0x0200, 0x30 = 0xBFF1. LO: 0x30 = 0 at TX on; 0x37 = 0x1D0F, 0x30 = 0, 0x30 = 0xC1FE at TX off, its frequency not rewritten |
| PA keying | DAC B ramp (180 steps of 4 us) and the band's single TX supply pin inside the burst sequence, from the page's PA table for the power level. No PA timer: the timer the DM-32UV uses for its PA one-shot isn't used for that here |
| Modem bias | SIG_CENTER and RF_MOD_BIAS_CTRL as in 4.6 and 6.4, written at every receive set-up from the channel's RF record, which holds the modulation byte for the TX frequency |
| Mic and vocoder | The microphone reaches the modem's codec ADC with no pin to switch: PTB14 / PTB15 appear only in the audio on / off routines (3.3), never in a TX path. Mic gain (GCR_ADCL) on a digital channel comes from a setting (0 dB when unset); an analog channel sets +12 dB. WORK_MODE bit 7 cleared (DMR modulator) |
| Analog PTT routine | Not used for a digital channel: the RF follows the bursts only (unverified) |

RadioFoundry (`boards/db25d/dmr_db25d.c`, `radio_db25d.c` on the shared RF-burst task, [modem-hrc7000.md](modem-hrc7000.md) 3.1a; tests in `tests/host/bk4819Test.c` and `boards/db25d/tests/db25dCalTest.c`):

| Step | RadioFoundry |
|---|---|
| `tx()` in DMR mode | Checks band and page as FM does, keeps the TX plan (PA drive, TX-on and TX-off delays), writes RF_MOD_BIAS_CTRL with the modulation byte for the TX frequency, main chip 0x40 = 0 and 0x51 = 0 (`bk4819_dmr_tx_prepare`), powers DAC B at 0, clears RF_MODE bit 7 (`make DB25D_DMR_TX_INVERT=1` sets it, to try the other 4FSK polarity), sets the RF TX interrupt's lead (RF_CONTROL b13:8, `db25d_dmr_rf_tx_lead`: 1.5 ms with the UHF page, below) and arms. The RF stays receiving until the first burst |
| RF TX interrupt | The glue (the board's sequences in `hrc_dmr_board_t.burst`) records the time and wakes the RF task (priority above every other task), which runs the TX on sequence (`db25d_burst_on`). The page's TX-on delay counts from the interrupt, and a late interrupt is timed from the frame grid (modem-hrc7000.md 3.1a) |
| End of a burst | Woken by the modem's RF RX interrupt (enabled while armed) or by the engine's `rf_switch(false)` at the first slot tick 20 ms after the RF TX interrupt, whichever comes first. The task then waits for the burst's last symbol, lead + 0.85 ms + 27.5 ms after the RF TX interrupt (`hrc_rfburst_hold_us`), and runs the TX off sequence (`db25d_burst_off`) without the stock's 300, 300 and 200 us waits. A wake-up after that point ramps down at once and counts as late |
| Waits | Below 50 us a spin; from 50 us TIMER_BOARD (timer 5) while the task sleeps |
| `tx_off()`, `rx()`, leaving DMR | Disarm: TX off at once (no hold) if a burst is on, wait for the task, DAC B powered down, then the normal receive set-up |
| End of a DMR transmission (`hrc_dmr_board_t.tx_end`) | Disarm as above; on the same channel and trim the receiver stays as the last burst's TX off left it (modem-hrc7000.md 5.2a) |
| PA one-shot | The glue still arms it per burst; the board's hook does nothing |
| Diagnostics | The line after the codec line: `b<on>/<off> rx<RF RX interrupts> <R/T/A> L<late>/<last late us>`. R, T or A says what woke the last TX off. `rx` that stays at 0 while transmitting means the RF RX interrupt doesn't fire in TX, and the slot tick ends the bursts; L counts the ramp downs that started after that point. The line after it: `up w<largest wake> u<PA up, smallest>..<largest> g<largest grid error>/<bursts timed from the grid>`, in us after the RF TX interrupt, since the key-up |

Answered by the bench check above: 0x40 = 0 with the rest of the analog set gives a carrier the modem's 4FSK decodes,
the polarity with RF_MODE bit 7 clear is right, and the RF RX interrupt ends every TX burst. Deviation with the
page's modulation byte (2026-10-17, the test frequency, low power, SDR bench, instantaneous frequency inside the bursts): the
four symbol levels at -1970, -653, +676 and +1970 Hz around the carrier, so the outer deviation is 101 % of the
standard's 1944 Hz and the outer / inner ratio 2.97 (3.00 ideal); carrier 187 Hz high (0.4 ppm) (measured).

The receive and transmit checks are at the end of section 9.

**Burst timing for receiving between bursts (SFR).** The stock timing above keeps the receiver off from 3.95 ms
before our burst's first symbol to 1 ms or more into the next slot's burst: an SFR repeater lost 10-13 of the
inbound call's 72 voice frames. Measured on the SDR bench (a UHF test frequency, low power, into a dummy load), against
our first symbol:

| Point | Original firmware (lead 3.1 ms) | RadioFoundry (lead 1.5 ms) |
|---|---|---|
| RF TX interrupt, receiver off | -3.95 ms | -2.35 ms |
| First carrier (main chip in TX, PA supply off) | -3.0 ms | -2.0..-1.45 ms |
| PA fully up (1 dB below the plateau) | -1.5 ms | -0.58..-0.25 ms (117 bursts) |
| Ramp down starts | +28.25 ms | +27.5 ms (the last symbol) |
| Carrier gone | +30.0 ms | +28.55..28.95 ms (median +28.67) |
| Receiver back (from the sequence: the 0.72 ms ramp, the waits, the register writes) | about +29.6 ms | about +28.0 ms |

The inbound bursts lie from -32.5 to -2.5 ms and from +30.0 ms on (about 0.2 ms later in practice: our bursts sit
0.15-0.24 ms behind the inbound grid). The first symbol comes 0.85 ms after the lead. After the RF TX interrupt plus
the page's TX-on delay the PA is within 1 dB at 1.7-2.1 ms (the analog ramp varies from burst to burst; 0.94-1.6 ms
from the first carrier), so the lead is the shortest 100 us step that has the PA up 0.2 ms ahead of the first symbol:
`db25d_dmr_rf_tx_lead` = (2.3 ms + the page's TX-on delay - 0.85 ms), rounded up (1.5 ms UHF; 2.5 ms with the VHF
page's 1000 us, which gives the VHF figures in the table below). At 1.3 ms (a 2.1 ms model) one burst in 114 had the 1 dB point only 0.04 ms ahead. AMBE errors don't tell the two leads apart: on the SDR bench, 12 key-ups each gave 0 uncorrectable frames in 3024 at both 1.3 and 1.5 ms (0.002 and 0.0003 corrected bits a frame). The
ramp's 180 steps of 4 us take 0.72 ms plus the level's arithmetic, which is 32-bit (`core/radio/apc_ramp.h`): a 64-bit
divide per step made the ramp 0.3 ms longer, and the lead was 1.6 ms with it. The page's TX-on delay counts from the
RF TX interrupt, and a late interrupt (up to 0.12 ms, a few bursts per key-up) is timed from the frame grid
(modem-hrc7000.md 3.1a). The SFR counts below were measured with the 1.6 ms lead. The same timing serves every DMR transmission (simplex, split, hotspot,
SFR).

| Measurement (SDR bench, bench talker at low level, 4-superframe call) | Stock timing | RadioFoundry |
|---|---|---|
| SFR repeater, inbound frames lost per 72 | 10-13 (5 calls) | 0 (8 calls) |
| SFR repeater, inbound AMBE bits corrected per 72 (first / second / third frame of each burst) | 155-200 (97-117 / 24-40 / 34-58) | 170-194 (98-120 / 22-30 / 48-54) |
| The same call received without transmitting (TX inhibit, plain receive) | 29-37 | - |
| The 1.5 ms lead with a RadioFoundry radio as the talker (lowest power, 198 frames a call, 10 calls): frames lost / AMBE bits corrected | - | 18-33 / 341-472 |
| Our idle bursts: symbol error, sync errors, carrier vs the bench | 0.10, 0, +15..20 Hz | 0.05-0.12, 0, +13 Hz |
| Plain simplex call (`test_dmr_tx_off_air`): burst on-time, ramps up / down | 32.76-33.27 ms, 1.62 / 1.65 ms, carrier after the call | 29.67-30.12 ms, 1.31-1.54 / 1.02-1.15 ms (5 calls, 1.5 ms lead, the 32-bit ramp), none |
| The same on the VHF page (2 m, lowest power, 2.5 ms lead) | - | 29.58-30.09 ms, 0.77 / 0.73 ms (52 bursts), none |
| VHF page, the call's content (SDR decode of the same calls) | - | three voice LC headers, embedded LC in every superframe, voice A-F in order, terminator; AMBE FEC: 240 frames in two calls, 0 corrected (UHF: 396 frames, 0) |

The key-up ramp (1.31-1.54 ms; 1.56-1.62 ms before the ramp's 32-bit math) is at the edge of the 1.5 ms ramp regions of
the ETSI power mask (TS 102 361-1 clause 10.2.3.1.1, figure 10.3), and over it in some calls; it comes from the TX on
sequence, not the burst timing. `board.toml` `[hil.limits]` holds this radio to 1.75 ms in the bench's check until the
ramp stays under 1.5 ms. The VHF page's key-up ramp is about half as long (0.77 ms, table above), inside the mask. The SDR bench's DMR modem covers
UHF only: on 2 m it split each of these calls in two, lost the terminator and corrected 72-142 AMBE bits, while the
SDR's own decode of the same transmissions found every frame clean, so `test_dmr_tx_off_air`'s bench modem checks fail
there and its waveform checks are the ones to read.

**Key-up constants** (`radio/pa_keyup.h`, [pa-keyup.md](pa-keyup.md); `tools/bench/pa_cal.py` into a dummy load at
each band's center, every level):

| Band | dead_pm | knee_us | slope_us | window_us | settle_us | pa_us |
|---|---|---|---|---|---|---|
| VHF | 0 | 205 | 261 | 1250 | 300 | with the drive |
| UHF | 196 | 333 | 117 | 1250 | 0 | with the drive |

No level is boosted on either band: each comes up on its own drive, written 0.4 ms (the top level) to 0.85 ms (the
lowest) before the first symbol. Measured, every level: the −3 dB point 0.25 to 0.29 ms before the first symbol, no
overshoot, on the air (within 20 dB) 0.35 to 0.62 ms before it, so nothing before the slot's start.

**PA select per burst.** Selected, the PA passes the carrier before any drive: 15 dB under the lowest UHF level, 31
dB under the top one, whether the TX supply is on or not. With the select at the TX on sequence's end, 0.4-0.6 ms
ahead of the drive, every level rose in two steps (a flat step at that level, then the drive's rise) and the lowest
level was on the air at -15 dB from 0.15 ms before the slot's start. So a DMR burst selects the PA 30 us before its
first drive and turns the TX supply on with it; PTA23 still goes low 200 us before the supply. Measured into the
dummy load, every level then rises once from under -57 dB: at 146 MHz its -3 dB point 0.25-0.33 ms before the first
symbol with 0.2 dB of overshoot, at 445 MHz 0.24-0.29 ms (the lowest level by its edge, below). The carrier is down
0.40-0.73 ms after the last symbol on both bands.

UHF, the lowest level: the output is within 6 dB 0.4 ms after the drive is written, then gains its last 3 dB over
milliseconds. More lead buys about 0.15 dB per 0.1 ms at the first symbol (3.6 dB under the settled level with 0.8 ms
of lead, 2.5 dB with 1.5 ms), and a boost before the level's drive buys nothing: with boosts of 4 to 30 % held for 0.3
to 1.2 ms the output was back at 3 dB under 0.5 ms after the boost's end. So this level is timed by its edge (6 dB
under 0.43 ms before the first symbol) and its first symbol is 3.3 to 3.7 dB under the settled level. The two levels
above it creep the same way by less (2.3 and 1.2 dB under at the first symbol). An earlier set keyed the lowest level
from a 1.5 ms window with a boost: it was 10 dB under its level at the slot's start, 0.25 ms into the slot before.

Tried and dropped (no change in the inbound counts): keeping the LO chip running through TX, a ramp down 0.45 ms before
the last symbol (16 bits fewer per 72 frames, our last symbols at reduced power), and shorter waits in the TX on
sequence. The modem's RF_MODE b25 phase averaging off made it worse (51 of 72 frames decoded). The extra errors stay in
the first and third frame of each burst, at about 3 bits a burst, whatever the switch points: the receive chain settling
after the retune, not the switch timing.

The bench's talker keeps its carrier up through both slots during its call, so our repeat inside the call can't be
judged off air (the SDR sees the sum of both); the repeat's terminator and the hang's idle bursts after it can.

TX data advance (`hrc7000_t.tx_pre_on`, RF_CONTROL b20:16) **0.6 ms**, not the chip's 0.4 ms. Through a repeater, the
inbound burst against the outbound (burst start from the sync correlation, alone on TS2, BENCH 2026-10-29,
[modem-hrc7000.md](modem-hrc7000.md) 2.1):

| tx_pre_on | Inbound vs outbound | Bursts |
|---|---|---|
| 4 (before the four-batch RF driver) | +0.166 ms | 142 |
| 6 | +0.000 ms median, -0.006 ms mean | 136, all decoded |

### 4.6 Frequency reference: the modem's bias

On the owner's radio both receive and transmit read 23 ppm low (10.6 kHz near 461 MHz) and DAC C changes nothing. The
C7000 modem's DC bias registers are written at every receive set-up, in FM as well as DMR: SIG_CENTER
0x11000108 and RF_MOD_BIAS_CTRL 0x11000114 as in 6.4. The BK4819s have no VCO input, so the modem's two-point modulation
puts its low-frequency half on the TCXO's control pin and this DC level sets the TCXO frequency; both chips share that TCXO,
so receive and transmit move together (unverified; matches the measurement). The factory tunes the TX center byte with the radio transmitting, and
nothing else on the page trims the frequency. RadioFoundry powers the modem
(`hrc7000_power_on_init`) at init in every build and writes both words at init and at every `rx()`.

| Page TX center c (0x43F) | m | 0x11000108 | 0x11000114 (mod byte 0x21 at the test frequency) |
|---|---|---|---|
| 106 (owner's radio) | 489 (0x1E9) | 0x6A6AE9E9 | 0x01E90021 |

`make BOARD=db25d DB25D_TX_CENTER=N` replaces c, to sweep it on the radio: a few ppm per step is expected.

The user's reference trim ([radio-features.md](radio-features.md) 6.1) leaves this bias alone: it is the factory's tune
and the DMR modulation rides on it. RadioFoundry retunes the BK4819s instead. Receive: the LO at f x (1 + trim) + IF,
which leaves the signal on the main chip's IF. Transmit: the main chip at f x (1 + trim), FM and every DMR burst. The next
tune applies a new trim. Measured on the SDR bench (2026-10-30): +5.0 ppm moved the carrier +5.004 Hz per MHz and
-5.0 ppm -5.008 Hz per MHz (5.000 expected). The trim covers +-10 ppm, less than the 23 ppm this radio read before the bias
was set, so a radio that far off needs the bias first.

A key-up now and then restarts the radio (`reset.cause` warm, no fault trace): a supply dip at TX on, also without the
trim (1 of 3 plain key-ups on 2026-10-30). The HIL trim test waits 3 s after each trim before it keys, and may need a rerun.

### 4.7 DCS

The main chip sends and detects DCS itself, with the code as the 23-bit Golay word (code bits first,
`subaudio_dcs_word`) in two writes to 0x08:

| Register | Value |
|---|---|
| 0x07 | 0x0AD7 (the 134.4 bit/s rate) while the code is set; 0x4AD7 after it on receive |
| 0x08 | word bits 11:0, then bits 22:12 with bit 15 set (D023: 0x0813, 0x8763; D754: 0x09EC, 0x820F) |
| 0x51 | 0x8030 normal, 0xA030 inverted (bit 15 on, bit 13 invert, bit 12 = 0 selects DCS, the rest the gain) |
| 0x40 | 0x34A8 on transmit, as with CTCSS |
| 0x0C | received: bit 14 the code as set, bit 15 its inverse (bit 10 CTCSS) |

| Order | Steps |
|---|---|
| TX (4.4 step 0) | 0x40, 0x07 = 0x0AD7, 0x51, 0x08 twice |
| RX | 0x07 = 0x0AD7, 0x51, 0x08 twice, 0x07 = 0x4AD7 |

The receive chain inverts the audio: the LO sits above the signal (f + 51.55 MHz, 4.1), so the IF spectrum is turned
over and the deviation's sign flips. A normal code arrives as its inverse. RadioFoundry sets 0x51 for the code as sent and
reads 0x0C's other bit: a normal code sets bit 15, an inverted one bit 14 (`bk4819_t.rx_inverted`).  On the SDR bench another radio's
D023N and D023I opened the matching setting only, and D754 and CTCSS settings stayed shut; the radio's D023N went out
as D023N (measured). The diagnostics page's `rssi` line shows 0x0C as `c` (hex), polled with the RSSI.

At the end of a DCS transmission 0x52 = 0x828F is written, then, after 300 ms, 0x028F.
0x52 bit 15 is the sub-audio tail generator (as on the FD6818, datasheet): the chip sends 134.4 Hz in place of the code, the
DCS turn-off. RadioFoundry does the same through the core's tail (`radio-features.md` 3.3a; `bk4819_tx_tail_start` / `_end`;
the end of the transmission writes 0x028F back if a tail is still on). On the SDR bench: D023N, then 134.4 Hz for
0.30 s up to the carrier's end (measured).

### 4.8 Older batches: FD6818 main, three LO kinds

D64, D66 and D6T have an FD6818 as the main transceiver and differ in the LO. The architecture is the PRO's (4.1): the
same 51.55 MHz IF, the LO above the signal, the same 3-wire bus and pins (3.1). The values here are what the
2023-07-06 vendor build writes; the 2022 builds differ only where noted. RadioFoundry drives every batch from one
image (`drivers/rf/fd6818/fd6818sh.c`, `drivers/rf/at1141/at1141.c`): untested on an FD6818 radio.

| Batch | Main | LO |
|---|---|---|
| DBB | BK4819 | BK4819 (4.1-4.7) |
| D64 | FD6818 | 0x7813, a part of the FD6818 family (same bus, page select and state register) |
| D66 | FD6818 | FD6818 |
| D6T | FD6818 | AT1141 PLL synthesizer |

**Main FD6818 registers.** The map is the datasheet's, not the DM-32's (`fd6818.h` drives the part through another
map, [hardware-dm32.md](hardware-dm32.md) 8). Page select 0x7F (1 = page 1).

| Register | Use |
|---|---|
| 0x03 | State: 0x0000 idle, 0xBFF1 RX, 0xC3FE TX, 0xC3FA TX with the microphone ADC off (tones), 0xC1FA an LO's output. Every change goes through 0x0000 |
| 0x1A | Band word by the integer MHz: the first edge at or above it of 23 33 46 66 93 132 185 263 371 650 740 1160, words DF21 6F41 CF22 5F42 BF24 4F44 AF28 3F48 9F30 2F50 1F80 1F80; above 1160: 0. The IF gives 5F42, VHF AF28, UHF 2F50 |
| 0x38 / 0x39 | Frequency in 10 Hz units (truncated), low and high word |
| 0x40 | TX deviation, by the same band index and whether the transmission has sub-audio: VHF 0x375C (none) / 0x3732 (with), UHF 0x39D0 / 0x3998. The bandwidth doesn't change it |
| 0x43 | Bandwidth: 25 kHz 0x3028; 12.5 kHz 0x6648 and 0x4D = 0x348D |
| 0x07 / 0x08 | Sub-audio words. CTCSS: `subaudio_ctcss_word`, truncated, in slot 0, then 0x2000 \| 0x0470 (55 Hz, the tail tone) in slot 1. DCS: 0x0AD7 (134.4 Hz) in both slots, then the code in two 0x08 writes as on the BK4819 (4.7) |
| 0x51 | Sub-audio control: 0x90C5 CTCSS, 0x80B8 DCS, 0xA0B8 DCS inverted, 0x1050 a transmission without sub-audio, 0 before a mode set |
| 0x52 | 0x028F normal; 0x828F the tail (bit 15) |
| 0x28 | PA gain: `(v >> 3 ? 0x38 : 0) \| (v & 7)`, v 0..15 from the calibration (0x09B, 6.3) |
| 0x47 | AF output: 0x7040 mute, 0x7140 FM receive, 0x6140 DMR receive, 0x7840 the sidetone (a tone) |
| 0x53 | Volume: `(G << 5) \| C`, quietest first: 1 3 6 10 14 17 19 21 with C = 0xF41D, then 4 7 9 11 13 15 17 19 21 23 25 with C = 0x941D. G is nominally 1 dB a code and bits 15:13, the coarse step, 6 dB a code with 0 the loudest; 0xF41D plays 19-24 dB under 0x941D at the same G (measured, below; issue #1606). 0x957D in the digital set |
| 0x70 / 0x71 / 0x72 | Tones: 0x70 = 0x8000 \| gain << 8 (one tone) or 0x8989 (DTMF), 0x71 / 0x72 = `subaudio_tone_word` (truncated for one tone, rounded for DTMF) |
| 0x25 / 0x26 / 0x27 | GPIO outputs; output selects, a nibble per pin |
| 0x65 / 0x67 | Noise / RSSI, as on the BK4819 (4.3) |

**Volume levels.** The chip's audio output for `fd6818sh_volume_word` 0-15, in dB under step 15: a 1 kHz tone at 3 kHz
deviation, measured on one radio with this chip, at the chip's output. The loudness after the amplifier is not measured.

| Step | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| dB | -46.9 | -45.5 | -42.7 | -39.0 | -35.2 | -29.5 | -26.2 | -24.4 | -20.1 | -16.7 | -12.0 | -10.3 | -8.3 | -5.7 | -4.1 | 0 |

Step 15's second harmonic is 40 dB down. Step 0 is audible, so a board mutes volume 0 itself. G = 0 with C = 0x941D is
silent.

**Mode sets.** Each leaves the chip at the IF (`1a`, `38`, `39`, then `03` = 0, 0xBFF1).

| Set | Writes |
|---|---|
| Analog | 0x73 = 0x4E42, 0x04 = 0x0300, page 1 0x1C = 0x04D7 0x1D = 0x39FD 0x27 = 0x885B, 0x50 = 0x073C, 0x70 = 0, 0x7E = 0x341E, 0x44 = 0x4ACC, microphone page 1 0x17 = 0x3006, 0x18 = 0x2125, then the bandwidth |
| Digital (DMR) | 0x73 = 0x4E52, microphone page 1 0x17 = 0x1B06, 0x18 = 0x2125, 0x51 = 0x1050, 0x04 = 0x0300, page 1 0x1C = 0x04D3 0x1D = 0x29A1 0x27 = 0x891B, 0x50 = 0x073C, 0x70 = 0, 0x7E = (0x7E after init) \| 0x0080, 0x43 = 0x7E48, 0x40 = 0, 0x44 = 0x52CC, 0x53 = 0x957D |

**Sequences.**

| Step | Main | LO |
|---|---|---|
| Channel set (receive) | Mode set, at the IF; GPIO3 = the TX band (high = VHF) | GPIO3 = the RX band (high = VHF); tune to f + 51.55 MHz and run |
| FM TX prepare | 0x40, then the TX sub-audio (or 0x51 = 0x1050), 0x28 | - |
| TX | `1a`, `38`, `39`, `03` = 0, 0xC3FE (DMR: `28` before `38`) | Off |
| Back to RX | `1a` = 0x5F42, IF `38` / `39`, `03` = 0, 0xBFF1 | Running again, not retuned |
| FM TX end | 0x51 = 0x90C5, 0x52 = 0x828F (the tail), 150 + 200 ms, 0x03 = 0, 0x52 = 0x028F | - |
| Tone | 0x71, 0x70, 0x03 = 0xC3FA, 0x47 = 0x7840; stop 0x70 = 0, 0x47 = 0x7040 | - |

**LO kinds.**

| LO | Tune | Off | Running again |
|---|---|---|---|
| FD6818 | `1a` by LO MHz, `38` / `39`, `03` = 0, 0xC1FA | `03` = 0 | `03` = 0, 0xC1FA |
| 0x7813 | 0x3A = 0x00E0, 0x40 = 0x38D0, 0x43 = 0x5009, 0x4D = 0x347D, page 1 0x16 = 0x02FE; a VCO section (below); `38` / `39`; 0x40 = 0; `03` = 0, 0xC1FA | `03` = 0 | `03` = 0, 0xC1FA |
| AT1141 | Band split and PLL words (`at1141.h`), 0x30 = 0x4006, 0x4046 | 0x30 = 0x4006 | 0x30 = 0x4006, 0x4046, no wait |

The AT1141 LO's output level is 0x26 = 0x7F40 (`at1141_level` 0), set once after its init, not the driver's default level 2 (0x4140).

The 0x7813's section is the first of 32 44 63 88 126 176 251 353 at or above the LO's integer MHz (else 8); each
writes 0x3C, 0x3D, 0x40, 0x1A, 0x2A:

| Section | 0x3C | 0x3D | 0x40 | 0x1A | 0x2A |
|---|---|---|---|---|---|
| 0 | 1009 | D89E | 34DA | 1F41 | 62F2 |
| 1 | 1007 | 6276 | 345C | 1F22 | C2F2 |
| 2 | 1004 | EC4F | 35D0 | 1F42 | 52F2 |
| 3 | 1003 | B13B | 355C | 1F24 | B2F2 |
| 4 | 1002 | 7627 | 36D0 | 1F44 | 42F2 |
| 5 | 1001 | D89E | 366C | 1F28 | A2F2 |
| 6 (VHF LO) | 1001 | 3B14 | 37D0 | 1F48 | 32F2 |
| 7 | 1000 | EC4F | 375C | 1F30 | 92F2 |
| 8 (UHF LO) | 1000 | 9D8A | 38D0 | 1F50 | 22F2 |

FD6818 and 0x7813 LOs end their init with 0x40 = 0, 0x51 = 0x1050, 0x73 = 0x4E52, 0x28 = 0x003F, GPIO3 and GPIO4 low.
The AT1141's GPIO3 is the same RX band flag. The 2022 builds use 0xC1FE for an LO's output and 0xC3FE for a tone.

**Sub-audio detect.** The FD6818 has no found bits in 0x0C. GPIO0 reaches PTB27 and GPIO6 PTB26. RadioFoundry sets
GPIO0 to the chip's compare result (output select 4, `PIN_RF_CSS`: high = the tone or code set for receive is heard)
and GPIO6 to the chip's squelch (output select 2, `PIN_RF_SQ`: high = open). The compare holds a match after the
carrier and through the next one, whatever its tone, until the sub-audio set is written again. A match therefore
counts only with PTB26 high, and the driver writes the set again when it finds PTB26 low with PTB27 high
(`fd6818sh_rx_tone_gate`, [gotchas](gotchas/03-tx-rx-pa.md) 3.20). Without that, one match left the tone squelch open on every
later carrier and on noise. Untested on an FD6818 DB25-D.

**PA gain.** 0x09B (6.3) holds the FD6818's PA gain per point. The value for a frequency is the entry of the last
calibration point at or below it (point 1's below the first), not interpolated, capped at 15. The BK4819 batch doesn't
use it.

### 4.9 APRS AFSK transmit

The main chip modulates only its microphone (4.4), so APRS tones can't go in as audio. They take the DMR 4FSK's
path (4.5): the HR_C7000's FM transmitter plays 8 kHz PCM from its prompt FIFO on MOD1, the TCXO's control voltage,
and the main chip's carrier follows the reference. The shared driver is `platform/hrc7000/hrc_afsk.c`
([modem-hrc7000.md](modem-hrc7000.md) 8.4); the board gives it the route and the level.

| Step | During an FM transmission, while the tones play |
|---|---|
| Main chip | Microphone off with the carrier and sub-audio kept: 0x70 = 0, 0x30 = 0xC3FA, straight from 0xC3FE as the DCS tail does (`bk4819_mic_off`; the FD6818 batches' `fd6818sh_mic_off`). Back to 0xC3FE after. A tone or the DCS tail running then keeps the state until its end, which goes to 0xC3FA, not back to the microphone |
| Modem bias | RF_MOD_BIAS_CTRL with the page's modulation byte for the TX frequency around the receive set-up's DC (4.6), so the carrier doesn't move; the receive frequency's byte back after |
| Modem | FM transmit (`hrc7000_fm_tx`, the channel's bandwidth), the codec's microphone input zeroed in the mix (`hrc7000_codec_dac_to_tx`), the prompt FIFO on (ring play). After: FM receive while APRS listens (4.10), else FM idle, and ring play back to the speaker PCM's |
| FM TX limiter | FM_DEV_COEF b23:16 = 0x0F at both bandwidths, opened by `hrc_afsk_attach` for a board that sets `modem_tx`. The tones and the host's voice (clipped at 2.5 kHz) use the modem's FM transmitter here. The default 4 held them near 1.6 kHz peak and compressed the space tone most |
| Level | `DB25D_AFSK_AMP` (`radio_db25d.c`, default 44; `make DB25D_AFSK_AMP=n` for a sweep): the PCM amplitude per level step, level 50 nominal |

On the SDR bench (2026-12-11, 446.075 MHz, lowest power into a dummy load, the bench board's decode,
`tests/hil/test_aprs.py` on-air tests): every frame decoded with a valid FCS, on a channel and in the FM VFO. Measured:

| Level per step | Limiter | Peak (99.9 %) | Mark | Space | Twist |
|---|---|---|---|---|---|
| 9 | 4 | 0.61 kHz | 320 Hz | 573 Hz | -5.1 dB |
| 44 | 4 | 1.62 kHz | 1.39 kHz | 1.51 kHz | -0.7 dB (space limited) |
| 44 | 0x0F | 2.92-3.00 kHz | 1.54-1.57 kHz | 2.63-2.77 kHz | -4.5 to -5.1 dB |

The carrier stayed within 12 Hz of the receive-set-up's, the tones at 1201-1202 Hz and 2200-2202 Hz. The space tone
reads about 5 dB over the mark on the carrier, as the DM-32UV did before its mark gain (`mark_q12`, `aprs.md` 5.2): the FM transmitter's
pre-emphasis, which a receiver's de-emphasis takes out. Not measured: VHF (the bench's receiver starts at 325 MHz;
the modulation byte is the page's per-frequency one, so the deviation should follow DMR's), the 12.5 kHz bandwidth, and
the microphone held off the tones (`tests/hil/test_aprs_mic.py`, a person at the radio).

### 4.10 APRS receive

The main chip's AF output (0x47 select 1) is the modem's AF input in FM as in DMR (4.5): with the modem in FM receive
(`hrc7000_fm_rx`), it copies that audio to the CPU (`platform/hrc7000/fm_rx_audio.c`, [modem-hrc7000.md](modem-hrc7000.md)
8.5) for the shared demodulator. It works in an FM channel or the FM VFO and needs the DMR glue's system interrupt, so
receive is built with `CONFIG_DMR` only.

| While APRS listens | |
|---|---|
| Main chip AF | On whatever the squelch and the volume (the demodulator hears the channel, not the squelch) |
| Main chip AF gain | 0x48 bits 3:0 = `DB25D_APRS_AF_GAIN` (default 1) instead of the volume's |
| Speaker | PTC18 low: the modem's line out. Its FM playback (AUDIO_CONTROL b6) on for an open squelch without a beep; the volume is the line out gain, as for DMR and beeps (3.3). The amplifier follows the squelch and volume step 0 as before |
| Transmitting | The AFSK route hands the modem back to FM receive at its end (4.9) |

Without the fixed gain the volume set the demodulator's input level: on the SDR bench (446.075 MHz, a 3 kHz deviation
frame from the bench board) the input peaked at about 5400-6100 of 32767 at steps 0-1, 17900 at step 2, and clipped from
step 8 up, where frames failed. With it the peak stayed at 15900-18500 at steps 0, 1, 2, 8 and 16, and every frame
decoded with no FCS error (`tests/hil/test_aprs.py` receive tests: a position, with the speaker muted, and a third-party
message). Not checked: how FM on the APRS channel sounds through the line out against the main chip's own path.

## 5. Display

| Item | Finding |
|---|---|
| Panel | 1.77" color TFT, ST7735S-class controller, 160 x 128 landscape (MADCTL 0x60) |
| Reset | high 10 ms, low 10 ms, high 130 ms |
| Init | ST7735 frame-rate and power commands as RadioFoundry's `st7735` type 1 except VCOM (C5 = 0x12) and the first positive gamma pair (E0: 04 22 ...) |
| Backlight | PWM1 (0x140C0020) on PTA16 at 1 kHz: PER = 24,000, FP = on-time. Which clock the PWM counts is not established: the user guide says only "system clock" and a 54 MHz maximum, so 24,000 is 1 kHz from a 24 MHz clock and 1.5 kHz from the loader's APB; RadioFoundry keeps PER = 24,000, so the rate is 1 kHz to 3.5 kHz whichever it is. Levels 0-6 give 10, 25, 40, 55, 70, 85, 100 % duty; 0 only when switched off. Set-up: CFG bits 5, 8, 9, RPT 5, PER, FP, then CFG bit 2 (load) and bit 0 (enable). The light also needs PTA15 high (3.3) (measured) |

## 6. Storage and calibration

| Item | Finding |
|---|---|
| NAND | Kioxia TC58CVG1S3HRAIJ, 2 Gbit SPI NAND: 2 KB pages, 128 KB blocks. Standard SPI NAND opcodes (0x9F ID, 0x13 page read, 0x06, 0x84, 0x0F / 0xC0 status, 0xD8 erase). The vendor firmware builds a bad-block table at boot (6.5) (datasheet) |
| Calibration | A 2 KB page at **NAND 0x280000** (block 20) starting with "TUNE", and a copy in program flash at 0x031FE000 (4 KB sector). The vendor firmware repairs one copy from the other at boot |
| Calibration layout | 6.1 – 6.4 |
| Vendor firmware NAND areas | 0x40000, 0x110000, 0x3C0000, 0x1100000, 0x2980000 (codeplug and databases, unverified) |

**Rule:** RadioFoundry reads both calibration copies and never writes them. It never writes program flash at 0x031FE000 or NAND
block 20.

The flashing tools enforce this from `boards/db25d/board.toml` `[[flash.protect]]`
([board-registry.md](../dev/board-registry.md#protected-regions)):

| Memory | Range | What |
|---|---|---|
| Program flash | 0x1FE000-0x1FEFFF (0x031FE000) | The calibration copy (6.1) |
| NAND | Block 0 (0x0-0x1FFFF) | The vendor firmware's bad-block table (6.5) |
| NAND | Blocks 20-22 (0x280000-0x2DFFFF) | The calibration page wherever the bad-block table puts it (6.5) |
| NAND | Blocks 1998-2047 (0xF9C0000 up) on a 2 Gbit part, 974-1023 (0x79C0000 up) on a 1 Gbit one | The vendor's reserve of the 10 highest good blocks (6.5, 6.6); a radio may carry either part (6.6), so the registry protects both places |

### 6.1 Page header and the two copies

| Offset | Size | Field |
|---|---|---|
| 0x000 | 4 | Magic "TUNE" |
| 0x004 | 4 | Save counter, u32 little-endian. The vendor tuning mode adds 1 on every save |

At boot the vendor firmware reads 8 bytes of each copy. If both carry "TUNE", the copy with the higher counter wins and
is copied over the other. If only one does, it's copied over the other. If neither does, the radio runs untuned ("No
tune"). There's no checksum. RadioFoundry applies the same choice when it reads, without writing anything back.

### 6.2 Bands and frequency points

The page has two 1 KB halves with the same layout: **0x000–0x3FF for UHF and 0x400–0x7FF for VHF**. The half
is picked from the band of the frequency in use. Offsets below are UHF; add 0x400 for VHF. The few
fields that exist only once are marked.

Most tables hold one value per **frequency point**, 8 points per band:

| Point | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
|---|---|---|---|---|---|---|---|---|
| UHF (MHz) | 403.175 | 414.175 | 425.175 | 436.625 | 447.775 | 458.775 | 469.825 | 478.825 |
| VHF (MHz) | 136.125 | 142.125 | 146.125 | 152.125 | 156.125 | 162.125 | 166.125 | 173.125 |

A per-point table is one leading byte, then 8 entries in point order, so entry p (1–8) of size n starts at
table + 1 + n·(p − 1). The leading byte isn't used by any per-point lookup.

**Interpolation:** for f at or below point 1, use point 1. Otherwise take the first point p ≥ 2 at or above f
and interpolate linearly between points p − 1 and p, rounding half up. Above point 8 (478.825–480 MHz, 173.125–174
MHz), the vendor firmware reads past the table into the next one. RadioFoundry uses point 8 there instead.

The squelch table works by **segment**: 8 segments per band. VHF: below 142, 142–146, 146–152, 152–156, 156–162,
162–166, 166–173, from 173 MHz. UHF: below 410, then 10 MHz steps (410–420 … 460–470), from 470 MHz. A segment's
upper edge belongs to the next segment.

### 6.3 Fields

| Offset (UHF) | Size | Content | Used for |
|---|---|---|---|
| 0x02C | 1 + 8 × u16 | RX front-end tuning, per point | DAC A, written when the receiver is set up for a frequency. The tuning voltage of the receive band-pass filter (unverified) |
| 0x43E (VHF half only) | 7 | Global bytes, both bands. Byte 0x43F is the **TX center** (128 = mid-scale, as on the DM-32); the other six aren't traced | Modem SIG_CENTER and RF_MOD_BIAS_CTRL, 6.4 |
| 0x045 | 1 + 8 × u16 | **PA drive, power level 1** (H, unverified), per point. DAC B value: the APC ramp's end value | TX power |
| 0x056 | 1 + 8 × u16 | **PA drive, every other power level** (L, unverified), per point | TX power |
| 0x067 | 1 + 8 × (u8, u8) + 1 | Modulation, per point. The first byte of each pair goes to the modem (6.4). The second is read but then cleared before use | TX modulation level |
| 0x09B | 1 + 8 × u8 | Per point, capped at 15: the FD6818's PA gain (register 0x28), looked up, not interpolated (4.8). The leading byte is read on its own and kept with the channel's RF parameters | FD6818 batches: PA gain |
| 0x0AE | 1 + 8 × (u16, u16) | TX timing in µs, per point: the delay between tuning the transmitter and selecting the PA, and the delay at TX end before the ramp down. A value above 2000 counts as 0 | TX switching |
| 0x0CF | 1 + 8 × 9 × u16 | **Squelch**, per segment: one value for each squelch level 1–9 (level 0 doesn't use the table) | RF chip squelch, 6.4 |
| 0x160, 0x1B1 | 1 + 8 × 5 × u16 each | Five values for each of 8 ranges: up to point 2, then between points (2–3 … 7–8), then above point 8. No interpolation. Two variants chosen by channel mode (use not traced) | ? |
| 0x202 / 0x206 / 0x207 / 0x208 / 0x20B | 4 / 1 / 1 / 3 / ? | Small items the tuning mode reads and writes. 0x20B is in the UHF half only (use not traced) | ? |

The tuning mode moves each table as a unit (the sizes above), plus 198 bytes from the start of each half. Everything
not listed is unused.

### 6.4 What the values drive

| Output | Value |
|---|---|
| PA drive (DAC B, 12 bit) | The interpolated 0x045 or 0x056 value for the TX frequency, chosen by power level. The APC ramp runs up to it at TX start and down from it at TX end, as on the DM-32 |
| RX front end (DAC A) | The interpolated 0x02C value for the RX frequency |
| DAC C | 1780 when receive is set up, not from the page. It has no effect on the frequency (measured); the TCXO trim is the modem bias below (4.6) (measured) |
| SIG_CENTER (modem 0x108) | Written at every receive set-up, FM and DMR (4.6). (c << 24) or (c << 16) or ((m & 0xFF) << 8) or (m & 0xFF), with c = the TX center byte and m below |
| RF_MOD_BIAS_CTRL (modem 0x114) | ((m & 0x3FF) << 16) or a. m = round((1.228 + c × 0.422 / 128) × 1023 / 3.3): 381 at c = 0, 512 at c = 128, close to the DM-32's c + 384. a = the interpolated first byte of 0x067 |
| BK4819 squelch (reg 0x78) | For level n (1–9), v = low byte of entry n of the segment's 0x0CF table: v is the open threshold in dB below 0 dBm at the main chip. Register = (o << 8) or (o − 4), o = 2 × (160 − v), i.e. open at −v dBm and close 2 dB lower. Level 0 uses v = 136 |
| FD6818 squelch (reg 0x78) | The same v: o = min(255, 2 × (169 − v)), register = (o << 8) or (o − 5), i.e. open at 9 − v dBm, 9 dB above the BK4819 for the same v. The FD6818 also needs its glitch (reg 0x6A low byte) at most 140 narrow or 120 wide, and its noise (reg 0x65 bits 7:0) at most 82.5 − 0.38 × RSSI (RSSI as reg 0x67 bits 8:0), limited to 41–45 narrow or 39–45 wide |
| Untuned radio | No page: the vendor firmware keeps running, values unknown |

**Squelch.** The main chip sits behind the IF filter, so its noise reading stays low on an empty channel, and the core's squelch on that reading stayed open on DB25-D radios in the field (issue #975). RadioFoundry reports the squelch's reading (`hal_radio.h` noise) from the signal strength against the page's thresholds instead (`core/radio/sql_rssi.c`): the reading crosses the core's line for level n exactly at level n's open threshold, so the core's one squelch opens where the page says. The core closes a level where the level below opens, so a level's hysteresis is the page's step to the level below (1 dB on the pages seen); level 1 closes 3 dB under its threshold. Equal neighboring entries are moved 1 dB apart. Signal strength alone opens on what an antenna picks up on an empty channel (issue #1176), so in FM the chip's noise and glitch verdict has to say carrier too, or the reading is held over every level's close line. On a BK4819 the verdict is reg 0x0C bit 1, the chip's own squelch with its noise (0x4F) and glitch (0x4E) limits and an RSSI threshold (0x78) left at the reset value, far below every page level. On an FD6818 the limits are the glitch and noise ones above (`fd6818_sql_carrier`). FD6818 thresholds stop at -33 dBm, where the chip's register does; levels capped there are moved 1 dB apart like other equal entries, so the top levels can need up to -25 dBm. Without a page, or with a tighter level that opens on less signal, the chip's noise reading is used as before. Not yet checked on a radio.

RadioFoundry's use: the reader (`boards/db25d/calibration_db25d.c`) copies the chosen page into RAM at boot and never writes
either copy. The program-flash copy is memory-mapped, so it's read directly: it is a plain
byte copy from 0x031FE000. The NAND copy is read through the SPI NAND driver (6.5): its 8-byte header first, the
whole page only when it wins, and a NAND page that can't be read gives way to the flash copy. Interpolation is the
shared calibration curve (`core/radio/cal_curve.h`). Receive sets DAC A and DAC C from it now. TX power comes from 0x045 ("H") or 0x056 ("L"), and
TX refuses when the page is missing or the PA value for the frequency is 0 or above the DAC's range. On the first
unit's page, table 0x045 is the higher DAC value on both bands (UHF 1430-2001 against 999-1193, VHF 916-1512 against
590-928), so it is the high level; that a higher DAC B value is more output depends on the APC loop and isn't measured
(unverified). The page has no RSSI offset, only squelch thresholds.

**RSSI.** The main chip reads the signal at the 51.55 MHz IF (4.1), after the front end's gain, so its RSSI reads high.
RadioFoundry reports the signal at the antenna: the chip's reading less the front end's gain for the band,
`db25d_rssi_antenna_dbm` (VHF 29 dB, UHF 24 dB). The squelch keeps the chip's reading, which the page's thresholds
are in. Measured on the SDR bench, conducted through a 40 dB pad, BK4819 batch (the FD6818 batches are unverified):

| Where | Chip reading less the input | DMR voice, 5 % bit errors |
|---|---|---|
| VHF, in the 2 m band | 31 dB | -128 dBm |
| VHF, above it | 27 dB | -128 dBm |
| UHF, in the 70 cm band | 23 dB | -126 dBm |
| UHF, above it (two points) | 27 and 22 dB | -128 dBm |

From -125 to -60 dBm at the antenna the offset holds within about 1 dB at each frequency; the chip's reading stops
rising above about -60 dBm. Before this the radio showed the chip's reading, 21 to 31 dB high, and a test that set its
level from the radio's RSSI ran the receiver near its sensitivity (measured).

### 6.5 NAND access

How the NAND is driven (RadioFoundry's read side follows this) and what the
data sheet adds:

| Step | Sequence |
|---|---|
| Bus | SPI0, IO_DIPLEX1 bits 3–8 cleared (SCLK / MOSI / MISO to the SPI master), CS PTA18 by GPIO, CTRLR0 7, BAUDR 4 |
| ID | 0x9F, one dummy byte, then 0x98 (Kioxia), 0xEB (device), 0x40 (organization: 2 KB pages, 128 KB blocks) (datasheet) |
| Organization | (2048 + 64) bytes × 64 pages × 2048 blocks. At least 2008 good blocks over the chip's life; blocks 0–7 are good when shipped (datasheet) |
| Page read | 0x13 and a 3-byte page number (17 bits), then 0x0F 0xC0 (status) until bit 0 (busy) clears: 180 µs at most. The vendor firmware remembers the last page read and doesn't read it again |
| Read from cache | 0x03, a 2-byte column (12 bits; the vendor firmware masks 13), one dummy byte, then data. Byte address = page × 2048 + column (datasheet) |
| Status (0xC0) | Bit 0 busy, 1 write enabled, 2 erase failed, 3 program failed. Bits 4–5 ECC: 0 clean, 1 corrected, 2 uncorrectable, 3 corrected at or above the bit-flip threshold (feature 0x10) (datasheet) |
| ECC | On by default (feature 0xB0 bit 4): 8 bits corrected per 512 + 16 bytes. Spare bytes 2048–2111 are readable, the parity at 2112–2175 isn't (datasheet) |
| Block lock | Every block locked at power-up (feature 0xA0); reads don't need it cleared, program and erase do (datasheet) |
| ID pages | Feature 0xB0 bit 6 (IDR_E) set, then a page read: page 0 is the unique ID, page 1 the parameter page (data sheet 4.12, 4.14); clear the bit after. The vendor firmware reads 256 bytes of page 0 at boot (the unique ID) (datasheet) |
| Unique ID | Page 0 with IDR_E: 16 copies of 32 bytes, each the 16-byte ID followed by its complement. RadioFoundry reads it at boot (`spi_nand_read_uid`, the first copy whose complement matches) as the radio's UID for the debug link's INFO_CHIP ([debuglink.md](debuglink.md) 3.9) (datasheet) |
| Spare bytes | The vendor firmware keeps its own block marks at spare offset 4 (column 2052) |
| Bad blocks | Factory-bad blocks read 0x00 in every page; the mark is judged from the data whatever the ECC status says (datasheet) |
| Vendor bad-block skip | The vendor firmware builds a bad-block list at boot and, for some address ranges, skips bad blocks when it maps an address to a page. Which ranges, and whether that ever moves block 20, is unverified |
| Factory block map | Physical block 0 may hold the factory block map ("LUT0" and a bitmap, [spi-nand-lut.md](spi-nand-lut.md)). With it, logical 0x280000 (block 20) is physical 0x2A0000 (block 21) with no bad block, one block higher for each, and the 10 highest good blocks are a reserve pool. Without it, block 0 is blank and the calibration page is at its plain address 0x280000, with 0x2A0000 blank (measured on one radio) |

The write side, from the data sheet:

| Step | Sequence |
|---|---|
| Unlock | 0x1F 0xA0 0x00 before a program or erase; 0x1F 0xA0 0x38 (every block locked, the power-up value) after it (datasheet) |
| Program | 0x06 (write enable), 0x02 and a 2-byte column with data (clears the rest of the buffer to 0xFF), 0x10 and the 3-byte page number, then 0x0F 0xC0 until not busy: 500 µs at most. Pages of a block are programmed in order (datasheet) |
| Internal data move | 0x13 of the source page, then 0x06, 0x84 and a column with data (keeps the rest of the buffer), 0x10 to the new page. Needs feature 0xB0 bit 1 (HSE) clear. The page's ECC parity is computed again (datasheet) |
| Erase | 0x06, 0xD8 and the 3-byte page number of the block, then status until not busy: 7 ms at most (datasheet) |
| Partial programs | The chip allows 4 per page, but with ECC on each 512 + 16 byte unit takes one; RadioFoundry programs every page once (datasheet) |
| While busy | Only 0x0F (status) and the reset commands may be sent (datasheet) |
| Vendor configuration | The vendor firmware writes feature 0xB0 = 0x14 |

RadioFoundry's driver is `drivers/flash/spi_nand` (generic). It takes the geometry from the board and treats a block whose
first page's first spare byte isn't 0xFF as bad. The DB25-D reads the calibration copy through the factory block map
when block 0 holds one, and at its plain address when it doesn't. If the page found doesn't say "TUNE", the
program-flash copy is used. With `CONFIG_NAND_STORAGE` the
driver also programs and erases: at probe it writes feature 0xB0 = 0x10 (ECC on, HSE off for the internal data move)
and 0xA0 = 0x38, unlocks only around each operation, and refuses any program or erase outside RadioFoundry's range (6.6). One
lock serializes every NAND user (calibration read, storage).

### 6.6 RadioFoundry storage on the NAND

RadioFoundry keeps its own data in the **176 blocks ending 96 blocks below the end of the chip** and never programs or
erases outside them: 1776-1951 on a 2 Gbit NAND (2048 blocks), 752-927 on a 1 Gbit one (1024). Radios carry either
part (98 EB, 2 Gbit, and 98 C2, 1 Gbit, have been read), so the range is counted from the top and the store works the
first block out once the part is known
(`spi_nand_t.write_from_top`, `DB25D_NAND_FROM_TOP`). The parts known by ID are the 1 and 2 Gbit Kioxia TC58CVG0S3 / TC58CVG1S3, GigaDevice GD5F1GQ4 / GD5F2GQ4 and HeYangTek HYF1GQ4UDACAE (C9 21) / HYF2GQ4UAACAE (C9 52); any other part keeps the 1 Gbit size and window. Both layers share
one lock and one `hal_flash_t` (`drivers/flash/nand_store`):

| Blocks, 2 Gbit / 1 Gbit | Layer | What it holds |
|---|---|---|
| 1776-1919 / 752-895 (144) | `drivers/flash/nand_blocks` ([nand-blocks.md](nand-blocks.md)): 128 logical 128 KB blocks (16 MB), the rest spares | The DMR ID database, past the 1 MB open-firmware image |
| 1920-1951 / 896-927 (32, 4 MB) | `drivers/flash/nand_sectors` ([nand-sectors.md](nand-sectors.md)): 4 KB sectors that behave like NOR flash | Settings, codeplugs, staging |

Factory bad blocks in the range are skipped and never touched. The ID database's 16 spares cover them: the 1 Gbit
radio read has block 768 bad, inside 752-895. A full read of the 2 Gbit radio's NAND found blocks 1538-2037 erased,
except RadioFoundry's sector layer at 1920-1951. The range against the rest of the chip:

| Area | Where |
|---|---|
| Calibration | Block 20 |
| Codeplug, contacts, resources, recording counters | Up to block 640, a few blocks higher on a chip with bad blocks |
| Voice recordings | From block 641 up to the scratch blocks; erased on a radio without recordings. After a restore to the factory firmware, recordings reach block 1776 only after about 142 MB on a 2 Gbit chip, and block 752 after about 13.6 MB on a 1 Gbit one |
| Scratch blocks | The top 10 good blocks of the chip: 2038-2047 on a 2 Gbit chip with no bad blocks, never below about 1998 with the most bad blocks the data sheet allows (40); 1014-1023 and about 974 on a 1 Gbit chip (datasheet) |
| RadioFoundry | 1776-1951 or 752-927: in the recordings area, below the scratch blocks |

Recordings that reach the sector layer's blocks, or anything else not written by RadioFoundry, are kept by the layer's
foreign-data guard ([nand-sectors.md](nand-sectors.md) 4): a block whose first or last page reads back clean, isn't
erased and carries no RadioFoundry record makes the mount fail. Then nothing in the range is programmed or erased, the
radio runs without stored settings, and the diagnostics page names the block. Clearing it is the owner's call.
RadioFoundry never programs or erases outside the range, and never touches the factory bad blocks in it. The layer uses
spare bytes 8-23 of each page and leaves 0-7 alone (the factory mark and the vendor marks at 4-5). A block the vendor
firmware marked bad at bytes 4-5 counts as foreign.

The ID database's range has the same guard ([nand-blocks.md](nand-blocks.md)): data RadioFoundry didn't write in it
leaves the range unmounted and untouched, and the image ends at 0x120000 as it did before the range existed. The
storage claim takes the range back: the web radio programming utility after an install or update, the Codeplug Editor
before a write, or `rfoundry_debug.py storage claim` ([settings-store.md](settings-store.md) 5). Only the blocks found
foreign are erased, inside the range, and the image ends at 0x1120000 again. On a 1 Gbit chip
that erases recordings the factory firmware made past about 13.6 MB.

Logical map (the core's `storage_map_t`, [settings-store.md](settings-store.md)): the sector layer's 608 sectors
(2.375 MB), with the ID database's 16 MB at 0x120000. The sector layer's addresses from 0x120000 show above that range, so
data stored before the range existed stays where it was.

| Item | Logical address | Size |
|---|---|---|
| Open-firmware codeplug, EEPROM part | 0x000000 | 64 KB |
| Settings ring | 0x011000 | 32 KB |
| Sector journal | 0x019000 | 4 KB |
| Open-firmware codeplug, flash part | 0x020000 | 1 MB |
| ID database range (image end 0x1120000) | 0x120000 | 16 MB |
| Native codeplug | 0x1120000 | 1 MB |
| Staging | 0x1220000 | 256 KB |
| Calibration | None: read from block 20 and the program flash (6.1) | |

Codeplug writes (`CONFIG_CPS_OPENFW`, section 9): the CPS shim commits one 4 KB sector at a time with
`hal_flash_t.replace` (`nand_sectors_replace`): one record of two pages, atomic, with no journal and no erase first.
The core's journaled rewrite (`core/storage`, [settings-store.md](settings-store.md) 4) written for NOR would take
about 11 page programs per sector here. The host test (`tests/host/nandSectorsTest.c`) counts them:

| Write | Page programs | Block erases (32-block region) |
|---|---|---|
| One sector, `replace` | 2 | |
| One sector, journaled erase and program | 10.9 | |
| What qdmr transfers (33 sectors: EEPROM 0x80-0x6060 and 0x7500-0xB000, custom data, codeplug 0x9B000-0xAEE60) | 66 | about 1 |
| The whole open-firmware image (the 64 KB EEPROM part and the 1 MB flash part, 271 sectors) | 542 | 8 to 10, with garbage collection |

A sector whose content doesn't change programs nothing. The calibration can't be reached: the layers work only inside
their own block range (6.6), so neither NAND block 20 nor the program flash copy is ever written, and the CPS window in the image
(flash image 0x10000, wire 0x30000) is plain stored data that nothing reads. Speed on the radio is not measured; the
UART (115200 baud, 32-byte blocks) is the limit, not the NAND: a qdmr write is about 20 s.

The region holds the device twice over (each sector can need two copies while garbage collection runs) plus the reserve.
RAM: 2 bytes per sector and 6 per block, about 1.5 KB in all, no page buffer. The ID database's range takes 2 bytes per
logical block, 1 per physical block and a 2 KB page buffer (TFTP's 512-byte pieces fill a page in RAM, not one block
copy each), about 2.4 KB. The mount reads every programmed page's spare area and the data of every current record, so it
takes longer as more data is stored.

The diagnostics page (`CONFIG_DIAG`) shows the storage on lines 12-16, after the TX line 11 and before any DMR lines:

| Line | Shows |
|---|---|
| `nst u<used> f<free> bad<bad>` | Blocks holding data, free, bad. `nst foreign <block> n<count>`: the physical block holding data RadioFoundry didn't write, and how many such blocks; nothing was touched and the radio runs without stored settings. `nst none`: no storage for another reason (line 13 says which) |
| `nst w<writes> e<erases> gc<blocks> x<verify fails>` | Records written, block erases, blocks emptied by garbage collection, pages that read back wrong |
| `nst st<status>` | Without storage, line 13 shows this instead: the mount status (0 never mounted, no NAND; 2 bad set-up; 3 foreign data) |
| `nst t<torn> r<retired> #<seq>` | Torn pages the mount set aside, blocks retired this session, the next sequence number |
| `set <state> #<seq> s<saves> f<failures>` | Where the settings came from (`ram`, `dflt`, `load`, `upgr`, `frgn`), the settings record's sequence, saves and failed saves this session |
| `iddb <used> free <free> bad <bad> lost <lost>` | The ID database's range: logical blocks holding data, spare blocks, bad blocks, pages lost when copied. `iddb off <status> [<block>]`: the range didn't mount (the status: 0 not mounted, as when the sector layer didn't mount; 2 bad set-up; 3 foreign data, then the first physical block holding data RadioFoundry didn't write) |

## 7. PC link, update and recovery

| Item | Finding |
|---|---|
| Connectors | RJ-45 mic: 1 power off, 2 PTT / radio RXD, 3 mic, 4 shield, 5 radio TXD, 6 ground, 7 +8 V, 8 speaker. 3.3 V logic. The side K1 jack carries the same serial pair |
| Cable | USB-serial (Prolific PL2303 originally; FTDI accepted from firmware 909E.D4.EARSAB.018) |
| Vendor PC protocol | UART1, 115200. Identifies as "+DRS-300UV" / "+136-480MHZ+". 2 KB packets with an additive checksum |
| IAP loader entry | Radio off, cable in, hold P1 and press power: red LED, blank display with backlight. The vendor "IAP" tool sends the raw .bin; the radio turns off when done. The loader also stays in update mode when the application lacks the signature (2) (measured) |
| IAP protocol | UART1, nominally 115200; the loader's clock can run several percent off, so the web flasher measures the rate ([web-flasher.md](../dev/web-flasher.md#the-loaders-rate)). The loader prints its NAND state and "IAPReady". Host: `Erase      ` (Erase + 6 spaces) + u32 BE address 0 + u32 BE N = length / 2048; the loader answers its version string, then "Erase ok" about 1.5 s later. Then N + 1 raw 2048-byte pages, the last padded with 0xFF, each answered "kyd". About 1.4 s after the last page: `ChecksumI` + u32 BE additive sum of every byte sent, and the loader starts the application at once. It erases only as far as the image reaches (measured) |
| Stuck in update mode | White (blank, backlit) screen and a solid red LED at every power-on without P1 held: the application at 0x0300C000 no longer starts with 2C 11 01 C0 (RadioFoundry's BL2 was overwritten, or a write was interrupted), so the loader stays in update mode. Nothing answers the debug link, USMART or the BL2's window. The loader still answers the IAP protocol: `Flash Read ` + address 0 + count 1 gives its version string ("Read_2M_V1.08B..."), a page, `ChecksumR` and "IAPReady", and changes nothing. The web flasher uses that as a read-only probe (never Erase). Fix: write the install image (`rfoundry_db25d_install.bin`, stage and application, starts 2C 11 01 C0) through the IAP route; the checksum matches and the radio starts RadioFoundry. No P1 is needed in this state; holding P1 at power-on also reaches it (measured) |
| Loader reads | `Flash Read ` + u32 BE address + u32 BE page count, then one `Read` per 2048-byte page and one more for `ChecksumR` + u32 BE: reads the **NAND**, not the program flash (measured) |
| Update loader family | Not the serial update protocol keyed by a model string that other HR_C7000 radios use (`tools/serial_loader.py --probe` checks for it without writing; [hardware-dm32.md](hardware-dm32.md) 13.2); the loader speaks the IAP protocol above instead (measured) |
| Loader rewrite | The vendor application accepts writes to program flash at 0x03000000 / 0x03001000 (the vendor ".flash" loader update). A bad transfer there can erase the loader |
| JTAG | PTA0-PTA4 are the SoC's JTAG pins; the pads are unverified |
| ROM serial boot | The HR_C7000 boot ROM offers a download on UART0 at reset. Where UART0 goes on this board is unverified |
| Open-firmware CPS | The same UART1 link speaks the open-firmware CPS protocol ([open-firmware-cps.md](open-firmware-cps.md), `core/cps`) next to the debug link; the host link sorts them by the first byte (`docs/dev/cps-and-codeplug.md`). Section 9 (measured) |
| Web flasher | `site/static/js/flasher/usmart.js`, `iap.js` and `iapui.js` load the universal stub through the factory firmware's USMART console (Stub through the factory console, below), then back up and install through the stub as on a radio that runs RadioFoundry. The IAP loader above is the recovery route: a reinstall, or a backup put back, when nothing answers on the cable. The factory firmware has no boot ROM window (that exists only once RadioFoundry's BL2 is installed) (measured) |
| Hardware batch check | The batch (variant) is the code after `909E.` in the version string the firmware fills in at boot (4.2). Only the RAM copy, the Version screen and the identify reply carry it; the program flash holds the placeholder `909E.D6x`, so a flash read can't tell the batch. Builds, addresses and the routes the web flasher takes: 7.1. The IAP loader can't tell it either (its banner `Read_2M_V1.08B`, Jun 30 2023, carries no batch) (measured on a PRO) |
| Web flasher profile | `boards/db25d/board.toml`: update family `serial-iap` (the IAP loader above), `stock_console = "usmart"` for the factory builds it knows (018, 019 and 020), a 2 MB program flash, its data memory the NAND (a backup reads the whole NAND through the stub's NAND path), and the calibration's two copies (`calibration`: program flash 0x1FE000, NAND 0x280000 before the stock bad-block remap, which the flasher follows by looking a block later each time, "TUNE"), the BL2's size and signature from `board.mk` (`BOOT_SIZE`, `BOOT_SIGNATURE`). The BL2 is the only way into the stub from a radio that runs RadioFoundry without answering. In the IAP recovery route the page installs the BL2, RadioFoundry and the codec slot (`rfoundry_db25d_install.bin` with the slot merged in), which must start with the BL2's signature, or restores a backup's application area and slot. The site's tests (`site/tests/iap.test.mjs`) run the console stub load and the IAP write against simulated radios (measured on a radio: the sequences in this table) |
| USMART console | UART1, the same port. A command is one frame in one write: `@AT`, one filler byte (not CR or LF), the text, CR LF; each byte must follow within 20 ms, and an unframed line is ignored. `read_addr(0xADDR)` answers `read_addr(0XADDR)=0XVALUE;`, `write_addr(0xADDR,0xVALUE)` echoes `write_addr(0XADDR,0XVALUE);`; the application's own log lines follow on the same port. The console's command table is copied to RAM 0x18000840 at boot; its `cmd_rec` entry (+8, 0x18000848) is called through the table for every frame except `01` and `DMRCALL`. The version string `EARSAB.0NN` is at 0x03079F3D (018), 0x0307C119 (019) and 0x0307DCCD (020) |
| Stub at power-on | RadioFoundry's BL2 offers the boot ROM's handshake on UART1 for about 0.5 s at every start, once it holds the power latch (3.3: the power key pressed, or a restart; not when the supply is connected with the key up), and takes blocks below 0x4E000. The universal stub loads at 0x10000 there as on the other radios: `stubtool PORT --wait 120 --board db25d --write-app IMAGE`, then a power cycle and the power key (older stubs: add `--legacy-stub --load-base 0x30000`). The radio programming utility's Recover at Power-On does the same (boot/README.md) (measured) |
| Stub from a running RadioFoundry | CONFIG_STUB_ENTRY is on: `stubtool --rfoundry-enter` asks the firmware for its stub span (debug link STUB INFO) and loads the universal stub there (RadioFoundry restores the loader's clocks before the jump, section 2.1). The span is 0x45000-0x57FFF, inside the codec window, with or without DMR (`HRC_STUB_BASE` in `config.mk`). The stub copies itself from the load address to 0x30000 and runs there, so one command (`stub/db25d_update.sh IMAGE PORT`) installs a DMR or a non-DMR image from either kind of build. The tool reads `board=` from VERSION and sends the DB25-D profile in CONFIG (power latch PTB13, power key PTB12, UART1 only, NAND), and checks the echo before writing. `--legacy-stub` and `--rfoundry-stub FILE` load a position-dependent stub instead, refused if linked for another span; the power-on stage catch recovers a hang. `--boot reset` restarts into RadioFoundry: the soft reset leaves the power latch on, and the loader goes through the stage again, which takes the reset's mark in the restart cause's words for a restart and holds the latch without a press (3.3). No keys or power cycle for an update (measured) |
| Stub RAM | The universal stub runs at 0x30000-0x37978 on every route (image 7,004 B, `.bss` to 0x36974, 4 KB stack; `stub/README.md`, RAM placement). Deepest stack use measured on this radio: 252 B, NAND reads included. Its SPI NAND reads are read only: `stubtool --nand F --nand-range A:B`, `--verify-nand F` (measured). A sector whose ECC fails answers status 0x0D to a read or checksum; the tools read its pages raw (0x13, 0x0F 0xC0, 0x03) instead. On one radio 96 sectors did, three whole blocks at 0x1740000, 0xC000000 and 0xC020000, reading all 0x00 (measured) |
| Stub through the factory console (018, 019, 020) | Run on a radio with 018: stub loaded and started, 2 MB program flash read in 68 s; 019 also loaded, started and read; 020 not yet. RAM at the hand-over: 018 code and data 0x10000-0x345C4, `.bss` to 0x525E0, interrupt stack to 0x535E0, heap to 0x53DE0; 019 code and data to 0x2E9E4, `.bss` to 0x4D110, interrupt stack to 0x4E110, heap to 0x4E910; 020 `.bss` to 0x4F150, interrupt stack to 0x50150, heap to 0x50950. All three: VBR 0x10000, start-up stack top 0x50000, modem tables and the console's state in the modem SRAM at 0x18000800 and up. The free window they share is 0x54000-0x58000. The console writes the universal stub there word by word (`write_addr`, little endian, unpatched), checks it with `read_addr`, and starts it by writing 0x00054000 to `cmd_rec` (0x18000848) and sending one more frame; that word is never read back, since the read would start it too. The stub masks interrupts, hands the program flash back from execute-in-place, and copies itself to 0x30000 (the running firmware's `.bss`, dead once interrupts are off; the 7,004-byte source at 0x54000 doesn't overlap). Then `stubtool PORT --attach --board db25d`. The factory firmware leaves the loader's clocks and uses UART1 as RadioFoundry does, so the same profile applies; the host measures the clock. An address inside the interrupt stack (020: 0x4F150-0x50150) is not safe for the load |

### 7.1 Vendor builds and the hardware variant

Every vendor build has the USMART console and the identify handler below. The version string's word in the program flash
(`at`, four words read through `read_addr` tell the build) and its RAM copy (`ram`, the variant filled in) per build.
Only the builds marked "Measured" are checked on a radio:

| Build | Date | `at` | `ram` | Heap end | Stub window | `cmd_rec` (hijack) | Stub load |
|---|---|---|---|---|---|---|---|
| 018 | 2025-01-21 | 0x03079F3C | 0x18000AF4 | 0x53DE0 | 0x54000, 16 KB | 0x18000848 | Measured |
| 020 | 2026-01-10 | 0x0307DCCC | 0x18000B74 | 0x50950 | 0x54000, 16 KB | 0x18000848 | Same window and table as 018 (7) |
| 019 | 2025-05-16 | 0x0307C118 | 0x18000B70 | 0x4E910 | 0x54000, 16 KB | 0x18000848 | Measured |
| 018 | 2024-09-23 | 0x03079C64 | 0x18000AFC | 0x54130 | 0x55000, 12 KB | 0x18000848 | Offered as a try |
| 018 | 2024-05-09 | 0x030797A0 | 0x18000AF8 | 0x54290 | 0x55000, 12 KB | 0x18000848 | Offered as a try |
| 018 | 2023-07-06 | 0x03075AAC | 0x18000A74 | 0x54990 (interrupt stack top 0x54190) | 0x55000, 12 KB | 0x18000840 | Offered as a try |
| 018 | 2022-11-23 | 0x030759EC | 0x18000A64 | 0x554A0 | 0x56000, 8 KB | 0x18000840 | Offered as a try |
| 017 | 2022-10-21 | 0x030759E8 | 0x18000A60 | 0x553C0 | 0x56000, 8 KB | 0x18000840 | Offered as a try |
| Unknown | | | found in 0x18000A00-0x18000BFF | | 0x56000, 8 KB | 0x18000848 | Offered as a try |

The heap is the 2 KB above the interrupt stack, which sits above `.bss`; the RTOS task stacks are static in `.bss`.
In five builds the heap reaches above 0x54000, so the proven window would overwrite it there: each build has its own
window above its heap, and SRAM ends at 0x58000. The 2022-2023 console structure has no pad word, so `cmd_rec` is its
first table entry (unverified on a radio). The table holds code addresses in every build: before an untried load the
page reads the hijack word and writes nothing unless it holds an application address. The values of the untried builds
are unverified, and so is whether UART DMA is running at that point.

| Item | Finding |
|---|---|
| Version in RAM | The `.data` copy of the version string. The boot code finds its first `.` and writes the main chip's letter 2 bytes after it and the LO's 3 bytes after it (4.2). Six words cover the string and its terminator |
| Identify | The vendor programming software sends `Flash Read ` + u32 BE 0x3C + u32 BE 0x37 + 12 zero bytes; the IAP probe's 19-byte `Flash Read ` + 0 + 1 has the same prefix. The application answers `  Read_2M_`, a NUL, a few binary bytes, then the RAM version string, its build date and time and `+DRS-300UV+136-480MHZ+`. The loader's answer starts `Read_2M_V1.08B` instead. The screen then shows "Flash Read" and the console stays silent until a power cycle. Read only (measured with the vendor software on a PRO; the reply to the 19-byte form is unverified) |
| Variants in the registry | `[hardware] variants` in `board.toml`: DBB supported; D64, D66 and D6T run the same image at `testing`: their chips are driven (4.8), untested on a radio |
| Web flasher | Console answers on a build with a proven stub load: the variant from `ram`, then the backup and install. Other builds: the variant from `ram`; an unknown build, or a `ram` that doesn't read as a version: found by reading 0x18000A00-0x18000BFF (never the identify, which silences the console). The page then offers three ways: try the stub load anyway (refused before any write unless the build's hijack word, table above, holds an application address; a failure is reported as expected, and a power cycle recovers it), update the vendor firmware to a proven build first, or install through the IAP loader without a backup. A backup made by the try offers its program memory read to the project with a problem report, from the install's check step and the backup task's done screen alike. Console silent: the identify. Only the IAP loader answers: the user picks the variant from the Version screen, or says it can't be read. A variant no image runs stops an install before any write; the backup task goes on, since it only reads |

## 8. Codec

The HR_C7000 vocoder library (V1.9.6) runs AMBE+2 in software on the CK803S and the frames pass
through the CPU. RadioFoundry hosts it as on the DM-32UV ([codec-dm32.md](codec-dm32.md)): the user's
machine carves the codec out of the vendor firmware file or the radio's program flash into a slot in the image, and the firmware
copies it to the board's codec window at the top of RAM at boot and moves the addresses its codec map lists
([codec-placement.md](codec-placement.md)). No codec bytes are in the repository or in a release.

### 8.1 Vendor firmware files

The 2024-05-09 build is the first a PRO can run (1), and older images must never be loaded on one, so no profile exists
for loading them. The tool only carves the codec out of an older file and never writes the old image, so the
2023-07-06 file is a codec source (8.4). Four 018 files are supported, all plain images linked at 0x0300C000 (no header,
no container, no key), and the 019 and 020 builds from a read of the radio's program flash. The four 018 files carry the
same codec code, built from the same library, with different literal pool words.

| File | Size | sha256 | Profile id |
|---|---|---|---|
| `DB25-D PRO 909E.Dx.EARSAB.018_2025-01-21.bin` | 846,700 | `341536cbac0c1b2471f8198ebc456946e5fe026d96d153df14d6aa5566304f8b` | `db25d-2501` |
| `DB25-D PRO 909E.Dx.EARSAB.018_2024-09-23.bin` | 845,900 | `f2a4b214720b971b58cdadcc53d44695e1462b75296afc41f2a0b53a704d36b4` | `db25d-2409` |
| 2024-05-09 build (`909E.D6x.EARSAB.018`) | 843,944 | `9e199f54cd6545d153d39542ca5be3ac1076ee215eb93ca630a83cbdbbff4606` | `db25d-2405` |
| `DB25-D_909E.Dx.EARSAB.018_2023-07-06.bin` (untested on a radio) | 808,292 | `03f3ddfe1c4117ddf4ed64eaa1f72cd24783d5d0de8933ce53651e02b4fe2e68` | `db25d-2307` |
| 909E.D6x.EARSAB.019, a program flash read (`stub/stubtool.py --progmem`) | 2,097,152 | none: found by the codec's own hashes | `db25d-019` |
| 909E.DBB.EARSAB.020, a 1 MB program flash read (`stub/stubtool.py --progmem`) | 1,048,576 | none: found by the codec's own hashes | `db25d-020` |

The 020 build carries a different compile of the codec, and its profile works from a read of the radio's program flash. A radio can run any supported codec whatever its own firmware version, because
the codec is plain code and tables. The 020 build:

| | 020 |
|---|---|
| Code start (the two signature words) | flash 0x030C142C |
| Code | Another compile: 32 of the 19,144 words match 018's at the same offset. Most 32-byte runs of the 018 code are there, shifted by 0x4F0, 0x430 and other amounts |
| Code run address | 0x180B8, inferred: the RAM image starts at flash 0x030B9374 (its first 256 bytes are 018's, and occur once), and 020's start-up copy is in the 4 KB the read lacks |
| Tables | Byte-identical to 018's (same sha256), at flash 0x0307E760 |

0x180B8 lay inside RadioFoundry's RAM in the layout from before the move. With the codec copied to the board's window (8.3), the
run address only sets the offset added to the three words its codec map lists. The 020 code is 78,172 bytes, the
largest of the supported builds, and sizes the window.

The 019 build has the DM-32UV 049 codec ([codec-dm32.md](codec-dm32.md)):

| | 019 |
|---|---|
| Code start (the two signature words) | flash 0x030BF200 |
| Code | 0x1294C (76,108) bytes, sha256 `44fc6fa581b4db16...` |
| Entry points | the DM-32UV 049 offsets (FEC init +0x1BF8) |
| Code run address | 0x180B8: start-up copies flash 0x030B7148 to RAM 0x10000..0x2E9E4 |
| Tables | Byte-identical to 018's (same sha256), at flash 0x0307CADC, run at 0x1800153C: start-up copies flash 0x0307BDA0 to modem SRAM 0x18000800..0x18005020 |

The web flasher finds the codec by content: the two signature words, then the SHA-256 of the code and the tables against
every profile, wherever an image or a backup holds them. A vendor firmware file not known by its own SHA-256 is placed as the
radio would hold it and searched the same way, so a re-release that carries a known codec unchanged works. When the
signature is there but no profile matches, the page says that the radio's codec is a build RadioFoundry can't use and asks for
a supported file; the backup is not affected.

### 8.2 Where the codec is

| | 2025-01-21 | 2024-09-23 | 2024-05-09 | 2023-07-06 |
|---|---|---|---|---|
| Code: file offset / flash address | 0xB5C58 / 0x030C1C58 | 0xB592C / 0x030C192C | 0xB5130 / 0x030C1130 | 0xAB9D4 / 0x030B79D4 |
| Code: length | 0x12B20 (76,576) | same | same | same |
| Code: run address (RAM) | 0x1CEB0 | 0x1CEB0 | 0x1CEB0 | 0x1795C |
| Tables: flash address | 0x0307A8EC | 0x0307A614 | 0x0307A150 | 0x030760E4 |
| Tables: length | 0x2D50 (11,600) | same | same | same |
| Tables: run address (modem SRAM) | 0x180014AC | 0x180014B4 | 0x180014B0 | 0x180010B4 |
| First two code words | 0x152514D8, 0x74C776CD | same | same | same |
| sha256 of the carved tables | `e1e4358224...` | same | same |

Layout facts:

* The codec is the code and two table groups (752 + 10,844 bytes, as in [codec-dm32.md](codec-dm32.md)); the tables are
  byte-identical in all three 018 files and sit 4 bytes apart here. All 58 distinct modem SRAM addresses the codec's
  literal pools hold lie inside the table window.
* The code ends at RAM 0x2F9D0 (run address 0x1CEB0 plus the length), and no function reachable from the entry points
  calls anything outside the window.
* The entry points, as offsets from the code start, are the DM-32 046 build's except the FEC init: decode 0x0, encode
  0x260, decoder init 0xB4, decoder set 0x84, encoder init 0x314, encoder set 0x2E4, FEC init 0x1DCC. The init sequence
  (the state offsets, the 14 encoder parameters, the order of the calls, the first decode) is the one
  `platform/hrc7000/vocoder.c` runs.
* A read of the radio's program flash lacks the first 4 KB; that doesn't matter here, because the 018 codec lies far above
  it and the 020 codec is a separate profile (above).

The code's literal pools hold three absolute codec addresses and 58 table addresses, so the code runs only at these
addresses (as the DM-32UV's). The build reserves them. The codec window is one block at the top of RAM ([codec-placement.md](codec-placement.md)), so the 020 build's run address, which
would lie inside RadioFoundry's RAM, is no obstacle.

### 8.3 Build and flash

| Step | What |
|---|---|
| Codec file | Put one of the files above in `codecs/` (any name; the build recognizes it by sha256) |
| Build | `make BOARD=db25d`. Next to `rfoundry_db25d_install.bin` (BL2 + application) it writes `build/db25d/rfoundry_db25d_codec.bin`: the same, padded with 0xFF to 0x030E8000, then the 128-byte slot header, the code and the tables. With no supported file in `codecs/` the build says so and writes only the plain images |
| Slot | 0x030E8000..0x03100000 (96 KB; 87,848 bytes used for 019, 88,316 for 018, 89,912 for 020): the version 2 header of `platform/hrc7000/codec_slot.h`, the code and tables as the factory firmware has them, and the relocation list. `tools/hrc7000_codec.py --board db25d --stock FILE` writes it from a factory firmware file or a program flash read |
| Flash | The merged image goes where `_install.bin` goes (the loader's update mode or `stubtool --write-app`, 7): it is the stage, the application and the slot in one file. The loader writes as far as the image reaches, about 1 MB, so the first flash takes a while; `stubtool --write-app` writes only the sectors that changed |
| Check | The debug link's VERSION reports `codec=db25d-2501` (or `-2409`, `-2405`, `-019`, `-020`) when the slot is valid, `absent` when it's built with `CONFIG_DMR=y` and the slot is missing, damaged or version 1 |
| RAM | `CONFIG_DMR=y` links `boards/db25d/memory.ld`: one region for RadioFoundry, 0x10000..0x44E00 (216,576 B: the vectors, the slot engine, the core's CPU state, data, bss, the RTOS heap with the start-up stack in its top), and the codec window 0x44E00..0x58000 (78,336 B) at the top. The tables go to modem SRAM 0x180010B4..0x18004360, which the script leaves out. The runtime stub window is 0x45000..0x58000 (inside the codec window, after the codec is parked; `HRC_STUB_BASE` in `config.mk`). The universal stub loads there and copies itself to 0x30000, which is RadioFoundry's RAM and dead after the jump (7). A build without DMR has the same layout |

### 8.4 Codec data stays where stock put it (open item)

The merge moves the codec's code into RadioFoundry's codec window, but not its tables. They are copied to the modem
SRAM address the stock build linked them to, because the code's literal pools hold 58 absolute table addresses and
the slot's relocation list rewrites only the three code addresses ([codec-placement.md](codec-placement.md)). So the
board reserves the union of its builds' table windows (`__codec_tab_lo..hi` in `boards/db25d/memory.ld`), and the
firmware refuses a slot whose tables lie outside it.

| Build | Tables run at | Window start |
|---|---|---|
| 018 2025-01-21, 2024-09-23, 2024-05-09, 019, 020 | 0x180014AC..0x18001610 | 0x180014AC |
| 018 2023-07-06 | 0x180010B4 | 0x180010B4 (lowered for it) |

Gotcha: a build whose tables run below the window can't be added by writing a map and a profile. The map is fine and
`hrc7000_codec.py --self-test` fails ("tables inside the table window"). The window start has to drop to the build's
table address first. That reserves more modem SRAM for every DB25-D image. Nothing in the tree uses
0x180010B4..0x180014AC (the microphone PCM buffers are at 0x18000000, the crash record at the top), but stock keeps its
console state at 0x18000840 and up, so check a new window against the build's `ram` and heap addresses in 7.

The 2022-11-23 and 2022-10-25 C7000 Ham files carry 020's compile (entry offsets as 020, FEC init +0x1EB8, code
78,308 bytes) with tables at 0x18001104 and 0x18001118. They are not supported: the same widening would cover them,
but nothing has run their code and they are a different compile. A static map for each was made and is not in the
repository. Their table window is 0x2D50 bytes, as in every build: a carve past the end had made it look longer.

To look into later, moving the codec's data along with its code:

* The maps already list the 69 `table_refs` sites per build and the objects and groups they point into, so the
  rewrite is the code move's: add (board window start - build's table address) to each site and keep each group's
  distance. With that the window could stay at 0x180014AC and every older build would fit.
* The slot loader and `hrc7000_codec.py` apply `self_refs` only. They would need to apply `table_refs` too (the slot
  header carries the tables' RAM address already, `tab_ram`).
* Unknown: whether the HR_C7000 hardware or its ROM expects the tables at those modem SRAM addresses, or only stock put
  them there. A voice TX and RX test on a radio with moved tables answers it. Until then the tables stay put.

## 9. How RadioFoundry uses it (`make BOARD=db25d`)

State on a radio:

| Part | State |
|---|---|
| Platform | `platform/hrc7000`, image at 0x0300C000 behind the IAP loader; the host port on UART1 |
| RF | `drivers/rf/bk4819`: main and LO on one 3-wire bus. FM receive by the main chip at the IF with the LO at f + 51.55 MHz. RX sub-audio: CTCSS and DCS from the chip's detector (4.7) |
| Calibration | Both copies are read at boot, the higher save counter wins (6.1, 6.4); DAC A and DAC C are set from it for receive. The diagnostics page shows the copy used, its save counter and the PA values at 446 and 146 MHz, and a line with the PA drive for the tuned frequency |
| NAND | `drivers/flash/spi_nand` on SPI0 (6.5). Programs and erases only inside RadioFoundry's range (6.6). The diagnostics page shows its ID and the page reads ECC had to correct |
| TX | Analog FM (4.4) and DMR (4.5), both measured on the SDR bench with the frequency trim of 4.6. Refused without a valid calibration page or outside the bands. The diagnostics page shows the PA drive for the tuned frequency, low / high |
| Display | `st7735` on a 4-wire serial bus: SPI2 or bit-banged, chosen by the ADC 2 strap |
| Power | No battery (`CAP_NO_BATTERY`): a mobile on a fixed 13.8 V supply with no supply reading (3.3). The core shows no battery icon, percentage, Battery saver or Low battery warning setting, and has no battery monitor, so it never warns or refuses to transmit for the battery. `hal_power_t` has no `battery_mv` or `battery_pct`. The diagnostics page shows the raw ADC channels |
| Keys | Matrix and encoder positions checked on the radio. VOL/SQL is `ACT_VOLUME`: the volume screen, then the encoder (`radio-features.md` 4.2) |
| Volume | No knob (`hal_power_t.volume()` is -1): the stored step (0..16) goes to `hal_radio_t.volume()` and sets the BK4819 AF DAC gain (3.3) for FM and the HR_C7000 line out gain for DMR voice and beeps; the debug link sets it too (op 30). Checked on the radio in FM: the steps change the level and step 0 is silent. DMR: not yet checked on the radio |
| Hand mic speaker | `CONFIG_SPEAKER_SELECT` (default on): Settings > Sound > Hand mic speaker adds the speaker microphone's speaker (PTA15) to the body speaker's (3.3a). Off by default. Checked on the owner's radio 2026-12-10 with the firmware driving it, FM squelch open: the hand mic speaker follows the setting and the body speaker plays throughout (`test_speaker_select.py` passes, and a listen). The volume is the one speaker volume; there is no separate step for this output |
| Storage | `CONFIG_NAND_STORAGE` (on): settings kept in our block range through `drivers/flash/nand_sectors` (6.6). The range is placed from the top of the chip, so a radio with either NAND part keeps it inside its own flash. A fixed first block of 1920 left a 1 Gbit radio with no storage at all (`storage.region=none`, settings in RAM, the CPS shim refusing reads and writes), which is what the owner's radio showed on 2026-12-10 before the range was moved. With the range from the top, the same radio (NAND 98 C2, 1024 blocks, so blocks 896-927) mounts clean: `storage.region=ours`, `storage.journal=ok`, no bad blocks, settings load from flash, and `cps_client.py read` returns the codeplug (measured 2026-12-10). Earlier runs that reported the region mounting clean predate the chip's real block count being read (#183): they were writing past the end of the chip, which aliased into the blocks the corrected range now uses, so the codeplug written in October was still there and came back. The ID database's 144 blocks sit right below them, through `drivers/flash/nand_blocks` (1776-1919 or 752-895). An update kept the settings, the codeplug and a 29,077-record ID database byte for byte; the ID range mounted and the image end moved to 0x1120000 |
| Codeplug over the cable | `CONFIG_CPS_OPENFW` (on): the open-firmware CPS on the host link (UART1, 115200) over the codeplug areas of 6.6, at the STM32 radios' addresses (EEPROM part at 0, flash part at 0x20000, no `--offset`). Radio info reports type 6; no MCU ROM or flash security register area; no calibration window. `tools/cps_client.py --port /dev/ttyUSB1 read / write / verify`, qdmr should work as well (not tried). The channels and zones come from the stored codeplug (`core/codeplug`), which the radio re-reads at the end of a session. Host-tested on a simulated NAND with power cuts; read, write and verify run on the owner's radio (read 63 s, write 76 s) |
| Codec | Profiles for four 018 factory firmware files and the 019 and 020 program flash reads (8); `make` merges one into `rfoundry_db25d_codec.bin` when its file is in `codecs/`. On a radio, with the code moved to the codec window: the 020 read and the 2024-09-23 file each give VERSION `codec=db25d-020` / `db25d-2409` and decode a bench voice call with every one of its 234 AMBE frames |
| DMR | `CONFIG_DMR=y` (default on): the shared HR_C7000 glue of the DM-32UV with the main BK4819's digital set (4.5). Receive works on the radio: a bench voice call decodes with every AMBE frame, and a bench SMS arrives (4.5). Speaker audio for DMR not yet heard. Transmit (`DB25D_DMR_TX=1`, default on): the per-burst TX sequence from an RF task (4.5), checked on the SDR bench; `DB25D_DMR_TX=0` builds receive only. Builds clean with every DMR feature, the network ones included (the next rows) |
| Hotspot | `CONFIG_HOTSPOT=y` (default on): the MMDVM host port on UART1, simplex. The core's hotspot drives the same `hal_dmr_modem_t` as a call (`tx_begin`, `tx_queue`, `tx_end`) and keys through `hal_radio_t.tx()` in DMR mode, so it runs on the per-burst TX path of 4.5 (the `dmrrf` RF task) with nothing added to the board: whole calls and data go out as the host sends them, and a retune (`rx()`) disarms the keying until the hotspot arms it again. A split RX / TX frequency pair works as a call's does (each burst tunes to the TX frequency, then back). Not offered: the split-duplex roles (`CONFIG_HOTSPOT_SPLIT=n`: the driver has no continuous BS outbound, so the core would refuse the role). SFR (`CONFIG_SFR`, on) runs on the burst timing of 4.5: `test_hotspot_sfr.py` on the radio (2026-10-25, a UHF test frequency) passes the mode test; the repeat test passed 1 of 4 runs. A passing run sent the call up and repeated it (24 bursts, 0 of 54 frames lost, about 130 bits corrected, the repeat on the received slot grid); two runs failed the SDR's check for the repeat's LC on TS2, and one sent only 7 of 18 voice frames up. Not chased yet. Checked on the radio against the SDR bench modem (the test frequency, color code 2): GET_VERSION, SET_FREQ, SET_CONFIG, SET_MODE and GET_STATUS answer (status DMR, TS2 space 22); all 13 cases pass (`rf_voice8`, `rf_late`, `rf_long`, `rf_lost`, `rf_b2b`, `rf_csbk`, `rf_data_unconf`, `rf_data_conf` for uplink frames; `net_voice`, `net_voice_ctl`, `net_data`, `net_data_conf`, `net_b2b` for calls sent from the host and heard on air). The radio is back on its channel within 25 s of the last frame |
| DMR VFO | `CONFIG_VFO` follows the default: the core's DMR VFO (`dmr-voice.md` 2.1; the VFO quick menu's Mode tile switches it FM / DMR). On the radio (2026-10-17, debug link): mode, color code, slot and a group or private target set and kept across leaving the VFO and a restart; on the test frequency, CC 2, TS 1 and the test talkgroup a bench call received with every voice burst (120 voice, 8 headers, 3 terminators), and a 4 s key-up decoded by the bench modem as a group call to the test talkgroup (72 voice bursts, 216 AMBE frames). A record written by an older build keeps the color code its FM VFO stored (often 0) until the user sets one |
| P25 and NXDN | `CONFIG_P25`, `CONFIG_P25_TRUNK` and `CONFIG_NXDN` (default on): `board.air` and `board.baseband` are the HR_C7000's provider and receive tap ([modem-hrc7000.md](modem-hrc7000.md) 10), as on the DM-32UV; a session runs in DMR with the main BK4819's digital set, and the glue keys the transmitter once for the whole transmission. The radio reports fits for both NXDN rates; the mode switch and settings tests pass on the radio. Receive works on the SDR bench: P25 and NXDN at both rates. Transmit keys once and holds for the whole transmission (the RF-burst task's `b` counters); the SDR bench didn't hear it at the lowest power into the dummy load, FM included, so transmit on air is unconfirmed (the fits say untested) |
| IP link | `CONFIG_NET_PPP=y` (default on): PPP on the host port's UART1 (`board_t.netif` is `hostlink_ppp_netif`, as on the DM-32UV), and with it `CONFIG_DMR_IP_GATEWAY` and the services on it: UDP compression, DMR confirmed data, TCP (3 connections, `TCP_CONNS`), KISS, HTTP (gzip), rigctl, APRS-IS, mDNS, TFTP, SNMP and the control station. USRP is off (`CONFIG_NET_USRP=n`): its 8 kHz 16-bit PCM is 128 kbit/s plus headers, more than the 115200 baud host port carries, and a heard call started the stream. Checked on the radio with pppd and `tools/rfoundry_ppp.sh`: LCP and IPCP come up, ping 30 ms, 5/5; HTTP 200 (also gzip); rigctl `f` answers the channel frequency over TCP 4532; SNMP `sysName.0` answers; the debug link over UDP answers; 48 HTTP requests in six parallel loops all succeed with no PPP errors and no TCP retransmits (six clients against three connection slots: `tcp.no_slot` counted 7 SYNs that found no slot, and curl retried them); `rfoundry_ppp.sh --stop` sends the LCP Terminate and the debug link answers on the serial port again. Found on the radio: with the USRP stream on, a bench DMR call heard while PPP was up wedged the host link task (`send_rx()` in `core/usbaudio/usrp_net.c` never left its loop, because a frame takes 30 ms to clock out of the UART and holds 20 ms of audio); the radio stopped answering LCP and the debug link until a power cycle. `send_rx()` now gives up after 20 ms of sending per poll (host test `usrpNetTest`). Not checked: mDNS, TFTP, APRS-IS, KISS and the control station; a DMR call heard while PPP is up, after the fix |
| RAM | Main RAM (above the codec window, 165,424 B) was 139,952 B used with DMR alone and is 150,080 B with the network and hotspot, USRP off (15.3 KB free; 155,704 B with USRP, 9.5 KB free); RAM_LO (52,912 B) went from 19,024 B to 28,584 B used (24 KB free). The network's buffers sit in RAM_LO (`.ram_lo`, as `RFOUNDRY_CPU_RAM` marks them). Those figures are from before the task stacks became statics, when the RTOS heap was 40 KB and held them; it now holds only the buffers made on demand (`core/app/rtos_heap.h`), and `make ram-report BOARD=db25d` shows the RAM used today. Costs from the ci builds: IP gateway and PPP 15.0 KB main + 6.7 KB RAM_LO; TCP 5.0 KB + 3.4 KB; USRP 5.6 KB; SNMP 3.2 KB; HTTP 2.5 KB; hotspot 2.6 KB + 2.8 KB; roaming 2.2 KB + 0.9 KB; the rest under 1 KB each |
| GPS | `CAP_GPS`, reported once the module is heard. `platform/hrc7000/gps_hrc.c` (shared with the DM-32UV, [hardware-dm32.md](hardware-dm32.md) 12) powers it in `board_init`, listens 5 s on UART2 for one checksum-valid sentence, feeds every sentence to the APRS position source, and powers it off again when nothing is heard. Once heard, the module is powered only while Settings > Location > GPS is on (`board_t.gps` = `hrc_gps`, applied at start-up and on each change). The diagnostics page line `gps yes` (or `gps no`) `GOOD/BAD bBYTES on|off` (after the storage lines) shows valid and bad sentences, bytes received and whether the module is powered now. Run on the radio 2026-10-17: module heard, `gps yes 171/0 b7735` (171 good, 0 bad sentences); the switch turned it off and on again live, and the setting held across a restart. `b0` with the module fitted would mean the RXD mux (PTA11) or the power level is wrong |
| SFR | `CONFIG_SFR` follows the default (on). Standalone SFR on the SDR bench (2026-10-25, a UHF test frequency, CC 2): `test_sfr_standalone.py` repeater quality (0 inbound frames lost per 72, 170-194 bits), TX inhibit, CW ID and user receive modes pass; dual-path RX receive mode not run on air. Burst timing and measurements: 4.5 |
| APRS on FM | `CONFIG_APRS_AFSK`, `CONFIG_APRS_RX` and `CONFIG_APRS_IGATE` (default on): transmit through the modem's FM transmitter (4.9), receive through its FM receive copy (4.10). Receive needs `CONFIG_DMR`, so it is off without it |
| Left off | USB and USB network (no data port), broadcast FM (not wired), air band AM (no air band receive), `FONT_XL` and `AUDIO_PROBE` |
| Older batches (FD6818 main) | Driven from the same image (4.8): the chips are identified at start-up and the diagnostics page shows the batch code. Untested on a radio |

**DMR receive check** (passed on the owner's radio, 4.5): build with the vendor firmware file in `codecs/` and `make BOARD=db25d`; flash `rfoundry_db25d_codec.bin`; with a DMR repeater or the SDR bench's DMR source on a channel of the zone, read the
diagnostics page. In order: the codec line shows `db25d-...` and a non-zero tag; the sync counters move (the AF phase range isn't a level check on this board, 4.5; if nothing syncs, try the AF gain
and RF_MODE knobs of 4.5); `ts` and `si` climb (the modem has slot timing); then V / H / T counts rise on a talk burst.
Voice and the speaker route come last. `stubtool --rfoundry-enter` loads the stub into the span the build reports by itself (7).

**DMR transmit check** (passed on the owner's radio, 4.5; on a dummy load or into the SDR bench): key a
DMR channel on the low power level. On the diagnostics page `b` (bursts keyed) and its pair (bursts ended) climb by 16
or 17 a second and stay equal after the key-up; `L` stays 0 or small. On the SDR bench: bursts in one timeslot, carrier
on frequency, the ramp ending before the other slot, then sync and the voice header decoded. No sync with a clean
carrier: try `DB25D_DMR_TX_INVERT=1`. Low deviation: compare the page's modulation byte (6.3, 0x067) with the value for the same frequency in the radio's own calibration.

## 10. Open questions

| # | Question | Needs the radio? |
|---|---|---|
| 1 | Firmware version in Device Info (expect 909E.DBB...) | Yes, menu only |
| 2 | Program flash part and size; JTAG and UART0 pads | Yes, photos of the control board |
| 3 | Panel size and which bus mode the PRO uses (ADC 2) | Yes |
| 4 | Calibration page: the 0x160 / 0x1B1 / 0x2xx items (6.3). Real values are known: 0x045 is the higher DAC value, so the high level; that this is more output needs a power measurement | A power meter or the SDR bench |
| 5 | Can the vendor CPS read back the calibration page (a backup path)? | Yes, serial capture of a CPS read |
| 6 | Any model check in the IAP loader (the protocol is in 7) | A foreign image sent through it |
| 7 | Hand-mic key protocol on RJ-45 pin 2 | Yes, logic analyzer |
| 8 | Hand mic key numbers 15-17, if any | Yes |
| 9 | Band assignment of the RF switch pins (UHF = PTB3 / PTB4 is by analogy) | No, then a meter |
| 10 | Supply voltage: no ADC channel known (3.3). ADC 7 read at two supply voltages would show whether it follows the supply | No, then a meter |
| 11 | Which NAND address ranges the vendor bad-block skip covers (6.5) | Yes |
| 12 | Answered (4.5): the digital set with RF_MODE 0x034C9860 decodes every frame | - |
| 13 | Answered: the voice output's speaker route (PTC18 low) plays DMR calls from the SDR bench clean on the speaker (2026-12-11). The level is low: at step 11 of 16 the radio was about 3 dB quieter than a commercial radio at 2 of 10, and quieter than the stock firmware. The decoded level doesn't depend on the modem's AF gain (0x48, 4 or 8: the same peak) | - |
| 14 | Answered (4.5): single-point modulation on the TCXO, the per-burst sequence, decoded on the SDR bench; deviation 101 % of nominal | - |
| 15 | The 020 codec's windows, entry points and a RAM layout for its run address (a separate compile at 0x030C142C, 8.1) | A 020 vendor firmware file, or a read of 0x0300C000-0x0300CFFF |
| 16 | The FD6818 batches (4.8) on a radio: FM receive and transmit, the PTB27 tone-heard flag, the PA gain from 0x09B, DMR | Yes, a D64, D66 or D6T radio |

## Receive past the rated bands

18-136, 174-400 and 480-660 MHz: what both fitted chips cover, the BK4819 (18-660 MHz in its data sheet) and the FD6818. Receive only, FM, off by default ([radio-features.md](radio-features.md) 6.2). Not measured on the radio.
