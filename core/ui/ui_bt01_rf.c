// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's state for a BT01 mic running RadioFoundry's mic firmware (CONFIG_BT01_RF,
// drivers/input/bt_at/bt01_rf.h): signal, encryption, the caller, the supply, the band receiving. From the UI
// task (ui_app_tick), and the mic's radio key functions done here through the key map
#include "config.h"
#if CONFIG_BT_PTT && CONFIG_BT01_RF
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "radio/radio.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "input/input.h"
#include "input/keyassign.h"
#include "input/bt_at/bt01_rf.h"
#include "ui_screens.h"
#include "ui_nav.h"
#include "ui_bt01_rf.h"

#define RF_IDLE_MS	1000u	// the record's rate
#define RF_RX_MS	250u	// ... while a signal plays (the mic's signal bar)

static void put(char *d, size_t cap, const char *s)
{
	size_t n = strlen(s);
	if (n >= cap)
		n = cap - 1u;
	memcpy(d, s, n);
	d[n] = '\0';
}


static __attribute__((noinline)) void fill(const radio_view_t *v, uint32_t now, bt01_rf_info_t *i)
{
	memset(i, 0, sizeof *i);
	i->rx_band = 0xFFu;
#if CONFIG_DUAL_WATCH
	const ui_dual_t *d = &ui_st.dual;
	if (d->on) {
		i->dual = (uint8_t)(1u | (d->sel & 1u) << 1);
		i->rx_band = d->rx;	// UI_DUAL_NONE (0xFF) when nothing plays
	}
#endif
	bool rx = v->state == RS_RX, tx = v->state == RS_TX;
	if (rx)
		i->flags |= BT01_RF_RX;
	if (tx)
		i->flags |= BT01_RF_TX;
	if (rx && v->rssi_dbm < 0)
		i->rssi_dbm = (int8_t)(v->rssi_dbm < -127 ? -127 : v->rssi_dbm);
	i->supply_mv = v->supply_mv;
	// The channel's encryption, as Home shows it: an AES-256 channel, else a loaded privacy key (Home's "Priv" chip)
	const char *b = NULL;
#if CONFIG_DMR_AES
	if (v->ch.kind == CODEPLUG_KIND_DMR_AES)
		b = "AES256";
#endif
#if CONFIG_DMR
	if (b == NULL && v->ch.mode == RADIO_MODE_DMR && v->dmr.privacy)
		b = "Priv";
#endif
	if (b != NULL) {
		i->flags |= BT01_RF_ENC;
		put(i->badge, sizeof i->badge, b);
	}
	(void)now;
	if (!rx)
		return;
#if CONFIG_DMR
	if (v->ch.mode == RADIO_MODE_DMR && v->dmr.call.src != 0u) {
		const radio_dmr_call_t *c = &v->dmr.call;
		i->flags |= BT01_RF_DIGITAL;
		if (c->emergency)
			i->flags |= BT01_RF_EMERGENCY;
		i->caller_id = c->src;
		put(i->caller, sizeof i->caller, v->dmr.alias[0] != '\0' ? v->dmr.alias : c->src_name);
	}
#endif
}

// The mic's Zone list: up to BT01_RF_ZONES_N zone names from zone first (none past the last zone)
static __attribute__((noinline)) void zones(uint32_t first, uint8_t f[BT01_RF_INFO_LEN])
{
	static char names[BT01_RF_ZONES_N][BT01_RF_ZONE_NAME + 1u];
	uint8_t n = 0;
	while (n < BT01_RF_ZONES_N && first + n < 0xFFFFu && codeplug_zone_name((uint16_t)(first + n), names[n]))
		n++;
	input_bt_rf_info(f, bt01_rf_zones_frame((uint16_t)first, n, (const char (*)[BT01_RF_ZONE_NAME + 1u])names, f));
}

void ui_bt01_rf_tick(const radio_view_t *v, uint32_t now)
{
	static uint32_t last;
	static bt01_rf_info_t info;
	static uint8_t f[BT01_RF_INFO_LEN];
	// The mic's radio key functions: one at a time, through the key map (as the debug link's keys)
	uint32_t arg = 0;
	uint16_t fn = input_bt_rf_take(&arg);
	if (fn == 0x400u) {
		zones(arg, f);	// zone names, in the state frame's place this time
		return;
	}
	if ((fn & 0x200u) != 0u) {
		// A keypad entry: the zone's channel at a position, or the VFO's frequency (in the VFO only)
		if ((fn & 0xFFu) == BT01_RF_GO_POS && !v->vfo && arg < v->zone_size)
			radio_req_zone_pos((uint16_t)arg);
		else if ((fn & 0xFFu) == BT01_RF_GO_HZ && v->vfo && arg != 0u)
			radio_req_vfo_set(arg);
		fn = 0;
	}
	if (fn != 0u) {
		uint8_t a = keyassign_action((uint8_t)fn);
		if (a != 0u)
			(void)input_inject_action(a, (fn >> 8) != 0u ? GESTURE_LONG : GESTURE_PRESS, 0);
	}
	// The radio's toast, as it shows: the mic shows it too (the state frame waits its turn, the slot is one)
	static const char *toast;
	static char said[BT01_RF_NOTE_LEN + 1u];
	if (ui_st.toast != toast || (toast != NULL && strncmp(toast, said, BT01_RF_NOTE_LEN) != 0)) {
		toast = ui_st.toast;
		said[0] = '\0';
		if (toast != NULL) {
			put(said, sizeof said, toast);
			input_bt_rf_info(f, bt01_rf_note_frame(said, f));
			last = now;
			return;
		}
	}
	if (now - last < (v->state == RS_RX ? RF_RX_MS : RF_IDLE_MS))
		return;
	last = now;
	fill(v, now, &info);
	input_bt_rf_info(f, bt01_rf_info_frame(&info, f));
}
#endif
