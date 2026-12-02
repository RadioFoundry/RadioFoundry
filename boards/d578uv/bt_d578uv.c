// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV Bluetooth: the module on UART4 (PC10 TX, PC11 RX), 115200 8N1, its AT lines read by drivers/input/bt_at
// and its life (probe, restart, set-up, on and off) run by bt_at_session.h from the key scan. The module's supply is
// the shift register's bit 0x02 (d578uv_bt_supply), on from power-on. Not every model has the module and no pin
// tells: what answers the probe is the module, directly (PRO) or behind the APRS add-on board (PLUS), which relays
// both ways and switches the module on itself (AT+BTON). A radio whose probe gets no line has its supply cut for a
// moment and is probed again once; still nothing is a model without the module. Pairing and audio aren't written:
// the module keeps the pairings made before (inferred).
// The module loads the microphone line (radio_d578uv.c, d578uv_air_tx_gain): the session acts, and the supply
// changes, only while no audio path is live (d578uv_bt_quiet) and a hold-off after one was (bt_at_session_may), and
// the user's off only ignores the module, so the levels the radio was calibrated with (module on) hold. The radio's
// own cut for a P25 or NXDN transmission (d578uv_bt_off) restarts the module when tx_off restores the supply; the
// session is told (bt_at_session_restored) and checks the module afterwards without restarting it again
#include "config.h"
#include "d578uv.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "input/bt_at/bt_at_session.h"

#if CONFIG_BT_PTT

#define BT_BAUD			115200u
#define BT_IRQ_PRIORITY		6
// The hand mic asks "+BT MIC" in its tunnel and takes this answer as a radio being there
#define BT_MIC_ANSWER		"+RADIO OK"

static bt_at_t bt;
static bt_at_session_t ses;
static uint32_t offs;
static int8_t supply = 1;		// what d578uv_bt_supply last set: on from power-on
static int8_t supply_want = -1;		// a supply change the session asked for, not applied yet (-1: none)
static volatile bool want_on = true;	// the user's setting (d578uv_bt_enable)
static volatile bool cut;		// the radio cut the supply for a transmission (d578uv_bt_off), not yet told

void MCU_UART4_HANDLER(void)
{
	int32_t c = mcu_uart_take(MCU_UART4);
	if (c == MCU_UART_ERROR) {
		bt_at_error(&bt);
	} else if (c != MCU_UART_NONE) {
		bt_at_byte(&bt, (uint8_t)c);
	}
}

void d578uv_bt_init(void)
{
	bt_at_init(&bt);
	bt_at_session_init(&ses, want_on, hal_millis());
	mcu_pin_rx(PIN_BT_RX, BT_RX_AF, MCU_PULL_UP);
	mcu_pin_af(PIN_BT_TX, BT_TX_AF, false);
	mcu_uart_start(MCU_UART4, BT_BAUD, true);
	NVIC_SetPriority(MCU_UART4_IRQn, BT_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_UART4_IRQn);
}

static void send(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		mcu_uart_put(MCU_UART4, (uint8_t)s[i]);
	}
}

// From the key scan: the session's next step, then PTT and Monitor while Bluetooth is on
uint32_t d578uv_bt_scan(void)
{
	uint32_t now = hal_millis();
	char head[BT_AT_SEND_HEADER];
	if (supply_want >= 0 && d578uv_bt_supply(supply_want != 0)) {
		supply = supply_want;	// late: the session's wait counts from now
		supply_want = -1;
		ses.t = now;
	}
	// Nothing changes while audio plays or a transmission runs, nor for a hold-off after, nor before a supply
	// change is through
	bool quiet = d578uv_bt_quiet();
	if (cut && quiet) {
		cut = false;		// quiet: no bt_cut, so tx_off has restored the supply
		bt_at_session_restored(&ses, now);
	}
	bool tick = bt_at_session_may(&ses, quiet, now) && supply_want < 0;
	bt_at_do_t d = { NULL, -1 };
	NVIC_DisableIRQ(MCU_UART4_IRQn);
	if (tick) {
		bt_at_session_enable(&ses, &bt, want_on, now);
		d = bt_at_session_tick(&ses, &bt, now);
	}
	bool on = bt_at_session_on(&ses);
	if (!on) {
		bt_at_release(&bt);	// nothing held over from before it went off
		bt.links = 0;
		bt.data_link = false;
		bt.detents = 0;
	}
	bool hello = on && bt.mic_hello;
	bt.mic_hello = false;
	if (hello) {
		bt_at_send_header(&bt, head, (uint16_t)(sizeof(BT_MIC_ANSWER) - 1u));
	}
	bool ptt = bt_at_ptt(&bt);
	bool monitor = bt.monitor;
	NVIC_EnableIRQ(MCU_UART4_IRQn);
	if (d.cmd != NULL) {
		// Audio may have gone live since the check above (the radio task runs first): then not now. What is left
		// is a transmission keyed within the send itself, about 1.5 ms
		if (d578uv_bt_quiet()) {
			send(d.cmd, strlen(d.cmd));
		} else {
			bt_at_session_unsent(&ses);
		}
	}
	if (hello) {
		send(head, sizeof(head));
		send(BT_MIC_ANSWER, sizeof(BT_MIC_ANSWER) - 1u);
	}
	if (d.supply >= 0 && d.supply != supply) {
		if (d578uv_bt_supply(d.supply != 0)) {
			supply = d.supply;
		} else {
			supply_want = d.supply;	// keying or audio began since the check: at the next scan that may
		}
	}
	if (!on) {
		return 0;
	}
	return (ptt ? 1u << KEY_PTT : 0u) | (monitor ? 1u << KEY_BT_MONITOR : 0u);
}

// The hand mic's channel knob steps, for the encoder's count (input_d578uv.c). Taken either way, so a step that came in
// after the key scan cleared them doesn't turn the channel while Bluetooth is off or being set up
int8_t d578uv_bt_detents(void)
{
	NVIC_DisableIRQ(MCU_UART4_IRQn);
	int8_t d = bt_at_detents(&bt);
	NVIC_EnableIRQ(MCU_UART4_IRQn);
	return bt_at_session_on(&ses) ? d : 0;
}

// Settings > Connections > Bluetooth (hal_input_t.bt_enable), from the UI task: the key scan takes it
void d578uv_bt_enable(bool on)
{
	want_on = on;
}

void d578uv_bt_stats(hal_bt_stats_t *st)
{
	st->present = bt.present;
	st->ptt = bt_at_ptt(&bt);
	st->key = bt.key;
	st->keys = bt.key_events;
	st->lines = bt.lines;
	st->errors = bt.errors;
	st->links = (uint8_t)(bt.links + (bt.data_link ? 1u : 0u));
	st->offs = offs;
}

// The diagnostics line (diag_d578uv.c)
static const char *const state_names[] = { "probe", "cut", "boot", "none", "setup", "on", "off", "wake" };

void d578uv_bt_diag(d578uv_bt_diag_t *d)
{
	d->state = ses.state < sizeof(state_names) / sizeof(state_names[0]) ? state_names[ses.state] : "?";
	d->module = bt.module_ver;
	d->board = bt.board_ver;
	d->aprs = bt.aprs_frames;
	d->aprs_bad = bt.aprs_bad;
	d->restarts = ses.restarted;
}

// The radio powers the module off for a P25 or NXDN transmission (radio_d578uv.c, tx) only while it serves no link:
// with one up, the key fob or hand mic holding PTT would drop and end the transmission. A module the user turned off
// or one not set up serves none. Single byte reads, no lock
bool d578uv_bt_linked(void)
{
	return bt_at_session_on(&ses) && bt_at_linked(&bt);
}

// From tx(), before the supply goes off: the session hears of the restart once tx_off has restored it
void d578uv_bt_off(void)
{
	offs++;
	cut = true;
}

#endif
