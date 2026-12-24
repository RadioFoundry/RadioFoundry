// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BL2's loader (loader.h)
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "debuglink/dl_frame.h"
#include "stubentry/stub_link.h"
#include "stubentry/stub_load.h"
#include "fota/fota_format.h"
#include "loader.h"

// The platform stub's USB device: every stub's driver has this interface (stub/gd32f30x/gd32stub_usb.h and the others)
bool usb_start(bool adopt, const char *serial);
void usb_poll(void);
uint32_t usb_read(uint8_t *buf, uint32_t max);
bool usb_write(const uint8_t *buf, uint32_t n);
void usb_flush(uint32_t ms);
bool usb_configured(void);
uint32_t stub_ms(void);

#define REPLY_MAX	96u	// VERSION's few keys are the longest reply

static stub_load_t load;
static dl_parser_t parser;
static uint8_t reply[DL_HDR + REPLY_MAX + 2u];
static stub_link_t ident;
static bool go;
static uint32_t go_entry;

// stub_load.c's CRC-32: the zlib CRC the FOTA records use, which every BL2 carries
uint32_t storage_crc32(uint32_t crc, const void *buf, uint32_t len)
{
	return fota_crc32(crc, buf, len);
}

static size_t stub_cmd(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	return stub_load_request(&load, req, len, out, cap, &go, &go_entry);
}

static size_t handle(uint8_t cmd, const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	return stub_link_handle(&ident, cmd, req, len, out, cap);
}

static void write_out(const uint8_t *buf, size_t len)
{
	(void)usb_write(buf, (uint32_t)len);
}

void loader_run(const loader_port_t *p, uint8_t *buf, uint32_t size, uint32_t idle_ms)
{
	ident.board = p->board;
	ident.stub = stub_cmd;
	stub_load_init(&load, buf, size, p->run_addr);
	load.image_ok = p->image_ok;
	dl_parser_init(&parser);
	parser.reply_cap = REPLY_MAX;
	(void)usb_start(false, p->serial);
	if (p->attach != NULL) {
		p->attach();
	}
	uint32_t t0 = stub_ms();
	bool off_due = true;
	for (;;) {
		uint8_t in[64];
		usb_poll();
		if (p->poll != NULL) {
			p->poll();
		}
		uint32_t n = usb_read(in, sizeof in);
		if (n != 0 && p->asked) {
			t0 = stub_ms();
		}
		for (uint32_t i = 0; i < n;) {
			size_t took = dl_parser_feed(&parser, in + i, n - i, stub_ms(), handle, write_out, reply);
			i += took != 0 ? took : 1u;	// a byte outside a frame is nobody's here
		}
		if (go) {
			go = false;
			usb_flush(200);		// ENTER's reply leaves before the jump
			p->enter(buf, load.total_len, go_entry);
		}
		// Off a computer, or asked and left idle: try to turn off (asked: restart), once. Where a switch held on keeps
		// the radio up, the port still answers
		if (off_due && (p->asked || !usb_configured()) && stub_ms() - t0 >= idle_ms) {
			off_due = false;
			if (p->off != NULL) {
				p->off();
			}
		}
	}
}
