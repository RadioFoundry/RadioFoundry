// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV Bluetooth: the module on UART4 (PC10 TX, PC11 RX), 115200 8N1, run by drivers/bluetooth (bt_at_dev.h)
// from the key scan. This file is its transport only. The module's supply is the shift register's bit 0x02
// (d578uv_bt_supply), on from power-on. Not every model has the module and no pin tells: what answers the probe is the
// module, directly (PRO) or behind the APRS add-on board (PLUS), which relays both ways and switches the module on
// itself (AT+BTON). The module loads the microphone line: the session acts, and the supply changes, only while no
// audio path is live (d578uv_bt_quiet). The hands-free path (CONFIG_BT_AUDIO): received audio goes to the module by
// chip 1's GPIO7 (d578uv_bt_route, radio_d578uv.c); the module's microphone is on the microphone line
#include "config.h"
#include "d578uv.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"

#if CONFIG_BT
#include "bluetooth/bt_at_dev.h"
#include "bluetooth/bt_at_ctl.h"

#define BT_BAUD			115200u
#define BT_IRQ_PRIORITY		6

// The module's link notices ("+CONN") so far: the standby wakes on a new one (power_d578uv.c). Not any byte: the
// module also says when a link ends ("+DISC", up to its supervision timeout after the mic went off), and noise on the
// line is a byte too; both turned the radio back on by itself
volatile uint32_t d578uv_bt_conn;
static uint8_t conn_at;		// how much of "+CONN" the last bytes matched

void MCU_UART4_HANDLER(void)
{
	static const char conn[] = "+CONN";
	int32_t c = mcu_uart_take(MCU_UART4);
	if (c >= 0 && (char)c == conn[conn_at]) {
		if (++conn_at == sizeof conn - 1u) {
			d578uv_bt_conn++;
			conn_at = 0;
		}
	} else {
		conn_at = c == '+' ? 1u : 0u;
	}
	if (c == MCU_UART_ERROR) {
		bt_at_dev_error();
	} else if (c != MCU_UART_NONE) {
		bt_at_dev_byte((uint8_t)c);
	}
}

static bool send(const bt_at_part_t *parts, uint8_t count)
{
	for (uint8_t k = 0; k < count; k++) {
		const uint8_t *p = parts[k].p;
		for (uint16_t i = 0; i < parts[k].n; i++) {
			mcu_uart_put(MCU_UART4, p[i]);
		}
	}
	return true;
}

static void lock(void)
{
	NVIC_DisableIRQ(MCU_UART4_IRQn);
}

static void unlock(void)
{
	NVIC_EnableIRQ(MCU_UART4_IRQn);
}

// The module's hands-free levels
static const uint8_t mic_gains[HAL_BT_GAIN_LEVELS] = { 210, 220, 230, 240, 255 };
static const uint8_t spk_gains[HAL_BT_GAIN_LEVELS] = { 210, 220, 235, 240, 255 };

static const bt_at_port_t port = {
	.send = send,
	.supply = d578uv_bt_supply,
	.quiet = d578uv_bt_quiet,
	.radio_audio = d578uv_bt_radio_audio,
#if CONFIG_BT_AUDIO
	.route = d578uv_bt_route,
#endif
	.lock = lock,
	.unlock = unlock,
	.mic_gains = mic_gains,
	.spk_gains = spk_gains,
};

void d578uv_bt_init(void)
{
	mcu_pin_rx(PIN_BT_RX, BT_RX_AF, MCU_PULL_UP);
	mcu_pin_af(PIN_BT_TX, BT_TX_AF, false);
	mcu_uart_start(MCU_UART4, BT_BAUD, true);
	bt_at_dev_init(&port);
	NVIC_SetPriority(MCU_UART4_IRQn, BT_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_UART4_IRQn);
}

// From the key scan: PTT and Monitor while Bluetooth is on
uint32_t d578uv_bt_scan(void)
{
	uint8_t k = bt_at_dev_poll(hal_millis());
	uint32_t bits = ((k & BT_AT_KEY_PTT) != 0u ? 1u << KEY_PTT : 0u) |
			((k & BT_AT_KEY_MONITOR) != 0u ? 1u << KEY_BT_MONITOR : 0u);
#if CONFIG_BT01
	int8_t bit = d578uv_mic_key_bit(bt_at_dev_mic_key());	// a BT01's keys are the keypad microphone's
	if (bit >= 0) {
		bits |= 1u << bit;
	}
#endif
	return bits;
}
#endif
