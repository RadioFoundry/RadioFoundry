// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The user interface task (docs/ux/, docs/spec/ui.md)
#ifndef UI_H
#define UI_H

#include "ui_app.h"

void ui_start(void);
// The boot splash without the boot text, drawn as soon as the display is up (the start-up task, before the storage and
// the radio's set-up)
void ui_boot_splash(void);
// The splash again with the codeplug's boot text, as soon as the codeplug is read: the radio's set-up after it can take
// seconds, so the text is not left to the UI task. Nothing to draw without a text
void ui_boot_text(void);
// The splash stays up this long from its last draw, however late the UI task starts
#define UI_SPLASH_MS	1000u
static inline bool ui_splash_holds(uint32_t now, uint32_t drawn)
{
	return now - drawn < UI_SPLASH_MS;
}
// The same splash with two lines of text under the name, for a boot mode that runs without the UI task
void ui_boot_message(const char *line1, const char *line2);
// The screen shown now, for the debug link's view: "home", "quick", "hub", "find", "diag", "hotspot", ... (any task)
const char *ui_screen_name(void);
// What is on screen (screen, depth, focus, banner, lock, Find query), as of the UI task's last pass (any task)
void ui_get_status(ui_app_status_t *st);
// The backlight level last set, percent (any task)
uint8_t ui_backlight(void);
// The debug link's brightness over the stored one, 10-100 %, RAM only; 0 ends it (any task). Dim and off times still
// apply. Lets a test hold a level whose PWM it measures
void ui_brightness_override(uint8_t pct);
// Quiet screen: the radio's own activity (a call, an open squelch, their own PTT) doesn't light the screen; a key,
// a banner or the emergency screen still does. RAM only; a key press ends it
void ui_quiet_screen_set(bool on);
bool ui_quiet_screen(void);

#endif
