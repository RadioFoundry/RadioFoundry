<!-- SPDX-License-Identifier: MIT -->

# STM32F4 flash stub

A small RAM monitor that installs, checks and backs up the internal flash of the STM32F405 radios behind the vendor bootloader, one image for all of them. A running RadioFoundry loads it
through the debug link ([debuglink.md](debuglink.md) 3.18) and jumps to it with no power cycle. The host then sends
the radio's board record (section 5.2), and only then can the stub write. It does for the STM32 radios what the HR_C7000 stub does for those radios (`stub/README.md`).

| Part | Where |
|---|---|
| RadioFoundry side: staging buffer, quiesce, copy, jump | `platform/stm32f4/stub_entry.c`, `hal_system_t.stub_region / enter_stub / stub_run_addr`, `board_rf_safe` in each board's `board.c` |
| The stub | `stub/stm32f4/` (`make -C stub/stm32f4` writes `build/stub-stm32f4/f4stub.bin`) |
| Its protocol engine (portable, shared with other stubs, host tested) | `stub/common/stubeng.c` (section 13), `tests/host/f4stubTest.c` |
| The STM32F4 target's facts and board record check (portable) | `stub/stm32f4/f4stub.h`, `f4stub_board.c` |
| Host tool | `stub/f4stub.py`, called by `stub/stubtool.py`; `tests/host/f4stub_wire_check.py` runs it against the real engine |
| The board profiles | each board's `board.toml` `[flash.stub]` with the SPI flash pins of its `pins.h` (`PIN_FLASH_SCK`, `_MISO`, `_MOSI`, `_CS`), its crystal and image address from `board.mk`; `tools/boards.py` derives the profile and checks it ([board-registry.md](../dev/board-registry.md)), `stub/f4stub.py` `BOARDS` reads it |
| Switch | `CONFIG_STUB_ENTRY`, on by default on every radio, with or without the debug link ([stub-entry.md](stub-entry.md)) |

Status (2026-10-25): built, host tested and run on an HR_C6000 board (section 11, with protocol 2). Protocol 4 (the board
record) and protocol 5 (the SPI flash's security registers, section 6.2) are host tested only (`tested = false` in each
board's `[flash.stub]`).

| Contents | |
|---|---|
| 1, 2 | Why a stub, feasibility and options |
| 3, 4 | Entry from RadioFoundry, USB in the stub |
| 5 | Protocol and the board record |
| 6, 7, 8, 9 | Safety rules, update order and recovery, the codec sector, backups |
| 10, 11, 12 | Size, first hardware test, open points |
| 13 | The shared engine |

## 1. Why

The bootloader route costs three things:

| Cost | With the stub |
|---|---|
| The user holds PTT + side key 1 while switching on | not needed for an update: RadioFoundry enters the stub on request |
| The image goes XOR-keyed (the key comes from the bootloader sectors or the stock firmware file the user has) | not needed: the stub writes plain bytes |
| The bootloader reads no flash, so a host can't back up or verify | the stub reads all of internal flash, CRC-checks it and compares it with a file |

## 2. Feasibility

| Question | Answer |
|---|---|
| Can code in SRAM erase and program the internal flash? | Yes. The flash interface takes sector erase and word program from any bus master once unlocked (the FLASH_KEYR key pair). Code fetched from SRAM keeps running while the flash is busy; only a flash access stalls. The stub runs entirely from SRAM, so it services USB during a 2 s erase |
| Does read protection level 1 stop it? | No. Level 1 locks flash out only while a debugger is connected, or when the chip booted from SRAM or system memory (the BOOT pins). After a normal boot from user flash, reads, erases and programs from user code are allowed, wherever that code runs. RadioFoundry enters the stub from a normal boot. Bench check: section 11, step 3 |
| Sector size | 16 KB (0-3), 64 KB (4), 128 KB (5-11). Erase is per sector, so an update rewrites whole sectors. The stub CRCs 4 KB blocks so the host can tell which sectors changed |
| Erase and program time | 128 KB: about 1 s, at most 2 s; 16 KB: at most 0.5 s; one word: 16 us, at most 100 us (data sheet, x32 parallelism, 2.7 to 3.6 V). An update erases only the sectors the image covers (at most sectors 3-9), about 1 s per 128 KB sector |
| USB | The stub carries its own polled CDC-ACM device on the OTG_FS core (section 4). It adopts the device RadioFoundry already enumerated when it can |
| RAM | RadioFoundry's 128 KB SRAM and 64 KB CCM are nearly full (86 % and 97 % on the HR_C6000 build). RadioFoundry keeps an 8 KB staging buffer for the image (switch on only). After the jump the stub owns all of SRAM |

### 2.1 Options compared

| Option | For | Against | Verdict |
|---|---|---|---|
| A. A separate stub with its own minimal USB device | Independent of RadioFoundry's state once entered; reads and writes every application sector, sector 3 included; the same model as the HR_C7000 stub, so the host tools share framing and flow | Needs its own USB code (about 2 KB); entry reaches the stub only while RadioFoundry runs | **Chosen** |
| B. The stub keeps using RadioFoundry's USB stack (TinyUSB) | No USB code in the stub | TinyUSB runs from flash, and the stub erases flash. Its state lives in SRAM the stub overwrites | Not possible as such. Option A takes the useful part: it adopts the configured device (address and endpoints) without re-enumerating |
| C. RadioFoundry writes flash itself (in-app updater, RAM-resident routine) | No second program to load | RadioFoundry runs from the sectors an update rewrites (3-9), so it can't erase them while it runs. It would have to stage the image elsewhere (the external SPI flash has room) and copy it with a RAM routine that has no USB. That copier is the stub without the host link, with less checking (no verify after the copy) | Rejected. A later "stage over the network, copy at reboot" path could reuse the stub's engine |

## 3. Entry

1. The host sends STUB INFO, BEGIN, DATA and ENTER ([debuglink.md](debuglink.md) 3.18). INFO reports the run address
   0x20000000 and the 8 KB span. The data goes into RadioFoundry's staging buffer (`stub_region`), which lies anywhere in RadioFoundry's
   `.bss`.
2. ENTER is refused with busy (3) while the radio transmits. Otherwise the reply goes out, the banner "PC Loader
   Connected" is drawn with the backlight at full (the generic entry code in `core/stubentry/stub_entry.c`, so a
   dimmed or switched-off backlight does not hide it), and `enter_stub` runs in the host link task:

| Step | Why |
|---|---|
| Note whether USB is in serial mode (`usb_device_mode`) | the handoff flag; in network mode the host bound CDC-NCM to the same endpoint numbers |
| `board_rf_safe` ([crash-log.md](crash-log.md) 8): transmitter off (the board's PA enables, band select, supply and APC DAC) | nothing transmits while the stub runs. The backlight (already at full for the banner), power latch and USB pins stay |
| `stm32_stub_image_ok` (also checked at ENTER): with the IWDG running, the image header (3.1) must say the stub feeds the IWDG, or RadioFoundry refuses it | a stub that doesn't feed the IWDG would be reset part way through a write |
| `stm32_watchdog_stretch`: the IWDG to its longest timeout (prescaler 256, reload 4095: about 32 s, at least 22 s), then a feed | the IWDG can't be stopped; the stub feeds it from here on ([watchdog.md](watchdog.md) 3.1) |
| Interrupts masked, SysTick off, every NVIC enable and pending bit cleared | the stub polls; RadioFoundry's handlers live in flash it may erase |
| DMA1 and DMA2 reset | circular I2S, SPI and ADC streams write into SRAM, where the stub is about to run |
| Copy the staging buffer to 0x20000000 (8 KB, a forward word copy) | the stub is linked there. The copy runs from flash and its stack is the task stack in CCM, so it overwrites nothing it uses. The buffer lies at or above the target, so a forward copy is safe even if they overlap |
| CONTROL = 0, r0 = flags, branch to the entry | thread mode on the main stack. The stub sets SP to the top of SRAM first |

Clocks stay as RadioFoundry set them (72 MHz, USB 48 MHz on every STM32F4 radio; the reduced clock is never active while USB is configured). GPIO levels stay, so the power latch holds. The option bytes select the software
watchdog, so the IWDG runs only when RadioFoundry started it. Once started only a reset stops it, so the
stub feeds it: first thing in `stub_main`, in `stub_ms()`, which every wait loop reads (the main loop, the flash and
SPI busy waits, the USB waits, the delays), and from the protocol engine at every request, before each erase or
program and once per 4 KB block of SUMS and READ (`stubeng_port_t.feed`). A feed does nothing while the IWDG isn't
running. The image header (3.1) says so; RadioFoundry with its IWDG running refuses a stub whose header doesn't
([watchdog.md](watchdog.md) 3.1).

Handoff flags in r0:

| Bit | Meaning |
|---|---|
| 0 | USB is RadioFoundry's configured CDC-ACM serial port: adopt it |

### 3.1 Image header

16 bytes at offset 0x10 of the image (0x20000010 once copied), right after the 12-byte entry code; the linker script
puts section `.stub_header` there and fails the build if the entry code grows past it. Little endian. One definition,
`stub/stm32f4/f4stub_header.h`, shared by the stub and RadioFoundry (`platform/stm32f4/stub_entry.c`); `f4stub.py` and the web
flasher (`f4stub.js`) read the same layout, and their self-tests check their numbers against that file.

| Offset | Size | Field | Value |
|---|---|---|---|
| 0x10 | 4 | magic | `0x48533446` (bytes `F4SH`) |
| 0x14 | 2 | layout | 1; a later layout only appends fields |
| 0x16 | 2 | size | 16 |
| 0x18 | 4 | stub version | 5 (`F4STUB_VERSION`, also in HELLO) |
| 0x1C | 4 | flags | bit 0: feeds the IWDG (`F4STUB_FLAG_FEEDS_IWDG`) |

Versions: 1 the first stub, 2 the SPI flash, 3 the header and the IWDG feeds (`F4STUB_VERSION_FEEDS_IWDG`), 4 the
shared engine with CONFIG and the board record (section 5), 5 the SPI flash's security registers (SREAD, SWRITE). Stubs
before version 3 have no header: those bytes are code. While its IWDG runs, RadioFoundry enters a stub only when all three hold:
the magic, a version of at least 3 and the feed flag (`f4stub_image_ok`). Otherwise ENTER is refused with reason 1
([debuglink.md](debuglink.md) 3.18). With the IWDG not running any stub is entered. `stubtool.py --rfoundry-enter` and the
web flasher print the version from the header before they send the image.

## 4. USB in the stub

A CDC-ACM device on the OTG_FS core in slave mode (no DMA, no interrupt line): bulk OUT 0x01 and IN 0x81 (64 bytes),
interrupt IN 0x82 (8 bytes), VID 0x1FC9, PID 0x0094, the serial number RadioFoundry uses (the 96-bit UID in hex, lowest byte
first), product "RadioFoundry flash stub".

| Start | When | What the host sees |
|---|---|---|
| Adopt | flag bit 0 set, the device has an address, and endpoints 1 IN and OUT are active | nothing: the same port keeps working. An IN transfer TinyUSB left open is cut off and the FIFOs flushed |
| Enumerate again | otherwise | the port disappears for about 0.1 s and comes back with the same IDs and serial number (on macOS the same `/dev/cu.usbmodem…` name) |

After a fresh enumeration Linux may give the port the next number (`/dev/ttyACM1`) while it still holds the old name.
`stubtool.py` waits up to 20 s for the stub. It tries the port name it was given for the first 10 s (a `/dev/serial/by-path/…`
name stays valid across this). After that it also tries a port with the stub's USB ID, taken only from the same USB
location as the port RadioFoundry was on, or, if the location is unknown, the one port with RadioFoundry's serial number or USB ID. Two
candidates are never guessed between: it stops and says so.

The stub handles a bus reset at any time, so a host that resets the port gets a fresh enumeration. FIFO RAM in cold
start: RX 128 words, EP0 TX 16, EP1 TX 64, EP2 TX 16. A transfer that ends on a full 64-byte packet gets a
zero-length packet after it. HELLO's flags byte says which start happened.

None of this is a board fact. OTG_FS on PA11 / PA12 is the STM32F405's only full speed port, and RadioFoundry has set its
pins up before the jump. Every STM32F4 radio runs it with VBUS sensing off and gives RadioFoundry's serial number from the UID, so the stub carries no USB settings per radio.

Web Serial note: after a re-enumeration the page has to reopen the port. Chrome keeps the permission for the same
USB IDs and serial number, so `navigator.serial.getPorts()` returns it without a new prompt.

## 5. Protocol

The HR_C7000 stub's framing, unchanged, so the host tools share it:

| Direction | Bytes |
|---|---|
| request | `02` op, length u16, sum u8, `03`, payload |
| reply | `02` status, length u16, sum u8, `03`, payload |

All numbers are big endian (as in the HR_C7000 stub; the debug link is little endian). The sum is the low byte of the
payload's byte sum. USB has its own CRC per packet; every flash block also carries a CRC-32. A request that stops
arriving for 200 ms is dropped. The largest payload is 4104 bytes (`STUBENG_MAX_PAYLOAD`).

| Op | Name | Request | Reply |
|---|---|---|---|
| `01` | HELLO | none | `F4STUB`, version u8 (5), max payload u16, flash KB u16, RDP byte u8, flags u8 (bit 0: USB adopted, bit 7: configured), application base u32 (from the board record; 0 before one), SPI flash size u32 (0: none configured or no chip answered), its JEDEC ID (3 bytes), board id u8 (0 before a record), record length u8, the record (the echo, section 5.2). Versions 2 and 3 stopped after the JEDEC ID and always reported 0x0800C000; version 1 stopped after the application base |
| `02` | PEEK | addr u32, n u16 (1 to max) | n bytes. Allowed: flash, 0x1FFF0000-0x1FFF7A2F (system memory, OTP, UID, flash size), option bytes 0x1FFFC000-0x1FFFC00F, SRAM, CCM. Peripherals are refused |
| `07` | SUMS | addr u32 (4 KB aligned), count u16 (1 to 820), memory u8 (optional: 0 internal flash, the default; 1 SPI flash, addresses from 0) | count x (CRC-32 u32, blank u8) |
| `09` | READ | addr u32 (4 KB aligned), count u8 (1 to 255), compress u8, memory u8 (optional, as SUMS) | count frames, one per 4 KB block: CRC-32 u32, method u8 (0 raw, 1 LZ4, 2 blank), length u16, data. This stub doesn't compress: a compress request is answered raw. The NAND stubs send LZ4 when compress is 1 and the block shrinks ([stub-gd32f30x.md](stub-gd32f30x.md) 5) |
| `0D` | RESET | magic u32 | OK, then a system reset once the reply has left. It first writes RadioFoundry's restart-cause mark (`F4STUB_SOFT_MARK_ADDR`, [crash-log.md](crash-log.md) 1.3), so RadioFoundry reports a software restart |
| `10` | ERASE | sector u8, magic u32; or sector u16 (big endian), magic u32 for a map of more than 256 sectors | OK once erased |
| `11` | PROGRAM | addr u32 (word aligned), 4 to 4096 bytes (whole words) | OK once programmed and read back |
| `12` | XERASE | addr u32 (a 4 KB SPI flash sector), magic u32 | OK once erased |
| `13` | XPROGRAM | addr u32, 1 to 4096 bytes inside one 4 KB SPI flash sector | OK once programmed and read back |
| `14` | CONFIG | the board record (24 bytes, section 5.2) | OK once checked and applied (SPI bus set up, chip woken). A refused record answers `0D` and leaves the stub unconfigured, even if an earlier record was in force |
| `15` | SREAD | reg u8: 0 status register 2 only, 1-3 a security register | status register 2 u8; for reg 1-3 then CRC-32 u32 of the register and its 256 bytes (section 6.2). Version 5 |
| `17` | DRAW | the BL2's draw commands ([boot/boot_gfx.h](../../boot/boot_gfx.h)) | Calls the drawing in the BL2 at the application base, when one is there: its table's magic at base + 0x40, its entry at base + 0x50, which checks the stage's CRC before it draws. A host switches to the factory screen (SCREEN 4) and writes its status (TEXT) and progress (BAR). `05` drawn; `0D` a command refused; `0F` no BL2 (an application or blank flash there, or no board record yet) or its CRC differs. A stub without the op answers `0B`: the host shows no screen. A DRAW without a clean reply costs only that draw: the host waits for the stub to answer HELLO again, then goes on with the install |
| `16` | SWRITE | reg u8 (1-3), magic u32, 256 bytes | OK once the register is erased, programmed and read back equal; `0F` when its lock bit is set; `10` when it reads back different (section 6.2). Version 5 |

The magic is `0x46345342` ("F4SB").

| Status | Meaning |
|---|---|
| `05` | OK |
| `0A` | bad request sum: send again |
| `0B` | unknown op |
| `0D` | bad argument: length, alignment or range; SREAD / SWRITE with no SPI flash or one of another maker |
| `0E` | payload longer than the maximum |
| `0F` | refused by a safety rule (section 6) |
| `10` | flash error: the controller flagged one, the read-back differs, or the SPI flash stayed busy |
| `11` | not configured: ERASE, PROGRAM, XERASE, XPROGRAM and SWRITE before a board record was accepted |

### 5.1 Shared with the HR_C7000 stub, and what differs

| Item | Same | Different |
|---|---|---|
| Framing, status OK / BADSUM / BADOP / TOOLONG | yes | |
| HELLO | the 6-byte magic, version, max payload at the same offsets | magic `F4STUB` instead of `C7STUB`; bytes 9-16 hold flash size, RDP, flags and the application base |
| PEEK | layout | refuses peripherals |
| SUMS, READ | the reply records, 4 KB units | the request is a flash address, not an SPI controller, chip select and offset |
| Writes | | the HR_C7000 stub passes SPI commands through (write enable, sector erase, page program); this one has ERASE and PROGRAM for the internal flash, with the rules in section 6 |
| Baud rate, LED, CALL | | not present (USB) |
| The SPI flash | | a memory byte on SUMS and READ, XERASE / XPROGRAM, and SREAD / SWRITE for its security registers, instead of the HR_C7000 stub's SPI pass-through. The stub drives the chip itself |
| Entry | the debug link STUB command and its magic `C7SB` | the platform copies the image to its run address; INFO reports the run address |
| Board configuration | a CONFIG after HELLO, echoed by the next HELLO; no writes before it | op `14` (the HR_C7000's `0D` is RESET here), and the record holds the SPI flash wiring and the bootloader's end instead of clocks and power pins |
| Transport | | USB CDC-ACM instead of a UART at 115200 |

### 5.2 The board record

The stub image is the same for every radio; what differs goes in a 24-byte record the host sends with CONFIG (layout
in `stub/stm32f4/f4stub.h`, the values from the board registry, read into `stub/f4stub.py` `BOARDS`). The host picks the profile from the running RadioFoundry's
VERSION `board=` (or `--board`), sends it, reads HELLO again and checks that the echo is byte for byte what it sent and
that the application base is the board's (its `APP_BASE`, the record's bootloader end). Only then does it write.

| Bytes | Field | Checked by the stub |
|---|---|---|
| 0 | board id (`[flash.stub]` `id`, unique among the STM32F4 boards) | not 0 |
| 1 | layout, 1 | equal |
| 2 | SPI flash bus: 0 none, 1-3 SPI1-SPI3 | at most 3 |
| 3 | SPI mode, CPOL << 1 \| CPHA | at most 3 |
| 4-7 | crystal (HSE) Hz | 4 to 26 MHz |
| 8-11 | application base: the end of the bootloader, the commit word | a sector start, not sector 0, at or above 0x08004000 (the engine) |
| 12-15 | fastest SPI clock, Hz | at least 100 kHz |
| 16-18 | SCK, MISO, MOSI pins: port << 4 \| pin (port A = 0 to I = 8) | ports A-I |
| 19 | their alternate function | at most 15 |
| 20 | flash chip select pin | ports A-I, none of the other pins |
| 21-22 | other chip selects on the bus, held high (0xFF: none) | ports A-I or 0xFF |
| 23 | 0 | equal |

Where each field comes from:

| Field | Source |
|---|---|
| board id | `[flash.stub]` `id` |
| bus, mode, fastest clock | `[flash.stub]` `spi = { bus, mode, hz }` |
| SCK, MISO, MOSI, chip select | `pins.h` `PIN_FLASH_SCK`, `PIN_FLASH_MISO`, `PIN_FLASH_MOSI`, `PIN_FLASH_CS` |
| alternate function | the bus: `platform/stm32f4/platform.toml` `board_stub.spi_af` (AF5 for SPI1 and SPI2, AF6 for SPI3) |
| held high | `[flash.stub]` `idle_cs`: `pins.h` names, at most two |
| crystal | `board.mk` `HSE_VALUE` |
| application base | `board.mk` `APP_BASE` |

`tools/boards.py get <board> flash.stub` prints a board's values; the radio's hardware page says where they come
from. The crystal only sets the stub's own timing (time-outs, the 200 ms idle rule): the stub reads the clock tree RadioFoundry
left and needs the HSE to turn it into Hz. Until a record arrives it assumes 8 MHz.

The record matters most on a radio whose flash is not on the SPI1 wiring a protocol 2 stub had built in
(`stub/f4stub.py` `V2_WIRING`): there those pins may reach another chip, and a stub with that wiring built in would
send flash commands to it. A stub before protocol 4 serves only a board whose record matches `V2_WIRING`.

`tools/boards.py check` holds each profile to the board's sources: every pin it names must be in `pins.h` in the
`GPIOx, GPIO_PIN_n` form, the bus must have an alternate function, and the crystal must be set.

#### Why the host sends the record

The other way considered: RadioFoundry passes a pointer to a board record in a register at the jump, as it passes the USB flag.

| | Host CONFIG (chosen) | Record from RadioFoundry at the hand-over |
|---|---|---|
| Entry routes | every one: RadioFoundry's hand-over, `--attach` to a running stub, any later route that has no RadioFoundry behind it (a bootloader or ROM loader, as the K22F radios may need) | only RadioFoundry's hand-over |
| Where the facts live | one place on the host, next to the flash maps the host already keeps per radio (`BOARDS`), checked against the board sources by a host test | in every board's firmware; a fix needs a new RadioFoundry build in the radio first |
| Radios in the field | a RadioFoundry build already running with `CONFIG_STUB_ENTRY` serves a new stub unchanged | each needs a RadioFoundry update before the new stub can serve it |
| Lifetime | the record is in the stub's own RAM | RadioFoundry's RAM and flash are what the stub overwrites and erases; the record would have to be copied before the first write |
| Mistakes | the host checks the echo before any write; a wrong or missing record means no writes, not a wrong write | the stub would trust whatever the register held |

The HR_C7000 stub made the same choice.

`stubtool.Radio` holds the shared parts (frames, retries, the debug link loader, the READ record decoder) and
`f4stub.F4Radio` subclasses it. The web flasher splits the same way: `f4stub.js` extends `stub.js`, and the flasher
updates and backs up a radio running RadioFoundry with stub entry through it ([website.md](../dev/website.md)). It sends the
records `config_record()` makes, carried in the site's `data/flash-boards.json`, and builds none itself.

## 6. Safety rules

The stub enforces these, so a host bug can't break them:

| Rule | Effect |
|---|---|
| Nothing is erased or programmed before a board record is accepted (status `11`) | a host that skipped CONFIG, or sent a record the stub refused, writes nothing |
| Nothing below the record's application base is erased or programmed; no record can put that base in sector 0, below 0x08004000 or off a sector start | the bootloader's sectors below the board's `APP_BASE` (sectors 0-2 under 0x0800C000, 0-1 under 0x08008000) always survive |
| Nothing writes FLASH_OPTCR or its key | RDP and write protection never change |
| The interlock: ERASE of any sector but the one holding the application base (the commit sector), and PROGRAM of anything outside it, need the word at the application base to read 0xFFFFFFFF | while any application sector is half written, the application looks invalid to the bootloader (section 7) |
| PROGRAM only goes to words that read erased; nothing is written if one doesn't | no silent AND with old data |
| Every programmed word is read back | a weak cell shows up as status `10` |
| ERASE and RESET carry the magic | a stray frame can't erase or reset |
| Caches and prefetch are off | reads after an erase or program see the flash, not a stale cache line |
| XERASE carries the magic; XPROGRAM only goes to bytes that read erased, inside one 4 KB sector, and every byte is read back | the same rules as the internal flash. The SPI flash holds no code, so there is no interlock: what goes there (a backup put back, a codeplug) is the host's choice |
| Nothing writes an SPI flash status register (0x01, 0x31, 0x11 are never sent) | the security register lock bits (LB1-LB3), which are one-time, can't be set |
| SWRITE carries the magic, is refused while the register's lock bit reads set, and is read back; SREAD and SWRITE are sent only to a chip whose JEDEC manufacturer is Winbond (0xEF) | a locked register is never erased; another maker's chip never sees these opcodes (section 6.2) |

### 6.1 The SPI flash

The wiring comes from the board record (section 5.2). At CONFIG the stub drives the chip select and the held-high
pins high as outputs, puts SCK, MISO and MOSI on their alternate function, and sets the SPI block up from scratch
(master, the record's mode, DMA requests off) at the slowest prescaler at or under the record's rate, from the APB
clock of that block (APB2 for SPI1, APB1 for SPI2 and SPI3). It wakes the chip (0xAB), reads its JEDEC ID (0x9F),
takes the size from the ID's capacity byte, up to 16 MB (3 address bytes), and waits while the chip reports busy, in
case RadioFoundry handed over during an erase. Reads use 0x03, erases 0x20 (4 KB), programs 0x02 in pages, each behind write enable (0x06) with
the status register (0x05) polled. A chip that doesn't answer gives size 0, and every SPI request is then refused.

On an HR_C6000 board on the bench (2026-10-16): JEDEC `ef4018`, the whole 16 MB read in 59 s (about 280 KB/s) and verified, and a
pattern written to a blank sector, read back and erased again, after which the whole chip matched the first read.

### 6.2 The security registers

The SPI NOR flash has three 256-byte security registers outside its main array, at addresses 0x001000, 0x002000 and
0x003000 of their own address space. Some radios keep their factory calibration and flags there (each radio's hardware
page says which; [feature-matrix.md](../feature-matrix.md)). The commands are the W25Q128 data sheet's:

| Command | Use |
|---|---|
| 0x35 | read status register 2: LB1-LB3 at bits 3-5 (0x08, 0x10, 0x20) |
| 0x48 | read a register: 3 address bytes, 1 dummy byte, then the data |
| 0x44 | erase a register: 3 address bytes, behind write enable (0x06), busy polled (0x05) |
| 0x42 | program a register: 3 address bytes and 256 bytes (one page), behind write enable, busy polled |

LB1-LB3 are one-time: once set, the register is read only for good. The stub sends no status register write (0x01,
0x31, 0x11), so it can't set them. SREAD reads status register 2 first and answers it with every reply, so the host can
show the lock state. SWRITE reads it, refuses a register whose bit is set (status `0F`), then erases, programs and reads
the register back. A chip that doesn't answer reads 0xFF, every lock bit set, and every SWRITE is refused.

These opcodes are Winbond's (JEDEC manufacturer 0xEF, the CONFIG ID). Other makers use other commands for their OTP
areas, and some give 0x35 another meaning (a mode switch), so for any other manufacturer SREAD and SWRITE answer `0D`
before the chip sees anything.

The host (`stubtool.py --secreg FILE`) reads all three into 768 bytes, each checked by its CRC-32, and prints the lock
bits. `--write-secreg FILE --confirm-secreg` refuses a file that isn't 768 bytes, reads the registers, writes only the
ones that differ, refuses before sending anything when one of those is locked, saves the old 768 bytes to
`--backup-dir` (never inside a work tree), and reads all three again at the end. Power lost between a register's erase
and its program leaves it erased: the saved file puts it back.

## 7. Update order and recovery

The commit sector is the one the board's application base starts: sector 3 for 0x0800C000, sector 2 for 0x08008000
(`commit_sector()` in `f4stub.py`, `commitSector()` in `f4stub.js`). The bootloader stays in DFU mode when the
application's initial stack pointer, the first word there, fails `(SP & 0x2FFE0000) == 0x20000000`; an erased word
does. The host uses that word as the commit flag:

1. HELLO; the board from the radio's VERSION reply before the entry.
2. SUMS over every sector that holds firmware-owned flash; plan the new content (section 8). Stop if nothing changed.
3. Save any sector that also holds bytes the firmware doesn't own (an HR_C5000 board's sector 6) to a file outside git.
   Then the link check (below), once per session.
4. ERASE the commit sector. From here on the bootloader stays in DFU at every power-on.
5. ERASE and PROGRAM every other changed sector (4 KB pieces, blank pieces skipped).
6. PROGRAM the commit sector from the application base + 4.
7. SUMS over everything written, with the first word expected erased.
8. PROGRAM the first word (the commit). SUMS of its block.
9. RESET, or leave it to a power cycle.

| Interrupted at | Next power-on | Recovery |
|---|---|---|
| before step 4 | RadioFoundry as before | none needed |
| steps 4 to 8, radio still on | the stub still runs and holds the power latch | the same command again, which attaches to the stub and carries on |
| steps 4 to 8, radio switched off | the bootloader in DFU, with no keys held | an install in update mode (the radio's Installing section in the user guide) |
| after step 8 | the new RadioFoundry | none needed |

The bootloader (the sectors below the application base) is never touched, so the bootloader route always stays.

Progress (the tool's and the BL2's bar) counts the bytes programmed, so it moves evenly on chips with large sectors.

### On a radio with a BL2

A board with a BL2 holds two images, each started by the one before it: the BL2, started by the radio's bootloader,
and the application behind it, started by the BL2. A missing application leaves the BL2's loader; a missing BL2
leaves only the radio's update mode. When the radio already holds a BL2, the install writes them as two parts, each
with steps 4 to 8 and its own commit word, with the stub's base (CONFIG) at that part's start:

| Part | Base | Written | Screen |
|---|---|---|---|
| The BL2 | the board's application base | first, and only when the image's BL2 differs | none: its code is being rewritten |
| The application | behind the BL2 | then | the BL2's bar, by the percent |

The BL2 goes first because of the stage ABI (`FOTA_STAGE_ABI` in `core/fota/fota_format.h`): an application names
the oldest BL2 it works with, so a BL2 runs every older application, while an older BL2 may not run a newer one. A
stop between the two parts leaves the old application under the new BL2, both committed, and the next install writes
the application alone. A stop in the application's part leaves the BL2 whole, and the BL2 starts its loader. Only a
stop in the BL2's own sectors leaves the radio without a starter. A radio that holds no BL2 (a first install, or a stop in the BL2's
sectors) takes the image as one part, as above, with no screen. Each DRAW while the base is the application's sets
the board's own record for that one request, because the stub finds the screen at its base.

On the bench, a host USB controller fault at step 5 dropped the link and the radio came back in DFU (the stub reset,
nothing committed). The host reports any failure from step 4 on as one error (`UncommittedError` in `f4stub.py`): the
step reached, the cause, that the radio now starts in DFU, and both ways to finish. A failure once the commit word was
sent says instead that the word may already be written, so the radio may start either way. A write that stalled keeps
its cable advice in the cause, and a stop by hand prints the same note before the tool exits. A script that drives
`stubtool.py` must stop on its exit code: a reset, a version read or a cleanup after a failed write hides this state.

**Link check.** Before its first erase in a session the host sends full-size frames to the stub (an op no stub takes,
refused with BADOP once its checksum checked out) and streams reads of the bootloader (never erased, so full
blocks on a rerun too) back, each checked by CRC-32: two rounds or 256 KB on the cable, whichever is more, but never
past 5 s once the first round is done. A damaged frame either way, a CRC that doesn't match or more than one lost
reply stops the install with nothing erased or written, and the message names the cable: plug the radio straight into
the computer, with no USB extension cable or hub. On the radio's own USB port the web flasher
reads in short replies instead (below). The check is shared with the HR_C7000 stub (`stubtool.check_link`,
`stub.js` `checkLink`).

**Short replies.** A browser on macOS opens a serial port so that a received 0xFF is stored as two bytes, and the port's
input queue holds 1024 bytes. When a reply fills the queue, the rest of the reply is lost, whether or not it is
compressed. On the radio's own USB port the web flasher therefore asks for at most 96 blocks per SUMS and does the link
check with PEEKs of 480 bytes, one at a time, and checks each block against SUMS. The link check asks once for each, so
a second lost reply stops the install there too. A read of the internal flash starts with READ, and changes to such
PEEKs for the rest of the session after the first reply cut short. PEEK doesn't reach the SPI flash, so READ goes on
there. Reads from RadioFoundry itself follow the same rule (`link.js` `cpsRead`, `readMem`). A codeplug reply names no
address, so after a reply cut short or a retry the page waits until the line is quiet before the next request.

**Carrying on.** The stub runs from RAM and holds the power latch, and a lost link doesn't reset the stub, so a link
fault after the first erase is not the end. The host reconnects (HELLO, or the port that came back) and runs the same
write again: the first run's plan stays (a sector the stop left erased would read wrong, so the bytes kept from a shared
sector come from that plan), only the sectors that still differ by SUMS are written, and the commit word stays last.
Three tries in all, and a reconnect that fails uses one (`stubtool.keep_installing`, `stub.js` `keepWriting`). A
reconnect waits up to 20 s for the port and a HELLO, with growing pauses, and opens a port that went away again. A
rerun that finds every sector already matching checks the commit, ends the install as a commit would (the marker
removed, the radio complete again) and reports the install as already complete.

| Failure | Retried |
|---|---|
| A link fault (port gone, a frame lost or damaged, no clean reply) after this install's first erase | yes |
| A fault of the tool or the web page itself (a `TypeError`, any error that is not the link's own) | no |
| A refusal (wrong image or radio, a protected or codec sector, no board record), at any time | no, passed on with its own text, plus the no-firmware note on a radio that may have no complete firmware |
| Anything else on a radio that may have no complete firmware | no, reported as an uncommitted install |

After the last try the message says the radio has no complete firmware, not to switch the radio off, and to run the same
command again. A rerun finds no debug link and sends a HELLO on the same port, with no port search (one short
HELLO over USB; over a serial cable one at each rate an earlier run may have raised the link to): a stub that answers is taken over when the board in its record is the one `--board` names (another board is refused before
anything is sent), and `rfoundry flash` takes the stub route. The rerun needs no `--board`: with the debug link silent,
one HELLO at the port's present rate tells the kinds of stub apart (`F4STUB`, `C7STUB` at the start of the reply), so
the STM32 side serves the STM32 stub, and the radio comes from the board in the stub's record, else from the board
name the image carries. A port where nothing answers gets a message for its kind: the radio's USB port (no UART, no
rate) or a programming cable. Whether the flash may be incomplete is read from the
radio at the start of each run, before any step of the write that can fail, never from a stub found running: a commit
word that reads erased counts as a stopped install, and so does an erase sent since. A state read that fails leaves
the fact unchanged: only an erase the tool sent makes a radio maybe incomplete. Once the commit word is written and
verified the radio is complete again, so a restart that then loses the link does not report missing firmware. Every
message and every way out of the loader (every `--boot`, the restarts of the web flasher)
decides from this one fact (`may_be_incomplete`, `Stub.mayBeIncomplete`). Then a failed link check is no "nothing was
erased" message, and nothing restarts the radio until the commit word is written. A commit word that can't be read
refuses the restart too. A link check that fails at a raised rate runs again at the home rate, on a rerun as on a
first install. A link check that fails with nothing erased restarts the radio into its unchanged firmware (`stubtool`,
`rfoundry flash`, the web flasher). A verified install whose restart fails before the reset goes out is done: the
message says the install is complete and verified and to turn the radio off and on, and the command exits 0. Ctrl-C
past the first erase prints the same no-firmware note. The web flasher keeps the stub running on such a failure and offers Try Again, which reconnects to the loader's
port first. A page reloaded or opened in a new tab finds the stub as the rerun does: when the debug link stays silent
on the current firmware step, one HELLO on the same port, a stub serving another radio refused. The page then reads
the codec descriptor through the stub (else checks the codec windows), so the install keeps or moves the codec as for
a radio that answered and the codec guard still applies, and offers Continue, plus Restart Radio when the commit word
is in. Continue takes the stub over again and installs the plain build. The update task's connect step does the same
before it knows the radio: it takes a stub serving any radio, the board id in the stub's record names the radio, and a
stub with no record is refused with the way on (the install task, where the radio is picked first). The radio's build
is unknown then, so the update goes through the build step.
On a radio the page installs on through the radio's update mode only (the GD32F30x and AT32F43x radios), the update
task doesn't install through the loader: complete firmware is restarted, and an install that stopped part way gets the
steps into update mode.

**Saved sectors on a new command.** A copy saved in step 3 is named for the board, the chip's unique ID (12 bytes at
0x1FFF7A10) and the sector, and never overwritten. Before the first erase the host writes an install marker beside the copy
(`<board>_<uid>_install.json`, the copies this install saved) and removes the marker once the commit word verifies. A
new command on an uncommitted radio takes a shared sector's bytes from the copy the marker names, and only when the
flash differs from that copy in erased bytes alone. Without a marker, a copy for this radio that the flash would match
is not taken by date: the host refuses before any erase and asks for the right file (`--kept FILE`). A `--kept` file
named for another radio or sector is refused, and a `--kept` file that is not there is refused before anything is sent. The web flasher, which can't read the downloaded copy back, refuses to
write over a shared sector on an uncommitted radio until the copy is picked.
The radio's screen shows "Do Not Power Off" / "Exit with the PC" while the stub runs.

A request in steps 5 and 6 that gets no clean reply (lost, cut or damaged, not a refusal) is not the end of the
install. The stub may have done it, and a PROGRAM over bytes already written is refused (not blank), so the host
waits 300 ms, drops what came late, checks the stub answers HELLO, and erases and programs that whole sector once more.
For step 8 it reads the first word back: still erased, it programs it again; written, the block's SUMS decides. A
second failure in the same sector ends the install as above. On the bench the first PROGRAM after an erase went
unanswered on two runs in a row, and the third run went through.

HR_C5000 boards, and a board whose bootloader isn't a DFU one (its `board.toml` `[flash.stub]` says so): whether the
bootloader checks the stack pointer the same way is **unverified**. If it does not, an interrupted update makes the
radio jump to an erased vector. The power-on key combination still reaches the bootloader's update mode, so recovery
is the same with the keys held.

## 8. The codec and the other bytes in a sector

The host knows which flash the firmware owns (`f4stub.BOARDS`, from the board registry: the linker script's application region):

| Radio | Owned | Sectors touched by an update | Codec |
|---|---|---|---|
| HR_C6000 boards | the application base to 0x080BFFFF (sectors 3-9, or 2-9 from 0x08008000) | those of them the image covers | sectors 10 and 11: written only from an image merged with the codec, otherwise never erased, so the installed codec stays (rfoundry's keep mode) |
| HR_C5000 boards | 0x0800C000-0x080DFFFF (sectors 3-10) | those of 3-10 the image covers | sector 11: written only from an image merged with the codec, otherwise never erased |

Inside an owned range, bytes past the image end become 0xFF, so an older, longer build leaves nothing behind. An image
merged with the codec (`rfoundry_<board>_codec.bin`) runs to the end of flash; the tool splits it into the application and
the codec sectors and writes both whole ([codec-placement.md](codec-placement.md), "STM32 radios"). Any other image
that reaches outside the owned range (the wrong board) is refused before anything is erased.

When a board's owned range grows into sectors an earlier layout gave the codec, a plain image would erase the codec.
Before it erases anything for an image without the codec, the tool reads the descriptor at the end of flash: if a
window it names lies in a sector the plan erases, it refuses and writes nothing. Since nothing was erased, the tool
then resets the radio out of the stub (it starts its firmware as before) and prints the command that leaves the stub
by hand, `stubtool.py PORT --attach --board <id> --boot reset`, for a reset that did not get through; the web
flasher restarts the radio the same way. The image merged with the codec in the new layout is what moves it ([codec-placement.md](codec-placement.md), "Moving to a new layout").

No radio shares a sector between the firmware and the codec. The rule for one that would stays in the code: a sector
that is rewritten and holds bytes the firmware doesn't own is read back and written again with those bytes unchanged.

The stub only runs on a radio that already runs RadioFoundry. A first install, on a radio still on its original firmware, goes through
the bootloader with rfoundry's merge mode.

## 9. Backups and read protection

| Case | What the stub gives |
|---|---|
| A radio running RadioFoundry with `CONFIG_STUB_ENTRY` | a full 1 MB internal flash image (bootloader, RadioFoundry, codec) and the whole external SPI flash (16 MB: codeplug, calibration), every block CRC checked, with no button press. The SPI flash can be written back the same way |
| A radio on its original firmware | nothing yet. It can't run our code without the bootloader, and the bootloader reads no flash. A first install still goes through the bootloader, blind |
| After the first install | everything above. The bootloader and the codec that came with the radio can be saved before any later update |

So the stub buys updates and post-install backups. It does not buy a pre-install backup of a radio on its original firmware. A dump
holds the proprietary bootloader and codec: the tool refuses to write one inside a git work tree, and dumps are
never committed.

## 10. Size and cost

| Item | Size |
|---|---|
| Stub image | 8,072 bytes (limit 8 KB, RadioFoundry's staging buffer, asserted by `f4stub.ld`). Built with link-time optimization (`-flto`): without it, protocol 5 is about 8,500 bytes |
| Stub RAM after the jump | 28.6 KB of SRAM (image, engine buffers, 8 KB receive ring), then the stack: at least 4 KB is left for it (asserted by `f4stub.ld`); the deepest call chain needs under 1 KB (`-fstack-usage`) |
| RadioFoundry with `CONFIG_STUB_ENTRY=y`, HR_C6000 board | the STUB state machine, the entry and the banner text, all in sectors 3-9 (720 KB); +8 KB of SRAM (the staging buffer): RAM 95.4 % used, the default build |
| RadioFoundry with `CONFIG_STUB_ENTRY=y`, HR_C5000 board | the same code, in an application area of 848 KB (the default image is 465,912 bytes). The switch fits with no other switch off |
| RadioFoundry with the switch off | no change: the same image, byte for byte in size |

The switch is on by default. The command hands the whole SoC to whatever image the host sends, guarded by the magic,
the length and the CRC-32; a signed or hash-pinned stub would close that (section 12).

## 11. First hardware test (HR_C6000 board)

Nothing below transmits. Build, then flash once through the bootloader:

```
make BOARD=<id> CONFIG_STUB_ENTRY=y -j8
make -C stub/stm32f4
python3 tools/release.py --board <id> --version v0.0.0-stub --out build/dist
(radio in the bootloader: PTT + side key 1 at power-on)
cd tools/rfoundry && python3 -m rfoundry flash ../../build/dist/rfoundry-<id>-v0.0.0-stub.bin --yes   (key or --stock as usual)
```

Then, with RadioFoundry running (PORT is its USB serial port, `/dev/cu.usbmodem…` on macOS):

| Step | Command | Pass |
|---|---|---|
| 1 | `python3 tools/rfoundry_debug.py version` | `board=` the radio's name, `git=` the build just flashed |
| 2 | `python3 stub/stubtool.py PORT --rfoundry-enter --peek 0x08000000:64` | "STM32F4 stub v4: 1024 KB flash, RDP byte 0x55, not configured yet, USB adopted from RadioFoundry" (or "enumerated again"), "stub configured for <radio name>: SPI flash 16384 KB (JEDEC ef4018)", then 64 bytes; the screen shows "Do Not Power Off" |
| 3 | the same output | the bytes are the bootloader's vector table (not all 00 or FF): CPU reads from SRAM work at RDP 1 |
| 4 | `python3 stub/stubtool.py PORT --attach --board <id> --progmem ~/flash.bin` | 1 MB, sha256 printed |
| 5 | `python3 stub/stubtool.py PORT --attach --board <id> --verify-progmem ~/flash.bin` | identical |
| 6 | `python3 stub/stubtool.py PORT --attach --board <id> --write-app build/<id>/rfoundry_<id>.bin` | "0 sector(s) written", every sector unchanged (the build already in the radio) |
| 7 | rebuild with a visible change (another `RFOUNDRY_VERSION=`), then step 6 again | sectors 3 and the changed ones written, verified |
| 8 | `python3 stub/stubtool.py PORT --attach --board <id> --boot reset` | RadioFoundry starts; `rfoundry_debug.py version` shows the new `git=` |
| 9 | `python3 stub/stubtool.py PORT --rfoundry-enter --write-app ...` with yet another build, USB unplugged during the write, then a power cycle | the radio comes up in the bootloader with no keys held; rfoundry restores it |
| 10 | `rfoundry_debug.py radio usb network`, then `python3 stub/stubtool.py udp:RADIO_IP --rfoundry-enter --peek 0x08000000:64` | the hand-over goes over UDP; the stub comes up as a serial port (`--stub-port`, default the one 1FC9:0094 port) and answers |
| 11 | `python3 stub/stubtool.py PORT --rfoundry-enter --q128 ~/spi.bin`, then `--attach --board <id> --verify-q128 ~/spi.bin` | "SPI flash 16384 KB (JEDEC …)" in the "configured" line; 16 MB read, identical |
| 12 | write a pattern to a blank 4 KB sector with `--write-q128 pat.bin --q128-range ADDR:ADDR+0x1000`, read it back, write 0xFF back the same way, then `--verify-q128 ~/spi.bin` | 1 sector written each time; the pattern reads back; the whole chip matches the first read; RadioFoundry starts with its codeplug |

Steps 4 and 5 write the dump outside the repository. Step 9 needs rfoundry and the stock firmware file at hand. The HIL suite
can gain a test for steps 2 and 3 (opt-in, reads only).

Results on an HR_C6000 board (2026-10-16, RDP level 1): steps 1 to 8 and 10 to 12 pass. The stub reads the bootloader's
vector table from SRAM (so code running from RAM reads flash at RDP 1), a 1 MB read takes 2 s and matches the image
flashed through the bootloader, an unchanged image writes 0 sectors, a changed one writes 5 sectors in 8 s, and the
codec sectors stay (the radio still finds its codec). Step 9 is still to do.

## 12. Open points

- Step 9 of section 11 (an interrupted write and the recovery) on hardware.
- Protocol 4 (the board record) on hardware: section 11 again on an HR_C6000 board.
- HR_C5000 boards: the bootloader's stack pointer check, and the stub on a real radio.
- rfoundry: use the stub when the radio runs a `CONFIG_STUB_ENTRY` build, with the bootloader as the fallback.
- Release use: pin the stub image (the radio could refuse a stub whose SHA-256 is not built in), then turn the switch on
  by default.

## 13. The shared engine

The protocol engine (`stub/common/stubeng.h`, `stubeng.c`) knows no chip. It holds the framing, every op, the safety
rules of section 6, CRC-32 SUMS and block READ, and the board record's copy for the HELLO echo. A target supplies a
`stubeng_port_t` and its glue: the STM32F4 target is `stub/stm32f4` (USB, flash controller, SPI, entry); a Kinetis K22F target would be another directory with the same shape. The wire protocol (section 5) is the
same for every target; only the HELLO name, the op magic and the board record's layout are the target's.

| `stubeng_port_t` field | What the target gives | STM32F4 |
|---|---|---|
| `name`, `version`, `magic` | HELLO's first 6 bytes, the protocol version, the u32 ERASE / XERASE / SWRITE / RESET carry | `F4STUB`, 5, 0x46345342 |
| `flash` (`stubeng_flash_t`) | internal flash: `base`, `size` (sectors that don't fit wholly don't exist), `runs` (the sector map as runs of equal sectors), `prog_unit` (PROGRAM's alignment and length unit: 4 or 8 bytes), `min_app_base` (no record opens anything below it) | 0x08000000, the flash size register, 4 x 16 KB + 64 KB + 7 x 128 KB, 4, 0x08004000 |
| `peek`, `npeek` | address ranges PEEK may read besides the internal flash; never peripherals | system memory and OTP, option bytes, SRAM, CCM |
| `security`, `flags` | HELLO bytes 11 and 12 (the target's bits below 0x80; the engine adds bit 7, configured) | RDP byte; USB adopted |
| `write` | send one reply frame | USB bulk IN |
| `read` | copy memory the engine has checked | `memcpy` |
| `erase`, `program` | erase one sector by index; program words at an address the engine has checked erased (aligned to `prog_unit`) | the flash controller, x32 |
| `reset` | after the RESET reply | `NVIC_SystemReset` |
| `xread`, `xerase`, `xprogram` | the external SPI flash, or NULL: read, erase one 4 KB sector, program inside one sector | `f4stub_spi.c` |
| `xsreg` | the SPI flash's security registers, or NULL: reg 0 reads status register 2; reg 1-3 reads a register, or with a source erases and programs it. The engine has checked the maker, the magic and the lock bit | `f4spi_sreg` |
| `configure` | check and apply the board record (1 to 32 bytes, first byte the nonzero board id); fill `stubeng_config_t`: `app_base`, and the SPI flash's `xsize` and `xid` | `f4_board_parse`, then the clock and `f4spi_init` |

The flash size register can read less than the flash the chip has. On one field radio it read 512 KB on a part whose
top sectors hold the codec (seen 2026-10). The stub then refuses READ, SUMS and writes past that size with status
0x0D. INFO_CHIP's flash size over the debug link is the same register, so the web flasher's backup compares it with
the board's flash end before the hand-over. When it reads short, or INFO_CHIP goes unanswered twice, RadioFoundry reads
the internal flash in place, up to the board's `rom_size`, and the loader reads only the SPI flash
(`site/static/js/flasher/backup.js`). An install whose firmware flash (the board's `owned` ranges) reaches past the
register's size needs the bootloader route: the flasher reads INFO_CHIP at its "now" step and then offers update mode
only, with a notice (`registerShort` in `site/static/js/flasher/f4stub.js`). The page's own check refuses such a write
before the first erase. A firmware flash that fits under the register is still written through the loader.

The engine checks the application base `configure` returns: a sector start, not sector 0, at or above
`min_app_base`. The commit word is at that base, and the commit sector (the interlock's) is the sector holding it. The
engine keeps 2 x 4 KB frame buffers and a 4 KB word buffer (`stubeng_t`, about 12.3 KB of RAM) and needs no heap. It
calls nothing but the port, `memcpy`, `memmove`, `memset` and `memcmp`.

A new target needs: the port, a receive loop that feeds bytes with `stubeng_feed` and calls `stubeng_idle` after
200 ms of silence, its board record layout and check (host tested, as `f4stub_board.c`), its host-side profiles, and
the host tests: `tests/host/f4stubTest.c` already runs the engine with a uniform 2 KB sector map and 8-byte program
units.

Sources: STM32F405/407 reference manual (embedded flash interface: unlock, sector erase, programming parallelism,
read protection levels; OTG_FS device programming model), STM32F405 data sheet (flash erase and program times), USB 2.0
chapter 9, USB CDC 1.2 and PSTN 1.2, the W25Q128 data sheet (security registers, status register 2, LB1-LB3).
