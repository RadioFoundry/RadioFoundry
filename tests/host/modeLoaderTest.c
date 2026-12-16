// SPDX-License-Identifier: MIT
// Host tests for the mode pack load/swap/fallback state machine (core/mode/mode_loader.c).
#include <stdio.h>
#include <string.h>
#include "mode/mode_loader.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

typedef struct {
	int stop, apply, start, fallback;
	int apply_ok;
	uint8_t last_start;
	uint8_t seen_modes[8];
	int nseen;
} fake_t;

static bool f_stop(void *ctx) { fake_t *f = ctx; f->stop++; return true; }
static bool f_apply(uint8_t mode, const uint8_t *p, size_t n, const mode_pack_header_t *h, void *ctx)
{
	(void)p; (void)n; (void)h;
	fake_t *f = ctx; f->apply++;
	if (f->nseen < 8) f->seen_modes[f->nseen++] = mode;
	return f->apply_ok != 0;
}
static void f_start(uint8_t mode, void *ctx) { fake_t *f = ctx; f->start++; f->last_start = mode; }
static void f_fallback(void *ctx) { fake_t *f = ctx; f->fallback++; }

static size_t make_pack(uint8_t *buf, size_t cap, uint8_t mode, uint16_t api)
{
	const char payload[] = "pack-bytes";
	memset(buf, 0, cap);
	mode_pack_header_t h = {
		.version = MODE_PACK_VERSION, .api_version = api, .mode_id = mode, .flags = 0,
		.uncompressed_len = 1024, .compressed_len = sizeof payload - 1,
		.crc32 = mode_pack_crc32((const uint8_t *)payload, sizeof payload - 1),
	};
	mode_pack_header_encode(buf, &h);
	memcpy(buf + MODE_PACK_HEADER_SIZE, payload, sizeof payload - 1);
	return MODE_PACK_HEADER_SIZE + sizeof payload - 1;
}

int main(void)
{
	fake_t f = { .apply_ok = 1 };
	mode_loader_ops_t ops = { .stop_radio = f_stop, .apply_pack = f_apply, .start_radio = f_start,
				  .fallback_radio = f_fallback, .ctx = &f };
	mode_loader_t l;
	uint8_t pack[128];
	size_t n = make_pack(pack, sizeof pack, MODE_PACK_ID_M17, 7);
	mode_loader_init(&l, &ops, 7, 4096);
	CHECK(l.active_mode == MODE_PACK_ID_NONE && !l.active_loaded);

	// Load valid M17 pack.
	CHECK(mode_loader_load(&l, MODE_PACK_ID_M17, pack, n, false) == MODE_PACK_OK);
	CHECK(l.active_mode == MODE_PACK_ID_M17 && l.active_loaded && l.loads_ok == 1);
	CHECK(f.stop == 1 && f.apply == 1 && f.start == 1 && f.last_start == MODE_PACK_ID_M17 && f.fallback == 0);

	// Same mode while loaded: no stop/apply/start again.
	CHECK(mode_loader_load(&l, MODE_PACK_ID_M17, pack, n, false) == MODE_PACK_OK);
	CHECK(f.stop == 1 && f.apply == 1 && f.start == 1);

	// Busy defers without touching callbacks or state.
	CHECK(mode_loader_load(&l, MODE_PACK_ID_YSF, pack, n, true) == MODE_PACK_ERR_BUSY);
	CHECK(l.active_mode == MODE_PACK_ID_M17 && l.defers == 1 && f.stop == 1 && f.apply == 1);

	// Wrong mode in pack fails validation and falls back to Radio baseline.
	uint8_t ysf[128];
	size_t n2 = make_pack(ysf, sizeof ysf, MODE_PACK_ID_YSF, 7);
	CHECK(mode_loader_load(&l, MODE_PACK_ID_DSTAR, ysf, n2, false) == MODE_PACK_ERR_MODE);
	CHECK(l.active_mode == MODE_PACK_ID_NONE && !l.active_loaded && l.load_failures == 1);
	CHECK(f.fallback == 1 && f.start == 1);

	// Wrong API fails; apply failure also restores Radio and does not start the pack.
	uint8_t badapi[128];
	size_t n3 = make_pack(badapi, sizeof badapi, MODE_PACK_ID_YSF, 8);
	CHECK(mode_loader_load(&l, MODE_PACK_ID_YSF, badapi, n3, false) == MODE_PACK_ERR_API);
	CHECK(f.fallback == 2);
	f.apply_ok = 0;
	CHECK(mode_loader_load(&l, MODE_PACK_ID_YSF, ysf, n2, false) == MODE_PACK_ERR_CRC);
	CHECK(l.active_mode == MODE_PACK_ID_NONE && f.start == 1 && f.fallback == 3);

	// Apply succeeds now: load YSF, then switch to M17 with a valid M17 pack.
	f.apply_ok = 1;
	CHECK(mode_loader_load(&l, MODE_PACK_ID_YSF, ysf, n2, false) == MODE_PACK_OK);
	CHECK(l.active_mode == MODE_PACK_ID_YSF && f.last_start == MODE_PACK_ID_YSF);
	CHECK(mode_loader_load(&l, MODE_PACK_ID_M17, pack, n, false) == MODE_PACK_OK);
	CHECK(l.active_mode == MODE_PACK_ID_M17 && f.last_start == MODE_PACK_ID_M17);

	// Unload returns to Radio and runs callbacks.
	int fb_before = f.fallback;
	mode_loader_unload(&l);
	CHECK(l.active_mode == MODE_PACK_ID_NONE && !l.active_loaded && f.fallback == fb_before + 1);
	printf("modeLoaderTest: ok\n");
	return 0;
}
