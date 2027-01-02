// SPDX-License-Identifier: MIT
// RadioFoundry BT01 mic firmware: the mic's menu (MENU opens it, EXIT backs out)
#ifndef MENU_H
#define MENU_H

#include <stdint.h>
#include <stdbool.h>

bool menu_active(void);
void menu_open(void);
void menu_close(void);
bool menu_mic_page(void);
void menu_link_lost(void);	// on a mic page: what is behind it goes	// on the mic's own settings (they work with no link)
void menu_key(uint8_t k);	// a key while the menu is open
bool menu_draw(bool all);	// draws what changed (all: everything); false once it has closed itself
uint8_t bright_level(uint8_t step);	// brightness step 1-5 to the backlight's 0-255

#endif
