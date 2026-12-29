// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-1801 Pro's BK4829 setup (boards/dm1801pro/rfchip_dm1801pro.c) on a fake bus: FM defaults, DMR overrides
// (0x47=0140, 0x48=B2F5, 0x7E=B03F), no air-session overrides, and burst transitions (docs/spec/hardware-dm1801pro.md 5.3).
#include <stdio.h>
#include "rf/bk48xx/bk48xx.h"
#include "rf/bk4829/bk4829_setup.h"
#include "rfbus_fake.h"

extern const bk48xx_setup_t dm1801pro_bk4829_setup;

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
	rfbus_fake_t rf;
	bk48xx_t dev;

	rfbus_fake_init(&rf, BK4829_ID);
	bk48xx_attach_setup(&dev, &rf.bus, &dm1801pro_bk4829_setup);
	bk48xx_init(&dev);

	// FM mode uses the chip's defaults
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(rf.regs[BK48XX_REG_AF] == BK48XX_AF_FM && rf.regs[BK48XX_REG_VOLUME] == 0xB386 &&
	      rf.regs[BK48XX_REG_DC_FILTER] == 0x302E);

	// DMR mode applies the DM-1801 Pro's AF, volume and DC filter words
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(rf.regs[BK48XX_REG_AF] == 0x0140 && rf.regs[BK48XX_REG_VOLUME] == 0xB2F5 &&
	      rf.regs[BK48XX_REG_DC_FILTER] == 0xB03F);
	CHECK(bk48xx_dmr_bw(&dev) == 0x3048);

	// no_air = true: air sessions write nothing and keep the DMR bandwidth
	uint32_t at = rf.bus.writes;
	bk48xx_set_air(&dev, BK48XX_AIR_C4FM);
	CHECK(rf.bus.writes == at && bk48xx_dmr_bw(&dev) == 0x3048);
	bk48xx_set_air(&dev, BK48XX_AIR_OTHER);
	CHECK(rf.bus.writes == at && bk48xx_dmr_bw(&dev) == 0x3048);
	bk48xx_set_air(&dev, BK48XX_AIR_OFF);
	CHECK(rf.bus.writes == at);

	// DMR burst TX / RX transitions
	bk48xx_dmr_burst_at(&dev, true, bk48xx_dmr_bw(&dev), 446000000u);
	CHECK(rf.regs[BK48XX_REG_STATE] == BK48XX_STATE_TX && rf.regs[BK48XX_REG_POWER] == 0x9D1F);
	bk48xx_dmr_burst_at(&dev, false, bk48xx_dmr_bw(&dev), 446000000u);
	CHECK(rf.regs[BK48XX_REG_STATE] == BK48XX_STATE_RX && rf.regs[BK48XX_REG_POWER] == 0x9D1F);

	printf("dm1801proRfchipTest: %d failures\n", failures);
	return failures != 0;
}
