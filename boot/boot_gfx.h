// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The first stage's screen (boot/README.md, "Screen") on the board's panel (stage_board.h boot_panel_t): one of a few
// screens, each an icon with room below for two lines of text and a progress bar: the stage writes its own state there
// ("Updating", "Waiting for PC"), and a host behind a flash stub writes whatever it has to say on the factory screen.
// No stub carries drawing code: it calls the stage's through the table below.
//
// The table sits at BOOT_GFX_OFFSET in the stage's image, at the app base: a fixed place every stub finds without
// knowing the build or the radio. A radio without a first stage has its application's vectors there, so the magic is
// the detection, and a new layout takes a new magic. The entry follows the table at BOOT_GFX_ENTRY, code a stub calls
// directly once the magic matches: it checks the rest of the stage, from the entry to the stage's end, against the CRC
// boot/pad.py fills in, and draws only when they agree, so a stage half rewritten draws nothing. The drawing keeps
// nothing in RAM (no .data, no .bss): a stub calls it with the stage's RAM long overwritten.
#ifndef BOOT_GFX_H
#define BOOT_GFX_H

#include <stdbool.h>
#include <stdint.h>

#define BOOT_GFX_OFFSET	0x40u		// right after the 16-word vector table
#define BOOT_GFX_LAYOUT	1u
#define BOOT_GFX_MAGIC	(0x00464742u | (0x30u + BOOT_GFX_LAYOUT) << 24)	// "BGF1" in image byte order
#define BOOT_GFX_ENTRY	(BOOT_GFX_OFFSET + 16u)	// the entry (boot_gfx_entry_t), right after the table

typedef struct {
	uint32_t magic;		// BOOT_GFX_MAGIC
	uint16_t layout;	// BOOT_GFX_LAYOUT
	uint16_t size;		// sizeof(boot_gfx_t)
	uint32_t end;		// the address after the stage's last byte
	uint32_t crc;		// CRC-32 (zlib's) of [the entry, end)
} boot_gfx_t;

// What the entry returns: a flash stub's reply status as it is (stub/common/stubeng.h STUB_ST_*)
#define BOOT_GFX_OK		0x05u	// every command ran
#define BOOT_GFX_BAD		0x0Du	// a command refused (nothing from it on runs)
#define BOOT_GFX_CRC		0x0Fu	// the stage's CRC differs: nothing drawn

// The entry at BOOT_GFX_ENTRY (Thumb on Arm: called at the address + 1): checks the CRC, then runs the commands in req
// (BOOT_GFX_CMD_*, back to back)
typedef uint8_t boot_gfx_entry_t(const uint8_t *req, uint32_t n);

// Commands, each a byte and its arguments
enum {
	BOOT_GFX_CMD_START	= 0x01,	// the panel on and cleared, then the backlight on. First, before any other
	BOOT_GFX_CMD_CLEAR	= 0x02,	// the whole screen black
	BOOT_GFX_CMD_SCREEN	= 0x03,	// id u8: the whole screen cleared, then a BOOT_SCREEN_*'s icon (NONE: none)
	BOOT_GFX_CMD_TEXT	= 0x05,	// line u8 (0, 1), n u8, n characters (ASCII; others shown as '?'): one line
					// under the icon, centered, cut at the screen's edge; n = 0 clears the line
	BOOT_GFX_CMD_BAR	= 0x06,	// percent u8: the progress bar, above 100 hides it. Real progress or a measured level, never time
	BOOT_GFX_CMD_LIGHT	= 0x07,	// on u8: the backlight
};

// The battery's screens (flat battery, charging), 1 unless the board has no battery (board.mk BOOT_NO_BATTERY): without
// them their icons are left out and those screens draw nothing
#ifndef BOOT_BATTERY
#define BOOT_BATTERY	1
#endif

// The screens (tools/boot_glyphs.py draws their icons)
enum {
	BOOT_SCREEN_NONE = 0,
	BOOT_SCREEN_NO_APP,		// nothing to start: the radio with crossed-out eyes, an arrow to a USB plug
					// (with text: why the application can't run)
	BOOT_SCREEN_BATTERY_EMPTY,	// the radio, tired, beside an empty battery
	BOOT_SCREEN_CHARGING,		// a battery with a lightning bolt (the stage adds its level and the bar)
	BOOT_SCREEN_FACTORY,		// the radio rolling out of the logo's factory: updates, the loader, a host's words
	BOOT_SCREEN_COUNT
};

// The table (boot_gfx.c); a stage without a panel has none
extern const boot_gfx_t boot_gfx;

// The stage's own way to the same drawing: one command and its byte (START and CLEAR take none), or a whole request
void boot_gfx_cmd(uint8_t cmd, uint8_t arg);
void boot_gfx_run(const uint8_t *req, uint32_t n);

#endif
