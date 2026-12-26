// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The data flash as a radio starts with it: the platform's own file (platform/stm32f4/spi_flash/spi_flash.c, or with
// -DTEST_HRC7000 platform/hrc7000/flash_spi0.c) on the chip model of spiNorTest.c, with a factory calibration, settings
// and a codeplug sector already on the chip. Every maker's part must give the radio all three back and take a change,
// listed in flash/flash_parts.h or not (an unlisted one read as a flash failure: no settings, codeplug or calibration).
// A chip that doesn't answer, or whose size isn't known, is never written.
#define SPI_NOR_TEST_LIB
#pragma GCC diagnostic ignored "-Wunused-function"	// the generic tests spiNorTest.c runs itself
#include "spiNorTest.c"
#include "platform.h"
#include "semphr.h"
#include "task.h"
#include "flash/flash_parts.h"

static int lock_depth;
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf) { (void)buf; return &lock_depth; }
int xSemaphoreTake(SemaphoreHandle_t m, TickType_t wait) { (void)m; (void)wait; CHECK(lock_depth == 0); lock_depth++; return 1; }
int xSemaphoreGive(SemaphoreHandle_t m) { (void)m; CHECK(lock_depth == 1); lock_depth--; return 1; }
int xTaskGetSchedulerState(void) { return taskSCHEDULER_RUNNING; }

#if TEST_HRC7000

#include "cal/baofeng/baofeng_cal.h"

#define TEST_NAME	"dataFlashHrc7000Test"
#define CODEPLUG_AT	0x720000u
#define CAL_PAGE	0x5000u		// any page of the search range, its last byte 2 (baofeng_cal.c)
#define CAL_TX_CENTER	0x9Bu

TaskHandle_t xTaskGetCurrentTaskHandle(void) { return &lock_depth; }
const char *pcTaskGetName(TaskHandle_t t) { (void)t; return "test"; }
void hrc_pin_out(uint8_t pin, bool level) { (void)pin; (void)level; }
void hrc_pin_write(uint8_t pin, bool level) { (void)pin; bus_select(!level); }
void hrc_ssi_init(uint32_t base, uint16_t baudr) { (void)base; (void)baudr; }
void hrc_ssi_select(uint32_t base, bool active) { (void)base; (void)active; }
bool hrc_ssi_xfer(uint32_t base, const uint8_t *tx, uint8_t *rx, uint32_t len) { (void)base; return bus_xfer(tx, rx, len); }
static unsigned uid_len;
void hrc_chip_set_uid(const uint8_t *id, uint32_t len) { (void)id; uid_len = len; }

static const hal_flash_map_t radio_map = {
	.settings_addr = 0x700000u, .settings_size = 0x8000u, .journal_addr = 0x708000u,
	.openfw_flash = CODEPLUG_AT, .openfw_end = 0xF00000u,
};
static const hrc_flash_cfg_t radio_cfg = { .cs_pin = 1, .write_floor = 0x700000u, .map = &radio_map };

static bool radio_flash_init(void)
{
	uid_len = 0;
	hrc_flash_spi0_configure(&radio_cfg);
	bool ok = hrc_flash_spi0.init();
	flash = hrc_flash_spi0;
	CHECK((uid_len != 0) == ok);
	return ok;
}

static void put_factory_cal(void)
{
	memset(&chip.mem[CAL_PAGE], 0, 0x1000);
	chip.mem[CAL_PAGE + 0x016] = CAL_TX_CENTER;
	chip.mem[CAL_PAGE + 0xFFF] = 2;
}

static bool cal_loads(void)
{
	bool ok = bf_cal_load(&hrc_flash_spi0, 0);
	CHECK(ok == bf_cal_valid() && bf_cal_tx_center() == (ok ? CAL_TX_CENTER : 0x80u));
	return ok;
}

#else

#include "spi_flash/spi_flash_board.h"
#include "uvf.h"

#define TEST_NAME	"dataFlashStm32Test"
#define CODEPLUG_AT	0x20000u

void stm32_pin_out(GPIO_TypeDef *port, uint16_t pins, bool level, bool od) { (void)port; (void)pins; (void)level; (void)od; }
void stm32_pin_af(GPIO_TypeDef *port, uint16_t pins, uint8_t af, bool od, uint32_t pull) { (void)port; (void)pins; (void)af; (void)od; (void)pull; }
void stm32_pin_write(GPIO_TypeDef *port, uint16_t pins, bool level) { (void)port; (void)pins; bus_select(!level); }
void stm32_spi_master_init(SPI_TypeDef *spi, bool cpol, bool cpha, uint8_t br) { (void)spi; (void)cpol; (void)cpha; (void)br; }
bool stm32_spi_xfer(SPI_TypeDef *spi, const uint8_t *tx, uint8_t *rx, uint32_t len) { (void)spi; return bus_xfer(tx, rx, len); }
const uvf_variant_t uvf_variant = { .cal_k = { { 610, 1000, 850, 1300 }, { 650, 1000, 860, 1700 } } };

static const stm32_spi_flash_cfg_t radio_cfg = { .map = &map16 };

static bool radio_flash_init(void)
{
	bool ok = stm32_spi_flash_init(&radio_cfg);
	flash = stm32_spi_flash;
	CHECK((stm32_spi_flash_device() != 0) == ok);
	return ok;
}

// The factory table in security registers 1 and 2; no working copy on the chip, so it has to come from there
static void put_factory_cal(void)
{
	static const struct { uint16_t at; uint8_t n, v; } rows[] = {
		{ 0x010, 14, 160 }, { 0x020, 14, 64 }, { 0x190, 14, 100 }, { 0x130, 14, 0x70 }, { 0x140, 14, 0x50 },
		{ 0x170, 14, 0x90 }, { 0x180, 14, 0x30 },
	};
	uint8_t t[512];
	memset(t, 0xFF, sizeof(t));
	t[0x009] = 130;
	t[0x00C] = 120;
	for (unsigned r = 0; r < sizeof(rows) / sizeof(rows[0]); r++) {
		memset(&t[rows[r].at], rows[r].v, rows[r].n);
	}
	memcpy(chip.security[0], t, 256);
	memcpy(chip.security[1], t + 256, 256);
}

static bool cal_loads(void)
{
	uvf_cal_point_t p;
	bool ok = uvf_cal_load();
	CHECK(uvf_cal_at(438500000u, &p) == ok && p.valid == ok && p.ref_offset == (ok ? 2 : 0));
	CHECK(!ok || strcmp(uvf_cal_source(), "factory") == 0);
	return ok;
}

#endif

static bool radio_boot(void)
{
	chip_power_on();
	bool ok = radio_flash_init();
	CHECK(storage_init() == ok && storage_ready() == ok);
	settings_init();
	return ok;
}

// A chip as a user's radio holds it: the calibration, a changed setting and a codeplug sector
static void fill_chip(uint8_t *sector)
{
	chip_create(16u << 20, 0xEF, 0x40, 0x18);
	put_factory_cal();
	CHECK(radio_boot());
	settings_begin()->squelch = 7;
	settings_end(1);
	CHECK(settings_flush());
	fill(sector, 5);
	CHECK(storage_write(CODEPLUG_AT, sector, STORAGE_SECTOR));
}

static unsigned saved_squelch(void)
{
	settings_t s;
	settings_read(&s);
	return s.squelch;
}

static void test_accepted(void)
{
	static const struct { uint8_t mfr, type, cap; bool listed; } parts[] = {
		{ 0xEF, 0x40, 0x18, true }, { 0xC8, 0x40, 0x18, true }, { 0x85, 0x20, 0x18, true }, { 0x68, 0x40, 0x18, true },
		{ 0x20, 0x40, 0x18, false }, { 0x5E, 0x40, 0x18, false }, { 0xA1, 0x40, 0x18, false },	// other makers, type 0x40
		{ 0xC2, 0x20, 0x18, false }, { 0x9D, 0x60, 0x18, false }, { 0x1C, 0x70, 0x18, false },	// and other types
		{ 0xEF, 0x70, 0x18, false }, { 0xC2, 0x20, 0x19, false },	// a listed maker's other type; a 32 MB part
	};
	uint8_t a[STORAGE_SECTOR], b[STORAGE_SECTOR];
	for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
		int before = failures;
		CHECK((flash_part_find(FLASH_PART_NOR, parts[i].mfr, parts[i].type) != NULL) == parts[i].listed);
		fill_chip(a);
		chip.id[0] = parts[i].mfr;
		chip.id[1] = parts[i].type;
		chip.id[2] = parts[i].cap;
		uint32_t ops = chip.programs + chip.erases;
		CHECK(radio_boot() && flash.size == 16u << 20 && flash.map != NULL);
		CHECK(flash.jedec() == ((uint32_t)parts[i].mfr << 16 | (uint32_t)parts[i].type << 8 | parts[i].cap));
		CHECK(cal_loads());
		CHECK(saved_squelch() == 7);
		CHECK(flash.read(CODEPLUG_AT, b, sizeof(b)) && memcmp(a, b, sizeof(b)) == 0);
		CHECK(chip.programs + chip.erases == ops);	// starting changes nothing on it
		// A change is saved, and there after the next start
		settings_begin()->squelch = 3;
		settings_end(1);
		CHECK(settings_flush());
		fill(a, 9);
		CHECK(storage_write(CODEPLUG_AT, a, sizeof(a)));
		CHECK(radio_boot() && cal_loads() && saved_squelch() == 3);
		CHECK(flash.read(CODEPLUG_AT, b, sizeof(b)) && memcmp(a, b, sizeof(b)) == 0);
		CHECK(chip.sr_writes == 0 && chip.violations == 0 && chip.selects == chip.deselects);
		if (failures != before) {
			printf("FAIL with part %02X %02X %02X\n", parts[i].mfr, parts[i].type, parts[i].cap);
		}
	}
}

// Nothing answers, or the size code isn't known: no size, defaults, and not one program, erase or status write. The ID
// of a chip that answered still reads back
static void test_refused(void)
{
	static const uint8_t ids[][3] = { { 0xFF, 0xFF, 0xFF }, { 0x00, 0x00, 0x00 }, { 0xEF, 0x40, 0x0F }, { 0xBF, 0x25, 0x41 } };
	uint8_t a[STORAGE_SECTOR];
	for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
		fill_chip(a);
		memcpy(chip.id, ids[i], 3);
		uint32_t ops = chip.programs + chip.erases;
		CHECK(!radio_boot() && flash.size == 0);
		CHECK(!cal_loads());
		CHECK(saved_squelch() != 7);
		settings_begin()->squelch = 3;
		settings_end(1);
		(void)settings_flush();
		CHECK(!storage_write(CODEPLUG_AT, a, sizeof(a)) && !flash.write(CODEPLUG_AT, a, 16) && !flash.erase(CODEPLUG_AT));
		CHECK(chip.programs + chip.erases == ops && chip.sr_writes == 0);
		// a chip that answered shows its ID, so the part can be named and added
		bool answered = ids[i][0] != ids[i][1] || (ids[i][0] != 0x00 && ids[i][0] != 0xFF);
		CHECK(flash.jedec() == (answered ? (uint32_t)ids[i][0] << 16 | (uint32_t)ids[i][1] << 8 | ids[i][2] : 0u));
	}
}

int main(void)
{
	test_accepted();
	test_refused();
	test_commands_sent();
	free(chip.mem);
	printf("# " TEST_NAME " %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
	return failures != 0;
}
