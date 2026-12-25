// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD-88's SoC B (boards/gd88b/board.c) is built with GD88_TX=0. Without
// GD88_DMR_TX every band of its descriptor is receive only, so the shared radio code's tx() (board_in_band(hz, true),
// common/radio_gd88.c) refuses every frequency it can tune; with it (A's second DMR transmitter, rx2-link.md 2.4)
// every band transmits. Its transmitter-off hook drives every TX switch low and powers the PA drive down. Built
// against a host stand-in for the platform header (hostplat/), once each way
#include <stdio.h>
#include <string.h>
#include "../../gd88b/board.c"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

uint32_t host_io_diplex0, host_io_diplex2, host_dac_data_b, host_dac_pd_ctrl;
static int8_t level[128];	// -1: never driven

void hrc_pin_out(uint8_t pin, bool on) { level[pin & 0x7F] = on; }
void hrc_pin_in(uint8_t pin) { (void)pin; }
void hrc_pin_write(uint8_t pin, bool on) { level[pin & 0x7F] = on; }
void hrc_pin_force(uint8_t pin, bool on) { level[pin & 0x7F] = on; }
const hal_system_t hrc_system;
const hal_radio_t gd88_radio;
void gd88_path_init(void) {}
bool gd88b_diag_line(uint8_t i, char *buf, uint8_t len) { (void)i; (void)buf; (void)len; return false; }
bool gd88_cal_load(const uint8_t *flash_page, gd88_cal_read_fn nand) { (void)flash_page; (void)nand; return false; }
spi_nand_t gd88_nand;
bool gd88_nand_init(const nand_store_cfg_t *store) { (void)store; return false; }
bool gd88_nand_read_factory(uint32_t addr, void *buf, uint32_t len) { (void)addr; (void)buf; (void)len; return false; }
bool gd88_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	(void)chip; (void)page; (void)reg; (void)val; (void)write;
	return false;
}

int main(void)
{
	// Receive only (no band may transmit, every tunable frequency refused for transmit), or every band transmits
	const bool tx = GD88_DMR_TX != 0;
	CHECK(board.band_count == 2);
	for (uint8_t i = 0; i < board.band_count; i++) {
		const band_t *b = &board_bands()[i];
		CHECK(b->tx == tx);
		for (uint32_t hz = b->lo_hz; hz <= b->hi_hz; hz += 12500u) {
			if (!board_in_band(hz, false) || board_in_band(hz, true) != tx) {
				printf("FAIL %u Hz: receive %d, transmit %d\n", (unsigned)hz, board_in_band(hz, false),
				       board_in_band(hz, true));
				failures++;
				break;
			}
		}
	}
	CHECK(board_in_band(146520000, false) && board_in_band(146520000, true) == tx);
	CHECK(board_in_band(446000000, false) && board_in_band(446000000, true) == tx);
	CHECK(!board_in_band(520000000, true));
	// A new drive at once only for A's transmission keyed now on its frequency, never a disarm or a burst's points
	CHECK(gd88b_pa_live_drive(true, true, 446000000u, 446000000u, 0));
	CHECK(!gd88b_pa_live_drive(false, true, 446000000u, 446000000u, 0));
	CHECK(!gd88b_pa_live_drive(true, false, 446000000u, 446000000u, 0));
	CHECK(!gd88b_pa_live_drive(true, true, 0, 446000000u, 0));
	CHECK(!gd88b_pa_live_drive(true, true, 446012500u, 446000000u, 0));
	CHECK(!gd88b_pa_live_drive(true, true, 446000000u, 446000000u, 1200));

#if GD88_TX
	CHECK(!"SoC B must build without the transmit path (GD88_TX=0)");
#endif

	// The transmitter-off hook: every TX switch low, the PA drive at 0 and powered down
	memset(level, -1, sizeof level);
	host_dac_data_b = 0xFFFu;
	host_dac_pd_ctrl = 0;
	board_rf_safe();
	const uint8_t tx_pins[] = { PIN_PA_SUP_UHF, PIN_PA_SUP_VHF, PIN_PA_SEL_UHF, PIN_PA_SEL_VHF, PIN_TX_PATH_UHF,
				    PIN_TX_PATH_VHF };
	for (size_t i = 0; i < sizeof tx_pins; i++) {
		CHECK(level[tx_pins[i] & 0x7F] == 0);
	}
	CHECK(host_dac_data_b == 0 && (host_dac_pd_ctrl & DAC_B_OFF) != 0);

	if (failures) {
		printf("gd88bBoardTest: %d failures\n", failures);
		return 1;
	}
	printf("gd88bBoardTest: all passed\n");
	return 0;
}
