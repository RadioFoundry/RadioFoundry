// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Update mode at power-on (app_update_mode.c, docs/spec/app-update.md 2)
#ifndef APP_UPDATE_MODE_H
#define APP_UPDATE_MODE_H

#include <stdbool.h>

// The board's update keys are held now (after board.input->init()) and the radio has a host port
bool app_update_wanted(void);
// Serve update mode until the radio is switched off; never returns
void app_update_mode(void);

#endif
