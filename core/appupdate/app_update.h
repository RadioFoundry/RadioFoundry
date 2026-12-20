// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The update protocol a radio's application serves for its bootloader (docs/spec/app-update.md): the hello, the
// identity, 40-byte data frames staged at their own address, the end of the write. Portable (no RTOS calls): the
// board's staging ops do the writes, replies go out through a callback. Host tested in tests/host/appUpdateTest.c
#ifndef APP_UPDATE_H
#define APP_UPDATE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "hal_app_update.h"

#define APP_UPDATE_ACK		0x06u
#define APP_UPDATE_NAK		0x15u
#define APP_UPDATE_FRAME	40u	// 01, address (4 B LE), 32 data bytes, the sum (2 B LE), 06
#define APP_UPDATE_DATA		32u
#define APP_UPDATE_IDENTITY	16u	// 'I', model (7 B), hardware byte, version (4 B), 01, 00, 06
#define APP_UPDATE_BYTE_MS	200u	// a request whose next byte is this late is dropped
#define APP_UPDATE_IGNORED_END	0x40000u	// frames below this address are confirmed and ignored

// What the session has done, for the screen
typedef enum {
	APP_UPDATE_WAITING,		// no hello yet, or the last write ended
	APP_UPDATE_RECEIVING,		// frames are arriving
	APP_UPDATE_DONE,		// the last write ended with every frame staged
	APP_UPDATE_FAILED,		// a frame or the end of the write was refused
} app_update_status_t;

typedef struct {
	const hal_app_update_t *t;
	void (*reply)(const uint8_t *buf, size_t len);
	uint8_t req[APP_UPDATE_FRAME];
	uint8_t got;			// bytes of req received
	uint8_t want;			// bytes the request has (0: no request yet)
	uint32_t last_ms;
	bool open;			// after the hello
	bool has_prev;
	uint32_t prev;			// the last frame staged: a retransmit of it is confirmed and ignored
	uint32_t block;			// the block erased last, the lowest a frame may enter (APP_UPDATE_NONE: none since the hello)
	uint32_t page;			// the page in page_buf (APP_UPDATE_NONE: none)
	uint32_t next;			// the next free byte of that page
	uint32_t done_page;		// the last page programmed in block (APP_UPDATE_NONE: none)
	app_update_status_t status;
	uint32_t frames;		// frames staged since the hello
	uint32_t refused;		// frames refused since the hello
} app_update_t;

#define APP_UPDATE_NONE		0xFFFFFFFFu

void app_update_init(app_update_t *u, const hal_app_update_t *t, void (*reply)(const uint8_t *buf, size_t len));
// Bytes from the host; replies go out through reply before this returns
void app_update_feed(app_update_t *u, const uint8_t *buf, size_t len, uint32_t now_ms);

#endif
