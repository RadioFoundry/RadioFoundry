// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV Bluetooth: the module on UART4 (PC10 TX, PC11 RX), 115200 8N1, its AT lines read by drivers/input/bt_at
// and its life (probe, restart, set-up, on and off) run by bt_at_session.h from the key scan. The module's supply is
// the shift register's bit 0x02 (d578uv_bt_supply), on from power-on. Not every model has the module and no pin
// tells: what answers the probe is the module, directly (PRO) or behind the APRS add-on board (PLUS), which relays
// both ways and switches the module on itself (AT+BTON). The board says nothing until its hello (BT_AT_BOARD_HELLO,
// sent when the probe gets no line). A radio silent to both has its supply cut for a moment and is tried again once;
// still nothing is a model without the module. Pairing and audio aren't written:
// the module keeps the pairings made before (inferred).
// The module loads the microphone line: the session acts, and the supply changes, only while no audio path is live
// (d578uv_bt_quiet) and a hold-off after one was (bt_at_session_may), and the user's off only ignores the module, so
// the levels the radio was calibrated with (module on) hold
#include "config.h"
#include "d578uv.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "input/bt_at/bt_at_session.h"
#include "input/bt_at/bt_at_raw.h"
#include "input/bt_at/bt01_link.h"
#include "position/position.h"

#if CONFIG_BT_PTT

#define BT_BAUD			115200u
// Above the radio's burst interrupt (3) and the RTOS's masking (4): a byte is lost when one waits more than 87 us at
// 115200, a garbled frame costs the BT01 a 1 s resend (its sync took 40 s). The handler only parses, no RTOS calls
#define BT_IRQ_PRIORITY		2
// The hand mic asks "+BT MIC" in its tunnel and takes this answer as a radio being there
#define BT_MIC_ANSWER		"+RADIO OK"

static bt_at_t bt;
static bt_at_session_t ses;
static bt_at_raw_t raw;			// a line from the bench (DL_CMD_BT) or the menu, and what came back
static int8_t supply = 1;		// what d578uv_bt_supply last set: on from power-on
static int8_t supply_want = -1;		// a supply change the session asked for, not applied yet (-1: none)
static volatile bool want_on = true;	// the user's setting (d578uv_bt_enable)
static volatile uint8_t dump_src;	// the bench dump's source: 0 none, 1 the module, 2 the cable microphone
#if D578UV_BT01
static bt_at_t cab;			// the cable microphone's line read as the module's: a BT01 on the cable
// What the radio is on (d578uv_bt_channel, the UI task), and a count of its changes: the key scan copies it while the
// count holds still
static hal_bt_channel_t bt_ch[2];	// the mic's bands A and B
static volatile uint8_t bt_ch_gen;
// A BT01 on one path (the module's tunnel or the cable): its link state (bt01_link.h, docs/spec/bt01-mic.md)
typedef struct {
	bool on;			// it said hello: its start-up check is answered
	bool tx;			// the radio's state frames last said transmitting
	uint8_t idle_left;		// idle repeats still to go after a release (one can be lost on the way)
	uint16_t replies;
	uint32_t tx_ms;			// when the state frames last went
	uint32_t heard;			// its last PTT frame or call ack
	uint32_t ptt_ms;		// when its PTT went down (0 up)
	bool shown;			// a channel record went: gen is what the mic shows
	uint8_t gen;			// bt_ch_gen at that record
	uint32_t z05;			// the modes, zones and main band record 05 last carried (bt01_z05)
	// The refresh (bt01_run): its items, then the 5A flip's set and clear back to back. 0 for none (kept odd)
	uint32_t again_ms;
	uint32_t key_ms;		// its last key the radio did (0 none)
	uint32_t rq_ms;			// its last frame other than the idle clock ask (0 none)
	uint32_t clear_ms;		// the flip's clear again then (0 none)
	uint8_t clears;			// how many more
#if CONFIG_BT01_RF
	bool rf;			// our own mic firmware (bt01_rf.h), and the state frame it last got
	uint8_t rf_sent;
#endif
} bt01_path_t;
static bt01_path_t p_bt, p_cab;
typedef void (*bt01_out_t)(uint8_t *f, uint16_t n);
#define BT01_PTT_SILENT_MS	6000u	// the longest hold after a PTT frame
#define BT01_PTT_MAX_MS		60000u	// the longest hold at all: the call acks alone keep a lost release held
#endif

void MCU_UART4_HANDLER(void)
{
	int32_t c = mcu_uart_take(MCU_UART4);
	if (c == MCU_UART_ERROR) {
		bt_at_error(&bt);
	} else if (c != MCU_UART_NONE) {
		bt_at_byte(&bt, (uint8_t)c);
		if (dump_src != 2u) {
			bt_at_raw_byte(&raw, (uint8_t)c);
		}
	}
}

// Each byte from the cable microphone's line (input_d578uv.c): a BT01 on the cable, and the bench dump
void d578uv_bt_tap(uint8_t c)
{
#if D578UV_BT01
	bt_at_byte(&cab, c);	// a BT01 on the cable: its frames, as the module's tunnel carries them
#endif
	if (dump_src == 2u) {
		bt_at_raw_byte(&raw, c);
	}
}

void d578uv_bt_init(void)
{
	bt_at_init(&bt);
	bt_at_raw_init(&raw);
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

#if D578UV_BT01
// A position at the mic's last clock or GPS page ask (04 51 every 18 s, and in its check before 04 5A): what its status
// says about one. Looked up there and not here: a lookup under a send is 56 bytes past the input task's stack
static bool bt01_fix;

// A status going out (5A, or the 04 5A reply) with the radio's GPS state, which the mic's GPS Info goes by
// (bt01_status_gps): on while Settings > Location > GPS is, or while there is any position for its GPS page (04 52)
// to show; a position while there is one
static void bt01_gps_mark(uint8_t *f, uint16_t n)
{
	bool on = bt01_fix;
#if CONFIG_GPS
	on = on || position_gps_enabled();
#endif
	bt01_status_gps(f, n, (uint8_t)((on ? BT01_GPS_ON : 0u) | (bt01_fix ? BT01_GPS_FIX : 0u)));
}

// One frame into the module's tunnel to the BT01: its header, the frame, CR LF
static void bt01_send(uint8_t *f, uint16_t n)
{
	bt01_gps_mark(f, n);
	char h[BT_AT_SEND_HEADER];
	bt_at_send_header(&bt, h, n);
	send(h, sizeof(h));
	send((const char *)f, n);
	send("\r\n", 2u);
}

// One frame to the BT01 on the cable: +ADATA:00,len CR LF, the frame, CR LF (docs/spec/bt01-mic.md 2)
static void bt01_send_cab(uint8_t *f, uint16_t n)
{
	bt01_gps_mark(f, n);
	char h[15] = "+ADATA:00,";
	h[10] = (char)('0' + n / 100u);
	h[11] = (char)('0' + n / 10u % 10u);
	h[12] = (char)('0' + n % 10u);
	h[13] = '\r';
	h[14] = '\n';
	d578uv_mic_send(h, sizeof(h));
	d578uv_mic_send((const char *)f, n);
	d578uv_mic_send("\r\n", 2u);
}

// A request from the BT01 (rq, rq_n; req false for none) and its PTT state (b), on one path: the hold's watchdog
static void bt01_take(bt01_path_t *p, bt_at_t *b, bool req, const uint8_t *rq, uint32_t now)
{
	if (req) {
		if (rq[0] == 0x56u || rq[0] == 0x03u) {
			p->heard = now;		// a PTT frame, or its ack of the 58/5E sent every 500 ms in a call: the mic still holds
		} else if (rq[0] == 0x01u) {
			b->mic_ptt = false;	// the mic started over (hello): whatever it held is gone. Not on 04: it asks 04 51 mid-call
		}
	}
	// A BT01 whose release is lost (asleep, out of range, its frame garbled) would hold the transmitter: PTT drops
	// BT01_PTT_SILENT_MS after its last PTT frame or call ack
	if (b->mic_ptt && p->on && now - p->heard > BT01_PTT_SILENT_MS) {
		b->mic_ptt = false;
	}
	// The mic acks the call frames whether or not its PTT is down, so a release lost on the way would hold the
	// transmitter for as long as the mic stays linked: a hold drops BT01_PTT_MAX_MS after the PTT went down. The mic's
	// next press (56 01) keys again
	if (!b->mic_ptt) {
		p->ptt_ms = 0u;
	} else if (p->ptt_ms == 0u) {
		p->ptt_ms = now | 1u;
	} else if (now - p->ptt_ms > BT01_PTT_MAX_MS) {
		b->mic_ptt = false;
		p->ptt_ms = 0u;
	}
}

// The channel the mic is to show, copied into bt_cur while bt_ch_gen holds still (the key scan's own copy: off the
// input task's stack, which has no room for it); its count
static hal_bt_channel_t bt_cur[2];
static uint8_t bt01_now(void)
{
	uint8_t g;
	do {
		g = bt_ch_gen;
		memcpy(bt_cur, bt_ch, sizeof bt_cur);
	} while (g != bt_ch_gen);
	return g;
}

// Record 05's fields as one value: each band's mode and zone, and the main band
static uint32_t bt01_z05(void)
{
	uint32_t v = bt_cur[1].main ? 1u : 0u;
	for (unsigned b = 0; b < 2u; b++) {
		v |= (bt_cur[b].vfo ? 0x80u : (uint32_t)(bt_cur[b].zone_index & 0x7Fu)) << (8u + 8u * b);
	}
	return v;
}

// An item's reply (frame, n long) with what the radio is on (bt_cur) over the defaults
// The GPS page (04 52) from a fix. Its own frame, off bt01_run's (the input task's stack): position_fix is called
// from bt01_run, not from here, so the two frames never stack
static __attribute__((noinline)) void bt01_gps_reply(uint8_t *frame, const position_fix_t *g)
{
	bt01_gps_fill(frame, g->lat, g->lon, g->speed_kmh, g->alt_m, g->date, g->utc_hms, position_tz_min());
}

static __attribute__((noinline)) void bt01_item_fill(uint8_t *frame, uint16_t n)
{
	const hal_bt_channel_t *c = &bt_cur[frame[1] == 0x2Au || frame[1] == 0x2Du ? 1 : 0];
	switch (frame[1]) {
	case 0x05u:
		bt01_rec05_fill(frame, n, bt_cur[0].vfo, bt_cur[1].vfo, bt_cur[0].zone_index, bt_cur[1].zone_index,
				bt_cur[1].main ? 1u : 0u);
		break;
	case 0x29u:
	case 0x2Au:
		bt01_zone_fill(frame, n, c->zone, c->zone_index, c->zone_pos);
		break;
	case 0x2Cu:
	case 0x2Du:
		bt01_ch_fill(frame, n, c->rx_hz, c->power, c->bw == RADIO_BW_25K, c->mode != RADIO_MODE_FM, c->name,
			     c->channel_number != 0u ? (uint16_t)(c->channel_number - 1u) : 0u, (uint8_t)c->zone_pos);
		break;
	case 0x09u:
		bt01_side_keys(frame, n);
		break;
	case 0x11u:
		bt01_zone_list(frame, n, bt_cur[0].zones);
		break;
	default:
		break;
	}
}

// The radio's own copy of item (its reply to 04 item 00 00 00 00) with what it is on, unasked, into frame
static __attribute__((noinline)) uint16_t bt01_push(uint8_t item, uint8_t *frame)
{
	// The channels in their long form: the mic reads a 2C|2D by the flag of its own last request for it (01 after
	// any flip), and a short one as long gives it junk channel numbers
	const uint8_t rq[6] = {0x04u, item, (item == 0x2Cu || item == 0x2Du) ? 0x01u : 0x00u, 0, 0, 0};
	uint16_t n = bt01_reply(rq, sizeof rq, frame);
	bt01_item_fill(frame, n);
	return n;
}

// The mic's own keys, done by the radio (bt01_cmd): channel steps for the encoder's count, and a key of the cable
// microphone's keypad pressed for a moment (its zone and A/B keys)
static volatile int8_t bt01_steps;
static uint8_t bt01_tap;		// KEY_*, 0 none
static uint32_t bt01_tap_ms;
#define BT01_TAP_MS		150u	// held this long: past the debounce, short of a long press

static void bt01_press(uint8_t key, uint32_t now)
{
	if (bt01_tap == 0u) {
		bt01_tap = key;
		bt01_tap_ms = now;
	}
}

// A command from the mic (docs/spec/bt01-mic.md 6): 04 2C|2D 01 55 pos dir its channel up / down, 08 39 zone its
// zone keys (the zone it went to), 08 19 band its main band switch. Its questions after a key are answered at once
// (with what the radio is on then), and the refresh goes once the radio has moved and the mic is done asking (7)
#define BT01_AGAIN_MS		1500u	// after one of its keys, the refresh at the latest
#define BT01_SETTLE_MS		500u	// after the radio moved on one of its keys
#define BT01_KEY_MS		3000u	// a change this soon after one of its keys is that key's
#define BT01_QUIET_MS		1500u	// the refresh waits until the mic has asked nothing this long
#define BT01_RECLEAR_MS		400u	// the flip's clear again, twice, this far apart

static __attribute__((noinline)) void bt01_cmd(bt01_path_t *p, const uint8_t *rq, uint16_t rq_n, uint32_t now)
{
	uint8_t tap = bt01_tap;
	int8_t steps = bt01_steps;
	(void)bt01_now();
	uint8_t main = bt_cur[1].main ? 1u : 0u;
	const hal_bt_channel_t *c = &bt_cur[main];
	if (rq_n == 6u && rq[0] == 0x04u && (rq[1] == 0x2Cu || rq[1] == 0x2Du) && rq[2] == 0x01u && rq[3] == 0x55u) {
		bt01_steps = (int8_t)(bt01_steps + (rq[5] != 0u ? 1 : -1));
	} else if (rq_n == 23u && rq[0] == 0x08u && rq[1] == 0x39u && rq[2] != c->zone_index && c->zones != 0u) {
		bt01_press(rq[2] == (c->zone_index + 1u) % c->zones ? KEY_MIC_PB : KEY_MIC_PC, now);
	} else if (rq_n == 23u && rq[0] == 0x08u && rq[1] == 0x19u && rq[2] != main) {
		bt01_press(KEY_MIC_AB, now);
	}
	if (rq[0] == 0x57u) {
		// Its scan commands (57 48 stop, 57 49 direction) mean it holds the radio for scanning, which the radio
		// never does with it: a flip's clear it missed. The clear again at once (docs/spec/bt01-mic.md 7)
		p->clear_ms = now | 1u;
		p->clears = 1u;
	}
	if (bt01_tap != tap || bt01_steps != steps) {
		p->again_ms = (now + BT01_AGAIN_MS) | 1u;
		p->key_ms = now | 1u;
	}
}

// Its answer and the radio's state frames around its PTT, out by send (bt01_link.h)
// A request is rq_n bytes at rq (0: none). Few arguments: the input task's stack has no room for more
static uint8_t frame[BT01_REPLY_MAX];
static uint32_t bt_audio_off_ms;	// AT+AUDIO=0 due 12 s after the last voice, as stock (0 none)
static bool bt_audio_open, bt_spk_on;	// AT+AUDIO=1 / AT+SPKEN=1 sent and not undone
bool d578uv_bt_linked(void)
{
	return p_bt.on;
}
// The module's voice link to the mic, opened once and held for a while after the last voice
static void bt_audio_up(void)
{
	if (!bt_audio_open) {
		send("AT+AUDIO=1\r\n", 12);
		bt_audio_open = true;
	}
	bt_audio_off_ms = 0;
}
static void bt01_run(bt01_path_t *p, const bt_at_t *b, const uint8_t *rq, uint16_t rq_n, uint32_t now)
{
	bool req = rq_n != 0u;
	bt01_out_t out = p == &p_bt ? bt01_send : bt01_send_cab;
	if (req && bt01_hello(rq, rq_n)) {
		p->on = true;		// a BT01: its check is answered from here on
		p->shown = false;
		p->again_ms = p->key_ms = p->rq_ms = p->clear_ms = 0;
#if CONFIG_BT01_RF
		p->rf = false;
#endif
	}
	if (req && p->on) {
		bt01_cmd(p, rq, rq_n, now);
		if (!(rq_n == 6u && rq[0] == 0x04u && rq[1] == 0x51u)) {
			p->rq_ms = now | 1u;	// mid key action: its key task and main loop share one request slot
		}
	}
	// The BT01 is answered during a transmission too: its PTT up and the radio's state frames go then
	bool mic_tx = p->on && b->mic_ptt;
	if (req && p->on) {
#if CONFIG_BT01_RF
		uint16_t n = d578uv_bt_rf_req(rq, rq_n, &p->rf, frame);
		if (n == 0u)
			n = bt01_reply(rq, rq_n, frame);
#else
		uint16_t n = bt01_reply(rq, rq_n, frame);
#endif
		if (mic_tx && n == BT01_RX_LEN && frame[0] == 0x5Au) {
			frame[3] |= 0x01u;	// a status reply mid-transmission says transmitting too (bt01_rx_tx)
			(void)bt01_sum(frame, (uint16_t)(n - 1u));
		}
		static position_fix_t fx;	// off the input task's stack (stack_check: no room)
		if (rq[0] == 0x04u && ((n == 12u && rq[1] == 0x51u) || (n == BT01_GPS_LEN && rq[1] == 0x52u))) {
			bt01_fix = position_fix(&fx, now) != POSITION_SRC_NONE;
			if (bt01_fix && rq[1] == 0x51u && fx.date != 0u && fx.utc_hms != 0xFFFFFFFFu) {
				bt01_clock_fill(frame, fx.date, fx.utc_hms, position_tz_min());	// the GPS time; the fixed one
			} else if (bt01_fix && rq[1] == 0x52u) {
				bt01_gps_reply(frame, &fx);	// the GPS page; blank without a fix
			}
		}
		if (n > 3u && rq[0] == 0x04u) {
			uint8_t g = bt01_now();
			bt01_item_fill(frame, n);
			if (rq[1] == 0x05u) {
				p->z05 = bt01_z05();
			} else if (rq[1] == 0x2Cu || rq[1] == 0x2Du) {
				p->shown = true;
				p->gen = g;
			}
		}
		if (n != 0) {
			out(frame, n);
			p->replies++;
		}
	}
#if CONFIG_BT01_RF
	if (p->on) {
		uint16_t rn = d578uv_bt_rf_due(p->rf, &p->rf_sent, frame);
		if (rn != 0u)
			out(frame, rn);
	}
#endif
	// The power changed since the mic's channel record: the status flip makes it ask for its channel again and redraw
	// (bt01_link.h, bt01_status_flip). The mic's re-request records the new level, so this goes once
	if (p->on && p->shown && p->gen != bt_ch_gen) {
		p->gen = bt_ch_gen;
		bool keyed = p->key_ms != 0u && now - p->key_ms < BT01_KEY_MS;
		p->again_ms = (now + (keyed ? BT01_SETTLE_MS : 0u)) | 1u;
	}
	if (p->on && p->shown && !mic_tx && !p->tx) {
		// Only once the mic is quiet: an unsolicited 04 or the flip landing inside one of its request chains
		// freezes it (docs/spec/bt01-mic.md 7)
		if (p->again_ms != 0u && (int32_t)(now - p->again_ms) >= 0 &&
		    (p->rq_ms == 0u || now - p->rq_ms >= BT01_QUIET_MS)) {
			// The mic stores an item whenever one comes but redraws only after the flip, which asks its main
			// band's channel alone: the zones, record 05 (its "ZONE n" number) and both channels first
			p->again_ms = 0;
			(void)bt01_now();
			p->z05 = bt01_z05();
			out(frame, bt01_push(0x29u, frame));
			out(frame, bt01_push(0x2Au, frame));
			out(frame, bt01_push(0x05u, frame));
			out(frame, bt01_push(0x2Cu, frame));
			out(frame, bt01_push(0x2Du, frame));
			// Set and clear back to back: while the set stands the mic takes the radio for scanning, and a key
			// then sends its stop scan command (57 48), after which it can hang until switched off (7)
			out(frame, bt01_status_flip(frame, true));
			out(frame, bt01_status_flip(frame, false));
			p->clear_ms = (now + BT01_RECLEAR_MS) | 1u;
			p->clears = 2u;
		}
	}
	// The clear again: one the mic skipped (its compare is held off for a while after a change) leaves it
	// scanning, and its keys then go its scan way. A clear it holds already does nothing
	// Held while the mic transmits: its status byte 3 would drop the transmitting bit
	if (p->on && !mic_tx && p->clear_ms != 0u && (int32_t)(now - p->clear_ms) >= 0) {
		out(frame, bt01_status_flip(frame, false));
		p->clear_ms = --p->clears != 0u ? (now + BT01_RECLEAR_MS) | 1u : 0u;
	}
	// The radio's state and call around the mic's PTT (bt01_link.h): at each change, and repeated while it lasts
	if (req && p->on && rq_n == 23u && rq[0] == 0x56u && rq[1] == 0x00u && !mic_tx) {
		p->tx = true;		// its PTT up: idle goes out after it every time, even if the hold was cut before
	}
	// Received audio to the mic's speaker while a signal plays: the voice link, its speaker, and 5B 01 (5B 00 after),
	// which turns the mic's speaker amplifier on
	if (p == &p_bt) {
		bool rx = p->on && !mic_tx && d578uv_bt_rx_audio();
		if (rx && !bt_spk_on) {
			bt_audio_up();
			send("AT+SPKEN=1\r\n", 12);
			bt_spk_on = true;
			frame[0] = 0x5Bu;
			frame[1] = 0x01u;
			out(frame, bt01_sum(frame, 2u));
		} else if (!rx && bt_spk_on) {
			send("AT+SPKEN=0\r\n", 12);
			bt_spk_on = false;
			frame[0] = 0x5Bu;
			frame[1] = 0x00u;
			out(frame, bt01_sum(frame, 2u));
			bt_audio_off_ms = (now + 12000u) | 1u;
		}
	}
	if (p == &p_bt && !mic_tx && !bt_spk_on && bt_audio_off_ms != 0u && (int32_t)(now - bt_audio_off_ms) >= 0) {
		send("AT+AUDIO=0\r\n", 12);
		bt_audio_open = false;
		bt_audio_off_ms = 0;
	}
	// The call frames (58, 5E) only for a digital call: on FM a stock radio sends the mic none, only the 5A, and with
	// them the mic sends no voice over Bluetooth, only hiss (bench 2026-12-09: 0 of 5 presses with them, 5 of 5 without)
	bool call = bt_cur[bt_cur[1].main ? 1 : 0].mode != RADIO_MODE_FM;
	bool idle = false;
	if (p->on && mic_tx != p->tx) {
		p->tx = mic_tx;
		p->tx_ms = now;
		if (p == &p_bt) {	// the module's voice link and the mic's microphone, at each press and release
			if (mic_tx) {
				bt_audio_up();
				send("AT+MICEN=1\r\n", 12);
			} else {
				send("AT+MICEN=0\r\n", 12);
				bt_audio_off_ms = (now + 12000u) | 1u;
			}
		}
		if (mic_tx) {
			if (call) {
				out(frame, bt01_call(frame, true));
				out(frame, bt01_state(frame, true));
			}
			out(frame, bt01_rx_tx(frame));
		} else {
			idle = true;
			p->idle_left = 2u;
		}
	} else if (mic_tx && now - p->tx_ms >= BT01_TX_REPEAT_MS) {
		p->tx_ms = now;
		if (call) {
			out(frame, bt01_state(frame, true));
			out(frame, bt01_call(frame, false));
		}
		out(frame, bt01_rx_tx(frame));
	} else if (!mic_tx && p->idle_left != 0u && now - p->tx_ms >= BT01_TX_REPEAT_MS) {
		p->tx_ms = now;		// again: one can be lost on the way
		p->idle_left--;
		idle = true;
	}
	if (idle) {
		// The call ends: the 58 with flags 00 first, then the idle 5E. The mic leaves its call screen on an idle 5E
		// only after a 58 with flags 00; a 58 with flags 01 opens the screen again. Flags 00 also put its TX light
		// out (docs/spec/bt01-mic.md 5)
		uint16_t cn = bt01_call(frame, false);
		frame[1] = 0u;
		(void)bt01_sum(frame, (uint16_t)(cn - 1u));
		out(frame, cn);
		out(frame, bt01_state(frame, false));
		out(frame, bt01_rx_idle(frame));
	}
	if (!p->on) {
		p->tx = false;
	}
}

// The BT01 on both paths, from the key scan once the module's own lines are done: its requests taken and answered,
// its PTT hold watched. Its cable PTT and key taps as key bits
static uint32_t bt01_scan(bool on, uint32_t now)
{
	NVIC_DisableIRQ(MCU_UART4_IRQn);
	bool req = on && bt.req_new;
	static uint8_t rq[sizeof(bt.req)];	// static: the input task's stack has no room (make stack-check)
	uint16_t rq_n = 0;
	if (req) {
		memcpy(rq, bt.req, sizeof(rq));
		rq_n = bt.req_n;
		bt.req_new = false;
	}
	bt01_take(&p_bt, &bt, req, rq, now);
	if (!on) {
		p_bt.on = false;
	}
	NVIC_EnableIRQ(MCU_UART4_IRQn);
	// The same over the cable: its parser runs from the microphone's DMA (input_d578uv.c)
	__disable_irq();
	bool creq = cab.req_new;
	static uint8_t crq[sizeof(cab.req)];
	uint16_t crq_n = 0;
	if (creq) {
		memcpy(crq, cab.req, sizeof(crq));
		crq_n = cab.req_n;
		cab.req_new = false;
	}
	bt01_take(&p_cab, &cab, creq, crq, now);
	bool cab_ptt = p_cab.on && cab.mic_ptt;
	__enable_irq();
	bt01_run(&p_bt, &bt, rq, rq_n, now);
	bt01_run(&p_cab, &cab, crq, crq_n, now);
	uint32_t keys = cab_ptt ? 1u << KEY_PTT : 0u;
	if (bt01_tap != 0u) {
		if (now - bt01_tap_ms < BT01_TAP_MS) {
			keys |= 1u << bt01_tap;
		} else {
			bt01_tap = 0;
		}
	}
	return keys;
}
#else
static uint32_t bt01_scan(bool on, uint32_t now)
{
	(void)on;
	(void)now;
	return 0;
}
#endif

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
		bt.peer = false;
	}
	bool hello = on && bt.mic_hello;
	bt.mic_hello = false;
	if (hello) {
		bt_at_send_header(&bt, head, (uint16_t)(sizeof(BT_MIC_ANSWER) - 1u));
	}
	// The bench's line: only between the session's own exchanges (on, off, or nothing found), so neither reads the
	// other's reply as its own
	bt_at_raw_tick(&raw, now);
	uint8_t raw_n = 0;
	if (tick && d.cmd == NULL && !hello &&
	    (ses.state == BT_AT_S_ON || ses.state == BT_AT_S_OFF || ses.state == BT_AT_S_ABSENT)) {
		raw_n = bt_at_raw_take(&raw, now);
	}
	NVIC_EnableIRQ(MCU_UART4_IRQn);
	if (raw_n != 0) {
		if (d578uv_bt_quiet()) {
			send(raw.line, raw_n);
			bt_at_raw_sent(&raw);
		} else {
			raw.recording = false;	// audio went live: it waits for the next quiet scan
		}
	}
	uint32_t keys = bt01_scan(on, now);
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
	return (bt_at_ptt(&bt) ? 1u << KEY_PTT : 0u) | (bt.monitor ? 1u << KEY_BT_MONITOR : 0u) | keys;
}

// The hand mic's channel knob steps, for the encoder's count (input_d578uv.c). Taken either way, so a step that came in
// after the key scan cleared them doesn't turn the channel while Bluetooth is off or being set up
int8_t d578uv_bt_detents(void)
{
	NVIC_DisableIRQ(MCU_UART4_IRQn);
#if D578UV_BT01
	int8_t d = (int8_t)(bt_at_detents(&bt) + bt01_steps);
	bt01_steps = 0;
#else
	int8_t d = bt_at_detents(&bt);
#endif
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
	st->enabled = bt_at_session_on(&ses);
	// Connected: the module's own word (+CONN:/+DISC:, or a +CONN= event count), not the tunnel's data link, which
	// stays up after the mic was disconnected (Settings > Connections > Bluetooth showed Connected with no mic)
	st->peer = st->enabled && (bt.peer || bt.links != 0);
	NVIC_DisableIRQ(MCU_UART4_IRQn);
	memcpy(st->peer_addr, bt.peer_addr, sizeof(st->peer_addr));
	NVIC_EnableIRQ(MCU_UART4_IRQn);
	st->peer_addr[sizeof(st->peer_addr) - 1u] = '\0';
}

#if D578UV_BT01
void d578uv_bt_channel(const hal_bt_channel_t *ch)
{
	hal_bt_channel_t *b = &bt_ch[ch->band & 1u];
	if (memcmp(ch, b, sizeof *b) != 0) {
		*b = *ch;
		bt_ch_gen++;
	}
}
#endif

// Settings > Connections > Bluetooth (hal_input_t.bt_link), from the UI task, through the bench's raw line (the key
// scan sends it when the session allows). Measured on the AT-D578UVIII Plus: AT+SCAN=1 answers OK,
// lists what it hears and connects the BT01 mic in about 5 s; AT+DISC=<address> answers OK and +DISC:, and the mic
// stays off until the next search (AT+DISC without the address does nothing, a slot number is +ERROR:3)
uint8_t d578uv_bt_link(uint8_t op)
{
	char line[22];
	uint16_t n;
	if (op == HAL_BT_SEARCH) {
		memcpy(line, "AT+SCAN=1", 9u);
		n = 9u;
	} else {
		hal_bt_stats_t st;
		d578uv_bt_stats(&st);
		if (st.peer_addr[0] == '\0') {
			return HAL_BT_RAW_BAD;
		}
		memcpy(line, "AT+DISC=", 8u);
		memcpy(line + 8, st.peer_addr, 12u);
		n = 20u;
	}
	return d578uv_bt_raw_send(line, n);
}

// A raw line from the bench (hal_input_t.bt_raw_send), from the debug link's task: the key scan sends it
uint8_t d578uv_bt_raw_send(const char *line, uint16_t n)
{
	uint8_t r = bt_at_raw_queue(&raw, line, n);
	return r == BT_AT_RAW_OK ? HAL_BT_RAW_OK : r == BT_AT_RAW_BUSY ? HAL_BT_RAW_BUSY : HAL_BT_RAW_BAD;
}

uint16_t d578uv_bt_raw_read(uint8_t *out, uint16_t cap, hal_bt_raw_t *st)
{
	NVIC_DisableIRQ(MCU_UART4_IRQn);
	uint16_t n = bt_at_raw_read(&raw, out, cap, &st->got, &st->waiting, &st->recording);
	NVIC_EnableIRQ(MCU_UART4_IRQn);
	return n;
}

// Bench tests of the module's wiring (hal_input_t.bt_bench, DL_BT_OP_BENCH), from the debug link's task:
//   0 line     the RX pin read with a pull-down and with a pull-up, and its edges over 20 ms: pd=1 something drives it
//              high (a powered UART idles high); pd=0 pu=1 nothing drives it; both 0 something holds it low
//   2 probe    the session starts over (boot wait, probe), as at power-on
//   3 supply   the module's supply bit off (arg 0) or on (1), when no audio path is live
//   4 baud     the UART's rate: arg 0-7 = 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600
//   5 listen   record 2 s of whatever the module sends, without sending (READ returns it)
//   6 wake     the add-on board's start-up as reported for it: supply on (arg bit 0: off 300 ms first), 500 ms, EE 01 06
//              three times 50 ms apart, 200 ms, then AT+BTON every 100 ms up to 10 times until a byte comes back; what
//              came back is recorded from the first EE (READ returns it). Blocks the debug link's task about 2 s
//   7 dump     arg 1: everything the module sends from now on, each READ emptying it; 2: the cable microphone's
//              line instead; 0: stop
static size_t bench_put(char *out, size_t cap, size_t n, const char *s)
{
	while (*s != '\0' && n + 1u < cap) {
		out[n++] = *s++;
	}
	out[n] = '\0';
	return n;
}

static size_t bench_hex(char *out, size_t cap, size_t n, uint32_t v)
{
	char b[11] = "0x";
	for (int i = 0; i < 8; i++) {
		b[2 + i] = "0123456789ABCDEF"[(v >> (28 - 4 * i)) & 0xFu];
	}
	b[10] = '\0';
	return bench_put(out, cap, n, b);
}

size_t d578uv_bt_bench(uint8_t sub, uint8_t arg, char *out, size_t cap)
{
	size_t n = 0;
	if (cap < 64u) {
		return 0;
	}
	switch (sub) {
	case 0: {
		NVIC_DisableIRQ(MCU_UART4_IRQn);
		mcu_pin_in(PIN_BT_RX, MCU_PULL_DOWN);
		hal_delay_us(200);
		bool pd = mcu_pin_read(PIN_BT_RX);
		mcu_pin_in(PIN_BT_RX, MCU_PULL_UP);
		hal_delay_us(200);
		bool pu = mcu_pin_read(PIN_BT_RX);
		uint32_t edges = 0;
		bool last = pu;
		for (uint32_t i = 0; i < 20000u; i++) {	// about 20 ms at 1 us a read
			bool v = mcu_pin_read(PIN_BT_RX);
			edges += v != last;
			last = v;
			hal_delay_us(1);
		}
		mcu_pin_rx(PIN_BT_RX, BT_RX_AF, MCU_PULL_UP);
		NVIC_EnableIRQ(MCU_UART4_IRQn);
		n = bench_put(out, cap, n, pd ? "line.pd=1\n" : "line.pd=0\n");
		n = bench_put(out, cap, n, pu ? "line.pu=1\nline.edges=" : "line.pu=0\nline.edges=");
		n = bench_hex(out, cap, n, edges);
		return bench_put(out, cap, n, "\n");
	}
	case 2:
		NVIC_DisableIRQ(MCU_UART4_IRQn);
		bt_at_init(&bt);
		bt_at_session_init(&ses, want_on, hal_millis());
		NVIC_EnableIRQ(MCU_UART4_IRQn);
		return bench_put(out, cap, n, "probe=restarted\n");
	case 4: {
		// The UART's rate, from a table of the usual ones (the parser and the session keep running at it)
		static const uint32_t rates[] = { 9600u, 19200u, 38400u, 57600u, 115200u, 230400u, 460800u, 921600u };
		if (arg >= sizeof(rates) / sizeof(rates[0])) {
			return 0;
		}
		NVIC_DisableIRQ(MCU_UART4_IRQn);
		mcu_uart_start(MCU_UART4, rates[arg], true);
		NVIC_EnableIRQ(MCU_UART4_IRQn);
		n = bench_put(out, cap, n, "baud=");
		n = bench_hex(out, cap, n, rates[arg]);
		return bench_put(out, cap, n, "\n");
	}
	case 5:
		NVIC_DisableIRQ(MCU_UART4_IRQn);
		bt_at_raw_listen(&raw, hal_millis());
		NVIC_EnableIRQ(MCU_UART4_IRQn);
		return bench_put(out, cap, n, "listen=2s\n");
	case 3: {
		bool done = d578uv_bt_supply(arg != 0);
		if (done) {
			supply = (int8_t)(arg != 0);
		}
		return bench_put(out, cap, n, done ? "supply=set\n" : "supply=busy\n");
	}
	case 7:
		NVIC_DisableIRQ(MCU_UART4_IRQn);
		dump_src = arg <= 2u ? arg : 0u;
		bt_at_raw_stream(&raw, arg != 0);
		NVIC_EnableIRQ(MCU_UART4_IRQn);
		return bench_put(out, cap, n, arg != 0 ? "dump=on\n" : "dump=off\n");
	case 6: {
		static const char hello[3] = { (char)0xEE, 0x01, 0x06 };
		static const char bton[] = "AT+BTON\r\n";
		if ((arg & 0x01u) != 0u) {
			if (!d578uv_bt_supply(false)) {
				return bench_put(out, cap, n, "supply=busy\n");
			}
			supply = 0;
			hal_delay_ms(300);
		}
		if (!d578uv_bt_supply(true)) {
			return bench_put(out, cap, n, "supply=busy\n");
		}
		supply = 1;
		hal_delay_ms(500);
		NVIC_DisableIRQ(MCU_UART4_IRQn);
		bt_at_raw_listen(&raw, hal_millis());
		NVIC_EnableIRQ(MCU_UART4_IRQn);
		for (int i = 0; i < 3; i++) {
			send(hello, sizeof(hello));
			hal_delay_ms(50);
		}
		hal_delay_ms(150);
		int tries = 0;
		while (tries < 10 && raw.got == 0u) {
			send(bton, sizeof(bton) - 1u);
			tries++;
			hal_delay_ms(100);
		}
		n = bench_put(out, cap, n, "wake.bton_sent=");
		n = bench_hex(out, cap, n, (uint32_t)tries);
		n = bench_put(out, cap, n, "\nwake.got=");
		n = bench_hex(out, cap, n, raw.got);
		return bench_put(out, cap, n, "\n");
	}
	default:
		return 0;
	}
}

// The diagnostics line (diag_d578uv.c)
static const char *const state_names[] = { "probe", "cut", "boot", "none", "setup", "on", "off", "wake", "hello" };

void d578uv_bt_diag(d578uv_bt_diag_t *d)
{
	d->state = ses.state < sizeof(state_names) / sizeof(state_names[0]) ? state_names[ses.state] : "?";
	d->module = bt.module_ver;
	d->board = bt.board_ver;
	d->aprs = bt.aprs_frames;
	d->aprs_bad = bt.aprs_bad;
	d->restarts = ses.restarted;
}

#endif
