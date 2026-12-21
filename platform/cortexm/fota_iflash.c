// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA staging area and the application region in the MCU's own flash (hal_fota.h), through the platform's flash
// writer (its iflash.h: iflash_read, iflash_erase, iflash_program, IFLASH_PAGE, IFLASH_UNIT). The board names the area
// in its board.mk (BOARD_FOTA_AREA, BOARD_FOTA_SIZE: FOTA_AREA_ADDR, FOTA_AREA_SIZE here); the application runs from
// FOTA_APP_ADDR up to the area. Shared by the application and the first stage; in the application the app region
// only reads. A board that stages the image in its external flash (BOARD_FOTA_IMAGE) gives board_fota_image, and the
// area holds the plan and the record only; the first stage reads that image through its own step instead.
#if defined(BOOT_STAGE)
#define FOTA_IFLASH_ON	1
#define APP_WRITABLE	true
#else
#include "config.h"
#define FOTA_IFLASH_ON	CONFIG_FOTA
#define APP_WRITABLE	false
#endif

#if FOTA_IFLASH_ON
#include <stdint.h>
#include "hal_fota.h"
#include "iflash.h"

#if !defined(FOTA_AREA_ADDR) || !defined(FOTA_AREA_SIZE) || !defined(FOTA_APP_ADDR)
#error "CONFIG_FOTA needs the board's FOTA area (board.mk BOARD_FOTA_AREA, BOARD_FOTA_SIZE)"
#endif

typedef struct {
	uint32_t base, size;
	bool writable;
} region_t;

static bool rd(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	const region_t *r = ctx;
	return off <= r->size && len <= r->size - off && iflash_read(r->base + off, dst, len);
}

static bool er(void *ctx, uint32_t off)
{
	const region_t *r = ctx;
	return r->writable && off < r->size && iflash_erase(r->base + off);
}

static bool pg(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	const region_t *r = ctx;
	return r->writable && off <= r->size && len <= r->size - off && iflash_program(r->base + off, src, len);
}

#define APP_MAX		((uint32_t)(FOTA_AREA_ADDR) - (uint32_t)(FOTA_APP_ADDR))
#if FOTA_BOARD_IMAGE && !defined(BOOT_STAGE)
extern const fota_image_t board_fota_image;
#endif

static const region_t area_r = { FOTA_AREA_ADDR, FOTA_AREA_SIZE, true };
static const region_t app_r = { FOTA_APP_ADDR, APP_MAX, APP_WRITABLE };

const hal_fota_t iflash_fota = {
	.area = { (void *)&area_r, FOTA_AREA_SIZE, IFLASH_PAGE, IFLASH_UNIT, rd, er, pg },
	.app = { (void *)&app_r, APP_MAX, IFLASH_PAGE, IFLASH_UNIT, rd, er, pg },
	.app_addr = FOTA_APP_ADDR,
	.app_max = APP_MAX,
#if FOTA_BOARD_IMAGE && !defined(BOOT_STAGE)
	.image = &board_fota_image,
#endif
};
#endif
