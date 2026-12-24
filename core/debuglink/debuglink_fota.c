// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FOTA updates on the debug link (DL_CMD_FOTA, docs/spec/debuglink.md 3.33): the carrier for every host link port (USB,
// UART, Bluetooth). The request goes to the transfer engine as it is (core/fota/fota_xfer.h has the operations); the
// install's restart is REBOOT's. The fota view section and the UI's progress toast.
#include "config.h"
#include "debuglink/debuglink.h"
#include "debuglink/dl_fmt.h"

#if CONFIG_FOTA
#include "board.h"
#include "hal_time.h"
#include "fota/fota_xfer.h"
#include "radio/radio.h"
#include "ui/ui_svc.h"
#if CONFIG_BT_HOSTLINK
#include "bt/bt.h"
#include "hostlink/hostlink.h"

// Firmware from before the stored Computer link setting has the link off at every start: an install the link carried
// turns it on for the start after
static bool bt_link_used(void) { return hostlink_remote() && bt_host_link(); }
static void bt_link_on(void) { bt_set_host_link(true); }
#endif

static fota_xfer_cfg_t cfg;

static void ready(void)
{
	if (cfg.board == NULL) {
		cfg = (fota_xfer_cfg_t){ .hal = board.fota, .board = RFOUNDRY_BOARD_ID, .restart = debuglink_restart_after_reply,
					.restart_cancel = debuglink_restart_cancel,
					.unsigned_ok = CONFIG_FOTA_UNSIGNED, .now_ms = hal_millis,
					.battery_low = radio_battery_low,
#if CONFIG_BT_HOSTLINK
					.link_off_at_start = bt_link_used, .link_on = bt_link_on,
#endif
		};
		fota_xfer_init(&cfg);
	}
}

size_t debuglink_cmd_fota(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	ready();
	return fota_xfer_handle(req, len, out, cap);
}

void debuglink_fota_service(uint32_t now_ms)
{
	ready();
	fota_xfer_service(now_ms);
	debuglink_restart_poll(now_ms);
}

uint8_t ui_svc_fota(uint8_t *pct, uint32_t *step)
{
	bool installing;
	const uint8_t xs = fota_xfer_progress(pct, step, &installing);
	if (installing) {
		return UI_FOTA_INSTALLING;
	}
	return xs == FOTA_XS_RECEIVING ? UI_FOTA_RECEIVING : xs == FOTA_XS_VERIFYING ? UI_FOTA_VERIFYING : UI_FOTA_NONE;
}

void debuglink_view_fota(dl_text_t *t)
{
	fota_xfer_status_t st;
	ready();
	fota_xfer_status(&st);
	dl_text(t, "fota.built=1\nfota.area=%u\nfota.unsigned=%u\nfota.rec=%u\nfota.rec_value=%u\nfota.xfer=%u\nfota.kind=%u\n",
		board.fota != NULL ? 1u : 0u, (unsigned)CONFIG_FOTA_UNSIGNED, st.rec_state, (unsigned)st.rec_value,
		st.xfer_state, st.kind);
	dl_text(t, "fota.len=%u\nfota.have=%u\nfota.chunks=%u\nfota.phase=%u\nfota.done=%u\nfota.total=%u\nfota.fail=%u\n",
		(unsigned)st.len, (unsigned)st.have, (unsigned)st.chunks, st.phase, (unsigned)st.done, (unsigned)st.total,
		st.fail);
}
#else
void debuglink_view_fota(dl_text_t *t)
{
	dl_text(t, "fota.built=0\n");
}
#endif
