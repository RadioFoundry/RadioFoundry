// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The data flash map nand_d578uv.c gives the storage, with satellite tracking built in: the store answers the host's
// first request, takes a TLE through the debug link's command and writes nothing outside its own area.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d578uv.h"
#include "mcu_io.h"
#include "pins.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "satellite/channels.h"
#include "satellite/store.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

const board_t board = { .name = "d578uv-map-test", .flash = &sim_flash };

void storage_lock(void) { }
void storage_unlock(void) { }
void storage_quick_lock(void) { }
void storage_quick_unlock(void) { }

bool satellite_channels_sync_schedule(void) { return false; }
satellite_channels_sync_status_t satellite_channels_sync_status(void) { return SATELLITE_CHANNELS_SYNC_IDLE; }

// The pins and the shared NAND driver: only the configuration the board hands over matters here
mcu_gpio_t fake_port[5];
void mcu_pin_out(mcu_gpio_t *p, uint16_t pins, bool level, bool od) { (void)p; (void)pins; (void)level; (void)od; }
void mcu_pin_in(mcu_gpio_t *p, uint16_t pins, mcu_pull_t pull) { (void)p; (void)pins; (void)pull; }
void mcu_pin_write(mcu_gpio_t *p, uint16_t pins, bool level) { (void)p; (void)pins; (void)level; }
bool mcu_pin_read(mcu_gpio_t *p, uint16_t pin) { (void)p; (void)pin; return false; }

static const nand_store_cfg_t *cfg;
bool nand_store_init(const nand_store_cfg_t *c)
{
	cfg = c;
	return true;
}

static uint8_t reply[256];

static size_t command(const uint8_t *req, size_t len)
{
	memset(reply, 0xEE, sizeof(reply));
	return debuglink_cmd_satellite(req, (uint16_t)len, reply, sizeof(reply));
}

static void put(uint8_t *p, uint32_t v, unsigned bytes)
{
	for (unsigned i = 0; i < bytes; i++) {
		p[i] = (uint8_t)(v >> (8u * i));
	}
}

static void test_push(void)
{
	static const char name[] = "ISS";
	static const char line1[] = "1 25544U 98067A   08264.51782528 -.00002182  00000-0 -11606-4 0  2927";
	static const char line2[] = "2 25544  51.6416 247.4627 0006703 130.5360 325.0288 15.72125391563537";
	uint8_t record[5u + 3u + 2u * SATELLITE_TLE_LINE_LENGTH], req[64];
	put(record, 25544u, 4);
	record[4] = 3u;
	memcpy(record + 5, name, 3);
	memcpy(record + 8, line1, SATELLITE_TLE_LINE_LENGTH);
	memcpy(record + 8 + SATELLITE_TLE_LINE_LENGTH, line2, SATELLITE_TLE_LINE_LENGTH);
	uint32_t crc = storage_crc32(0, record, sizeof(record));

	req[0] = DL_SAT_OP_INFO;
	CHECK(command(req, 1) == 6u && reply[0] == DL_ST_OK && reply[4] == 0u);

	req[0] = DL_SAT_OP_BEGIN;
	put(req + 1, 1u, 2);
	put(req + 3, sizeof(record), 2);
	put(req + 5, crc, 4);
	CHECK(command(req, 9) == 3u && reply[0] == DL_ST_OK);
	uint8_t id[2] = { reply[1], reply[2] };
	for (size_t at = 0; at < sizeof(record);) {
		size_t n = sizeof(record) - at < 59u ? sizeof(record) - at : 59u;
		req[0] = DL_SAT_OP_DATA;
		memcpy(req + 1, id, 2);
		put(req + 3, (uint32_t)at, 2);
		memcpy(req + 5, record + at, n);
		CHECK(command(req, 5u + n) == 3u && reply[0] == DL_ST_OK);
		at += n;
	}
	req[0] = DL_SAT_OP_COMMIT;
	memcpy(req + 1, id, 2);
	put(req + 3, crc, 4);
	command(req, 7);
	CHECK(reply[0] == DL_ST_OK);
	req[0] = DL_SAT_OP_INFO;
	CHECK(command(req, 1) == 6u && reply[0] == DL_ST_OK && reply[4] == 1u);
}

int main(void)
{
	CHECK(d578uv_nand_init() && cfg != NULL);
	const hal_flash_map_t *m = cfg->map;
	// The device as nand_store sizes it: the sector layer and the ID database's range
	uint32_t size = cfg->sectors * NAND_SECTORS_SECTOR +
			(uint32_t)cfg->ext_logical * cfg->nand->pages_per_block * cfg->nand->page_size;
	sim_flash_create(size, m);
	uint8_t *before = malloc(size);
	CHECK(storage_init() && before != NULL);
	memcpy(before, sim_flash_data, size);

	test_push();

	uint32_t end = m->satellite_addr + m->satellite_size;
	CHECK(memcmp(before, sim_flash_data, m->satellite_addr) == 0);
	CHECK(end <= size && memcmp(before + end, sim_flash_data + end, size - end) == 0);
	CHECK(m->staging_addr + m->staging_size <= m->satellite_addr && storage_staging_size() == m->staging_size);
	CHECK(sim_flash_violations() == 0);
	free(before);
	sim_flash_free();
	printf("# d578uvFlashMapTest %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
	return failures ? 1 : 0;
}
