// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > Spectrum (CONFIG_SPECTRUM, ui_spectrum.c). Inside the UI only
#ifndef UI_SPECTRUM_H
#define UI_SPECTRUM_H

#include <stdbool.h>
#include "hal_input.h"

// The screen's keys, before the UI's own: PTT and SK1 (Monitor) too, which never reach a screen otherwise, and SK2.
// True: used
bool ui_spectrum_key(const input_event_t *ev);
// Every UI tick while the screen is on top: true when there is something new to draw
bool ui_spectrum_tick(void);

#endif
