// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-32UV's RF chip layer (boards/dm32/rfchip_dm32.c) on a fake bus: the set-up by the chip's ID on both RF
// sections, the lock fallback for a chip that reads 0x0000 or 0xFFFF, an unlisted ID, and set-up B's board words
// (docs/spec/hardware-dm32.md 8.10).
#include <stdio.h>
#include "../rfchip_dm32.h"
#include "rf/bk4829/bk4829_setup.h"
#include "rfbus_fake.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

typedef enum { LOCK_ALWAYS, LOCK_B_ONLY, LOCK_NEVER } lock_t;	// classic section, newer section, no lock

static lock_t lock;
static uint16_t first_id;
static bool settle;
static rfbus_fake_t rf;

// 0x0C bit 9, the synthesizer lock: set-up B writes 0x37 with bit 15 set, set-up A without
static uint16_t lock_hook(rfbus_fake_t *b, uint8_t reg, uint16_t v)
{
	if (reg == 0x00 && first_id != 0 && b->id_after_resets > 0) {
		return first_id;	// a bad first read, before the soft reset
	}
	if (reg != 0x0C) {
		return v;
	}
	bool locked = lock == LOCK_ALWAYS || (lock == LOCK_B_ONLY && (b->regs[0x37] & 0x8000u));
	return (uint16_t)(locked ? v | 0x0200u : v & ~0x0200u);
}

static uint8_t detect(uint16_t id, uint16_t rev, lock_t l, bk48xx_t *fd)
{
	rfbus_fake_init(&rf, id);
	rf.regs[0x01] = rev;
	rf.regs[0x33] = 0x0202;	// GPIO direction and function as after reset, so the read-modify-write shows
	rf.regs[0x34] = 0x00F0;
	rf.read_hook = lock_hook;
	rf.id_after_resets = first_id != 0 ? 1 : 0;
	if (settle) {
		rf.settle_ms = 10;
		rf.settle_id = first_id;
	}
	lock = l;
	bk48xx_id_t chip;
	return rfchip_detect(fd, &rf.bus, &dm32_bk4829_setup, &chip);
}

int main(void)
{
	bk48xx_t fd;
	CHECK(detect(0x4819, 0x0006, LOCK_ALWAYS, &fd) == RFCHIP_A);
	CHECK(detect(0x4829, 0x238B, LOCK_B_ONLY, &fd) == RFCHIP_B);
	CHECK(detect(0x4829, 0x238B, LOCK_NEVER, &fd) == RFCHIP_NONE);
	first_id = 0x4809;
	CHECK(detect(0x4819, 0x0006, LOCK_ALWAYS, &fd) == RFCHIP_A);
	CHECK(detect(0x4829, 0x238B, LOCK_B_ONLY, &fd) == RFCHIP_B);
	settle = true;		// the chip answers garbled for 10 ms after the reset's release: the read after it waits
	CHECK(detect(0x4819, 0x0006, LOCK_ALWAYS, &fd) == RFCHIP_A);
	CHECK(detect(0x4829, 0x238B, LOCK_B_ONLY, &fd) == RFCHIP_B);
	settle = false;
	first_id = 0;
	CHECK(detect(0x0000, 0x0000, LOCK_ALWAYS, &fd) == RFCHIP_A);
	CHECK(detect(0xFFFF, 0xFFFF, LOCK_B_ONLY, &fd) == RFCHIP_B);
#if RFOUNDRY_RF_ID_BY_LOCK
	// An unlisted ID on a board whose chip ID isn't confirmed: the lock picks, as for a chip that doesn't answer
	CHECK(detect(0x6818, 0x0000, LOCK_ALWAYS, &fd) == RFCHIP_A);
	CHECK(detect(0x6818, 0x0000, LOCK_B_ONLY, &fd) == RFCHIP_B);
	CHECK(detect(0x6818, 0x0000, LOCK_NEVER, &fd) == RFCHIP_NONE);
#else
	CHECK(detect(0x6818, 0x0000, LOCK_ALWAYS, &fd) == RFCHIP_NONE);
#endif

	CHECK(detect(0x4829, 0x238B, LOCK_B_ONLY, &fd) == RFCHIP_B);
	rfchip_css_words(&fd, true, false);
	rfchip_css_words(&fd, true, true);
	rfchip_rx_gate(&fd, true, true);
	rfchip_rx_gate(&fd, true, false);
	rfchip_volume(&fd, 0xB2A8);
	uint16_t r67, r65, r0c;
	rfchip_status(&fd, &r67, &r65, &r0c);

	CHECK(detect(0x4819, 0x0006, LOCK_ALWAYS, &fd) == RFCHIP_A);
	rfchip_css_words(&fd, false, true);
	rfchip_rx_gate(&fd, false, true);
	rfchip_volume(&fd, 0xB2A8);
	rfchip_status(&fd, &r67, &r65, &r0c);

	// Register traces for both DM-32UV board setups (BK4819 classic and BK4829 newer section)
	rfbus_fake_init(&rf, BK48XX_ID_BK4819);
	bk48xx_attach_setup(&fd, &rf.bus, &dm32_bk4819_setup);
	bk48xx_init(&fd);
	bk48xx_set_mode(&fd, BK48XX_MODE_FM);
	CHECK(rf.regs[BK48XX_REG_AF] == BK48XX_AF_FM && rf.regs[BK48XX_REG_VOLUME] == 0xBBBF &&
	      rf.regs[BK48XX_REG_DC_FILTER] == 0x302E);
	bk48xx_set_freq(&fd, 145000000u);
	bk48xx_set_state(&fd, BK48XX_STATE_RX);
	CHECK(rf.regs[BK48XX_REG_GAIN] == 0x037E);
	CHECK(bk48xx_noise_dev(&fd, 42, BK48XX_CSS_WEAK) == BK48XX_NOISE_L5);
	CHECK(bk48xx_noise_dev(&fd, 59, 0) == BK48XX_NOISE_L5);
	bk48xx_set_freq(&fd, 446000000u);
	bk48xx_set_state(&fd, BK48XX_STATE_RX);
	CHECK(bk48xx_noise_dev(&fd, 44, BK48XX_CSS_WEAK) == BK48XX_NOISE_L5);
	bk48xx_set_freq(&fd, 800000000u);
	bk48xx_set_state(&fd, BK48XX_STATE_RX);
	CHECK(rf.regs[BK48XX_REG_GAIN] == 0x03FF);
	CHECK(bk48xx_noise_dev(&fd, 42, BK48XX_CSS_WEAK) == BK48XX_NOISE_L5);
	bk48xx_set_mode(&fd, BK48XX_MODE_DMR);
	CHECK(rf.regs[BK48XX_REG_AF] == BK48XX_AF_FM && rf.regs[BK48XX_REG_VOLUME] == 0xBBB8 &&
	      rf.regs[BK48XX_REG_DC_FILTER] == 0xB037);
	CHECK(bk48xx_dmr_bw(&fd) == 0x4048);
	bk48xx_set_air(&fd, BK48XX_AIR_C4FM);
	CHECK(bk48xx_dmr_bw(&fd) == 0x4048 && rf.regs[BK48XX_REG_DC_FILTER] == 0xB03F);
	bk48xx_set_air(&fd, BK48XX_AIR_OFF);
	CHECK(rf.regs[BK48XX_REG_DC_FILTER] == 0xB037);
	bk48xx_set_mode(&fd, BK48XX_MODE_FM);
	bk48xx_set_am(&fd, true);
	CHECK(rf.regs[BK48XX_REG_AF] == BK48XX_AF_AM && rf.regs[BK48XX_REG_GAIN] == BK48XX_GAIN_AM_FULL &&
	      rf.regs[BK48XX_REG_AM_4A] == BK48XX_AM_4A);

	rfbus_fake_init(&rf, BK48XX_ID_BK4829);
	bk48xx_attach_setup(&fd, &rf.bus, &dm32_bk4829_setup);
	bk48xx_init(&fd);
	bk48xx_set_mode(&fd, BK48XX_MODE_FM);
	CHECK(rf.regs[BK48XX_REG_AF] == BK48XX_AF_FM && rf.regs[BK48XX_REG_VOLUME] == 0xB386);
	bk48xx_set_mode(&fd, BK48XX_MODE_DMR);
	CHECK(rf.regs[BK48XX_REG_AF] == 0x6943 && rf.regs[BK48XX_REG_VOLUME] == 0xB2FF && rf.regs[BK48XX_REG_DC_FILTER] == 0xB027);
	CHECK(bk48xx_dmr_bw(&fd) == 0x3048);
	bk48xx_set_air(&fd, BK48XX_AIR_C4FM);
	CHECK(bk48xx_dmr_bw(&fd) == 0x3028);
	CHECK(rf.regs[BK48XX_REG_VOLUME] == 0xB2F2 && rf.regs[BK48XX_REG_GAIN] == 0x03FF &&
	      rf.regs[BK48XX_REG_SQ_NOISE] == 0x3630 && rf.regs[BK48XX_REG_AFC] == BK4829_AFC_OFF &&
	      rf.regs[BK48XX_REG_DC_FILTER] == 0xB03F);
	bk48xx_set_air(&fd, BK48XX_AIR_OTHER);
	CHECK(bk48xx_dmr_bw(&fd) == 0x3028);
	bk48xx_set_air(&fd, BK48XX_AIR_OFF);
	CHECK(rf.regs[BK48XX_REG_VOLUME] == 0xB2FF && rf.regs[BK48XX_REG_DC_FILTER] == 0xB027 && bk48xx_dmr_bw(&fd) == 0x3048);
	bk48xx_set_mode(&fd, BK48XX_MODE_FM);
	bk48xx_set_am(&fd, true);
	CHECK(rf.regs[BK48XX_REG_AF] == BK48XX_AF_AM && rf.regs[BK48XX_REG_GAIN] == BK48XX_GAIN_AM_FULL &&
	      rf.regs[BK48XX_REG_AM_4A] == BK48XX_AM_4A);

	printf("dm32RfchipTest: %d failures\n", failures);
	return failures != 0;
}
