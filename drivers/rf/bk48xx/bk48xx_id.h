// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RF chip identity, shared by the BK4819, BK4829 and FD6818 whatever register map the rest of the chip has: register
// 0x00 names the part, 0x01 is a read-only part constant (docs/spec/rf-bk48xx.md). A board lists the parts it accepts
// in BOARD_RF_CHIPS (board.mk), which sets RFOUNDRY_RF_<PART>
#ifndef BK48XX_ID_H
#define BK48XX_ID_H

#include <stdint.h>
#include <stdbool.h>
#include "rf/rfbus/rfbus.h"

// A build without the board's list (the host tests) accepts every part
#ifndef RFOUNDRY_RF_BK4819
#define RFOUNDRY_RF_BK4819	1
#endif
#ifndef RFOUNDRY_RF_BK4829
#define RFOUNDRY_RF_BK4829	1
#endif
#ifndef RFOUNDRY_RF_FD6818
#define RFOUNDRY_RF_FD6818	1
#endif

#define BK48XX_REG_ID		0x00
#define BK48XX_REG_REV		0x01

#define BK48XX_ID_BK4819	0x4819u
#define BK48XX_ID_BK4829	0x4829u
#define BK48XX_ID_FD6818	0x6818u
#define BK48XX_ID_7813		0x7813u		// the FD6818's sibling part, listed with it

typedef struct {
	uint16_t id;	// 0x00
	uint16_t rev;	// 0x01, 0 where not read
} bk48xx_id_t;

// The part's name by its ID; NULL for an ID no driver knows
static inline const char *bk48xx_id_name(uint16_t id)
{
	switch (id) {
	case BK48XX_ID_BK4819: return "BK4819";
	case BK48XX_ID_BK4829: return "BK4829";
	case BK48XX_ID_FD6818: return "FD6818";
	case BK48XX_ID_7813: return "7813";
	default: return NULL;
	}
}

// The chip answered the ID read: 0x0000 and 0xFFFF are an idle bus, not a part
static inline bool bk48xx_id_answered(uint16_t id)
{
	return id != 0x0000u && id != 0xFFFFu;
}

// The ID is a part the board lists in BOARD_RF_CHIPS
static inline bool bk48xx_id_accepted(uint16_t id)
{
	return (RFOUNDRY_RF_BK4819 && id == BK48XX_ID_BK4819) || (RFOUNDRY_RF_BK4829 && id == BK48XX_ID_BK4829) ||
	       (RFOUNDRY_RF_FD6818 && (id == BK48XX_ID_FD6818 || id == BK48XX_ID_7813));
}

static inline bk48xx_id_t bk48xx_id_read(rfbus_t *bus)
{
	bk48xx_id_t c;
	c.id = rfbus_read(bus, BK48XX_REG_ID);
	c.rev = rfbus_read(bus, BK48XX_REG_REV);
	return c;
}

#define BK48XX_ID_PAGE		0x7F	// the FD6818 family's page select; reads 0 on the BK4819 and BK4829 maps
#define BK48XX_ID_RESET_MS	100u	// the soft reset held this long, and this long again after its release

// The soft reset after an ID read that named no part, before the next read: page 0 first (an FD6818 family chip may
// be on another page), the reset, its release and the wait for the chip to answer again
static inline void bk48xx_id_reset(rfbus_t *bus)
{
	rfbus_write(bus, BK48XX_ID_PAGE, 0x0000u);
	rfbus_write(bus, BK48XX_REG_ID, 0x8000u);
	rfbus_delay_ms(bus, BK48XX_ID_RESET_MS);
	rfbus_write(bus, BK48XX_REG_ID, 0x0000u);
	rfbus_delay_ms(bus, BK48XX_ID_RESET_MS);
}

// The ID at start-up. A first read that names no part the board drives can be the bus settling after power-on, so the
// chip gets a soft reset and the second read counts. drives: the parts the board attaches; NULL for every part in
// BOARD_RF_CHIPS (bk48xx_id_accepted)
static inline bk48xx_id_t bk48xx_id_start(rfbus_t *bus, bool (*drives)(uint16_t id))
{
	bk48xx_id_t c = bk48xx_id_read(bus);
	if (!(drives != NULL ? drives(c.id) : bk48xx_id_accepted(c.id))) {
		bk48xx_id_reset(bus);
		c = bk48xx_id_read(bus);
	}
	return c;
}

#define BK48XX_ID_TEXT	25u	// "unknown id XXXX rev XXXX" and its terminator

// The support line's chip part: "<name> id XXXX rev XXXX", without the rev part where rev is false
static inline void bk48xx_id_text_as(char out[BK48XX_ID_TEXT], const char *name, bk48xx_id_t c, bool rev)
{
	char *p = out;
	for (const char *q = name; *q != '\0' && p < out + 7; q++) {
		*p++ = *q;
	}
	const char *const lbl[2] = { " id ", " rev " };
	const uint16_t v[2] = { c.id, c.rev };
	for (unsigned i = 0; i < (rev ? 2u : 1u); i++) {
		for (const char *q = lbl[i]; *q != '\0'; q++) {
			*p++ = *q;
		}
		for (int sh = 12; sh >= 0; sh -= 4) {
			*p++ = "0123456789ABCDEF"[(v[i] >> sh) & 0xFu];
		}
	}
	*p = '\0';
}

// "<part> id XXXX rev XXXX", "unknown" for an ID no driver knows
static inline void bk48xx_id_text(char out[BK48XX_ID_TEXT], bk48xx_id_t c)
{
	const char *n = bk48xx_id_name(c.id);
	bk48xx_id_text_as(out, n != NULL ? n : "unknown", c, true);
}

#endif
