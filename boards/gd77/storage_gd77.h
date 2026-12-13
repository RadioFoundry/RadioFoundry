// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 storage map (docs/spec/hardware-gd77.md 6.2, 6.3): where RadioFoundry keeps its data on the SPI NOR, which ranges of
// both chips RadioFoundry never writes, and the radio's own logical codeplug space across the EEPROM and the NOR (read only,
// for diagnostics and a future import). No platform code here, so the host tests run it.
#ifndef STORAGE_GD77_H
#define STORAGE_GD77_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_flash.h"

// --- The EEPROM (24C512 class on I2C bus A) ---
#define GD77_EEPROM_ADDR7	0x50u		// 0xA0 / 0xA1 on the wire
#define GD77_EEPROM_SIZE	0x10000u
#define GD77_EEPROM_PAGE	64u
#define GD77_EEPROM_WRITE_MS	5u

// --- The SPI NOR ---
// The first megabyte holds the factory header and the radio's codeplug as it came: RadioFoundry never erases or programs it
#define GD77_NOR_FACTORY_END	0x100000u
#define GD77_NOR_MIN_SIZE	0x200000u	// smaller parts: no room for RadioFoundry, nothing is stored

// RadioFoundry's areas, all in the second megabyte and above (the layout of the STM32 radios, moved up by 1 MB)
#define GD77_RFOUNDRY_EEPROM_IMAGE	0x100000u	// the open-firmware 64 KB EEPROM image
#define GD77_RFOUNDRY_SETTINGS	0x111000u	// settings ring, 8 sectors
#define GD77_RFOUNDRY_SETTINGS_SIZE	0x008000u
#define GD77_RFOUNDRY_JOURNAL	0x119000u	// sector journal, 2 sectors
#define GD77_RFOUNDRY_FLASH_IMAGE	0x120000u	// the open-firmware flash image (image offset 0 here)
#define GD77_RFOUNDRY_FLASH_END	0x200000u	// 896 KB of flash image: the codeplug and the DMR ID database
#define GD77_RFOUNDRY_NATIVE		0x200000u	// native codeplug, 1 MB, on parts of 4 MB and up
#define GD77_RFOUNDRY_NATIVE_SIZE	0x100000u
#define GD77_RFOUNDRY_STAGING	0x300000u	// codeplug staging, 256 KB, on parts of 4 MB and up
#define GD77_RFOUNDRY_STAGING_SIZE	0x040000u

// A part of 1 MB (under GD77_NOR_MIN_SIZE) has no room for RadioFoundry's areas. The core then reads the open firmware's
// codeplug where that firmware keeps it on this radio (open-firmware-cps.md 7.1, the MK22 mapping) through a read-only
// window of addresses: the EEPROM image is the EEPROM itself, the flash image the NOR from 0. The codeplug is never
// written (but see codeplug writes in place below). The one writable piece is the settings ring: 2 sectors of the EEPROM at 0xC000-0xDFFF, where an earlier
// RadioFoundry already kept its settings records on this radio (measured: "OSET" slots there, 0xB000-0xBFFF and
// 0xE000-0xFFFF erased). Not 0xE000: that is the codeplug's own settings area in the EEPROM image (codeplug-settings.md).
// So the VFO, the channel and the other settings survive a power cycle; every other write and erase is refused
#define GD77_INPLACE_MIN_SIZE		0x100000u
#define GD77_INPLACE_EEPROM		0x100000u	// window: the EEPROM, 64 KB
#define GD77_INPLACE_BLANK		0x110000u	// window: reads as erased (the journal's place: no rewrite pending)
#define GD77_INPLACE_SETTINGS		0x112000u	// window: the settings ring, stored in the EEPROM at GD77_EEPROM_SETTINGS
#define GD77_INPLACE_SETTINGS_SIZE	0x002000u
#define GD77_EEPROM_SETTINGS		0x00C000u
#define GD77_INPLACE_FLASH		0x120000u	// window: the NOR from 0, 1 MB
#define GD77_INPLACE_END		0x220000u	// the window's size, which the core sees as the flash's

// Codeplug writes in place (build variable CONFIG_GD77_CODEPLUG_WRITE, off by default; gd77_inplace_set_writes): the
// core's sector journal moves into the journal's place, J0 in the EEPROM at 0xF000 (measured erased; on this radio the
// codeplug settings area's first continuation goes elsewhere, codeplug-settings.md 2.4), J1 in the NOR at the open
// firmware's own rewrite copy, 0x00D000 (free while the rewrite pointer at EEPROM 0xB1B0 is clear). Every codeplug
// sector rewrite and record write is then the core's journaled transaction, so a power cut leaves the old or the new
// content. Writable then, besides the settings ring:
//   the EEPROM image: only the bytes of the logical codeplug (0x0000-0xB1AF) and of the codeplug settings area
//   (0xE000-0xEFFF), never the calibration blocks (0x7C00-0x7CDF), the rewrite pointer, the ring or J0. An EEPROM
//   needs no erase: an erase there leaves the bytes as they are, a program writes only the bytes that change
//   the NOR image: the codeplug's sectors 0x07B000-0x08EFFF (the factory calibration's sector 0x08F000 and the DMR ID
//   database above never)
#define GD77_INPLACE_JOURNAL		0x110000u	// window: J0, then J1 (when writes are on; else erased)
#define GD77_EEPROM_JOURNAL		0x00F000u	// J0 in the EEPROM
#define GD77_EEPROM_CAL		0x7C00u		// the EEPROM's calibration blocks (cal_blocks_gd77.h), never written
#define GD77_EEPROM_CAL_END		0x7CE0u
#define GD77_EEPROM_KV		0x00E000u	// the codeplug settings area in the EEPROM image (codeplug-settings.md)
#define GD77_NOR_CODEPLUG		0x07B000u	// the NOR codeplug sectors that may be rewritten
#define GD77_NOR_CODEPLUG_END		0x08F000u

// The map the core gets for a NOR part of nor_size bytes (as probed), NULL when the part is too small or unknown
const hal_flash_map_t *gd77_storage_map(uint32_t nor_size);
// Whether a map is the window over the open firmware's codeplug (above)
bool gd77_storage_inplace(const hal_flash_map_t *m);

typedef enum {
	GD77_INPLACE_NONE, GD77_INPLACE_IS_EEPROM, GD77_INPLACE_IS_NOR, GD77_INPLACE_IS_BLANK,
	GD77_INPLACE_IS_SETTINGS,	// the settings ring: in the EEPROM, addr the EEPROM address
	GD77_INPLACE_IS_JOURNAL0,	// J0 (writes on): in the EEPROM, addr the EEPROM address
	GD77_INPLACE_IS_JOURNAL1,	// J1 (writes on): in the NOR, addr the NOR address
} gd77_inplace_kind_t;
typedef struct {
	gd77_inplace_kind_t kind;
	uint32_t addr;		// chip address (EEPROM or NOR)
	uint32_t len;		// bytes in this piece
} gd77_inplace_piece_t;

// The first piece of a window read [addr, addr + len) on a NOR of nor_size bytes: a read across a window boundary comes
// back in pieces, call again with the rest. False (kind NONE) outside the window or for len 0
bool gd77_inplace_piece(uint32_t addr, uint32_t len, uint32_t nor_size, gd77_inplace_piece_t *out);
// Where a piece's bytes are read from: the EEPROM (the image, the settings ring, J0), the NOR (the flash image, J1), or
// nowhere (reads as erased)
typedef enum { GD77_READ_BLANK, GD77_READ_EEPROM, GD77_READ_NOR } gd77_read_from_t;
gd77_read_from_t gd77_inplace_read_from(const gd77_inplace_piece_t *piece);
// Whether [addr, addr + len) of the window may be erased or programmed: the settings ring, and with writes on the
// journal and the codeplug sectors above (an EEPROM sector with any codeplug byte; its other bytes must not change)
bool gd77_inplace_writable(uint32_t addr, uint32_t len);
// Codeplug writes in place on or off (off at start-up); the board turns them on only with the rewrite pointer clear
// and J0 erased or the core's
void gd77_inplace_set_writes(bool on);
bool gd77_inplace_writes(void);
// Whether an EEPROM byte belongs to the codeplug a write in place may change (above), whatever the switch
bool gd77_eeprom_codeplug_byte(uint32_t ee);
// Whether the EEPROM driver may write [ee, ee + len): the settings ring; with writes on also J0, or bytes that are all
// codeplug bytes
bool gd77_eeprom_writable(uint32_t ee, uint32_t len);
// Whether [nor, nor + len) of the NOR (below 1 MB) may be erased or programmed: with writes on, J1 and the codeplug
// sectors; never otherwise
bool gd77_nor_inplace_writable(uint32_t nor, uint32_t len);
// Whether RadioFoundry may erase or program [addr, addr + len) of a part of nor_size bytes: only inside RadioFoundry's areas, never in
// the first megabyte
bool gd77_storage_writable(uint32_t addr, uint32_t len, uint32_t nor_size);

// --- The radio's own logical codeplug space (read only to RadioFoundry) ---
// Logical addresses 0..0xB1AF are the EEPROM at the same address; 0xB1B0..0x1FFFF are the NOR at logical + 0x70000.
// The four EEPROM bytes at 0xB1B0 are not logical: they hold the target of an interrupted NOR sector rewrite
#define GD77_LOGICAL_SIZE	0x20000u
#define GD77_LOGICAL_EEPROM_END	0xB1B0u
#define GD77_LOGICAL_NOR_OFFSET	0x70000u
#define GD77_REWRITE_PTR	0xB1B0u		// EEPROM: u32 target of a pending rewrite, 0 or 0xFFFFFFFF when none
#define GD77_REWRITE_SCRATCH	0x00D000u	// NOR: the 4 KB copy that rewrite is made from

typedef struct {
	bool eeprom;		// the piece is in the EEPROM (else the NOR)
	uint32_t addr;		// chip address
	uint32_t len;		// bytes in this piece
} gd77_logical_piece_t;

// The first piece of a logical read [logical, logical + len): a read that straddles 0xB1B0 comes back as two pieces,
// call again with the rest. False when the range is outside the logical space or len is 0
bool gd77_logical_piece(uint32_t logical, uint32_t len, gd77_logical_piece_t *out);

#endif
