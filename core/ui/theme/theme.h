// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Themes: Home and the call screens drawn from tables (docs/spec/theme.md). A theme is fitted to each display size at
// build time by tools/theme.py into a pack (gen/theme_pack.inc); the interpreter here walks a screen's records and places
// them along one axis at a time, and the field functions (theme_fields.c) write their text
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ui/fmt.h"
#include "ui/font.h"
#include "ui/ui_screens.h"
#include "theme_cfg.h"

// What a field function reads: the frame's state, and the width of the box its text goes in (a field may choose a
// shorter form by it, as the talk line's target does)
typedef struct {
	const radio_view_t *v;
	const ui_state_t *s;
	const font_t *f;	// the font the text is drawn in
	int w;			// the box's width in pixels
} theme_ctx_t;

// A field's text into b; returns its tone, a color token that replaces the item's color, or 0 to keep it
uint8_t theme_field(uint8_t id, sbuf_t *b, const theme_ctx_t *c);
// Home's fields (ui_screens.c, beside the text helpers they share with dual watch)
uint8_t ui_home_field(uint8_t id, sbuf_t *b, const theme_ctx_t *c);
// The talk row's text when PTT doesn't talk to a DMR target (another mode's target, or a state that stops PTT); false
// on an analog channel. *c its color token
bool ui_talk_word(const radio_view_t *v, sbuf_t *b, uint8_t *c);
// A numeric field (a meter's or a bar's value)
int32_t theme_value(uint8_t id, const theme_ctx_t *c);
// The predicates of this frame, one bit each (theme_cfg.h THEME_P_*)
uint32_t theme_flags(const radio_view_t *v, const ui_state_t *s);
// A list source's entry i into b: false past the last. *tone its color token, *dot a temporary change
bool theme_list(uint8_t src, int i, sbuf_t *b, const theme_ctx_t *c, uint8_t *tone, bool *dot);

// The rest of the UI's style for this display (theme.md 3.8): the tiny, title and big fonts' cells (ui_cell_font) and
// the gap between list rows; the small font is role THEME_R_SMALL
enum { THEME_UI_TINY, THEME_UI_TITLE, THEME_UI_BIG, THEME_UI_ROW_GAP };
uint8_t theme_ui(uint8_t i);

// Each color theme's colors in token order (THEME_PAL_*, with color settings all four, else the dark theme only), and
// each highlight color's shade and strip warning (THEME_A_* - 1, with color settings only)
extern const color_t theme_palette[][THEME_COLORS];
extern const color_t theme_accent[][2];

// Draws screen (THEME_S_*) from the active table between y0 and y1
void theme_draw(uint8_t screen, const radio_view_t *v, const ui_state_t *s, int y0, int y1);
// Picks the table for the display (after gfx is set up, and when the language or the text size changes the scale)
#define THEME_SCALE_WIDE	0x80	// a wide language: its small text 16 px high
#define THEME_SCALE_BIG	0x40	// the larger text for lists and labels (CONFIG_FONT_BIG)
#define THEME_TEXT_MAX	104	// a field's text with its forms: a caller's text twice (theme_fields.c sb_caller_parts)
void theme_select(uint8_t scale);
// The font a type role takes in the active table (THEME_R_*)
const font_t *theme_role_font(uint8_t role);
