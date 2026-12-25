// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// codeplug_power_migrate on a simulated NOR flash: a radio that went from five power levels (bytes spread over the
// scale) to seven (one byte per level) keeps each saved channel at the level nearest its old power, once, with one
// write per flash sector; a second run, or one after a power cut part way, changes nothing the first pass wrote
#include <stdio.h>
#include <string.h>
#include "codeplug/codeplug.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}

#define FLASH_SIZE	0x200000u
#define EE		0x000000u
#define FL		0x020000u
#define CH_POWER	0x19u

static const hal_flash_map_t map = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = EE, .openfw_flash = FL, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};

static band_t bands[] = { { 400000000, 480000000, true } };

// Before: 100 mW, 1, 5, 25, 45 W. Now: 1, 2.5, 5, 10, 15, 25, 35 W
static const uint8_t legacy[5] = { 0, 0, 2, 5, 6 };

const board_t board = { .name = "test", .bands = bands, .band_count = 1, .power_count = 7,
			.power_legacy_count = 5, .power_legacy = legacy, .flash = &sim_flash };

#define CHANNELS	44u	// bytes 1..10, then 0 (the radio's power), four times: channels 1-39 in one sector, 40-44 the next

static uint32_t addr(uint16_t n)
{
	return EE + 0x3790u + 56u * (n - 1u);	// channels 1..128 (open-firmware-cps.md 7.3.3)
}

static uint8_t old_byte(uint16_t n)
{
	return (uint8_t)((n - 1u) % 11u + 1u) % 11u;
}

static uint8_t level(uint16_t n)
{
	channel_t c;
	CHECK(codeplug_channel(n, &c));
	return c.power;
}

static void load_old(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	codeplug_init();
	for (uint16_t n = 1; n <= CHANNELS; n++) {
		channel_t c;
		memset(&c, 0, sizeof(c));
		snprintf(c.name, sizeof(c.name), "Ch %u", n);
		c.rx_hz = c.tx_hz = 446000000u + n * 12500u;
		c.power = CODEPLUG_POWER_DEFAULT;
		c.color_code = 1;
		c.timeslot = 1;
		CHECK(codeplug_set_channel(n, &c));
		uint8_t b = old_byte(n);	// as the five-level firmware saved it
		CHECK(storage_write(addr(n) + CH_POWER, &b, 1));
	}
	CHECK(codeplug_reload() == CODEPLUG_OPENFW);
}

// The five-level spread: 1-2 100 mW, 3-4 1 W, 5-6 5 W, 7-8 25 W, 9-10 45 W; the nearest level now by power
static const uint8_t want[10] = { 0, 0, 0, 0, 2, 2, 5, 5, 6, 6 };

static void check_migrated(void)
{
	for (uint16_t n = 1; n <= CHANNELS; n++) {
		uint8_t b = old_byte(n);
		CHECK(level(n) == (b == 0 ? CODEPLUG_POWER_DEFAULT : want[b - 1u]));
	}
}

int main(void)
{
	load_old();
	CHECK(level(6) == 3);	// unmigrated, 5 W reads as 10 W
	CHECK(codeplug_power_migrate(7) == CODEPLUG_MIGRATE_NONE);	// the board's count: nothing
	CHECK(codeplug_power_migrate(3) == CODEPLUG_MIGRATE_NONE);	// another one: nothing
	CHECK(level(6) == 3);
	uint32_t before = codeplug_serial();
	uint32_t e0 = sim_flash_erases(addr(1)), e1 = sim_flash_erases(addr(CHANNELS));
	CHECK((addr(1) & ~0xFFFu) != (addr(CHANNELS) & ~0xFFFu));
	CHECK(codeplug_power_migrate(5) == CODEPLUG_MIGRATE_DONE);
	CHECK(codeplug_serial() != before);
	// Each sector of channels rewritten once, however many of its channels changed
	CHECK(sim_flash_erases(addr(1)) == e0 + 1u && sim_flash_erases(addr(CHANNELS)) == e1 + 1u);
	check_migrated();
	// Run again (the count not saved): nothing changes
	uint8_t bytes[CHANNELS];
	for (uint16_t n = 1; n <= CHANNELS; n++) {
		CHECK(sim_flash.read(addr(n) + CH_POWER, &bytes[n - 1u], 1));
	}
	before = codeplug_serial();
	e0 = sim_flash_erases(addr(1));
	CHECK(codeplug_power_migrate(5) == CODEPLUG_MIGRATE_DONE);
	CHECK(codeplug_serial() == before && sim_flash_erases(addr(1)) == e0);
	for (uint16_t n = 1; n <= CHANNELS; n++) {
		uint8_t b;
		CHECK(sim_flash.read(addr(n) + CH_POWER, &b, 1) && b == bytes[n - 1u]);
	}
	// A settings record from before the count was stored (0) is read as the old count
	load_old();
	CHECK(codeplug_power_migrate(0) == CODEPLUG_MIGRATE_DONE);
	check_migrated();
	// A write that fails: FAILED, so the caller keeps the old count and the next start runs it again
	load_old();
	sim_flash_bad_range(addr(CHANNELS) & ~0xFFFu, 0x1000u);
	CHECK(codeplug_power_migrate(5) == CODEPLUG_MIGRATE_FAILED);
	sim_flash_bad_range(0, 0);
	CHECK(storage_init());	// the next start: the journal puts the sector back
	CHECK(codeplug_reload() == CODEPLUG_OPENFW);
	CHECK(codeplug_power_migrate(5) == CODEPLUG_MIGRATE_DONE);
	check_migrated();
	// A power cut anywhere in the pass, then the start after it runs the pass again: the same levels as one clean pass
	unsigned cuts = 0;
	for (uint32_t cut = 1; cut < 20000u; cut = cut < 64u ? cut * 2u : cut + 997u) {
		load_old();
		sim_flash_cut_after(cut);
		codeplug_migrate_t r = codeplug_power_migrate(5);
		bool was_cut = sim_flash_is_cut();
		sim_flash_cut_after(0);
		sim_flash_power_on();
		if (!was_cut) {
			CHECK(r == CODEPLUG_MIGRATE_DONE);
			break;
		}
		cuts++;
		CHECK(storage_init());
		CHECK(codeplug_reload() == CODEPLUG_OPENFW);
		CHECK(codeplug_power_migrate(5) == CODEPLUG_MIGRATE_DONE);
		check_migrated();
	}
	CHECK(cuts >= 5);
	printf("# %u power cuts through a migration, each rerun to the same levels\n", cuts);
	printf(failures ? "# codeplugPowerMigrateTest FAILED (%d)\n" : "# codeplugPowerMigrateTest PASSED\n", failures);
	return failures ? 1 : 0;
}
