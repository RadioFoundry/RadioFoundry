// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Bluetooth module tunnel (see bt_tunnel.h)
#include "config.h"
#include "hostlink/bt_tunnel.h"

#if CONFIG_BT_TUNNEL
static struct {
	const hal_bt_uart_t *uart;	// NULL: no tunnel
	uint32_t last_ms;		// the host's last byte
	uint32_t arg;			// an escape's argument so far
	uint8_t esc;			// 0 none, BT_TUNNEL_ESC the escape began, else its letter
	uint8_t got;			// argument bytes taken
} tun;

bool bt_tunnel_active(void)
{
	return tun.uart != NULL;
}

bool bt_tunnel_start(const hal_bt_uart_t *uart, uint32_t now_ms)
{
	if (tun.uart != NULL || uart == NULL || !uart->open()) {
		return false;
	}
	tun.uart = uart;
	tun.last_ms = now_ms;
	tun.esc = 0;
	return true;
}

static void end(void)
{
	const hal_bt_uart_t *u = tun.uart;

	tun.uart = NULL;
	u->close();
}

// A byte of an escape, after the ESC that began it. False: it ended the tunnel
static bool escape(uint8_t b)
{
	if (tun.esc == BT_TUNNEL_ESC) {
		tun.esc = 0;
		tun.arg = 0;
		tun.got = 0;
		switch (b) {
		case BT_TUNNEL_ESC:
			(void)tun.uart->write(&b, 1);
			break;
		case 'B':
		case 'P':
			tun.esc = b;
			break;
		case 'Q':
			end();
			return false;
		default:
			break;
		}
		return true;
	}
	tun.arg |= (uint32_t)b << (8u * tun.got++);
	if (tun.esc == 'P') {
		tun.uart->supply(b != 0);
		tun.esc = 0;
	} else if (tun.got == 4u) {
		if (tun.arg >= BT_TUNNEL_BAUD_MIN && tun.arg <= BT_TUNNEL_BAUD_MAX) {
			tun.uart->baud(tun.arg);
		}
		tun.esc = 0;
	}
	return true;
}

size_t bt_tunnel_in(const uint8_t *buf, size_t len, uint32_t now_ms)
{
	size_t i = 0;

	if (tun.uart == NULL) {
		return 0;
	}
	tun.last_ms = now_ms;
	while (i < len) {
		if (tun.esc != 0) {
			if (!escape(buf[i++])) {
				return i;
			}
			continue;
		}
		size_t run = i;

		while (run < len && buf[run] != BT_TUNNEL_ESC) {
			run++;
		}
		if (run > i) {
			(void)tun.uart->write(&buf[i], run - i);
			i = run;
		} else {
			tun.esc = BT_TUNNEL_ESC;
			i++;
		}
	}
	return len;
}

size_t bt_tunnel_out(uint8_t *buf, size_t max, uint32_t now_ms)
{
	if (tun.uart == NULL) {
		return 0;
	}
	if (now_ms - tun.last_ms >= BT_TUNNEL_IDLE_MS) {
		end();
		return 0;
	}
	return tun.uart->read(buf, max);
}
#endif
