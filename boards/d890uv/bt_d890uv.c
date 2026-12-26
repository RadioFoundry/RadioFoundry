// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D890UV Bluetooth: the module sits behind the option board, its AT lines carried in the board's text frames
// (optb_d890uv.c), run by drivers/bluetooth (bt_dev.h, the AT+ command set) from the key scan. This file is its
// transport only: the board's text frames go to the parser as they arrive, under the link's lock (the radio task's APRS
// poll may take them) and then the parser's: no copy. The order is always the link's lock, then the parser's (nothing
// holds the parser's across a send). The module takes the set-up through its role only: its gain ranges differ from the
// other module's. No supply switch is known: a restart the session asks for is skipped. The board must be set up before
// anything is sent
#include "config.h"
#if CONFIG_BT
#include "d890uv.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "app/rtos_static.h"
#if CONFIG_DEBUGLINK
#include "debuglink/dl_fmt.h"
#endif
#include "bluetooth/bt_dev.h"
#include "bluetooth/cmd_at/bt_cmd_at.h"
#include "bluetooth/cmd_at/bt_at_session.h"
#if CONFIG_BT01
#include "accessory/bt01.h"
#endif

static SemaphoreHandle_t parser;	// the parser, between the key scan and the readers of board.bt

static void lock(void)
{
	xSemaphoreTake(parser, portMAX_DELAY);
}

static void unlock(void)
{
	xSemaphoreGive(parser);
}

// The board's text frame, under the link's lock
static void text_in(const uint8_t *p, uint16_t n)
{
	lock();
	for (uint16_t i = 0; i < n; i++) {
		bt_dev_byte(p[i]);
	}
	unlock();
}

static void service(void)
{
	d890uv_optb_service();
}

static bool send(const bt_part_t *parts, uint8_t count)
{
	optb_part_t p[3];
	for (uint8_t i = 0; i < count && i < 3u; i++) {
		p[i].p = parts[i].p;
		p[i].n = parts[i].n;
	}
	return d890uv_optb_send_text(p, count < 3u ? count : 3u);
}

// Nothing goes to the module before the board is set up
static bool quiet(void)
{
	return d890uv_optb_ready();
}

// The module's hands-free levels
static const uint8_t mic_gains[HAL_BT_GAIN_LEVELS] = { 5, 7, 9, 11, 13 };
static const uint8_t spk_gains[HAL_BT_GAIN_LEVELS] = { 11, 16, 21, 26, 30 };

const bt_port_t bt_port = {
	.cmdset = &bt_cmdset_at,
	.service = service,
	.send = send,
	.quiet = quiet,
	.radio_audio = d890uv_bt_radio_audio,
#if CONFIG_BT_AUDIO
	.route = d890uv_bt_route,
#endif
	.lock = lock,
	.unlock = unlock,
	.steps = BT_AT_STEP_ROLE + 1u,
	.no_a55a = true,	// the option board's frame start
	.mic_gains = mic_gains,
	.spk_gains = spk_gains,
};

void d890uv_bt_init(void)
{
	parser = RTOS_MUTEX();
	bt_dev_init();
	d890uv_optb_start_text(text_in);
}

uint32_t d890uv_bt_scan(void)
{
	uint32_t bits = (bt_dev_poll(hal_millis()) & BT_KEY_PTT) != 0u ? 1u << KEY_PTT : 0u;
#if CONFIG_BT01
	_Static_assert(KEY_DOWN == KEY_0 + 15 && KEY_STAR == KEY_0 + 10 && KEY_MENU == KEY_0 + 12, "keypad order");
	int8_t k = bt01_keypad(bt_dev_mic_key());	// a BT01's keys are the radio's keypad (KEY_0 .. KEY_DOWN in order)
	if (k >= 0) {
		bits |= 1u << (KEY_0 + k);
	}
#endif
	return bits;
}

#if CONFIG_DEBUGLINK
void d890uv_bt_view(char *buf, uint8_t len)
{
	bt_diag_t d;
	bt_dev_diag(&d);
	hal_bt_status_t st;
	bt_dev_hal.status(&st);
	const char *module = d.module != NULL && d.module[0] != '\0' ? d.module : "-";
	dl_fmt(buf, len, "bt=%s,%s,%u,%lu,%lu,%lu,%lu,%lu,%lu,%lu", d.state, module,
	       (unsigned)st.links, (unsigned long)st.lines, (unsigned long)st.errors, (unsigned long)d.in,
	       (unsigned long)d.out, (unsigned long)d.chunks, (unsigned long)d.refused,
	       (unsigned long)d.drops);
}
#endif
#endif
