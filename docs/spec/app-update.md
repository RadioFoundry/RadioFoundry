<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Update mode served by the application

Some radios' bootloaders take no update over the host port. The application receives the update instead and stages
a copy in the radio's NAND, and the bootloader installs that copy into internal flash. On such a radio,
RadioFoundry serves the same update mode, so the radio's own update tools and the AnyTone route of the flasher
(`tools/rfoundry`, the web flasher) can install, reinstall or put back the original firmware. The radios that have
it are the boards whose board.mk says `BOARD_APP_UPDATE := y`.

| Part | Where |
|---|---|
| Protocol engine (portable, no RTOS calls) | `core/appupdate/app_update.c`, `app_update.h` |
| The mode at power-on | `core/appupdate/app_update_mode.c`, called from `core/app/app.c` |
| What a board gives | `hal/hal_app_update.h`, `board_t.app_update` |
| Build | board.mk `BOARD_APP_UPDATE := y` (`RFOUNDRY_APP_UPDATE`, `hal/hal_traits.h`); needs `CONFIG_HOSTLINK` |
| Host test | `tests/host/appUpdateTest.c` (engine on a simulated NAND); `app_update_wire_check.py` drives `appUpdateSim` with `rfoundry.anytone.Radio` for each board that serves the mode |

Status: built and host tested. Nothing has run on a radio.

## 1. What a board gives

| Field | Meaning |
|---|---|
| `keys` | the `hal_input_t.scan()` bits that, all held at power-on, start update mode |
| `model`, `version` | the identity reply: model up to 7 characters, version 4 characters. A radio sold under several model names gives the one its factory settings hold, read in `begin` |
| `first`, `end` | the staging window in bytes, `[first, end)`: the application's span in flash, staged at the same NAND address |
| `block_size`, `page_size` | the NAND's erase block and program page |
| `page_buf` | a page_size buffer for the page being received |
| `begin` | opens the window for writes; the window is the only NAND span the mode can program or erase |
| `erase`, `program` | erase a block, program a page; false when refused or failed (a block with the factory bad mark is refused) |

## 2. The mode

The start-up task checks the keys right after `board.input->init()`, before the storage mounts. With every key of
`keys` held:

| Runs | Doesn't run |
|---|---|
| board set-up, the display, the key scan, the host port, the power switch | storage, settings, codeplug, radio core, UI task, host link task, debug link |

The task owns the host port alone and feeds the engine. The screen shows the boot splash with "Update mode" and the
state: waiting, receiving, done or failed. Switching the radio off ends the mode. Nothing restarts the radio after a
write: the user turns the radio off and on, and the bootloader installs the copy at that power-on.

Text on the screen is English: the settings, and with them the language, aren't loaded in this mode.

## 3. Protocol

Bytes on the host port, no framing beyond the request's own length. A request whose next byte comes more than
200 ms late is dropped. Before the hello only the hello counts; other bytes are dropped without a reply.

| Host sends | Radio replies |
|---|---|
| `PROGRAM` (7 ASCII bytes) or `UPDATE` (6, the word some boards' factory update mode takes): the hello | `06`. Starts a new write: the staging state and the retransmit filter are reset |
| `02` | 16 bytes: `'I'`, the model (7 bytes, NUL padded), the hardware byte (0), the version (4 bytes), `01`, `00`, `06` |
| data frame, 40 bytes: `01`, address (4 bytes LE), 32 data bytes, sum (2 bytes LE), `06` | `06` staged or ignored, `15` refused (section 4) |
| `18`: the end of the write | `06` when the last page went in and every frame of the write was staged, else `15`. Closes the session |
| `END` (3 ASCII bytes) | `06`. Closes the session |

The sum is the 16-bit sum of bytes 1 to 36 (the address and the data). The trailing `06` counts for the length only.
A byte that breaks `PROGRAM`, `UPDATE` or `END` starts a new request itself.

## 4. Frames

| Frame | Reply | What happens |
|---|---|---|
| sum wrong | `15` | nothing; the host sends the frame again. Not counted as a failure |
| address below 0x40000 | `06` | ignored |
| same address as the last frame staged | `06` | ignored: a retransmit after a lost reply |
| outside the window, or not on a 32-byte boundary | `15` | refused |
| back into a page already programmed, or back within the page being received | `15` | refused: NAND programs each page once, in order within a block |
| into a block before the one staged last | `15` | refused: a second erase would wipe the pages staged there |
| erase or program failed | `15` | refused |
| otherwise | `06` | staged |

Staging, at NAND address = frame address:

| Step | When |
|---|---|
| Erase the block | the first frame in a block (every new write erases again) |
| Fill the page buffer | each frame, at its offset in the page; bytes no frame wrote stay 0xFF |
| Program the page | when a frame moves to another page, and at `18` |

The host tools send frames in address order from the image's start, the last one padded with zeros, then `18`.

## 5. Open

| Item | Why it matters |
|---|---|
| The bootloader's install | which state of the staged copy makes the bootloader install it, and what the bootloader checks first, is not known. A write through this mode is checked on the radio before any release relies on it |
| Bad blocks in the window | a block with the factory bad mark is refused (the write fails) rather than remapped; whether the bootloader remaps such a block is not known |
| The language | the screen is English in this mode (section 2) |
