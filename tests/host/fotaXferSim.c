// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA transfer engine (core/fota/fota_xfer.c) behind debug link frames on stdin / stdout, for fota_push_check.py to
// drive with tools/fota/fota_push.py: DL_CMD_FOTA, INFO_CHIP (the token) and VERSION (model TEST-1, from the stamp; a Bluetooth link or, FOTA_SIM_KEPT=1, kept). The app region starts with the image named
// first; a third argument N drops every Nth DATA request unanswered and loses every (N+1)th reply after taking the
// chunk; a fourth argument M answers every Mth request of any command as one that arrived damaged (DL_CMD_ERROR, bad
// CRC), every third of those with a damaged seq. At the end of the input, after an install, the BL2 runs and the app region goes to the file named
// second. With FOTA_SIM_EXT=1 in the environment the image is staged in an external flash (hal_fota_t.image): 4 KB units
// programmed whole, in order. With FOTA_SIM_SIGNED=1 the radio takes signed images only, as a build without
// CONFIG_FOTA_UNSIGNED does.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "fota/fota_xfer.h"
#include "fota/fota_stage.h"
#include "fota/fota_format.h"
#include "debuglink/debuglink_proto.h"

#define UNIT		8192u
#define QW		16u
#define APP_PAGES	40u
#define AREA_PAGES	64u
#define APP_ADDR	0x0800E000u
#define BOARD		"testboard"
#define TOKEN		0x1234u
#define CMD_VERSION	DL_CMD_VERSION
#define CMD_INFO_CHIP	DL_CMD_INFO_CHIP
#define CMD_FOTA	DL_CMD_FOTA
#define CMD_ERROR	DL_CMD_ERROR

typedef struct {
	uint8_t *mem, *used;
	uint32_t size;
} sim_t;

static uint8_t app_mem[APP_PAGES * UNIT], area_mem[AREA_PAGES * UNIT];
static uint8_t app_used[APP_PAGES * UNIT / QW], area_used[AREA_PAGES * UNIT / QW];
static sim_t app_sim = { app_mem, app_used, sizeof app_mem }, area_sim = { area_mem, area_used, sizeof area_mem };

static bool rd(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	sim_t *s = ctx;
	if (off > s->size || len > s->size - off) {
		return false;
	}
	memcpy(dst, s->mem + off, len);
	return true;
}

static bool er(void *ctx, uint32_t off)
{
	sim_t *s = ctx;
	if (off % UNIT != 0 || off >= s->size) {
		return false;
	}
	memset(s->mem + off, 0xFF, UNIT);
	memset(s->used + off / QW, 0, UNIT / QW);
	return true;
}

static bool pg(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	sim_t *s = ctx;
	if (off % QW != 0 || len % QW != 0 || off > s->size || len > s->size - off) {
		return false;
	}
	for (uint32_t q = off / QW; q < (off + len) / QW; q++) {
		if (s->used[q]) {
			return false;
		}
		s->used[q] = 1;
	}
	memcpy(s->mem + off, src, len);
	return true;
}

static const hal_fota_t hal = {
	.area = { &area_sim, sizeof area_mem, UNIT, QW, rd, er, pg },
	.app = { &app_sim, sizeof app_mem, UNIT, QW, rd, er, pg },
	.app_addr = APP_ADDR,
	.app_max = sizeof app_mem,
};

// The external image: 4 KB units, a program replaces a whole one; blocks in place (an identity map)
#define XU	4096u
static uint8_t x_mem[2u << 20];

static bool x_rd(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	(void)ctx;
	if (off > sizeof x_mem || len > sizeof x_mem - off) {
		return false;
	}
	memcpy(dst, x_mem + off, len);
	return true;
}

static bool x_er(void *ctx, uint32_t off)
{
	(void)ctx;
	if (off % XU != 0 || off >= sizeof x_mem) {
		return false;
	}
	memset(x_mem + off, 0xFF, XU);
	return true;
}

static bool x_pg(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	(void)ctx;
	if (off % XU != 0 || len != XU || off >= sizeof x_mem) {
		return false;
	}
	memcpy(x_mem + off, src, XU);
	return true;
}

static bool x_map(uint32_t b, uint16_t *phys)
{
	*phys = (uint16_t)b;
	return true;
}

static const fota_image_t x_img = { { NULL, sizeof x_mem, XU, XU, x_rd, x_er, x_pg }, 16u, x_map, NULL };
static const hal_fota_t hal_x = {
	.area = { &area_sim, FOTA_PG_META * UNIT, UNIT, QW, rd, er, pg },
	.app = { &app_sim, sizeof app_mem, UNIT, QW, rd, er, pg },
	.app_addr = APP_ADDR,
	.app_max = sizeof app_mem,
	.image = &x_img,
};

static int restarts;
static uint8_t restart(uint32_t token)
{
	if (token != TOKEN) {
		return 3;
	}
	restarts++;
	return 0;
}

static fota_xfer_cfg_t cfg = { &hal, BOARD, restart, true, NULL, NULL, NULL, NULL, NULL };

static uint16_t crc16(const uint8_t *p, size_t n)
{
	uint16_t c = 0xFFFF;
	while (n--) {
		c ^= (uint16_t)(*p++ << 8);
		for (int k = 0; k < 8; k++) {
			c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1);
		}
	}
	return c;
}

static void reply(uint8_t cmd, uint8_t seq, const uint8_t *p, size_t n)
{
	uint8_t f[6 + 1024 + 2];
	f[0] = 0xA5;
	f[1] = 0x5A;
	f[2] = cmd;
	f[3] = seq;
	f[4] = (uint8_t)n;
	f[5] = (uint8_t)(n >> 8);
	memcpy(f + 6, p, n);
	const uint16_t c = crc16(f + 2, 4 + n);
	f[6 + n] = (uint8_t)c;
	f[7 + n] = (uint8_t)(c >> 8);
	if (write(1, f, 8 + n) != (ssize_t)(8 + n)) {
		_exit(2);
	}
}

static int get(void)
{
	uint8_t b;
	return read(0, &b, 1) == 1 ? b : -1;
}

static const fota_flash_t *x_image(void)
{
	return &x_img.flash;
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: fotaXferSim old.bin out.bin [drop_every [damage_every]]\n");
		return 2;
	}
	const unsigned drop = argc > 3 ? (unsigned)atoi(argv[3]) : 0u;
	const unsigned damage = argc > 4 ? (unsigned)atoi(argv[4]) : 0u;
	memset(app_mem, 0xFF, sizeof app_mem);
	memset(area_mem, 0xFF, sizeof area_mem);
	memset(x_mem, 0x5A, sizeof x_mem);	// leftovers
	const char *ext = getenv("FOTA_SIM_EXT");
	const bool external = ext != NULL && strcmp(ext, "1") == 0;
	if (external) {
		cfg.hal = &hal_x;
	}
	const char *only = getenv("FOTA_SIM_SIGNED");
	cfg.unsigned_ok = only == NULL || strcmp(only, "1") != 0;
	FILE *f = fopen(argv[1], "rb");
	if (f == NULL) {
		return 2;
	}
	const size_t old_len = fread(app_mem, 1, sizeof app_mem, f);
	fclose(f);
	memset(app_used, 1, (old_len + QW - 1u) / QW);
	fota_xfer_init(&cfg);

	static uint8_t req[300], out[1024];
	unsigned datas = 0, frames = 0, damaged = 0;
	for (;;) {
		int c = get();
		if (c < 0) {
			break;
		}
		if (c != 0xA5 || get() != 0x5A) {
			continue;
		}
		uint8_t h[4];
		bool eof = false;
		for (int k = 0; k < 4 && !eof; k++) {
			const int b = get();
			eof = b < 0;
			h[k] = (uint8_t)b;
		}
		const size_t n = (size_t)h[2] | (size_t)h[3] << 8;
		if (eof || n > sizeof req) {
			break;
		}
		for (size_t k = 0; k < n + 2u && !eof; k++) {
			const int b = get();
			eof = b < 0;
			req[k] = (uint8_t)b;
		}
		if (eof) {
			break;
		}
		uint8_t body[4 + sizeof req];
		memcpy(body, h, 4);
		memcpy(body + 4, req, n);
		if (crc16(body, 4 + n) != (uint16_t)(req[n] | req[n + 1u] << 8)) {
			continue;
		}
		if (damage && ++frames % damage == 0) {
			const uint8_t e[2] = { 5, h[0] };	// DL_ST_BAD_CRC, the command as far as it got
			reply(CMD_ERROR, ++damaged % 3u == 0 ? (uint8_t)(h[1] ^ 0x55u) : h[1], e, sizeof e);
			continue;
		}
		if (h[0] == CMD_INFO_CHIP) {
			uint8_t r[30] = { 0 };
			r[7] = TOKEN & 0xFF;	// UID word 0, after the status, ID code and flash size
			r[8] = TOKEN >> 8;
			reply(h[0] | 0x80u, h[1], r, sizeof r);
			continue;
		}
		if (h[0] == CMD_VERSION) {
			// FOTA_SIM_KEPT=1: the model from the board's model word, the image's stamp blank (image-stamp.md)
			const char *kept = getenv("FOTA_SIM_KEPT");
			static const char v[] = "\0board=testboard\nmodel=TEST-1\nmodel_from=stamp\nfeatures=BT_HOSTLINK,HOSTLINK\n";
			static const char vk[] = "\0board=testboard\nmodel=TEST-1\nmodel_from=kept\nfeatures=BT_HOSTLINK,HOSTLINK\n";
			if (kept != NULL && kept[0] == '1') {
				reply(h[0] | 0x80u, h[1], (const uint8_t *)vk, sizeof vk - 1u);
			} else {
				reply(h[0] | 0x80u, h[1], (const uint8_t *)v, sizeof v - 1u);
			}
			continue;
		}
		if (h[0] != CMD_FOTA) {
			const uint8_t st = 1;
			reply(CMD_ERROR, h[1], &st, 1);
			continue;
		}
		const bool is_data = n > 0 && req[0] == FOTA_OP_DATA;
		if (is_data && drop && ++datas % drop == 0) {
			continue;	// the request is lost
		}
		const size_t m = fota_xfer_handle(req, n, out, 224);
		if (is_data && drop && datas % (drop + 1u) == 0) {
			continue;	// the reply is lost
		}
		reply(h[0] | 0x80u, h[1], out, m);
	}

	if (restarts > 0) {
		static uint8_t buf[UNIT];
		const fota_stage_io_t io = { &cfg.hal->app, &cfg.hal->area, buf, NULL, BOARD, APP_ADDR,
					    external ? x_image : NULL, NULL, NULL };
		fprintf(stderr, "fotaXferSim: stage leaves state %u\n", fota_stage_run(&io));
	}
	f = fopen(argv[2], "wb");
	if (f == NULL || fwrite(app_mem, 1, sizeof app_mem, f) != sizeof app_mem) {
		return 2;
	}
	fclose(f);
	return 0;
}
