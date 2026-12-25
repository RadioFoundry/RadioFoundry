<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Block-mapped NAND for the ID database

The sector layer ([nand-sectors.md](nand-sectors.md)) keeps 2 bytes of RAM per 4 KB sector: 8 KB for 16 MB, more
than a small radio has free. The ID database doesn't need what it buys (any sector rewritten alone, any order): it
is written mostly in address order, a whole database or the pages a refresh changed. `drivers/flash/nand_blocks`
presents a region of NAND blocks as one linear device with 1 byte of RAM per physical block and 2 per logical block:
under 300 bytes for 16 MB. It uses the sector layer's NAND interface (`nand_dev_t`) and has no RTOS in it.

A board maps it into its `hal_flash_t` after the open-firmware flash image's first 1 MB, so the image, and the ID
database's room in it ([iddb-compact.md](iddb-compact.md) 2), runs on into it with no change to the code that reads or
writes the image. The board's `nand_store_cfg_t` sets where its range is.

## 1. Copies

A logical block is one NAND block of usable data: `pages_per_block - tail_reserved` pages of the chip's page size
(`nand_dev_t.page_size`, 2048 or 4096; anything else fails the mount with `NAND_BLOCKS_BAD_SETUP`). 64 pages of 2 KB
make 128 KB, 64 of 4 KB 256 KB; with `tail_reserved` 2 and 2 KB pages, 124 KB. A 4 KB sector offered to the core is two
pages with 2 KB pages, one with 4 KB, so with 2 KB pages the usable page count must be even: a sector never straddles
a logical block. Each logical block has at most one **current copy**, a physical block; a logical block never written
has none and reads 0xFF without touching the chip.

A write never changes a copy. It goes into the **open copy**: a fresh block, erased just before, filled in page
order. Pages the writes pass over are moved from the current copy inside the chip (the chip's internal data move:
the page never crosses the bus), and pages the current copy never programmed stay erased. A page whose new content is
all 0xFF isn't programmed either. An erase of pages the open copy hasn't reached leaves them erased and unprogrammed,
so the writes that follow (a sector's new content, often in pieces) program them in the same copy. The open copy
becomes current (**commits**) when its last page is programmed:

- when a write reaches the last page (without the page buffer below; with it, at the next of the other events),
- when a write goes to another logical block, or to a page below the open copy's next one (the open copy commits,
  then a new one opens),
- at `nand_blocks_sync`: the board's `hal_flash_t.sync`, which `codeplug_reload` calls after every codeplug or ID
  database write session (`storage_sync`), and which the board also calls before any write to its other flash
  layer, so a header or a staging record written there never gets ahead of the data.

The last page is always programmed, last, with the commit's tag. Reads see the open copy's pages as soon as they are
written. Until the commit a power cut leaves the logical block as it was before the copy began; after it, as the
copy holds it. Never a mix of the two, and no other block is affected. A host writing a database sends each block's
pages in address order, so each block is copied once.

A board may give the layer one page of RAM (`nand_blocks_t.page_buf`). The page written last then stays in RAM until a
write moves on to another page, the block's copy commits, or the sync. Writes smaller than a page (TFTP sends 512
bytes at a time) fill it in place, so each block is still copied once. Reads see the held page, so a read-back
check of a write doesn't reach the chip until the page is programmed. Without the buffer, a second write to the page
written last copies the block again.

A copy that fails (a held page or the commit can't be programmed, and the copy can't move to another block) is
dropped: the old copy stays current and the dropped copy's earlier writes are lost, although those writes returned
true. Every write and erase then fails until a sync, and that sync returns false. The store syncs the range before
any write to its other layer, so the ID database's header is never written over lost data.

The old copy isn't erased at the commit: blocks are erased when they are next taken, from the next free block after
the last one taken (wear goes round the region; after a mount, from the block with the newest tag). One spare block is the least the layer needs; more ride out bad
blocks.

## 2. The tag

Every page programmed carries 16 bytes in its spare area at spare offset 8 (column page size + 8: 2056 or 4104), as
the sector layer's pages do: spare bytes 0-7 stay erased (byte 0 is the factory bad-block mark).

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Sequence number, little-endian: one per copy, every page of it the same, always growing |
| 4 | 2 | Logical block |
| 6 | 1 | Page in the block |
| 7 | 1 | Kind: 0xB1 |
| 8 | 4 | CRC-32 of the page's data bytes: the whole main area, 2048 or 4096 |
| 12 | 4 | CRC-32 of "NBL1" and bytes 0-11. A spare area that doesn't check isn't ours |

CRC-32 is IEEE 802.3, reflected, initial value and final XOR 0xFFFFFFFF. A page moved from the old copy carries a
new tag with the old page's data CRC. The layout on a 2 KB-page chip is the one the layer has always written, so a
region written before 4 KB pages were supported mounts unchanged.

## 3. Mount

The mount programs and erases nothing. For each physical block:

| Step | What |
|---|---|
| Bad | The bad-block mark (`block_bad`): never touched again |
| Complete | The last page's tag checks and the page's data matches its data CRC: a complete copy of its logical block. Of the complete copies of a logical block, the one with the highest sequence number is current. A last page whose tag checks but whose data doesn't was cut while it was programmed: counted (`torn`), and the copy before it stays current |
| Ours | A tag on page 0 or the last page: the block is ours, erased when it's next taken |
| Foreign | Otherwise, when `claimed` is false and page 0 or the last page is readable, programmed and without a tag: the mount fails (`NAND_BLOCKS_FOREIGN`, the first such block in the stats) and the board offers no ID database range until a claim (below). The rules are the sector layer's (nand-sectors.md 4), and the check runs again just before a block not known to be ours is erased. When `claimed` is true, blocks without our tag count as free and are erased when first allocated |

Sequence numbers go on after the highest seen.

**Claim.** `nand_blocks_claim`, after a mount that found foreign data: each block that mount found foreign is erased
(one whose erase fails is retired), then the region is mounted again. Our copies, the bad blocks and the blank blocks
stay as they are; the board's device can't reach past the region. The board calls `nand_blocks_claim` only on the
storage claim ([settings-store.md](settings-store.md) 5), never on its own.

## 4. Failures

| What | Treatment |
|---|---|
| An erase fails (the chip says so) | The block is retired (marked bad) and the next free block taken |
| A program fails | The page may be half programmed: never programmed again. A new block takes the copy's pages so far (moved inside the chip, their tags as they are), the failing block is retired, and the page is tried there. Up to 3 times. When that fails too, the write fails and the open copy is dropped: the logical block reads as at its last commit, so writes to it since then are undone with it (not yet committed, they weren't kept through a power cut either, 1). The host's checksums show it and it sends the block again |
| A page of the old copy can't be read when it is moved | It is lost either way: it is left erased in the copy, so the block can still be written (counted, `lost`). The host's checksums show the difference and it sends the page again |
| No free block left | The write fails; the copy current before it stays |

## 5. RAM and costs

| | |
|---|---|
| RAM | 2 bytes per logical block, 1 per physical block, about 28 bytes of state: 416 bytes for 128 logical blocks (16 MB with 2 KB pages) in 160 physical; one page more (2 KB or 4 KB) with the page buffer. With 4 KB pages a logical block holds twice as much, so the same device needs half the blocks |
| Mount | 2 spare-area reads per block, and one page read per complete copy |
| A block written whole, in order | One erase and its programmed pages |
| One 4 KB sector changed | One erase and, in a 64-page block, 2 programs and up to 62 internal moves with 2 KB pages, 1 program and up to 63 moves with 4 KB |

## 6. Diagnostics

`nand_blocks_get_stats`: blocks used, free and bad, retired this session, torn commits and lost pages found, commits,
programs, moves, erases, errors. A board may show used, free, bad and lost on its diagnostics page (an `iddb`
line), or `off` with the mount's status and the first foreign block.

## 7. Tests

`tests/host/nandBlocksTest.c`, on the simulated NAND of the sector layer's tests, every suite on 2 KB and on 4 KB
pages. The format first: a copy the layer wrote compared byte for byte with section 2, a region built by hand to
section 2 (an older and a newer copy, a torn commit) mounted and read back, a fixed history whose image must hash to
a pinned value (on 2 KB pages, the image the layer wrote before it took 4 KB pages), and other page sizes refused.
Then whole devices written in order,
random writes, erases and NOR writes against a model, older copies left in the region, blank pages never programmed,
factory bad blocks, blocks that wear partway through a copy (and the block taking over wearing too), every spare gone,
unreadable pages, foreign data at the mount and found later, its claim (only the foreign blocks erased, the copies
already there kept, a factory bad block and the blocks past the region untouched, a block worn by the claim's erase
retired), `tail_reserved` and `claimed` ranges, and a power cut at every operation of a script for each kind of torn
page: after each, every logical block holds what it held after some call, whole, and none older than the last sync
that returned.
