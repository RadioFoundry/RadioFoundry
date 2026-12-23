// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Bluetooth module tunnel (CONFIG_BT_TUNNEL, docs/spec/debuglink.md 3.32): the host port's bytes go to the
// Bluetooth module's UART and the module's come back, so a tool on the computer can talk to the module as if it were
// wired to it, for bring-up or its firmware update. The debug link's BT command starts it over the cable, and the host
// link task (hostlink.c) runs it. The board gives the UART (board.bt_uart, hal_bt.h).
//
// The host's bytes pass as they are, except BT_TUNNEL_ESC, which starts an escape:
//   ESC ESC        one ESC byte for the module
//   ESC 'B' u32    the module's UART rate, little endian (the host's side stays as it is). A rate outside
//                  BT_TUNNEL_BAUD_MIN..MAX is ignored
//   ESC 'P' u8     the module's supply: 0 off, else on
//   ESC 'Q'        end: the host's next bytes are the protocols' again
// ESC and any other byte are dropped. The module's bytes are never changed. BT_TUNNEL_IDLE_MS without a byte from the
// host ends the tunnel too, so a host that went away doesn't keep the port. One caller, the host link task; no RTOS
// calls, so the host tests run it
#ifndef RFOUNDRY_BT_TUNNEL_H
#define RFOUNDRY_BT_TUNNEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "hal_bt.h"

#define BT_TUNNEL_ESC		0x10u
#define BT_TUNNEL_IDLE_MS	30000u
#define BT_TUNNEL_BAUD_MIN	9600u
#define BT_TUNNEL_BAUD_MAX	460800u

// Take the module's UART. False when a tunnel runs already or the board can't give the UART now
bool bt_tunnel_start(const hal_bt_uart_t *uart, uint32_t now_ms);
bool bt_tunnel_active(void);
// Bytes from the host. Returns how many the tunnel took: fewer than len when it ended among them
size_t bt_tunnel_in(const uint8_t *buf, size_t len, uint32_t now_ms);
// Up to max bytes from the module for the host, 0 when there are none. Ends a tunnel whose host went away
size_t bt_tunnel_out(uint8_t *buf, size_t max, uint32_t now_ms);

#endif
