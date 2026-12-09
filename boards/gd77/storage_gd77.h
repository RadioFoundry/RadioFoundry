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

// The map the core gets for a NOR part of nor_size bytes (as probed), NULL when the part is too small or unknown
const hal_flash_map_t *gd77_storage_map(uint32_t nor_size);
// Whether RadioFoundry may erase or program [addr, addr + len) of a part of nor_size bytes: only inside RadioFoundry's areas, never in
// the first megabyte
bool gd77_storage_writable(uint32_t addr, uint32_t len, uint32_t nor_size);

// --- A 1 MB part: the codeplug where the radio's open firmware keeps it (open-firmware-cps.md 3, MK22 row) ---
// The core sees one flash space: the NOR at 0..0xFFFFF and the EEPROM at GD77_1MB_EE_WINDOW.. (the EEPROM image's usual
// place). The open-firmware images are the radio's own: EEPROM image = the EEPROM, flash image = the NOR from 0 (custom
// data at 0, DMR ID database at 0x30000 and 0xB8000, codeplug at 0x7B000). RadioFoundry's settings ring and journal
// take 0x10000..0x19FFF, which the open firmware leaves to the vendor firmware's data. Everything may be written but
// the two calibration sectors: OpenGD77's working copy at 0x0F000 and the factory copy at 0x8F000
#define GD77_1MB_NOR_SIZE	0x100000u
#define GD77_1MB_EE_WINDOW	0x100000u	// core address of EEPROM byte 0
#define GD77_1MB_SIZE		(GD77_1MB_EE_WINDOW + GD77_EEPROM_SIZE)
#define GD77_1MB_SETTINGS	0x010000u	// settings ring, 8 sectors
#define GD77_1MB_SETTINGS_SIZE	0x008000u
#define GD77_1MB_JOURNAL	0x018000u	// sector journal, 2 sectors
#define GD77_1MB_CAL_WORK	0x00F000u	// calibration sectors, never written: OpenGD77's working copy (read first)
#define GD77_1MB_CAL_FACTORY	0x08F000u	// ... and the factory copy
#define GD77_EE_KV_AREA		0x00E000u	// RadioFoundry's codeplug settings area in the EEPROM image, 4 KB
// What the open-firmware CPS tools write, which RadioFoundry reads in place (open-firmware-cps.md 7.1, 7.5)
#define GD77_1MB_CODEPLUG	0x07B000u	// the codeplug's flash part, to 0x8EE60
#define GD77_1MB_CODEPLUG_END	0x08F000u
#define GD77_1MB_IDDB1		0x030000u	// DMR ID database: header and area 1, 256 KB
#define GD77_1MB_IDDB1_END	0x070000u
#define GD77_1MB_IDDB2		0x0B8000u	// area 2, to the NOR's end
#define GD77_1MB_IDDB2_VP	0x090000u	// format 'n': area 2 from the voice prompt header (0x8F400, in the calibration
						// sector) on
#define GD77_EE_CP1		0x0080u		// the EEPROM image's two parts
#define GD77_EE_CP1_END		0x6060u
#define GD77_EE_CP2		0x7500u		// (holds the EEPROM calibration place 0x7C00, gd77_cal)
#define GD77_EE_CP2_END		0xB000u

// The 1 MB map, and whether the core may erase or program [addr, addr + len) of its flash space
const hal_flash_map_t *gd77_storage_map_1mb(void);
bool gd77_storage_writable_1mb(uint32_t addr, uint32_t len);

// RadioFoundry's first start on a 1 MB part (hal_flash_t.first_start, flash_gd77.c; hardware-gd77.md 6.2): every NOR
// sector and EEPROM byte RadioFoundry doesn't read is set blank, so nothing of the firmware before it stays. Kept: both
// calibration sectors, the settings ring and journal (the core's), the codeplug (both EEPROM parts and the flash part)
// and a DMR ID database with a header RadioFoundry reads ("Id"). Pure, for the tests
typedef enum {
	GD77_IDDB_NONE,		// no database: its areas are cleared
	GD77_IDDB_AREAS,	// areas 1 and 2 kept
	GD77_IDDB_VP,		// format 'n': area 1 and area 2 in the voice prompt area kept
} gd77_iddb_kind_t;
gd77_iddb_kind_t gd77_iddb_kind(const uint8_t header[3]);
// Whether the first start keeps the NOR sector at addr (4 KB aligned)
bool gd77_first_start_keeps_sector(uint32_t addr, gd77_iddb_kind_t iddb);
// The EEPROM ranges the first start clears: range i as [*start, *end); false past the last
bool gd77_first_start_ee_range(uint8_t i, uint32_t *start, uint32_t *end);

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
