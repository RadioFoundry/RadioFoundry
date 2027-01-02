<!-- SPDX-License-Identifier: MIT -->
# BL2s

A BL2 is a small program in front of the application, for a radio whose loader starts the application
directly. There are four. Three are on HR_C7000 radios: `db25d/` (Radioddity DB25-D), `gd88/` and `gd88b/` (the
GD-88's two SoCs). The fourth is the FOTA install, one Cortex-M stage with a part for each platform
(`gd32f30x/`). A board turns its stage on in `board.mk` (`BOOT_STAGE`, `BOOT_SIZE`, `BOOT_DEFS`, `BOOT_SIGNATURE`);
`boot.mk` builds it with the board's compiler, and `make` writes `build/<board>/rfoundry_<board>_install.bin`: the
stage, padded to its sector, followed by the application.

The HR_C7000 stages share `hrc7000/`: the entry (`entry.S`), the linker script and the boot ROM's protocol
(`stage.c`). Each radio's `boot.c` names its UART and its pins, makes the radio safe and includes `stage.c`.

## DB25-D (`db25d/`)

The DB25-D's vendor IAP loader (0x03000000-0x0300BFFF) jumps to 0x0300C000. Its UART0, where the HR_C7000 boot ROM
offers a serial download, isn't reachable, so without the stage there would be no way into a stub but the loader.

| Address | Content |
|---|---|
| 0x0300C000 | The stage, one 4 KB sector |
| 0x0300D000 | The application (`boards/db25d/memory.ld`) |

What the stage does at every start:

1. Starts with the 6 bytes of the stock entry (`2C 11 01 C0 20 64`). The loader starts an application on a normal
   power-on only if its first 4 bytes are `2C 11 01 C0`; otherwise it stays in update mode. `pad.py` fails the build
   if the stage loses them.
2. Drives the transmitter off: TX supplies (PTA27, PTB2) and PA selects (PTA26, PTB3) low, the receive supply
   (PTA23) high. A soft reset in the middle of a transmission may leave them as they were
   ([crash-log.md](../docs/spec/crash-log.md) 8).
3. Decides whether the radio starts. The supply stays connected on a mobile, so a start with the power key up is the
   supply being connected, not the radio being switched on. The stage drives the power latch (PTB13) high, so the
   radio stays on once the power key is let go, when the power key (PTB12) is down or the start is a restart. It
   reads the key first, so a press starts the radio whatever the kept memory holds. With the key up it reads the
   restart cause's words ([crash-log.md](../docs/spec/crash-log.md) 1.3): a restart if they still hold the
   start-up's magic, or the mark of a reset software asked for. The words are in the modem's SRAM, so the stage
   turns every clock gate on before it reads them, as the application does. Otherwise it drives the latch low and
   waits, feeding the watchdog, until the key is pressed. The handshake below starts only after that, not when the
   supply is connected.
4. Sets UART1 up as the loader does in its update mode (pins, clocks, 115200 8N1 at the loader's 36 MHz APB), unless
   the loader already did.
5. Offers the HR_C7000 boot ROM's handshake (`02 24 00 03`) ten times, about 50 ms apart. If `stub/stubtool.py`
   answers, it takes the stub in 256-byte blocks and starts it, exactly as the boot ROM does on a DM-32UV.
6. Otherwise jumps to the application at 0x0300D000. A UART that doesn't work skips straight to this step.

Install: write `rfoundry_db25d_install.bin` from 0x0300C000, through the loader's update mode (P1 and power) or with a
running stub (`stubtool --write-app`). The loader erases only as far as the image reaches.

The protocol and the power latch are covered by `boards/db25d/tests/bootDb25dTest.c`. The facts behind them are in
[hardware-db25d.md](../docs/spec/hardware-db25d.md) 2 and 7.

## GD-88 (`gd88/`, `gd88b/`)

Each SoC has its own vendor IAP loader below 0x0300C000 and its own program flash, with the DB25-D's layout: the stage
in the sector at 0x0300C000, the application from 0x0300D000. Both stages start with the same signature.

SoC A (`gd88/`) is the DB25-D's stage with A's pins:

1. The power latch (PTB13) high.
2. The transmitter off: PTB2, A's TX line, low.
3. The 64-bit serial output chain (PTB0 clock, PTB1 data, PTB3 latch; audio routing and the TX route) in its power-on
   state: the stage shifts out 64 zero bits and latches them. PTC20 goes low.
4. UART1 (the programming cable, PTA9 / PTA10) as the loader sets it up, then ten handshakes, then the application.

SoC B (`gd88b/`) has no cable. Its UART3 (PTA13 / PTA14) is the link to A:

1. The transmitter off: PTB20 / PTB21 (TX enables), PTB6 / PTB3 (TX tune), PTA17 / PTB10 (TX band switches) low.
2. UART3 set up at divisor 20 (112500 baud at 36 MHz, the rate of A's UART3 under A's stub), then ten handshakes
   there, then the application.
3. If B's application wrote `STAY` (0x53544159) at 0x0004FFF8 before it jumped to the stage, the stage offers for up to
   a minute (1,200 handshakes). RadioFoundry on A asks for this with `RX2_STUB` and then bridges the cable to UART3, so the host
   loads the stub into B through A ([rx2-link.md](../docs/spec/rx2-link.md) 4). The stage clears the word either way.

`boards/gd88/tests/bootGd88Test.c` covers both.

## The Cortex-M stage and FOTA install (`stage.c`, `<platform>/`)

Built for a board whose `board.mk` sets `BOOT_STAGE` to its platform, with or without `CONFIG_FOTA`
([fota.md](../docs/spec/fota.md)). Without it the stage still draws the boot screen and runs the loader on request or when
no application is whole; the application's address is the same either way.
`BOOT_SIZE` at `APP_BASE` is a whole number of flash pages, the smallest the stage fits in: 16 KB or 24 KB. The
application follows it. `pad.py` fails the build of a stage that outgrows its board's size, so a change to the shared
code must fit the smallest. The size is fixed once a radio has users, because the application moves with it.

| Platform | Flash page, program unit | Loader's stub | Sleep until a cable goes in |
|---|---|---|---|
| `gd32f30x` (GD32F30x, AT32F403A) | 8 KB (two FMC sectors, `fmc.c`), 4 bytes | the stub itself (`GD32STUB_IMAGE_MAX`, 8 KB), no power word | deep sleep, woken by an event on D+ (PA12) |

At every start the stage:

1. Starts with the stack pointer the radio's loader checks (`BOOT_SIGNATURE`), on its own SRAM at the bottom
   (`BOOT_RAM`, 64 KB; 48 KB on the GD32F30x, which also comes with 64 KB of SRAM): the words a reset keeps at the top of SRAM stay as they are. The board's `safe` hook turns the
   transmitter off before anything else, because a reset in the middle of a transmission, or pins pulled up out of
   reset, would leave it keyed until the application sets its pins.
2. Raises the clock through the board's `clock` hook, if it has one. A chip too small for the board's layout (its kept
   RAM and staging area) goes to the too-large screen of step 4 before either is read.
   With the power switch off (`switch_off`), external power alone runs the radio: the stage calls `power_off`, shows
   the charging screen and restarts once the switch has read on for 100 ms. A pending install waits for that start.
3. Runs the shared install (`core/fota/fota_stage.c`, [fota.md](../docs/spec/fota.md) 5) on the staging area and the
   application region: nothing to do, finish a swap or a copy a reset cut, count a trial start, or roll back. It feeds
   the watchdog between pages. An image the board stages in its external flash is read through the board's `image`
   hook. SHA-256 runs in software.
4. Starts the application if its vector table points into the application region and into SRAM, and the chip has the
   memory the image was built for. Vector table entries 7 and 8 carry the mark `RFAP` and the image's SRAM and flash
   needs in KB (`platform/cortexm/app_need.h`, the platform's `common.ld` `__mem_need`); the platform reads the chip's
   (`stage_mem_have`: the GD32F30x's density word; on the AT32F403A, flash from the same word and SRAM from EOPB0;
   a platform that can't tell always passes). A
   short chip gets the no-application screen with "Invalid Firmware" / "Too Large", then the loader. Otherwise it turns
   off every LED the radio's bootloader may have left lit (`leds_off`), flashes the board's no-application LED in Morse U
   (`led_no_app`) and runs the loader (`boot/loader.c`): a USB
   serial port that takes the platform's flash stub from the host (`stubtool --rfoundry-enter`) and starts it as
   RadioFoundry does, the USB device left configured for the stub to adopt. The power hold follows the switch
   (`stub_power`). With no computer for 60 s it calls `power_off`, then sleeps until a cable goes in (D+ pulled low)
   and starts over ([fota.md](../docs/spec/fota.md) 5).

A board's hooks are a `stage_board_t` (`boot/stage_board.h`) named `stage_board`, in the file `BOOT_BOARD_SRC`
names in `board.mk`; the application build leaves that file out. Every hook is optional: without the symbol the
stage stays on the reset clock, never checks the battery and never powers off. With `battery_mv`, a battery too flat
leaves a pending install for a later start, and the application starts ([fota.md](../docs/spec/fota.md) 5). A
board without a battery sets `BOOT_NO_BATTERY := y` in `board.mk`: the stage leaves out the charging
screen, the battery icons and the checks behind them, and ignores `battery_mv`, `charging` and `switch_off`. The
stage builds the platform's ADC and GPIO drivers (`adc.c`, `gpio.c`; `BOOT_STAGE` leaves out their RTOS parts) and
times their waits with the cycle counter.

### The loader on request

The application can restart into the loader, so a flash stub bigger than the application can stage (8 KB) still goes
in. The loader takes a stub into the SRAM above the stage's own (`BOOT_RAM`), up to the platform's limit (table above).
The flashing tools (`stubtool --rfoundry-enter` and the web flasher) take this route themselves when the stub is
larger than the RAM the application offers (debug link STUB INFO), and send the stub to the loader. On a build without
the loader, the radio refuses the restart, and the tools stop before sending anything.

1. The application restarts with `HAL_REBOOT_LOADER` (debug link REBOOT mode 2, `rfoundry_debug.py reboot --loader`).
   The platform writes the loader reason (`L`, [crash-log.md](../docs/spec/crash-log.md) 1.3) to the kept restart
   word.
2. The stage finishes any install first, then reads the word at `BOOT_KEPT` (board.mk, the origin of KEPT in
   memory.ld; the application's link fails when the two differ).
3. With the loader reason, the stage sets the word back to a plain software restart, then runs the loader on the
   factory screen with "Waiting for PC". A request works once.
4. `stubtool --rfoundry-enter` takes the radio from there. When 60 s pass with no byte from a computer, the stage
   restarts, and the application starts as usual.

### Screen

A board with a `panel` hook (`boot_panel_t` in `stage_board.h`) gets a screen. The stage lights the panel only when
there is something to show. Each screen is an icon, with room below for two lines of text and a progress bar. The block is
centered on the panel and scaled to it: the icon twice its 48x32 pixels on 160x128, four times on 240x320, where the text
is three times the 5x8 font. A longer line takes the biggest scale it fits at.

| State | Screen | Text | Bar |
|---|---|---|---|
| Normal start | none: the panel stays dark for the application | | |
| Install (Update, step 3) | factory | "Updating" | pages done (`fota_stage_io_t.progress`) |
| Rollback: the old image going back | factory | "Restoring" | pages done |
| Loader on request (step 3 above) | factory | "Waiting for PC" | hidden |
| No application (step 4) | no application: connect a computer | | |
| Chip smaller than the image needs (step 4) | no application: connect a computer | "Invalid Firmware" / "Too Large" | hidden |
| Switch off on external power (`switch_off`), until the switch turns on | charging | | |
| Flash stub running | factory | the host's | the host's |

```
reset ─► stage ─ install pending ──► factory "Updating" + bar ──────────────► application
           ├──── rollback ──────────► factory "Restoring" + bar ─────────────► application
           ├──── switch off ────────► charging ─ switch on ─► restart
           ├──── loader asked ──────► factory "Waiting for PC" ─ 60 s idle ─► restart
           ├──── no application ────► no application ─ unplugged idle ─► off
           ├──── chip too small ────► no application "Too Large" ─ unplugged idle ─► off
           └──── otherwise ─────────► dark ─► application
 either loader screen, or the application's stub entry ─► flash stub: the host draws on the factory screen
```

A new screen starts bare: its icon, no text, the bar hidden. The bar shows only measured progress, never time. After an
install or a rollback the stage turns the backlight off before the application starts, because the application's panel
reset shows white until its first frame. The stage's own lines and a host's go through the same TEXT command (`boot_gfx.h`), in the radio's 5x8 font, ASCII.

The stage has no translations, so its two lines are English. The drawing (`boot_gfx.c`) keeps nothing in RAM,
which lets a flash stub call the same code with the stage's RAM overwritten:

| Offset from the app base | Content |
|---|---|
| 0x40 | the table (`boot_gfx_t`): magic `BGF1`, layout, size, the stage's end, the CRC-32 of the stage from 0x50 to the end |
| 0x50 | the entry (`boot_gfx_entry_t`): checks the CRC, then runs the draw commands; answers a stub status |

`boot.ld` asserts both places. `pad.py` fills in the CRC. A new table layout takes a new magic. The stubs' DRAW op
([stub-stm32f4.md](../docs/spec/stub-stm32f4.md) 5) checks the magic and calls the entry, so a host shows the
factory screen, its status line and the bar while the stub writes. The host programs the commit sector's rest right
after erasing that sector, so the table and the entry are back in place for the rest of the write.

The icons are drawn as text in `tools/boot_glyphs.py`, which writes `boot_glyphs.inc` (`--check` in `tools/ci.sh`,
`--png F [WxH]` for a preview of every screen). Each icon is a run-length image of up to 8 colors. The font is the radio's
5x8, ASCII 0x20-0x7E.

The stage's flow is shared by every Cortex-M platform (`stage.S`, `stage.c`, `stage.ld`, `stage.mk`); a platform
gives its part in `boot/<platform>/` (`boot.c`, `stage_platform.h`, `stage.mk`, the interface in `stage_port.h`). The
flash port (`platform/cortexm/fota_iflash.c`) is shared too, over the platform's flash writer (`iflash.h`). The
page is the install's unit, and the plan holds a hash of every page in one page, so a platform's page is at least
8 KB. On a flash with ECC, a read of a page left torn by a power cut may raise an NMI; the platform's NMI handler
clears it and the read reports the page as unreadable, which the install treats as a mismatch. In the application the same port
writes the staging area only. A board whose image stages in SPI NAND reads it through `drivers/flash/nand_fota`
(`nand_fota_stage_flash`), and an ST7735 panel on a GPIO 8080 bus shares its bus code with the application
(`drivers/display/st7735/st7735_8080.inc`).

The stage holds no signature check and no delta decoder: the application verifies and applies before it hands over.
Install by cable: `rfoundry_<board>_install.bin` from `APP_BASE`. After that, `rfoundry_<board>.bin` goes over the air.
