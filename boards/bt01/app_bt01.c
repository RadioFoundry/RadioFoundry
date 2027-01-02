// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the start-up and the mic's task. Draws a RadioFoundry-styled screen, links to the
// radio over Bluetooth or the cable, shows the radio's channel and zone, sends PTT and the
// channel and zone keys. Power key held 2 s turns the mic off
#include "pins.h"
#include "board.h"
#include "app/rtos_static.h"
#include "crash/crash.h"
#include "usb/usb_device.h"
#include "usb/usb_port.h"
#include "FreeRTOS.h"
#include "task.h"
#include "flash_bt01.h"
#include "hw.h"
#include "lcd.h"
#include "keys.h"
#include "link.h"
#include "ui.h"
#include "console.h"
#include "dlink.h"
#include "nr.h"
#include "menu.h"
#include "settings.h"
#include "mcache.h"
#include "batt.h"
#include "keyfn.h"

// What the shared code asks a board for that means something on a mic: its name and the chip
const board_t board = {
	.name = "BT01",
	.system = &mcu_system,
};

// The power key: held 2 s turns the mic off (a notice from 0.5 s); a shorter press is the short press
#define POWER_WARN_MS	500u
#define POWER_OFF_MS	2000u

void power_off(bool radio)
{
	con_stage(ST_OFF, NULL);
	link_ptt(false);
	if (!radio) {
		link_power_off();	// the radio follows if asked to (63 01)
	}
	for (uint32_t t0 = ms_now; ms_now - t0 < 300u;) {
		link_poll();	// the PTT release out first, if one was due
		wdg_kick();
	}
	settings_flush();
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
	bt_power(false);		// the BT module off
	usb_port_soft_disconnect(true);
	while (key_power()) {		// the latch drops once the key is let go
		delay_ms(10);
	}
	delay_ms(50);
	power_hold(false);
	// Still running: powered from USB. Another press starts over
	for (uint32_t t0 = ms_now;;) {
		delay_ms(10);
		if (ms_now - t0 > 500u && key_power()) {
			sys_reset(CRASH_WHY_POWER_KEY);
		}
	}
}

#define TASK_STACK	1024	// words
#define TASK_PRIORITY	2	// USB's is above it, the flash erases' below

static void mic_task(void *arg)
{
	(void)arg;
	crash_init();		// the record of a crash before this start, before anything can crash again
	con_init();
	hw_start();
	flash2_init();
	lcd_init();
	settings_load();
	mc_init();
	lcd_theme(S.theme);
	con_stage(ST_LCD, NULL);
	ui_init();
	if (S.orient != ORIENT_UPRIGHT) {
		ui_orient(S.orient);
	}
	backlight(bright_level(S.bright));
	con_stage(ST_UI, NULL);
	link_init();
	con_stage(ST_LINK, NULL);
	usb_cdc_stream.start();
	con_stage(ST_USB, "clock %lu MHz", (unsigned long)(SystemCoreClock / 1000000u));
	con_stage(ST_LOOP, NULL);
	uint32_t late_ms = ms_now + 1500u, pwr_ms = 0, hash_ms = 0;
	bool pwr_armed = false, pwr_warned = false;		// the key that turned the mic on is still held at first
	for (;;) {
		delay_ms(1);		// the tasks below get their time; a serial port brings 12 bytes meanwhile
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
		batt_poll();
	}
}

void app_start(void);
void app_start(void)
{
	RTOS_TASK(mic_task, "mic", TASK_STACK, NULL, TASK_PRIORITY, NULL);
}
