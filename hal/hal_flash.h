// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Data flash (external SPI NOR on most radios)
#ifndef HAL_FLASH_H
#define HAL_FLASH_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

// Where the core keeps its data in the board's data flash. Every area is whole erase units. A size of 0 means the
// board has no such area (the feature then runs from RAM only, or is refused)
typedef struct {
	// The settings store (core/settings): a ring of at least 2 erase units, written record by record
	uint32_t settings_addr;
	uint32_t settings_size;
	// The sector journal (core/storage): 2 erase units, a copy of the sector being rewritten and its header, so a
	// power cut during a codeplug sector rewrite can be finished at the next boot
	uint32_t journal_addr;
	// The open-firmware codeplug (docs/spec/open-firmware-cps.md 7): the 64 KB "EEPROM" image and the 1 MB "flash"
	// image as physical addresses (the STM32 radios: 0 and 0x20000), and the end of the area an open-firmware CPS may
	// write
	uint32_t openfw_eeprom;
	uint32_t openfw_flash;
	uint32_t openfw_end;
	// The calibration window the open-firmware CPS reads and writes (open-firmware-cps.md 2.2), 0 size if none
	uint32_t calibration_addr;
	uint32_t calibration_size;
	// Reserved for the native codeplug (docs/spec/codeplug-native.md); never written by the open-firmware CPS
	uint32_t native_addr;
	uint32_t native_size;
	// Scratch for a whole new codeplug image before it replaces the stored one (the TFTP codeplug write,
	// docs/spec/tftp.md 4): outside every area above, never written by the open-firmware CPS. 0 size: no staged writes
	uint32_t staging_addr;
	uint32_t staging_size;
	// Satellite TLE data (docs/spec/satellite.md): separate from update staging so TFTP and CPS-fast never share it
	uint32_t satellite_addr;
	uint32_t satellite_size;
} hal_flash_map_t;

// The end of the highest area of a map whose flash erases in units of erase_size (an area of size 0 is none): a chip
// smaller than this can't hold the map, and a driver then offers none (an address past the chip fails, it never
// wraps to a lower one)
static inline uint32_t hal_flash_map_end(const hal_flash_map_t *m, uint32_t erase_size)
{
	if (m == NULL) {
		return 0;
	}
	const uint32_t ends[] = {
		m->settings_size != 0u ? m->settings_addr + m->settings_size : 0u,
		m->journal_addr + 2u * erase_size,
		m->openfw_eeprom + 0x10000u,
		m->openfw_end,
		m->calibration_size != 0u ? m->calibration_addr + m->calibration_size : 0u,
		m->native_size != 0u ? m->native_addr + m->native_size : 0u,
		m->staging_size != 0u ? m->staging_addr + m->staging_size : 0u,
		m->satellite_size != 0u ? m->satellite_addr + m->satellite_size : 0u,
	};
	uint32_t end = 0;
	for (unsigned i = 0; i < sizeof(ends) / sizeof(ends[0]); i++) {
		end = ends[i] > end ? ends[i] : end;
	}
	return end;
}

// The map a chip of size bytes gets: the board's map when the chip holds it, else its map for a smaller part when that
// fits, else none (nothing is stored). Either may be NULL
static inline const hal_flash_map_t *hal_flash_map_for(const hal_flash_map_t *map, const hal_flash_map_t *small,
						       uint32_t size, uint32_t erase_size)
{
	if (map != NULL && hal_flash_map_end(map, erase_size) <= size) {
		return map;
	}
	if (small != NULL && hal_flash_map_end(small, erase_size) <= size) {
		return small;
	}
	return NULL;
}

typedef struct {
	bool (*init)(void);
	// init takes long (a NAND mount reads every block of its ranges): core calls it after the boot splash is up, right
	// before storage_init. Otherwise the board's board_init calls it, as the other boards' quick probes are
	bool late_init;
	uint32_t size;		// bytes, filled in by init on boards that probe it
	uint32_t erase_size;	// smallest erase unit
	bool (*read)(uint32_t addr, void *buf, uint32_t len);
	// Program already erased bytes; any length and alignment
	bool (*write)(uint32_t addr, const void *buf, uint32_t len);
	bool (*erase)(uint32_t addr);	// one erase_size unit
	// Optional: replace one erase unit with new content of any bits in a single power-cut safe step (the old unit or
	// the new one survives, never a mix). Flash that is copy on write underneath (NAND behind a sector layer) offers
	// it; core/storage then rewrites a codeplug sector with it directly, with no journal and no erase first. NULL: the
	// journaled erase and program
	bool (*replace)(uint32_t addr, const void *data);
	// Optional: finish what earlier writes left pending (a block-mapped NAND range keeps one copy open until its last
	// page, docs/spec/nand-blocks.md), so a power cut can't take it back. Called after each codeplug or ID database
	// write session (storage_sync). NULL: every write is final when it returns
	bool (*sync)(void);
	const hal_flash_map_t *map;	// NULL: no areas for the core (nothing is stored)
	// Optional (NULL: not known): the chip's ID as init read it, manufacturer << 16 | device (SPI NOR: memory type << 8
	// | capacity code; SPI NAND: the device byte), 0 when nothing answered. No bus transfer: the support info reads it
	uint32_t (*jedec)(void);
} hal_flash_t;

// A range of the flash that the driver left unmounted because it holds data RadioFoundry didn't write (a NAND ID
// database range, docs/spec/nand-blocks.md 3): foreign() true while it does, and its claim (storage_claim): that data
// erased, the range's factory bad blocks and everything outside the range untouched, then mounted; false when no range
// is foreign or the range still doesn't mount. Const, apart from hal_flash_t (RAM in every flash driver)
typedef struct {
	bool (*foreign)(void);
	bool (*claim)(void);
} hal_flash_range_t;

// Another memory for the settings ring alone, used when the data flash has no map (board_t.settings_flash): its own
// hal_flash_t, whose map names only the settings area. Its erase unit holds whole 256-byte slots and may be smaller
// than the data flash's
typedef struct {
	const hal_flash_t *flash;
	// Before the first read, once: memory the driver keeps (the sector buffer nothing else needs then). False: the
	// memory doesn't answer, and the settings run from RAM
	bool (*attach)(void *mem, uint32_t len);
} hal_settings_flash_t;

#endif
