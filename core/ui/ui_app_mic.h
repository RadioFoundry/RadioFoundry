// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A BT01 mic's view of the radio's menus (ui_bt01_rf.c, bt01_rf.h 79 / 7A page MENU). Included by ui_app.c once
// (its stack and its filtered list are its own). The mic's screen is put on top of the stack for a moment,
// as if open: its rows are read, or one is picked as OK would, and the radio's own screen is back as it was before
// anything is drawn. Only a list is shown this way; a screen that isn't one (typing a text, the key PIN) stays open on
// the radio, where it is finished

static uint8_t mic_sp, mic_top, mic_scr;	// the radio's own top, the mic's frame, and its screen
static uint16_t mic_arg;
static char mic_keys[UI_FILTER_KEYS + 1];	// the radio's own filter, kept while the mic's list is built

bool ui_mic_begin(uint8_t scr, uint16_t arg)
{
	const ui_scr_def_t *d = scr < SCR_COUNT ? ui_scr[scr] : NULL;
	if (d == NULL || !(d->flags & SF_LIST) || d->count == NULL || d->item == NULL || sp + 2u >= UI_STACK_MAX)
		return false;
	bool same = mic_built && mic_scr == scr && mic_arg == arg;
	mic_sp = sp;
	mic_scr = scr;
	mic_arg = arg;
	sp++;
	mic_top = sp;
	stack[sp].scr = scr;
	stack[sp].arg = arg;
	stack[sp].focus = 0;
	stack[sp].top = 0;
	mic_home = false;
	if ((d->flags & SF_FILTER) && !same) {
		// The mic's list unfiltered (the radio's own typed keys kept for its list); built once while nothing else
		// rebuilds it
		memcpy(mic_keys, filter_keys, sizeof mic_keys);
		filter_keys[0] = 0;
		ui_filter_rebuild();
		memcpy(filter_keys, mic_keys, sizeof mic_keys);
		mic_built = true;
	}
	return true;
}

uint8_t ui_mic_end(uint8_t *scr, uint16_t *arg)
{
	uint8_t r = UI_MIC_STAY;
	if (mic_home) {
		r = UI_MIC_HOME;
	} else if (sp < mic_top) {
		r = UI_MIC_BACK;
	} else if (sp > mic_top || stack[sp].scr != mic_scr || stack[sp].arg != mic_arg) {
		*scr = stack[sp].scr;
		*arg = stack[sp].arg;
		const ui_scr_def_t *d = ui_scr[*scr];
		if (!(d->flags & SF_LIST) || d->count == NULL || d->item == NULL) {
			// Not a list: open on the radio, the mic's screen under it (Back there goes to it)
			mic_built = false;
			dirty = true;
			return UI_MIC_RADIO;
		}
		r = UI_MIC_GO;
	}
	sp = mic_sp;
	if ((ui_scr[stack[sp].scr]->flags & SF_FILTER) && (r != UI_MIC_STAY || mic_built))
		ui_filter_rebuild();	// the radio's own list again
	if (r != UI_MIC_STAY) {
		update_focus_target();
		dirty = true;
	}
	return r;
}

// The row OK is on, between ui_mic_begin and ui_mic_end
void ui_mic_focus(uint16_t i)
{
	stack[sp].focus = i;
}
