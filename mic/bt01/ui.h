// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef UI_H
#define UI_H

#include <stdint.h>

void ui_init(void);
void ui_poll(void);
void ui_key(uint8_t k);
void ui_orient(unsigned o);	// 0 upright, 1 sideways left, 2 sideways right, 3 upside down
void ui_orient_next(void);
void ui_installing(void);
void ui_off(void);

#endif
