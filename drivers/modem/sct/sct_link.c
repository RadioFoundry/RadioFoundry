// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <stddef.h>
#include "sct_link.h"
#include "sct_dmr.h"

__attribute__((hot)) static void on_packet(const uint8_t *pkt, uint16_t len, void *ctx)
{
	sct_link_t *l = ctx;

	if (l->packet != NULL && l->packet(pkt, len, l->ctx)) {
		return;
	}
	sct_dmr_packet(pkt, len, l->host->now_ms());
}

__attribute__((hot)) void sct_link_poll(sct_link_t *l)
{
	sct_host_poll(l->host, l->rx, on_packet, l);
}

__attribute__((hot)) bool sct_link_send(sct_link_t *l, const uint8_t *buf, uint16_t len)
{
	return sct_host_send(l->host, buf, len);
}
