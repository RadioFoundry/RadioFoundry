// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Update mode (docs/spec/app-update.md 2): the keys the board names held at power-on start this instead of the radio.
// Nothing else runs: no storage, settings, radio core, UI task or host link. This task owns the host port and feeds
// the protocol engine (app_update.c), the screen says how the write goes, the power knob still switches off
#include "config.h"
#if CONFIG_HOSTLINK
#include <stddef.h>
#include "board.h"
#include "hal_time.h"
#include "app/power_off.h"
#include "radio/power_switch.h"
#include "app_update.h"
#include "app_update_mode.h"
#include "ui/ui.h"
#include "ui/i18n.h"

#define POLL_MS		50u

static app_update_t engine;

static void send(const uint8_t *buf, size_t len)
{
	board.host_port->write(buf, len);
}

bool app_update_wanted(void)
{
	const hal_app_update_t *t = board.app_update;

	return t != NULL && t->keys != 0 && board.host_port != NULL && (board.input->scan() & t->keys) == t->keys;
}

static void draw(app_update_status_t status)
{
	const char *line;

	switch (status) {
	case APP_UPDATE_RECEIVING:
		line = TR(UPDMODE_STATE_RECEIVING, "Receiving the update");
		break;
	case APP_UPDATE_DONE:
		line = TR(UPDMODE_STATE_DONE, "Done. Restart the radio.");
		break;
	case APP_UPDATE_FAILED:
		line = TR(UPDMODE_STATE_FAILED, "The update failed");
		break;
	default:
		line = TR(UPDMODE_STATE_WAITING, "Waiting for the computer");
		break;
	}
	ui_boot_message(TR(UPDMODE_TITLE, "Update mode"), line);
}

void app_update_mode(void)
{
	const hal_app_update_t *t = board.app_update;
	uint8_t buf[64];
	bool staging = t->begin();
	bool port = board.host_port->start();

	app_update_init(&engine, t, send);
	app_update_status_t shown = (staging && port) ? APP_UPDATE_WAITING : APP_UPDATE_FAILED;
	draw(shown);
	uint32_t polled_ms = hal_millis();
	for (;;) {
		if (port && board.host_port->wait_rx(POLL_MS)) {
			size_t n;

			while ((n = board.host_port->read(buf, sizeof(buf))) > 0) {
				app_update_feed(&engine, buf, n, hal_millis());
			}
		} else if (!port) {
			hal_delay_ms(POLL_MS);
		}
		if (staging && port && engine.status != shown) {
			shown = engine.status;
			draw(shown);
		}
		if ((uint32_t)(hal_millis() - polled_ms) >= PWRSW_POLL_MS) {	// received data ends the wait early
			polled_ms = hal_millis();
			if (power_switched_off()) {
				board.display->set_backlight(0);
				power_latch_off(true);
			}
		}
	}
}
#endif
