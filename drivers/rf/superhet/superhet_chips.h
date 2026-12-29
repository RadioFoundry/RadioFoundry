// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A superhet's two RF chips, whichever parts a radio has: register 0 of each read at start-up, the part set up and
// bound to its ops (superhet.h). One image serves every build of a radio:
//
//   main transceiver: BK4819 (0x4819), FD6818 (0x6818) or the 0x7813 part, driven as an FD6818
//   LO:               BK4819, FD6818, the 0x7813 part (its own LO set) or an AT1141 PLL (0x1100)
//
// The board gives each chip's register bus and its wiring (which GPIO does what, the FD6818's sub-audio line) and keeps
// the radio's sequences; this file holds only what every radio with these chips does the same.
#ifndef SUPERHET_CHIPS_H
#define SUPERHET_CHIPS_H

#include <stdint.h>
#include <stdbool.h>
#include "rf/rfbus/rfbus.h"
#include "rf/superhet/superhet.h"
#include "rf/bk4819/bk4819.h"
#include "rf/fd6818/fd6818.h"
#include "rf/at1141/at1141.h"
#include "rf/bk48xx/bk48xx_id.h"

typedef enum {
	SUPERHET_CHIP_NONE,
	SUPERHET_CHIP_BK4819,
	SUPERHET_CHIP_FD6818,
	SUPERHET_CHIP_7813,
	SUPERHET_CHIP_AT1141,
} superhet_chip_t;

typedef struct {
	rfbus_t *bus_main, *bus_lo;
	// FD6818 main: the chip's GPIO0, the sub-audio compare result (FD6818_GPIO_CSS), as the board reads it. NULL: no
	// line, a sub-audio channel never opens
	bool (*css_line)(void);
	// FD6818 main: the chip's GPIO6, its squelch (FD6818_GPIO_SQ, high = open). NULL: no line, a match counts as the
	// compare line shows it and a held one is never cleared (fd6818_rx_tone_gate)
	bool (*sq_line)(void);
	// AT1141 LO: true = off for a transmission and restarted after (at1141_superhet_lo_restart); false = disabled at
	// the end of its init and only gated (at1141_superhet_lo)
	bool at1141_restart;
	bool at1141_low;	// AT1141 LO: output level 0 after its init, not the driver's level 2
	const fd6818_cfg_t *fd_cfg;	// the board's FD6818 main set (fd6818_set_cfg); NULL = the driver's
	const bk4819_cfg_t *bk_cfg;	// the board's BK4819 main overrides (bk4819_set_cfg); NULL = the driver's
} superhet_chips_cfg_t;

typedef struct {
	const superhet_chips_cfg_t *cfg;
	superhet_chip_t main_kind, lo_kind;
	uint16_t main_id, lo_id;	// register 0 as read, also for a part not driven
	uint16_t main_rev, lo_rev;	// register 0x01 (rf/bk48xx/bk48xx_id.h); 0 for the AT1141 and an LO not read
	union {
		bk4819_t bk;
		fd6818_t fd;
	} m;
	union {
		bk4819_t bk;
		fd6818_t fd;
		at1141_t at;
	} lo_dev;
	superhet_main_t main;		// bound by superhet_chips_init; ops NULL until then
	superhet_lo_t lo;
} superhet_chips_t;

// The part an ID names in a role (lo: the LO chip), SUPERHET_CHIP_NONE for one not driven there
superhet_chip_t superhet_chip_kind(uint16_t id, bool lo);
// Register 0 until it names a part (kind), with a soft reset between tries (3 reads). The ID last read
uint16_t superhet_chip_identify(rfbus_t *bus, bool lo, superhet_chip_t *kind);
// Both chips identified and, when both are known, set up in the order these radios need: the main chip's init, the
// LO's, then the main chip's analog mode; both end idle. False: a part not driven (nothing but the reset is written;
// an unknown main chip leaves the LO read once and untouched)
bool superhet_chips_init(superhet_chips_t *c, const superhet_chips_cfg_t *cfg);
// "BK4819", "FD6818", "7813", "AT1141", "none"; and the one-letter code ('B', '6', '4', 'T', '?')
const char *superhet_chip_name(superhet_chip_t k);
char superhet_chip_letter(superhet_chip_t k);
// The support line's part: "<part> id XXXX rev XXXX" (bk48xx_id_text), "AT1141 id XXXX" for that synthesizer
void superhet_chip_text(const superhet_chips_t *c, bool lo, char out[BK48XX_ID_TEXT]);

// An LO above the signal turns the IF spectrum over: DCS arrives inverted
void superhet_chips_rx_inverted(superhet_chips_t *c, bool inverted);
// The main chip's status: RSSI (0x67), noise (0x65), sub-audio flags (0x0C; r0c NULL: not read). The same registers on
// every main part
void superhet_chips_status(superhet_chips_t *c, uint16_t *r67, uint16_t *r65, uint16_t *r0c);
// The main chip's glitch count word (0x6A), for an FD6818 family main's squelch
uint16_t superhet_chips_main_glitch(superhet_chips_t *c);
// The sub-audio set by rx_tone heard (always for none): r0c on a BK4819, the board's lines on an FD6818, where a match
// held with the squelch closed is cleared when may_clear (analog receive only: fd6818_rx_tone_gate)
bool superhet_chips_tone_heard(superhet_chips_t *c, uint16_t r0c, superhet_tone_t type, bool may_clear);
// The debug link's CHIP_REG for a board (board.chip_reg): chip 0 the main chip, chip 1 the LO, page 0 only, registers
// 0x00-0x7F, 16 bits. False before both chips were set up, and for a write of the FD6818 family's page select (the
// radio task's page 0 accesses would land on another page). A BK4819 is written through its driver, so its copies of
// the enables, AF gain and GPIO words follow; another part straight on its bus. The next set-up overwrites the register.
// Each frame is atomic (rfbus.h), so this runs beside the radio task
bool superhet_chips_reg(superhet_chips_t *c, uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
// The main chip is an FD6818 or the 0x7813 part (the FD6818's main set)
bool superhet_chips_main_is_fd6818(const superhet_chips_t *c);
// The main chip's GPIO output word as last written (BK4819 0x33, FD6818 0x25), for a board's diagnostics
uint16_t superhet_chips_main_gpio_word(const superhet_chips_t *c);

#endif
