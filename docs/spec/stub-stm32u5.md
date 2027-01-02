<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# STM32U5 flash stub

A small RAM monitor that installs, checks and backs up the internal flash of the STM32U5 radios behind a radio
bootloader, one image for all of them. It is the STM32U5 counterpart of the AT32F43x stub
([stub-at32f43x.md](stub-at32f43x.md)) and speaks the same protocol through the same engine (`stub/common/stubeng.c`),
with the same board record. A running RadioFoundry loads it through the debug link ([debuglink.md](debuglink.md)
3.18) and jumps to it with no power cycle. Which radios are on this platform: [feature-matrix.md](../feature-matrix.md).

| Part | Where |
|---|---|
| RadioFoundry side: staging in the frame buffer, quiesce, copy, jump | `core/stubentry/stub_entry.c`, `platform/stm32u5/stub_entry.c`, `hal_system_t.enter_stub_staged / stub_run_addr / stub_image_ok` |
| The stub | `stub/stm32u5/` (`make -C stub/stm32u5` writes `build/stub-stm32u5/u5stub.bin`) |
| The target's facts and the board record check (portable) | `stub/stm32u5/u5stub.h`, `u5stub_board.c`, `u5stub_header.h` |
| The SPI NAND | `stub/common/stubnand.c` (shared with the GD32F30x stub) on the pins of `stub/stm32u5/u5stub_nand.c` |
| The USB device | `stub/common/stubusb_dwc2.c`: a polled CDC-ACM device on any Synopsys DWC2 full-speed core, the target giving the core's address, its clocks and pins |
| Host tool | `stub/f4stub.py` (through `stub/stubtool.py`), shared with the other stubs; it embeds this image (section 8) |
| Host test | `tests/host/u5stubTest.c`: the page map, the record (both layouts), the image header (the other targets' images refused), the engine's rules with the 16-byte program unit at a 48 KB bootloader end |
| Host tool test | `f4stub.py --self-test`; the web flasher's in `site/tests/f4stub.test.mjs` |
| Switch | `CONFIG_STUB_ENTRY`, on by default (`config/features.mk`) |

Status: built and host tested. Nothing has run on a radio.

## 1. Differences from the AT32F43x stub

| | AT32F43x stub | STM32U5 stub |
|---|---|---|
| Name in HELLO, magic | `ATSTUB`, `0x41545342` ('ATSB') | `U5STUB`, `0x55355342` ('U5SB') |
| Header magic | `0x48535441` ("ATSH") | `0x48533555` ("U5SH") |
| Flash controller | 2 KB or 4 KB sectors, word programs | 8 KB pages, 16-byte (quad-word) programs with ECC (section 2) |
| Engine sector, program unit | 4 KB, 4 bytes | 8 KB, 16 bytes |
| Watchdog fed | WDT | IWDG (section 3.1) |
| USB core | OTGFS1 | OTG_FS, the same DWC2 design (section 4) |
| DMA stopped at entry | DMA1, DMA2 | GPDMA1 (16 channels) |

## 2. Flash map

The STM32U5 flash controller erases a page at a time and programs a quad-word (128 bits, with its ECC) at a time
(RM0456, embedded flash memory). The stub uses the non-secure registers only.

| Fact | Value |
|---|---|
| Unlock | keys 0x45670123 then 0xCDEF89AB to NSKEYR; NSCR LOCK set relocks |
| Page erase | NSCR PER, the page in PNB, the bank in BKER, then STRT; wait while NSSR BSY or WDW |
| Program | NSCR PG, then four word stores to one 16-byte aligned quad-word; wait while BSY or WDW |
| Errors | NSSR's error bits, written 1 to clear |
| Banks | two, each half the part's flash; OPTR SWAP_BANK swaps them, so the stub picks BKER from the address and that bit |
| Page size | 8 KB on every part of the family |
| Instruction cache | caches flash reads: invalidated after each erase and program, so a read back sees the array |

The engine's view:

| | Value |
|---|---|
| Sector size | 8 KB, one page |
| Sectors | the part's flash (the flash size register, 0x0BFA07A0), at most 512 |
| Program unit | 16 bytes, aligned (`stubeng.h` `prog_unit`); a request of any other size or alignment is refused |
| The commit | the host writes the image's first 16 bytes last, so an interrupted install leaves the first quad-word erased; behind a first stage the radio already holds, the application's first 16 bytes ([stub-stm32f4.md](stub-stm32f4.md) 7) |
| Sector 0 | never writable: no record may name it as the application base (`U5_MIN_APP_BASE`) |
| Bootloader | below the record's application base, never erased or programmed (engine rule) |
| Option bytes | never touched: the stub has no code that unlocks or writes them |

A quad-word can be programmed once between erases (its ECC is written with it). The engine programs each unit of an
erased page once, so this holds.

## 3. Entry

As on the AT32F43x ([stub-at32f43x.md](stub-at32f43x.md) 3): the image is staged in the display's frame buffer, checked,
copied to 0x20000000 and entered with r0 bit 0 (adopt the USB device), r1 (the core clock) and r2 (the soft-restart
mark's address). The FOTA first stage's loader enters a stub the host sent it the same way when no application is
whole ([fota.md](fota.md) 5), with r0 bit 1 and r3: the power hold output and the power switch input (`U5STUB_POWER`: ports and pins, the switch's
off level, its pull-up). The stub then drives the hold high and drops it once the switch has read off for 100 ms, so
the radio can be switched off while it runs. Without bit 1, r3 is ignored (older RadioFoundry leaves it undefined). `platform/stm32u5/stub_entry.c` stops each GPDMA1 channel (suspend, then reset) when the controller's
clock is on. RadioFoundry runs the OTG_FS core without DMA.

The stub uses at most 32 KB of RAM from 0x20000000 and accepts a mark address only above its own stack and below
the end of SRAM1-3 (0x200C0000 on the STM32U575/585), so the kept RAM survives.

### 3.1 The watchdog

The IWDG cannot be stopped once started. Before the copy RadioFoundry sets its slowest divider and longest reload
(about 33 s at the 32 kHz LSI) so the copy and the jump can't trip it. The stub feeds it first thing and then in every
loop that takes time. A reset the stub asks for writes the soft mark first, so RadioFoundry reports it as a requested
restart, not a watchdog reset.

### 3.2 Image header

16 bytes at offset 0x10, little endian: magic `0x48533555` ("U5SH"), layout 1, size 16, version, flags (bit 0:
feeds the IWDG; bit 1: takes the power word). The other stubs' images are refused.

## 4. USB in the stub

The stub polls the OTG_FS core through the shared DWC2 device (`stub/common/stubusb_dwc2.c`); it never enables an
interrupt. Descriptors: CDC-ACM, bulk 0x01 / 0x81, 64 bytes, notification 0x82, with RadioFoundry's serial number (the
UID as hex), so the host keeps its port name.

| Start | When | What |
|---|---|---|
| Adopt | r0 bit 0 set, the device has an address and the bulk pair and the notification endpoint are active | keeps the address and the configuration; flushes the TX FIFOs and rearms endpoint 0. HELLO reports it (flag 0x01) |
| Cold | anything else (USB off, network mode, an unexpected state) | VDDUSB marked valid, PA11 / PA12 to function 10, soft disconnect, core reset, forced device mode, transceiver on, VBUS ignored, the FIFOs sized, 100 ms detached, then enumerate again |

The 48 MHz USB clock is PLL1's Q output, which RadioFoundry starts at boot (`platform/stm32u5/clock.c`) and leaves
running into the stub.

## 5. Protocol and the board record

The protocol and the 8-byte CONFIG record are the AT32F43x stub's ([stub-at32f43x.md](stub-at32f43x.md) 5): board id
(nonzero, echoed by HELLO), layout 1, two reserved zero bytes, the application base (the bootloader's end, on an 8 KB
page, above page 0).

Layout 2 adds 8 bytes for an SPI NAND, as the GD32F30x stub's ([stub-gd32f30x.md](stub-gd32f30x.md) 5), with ports A to
I. The stub then serves the NAND's main areas as the external memory, read only, by the same shared reader
(`stub/common/stubnand.c`). `stubtool.py --nand FILE` reads it, for a backup of the whole radio.

As on the GD32F30x, the engine is built without its SPI NOR commands (`STUBENG_NO_NOR`: XERASE and XPROGRAM answer
BADOP, SREAD and SWRITE BADARG) and with LZ4 on READ (`STUBENG_LZ4`), and HELLO reports the NAND's ID (maker and
device), which the host sizes the chip by.

PEEK reads the UID and flash size words (0x0BFA0700-0x0BFA07A3) and the first 192 KB of SRAM. Everything else, the
peripherals included, is refused.

## 6. Safety rules

| Area | Rule |
|---|---|
| Below the application base | never erased or programmed (engine) |
| Page 0 | never writable (record check) |
| Option bytes | never written (no code for them) |
| Radio areas above the application base | the host's protect list (`[[flash.protect]]`, `tools/rfoundry`), as for the other stubs |
| Kept RAM | above the stub's 32 KB; the mark address is checked |

## 7. Size

| | Bytes |
|---|---|
| Image (at most 8,192) | about 7,900 (LZ4 and the NAND reader included) |
| RAM at run time (image, `.bss`, stack) | within the 32 KB it may use |

## 8. Host tools

`stub/f4stub.py` drives every target of the engine, this one included, by its header magic, its HELLO name (`U5STUB`)
or a board's platform stub (`platform.toml` `stubs`, `board_stub` with `tool = "f4stub"`). The tool writes 16-byte
units on this target and commits the first unit last. `make -C stub/stm32u5 check` fails while the image `f4stub.py`
embeds differs from a fresh build. The web flasher's `f4stub.js` carries the same target (`TARGETS.stm32u5`, 16-byte
units, the first unit committed last), with the image from `data/f4-stub.json`.

## 9. What remains

| Item | Why it matters |
|---|---|
| The cold USB start | the hand-over, the adopted USB device, the erase and the program run on a radio; enumerating again has not |
| The radio bootloader with an erased application | the commit order assumes a bootloader that finds the first application quad-word erased stays in its update mode. This is checked on each radio before its first stub install. An update behind a first stage the radio already holds doesn't depend on it ([stub-stm32f4.md](stub-stm32f4.md) 7) |
| Bank swap | the BKER choice under SWAP_BANK follows the manual and is not checked on a part |
