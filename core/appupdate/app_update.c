// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The update protocol a radio's application serves for its bootloader (app_update.h, docs/spec/app-update.md)
#include <string.h>
#include "app_update.h"

static const char HELLO[] = "PROGRAM";
static const char HELLO_UPDATE[] = "UPDATE";	// the word a board's factory update mode answers: a host tool may send either
static const char END[] = "END";

#define REQ_DATA	0x01u
#define REQ_IDENTITY	0x02u
#define REQ_FINISH	0x18u

void app_update_init(app_update_t *u, const hal_app_update_t *t, void (*reply)(const uint8_t *buf, size_t len))
{
	memset(u, 0, sizeof(*u));
	u->t = t;
	u->reply = reply;
	u->block = APP_UPDATE_NONE;
	u->page = APP_UPDATE_NONE;
	u->done_page = APP_UPDATE_NONE;
}

static void reply1(app_update_t *u, uint8_t b)
{
	u->reply(&b, 1);
}

// The page in the buffer to the chip. Done whatever the result: a page is programmed once
static bool flush(app_update_t *u)
{
	if (u->page == APP_UPDATE_NONE) {
		return true;
	}
	bool ok = u->t->program(u->page, u->t->page_buf);
	u->done_page = u->page;
	u->page = APP_UPDATE_NONE;
	return ok;
}

// One frame's 32 bytes at addr: into the page buffer, the buffer's page programmed when a frame leaves it, a block
// erased when the first frame enters it. NAND programs each page once and the pages of a block in order, so a frame
// may go forward in its page and to a later page, never back
static bool stage(app_update_t *u, uint32_t addr, const uint8_t *data)
{
	const hal_app_update_t *t = u->t;

	if ((addr % APP_UPDATE_DATA) != 0 || addr < t->first || t->end < APP_UPDATE_DATA ||
	    addr > t->end - APP_UPDATE_DATA) {
		return false;
	}
	uint32_t page = addr & ~(t->page_size - 1u);
	uint32_t block = addr & ~(t->block_size - 1u);

	if (page == u->page) {
		if (addr < u->next) {
			return false;
		}
	} else {
		bool same_block = (block == u->block);

		// Refused before the flush, so the page being received stays open for the frames that do follow it. An
		// earlier block is refused too: erasing it again would wipe the pages already staged there
		if (same_block && ((u->page != APP_UPDATE_NONE && page < u->page) ||
				   (u->done_page != APP_UPDATE_NONE && page <= u->done_page))) {
			return false;
		}
		if (!same_block && u->block != APP_UPDATE_NONE && block < u->block) {
			return false;
		}
		if (!flush(u)) {
			return false;
		}
		if (!same_block) {
			if (!t->erase(block)) {	// u->block stays: the next frame in this block erases again
				return false;
			}
			u->block = block;
			u->done_page = APP_UPDATE_NONE;
		}
		memset(t->page_buf, 0xFF, t->page_size);
		u->page = page;
	}
	memcpy(t->page_buf + (addr - page), data, APP_UPDATE_DATA);
	u->next = addr + APP_UPDATE_DATA;
	return true;
}

static void frame(app_update_t *u)
{
	const uint8_t *f = u->req;
	uint16_t sum = 0;

	for (unsigned i = 1; i < 37u; i++) {
		sum = (uint16_t)(sum + f[i]);
	}
	if (sum != (uint16_t)(f[37] | f[38] << 8)) {
		reply1(u, APP_UPDATE_NAK);	// line noise: the host sends the frame again
		return;
	}
	uint32_t addr = (uint32_t)f[1] | (uint32_t)f[2] << 8 | (uint32_t)f[3] << 16 | (uint32_t)f[4] << 24;

	if (addr < APP_UPDATE_IGNORED_END || (u->has_prev && addr == u->prev)) {
		reply1(u, APP_UPDATE_ACK);	// not a firmware frame, or a retransmit of one already staged
		return;
	}
	if (!stage(u, addr, f + 5)) {
		u->refused++;
		u->status = APP_UPDATE_FAILED;
		reply1(u, APP_UPDATE_NAK);
		return;
	}
	u->prev = addr;
	u->has_prev = true;
	u->frames++;
	if (u->status != APP_UPDATE_FAILED) {
		u->status = APP_UPDATE_RECEIVING;
	}
	reply1(u, APP_UPDATE_ACK);
}

static void identity(app_update_t *u)
{
	uint8_t r[APP_UPDATE_IDENTITY];
	size_t n;

	memset(r, 0, sizeof(r));
	r[0] = 'I';
	n = strlen(u->t->model);
	memcpy(r + 1, u->t->model, n < 7u ? n : 7u);
	r[8] = 0;			// the hardware byte
	n = strlen(u->t->version);
	memcpy(r + 9, u->t->version, n < 4u ? n : 4u);
	r[13] = 0x01;
	r[15] = APP_UPDATE_ACK;
	u->reply(r, sizeof(r));
}

static void handle(app_update_t *u)
{
	switch (u->req[0]) {
	case 'P':
	case 'U':
		u->open = true;		// a new write: the page buffer of an unfinished one is dropped
		u->has_prev = false;
		u->block = APP_UPDATE_NONE;
		u->page = APP_UPDATE_NONE;
		u->done_page = APP_UPDATE_NONE;
		u->frames = 0;
		u->refused = 0;
		u->status = APP_UPDATE_WAITING;
		reply1(u, APP_UPDATE_ACK);
		break;
	case 'E':
		u->open = false;
		reply1(u, APP_UPDATE_ACK);
		break;
	case REQ_IDENTITY:
		identity(u);
		break;
	case REQ_FINISH: {
		bool ok = flush(u) && u->refused == 0 && u->frames > 0;

		u->open = false;
		u->status = ok ? APP_UPDATE_DONE : APP_UPDATE_FAILED;
		reply1(u, ok ? APP_UPDATE_ACK : APP_UPDATE_NAK);
		break;
	}
	case REQ_DATA:
		frame(u);
		break;
	default:
		break;
	}
}

// The length of the request byte b starts, 0 if b starts none here
static uint8_t request_len(const app_update_t *u, uint8_t b)
{
	if (b == 'P') {
		return (uint8_t)(sizeof(HELLO) - 1u);
	}
	if (b == 'U') {
		return (uint8_t)(sizeof(HELLO_UPDATE) - 1u);
	}
	if (!u->open) {
		return 0;		// before the hello only the hello counts
	}
	switch (b) {
	case 'E':
		return (uint8_t)(sizeof(END) - 1u);
	case REQ_IDENTITY:
	case REQ_FINISH:
		return 1;
	case REQ_DATA:
		return APP_UPDATE_FRAME;
	default:
		return 0;
	}
}

static void byte(app_update_t *u, uint8_t b)
{
	if (u->got == 0) {
		u->want = request_len(u, b);
		if (u->want == 0) {
			return;		// dropped, as noise
		}
	} else if (u->req[0] == 'P' || u->req[0] == 'U' || u->req[0] == 'E') {
		const char *word = u->req[0] == 'P' ? HELLO : u->req[0] == 'U' ? HELLO_UPDATE : END;

		if (b != (uint8_t)word[u->got]) {
			u->got = 0;	// not the word: this byte may start another request
			byte(u, b);
			return;
		}
	}
	u->req[u->got++] = b;
	if (u->got == u->want) {
		u->got = 0;
		handle(u);
	}
}

void app_update_feed(app_update_t *u, const uint8_t *buf, size_t len, uint32_t now_ms)
{
	for (size_t i = 0; i < len; i++) {
		if (u->got != 0 && (now_ms - u->last_ms) > APP_UPDATE_BYTE_MS) {
			u->got = 0;	// the rest of that request never came
		}
		u->last_ms = now_ms;
		byte(u, buf[i]);
	}
}
