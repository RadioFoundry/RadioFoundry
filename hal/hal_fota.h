// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA staging area (docs/spec/fota.md): flash where a new image is received before the first stage installs it.
// Internal flash, NAND or NOR behind one interface, which the application and the stage both use. Offsets are inside
// the area; an implementation refuses anything outside it.
#ifndef HAL_FOTA_H
#define HAL_FOTA_H

#include <stdbool.h>
#include <stdint.h>

typedef struct fota_flash {
	void *ctx;
	uint32_t size;		// bytes
	uint32_t erase_size;	// erase unit, a power of two
	uint32_t prog_size;	// program unit, a power of two; each unit is programmed once between erases
	// False on a refused range or a failed operation; read also on an uncorrectable read (a torn program)
	bool (*read)(void *ctx, uint32_t off, void *dst, uint32_t len);
	bool (*erase)(void *ctx, uint32_t off);		// the erase unit at off (aligned)
	bool (*program)(void *ctx, uint32_t off, const void *src, uint32_t len);	// aligned, whole units
} fota_flash_t;

// External staging (docs/spec/fota.md 3): the new image and a copy of the running one in a flash of their own, which
// may remap its blocks (a NAND layer that moves blocks around bad ones). The plan freezes the map, so the stage reads
// the blocks where they are: physical block map(b) << shift for the image's block b
typedef struct {
	fota_flash_t flash;	// the images as the application writes and reads them
	uint8_t shift;		// log2 of the bytes a block of the map spans
	// Block b's physical block, once every write so far is in place (a NAND layer commits its open block first);
	// false when b was never written: the stage reads it as 0xFF throughout. NULL: no remapping (physical = b)
	bool (*map)(uint32_t b, uint16_t *phys);
	// The chip answers and its layer is in use; false: no staging now (INFO gives no room, START is refused) while the
	// radio runs on. NULL: always
	bool (*ready)(void);
} fota_image_t;

typedef struct {
	fota_flash_t area;	// the staging area: with an external image, only its first 4 pages (record, plan, scratch)
	fota_flash_t app;	// the application region from app_addr, app_max bytes: read only in the application
	uint32_t app_addr;	// the application's first byte (after the stage), where an install writes
	uint32_t app_max;	// bytes the application may span
	const fota_image_t *image;	// external staging; NULL: the images live in the area and the install swaps them
} hal_fota_t;

#endif
