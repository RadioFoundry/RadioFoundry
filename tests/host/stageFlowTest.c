// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the Cortex-M first stage (boot/stage.c) does at a start: the application started when it is whole, the loader
// when its first program unit is erased (an update cut short), when an install left half of each image, and when the
// application asked for it; and the LEDs in the loader, with every LED left lit by the radio's bootloader. The install
// itself is fotaStageTest.c's, the loader's protocol stubLinkTest.c's: both are stand-ins here.
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "stage_platform.h"
#include "hal_crash.h"

#define APP_ADDR	0x0800A000u
static uint32_t app[16];
static uint64_t kept[64];
#define BOOT_BOARD_ID		"testboard"
#define FOTA_APP_ADDR		APP_ADDR
#define FOTA_AREA_ADDR		0x08100000u
#define FOTA_AREA_SIZE		0x8000u
#define BOOT_KEPT_ADDR		((uintptr_t)kept)
#define STAGE_APP_VECTORS	app

// The linker's symbols: no initialized data to copy and nothing to clear
uint32_t _sbss[1], _sdata[1];
#define _ebss	_sbss
#define _edata	_sdata
const uint32_t _sidata[1], boot_vectors[1];
uint8_t _boot_sp[1];

// The library functions the stage brings itself, beside the host's; its Arm assembly left out
#undef memcpy
#undef memset
#undef memcmp
#undef strlen
#undef strncpy
#define memcpy	stage_memcpy
#define memset	stage_memset
#define memcmp	stage_memcmp
#define strlen	stage_strlen
#define strncpy	stage_strncpy
#define __asm(...)
#define volatile(...)	("")
#include "../../boot/stage.c"
#undef volatile
#undef __asm
#undef memset

static int failures, checks;

#define CHECK(cond, ...)                                                                                            \
	do {                                                                                                        \
		checks++;                                                                                           \
		if (!(cond)) {                                                                                      \
			failures++;                                                                                 \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                 \
			printf(__VA_ARGS__);                                                                        \
			printf("\n");                                                                               \
		}                                                                                                   \
	} while (0)

enum { CAME_APP = 1, CAME_LOADER, CAME_RESET };

fake_scb_t fake_scb;
fake_coredebug_t fake_coredebug;
static fake_dwt_t dwt;
static jmp_buf back;
static bool red, green, blue;
static bool lit_before_loader, green_in_loader;
static bool asked;		// the loader's port said the application asked for it
static unsigned no_app_flashes;
static uint8_t last_screen;
static uint8_t fota_state;

fake_dwt_t *fake_dwt(void)
{
	dwt.CYCCNT += 97u;
	return &dwt;
}

void fake_barrier(void)
{
	if (fake_scb.VTOR == APP_ADDR) {
		longjmp(back, CAME_APP);
	}
}

void fake_reset(void)
{
	longjmp(back, CAME_RESET);
}

uint8_t fota_stage_run(const fota_stage_io_t *io)
{
	(void)io;
	return fota_state;
}

const hal_fota_t iflash_fota;

void stage_feed(void)
{
}

void stage_stub_enter(const uint8_t *img, uint32_t len, uint32_t entry)
{
	(void)img;
	(void)len;
	(void)entry;
}

void stage_serial(char out[25])
{
	out[0] = '\0';
}

uint32_t stage_mem_have(void)
{
	return 0;
}

void stage_power_init(uint32_t power)
{
	(void)power;
}

void stage_power_poll(void)
{
}

void stage_sleep_until_host(void)
{
	longjmp(back, CAME_RESET);
}

void boot_gfx_cmd(uint8_t cmd, uint8_t arg)
{
	if (cmd == BOOT_GFX_CMD_SCREEN) {
		last_screen = arg;
	}
}

void boot_gfx_run(const uint8_t *req, uint32_t n)
{
	(void)req;
	(void)n;
}

// A few seconds of loader passes, then back to the test
void loader_run(const loader_port_t *p, uint8_t *buf, uint32_t size, uint32_t idle_ms)
{
	(void)buf;
	(void)size;
	(void)idle_ms;
	asked = p->asked;
	lit_before_loader = red || green || blue;
	green_in_loader = false;
	no_app_flashes = 0;
	for (uint32_t t0 = stub_ms(); stub_ms() - t0 < 3000u;) {
		const bool was = red && blue;
		p->poll();
		no_app_flashes += red && blue && !was;
		green_in_loader |= green;
	}
	longjmp(back, CAME_LOADER);
}

static void leds_off(void)
{
	red = green = blue = false;
}

// Purple
static void led_no_app(bool on)
{
	red = blue = on;
}

const stage_board_t stage_board = { .leds_off = leds_off, .led_no_app = led_no_app };

static crash_boot_t *restart_word(void)
{
	return (crash_boot_t *)(BOOT_KEPT_ADDR + sizeof(crash_record_t));
}

static int start(uint8_t state)
{
	fota_state = state;
	fake_scb.VTOR = 0;
	shown = SCREEN_OFF;
	last_screen = SCREEN_OFF;
	asked = false;
	red = green = blue = true;	// as the radio's bootloader may leave it
	const int came = setjmp(back);
	if (came == 0) {
		boot_main();
	}
	return came;
}

static void whole_app(void)
{
	memset(app, 0, sizeof app);
	app[0] = 0x20018000u;
	app[1] = APP_ADDR + 0x101u;
}

// An update that leaves the stage alone erases the application's first program unit first and writes it last: 4 bytes on
// one platform, 16 on another. Whatever the FOTA record said, such a radio waits in the loader
static void cut_short(void)
{
	static const uint8_t states[] = { FOTA_ST_NONE, FOTA_ST_CONFIRMED, FOTA_ST_FAILED, FOTA_ST_SUPERSEDED, FOTA_ST_ROLLED_BACK };
	for (unsigned unit = 4; unit <= 16u; unit += 12u) {
		for (unsigned i = 0; i < sizeof states; i++) {
			whole_app();
			CHECK(start(states[i]) == CAME_APP, "state %u: a whole application starts", states[i]);
			CHECK(last_screen == SCREEN_OFF, "a normal start leaves the screen to the application");
			memset(app, 0xFF, unit);
			CHECK(start(states[i]) == CAME_LOADER && !asked, "state %u: the first %u bytes erased: the loader",
			      states[i], unit);
			CHECK(last_screen == BOOT_SCREEN_NO_APP, "and the no-application screen (%u)", last_screen);
		}
	}
	whole_app();
	CHECK(start(FOTA_ST_WRITING) == CAME_LOADER && start(FOTA_ST_ROLLBACK) == CAME_LOADER,
	      "half of each image: the loader");
}

static void leds(void)
{
	whole_app();
	app[0] = 0xFFFFFFFFu;
	CHECK(start(FOTA_ST_NONE) == CAME_LOADER, "no application: the loader");
	CHECK(!lit_before_loader && !green_in_loader, "the LEDs the bootloader left lit are off in the loader");
	CHECK(no_app_flashes >= 3, "and the no-application LED flashes (%u)", no_app_flashes);

	whole_app();
	restart_word()->soft = CRASH_BOOT_SOFT_TAG | CRASH_WHY_LOADER;
	CHECK(start(FOTA_ST_NONE) == CAME_LOADER && asked, "the application asked for the loader");
	CHECK(!lit_before_loader && !red && !green && !blue && no_app_flashes == 0, "the LEDs stay dark: there is an application");
	CHECK(last_screen == BOOT_SCREEN_FACTORY, "the factory screen (%u)", last_screen);
	CHECK(start(FOTA_ST_NONE) == CAME_APP, "a request works once");
}

int main(void)
{
	cut_short();
	leds();
	printf("stageFlowTest: %d checks, %d failed\n", checks, failures);
	return failures != 0;
}
