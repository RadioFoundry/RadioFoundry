// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// One SCT baseband's host link as its owning task drives it (docs/spec/modem-sct.md 8): the chip's packets to the
// board's own hook first, then to the DMR engine (sct_dmr.h), and the engine's packets to the chip. Any board with the
// chip uses it, whatever the bus.
//
// The board's task calls sct_link_poll every pass under the lock the engine sends under (sct_dmr_port_t.lock); the
// engine's port sends through sct_link_send.
//
// No RTOS calls and no waits: the host tests drive it with any clock.
#ifndef SCT_LINK_H
#define SCT_LINK_H

#include <stdint.h>
#include <stdbool.h>
#include "sct_host.h"
#include "sct_pkt.h"

typedef struct {
	const sct_host_t *host;
	sct_rx_t *rx;
	uint32_t (*now_us)(void);
	// Optional: every packet first; true when the board took it
	bool (*packet)(const uint8_t *pkt, uint16_t len, void *ctx);
	void *ctx;
} sct_link_t;

// One pass: the chip's packets
void sct_link_poll(sct_link_t *l);
// The engine's packet to the chip (sct_dmr_port_t.send)
bool sct_link_send(sct_link_t *l, const uint8_t *buf, uint16_t len);
#endif
