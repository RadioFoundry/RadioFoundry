<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# FOTA updates

A new application image, or a delta from the one running, goes to the radio over a host link port while the
radio runs, into a staging area in spare flash or into the radio's external flash. A BL2 in front of the application installs it at the next
start, keeps the old image to roll back to, and puts it back when the new one never confirms.

Status: the development path. A build takes signed images (section 8); `CONFIG_FOTA_UNSIGNED` also takes unsigned
ones, for development radios. Both key slots hold the project's keys; their private halves stay offline. Which
radios have a staging area and a BL2:
[feature-matrix.md](../feature-matrix.md) (`FOTA`).

| Part | Where |
|---|---|
| Formats: app header, area layout, record log, plan | `core/fota/fota_format.h` |
| Record log (section 4) | `core/fota/fota_record.c` |
| Install plan and the stage's install (section 5) | `core/fota/fota_plan.c`, `core/fota/fota_stage.c` |
| Delta applier (section 6) | `core/fota/fota_delta.c`; the differ `tools/fota/fota_delta.py` |
| Transfer engine (section 7) | `core/fota/fota_xfer.c`: one engine for every carrier, no RTOS, no board |
| Signatures (section 8) | `core/fota/fota_keys.c` (the key slots), `core/support/rsa_verify.c`; the signer `tools/fota/fota_sign.py` |
| The staging area | `hal/hal_fota.h`, `board_t.fota`; the internal flash area in `platform/cortexm/fota_iflash.c` over each platform's `iflash.h`; a board's external image (`fota_image_t`), in SPI NAND through `drivers/flash/nand_fota` |
| BL2 | `boot/stage.c` with `boot/<platform>/` (`boot/README.md`): one Cortex-M stage, the platform's part (`boot/stage_port.h`) and a board's optional hooks (`boot/stage_board.h`) |
| Carrier: the debug link | `DL_CMD_FOTA` ([debuglink.md](debuglink.md) 3.33), `core/debuglink/debuglink_fota.c` |
| Host tool | `tools/fota/fota_push.py` (section 9) |
| Host tests | `tests/host/fotaStageTest.c`, `fotaXferTest.c`, `fota_delta_check.py` with `fotaDeltaSim`, `fota_push_check.py` with `fotaXferSim` |

## 1. Build

| Switch | Default | Meaning |
|---|---|---|
| `CONFIG_FOTA` | n | the transfer engine, the debug link command and the app header. Needs `CONFIG_DEBUGLINK` and a board with a staging area |
| `CONFIG_FOTA_UNSIGNED` | n | the engine also takes images without a signature. Needs `CONFIG_FOTA` |
| `FOTA_KEYS` (make variable) | `core/fota/fota_keys.c` | another key list, written by `fota_sign.py pubkey`: a bench build or a user's own keys |

A board opts in with `board.mk`:

| Variable | Meaning |
|---|---|
| `BOARD_FOTA_AREA`, `BOARD_FOTA_SIZE` | the staging area's address and size in internal flash |
| `BOOT_STAGE` | the BL2's platform directory under `boot/`, built with or without `CONFIG_FOTA` |
| `BOOT_SIZE`, `BOOT_SIGNATURE` | the stage's flash size and the first bytes the radio's loader checks |
| `BOOT_BOARD_SRC` | optional: the board's stage hooks (`stage_board_t`, `boot/stage_board.h`), built into the stage only |
| `BOOT_SHARED_SRC` | optional: drivers the hooks share with the application, built into both |
| `BOARD_FOTA_IMAGE` | `y`: the image stages in the board's external flash (`board_fota_image`, section 3; SPI NAND through `drivers/flash/nand_fota`); the area holds pages 0-3 only |

On a board with `BOOT_STAGE`, `CONFIG_FOTA` on or off, the stage takes the first `BOOT_SIZE` bytes at `APP_BASE` and the
application starts after it. The build writes `rfoundry_<board>_install.bin` (the stage, then the application) for the
first install by cable, and `rfoundry_<board>.bin`, the application alone, which is what FOTA sends. With the
switch off, the application takes no updates this way. The cable installers
refuse the application alone: its vector table gives the address it was linked for (`check_bl2` in
`tools/rfoundry/rfoundry/manifest.py`). A board without `BOARD_FOTA_AREA` lists `FOTA` as not written.

## 2. App header

A 48-byte record at offset 0x400 from the application's first byte, after the vector table. Each platform's `common.ld`
places it with `INCLUDE fota_app_hdr.ld` (`core/fota/`) right after the vector table; a build with `CONFIG_FOTA` on a
platform whose script doesn't stops at the link.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `RFAH` (0x48414652) |
| 4 | 2 | version, 1 |
| 6 | 2 | size, 48 |
| 8 | 4 | `app_start`: the link address of the first byte |
| 12 | 4 | `app_end`: the end of the image; the image is `app_end - app_start` bytes |
| 16 | 4 | `build_seq`: the commit time in seconds |
| 20 | 2 | `stage_abi`: the oldest stage the app works with |
| 22 | 2 | flags: bit 0, the app confirms after an install; bit 1, it takes unsigned updates (`CONFIG_FOTA_UNSIGNED`); bit 2, it takes updates over Bluetooth (`CONFIG_BT_HOSTLINK`) |
| 24 | 16 | the board id (`boards/<id>`), NUL padded |
| 40 | 8 | reserved, 0 |

The engine and the stage take an image only when its header names this board, starts at the application's address
and is as long as the image. A running image without a header (a build without `CONFIG_FOTA`) can't be updated over
the air: the first FOTA build goes in by cable.

## 3. Staging area

The area is a `hal_fota_t`: a flash with an erase unit ("page") and a program unit, read, erase and program at
offsets inside the area only. The same interface serves the application's region, read only in the application.
The BL2 builds the same area from the same defines. The plan (page 2) holds two hashes for every page of the
application region, so a platform's page is large enough for its largest application: 8 KB pages take 2 MB.

| Page | Content |
|---|---|
| 0, 1 | record log (section 4) |
| 2 | install plan (section 5) |
| 3 | scratch page for the swap; while a transfer runs, its progress log (section 7) |
| 4 and up | the staged image. A delta is received at the area's top and applied into the pages from 4 |

A full image fits up to the area's size minus 4 pages. A delta and the image it builds share the area.

**External image.** A board that sets `BOARD_FOTA_IMAGE` stages the image in its external flash instead
(`hal_fota_t.image`, an `fota_image_t`), so the application keeps the internal flash, and the area holds only pages 0-3.
The external image is a flash of its own: program and erase units of the same size (`FOTA_XFER_PROG_MAX` at most); a
program replaces a whole unit, an erase leaves it 0xFF. Its blocks (`1 << shift` bytes) may sit anywhere in the chip:
`map` names the physical block holding each logical one, and a block never written reads 0xFF. `ready` says whether
the chip answers and its layer mounted: when not, INFO gives no room, START is refused (0x14) and the radio runs on
without staging.

| Offset | Content |
|---|---|
| 0 | the new image |
| the application region's size, rounded up to a block (`fota_plan_old_off`) | a copy of the running image, for the rollback; a delta is received here first |

A full image fits up to the application region; a delta up to the space from the copy's offset to the end.

## 4. Record log

Append-only 16-byte entries in pages 0 and 1: magic `RO`, state, a sequence number, a value and a CRC-32. The entry
with the highest sequence number and a good CRC counts. When a page fills, the latest entry moves to the other page,
which is erased first, and then the full page is erased. A torn entry (a power cut while programming) fails its CRC
and reads as absent. The BL2 tidies a page with a torn entry, so the application never reads one.

| State | Written by | Meaning |
|---|---|---|
| 0 none | | no record |
| 1 pending | app | a verified image and its plan wait for the stage |
| 2 writing | stage | the dry run passed; the swap or the copy runs |
| 3 trial | stage | the new image is in place; value = starts so far |
| 4 confirmed | app | the new image ran long enough |
| 5 rolling back | stage | the swap runs backwards; value = why |
| 6 rolled back | stage | the old image is back |
| 7 failed | stage | value: 1 plan, 2 image header, 3 dry run, 4 flash, 5 verify, 6 never confirmed, 7 record log. Nothing changed (the failure values of `rolling back` use the same codes) |
| 8 superseded | stage | the application region holds an image this install didn't write (an install by cable since) |

A new transfer may start in states none, confirmed, failed, rolled back and superseded.

## 5. Install

**Plan.** Before it writes `pending`, the application writes the plan in page 2: the page count (the larger of the
old and new image, in pages), the page size, the application address, the new image's length and SHA-256, a flag
when the new app confirms, and a 16-byte hash (the first bytes of SHA-256) of every page of the new image and of the
old one. The plan starts with magic `RFPL` (0x4C504652). A CRC-32 covers the plan; the header goes last, so a cut
plan fails its CRC.

A swap plan (version 1) stages the new image in the area. A copy plan (version 2) stages it in the external image and
also carries the block size, the copy's first block and the map: the physical block of each logical block, frozen
when the plan is written (0xFFFF: never written, reads 0xFF). The stage reads the external image through that map
only, so it needs none of the layer the application writes the image with. A stage is built with the kind its board
stages with (`FOTA_STAGE_SWAP`, `FOTA_STAGE_COPY`) and fails a plan of the other kind (`failed`, 1 plan).

**At every start** the BL2 reads the record:

| State | The stage |
|---|---|
| pending | Checks the plan and the staged image's header, then the dry run: every page of both images hashes as the plan says (a copy plan's copy of the old image too), and the staged image hashes to the plan's SHA-256. Any failure: `failed`, nothing written. Then `writing` and the swap or the copy |
| writing | Resumes the swap or the copy |
| trial | If the first page isn't the new image's: `superseded`. Below 3 starts: one more start counted. At 3: `rolling back` (never confirmed) and the swap backwards (a copy plan: the copy from the old image) |
| rolling back | Resumes the rollback. A flash that stops the rollback leaves the state as it is, for the next start |
| others | Erases the scratch page if it reads with an error (a progress log a cut left torn, which the application can't read); starts the application |

With no valid entry in either page, the area may hold another firmware's data: the stage clears only a log or scratch
page that reads with an error, and changes nothing else.

**Loader on request.** The application can restart into the BL2's loader (`HAL_REBOOT_LOADER`), which takes
a flash stub bigger than the application stages ([boot/README.md](../../boot/README.md), The loader on request).

**Screen.** A board with a panel shows the factory screen and a bar during a swap or a copy: "Updating" while the new
image goes in, "Restoring" while a rollback puts the old one back. The shared install calls the board's `progress`
hook, with the direction, before each page ([boot/README.md](../../boot/README.md), Screen).

**Swap.** For each page i, through the scratch page C: C := staged page S; S := app page A; A := C. Every copy is
read back and hashed. At a reset the hashes of A, S and C tell which step a cut interrupted, so the swap resumes
with only one page in flight. A page that matches neither image where it must, after a second pass (a misread from a
hash unit that stopped), stops the install with `superseded`.
After the last page the whole application must hash to the plan's SHA-256: then `trial` (1), or `confirmed` for an
app that doesn't confirm. A failed copy or a wrong hash swaps back (`rolling back`, then `rolled back`). After a
swap the area holds the other image, so a rollback is the same swap again.

**Copy.** A copy plan writes each application page from the new image, or from the old image's copy for a rollback;
a page that already holds what it should is left alone, so a cut copy resumes where it stopped. Each copy is read
back and hashed, up to 3 tries. The external image is never written by the stage. While the record says `writing` or
`rolling back` after the stage ran, the application region is half of each image: the BL2 doesn't start it
and behaves as with no application.

**Confirm.** The new application writes `confirmed` once it has run `FOTA_CONFIRM_MS` (10 s).

The stage never writes below `APP_BASE`. A torn page reads with an error on flash with ECC; the platform's read
reports it as unreadable and the stage treats it as a mismatch. A copy whose destination already holds the page's
bytes (a swap resumed after a cut) is neither erased nor programmed.

**Stage run.** The stage runs with interrupts masked and feeds the watchdog. Before the install it raises the clock
through the board's `clock` hook (`stage_board_t`; without one it stays on the reset clock) and, for a copy plan,
opens the external flash through the board's `image` hook, only when a copy plan is pending, under way or on trial:
a start with nothing to install never touches the chip, so a dead or missing chip can't stop the radio from starting.
The hook is tried 3 times. A chip that doesn't answer fails a pending plan (nothing written, the running app starts);
a trial goes on counting starts; a copy under way, or a rollback, waits for a start where the chip answers (the app
region then holds parts of two images, so the stage turns the radio off rather than start it). SHA-256 runs in software. A swap that can't place a page makes a second pass before it stops.

**Battery.** The application refuses INSTALL with 0x16 while the radio core's battery level is low or critical
(`fota_xfer_cfg_t.battery_low`): nothing is marked pending and nothing restarts; the verified image stays in the staging
area, and INSTALL after a charge installs it. Before the stage begins a pending install, it reads the battery through
the board's `battery_mv` hook (`stage_board_t`). Below `battery_empty_mv` plus the start margin (`batt_can_start()`,
[radio-features.md](radio-features.md) 5.1) it leaves the install pending and starts the running application; the next
start with enough charge installs. The battery never stops a start: the stage reads it without the factory
calibration's offset, which lives in storage it can't reach. An install cut short and a rollback go on at any level,
because the application region may hold no working image until they end; both resume after a power cut. Without the hook
the stage doesn't check.

**No application.** When the application region holds no valid image (an install cut before its commit word, a
swap the flash stopped), the stage turns off every LED the radio's bootloader may have left lit
(`stage_board_t.leds_off`), flashes the board's no-application LED in Morse U, dot dot dash
(`stage_board_t.led_no_app`, a color nothing else shows), and runs its loader
(`boot/loader.c`). The loader is a USB serial port that answers what a running RadioFoundry answers before the flash
stub goes in (PING, VERSION with `stub=1`, STUB: `core/stubentry/stub_link.c`). The host sends the platform's stub,
the loader checks it as RadioFoundry does, copies it to its run address and starts it with the USB device left
configured, so the stub adopts the port ([stub-stm32u5.md](stub-stm32u5.md) 3). The stage holds no stub of its own:
`stubtool --rfoundry-enter --write-app` (or `--attach`, which finds the loader) recovers the radio over USB with no
keys held. The power hold follows the power switch while the loader runs (`stage_board_t.stub_power`).

With no computer configuring the port for 60 s the stage calls the board's `power_off` hook (LEDs off, hold
released). Where the switch keeps the radio powered, the core then sleeps (Stop 2) with the USB transceiver off and a
pull-up on D+. A host's pull-down takes D+ low when a cable goes in; that edge wakes the core and the stage starts
over. The radio's own update mode, entered from its keys, also recovers it by cable.

## 6. Delta

A patch that turns the running image into the new one, made by `tools/fota/fota_delta.py make OLD NEW PATCH`. The
same format carries a whole image as a delta from nothing (old length 0): all extra bytes, LZ4 compressed.

| Offset | Size | Header field |
|---|---|---|
| 0 | 4 | magic `RFOD` (0x444F4652) |
| 4 | 2 | version, 1 |
| 6 | 2 | header size, 100 |
| 8 | 4 | old length |
| 12 | 4 | new length |
| 16 | 4 | raw block size (1024) |
| 20 | 4 | raw stream length |
| 24 | 32 | SHA-256 of the old image |
| 56 | 32 | SHA-256 of the new image |
| 88 | 4 | old image base: its link address (the app header's `app_start`) |
| 92 | 4 | add map entries |
| 96 | 4 | CRC-32 of bytes 0-95 |

Then the add map, then the raw stream in blocks, each a u16 length and the block LZ4 compressed
(`core/cps/cps_lz4.c`). The applier holds one raw block (1 KB).

**Add map.** One entry per add, three u32: old offset, new offset, length; sorted by old offset. The applier reads
it from the patch in flash. An old offset maps through the last entry that starts at or before it, when it falls
inside that entry.

**Raw stream.** Records, each three unsigned LEB128 varints: add length, extra length, seek (zigzag: 2s for s >= 0,
-2s - 1 below). The old position moves by seek, then come the add's differences and the extra bytes. A record, a
varint or a run may cross a block boundary.

| Part | Content |
|---|---|
| Add | Pairs of varints, zero run then literal run, each literal run followed by its bytes, until the pairs cover the add length. A literal run ends at 4 or more zeros or at the add's end |
| Extra | extra length bytes, the new bytes as they are |

A new byte from an add is the predicted byte plus the difference, modulo 256; a zero run is predicted bytes as they
are. The prediction of an add is its old bytes with moved references re-aimed. From the add's first even old offset
it walks the old image:

| At the old offset | Prediction | Step |
|---|---|---|
| A Thumb-2 BL or B.W (`hw1 & 0xF800 == 0xF000`, `hw2 & 0x9000 == 0x9000`) | the target mapped, re-encoded relative to the new address; the old bytes when the target is unmapped or out of range | 4 |
| A word-aligned word in [base, base + old length) whose address, bit 0 clear, maps | the mapped address, bit 0 kept | 4 |
| Anything else | the old bytes | 2 |

The last 1-3 bytes of an add, and an odd first byte, are the old bytes. Code that only moved, and the calls and
pointers that point into it, become long zero runs.

The applier checks the header CRC, the map's size against the patch, that the old image hashes as the header says,
and every record and run against both images' bounds. It makes at most 4 KB of the new image per step, so a long
zero run takes several. The output must hash to the new SHA-256. Version 1 is a development format: it may change
before signed releases use it.

## 7. Transfer engine

The engine receives an object (a full image or a delta) in numbered 256-byte chunks, in any order and any number of
times, and keeps a bitmap of the chunks it has. A carrier hands it a request (operation first) and sends back the
reply. All little-endian.

| Op | Request after the op | Reply |
|---|---|---|
| 0 INFO | none | status, wire version (1), record state, record value u32, transfer state, kind, chunk size u16, erase unit u32, largest full image u32, largest delta u32, length u32, chunks received u32, chunks u32, running build u32, running board (16 bytes), flags (bit 0: unsigned images taken, bit 1: signatures checked, bit 2: an external image, where the delta has its own room), running image length u32 (0 without an app header), each key slot's algorithm (0 empty, 1 RSA-2048). The swap takes as many pages as the longer image: a running image longer than the staging room makes the largest full image 0, and a host places a delta above the longer of the two. With bit 2 the delta needs only the largest delta, and the image it builds the largest full image |
| 1 START | kind (0 full, 1 delta), length u32, SHA-256 of the object, then the 64-byte manifest (section 8; none for an unsigned image) | status, chunk size u16, chunks u32, received u32 |
| 2 DATA | chunk number u32, CRC-32 of the bytes u32, the bytes (256, the last chunk shorter) | status, chunk number u32 |
| 3 STATUS | from u32 | status, transfer state, received u32, chunks u32, from u32 (rounded down to a multiple of 8), then bitmap bytes from there: bit k of byte j = chunk from + 8j + k received, as many as fit the reply |
| 4 VERIFY | none | status (0 ready, 3 call again), phase, done u32, total u32 |
| 5 INSTALL | token u32 | status, the carrier's reason when the restart is refused |
| 6 CANCEL | none | status |
| 7 SIGN | the manifest's signature (256 bytes) | status. After a signed START; DATA and VERIFY are refused until it passes |

Status: 0 ok, 2 bad argument (the chunk wasn't taken: wrong length, number or CRC), 3 busy (VERIFY: more to do), 4 no
staging area, 7 refused (wrong state, an install on trial, unsigned images not taken), 0x10 flash, 0x11 the object's
SHA-256 differs from START's, 0x12 the image isn't for this radio, 0x13 the delta isn't for the running image or is
damaged, 0x14 too big, 0x15 the delta was made from an image linked at another address than this radio's
application (its header's base, section 6), 0x16 INSTALL refused because the battery is low (section 5), 0x17 the
signature, its key slot or the signed image's hash is wrong, 0x18 an older build without the downgrade flag
(section 8).

| Step | Behavior |
|---|---|
| START | Refused while an install is pending or on trial. The same kind, length and SHA-256 as the open transfer, or as the progress log's after a restart, keeps the chunks received (a host resumes; a repeated START is harmless). Anything else starts over: erases the old plan and the log |
| DATA | A chunk received before is acknowledged and not written again. A page is erased when its first chunk arrives. A failed program drops every chunk of that page from the bitmap. In an external image chunks gather in RAM and each unit is programmed whole, in address order: a chunk for a later unit while the one gathering still misses a chunk is answered 3 busy and not taken (the host sends the missing one, then this one again) |
| VERIFY | Bounded steps, the host polls; with a clock (`now_ms`) a request works up to `FOTA_VERIFY_MS` (200 ms), else one step: hash the object; for a delta, hash the running image, apply the delta (up to 4 KB of new image per step, progress in new bytes) and hash the result; check the image's header; for a signed image, hash it as signed (section 8); write the plan. Phases: 1 hash, 2 old
image, 3 apply, 4 new image, 7 signature, 8 old image copy (an external image: the running image copied to its place,
over the delta, which is done with), 5 plan, 6 done. A delta whose base isn't the application's address fails at once with 0x15 |
| INSTALL | After VERIFY passed: the carrier's restart check with the token, then `pending`, then the restart after the reply |
| Confirm | `fota_xfer_service` writes `confirmed` once the app on trial has run 10 s |

**Progress log.** The bitmap lives in RAM; page 3 keeps it across a restart. START writes a header (magic `RFXL`,
kind, length, SHA-256, CRC-32); each object page whose chunks have all arrived adds a 16-byte entry (magic `PX`, the
page, CRC-32). After a restart, a START that matches the header takes back every logged page as received and the host
sends only the rest. Why per-page entries in the scratch page: one erase per transfer, no RAM image of the bitmap,
and a torn entry costs only that page's chunks. In an external image an entry is a whole unit, written once the block holding it (or the object) is complete and
committed (`map`), so a restart never counts a unit a NAND layer's open block lost. A failed VERIFY, CANCEL and a different START drop the log; the swap
erases page 3 when it uses it, after the transfer is over.

**Progress on the radio.** The UI polls `fota_xfer_progress` (no flash read) and shows a toast on each chunk or verify
step: "Receiving update N%", "Verifying update", and "Restarting to install" after INSTALL, which then restarts after
1 s instead of 250 ms so the toast is drawn. A transfer that stops stops showing.

**Carriers.** A carrier is an adapter: it passes requests in and replies out and gives the restart. All of them run
in the host link task, so one engine serves them without locks.

| Carrier | Request, reply | Restart |
|---|---|---|
| The debug link's FOTA command, on every host link port: USB, a UART cable, the Bluetooth host link | DL_CMD_FOTA's payload ([debuglink.md](debuglink.md) 3.33) | after the reply went out |
| `/ws`, the web control (`CONFIG_NET_WEBCTL`; the USB network link or PPP) | a binary frame, `'O'` and the request; the reply the same way ([tcp-services.md](tcp-services.md) 5.1). From the host only | once the reply had its delay to leave through TCP, without blocking the task |

## 8. Signatures

RSA-2048, public exponent 65537, PKCS#1 v1.5 with SHA-256 (RFC 8017), over a 64-byte manifest. The application
checks it; the BL2 installs only what the application verified, so it holds no key. The signature names the
image the radio must end up with, not the object sent: one signature serves the full image and every delta to it.

**Manifest** (`fota_manifest_t`), little-endian:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | version, 1 |
| 1 | 1 | algorithm: 1 RSA-2048 |
| 2 | 1 | key slot that signed |
| 3 | 1 | flags: bit 0, an older build than the running one may install |
| 4 | 4 | the image's build (its app header's `build_seq`) |
| 8 | 4 | the image's length |
| 12 | 4 | the image stamp's offset ([image-stamp.md](image-stamp.md)), 0xFFFFFFFF none |
| 16 | 16 | board id, NUL padded |
| 32 | 32 | SHA-256 of the image with the stamp's model bytes (record bytes 16 to 31) as zeros |

The installer stamps the model after signing, so the signed hash leaves those 16 bytes out.

| Step | Check |
|---|---|
| START | The manifest's version, board and, for a full image, length; a build older than the running one is refused (0x18) unless flag bit 0 is set |
| SIGN | The key slot holds a key of the manifest's algorithm, and the signature verifies over the manifest's SHA-256 (0x17). About 60 ms on a 160 MHz Cortex-M33. The check borrows the delta's block buffer, idle while chunks arrive |
| VERIFY | After the image is built and its header checked: its length and build equal the manifest's, and its hash as signed equals the manifest's (0x17) |

**Key slots** (`fota_keys.c`): slot 0 the release key, slot 1 the spare. A release signed with slot 0 can bring a new
list, so the key changes without a cable. An empty slot (algorithm 0) refuses every signature. The algorithm travels
in the manifest, so a later algorithm is a new slot type, not a new wire format; a key is taken only for the
algorithm it was built in with.

**Downgrade flag.** Flag bit 0 is part of what is signed and has no end date: whoever has the `.rfsig` can put that
build on any radio of its board, over any newer one, for as long as the radio holds the key. Sign with `--downgrade`
only a build that is safe to go back to at any later time.

Without `CONFIG_FOTA_UNSIGNED`, START without a manifest is refused (7). A build with it installs any image for its
board from anyone who reaches the debug link, so it is for development radios only, like `CONFIG_BT_HOSTLINK`.

```
tools/fota/fota_sign.py keygen KEY.pem                      a new private key, mode 0600
tools/fota/fota_sign.py pubkey KEY.pem [SPARE.pem] -o F.c   a key list for make FOTA_KEYS=F.c
tools/fota/fota_sign.py sign --key KEY.pem [--slot N] [--downgrade] IMAGE.bin   IMAGE.bin.rfsig (manifest, signature)
```

A release signs its images with `tools/release.py --sign-key` ([release.md](../dev/release.md#release-artifacts)), the
same signer. It refuses a key the slot doesn't hold, an image that takes unsigned updates or holds another key
list, and one built from another commit or a dirty tree.

Private keys never go in the repository or CI.

## 9. Host tool

```
tools/fota/fota_push.py --port PORT info
tools/fota/fota_push.py --port PORT push build/<board>/rfoundry_<board>.bin
tools/fota/fota_push.py --port PORT push NEW.bin --from OLD.bin
tools/fota/fota_push.py --port PORT push NEW.bin --sig NEW.bin.rfsig     (or --key KEY.pem: signs on the fly)
tools/fota/fota_push.py --port PORT push NEW.bin --force     (an image that drops a way updates arrive now)
tools/fota/fota_push.py --port PORT cancel
```

`PORT` is anything the debug link opens: a serial device (a Bluetooth serial port too), `socket://HOST:PORT`,
`rfc2217://HOST:PORT`; or `ws://RADIO`, the radio's `/ws` over the network link. Over `/ws` one request is in flight
(a reply carries no sequence number), and the model and the token come from the hello (`model`, `model_from`, `fota_token`). The
tool:

1. Reads INFO and checks the image: its app header, its board, its length; a signature file that names this image,
   or unsigned images taken. It refuses, unless `--force`, an image that would take away a way the radio takes updates
   now, so the next update would need a signature or the cable: unsigned images (INFO bit 0, but the image's header
   lacks bit 1) and Bluetooth (VERSION `features=` has `BT_HOSTLINK`, but the header lacks bit 2).
2. Stamps the image ([image-stamp.md](image-stamp.md)) with `--model` or the radio's VERSION `model=`. The `--from`
   image is made the bytes the radio holds: stamped with the running model when `model_from=stamp` (or the key is
   missing, firmware from before it), else left blank, because a kept or found model isn't in the image.
3. With `--from`: makes the delta when the radio runs that build (INFO's build). Without it: makes a delta from
   nothing (the image compressed). Sends the delta when it is smaller than the image and fits the staging area beside
   the image it builds, else the whole image.
4. START (with the manifest), SIGN, then DATA with `--window` requests in flight (2), then STATUS for what is missing, until the radio has
   every chunk. A chunk that gets no reply or comes back damaged is sent again at once, ahead of the rest; a chunk
   answered busy goes back in order behind it, and nothing more goes until a request still out is answered (up to 32
   sends a chunk in a pass, then STATUS finds it). A run that
   stops is resumed by running it again, after a restart of the radio too.
5. VERIFY until ready, then INSTALL with the chip UID's low word (INFO_CHIP) as the token. `--no-install` stops
   before it.

A request the radio received damaged comes back as the debug link's error reply (status 5 bad CRC, 6 too long): the
tool sends it again under the same retry budget as one that got no reply, for every operation. The error reply's
sequence number may itself be damaged, so with one request in flight the tool takes it as that request's. A
resent INSTALL that is refused while INFO shows `pending` (or no reply comes: the radio restarted) counts as done.

Give `--timeout 3` or more over Bluetooth.

## 10. Tests

| Test | Covers |
|---|---|
| `fotaStageTest` | the record log with torn entries and wrap; the install and the rollback with a power cut at every erase and program, and two cuts; each for a swap plan and a copy plan (blocks scattered by the map, a block never written, the old image's copy changed, an unreadable page, no external image, a dead chip never asked for without an install, a written block the map lost) |
| `rsaVerifyTest` | the RSA-2048 check against a signature from `fota_sign.py`: flipped bits in the signature, digest and key, a signature not below the modulus, an even or empty key, another key |
| `fotaXferTest` | the engine as a carrier drives it: chunks lost, repeated, damaged, out of order; resume, after a restart too (a torn log entry, another object, cancel, a failed VERIFY); full image and delta through the stage; the same through an external image (whole units in order, busy, a lost chunk, a restart, the rollback from the copy, a failed program, a chip that doesn't answer); refusals, a delta from another base; the VERIFY time budget; the confirm |
| `fota_delta_check.py` | patches from the differ applied by the radio's applier on pairs of images, random edits, relinked code (calls and pointers moved), records and runs cut by tiny blocks; damaged patches refused |
| `fota_push_check.py` | the host tool against the engine and the stage (`fotaXferSim`), on a clean and a lossy link, staged in the area and in an external image (`FOTA_SIM_EXT=1`), with damaged requests answered by error replies, resumed, stamped, refusals; signed full image and delta (another model stamped), and a bad signature, an empty slot, an older build, another image under a valid signature, DATA before SIGN refused; an image that drops unsigned updates or the Bluetooth link refused, and sent with `--force`; on a radio that takes signed images only (`FOTA_SIM_SIGNED=1`), what the radio must refuse by itself: an unsigned START, manifests for another board, version, length or stamp, blocks that aren't the manifest's PKCS#1 v1.5 one, a signature past the modulus or from the START before, a manifest that names another build or length than the image |
| `uiFlowTest` | the progress toast: received part, verifying, the restart to install, a transfer that stops |
| `netSvcTest` | `/ws` FOTA frames to the engine and back, the hello's model and token (the host only), INSTALL's restart deferred, other binary frames and long text frames still closed |
| `tests/hil/test_fota.py` | on the radio, opt-in (`--allow-reboot`, `--fota-from`, `--fota-image`): a delta to a rebuild, the restart, the install and the confirm, then a delta back; the same delta over `/ws` (also `--allow-usb-switch`) |

`make -C tests/host run-fota` runs them.
