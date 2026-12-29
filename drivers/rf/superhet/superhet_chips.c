// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A superhet's RF chips found and bound (superhet_chips.h)
#include "superhet_chips.h"
#include "rf/bk4819/bk4819_superhet.h"
#include "rf/fd6818/fd6818_superhet.h"
#include "rf/at1141/at1141_superhet.h"
#include "rf/bk48xx/bk48xx_io.h"

#define ID_TRIES	3u
#define ID_RESET_MS	100u		// soft reset, this long, release, this long, read again
#define REG_ID		0x00
#define ID_RESET	0x8000u
#define REG_PAGE	0x7F		// the FD6818 family's page select: page 0 before the reset

superhet_chip_t superhet_chip_kind(uint16_t id, bool lo)
{
	if (id != AT1141_ID && !bk48xx_id_accepted(id)) {
		return SUPERHET_CHIP_NONE;	// not in the board's BOARD_RF_CHIPS
	}
	switch (id) {
	case BK48XX_ID_BK4819: return SUPERHET_CHIP_BK4819;
	case FD6818_ID: return SUPERHET_CHIP_FD6818;
	case FD6818_ID_7813: return SUPERHET_CHIP_7813;
	case AT1141_ID: return lo ? SUPERHET_CHIP_AT1141 : SUPERHET_CHIP_NONE;	// a synthesizer: never the transceiver
	default: return SUPERHET_CHIP_NONE;
	}
}

uint16_t superhet_chip_identify(rfbus_t *bus, bool lo, superhet_chip_t *kind)
{
	uint16_t id = 0;
	for (unsigned i = 0; i < ID_TRIES; i++) {
		id = rfbus_read(bus, REG_ID);
		*kind = superhet_chip_kind(id, lo);
		if (*kind != SUPERHET_CHIP_NONE || i + 1u == ID_TRIES) {
			break;	// no reset after the last read: nothing reads after it
		}
		rfbus_write(bus, REG_PAGE, 0);
		rfbus_write(bus, REG_ID, ID_RESET);
		rfbus_delay_ms(bus, ID_RESET_MS);
		rfbus_write(bus, REG_ID, 0x0000);
		rfbus_delay_ms(bus, ID_RESET_MS);
	}
	return id;
}

static void init_main(superhet_chips_t *c)
{
#if RFOUNDRY_RF_BK4819
	if (c->main_kind == SUPERHET_CHIP_BK4819) {
		bk4819_attach(&c->m.bk, c->cfg->bus_main, false);
		if (c->cfg->bk_cfg != NULL) {
			bk4819_set_cfg(&c->m.bk, c->cfg->bk_cfg);
		}
		bk4819_init_main(&c->m.bk);
		bk4819_write(&c->m.bk, BK4819_REG_PA, BK4819_PA_MAX);	// once, never changed: the PA is outside the chip
		c->main = (superhet_main_t){ &bk4819_superhet_main, &c->m.bk };
		return;
	}
#endif
#if RFOUNDRY_RF_FD6818
	// The 0x7813 part takes the FD6818's main set
	fd6818_attach(&c->m.fd, c->cfg->bus_main, FD6818_MAIN);
	if (c->cfg->fd_cfg != NULL) {
		fd6818_set_cfg(&c->m.fd, c->cfg->fd_cfg);
	}
	fd6818_init_main(&c->m.fd);
	c->main = (superhet_main_t){ &fd6818_superhet_main, &c->m.fd };
#endif
}

static void init_lo(superhet_chips_t *c)
{
	switch (c->lo_kind) {
#if RFOUNDRY_RF_BK4819
	case SUPERHET_CHIP_BK4819:
		bk4819_attach(&c->lo_dev.bk, c->cfg->bus_lo, true);
		bk4819_init_lo(&c->lo_dev.bk, BK4819_LO_PA_MAX);
		c->lo = (superhet_lo_t){ &bk4819_superhet_lo, &c->lo_dev.bk };
		break;
#endif
	case SUPERHET_CHIP_AT1141:
		at1141_attach(&c->lo_dev.at, c->cfg->bus_lo);
		at1141_init(&c->lo_dev.at);
		if (c->cfg->at1141_low) {
			at1141_level(&c->lo_dev.at, 0);
		}
		if (c->cfg->at1141_restart) {
			c->lo = (superhet_lo_t){ &at1141_superhet_lo_restart, &c->lo_dev.at };
		} else {
			at1141_disable(&c->lo_dev.at);
			c->lo = (superhet_lo_t){ &at1141_superhet_lo, &c->lo_dev.at };
		}
		break;
	default:
#if RFOUNDRY_RF_FD6818
		fd6818_attach(&c->lo_dev.fd, c->cfg->bus_lo,
				c->lo_kind == SUPERHET_CHIP_7813 ? FD6818_LO_7813 : FD6818_LO);
		fd6818_init_lo(&c->lo_dev.fd);
		c->lo = (superhet_lo_t){ &fd6818_superhet_lo, &c->lo_dev.fd };
#endif
		break;
	}
}

bool superhet_chips_init(superhet_chips_t *c, const superhet_chips_cfg_t *cfg)
{
	c->cfg = cfg;
	c->main = (superhet_main_t){ 0 };
	c->lo = (superhet_lo_t){ 0 };
	c->main_rev = c->lo_rev = 0;
	c->main_id = superhet_chip_identify(cfg->bus_main, false, &c->main_kind);
	c->main_rev = rfbus_read(cfg->bus_main, BK48XX_REG_REV);
	if (c->main_kind == SUPERHET_CHIP_NONE) {
		// Not driven whatever the LO is: its ID read once for the diagnostics, no resets
		c->lo_id = rfbus_read(cfg->bus_lo, REG_ID);
		c->lo_kind = superhet_chip_kind(c->lo_id, true);
		return false;
	}
	c->lo_id = superhet_chip_identify(cfg->bus_lo, true, &c->lo_kind);
	if (c->lo_kind != SUPERHET_CHIP_AT1141) {
		c->lo_rev = rfbus_read(cfg->bus_lo, BK48XX_REG_REV);
	}
	if (c->lo_kind == SUPERHET_CHIP_NONE) {
		return false;
	}
	init_main(c);
	init_lo(c);
	if (c->main_kind == SUPERHET_CHIP_BK4819) {
		bk4819_analog_mode(&c->m.bk);
	} else {
		fd6818_analog_mode(&c->m.fd);
	}
	return true;
}

const char *superhet_chip_name(superhet_chip_t k)
{
	switch (k) {
	case SUPERHET_CHIP_BK4819: return "BK4819";
	case SUPERHET_CHIP_FD6818: return "FD6818";
	case SUPERHET_CHIP_7813: return "7813";
	case SUPERHET_CHIP_AT1141: return "AT1141";
	default: return "none";
	}
}

void superhet_chip_text(const superhet_chips_t *c, bool lo, char out[BK48XX_ID_TEXT])
{
	if (lo && c->lo_kind == SUPERHET_CHIP_AT1141) {
		bk48xx_id_text_as(out, "AT1141", (bk48xx_id_t){ c->lo_id, 0 }, false);
		return;
	}
	bk48xx_id_text(out, (bk48xx_id_t){ lo ? c->lo_id : c->main_id, lo ? c->lo_rev : c->main_rev });
}

char superhet_chip_letter(superhet_chip_t k)
{
	switch (k) {
	case SUPERHET_CHIP_BK4819: return 'B';
	case SUPERHET_CHIP_FD6818: return '6';
	case SUPERHET_CHIP_7813: return '4';
	case SUPERHET_CHIP_AT1141: return 'T';
	default: return '?';
	}
}

void superhet_chips_rx_inverted(superhet_chips_t *c, bool inverted)
{
	if (c->main_kind == SUPERHET_CHIP_BK4819) {
		c->m.bk.rx_inverted = inverted;
	} else {
		c->m.fd.rx_inverted = inverted;
	}
}

void superhet_chips_status(superhet_chips_t *c, uint16_t *r67, uint16_t *r65, uint16_t *r0c)
{
	*r67 = rfbus_read(c->cfg->bus_main, BK48XX_REG_RSSI);
	*r65 = rfbus_read(c->cfg->bus_main, BK48XX_REG_NOISE);
	if (r0c != NULL) {
		*r0c = rfbus_read(c->cfg->bus_main, BK48XX_REG_CSS_STATUS);
	}
}

uint16_t superhet_chips_main_glitch(superhet_chips_t *c)
{
	return bk48xx_read_glitch(c->cfg->bus_main);
}

static bk48xx_tone_t bk_tone(superhet_tone_t t)
{
	switch (t) {
	case SUPERHET_TONE_CTCSS: return BK48XX_TONE_CTCSS;
	case SUPERHET_TONE_DCS: return BK48XX_TONE_DCS;
	case SUPERHET_TONE_DCS_INV: return BK48XX_TONE_DCS_INV;
	default: return BK48XX_TONE_NONE;
	}
}

bool superhet_chips_tone_heard(superhet_chips_t *c, uint16_t r0c, superhet_tone_t type, bool may_clear)
{
	if (type == SUPERHET_TONE_NONE) {
		return true;
	}
	if (c->main_kind == SUPERHET_CHIP_BK4819) {
		return bk4819_heard(&c->m.bk, r0c, bk_tone(type));
	}
	// The FD6818 has no status bit for it: its GPIO0 carries the compare result to a pin, held past the carrier, so a
	// match counts only with the squelch (GPIO6) open; the gate clears a held one
	bool css = c->cfg->css_line != NULL && c->cfg->css_line();
	bool sq = c->cfg->sq_line == NULL || c->cfg->sq_line();
	return fd6818_rx_tone_gate(&c->m.fd, sq, css, may_clear) && sq && css;
}

bool superhet_chips_reg(superhet_chips_t *c, uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	if (chip > 1 || page != 0 || reg > 0x7Fu || (write && *val > 0xFFFFu) || c->main.ops == NULL || c->lo.ops == NULL) {
		return false;	// ops NULL: superhet_chips_init has not set both chips up
	}
	superhet_chip_t k = chip == 0 ? c->main_kind : c->lo_kind;
	rfbus_t *bus = chip == 0 ? c->cfg->bus_main : c->cfg->bus_lo;
	if (write && reg == REG_PAGE && (k == SUPERHET_CHIP_FD6818 || k == SUPERHET_CHIP_7813)) {
		return false;
	}
	if (write && k == SUPERHET_CHIP_BK4819) {
		bk4819_write(chip == 0 ? &c->m.bk : &c->lo_dev.bk, reg, (uint16_t)*val);
	} else if (write) {
		rfbus_write(bus, reg, (uint16_t)*val);
	}
	*val = rfbus_read(bus, reg);
	return true;
}

bool superhet_chips_main_is_fd6818(const superhet_chips_t *c)
{
	return c->main_kind == SUPERHET_CHIP_FD6818 || c->main_kind == SUPERHET_CHIP_7813;
}

uint16_t superhet_chips_main_gpio_word(const superhet_chips_t *c)
{
	return c->main_kind == SUPERHET_CHIP_BK4819 ? c->m.bk.gpio : c->m.fd.r25;
}
