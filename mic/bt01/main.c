// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the main loop. Boots, draws a RadioFoundry-styled screen, links to the radio
// over Bluetooth or the cable as the stock mic does, shows the radio's channel and zone, sends PTT and the channel and
// zone keys. Power key held 1 s turns the mic off. On USB it sends the PC a copy of the mic's startup program
// (usbdump.c)
#include "hw.h"
#include "lcd.h"
#include "keys.h"
#include "link.h"
#include "ui.h"
#include "usbdump.h"
#include "console.h"
#include "dlink.h"
#include "nr.h"
#include "menu.h"
#include "settings.h"
#include "mcache.h"
#include "batlog.h"
#include "batt.h"
#include "keyfn.h"

// The power key: held 2 s turns the mic off (a notice from 0.5 s); a shorter press is the short press
#define POWER_WARN_MS	500u
#define POWER_OFF_MS	2000u

void power_off(bool radio)
{
	con_stage(ST_OFF, "");
	link_ptt(false);
	if (!radio) {
		link_power_off();	// the radio follows if asked to (stock 63 01; the stock mic waits 300 ms too)
	}
	for (uint32_t t0 = ms_now; ms_now - t0 < 300u;) {
		link_poll();	// the PTT release out first, if one was due
		wdg_kick();
	}
	ui_off(radio ? "The radio turned off" : NULL);
	if (radio) {
		for (uint32_t t0 = ms_now; ms_now - t0 < 1400u;) {	// time to read why
			wdg_kick();
		}
	}
	led_set(0);
	amp_set(false);
	delay_ms(600);
	backlight(0);
	pin_lo(GPIOA, 7);		// the BT module off
	usb_stop();
	while (key_power()) {		// the latch drops once the key is let go
		wdg_kick();
	}
	delay_ms(50);
	power_hold(false);
	// Still running: powered from USB. Another press starts over
	for (uint32_t t0 = ms_now;;) {
		wdg_kick();
		if (ms_now - t0 > 500u && key_power()) {
			sys_reset();
		}
	}
}

int main(void)
{
	hw_init();
	lcd_init();
	settings_load();
	mc_init();
	lcd_theme(S.theme);
	con_stage(ST_LCD, "");
	ui_init();
	if (S.orient != ORIENT_UPRIGHT) {
		ui_orient(S.orient);
	}
	backlight(bright_level(S.bright));
	con_stage(ST_UI, "");
	link_init();
	con_stage(ST_LINK, "");
	usb_init();
	con_stage(ST_USB, "pull-up on, clock %lu MHz", (unsigned long)(hclk_hz / 1000000u));
	con_stage(ST_LOOP, "");
	uint32_t late_ms = ms_now + 1500u, pwr_ms = 0, hash_ms = 0;
	bool pwr_armed = false, pwr_warned = false;		// the key that turned the mic on is still held at first
	for (;;) {
		wdg_kick();
		if (!keys_late && (int32_t)(ms_now - late_ms) >= 0) {
			hw_late();
			nr_detect();
			keys_late = true;
		}
		link_poll();
		mc_poll();
		if (keys_late) {
			nr_poll(L.ptt || (L.status[3] & 1u) != 0u, L.status[1] != 0u || L.audio);
		}
		usb_poll();
		con_poll();
		dl_poll();
		uint8_t k = keys_poll();
		bool real = k != 0u;
		if (k == 0u) {
			k = dl_key_take();	// a key from the debug link
		}
		if (k != 0u) {
			con_trace(TR_KEYS, "key press %u %s", k, key_name(k));
			if (real && k == K_STAR) {
				keyfn_star_down();
			}
			if (!ui_key(k)) {	// not taken by the menu, the lock or the screen waking
				keyfn_press(k, real);
			}
		}
		keyfn_poll();
		// # held 1 s: the screen turns to the next way (upright, sideways left, sideways right, upside down)
		if (keys_held() == K_HASH && !S.lock && !menu_active()) {
			if (hash_ms == 0u) {
				hash_ms = MS_STAMP();
			} else if (hash_ms != 1u && ms_now - hash_ms > 1000u) {
				ui_orient_next();
				con_log("screen turned: %s", orient_name[lcd_orientation()]);
				hash_ms = 1u;	// once per hold
			}
		} else {
			hash_ms = 0;
		}
		if (link_radio_off) {
			power_off(true);
		}
		bool ptt = key_ptt() || dl_ptt();
		if (ptt != L.ptt && (L.state == L_RUN || !ptt)) {
			con_trace(TR_KEYS, "PTT %s sent", ptt ? "down" : "up");
			link_ptt(ptt);
		}
		if (!pwr_armed) {
			pwr_armed = !key_power();
		} else if (key_power()) {
			if (pwr_ms == 0u) {
				pwr_ms = MS_STAMP();
			} else if (ms_now - pwr_ms >= POWER_OFF_MS) {
				power_off(false);
			} else if (!pwr_warned && ms_now - pwr_ms >= POWER_WARN_MS) {
				pwr_warned = true;
				ui_banner("Turning off", "Keep holding, or let go", POWER_OFF_MS);
			}
		} else {
			if (pwr_ms != 0u && !pwr_warned) {
				ui_power_short();	// a short press: CH keys between channel and volume
			} else if (pwr_warned) {
				ui_banner_end();	// let go in time: the mic stays on
			}
			pwr_ms = 0;
			pwr_warned = false;
		}
		ui_poll();
		settings_poll();
		batlog_poll();
		batt_poll();
	}
}
