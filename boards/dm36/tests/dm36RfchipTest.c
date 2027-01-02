// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-36's BK4829 setup (boards/dm36/rfchip_dm36.c) on a fake bus: gated FM start (0x47 muted), AFC on in FM and
// off in DMR, air band AM entry order (0x4A before 0x13), and C4FM air words (docs/spec/hardware-dm36.md 8.5).
#include <stdio.h>
#include "rf/bk48xx/bk48xx.h"
#include "rf/bk4829/bk4829_setup.h"
#include "rfbus_fake.h"

extern const bk48xx_setup_t dm36_bk4829_setup;

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint8_t wlog[256];
static unsigned nw;
static void (*base_write)(rfbus_t *, uint8_t, uint16_t);

static void log_write(rfbus_t *bus, uint8_t reg, uint16_t val)
{
	if (nw < sizeof(wlog)) {
		wlog[nw++] = reg;
	}
	base_write(bus, reg, val);
}

static int first_write(unsigned from, uint8_t reg)
{
	for (unsigned i = from; i < nw; i++) {
		if (wlog[i] == reg) {
			return (int)i;
		}
	}
	return -1;
}

int main(void)
{
	rfbus_fake_t rf;
	bk48xx_t dev;

	rfbus_fake_init(&rf, BK4829_ID);
	base_write = rf.bus.write;
	rf.bus.write = log_write;
	bk48xx_attach_setup(&dev, &rf.bus, &dm36_bk4829_setup);
	bk48xx_init(&dev);

	// FM mode starts muted (0x6042) with AFC on
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(rf.regs[BK48XX_REG_AF] == 0x6042 && rf.regs[BK48XX_REG_VOLUME] == 0xB386 &&
	      rf.regs[BK48XX_REG_AFC] == BK4829_AFC_ON);

	// DMR mode turns AFC off and leaves the chip's default DMR AF and volume
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(rf.regs[BK48XX_REG_AF] == 0x6943 && rf.regs[BK48XX_REG_VOLUME] == 0xB2F8 &&
	      rf.regs[BK48XX_REG_AFC] == BK4829_AFC_OFF && rf.regs[BK48XX_REG_DC_FILTER] == 0xB027);
	CHECK(bk48xx_dmr_bw(&dev) == 0x3048);

	// C4FM air session: widens to 0x3028 and applies the chip's default air words; OTHER keeps 0x3048
	bk48xx_set_air(&dev, BK48XX_AIR_C4FM);
	CHECK(bk48xx_dmr_bw(&dev) == 0x3028 && rf.regs[BK48XX_REG_DC_FILTER] == 0xB03F);
	bk48xx_set_air(&dev, BK48XX_AIR_OTHER);
	CHECK(bk48xx_dmr_bw(&dev) == 0x3048 && rf.regs[BK48XX_REG_DC_FILTER] == 0xB03F);
	bk48xx_set_air(&dev, BK48XX_AIR_OFF);
	CHECK(rf.regs[BK48XX_REG_VOLUME] == 0xB2F8 && rf.regs[BK48XX_REG_DC_FILTER] == 0xB027);

	// Air band AM: 0x47, then 0x4A before 0x13
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	unsigned at = nw;
	bk48xx_set_am(&dev, true);
	int w47 = first_write(at, BK48XX_REG_AF);
	int w4a = first_write(at, BK48XX_REG_AM_4A);
	int w13 = first_write(at, BK48XX_REG_GAIN);
	CHECK(w47 >= 0 && w4a > w47 && w13 > w4a);
	CHECK(rf.regs[BK48XX_REG_AF] == BK48XX_AF_AM && rf.regs[BK48XX_REG_AM_4A] == BK48XX_AM_4A &&
	      rf.regs[BK48XX_REG_GAIN] == BK48XX_GAIN_AM_FULL);

	// DMR burst TX / RX transitions
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	bk48xx_dmr_burst_at(&dev, true, bk48xx_dmr_bw(&dev), 446000000u);
	CHECK(rf.regs[BK48XX_REG_STATE] == BK48XX_STATE_TX && rf.regs[BK48XX_REG_POWER] == 0x9D1F);
	bk48xx_dmr_burst_at(&dev, false, bk48xx_dmr_bw(&dev), 446000000u);
	CHECK(rf.regs[BK48XX_REG_STATE] == BK48XX_STATE_RX && rf.regs[BK48XX_REG_POWER] == 0x9D1F);

	printf("dm36RfchipTest: %d failures\n", failures);
	return failures != 0;
}
