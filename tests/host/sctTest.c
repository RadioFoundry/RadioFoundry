// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SCT baseband driver (drivers/modem/sct): packet building and parsing against the datasheet's and the vendor
// scripts' byte sequences, both chips' boot and the voice set-up after it, and the layer 2 DMR engine against a fake
// chip (frames paced by the chip's answers, voice bursts taken in their slots, the end of a transmission, timeouts,
// received bursts), and the report log the debug link turns on
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "config.h"
#include "modem/sct/sct_pkt.h"
#include "modem/sct/sct_host.h"
#include "modem/sct/sct_dmr.h"
#include "modem/sct/sct_ident.h"
#include "dmr/call/dmr_lc.h"
#include "modem/sct/sct_spi.h"
#include "modem/sct/sct_tap.h"
#include "modem/sct/sct_ring.h"
#include "modem/sct/sct_air.h"
#include "modem/sct/sct_link.h"
#include "modem/sct/sct3258_boot.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#if CONFIG_DEBUGLINK
// The debug link's log: the lines the report log writes, the last few kept
static char log_line[4][96];
static unsigned log_lines;

void dlog(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(log_line[log_lines % 4], sizeof(log_line[0]), fmt, ap);
	va_end(ap);
	log_lines++;
}
#endif

// --- Packets ---

static void test_build(void)
{
	sct_pkt_t p;

	// The vendor script's software version query: 84 A9 61 00 01 23 32 + pad
	sct_pkt_begin(&p, 0x23);
	sct_pkt_add(&p, SCT_F_Q_SW_VER, NULL, 0);
	static const uint8_t q[] = { 0x84, 0xA9, 0x61, 0x00, 0x01, 0x23, 0x32, 0x00 };
	CHECK(sct_pkt_end(&p, false) == sizeof(q));
	CHECK(memcmp(p.buf, q, sizeof(q)) == 0);

	// WORK_MODE TX (`18 02 00 00`)
	static const uint8_t wm[3] = { 2, 0, 0 };
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add(&p, SCT_F_WORK_MODE, wm, 3);
	static const uint8_t w[] = { 0x84, 0xA9, 0x61, 0x00, 0x04, 0x00, 0x18, 0x02, 0x00, 0x00 };
	CHECK(sct_pkt_end(&p, false) == sizeof(w));
	CHECK(memcmp(p.buf, w, sizeof(w)) == 0);

	// A wrong length makes the packet bad
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add(&p, SCT_F_DMR_CC, wm, 2);
	CHECK(sct_pkt_end(&p, false) == 0);

	// A data frame: the vendor script's unconfirmed data header `43 06 0A ...`
	static const uint8_t hdr[10] = { 0x82, 0x44, 0, 0, 1, 0, 0, 1, 0x84, 0 };
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add_frame(&p, 0x06, hdr, 10);
	CHECK(sct_pkt_end(&p, false) == 6 + 13 + 1);
	CHECK(p.buf[4] == 13 && p.buf[6] == 0x43 && p.buf[7] == 0x06 && p.buf[8] == 10 && p.buf[19] == 0);

	// Parity: XOR of LEN through the marker; a changed byte fails the check
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add1(&p, SCT_F_DMR_CC, 7);
	uint16_t n = sct_pkt_end(&p, true);
	CHECK(n == 10 && p.buf[4] == 4 && p.buf[8] == SCT_PARITY_MARK);
	uint8_t x = 0;
	for (int i = 3; i <= 8; i++)
		x ^= p.buf[i];
	CHECK(p.buf[9] == x);
	sct_fields_t it;
	CHECK(sct_fields_begin(&it, p.buf, n, true));
	CHECK(it.left == 2);
	p.buf[7] ^= 1;
	CHECK(!sct_fields_begin(&it, p.buf, n, true));

	uint8_t bcd[4];
	sct_id_bcd(1234567, bcd);
	CHECK(bcd[0] == 0x01 && bcd[1] == 0x23 && bcd[2] == 0x45 && bcd[3] == 0x67);
	sct_id_bcd(16777215, bcd);
	CHECK(bcd[0] == 0x16 && bcd[3] == 0x15);
}

static uint16_t feed_all(sct_rx_t *rx, const uint8_t *b, uint16_t n, uint8_t *out)
{
	uint16_t got = 0;

	for (uint16_t i = 0; i < n; i++) {
		uint16_t len;

		if (sct_rx_feed(rx, b[i], &len)) {
			memcpy(out, rx->buf, len);
			got = len;
		}
	}
	return got;
}

static void test_parse(void)
{
	sct_rx_t rx;
	uint8_t pkt[SCT_RX_MAX];
	sct_fields_t it;
	uint8_t id, n;
	const uint8_t *d;
	bool ack;

	memset(&rx, 0, sizeof(rx));
	// Noise, a stray sync byte, then the chip's version answer
	static const uint8_t ver[] = { 0x00, 0x13, 0x84, 0x84, 0xA9, 0x61, 0x00, 0x0C, 0x23, 0x32, 0x0A,
				       'V', '2', '.', '0', '1', '.', '0', '1', 'P', 'F' };
	uint16_t len = feed_all(&rx, ver, sizeof(ver), pkt);
	CHECK(len == 18);
	CHECK(rx.skipped == 3);
	CHECK(sct_fields_begin(&it, pkt, len, false));
	CHECK(sct_fields_next(&it, &id, &d, &n, &ack));
	CHECK(id == SCT_F_Q_SW_VER && n == 10 && !ack && memcmp(d, "V2.01.01PF", 10) == 0);
	CHECK(!sct_fields_next(&it, &id, &d, &n, &ack));

	// The boot answer
	static const uint8_t boot[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x20, 0x17, 0x01 };
	CHECK(sct_ack_code(boot, sizeof(boot)) == SCT_ACK_RESET_READY);

	// Answers to writes (no read bit): ID and status each
	static const uint8_t ans[] = { 0x84, 0xA9, 0x61, 0x00, 0x04, 0x05, 0x77, 0x00, 0x18, 0x04 };
	CHECK(sct_fields_begin(&it, ans, sizeof(ans), false));
	CHECK(sct_fields_next(&it, &id, &d, &n, &ack) && id == 0x77 && ack && d[0] == 0);
	CHECK(sct_fields_next(&it, &id, &d, &n, &ack) && id == 0x18 && ack && d[0] == SCT_ACK_UNKNOWN);
	CHECK(!sct_fields_next(&it, &id, &d, &n, &ack));

	// A report: CC, then a voice LC header frame (`30 77 0D 43 01 09 ...`)
	static const uint8_t rep[] = { 0x84, 0xA9, 0x61, 0x00, 0x0E, 0x30, 0x77, 0x0D, 0x43, 0x01, 0x09,
				       0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C, 0x00 };
	len = feed_all(&rx, rep, sizeof(rep), pkt);
	CHECK(len == 20);
	CHECK(sct_fields_begin(&it, pkt, len, false));
	CHECK(sct_fields_next(&it, &id, &d, &n, &ack) && id == 0x77 && !ack && n == 1 && d[0] == 0x0D);
	CHECK(sct_fields_next(&it, &id, &d, &n, &ack) && id == 0x43 && n == 11 && d[0] == 0x01 && d[1] == 9);
	CHECK(it.left == 0);

	// A frame taken, answered by its ID alone (LEN 1, no status byte)
	static const uint8_t took[] = { 0x84, 0xA9, 0x61, 0x00, 0x01, 0x20, 0x43 };
	CHECK(sct_fields_begin(&it, took, sizeof(took), false));
	CHECK(sct_fields_next(&it, &id, &d, &n, &ack) && id == 0x43 && ack && n == 1 && d[0] == SCT_ACK_OK);
	CHECK(it.left == 0);

	// An unknown ID ends the walk
	static const uint8_t unk[] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x30, 0x03, 0x01, 0x02 };
	CHECK(sct_fields_begin(&it, unk, sizeof(unk), false));
	CHECK(!sct_fields_next(&it, &id, &d, &n, &ack));

	// A length past the buffer is dropped, and the next packet still comes through
	static const uint8_t big[] = { 0x84, 0xA9, 0x61, 0x7F, 0xFF, 0x20 };
	len = feed_all(&rx, big, sizeof(big), pkt);
	CHECK(len == 0 && rx.overruns == 1);
	CHECK(feed_all(&rx, boot, sizeof(boot), pkt) == sizeof(boot));
}

// A word lost from a body never costs the next packet. A block of samples is repaired, any other packet comes through
// as it is. A whole packet that ends like a sync's start changes nothing
static void test_lost_word(void)
{
	static const uint8_t next[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x20, 0x00, 0x02 };

	for (uint8_t body = 1; body <= 8; body++) {
		uint8_t full = (uint8_t)(SCT_HDR_BYTES + body + (body & 1u));

		for (uint8_t lost = SCT_HDR_BYTES; lost <= full; lost += 2) {	// the last: none lost
			sct_rx_t rx;
			uint8_t b[32] = { 0x84, 0xA9, 0x61, 0x00, body, 0x20 }, got = 0, last[8] = { 0 };

			memset(&rx, 0, sizeof(rx));
			memset(&b[SCT_HDR_BYTES], 0x11, body);
			memcpy(&b[full], next, sizeof(next));
			for (uint8_t i = 0; i < full + sizeof(next); i++) {
				uint16_t len;

				if (lost < full && (i & ~1u) == lost)
					continue;
				if (sct_rx_feed(&rx, b[i], &len)) {
					got++;
					if (len == sizeof(next))
						memcpy(last, rx.buf, sizeof(next));
				}
			}
			CHECK(got == 2 && rx.lost == (lost < full ? body & 1u : 0u) && memcmp(last, next, sizeof(next)) == 0);
		}
	}

	// A block of samples: the last one repeats, and no other is off by more than its low byte
	for (uint16_t lost = SCT_HDR_BYTES; lost <= 330; lost += 2) {
		sct_rx_t rx;
		uint8_t b[330 + sizeof(next)] = { 0x84, 0xA9, 0x61, 0x01, 0x43, 0x20, 0x00, 0x00, 0xA0 };
		uint16_t len, got = lost < 10 ? 1 : 0;	// without its ID or count the block is dropped

		memset(&rx, 0, sizeof(rx));
		for (uint16_t i = 0; i < 160; i++) {
			int16_t v = i == 159 && lost == 330 ? (int16_t)0x8400 : (int16_t)(40 * (i % 50) - 1000);

			b[9 + 2 * i] = (uint8_t)v;
			b[10 + 2 * i] = (uint8_t)((uint16_t)v >> 8);
		}
		memcpy(&b[330], next, sizeof(next));
		for (uint16_t i = 0; i < sizeof(b); i++) {
			if ((lost < 330 && (i & ~1u) == lost) || !sct_rx_feed(&rx, b[i], &len))
				continue;
			if (got++ != 0) {
				CHECK(len == sizeof(next) && memcmp(rx.buf, next, sizeof(next)) == 0);
				continue;
			}
			CHECK(len == 329);
			int worst = 0;
			for (uint16_t k = 0; k < 160; k++) {
				int v = (int16_t)(rx.buf[9 + 2 * k] | (rx.buf[10 + 2 * k] << 8));
				int at = lost == 330 || 10 + 2 * k < lost ? k : k + 1;	// the sample it was
				int w = at > 159 ? 159 : at;
				int d = v - (int16_t)(b[9 + 2 * w] | (b[10 + 2 * w] << 8));

				worst = d > worst ? d : -d > worst ? -d : worst;
			}
			CHECK(lost == 330 ? worst == 0 : worst < 256);
		}
		CHECK(got == 2 && rx.skipped == 0 && rx.lost == (lost < 330 ? 1u : 0u));
	}

	// A whole odd packet that ends in 84
	static const uint8_t odd[] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x20, 0x11, 0x11, 0x84, 0x00 };
	sct_rx_t ro;
	uint8_t po[SCT_RX_MAX];

	memset(&ro, 0, sizeof(ro));
	CHECK(feed_all(&ro, odd, sizeof(odd), po) == 9 && memcmp(po, odd, 9) == 0 && ro.lost == 0);
	CHECK(feed_all(&ro, next, sizeof(next), po) == sizeof(next) && ro.skipped == 0);

	static const uint8_t ends[][10] = { { 0x84, 0xA9, 0x61, 0x00, 0x04, 0x20, 0x11, 0x11, 0x11, 0x84 },
					    { 0x84, 0xA9, 0x61, 0x00, 0x04, 0x20, 0x11, 0x11, 0x84, 0xA9 } };
	for (uint8_t k = 0; k < 2; k++) {
		sct_rx_t rx;
		uint8_t pkt[SCT_RX_MAX];

		memset(&rx, 0, sizeof(rx));
		CHECK(feed_all(&rx, ends[k], sizeof(ends[k]), pkt) == sizeof(ends[k]));
		CHECK(memcmp(pkt, ends[k], sizeof(ends[k])) == 0);
		CHECK(feed_all(&rx, next, sizeof(next), pkt) == sizeof(next) && memcmp(pkt, next, sizeof(next)) == 0);
	}
}

// The SCT3258 block's host PCM switch: a data memory write (0x3F, address and word MSB first, an ID the length
// table leaves to the caller), as the debug link's raw field access sends it
static void test_pcm_switch(void)
{
	sct_pkt_t p;
	const uint8_t w[] = { 0x3F, SCT3258_PCM_CTL >> 8, SCT3258_PCM_CTL & 0xFF, 0, SCT3258_PCM_MIC | SCT3258_PCM_SPK };
	static const uint8_t want[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x00, 0x3F, 0x7D, 0xF4, 0x00, 0x03, 0x00 };

	CHECK(sct_field_len(0x3F) == SCT_LEN_UNKNOWN);
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add_raw(&p, w, sizeof(w));
	CHECK(sct_pkt_end(&p, false) == sizeof(want) && memcmp(p.buf, want, sizeof(want)) == 0);
}

// --- Boot, on a fake bus ---

static struct {
	uint8_t in[256];	// what the chip has waiting
	uint16_t in_len, in_pos;
	uint32_t now;
	uint16_t writes;
	uint16_t last_write_len;
	uint8_t last_write[8];
	bool greet;		// the boot ROM greets at reset
	int answer_block;	// ACK code after the boot block / start command, -1 none
	bool voice;		// answer the voice set-up's packets (every write but the boot block)
	int refuse_id;		// a field (or 0x40, a codec write) the chip refuses, -1 none
	bool mute_id;		// ... or doesn't answer at all
	bool processing;	// an ACK_MESSAGE "processing" before each answer
	uint8_t log[16][12];	// the voice set-up's packets as sent
	uint16_t nlog;
} bus;

static void chip_says(const uint8_t *b, uint16_t n)
{
	memcpy(&bus.in[bus.in_len], b, n);
	bus.in_len = (uint16_t)(bus.in_len + n);
}

static void chip_ack(uint8_t code)
{
	const uint8_t a[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x20, 0x17, code };

	chip_says(a, sizeof(a));
}

static bool b_write(const uint8_t *buf, uint16_t len, void *ctx)
{
	bus.writes++;
	bus.last_write_len = len;
	memcpy(bus.last_write, buf, len < 8 ? len : 8);
	if (bus.voice && len != SCT_BOOT_BLOCK_BYTES) {
		if (bus.nlog < 16)
			memcpy(bus.log[bus.nlog++], buf, len < sizeof(bus.log[0]) ? len : sizeof(bus.log[0]));
		// A write's answer: TYPE 0 echoes the field and its status, a codec write gets an ACK_MESSAGE
		bool codec = buf[5] == SCT_TYPE_CODEC;
		int id = codec ? SCT_TYPE_CODEC : buf[6];

		if (id == bus.refuse_id && bus.mute_id)
			return true;
		uint8_t st = id == bus.refuse_id ? SCT_ACK_UNKNOWN : SCT_ACK_OK;

		if (bus.processing)
			chip_ack(SCT_ACK_FIELD_ERROR);
		const uint8_t a[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, buf[5], codec ? (uint8_t)SCT_F_ACK : buf[6], st };

		chip_says(a, sizeof(a));
		return true;
	}
	if (bus.answer_block >= 0)
		chip_ack((uint8_t)bus.answer_block);
	return true;
}

static uint16_t b_read(uint8_t *buf, uint16_t max, void *ctx)
{
	uint16_t n = (uint16_t)(bus.in_len - bus.in_pos);

	if (n > max)
		n = max;
	memcpy(buf, &bus.in[bus.in_pos], n);
	bus.in_pos = (uint16_t)(bus.in_pos + n);
	if (bus.in_pos == bus.in_len)
		bus.in_pos = bus.in_len = 0;
	return n;
}

static void b_reset(void *ctx)
{
	bus.in_len = bus.in_pos = 0;
	if (bus.greet)
		chip_ack(SCT_ACK_NOT_LOADED);
}

static void b_delay(uint32_t ms)
{
	bus.now += ms;
}

static uint32_t b_now(void)
{
	return bus.now;
}

// A chip that hasn't started: every read brings bytes that say nothing. The count ends a wait that never sleeps
static uint32_t noise_reads;

static uint16_t noise_read(uint8_t *buf, uint16_t max, void *ctx)
{
	if (++noise_reads > 2000u)
		return 0;
	memset(buf, 0xFF, 8);
	return 8;
}

static void test_boot(void)
{
	static uint8_t block[SCT_BOOT_BLOCK_BYTES];
	sct_rx_t rx;
	sct_host_t h = { .write = b_write, .read = b_read, .reset = b_reset, .delay_ms = b_delay, .now_ms = b_now,
			 .boot = SCT_BOOT_BLOCK, .boot_block = block };

	memset(&rx, 0, sizeof(rx));
	memset(&bus, 0, sizeof(bus));
	bus.answer_block = SCT_ACK_RESET_READY;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_OK);
	CHECK(bus.writes == 1 && bus.last_write_len == SCT_BOOT_BLOCK_BYTES);

	// No application in the chip's flash
	bus.answer_block = SCT_ACK_OK;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_NO_APP);

	// Silent chip: the wait ends at the deadline
	bus.answer_block = -1;
	bus.now = 0;
	CHECK(sct_host_boot(&h, &rx, 500) == SCT_BOOT_SILENT);
	CHECK(bus.now >= 500 && bus.now < 510);

	// Bytes at every read: a pause after each, so other tasks run, and the same deadline
	h.read = noise_read;
	noise_reads = 0;
	bus.now = 0;
	CHECK(sct_host_boot(&h, &rx, 500) == SCT_BOOT_SILENT);
	CHECK(bus.now >= 500 && bus.now < 510 && noise_reads >= 490 && noise_reads <= 510);
	h.read = b_read;

	// Boot ROM chip: greeting, start command, ready
	h.boot = SCT_BOOT_ROM;
	bus.greet = true;
	bus.writes = 0;
	bus.answer_block = SCT_ACK_RESET_READY;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_OK);
	CHECK(bus.writes == 1 && bus.last_write_len == 6 && bus.last_write[0] == 0x74 && bus.last_write[1] == 0xA9);
	CHECK(bus.last_write[2] == 0x01 && bus.last_write[3] == 0x00 && bus.last_write[4] == 0x01 && bus.last_write[5] == 0);

	// The second image: its address / 256 in the start command
	h.app_addr = 0x077000u;
	bus.writes = 0;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_OK);
	CHECK(bus.writes == 1 && bus.last_write[3] == 0x07 && bus.last_write[4] == 0x70 && bus.last_write[5] == 0);
}

static void b_reset_ready(void *ctx)
{
	bus.in_len = bus.in_pos = 0;
	chip_ack(SCT_ACK_RESET_READY);
}

static void test_boot_rom_self(void)
{
	sct_rx_t rx;
	sct_host_t h = { .write = b_write, .read = b_read, .reset = b_reset_ready, .delay_ms = b_delay,
			 .now_ms = b_now, .boot = SCT_BOOT_ROM };

	memset(&rx, 0, sizeof(rx));
	memset(&bus, 0, sizeof(bus));
	bus.answer_block = -1;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_OK);
	CHECK(bus.writes == 0);
}

// --- The SCT3288's SPI link (sct_spi): a fake SPI master and data-waiting line ---

static struct {
	bool cs;		// chip select asserted
	int selects;		// times asserted
	uint8_t mosi[64];	// bytes clocked out, every transfer
	int mosi_len;
	int xfers;		// transfers, and the last one's length
	uint32_t last_len;
	const uint8_t *miso;	// the chip's bytes; the line is high while some remain
	int miso_len, miso_pos;
	bool fail;		// the next transfer times out
} spi;

static void s_select(bool on)
{
	if (on && !spi.cs) {
		spi.selects++;
	}
	spi.cs = on;
}

static bool s_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	if (spi.fail || !spi.cs) {
		return false;
	}
	spi.xfers++;
	spi.last_len = len;
	for (uint32_t i = 0; i < len; i++) {
		if (spi.mosi_len < (int)sizeof(spi.mosi)) {
			spi.mosi[spi.mosi_len++] = tx != NULL ? tx[i] : 0xFF;
		}
		uint8_t b = spi.miso_pos < spi.miso_len ? spi.miso[spi.miso_pos++] : 0;
		if (rx != NULL) {
			rx[i] = b;
		}
	}
	return true;
}

static bool s_waiting(void)
{
	return spi.miso_pos < spi.miso_len;
}

// The byte pacing: a gap that makes up the byte time above SCT_SPI_GAPLESS_HZ, none at or below it (never a wrap)
static void test_spi_gap(void)
{
	CHECK(SCT_SPI_GAP_CLOCKS(2000000u) == 7u);
	CHECK(SCT_SPI_GAP_CLOCKS(4000000u) == 22u);
	CHECK(SCT_SPI_GAP_CLOCKS(SCT_SPI_GAPLESS_HZ) == 0u);
	CHECK(SCT_SPI_GAP_CLOCKS(937500u) == 0u);
	CHECK(SCT_SPI_GAP_CLOCKS(500000u) == 0u);
	CHECK(8000000000ull / SCT_SPI_GAPLESS_HZ >= SCT_SPI_BYTE_NS);	// a gapless byte takes the byte time
}

static void test_spi_link(void)
{
	static const spi_bus_t sbus = { .select = s_select, .xfer = s_xfer };
	sct_spi_t l = { .bus = &sbus, .data_waiting = s_waiting };
	static const uint8_t pkt[6] = { 0x74, 0xA9, 0x01, 0x00, 0x01, 0x00 };
	static const uint8_t chip[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x17, 0x0E };
	uint8_t buf[8];

	memset(&spi, 0, sizeof(spi));
	sct_spi_reset(&l);
	CHECK(!spi.cs);

	// A write: one select around the packet's bytes, in order
	CHECK(sct_spi_write(pkt, sizeof(pkt), &l));
	CHECK(!spi.cs && spi.selects == 1 && spi.mosi_len == 6 && memcmp(spi.mosi, pkt, 6) == 0);

	// Nothing waiting: no select, nothing clocked
	spi.mosi_len = 0;
	CHECK(sct_spi_read(buf, sizeof(buf), &l) == 0 && spi.selects == 1 && spi.mosi_len == 0);

	// A packet longer than the buffer: whole words, the last byte written clocked out as filler, one select across
	// both reads, released once the line falls
	spi.miso = chip;
	spi.miso_len = sizeof(chip);
	CHECK(sct_spi_read(buf, 5, &l) == 4 && memcmp(buf, chip, 4) == 0);
	CHECK(spi.cs && spi.selects == 2);
	CHECK(spi.mosi_len == 4 && spi.mosi[0] == 0x00 && spi.mosi[3] == 0x00);
	CHECK(sct_spi_read(buf, sizeof(buf), &l) == 4 && memcmp(buf, &chip[4], 4) == 0);
	CHECK(!spi.cs && spi.selects == 2);

	// A write ends a read left open, then goes under its own select
	spi.miso_pos = 0;
	CHECK(sct_spi_read(buf, 2, &l) == 2 && spi.cs);
	CHECK(sct_spi_write(pkt, 5, &l) && !spi.cs && spi.selects == 4);
	spi.mosi_len = 0;
	spi.miso_pos = 0;
	CHECK(sct_spi_read(buf, 2, &l) == 2 && spi.mosi[0] == 0x01 && spi.mosi[1] == 0x01);

	// An odd write gets a pad byte under the same select
	spi.mosi_len = 0;
	uint32_t ev0 = l.evened;
	CHECK(sct_spi_write(pkt, 5, &l) && spi.mosi_len == 6 && spi.mosi[5] == 0x00 && l.evened == ev0 + 1u);

	// The realign: one byte, under its own select
	int sel = spi.selects;
	spi.mosi_len = 0;
	sct_spi_realign(&l);
	CHECK(!spi.cs && spi.selects == sel + 1 && spi.mosi_len == 1);

	// A transfer that times out releases chip select and returns what came
	spi.fail = true;
	CHECK(sct_spi_read(buf, sizeof(buf), &l) == 0 && !spi.cs);
	spi.fail = false;
	sel = spi.selects;
	CHECK(sct_spi_write(pkt, 0, &l) && spi.selects == sel);
}

// A framed read: sync and LEN a byte at a time, then the rest of each packet (TYPE, the body, the pad byte) in one
// transfer; a bulk read only on a packet's start and for an even count
static void s_pause(void)
{
}

static void test_spi_framed(void)
{
	static const spi_bus_t sbus = { .select = s_select, .xfer = s_xfer };
	sct_spi_t l = { .bus = &sbus, .data_waiting = s_waiting, .packet_waiting = s_waiting, .pause = s_pause };
	// A tap reply (LEN 3, padded to 10) and an ACK (LEN 2, 8 bytes)
	static const uint8_t chip[18] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x30, 0x3F, 0x12, 0x34, 0x00,
					  0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x17, 0x00 };
	uint8_t buf[32];

	memset(&spi, 0, sizeof(spi));
	sct_spi_reset(&l);
	l.framed = true;
	spi.miso = chip;
	spi.miso_len = sizeof(chip);
	CHECK(sct_spi_read(buf, sizeof(buf), &l) == sizeof(chip) && memcmp(buf, chip, sizeof(chip)) == 0);
	CHECK(spi.xfers == 12 && spi.last_len == 3);	// 5 + 1 (TYPE, 3F, 12, 34, 00), 5 + 1 (TYPE, 17, 00)
	CHECK(!spi.cs);

	// A small buffer splits the body; the rest comes first on the next read
	memset(&spi, 0, sizeof(spi));
	spi.miso = chip;
	spi.miso_len = sizeof(chip);
	CHECK(sct_spi_read(buf, 7, &l) == 7 && spi.cs);
	CHECK(sct_spi_read_bulk(buf, 2, &l) == 0);	// in the middle of a packet
	CHECK(sct_spi_read(buf, 3, &l) == 3 && memcmp(buf, &chip[7], 3) == 0 && spi.last_len == 3);

	// A bulk read: whole packets in one transfer; never an odd count, never with the packet line low
	CHECK(sct_spi_read_bulk(buf, 7, &l) == 0);
	CHECK(sct_spi_read_bulk(buf, 8, &l) == 8 && memcmp(buf, &chip[10], 8) == 0 && spi.last_len == 8);
	CHECK(!spi.cs && sct_spi_read_bulk(buf, 8, &l) == 0);

	// A write while the chip has a packet waiting reads the packet first; the next read hands it on
	static const uint8_t w[2] = { 0x74, 0xA9 };
	memset(&spi, 0, sizeof(spi));
	spi.miso = chip;
	spi.miso_len = sizeof(chip);
	CHECK(sct_spi_read(buf, 3, &l) == 3 && spi.cs);
	uint32_t st = l.stashed;
	CHECK(sct_spi_write(w, 2, &l) && l.stashed == st + 1 && !spi.cs);
	CHECK(spi.mosi_len >= 2 && memcmp(&spi.mosi[spi.mosi_len - 2], w, 2) == 0);
	CHECK(sct_spi_read(buf, sizeof(buf), &l) == sizeof(chip) - 3 && memcmp(buf, &chip[3], sizeof(chip) - 3) == 0);
	CHECK(sct_spi_read(buf, sizeof(buf), &l) == 0);

	// A read cut off after an odd count (3 sync bytes) and the packet line down since: the write that ends the read
	// clocks one more byte first
	memset(&spi, 0, sizeof(spi));
	spi.miso = chip;
	spi.miso_len = sizeof(chip);
	CHECK(sct_spi_read(buf, 3, &l) == 3 && spi.cs);
	spi.miso_len = spi.miso_pos;
	uint32_t ev = l.evened;
	CHECK(sct_spi_write(w, 2, &l) && l.evened == ev + 1 && spi.mosi_len == 4 + 2 && l.stashed == st + 1);
	sct_spi_reset(&l);
	l.framed = true;

	// A microphone block (the longest packet, SCT_RX_MAX): its rest in one transfer, not a byte at a time
	static uint8_t mic[SCT_RX_MAX];
	uint8_t big[SCT_RX_MAX + 2];
	memset(mic, 0x01, sizeof(mic));
	mic[0] = 0x84, mic[1] = 0xA9, mic[2] = 0x61;
	mic[3] = (SCT_RX_MAX - SCT_HDR_BYTES) >> 8, mic[4] = (SCT_RX_MAX - SCT_HDR_BYTES) & 0xFF;
	memset(&spi, 0, sizeof(spi));
	spi.miso = mic;
	spi.miso_len = sizeof(mic);
	CHECK(sct_spi_read(big, sizeof(big), &l) == sizeof(mic) && memcmp(big, mic, sizeof(mic)) == 0);
	CHECK(spi.xfers == 6 && spi.last_len == sizeof(mic) - 5u);

	// A LEN no packet has: the rest a byte at a time
	static const uint8_t bad[8] = { 0x84, 0xA9, 0x61, 0x7F, 0xFF, 0x00, 0x00, 0x00 };
	memset(&spi, 0, sizeof(spi));
	spi.miso = bad;
	spi.miso_len = sizeof(bad);
	CHECK(sct_spi_read(buf, sizeof(buf), &l) == sizeof(bad) && spi.xfers == 8);
}

// --- The receive tap (sct_tap): requests read back, replies made up ---

static uint16_t tap_mem[0x1100];	// the chip's data memory the tap reads

// The fields of a tap request: reads (3 bytes) or one write (5 bytes)
static int tap_fields(const sct_pkt_t *p, uint16_t len, uint16_t *addr, int max, bool *write, uint16_t *val)
{
	uint16_t body = (uint16_t)((p->buf[3] << 8) | p->buf[4]), n = 0;

	(void)len;
	*write = p->buf[5] == 0x00;
	if (*write) {
		addr[0] = (uint16_t)((p->buf[7] << 8) | p->buf[8]);
		*val = (uint16_t)((p->buf[9] << 8) | p->buf[10]);
		return 1;
	}
	for (uint16_t i = 0; i + 2u < body && n < max; i = (uint16_t)(i + 3u)) {
		addr[n++] = (uint16_t)((p->buf[SCT_HDR_BYTES + i + 1u] << 8) | p->buf[SCT_HDR_BYTES + i + 2u]);
	}
	return n;
}

// The chip's answer to a request, as the tap sees it: a write's ACK, or a reply per read
static void tap_answer(sct_tap_t *t, const sct_pkt_t *p, uint16_t len, uint32_t now_us)
{
	uint16_t addr[96], v = 0;
	bool write;
	int n = tap_fields(p, len, addr, 96, &write, &v);

	if (write) {
		const uint8_t ack[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x3F, 0x00 };
		tap_mem[addr[0]] = v;
		CHECK(sct_tap_reply(t, ack, sizeof(ack), now_us));
		return;
	}
	for (int i = 0; i < n; i++) {
		uint16_t w = tap_mem[addr[i]];
		const uint8_t r[9] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x30, 0x3F, (uint8_t)(w >> 8), (uint8_t)w };
		CHECK(sct_tap_reply(t, r, sizeof(r), now_us));
	}
}

// The task-half word: written only after a read shows work mode 0 and another value; put back at the stop only from
// the tap's own value
static void test_tap_redirect(void)
{
	static sct_tap_t t;
	static sct_pkt_t p;
	static int16_t ring[256];
	uint16_t addr[96], v, len;
	bool write;
	uint32_t now = 1000;

	memset(&t, 0, sizeof(t));
	memset(tap_mem, 0, sizeof(tap_mem));
	tap_mem[0x10E4] = 0x0350 + 96;	// the fill pointer
	tap_mem[0x1071] = 0x0350;	// the chip's own task half
	tap_mem[0x1072] = 0;		// work mode 0
	sct_tap_start(&t, ring, 256);

	// The first request: the fill pointer, then the check; no write before it
	len = sct_tap_request(&t, &p, now);
	CHECK(len != 0 && tap_fields(&p, len, addr, 96, &write, &v) == 3 && !write);
	CHECK(addr[0] == 0x10E4 && addr[1] == 0x1071 && addr[2] == 0x1072);
	CHECK(sct_tap_reply_bytes(&t) == 3 * SCT_TAP_REPLY_BYTES);
	tap_answer(&t, &p, len, now);
	// Mode 0 with the chip's value: the next request writes the microphone half
	len = sct_tap_request(&t, &p, now += 2000);
	CHECK(tap_fields(&p, len, addr, 96, &write, &v) == 1 && write && addr[0] == 0x1071 && v == 0x0170);
	CHECK(sct_tap_reply_bytes(&t) == 0);	// a write: its ACK isn't bulk read
	tap_answer(&t, &p, len, now);
	CHECK(t.redirects == 1 && tap_mem[0x1071] == 0x0170);

	// Then samples and the fill pointer, no check until a second has passed
	tap_mem[0x10E4] = 0x0350 + 192;
	len = sct_tap_request(&t, &p, now += 2000);
	int n = tap_fields(&p, len, addr, 96, &write, &v);
	CHECK(n >= 1 && addr[n - 1] == 0x10E4);
	tap_answer(&t, &p, len, now);
	len = sct_tap_request(&t, &p, now += 1000000);
	n = tap_fields(&p, len, addr, 96, &write, &v);
	CHECK(addr[n - 2] == 0x1071 && addr[n - 1] == 0x1072);
	// A receive work mode: the chip owns the word, nothing is written
	tap_mem[0x1071] = 0x0710;
	tap_mem[0x1072] = 1;
	tap_answer(&t, &p, len, now);
	len = sct_tap_request(&t, &p, now += 2000);
	CHECK(tap_fields(&p, len, addr, 96, &write, &v) >= 1 && !write);
	tap_answer(&t, &p, len, now);
	CHECK(t.redirects == 1);

	// The stop: a check, and the word put back only from the tap's own value
	sct_tap_stop(&t);
	len = sct_tap_request(&t, &p, now += 2000);
	CHECK(tap_fields(&p, len, addr, 96, &write, &v) == 2 && !write && addr[0] == 0x1071);
	tap_answer(&t, &p, len, now);
	CHECK(sct_tap_request(&t, &p, now += 2000) == 0 && tap_mem[0x1071] == 0x0710);
	// Again, after work mode 0 came back with the tap's value: written back
	sct_tap_start(&t, ring, 256);
	tap_mem[0x1071] = 0x0170;
	tap_mem[0x1072] = 0;
	len = sct_tap_request(&t, &p, now += 2000);
	tap_answer(&t, &p, len, now);
	sct_tap_stop(&t);
	len = sct_tap_request(&t, &p, now += 2000);
	tap_answer(&t, &p, len, now);
	len = sct_tap_request(&t, &p, now += 2000);
	CHECK(tap_fields(&p, len, addr, 96, &write, &v) == 1 && write && v == 0x0350);
	tap_answer(&t, &p, len, now);
	CHECK(tap_mem[0x1071] == 0x0350 && sct_tap_request(&t, &p, now += 2000) == 0);

	// Far behind when a check is due: the request still fits a packet, with fewer samples
	sct_tap_start(&t, ring, 256);
	tap_mem[0x10E4] = 0x0350;
	len = sct_tap_request(&t, &p, now += 2000);
	tap_answer(&t, &p, len, now);
	len = sct_tap_request(&t, &p, now += 2000);	// the redirect
	tap_answer(&t, &p, len, now);
	tap_mem[0x10E4] = 0x0350 + 400;	// 133 samples ahead
	len = sct_tap_request(&t, &p, now += 2000);	// learns the pointer
	tap_answer(&t, &p, len, now);
	len = sct_tap_request(&t, &p, now += 1000000);
	n = tap_fields(&p, len, addr, 96, &write, &v);
	CHECK(len != 0 && len <= SCT_PKT_MAX && n >= 4 && addr[n - 3] == 0x10E4 && addr[n - 1] == 0x1072);
	CHECK(n > 3 + 70);
	tap_answer(&t, &p, len, now);
	CHECK(t.timeouts == 0 && sct_tap_request(&t, &p, now += 2000) != 0);
	sct_tap_stop(&t);
}

// A stop and a start with a request still out: its replies are dropped, never taken as the new request's
static void test_tap_restart(void)
{
	static sct_tap_t t;
	static sct_pkt_t p, old;
	static int16_t ring[256], out[256];
	uint16_t addr[96], v, len;
	bool write;
	uint32_t now = 1000;

	memset(&t, 0, sizeof(t));
	memset(tap_mem, 0, sizeof(tap_mem));
	for (unsigned i = 0x0350; i < 0x0710 + 480u; i++)
		tap_mem[i] = 0x1111;
	tap_mem[0x10E4] = 0x0350 + 96;
	tap_mem[0x1071] = 0x0170;
	sct_tap_start(&t, ring, 256);
	len = sct_tap_request(&t, &p, now);
	tap_answer(&t, &p, len, now);
	tap_mem[0x10E4] = 0x0350 + 192;
	len = sct_tap_request(&t, &p, now += 2000);	// learns the pointer
	tap_answer(&t, &p, len, now);
	CHECK(sct_tap_request(&t, &old, now += 2000) != 0);	// samples: out as the tap starts again
	CHECK(tap_fields(&old, 0, addr, 96, &write, &v) > 4);
	sct_tap_stop(&t);
	sct_tap_start(&t, ring, 256);
	uint32_t n0 = t.samples;
	CHECK(sct_tap_waiting(&t) && sct_tap_request(&t, &p, now) == 0);	// one request out at a time
	tap_answer(&t, &old, 0, now);
	CHECK(!sct_tap_waiting(&t) && t.samples == n0 && !t.have_ptr && sct_tap_read(&t, out, 256) == 0);
	// The new run's first request: the pointer and the check, then its own samples
	len = sct_tap_request(&t, &p, now += 2000);
	CHECK(tap_fields(&p, len, addr, 96, &write, &v) == 3 && !write && addr[0] == 0x10E4);
	tap_answer(&t, &p, len, now);
	for (unsigned i = 0x0350; i < 0x0710 + 480u; i++)
		tap_mem[i] = 0x2222;
	tap_mem[0x10E4] = 0x0350 + 288;
	for (int i = 0; i < 2; i++) {
		len = sct_tap_request(&t, &p, now += 2000);
		tap_answer(&t, &p, len, now);
	}
	uint16_t n = sct_tap_read(&t, out, 256);
	CHECK(n > 0 && t.timeouts == 0 && t.refusals == 0);
	for (uint16_t i = 0; i < n; i++)
		CHECK(out[i] == 0x2222);

	// The restore's check out as the tap starts again: it doesn't put the chip's word back under the new run
	sct_tap_stop(&t);
	CHECK(sct_tap_request(&t, &old, now += 2000) != 0);
	sct_tap_start(&t, ring, 256);
	tap_answer(&t, &old, 0, now);
	for (int i = 0; i < 4; i++) {
		len = sct_tap_request(&t, &p, now += 2000);
		tap_fields(&p, len, addr, 96, &write, &v);
		CHECK(len != 0 && !write);
		tap_answer(&t, &p, len, now);
	}
	CHECK(tap_mem[0x1071] == 0x0170);
	// A request lost across the start: dropped after its wait, then the new run's
	CHECK(sct_tap_request(&t, &old, now += 2000) != 0);
	sct_tap_stop(&t);
	sct_tap_start(&t, ring, 256);
	len = sct_tap_request(&t, &p, now += 50000);
	CHECK(t.timeouts == 1 && tap_fields(&p, len, addr, 96, &write, &v) == 3 && addr[0] == 0x10E4);
	tap_answer(&t, &p, len, now);
	CHECK(t.have_ptr);
}

// A fill pointer out of the halves, or one standing still, counts as a stall (the link takes it as a miss)
static void test_tap_stall(void)
{
	static sct_tap_t t;
	static sct_pkt_t p;
	static int16_t ring[256];
	uint16_t len;
	uint32_t now = 1000;

	memset(&t, 0, sizeof(t));
	memset(tap_mem, 0, sizeof(tap_mem));
	tap_mem[0x10E4] = 0x0350 + 96;
	tap_mem[0x1071] = 0x0170;	// already the tap's: no write
	sct_tap_start(&t, ring, 256);
	// Moving: no stall over half a second
	for (int i = 0; i < 50; i++) {
		tap_mem[0x10E4] = (uint16_t)(0x0350 + (96 + i * 30) % 480);
		len = sct_tap_request(&t, &p, now += 10000);
		tap_answer(&t, &p, len, now);
	}
	CHECK(t.stalls == 0 && t.samples > 0);
	// Still: one stall per 100 ms
	for (int i = 0; i < 25; i++) {
		len = sct_tap_request(&t, &p, now += 10000);
		tap_answer(&t, &p, len, now);
	}
	CHECK(t.stalls == 2);
	// Out of the halves: one each
	tap_mem[0x10E4] = 0x2000;
	len = sct_tap_request(&t, &p, now += 10000);
	tap_answer(&t, &p, len, now);
	CHECK(t.stalls == 3 && !t.have_ptr);
	sct_tap_stop(&t);
}


// --- The symbol ring reader (sct_ring): a chip that fills its ring in real time while the gate is open ---

static uint16_t rg_mem[0x4000];
static uint32_t rg_word_us_x3;	// three words' time, us (exact at 4800 and 2400 symbols/s: 2500, 5000)
static uint32_t rg_t0, rg_words;	// the chip's time base and the words it has written

static const uint8_t *rg_seq;	// dibits the chip slices instead, while k < rg_seq_n
static uint32_t rg_seq_n;

static uint8_t rg_dibit(uint32_t k)
{
	if (rg_seq != NULL && k < rg_seq_n)
		return rg_seq[k];
	return (uint8_t)(((k * 2654435761u) >> 29) & 3u);
}

// The chip runs up to now: one word per word time while the gate is open
static void rg_run(uint32_t now)
{
	while (rg_mem[0x3DE7] != 0 && (uint64_t)(rg_words + 1u) * rg_word_us_x3 / 3u <= now - rg_t0) {
		uint16_t w = 0;
		for (unsigned i = 0; i < 4; i++)
			w = (uint16_t)((w << 2) | rg_dibit(rg_words * 4u + i));
		rg_mem[0x2BAE + rg_words % SCT_RING_WORDS] = (uint16_t)(0x8000u | w);
		rg_words++;
		rg_mem[0x2BA8] = (uint16_t)(0x2BAE + rg_words % SCT_RING_WORDS);
	}
	if (rg_mem[0x3DE7] == 0)
		rg_t0 = now - (uint32_t)((uint64_t)rg_words * rg_word_us_x3 / 3u);	// stopped: the time base waits
}

static void rg_answer(sct_ring_t *r, const sct_pkt_t *p, uint32_t now)
{
	uint16_t addr[96], v = 0;
	bool write;
	int n = tap_fields(p, 0, addr, 96, &write, &v);

	if (write) {
		const uint8_t ack[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x3F, 0x00 };
		rg_mem[addr[0]] = v;
		CHECK(sct_ring_reply(r, ack, sizeof(ack), now));
		return;
	}
	for (int i = 0; i < n; i++) {
		uint16_t w = rg_mem[addr[i]];
		const uint8_t rp[9] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x30, 0x3F, (uint8_t)(w >> 8), (uint8_t)w };
		CHECK(sct_ring_reply(r, rp, sizeof(rp), now));
	}
}

// One request and its answer at time now; the write's address when it was one (0 otherwise)
static uint16_t rg_step(sct_ring_t *r, sct_pkt_t *p, uint32_t now)
{
	rg_run(now);
	uint16_t len = sct_ring_request(r, p, now);
	if (len == 0)
		return 0;
	uint16_t a = p->buf[5] == 0x00 ? (uint16_t)((p->buf[7] << 8) | p->buf[8]) : 0;
	rg_answer(r, p, now);
	return a;
}

// Where a stream of n dibits starts in the chip's sequence, searched near the index its time gives; -1: nowhere
static int32_t rg_find(const uint8_t *d, uint32_t n, uint32_t t)
{
	uint32_t est = (uint32_t)(((uint64_t)(t - rg_t0) * 12u) / rg_word_us_x3), m = n < 64u ? n : 64u;

	for (uint32_t k = est > 16u ? est - 16u : 0u; k <= est + 16u; k++) {
		uint32_t i = 0;
		while (i < m && d[i] == rg_dibit(k + i))
			i++;
		if (i == m)
			return (int32_t)k;
	}
	return -1;
}

static void test_ring_rate(uint16_t rate)
{
	static sct_ring_t r;
	static sct_pkt_t p;
	static uint8_t buf[2048], got[4096];
	uint32_t now = 1000000;

	memset(&r, 0, sizeof(r));
	memset(rg_mem, 0, sizeof(rg_mem));
	rg_mem[0x342A] = rate == 2400 ? 1 : 0;	// the other rate's, left by a session that never stopped
	rg_mem[0x3DE8] = 0x4B0C;
	rg_mem[0x2BA8] = 0x2BAE + 17;
	rg_words = 17;
	rg_word_us_x3 = rate == 2400 ? 5000u : 2500u;
	rg_t0 = now - (uint32_t)((uint64_t)rg_words * rg_word_us_x3 / 3u);
	sct_ring_start(&r, buf, sizeof(buf), rate, 0x4800);
	// The set-up writes first, the gate last
	uint16_t want[5] = { 0x1072, 0x3DD6, 0x342A, 0x3DE8, 0x3DE7 }, nw = 0;
	for (unsigned i = 0; i < 5; i++) {
		CHECK(rg_step(&r, &p, now) == want[i]);
		nw++;
		now += 500;
	}
	CHECK(rg_mem[0x3DE7] == 1 && rg_mem[0x3DD6] == 1 && rg_mem[0x3DE8] == 0x4800 &&
	      rg_mem[0x342A] == (rate == 2400 ? 0 : 1) && rg_mem[0x1072] == 1);
	rg_t0 = now - (uint32_t)((uint64_t)rg_words * rg_word_us_x3 / 3u);
	// 600 ms of 3 ms polls: the stream whole, in order, each read's time within a word of the chip's
	uint32_t ngot = 0, worst = 0, t_at[256], n_at[256], nreads = 0;
	for (unsigned i = 0; i < 200; i++, now += 3000) {
		rg_step(&r, &p, now);
		uint32_t t = sct_ring_time_us(&r);
		uint16_t n = sct_ring_read(&r, got + ngot, (uint16_t)(sizeof(got) - ngot));
		if (n != 0 && nreads < 256u) {
			t_at[nreads] = t;
			n_at[nreads++] = ngot;
		}
		ngot += n;
	}
	int32_t k0 = nreads != 0 ? rg_find(got, ngot, t_at[0]) : -1;
	uint32_t first_k = k0 < 0 ? 0u : (uint32_t)k0;
	for (uint32_t i = 0; i < nreads; i++) {
		// the chip's time for the center of dibit k
		uint32_t k = first_k + n_at[i];
		uint32_t tc = rg_t0 + (uint32_t)(((uint64_t)(2u * k + 1u) * rg_word_us_x3) / 24u);
		int32_t err = (int32_t)(t_at[i] - tc);
		uint32_t e = (uint32_t)(err < 0 ? -err : err);
		if (e > worst)
			worst = e;
	}
	CHECK(k0 >= 0);
	uint32_t bad = 0;
	for (uint32_t i = 0; i < ngot; i++)
		bad += got[i] != rg_dibit(first_k + i);
	uint32_t expect = (uint32_t)(600000ull * 12u / rg_word_us_x3);
	CHECK(bad == 0 && ngot + 8u * 4u >= expect && ngot <= expect + 4u && r.gaps == 0 && r.overruns == 0);
	CHECK(worst <= rg_word_us_x3 / 3u + 10u);
	if (bad != 0 || worst > rg_word_us_x3 / 3u + 10u)
		printf("  ring %u: got %u of ~%u, %u bad, worst time %u us\n", rate, ngot, expect, bad, worst);
	// The chip clears the gate (a mode change): the next check opens it again and the stream goes on
	rg_mem[0x3DE7] = 0;
	unsigned rewrites = 0;
	for (unsigned i = 0; i < 60; i++, now += 3000) {
		if (rg_step(&r, &p, now) == 0x3DE7)
			rewrites++;
		sct_ring_read(&r, got, sizeof(got));
	}
	CHECK(rewrites == 1 && r.rearms >= 1 && rg_mem[0x3DE7] == 1);
	// The chip clears the timing loop's word alone (a work mode change resets it): the next check sets it again
	rg_mem[0x3DD6] = 0;
	for (unsigned i = 0; i < 60; i++, now += 3000) {
		rg_step(&r, &p, now);
		sct_ring_read(&r, got, sizeof(got));
	}
	CHECK(rg_mem[0x3DD6] == 1);
	// The PCM stream's work mode (3) turns the timing loop off: the next check sets the receive mode again
	rg_mem[0x1072] = 3;
	for (unsigned i = 0; i < 60; i++, now += 3000) {
		rg_step(&r, &p, now);
		sct_ring_read(&r, got, sizeof(got));
	}
	CHECK(rg_mem[0x1072] == 1);
	// No poll for 200 ms: the ring went round, a gap, then whole again from the newest words
	now += 200000;
	uint32_t gaps = r.gaps;
	ngot = 0;
	nreads = 0;
	for (unsigned i = 0; i < 40; i++, now += 3000) {
		rg_step(&r, &p, now);
		uint32_t t = sct_ring_time_us(&r);
		uint16_t n = sct_ring_read(&r, got + ngot, (uint16_t)(sizeof(got) - ngot));
		if (n != 0 && nreads == 0u) {
			t_at[0] = t;
			nreads = 1;
		}
		ngot += n;
	}
	k0 = nreads != 0 ? rg_find(got, ngot, t_at[0]) : -1;
	first_k = k0 < 0 ? 0u : (uint32_t)k0;
	bad = k0 < 0;
	for (uint32_t i = 0; i < ngot; i++)
		bad += got[i] != rg_dibit(first_k + i);
	CHECK(r.gaps == gaps + 1 && ngot > 100 && bad == 0);
	// A refused read: counted, the next request starts again from the pointer
	rg_run(now);
	CHECK(sct_ring_request(&r, &p, now) != 0);
	const uint8_t refuse[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x30, 0x17, 0x0F };
	CHECK(sct_ring_reply(&r, refuse, sizeof(refuse), now) && r.refusals == 1 && !sct_ring_waiting(&r));
	// Stop: the words put back, then idle
	sct_ring_stop(&r);
	CHECK(!sct_ring_idle(&r));
	for (unsigned i = 0; i < 8; i++, now += 1000)
		rg_step(&r, &p, now);
	CHECK(sct_ring_idle(&r) && rg_mem[0x3DE7] == 0 && rg_mem[0x3DD6] == 0 && rg_mem[0x3DE8] == 0x0800 &&
	      rg_mem[0x342A] == 1);
	CHECK(sct_ring_request(&r, &p, now) == 0);
	(void)nw;
}

// A stop or a start while a write is out: its answer comes after the new writes are queued and takes none of them off
static void test_ring_late_ack(void)
{
	static const uint8_t refuse[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x17, 0x05 };
	static sct_ring_t r;
	static sct_pkt_t p;
	static uint8_t buf[64];
	uint32_t now = 1000000;

	for (int refused = 0; refused < 2; refused++) {
		memset(&r, 0, sizeof(r));
		memset(rg_mem, 0, sizeof(rg_mem));
		rg_mem[0x2BA8] = 0x2BAE;
		rg_words = 0;
		rg_word_us_x3 = 2500u;
		rg_t0 = now;
		sct_ring_start(&r, buf, sizeof(buf), 4800, 0x4800);
		for (unsigned i = 0; i < 4; i++, now += 500)
			rg_step(&r, &p, now);
		// The gate's write is out as the ring stops: all four restores go after its answer
		CHECK(sct_ring_request(&r, &p, now) != 0 && p.buf[7] == 0x3D && p.buf[8] == 0xE7 && p.buf[10] == 1);
		sct_ring_stop(&r);
		CHECK(!sct_ring_idle(&r) && sct_ring_request(&r, &p, now) == 0);
		if (refused)
			CHECK(sct_ring_reply(&r, refuse, sizeof(refuse), now));
		else
			rg_answer(&r, &p, now);
		CHECK(rg_step(&r, &p, now += 500) == 0x3DE7);
		// ... and a start in the middle of the restores: all five set-up writes
		CHECK(sct_ring_request(&r, &p, now += 500) != 0);
		sct_ring_start(&r, buf, sizeof(buf), 4800, 0x4800);
		rg_answer(&r, &p, now);
		static const uint16_t want[5] = { 0x1072, 0x3DD6, 0x342A, 0x3DE8, 0x3DE7 };
		for (unsigned i = 0; i < 5; i++)
			CHECK(rg_step(&r, &p, now += 500) == want[i]);
		CHECK(rg_mem[0x3DE7] == 1 && rg_mem[0x3DD6] == 1);
		// A write lost on the link after a stop: nothing of the new queue goes with it
		sct_ring_stop(&r);
		CHECK(sct_ring_request(&r, &p, now += 500) != 0);
		now += 1000000;
		for (unsigned i = 0; i < 8 && !sct_ring_idle(&r); i++, now += 500)
			rg_step(&r, &p, now);
		CHECK(sct_ring_idle(&r) && rg_mem[0x3DE7] == 0 && rg_mem[0x3DD6] == 0 && rg_mem[0x3DE8] == 0x800);
	}
}

// A pattern as the chip slices it: a raised cosine pulse (roll-off 0.2), the timing tau of a symbol late, an offset of dc
// levels
static void ring_slice(uint8_t *out, const uint8_t *lead, unsigned n, double tau, double dc)
{
	static const int level[4] = { 1, 3, -1, -3 };

	for (int i = 0; i < (int)n; i++) {
		double y = dc;

		for (int m = 0; m < (int)n; m++) {
			double x = i - m + tau, d = 1 - 0.16 * x * x;
			double h = fabs(x) < 1e-9 ? 1 : sin(M_PI * x) / (M_PI * x) * (fabs(d) < 1e-9 ? M_PI / 4 : cos(M_PI * 0.2 * x) / d);

			y += level[(lead[m >> 2] >> (6 - 2 * (m & 3))) & 3] * h;
		}
		out[i] = y > 2 ? 1 : y > 0 ? 0 : y > -2 ? 2 : 3;
	}
}

static const uint8_t RA_NXDN[5] = { 0xDD, 0x7F, 0x73, 0x7D, 0x64 };		// preamble tail and FSW, 19 symbols
static const uint8_t RA_P25[6] = { 0x55, 0x75, 0xF5, 0xFF, 0x77, 0xFF };	// frame sync, 24 symbols

// The pattern in random symbols, the first at 400 and nat - 1 more at at[]. Returns the phase writes; *phase, from 38,
// is where the last left the chip
static uint32_t ra_flush_us;		// sct_ring_flush this long after the start, once
static const uint16_t *ra_bare;		// NXDN's frame sync alone, as sent, at these symbols
static unsigned ra_nbare;
static unsigned ring_align_run(uint16_t rate, const uint8_t *lead, uint8_t n, uint8_t tail, double tau, double dc,
			       const uint16_t *at, unsigned nat, uint16_t *phase)
{
	static sct_ring_t r;
	static sct_pkt_t p;
	static uint8_t buf[2048], got[8192], seq[8192];
	uint32_t now = 1000000;
	unsigned writes = 0;

	memset(&r, 0, sizeof(r));
	memset(rg_mem, 0, sizeof(rg_mem));
	rg_mem[0x2BA8] = 0x2BAE;
	rg_mem[0x258B] = 38;
	rg_words = 0;
	rg_word_us_x3 = rate == 2400 ? 5000u : 2500u;
	rg_t0 = now;
	sct_ring_align(&r, lead, n, n == 24 ? 4 : 3, tail);
	for (uint32_t k = 0; k < sizeof(seq); k++)
		seq[k] = (uint8_t)(((k * 2654435761u) >> 29) & 3u);
	for (unsigned i = 0; lead != NULL && i < nat; i++)
		ring_slice(seq + at[i], lead, n, tau, dc);
	for (unsigned i = 0; i < ra_nbare; i++)
		for (unsigned k = 0; k < 10; k++)
			seq[ra_bare[i] + k] = (RA_NXDN[(9 + k) >> 2] >> (6 - 2 * ((9 + k) & 3))) & 3u;
	rg_seq = seq;
	rg_seq_n = sizeof(seq);
	sct_ring_start(&r, buf, sizeof(buf), rate, 0x4800);
	for (unsigned i = 0; i < 560; i++, now += 3000) {
		rg_step(&r, &p, now);
		sct_ring_read(&r, got, sizeof(got));
		if (ra_flush_us != 0 && now - rg_t0 >= ra_flush_us) {
			sct_ring_flush(&r);
			ra_flush_us = 0;
		}
	}
	rg_seq = NULL;
	writes = r.aligns;
	*phase = rg_mem[0x258B];
	return writes;
}

static void test_ring_align(void)
{
	static const uint16_t one[] = { 400 }, again[] = { 400, 592 };
	// A P25 call: the header, then a voice unit every 864 symbols; the next call 500 ms after the last sync
	static const uint16_t call[] = { 400, 796, 1660, 2524, 3388 }, two[] = { 400, 796, 1660, 4060 };
	uint16_t ph;

	// 0.3 of a symbol: 2 samples. NXDN's comes again a frame later, inside the hold
	CHECK(ring_align_run(2400, RA_NXDN, 19, 10, 0.3, 1, again, 2, &ph) == 1 && ph == 0);
	CHECK(ring_align_run(4800, RA_P25, 24, 24, 0.3, 0, one, 1, &ph) == 1 && ph == 0);
	CHECK(ring_align_run(4800, NULL, 0, 0, 0.3, 0, one, 1, &ph) == 0 && ph == 38);
	// Timing that is right already stays
	CHECK(ring_align_run(4800, RA_P25, 24, 24, 0, 0, one, 1, &ph) == 0 && ph == 38);
	CHECK(ring_align_run(2400, RA_NXDN, 19, 10, 0, 0, one, 1, &ph) == 0 && ph == 38);
	// Once a call: the frame syncs after the first set nothing; the next call's does
	CHECK(ring_align_run(4800, RA_P25, 24, 24, 0.3, 0, call, 5, &ph) == 1 && ph == 0);
	CHECK(ring_align_run(4800, RA_P25, 24, 24, 0.3, 0, two, 4, &ph) == 2 && ph == 2);
	// A P25 unit's sync lost in a fade: the next one, 360 ms after the last heard, sets nothing
	static const uint16_t fade[] = { 400, 1264, 2992 };
	CHECK(ring_align_run(4800, RA_P25, 24, 24, 0.3, 0, fade, 3, &ph) == 1 && ph == 0);
	// Another channel 150 ms after the last sync: its first sync sets the timing
	static const uint16_t hop[] = { 400, 1264, 1984 };
	ra_flush_us = 340000;
	CHECK(ring_align_run(4800, RA_P25, 24, 24, 0.3, 0, hop, 3, &ph) == 2 && ph == 2);
	// NXDN's opening pattern by chance in a call's voice: nothing, as the frame syncs keep coming
	static const uint16_t open[] = { 400, 1744 }, bare[] = { 601, 793, 985, 1177, 1369, 1561 };
	ra_bare = bare;
	ra_nbare = 6;
	CHECK(ring_align_run(4800, RA_NXDN, 19, 10, 0.3, 0, open, 2, &ph) == 1 && ph == 0);
	CHECK(ring_align_run(2400, RA_NXDN, 19, 10, 0.3, 0, open, 2, &ph) == 1 && ph == 0);
	ra_nbare = 0;
	// and without them it is the next call's
	CHECK(ring_align_run(2400, RA_NXDN, 19, 10, 0.3, 0, (const uint16_t[]){ 400, 1744 }, 2, &ph) == 2 && ph == 2);
	// Every timing and offset: within a sample (0.2 of a symbol) and a tenth, and no symbol lost. Half a symbol is the
	// same from both sides
	for (int t = -5; t <= 5; t++) {
		for (int o = -1; o <= 1; o++) {
			for (int nx = 0; nx < 2; nx++) {
				(void)ring_align_run(nx ? 2400 : 4800, nx ? RA_NXDN : RA_P25, nx ? 19 : 24, nx ? 10 : 24, t / 10.0, o, one, 1, &ph);
				int moved = (ph - 38 + 60) % 40 - 20;

				if (t == 5 && moved < 0)
					moved += 5;
				if (abs(2 * moved - t) > 3)
					printf("ring align: %s timing %d offset %d moved %d\n", nx ? "NXDN" : "P25", t, o, moved);
				CHECK(abs(2 * moved - t) <= 3);
			}
		}
	}
}

// --- The SCT air provider (sct_air): the ring for what it fits, the base for the rest ---

static int ba_opens, ba_closes, ba_restarts;
static bool ba_rx = true, ba_tx, rg_on, rg_start_ok = true;
static uint16_t rg_rate, rg_gain;
static uint8_t rg_q[512];
static uint16_t rg_qn;
static uint32_t rg_qt;
static int av_chunks, av_gaps;
static uint8_t av_syms[512];
static uint16_t av_n;

static uint16_t ba_tx_settle_ms(void)
{
	return 140;
}

static bool ba_nofit;	// the base takes no profile (a board whose taps can't carry 4FSK)
static uint32_t ba_fit(const air_profile_t *p) { return p->levels == 4u && !ba_nofit ? AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT : 0u; }
static bool ba_open(const air_profile_t *p, air_event_cb_t cb, void *ctx) { (void)p; (void)cb; (void)ctx; ba_opens++; return true; }
static void ba_close(void) { ba_closes++; }
static void ba_rx_restart(void) { ba_restarts++; }
static int ba_tx_begins;
static bool ba_tx_ok = true;
static bool ba_tx_begin(void) { ba_tx_begins++; return ba_tx_ok; }
static uint32_t ba_now_t;
static uint32_t ba_now(void) { return ba_now_t; }
static const hal_air_t ba_air = { .fit = ba_fit, .open = ba_open, .close = ba_close, .rx_restart = ba_rx_restart,
				  .tx_begin = ba_tx_begin, .now_us = ba_now, .tx_settle_ms = ba_tx_settle_ms,
				  .tx_chunk_syms = 72, .tx_queue_depth = 4 };
static const air_sync_t *rg_lead;
static bool rs_start(uint16_t rate, uint16_t gain, const air_sync_t *lead)
{
	rg_rate = rate;
	rg_gain = gain;
	rg_lead = lead;
	rg_on = rg_start_ok;
	return rg_start_ok;
}
static void rs_stop(void) { rg_on = false; }
static uint16_t rs_read(uint8_t *d, uint16_t max, uint32_t *t)
{
	uint16_t n = rg_qn < max ? rg_qn : max;
	memcpy(d, rg_q, n);
	memmove(rg_q, rg_q + n, rg_qn - n);
	rg_qn = (uint16_t)(rg_qn - n);
	*t = rg_qt;
	rg_qt += n * 208u + n / 3u;	// 208.33 us a symbol
	return n;
}
static void rs_flush(void) { rg_qn = 0; }
static void rs_base_rx(bool on) { ba_rx = on; }
static bool rs_tx(void) { return ba_tx; }
static void av_cb(const air_event_t *ev, void *ctx)
{
	(void)ctx;
	if (ev->kind != AIR_EV_RX)
		return;
	av_chunks++;
	av_gaps += (ev->chunk->flags & AIR_CHUNK_GAP) != 0;
	CHECK(ev->chunk->soft == NULL && ev->chunk->sync_at == -1);
	for (uint16_t i = 0; i < ev->chunk->nsyms && av_n < sizeof(av_syms); i++)
		av_syms[av_n++] = (uint8_t)((ev->chunk->hard[i >> 2] >> (6u - 2u * (i & 3u))) & 3u);
}

static void test_sct_air(void)
{
	static const sct_air_cfg_t c = { .base = &ba_air, .ring_start = rs_start, .ring_stop = rs_stop,
					 .ring_read = rs_read, .ring_flush = rs_flush, .base_rx = rs_base_rx,
					 .base_transmitting = rs_tx };
	air_profile_t p25 = { .sym_rate = 4800, .levels = 4, .shape = AIR_SHAPE_C4FM, .dev_outer_hz = 1800,
			      .timing = AIR_TIMING_CONTINUOUS };
	air_profile_t nx = p25, dmr = p25, two = p25;
	nx.sym_rate = 2400;
	nx.shape = AIR_SHAPE_RRC;
	nx.dev_outer_hz = 1050;
	dmr.timing = AIR_TIMING_TDMA;
	two.levels = 2;

	sct_air_setup(&c);
	CHECK(sct_air.tx_chunk_syms == 72 && sct_air.tx_queue_depth == 4);
	CHECK(sct_air.tx_settle_ms != NULL && sct_air.tx_settle_ms() == 140);
	// The ring's profiles: receive, hard only; the rest as the base says
	CHECK(sct_air.fit(&p25) == (AIR_FIT_RX | AIR_FIT_TX) && sct_air.fit(&nx) == (AIR_FIT_RX | AIR_FIT_TX));
	CHECK(sct_air.fit(&dmr) == (AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT) && sct_air.fit(&two) == 0);
	CHECK(sct_air_gain(0, 1800, AIR_SHAPE_C4FM) == 0x5A00 && sct_air_gain(0, 2400, AIR_SHAPE_C4FM) == 0x4380 &&
	      sct_air_gain(0, 1050, AIR_SHAPE_C4FM) == 0x7F00);
	CHECK(sct_air_gain(0x1000, 1800, AIR_SHAPE_C4FM) == 0x1000 && sct_air_gain(0x1000, 2400, AIR_SHAPE_C4FM) == 0x0C00);
	// NXDN: 0x1000 at 9600 bit/s, 0x2491 at 4800
	CHECK(sct_air_gain(0x1000, 2400, AIR_SHAPE_RRC) == 0x1000 && sct_air_gain(0x1000, 1050, AIR_SHAPE_RRC) == 0x2491);
	sct_air_ring_enable(false);
	CHECK(sct_air.fit(&p25) == (AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT));
	sct_air_ring_enable(true);

	// Open: the base opens with its receive tap held off, the ring starts at the profile's rate and gain
	CHECK(sct_air.open(&p25, av_cb, NULL) && ba_opens == 1 && !ba_rx && rg_on && rg_rate == 4800 && rg_gain == 0x5A00);
	CHECK(!sct_air.open(&p25, av_cb, NULL));
	// Symbols in air order, packed; a second read that doesn't follow on is a gap
	for (unsigned i = 0; i < 100; i++)
		rg_q[i] = (uint8_t)(i * 7u % 4u);
	rg_qn = 100;
	rg_qt = 1000;
	CHECK(sct_air_poll());
	CHECK(av_n == 100 && av_gaps == 0 && av_chunks == 2);
	unsigned bad = 0;
	for (unsigned i = 0; i < 100; i++)
		bad += av_syms[i] != (uint8_t)(i * 7u % 4u);
	CHECK(bad == 0);
	rg_qn = 10;
	rg_qt += 5000;
	sct_air_poll();
	CHECK(av_gaps == 1 && av_n == 110);
	// A transmission: the ring stops at its start, before the settle, and nothing is read until its end; then the
	// ring starts again at the session's rate and gain, and what it held is dropped
	CHECK(sct_air.tx_begin() && ba_tx_begins == 1 && !rg_on);
	rg_qn = 20;
	CHECK(sct_air_poll() && !rg_on && av_n == 110);
	ba_tx = true;
	CHECK(sct_air_poll() && !rg_on && av_n == 110);
	ba_tx = false;
	rg_rate = rg_gain = 0;
	CHECK(sct_air_poll() && rg_on && rg_rate == 4800 && rg_gain == 0x5A00 && av_n == 110 && rg_qn == 0);
	// One the base refuses: the ring again at the next poll
	ba_tx_ok = false;
	CHECK(!sct_air.tx_begin() && !rg_on);
	CHECK(sct_air_poll() && rg_on);
	ba_tx_ok = true;
	// One that never reaches the air: the ring again after the settle's limit
	CHECK(sct_air.tx_begin() && !rg_on);
	ba_now_t += 1900000u;
	CHECK(sct_air_poll() && !rg_on);
	ba_now_t += 200000u;
	CHECK(sct_air_poll() && rg_on);
	air_rx_counts_t cnt;
	CHECK(sct_air.rx_counts == NULL || sct_air.rx_counts(&cnt));
	sct_air.rx_restart();
	CHECK(ba_restarts == 1);
	// Close: the ring stops, the base closes, its receive tap may run again
	sct_air.close();
	CHECK(!rg_on && ba_closes == 1 && ba_rx && !sct_air_poll());
	// A ring that can't start: the base receives on its tap after all
	rg_start_ok = false;
	CHECK(sct_air.open(&nx, av_cb, NULL) && ba_opens == 3 && ba_closes == 2 && ba_rx && !sct_air_poll());
	sct_air.close();
	rg_start_ok = true;
	// The chip still booting at the open: the base receives, then the session moves to the ring once it starts, the
	// base reopened with its receive tap held off
	rg_start_ok = false;
	int lo = ba_opens, lc = ba_closes;
	// opened for the ring, closed, opened again for the tap's receive
	CHECK(sct_air.open(&p25, av_cb, NULL) && ba_opens == lo + 2 && ba_closes == lc + 1 && ba_rx && !rg_on);
	ba_now_t += 300000u;
	CHECK(!sct_air_poll() && !rg_on && ba_rx);
	rg_start_ok = true;
	ba_now_t += 100000u;
	CHECK(!sct_air_poll() && !rg_on);	// not before the retry time
	// A transmission queued on the base, not on the air yet: the base stays open until the settle's limit
	CHECK(sct_air.tx_begin() && !rg_on);
	ba_now_t += 200000u;
	CHECK(!sct_air_poll() && !rg_on && ba_closes == lc + 1);
	ba_now_t += 2000000u;
	// The first ring chunk after the move is a gap: the base's symbols ended mid-frame
	int gaps = av_gaps;
	rg_qn = 8;
	CHECK(sct_air_poll() && rg_on && !ba_rx && rg_rate == 4800 && ba_closes == lc + 2 && ba_opens == lo + 3);
	CHECK(av_gaps == gaps + 1);
	sct_air.close();
	CHECK(!rg_on && ba_rx && ba_closes == lc + 3);
	// Closed while late: no move afterwards
	rg_start_ok = false;
	CHECK(sct_air.open(&p25, av_cb, NULL) && !rg_on);
	sct_air.close();
	rg_start_ok = true;
	ba_now_t += 1000000u;
	CHECK(!sct_air_poll() && !rg_on && ba_rx);
	// The ring again after a refused start
	CHECK(sct_air.open(&p25, av_cb, NULL) && rg_on && !ba_rx);
	sct_air.close();
	CHECK(ba_rx && !rg_on);
	// A profile the ring doesn't take: the base alone
	CHECK(sct_air.open(&dmr, av_cb, NULL) && ba_rx && !rg_on);
	sct_air.close();

	// A base that takes no profile: the ring receives alone at the board's gain, nothing transmits, the base never
	// opens or closes
	static const sct_air_cfg_t c2 = { .base = &ba_air, .ring_start = rs_start, .ring_stop = rs_stop,
					  .ring_read = rs_read, .ring_flush = rs_flush, .base_rx = rs_base_rx,
					  .base_transmitting = rs_tx, .gain_1800 = 0x1000 };
	sct_air_setup(&c2);
	ba_nofit = true;
	CHECK(sct_air.fit(&p25) == AIR_FIT_RX && sct_air.fit(&dmr) == 0);
	int o0 = ba_opens, c0 = ba_closes, n0, r0;
	CHECK(sct_air.open(&p25, av_cb, NULL) && rg_on && rg_gain == 0x1000 && ba_opens == o0 && !ba_rx);
	n0 = av_n;
	rg_qn = 8;
	rg_qt += 100000;
	CHECK(sct_air_poll() && av_n == n0 + 8);
	CHECK(!sct_air.tx_begin());
	r0 = ba_restarts;
	sct_air.rx_restart();
	CHECK(ba_restarts == r0);
	sct_air.close();
	CHECK(!rg_on && ba_closes == c0 && ba_rx);
	// The ring can't start: the base can't receive either, so the open fails
	rg_start_ok = false;
	CHECK(!sct_air.open(&p25, av_cb, NULL) && ba_rx && ba_closes == c0);
	rg_start_ok = true;
	ba_nofit = false;
	sct_air_setup(&c);
	// The ring gets the profile's opening pattern, none when it has no START_ONLY sync and no long one
	air_profile_t ld = nx;
	ld.nsyncs = 2;
	ld.sync[0] = (air_sync_t){ .id = 0, .nsyms = 10, .max_errs = 2 };
	ld.sync[1] = (air_sync_t){ .id = 1, .nsyms = 19, .max_errs = 3, .flags = AIR_SYNC_START_ONLY, .frame_at = 9 };
	CHECK(sct_air.open(&ld, av_cb, NULL) && rg_on && rg_lead == &ld.sync[1]);
	sct_air.close();
	CHECK(sct_air.open(&nx, av_cb, NULL) && rg_on && rg_lead == NULL);
	sct_air.close();
	// A 24-symbol frame sync serves as one
	ld.nsyncs = 1;
	ld.sync[0].nsyms = 24;
	CHECK(sct_air.open(&ld, av_cb, NULL) && rg_on && rg_lead == &ld.sync[0]);
	sct_air.close();
}

static void test_ring(void)
{
	test_ring_rate(4800);
	test_ring_rate(2400);
	test_ring_align();
	test_ring_late_ack();
}

// The link (sct_link): the tap's replies in one bulk read, the samples into the tap's ring
static uint8_t lk_chip[1100];
static uint16_t lk_len, lk_pos;
static int lk_bulks, lk_sends, lk_hooked;
static bool lk_take;
static uint32_t lk_us = 5000;

static bool lk_write(const uint8_t *buf, uint16_t len, void *ctx)
{
	(void)buf;
	(void)len;
	(void)ctx;
	lk_sends++;
	return true;
}

static uint16_t lk_read(uint8_t *buf, uint16_t max, void *ctx)
{
	(void)ctx;
	uint16_t n = 0;

	while (n < max && lk_pos < lk_len) {
		buf[n++] = lk_chip[lk_pos++];
	}
	return n;
}

static uint16_t lk_bulk(uint8_t *buf, uint16_t n, void *ctx)
{
	(void)ctx;
	if (lk_len - lk_pos < n) {
		return 0;
	}
	lk_bulks++;
	return lk_read(buf, n, NULL);
}

static bool lk_tick;	// the clock moves 1 ms a read

static uint32_t lk_now_us(void)
{
	if (lk_tick) {
		lk_us += 1000;
	}
	return lk_us;
}

static uint32_t lk_now_ms(void)
{
	return lk_us / 1000u;
}

static uint32_t lk_ms;
static int lk_realigns;

static uint32_t lk_now_ms_t(void)
{
	return lk_ms;
}

static void lk_realign(void *ctx)
{
	(void)ctx;
	lk_realigns++;
}

static bool lk_packet(const uint8_t *pkt, uint16_t len, void *ctx)
{
	(void)pkt;
	(void)len;
	(void)ctx;
	lk_hooked++;
	return lk_take;
}

static void test_link(void)
{
	static const sct_host_t h = { .write = lk_write, .read = lk_read, .now_ms = lk_now_ms };
	static sct_rx_t lrx;
	sct_link_t l = { .host = &h, .rx = &lrx, .now_us = lk_now_us, .packet = lk_packet };
	static const uint8_t ack[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x17, 0x00 };
	const uint8_t pkt[6] = { 0x84, 0xA9, 0x61, 0x00, 0x00, 0x00 };

	sct_rx_reset(&lrx);
	memcpy(lk_chip, ack, sizeof(ack));
	lk_len = sizeof(ack);
	lk_pos = 0;
	lk_take = true;
	sct_link_poll(&l);
	CHECK(lk_hooked == 1 && lk_pos == lk_len);
	memcpy(lk_chip, ack, sizeof(ack));
	lk_pos = 0;
	lk_take = false;	// passed on to the engine
	sct_link_poll(&l);
	CHECK(lk_hooked == 2 && lk_pos == lk_len);
	CHECK(sct_link_send(&l, pkt, sizeof(pkt)) && lk_sends == 1);
}

// Both readers on one link: the tap has a request due on every pass, the ring's restores still go out
static void test_link_both(void)
{
	static const sct_host_t h = { .write = lk_write, .read = lk_read, .read_bulk = lk_bulk, .now_ms = lk_now_ms };
	static sct_rx_t lrx;
	static sct_tap_t t;
	static sct_ring_t rg;
	static sct_pkt_t tp;
	static uint8_t bulk[SCT_LINK_BULK_BYTES], dib[64];
	static int16_t samples[256];
	sct_link_t l = { .host = &h, .rx = &lrx, .now_us = lk_now_us, .tap = &t, .tap_pkt = &tp, .bulk = bulk,
			 .ring = &rg };
	uint16_t addr[96], v;
	bool write;

	memset(&t, 0, sizeof(t));
	memset(&rg, 0, sizeof(rg));
	lk_len = lk_pos = 0;
	sct_rx_reset(&lrx);
	sct_tap_start(&t, samples, 256);
	sct_ring_start(&rg, dib, sizeof(dib), 2400, 0x7F00);
	sct_ring_stop(&rg);
	CHECK(sct_ring_writes_pending(&rg) && !sct_ring_idle(&rg));
	int sends = lk_sends;
	sct_link_poll(&l);
	CHECK(lk_sends == sends + 1 && sct_ring_waiting(&rg) && !sct_tap_waiting(&t));
	CHECK(tap_fields(&tp, 0, addr, 96, &write, &v) == 1 && write && addr[0] == 0x3DE7 && v == 0);
	sct_tap_stop(&t);
	sct_link_poll(&l);
}

static void test_link_tap(void)
{
	static const sct_host_t h = { .write = lk_write, .read = lk_read, .read_bulk = lk_bulk, .now_ms = lk_now_ms };
	static sct_rx_t lrx;
	static sct_tap_t t;
	static sct_pkt_t tp;
	static uint8_t bulk[SCT_LINK_BULK_BYTES];
	static int16_t ring[256];
	sct_link_t l = { .host = &h, .rx = &lrx, .now_us = lk_now_us, .tap = &t, .tap_pkt = &tp, .bulk = bulk };
	uint16_t addr[96], v;
	bool write;

	memset(&t, 0, sizeof(t));
	memset(tap_mem, 0, sizeof(tap_mem));
	tap_mem[0x10E4] = 0x0350 + 96;
	tap_mem[0x1071] = 0x0170;
	sct_rx_reset(&lrx);
	sct_tap_start(&t, ring, 256);
	int sends0 = lk_sends;
	sct_link_poll(&l);	// sends the first request
	CHECK(lk_sends == sends0 + 1 && sct_tap_waiting(&t));

	// The chip's replies, queued together (each padded to 10 bytes): one bulk read takes them all
	for (int pass = 0; pass < 3; pass++) {
		int n = tap_fields(&tp, 0, addr, 96, &write, &v);

		CHECK(!write);
		lk_len = lk_pos = 0;
		for (int i = 0; i < n; i++) {
			uint16_t w = tap_mem[addr[i]];
			const uint8_t r[10] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x30, 0x3F, (uint8_t)(w >> 8), (uint8_t)w, 0x00 };
			memcpy(&lk_chip[lk_len], r, 10);
			lk_len = (uint16_t)(lk_len + 10u);
		}
		int bulks = lk_bulks, sends = lk_sends;
		tap_mem[0x10E4] = (uint16_t)(tap_mem[0x10E4] + 48u);
		lk_us += 6000;
		sct_link_poll(&l);
		CHECK(lk_bulks == bulks + 1 && lk_pos == lk_len && lk_sends == sends + 1);
	}
	CHECK(t.samples > 0 && t.timeouts == 0 && t.refusals == 0);

	// An engine send takes the replies still out first (a bulk read), then goes
	int n = tap_fields(&tp, 0, addr, 96, &write, &v), sends = lk_sends, bulks = lk_bulks;
	lk_len = lk_pos = 0;
	for (int i = 0; i < n; i++) {
		const uint8_t r[10] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x30, 0x3F, 0x00, 0x00, 0x00 };
		memcpy(&lk_chip[lk_len], r, 10);
		lk_len = (uint16_t)(lk_len + 10u);
	}
	const uint8_t pkt[6] = { 0x84, 0xA9, 0x61, 0x00, 0x00, 0x00 };
	CHECK(sct_tap_waiting(&t));
	CHECK(sct_link_send(&l, pkt, sizeof(pkt)) && !sct_tap_waiting(&t) && lk_bulks == bulks + 1 &&
	      lk_sends == sends + 1);
	// None come: the send goes once the drain's limit has passed
	sct_link_poll(&l);
	lk_len = lk_pos = 0;
	lk_tick = true;
	sends = lk_sends;
	CHECK(sct_tap_waiting(&t) && sct_link_send(&l, pkt, sizeof(pkt)) && lk_sends == sends + 1);
	lk_tick = false;
}

// The slipped framing: the chip's made-up answer (READ, ACK 0x0F) moves the framing back once; the answers already
// on their way don't move it again for SCT_LINK_REALIGN_HOLD_MS. Other answers never do
static void link_feed(sct_link_t *l, const uint8_t *p, uint16_t n)
{
	memcpy(lk_chip, p, n);
	lk_len = n;
	lk_pos = 0;
	sct_link_poll(l);
}

static void test_link_realign(void)
{
	static const sct_host_t h = { .write = lk_write, .read = lk_read, .now_ms = lk_now_ms_t, .realign = lk_realign };
	static const sct_host_t h_word = { .write = lk_write, .read = lk_read, .now_ms = lk_now_ms_t };
	static sct_rx_t lrx;
	sct_link_t l = { .host = &h, .rx = &lrx, .now_us = lk_now_us, .packet = lk_packet };
	static const uint8_t slip[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x20, 0x17, 0x0F };
	static const uint8_t nak[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x20, 0x17, 0x06 };
	static const uint8_t ctl[8] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x17, 0x0F };

	sct_rx_reset(&lrx);
	lk_take = true;
	lk_realigns = 0;
	lk_ms = 1000;
	link_feed(&l, nak, sizeof(nak));
	link_feed(&l, ctl, sizeof(ctl));
	CHECK(lk_realigns == 0);
	link_feed(&l, slip, sizeof(slip));
	CHECK(lk_realigns == 1 && l.realigns == 1);
	lk_ms += SCT_LINK_REALIGN_HOLD_MS - 1u;
	link_feed(&l, slip, sizeof(slip));
	CHECK(lk_realigns == 1);
	lk_ms += 1u;
	link_feed(&l, slip, sizeof(slip));
	CHECK(lk_realigns == 2 && l.realigns == 2);

	// A word-wide link has no realign
	sct_link_t lw = { .host = &h_word, .rx = &lrx, .now_us = lk_now_us, .packet = lk_packet };
	link_feed(&lw, slip, sizeof(slip));
	CHECK(lk_realigns == 2 && lw.realigns == 0);
}

// The voice set-up after the boot: CODEC_SELECT, VOCODER_SEL, the control fields, then the codec writes, each waiting
// for its answer
static void test_voice(void)
{
	static uint8_t block[SCT_BOOT_BLOCK_BYTES];
	static const sct_codec_write_t w[] = { { 1, 0x12, 0x08 }, { 0, 0x56, 0xA0 } };
	static const uint8_t spk[2] = { 0x05, 0x46 };
	static const uint8_t mic[2] = { 0x07, 0xD0 };
	static const sct_field_t f[] = { { SCT_F_DIGI_SPK_GAIN, 2, spk }, { SCT_F_DIGI_MIC_GAIN, 2, mic } };
	sct_voice_t v = { .codec = 1, .vocoder = 4, .fields = f, .field_count = 2,
			  .codec_writes = w, .codec_count = 2 };
	sct_rx_t rx;
	sct_host_t h = { .write = b_write, .read = b_read, .reset = b_reset, .delay_ms = b_delay, .now_ms = b_now,
			 .boot = SCT_BOOT_BLOCK, .boot_block = block, .voice = &v };

	memset(&rx, 0, sizeof(rx));
	memset(&bus, 0, sizeof(bus));
	bus.answer_block = SCT_ACK_RESET_READY;
	bus.voice = true;
	bus.refuse_id = -1;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_OK);
	CHECK(bus.nlog == 6);
	static const uint8_t cs[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x2D, 0x01 };
	static const uint8_t vs[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x10, 0x04 };
	static const uint8_t f1[] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x00, 0x69, 0x05, 0x46, 0x00 };
	static const uint8_t f2[] = { 0x84, 0xA9, 0x61, 0x00, 0x03, 0x00, 0x68, 0x07, 0xD0, 0x00 };
	// The codec writes in the six-byte TLV320AIC3204 layout: a radio refused the three-byte one with ACK 0x05
	static const uint8_t c1[] = { 0x84, 0xA9, 0x61, 0x00, 0x06, 0x40, 0x00, 0x01, 0x12, 0x08, 0x00, 0x00 };
	static const uint8_t c2[] = { 0x84, 0xA9, 0x61, 0x00, 0x06, 0x40, 0x00, 0x00, 0x56, 0xA0, 0x00, 0x00 };
	CHECK(memcmp(bus.log[0], cs, sizeof(cs)) == 0);
	CHECK(memcmp(bus.log[1], vs, sizeof(vs)) == 0);
	CHECK(memcmp(bus.log[2], f1, sizeof(f1)) == 0);
	CHECK(memcmp(bus.log[3], f2, sizeof(f2)) == 0);
	CHECK(memcmp(bus.log[4], c1, sizeof(c1)) == 0);
	CHECK(memcmp(bus.log[5], c2, sizeof(c2)) == 0);

	// ACK 0x06 is the manual's "error in processing field": the step fails
	bus.nlog = 0;
	bus.processing = true;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_NO_VOICE && bus.nlog == 1);
	bus.processing = false;

	// A refused field ends the set-up there; one unanswered waits its 200 ms
	bus.nlog = 0;
	bus.refuse_id = SCT_F_DIGI_SPK_GAIN;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_NO_VOICE && bus.nlog == 3);
	bus.nlog = 0;
	bus.refuse_id = SCT_F_DIGI_MIC_GAIN;
	bus.mute_id = true;
	bus.now = 0;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_NO_VOICE && bus.nlog == 4);
	CHECK(bus.now >= 200 && bus.now < 210);
	bus.mute_id = false;

	// A field of the wrong length is not sent and fails the set-up
	static const sct_field_t bad[] = { { SCT_F_DIGI_SPK_GAIN, 1, spk } };
	v.fields = bad;
	v.field_count = 1;
	bus.nlog = 0;
	bus.refuse_id = -1;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_NO_VOICE && bus.nlog == 2);
	v.fields = f;
	v.field_count = 2;

	// A refused vocoder ends the set-up there
	bus.nlog = 0;
	bus.refuse_id = SCT_F_VOCODER_SEL;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_NO_VOICE);
	CHECK(bus.nlog == 2);

	// An unanswered codec write: the wait ends after its 200 ms
	bus.nlog = 0;
	bus.refuse_id = SCT_TYPE_CODEC;
	bus.mute_id = true;
	bus.now = 0;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_NO_VOICE);
	CHECK(bus.nlog == 5 && bus.now >= 200 && bus.now < 210);

	// The internal codec's writes (reg, value): before VOCODER_SEL and after the fields, two-byte bodies
	static const uint8_t ib[][2] = { { 0x0B, 0x02 } }, ia[][2] = { { 0x0F, 0x90 } };
	sct_voice_t vi = { .codec = 4, .int_codec = ib, .int_codec_count = 1, .vocoder = 4, .fields = f, .field_count = 2,
			   .int_codec_after = ia, .int_codec_after_count = 1 };
	h.voice = &vi;
	bus.nlog = 0;
	bus.refuse_id = -1;
	bus.mute_id = false;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_OK && bus.nlog == 6);
	static const uint8_t i1[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x40, 0x0B, 0x02 };
	static const uint8_t i2[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x40, 0x0F, 0x90 };
	CHECK(memcmp(bus.log[1], i1, sizeof(i1)) == 0 && bus.log[2][6] == SCT_F_VOCODER_SEL);
	CHECK(memcmp(bus.log[5], i2, sizeof(i2)) == 0);
	h.voice = &v;

	// Zero selections and no writes: nothing but the boot
	sct_voice_t none = { 0 };
	h.voice = &none;
	bus.nlog = 0;
	bus.refuse_id = -1;
	bus.mute_id = false;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_OK && bus.nlog == 0);

	// A failed boot sends no set-up
	h.voice = &v;
	bus.answer_block = SCT_ACK_OK;
	CHECK(sct_host_boot(&h, &rx, 1000) == SCT_BOOT_NO_APP && bus.nlog == 0);
}

// --- The DMR engine, on a fake chip ---

#define SENT_MAX 128
static struct {
	uint8_t pkt[SCT_RX_MAX];
	uint16_t len;
} sent[SENT_MAX];
static int nsent;

static bool wm_silent;	// the fake chip answers WORK_MODE transmit as tx_begin returns, unless silent
static uint32_t fake_now;	// the time of the test's last call in
#define sct_dmr_poll(t) (fake_now = (t), (sct_dmr_poll)(fake_now))


static bool bus_down;	// the bus refuses every packet (a chip that stopped answering at the start's packets)

static int bus_refuses = -1;	// ... or this one, however often it comes
static int bus_refuse_aux = -1;	// ... or the next tx_aux packet with this raw value
static bool bus_hold_aux;	// ... or every tx_aux packet until a frame went

static bool d_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	if (bus_down || nsent == bus_refuses)
		return false;
	for (int j = 0; (bus_refuse_aux >= 0 || bus_hold_aux) && j + 4 < len; j++)
		if (buf[j] == 0x3F && (bus_hold_aux || (buf[j + 1] << 8 | buf[j + 2]) == bus_refuse_aux)) {
			bus_refuse_aux = -1;
			return false;
		}
	if (len > 6 && buf[6] == SCT_F_DATA_FRAME)
		bus_hold_aux = false;
	if (nsent < SENT_MAX) {
		memcpy(sent[nsent].pkt, buf, len);
		sent[nsent].len = len;
	}
	nsent++;
	return true;
}

#define EV_MAX 64
static dmr_event_t evs[EV_MAX];
static dmr_burst_t ev_bursts[EV_MAX];
static int nev;
static bool keep_ticks;		// slot ticks are recorded only for the test that looks at them

static void on_event(const dmr_event_t *ev, void *ctx)
{
	if (ev->kind == DMR_EV_SLOT_TICK && !keep_ticks)
		return;
	if (nev < EV_MAX) {
		evs[nev] = *ev;
		if (ev->burst != NULL)
			ev_bursts[nev] = *ev->burst;
	}
	nev++;
}

static int count_ev(uint8_t kind)
{
	int c = 0;

	for (int i = 0; i < nev && i < EV_MAX; i++)
		c += evs[i].kind == kind;
	return c;
}

// The value of field id in sent packet i, NULL if absent
static const uint8_t *sent_field(int i, uint8_t want, uint8_t *len)
{
	sct_fields_t it;
	uint8_t id, n;
	const uint8_t *d;
	bool ack;

	if (i >= nsent || !sct_fields_begin(&it, sent[i].pkt, sent[i].len, false))
		return NULL;
	it.type |= SCT_TYPE_READ;	// what we send has full fields, never write answers
	while (sct_fields_next(&it, &id, &d, &n, &ack))
		if (id == want) {
			if (len != NULL)
				*len = n;
			return d;
		}
	return NULL;
}

static int frames_sent(void)
{
	int c = 0;

	for (int i = 0; i < nsent && i < SENT_MAX; i++)
		c += sent_field(i, SCT_F_DATA_FRAME, NULL) != NULL;
	return c;
}

static void chip_packet(const uint8_t *body, uint8_t n, uint8_t type, uint32_t now)
{
	uint8_t p[SCT_PKT_MAX] = { 0x84, 0xA9, 0x61, 0x00, n, type };

	memcpy(&p[6], body, n);
	fake_now = now;
	sct_dmr_packet(p, (uint16_t)(6 + n), now);
}

static bool tx_begin_answered(dmr_timing_t timing, int8_t ts, dmr_access_t access)
{
	static const uint8_t a[] = { SCT_F_WORK_MODE, SCT_ACK_OK };
	bool r = sct_dmr_modem.tx_begin(timing, ts, access);

	if (r && !wm_silent)
		chip_packet(a, sizeof(a), SCT_TYPE_CONTROL, fake_now);
	return r;
}

static void frame_ok(uint32_t now)
{
	static const uint8_t a[] = { 0x43, 0x00 };

	chip_packet(a, 2, SCT_TYPE_DMR, now);
}

static void far_done(uint32_t now)
{
	static const uint8_t a[] = { 0x17, SCT_ACK_FAR_DONE };

	chip_packet(a, 2, 0x20, now);
}

static int lock_depth, lock_max;

static void d_lock(void *ctx)
{
	if (++lock_depth > lock_max)
		lock_max = lock_depth;
}

static void d_unlock(void *ctx)
{
	lock_depth--;
}

static bool booted = true;

static bool d_ready(void *ctx)
{
	return booted;
}

static const sct_dmr_port_t port = { .send = d_send, .call_option = { 0x42, 0x00, 0x31, 0x07, 0x00 },
				     .ready = d_ready, .lock = d_lock, .unlock = d_unlock };
static const hal_dmr_modem_t *m = &sct_dmr_modem;

static void start(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };

	sct_dmr_init(&port);
	nsent = nev = 0;
	fake_now = 0;
	CHECK(m->start(&cfg, on_event, NULL));
}

static dmr_tx_burst_t burst(uint8_t kind, uint8_t index, uint8_t len)
{
	dmr_tx_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = kind;
	b.voice_index = index;
	b.len = len;
	for (int i = 0; i < len; i++)
		b.payload[i] = (uint8_t)(0x10 + i);
	return b;
}

static void answer_start(uint32_t now);

static void test_dmr_start(void)
{
	uint8_t n;
	const uint8_t *d;

	start();
	CHECK(nsent == 4);
	d = sent_field(0, SCT_F_PROCESS_MODE, NULL);
	CHECK(d != NULL && d[0] == 0x02);
	d = sent_field(1, SCT_F_DMR_CC, NULL);
	CHECK(d != NULL && d[0] == 2);
	d = sent_field(1, SCT_F_DMR_OWN_ID, &n);
	CHECK(d != NULL && n == 4 && d[0] == 0x01 && d[3] == 0x67);
	// Byte 0's traffic mode and byte 3's report of failed frames are the engine's; the rest is the board's
	d = sent_field(1, SCT_F_DMR_CALL_OPTION, &n);
	CHECK(d != NULL && n == 5 && d[0] == 0x41 && d[1] == 0x00 && d[2] == 0x31 && d[3] == 0x27 && d[4] == 0x00);
	d = sent_field(0, SCT_F_REPORT_FIELD, NULL);
	CHECK(d != NULL && d[0] == 0xE1);
	CHECK(sent_field(1, SCT_F_DMR_OFFSET, NULL) == NULL && sent_field(0, SCT_F_MODOUT_CONFIG, NULL) == NULL);
	CHECK(sent[0].pkt[5] == SCT_TYPE_CONTROL && sent[1].pkt[5] == SCT_TYPE_DMR);
	d = sent_field(2, SCT_F_WORK_MODE, NULL);
	CHECK(d != NULL && d[0] == 1);
	d = sent_field(3, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 0);	// direct mode: slot number 0

	m->rx_lock_slot(2);
	d = sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 0);

	// A repeater channel: both slots until the stack locks one
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };

	sct_dmr_init(&port);
	nsent = 0;
	CHECK(m->start(&rmo, on_event, NULL));
	d = sent_field(3, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 3);
	// A lock before the chip answered the start waits for that answer: a second DMR_CALL_SLOT would be refused
	int before = nsent;
	m->rx_lock_slot(2);
	CHECK(nsent == before);
	answer_start(10);
	d = sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(nsent == before + 1 && d != NULL && d[0] == 2);
	m->rx_lock_slot(1);
	d = sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(nsent == before + 2 && d != NULL && d[0] == 1);
	m->rx_lock_slot(2);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	d = sent_field(nsent - 2, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 0x82);
	m->tx_abort();
}

// call_option_at_boot: the board sends DMR_CALL_OPTION itself, so the engine never does, in no start, configuration
// or start after a boot (the chip would drop the whole packet)
static void test_call_option_at_boot(void)
{
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	sct_dmr_port_t p = port;

	p.call_option_at_boot = true;
	sct_dmr_init(&p);
	nsent = 0;
	CHECK(m->start(&rmo, on_event, NULL));
	CHECK(sent_field(1, SCT_F_DMR_CALL_OPTION, NULL) == NULL && sent_field(1, SCT_F_DMR_CC, NULL) != NULL);
	answer_start(10);
	nsent = 0;
	CHECK(m->start(&rmo, on_event, NULL));
	CHECK(sent_field(1, SCT_F_DMR_CALL_OPTION, NULL) == NULL && sent_field(1, SCT_F_DMR_CC, NULL) != NULL);
	answer_start(20);
	nsent = 0;
	m->configure(&rmo);
	CHECK(nsent == 1 && sent_field(0, SCT_F_DMR_CALL_OPTION, NULL) == NULL);
	nsent = 0;
	sct_dmr_restarted(true, 3000);
	CHECK(nsent > 1 && sent_field(1, SCT_F_DMR_CALL_OPTION, NULL) == NULL && sent_field(1, SCT_F_DMR_CC, NULL) != NULL);
	m->stop();
	// Without the option: every start carries it
	sct_dmr_init(&port);
	CHECK(m->start(&rmo, on_event, NULL));
	answer_start(10);
	nsent = 0;
	CHECK(m->start(&rmo, on_event, NULL));
	CHECK(sent_field(1, SCT_F_DMR_CALL_OPTION, NULL) != NULL);
	m->stop();
}

// direct_slot: DMR_CALL_SLOT for receive on a direct channel is the port's (0 by default); a repeater channel's is
// the engine's own
static void test_direct_slot(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	sct_dmr_port_t p = port;
	const uint8_t *d;

	p.direct_slot = 3;
	sct_dmr_init(&p);
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	d = sent_field(3, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 3);
	m->stop();
	sct_dmr_init(&p);
	nsent = 0;
	CHECK(m->start(&rmo, on_event, NULL));
	d = sent_field(3, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 3);	// both slots, as without the field: the engine's
	m->stop();
}

static int enters, leaves;
static bool enter_ok = true;

static bool c_enter(void *ctx)
{
	(void)ctx;
	enters++;
	return enter_ok;
}

static void c_leave(void *ctx)
{
	(void)ctx;
	leaves++;
}

// enter before the engine's first packet of each use of the chip, leave once none is left; one pair per use, and
// enter again after a chip boot. A refused enter fails the start with nothing sent
static void test_enter_leave(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	sct_dmr_port_t p = port;
	uint8_t f[9];

	p.enter = c_enter;
	p.leave = c_leave;
	enters = leaves = 0;
	enter_ok = true;
	sct_dmr_init(&p);
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(enters == 1 && leaves == 0 && nsent > 0);
	answer_start(10);
	CHECK(m->start(&cfg, on_event, NULL));		// a channel change: still the same use
	CHECK(enters == 1 && leaves == 0);
	sct_dmr_restarted(true, 3000);			// the chip back in the board's mode: entered again
	CHECK(enters == 2 && leaves == 0);
	// The chip boots again but the port refuses enter: nothing is sent and the mode fault is raised, yet DMR still
	// counts as started. The next boot, with enter working, then starts DMR on the chip
	sct_health_t h;

	enter_ok = false;
	nsent = 0;
	sct_dmr_restarted(true, 4000);
	sct_dmr_get_health(&h);
	CHECK(nsent == 0 && h.fault == SCT_FAULT_MODE && h.faults == 1);
	CHECK(enters == 3 && leaves == 0);		// the refused enter left nothing to leave
	enter_ok = true;
	sct_dmr_restarted(true, 5000);
	CHECK(nsent > 0 && enters == 4);
	sct_dmr_get_health(&h);
	CHECK(h.fault == SCT_FAULT_MODE);		// stays until the chip answers the start
	answer_start(10);
	sct_dmr_get_health(&h);
	CHECK(h.fault == SCT_FAULT_NONE);
	m->stop();
	CHECK(enters == 4 && leaves == 1);
	m->stop();
	CHECK(leaves == 1);				// nothing left to leave
	CHECK(m->rec_begin());
	CHECK(enters == 5 && leaves == 1);
	m->rec_end();
	CHECK(leaves == 2);
	CHECK(m->play_begin());
	CHECK(enters == 6);
	memset(f, 0x11, sizeof(f));
	m->play_frame(f);
	sct_dmr_poll(60000);
	m->play_end();
	for (uint32_t ms = 60000; ms < 60400; ms++)	// the drain
		sct_dmr_poll(ms);
	CHECK(leaves == 3);
	enter_ok = false;
	nsent = 0;
	CHECK(!m->start(&cfg, on_event, NULL) && nsent == 0);
	CHECK(!m->rec_begin() && !m->play_begin() && nsent == 0);
	CHECK(leaves == 3);				// never entered, so never left
	enter_ok = true;
	// A ring session across a chip boot: entered again before its fields go to the chip, and left at its end
	enters = leaves = 0;
	CHECK(sct_dmr_raw_rx(true, 1));
	CHECK(enters == 1 && leaves == 0);
	sct_dmr_restarted(true, 4000);
	CHECK(enters == 2 && leaves == 0);
	CHECK(sct_dmr_raw_rx(false, 0));
	CHECK(leaves == 1);
	sct_dmr_init(&port);
}

static void test_dmr_voice_tx(void)
{
	const uint8_t *d;
	uint8_t n;
	uint32_t t = 1000;

	start();
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 2, DMR_ACCESS_IMPOLITE));
	CHECK(m->is_transmitting());
	d = sent_field(nsent - 1, SCT_F_WORK_MODE, NULL);
	CHECK(d != NULL && d[0] == 2);
	d = sent_field(nsent - 2, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 0x80);	// direct mode: slot number 0

	sct_dmr_poll(t);
	dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	CHECK(m->tx_queue(&b));
	for (int i = 0; i < 6; i++) {
		b = burst(DMR_BURST_VOICE, (uint8_t)i, 27);
		CHECK(m->tx_queue(&b));
	}
	CHECK(m->tx_queue_space() == 8 - 6);	// the header went at once
	CHECK(frames_sent() == 1);
	d = sent_field(nsent - 1, SCT_F_DATA_FRAME, &n);
	CHECK(d != NULL && d[0] == DMR_BURST_VOICE_LC_HEADER && d[1] == 9 && n == 11 && d[2] == 0x10);

	// Nothing more until the chip takes it
	sct_dmr_poll(t + 20);
	CHECK(frames_sent() == 1);
	frame_ok(t + 20);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 1);

	// The first voice burst carries the LC for the embedded signaling, a slot after the header
	sct_dmr_poll(t + 59);
	CHECK(frames_sent() == 1);
	sct_dmr_poll(t + 60);
	CHECK(frames_sent() == 2);
	d = sent_field(nsent - 1, SCT_F_DATA_FRAME, &n);
	CHECK(d != NULL && d[0] == SCT_PROP_VOICE_LC && d[1] == 9 && d[2] == 0x10);
	frame_ok(t + 70);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 2);

	// The other five are the chip's: taken one per slot, no frames
	t += 60;
	for (int i = 1; i <= 5; i++)
		sct_dmr_poll(t + 60u * (uint32_t)i);
	CHECK(frames_sent() == 2);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 7);
	CHECK(m->tx_queue_space() == 8);

	// A new embedded LC goes at the next burst A
	static const uint8_t lc2[9] = { 0, 0, 0, 0, 0, 9, 0, 0, 7 };
	m->set_embedded_lc(lc2);
	t += 360;
	b = burst(DMR_BURST_VOICE, 0, 27);
	CHECK(m->tx_queue(&b));
	sct_dmr_poll(t);
	CHECK(frames_sent() == 3);
	d = sent_field(nsent - 1, SCT_F_DATA_FRAME, NULL);
	CHECK(d != NULL && d[0] == SCT_PROP_VOICE_LC && d[10] == 7);
	frame_ok(t);

	// Terminator, end: TX_DONE when the chip says the far end has it
	t += 60;
	b = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
	CHECK(m->tx_queue(&b));
	m->tx_end();
	sct_dmr_poll(t);
	CHECK(frames_sent() == 4);
	d = sent_field(nsent - 1, SCT_F_DATA_FRAME, NULL);
	CHECK(d != NULL && d[0] == DMR_BURST_TERMINATOR_LC);
	frame_ok(t + 5);
	CHECK(count_ev(DMR_EV_TX_DONE) == 0);
	CHECK(!m->tx_queue(&b));	// draining: nothing more
	far_done(t + 300);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);
	CHECK(!m->is_transmitting());
	d = sent_field(nsent - 2, SCT_F_WORK_MODE, NULL);
	CHECK(d != NULL && d[0] == 1);
	sct_dmr_stats_t st;
	sct_dmr_get_stats(&st);
	CHECK(st.tx_frames == 4 && st.tx_acks == 4 && st.tx_paced == 5 && st.tx_timeouts == 0);
}

static void test_dmr_data_tx(void)
{
	const uint8_t *d;
	uint8_t n;
	uint32_t t = 5000;

	start();
	sct_dmr_poll(t);
	CHECK(tx_begin_answered(DMR_TIMING_ASAP, 1, DMR_ACCESS_IMPOLITE));
	// Payloads come with their CRC (12 bytes); the chip gets the information bits only
	dmr_tx_burst_t b = burst(DMR_BURST_DATA_HEADER, 0, 12);
	b.host_crc = true;
	CHECK(m->tx_queue(&b));
	b = burst(DMR_BURST_RATE_34_DATA, 0, 18);
	CHECK(m->tx_queue(&b));
	b = burst(DMR_BURST_RATE_1_DATA, 0, 24);
	CHECK(m->tx_queue(&b));
	b = burst(DMR_BURST_USBD, 0, 12);	// no frame type for it: dropped
	CHECK(m->tx_queue(&b));
	b = burst(DMR_BURST_CSBK, 0, 8);	// short: dropped
	CHECK(m->tx_queue(&b));
	m->tx_end();
	d = sent_field(nsent - 1, SCT_F_DATA_FRAME, &n);
	CHECK(d != NULL && d[0] == DMR_BURST_DATA_HEADER && d[1] == 10 && n == 12);

	// Unanswered: the next goes a slot later anyway
	sct_dmr_poll(t + SCT_DMR_SLOT_MS - 1);
	CHECK(frames_sent() == 1);
	sct_dmr_poll(t + SCT_DMR_SLOT_MS);
	CHECK(frames_sent() == 2);
	d = sent_field(nsent - 1, SCT_F_DATA_FRAME, &n);
	CHECK(d != NULL && d[0] == DMR_BURST_RATE_34_DATA && d[1] == 18);

	// A refusal frees the slot at once
	t += SCT_DMR_SLOT_MS;
	static const uint8_t nak[] = { 0x43, SCT_ACK_LENGTH };
	chip_packet(nak, 2, SCT_TYPE_DMR, t + 10);
	sct_dmr_poll(t + 10);
	CHECK(frames_sent() == 3);
	d = sent_field(nsent - 1, SCT_F_DATA_FRAME, &n);
	CHECK(d != NULL && d[0] == DMR_BURST_RATE_1_DATA && d[1] == 24);
	frame_ok(t + 20);
	sct_dmr_poll(t + 100);
	CHECK(frames_sent() == 3);

	// No far-end answer: TX_DONE anyway after the wait
	CHECK(count_ev(DMR_EV_TX_DONE) == 0);
	sct_dmr_poll(t + 100 + SCT_DMR_DONE_MS);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);

	sct_dmr_stats_t st;
	sct_dmr_get_stats(&st);
	CHECK(st.tx_timeouts == 1 && st.naks == 1 && st.last_nak == SCT_ACK_LENGTH);

	// tx_abort: back to receive, no TX_DONE
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	b = burst(DMR_BURST_CSBK, 0, 12);
	CHECK(m->tx_queue(&b));
	int before = nsent;
	m->tx_abort();
	CHECK(!m->is_transmitting());
	CHECK(nsent == before + 2 && sent_field(nsent - 2, SCT_F_WORK_MODE, NULL)[0] == 1);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);
}

// A call up to its voice: the LC header, the PI header if any, each answered, then a voice burst queued, due at *t + 60.
// Returns where the packets after the last header start
static int voice_queued(uint32_t *t, const dmr_tx_burst_t *pi)
{
	dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);

	*t += 1000;
	sct_dmr_poll(*t);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(m->tx_queue(&b));
	CHECK(pi == NULL || m->tx_queue(pi));
	b = burst(DMR_BURST_VOICE, 0, 27);
	CHECK(m->tx_queue(&b));
	if (pi != NULL) {
		frame_ok(*t + 10);
		*t += 60;
		sct_dmr_poll(*t);
	}
	int first = nsent;

	frame_ok(*t + 10);
	return first;
}

static bool is_burst_f(int i, uint8_t info)
{
	uint8_t n;
	const uint8_t *d = sent_field(i, SCT_F_DATA_FRAME, &n);

	return d != NULL && n == 4 && d[0] == SCT_PROP_BURST_F && d[1] == 2 && d[2] == 0x00 && d[3] == info;
}

// The voice starts in its slot, 60 ms after the last header, as the packet after n others from first on
static void check_voice_start(uint32_t t, int first, int n)
{
	sct_dmr_poll(t + 59);
	CHECK(nsent == first + n);
	sct_dmr_poll(t + 60);
	const uint8_t *d = sent_field(nsent - 1, SCT_F_DATA_FRAME, NULL);

	CHECK(nsent == first + n + 1 && d != NULL && d[0] == SCT_PROP_VOICE_LC);
}

// Voice burst F's embedded field: after a PI header its info bits go to the chip once the header is answered, as a packet
// with no slot of its own. A chip that refuses it, stays silent or answers late still sends the call
static void test_dmr_burst_f(void)
{
	static const uint8_t refused[] = { 0x43, SCT_ACK_FIELD_ERROR };
	const uint8_t key1 = 0x0D;	// key ID 1 << 3 | 5
	dmr_tx_burst_t pi = burst(DMR_BURST_PI_HEADER, 0, 12), v = burst(DMR_BURST_VOICE, 0, 27);
	uint32_t t = 9000;

	pi.payload[0] = 0x25;
	pi.payload[1] = 0x10;
	pi.payload[2] = 1;
	start();
	int before = nsent, i = voice_queued(&t, &pi), ahead = i - before;
	CHECK(nsent == i + 1 && is_burst_f(i, key1));
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 2);
	frame_ok(t + 12);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 2);	// no burst: no slot
	check_voice_start(t, i, 1);
	frame_ok(t + 70);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 3);
	m->tx_abort();

	// The next call without a PI header clears it on the chip, and the one after sends nothing more
	i = voice_queued(&t, NULL);
	CHECK(nsent == i + 1 && is_burst_f(i, 0));
	frame_ok(t + 12);
	check_voice_start(t, i, 1);
	m->tx_abort();
	i = voice_queued(&t, NULL);
	check_voice_start(t, i, 0);
	m->tx_abort();

	// The link doesn't take the field: the next poll sends it, before the voice
	bus_refuses = nsent + ahead;
	i = voice_queued(&t, &pi);
	CHECK(i == bus_refuses);
	sct_dmr_poll(t + 11);
	sct_dmr_poll(t + 61);
	CHECK(nsent == i);
	bus_refuses = -1;
	t += 60;
	sct_dmr_poll(t + 2);
	CHECK(nsent == i + 1 && is_burst_f(i, key1));
	frame_ok(t + 12);
	sct_dmr_poll(t + 13);
	CHECK(nsent == i + 2 && sent_field(i + 1, SCT_F_DATA_FRAME, NULL)[0] == SCT_PROP_VOICE_LC);
	m->tx_abort();
	i = voice_queued(&t, NULL);
	frame_ok(t + 12);
	check_voice_start(t, i, 1);
	m->tx_abort();

	// Refused: the chip still has what it had, so the clear call after it has nothing to clear
	i = voice_queued(&t, &pi);
	chip_packet(refused, 2, SCT_TYPE_DMR, t + 12);
	check_voice_start(t, i, 1);
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 0 && m->is_transmitting());
	m->tx_abort();
	i = voice_queued(&t, NULL);
	check_voice_start(t, i, 0);
	m->tx_abort();

	// Refused only once the voice has started: the refusal is the field's, not the voice start's
	i = voice_queued(&t, &pi);
	check_voice_start(t, i, 1);
	int slots = count_ev(DMR_EV_TX_SLOT_STARTED);

	chip_packet(refused, 2, SCT_TYPE_DMR, t + 62);
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 0 && m->is_transmitting());
	frame_ok(t + 64);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == slots + 1);
	m->tx_abort();

	// That refusal could have been the voice start's, so the chip may have the key: the next clear call clears it. An
	// answer as late to the clearing packet proves nothing either, one in time does
	i = voice_queued(&t, NULL);
	CHECK(nsent == i + 1 && is_burst_f(i, 0));
	check_voice_start(t, i, 1);
	frame_ok(t + 62);
	m->tx_abort();
	i = voice_queued(&t, NULL);
	CHECK(nsent == i + 1 && is_burst_f(i, 0));
	frame_ok(t + 12);
	check_voice_start(t, i, 1);
	m->tx_abort();
	i = voice_queued(&t, NULL);
	check_voice_start(t, i, 0);
	m->tx_abort();

	// Never answered: the next transmission's first answer is its header's, not the field's
	i = voice_queued(&t, &pi);
	check_voice_start(t, i, 1);
	m->tx_abort();
	slots = count_ev(DMR_EV_TX_SLOT_STARTED);
	i = voice_queued(&t, NULL);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == slots + 1 && nsent == i + 1 && is_burst_f(i, 0));
	m->tx_abort();

	// The link slipped with the voice start out: that frame is lost too, and the call ends
	static const uint8_t slip[] = { SCT_F_ACK, SCT_ACK_SLIPPED };

	i = voice_queued(&t, &pi);
	check_voice_start(t, i, 1);
	chip_packet(slip, 2, SCT_TYPE_CONTROL, t + 64);
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 1 && !m->is_transmitting());
	start();
	slots = 0;

	// Accepted late, then the voice start refused: that one still ends the call
	i = voice_queued(&t, &pi);
	check_voice_start(t, i, 1);
	frame_ok(t + 62);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == slots + 2 && m->is_transmitting());
	chip_packet(refused, 2, SCT_TYPE_DMR, t + 64);
	CHECK(count_ev(DMR_EV_TX_REJECTED) == 1 && !m->is_transmitting());

	// The chip holds the key: a transmission that starts with voice, no header, clears it too
	t += 1000;
	sct_dmr_poll(t);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	i = nsent;
	CHECK(m->tx_queue(&v));
	CHECK(nsent == i + 1 && is_burst_f(i, 0));
	m->tx_abort();
}

// A PI header goes as its 10 information octets, as a CSBK does: the chip adds the CRC and refuses 9 (NAK 06)
static void test_dmr_pi_header_tx(void)
{
	const uint8_t *d;
	uint8_t n;

	start();
	sct_dmr_poll(5000);
	CHECK(tx_begin_answered(DMR_TIMING_ASAP, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t b = burst(DMR_BURST_PI_HEADER, 0, 12);
	CHECK(m->tx_queue(&b));
	d = sent_field(nsent - 1, SCT_F_DATA_FRAME, &n);
	CHECK(d != NULL && d[0] == DMR_BURST_PI_HEADER && d[1] == 10 && n == 12);
	m->tx_abort();
}

// A chip that answers no frame with `43 00`, only with ACK 0x0A once its frames are on the air (two slots after the
// send or later, and once for frames sent back to back): the frames still go a slot apart, and the transmission ends
// on the 0x0A after the last one
static void test_dmr_tx_answer_on_air(void)
{
	uint32_t t = 9000;

	start();
	sct_dmr_poll(t);
	CHECK(tx_begin_answered(DMR_TIMING_ASAP, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	for (int i = 0; i < 3; i++)
		CHECK(m->tx_queue(&b));
	b = burst(DMR_BURST_VOICE, 0, 27);
	CHECK(m->tx_queue(&b));
	CHECK(frames_sent() == 1);
	for (uint32_t ms = 1; ms <= 180; ms++) {
		sct_dmr_poll(t + ms);
		CHECK(frames_sent() == 1 + (int)(ms / SCT_DMR_SLOT_MS));	// headers, then the voice LC, a slot apart
	}
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 3);

	// The terminator; a 0x0A within a slot of it is an earlier frame's and doesn't end the transmission
	t += 240;
	b = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
	CHECK(m->tx_queue(&b));
	m->tx_end();
	sct_dmr_poll(t);
	CHECK(frames_sent() == 5);
	far_done(t + 20);
	sct_dmr_poll(t + 20);
	CHECK(count_ev(DMR_EV_TX_DONE) == 0);
	// The terminator's own, two slots on: done then, not SCT_DMR_DONE_MS later
	sct_dmr_poll(t + 60);
	far_done(t + 120);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);
	CHECK(!m->is_transmitting());
	sct_dmr_stats_t st;
	sct_dmr_get_stats(&st);
	CHECK(st.tx_frames == 5 && st.tx_paced == 0);
}

// A board's options: its call option and report bits, more start fields, and a codec write each way around a
// transmission (a radio's values)
static const uint8_t t_modout[5] = { 0x00, 0x10, 0x00, 0x00, 0x00 };
static const uint8_t t_offset[8] = { 0x00, 0x82, 0x02, 0xD0, 0x02, 0xD0, 0x02, 0xD0 };
static const uint8_t t_sq[12] = { 0x00, 0x02, 0x00, 0x3C, 0x17, 0x70, 0x15, 0x7C, 0x17, 0x70, 0x15, 0x7C };
static const uint8_t t_demod[2] = { 0x00, 0x00 };
static const sct_field_t t_fields[] = {
	{ SCT_F_MODOUT_CONFIG, 5, t_modout },
	{ SCT_F_DMR_OFFSET, 8, t_offset },
	{ SCT_F_SQ_LEVEL, 12, t_sq },
	{ SCT_F_DEMOD_GAIN, 2, t_demod },
};
static const sct_codec_write_t t_mute = { 1, 0x10, 0x40 };
static const sct_codec_write_t t_unmute = { 1, 0x10, 0x08 };
static const sct_dmr_port_t port_opts = {
	.send = d_send, .call_option = { 0x41, 0x40, 0x42, 0x47, 0x08 }, .report_field = 0xFF,
	.start_fields = t_fields, .start_count = 4, .codec_tx = &t_mute, .codec_rx = &t_unmute,
	.ready = d_ready, .lock = d_lock, .unlock = d_unlock,
};

static bool is_codec(int i, const sct_codec_write_t *w)
{
	static const uint8_t hdr[7] = { 0x84, 0xA9, 0x61, 0x00, 0x06, SCT_TYPE_CODEC, 0x00 };

	return i >= 0 && i < nsent && sent[i].len == SCT_CODEC_PKT_BYTES && memcmp(sent[i].pkt, hdr, 7) == 0 &&
	       sent[i].pkt[7] == w->page && sent[i].pkt[8] == w->reg && sent[i].pkt[9] == w->value &&
	       sent[i].pkt[10] == 0 && sent[i].pkt[11] == 0;
}

static int codec_count(const sct_codec_write_t *w)
{
	int c = 0;

	for (int i = 0; i < nsent && i < SENT_MAX; i++)
		c += is_codec(i, w);
	return c;
}

static void test_dmr_options(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	const uint8_t *d;
	uint8_t n;
	uint32_t t = 2000;

	sct_dmr_init(&port_opts);
	nsent = nev = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(nsent == 4);
	d = sent_field(1, SCT_F_DMR_CALL_OPTION, &n);
	CHECK(d != NULL && n == 5 && d[0] == 0x41 && d[1] == 0x40 && d[2] == 0x42 && d[3] == 0x67 && d[4] == 0x08);
	d = sent_field(0, SCT_F_REPORT_FIELD, NULL);
	CHECK(d != NULL && d[0] == 0xFF);
	d = sent_field(0, SCT_F_MODOUT_CONFIG, &n);
	CHECK(d != NULL && n == 5 && d[0] == 0x00 && d[1] == 0x10);
	d = sent_field(1, SCT_F_DMR_OFFSET, &n);
	CHECK(d != NULL && n == 8 && memcmp(d, t_offset, 8) == 0);
	d = sent_field(0, SCT_F_SQ_LEVEL, &n);
	CHECK(d != NULL && n == 12 && memcmp(d, t_sq, 12) == 0);
	d = sent_field(0, SCT_F_DEMOD_GAIN, &n);
	CHECK(d != NULL && n == 2 && d[0] == 0 && d[1] == 0);
	CHECK(sent[1].pkt[5] == SCT_TYPE_DMR && sent_field(0, SCT_F_CARRIER_READY, NULL) == NULL);
	CHECK(codec_count(&t_mute) == 0 && codec_count(&t_unmute) == 0);

	// The chip's answer to the start: every field's status, all walked
	static const uint8_t a_start[] = { 0x1A, 0, 0x1D, 0, 0x79, 0, 0x77, 0, 0x7E, 0, 0x41, 0, 0x7A, 0, 0x6C, 0,
					   0x1C, 0 };
	sct_dmr_stats_t st0;
	chip_packet(a_start, sizeof(a_start), SCT_TYPE_DMR, t - 10);
	sct_dmr_get_stats(&st0);
	CHECK(st0.rx_bad == 0 && st0.naks == 0);

	// Transmit: the mute goes before WORK_MODE transmit
	sct_dmr_poll(t);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(nsent == 7 && is_codec(4, &t_mute));
	d = sent_field(6, SCT_F_WORK_MODE, NULL);
	CHECK(d != NULL && d[0] == 2);
	dmr_tx_burst_t b = burst(DMR_BURST_CSBK, 0, 12);
	CHECK(m->tx_queue(&b));
	CHECK(frames_sent() == 1);

	// The codec's answers (TYPE 0x40, an ACK_MESSAGE, OK or not) are no frame's answer and no NAK
	static const uint8_t c_ok[] = { 0x17, SCT_ACK_OK };
	static const uint8_t c_err[] = { 0x17, SCT_ACK_UNKNOWN };
	chip_packet(c_ok, 2, SCT_TYPE_CODEC, t + 5);
	chip_packet(c_err, 2, SCT_TYPE_CODEC, t + 6);
	sct_dmr_stats_t st;
	sct_dmr_get_stats(&st);
	CHECK(st.sending && st.tx_acks == 0 && st.naks == 0 && st.tx_timeouts == 0 && st.rx_bad == 0);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 0);
	frame_ok(t + 10);
	CHECK(count_ev(DMR_EV_TX_SLOT_STARTED) == 1);

	// Back to receive: WORK_MODE receive, then the undo
	m->tx_end();
	far_done(t + 100);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);
	d = sent_field(nsent - 3, SCT_F_WORK_MODE, NULL);
	CHECK(d != NULL && d[0] == 1 && is_codec(nsent - 1, &t_unmute));
	CHECK(codec_count(&t_mute) == 1 && codec_count(&t_unmute) == 1);

	// tx_abort and stop undo it too, once
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->tx_abort();
	CHECK(is_codec(nsent - 1, &t_unmute) && codec_count(&t_unmute) == 2);
	m->tx_abort();
	CHECK(codec_count(&t_unmute) == 2);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->stop();
	CHECK(is_codec(nsent - 1, &t_unmute) && codec_count(&t_unmute) == 3);
	m->stop();
	CHECK(codec_count(&t_unmute) == 3 && codec_count(&t_mute) == 3);

	// REPORT_FIELD 0xFF: called and own ID reports with a frame are walked, the frame reported
	CHECK(m->start(&cfg, on_event, NULL));
	nev = 0;
	uint8_t r[32] = { 0x7D, 0x00, 0x00, 0x00, 0x09, 0x7E, 0x01, 0x23, 0x45, 0x67,
			  0x43, DMR_BURST_CSBK, 10, 0xBD, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00, 0x02, 0x03 };
	chip_packet(r, 23, 0x30, t + 500);
	CHECK(nev == 1 && ev_bursts[0].kind == DMR_BURST_CSBK);
	sct_dmr_get_stats(&st);
	CHECK(st.rx_bad == 0);

	// A port whose codec is the chip's own: the same writes in the internal form, register and value
	sct_dmr_port_t ic = port_opts;
	ic.codec_internal = true;
	sct_dmr_init(&ic);
	CHECK(m->start(&cfg, on_event, NULL));
	chip_packet(a_start, sizeof(a_start), SCT_TYPE_DMR, t + 600);
	sct_dmr_poll(t + 610);
	nsent = 0;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	static const uint8_t i_mute[SCT_INT_CODEC_PKT_BYTES] = { 0x84, 0xA9, 0x61, 0, 2, SCT_TYPE_CODEC, 0x10, 0x40 };
	static const uint8_t i_unmute[SCT_INT_CODEC_PKT_BYTES] = { 0x84, 0xA9, 0x61, 0, 2, SCT_TYPE_CODEC, 0x10, 0x08 };
	int im = -1;
	for (int i = 0; i < nsent; i++)
		if (sent[i].len == SCT_INT_CODEC_PKT_BYTES && memcmp(sent[i].pkt, i_mute, sizeof(i_mute)) == 0)
			im = i;
	CHECK(im >= 0 && codec_count(&t_mute) == 0);
	m->tx_abort();
	CHECK(sent[nsent - 1].len == SCT_INT_CODEC_PKT_BYTES && memcmp(sent[nsent - 1].pkt, i_unmute, sizeof(i_unmute)) == 0);
	m->stop();

	// A start field of the wrong length fails start
	static const sct_field_t bad_field = { SCT_F_DMR_OFFSET, 4, t_offset };
	sct_dmr_port_t bad = port_opts;
	bad.start_fields = &bad_field;
	bad.start_count = 1;
	sct_dmr_init(&bad);
	nsent = 0;
	CHECK(!m->start(&cfg, on_event, NULL) && nsent == 1);

	// A VOCODER_SEL among the start fields goes before PROCESS_MODE (a vocoder change resets the processing mode);
	// the board's other control fields keep their place after REPORT_FIELD
	static const uint8_t voc_dmr = 0x0C;
	static const sct_field_t voc_fields[] = { { 0x2F, 1, &voc_dmr }, { SCT_F_VOCODER_SEL, 1, &voc_dmr } };
	sct_dmr_port_t voc = port_opts;
	voc.start_fields = voc_fields;
	voc.start_count = 2;
	sct_dmr_init(&voc);
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL) && nsent >= 1);
	sct_fields_t it;
	uint8_t id, fn, order[4] = { 0 }, k = 0;
	const uint8_t *fd;
	bool ack;
	CHECK(sct_fields_begin(&it, sent[0].pkt, sent[0].len, false));
	it.type |= SCT_TYPE_READ;
	while (k < 4 && sct_fields_next(&it, &id, &fd, &fn, &ack))
		order[k++] = id;
	CHECK(k == 4 && order[0] == SCT_F_VOCODER_SEL && order[1] == SCT_F_PROCESS_MODE &&
	      order[2] == SCT_F_REPORT_FIELD && order[3] == 0x2F);
	sct_dmr_init(&port_opts);
}

static uint16_t ref_crc(const uint8_t *b, int n)
{
	// Bit by bit, as TS 102 361-1 B.3.7 writes it: shift register, polynomial x^16 + x^12 + x^5 + 1, inverted
	uint16_t r = 0;

	for (int i = 0; i < n * 8; i++) {
		int bit = (b[i / 8] >> (7 - i % 8)) & 1;
		int top = (r >> 15) & 1;

		r = (uint16_t)(r << 1);
		if (top ^ bit)
			r ^= 0x1021;
	}
	return (uint16_t)~r;
}

// A repeater's outbound: the chip reports both slots' frames in turn, each with its slot in PROP bit 7, and
// DMR_SLOT_FOUND only now and then. Each frame goes to the stack in its own slot, and each slot's call has its own
// voice bursts: a TS 2 call starting during a TS 1 call is held on its own and outlives it (HIL: a radio on TS 1
// heard a TS 2 call, a TS 1 call's voice bursts went out in TS 2, and a TS 2 call begun mid TS 1 call came again as
// a late entry once the TS 1 call ended)
static void test_dmr_rx_outbound(void)
{
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };

	start();
	m->configure(&rmo);
	nsent = 0;
	uint8_t hdr1[16] = { SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F,
			     0x52, 0x5C };
	uint8_t idle2[16] = { 0x43, DMR_BURST_IDLE | SCT_PROP_TS2, 12 };
	uint8_t hdr2[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x60, 0x5C };
	uint8_t term2[16] = { 0x43, DMR_BURST_TERMINATOR_LC | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x60, 0x5C };
	uint8_t term1[16] = { 0x43, DMR_BURST_TERMINATOR_LC, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };

	// (after a header the bursts are held SCT_DMR_HDR_HOLD_MS, 210 ms, then A at 90 ms, B and C go together)
	chip_packet(hdr1, 14, 0x30, 100);
	chip_packet(idle2, 15, 0x30, 130);
	sct_dmr_poll(160);
	chip_packet(hdr2, 12, 0x30, 200);
	sct_dmr_poll(250);
	sct_dmr_poll(310);
	sct_dmr_poll(370);
	chip_packet(term1, 12, 0x30, 400);
	sct_dmr_poll(410);
	chip_packet(term2, 12, 0x30, 440);
	sct_dmr_poll(500);
	CHECK(nev == 12);
	static const struct {
		dmr_burst_kind_t kind;
		int8_t ts;
		uint8_t index;
	} want[12] = {
		{ DMR_BURST_VOICE_LC_HEADER, 1, 0 }, { DMR_BURST_IDLE, 2, 0 }, { DMR_BURST_VOICE_LC_HEADER, 2, 0 },
		{ DMR_BURST_VOICE, 1, 0 }, { DMR_BURST_VOICE, 1, 1 }, { DMR_BURST_VOICE, 1, 2 }, { DMR_BURST_VOICE, 1, 3 },
		{ DMR_BURST_TERMINATOR_LC, 1, 0 }, { DMR_BURST_VOICE, 2, 0 }, { DMR_BURST_VOICE, 2, 1 },
		{ DMR_BURST_VOICE, 2, 2 }, { DMR_BURST_TERMINATOR_LC, 2, 0 },
	};
	for (int i = 0; i < 12 && i < nev; i++) {
		const dmr_burst_t *b = &ev_bursts[i];

		CHECK(b->kind == want[i].kind && b->ts == want[i].ts && b->sync == DMR_SYNC_BS);
		if (b->kind == DMR_BURST_VOICE)
			CHECK(b->voice_index == want[i].index);
	}
	CHECK(ev_bursts[2].lc_valid && ev_bursts[2].lc[7] == 0x60);
}

// A call the chip plays on a repeater's outbound ends at a control burst on its own slot (a terminator missed, or a
// lost slot's call under this label): left on, its voice bursts went on for minutes on a control slot that had none.
// A control burst on the other slot leaves it
static void test_dmr_rx_voice_cut_by_control(void)
{
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint8_t hdr1[16] = { SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F,
			     0x52, 0x5C };
	uint8_t csbk2[16] = { 0x43, DMR_BURST_CSBK | SCT_PROP_TS2, 10, 0xBD, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00,
			      0x02, 0x03 };
	uint8_t csbk1[16] = { 0x43, DMR_BURST_CSBK, 10, 0xBD, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00, 0x02, 0x03 };
	int voice = 0;

	start();
	m->configure(&rmo);
	chip_packet(hdr1, 14, 0x30, 100);
	for (uint32_t t = 160; t <= 700; t += 60)
		sct_dmr_poll(t);
	chip_packet(csbk2, 13, 0x30, 730);
	nev = 0;
	for (uint32_t t = 760; t <= 1000; t += 60)
		sct_dmr_poll(t);
	for (int i = 0; i < nev; i++)
		voice += evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].kind == DMR_BURST_VOICE && ev_bursts[i].ts == 1;
	CHECK(voice == 4);	// the other slot's CSBK: the call goes on

	chip_packet(csbk1, 13, 0x30, 1030);
	nev = 0;
	for (uint32_t t = 1060; t <= 2000; t += 60)
		sct_dmr_poll(t);
	voice = 0;
	for (int i = 0; i < nev; i++)
		voice += evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].kind == DMR_BURST_VOICE;
	CHECK(voice == 0);
	m->stop();
}

// A call the chip plays on a repeater's outbound: its voice bursts tick their slot, as frames do, so a sender waiting
// for that slot (a Tier III disconnect mid call) doesn't wait for the call's end
static void test_dmr_rx_voice_ticks(void)
{
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };

	start();
	m->configure(&rmo);
	uint8_t hdr1[16] = { SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F,
			     0x52, 0x5C };

	chip_packet(hdr1, 14, 0x30, 100);
	sct_dmr_poll(160);
	nev = 0;
	keep_ticks = true;
	for (uint32_t t = 250; t <= 610; t += 30)
		sct_dmr_poll(t);
	keep_ticks = false;
	int voice = 0, ticks = 0;

	for (int i = 0; i < nev && i < EV_MAX; i++) {
		voice += evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].kind == DMR_BURST_VOICE;
		ticks += evs[i].kind == DMR_EV_SLOT_TICK && evs[i].ts == 1;
	}
	CHECK(voice >= 4 && ticks >= voice / 2);	// bursts played together share a tick
	// A stalled task: the bursts caught up after it are late, no slot's time, so no tick
	nev = 0;
	keep_ticks = true;
	sct_dmr_poll(790);
	keep_ticks = false;
	voice = ticks = 0;
	for (int i = 0; i < nev && i < EV_MAX; i++) {
		voice += evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].kind == DMR_BURST_VOICE;
		ticks += evs[i].kind == DMR_EV_SLOT_TICK;
	}
	CHECK(voice >= 2 && ticks == 0);
	// Played half a slot late (a burst held for its voice frames comes up to VF_RX_WAIT_MS late): no slot's time
	// either; one on time ticks again
	int t1 = 0, v1 = 0, t2 = 0;
	nev = 0;
	keep_ticks = true;
	sct_dmr_poll(875);
	for (int i = 0; i < nev && i < EV_MAX; i++) {
		v1 += evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].kind == DMR_BURST_VOICE;
		t1 += evs[i].kind == DMR_EV_SLOT_TICK;
	}
	int from = nev;
	sct_dmr_poll(910);
	for (int i = from; i < nev && i < EV_MAX; i++)
		t2 += evs[i].kind == DMR_EV_SLOT_TICK;
	keep_ticks = false;
	CHECK(v1 == 1 && t1 == 0 && t2 == 1);
}

// Voice bursts in slot ts the stack got from event from on
static int voice_since(int from, int8_t ts)
{
	int n = 0;

	for (int i = from; i < nev && i < EV_MAX; i++)
		n += evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].kind == DMR_BURST_VOICE && ev_bursts[i].ts == ts;
	return n;
}

// slot_sync, a chip that reports sync lost per slot (NEW_EVENT 8 slot 1, 17 slot 2): slot 2's loss during calls on
// both slots ends only slot 2's call. Slot 1's call goes on and the stack hears of no loss. Slot 1's loss with no call
// left on slot 2 is the receiver's. Without slot_sync, event 17 changes nothing
static void test_dmr_rx_slot_sync(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint8_t hdr1[16] = { SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F,
			     0x52, 0x5C };
	uint8_t hdr2[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x60, 0x5C };
	static const uint8_t lost1[] = { SCT_F_NEW_EVENT, SCT_EV_SYNC_LOST };
	static const uint8_t lost2[] = { SCT_F_NEW_EVENT, SCT_EV_SYNC_LOST_TS2 };

	for (int per_slot = 1; per_slot >= 0; per_slot--) {
		sct_dmr_port_t ps = port;
		ps.slot_sync = per_slot != 0;
		sct_dmr_init(&ps);
		nsent = nev = 0;
		fake_now = 0;
		CHECK(m->start(&cfg, on_event, NULL));
		m->configure(&rmo);
		chip_packet(hdr1, 14, 0x30, 100);
		chip_packet(hdr2, 12, 0x30, 200);
		sct_dmr_poll(250);
		sct_dmr_poll(310);
		chip_packet(lost2, sizeof(lost2), 0x30, 320);
		int n = nev;
		for (uint32_t t = 370; t <= 670; t += 60)
			sct_dmr_poll(t);
		CHECK(count_ev(DMR_EV_SYNC_LOST) == 0 && voice_since(n, 1) > 0);
		if (per_slot) {
			CHECK(voice_since(n, 2) == 0);	// slot 2's call ended
			chip_packet(lost1, sizeof(lost1), 0x30, 700);
			CHECK(count_ev(DMR_EV_SYNC_LOST) == 1);
		} else {
			CHECK(voice_since(n, 2) > 0);	// event 17 unknown: slot 2's call goes on
		}
		m->stop();
	}
	// A direct channel: the chip searches both slots, so a loss on either leaves the call; the carrier's loss ends it
	static const uint8_t carrier[] = { SCT_F_NEW_EVENT, SCT_EV_CARRIER_LOST };
	sct_dmr_port_t ps = port;
	ps.slot_sync = true;
	sct_dmr_init(&ps);
	nsent = nev = 0;
	fake_now = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	chip_packet(hdr1, 14, 0x30, 100);
	sct_dmr_poll(250);
	chip_packet(lost2, sizeof(lost2), 0x30, 260);
	chip_packet(lost1, sizeof(lost1), 0x30, 270);
	int n = nev;
	for (uint32_t t = 310; t <= 610; t += 60)
		sct_dmr_poll(t);
	CHECK(count_ev(DMR_EV_SYNC_LOST) == 0 && voice_since(n, 0) > 0);	// direct mode: bursts carry slot 0
	chip_packet(carrier, sizeof(carrier), 0x30, 640);
	CHECK(count_ev(DMR_EV_SYNC_LOST) == 1);
	m->stop();
}

// The slot of the first terminator the stack got from event from on, -1 none
// Bursts with an LC among the events since nev = 0
static int lc_events(void)
{
	int n = 0;

	for (int i = 0; i < nev && i < EV_MAX; i++)
		n += evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].lc_valid;
	return n;
}

static int term_ts_since(int from)
{
	for (int i = from; i < nev && i < EV_MAX; i++)
		if (evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].kind == DMR_BURST_TERMINATOR_LC)
			return ev_bursts[i].ts;
	return -1;
}

// Through a repeater with slot_sync, after slot 1's sync loss beside slot 2's call, slot 1's call's terminators can come
// labeled slot 2: they go up in slot 1 and slot 2's call goes on, through the repeats; its other LCs so labeled are
// dropped. Without the loss, once its window is over, after slot 1's call comes back or a restart, such a terminator is
// slot 2's, as labeled
static void test_dmr_rx_other_term(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint8_t hdr1[16] = { SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 3, 0, 0, 0x00, 0x27, 0x06,
			     0x00, 0x27, 0x0F };
	uint8_t hdr2[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x60, 0x5C };
	// Slot 1's call's terminator and superframe LC, labeled slot 2
	uint8_t term1[16] = { 0x43, DMR_BURST_TERMINATOR_LC | SCT_PROP_TS2, 9, 3, 0, 0, 0x00, 0x27, 0x06, 0x00, 0x27,
			      0x0F };
	uint8_t emb1[16] = { 0x43, SCT_PROP_VOICE | SCT_PROP_TS2, 9, 3, 0, 0, 0x00, 0x27, 0x06, 0x00, 0x27, 0x0F };
	static const uint8_t lost1[] = { SCT_F_NEW_EVENT, SCT_EV_SYNC_LOST };
	sct_dmr_port_t ps = port;
	ps.slot_sync = true;

	for (int lost = 0; lost < 2; lost++) {
		sct_dmr_init(&ps);
		nsent = nev = 0;
		fake_now = 0;
		CHECK(m->start(&cfg, on_event, NULL));
		m->configure(&rmo);
		chip_packet(hdr1, 14, 0x30, 100);
		chip_packet(hdr2, 12, 0x30, 200);
		sct_dmr_poll(250);
		sct_dmr_poll(310);
		if (lost)
			chip_packet(lost1, sizeof(lost1), 0x30, 320);	// the same ms as the first terminator
		int from = nev;
		chip_packet(term1, 12, 0x30, 320);
		CHECK(term_ts_since(from) == (lost ? 1 : 2));
		int n = nev;
		uint32_t t = 350;
		for (; t <= 700; t += 60)
			sct_dmr_poll(t);
		CHECK(lost ? voice_since(n, 2) > 0 : voice_since(n, 2) == 0);
		if (!lost) {
			m->stop();
			continue;
		}
		// Its repeats through the hang, past the window from the loss: each one counts as the loss again. A
		// moved one gives neither slot a tick: its time is no slot's (slot 2's voice played meanwhile ticks slot 2)
		for (int i = 0; i < 40; i++, t += 60) {
			nev = 0;
			keep_ticks = true;
			chip_packet(term1, 12, 0x30, t);
			keep_ticks = false;
			int ticks = 0, voice2 = 0;

			for (int k = 0; k < nev && k < EV_MAX; k++) {
				ticks += evs[k].kind == DMR_EV_SLOT_TICK && (evs[k].ts != 2 || voice2 == 0);
				voice2 += evs[k].kind == DMR_EV_BURST_RX && ev_bursts[k].kind == DMR_BURST_VOICE &&
					  ev_bursts[k].ts == 2;
			}
			CHECK(term_ts_since(0) == 1 && ticks == 0);
			sct_dmr_poll(t + 30);
		}
		// Its superframe LCs so labeled are dropped, and its terminators still go to slot 1
		for (int i = 0; i < 4; i++) {
			nev = 0;
			chip_packet(emb1, 12, 0x30, t);
			CHECK(lc_events() == 0);
			for (uint32_t e = t + 360; t < e; t += 60)
				sct_dmr_poll(t);
		}
		CHECK(voice_since(0, 1) == 0 && voice_since(0, 2) > 0);
		nev = 0;
		chip_packet(term1, 12, 0x30, t);
		CHECK(term_ts_since(0) == 1);
		// Slot 2's call ends on its own terminator: the lost call's terminators still go to slot 1, and its
		// superframe LC starts no call on slot 2
		static const uint8_t term2[16] = { 0x43, DMR_BURST_TERMINATOR_LC | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09,
						   0x2F, 0x60, 0x5C };
		nev = 0;
		chip_packet(term2, 12, 0x30, t);
		CHECK(term_ts_since(0) == 2);
		for (int i = 0; i < 5; i++, t += 60) {
			nev = 0;
			chip_packet(term1, 12, 0x30, t);
			CHECK(term_ts_since(0) == 1);
			sct_dmr_poll(t + 30);
		}
		nev = 0;
		chip_packet(emb1, 12, 0x30, t);
		CHECK(lc_events() == 0);
		for (int i = 0; i < 4; i++, t += 60)
			sct_dmr_poll(t);
		CHECK(voice_since(0, 1) == 0 && voice_since(0, 2) == 0);
		// The window over: as labeled, slot 2's
		for (uint32_t end = t + SCT_DMR_OTHER_LC_MS; t <= end; t += 60) {
			nev = 0;
			sct_dmr_poll(t);
		}
		nev = 0;
		chip_packet(term1, 12, 0x30, t);
		CHECK(term_ts_since(0) == 2);
		for (t += 30; t <= 30000; t += 60) {
			nev = 0;
			sct_dmr_poll(t);
		}
		CHECK(voice_since(0, 2) == 0);
		// A loss again, and the stack ending its call on slot 1 (rx_call_ended: the receiver starts over): slot 2's
		// call comes back, and slot 1's terminators labeled slot 2 still go to slot 1
		chip_packet(hdr1, 14, 0x30, t);
		chip_packet(hdr2, 12, 0x30, t + 30);
		t += 60;
		sct_dmr_poll(t);
		chip_packet(lost1, sizeof(lost1), 0x30, t);
		t += 390;
		sct_dmr_poll(t);
		m->rx_call_ended();
		static const uint8_t hdr2s[16] = { SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2,
						   9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x60, 0x5C };
		t += 60;
		chip_packet(hdr2s, 14, 0x30, t);
		t += 120;
		nev = 0;
		chip_packet(term1, 12, 0x30, t);
		CHECK(term_ts_since(0) == 1);
		for (uint32_t e = t + 6000; t < e; t += 60) {
			nev = 0;
			sct_dmr_poll(t);
		}
		// A loss again; slot 2's call ends, then the whole receiver's sync is lost and found again: still slot 1's
		chip_packet(hdr1, 14, 0x30, t);
		chip_packet(hdr2, 12, 0x30, t + 30);
		t += 60;
		sct_dmr_poll(t);
		chip_packet(lost1, sizeof(lost1), 0x30, t);
		t += 60;
		chip_packet(term2, 12, 0x30, t);
		t += 60;
		chip_packet(lost1, sizeof(lost1), 0x30, t);
		t += 60;
		chip_packet(hdr2s, 14, 0x30, t);
		t += 60;
		nev = 0;
		chip_packet(term1, 12, 0x30, t);
		CHECK(term_ts_since(0) == 1);
		for (uint32_t e = t + 6000; t < e; t += 60) {
			nev = 0;
			sct_dmr_poll(t);
		}
		// Slot 2 carrying the same call as slot 1 (one talkgroup on both): slot 2's own terminator ends it, and ends
		// the window, as the two can't be told apart
		static const uint8_t hdr2same[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 3, 0, 0, 0x00,
						      0x27, 0x06, 0x00, 0x27, 0x0F };
		chip_packet(hdr1, 14, 0x30, t);
		chip_packet(hdr2same, 12, 0x30, t + 30);
		t += 60;
		sct_dmr_poll(t);
		chip_packet(lost1, sizeof(lost1), 0x30, t);
		t += 60;
		nev = 0;
		chip_packet(term1, 12, 0x30, t);
		CHECK(term_ts_since(0) == 2);
		t += 60;
		nev = 0;
		chip_packet(term1, 12, 0x30, t);
		CHECK(term_ts_since(0) == 2);
		for (uint32_t e = t + 6000; t < e; t += 60) {
			nev = 0;
			sct_dmr_poll(t);
		}
		// A loss again; slot 1's call coming back on its own label ends the window, and so does a receiver restart
		for (int r = 0; r < 2; r++) {
			chip_packet(hdr1, 14, 0x30, t);
			chip_packet(hdr2, 12, 0x30, t + 30);
			t += 60;
			sct_dmr_poll(t);
			chip_packet(lost1, sizeof(lost1), 0x30, t);
			if (r == 0)
				chip_packet(hdr1, 14, 0x30, t + 30);
			else
				m->rx_restart();
			t += 60;
			if (r == 1) {
				chip_packet(hdr2s, 14, 0x30, t);	// in sync again, slot 2's call
				t += 60;
			}
			nev = 0;
			chip_packet(term1, 12, 0x30, t);
			CHECK(term_ts_since(0) == 2);
			for (uint32_t e = t + 6000; t < e; t += 60) {
				nev = 0;
				sct_dmr_poll(t);
			}
		}
		m->stop();
	}
}

// LCs among the bursts the stack got from event from on
static int lcs_since(int from)
{
	int n = 0;

	for (int i = from; i < nev; i++)
		n += ev_bursts[i].kind == DMR_BURST_VOICE && ev_bursts[i].lc_valid;
	return n;
}

// A slot or channel change mid-call: the stack ends its call and tells the modem (rx_call_ended). The chip reports a
// call's LC once and after a slot change perhaps nothing more of the call, so the call played ends and the receiver
// starts over: the chip reports a call still on the air again with its LC (a late entry), and nothing of one that ended
// meanwhile. A receiver restart (a new frequency) ends the calls played too
static void test_dmr_rx_call_ended(void)
{
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint8_t lc[16] = { SCT_F_DMR_SLOT_FOUND, 0xC4, 0x43, SCT_PROP_VOICE | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F,
			   0x52, 0x5C };

	static const uint8_t started[] = { SCT_F_DMR_CALL_SLOT, SCT_ACK_OK };	// the start answered

	start();
	chip_packet(started, sizeof(started), SCT_TYPE_DMR, 10);
	m->configure(&rmo);
	chip_packet(lc, 14, 0x30, 100);
	CHECK(lcs_since(0) == 1);
	for (uint32_t t = 160; t < 460; t += 60)
		sct_dmr_poll(t);
	CHECK(lcs_since(1) == 0 && nev == 6);	// B..F: no LC of their own

	CHECK(m->rx_call_ended != NULL);
	int before = nsent;
	if (m->rx_call_ended != NULL)
		m->rx_call_ended();
	const uint8_t *d = sent_field(before, SCT_F_WORK_MODE, NULL);
	CHECK(nsent > before && d != NULL && d[0] == 1);	// receive again
	int n = nev;
	sct_dmr_poll(460);
	sct_dmr_poll(520);
	CHECK(nev == n);	// no burst of the ended call

	// Still on the air: the chip reports its LC again
	chip_packet(lc, 14, 0x30, 560);
	CHECK(nev == n + 1 && lcs_since(n) == 1);
	CHECK(ev_bursts[n].ts == 2 && ev_bursts[n].lc[5] == 0x09 && ev_bursts[n].lc[8] == 0x5C);
	sct_dmr_poll(620);
	CHECK(nev == n + 2 && lcs_since(n + 1) == 0);

	// A receiver restart alone (the slot verify of a key-up) keeps the call played
	m->rx_restart();
	n = nev;
	sct_dmr_poll(680);
	CHECK(nev == n + 1);

	// Ended again: no burst after it
	if (m->rx_call_ended == NULL) {
		m->stop();
		return;
	}
	m->rx_call_ended();
	n = nev;
	sct_dmr_poll(740);
	sct_dmr_poll(800);
	CHECK(nev == n);

	// Cut by the chip just before the stack ends its call (the chip answered the new slot lock first): the receiver
	// still restarts
	chip_packet(lc, 14, 0x30, 900);
	CHECK(nev == n + 1);
	static const uint8_t lost[] = { SCT_F_NEW_EVENT, SCT_EV_SYNC_LOST };
	chip_packet(lost, sizeof(lost), 0x30, 950);
	n = nev;
	sct_dmr_poll(1000);
	CHECK(nev == n);
	before = nsent;
	m->rx_call_ended();
	d = sent_field(before, SCT_F_WORK_MODE, NULL);
	CHECK(nsent > before && d != NULL && d[0] == 1);

	// With nothing played or cut lately, an end changes nothing: the verified slot stays
	sct_dmr_poll(2100);
	before = nsent;
	m->rx_call_ended();
	CHECK(nsent == before);
	m->stop();
}

// The slot lock (digital monitor keeps to a playing call's slot): closed, it ends the other slot's call, whose end the
// chip won't report. Open again, the receiver starts over once, on both slots, so a call already on either is reported
static void test_dmr_slot_lock(void)
{
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint8_t hdr1[16] = { SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F,
			     0x52, 0x5C };
	uint8_t hdr2[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x60, 0x5C };

	sct_dmr_init(&port);
	nsent = nev = 0;
	fake_now = 0;
	CHECK(m->start(&rmo, on_event, NULL));
	answer_start(10);
	chip_packet(hdr1, 14, 0x30, 100);
	chip_packet(hdr2, 12, 0x30, 110);
	for (uint32_t t = 160; t <= 460; t += 60)
		sct_dmr_poll(t);
	CHECK(voice_since(0, 1) > 0 && voice_since(0, 2) > 0);

	m->rx_lock_slot(1);
	int n = nev, before = nsent;
	for (uint32_t t = 520; t <= 820; t += 60)
		sct_dmr_poll(t);
	CHECK(voice_since(n, 1) > 0 && voice_since(n, 2) == 0);

	m->rx_lock_slot(0);
	const uint8_t *d = sent_field(before, SCT_F_WORK_MODE, NULL);
	CHECK(nsent == before + 2 && d != NULL && d[0] == 1);
	d = sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 3);
	before = nsent;
	if (m->rx_call_ended != NULL)
		m->rx_call_ended();
	CHECK(nsent == before);		// not twice

	hdr1[1] = 0x84;		// the receiver found the sync again: slot 2's call
	hdr1[3] |= SCT_PROP_TS2;
	chip_packet(hdr1, 14, 0x30, 900);
	n = nev;
	sct_dmr_poll(1120);
	sct_dmr_poll(1180);
	CHECK(voice_since(n, 1) == 0 && voice_since(n, 2) > 0);
	m->stop();
}

// A direct mode sender framed with BS sync (a simplex hotspot): one burst every other slot, no CACH, so the chip's
// DMR_SLOT_FOUND TC and each frame's PROP bit 7 are junk and never verify. On a simplex channel every burst goes up
// with ts 0, the call's own LC under another junk slot neither starts a second call nor restarts the count, and the
// long hunt doesn't restart the receiver mid-call (issue 910: a radio on this chip played 82 of 120 voice bursts and
// dropped 2 as the other slot's). The chip also reports a junk data burst now and then, its slot type with another
// color code: the call's voice bursts keep the call's (they were all dropped as another CC's from there). The verified
// flag came on from such a sender too, so only a repeater channel numbers the slots
static void test_dmr_rx_bs_direct(void)
{
	uint8_t hdr[20] = { SCT_F_DMR_SLOT_TYPE, 0x21, SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0,
			    0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	uint8_t emb[16] = { SCT_F_DMR_SLOT_FOUND, 0x84, 0x43, SCT_PROP_VOICE | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F,
			    0x52, 0x5C };
	static const uint8_t tc0[] = { SCT_F_DMR_SLOT_FOUND, 0x80 };
	static const uint8_t tc1[] = { SCT_F_DMR_SLOT_FOUND, 0x84 };
	uint8_t term[16] = { 0x43, DMR_BURST_TERMINATOR_LC | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	uint8_t junk[20] = { SCT_F_DMR_SLOT_TYPE, 0x79, SCT_F_DMR_SLOT_FOUND, 0xAB, 0x43, DMR_BURST_IDLE | SCT_PROP_TS2,
			     12 };
	sct_dmr_stats_t st;
	int voice = 0, numbered = 0, lc_voice = 0, cc_kept = 0;

	start();
	nsent = 0;
	chip_packet(hdr, 16, 0x30, 1000);
	// 60 voice bursts, the chip's junk slot reports between them, the LC of every superframe under the other junk slot
	for (uint32_t t = 1005; t < 1000 + 61 * SCT_DMR_SLOT_MS; t += 5) {
		if ((t - 1000) % 120 == 0)
			chip_packet((t / 120) & 1 ? tc1 : tc0, 2, SCT_TYPE_READ, t);
		if ((t - 1000) % 360 == 120)
			chip_packet(emb, 14, 0x30, t);
		if (t == 1000 + 15 * SCT_DMR_SLOT_MS + 20)
			chip_packet(junk, 19, 0x30, t);
		sct_dmr_poll(t);
	}
	chip_packet(term, 12, 0x30, 1000 + 61 * SCT_DMR_SLOT_MS);
	sct_dmr_poll(1000 + 62 * SCT_DMR_SLOT_MS);
	for (int i = 0; i < nev && i < EV_MAX; i++) {
		if (evs[i].kind != DMR_EV_BURST_RX)
			continue;
		numbered += evs[i].ts != 0;
		if (evs[i].kind == DMR_EV_BURST_RX && ev_bursts[i].kind == DMR_BURST_VOICE) {
			voice++;
			lc_voice += ev_bursts[i].lc_valid;
			cc_kept += ev_bursts[i].cc == 2;
		}
	}
	CHECK(numbered == 0);
	CHECK(voice == 60 && lc_voice == 0);	// the call's own LC: nothing new, no restart at A
	CHECK(cc_kept == 60);
	CHECK(nev < EV_MAX && ev_bursts[nev - 1].kind == DMR_BURST_TERMINATOR_LC);
	sct_dmr_get_stats(&st);
	CHECK(st.rehunts == 0 && frames_sent() == 0 && sent_field(0, SCT_F_WORK_MODE, NULL) == NULL);
	// The slot ticks carry no number either
	nev = 0;
	keep_ticks = true;
	chip_packet(tc1, 2, SCT_TYPE_READ, 5000);
	keep_ticks = false;
	CHECK(nev == 1 && evs[0].kind == DMR_EV_SLOT_TICK && evs[0].ts == 0);

	// A repeater channel: each frame goes up in its own slot
	uint8_t csbk[16] = { 0x43, DMR_BURST_CSBK | SCT_PROP_TS2, 10, 0xBD, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00, 0x02,
			     0x03 };
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };

	m->configure(&rmo);
	nev = 0;
	chip_packet(tc1, 2, SCT_TYPE_READ, 6000);
	chip_packet(csbk, 13, 0x30, 6010);
	CHECK(nev == 1 && ev_bursts[0].kind == DMR_BURST_CSBK && ev_bursts[0].ts == 2 && ev_bursts[0].sync == DMR_SYNC_BS);

	// Locked on a channel that keeps sending (a Tier III control channel), the chip reports no more DMR_SLOT_FOUND:
	// each frame is its slot's tick, and a second report of the same slot gives none
	keep_ticks = true;
	nev = 0;
	int ticks = 0;
	for (uint32_t k = 0; k < 10; k++) {
		chip_packet(csbk, 13, 0x30, 6100 + k * SCT_DMR_SLOT_MS);
	}
	chip_packet(csbk, 13, 0x30, 6100 + 9 * SCT_DMR_SLOT_MS + 10);
	for (int i = 0; i < nev; i++) {
		ticks += evs[i].kind == DMR_EV_SLOT_TICK && evs[i].ts == 2;
	}
	keep_ticks = false;
	CHECK(ticks == 10);

	// A slot report and that slot's frame at the same even millisecond are one tick (the stored time had its low bit
	// set, so on an even time the frame never matched it and one burst gave two ticks)
	static const uint8_t found_ts2[] = { SCT_F_DMR_SLOT_FOUND, 0x87 };
	for (uint32_t odd = 0; odd < 2; odd++) {
		uint32_t at = 6800 + odd + 100 * odd;

		keep_ticks = true;
		nev = 0;
		chip_packet(found_ts2, sizeof(found_ts2), SCT_TYPE_READ, at);
		chip_packet(csbk, 13, 0x30, at);
		ticks = 0;
		for (int i = 0; i < nev; i++) {
			ticks += evs[i].kind == DMR_EV_SLOT_TICK && evs[i].ts == 2;
		}
		keep_ticks = false;
		CHECK(ticks == 1);
	}

	// A tick after another color code's slot type read twice in a row says so (that outbound is not our repeater),
	// until ours is read twice (one read of ours as that outbound ends is a misread now and then). One other
	// read alone, ours alone, or none since the channel was set says nothing: our repeater comes up as fast as before
	static const uint8_t other[] = { SCT_F_DMR_SLOT_TYPE, 0x51, SCT_F_DMR_SLOT_FOUND, 0x84 };
	static const uint8_t misread[] = { SCT_F_DMR_SLOT_TYPE, 0x41, SCT_F_DMR_SLOT_FOUND, 0x80 };
	static const uint8_t own[] = { SCT_F_DMR_SLOT_TYPE, 0x21, SCT_F_DMR_SLOT_FOUND, 0x80 };
	static const bool flagged1[] = { false, false, false, true, true, true, true, false, false, false };
	keep_ticks = true;
	nev = 0;
	chip_packet(other, 4, SCT_TYPE_READ, 6900);
	chip_packet(misread, 4, SCT_TYPE_READ, 6930);
	chip_packet(other, 4, SCT_TYPE_READ, 6960);
	chip_packet(other, 4, SCT_TYPE_READ, 7000);
	chip_packet(tc1, 2, SCT_TYPE_READ, 7030);
	chip_packet(own, 4, SCT_TYPE_READ, 7060);
	chip_packet(misread, 4, SCT_TYPE_READ, 7075);	// one read: not that outbound again
	chip_packet(own, 4, SCT_TYPE_READ, 7090);
	m->configure(&rmo);
	chip_packet(tc1, 2, SCT_TYPE_READ, 7120);	// no color code read since
	chip_packet(own, 4, SCT_TYPE_READ, 7150);
	keep_ticks = false;
	CHECK(nev == 10);
	for (int i = 0; i < nev && i < 10; i++) {
		CHECK(!!(evs[i].flags & DMR_TICK_CC_OTHER) == flagged1[i]);
	}

	// As that outbound ends, the chip reads our color code from the noise: no read counts without the board's carrier,
	// and a sync lost or a receive restart starts the count again. The channel stays the one another repeater was on,
	// and a carrier back within SCT_DMR_CR_LATE_MS is the same outbound
	keep_ticks = true;
	chip_packet(other, 4, SCT_TYPE_READ, 7170);
	nev = 0;
	chip_packet(other, 4, SCT_TYPE_READ, 7200);
	sct_dmr_carrier(1);
	sct_dmr_carrier(0);
	chip_packet(own, 4, SCT_TYPE_READ, 7230);
	chip_packet(own, 4, SCT_TYPE_READ, 7260);
	sct_dmr_carrier(1);
	chip_packet(own, 4, SCT_TYPE_READ, 7290);
	m->rx_restart();
	chip_packet(own, 4, SCT_TYPE_READ, 7320);
	chip_packet(own, 4, SCT_TYPE_READ, 7350);
	keep_ticks = false;
	CHECK(nev >= 6);
	int flagged = 0, last = -1;
	for (int i = 0; i < nev; i++) {
		if (evs[i].kind != DMR_EV_SLOT_TICK)
			continue;
		last = i;
		flagged += (evs[i].flags & DMR_TICK_CC_OTHER) != 0;
	}
	CHECK(flagged == 5 && last >= 0 && !(evs[last].flags & DMR_TICK_CC_OTHER));

	// The carrier back after a gap is a new outbound, maybe our repeater's: its ticks count until another color code
	// is read twice in it, even with no read of ours yet (the chip's first one can come 300 ms late). Back after this
	// radio's own transmission, it is what was there before
	keep_ticks = true;
	chip_packet(other, 4, SCT_TYPE_READ, 7400);
	chip_packet(other, 4, SCT_TYPE_READ, 7430);
	sct_dmr_carrier(0);
	nev = 0;
	chip_packet(tc1, 2, SCT_TYPE_READ, 7600);
	sct_dmr_carrier(1);
	chip_packet(tc1, 2, SCT_TYPE_READ, 7630);
	chip_packet(other, 4, SCT_TYPE_READ, 7660);
	chip_packet(other, 4, SCT_TYPE_READ, 7690);
	chip_packet(tc1, 2, SCT_TYPE_READ, 7720);
	keep_ticks = false;
	static const bool flagged2[] = { true, false, false, true, true };
	CHECK(nev == 5);
	for (int i = 0; i < nev && i < 5; i++) {
		CHECK(evs[i].kind == DMR_EV_SLOT_TICK && !!(evs[i].flags & DMR_TICK_CC_OTHER) == flagged2[i]);
	}
	fake_now = 7800;
	sct_dmr_carrier(0);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->tx_abort();
	chip_packet(tc1, 2, SCT_TYPE_READ, 8000);
	sct_dmr_carrier(1);
	keep_ticks = true;
	nev = 0;
	chip_packet(tc1, 2, SCT_TYPE_READ, 8030);
	keep_ticks = false;
	CHECK(nev == 1 && (evs[0].flags & DMR_TICK_CC_OTHER));

	// That outbound gone for longer than the gap before the transmission (a wake-up): the carrier after it is a new one
	sct_dmr_carrier(0);
	fake_now = 9000;
	sct_dmr_poll(9000);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->tx_abort();
	chip_packet(tc1, 2, SCT_TYPE_READ, 9200);
	sct_dmr_carrier(1);
	keep_ticks = true;
	nev = 0;
	chip_packet(tc1, 2, SCT_TYPE_READ, 9230);
	keep_ticks = false;
	CHECK(nev == 1 && !(evs[0].flags & DMR_TICK_CC_OTHER));

	// That outbound gone during the transmission: the first reading after it is lost, and the carrier back after the
	// gap is a new one
	chip_packet(other, 4, SCT_TYPE_READ, 9300);
	chip_packet(other, 4, SCT_TYPE_READ, 9330);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->tx_abort();
	fake_now = 9400;
	sct_dmr_poll(9400);
	sct_dmr_carrier(0);
	fake_now = 9400 + SCT_DMR_CR_LATE_MS + 30;
	sct_dmr_poll(fake_now);
	sct_dmr_carrier(1);
	keep_ticks = true;
	nev = 0;
	chip_packet(tc1, 2, SCT_TYPE_READ, fake_now + 30);
	keep_ticks = false;
	CHECK(nev == 1 && !(evs[0].flags & DMR_TICK_CC_OTHER));

	// One burst's DMR_CC and DMR_SLOT_TYPE are one read, in one packet or two, however far apart they come in: the next
	// burst's (after its slot or sync report) makes it two in a row. Two bursts taken in at once are two reads
	static const uint8_t cc5[] = { SCT_F_DMR_CC, 0x05 };
	static const uint8_t both[] = { SCT_F_DMR_CC, 0x05, SCT_F_DMR_SLOT_TYPE, 0x51, SCT_F_DMR_SLOT_FOUND, 0x84 };
	static const uint8_t sync4[] = { SCT_F_NEW_EVENT, 4 };
	uint32_t tb = fake_now + 60;

	keep_ticks = true;
	nev = 0;
	chip_packet(cc5, 2, SCT_TYPE_READ, tb);
	chip_packet(other, 4, SCT_TYPE_READ, tb + 15);
	chip_packet(both, 6, SCT_TYPE_READ, tb + 30);
	keep_ticks = false;
	CHECK(nev == 2 && !(evs[0].flags & DMR_TICK_CC_OTHER) && (evs[1].flags & DMR_TICK_CC_OTHER));
	m->rx_moved();
	keep_ticks = true;
	nev = 0;
	chip_packet(cc5, 2, SCT_TYPE_READ, tb + 40);
	chip_packet(sync4, 2, SCT_TYPE_READ, tb + 40);
	chip_packet(other, 4, SCT_TYPE_READ, tb + 40);
	keep_ticks = false;
	CHECK(nev == 1 && (evs[0].flags & DMR_TICK_CC_OTHER));

	// A receive restart on the same frequency keeps that outbound known (a wake-up's); the receiver moved doesn't
	keep_ticks = true;
	nev = 0;
	m->rx_restart();
	chip_packet(tc1, 2, SCT_TYPE_READ, tb + 60);
	m->rx_restart();
	m->rx_moved();
	chip_packet(tc1, 2, SCT_TYPE_READ, tb + 90);
	keep_ticks = false;
	CHECK(nev == 2 && (evs[0].flags & DMR_TICK_CC_OTHER) && !(evs[1].flags & DMR_TICK_CC_OTHER));
	m->stop();
}

// The flags of the last slot tick on ts in evs, -1 if none
static int tick_at(int8_t ts)
{
	for (int i = (nev < EV_MAX ? nev : EV_MAX) - 1; i >= 0; i--)
		if (evs[i].kind == DMR_EV_SLOT_TICK && evs[i].ts == ts)
			return evs[i].flags;
	return -1;
}

// Each slot tick carries the AT bit of the last CACH naming its slot (a Tier III radio sends random access only into
// an idle inbound slot, ETSI TS 102 361-4 6.2.1.1.3). Once verified the chip reports a CACH only when it changed, so a
// reading stands through the frames' ticks; an idle report ends either slot's busy, a verified report with the
// inverted flag swaps the earlier readings, a lost sync or a simplex channel gives none
static void test_dmr_rx_cach_at(void)
{
	static const uint8_t ts1_idle[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS };
	static const uint8_t ts2_idle[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS | SCT_SLOT_TC };
	static const uint8_t ts2_verified[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS | SCT_SLOT_VERIFIED | SCT_SLOT_TC };
	static const uint8_t ts1_busy[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS | SCT_SLOT_AT };
	static const uint8_t ts2_busy[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS | SCT_SLOT_AT | SCT_SLOT_TC };
	static const uint8_t ts1_busy_inv[] = { SCT_F_DMR_SLOT_FOUND,
						SCT_SLOT_BS | SCT_SLOT_INVERTED | SCT_SLOT_VERIFIED | SCT_SLOT_AT };
	static const uint8_t lost[] = { SCT_F_NEW_EVENT, SCT_EV_SYNC_LOST };
	static const uint8_t csbk1[] = { 0x43, DMR_BURST_CSBK, 10, 0xBD, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00,
					 0x02, 0x03 };
	static const uint8_t csbk2[] = { 0x43, DMR_BURST_CSBK | SCT_PROP_TS2, 10, 0xBD, 0x00, 0x80, 0x00, 0x00, 0x01,
					 0x00, 0x00, 0x02, 0x03 };
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	const int known = DMR_TICK_AT_KNOWN, busy = DMR_TICK_AT_KNOWN | DMR_TICK_AT_BUSY;
	uint32_t t = 1000;

	start();
	m->configure(&rmo);
	keep_ticks = true;
	// Hunting, then verified: every CACH reported, both inbound slots idle
	nev = 0;
	chip_packet(ts1_idle, 2, SCT_TYPE_READ, t);
	CHECK(tick_at(1) == known);
	chip_packet(ts2_idle, 2, SCT_TYPE_READ, t += 30);
	chip_packet(ts1_idle, 2, SCT_TYPE_READ, t += 30);
	chip_packet(ts2_verified, 2, SCT_TYPE_READ, t += 30);
	CHECK(tick_at(2) == known);
	// Locked: no more reports, the frames are the ticks, and the readings stand
	nev = 0;
	chip_packet(csbk1, sizeof(csbk1), 0x30, t += 30);
	chip_packet(csbk2, sizeof(csbk2), 0x30, t += 30);
	CHECK(tick_at(1) == known && tick_at(2) == known);

	// The CACH naming TS2 busy (a slot withdrawn): its tick and the frames' after it, until an idle report
	nev = 0;
	chip_packet(ts2_busy, 2, SCT_TYPE_READ, t += 30);
	CHECK(tick_at(2) == busy);
	chip_packet(csbk1, sizeof(csbk1), 0x30, t += 30);
	CHECK(tick_at(1) == known);
	chip_packet(csbk2, sizeof(csbk2), 0x30, t += 30);
	CHECK(tick_at(2) == busy);
	// An idle report naming TS1 ends it too: compared with the last report, TS2's idle CACH would never come
	chip_packet(ts1_idle, 2, SCT_TYPE_READ, t += 30);
	chip_packet(csbk2, sizeof(csbk2), 0x30, t += 30);
	CHECK(tick_at(1) == known && tick_at(2) == known);
	// Busy and idle again on one slot
	nev = 0;
	chip_packet(ts1_busy, 2, SCT_TYPE_READ, t += 30);
	CHECK(tick_at(1) == busy);
	chip_packet(csbk2, sizeof(csbk2), 0x30, t += 30);
	CHECK(tick_at(2) == known);
	chip_packet(ts1_idle, 2, SCT_TYPE_READ, t += 30);
	CHECK(tick_at(1) == known);

	// A busy whose idle report never comes, the control channel's frames still arriving: dropped after SCT_DMR_AT_BUSY_MS,
	// or no request could go. Another report of it starts the time again; TS1's idle reading stays
	chip_packet(ts2_busy, 2, SCT_TYPE_READ, t += 30);
	chip_packet(csbk2, sizeof(csbk2), 0x30, t += SCT_DMR_AT_BUSY_MS - 60);
	CHECK(tick_at(2) == busy);
	chip_packet(ts2_busy, 2, SCT_TYPE_READ, t += 30);
	uint32_t t_busy = t;
	while (t - t_busy < SCT_DMR_AT_BUSY_MS - 60) {
		nev = 0;
		chip_packet(csbk1, sizeof(csbk1), 0x30, t += 30);
		chip_packet(csbk2, sizeof(csbk2), 0x30, t += 30);
		CHECK(tick_at(1) == known && tick_at(2) == busy);
	}
	nev = 0;
	chip_packet(csbk1, sizeof(csbk1), 0x30, t = t_busy + SCT_DMR_AT_BUSY_MS);
	chip_packet(csbk2, sizeof(csbk2), 0x30, t += 30);
	CHECK(tick_at(1) == known && tick_at(2) == 0);
	// The next report counts as before
	chip_packet(ts2_busy, 2, SCT_TYPE_READ, t += 30);
	CHECK(tick_at(2) == busy);
	chip_packet(ts2_idle, 2, SCT_TYPE_READ, t += 30);
	CHECK(tick_at(2) == known);

	// A lost sync forgets the readings; the next hunt's report on TS1 says nothing of TS2. Its verified report with the
	// inverted flag: the earlier reading was TS2's
	nev = 0;
	chip_packet(lost, sizeof(lost), 0x30, t += 30);
	chip_packet(ts1_busy, 2, SCT_TYPE_READ, t += 30);
	chip_packet(csbk2, sizeof(csbk2), 0x30, t += 30);
	CHECK(tick_at(1) == busy && tick_at(2) == 0);
	chip_packet(ts1_busy_inv, 2, SCT_TYPE_READ, t += 30);
	chip_packet(csbk2, sizeof(csbk2), 0x30, t += 30);
	CHECK(tick_at(1) == busy && tick_at(2) == busy);

	// A simplex channel has no CACH: the ticks carry no slot and no AT
	dmr_config_t dmo = rmo;

	dmo.repeater = false;
	m->configure(&dmo);
	nev = 0;
	chip_packet(ts1_busy, 2, SCT_TYPE_READ, t += 30);
	CHECK(nev == 1 && evs[0].kind == DMR_EV_SLOT_TICK && evs[0].ts == 0 && evs[0].flags == 0);
	keep_ticks = false;
	m->stop();
}

// A call heard from its headers (every one, or two of the lead-in missed): 60 voice bursts on air, the terminator 61
// slots after the last header, its report a little late or a little early. The stack gets exactly 60 voice bursts
// (the count on the slot boundary gave 61 when the terminator's report came after the 61st slot's tick, and bursts
// counted in the missed headers' gap were too many)
static void test_dmr_rx_voice_count(void)
{
	static const uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	static const uint8_t term[16] = { 0x43, DMR_BURST_TERMINATOR_LC, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };

	for (int late = -20; late <= 25; late += 5) {
		for (int gap = 0; gap < 2; gap++) {
		start();
		// eight headers, a slot apart; with gap, the chip misses the third and the fourth
		uint32_t t0 = 1000, t = t0;
		for (int h = 0; h < 8; h++) {
			t = t0 + (uint32_t)h * SCT_DMR_SLOT_MS;
			if (!(gap && (h == 2 || h == 3)))
				chip_packet(hdr, 12, 0x30, t);
			for (uint32_t q = t + 5; q < t + SCT_DMR_SLOT_MS && h < 7; q += 5)
				sct_dmr_poll(q);
		}
		t0 = t;		// the last header
		int voice = 0;
		for (int i = 0; i < nev; i++)
			voice += ev_bursts[i].kind == DMR_BURST_VOICE;
		nev = 0;	// (EV_MAX: the headers and the call's bursts don't all fit)
		uint32_t t_term = (uint32_t)((int32_t)(t0 + 61 * SCT_DMR_SLOT_MS) + late);
		for (t = t0 + 5; t < t_term; t += 5)
			sct_dmr_poll(t);
		chip_packet(term, 12, 0x30, t_term);
		for (t = t_term; t < t_term + 300; t += 5)
			sct_dmr_poll(t);
		for (int i = 0; i < nev; i++)
			voice += ev_bursts[i].kind == DMR_BURST_VOICE;
		CHECK(voice == 60);
		if (voice != 60)
			printf("# terminator %d ms off its slot, %s: %d voice bursts\n", late,
			       gap ? "two headers missed" : "every header", voice);
		}
	}
}

// Direct mode: a call's terminator drops the carrier, then ready again at the board's next reading, so the chip
// searches for sync again even when the next sender keeps the carrier up. Not on a repeater, and not before the
// board gave a carrier
static void test_dmr_rx_end_carrier(void)
{
	static const uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	static const uint8_t term[16] = { 0x43, DMR_BURST_TERMINATOR_LC, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	const uint8_t *d;
	sct_dmr_stats_t st;

	for (int mode = 0; mode < 3; mode++) {
		if (mode == 1) {
			sct_dmr_init(&port);
			nsent = nev = 0;
			fake_now = 0;
			CHECK(m->start(&rmo, on_event, NULL));
			answer_start(10);
		} else {
			start();
		}
		sct_dmr_poll(1000);
		if (mode != 2)
			sct_dmr_carrier(2);
		chip_packet(hdr, 12, 0x30, 1100);
		for (uint32_t t = 1105; t < 2000; t += 5)
			sct_dmr_poll(t);
		int n = nsent;

		chip_packet(term, 12, 0x30, 2000);
		sct_dmr_poll(2005);
		CHECK(nsent == n);	// the sender may go on: not yet
		sct_dmr_poll(2000 + SCT_DMR_END_QUIET_MS);
		d = n < nsent ? sent_field(n, SCT_F_CARRIER_READY, NULL) : NULL;
		CHECK((mode == 0) == (d != NULL && d[0] == 0));
		sct_dmr_get_stats(&st);
		CHECK(st.carrier_rearms == (mode == 0 ? 1u : 0u));
		if (mode == 0) {
			sct_dmr_carrier(2);	// the board's next reading: ready again
			d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
			CHECK(d != NULL && d[0] == 2);
			// A second terminator of the same call: nothing more
			n = nsent;
			chip_packet(term, 12, 0x30, 2200);
			sct_dmr_poll(2200 + SCT_DMR_END_QUIET_MS);
			CHECK(nsent == n);
		}
	}

	// The sender follows its terminator on the same keying with a data header a slot later: the carrier stays
	static const uint8_t dhdr[15] = { SCT_F_DMR_CC, 0x02, 0x43, DMR_BURST_DATA_HEADER, 10, 0x02, 0, 0, 0, 0x09,
					  0x2F, 0x52, 0x5C, 0, 0 };
	start();
	sct_dmr_poll(1000);
	sct_dmr_carrier(2);
	chip_packet(hdr, 12, 0x30, 1100);
	for (uint32_t t = 1105; t < 2000; t += 5)
		sct_dmr_poll(t);
	int n = nsent;

	chip_packet(term, 12, 0x30, 2000);
	for (uint32_t t = 2005; t < 2060; t += 5)
		sct_dmr_poll(t);
	chip_packet(dhdr, 15, 0x30, 2060);
	for (uint32_t t = 2065; t < 2300; t += 5)
		sct_dmr_poll(t);
	for (int i = n; i < nsent; i++) {
		d = sent_field(i, SCT_F_CARRIER_READY, NULL);
		CHECK(d == NULL || d[0] != 0);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.carrier_rearms == 0u);
}

// Slot counts across the ms clock's wrap, and through a stall the driver gives up catching up on: a call's bursts
// step one burst apart from its header, and a repeated header during the call takes the call's next count
static void test_dmr_rx_slot_count(void)
{
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint8_t sync[2] = { SCT_F_DMR_SLOT_FOUND, 0xC4 };	// base station sync, TS2
	uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	const uint32_t t0 = 0xFFFFFF00u;	// 256 ms before the wrap
	bool step = true;

	start();
	m->configure(&rmo);
	sct_dmr_poll(t0);
	chip_packet(sync, 2, 0x30, t0 + 5u);
	nev = 0;
	chip_packet(hdr, 12, 0x30, t0 + 10u);
	CHECK(nev == 1 && ev_bursts[0].kind == DMR_BURST_VOICE_LC_HEADER && (evs[0].arg & 1u) == 1u);
	for (uint32_t t = t0 + 200u; t != t0 + 700u; t += 20u)
		sct_dmr_poll(t);	// across the wrap: A at 100 ms, one every 60 ms
	CHECK(nev == 11);
	sct_dmr_poll(t0 + 1700u);	// a second's stall: a few, then on from now
	CHECK(nev == 15);
	for (int i = 1; i < nev; i++)
		step = step && evs[i].arg == evs[i - 1].arg + 2u && ev_bursts[i].kind == DMR_BURST_VOICE;
	CHECK(step);
	chip_packet(hdr, 12, 0x30, t0 + 1710u);
	CHECK(nev == 16 && ev_bursts[15].kind == DMR_BURST_VOICE_LC_HEADER && evs[15].arg == evs[14].arg + 2u);
	sct_dmr_poll(t0 + 1920u);
	CHECK(nev > 16 && ev_bursts[16].voice_index == 0 && evs[16].arg == evs[15].arg + 2u);
	// The call ends; a new one a second later counts from its air time, well past the wrap
	uint8_t term[16] = { 0x43, DMR_BURST_TERMINATOR_LC | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };

	chip_packet(term, 12, 0x30, t0 + 1930u);
	int n0 = nev;

	chip_packet(hdr, 12, 0x30, t0 + 2930u);
	CHECK(nev == n0 + 1 && evs[n0].arg - evs[n0 - 1].arg >= 30u && evs[n0].arg - evs[n0 - 1].arg <= 36u);
}

// An MBC continuation comes as 12 octets with the CRC zeroed (its CRC has no mask): rebuilt as a CSBK's. Without it
// every MBC (Chan_Freq among them) failed the stack's CRC check
static void test_dmr_rx_mbc_cont(void)
{
	start();
	uint8_t r[32] = { SCT_F_DMR_SLOT_FOUND, 0x02, SCT_F_DMR_CC, 0x02, SCT_F_NEW_EVENT, SCT_EV_DATA_SYNC,
			  0x43, DMR_BURST_MBC_CONT, 12, 0xA8, 0x00, 0x00, 0x00, 0x5B, 0x71, 0x5E, 0x36, 0xEE, 0x74, 0, 0 };
	chip_packet(r, 21, 0x30, 100);
	CHECK(nev == 1 && ev_bursts[0].kind == DMR_BURST_MBC_CONT && ev_bursts[0].len == 12 && ev_bursts[0].crc_ok);
	uint16_t crc = ref_crc(ev_bursts[0].payload, 10);
	CHECK(ev_bursts[0].payload[10] == (crc >> 8) && ev_bursts[0].payload[11] == (crc & 0xFF));
}

// A chip locked to noise or a wrong sync reports slots it never verifies, random color codes and failed frames, with
// the board's carrier steady: only a restart gets it out, so those reports don't put the re-arm off. What a healthy
// channel reports does, and in direct mode any report does (a sender with BS sync has no CACH to verify)
static void test_dmr_carrier_false_lock(void)
{
	static const struct {
		const char *name;
		bool repeater;
		uint8_t slot;		// DMR_SLOT_FOUND each time, 0 none
		uint8_t cc;		// the color code reported, 0xFF: 13 others and ours in turn, 0xFE none
		uint8_t frame;		// a CSBK's flags, 0xFF none
		bool restarts;
		bool monitor;		// digital monitor: the stack's filter takes any color code
	} c[] = {
		{ "unverified slots", true, SCT_SLOT_BS, 0xFE, 0xFF, true, false },
		{ "unverified slots, random color codes", true, SCT_SLOT_BS, 0xFF, 0xFF, true, false },
		{ "failed frames after our color code", true, SCT_SLOT_BS, 0xFF, SCT_PROP_BAD, true, false },
		{ "our color code", true, SCT_SLOT_BS, 2, 0xFF, false, false },
		{ "good frames", true, 0, 0xFE, 0, false, false },
		{ "verified slots", true, SCT_SLOT_BS | SCT_SLOT_VERIFIED, 0xFE, 0xFF, false, false },
		{ "monitor: random color codes", true, SCT_SLOT_BS, 0xFF, 0xFF, true, true },
		{ "monitor: failed frames", true, SCT_SLOT_BS, 0xFF, SCT_PROP_BAD, true, true },
		{ "monitor: our color code", true, SCT_SLOT_BS, 2, 0xFF, false, true },
		{ "monitor: another repeater", true, SCT_SLOT_BS | SCT_SLOT_VERIFIED, 5, 0, false, true },
		{ "direct mode, BS sync", false, SCT_SLOT_BS, 0xFE, 0xFF, false, false },
	};

	for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
		dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = c[i].repeater };
		sct_dmr_stats_t st;
		unsigned k = 0;

		sct_dmr_init(&port);
		nsent = nev = 0;
		fake_now = 0;
		CHECK(m->start(&cfg, on_event, NULL));
		answer_start(10);
		m->set_cc_filter(c[i].monitor ? -1 : 2);
		sct_dmr_poll(1000);
		sct_dmr_carrier(2);
		for (uint32_t t = 1005; t < 21000; t += 5) {
			if (t % 60 == 0) {
				uint8_t b[24] = { 0 };
				uint8_t n = 0;

				if (c[i].cc != 0xFE) {
					uint8_t cc = c[i].cc == 0xFF ? (uint8_t)(2 + k % 14) : c[i].cc;

					b[n++] = SCT_F_DMR_SLOT_TYPE;
					b[n++] = (uint8_t)(cc << 4 | DMR_BURST_CSBK);
				}
				if (c[i].slot != 0) {
					b[n++] = SCT_F_DMR_SLOT_FOUND;
					b[n++] = c[i].slot;
				}
				if (c[i].frame != 0xFF) {
					b[n++] = 0x43;
					b[n++] = (uint8_t)(DMR_BURST_CSBK | c[i].frame);
					b[n++] = 10;
					n = (uint8_t)(n + 10);
				}
				nsent = nev = 0;
				if (c[i].name[0] == 'g' && k == 0) {	// good frames: their color code came once
					uint8_t cc[2] = { SCT_F_DMR_CC, 2 };

					chip_packet(cc, 2, 0x30, t);
				}
				chip_packet(b, n, 0x30, t);
				k++;
			}
			nsent = 0;
			sct_dmr_carrier(2);
			sct_dmr_poll(t);
		}
		sct_dmr_get_stats(&st);
		// About every SCT_DMR_CR_REARM_MS, not faster
		bool ok = c[i].restarts ? st.carrier_rearms >= 7 && st.carrier_rearms <= 10 : st.carrier_rearms == 0;

		if (!ok)
			printf("%s: %u restarts in 20 s\n", c[i].name, (unsigned)st.carrier_rearms);
		CHECK(ok);
	}
}

// A UDT's last block comes with its CRC zeroed: rebuilt over all its blocks, so the stack's check passes. Both slots at
// once, a failed or missing block, a CRC the chip left in place and blocks of other packets
static void udt_send(uint8_t slot2, uint8_t kind, uint8_t flag, const uint8_t *d, uint8_t n, uint32_t t)
{
	uint8_t p[20] = { 0x43, (uint8_t)(kind | (slot2 ? SCT_PROP_TS2 : 0) | flag), n };

	memcpy(&p[3], d, n);
	chip_packet(p, (uint8_t)(3 + n), 0x30, t);
}

static bool udt_ok(const uint8_t blk[][12], uint8_t n)
{
	uint16_t crc = ref_crc(blk[0], (uint16_t)(n * 12 - 2));

	return blk[n - 1][10] == (crc >> 8) && blk[n - 1][11] == (crc & 0xFF);
}

static void test_dmr_rx_udt_crc(void)
{
	static const uint8_t slot[2] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS | SCT_SLOT_VERIFIED };
	dmr_config_t c = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint8_t hdr[10] = { 0x40, 0x04, 0x12, 0xD6, 0x87, 0x01, 0xE2, 0x40, 0x40, 0x1A };	// a reply asked for, 1 block
	static const uint8_t text[12] = { 'd', 'o', 'w', 'n', ' ', '7', 0xFF, 0xFF, 0xFF, 0xFF, 0, 0 };
	uint8_t got[4][12];
	sct_dmr_port_t p = port;

	p.udt_crc_zeroed = true;
	sct_dmr_init(&p);
	nsent = nev = 0;
	fake_now = 0;
	CHECK(m->start(&c, on_event, NULL));
	answer_start(10);
	chip_packet(slot, 2, 0x30, 100);
	uint32_t t = 200;

#define UDT_BLOCK(slot2, flag, d, to) do { \
		nev = 0; \
		udt_send(slot2, DMR_BURST_RATE_12_DATA, flag, d, 12, t += 30); \
		CHECK(nev >= 1 && ev_bursts[0].kind == DMR_BURST_RATE_12_DATA && ev_bursts[0].len == 12); \
		memcpy(to, ev_bursts[0].payload, 12); \
	} while (0)
	// One block, to the radio and to a talkgroup
	for (int group = 0; group < 2; group++) {
		hdr[0] = group ? 0x80 : 0x40;
		udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
		UDT_BLOCK(0, 0, text, got[0]);
		CHECK(memcmp(got[0], text, 10) == 0 && udt_ok(got, 1));
	}
	// A block that failed its check: the stack's fails too
	udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
	UDT_BLOCK(0, SCT_PROP_BAD, text, got[0]);
	CHECK(!udt_ok(got, 1));
	// A CRC the chip left in place, a wrong one too, isn't touched
	uint8_t kept[12];
	memcpy(kept, text, 12);
	kept[10] = 0x12;
	kept[11] = 0x34;
	udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
	UDT_BLOCK(0, 0, kept, got[0]);
	CHECK(memcmp(got[0], kept, 12) == 0);
	// Four blocks on TS1 with one block on TS2 in between: only each last block changes
	uint8_t blk[4][12];
	for (int i = 0; i < 48; i++)
		blk[i / 12][i % 12] = (uint8_t)(i * 7 + 1);
	blk[3][10] = blk[3][11] = 0;
	for (int bad = -1; bad < 4; bad++) {
		uint8_t other[1][12];
		hdr[8] = 0x03;
		udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
		hdr[8] = 0x00;
		udt_send(1, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
		for (int i = 0; i < 4; i++) {
			UDT_BLOCK(0, i == bad ? SCT_PROP_BAD : 0, blk[i], got[i]);
			CHECK(memcmp(got[i], blk[i], i == 3 ? 10 : 12) == 0);
			if (i == 0) {
				UDT_BLOCK(1, 0, text, other[0]);
				CHECK(udt_ok(other, 1));
			}
		}
		CHECK(udt_ok(got, 4) == (bad < 0));
	}
	// The middle block of three missed: the chip leaves the CRC in place, and the last block goes up as it came
	hdr[8] = 0x02;
	udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
	UDT_BLOCK(0, 0, blk[0], got[0]);
	t += 60;
	UDT_BLOCK(0, 0, kept, got[1]);
	CHECK(memcmp(got[0], blk[0], 12) == 0 && memcmp(got[1], kept, 12) == 0);
	// A block missing, or another frame in between: no CRC is made up
	hdr[8] = 0x01;
	udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
	UDT_BLOCK(0, 0, text, got[0]);
	CHECK(memcmp(got[0], text, 12) == 0);
	hdr[8] = 0x00;
	udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
	udt_send(0, DMR_BURST_CSBK, 0, hdr, 10, t += 30);
	UDT_BLOCK(0, 0, text, got[0]);
	CHECK(memcmp(got[0], text, 12) == 0);
	// A block of any other data packet stays as it came
	hdr[0] = 0x42;
	udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
	UDT_BLOCK(0, 0, text, got[0]);
	CHECK(memcmp(got[0], text, 12) == 0);
	// A chip not known to check the CRC it zeroes: nothing is rebuilt
	hdr[0] = 0x40;
	p.udt_crc_zeroed = false;
	udt_send(0, DMR_BURST_DATA_HEADER, 0, hdr, 10, t += 30);
	UDT_BLOCK(0, 0, text, got[0]);
	CHECK(memcmp(got[0], text, 12) == 0);
#undef UDT_BLOCK
}

// An MBC with two continuations (a FID 0x08 packet data grant): the first keeps all 12 octets, and the last's CRC
// covers both continuations, as the stack checks it
static void test_dmr_rx_mbc_two_cont(void)
{
	start();
	uint8_t r[48] = { SCT_F_DMR_SLOT_FOUND, 0x02, SCT_F_DMR_CC, 0x02, SCT_F_NEW_EVENT, SCT_EV_DATA_SYNC,
			  0x43, DMR_BURST_MBC_HEADER, 10, 0xB3, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x03 };
	chip_packet(r, 19, 0x30, 100);
	uint8_t first[12] = { 0x33, 0x08, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x12, 0x34 };
	uint8_t last[12] = { 0xB3, 0x08, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0, 0 };
	uint8_t both[22];

	r[6] = 0x43;
	r[7] = DMR_BURST_MBC_CONT;
	r[8] = 12;
	memcpy(&r[9], first, 12);
	chip_packet(r, 21, 0x30, 160);
	memcpy(&r[9], last, 12);
	chip_packet(r, 21, 0x30, 220);
	CHECK(nev == 3 && ev_bursts[1].kind == DMR_BURST_MBC_CONT && ev_bursts[2].kind == DMR_BURST_MBC_CONT);
	CHECK(!memcmp(ev_bursts[1].payload, first, 12));	// octets 10 and 11 are data here
	memcpy(both, first, 12);
	memcpy(both + 12, last, 10);
	uint16_t crc = ref_crc(both, 22);
	CHECK(ev_bursts[2].payload[10] == (crc >> 8) && ev_bursts[2].payload[11] == (crc & 0xFF));
}

static void test_dmr_rx(void)
{
	start();
	CHECK(!sct_dmr_synced());		// no sync before the chip finds a slot
	// TDMA direct sync on TS2, CC 2, then a CSBK
	uint8_t r[32] = { SCT_F_DMR_SLOT_FOUND, 0x02, SCT_F_DMR_CC, 0x02, SCT_F_NEW_EVENT, SCT_EV_DATA_SYNC,
			  0x43, DMR_BURST_CSBK, 10, 0xBD, 0x00, 0x80, 0x00, 0x00, 0x01, 0x00, 0x00, 0x02, 0x03 };
	chip_packet(r, 19, 0x30, 100);
	CHECK(nev == 1 && evs[0].kind == DMR_EV_BURST_RX);
	const dmr_burst_t *b = &ev_bursts[0];
	CHECK(b->kind == DMR_BURST_CSBK && b->len == 12 && b->crc_ok && b->cc == 2 && b->ts == 2);
	CHECK(b->sync == DMR_SYNC_TS2 && evs[0].arg != 0 && (evs[0].arg & 1u) == 1u);	// TS2: an odd slot count
	uint16_t crc = (uint16_t)(ref_crc(b->payload, 10) ^ 0xA5A5);
	CHECK(b->payload[10] == (crc >> 8) && b->payload[11] == (crc & 0xFF));

	// An FEC error before a rate 1/2 block clears crc_ok
	uint8_t r2[20] = { SCT_F_NEW_EVENT, SCT_EV_DATA_SYNC_FEC, 0x43, DMR_BURST_RATE_12_DATA, 12 };
	chip_packet(r2, 17, 0x30, 160);
	CHECK(nev == 2 && ev_bursts[1].kind == DMR_BURST_RATE_12_DATA && ev_bursts[1].len == 12);
	CHECK(!ev_bursts[1].crc_ok);
	CHECK(evs[1].arg == evs[0].arg + 2u);	// the next burst on TS2, a slot count of its own

	// A superframe's LC (late entry) reaches the stack as voice burst A with the LC embedded, as from a burst modem.
	// On a repeater channel, under base station sync each frame's PROP bit 7 is its slot (TS 2 here)
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };

	m->configure(&rmo);
	uint8_t r3[16] = { SCT_F_DMR_SLOT_FOUND, 0xC4, 0x43, SCT_PROP_VOICE | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	chip_packet(r3, 14, 0x30, 400);
	CHECK(nev == 3);
	b = &ev_bursts[2];
	CHECK(b->kind == DMR_BURST_VOICE && b->voice_index == 0 && b->lc_valid && b->crc_ok && b->lc[5] == 0x09);
	CHECK(b->len == 27);
	CHECK(b->sync == DMR_SYNC_BS && b->ts == 2);
	CHECK((evs[2].arg & 1u) == 1u && (int32_t)(evs[2].arg - evs[1].arg) > 0);

	// The chip plays the call: a voice burst per slot from B on, no payload
	sct_dmr_poll(459);
	CHECK(nev == 3);
	sct_dmr_poll(460);
	CHECK(nev == 4 && evs[3].kind == DMR_EV_BURST_RX && ev_bursts[3].kind == DMR_BURST_VOICE);
	CHECK(ev_bursts[3].voice_index == 1 && ev_bursts[3].len == 27 && ev_bursts[3].ts == 2 && ev_bursts[3].crc_ok);
	sct_dmr_poll(520);
	CHECK(nev == 5 && ev_bursts[4].voice_index == 2);
	// The slot counter steps by two per voice burst on its slot's parity: the stack reads parity as the slot (issue
	// 1731: a counter stepping by one dropped every other burst as the other slot's)
	CHECK(evs[3].arg == evs[2].arg + 2u && evs[4].arg == evs[3].arg + 2u);

	// Sync lost ends it, and the chip has no sync after it (sct_dmr_synced)
	CHECK(sct_dmr_synced());
	uint8_t r4[2] = { SCT_F_NEW_EVENT, SCT_EV_SYNC_LOST };
	chip_packet(r4, 2, 0x30, 800);
	CHECK(nev == 6 && evs[5].kind == DMR_EV_SYNC_LOST);
	CHECK(!sct_dmr_synced());
	sct_dmr_poll(900);
	CHECK(nev == 6);

	// A header starts the bursts at A, counted half a slot after its time on air; a stalled poll gives at most a few,
	// then the terminator stops them
	uint8_t r5[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	chip_packet(r5, 12, 0x30, 1000);
	CHECK(nev == 7 && ev_bursts[6].kind == DMR_BURST_VOICE_LC_HEADER && ev_bursts[6].lc_valid);
	sct_dmr_poll(1209);
	CHECK(nev == 7);			// held: another header may come
	sct_dmr_poll(1210);
	CHECK(nev == 10 && ev_bursts[7].voice_index == 0 && ev_bursts[8].voice_index == 1 &&
	      ev_bursts[9].voice_index == 2);
	// The ones due by then went together, each with its own due slot, not the time it went (issue 1731)
	CHECK(evs[7].arg == evs[6].arg + 2u && evs[8].arg == evs[7].arg + 2u && evs[9].arg == evs[8].arg + 2u);
	sct_dmr_poll(3000);
	CHECK(nev == 14);
	// Fallen far behind, it gives a few and starts again from now, the count still a burst apart: a jump would read
	// as bursts lost (and a privacy call's key stream a superframe ahead)
	CHECK(evs[13].arg == evs[9].arg + 8u);
	sct_dmr_poll(3059);
	CHECK(nev == 14);
	uint8_t r6[16] = { 0x43, DMR_BURST_TERMINATOR_LC | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	chip_packet(r6, 12, 0x30, 3060);
	CHECK(nev == 15 && ev_bursts[14].kind == DMR_BURST_TERMINATOR_LC);
	CHECK((evs[14].arg & 1u) == 1u && (int32_t)(evs[14].arg - evs[13].arg) > 0);
	sct_dmr_poll(3200);
	CHECK(nev == 15);

	// Every header reported (DMR_CALL_OPTION byte 3): a repeat starts the bursts at A again, a superframe's LC
	// doesn't, and a second terminator after the end changes nothing
	chip_packet(r5, 12, 0x30, 4000);
	CHECK(nev == 16 && ev_bursts[15].kind == DMR_BURST_VOICE_LC_HEADER);
	sct_dmr_poll(4090);
	CHECK(nev == 16);			// burst A's time, held
	chip_packet(r5, 12, 0x30, 4100);
	CHECK(nev == 17 && ev_bursts[16].kind == DMR_BURST_VOICE_LC_HEADER);
	sct_dmr_poll(4309);
	CHECK(nev == 17);
	sct_dmr_poll(4310);
	CHECK(nev == 20 && ev_bursts[17].voice_index == 0 && ev_bursts[19].voice_index == 2);
	CHECK(evs[17].arg == evs[16].arg + 2u);	// A from the header that started it
	// The call's own LC from a superframe is dropped: the stack would take it for a header and restart at A
	chip_packet(r3, 14, 0x30, 4320);
	sct_dmr_poll(4370);
	CHECK(nev == 21 && ev_bursts[20].kind == DMR_BURST_VOICE && ev_bursts[20].voice_index == 3);
	// ... another LC (a new talker) goes through in place of the next voice burst, and the bursts go on from it
	uint8_t r7[16] = { 0x43, SCT_PROP_VOICE | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x53, 0x5C };
	chip_packet(r7, 12, 0x30, 4380);
	CHECK(nev == 22 && ev_bursts[21].kind == DMR_BURST_VOICE && ev_bursts[21].voice_index == 4);
	CHECK(ev_bursts[21].lc_valid && ev_bursts[21].lc[7] == 0x53);
	CHECK(evs[21].arg == evs[20].arg + 2u);
	sct_dmr_poll(4439);
	CHECK(nev == 22);
	sct_dmr_poll(4440);
	CHECK(nev == 23 && ev_bursts[22].voice_index == 5 && !ev_bursts[22].lc_valid);
	chip_packet(r6, 12, 0x30, 4450);
	chip_packet(r6, 12, 0x30, 4500);
	sct_dmr_poll(4600);
	CHECK(nev == 25 && ev_bursts[23].kind == DMR_BURST_TERMINATOR_LC && ev_bursts[24].kind == DMR_BURST_TERMINATOR_LC);
	nev = 6;

	// Nothing reported while transmitting; a garbled packet is counted
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	chip_packet(r, 19, 0x30, 900);
	CHECK(nev == 6);
	uint8_t junk[4] = { 0x03, 0x00, 0x00, 0x00 };
	chip_packet(junk, 4, 0x30, 900);
	sct_dmr_stats_t st;
	sct_dmr_get_stats(&st);
	CHECK(st.rx_bad == 1 && st.rx_frames == 11 && st.rx_fec == 1 && st.rx_voice == 16);
}

// A CSBK that failed its CRC (PROP bit 6, as a trunked control channel's often do) goes up with crc_ok clear and a
// CRC that fails the stack's own check, the same each time for the same octets
static void test_dmr_rx_bad_crc(void)
{
	start();
	uint8_t r[16] = { 0x43, DMR_BURST_CSBK | SCT_PROP_BAD, 10, 0x19, 0x10, 0x09, 0x00, 0xF6, 0x9C, 0xD1, 0x00, 0x00,
			  0x00 };
	chip_packet(r, 13, 0x30, 100);
	CHECK(nev == 1 && ev_bursts[0].kind == DMR_BURST_CSBK && ev_bursts[0].len == 12 && !ev_bursts[0].crc_ok);
	uint16_t crc = (uint16_t)(ref_crc(ev_bursts[0].payload, 10) ^ 0xA5A5);
	CHECK(ev_bursts[0].payload[0] == 0x19 && ((ev_bursts[0].payload[10] << 8) | ev_bursts[0].payload[11]) != crc);
	chip_packet(r, 13, 0x30, 130);
	CHECK(nev == 2 && memcmp(ev_bursts[1].payload, ev_bursts[0].payload, 12) == 0);
	// A superframe's LC that failed starts no call
	static const uint8_t sf[16] = { 0x43, SCT_PROP_VOICE | SCT_PROP_BAD, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	chip_packet(sf, 12, 0x30, 160);
	for (uint32_t t = 165; t < 400; t += 5)
		sct_dmr_poll(t);
	CHECK(nev == 2);
	// A failed data block under MS sync goes up for the stack's packet CRC (a defined short data packet's last block
	// fails the chip's own check)
	static const uint8_t ms[2] = { SCT_F_DMR_SLOT_FOUND, 0x00 };
	static const uint8_t blk[16] = { 0x43, 7 | SCT_PROP_BAD | SCT_PROP_TS2, 12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
	chip_packet(ms, 2, 0x30, 395);
	chip_packet(blk, 15, 0x30, 398);
	CHECK(nev == 3 && ev_bursts[2].kind == 7 && !ev_bursts[2].crc_ok && ev_bursts[2].payload[0] == 1);
	nev = 2;
	// Junk from an empty slot (base station sync without CACH): a failed data block or header is dropped
	static const uint8_t bs[2] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS };
	static const uint8_t bhdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_BAD, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52,
					  0x5C };
	chip_packet(bs, 2, 0x30, 399);
	chip_packet(blk, 15, 0x30, 400);
	chip_packet(bhdr, 12, 0x30, 430);
	CHECK(nev == 2);
	// A dropped frame takes its FEC error event along: the next frame, a good one, goes up good
	uint8_t p[20] = { SCT_F_NEW_EVENT, SCT_EV_DATA_SYNC_FEC };
	memcpy(p + 2, blk, 15);
	chip_packet(p, 17, 0x30, 440);
	uint8_t good[16];
	memcpy(good, r, 13);
	good[1] = DMR_BURST_CSBK;
	chip_packet(good, 13, 0x30, 450);
	CHECK(nev == 3 && ev_bursts[2].kind == DMR_BURST_CSBK && ev_bursts[2].crc_ok);
	// In a call, a failed CSBK is dropped too: it would step the call's burst count
	static const uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	chip_packet(hdr, 12, 0x30, 460);
	int ncall = nev;
	chip_packet(r, 13, 0x30, 470);
	bool csbk = false;
	for (int i = ncall; i < nev; i++)
		csbk |= ev_bursts[i].kind == DMR_BURST_CSBK;
	CHECK(ncall == 4 && !csbk);
	sct_dmr_stats_t st;
	sct_dmr_get_stats(&st);
	CHECK(st.rx_frames == 10 && st.rx_fec == 8);
	sct_dmr_modem.stop();
}

// A composite control channel (a CACH): a call on TS 2 drops TS 2's failed CSBKs, not the control channel's on TS 1
static void test_dmr_rx_bad_crc_slotted(void)
{
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };

	start();
	m->configure(&rmo);
	static const uint8_t hdr2[16] = { SCT_F_DMR_SLOT_FOUND, 0x80, 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0,
					  0, 0, 0, 0, 0x09, 0x2F, 0x60, 0x5C };
	uint8_t c[16] = { 0x43, DMR_BURST_CSBK | SCT_PROP_BAD, 10, 0x19, 0x10, 0x09, 0x00, 0xF6, 0x9C, 0xD1, 0x00, 0x00,
			  0x00 };
	chip_packet(hdr2, 14, 0x30, 100);
	CHECK(nev == 1 && ev_bursts[0].ts == 2);
	chip_packet(c, 13, 0x30, 130);
	CHECK(nev == 2 && ev_bursts[1].kind == DMR_BURST_CSBK && ev_bursts[1].ts == 1 && !ev_bursts[1].crc_ok);
	c[1] |= SCT_PROP_TS2;
	chip_packet(c, 13, 0x30, 160);
	CHECK(nev == 2);
	sct_dmr_modem.stop();
}

// CARRIER_READY: the board's value, sent on a change in receive only, and again at each return to receive
// An LC after an FEC error starts no call: a header goes to the stack with its CRC failed and no voice bursts follow,
// a superframe's LC is dropped, and the next LC the chip reports (the same one) starts the call as a late entry
static void test_dmr_rx_fec_lc(void)
{
	static const uint8_t fec[2] = { SCT_F_NEW_EVENT, SCT_EV_DATA_SYNC_FEC };
	static const uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	static const uint8_t sf[16] = { 0x43, SCT_PROP_VOICE, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	static const uint8_t term[16] = { 0x43, DMR_BURST_TERMINATOR_LC, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	uint8_t p[20];

	start();
	memcpy(p, fec, 2);
	memcpy(p + 2, hdr, 12);
	chip_packet(p, 14, 0x30, 1000);
	CHECK(nev == 1 && ev_bursts[0].kind == DMR_BURST_VOICE_LC_HEADER && !ev_bursts[0].crc_ok);
	CHECK(!ev_bursts[0].lc_valid && ev_bursts[0].lc[7] == 0x52);
	for (uint32_t t = 1005; t < 1400; t += 5)
		sct_dmr_poll(t);
	CHECK(nev == 1);			// no call: no voice bursts

	// A superframe's LC after an FEC error is dropped
	memcpy(p + 2, sf, 12);
	chip_packet(p, 14, 0x30, 1400);
	sct_dmr_poll(1500);
	CHECK(nev == 1);

	// The next superframe's LC, the same one, starts the call as a late entry: the header's wasn't kept
	chip_packet(sf, 12, 0x30, 1760);
	CHECK(nev == 2 && ev_bursts[1].kind == DMR_BURST_VOICE && ev_bursts[1].voice_index == 0);
	CHECK(ev_bursts[1].lc_valid && ev_bursts[1].crc_ok && ev_bursts[1].lc[7] == 0x52);
	sct_dmr_poll(1820);
	CHECK(nev == 3 && ev_bursts[2].voice_index == 1);

	// A header with an FEC error during the call is passed on and doesn't restart the count
	memcpy(p + 2, hdr, 12);
	chip_packet(p, 14, 0x30, 1830);
	CHECK(nev == 4 && !ev_bursts[3].crc_ok);
	sct_dmr_poll(1880);
	CHECK(nev == 5 && ev_bursts[4].voice_index == 2);

	// A terminator after an FEC error still ends the call
	memcpy(p + 2, term, 12);
	chip_packet(p, 14, 0x30, 1890);
	CHECK(nev == 6 && ev_bursts[5].kind == DMR_BURST_TERMINATOR_LC && !ev_bursts[5].crc_ok && !ev_bursts[5].lc_valid);
	sct_dmr_poll(2200);
	CHECK(nev == 6);
}

static void test_dmr_carrier(void)
{
	const uint8_t *d;
	sct_dmr_stats_t st;

	start();
	sct_dmr_poll(1000);
	CHECK(nsent == 4);			// the board said nothing yet: nothing sent
	sct_dmr_carrier(2);
	CHECK(nsent == 5 && sent[4].pkt[5] == SCT_TYPE_CONTROL);
	d = sent_field(4, SCT_F_CARRIER_READY, NULL);
	CHECK(d != NULL && d[0] == 2);
	sct_dmr_carrier(2);
	sct_dmr_poll(1010);
	CHECK(nsent == 5);			// no change, nothing more
	// A loss goes out only once it has lasted the hold: the gaps between one station's bursts don't
	sct_dmr_carrier(0);
	sct_dmr_poll(1040);
	CHECK(nsent == 5);
	sct_dmr_poll(1070);
	sct_dmr_carrier(2);
	sct_dmr_carrier(0);
	sct_dmr_poll(1070 + SCT_DMR_CR_HOLD_MS - 10);
	CHECK(nsent == 5);
	sct_dmr_poll(1070 + SCT_DMR_CR_HOLD_MS);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(nsent == 6 && d != NULL && d[0] == 0);
	sct_dmr_carrier(2);
	CHECK(nsent == 7);

	// Transmitting: nothing, and the reading from before doesn't come back after it
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	int n = nsent;
	sct_dmr_carrier(2);
	sct_dmr_poll(1500);
	CHECK(nsent == n);
	m->tx_abort();
	sct_dmr_poll(1510);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(d != NULL && d[0] == 0);		// receive again: "lost" until the board's next reading
	sct_dmr_carrier(2);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(d != NULL && d[0] == 2);

	// A receive restart (WORK_MODE receive) sends the current value again
	n = nsent;
	m->rx_restart();
	sct_dmr_poll(1520);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(nsent == n + 3 && d != NULL && d[0] == 2);
	sct_dmr_get_stats(&st);
	CHECK(st.carrier == 2 && st.carrier_sent == 6);

	// Stopped: nothing
	m->stop();
	n = nsent;
	sct_dmr_carrier(0);
	CHECK(nsent == n);
}

// Ready held SCT_DMR_CR_REARM_MS with nothing heard from the chip: lost, then ready again. A slot report (the chip
// synced) pushes the next one back; a steady "ready" from the board never stops it
static void test_dmr_carrier_rearm(void)
{
	static const uint8_t slot[2] = { SCT_F_DMR_SLOT_FOUND, 0x80 };
	const uint8_t *d;
	sct_dmr_stats_t st;

	start();
	sct_dmr_poll(1000);
	sct_dmr_carrier(2);
	int n = nsent;
	sct_dmr_poll(1000 + SCT_DMR_CR_REARM_MS - 10);
	sct_dmr_carrier(2);
	CHECK(nsent == n);
	sct_dmr_poll(1000 + SCT_DMR_CR_REARM_MS);
	sct_dmr_carrier(2);
	CHECK(nsent == n + 2);
	d = sent_field(n, SCT_F_CARRIER_READY, NULL);
	CHECK(d != NULL && d[0] == 0);
	d = sent_field(n + 1, SCT_F_CARRIER_READY, NULL);
	CHECK(d != NULL && d[0] == 2);
	// The chip found a slot just before the next one was due: none
	n = nsent;
	chip_packet(slot, sizeof slot, SCT_TYPE_READ, 1000 + 2 * SCT_DMR_CR_REARM_MS - 100);
	sct_dmr_poll(1000 + 2 * SCT_DMR_CR_REARM_MS);
	CHECK(nsent == n);
	sct_dmr_poll(1000 + 3 * SCT_DMR_CR_REARM_MS - 100);
	CHECK(nsent == n + 1);			// lost; ready again at the board's next reading
	sct_dmr_carrier(2);
	CHECK(nsent == n + 2);
	sct_dmr_get_stats(&st);
	CHECK(st.carrier_rearms == 2 && st.carrier == 2);
	// No carrier from the board: nothing to re-arm
	sct_dmr_carrier(0);
	sct_dmr_poll(1000 + 3 * SCT_DMR_CR_REARM_MS + SCT_DMR_CR_HOLD_MS);
	n = nsent;
	sct_dmr_poll(1000 + 6 * SCT_DMR_CR_REARM_MS);
	CHECK(nsent == n);
	m->stop();
}

// The board's carrier gone for the hold ends a call the chip plays (its terminators missed on a weak signal): the
// paced voice stops with SYNC_LOST, no seconds-long wait for the chip's own
static void test_dmr_carrier_ends_call(void)
{
	start();
	sct_dmr_carrier(2);
	uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	chip_packet(hdr, 12, 0x30, 1000);
	sct_dmr_poll(1090);
	sct_dmr_carrier(2);			// the board's reading at each status poll
	sct_dmr_poll(1150);
	sct_dmr_carrier(2);
	sct_dmr_poll(1210);
	sct_dmr_carrier(2);
	int n = nev;
	CHECK(n >= 3 && ev_bursts[n - 1].kind == DMR_BURST_VOICE);
	sct_dmr_carrier(0);			// the signal goes, the chip says nothing
	sct_dmr_poll(1210 + SCT_DMR_CR_HOLD_MS - 10);
	CHECK(evs[nev - 1].kind != DMR_EV_SYNC_LOST);	// within the hold the bursts go on
	n = nev;
	sct_dmr_poll(1210 + SCT_DMR_CR_HOLD_MS);
	CHECK(nev > n && evs[nev - 1].kind == DMR_EV_SYNC_LOST);
	n = nev;
	sct_dmr_poll(3000);
	CHECK(nev == n);			// no more paced bursts

	// A loss with no call playing reports nothing
	sct_dmr_carrier(2);
	sct_dmr_carrier(0);
	sct_dmr_poll(3000 + SCT_DMR_CR_HOLD_MS);
	CHECK(nev == n);
}

// The health keys (hal_dmr_modem_t.health): a transmission whose drain hears nothing from the chip, and a received
// voice burst skipped because the poll came too late to catch up
static void test_dmr_health(void)
{
	dmr_modem_health_t h;

	start();
	CHECK(m->health != NULL);
	m->health(&h);
	CHECK(h.stalls == 0 && h.stuck == 0 && h.first_ms == 0);

	// Nothing sent: an empty transmission's drain time-out is no stall
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->tx_end();
	sct_dmr_poll(100);
	sct_dmr_poll(100 + SCT_DMR_DONE_MS);
	m->health(&h);
	CHECK(h.stalls == 0);

	// A call heard, then a poll late by more than the four bursts a poll catches up
	uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER | SCT_PROP_TS2, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	chip_packet(hdr, 12, 0x30, 1000);
	sct_dmr_poll(1060);
	m->health(&h);
	CHECK(h.stuck == 0);
	sct_dmr_poll(1060 + 3 * SCT_DMR_SLOT_MS);	// late, but caught up
	m->health(&h);
	CHECK(h.stuck == 0);
	sct_dmr_poll(1060 + 10 * SCT_DMR_SLOT_MS);
	m->health(&h);
	CHECK(h.stuck == 1 && h.first_ms == 1060 + 10 * SCT_DMR_SLOT_MS);

	// A frame sent, then not a word from the chip until the drain time-out: a stall, the first loss kept
	sct_dmr_carrier(0);
	sct_dmr_poll(5000 + SCT_DMR_CR_HOLD_MS);
	dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(m->tx_queue(&b));
	m->tx_end();
	uint32_t t = 6000;
	for (int i = 0; i < 40; i++)
		sct_dmr_poll(t += 30);
	m->health(&h);
	CHECK(h.stalls == 1 && h.stuck == 1 && h.first_ms == 1060 + 10 * SCT_DMR_SLOT_MS);
}

static const sct_dmr_port_t port_probe = { .send = d_send, .call_option = { 0x42, 0x00, 0x31, 0x07, 0x00 },
					   .ready = d_ready, .lock = d_lock, .unlock = d_unlock, .probe_ms = 500 };

static bool sent_probe(int i)
{
	return i < nsent && sent[i].len >= 7 && sent[i].pkt[5] == SCT_TYPE_READ && sent[i].pkt[6] == SCT_F_WORK_MODE;
}

// Idle in receive, a READ of WORK_MODE every probe_ms; after ACK 0x0F (a slipped link) and a quiet SCT_DMR_RESYNC_MS,
// the start again
static void test_dmr_probe_resync(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	static const uint8_t slot_ok[] = { SCT_F_DMR_CALL_SLOT, SCT_ACK_OK };
	static const uint8_t slip[] = { SCT_F_ACK, SCT_ACK_SLIPPED };
	sct_dmr_stats_t st;
	const uint8_t *d;

	sct_dmr_init(&port_probe);
	nsent = nev = 0;
	fake_now = 0;
	sct_dmr_poll(0);
	CHECK(m->start(&cfg, on_event, NULL));
	int n = nsent;
	sct_dmr_poll(400);
	CHECK(nsent == n);			// the start not answered yet: no probe
	chip_packet(slot_ok, 2, SCT_TYPE_DMR, 400);
	sct_dmr_poll(500);
	CHECK(nsent == n);			// quiet both ways for probe_ms: 500 since the send, 100 since the answer
	sct_dmr_poll(899);
	CHECK(nsent == n);
	sct_dmr_poll(900);
	CHECK(nsent == n + 1 && sent_probe(n));
	sct_dmr_poll(1399);
	CHECK(nsent == n + 1);
	sct_dmr_poll(1400);
	CHECK(nsent == n + 2 && sent_probe(n + 1));

	// A call heard: the chip's reports every slot keep probes away
	static const uint8_t ev[] = { SCT_F_NEW_EVENT, SCT_EV_VOICE_SYNC };
	for (uint32_t t = 1500; t < 3000; t += 60) {
		chip_packet(ev, 2, 0x30, t);
		sct_dmr_poll(t);
	}
	CHECK(nsent == n + 2);
	sct_dmr_poll(2940 + 499);
	CHECK(nsent == n + 2);
	sct_dmr_poll(2940 + 500);
	CHECK(nsent == n + 3 && sent_probe(n + 2));
	n++;

	// Slipped: two answers, the set-up again only once they stop
	chip_packet(slip, 2, SCT_TYPE_READ, 3500);
	sct_dmr_poll(3500 + SCT_DMR_RESYNC_MS - 1);
	chip_packet(slip, 2, SCT_TYPE_READ, 3520);
	sct_dmr_poll(3520 + SCT_DMR_RESYNC_MS - 1);
	CHECK(nsent == n + 2);
	sct_dmr_poll(3520 + SCT_DMR_RESYNC_MS);
	CHECK(nsent == n + 2 + 4);		// the start again, as test_dmr_start's
	d = sent_field(n + 2, SCT_F_PROCESS_MODE, NULL);
	CHECK(d != NULL && d[0] == 0x02);
	d = sent_field(n + 3, SCT_F_DMR_CC, NULL);
	CHECK(d != NULL && d[0] == 2);
	chip_packet(slot_ok, 2, SCT_TYPE_DMR, 3520 + SCT_DMR_RESYNC_MS);
	sct_dmr_poll(3520 + 3 * SCT_DMR_RESYNC_MS);
	CHECK(nsent == n + 6);			// once
	sct_dmr_get_stats(&st);
	CHECK(st.resyncs == 1 && st.probes == 3 && st.last_nak == SCT_ACK_SLIPPED);

	// The board's carrier there: no probe however quiet; gone: probes again, probe_ms after it was last there
	sct_dmr_poll(4000);
	sct_dmr_carrier(2);
	n = nsent;
	for (uint32_t t = 4000; t <= 5000; t += 10)
		sct_dmr_poll(t);
	bool probed = false;
	for (int i = n; i < nsent; i++)
		probed |= sent_probe(i);
	CHECK(!probed);
	sct_dmr_carrier(0);
	uint32_t t_probe = 0;
	for (uint32_t t = 5000; t <= 7000 && t_probe == 0; t += 10) {
		sct_dmr_poll(t);
		if (sent_probe(nsent - 1))
			t_probe = t;
	}
	CHECK(t_probe >= 5000 + 500 && t_probe <= 6000);

	// Without probe_ms: never a probe
	start();
	chip_packet(slot_ok, 2, SCT_TYPE_DMR, 0);
	n = nsent;
	sct_dmr_poll(5000);
	CHECK(nsent == n);
}

// Under base station sync with no CACH the chip also decodes the empty slot: an LC header there with a color code
// the channel doesn't use starts no call (no voice bursts made up for it); with the channel's, one does
static void test_dmr_rx_other_cc(void)
{
	uint8_t junk[16] = { SCT_F_DMR_CC, 0x03, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	uint8_t good[16] = { SCT_F_DMR_CC, 0x01, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };

	start();
	m->set_cc_filter(1);
	chip_packet(junk, 14, 0x30, 1000);
	for (uint32_t t = 1000; t <= 2000; t += 20)
		sct_dmr_poll(t);
	CHECK(count_ev(DMR_EV_BURST_RX) == 0);
	chip_packet(good, 14, 0x30, 3000);
	for (uint32_t t = 3000; t <= 4000; t += 20)
		sct_dmr_poll(t);
	CHECK(count_ev(DMR_EV_BURST_RX) >= 10);

	// Any color code heard (no filter): the other one counts
	start();
	chip_packet(junk, 14, 0x30, 1000);
	for (uint32_t t = 1000; t <= 2000; t += 20)
		sct_dmr_poll(t);
	CHECK(count_ev(DMR_EV_BURST_RX) >= 10);
}

// The health tracker alone: a run of misses is a fault, restarts back off, an answer after one counts as a recovery
static void test_health_tracker(void)
{
	sct_health_t h;

	sct_health_init(&h);
	CHECK(!sct_health_due(&h, 0));
	sct_health_miss(&h, 100);
	sct_health_miss(&h, 200);
	sct_health_answer(&h, false, 250);	// an answer between: the run starts over
	sct_health_miss(&h, 300);
	sct_health_miss(&h, 400);
	CHECK(h.fault == SCT_FAULT_NONE);
	sct_health_miss(&h, 500);
	CHECK(h.fault == SCT_FAULT_SILENT && h.faults == 1 && sct_health_due(&h, 500));
	CHECK(strcmp(sct_fault_name(h.fault), "silent") == 0);

	// Restarts: at once, then 1 s, 5 s, then every 30 s
	sct_health_tried(&h, true, 500);
	CHECK(!sct_health_due(&h, 1499) && sct_health_due(&h, 1500));
	sct_health_tried(&h, false, 1500);
	CHECK(h.fault == SCT_FAULT_BOOT && !sct_health_due(&h, 6499) && sct_health_due(&h, 6500));
	sct_health_tried(&h, true, 6500);
	CHECK(!sct_health_due(&h, 36499) && sct_health_due(&h, 36500));
	sct_health_tried(&h, true, 36500);
	CHECK(!sct_health_due(&h, 66499) && sct_health_due(&h, 66500));
	sct_health_answer(&h, false, 40000);
	CHECK(h.fault == SCT_FAULT_NONE && h.recovers == 1 && !sct_health_due(&h, 70000));

	// Failing again soon after: the back-off goes on, no restart loop
	sct_health_fail(&h, SCT_FAULT_MODE, 41000);
	CHECK(h.fault == SCT_FAULT_MODE && h.faults == 2 && !sct_health_due(&h, 41000) && sct_health_due(&h, 71000));
	sct_health_answer(&h, false, 42000);	// any answer: still a mode the chip didn't take
	CHECK(h.fault == SCT_FAULT_MODE);
	sct_health_miss(&h, 42100);
	sct_health_miss(&h, 42200);
	sct_health_miss(&h, 42300);	// misses don't make the mode fault one any answer ends
	sct_health_answer(&h, false, 42400);
	CHECK(h.fault == SCT_FAULT_MODE);
	sct_health_answer(&h, true, 43000);	// ended without a restart: no recovery counted
	CHECK(h.fault == SCT_FAULT_NONE && h.recovers == 1);

	// Healthy long enough: the next fault restarts at once again
	sct_health_fail(&h, SCT_FAULT_MODE, 43000 + SCT_HEALTH_STABLE_MS);
	CHECK(sct_health_due(&h, 43000 + SCT_HEALTH_STABLE_MS) && h.tries == 0);

	// due_soon: the back-off's long waits cut to SCT_HEALTH_SOON_MS after the last restart
	sct_health_init(&h);
	CHECK(!sct_health_due_soon(&h, 0));
	sct_health_fail(&h, SCT_FAULT_MODE, 100);
	CHECK(sct_health_due_soon(&h, 100));
	sct_health_tried(&h, true, 3000);
	sct_health_tried(&h, true, 4000);
	sct_health_tried(&h, true, 9000);	// the next wait 30 s
	CHECK(!sct_health_due(&h, 11000) && !sct_health_due_soon(&h, 10999) && sct_health_due_soon(&h, 11000));
	sct_health_answer(&h, true, 10500);
	CHECK(!sct_health_due_soon(&h, 20000));
	// Only the first SCT_HEALTH_SOON_TRIES restarts, and never after a failed boot
	sct_health_fail(&h, SCT_FAULT_SILENT, 20000);
	uint32_t t = 20000;
	for (int k = 0; k < SCT_HEALTH_SOON_TRIES - 3; k++) {
		CHECK(sct_health_due_soon(&h, t + SCT_HEALTH_SOON_MS));
		t += SCT_HEALTH_SOON_MS;
		sct_health_tried(&h, true, t);
	}
	CHECK(h.tries == SCT_HEALTH_SOON_TRIES && !sct_health_due_soon(&h, t + SCT_HEALTH_SOON_MS) &&
	      sct_health_due_soon(&h, t + 30000));
	sct_health_init(&h);
	sct_health_fail(&h, SCT_FAULT_SILENT, 0);
	sct_health_tried(&h, true, 3000);
	sct_health_tried(&h, false, 6000);	// the boot failed: the next wait 5 s
	CHECK(h.fault == SCT_FAULT_BOOT && !sct_health_due_soon(&h, 6000 + SCT_HEALTH_SOON_MS) &&
	      sct_health_due_soon(&h, 11000));
	// A stream fault over a mode, boot or silent fault gives that one back when the stream closes or its audio returns;
	// audio, an answer, ends a silent one
	static const uint8_t under[] = { SCT_FAULT_MODE, SCT_FAULT_BOOT, SCT_FAULT_SILENT };
	for (unsigned k = 0; k < sizeof(under); k++) {
		for (int heard = 0; heard < 2; heard++) {
			sct_health_init(&h);
			if (under[k] == SCT_FAULT_BOOT)
				sct_health_tried(&h, false, 100);
			else if (under[k] == SCT_FAULT_SILENT)
				for (int i = 0; i < SCT_HEALTH_MISSES; i++)
					sct_health_miss(&h, 100);
			else
				sct_health_fail(&h, SCT_FAULT_MODE, 100);
			sct_health_fail(&h, SCT_FAULT_STREAM, 200);
			sct_health_fail(&h, SCT_FAULT_STREAM, 250);
			CHECK(h.fault == SCT_FAULT_STREAM);
			sct_health_stream_end(&h, heard, 300);
			CHECK(h.fault == (heard && under[k] != SCT_FAULT_MODE ? SCT_FAULT_NONE : under[k]));
		}
	}
	// Silent while the stream's fault stands: the close gives a silent fault, unless something answered meanwhile
	sct_health_init(&h);
	sct_health_fail(&h, SCT_FAULT_STREAM, 100);
	for (int i = 0; i < SCT_HEALTH_MISSES; i++)
		sct_health_miss(&h, 200);
	CHECK(h.fault == SCT_FAULT_STREAM);
	sct_health_stream_end(&h, false, 300);
	CHECK(h.fault == SCT_FAULT_SILENT);
	sct_health_init(&h);
	sct_health_fail(&h, SCT_FAULT_STREAM, 100);
	for (int i = 0; i < SCT_HEALTH_MISSES; i++)
		sct_health_miss(&h, 200);
	sct_health_answer(&h, false, 250);
	sct_health_stream_end(&h, false, 300);
	CHECK(h.fault == SCT_FAULT_NONE);
	// A stream that closes and reopens (a trunked call changing phase) can't put off the restart owed: each new
	// fault keeps the time the one its close ended had, past SCT_HEALTH_SOON_TRIES too
	sct_health_init(&h);
	sct_health_fail(&h, SCT_FAULT_STREAM, 1000);
	for (int k = 0; k < SCT_HEALTH_SOON_TRIES; k++)
		sct_health_tried(&h, true, 1000);
	for (uint32_t at = 2000; at < 6000; at += 2000) {
		sct_health_stream_end(&h, false, at);
		CHECK(h.fault == SCT_FAULT_NONE);
		sct_health_fail(&h, SCT_FAULT_STREAM, at + 1000);
		CHECK(!sct_health_due_soon(&h, 30999) && sct_health_due_soon(&h, 31000));
	}
	// A restart ends that: the next fault after it gets its own back-off again
	sct_health_tried(&h, true, 31000);
	sct_health_answer(&h, true, 32000);
	sct_health_fail(&h, SCT_FAULT_STREAM, 33000);
	CHECK(!sct_health_due(&h, 33000 + 29999) && sct_health_due(&h, 33000 + 30000));
}

static void answer_start(uint32_t now)
{
	static const uint8_t a[] = { SCT_F_DMR_CALL_SLOT, SCT_ACK_OK };

	chip_packet(a, sizeof(a), SCT_TYPE_DMR, now);
}

// The engine: a start the chip never answers is a fault the core sees; a restart starts DMR again and an answer ends
// the fault
static void test_board_answer(void)
{
	sct_health_t sh;

	sct_dmr_init(&port);
	sct_dmr_board_answer(false, 100);
	sct_dmr_board_answer(false, 200);
	CHECK(!sct_dmr_restart_due(200));
	sct_dmr_board_answer(false, 300);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_SILENT && sct_dmr_restart_due(300));
	sct_dmr_restarted(true, 400);		// not started (FM): the boot is the answer
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_NONE && sh.recovers == 1);
	sct_dmr_board_answer(false, 500);
	sct_dmr_board_answer(true, 600);	// one answer ends the run of misses
	sct_dmr_board_answer(false, 700);
	sct_dmr_board_answer(false, 800);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_NONE);
}

static void test_dmr_restart(void)
{
	dmr_modem_health_t h;
	sct_health_t sh;

	start();
	answer_start(10);
	sct_dmr_poll(10 + SCT_DMR_START_WAIT_MS);
	memset(&h, 0, sizeof h);
	m->health(&h);
	CHECK(!h.fault && h.recovers == 0 && !sct_dmr_restart_due(2000));

	// The chip goes silent: the next start isn't answered. Its wait is timed from the first poll after it, as the
	// first start comes after a boot of seconds with no poll
	start();
	sct_dmr_poll(0);
	sct_dmr_poll(SCT_DMR_START_WAIT_MS - 1);
	m->health(&h);
	CHECK(!h.fault);
	sct_dmr_poll(SCT_DMR_START_WAIT_MS);
	m->health(&h);
	sct_dmr_get_health(&sh);
	CHECK(h.fault && sh.fault == SCT_FAULT_MODE && sct_dmr_restart_due(SCT_DMR_START_WAIT_MS));

	// Not while transmitting
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(!sct_dmr_restart_due(SCT_DMR_START_WAIT_MS + 10));
	m->tx_end();
	for (uint32_t t = SCT_DMR_START_WAIT_MS + 30; t < SCT_DMR_START_WAIT_MS + 1000; t += 30)
		sct_dmr_poll(t);
	uint32_t now = 3000;
	CHECK(sct_dmr_restart_due(now));

	// A failed boot: no start sent, a boot fault, the next try a second later
	nsent = 0;
	sct_dmr_restarted(false, now);
	sct_dmr_get_health(&sh);
	CHECK(nsent == 0 && sh.fault == SCT_FAULT_BOOT && !sct_dmr_restart_due(now + 999) && sct_dmr_restart_due(now + 1000));

	// The boot goes through: DMR starts again with its configuration, and the chip's answer ends the fault
	now += 1000;
	nsent = 0;
	sct_dmr_restarted(true, now);
	CHECK(nsent >= 3 && sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL) != NULL);
	m->health(&h);
	CHECK(h.fault);
	answer_start(now + 50);
	m->health(&h);
	CHECK(!h.fault && h.recovers == 1 && !sct_dmr_restart_due(now + 100000));

	// A repeater channel with a slot locked: the restart locks the slot again
	dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	const uint8_t *d;

	sct_dmr_init(&port);
	CHECK(m->start(&rmo, on_event, NULL));
	m->rx_lock_slot(2);
	sct_dmr_poll(10);
	sct_dmr_poll(10 + SCT_DMR_START_WAIT_MS);
	CHECK(sct_dmr_restart_due(10 + SCT_DMR_START_WAIT_MS));
	nsent = 0;
	sct_dmr_restarted(true, 2000);
	answer_start(2000);
	d = sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 2);

	// The chip refuses part of a start on that channel: the start runs again and locks the slot again too
	static const uint8_t slot_nak[] = { SCT_F_DMR_CALL_SLOT, SCT_ACK_FIELD_ERROR };

	CHECK(m->start(&rmo, on_event, NULL));
	m->rx_lock_slot(2);
	chip_packet(slot_nak, sizeof(slot_nak), SCT_TYPE_DMR, 2100);
	nsent = 0;
	sct_dmr_poll(2100 + 1000);	// SCT_DMR_RESTART_MS on
	CHECK(nsent >= 3);
	answer_start(2100 + 1010);
	d = sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 2);


	// The port refuses enter at one restart: the next one still locks the slot
	sct_dmr_port_t ep = port;

	ep.enter = c_enter;
	enter_ok = true;
	sct_dmr_init(&ep);
	CHECK(m->start(&rmo, on_event, NULL));
	answer_start(10);
	m->rx_lock_slot(2);
	enter_ok = false;
	nsent = 0;
	sct_dmr_restarted(true, 2000);
	CHECK(nsent == 0);
	enter_ok = true;
	sct_dmr_restarted(true, 3000);
	answer_start(3000);
	d = sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL);
	CHECK(d != NULL && d[0] == 2);
	sct_dmr_init(&port);

	// Stopped (FM): the boot ends the fault, no restart every 30 s
	CHECK(m->start(&rmo, on_event, NULL));
	sct_dmr_poll(3000);
	sct_dmr_poll(3000 + SCT_DMR_START_WAIT_MS);
	m->stop();
	CHECK(sct_dmr_restart_due(30000));
	sct_dmr_restarted(true, 30000);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_NONE && !sct_dmr_restart_due(100000));

	// The bus refuses the start: the start stands (the core counts DMR as started and sees the fault), and the
	// restart brings DMR up
	bus_down = true;
	start();
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_MODE && nsent == 0 && sct_dmr_restart_due(5));
	bus_down = false;
	sct_dmr_restarted(true, 10);
	CHECK(nsent >= 3 && sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL) != NULL);
	answer_start(60);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_NONE && sh.recovers == 1);

	// Refused twice: a fault too
	start();
	static const uint8_t nak[] = { SCT_F_DMR_CALL_SLOT, SCT_ACK_FIELD_ERROR };
	chip_packet(nak, sizeof(nak), SCT_TYPE_DMR, 20);
	sct_dmr_poll(20 + 1000);	// the engine retries a refused start once, SCT_DMR_RESTART_MS on
	chip_packet(nak, sizeof(nak), SCT_TYPE_DMR, 40 + 1000);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_MODE);
}

// A port with rx_ready: after a transmission, no CARRIER_READY until the receiver has settled, whatever the board
// reads meanwhile, then rx_ready; the board's readings from there as before
static const sct_dmr_port_t port_settle = {
	.send = d_send, .call_option = { 0x01, 0x40, 0x42, 0x47, 0x08 }, .rx_ready = 2, .rx_settle_ms = 40,
	.ready = d_ready, .lock = d_lock, .unlock = d_unlock,
};

static int cr_sent_since(int from)
{
	int n = 0;

	for (int i = from; i < nsent; i++)
		if (sent_field(i, SCT_F_CARRIER_READY, NULL) != NULL)
			n++;
	return n;
}

static void test_dmr_carrier_settle(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	const uint8_t *d;
	uint32_t t = 2000;

	sct_dmr_init(&port_settle);
	nsent = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_poll(t += 10);
	CHECK(cr_sent_since(0) == 0);		// no transmission yet: only the board's readings, none so far

	// A transmission that ends on the drain timeout: receive again at t
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->tx_end();
	sct_dmr_poll(t += SCT_DMR_DONE_MS);
	int n = nsent;
	sct_dmr_carrier(0);			// the board reads "lost" while its receiver settles
	sct_dmr_poll(t + 39);
	CHECK(cr_sent_since(n) == 0);
	sct_dmr_poll(t + 40);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(cr_sent_since(n) == 1 && d != NULL && d[0] == 2);
	// The board's loss goes out once it has lasted the hold, as any loss
	sct_dmr_carrier(0);
	sct_dmr_poll(t + 40 + SCT_DMR_CR_HOLD_MS - 1);
	CHECK(cr_sent_since(n) == 1);
	sct_dmr_poll(t += 40 + SCT_DMR_CR_HOLD_MS);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(cr_sent_since(n) == 2 && d != NULL && d[0] == 0);

	// An aborted transmission settles the same way; a new one before the time sends nothing in between
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->tx_abort();
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	n = nsent;
	sct_dmr_poll(t + 100);
	CHECK(cr_sent_since(n) == 0);
	sct_dmr_poll(t += 110);
	m->tx_abort();
	n = nsent;
	sct_dmr_poll(t + 39);
	CHECK(cr_sent_since(n) == 0);
	sct_dmr_poll(t + 40);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(cr_sent_since(n) == 1 && d != NULL && d[0] == 2);

	// A receive restart doesn't wait: nothing new to settle
	n = nsent;
	m->rx_restart();
	sct_dmr_poll(t + 41);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(cr_sent_since(n) == 1 && d != NULL && d[0] == 2);
	m->stop();
}

// The ready after a transmission stands until the hold sends the loss: a reply that starts any time before then gets no
// lost and ready again, which would cut its first burst
static void test_dmr_carrier_late(void)
{
	static const uint16_t gaps[] = { 80, 100, 180, SCT_DMR_CR_HOLD_MS - 10 };
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	sct_dmr_stats_t st;
	uint32_t t = 2000;

	sct_dmr_init(&port_settle);
	nsent = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	for (unsigned i = 0; i < sizeof(gaps) / sizeof(gaps[0]); i++) {
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		m->tx_end();
		sct_dmr_poll(t += SCT_DMR_DONE_MS);
		sct_dmr_poll(t += 40);			// settled: ready
		int n = nsent;
		sct_dmr_carrier(0);
		sct_dmr_poll(t += gaps[i]);
		sct_dmr_carrier(2);
		sct_dmr_poll(t += 2);
		sct_dmr_carrier(2);
		CHECK(cr_sent_since(n) == 0);
		// The carrier's gaps are a station's between its bursts
		sct_dmr_carrier(0);
		sct_dmr_poll(t += SCT_DMR_CR_LATE_MS + 10);
		sct_dmr_carrier(2);
		CHECK(cr_sent_since(n) == 0);
		sct_dmr_carrier(0);
		sct_dmr_poll(t += SCT_DMR_CR_HOLD_MS + 1);
		sct_dmr_poll(t += 10);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.carrier_rearms == 0);
	m->stop();
}

// A port with rx_rehunt: the chip keeps its verified slot through a transmission and reports no slot after it, so
// the settled receiver gets lost, then rx_ready, and the chip hunts the slot again
static const sct_dmr_port_t port_rehunt = {
	.send = d_send, .call_option = { 0x01, 0x40, 0x42, 0x47, 0x08 }, .rx_ready = 2, .rx_settle_ms = 40,
	.rx_rehunt = true, .ready = d_ready, .lock = d_lock, .unlock = d_unlock,
};

// The chip's report of a verified slot: something decoded from the carrier (no SCT_DMR_CR_DEAF_MS restart)
static void chip_heard(uint32_t t)
{
	static const uint8_t v[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS | SCT_SLOT_VERIFIED };

	chip_packet(v, sizeof(v), SCT_TYPE_READ, t);
}

static void test_dmr_carrier_rehunt(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	const uint8_t *d;
	uint32_t t = 2000;

	sct_dmr_init(&port_rehunt);
	nsent = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_carrier(2);			// the board reports its carrier: a ready can follow the loss
	sct_dmr_poll(t += 10);
	chip_heard(t);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	m->tx_end();
	sct_dmr_poll(t += SCT_DMR_DONE_MS);
	int n = nsent;
	sct_dmr_poll(t + 39);
	CHECK(cr_sent_since(n) == 0);
	sct_dmr_poll(t += 40);			// settled: lost first
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(cr_sent_since(n) == 1 && d != NULL && d[0] == 0);
	sct_dmr_poll(t += 2);			// then the port's ready
	sct_dmr_carrier(2);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(cr_sent_since(n) == 2 && d != NULL && d[0] == 2);
	m->stop();
}

// A repeater's outbound gap shorter than the hold sends no loss: back after SCT_DMR_CR_LATE_MS or more (keyed again)
// gets lost, then ready; a shorter dip keeps the ready
static void test_dmr_carrier_gap(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	const uint8_t *d;
	sct_dmr_stats_t st;
	uint32_t t = 2000;

	sct_dmr_init(&port_settle);
	nsent = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_carrier(2);
	sct_dmr_poll(t += 10);
	sct_dmr_carrier(2);
	chip_heard(t += 10);
	sct_dmr_poll(t += 500);			// ready for a while: no longer the first after a start
	sct_dmr_carrier(2);
	sct_dmr_get_stats(&st);
	uint32_t rearms = st.carrier_rearms;
	for (int gap = 0; gap < 2; gap++) {
		int n = nsent;
		sct_dmr_carrier(0);
		sct_dmr_poll(t += gap ? SCT_DMR_CR_LATE_MS : SCT_DMR_CR_LATE_MS - 40);
		sct_dmr_carrier(0);
		CHECK(cr_sent_since(n) == 0);	// inside the hold: no loss went out
		sct_dmr_carrier(2);
		if (!gap) {
			CHECK(cr_sent_since(n) == 0);	// a dip: the ready stands
		} else {
			d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
			CHECK(cr_sent_since(n) == 1 && d != NULL && d[0] == 0);
			sct_dmr_poll(t += 2);
			sct_dmr_carrier(2);
			d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
			CHECK(cr_sent_since(n) == 2 && d != NULL && d[0] == 2);
		}
		chip_heard(t += 10);
		sct_dmr_poll(t += 500);
		sct_dmr_carrier(2);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.carrier_rearms == rearms + 1);
	m->stop();
}

// rx_acquiring: a carrier back and its slots not verified, for SCT_DMR_CR_ACQUIRE_MS at most; an unverified report
// keeps it, a verified one ends it, as does the carrier going
static void test_dmr_rx_acquiring(void)
{
	static const uint8_t found[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS };
	static const uint8_t tc0[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS | SCT_SLOT_VERIFIED };
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint32_t t = 2000;

	sct_dmr_init(&port_settle);
	nsent = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(!m->rx_acquiring());
	sct_dmr_carrier(2);
	sct_dmr_poll(t += 10);
	CHECK(m->rx_acquiring());
	chip_packet(found, sizeof(found), SCT_TYPE_READ, t += 10);
	sct_dmr_poll(t);
	CHECK(m->rx_acquiring());
	chip_packet(tc0, sizeof(tc0), SCT_TYPE_READ, t += 10);
	sct_dmr_poll(t);
	CHECK(!m->rx_acquiring());
	sct_dmr_carrier(0);
	sct_dmr_poll(t += SCT_DMR_CR_HOLD_MS + 10);
	CHECK(!m->rx_acquiring());
	sct_dmr_carrier(2);			// back again: acquiring until the window ends
	sct_dmr_poll(t += 10);
	CHECK(m->rx_acquiring());
	sct_dmr_poll(t += SCT_DMR_CR_ACQUIRE_MS - 20);
	sct_dmr_carrier(2);
	CHECK(m->rx_acquiring());
	sct_dmr_poll(t += 20);
	sct_dmr_carrier(2);
	CHECK(!m->rx_acquiring());
	m->stop();
	CHECK(!m->rx_acquiring());
}

// After a transmission the receiver is told ready before the board has read its carrier: a carrier there at the first
// reading is back then, as one that comes later is (a repeater quick to answer a wake-up burst)
static void test_dmr_rx_acquiring_after_tx(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	uint32_t t = 2000;

	sct_dmr_init(&port_settle);
	nsent = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_carrier(0);
	sct_dmr_poll(t += 2000);
	CHECK(m->tx_begin(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	sct_dmr_poll(t += 10);
	m->tx_abort();
	for (unsigned i = 0; i < 200 && m->is_transmitting(); i++)
		sct_dmr_poll(t += 10);
	CHECK(!m->is_transmitting() && !m->rx_acquiring());
	sct_dmr_poll(t += 100);		// settled: ready went out on no reading
	CHECK(!m->rx_acquiring());
	sct_dmr_carrier(2);
	CHECK(m->rx_acquiring());
	sct_dmr_poll(t += SCT_DMR_CR_ACQUIRE_MS);
	CHECK(!m->rx_acquiring());
	m->stop();
}

// A repeater hunt that stops reporting before a verified slot (SCT_DMR_HUNT_STALL_MS): lost, then ready; then
// nothing more until the chip reports again. Reports that keep coming, or a verified slot, leave the hunt alone
static void test_dmr_hunt_stall(void)
{
	static const uint8_t found[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS };
	static const uint8_t verified[] = { SCT_F_DMR_SLOT_FOUND, SCT_SLOT_BS | SCT_SLOT_VERIFIED };
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	sct_dmr_stats_t st;
	uint32_t t = 2000;

	sct_dmr_init(&port_settle);
	nsent = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_carrier(2);
	sct_dmr_poll(t += 10);
	int n = nsent;
	for (int i = 0; i < SCT_DMR_HUNT_LONG - 4; i++) {	// reports every 60 ms: a hunt going on
		chip_packet(found, sizeof(found), SCT_TYPE_READ, t += 60);
		sct_dmr_poll(t);
		sct_dmr_carrier(2);
	}
	CHECK(cr_sent_since(n) == 0);
	sct_dmr_poll(t += SCT_DMR_HUNT_STALL_MS - 10);	// then silent
	sct_dmr_carrier(2);
	CHECK(cr_sent_since(n) == 0);
	sct_dmr_poll(t += 10);
	const uint8_t *d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(cr_sent_since(n) == 1 && d != NULL && d[0] == 0);
	sct_dmr_carrier(2);
	d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
	CHECK(cr_sent_since(n) == 2 && d != NULL && d[0] == 2);
	sct_dmr_get_stats(&st);
	CHECK(st.hunt_stalls == 1);
	n = nsent;
	for (int i = 0; i < 100; i++) {			// silent from there: no report, no restart before the long rule
		sct_dmr_poll(t += 10);
		sct_dmr_carrier(2);
	}
	CHECK(cr_sent_since(n) == 0);
	chip_packet(found, sizeof(found), SCT_TYPE_READ, t += 10);	// a verified hunt stays
	chip_packet(verified, sizeof(verified), SCT_TYPE_READ, t += 60);
	sct_dmr_poll(t);
	n = nsent;
	for (int i = 0; i < 50; i++) {
		sct_dmr_poll(t += 10);
		sct_dmr_carrier(2);
	}
	CHECK(cr_sent_since(n) == 0 && m->slot_verified());
	m->stop();

	// cr_steady: the chip squelches itself and the reading never changes, so neither a stalled hunt nor a long silence
	// restarts the receiver
	sct_dmr_port_t steady = port_settle;
	steady.cr_steady = true;
	sct_dmr_init(&steady);
	nsent = 0;
	sct_dmr_poll(t += 10);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_carrier(2);
	sct_dmr_poll(t += 10);
	n = nsent;
	chip_packet(found, sizeof(found), SCT_TYPE_READ, t += 60);
	uint32_t end = t + SCT_DMR_CR_REARM_MS + SCT_DMR_HUNT_STALL_MS + 100;
	while (t < end) {
		sct_dmr_poll(t += 10);
		sct_dmr_carrier(2);
	}
	sct_dmr_get_stats(&st);
	CHECK(cr_sent_since(n) == 0 && st.hunt_stalls == 0);
	m->stop();
}

// A repeater's outbound back and the chip silent on it SCT_DMR_CR_DEAF_MS: lost, then ready, once per return; a
// report before then leaves it alone
static void test_dmr_carrier_deaf(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
	const uint8_t *d;
	sct_dmr_stats_t st;
	uint32_t t = 2000;

	sct_dmr_init(&port_settle);
	nsent = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	for (int heard = 0; heard < 2; heard++) {
		sct_dmr_carrier(0);
		sct_dmr_poll(t += SCT_DMR_CR_HOLD_MS + 10);
		sct_dmr_carrier(0);
		sct_dmr_carrier(2);			// back
		sct_dmr_poll(t += 2);
		int n = nsent;
		if (heard)
			chip_heard(t + SCT_DMR_CR_DEAF_MS - 50);
		for (int i = 0; i < SCT_DMR_CR_DEAF_MS / 10 - 1; i++) {
			sct_dmr_poll(t += 10);
			sct_dmr_carrier(2);
		}
		CHECK(cr_sent_since(n) == 0);
		sct_dmr_poll(t += 20);
		sct_dmr_carrier(2);
		if (!heard) {
			CHECK(cr_sent_since(n) == 2);
			d = sent_field(nsent - 1, SCT_F_CARRIER_READY, NULL);
			CHECK(d != NULL && d[0] == 2);
		} else {
			CHECK(cr_sent_since(n) == 0);
		}
		n = nsent;
		for (int i = 0; i < 100; i++) {		// once per return
			sct_dmr_poll(t += 10);
			sct_dmr_carrier(2);
		}
		CHECK(cr_sent_since(n) == 0);
		chip_heard(t);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.cr_deaf == 1);
	m->stop();
}

// A port with the burst line's edge count: a transmission without voice ends at the fall of the burst of its last
// frame, without waiting for the chip's "far end done" or the drain; one with voice still waits for the chip
static bool pkt_is(int i, uint8_t type, const uint8_t *f, uint8_t n);

// The CHAN_D field's data in sent packet i, NULL if none
static const uint8_t *chan_d_sent(int i)
{
	uint8_t n;
	const uint8_t *d = sent_field(i, SCT_F_CHAN_D, &n);

	return d != NULL && n == 36 ? d : NULL;
}

// Voice frames through the MCU (voice_frames, for the hotspot). Receive: the route to the MCU once the start is
// answered, the reported blocks' frames in the voice bursts, in order, a burst waiting for its block. Transmit: the
// route to the modulator, the queued frames two blocks at the first voice burst and then one each 80 ms, silence
// where none are queued. Off: the route back to none
static void test_dmr_voice_frames(void)
{
	static const uint8_t block[] = { SCT_F_CHAN_D, 0xFF, 0x00 };
	static const uint8_t io_rx[] = { SCT_F_VOCODER_IO_SET, 0x04 }, io_tx[] = { SCT_F_VOCODER_IO_SET, 0x40 },
			     io_off[] = { SCT_F_VOCODER_IO_SET, 0x00 };
	static const uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	static const uint8_t sil[9] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };
	uint8_t rep[2 + 36];
	sct_dmr_stats_t st;
	uint32_t t = 1000;

	start();
	CHECK(m->voice_frames != NULL);
	m->voice_frames(HAL_VF_RELAY);
	CHECK(nsent == 4);	// not before the start is answered
	answer_start(t);
	CHECK(nsent == 6 && pkt_is(4, SCT_TYPE_CONTROL, block, sizeof(block)) &&
	      pkt_is(5, SCT_TYPE_CONTROL, io_rx, sizeof(io_rx)));
	sct_dmr_poll(t + 5);
	CHECK(nsent == 6);	// once

	// A call: blocks of four frames each 80 ms, the first 100 ms after the header; frame k is all k
	nev = 0;
	chip_packet(hdr, 12, 0x30, t);
	rep[0] = SCT_F_CHAN_D;
	rep[1] = 36;
	uint8_t k = 0;
	for (uint32_t q = t + 5; q <= t + 100 + 80 * 5 + 20; q += 5) {	// the last burst falls due 10 ms after it
		if (q >= t + 100 && (q - t - 100) % 80 == 0 && k < 24) {
			for (uint8_t i = 0; i < 4; i++, k++)
				memset(&rep[2 + 9 * i], 0x30 + k, 9);
			chip_packet(rep, sizeof(rep), 0x30, q);
		}
		sct_dmr_poll(q);
	}
	int voice = 0;
	bool order = true;
	for (int i = 0; i < nev && i < EV_MAX; i++) {
		if (evs[i].kind != DMR_EV_BURST_RX || ev_bursts[i].kind != DMR_BURST_VOICE)
			continue;
		for (int f = 0; f < 3; f++)
			order = order && ev_bursts[i].payload[9 * f] == 0x30 + 3 * voice + f &&
				ev_bursts[i].payload[9 * f + 8] == 0x30 + 3 * voice + f;
		voice++;
	}
	sct_dmr_get_stats(&st);
	CHECK(voice == 8 && order && st.vf_rx == 24 && st.vf_rx_short == 0 && st.vf_lost == 0);

	// Transmit: the route to the modulator with the key-up; voice burst i's frame f is all 0x50 + 3i + f
	t = 2000;
	fake_now = t;
	nsent = 0;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(nsent == 4 && pkt_is(2, SCT_TYPE_CONTROL, block, sizeof(block)) &&
	      pkt_is(3, SCT_TYPE_CONTROL, io_tx, sizeof(io_tx)));
	sct_dmr_poll(t);
	dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	CHECK(m->tx_queue(&b));
	for (int i = 0; i < 4; i++) {
		b = burst(DMR_BURST_VOICE, (uint8_t)i, 27);
		for (int f = 0; f < 3; f++)
			memset(&b.payload[9 * f], 0x50 + 3 * i + f, 9);
		CHECK(m->tx_queue(&b));
	}
	frame_ok(t + 20);
	int from = nsent;
	sct_dmr_poll(t + 60);	// the first voice burst: its LC, and two blocks
	int blocks = 0;
	for (int i = from; i < nsent; i++) {
		const uint8_t *d = chan_d_sent(i);
		if (d == NULL)
			continue;
		for (int f = 0; f < 4; f++)
			CHECK(d[9 * f] == 0x50 + 4 * blocks + f);
		blocks++;
	}
	CHECK(blocks == 2);
	frame_ok(t + 70);
	from = nsent;
	sct_dmr_poll(t + 139);
	CHECK(nsent == from || chan_d_sent(nsent - 1) == NULL);
	sct_dmr_poll(t + 140);
	const uint8_t *d = chan_d_sent(nsent - 1);
	CHECK(d != NULL && d[0] == 0x58 && d[27] == 0x5B);
	sct_dmr_poll(t + 220);	// none queued: silence
	d = chan_d_sent(nsent - 1);
	CHECK(d != NULL && memcmp(d, sil, 9) == 0 && memcmp(&d[27], sil, 9) == 0);
	sct_dmr_get_stats(&st);
	CHECK(st.vf_tx_blocks == 4 && st.vf_tx_short == 4);

	// Back to receive: the route to the MCU again; off: none
	m->tx_abort();
	nsent = 0;
	sct_dmr_poll(t + 300);
	CHECK(nsent >= 2 && pkt_is(nsent - 1, SCT_TYPE_CONTROL, io_rx, sizeof(io_rx)));
	nsent = 0;
	m->voice_frames(HAL_VF_OFF);
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, io_off, sizeof(io_off)));
	m->stop();
}

// Issue 1731: an AES call's lead-in is headers, then a PI header, then burst A a burst later. The voice bursts must
// still take the chip's frames in order: A the first three, B the next three, with no silence put in between. The
// times are the ones measured on a radio: three headers 60 ms apart, the PI header 60 ms after the last, the
// chip's first block of four frames 300 ms after the first header, then one every 80 ms
static void voice_frames_pi(uint32_t first_block)
{
	static const uint8_t hdr[12] = { 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	static const uint8_t pi[13] = { 0x43, DMR_BURST_PI_HEADER, 10, 0x25, 0x00, 0x05, 0x12, 0x34, 0x56, 0x78, 0, 0,
					0x01 };
	uint8_t rep[2 + 36];
	sct_dmr_stats_t st;
	const uint32_t t = 5000;

	start();
	m->voice_frames(HAL_VF_CODEC);
	answer_start(t - 100);
	nev = 0;
	chip_packet(hdr, sizeof(hdr), 0x30, t);
	sct_dmr_poll(t + 30);
	chip_packet(hdr, sizeof(hdr), 0x30, t + 60);
	sct_dmr_poll(t + 90);
	chip_packet(hdr, sizeof(hdr), 0x30, t + 120);
	sct_dmr_poll(t + 150);
	chip_packet(pi, sizeof(pi), 0x30, t + 180);
	rep[0] = SCT_F_CHAN_D;
	rep[1] = 36;
	uint8_t k = 0;
	for (uint32_t q = t + 185; q <= t + first_block + 80 * 11 + 40; q += 5) {
		if (q >= t + first_block && (q - t - first_block) % 80 == 0 && k < 48) {
			for (uint8_t i = 0; i < 4; i++, k++)
				memset(&rep[2 + 9 * i], 0x10 + k, 9);
			chip_packet(rep, sizeof(rep), 0x30, q);
		}
		sct_dmr_poll(q);
	}
	int voice = 0, first_bad = -1;
	for (int i = 0; i < nev && i < EV_MAX; i++) {
		if (evs[i].kind != DMR_EV_BURST_RX || ev_bursts[i].kind != DMR_BURST_VOICE)
			continue;
		for (int f = 0; f < 3 && voice < 16; f++)
			if (first_bad < 0 && ev_bursts[i].payload[9 * f] != 0x10 + 3 * voice + f)
				first_bad = 3 * voice + f;
		if (voice < 16 && ev_bursts[i].voice_index != voice % 6 && first_bad < 0)
			first_bad = 1000 + voice;
		voice++;
	}
	sct_dmr_get_stats(&st);
	if (first_bad >= 0 || st.vf_rx_short != 0)
		printf("# voice_frames_pi(%u): %d voice bursts, first frame out of place %d, vf_rx_short %u\n",
		       (unsigned)first_block, voice, first_bad, (unsigned)st.vf_rx_short);
	CHECK(voice >= 16 && first_bad < 0 && st.vf_rx_short == 0 && st.vf_lost == 0);
	m->voice_frames(HAL_VF_OFF);
	m->stop();
}

// Locked to a slot of a repeater with a call on each: the chip's frames are the locked slot's, all of them, whichever
// call came first, and the other call's bursts carry silence
static void test_dmr_voice_frames_two_calls(void)
{
	for (int8_t lock = 1; lock <= 2; lock++) {
		for (int other_first = 0; other_first < 2; other_first++) {
			dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
			uint8_t hdr[16] = { SCT_F_DMR_SLOT_FOUND, 0xA0, 0x43, 0, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
			uint8_t rep[2 + 36] = { SCT_F_CHAN_D, 36 };
			sct_dmr_stats_t st;
			uint32_t t = 1000, own = other_first ? 400 : 0;
			uint8_t k = 0;
			int voice = 0, bad = 0;

			sct_dmr_init(&port);
			nsent = nev = 0;
			fake_now = 0;
			CHECK(m->start(&rmo, on_event, NULL));
			m->voice_frames(HAL_VF_CODEC);
			answer_start(10);
			m->rx_lock_slot(lock);
			for (uint32_t q = 0; q <= own + 1200; q += 5) {
				if (q == own || q == 400 - own) {
					bool ts2 = (q == own) == (lock == 2);

					hdr[3] = DMR_BURST_VOICE_LC_HEADER | (ts2 ? SCT_PROP_TS2 : 0);
					hdr[12] = ts2 ? 0x60 : 0x52;
					chip_packet(hdr, 14, 0x30, t + q);
				}
				if (other_first && q == 300) {	// a block left from a call before
					memset(&rep[2], 0xEE, 36);
					chip_packet(rep, sizeof(rep), 0x30, t + q);
				}
				if (q >= own + 100 && (q - own - 100) % 80 == 0) {
					for (uint8_t i = 0; i < 4; i++, k++)
						memset(&rep[2 + 9 * i], 0x10 + k, 9);
					chip_packet(rep, sizeof(rep), 0x30, t + q);
				}
				sct_dmr_poll(t + q);
			}
			for (int i = 0; i < nev && i < EV_MAX; i++) {
				if (evs[i].kind != DMR_EV_BURST_RX || ev_bursts[i].kind != DMR_BURST_VOICE)
					continue;
				if (ev_bursts[i].ts != lock) {
					bad += ev_bursts[i].payload[0] != 0xB9;
					continue;
				}
				for (int f = 0; f < 3; f++)
					bad += ev_bursts[i].payload[9 * f] != 0x10 + 3 * voice + f;
				voice++;
			}
			sct_dmr_get_stats(&st);
			CHECK(voice >= 16 && bad == 0 && voice_since(0, 3 - lock) >= 8);
			CHECK(st.vf_rx_short == 0 && st.vf_lost == 0);
			// A stalled task: only the call that waits for no frames is behind after 305 ms
			uint32_t late = st.rx_late;

			sct_dmr_poll(t + own + 1200 + 305);
			sct_dmr_get_stats(&st);
			CHECK(st.rx_late == late + 1);
			m->voice_frames(HAL_VF_OFF);
			m->stop();
		}
	}
}

// A call reported before the slot numbers are known (ts 0) has the frames too, whichever slot the lock is on, until the
// locked slot has a call of its own
static void test_dmr_voice_frames_no_slot(void)
{
	for (int8_t lock = 1; lock <= 2; lock++) {
		dmr_config_t rmo = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE, .repeater = true };
		uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
		uint8_t rep[2 + 36] = { SCT_F_CHAN_D, 36 };
		uint32_t t = 1000;
		int voice = 0, bad = 0;

		sct_dmr_init(&port);
		nsent = nev = 0;
		fake_now = 0;
		CHECK(m->start(&rmo, on_event, NULL));
		m->voice_frames(HAL_VF_CODEC);
		answer_start(10);
		m->rx_lock_slot(lock);
		chip_packet(hdr, 12, 0x30, t);
		memset(&rep[2], 0x33, 36);
		for (uint32_t q = 5; q <= 1000; q += 5) {
			if (q >= 100 && (q - 100) % 80 == 0)
				chip_packet(rep, sizeof(rep), 0x30, t + q);
			sct_dmr_poll(t + q);
		}
		for (int i = 0; i < nev && i < EV_MAX; i++) {
			if (evs[i].kind != DMR_EV_BURST_RX || ev_bursts[i].kind != DMR_BURST_VOICE)
				continue;
			CHECK(ev_bursts[i].ts == 0);
			bad += ev_bursts[i].payload[0] != 0x33;
			voice++;
		}
		CHECK(voice >= 12 && bad == 0);
		// The locked slot's own call: from its header on the frames are its
		uint8_t own[16] = { SCT_F_DMR_SLOT_FOUND, 0xA0, 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09,
				    0x2F, 0x60, 0x5C };

		if (lock == 2) {
			own[3] |= SCT_PROP_TS2;
			chip_packet(rep, sizeof(rep), 0x30, t + 1000);	// left from the call before
			chip_packet(own, 14, 0x30, t + 1000);
			memset(&rep[2], 0x55, 36);
			nev = 0;
			voice = 0;
			for (uint32_t q = 1005; q <= 1900; q += 5) {
				if (q >= 1100 && (q - 1100) % 80 == 0)
					chip_packet(rep, sizeof(rep), 0x30, t + q);
				sct_dmr_poll(t + q);
			}
			for (int i = 0; i < nev && i < EV_MAX; i++) {
				if (evs[i].kind != DMR_EV_BURST_RX || ev_bursts[i].kind != DMR_BURST_VOICE)
					continue;
				bad += ev_bursts[i].payload[0] != (ev_bursts[i].ts == 2 ? 0x55 : 0xB9);
				voice += ev_bursts[i].ts == 2;
			}
			CHECK(voice >= 8 && bad == 0);
		}
		m->voice_frames(HAL_VF_OFF);
		m->stop();
	}
}

static void test_dmr_voice_frames_pi(void)
{
	voice_frames_pi(300);	// as measured: the chip's first block 120 ms after the PI header
	voice_frames_pi(340);	// a chip 40 ms slower
	voice_frames_pi(260);	// and one 40 ms quicker
}

// The frames through the MCU for a stack that changes them (HAL_VF_CODEC, privacy). Receive: the decoder also takes
// the MCU's frames, four to a block. Transmit: the encoder's frames to the MCU too, given by rec_frame in order
static void test_dmr_voice_codec(void)
{
	static const uint8_t block[] = { SCT_F_CHAN_D, 0xFF, 0x00 };
	static const uint8_t io_rx[] = { SCT_F_VOCODER_IO_SET, 0x0C }, io_tx[] = { SCT_F_VOCODER_IO_SET, 0x50 },
			     io_off[] = { SCT_F_VOCODER_IO_SET, 0x00 };
	static const uint8_t hdr[16] = { 0x43, DMR_BURST_VOICE_LC_HEADER, 9, 0, 0, 0, 0, 0, 0x09, 0x2F, 0x52, 0x5C };
	uint8_t rep[2 + 36], f[9];
	uint32_t t = 1000;

	start();
	CHECK(m->play_frame != NULL && m->rec_frame != NULL);
	m->voice_frames(HAL_VF_CODEC);
	answer_start(t);
	CHECK(nsent == 6 && pkt_is(4, SCT_TYPE_CONTROL, block, sizeof(block)) &&
	      pkt_is(5, SCT_TYPE_CONTROL, io_rx, sizeof(io_rx)));

	// Receive: the stack's frames to the decoder, a block once four are in
	chip_packet(hdr, 12, 0x30, t);
	sct_dmr_poll(t + 5);
	int from = nsent;
	for (uint8_t k = 0; k < 6; k++) {
		memset(f, 0x70 + k, sizeof(f));
		m->play_frame(f);
	}
	CHECK(nsent == from + 1);
	const uint8_t *d = chan_d_sent(nsent - 1);
	CHECK(d != NULL && d[0] == 0x70 && d[9] == 0x71 && d[35] == 0x73);
	CHECK(!m->rec_frame(f));	// no encoder frames in receive

	// Transmit: the encoder's block reported, its frames from rec_frame in order
	t = 2000;
	fake_now = t;
	nsent = 0;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(nsent == 4 && pkt_is(2, SCT_TYPE_CONTROL, block, sizeof(block)) &&
	      pkt_is(3, SCT_TYPE_CONTROL, io_tx, sizeof(io_tx)));
	CHECK(!m->rec_frame(f));
	rep[0] = SCT_F_CHAN_D;
	rep[1] = 36;
	for (uint8_t i = 0; i < 4; i++)
		memset(&rep[2 + 9 * i], 0x90 + i, 9);
	chip_packet(rep, sizeof(rep), 0x20, t + 30);
	bool order = true;
	for (uint8_t i = 0; i < 4; i++)
		order = order && m->rec_frame(f) && f[0] == 0x90 + i && f[8] == 0x90 + i;
	CHECK(order && !m->rec_frame(f));

	// The frames of an over left behind go with it; back to receive, then off
	chip_packet(rep, sizeof(rep), 0x20, t + 110);
	m->tx_abort();
	nsent = 0;
	sct_dmr_poll(t + 300);
	CHECK(nsent >= 2 && pkt_is(nsent - 1, SCT_TYPE_CONTROL, io_rx, sizeof(io_rx)));
	CHECK(!m->rec_frame(f));
	nsent = 0;
	m->voice_frames(HAL_VF_OFF);
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, io_off, sizeof(io_off)));
	m->stop();
}

static uint32_t t_edges = 0xFFFFFFF0u;	// any start: the engine takes differences (and this one wraps)

static uint32_t d_burst_edges(void)
{
	return t_edges;
}

static const sct_dmr_port_t port_edges = {
	.send = d_send, .call_option = { 0x01, 0x40, 0x42, 0x47, 0x08 }, .burst_edges = d_burst_edges,
	.ready = d_ready, .lock = d_lock, .unlock = d_unlock,
};

// A transmitter that settles after WORK_MODE TX: the first frame waits tx_first_ms from the key-up, the rest don't
static const sct_dmr_port_t port_first = {
	.send = d_send, .call_option = { 0x42, 0x00, 0x31, 0x07, 0x00 }, .tx_first_ms = 100,
	.ready = d_ready, .lock = d_lock, .unlock = d_unlock,
};

static void test_dmr_tx_first(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	uint32_t t = 4000;

	sct_dmr_init(&port_first);
	nsent = nev = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(tx_begin_answered(DMR_TIMING_ASAP, 1, DMR_ACCESS_IMPOLITE));
	for (int i = 0; i < 2; i++) {
		dmr_tx_burst_t b = burst(DMR_BURST_CSBK, 0, 12);
		CHECK(m->tx_queue(&b));
	}
	m->tx_end();
	sct_dmr_poll(t + 99);
	CHECK(frames_sent() == 0);
	sct_dmr_poll(t + 100);
	CHECK(frames_sent() == 1);
	sct_dmr_poll(t + 100 + SCT_DMR_SLOT_MS);
	CHECK(frames_sent() == 2);
	m->tx_abort();
	CHECK(!m->is_transmitting());
}

// tx_aux: which LCs go in voice frames, and the words written

static void test_dmr_tx_early_end(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	const uint8_t *d;
	uint32_t t = 3000;
	sct_dmr_stats_t st;

	sct_dmr_init(&port_edges);
	nsent = nev = 0;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	t_edges += 7;				// edges before the key-up don't count

	// Three CSBKs, a slot apart (the chip answers none in time)
	CHECK(tx_begin_answered(DMR_TIMING_ASAP, 1, DMR_ACCESS_IMPOLITE));
	for (int i = 0; i < 3; i++) {
		dmr_tx_burst_t b = burst(DMR_BURST_CSBK, 0, 12);
		CHECK(m->tx_queue(&b));
	}
	m->tx_end();
	sct_dmr_poll(t + SCT_DMR_SLOT_MS);
	CHECK(frames_sent() == 2);
	t_edges += 4;				// two bursts over, one frame still queued
	sct_dmr_poll(t + SCT_DMR_SLOT_MS + 10);
	CHECK(count_ev(DMR_EV_TX_DONE) == 0);
	sct_dmr_poll(t += 2 * SCT_DMR_SLOT_MS);
	CHECK(frames_sent() == 3);
	t_edges += 1;				// the last burst rises
	sct_dmr_poll(t += 30);
	CHECK(count_ev(DMR_EV_TX_DONE) == 0 && m->is_transmitting());
	t_edges += 1;				// ... and falls: done at the next poll
	sct_dmr_poll(t += 1);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());
	d = sent_field(nsent - 2, SCT_F_WORK_MODE, NULL);
	CHECK(d != NULL && d[0] == 1);
	far_done(t + 17);			// the chip's own end comes late: nothing more
	sct_dmr_poll(t + SCT_DMR_DONE_MS);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1);
	sct_dmr_get_stats(&st);
	CHECK(st.tx_early == 1);

	// Voice, the chip on its own clock: a burst every slot, and the terminator only after a whole superframe, in a burst
	// that falls `need` or more after its frame, else a superframe later. Whatever the phase, however far the
	// stack's voice falls behind the chip's (up to a superframe), whatever the chip needs and however far apart the
	// polls are, the call ends at the first poll after the terminator's fall
	static const uint8_t period[] = { 1, 2, 5, 11 };
	static const uint8_t need[] = { 50, 65, 95, 115 };
	uint32_t calls = 0;
	for (uint32_t c = 0; c < 4 * 4 * 9 * 60; c++) {
		uint32_t poll = period[c / 2160], chip = need[c / 540 % 4], behind = c / 60 % 9 * 44, phase = c % 60;
		uint32_t lead = c % 7 % 3 + 1;	// the frames before the voice

		nsent = nev = 0;
		sct_dmr_poll(t += 1000);
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
		uint32_t t0 = t + chip + phase, n = 0, due = 0;	// the first fall, the last poll, the terminator's fall

		for (uint32_t i = 0; i < lead; i++)
			CHECK(m->tx_queue(&b));
		uint32_t t1 = t, voice = 0;
		int answered = 0, seen = 0;
		uint32_t at[6];			// when the chip answers each frame
		for (uint32_t k = 0; k < 2000 && count_ev(DMR_EV_TX_DONE) == 0; k++, t++) {
			if ((t + 30 - t0) < 0x80000000u && (t + 30 - t0) % 60 == 0)
				t_edges++;	// a rise, 30 ms before its fall
			if ((t - t0) < 0x80000000u && (t - t0) % 60 == 0)
				t_edges++;
			while (voice < 6 && t - t1 >= lead * SCT_DMR_SLOT_MS - 30 + voice * (SCT_DMR_SLOT_MS + behind / 5)) {
				b = burst(DMR_BURST_VOICE, (uint8_t)voice, 27);
				CHECK(m->tx_queue(&b));
				if (++voice == 6) {
					b = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
					CHECK(m->tx_queue(&b));
					m->tx_end();
				}
			}
			if (t % poll == 0)
				sct_dmr_poll(t);
			if (due == 0 && frames_sent() == (int)lead + 2)	// the lead, the voice's start and the terminator
				for (due = t0 + (lead + 6) * 60; (int32_t)(due - t) < (int32_t)chip; due += 6 * 60)
					;
			// A chip that answers takes a frame of the lead 36 to 84 ms after it came, after the next one went or
			// not, the voice's start at once and the terminator a burst before its own
			while (c % 2 != 0 && seen < frames_sent()) {
				at[seen] = seen < (int)lead ? t + 36 + c % 49 : seen == (int)lead ? t + 2 : due - 50;
				seen++;
			}
			while (answered < seen && (int32_t)(t - at[answered]) >= 0) {
				answered++;
				frame_ok(t);
			}
			if (due != 0 && t == due + 17 + 60)
				far_done(t);	// the chip's own end, after a burst too many
			n = t;
		}
		CHECK(due != 0 && n >= due && n < due + poll);
		calls++;
		CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());
	}
	sct_dmr_get_stats(&st);
	uint32_t ends = st.tx_early;
	CHECK(ends == 1 + calls);

	// The burst line stands still near the voice's end: the terminator goes all the same, and the chip ends the call
	nsent = nev = 0;
	sct_dmr_poll(t += 1000);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t w = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	CHECK(m->tx_queue(&w));
	w = burst(DMR_BURST_VOICE, 0, 27);
	CHECK(m->tx_queue(&w));
	w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
	CHECK(m->tx_queue(&w));
	m->tx_end();
	t_edges += 2 * 6;			// the header and five voice bursts over: two to go
	for (int i = 0; i < 2; i++) {
		frame_ok(t + 5);
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
	}
	CHECK(frames_sent() == 2);
	sct_dmr_poll(t += SCT_DMR_TERM_HOLD_MS - 10);
	CHECK(frames_sent() == 2);
	sct_dmr_poll(t += 20);
	CHECK(frames_sent() == 3);
	t_edges += 2 * 8;
	sct_dmr_poll(t += SCT_DMR_SLOT_MS);
	CHECK(count_ev(DMR_EV_TX_DONE) == 0 && m->is_transmitting());
	far_done(t += 2);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());

	// The count of bursts can't be trusted: a header refused, unanswered where others were answered, or late for its slot;
	// a new embedded LC refused under way; the terminator unanswered. The chip ends the call. How 5: nothing wrong. How 6:
	// each frame 12 ms late, so the voice starts 36 ms behind. How 7: burst F's field refused, which has no burst: the
	// count stands. How 8: the same, once the wait for its answer is over
	static const uint8_t bad[] = { 0x43, SCT_ACK_LENGTH };
	for (int how = 0; how < 9; how++) {
		nsent = nev = 0;
		sct_dmr_poll(t += 1000);
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		uint32_t e0 = t_edges;
		for (int i = 0; i < 3; i++) {
			w = burst(how >= 7 && i == 2 ? DMR_BURST_PI_HEADER : DMR_BURST_VOICE_LC_HEADER, 0, 12);
			if (how >= 7 && i == 2)
				memcpy(w.payload, (const uint8_t[]){ 0x25, 0x10, 1 }, 3);
			CHECK(m->tx_queue(&w));
			if (how == 0 && i == 1)
				chip_packet(bad, 2, SCT_TYPE_DMR, t + 2);
			else if (how != 1 || i != 1)
				frame_ok(t + 2);
			sct_dmr_poll(t += SCT_DMR_SLOT_MS + (how == 6 ? 12 : 0));
			if (how == 2 && i == 1)
				sct_dmr_poll(t += SCT_DMR_LATE_MS + 5);
		}
		for (int i = 0; i < 12; i++) {
			w = burst(DMR_BURST_VOICE, (uint8_t)(i % 6), 27);
			if (how == 3 && i == 6)
				m->set_embedded_lc(w.payload);
			CHECK(m->tx_queue(&w));
			if (how >= 7 && i == 0) {
				CHECK(is_burst_f(nsent - 1, 0x0D));
				if (how == 8)
					sct_dmr_poll(t + SCT_DMR_F_WAIT_MS + 1);
				chip_packet(bad, 2, SCT_TYPE_DMR, t + (how == 8 ? 25 : 1));
				sct_dmr_poll(t + (how == 8 ? 25 : 1));
			}
			if (i == 0)
				frame_ok(t + (how == 8 ? 27 : 2));
			if (how == 3 && i == 6)
				chip_packet(bad, 2, SCT_TYPE_DMR, t + 2);
			sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		}
		t_edges = e0 + 2 * 13;
		w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
		CHECK(m->tx_queue(&w));
		m->tx_end();
		if (how != 4)
			frame_ok(t + 2);
		t_edges = e0 + 2 * 16 - 1;
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		CHECK(frames_sent() == (how == 3 || how >= 7 ? 6 : 5) && m->is_transmitting());
		t_edges++;
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		CHECK(m->is_transmitting() == (how != 5 && how < 7));
		far_done(t += 2);
		CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());
		ends += how == 5 || how >= 7;
	}

	// After a late refusal the chip may still hold burst F's field: the next clear call takes it off, so not one below does
	sct_dmr_poll(t += 1000);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	w = burst(DMR_BURST_VOICE, 0, 27);
	CHECK(m->tx_queue(&w));
	CHECK(is_burst_f(nsent - 1, 0));
	frame_ok(t + 2);
	m->tx_abort();

	// The terminator behind less than a superframe of voice keeps its slot: the voice start's ACK 0x0A, up to 150 ms
	// after it, isn't the call's end
	for (int voices = 1; voices < 6; voices++) {
		nsent = nev = 0;
		sct_dmr_poll(t += 1000);
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		for (int i = 0; i < voices; i++) {
			w = burst(DMR_BURST_VOICE, (uint8_t)i, 27);
			CHECK(m->tx_queue(&w));
		}
		w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
		CHECK(m->tx_queue(&w));
		m->tx_end();
		frame_ok(t + 2);
		for (int i = 0; i < voices - 1; i++)
			sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		sct_dmr_poll(t + SCT_DMR_SLOT_MS - 2);
		CHECK(frames_sent() == 1);
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		CHECK(frames_sent() == 2);
		far_done(t + 30);
		CHECK(count_ev(DMR_EV_TX_DONE) == 0);
		m->tx_abort();
	}

	// The same with a header and the burst line running: that ACK 0x0A, late, comes while the terminator's burst is still
	// ahead, and the call goes on to its end
	for (int late = SCT_DMR_SLOT_MS; late <= 90; late += 10) {
		nsent = nev = 0;
		sct_dmr_poll(t += 1000);
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		uint32_t e0 = t_edges;
		w = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
		CHECK(m->tx_queue(&w));
		w = burst(DMR_BURST_VOICE, 0, 27);
		CHECK(m->tx_queue(&w));
		w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
		CHECK(m->tx_queue(&w));
		m->tx_end();
		frame_ok(t + 2);
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		frame_ok(t + 2);
		t_edges = e0 + 2;			// the header's burst over
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		CHECK(frames_sent() == 3);
		t_edges = e0 + 4;
		far_done(t + (uint32_t)late);
		CHECK(count_ev(DMR_EV_TX_DONE) == 0 && m->is_transmitting());
		frame_ok(t + 120);
		t_edges = e0 + 2 * 8;			// the header, the superframe and the terminator over
		sct_dmr_poll(t += 7 * SCT_DMR_SLOT_MS);
		CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());
		ends++;
	}

	// Where the count is off (a header late, or refused by a status code after its slot) the terminator keeps its slot, also
	// with its burst too close to be sure of. Where the burst line stops under way, the chip's ACK 0x0A ends the call at once
	static const uint8_t full[] = { SCT_F_ACK, SCT_ACK_LENGTH };
	for (int lost = 0; lost < 3; lost++) {
		nsent = nev = 0;
		sct_dmr_poll(t += 1000);
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		uint32_t e0 = t_edges;
		for (int i = 0; i < 9; i++) {
			w = i < 3 ? burst(DMR_BURST_VOICE_LC_HEADER, 0, 12) : burst(DMR_BURST_VOICE, (uint8_t)(i - 3), 27);
			CHECK(m->tx_queue(&w));
			if (i < 4 && lost != 1)
				frame_ok(t + 2);
			if (lost == 1 && i == 5)
				chip_packet(full, 2, SCT_TYPE_CONTROL, t + 2);
			sct_dmr_poll(t += SCT_DMR_SLOT_MS + (lost == 0 && i == 0 ? SCT_DMR_LATE_MS + 5 : 0));
		}
		t_edges = e0 + 2 * (lost < 2 ? 8 : 5);
		w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
		CHECK(m->tx_queue(&w));
		m->tx_end();
		CHECK(frames_sent() == 5);
		if (lost != 1)
			frame_ok(t + 2);
		sct_dmr_poll(t += 100);
		far_done(t);
		CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());
	}

	// The link doesn't take the voice's start, the terminator, or, for a slot, burst F's field: the call is over, the stack
	// hears it, and the chip's start runs again once the link is back (it may still transmit)
	for (int which = 0; which < 3; which++) {
		nsent = nev = 0;
		sct_dmr_poll(t += 1000);
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		w = burst(which == 2 ? DMR_BURST_PI_HEADER : DMR_BURST_VOICE_LC_HEADER, 0, 12);
		if (which == 2)
			memcpy(w.payload, (const uint8_t[]){ 0x25, 0x10, 1 }, 3);
		CHECK(m->tx_queue(&w));
		frame_ok(t + 2);
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		w = burst(DMR_BURST_VOICE, 0, 27);
		bus_down = which != 1;
		CHECK(m->tx_queue(&w));
		if (which == 1) {
			frame_ok(t + 2);
			bus_down = true;
			w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
			CHECK(m->tx_queue(&w));
			m->tx_end();
		}
		for (int i = 0; i < 7 && count_ev(DMR_EV_TX_REJECTED) == 0; i++)
			sct_dmr_poll(t += 10);
		CHECK(count_ev(DMR_EV_TX_REJECTED) == 1 && !m->is_transmitting());
		bus_down = false;
		nsent = 0;
		sct_dmr_poll(t += 1000);
		CHECK(nsent > 0 && sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL) != NULL);
		answer_start(t);
	}

	// A terminator queued long after its slot (a stalled task), its burst too close: it waits for the next superframe all
	// the same, and that one's end is known. Then a second call in the same transmission: the chip ends that
	for (int second = 0; second < 2; second++) {
		nsent = nev = 0;
		sct_dmr_poll(t += 1000);
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		uint32_t e0 = t_edges;
		for (int i = 0; i < 9; i++) {
			w = i < 3 ? burst(DMR_BURST_VOICE_LC_HEADER, 0, 12) : burst(DMR_BURST_VOICE, (uint8_t)(i - 3), 27);
			CHECK(m->tx_queue(&w));
			if (i < 4)
				frame_ok(t + 2);
			sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		}
		t_edges = e0 + 2 * 14;			// 11 voice bursts over
		sct_dmr_poll(t += SCT_DMR_TERM_HOLD_MS + 40);
		w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
		CHECK(m->tx_queue(&w));
		if (!second)
			m->tx_end();
		sct_dmr_poll(t += 10);
		CHECK(frames_sent() == 4);
		t_edges = e0 + 2 * 15;
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		CHECK(frames_sent() == 4);
		t_edges = e0 + 2 * 16;
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		CHECK(frames_sent() == 5);
		frame_ok(t + 2);
		if (second) {
			w = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
			CHECK(m->tx_queue(&w));
			sct_dmr_poll(t += SCT_DMR_SLOT_MS);
			frame_ok(t + 2);
			for (int i = 0; i < 6; i++) {
				w = burst(DMR_BURST_VOICE, (uint8_t)i, 27);
				CHECK(m->tx_queue(&w));
				sct_dmr_poll(t += SCT_DMR_SLOT_MS);
				if (i == 0)
					frame_ok(t + 2);
			}
			w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
			CHECK(m->tx_queue(&w));
			m->tx_end();
			sct_dmr_poll(t += SCT_DMR_SLOT_MS);
			CHECK(frames_sent() == 8);
			frame_ok(t + 2);
		}
		t_edges = e0 + 2 * (second ? 40 : 22) - 1;
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		CHECK(m->is_transmitting());
		t_edges++;
		sct_dmr_poll(t += SCT_DMR_SLOT_MS);
		CHECK(m->is_transmitting() == (second != 0));
		ends += second == 0;
		if (second)
			far_done(t += 2);
		CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());
	}

	// A host's voice with a repeated index: its last burst F opens a superframe of the chip's, so the terminator waits for
	// its slot
	nsent = nev = 0;
	sct_dmr_poll(t += 1000);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	uint32_t e1 = t_edges;
	w = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	CHECK(m->tx_queue(&w));
	frame_ok(t + 2);
	sct_dmr_poll(t += SCT_DMR_SLOT_MS);
	for (int i = 0; i < 7; i++) {
		w = burst(DMR_BURST_VOICE, (uint8_t)(i < 6 ? i : 5), 27);
		CHECK(m->tx_queue(&w));
		if (i == 0)
			frame_ok(t + 2);
		if (i < 6)
			sct_dmr_poll(t += SCT_DMR_SLOT_MS);
	}
	t_edges = e1 + 2 * 4;
	w = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
	CHECK(m->tx_queue(&w));
	sct_dmr_poll(t += 10);
	CHECK(frames_sent() == 2);
	m->tx_abort();

	// A refused terminator after voice: the voice's falls don't end the call, the chip does
	nsent = nev = 0;
	sct_dmr_poll(t += 1000);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t v = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	CHECK(m->tx_queue(&v));
	v = burst(DMR_BURST_VOICE, 0, 27);
	CHECK(m->tx_queue(&v));
	frame_ok(t + 5);
	sct_dmr_poll(t += SCT_DMR_SLOT_MS);
	frame_ok(t + 5);
	v = burst(DMR_BURST_TERMINATOR_LC, 0, 12);
	CHECK(m->tx_queue(&v));
	m->tx_end();
	sct_dmr_poll(t += SCT_DMR_SLOT_MS);
	static const uint8_t no[] = { 0x43, SCT_ACK_LENGTH };
	chip_packet(no, 2, SCT_TYPE_DMR, t + 5);
	for (int i = 0; i < 250; i++) {
		if (i % 15 == 0)
			t_edges++;
		sct_dmr_poll(t += 2);
	}
	CHECK(count_ev(DMR_EV_TX_DONE) == 0 && m->is_transmitting());
	far_done(t += 2);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());

	// A refused frame never goes on the air: its burst never comes, and the end is the chip's or the drain's
	t += 1000;
	nsent = nev = 0;
	sct_dmr_poll(t);
	CHECK(tx_begin_answered(DMR_TIMING_ASAP, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t b = burst(DMR_BURST_CSBK, 0, 12);
	CHECK(m->tx_queue(&b));
	m->tx_end();
	chip_packet(no, 2, SCT_TYPE_DMR, t + 5);
	sct_dmr_poll(t += 100);
	CHECK(count_ev(DMR_EV_TX_DONE) == 0 && m->is_transmitting());
	sct_dmr_poll(t + SCT_DMR_DONE_MS);
	CHECK(count_ev(DMR_EV_TX_DONE) == 1 && !m->is_transmitting());
	sct_dmr_get_stats(&st);
	CHECK(st.tx_early == ends);
	m->stop();
}

// Fields the board gives at each transmission (a modulator gain by band): one control packet before WORK_MODE
// transmit, asked for again at every key-up
static uint8_t t_band;	// 0: the board gives none
static const uint8_t t_gain_a[2] = { 0x0C, 0x60 };
static const uint8_t t_gain_b[2] = { 0x24, 0x75 };
static const sct_field_t t_tx_a[] = { { SCT_F_MOD_GAIN, 2, t_gain_a } };
static const sct_field_t t_tx_b[] = { { SCT_F_MOD_GAIN, 2, t_gain_b } };

static uint8_t d_tx_fields(const sct_field_t **f, void *ctx)
{
	(void)ctx;
	if (t_band == 0)
		return 0;
	*f = t_band == 1 ? t_tx_a : t_tx_b;
	return 1;
}

static const sct_dmr_port_t port_txf = {
	.send = d_send, .call_option = { 0x41, 0x40, 0x42, 0x47, 0x08 }, .tx_fields = d_tx_fields,
	.ready = d_ready, .lock = d_lock, .unlock = d_unlock,
};

// codec_start: each start sends the board's codec writes, in order, after the start packet; none without it
static const sct_codec_write_t t_cstart[] = { { 0, 0x3C, 0x11 }, { 1, 0x10, 0x08 } };
static const sct_dmr_port_t port_cstart = {
	.send = d_send, .call_option = { 0x41, 0x40, 0x42, 0x47, 0x08 }, .codec_start = t_cstart, .codec_start_count = 2,
	.ready = d_ready, .lock = d_lock, .unlock = d_unlock,
};

static void test_dmr_codec_start(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE };

	sct_dmr_init(&port_cstart);
	for (int k = 0; k < 2; k++) {
		nsent = 0;
		CHECK(m->start(&cfg, on_event, NULL));
		CHECK(nsent == 6 && sent[1].pkt[5] == SCT_TYPE_DMR && is_codec(4, &t_cstart[0]) && is_codec(5, &t_cstart[1]));
		m->stop();
	}
	sct_dmr_init(&port_opts);
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(codec_count(&t_cstart[0]) == 0);
	m->stop();
}

// tx_aux
static bool aux_known = true;
static bool d_aux_ok(void)
{
	return aux_known;
}

static const uint8_t t_aux[4] = { 0x3B, 0x45, 0x3B, 0xB5 };

static const sct_dmr_port_t port_aux = {
	.send = d_send, .call_option = { 0x42, 0x00, 0x31, 0x07, 0x00 },
	.ready = d_ready, .lock = d_lock, .unlock = d_unlock,
	.tx_aux = t_aux, .tx_aux_ok = d_aux_ok,
};

// Packet i's tx_aux value at a, or -1
static int aux_value(int i, uint16_t a)
{
	for (int j = 0; j + 4 < sent[i].len; j++)
		if (sent[i].pkt[j] == 0x3F && sent[i].pkt[j + 1] == (uint8_t)(a >> 8) && sent[i].pkt[j + 2] == (uint8_t)a)
			return sent[i].pkt[j + 3] << 8 | sent[i].pkt[j + 4];
	return -1;
}

// One superframe from burst A, with lc set before it when given; true if burst A sent a voice LC frame
static bool aux_superframe(uint32_t *t, const uint8_t *lc)
{
	int before = frames_sent();

	if (lc != NULL)
		m->set_embedded_lc(lc);
	for (int i = 0; i < 6; i++) {
		dmr_tx_burst_t b = burst(DMR_BURST_VOICE, (uint8_t)i, 27);

		CHECK(m->tx_queue(&b));
		sct_dmr_poll(*t);
		if (frames_sent() != before) {
			frame_ok(*t);
			before = -1;
		}
		*t += 60;
	}
	return before < 0;
}

// tx_aux packets at 0x3BB5 in sent[k..nsent): how many, the last value, the first one's packet
static int aux_writes(int k, int *last, int *at)
{
	int n = 0;

	for (int i = k; i < nsent; i++) {
		int v = aux_value(i, 0x3BB5);

		if (v >= 0) {
			if (n++ == 0)
				*at = i;
			*last = v;
		}
	}
	return n;
}

// A transmission after tx_begin: an LC header and two superframes (lc in the second), or a CSBK alone
static void aux_tx(uint32_t *t, const uint8_t *lc, bool voice)
{
	dmr_tx_burst_t b = burst(voice ? DMR_BURST_VOICE_LC_HEADER : DMR_BURST_CSBK, 0, 12);

	b.payload[0] = 0;
	CHECK(m->tx_queue(&b));
	sct_dmr_poll(*t);
	frame_ok(*t);
	*t += 60;
	if (voice) {
		aux_superframe(t, NULL);
		aux_superframe(t, lc);
		aux_superframe(t, NULL);
	}
	m->tx_abort();
	*t += 1000;
}

// The transmissions after one with a position, without one (a privacy call carries none, a data one neither): what
// was written is gone before their first burst, once, even when the link refused it at tx_begin
static void aux_clears(uint32_t *t, const uint8_t *x8, const uint8_t *x4)
{
	int k, k1, n, last = -1, at = -1, frame = -1;

	// Held until the header went: nothing while its answer is owed, then at the next poll
	sct_dmr_poll(*t);
	k = nsent;
	bus_hold_aux = true;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	dmr_tx_burst_t hb = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	hb.payload[0] = 0;
	CHECK(m->tx_queue(&hb));
	sct_dmr_poll(*t + 1);
	CHECK(!bus_hold_aux);
	k1 = nsent;
	sct_dmr_poll(*t + 5);
	sct_dmr_poll(*t + 10);
	CHECK(aux_writes(k1, &last, &at) == 0);
	frame_ok(*t + 15);
	for (uint32_t u = 20; u <= 100; u += 5)	// the header's answer, or its slot over
		sct_dmr_poll(*t + u);
	CHECK(aux_writes(k1, &last, &at) == 1 && last == 0);
	m->tx_abort();
	*t += 1000;
	// A position again
	k = nsent;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	aux_tx(t, x8, true);
	CHECK(aux_writes(k, &last, &at) >= 1 && last > 0);

	k = nsent;
	bus_refuse_aux = 0x3BB5;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(bus_refuse_aux < 0);	// tried at tx_begin
	aux_tx(t, x4, true);
	for (int i = k; i < nsent && frame < 0; i++)
		if (sent_field(i, SCT_F_DATA_FRAME, NULL) != NULL)
			frame = i;
	n = aux_writes(k, &last, &at);
	CHECK(n == 1 && last == 0 && frame >= 0 && at < frame);

	k = nsent;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	aux_tx(t, x4, true);
	CHECK(aux_writes(k, &last, &at) == 0);

	// A position again, then data alone
	k = nsent;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	aux_tx(t, x8, true);
	CHECK(aux_writes(k, &last, &at) >= 1 && last > 0);
	k = nsent;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	k1 = nsent;
	aux_tx(t, NULL, false);
	n = aux_writes(k, &last, &at);
	CHECK(n == 1 && last == 0 && at < k1);

	// A call whose first LC has an FLCO of 8 or more: it goes in the voice frame and changes nothing of tx_aux
	static const uint8_t x28[9] = { 0x28, 0, 1, 2, 3, 4, 5, 6, 7 };
	dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);

	b.payload[0] = 0;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(m->tx_queue(&b));
	sct_dmr_poll(*t);
	frame_ok(*t);
	*t += 60;
	k = nsent;
	CHECK(aux_superframe(t, x28));
	CHECK(!aux_superframe(t, x8));
	aux_superframe(t, NULL);
	CHECK(aux_writes(k, &last, &at) == 1 && last == 1);
	m->tx_abort();
	*t += 1000;
}

static void test_dmr_tx_aux(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	static const uint8_t x4[9] = { 0x04, 0, 0x45, 'A', 'B', 'C', 'D', 'E', 'F' };
	static const uint8_t x5[9] = { 0x05, 0, 'G', 'H', 'I', 'J', 'K', 'L', 'M' };
	static const uint8_t x8[9] = { 0x08, 0x00, 0x07, 0x87, 0xFB, 0x44, 0x2F, 0xFF, 0xA3 };
	uint8_t call_lc[9], bits[16];
	uint32_t t = 5000;
	const uint8_t *d;
	int k;

	for (int e = 0; e < 2; e++) {
		aux_known = e == 0;
		sct_dmr_init(&port_aux);
		CHECK(m->tx_no_gps_lc != NULL && m->tx_no_gps_lc() == !aux_known);	// a version not known: no position
		nsent = nev = 0;
		sct_dmr_poll(t);
		CHECK(m->start(&cfg, on_event, NULL));
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
		b.payload[0] = 0;	// FLCO 0, a group call
		CHECK(m->tx_queue(&b));
		sct_dmr_poll(t);
		frame_ok(t);
		memcpy(call_lc, b.payload, sizeof(call_lc));
		t += 60;

		// The call's LC in the first voice frame, the next once, the call LC not again
		CHECK(aux_superframe(&t, NULL));
		CHECK(aux_superframe(&t, x4));
		d = sent_field(nsent - 1, SCT_F_DATA_FRAME, NULL);
		CHECK(d != NULL && d[0] == SCT_PROP_VOICE_LC && d[2] == 0x04);
		CHECK(!aux_superframe(&t, call_lc));
		CHECK(!aux_superframe(&t, x4));

		// No voice frame; tx_aux
		k = nsent;
		CHECK(!aux_superframe(&t, x8));
		CHECK(!aux_superframe(&t, call_lc));
		dmr_emb_lc_encode_bits(x8, bits);
		int w = -1;
		for (int i = k; i < nsent; i++)
			if (aux_value(i, 0x3BB5) >= 0) {
				w = i;
				break;
			}
		if (!aux_known) {
			CHECK(w < 0);	// nothing written
		} else {
			CHECK(w >= 0 && aux_value(w, 0x3BB5) == 2);
			for (int j = 0; j < 8; j++)
				CHECK(aux_value(w, (uint16_t)(0x3B4D + j)) == (bits[2 * j] << 8 | bits[2 * j + 1]));
			// Another, then tx_aux again
			k = nsent;
			CHECK(aux_superframe(&t, x5));
			CHECK(!aux_superframe(&t, x8));
			w = -1;
			for (int i = k; i < nsent; i++)
				if (aux_value(i, 0x3BB5) >= 0)
					w = i;
			CHECK(w >= 0 && aux_value(w, 0x3BB5) == 3 && aux_value(w, 0x3B55) == (bits[0] << 8 | bits[1]));
		}
		if (aux_known) {
			// A write the link didn't take goes at the next burst
			bool wrote = false;

			m->set_embedded_lc(x8);
			for (int i = 0; i < 6; i++) {
				dmr_tx_burst_t vb = burst(DMR_BURST_VOICE, (uint8_t)i, 27);
				int n0 = nsent;

				bus_refuses = i == 1 ? nsent : -1;
				CHECK(m->tx_queue(&vb));
				sct_dmr_poll(t);
				for (int j = n0; j < nsent; j++)
					wrote = wrote || aux_value(j, 0x3BB5) > 0;
				t += 60;
			}
			bus_refuses = -1;
			CHECK(wrote);
		}
		// An LC the link didn't take goes at the next burst A
		static const uint8_t x6[9] = { 0x06, 0, 'N', 'O', 'P', 'Q', 'R', 'S', 'T' };
		int before = frames_sent();

		m->set_embedded_lc(x6);
		for (int i = 0; i < 6; i++) {
			dmr_tx_burst_t vb = burst(DMR_BURST_VOICE, (uint8_t)i, 27);

			bus_refuses = i == 0 ? nsent : -1;
			CHECK(m->tx_queue(&vb));
			sct_dmr_poll(t);
			t += 60;
		}
		bus_refuses = -1;
		CHECK(frames_sent() == before);
		k = nsent;
		CHECK(aux_superframe(&t, NULL));
		d = NULL;
		for (int i = k; i < nsent && d == NULL; i++)
			d = sent_field(i, SCT_F_DATA_FRAME, NULL);
		CHECK(d != NULL && d[0] == SCT_PROP_VOICE_LC && d[2] == 0x06);
		for (int i = 0; i < nsent; i++) {
			d = sent_field(i, SCT_F_DATA_FRAME, NULL);
			CHECK(d == NULL || d[0] != SCT_PROP_VOICE_LC || (d[2] & 0x3F) < 8);
		}
		m->tx_abort();
		t += 1000;
		if (aux_known)
			aux_clears(&t, x8, x4);
	}
	aux_known = true;
}

static void test_dmr_tx_fields(void)
{
	dmr_config_t cfg = { .own_id = 1234567, .cc = 1, .access = DMR_ACCESS_IMPOLITE };
	const uint8_t *d;
	uint8_t n;
	uint32_t t = 5000;
	sct_dmr_stats_t st0, st;

	sct_dmr_init(&port_txf);
	// Start sends them too, after the start packet, so the first transmission's aren't the chip's first
	t_band = 1;
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(nsent >= 2 && sent[nsent - 1].pkt[5] == SCT_TYPE_CONTROL);
	d = sent_field(nsent - 1, SCT_F_MOD_GAIN, &n);
	CHECK(d != NULL && n == 2 && memcmp(d, t_gain_a, 2) == 0);
	m->stop();
	// None given: start sends no gain
	t_band = 0;
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	for (int i = 0; i < nsent; i++)
		CHECK(sent_field(i, SCT_F_MOD_GAIN, NULL) == NULL);
	sct_dmr_poll(t);
	for (uint8_t k = 1; k <= 2; k++) {
		t_band = k;
		nsent = 0;
		CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
		CHECK(nsent == 3 && sent[0].pkt[5] == SCT_TYPE_CONTROL);
		d = sent_field(0, SCT_F_MOD_GAIN, &n);
		CHECK(d != NULL && n == 2 && memcmp(d, k == 1 ? t_gain_a : t_gain_b, 2) == 0);
		d = sent_field(2, SCT_F_WORK_MODE, NULL);
		CHECK(d != NULL && d[0] == 2 && sent_field(2, SCT_F_MOD_GAIN, NULL) == NULL);
		// The field's status is no frame's answer and no NAK
		static const uint8_t a[] = { SCT_F_MOD_GAIN, SCT_ACK_OK };
		sct_dmr_get_stats(&st0);
		chip_packet(a, 2, SCT_TYPE_CONTROL, t + 1);
		sct_dmr_get_stats(&st);
		CHECK(st.naks == st0.naks && st.rx_bad == st0.rx_bad && st.tx_acks == st0.tx_acks && !st.sending);
		m->tx_abort();
	}
	// None given: no control packet
	t_band = 0;
	nsent = 0;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(nsent == 2 && sent_field(1, SCT_F_WORK_MODE, NULL) != NULL);
	m->tx_abort();
	m->stop();
}

// The debug link's field access: a write answered by its echo, a refusal, a query's data, and no answer at all
static void test_chip_answers(void)
{
	sct_dmr_stats_t st;
	static const uint8_t refuse[] = { SCT_F_WORK_MODE, SCT_ACK_UNKNOWN };
	static const uint8_t ready[] = { SCT_F_ACK, SCT_ACK_RESET_READY };
	static const uint8_t bad_vocoder[] = { SCT_F_NEW_EVENT, SCT_EV_WRONG_VOCODER };
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	dmr_tx_burst_t b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	uint32_t t = 5000;

	// No frame until WORK_MODE is answered, and the answer lets it go
	start();
	sct_dmr_poll(t);
	wm_silent = true;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	CHECK(m->tx_queue(&b));
	sct_dmr_poll(t + 2);
	CHECK(frames_sent() == 0);
	wm_silent = false;
	// Unanswered, the Packet Interface's 40 ms later it goes anyway, and is counted
	sct_dmr_poll(t + 39);
	CHECK(frames_sent() == 0);
	sct_dmr_poll(t + 40);
	sct_dmr_get_stats(&st);
	CHECK(frames_sent() == 1 && st.mode_timeouts == 1);
	m->tx_abort();

	// WORK_MODE refused: the stack is told, the chip goes back to receive
	t += 1000;
	sct_dmr_poll(t);
	nev = 0;
	wm_silent = true;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	wm_silent = false;
	chip_packet(refuse, sizeof(refuse), SCT_TYPE_CONTROL, t + 1);
	CHECK(!m->is_transmitting() && count_ev(DMR_EV_TX_REJECTED) == 1);

	// The frame that starts the voice refused: the same. One after it is only counted
	t += 1000;
	sct_dmr_poll(t);
	nev = 0;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	sct_dmr_poll(t);
	b = burst(DMR_BURST_VOICE, 0, 27);
	CHECK(m->tx_queue(&b));
	sct_dmr_poll(t + 1);
	CHECK(frames_sent() >= 1);
	static const uint8_t nak[] = { SCT_F_DATA_FRAME, SCT_ACK_FIELD_ERROR };

	chip_packet(nak, sizeof(nak), SCT_TYPE_DMR, t + 2);
	CHECK(!m->is_transmitting() && count_ev(DMR_EV_TX_REJECTED) == 1);

	// A transmission aborted while its voice's first frame waits for an answer: in the next one, a refused header is
	// only counted
	t += 1000;
	sct_dmr_poll(t);
	nev = 0;
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	sct_dmr_poll(t);
	CHECK(m->tx_queue(&b));
	sct_dmr_poll(t + 1);
	CHECK(frames_sent() >= 1);
	m->tx_abort();
	t += 1000;
	sct_dmr_poll(t);
	CHECK(tx_begin_answered(DMR_TIMING_OWN, 1, DMR_ACCESS_IMPOLITE));
	sct_dmr_poll(t);
	b = burst(DMR_BURST_VOICE_LC_HEADER, 0, 12);
	CHECK(m->tx_queue(&b));
	sct_dmr_poll(t + 1);
	chip_packet(nak, sizeof(nak), SCT_TYPE_DMR, t + 2);
	CHECK(m->is_transmitting() && count_ev(DMR_EV_TX_REJECTED) == 0);
	m->tx_abort();

	// ACK 0x01 within a second of the start is the chip's answer to it: nothing happens
	sct_dmr_get_stats(&st);
	uint32_t restarts = st.chip_restarts;

	t += 3000;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	nsent = 0;
	chip_packet(ready, sizeof(ready), SCT_TYPE_CONTROL, t + 900);
	sct_dmr_poll(t + 901);
	sct_dmr_get_stats(&st);
	CHECK(st.chip_restarts == restarts && nsent == 0);

	// Also when no poll has run for seconds before the start, as at the first one after the boot
	CHECK(m->start(&cfg, on_event, NULL));
	nsent = 0;
	t += 5000;
	chip_packet(ready, sizeof(ready), SCT_TYPE_CONTROL, t);
	sct_dmr_poll(t + 1);
	sct_dmr_get_stats(&st);
	CHECK(st.chip_restarts == restarts && nsent == 0);

	// ACK 0x01 later: the chip restarted, the whole start goes again, at most once a second
	t += 2000;
	sct_dmr_poll(t);
	nsent = 0;
	chip_packet(ready, sizeof(ready), SCT_TYPE_CONTROL, t + 1);
	sct_dmr_get_stats(&st);
	CHECK(st.chip_restarts == restarts + 1);
	sct_dmr_poll(t + 2);
	CHECK(nsent >= 4 && sent_field(0, SCT_F_PROCESS_MODE, NULL) != NULL);
	nsent = 0;
	chip_packet(ready, sizeof(ready), SCT_TYPE_CONTROL, t + 3);
	sct_dmr_poll(t + 4);
	CHECK(nsent == 0);
	chip_packet(ready, sizeof(ready), SCT_TYPE_CONTROL, t + 1003);
	sct_dmr_poll(t + 1004);
	CHECK(nsent >= 4);

	// A field of the start refused: one retry, then left alone
	t += 3000;
	sct_dmr_poll(t);
	CHECK(m->start(&cfg, on_event, NULL));
	nsent = 0;
	static const uint8_t refused_field[] = { SCT_F_PROCESS_MODE, SCT_ACK_FIELD_ERROR };
	static const uint8_t slot_ok[] = { SCT_F_DMR_CALL_SLOT, SCT_ACK_OK };

	chip_packet(refused_field, sizeof(refused_field), SCT_TYPE_CONTROL, t + 1);
	sct_dmr_poll(t + 1001);
	CHECK(nsent >= 4);
	nsent = 0;
	chip_packet(refused_field, sizeof(refused_field), SCT_TYPE_CONTROL, t + 1002);
	sct_dmr_poll(t + 2100);
	CHECK(nsent == 0);
	chip_packet(slot_ok, sizeof(slot_ok), SCT_TYPE_DMR, t + 2101);

	// A hunt that goes on: the receive mode is sent again at the limit, once, and a verified report after that counts.
	// A repeater channel only: on a simplex one the hunt never restarts (test_dmr_rx_bs_direct)
	static const uint8_t hunting[] = { SCT_F_DMR_SLOT_FOUND, 0x8B };
	static const uint8_t verified[] = { SCT_F_DMR_SLOT_FOUND, 0xAB };
	dmr_config_t rmo = cfg;

	rmo.repeater = true;
	m->configure(&rmo);
	m->rx_restart();
	nsent = 0;
	for (int i = 1; i < SCT_DMR_HUNT_LONG; i++)
		chip_packet(hunting, sizeof(hunting), SCT_TYPE_READ, t + 2101);
	CHECK(nsent == 0);
	chip_packet(hunting, sizeof(hunting), SCT_TYPE_READ, t + 2101);
	CHECK(nsent == 2 && sent_field(0, SCT_F_WORK_MODE, NULL) != NULL);
	sct_dmr_get_stats(&st);
	CHECK(st.rehunts == 1);
	for (int i = 0; i < 2 * SCT_DMR_HUNT_LONG; i++)
		chip_packet(hunting, sizeof(hunting), SCT_TYPE_READ, t + 2101);
	CHECK(nsent == 2 && !m->slot_verified());
	chip_packet(verified, sizeof(verified), SCT_TYPE_READ, t + 2101);
	CHECK(m->slot_verified());

	// A base station sync report is a slot tick for the stack, with the slot from the TC bit; a mobile one isn't
	static const uint8_t bs_ts1[] = { SCT_F_DMR_SLOT_FOUND, 0x83 };
	static const uint8_t bs_ts2[] = { SCT_F_DMR_SLOT_FOUND, 0x87 };
	static const uint8_t ms[] = { SCT_F_DMR_SLOT_FOUND, 0x01 };

	nev = 0;
	keep_ticks = true;
	chip_packet(bs_ts1, sizeof(bs_ts1), SCT_TYPE_READ, t + 2101);
	CHECK(count_ev(DMR_EV_SLOT_TICK) == 1 && evs[0].ts == 1);
	chip_packet(bs_ts2, sizeof(bs_ts2), SCT_TYPE_READ, t + 2101);
	CHECK(count_ev(DMR_EV_SLOT_TICK) == 2 && evs[1].ts == 2);
	chip_packet(ms, sizeof(ms), SCT_TYPE_READ, t + 2101);
	CHECK(count_ev(DMR_EV_SLOT_TICK) == 2);
	keep_ticks = false;

	// NEW_EVENT 15 is counted, nothing else
	chip_packet(bad_vocoder, sizeof(bad_vocoder), SCT_TYPE_READ, t + 2102);
	sct_dmr_get_stats(&st);
	CHECK(st.rx_unsupported == 1);
	m->stop();
}

static void test_field_access(void)
{
	dmr_config_t cfg = { .own_id = 1, .cc = 1 };
	uint8_t d[4], n = 0, v = 0;
	sct_dmr_stats_t st;

	CHECK(sct_dmr_modem.start(&cfg, on_event, NULL));
	// Not while the start waits for its answers: a general-error ACK then would be ambiguous
	v = 8;
	CHECK(!sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x2F, &v, 1, false));
	const uint8_t slot_ok[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, SCT_F_DMR_CALL_SLOT, 0x00 };
	sct_dmr_packet(slot_ok, sizeof(slot_ok), 5);
	nsent = 0;
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 0);
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x2F, &v, 1, false));
	CHECK(nsent == 1 && sent[0].pkt[5] == SCT_TYPE_CONTROL && sent[0].pkt[6] == 0x2F && sent[0].pkt[7] == 8);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 0);
	const uint8_t ok[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x2F, 0x00 };
	sct_dmr_packet(ok, sizeof(ok), 10);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 1);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 0);
	// Never toward the chip's flash: the flash and program classes, a memory write into the I/O registers, an
	// unknown ID whose bytes could hold a memory write. Nothing is sent
	nsent = 0;
	const uint8_t io_w[] = { 0xF8, 0x08, 0x03, 0x08 }, ram_w[] = { 0x10, 0x71, 0x01, 0x70 }, io_r[] = { 0xF8, 0x08 };
	const uint8_t hidden[] = { 0x3F, 0xF8, 0x08, 0x03, 0x08 };
	CHECK(!sct_dmr_field_begin(SCT_TYPE_DPMR, 0x93, &v, 1, false));
	CHECK(!sct_dmr_field_begin(SCT_TYPE_PROGRAM, 0x80, &v, 1, true));
	CHECK(!sct_dmr_field_begin(SCT_TYPE_PROGRAM, 0x80, &v, 1, false));
	CHECK(!sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x3F, io_w, sizeof(io_w), false));
	CHECK(!sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x3F, io_w, 1, false));
	CHECK(!sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x38, hidden, sizeof(hidden), false));
	CHECK(nsent == 0);
	// A memory write below the I/O registers, a memory read anywhere: sent
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x3F, ram_w, sizeof(ram_w), false));
	sct_dmr_packet(ok, sizeof(ok), 11);
	(void)sct_dmr_field_poll(d, sizeof(d), &n);
	CHECK(sct_dmr_field_begin(SCT_TYPE_READ, 0x3F, io_r, sizeof(io_r), false));
	CHECK(nsent == 2);
	sct_dmr_field_cancel();
	// A codec register is no field: 0x08 is a 3-byte field ID, but a codec write is the register and one value
	nsent = 0;
	v = 0x00;
	CHECK(sct_dmr_field_begin(SCT_TYPE_CODEC, 0x08, &v, 1, false));
	CHECK(nsent == 1 && sent[0].pkt[4] == 0x02 && sent[0].pkt[5] == SCT_TYPE_CODEC && sent[0].pkt[6] == 0x08 &&
	      sent[0].pkt[7] == 0x00);
	// Its answer is an ACK_MESSAGE in a codec packet, not the register: OK completes the write, a refusal fails it
	const uint8_t codec_ok[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, SCT_TYPE_CODEC, SCT_F_ACK, SCT_ACK_OK };
	const uint8_t codec_no[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, SCT_TYPE_CODEC, SCT_F_ACK, 0x05 };
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 0);
	sct_dmr_packet(codec_ok, sizeof(codec_ok), 12);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 1 && n == 0);
	CHECK(sct_dmr_field_begin(SCT_TYPE_CODEC, 0x10, &v, 1, false));
	sct_dmr_packet(codec_no, sizeof(codec_no), 13);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == -1);
	// Without a codec write waiting, a codec packet is nobody's: a field waits on its own answer
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x2F, &v, 1, false));
	sct_dmr_packet(codec_ok, sizeof(codec_ok), 14);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 0);
	sct_dmr_field_cancel();
	// Refused, and not counted against the engine
	sct_dmr_get_stats(&st);
	uint32_t naks = st.naks;
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x2F, &v, 1, false));
	const uint8_t no[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x2F, SCT_ACK_UNKNOWN };
	sct_dmr_packet(no, sizeof(no), 20);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == -1);
	sct_dmr_get_stats(&st);
	CHECK(st.naks == naks);
	// A general-error ACK while the engine has a packet out (here the start, run again) is the engine's: counted as
	// its NAK, and the field's answer stays to come
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x2F, &v, 1, false));
	sct_dmr_modem.stop();
	CHECK(sct_dmr_modem.start(&cfg, on_event, NULL));
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x2F, &v, 1, false) == false);
	sct_dmr_packet(no, sizeof(no), 25);
	sct_dmr_get_stats(&st);
	CHECK(st.naks == naks + 1);
	sct_dmr_packet(slot_ok, sizeof(slot_ok), 26);
	// A query: the read bit on, the ID alone; the answer's data comes back
	nsent = 0;
	CHECK(sct_dmr_field_begin(SCT_TYPE_DMR, SCT_F_DMR_CC, NULL, 0, true));
	CHECK(nsent == 1 && sent[0].pkt[5] == (SCT_TYPE_DMR | SCT_TYPE_READ) && sent[0].pkt[4] == 1 && sent[0].pkt[6] == SCT_F_DMR_CC);
	const uint8_t cc[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x25, SCT_F_DMR_CC, 0x07 };
	sct_dmr_packet(cc, sizeof(cc), 30);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 1 && n == 1 && d[0] == 7);
	// A version query (the vendor script's TYPE 3 with the read bit): its text comes back whole, or cut to cap
	uint8_t txt[SCT_DMR_FIELD_MAX];
	static const uint8_t ver[] = { 0x84, 0xA9, 0x61, 0x00, 0x0C, 0x23, SCT_F_Q_SW_VER, 0x0A,
				       'V', '2', '.', '0', '1', '.', '0', '1', 'P', 'F' };
	CHECK(sct_dmr_field_begin(0x03, SCT_F_Q_SW_VER, NULL, 0, true));
	sct_dmr_packet(ver, sizeof(ver), 40);
	CHECK(sct_dmr_field_poll(txt, sizeof(txt), &n) == 1 && n == 10 && memcmp(txt, "V2.01.01PF", 10) == 0);
	CHECK(sct_dmr_field_begin(0x03, SCT_F_Q_SW_VER, NULL, 0, true));
	sct_dmr_packet(ver, sizeof(ver), 50);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 1 && n == 4 && memcmp(d, "V2.0", 4) == 0);
	// A bench change of an option byte goes out at once and stays for the next configure
	nsent = 0;
	v = 0x82;
	CHECK(sct_dmr_call_option(2, &v, true) && v == 0x82);
	uint8_t flen = 0;
	const uint8_t *opt = sent_field(0, SCT_F_DMR_CALL_OPTION, &flen);
	CHECK(nsent == 1 && opt != NULL && flen == 5 && opt[2] == 0x82);
	v = 0;
	CHECK(sct_dmr_call_option(2, &v, false) && v == 0x82);
	CHECK(!sct_dmr_call_option(5, &v, false));
	v = port.call_option[2];
	sct_dmr_call_option(2, &v, true);
	sct_dmr_modem.stop();
}

#if CONFIG_DEBUGLINK
// The report log: the listed IDs' reports as hex lines, 24 bytes a line; answers and other fields not logged
static void test_report_log(void)
{
	// A report (the read bit in TYPE): CHAN_D with three 9-byte voice frames, then DMR_CC in the same packet
	uint8_t chan_d[6 + 2 + 27 + 2] = { 0x84, 0xA9, 0x61, 0x00, 2 + 27 + 2, SCT_TYPE_CONTROL | SCT_TYPE_READ,
					   SCT_F_CHAN_D, 27 };
	for (uint8_t i = 0; i < 27; i++)
		chan_d[8 + i] = (uint8_t)(0x10 + i);
	chan_d[35] = SCT_F_DMR_CC;
	chan_d[36] = 0x05;

	start();
	log_lines = 0;
	sct_dmr_packet(chan_d, sizeof(chan_d), 5);
	CHECK(log_lines == 0);	// none listed
	CHECK(sct_dmr_report_log(SCT_F_CHAN_D, true) && sct_dmr_report_logged(SCT_F_CHAN_D));
	CHECK(!sct_dmr_report_logged(SCT_F_DMR_CC));
	sct_dmr_packet(chan_d, sizeof(chan_d), 10);
	CHECK(log_lines == 2);
	CHECK(strcmp(log_line[0], "sct 20 01 27+0 101112131415161718191a1b1c1d1e1f2021222324252627") == 0);
	CHECK(strcmp(log_line[1], "sct 20 01 27+24 28292a") == 0);
	// Every field: the CC too
	log_lines = 0;
	CHECK(sct_dmr_report_log(SCT_DMR_LOG_ALL, true));
	sct_dmr_packet(chan_d, sizeof(chan_d), 15);
	CHECK(log_lines == 3 && strcmp(log_line[2], "sct 20 77 1+0 05") == 0);
	// A field's answer (an ACK) isn't logged
	log_lines = 0;
	const uint8_t ok[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x2F, 0x00 };
	sct_dmr_packet(ok, sizeof(ok), 20);
	CHECK(log_lines == 0);
	// The list: four at most, an ID once, off removes one, off with ALL clears it; ID 0 never goes in
	CHECK(sct_dmr_report_log(SCT_DMR_LOG_ALL, false) && !sct_dmr_report_logged(SCT_F_CHAN_D));
	CHECK(!sct_dmr_report_log(0, true));
	for (uint8_t id = 1; id <= SCT_DMR_LOG_IDS; id++)
		CHECK(sct_dmr_report_log(id, true));
	CHECK(sct_dmr_report_log(2, true));	// already in
	CHECK(!sct_dmr_report_log(0x30, true));
	CHECK(sct_dmr_report_log(2, false) && !sct_dmr_report_logged(2) && sct_dmr_report_logged(4));
	CHECK(sct_dmr_report_log(0x30, true) && sct_dmr_report_logged(0x30));
	CHECK(sct_dmr_report_log(0x31, false));	// not in: nothing to do
	CHECK(sct_dmr_report_log(SCT_DMR_LOG_ALL, false));
	log_lines = 0;
	sct_dmr_packet(chan_d, sizeof(chan_d), 25);
	CHECK(log_lines == 0);
	sct_dmr_modem.stop();
}
#endif

// A write of an ID the length table doesn't know goes out as the ID and the bytes given; a fixed-length ID with
// another length is refused (no packet)
// Playback of the MCU's frames with the DMR side stopped (NXDN voice): the vocoder set-up, four frames to a block held
// to PLAY_START, one block per VF_BLOCK_MS even from bursts, the end's part block filled with silence and a silent
// tail, refused while the DMR side runs, ended by a start
static bool pkt_is(int i, uint8_t type, const uint8_t *f, uint8_t n)
{
	return i < nsent && sent[i].pkt[5] == type && sent[i].pkt[4] == n && memcmp(&sent[i].pkt[6], f, n) == 0;
}

static void test_play(void)
{
	static const uint8_t setup[] = { SCT_F_CARRIER_READY, 0, SCT_F_WORK_MODE, 0, 0, 0, SCT_F_PROCESS_MODE, 0x02 };
	static const uint8_t loop[] = { SCT_F_WORK_MODE, 0x03, 0x03, 0x00 };
	static const uint8_t io_in[] = { SCT_F_VOCODER_IO_SET, 0x08 }, io_off[] = { SCT_F_VOCODER_IO_SET, 0x00 };
	static const uint8_t idle[] = { SCT_F_WORK_MODE, 0, 0, 0 };
	static const uint8_t sil[9] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };
	uint8_t f[9], blk[2 + 36];
	sct_dmr_stats_t st;

	sct_dmr_init(&port);
	nsent = 0;
	CHECK(m->play_begin != NULL && m->play_begin());
	CHECK(nsent == 3 && pkt_is(0, SCT_TYPE_DMR, setup, sizeof(setup)) && pkt_is(1, SCT_TYPE_DMR, loop, sizeof(loop)) &&
	      pkt_is(2, SCT_TYPE_CONTROL, io_in, sizeof(io_in)));
	nsent = 0;
	blk[0] = SCT_F_CHAN_D;
	blk[1] = 36;
	for (uint8_t i = 0; i < 6; i++) {
		memset(f, 0x10 + i, sizeof(f));
		m->play_frame(f);
		if (i < 4)
			memcpy(&blk[2 + 9 * i], f, 9);
	}
	CHECK(nsent == 0);	// held: fewer than PLAY_START
	sct_dmr_poll(5000);
	m->play_end();		// the drain: a block at once, then one each 80 ms, then a silent one while the last plays
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, blk, sizeof(blk)));
	nsent = 0;
	sct_dmr_poll(5079);
	CHECK(nsent == 0);
	sct_dmr_poll(5080);
	memset(&blk[2], 0x14, 9);
	memset(&blk[11], 0x15, 9);
	memcpy(&blk[20], sil, 9);
	memcpy(&blk[29], sil, 9);
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, blk, sizeof(blk)));
	nsent = 0;
	sct_dmr_poll(5160);
	memcpy(&blk[2], sil, 9);
	memcpy(&blk[11], sil, 9);
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, blk, sizeof(blk)));
	nsent = 0;
	sct_dmr_poll(5239);
	CHECK(nsent == 0 && sct_dmr_playing());
	sct_dmr_poll(5240);
	CHECK(nsent == 2 && pkt_is(0, SCT_TYPE_CONTROL, io_off, sizeof(io_off)) && pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)));
	sct_dmr_get_stats(&st);
	CHECK(st.play_blocks == 3 && !sct_dmr_playing());
	nsent = 0;
	m->play_frame(f);	// ended: nothing more goes
	m->play_end();
	CHECK(nsent == 0);

	// Bursts of five each 100 ms (YSF): one block each 80 ms from the first, never two at once, never short, in order
	uint32_t t = 6000, last = 0;
	uint8_t seq = 0, want = 0, nblk = 0;
	bool in_order = true, paced = true;

	CHECK(m->play_begin());
	for (uint32_t ms = 0; ms < 2000; ms++) {
		nsent = 0;
		sct_dmr_poll(t + ms);
		if (ms % 100 == 0)
			for (uint8_t i = 0; i < 5; i++) {
				memset(f, seq++, sizeof(f));
				m->play_frame(f);
			}
		for (uint8_t k = 0; k < nsent; k++) {
			uint8_t n;
			const uint8_t *d = sent_field(k, SCT_F_CHAN_D, &n);

			if (d == NULL || n != 36)
				continue;
			for (uint8_t i = 0; i < 4; i++)
				in_order = in_order && d[9 * i] == want++;
			paced = paced && (nblk == 0 || ms == last + 80);
			last = ms;
			nblk++;
		}
	}
	CHECK(in_order && paced && nblk >= 22);
	m->play_end();
	for (uint32_t ms = 2000; ms < 2600; ms++)
		sct_dmr_poll(t + ms);
	sct_dmr_get_stats(&st);
	CHECK(!sct_dmr_playing() && st.play_lost == 0 && st.play_late == 0);
	nsent = 0;

	// Not while the DMR side runs; a start takes the chip back from a playback
	start();
	nsent = 0;
	CHECK(!m->play_begin() && nsent == 0);
	m->stop();
	CHECK(m->play_begin());
	m->play_frame(f);
	nsent = 0;
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	CHECK(m->start(&cfg, on_event, NULL));	// the held frame dropped: the play ends at once
	CHECK(nsent > 2 && pkt_is(0, SCT_TYPE_CONTROL, io_off, sizeof(io_off)) && pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)));
	m->stop();
	booted = false;
	sct_dmr_init(&port);
	CHECK(!m->play_begin());	// a chip not booted
	booted = true;
}

// The encoder's frames for the MCU with the DMR side stopped (NXDN transmit): the block size, the work mode's
// loop-back and the output to the MCU; reported blocks come out a frame at a time, oldest first, the oldest dropped
// when the MCU falls two blocks behind; refused while the DMR side runs or a playback holds the vocoder
static void test_rec(void)
{
	static const uint8_t block[] = { SCT_F_CHAN_D, 0xFF, 0x00 };
	static const uint8_t setup[] = { SCT_F_CARRIER_READY, 0, SCT_F_WORK_MODE, 0, 0, 0, SCT_F_PROCESS_MODE, 0x02 };
	static const uint8_t loop[] = { SCT_F_WORK_MODE, 0x03, 0x03, 0x00 };
	static const uint8_t io_out[] = { SCT_F_VOCODER_IO_SET, 0x10 }, io_off[] = { SCT_F_VOCODER_IO_SET, 0x00 };
	static const uint8_t idle[] = { SCT_F_WORK_MODE, 0, 0, 0 };
	uint8_t rep[2 + 36], f[9];
	sct_dmr_stats_t st;

	sct_dmr_init(&port);
	nsent = 0;
	CHECK(m->rec_begin != NULL && m->rec_begin());
	CHECK(nsent == 4 && pkt_is(0, SCT_TYPE_CONTROL, block, sizeof(block)) &&
	      pkt_is(1, SCT_TYPE_DMR, setup, sizeof(setup)) && pkt_is(2, SCT_TYPE_DMR, loop, sizeof(loop)) &&
	      pkt_is(3, SCT_TYPE_CONTROL, io_out, sizeof(io_out)));
	CHECK(!m->rec_frame(f));	// nothing made yet
	CHECK(!m->play_begin());	// the vocoder is the encoder's

	rep[0] = SCT_F_CHAN_D;
	rep[1] = 36;
	for (uint8_t b = 0; b < 3; b++) {	// three blocks, the MCU taking none: the oldest 6 frames go
		for (uint8_t i = 0; i < 4; i++)
			memset(&rep[2 + 9 * i], 0x20 + 4 * b + i, 9);
		chip_packet(rep, sizeof(rep), SCT_TYPE_READ, 100 + 80u * b);
	}
	for (uint8_t i = 0; i < 6; i++) {
		CHECK(m->rec_frame(f) && f[0] == 0x26 + i && f[8] == 0x26 + i);
	}
	CHECK(!m->rec_frame(f));
	sct_dmr_get_stats(&st);
	CHECK(st.rec_frames == 12 && st.rec_lost == 6);

	nsent = 0;
	m->rec_end();
	CHECK(nsent == 2 && pkt_is(0, SCT_TYPE_CONTROL, io_off, sizeof(io_off)) && pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)));
	chip_packet(rep, sizeof(rep), SCT_TYPE_READ, 500);	// a late block after the end
	CHECK(!m->rec_frame(f));
	nsent = 0;
	m->rec_end();
	CHECK(nsent == 0);

	// Not while the DMR side runs; a start takes the chip back from the encoder
	start();
	nsent = 0;
	CHECK(!m->rec_begin() && nsent == 0);
	m->stop();
	CHECK(m->rec_begin());
	nsent = 0;
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(nsent > 2 && pkt_is(0, SCT_TYPE_CONTROL, io_off, sizeof(io_off)) && pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)));
	CHECK(!m->rec_frame(f));
	m->stop();

	// A board's codec write that takes the loop-back off the RF chip's modulation: first, and undone after the end
	static const sct_codec_write_t lol_mute = { 1, 0x12, 0x40 }, lol_level = { 1, 0x12, 0x05 };
	sct_dmr_port_t pr = port;

	pr.codec_rec = &lol_mute;
	pr.codec_rec_end = &lol_level;
	pr.codec_rec_count = 1;
	sct_dmr_init(&pr);
	nsent = 0;
	CHECK(m->rec_begin());
	CHECK(nsent == 5 && is_codec(0, &lol_mute) && pkt_is(1, SCT_TYPE_CONTROL, block, sizeof(block)) &&
	      pkt_is(4, SCT_TYPE_CONTROL, io_out, sizeof(io_out)));
	nsent = 0;
	m->rec_end();
	CHECK(nsent == 3 && pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)) && is_codec(2, &lol_level));
	sct_dmr_init(&port);
}

// The host PCM stream (pcm_start): the work mode and the switch on, each microphone report to the callback, its
// block sent back on a speaker request, the switch off at the end
static int pcm_calls;
static int16_t pcm_last_mic0;

static void pcm_cb(const int16_t *mic, int16_t *spk, void *ctx)
{
	(void)ctx;
	CHECK(mic == spk);
	pcm_calls++;
	pcm_last_mic0 = mic[0];
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		spk[i] = (int16_t)(mic[i] * 2);
}

static void chip_mic(int16_t first, uint32_t now)
{
	uint8_t p[SCT_RX_MAX] = { 0x84, 0xA9, 0x61, 0x01, 0x43, SCT_TYPE_READ, 0x00, 0x00, 0xA0 };

	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		uint16_t v = (uint16_t)(first + i);

		p[9 + 2 * i] = (uint8_t)v;
		p[10 + 2 * i] = (uint8_t)(v >> 8);
	}
	fake_now = now;
	sct_dmr_packet(p, 9 + 320 + 1, now);
}

// The chip's speaker request
static void chip_spk_request(uint8_t state, uint32_t now)
{
	const uint8_t r[] = { 0x00, state };

	chip_packet(r, sizeof(r), SCT_TYPE_READ, now);
}

// Sent packet i is a speaker block whose samples are 2 * (first + i), MSB first
static bool spk_block_is(int i, int16_t first)
{
	static const uint8_t hdr[] = { 0x84, 0xA9, 0x61, 0x01, 0x43, 0x00, 0x00, 0x00, 0xA0 };

	if (i >= nsent || sent[i].len != 9 + 320 + 1 || memcmp(sent[i].pkt, hdr, sizeof(hdr)) != 0 ||
	    sent[i].pkt[329] != 0)
		return false;
	for (int k = 0; k < AUDIO_BLOCK_SAMPLES; k++) {
		uint16_t v = (uint16_t)(2 * (first + k));

		if (sent[i].pkt[9 + 2 * k] != (uint8_t)(v >> 8) || sent[i].pkt[10 + 2 * k] != (uint8_t)v)
			return false;
	}
	return true;
}

// The record path's speaker feed (spk_pull): the codec writes and the switch at the start, blocks on the requests,
// the switch off at the end. A late request after the end goes unanswered
static int16_t spk_next;
static uint16_t spk_pull_test(int16_t *s, uint16_t n, void *ctx)
{
	(void)ctx;
	for (uint16_t i = 0; i < n; i++)
		s[i] = (int16_t)(2 * (spk_next + i));	// as spk_block_is() wants, first = spk_next
	spk_next = (int16_t)(spk_next + n);
	return n;
}

static void test_rec_spk(void)
{
	static const sct_codec_write_t to_rf = { 0, 0x3F, 0xDA }, from_rf = { 0, 0x3F, 0xD6 };
	static const uint8_t on[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x00, 0x3F, 0x7D, 0xF4 };
	static const uint8_t off[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x00, 0x3F, 0x7D, 0xF4, 0x00, 0x00 };
	sct_dmr_port_t pr = port;
	uint8_t first;

	pr.pcm_ctl = 0x7DF4;
	pr.spk_pull = spk_pull_test;
	pr.spk_codec = &to_rf;
	pr.spk_codec_end = &from_rf;
	pr.spk_codec_count = 1;
	sct_dmr_init(&pr);
	nsent = 0;
	CHECK(m->rec_begin());
	CHECK(nsent == 6 && is_codec(4, &to_rf) && memcmp(sent[5].pkt, on, sizeof(on)) == 0 && sent[5].pkt[9] != 0 &&
	      sent[5].pkt[10] == 0x02);
	first = sent[5].pkt[9];
	nsent = 0;
	spk_next = 0;
	chip_spk_request(0x02, 100);
	CHECK(nsent == 1 && spk_block_is(0, 0));
	chip_spk_request(0x02, 120);
	CHECK(nsent == 1);
	chip_spk_request(0x01, 121);
	CHECK(nsent == 1);
	chip_spk_request(0x00, 140);
	CHECK(nsent == 2 && spk_block_is(1, AUDIO_BLOCK_SAMPLES));
	// A speaker request is the chip answering: it ends a run of misses
	{
		uint8_t v = 0;
		sct_health_t h;

		CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x2F, &v, 1, false));
		sct_dmr_field_cancel();
		sct_dmr_get_health(&h);
		CHECK(h.misses == 1);
		chip_spk_request(0x02, 160);
		sct_dmr_get_health(&h);
		CHECK(h.misses == 0);
	}
	nsent = 0;
	m->rec_end();
	CHECK(nsent >= 2 && memcmp(sent[0].pkt, off, sizeof(off)) == 0 && is_codec(1, &from_rf));
	nsent = 0;
	chip_spk_request(0x02, 160);
	CHECK(nsent == 0);
	CHECK(m->rec_begin() && sent[5].pkt[9] != first && sent[5].pkt[9] != 0);
	m->rec_end();
	sct_dmr_init(&port);
}

static int pcm_wakes, pcm_waits;
static bool pcm_stop_in_cb;

static void pcm_wake(void *ctx)
{
	(void)ctx;
	pcm_wakes++;
}

static void pcm_wait(void *ctx)
{
	(void)ctx;
	CHECK(sct_dmr_pcm_busy());
	pcm_waits++;
}

static void pcm_cb_task(const int16_t *mic, int16_t *spk, void *ctx)
{
	CHECK(sct_dmr_pcm_busy());
	pcm_cb(mic, spk, ctx);
	if (pcm_stop_in_cb)
		m->pcm_stop();	// as from the radio's task while the codec runs
}

// A microphone block and the board task's run it wakes
static void mic_run(int16_t first, uint32_t now)
{
	chip_mic(first, now);
	sct_dmr_pcm_run();
}

// A stalled PCM stream (a call being heard goes silent): set up again after PCM_STALL_MS, three stalls a fault, and
// the restarts while the stream is open wait no longer than SCT_HEALTH_SOON_MS
#define PCM_STALL_MS_TEST 200	// the driver's PCM_STALL_MS

static void test_pcm_stall(void)
{
	static const uint8_t on[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x00, 0x3F, 0x7D, 0xF4 };
	static const uint8_t wm_ack[] = { SCT_F_WORK_MODE, SCT_ACK_OK };
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	sct_dmr_stats_t st;
	sct_health_t sh;

	pr.pcm_ctl = 0x7DF4;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	pcm_stop_in_cb = false;
	sct_dmr_poll(0);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	mic_run(100, 10);
	nsent = 0;
	sct_dmr_poll(209);
	CHECK(nsent == 0);
	sct_dmr_poll(210);	// 200 ms since the last block: set up again
	sct_dmr_get_stats(&st);
	CHECK(st.pcm_stalls == 1 && nsent == 4 && memcmp(sent[3].pkt, on, sizeof(on)) == 0);
	mic_run(200, 220);	// the stream back: no fault
	sct_dmr_poll(400);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_NONE && sh.misses == 0);

	// The chip silent: three stalls, a fault, a restart at once
	sct_dmr_poll(420);
	sct_dmr_poll(620);
	CHECK(!sct_dmr_restart_due(620));
	sct_dmr_poll(820);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_STREAM && sct_dmr_restart_due(820));
	// Restarts that don't hold: the back-off reaches 5 s, the open stream's restarts come after SCT_HEALTH_SOON_MS
	uint32_t t = 4000;
	for (int k = 0; k < 2; k++) {
		nsent = 0;
		sct_dmr_restarted(true, t);	// not started (FM): the boot answers; the stream set up again
		CHECK(nsent == 4);
		sct_dmr_poll(t + 200);
		sct_dmr_poll(t + 400);
		sct_dmr_poll(t + 600);
		t += 1600;
	}
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_STREAM && sh.tries == 2);
	CHECK(!sct_dmr_restart_due(5600 + SCT_HEALTH_SOON_MS - 1) && sct_dmr_restart_due(5600 + SCT_HEALTH_SOON_MS));
	sct_dmr_poll(6200);
	// The stream closed with nothing answered since the stalls: the chip is silent, the fault stays
	m->pcm_stop();
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_SILENT && sct_dmr_restart_due(6200 + 30000));
	sct_dmr_restarted(true, 6200);	// not started (FM): the boot answers
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	// The chip acks each setup, only the stream stalls. Stalls after the fault send nothing, so they are no misses
	sct_dmr_poll(6250);
	sct_dmr_poll(6450);
	chip_packet(wm_ack, sizeof(wm_ack), SCT_TYPE_DMR, 6451);
	sct_dmr_poll(6650);
	chip_packet(wm_ack, sizeof(wm_ack), SCT_TYPE_DMR, 6651);
	sct_dmr_poll(6850);
	sct_dmr_poll(7050);
	sct_dmr_poll(7250);
	sct_dmr_poll(7450);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_STREAM && sh.tries == 3 && sh.misses == 1);
	m->pcm_stop();	// the stream closed (FM, say): its fault ends, no restart
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_NONE && !sct_dmr_restart_due(7450 + 60000));
	// Open again and silent within SCT_HEALTH_STABLE_MS: the back-off goes on from where it was
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	sct_dmr_poll(7500);
	sct_dmr_poll(7700);
	sct_dmr_poll(7900);
	sct_dmr_poll(8100);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_STREAM && sh.tries == 3 && !sct_dmr_restart_due(8100));
	m->pcm_stop();

	// A mode fault (the DMR start unanswered) under the stream's stalls: back when the stream's audio returns, and
	// back when the stream closes
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	sct_dmr_init(&pr);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_poll(0);
	sct_dmr_poll(SCT_DMR_START_WAIT_MS);
	m->stop();
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_MODE);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	for (uint32_t at = 2000; at <= 2000 + 3 * PCM_STALL_MS_TEST; at += PCM_STALL_MS_TEST)
		sct_dmr_poll(at);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_STREAM);
	mic_run(400, 2700);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_MODE);
	for (uint32_t at = 2900; at <= 2900 + 3 * PCM_STALL_MS_TEST; at += PCM_STALL_MS_TEST)
		sct_dmr_poll(at);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_STREAM);
	m->pcm_stop();
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_MODE);

	// A failed boot under a stalled stream, then a board answer ends the boot fault: the next stall raises the stream's
	// fault again, so a dead stream never goes without one
	sct_dmr_init(&pr);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	for (uint32_t at = 0; at <= 3 * PCM_STALL_MS_TEST; at += PCM_STALL_MS_TEST)
		sct_dmr_poll(at);
	sct_dmr_restarted(false, 700);
	sct_dmr_board_answer(true, 800);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_NONE);
	sct_dmr_poll(800);
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_STREAM);
	m->pcm_stop();
}

// A transmission on the stream's microphone with the board's speaker feed: the chip's microphone blocks go on, but it
// takes no speaker block. The switch goes out again as a new session, and the feed goes on with the next request
static void test_spk_stall(void)
{
	static const uint8_t on[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x00, 0x3F, 0x7D, 0xF4 };
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	sct_dmr_stats_t st;
	uint32_t t = 0;
	uint8_t half = 0;

	pr.pcm_ctl = 0x7DF4;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	pr.spk_pull = spk_pull_test;
	sct_dmr_init(&pr);
	nsent = 0;
	pcm_stop_in_cb = false;
	sct_dmr_poll(0);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	m->pcm_tx(true);
	uint8_t session = 0;	// the last switch's
	for (int i = 0; i < nsent; i++)
		if (memcmp(sent[i].pkt, on, sizeof(on)) == 0)
			session = sent[i].pkt[9];
	CHECK(session != 0);
	for (int i = 0; i < 20; i++, t += 20) {
		mic_run(100, t);
		chip_spk_request(half, t + 1);
		half ^= 0x02;
		sct_dmr_poll(t + 2);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.pcm_spk == 20 && st.spk_stalls == 0 && st.spk_held == 0);

	// No requests: one switch per SCT_DMR_SPK_STALL_MS, with a new session, and nothing else
	for (int k = 1; k <= 2; k++) {
		nsent = 0;
		for (int i = 0; i < SCT_DMR_SPK_STALL_MS / 20; i++, t += 20) {
			mic_run(100, t);
			sct_dmr_poll(t + 2);
		}
		sct_dmr_get_stats(&st);
		CHECK(st.spk_stalls == (uint32_t)k && st.pcm_stalls == 0);
		CHECK(nsent == 1 && memcmp(sent[0].pkt, on, sizeof(on)) == 0 && sent[0].pkt[9] == (uint8_t)(session + k) &&
		      sent[0].pkt[10] == 0x03);
	}
	// Still nothing after SCT_DMR_SPK_SWITCHES switches: the stream's whole setup (its work mode, then the switch)
	nsent = 0;
	for (int i = 0; i < SCT_DMR_SPK_STALL_MS / 20; i++, t += 20) {
		mic_run(100, t);
		sct_dmr_poll(t + 2);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.spk_stalls == 3 && st.spk_setups == 1 && st.pcm_stalls == 0);
	bool idle = false, sw = false;
	for (int i = 0; i < nsent; i++) {
		if (sent_field(i, SCT_F_WORK_MODE, NULL) != NULL)
			idle = true;
		if (memcmp(sent[i].pkt, on, sizeof(on)) == 0 && sent[i].pkt[10] == 0x03)
			sw = idle;
	}
	CHECK(idle && sw);
	// The run starts over: the next stall is a switch again
	nsent = 0;
	for (int i = 0; i < SCT_DMR_SPK_STALL_MS / 20; i++, t += 20) {
		mic_run(100, t);
		sct_dmr_poll(t + 2);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.spk_stalls == 4 && st.spk_setups == 1 && nsent == 1 && memcmp(sent[0].pkt, on, sizeof(on)) == 0);

	// Requests again, from either half: each one gets its block
	nsent = 0;
	spk_next = 0;
	chip_spk_request(half ^ 0x02, t);
	CHECK(nsent == 1 && spk_block_is(0, 0));

	// The chip asks but still holds a block: the same
	for (int i = 0; i < SCT_DMR_SPK_STALL_MS / 20; i++, t += 20) {
		mic_run(100, t + 20);
		chip_spk_request(half | 0x01, t + 20);
		sct_dmr_poll(t + 20);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.spk_stalls == 5 && st.spk_held == SCT_DMR_SPK_STALL_MS / 20);

	// Nothing from the chip at all: a stream fault, and then no more writes from either watch
	for (int i = 0; i < 40; i++, t += 20)
		sct_dmr_poll(t + 20);
	nsent = 0;
	for (int i = 0; i < 40; i++, t += 20)
		sct_dmr_poll(t + 20);
	CHECK(nsent == 0);
	mic_run(100, t + 20);
	sct_dmr_poll(t + 20);
	sct_dmr_get_stats(&st);
	uint32_t stalls = st.spk_stalls;

	// Receive: the callback's blocks, which the pcm_watch covers
	m->pcm_tx(false);
	for (int i = 0; i < 10; i++, t += 20) {
		mic_run(100, t + 20);
		sct_dmr_poll(t + 20);
	}
	sct_dmr_get_stats(&st);
	CHECK(st.spk_stalls == stalls);
	m->pcm_stop();

	// A stream closed on that fault doesn't stop the watch in a later transmission on the record path
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	m->pcm_tx(true);
	for (int i = 0; i < 40; i++, t += 20)
		sct_dmr_poll(t + 20);
	m->pcm_stop();
	CHECK(m->rec_begin());
	sct_dmr_get_stats(&st);
	stalls = st.spk_stalls;
	for (int i = 0; i < 2 * SCT_DMR_SPK_STALL_MS / 20; i++, t += 20)
		sct_dmr_poll(t + 20);
	sct_dmr_get_stats(&st);
	CHECK(st.spk_stalls > stalls);
	m->rec_end();
	sct_dmr_init(&port);
}

static void test_pcm(void)
{
	static const uint8_t setup[] = { SCT_F_CARRIER_READY, 0, SCT_F_WORK_MODE, 0, 0, 0, SCT_F_PROCESS_MODE, 0x02 };
	static const uint8_t duplex[] = { SCT_F_WORK_MODE, 0x03, 0x00, 0x00 };
	static const uint8_t io_off[] = { SCT_F_VOCODER_IO_SET, 0x00 };
	static const uint8_t on[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x00, 0x3F, 0x7D, 0xF4 };
	static const uint8_t off[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x00, 0x3F, 0x7D, 0xF4, 0x00, 0x00 };
	static const uint8_t idle[] = { SCT_F_WORK_MODE, 0, 0, 0 };
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	sct_dmr_stats_t st;
	uint8_t session;

	// No switch on the port: refused
	sct_dmr_init(&port);
	nsent = 0;
	CHECK(m->pcm_start != NULL && !m->pcm_start(buf, pcm_cb, NULL) && nsent == 0);

	pr.pcm_ctl = 0x7DF4;
	sct_dmr_init(&pr);
	nsent = 0;
	CHECK(!m->pcm_start(buf, pcm_cb, NULL) && nsent == 0);	// no task to run the callback: refused
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	nsent = pcm_calls = 0;
	pcm_stop_in_cb = false;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	CHECK(nsent == 4 && pkt_is(0, SCT_TYPE_DMR, setup, sizeof(setup)) &&
	      pkt_is(1, SCT_TYPE_DMR, duplex, sizeof(duplex)) && pkt_is(2, SCT_TYPE_CONTROL, io_off, sizeof(io_off)) &&
	      sent[3].len == sizeof(on) + 3 && memcmp(sent[3].pkt, on, sizeof(on)) == 0 && sent[3].pkt[9] != 0 &&
	      sent[3].pkt[10] == 0x03);
	session = sent[3].pkt[9];
	CHECK(!m->play_begin() && !m->rec_begin() && !m->pcm_start(buf, pcm_cb, NULL));

	// The chip's first request comes before any block: answered by the first one made
	nsent = 0;
	chip_spk_request(0x00, 100);
	CHECK(nsent == 0);
	mic_run(-300, 105);
	CHECK(pcm_calls == 1 && pcm_last_mic0 == -300 && nsent == 1 && spk_block_is(0, -300));
	mic_run(1000, 125);
	CHECK(pcm_calls == 2 && nsent == 1);
	chip_spk_request(0x02, 126);
	CHECK(nsent == 2 && spk_block_is(1, 1000));
	mic_run(2000, 145);
	mic_run(3000, 165);
	chip_spk_request(0x00, 166);
	chip_spk_request(0x00, 167);
	CHECK(nsent == 3 && spk_block_is(2, 3000));
	chip_spk_request(0x02, 168);
	mic_run(4000, 185);
	CHECK(nsent == 4 && spk_block_is(3, 4000));
	chip_spk_request(0x01, 186);
	mic_run(4500, 205);
	CHECK(nsent == 4);
	chip_spk_request(0x02, 206);
	chip_spk_request(0x02, 207);
	CHECK(nsent == 4);
	chip_spk_request(0x02, 208);
	CHECK(nsent == 5 && spk_block_is(4, 4500));
	sct_dmr_get_stats(&st);
	CHECK(st.pcm_mic == 6 && st.pcm_spk == 5 && st.pcm_spk_lost == 1 && st.pcm_spk_wait == 2 && st.rx_bad == 0);
	// A request between a microphone block and the end of its callback: answered by the callback's block
	mic_run(5000, 225);
	for (int k = 0; k < 3; k++) {
		const int16_t v = (int16_t)(6000 + 1000 * k);
		const uint8_t req = (k & 1) ? 0x02 : 0x00;
		uint32_t t = 245u + 20u * (uint32_t)k;
		chip_mic(v, t);
		chip_spk_request(req, t + 1);
		CHECK(nsent == 5 + k);	// nothing sent from the microphone's samples
		sct_dmr_pcm_run();
		CHECK(nsent == 6 + k && spk_block_is(5 + k, v));
	}
	sct_dmr_get_stats(&st);
	CHECK(st.pcm_spk == 8 && st.pcm_spk_lost == 2 && st.pcm_spk_wait == 5);

	// A chip restart: set up again
	nsent = 0;
	sct_dmr_restarted(true, 300);
	CHECK(nsent == 4 && memcmp(sent[3].pkt, on, sizeof(on)) == 0 && sent[3].pkt[9] != session &&
	      sent[3].pkt[9] != 0);

	// The end: the switch off and the work mode idle; a report after it goes nowhere
	nsent = 0;
	m->pcm_stop();
	CHECK(nsent == 2 && memcmp(sent[0].pkt, off, sizeof(off)) == 0 && pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)));
	mic_run(5000, 400);
	chip_spk_request(0x00, 401);
	CHECK(pcm_calls == 10 && nsent == 2);
	m->pcm_stop();
	CHECK(nsent == 2);

	// Not while the DMR side runs; a start takes the chip back
	sct_dmr_init(&pr);
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	CHECK(m->start(&cfg, on_event, NULL));
	nsent = 0;
	CHECK(!m->pcm_start(buf, pcm_cb, NULL) && nsent == 0);
	m->stop();
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(nsent > 2 && memcmp(sent[0].pkt, off, sizeof(off)) == 0 && pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)));
	m->stop();
	sct_dmr_init(&port);
}

// The chip's own microphone recorder (pcm_rec_io, no switch word): the looped-back work mode and the recorder's
// VOCODER_IO_SET start it, the microphone reports reach the callback as with the switch, and VOCODER_IO_SET 0 ends it
static void test_pcm_recorder(void)
{
	static const uint8_t setup[] = { SCT_F_CARRIER_READY, 0, SCT_F_WORK_MODE, 0, 0, 0, SCT_F_PROCESS_MODE, 0x02 };
	static const uint8_t looped[] = { SCT_F_WORK_MODE, 0x03, 0x03, 0x00 };
	static const uint8_t io_rec[] = { SCT_F_VOCODER_IO_SET, 0x01 };
	static const uint8_t io_off[] = { SCT_F_VOCODER_IO_SET, 0x00 };
	static const uint8_t idle[] = { SCT_F_WORK_MODE, 0, 0, 0 };
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	sct_dmr_stats_t st;

	pr.pcm_rec_io = 0x01;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	nsent = pcm_calls = 0;
	pcm_stop_in_cb = false;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	CHECK(nsent == 3 && pkt_is(0, SCT_TYPE_DMR, setup, sizeof(setup)) &&
	      pkt_is(1, SCT_TYPE_DMR, looped, sizeof(looped)) && pkt_is(2, SCT_TYPE_CONTROL, io_rec, sizeof(io_rec)));
	nsent = 0;
	mic_run(700, 105);
	mic_run(900, 125);
	CHECK(pcm_calls == 2 && pcm_last_mic0 == 900 && nsent == 0);	// no request: no speaker block goes
	sct_dmr_get_stats(&st);
	CHECK(st.pcm_mic == 2 && st.pcm_spk == 0 && st.rx_bad == 0);

	// A chip restart starts the recorder again
	sct_dmr_restarted(true, 300);
	CHECK(nsent == 3 && pkt_is(2, SCT_TYPE_CONTROL, io_rec, sizeof(io_rec)));
	nsent = 0;
	m->pcm_stop();
	CHECK(nsent == 2 && pkt_is(0, SCT_TYPE_CONTROL, io_off, sizeof(io_off)) &&
	      pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)));
	sct_dmr_init(&port);
}

// A ring session (sct_dmr_raw_rx) with the PCM stream, either one first: the stream's looped work mode goes over the
// ring's receive, then the carrier is ready again (the stream's set-up loses it, and the demodulator stops). The
// stream's stop goes back to the ring's receive; the ring's stop puts the stream's work mode back (the recorder stops
// in the ring's). A board's record mute (rec_fields) goes out at the stream's transmit and its undo after
static int pkt_find(uint8_t type, const uint8_t *f, int n);

static void test_pcm_ring(void)
{
	static const uint8_t rx_mode[] = { SCT_F_WORK_MODE, 1, 0, 0 };
	static const uint8_t looped[] = { SCT_F_WORK_MODE, 0x03, 0x03, 0x00 };
	static const uint8_t ready[] = { SCT_F_CARRIER_READY, 2 };
	static const uint8_t idle[] = { SCT_F_WORK_MODE, 0, 0, 0 };
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	int rx, lp;

	pr.pcm_rec_io = 0x01;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	pcm_stop_in_cb = false;
	CHECK(sct_dmr_raw_rx(true, 2));
	nsent = 0;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	rx = pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode));
	lp = pkt_find(SCT_TYPE_DMR, looped, sizeof(looped));
	CHECK(rx >= 0 && lp > rx && pkt_is(nsent - 1, SCT_TYPE_DMR, ready, sizeof(ready)));
	nsent = 0;
	m->pcm_stop();
	CHECK(pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode)) >= 0 && pkt_find(SCT_TYPE_DMR, idle, sizeof(idle)) < 0);

	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	nsent = 0;
	CHECK(sct_dmr_raw_rx(true, 2));
	rx = pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode));
	lp = pkt_find(SCT_TYPE_DMR, looped, sizeof(looped));
	CHECK(rx >= 0 && lp > rx && pkt_is(nsent - 1, SCT_TYPE_DMR, ready, sizeof(ready)));
	nsent = 0;
	CHECK(sct_dmr_raw_rx(false, 0) && nsent == 1 && pkt_is(0, SCT_TYPE_DMR, looped, sizeof(looped)));
	m->pcm_stop();

	// Playback started while the ring receives (a YSF VW call's header): the receive isn't touched, no work mode and no
	// carrier. The ring's stop at a key-up gives the stream its work mode
	static const uint8_t io_play[] = { SCT_F_VOCODER_IO_SET, 0x80 };

	pr.pcm_play_io = 0x80;
	sct_dmr_init(&pr);
	CHECK(sct_dmr_raw_rx(true, 2));
	// Started together (a mode's entry), or the receive not yet steady: the whole set-up
	sct_dmr_poll(1000);
	sct_dmr_poll(1400);
	nsent = 0;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	CHECK(pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode)) >= 0 && pkt_find(SCT_TYPE_DMR, looped, sizeof(looped)) >= 0);
	m->pcm_stop();
	// A chip that booted again with no stream open: the ring's receive again
	nsent = 0;
	sct_dmr_restarted(true, 1500);
	CHECK(pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode)) >= 0 && pkt_is(nsent - 1, SCT_TYPE_CONTROL, ready, sizeof(ready)));
	sct_dmr_poll(1500);
	sct_dmr_poll(2000);
	nsent = 0;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	CHECK(nsent == 2 && pkt_is(0, SCT_TYPE_CONTROL, io_play, sizeof(io_play)));
	nsent = 0;
	CHECK(sct_dmr_raw_rx(false, 0) && nsent == 1 && pkt_is(0, SCT_TYPE_DMR, looped, sizeof(looped)));
	m->pcm_stop();
	CHECK(pkt_find(SCT_TYPE_DMR, idle, sizeof(idle)) >= 0);

	static const uint8_t gain0[2] = { 0, 0 }, gain1[2] = { 0x23, 0x27 };
	static const sct_field_t mute[] = { { SCT_F_DIGI_SPK_GAIN, 2, gain0 } }, unmute[] = { { SCT_F_DIGI_SPK_GAIN, 2, gain1 } };
	static const uint8_t f_mute[] = { SCT_F_DIGI_SPK_GAIN, 0, 0 }, f_unmute[] = { SCT_F_DIGI_SPK_GAIN, 0x23, 0x27 };
	pr.rec_fields = mute;
	pr.rec_end_fields = unmute;
	pr.rec_field_count = 1;
	sct_dmr_init(&pr);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	nsent = 0;
	m->pcm_tx(true);
	CHECK(pkt_find(SCT_TYPE_CONTROL, f_mute, sizeof(f_mute)) >= 0 && pkt_find(SCT_TYPE_CONTROL, f_unmute, sizeof(f_unmute)) < 0);
	nsent = 0;
	m->pcm_tx(false);
	CHECK(pkt_find(SCT_TYPE_CONTROL, f_unmute, sizeof(f_unmute)) >= 0);
	m->pcm_stop();
	sct_dmr_init(&port);
}

// The encoder: the board's vocoder at its start, and in a ring session at the ring's start too; the ring's receive
// under the loop-back, ready again last; the ring holds its requests until the end, which puts the chip back in the
// ring's receive
static void test_rec_ring(void)
{
	static const uint8_t voc_dmr = 0x0C;
	static const sct_field_t voc_fields[] = { { SCT_F_VOCODER_SEL, 1, &voc_dmr } };
	static const uint8_t block_voc[] = { SCT_F_CHAN_D, 0xFF, 0x00, SCT_F_VOCODER_SEL, 0x0C };
	static const uint8_t voc[] = { SCT_F_VOCODER_SEL, 0x0C };
	static const uint8_t rx_mode[] = { SCT_F_WORK_MODE, 1, 0, 0 };
	static const uint8_t loop[] = { SCT_F_WORK_MODE, 0x03, 0x03, 0x00 };
	static const uint8_t ready[] = { SCT_F_CARRIER_READY, 2 };
	static const uint8_t idle[] = { SCT_F_WORK_MODE, 0, 0, 0 };
	sct_dmr_port_t pr = port;
	int rx, lp;

	pr.start_fields = voc_fields;
	pr.start_count = 1;
	sct_dmr_init(&pr);
	nsent = 0;
	CHECK(m->rec_begin() && pkt_is(0, SCT_TYPE_CONTROL, block_voc, sizeof(block_voc)));
	m->rec_end();
	nsent = 0;
	CHECK(sct_dmr_raw_rx(true, 2) && pkt_is(0, SCT_TYPE_CONTROL, voc, sizeof(voc)));
	nsent = 0;
	CHECK(!sct_dmr_recording() && m->rec_begin() && sct_dmr_recording());
	rx = pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode));
	lp = pkt_find(SCT_TYPE_DMR, loop, sizeof(loop));
	CHECK(pkt_is(0, SCT_TYPE_CONTROL, block_voc, sizeof(block_voc)) && rx > 0 && lp > rx &&
	      pkt_is(nsent - 1, SCT_TYPE_DMR, ready, sizeof(ready)));
	nsent = 0;
	m->rec_end();
	CHECK(!sct_dmr_recording() && pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode)) >= 0 &&
	      pkt_find(SCT_TYPE_DMR, idle, sizeof(idle)) < 0);
	// The ring started during the recording: the loop-back again over its receive
	CHECK(sct_dmr_raw_rx(false, 0));
	CHECK(m->rec_begin());
	nsent = 0;
	CHECK(sct_dmr_raw_rx(true, 2));
	lp = pkt_find(SCT_TYPE_DMR, loop, sizeof(loop));
	CHECK(lp > pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode)) && pkt_is(nsent - 1, SCT_TYPE_DMR, ready, sizeof(ready)));
	m->rec_end();
	// The ring stopped during the recording: its end leaves the chip idle
	CHECK(m->rec_begin());
	nsent = 0;
	CHECK(sct_dmr_raw_rx(false, 0) && nsent == 0);
	m->rec_end();
	CHECK(pkt_find(SCT_TYPE_DMR, idle, sizeof(idle)) >= 0);
	sct_dmr_init(&port);
}

// A play in a ring session leaves the ring's work mode: the decoder's route and run words go with each block, and
// the end stops the decoder with no work mode change. A ring started during a loop-back play takes the play over
static void test_play_ring(void)
{
	static const uint8_t begin[] = { SCT_F_VOCODER_IO_SET, 0x0C, SCT_F_CHAN_D, 0xFF, 0x00,
					 0x3F, 0x3D, 0x61, 0x00, 0x0C, 0x3F, 0xF0, 0x06, 0x00, 0x02 };
	static const uint8_t end[] = { SCT_F_VOCODER_IO_SET, 0x00, 0x3F, 0xF0, 0x06, 0x00, 0x00 };
	static const uint8_t words[] = { 0x3F, 0x3D, 0x61, 0x00, 0x0C, 0x3F, 0xF0, 0x06, 0x00, 0x02 };
	static const uint8_t takeover[] = { SCT_F_VOCODER_IO_SET, 0x0C, SCT_F_CHAN_D, 0xFF, 0x00, 0x3F, 0x3D, 0x61, 0x00, 0x0C, 0x3F, 0xF0, 0x06, 0x00, 0x02 };
	static const uint8_t rx_mode[] = { SCT_F_WORK_MODE, 1, 0, 0 };
	static const uint8_t idle[] = { SCT_F_WORK_MODE, 0, 0, 0 };
	static const uint8_t sil[9] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };
	static const uint8_t start[] = { 0x3F, 0x2A, 0x93, 0x00, 0x00, 0x3F, 0x2A, 0x96, 0x00, 0x00, 0x3F, 0x36, 0xCE, 0x00, 0x00 };
	uint8_t f[9], blk[2 + 36 + sizeof(words)], first[sizeof(start) + sizeof(blk)];

	sct_dmr_init(&port);
	CHECK(sct_dmr_raw_rx(true, 2));
	nsent = 0;
	CHECK(m->play_begin());
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, begin, sizeof(begin)));
	nsent = 0;
	blk[0] = SCT_F_CHAN_D;
	blk[1] = 36;
	for (uint8_t i = 0; i < 4; i++) {
		memset(f, 0x20 + i, sizeof(f));
		m->play_frame(f);
		memcpy(&blk[2 + 9 * i], f, 9);
	}
	memcpy(&blk[38], words, sizeof(words));
	memcpy(first, start, sizeof(start));
	memcpy(&first[sizeof(start)], blk, sizeof(blk));
	CHECK(nsent == 0);	// held: fewer than PLAY_START
	sct_dmr_poll(7000);
	m->play_end();		// the drain: the first block from the start, a silent one beside it
	for (uint8_t i = 0; i < 4; i++)
		memcpy(&blk[2 + 9 * i], sil, 9);
	CHECK(nsent == 2 && pkt_is(0, SCT_TYPE_CONTROL, first, sizeof(first)) && pkt_is(1, SCT_TYPE_CONTROL, blk, sizeof(blk)));
	nsent = 0;
	sct_dmr_poll(7119);
	CHECK(nsent == 0);
	sct_dmr_poll(7120);	// one more silent block while the last plays
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, blk, sizeof(blk)));
	nsent = 0;
	sct_dmr_poll(7199);
	CHECK(nsent == 0);
	sct_dmr_poll(7200);
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, end, sizeof(end)));

	// A play shorter than a block (a kerchunk): silence fills the first block
	CHECK(m->play_begin());
	nsent = 0;
	for (uint8_t i = 0; i < 4; i++) {
		memset(f, 0x40 + i, sizeof(f));
		if (i < 2)
			m->play_frame(f);
		memcpy(&blk[2 + 9 * i], i < 2 ? f : sil, 9);
	}
	memcpy(&first[sizeof(start)], blk, sizeof(blk));
	sct_dmr_poll(7300);
	m->play_end();
	CHECK(nsent == 2 && pkt_is(0, SCT_TYPE_CONTROL, first, sizeof(first)));
	for (uint32_t ms = 7300; ms < 7700; ms++)
		sct_dmr_poll(ms);
	CHECK(!sct_dmr_playing());

	// The chip restarts in a play: the decoder set up again, then the opening pair from a known start
	CHECK(m->play_begin());
	for (uint8_t i = 0; i < 12; i++) {
		memset(f, 0x40 + i, sizeof(f));
		m->play_frame(f);
	}
	sct_dmr_poll(7300);
	nsent = 0;
	sct_dmr_restarted(true, 7310);
	CHECK(nsent > 0 && pkt_is(nsent - 1, SCT_TYPE_CONTROL, begin, sizeof(begin)));
	nsent = 0;
	for (uint8_t i = 0; i < 12; i++)
		m->play_frame(f);
	sct_dmr_poll(7320);
	CHECK(nsent >= 2 && sent[0].len >= sizeof(start) + 6 && memcmp(&sent[0].pkt[6], start, sizeof(start)) == 0);
	sct_dmr_init(&port);
	CHECK(sct_dmr_raw_rx(true, 2));
	nsent = 0;

	// Bursts of five each 100 ms (YSF), the chip's report each 80 ms: after the opening pair, each block goes
	// PLAY_SYNC_MS after a report, never short, the frames in order
	uint8_t rep[2 + 36] = { SCT_F_CHAN_D, 36 };
	uint32_t t = 8000, last_rep = 0;
	uint8_t seq = 0, want = 4, nblk = 0;	// the opening block (start words, checked above) isn't parsed here
	bool in_order = true, on_report = true;
	sct_dmr_stats_t st;

	CHECK(m->play_begin());
	for (uint32_t ms = 0; ms < 2000; ms++) {
		nsent = 0;
		if (ms % 80 == 30) {
			chip_packet(rep, sizeof(rep), 0x30, t + ms);
			last_rep = ms;
		}
		sct_dmr_poll(t + ms);
		if (ms % 100 == 0)
			for (uint8_t i = 0; i < 5; i++) {
				memset(f, seq++, sizeof(f));
				m->play_frame(f);
			}
		for (uint8_t k = 0; k < nsent; k++) {
			uint8_t n;
			const uint8_t *d = sent_field(k, SCT_F_CHAN_D, &n);

			if (d == NULL || n != 36)
				continue;
			for (uint8_t i = 0; i < 4; i++)
				in_order = in_order && d[9 * i] == want++;
			on_report = on_report && (nblk < 1 || ms == last_rep + 5);
			nblk++;
		}
	}
	CHECK(in_order && on_report && nblk >= 21);
	m->play_end();
	for (uint32_t ms = 2000; ms < 2400; ms++)
		sct_dmr_poll(t + ms);
	sct_dmr_get_stats(&st);
	CHECK(!sct_dmr_playing() && st.play_lost == 0 && st.play_late == 0);
	// A later loop-back play's blocks carry no ring words
	CHECK(sct_dmr_raw_rx(false, 0));
	CHECK(m->play_begin());
	nsent = 0;
	for (uint8_t i = 0; i < 4; i++)
		m->play_frame(f);
	m->play_end();
	CHECK(nsent == 1 && sent[0].pkt[4] == 38 && sent[0].pkt[6] == SCT_F_CHAN_D);
	for (uint32_t ms = 11000; ms < 11400; ms++)	// the drain
		sct_dmr_poll(ms);
	CHECK(sct_dmr_raw_rx(true, 2));
	// The ring stopped first: the play's end leaves the chip idle
	CHECK(m->play_begin());
	CHECK(sct_dmr_raw_rx(false, 0));
	nsent = 0;
	m->play_end();
	CHECK(nsent == 2 && pkt_is(0, SCT_TYPE_CONTROL, end, sizeof(end)) && pkt_is(1, SCT_TYPE_DMR, idle, sizeof(idle)));
	// A loop-back play, then the ring
	CHECK(m->play_begin() && nsent > 2);
	nsent = 0;
	CHECK(sct_dmr_raw_rx(true, 2));
	CHECK(pkt_find(SCT_TYPE_CONTROL, rx_mode, sizeof(rx_mode)) >= 0 &&
	      pkt_is(nsent - 1, SCT_TYPE_CONTROL, takeover, sizeof(takeover)));
	nsent = 0;
	m->play_end();
	CHECK(nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, end, sizeof(end)));
	sct_dmr_raw_rx(false, 0);
	sct_dmr_init(&port);
}

// The chip's playback of the MCU's blocks (pcm_play_io) outside a transmission, the recorder (pcm_rec_io) in one: the
// two share the chip's buffer. Playback sends no microphone and asks for a block only after taking one, so a silent
// block starts it and each request runs the callback on a silent microphone
static void play_cb(const int16_t *mic, int16_t *spk, void *ctx)
{
	(void)ctx;
	pcm_calls++;
	pcm_last_mic0 = mic[0];
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		spk[i] = (int16_t)(2 * (500 + i));
}

static bool silent_block_is(int i)
{
	if (i >= nsent || sent[i].len != 9 + 320 + 1 || sent[i].pkt[6] != 0x00)
		return false;
	for (int k = 9; k < 9 + 320; k++)
		if (sent[i].pkt[k] != 0)
			return false;
	return true;
}

static int pkt_find(uint8_t type, const uint8_t *f, int n)
{
	for (int i = 0; i < nsent; i++)
		if (pkt_is(i, type, f, n))
			return i;
	return -1;
}

static void test_pcm_playback(void)
{
	static const uint8_t looped[] = { SCT_F_WORK_MODE, 0x03, 0x03, 0x00 };
	static const uint8_t io_rec[] = { SCT_F_VOCODER_IO_SET, 0x01 };
	static const uint8_t io_play[] = { SCT_F_VOCODER_IO_SET, 0x80 };
	static const uint8_t io_off[] = { SCT_F_VOCODER_IO_SET, 0x00 };
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	sct_dmr_stats_t st;
	int k0;

	pr.pcm_rec_io = 0x01;
	pr.pcm_play_io = 0x80;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	nsent = pcm_calls = pcm_wakes = 0;
	CHECK(m->pcm_start(buf, play_cb, NULL));
	CHECK(nsent == 4 && pkt_is(1, SCT_TYPE_DMR, looped, sizeof(looped)) &&
	      pkt_is(2, SCT_TYPE_CONTROL, io_play, sizeof(io_play)) && silent_block_is(3));

	// Each request wakes the callback on a silent microphone; its block answers the request
	nsent = 0;
	chip_spk_request(0x00, 110);
	CHECK(pcm_wakes == 1 && nsent == 0);
	sct_dmr_pcm_run();
	CHECK(pcm_calls == 1 && pcm_last_mic0 == 0 && nsent == 1 && spk_block_is(0, 500));
	chip_spk_request(0x00, 130);
	sct_dmr_pcm_run();
	CHECK(pcm_calls == 2 && nsent == 2 && spk_block_is(1, 500));

	// Playback that stops asking is set again and primed, once per PCM_STALL_MS: a call never stays silent
	nsent = 0;
	sct_dmr_poll(300);
	CHECK(pkt_find(SCT_TYPE_CONTROL, io_play, sizeof(io_play)) < 0);
	sct_dmr_poll(340);
	k0 = pkt_find(SCT_TYPE_CONTROL, io_play, sizeof(io_play));
	sct_dmr_get_stats(&st);
	CHECK(k0 >= 0 && silent_block_is(k0 + 1) && st.pcm_stalls == 1);
	nsent = 0;
	sct_dmr_poll(400);
	CHECK(pkt_find(SCT_TYPE_CONTROL, io_play, sizeof(io_play)) < 0);
	chip_spk_request(0x00, 450);
	sct_dmr_pcm_run();

	// A transmission: the recorder, whose microphone blocks drive the callback
	nsent = 0;
	m->pcm_tx(true);
	CHECK(pkt_find(SCT_TYPE_CONTROL, io_rec, sizeof(io_rec)) >= 0 &&
	      pkt_find(SCT_TYPE_CONTROL, io_play, sizeof(io_play)) < 0);
	nsent = 0;
	mic_run(700, 460);
	CHECK(pcm_calls == 4 && pcm_last_mic0 == 700 && nsent == 0);
	// A recorder that gives no blocks is set again, or the over goes out silent; playback stays off
	sct_dmr_get_stats(&st);
	uint32_t stalls0 = st.pcm_stalls;
	sct_dmr_poll(900);
	sct_dmr_get_stats(&st);
	CHECK(st.pcm_stalls == stalls0 + 1 && nsent == 1 && pkt_is(0, SCT_TYPE_CONTROL, io_rec, sizeof(io_rec)));
	nsent = 0;
	m->pcm_tx(true);
	CHECK(nsent == 0);
	// Its release: playback again, started by a silent block
	m->pcm_tx(false);
	int k = pkt_find(SCT_TYPE_CONTROL, io_play, sizeof(io_play));
	CHECK(k >= 0 && silent_block_is(k + 1));

	// A chip restart starts playback again
	nsent = 0;
	sct_dmr_restarted(true, 950);
	k = pkt_find(SCT_TYPE_CONTROL, io_play, sizeof(io_play));
	CHECK(k >= 0 && silent_block_is(k + 1));
	sct_dmr_get_stats(&st);
	CHECK(st.rx_bad == 0);
	nsent = 0;
	m->pcm_stop();
	CHECK(nsent == 2 && pkt_is(0, SCT_TYPE_CONTROL, io_off, sizeof(io_off)));
	int wakes = pcm_wakes;
	chip_spk_request(0x00, 1000);
	CHECK(pcm_wakes == wakes && nsent == 2);	// after the end a request goes nowhere
	sct_dmr_init(&port);
}

// A P25 transmission on the stream with the board's speaker feed (spk_pull): the codec writes and the feed's at
// key-up, the chip's DAC takes the board's samples, not the callback's blocks, while the callback still gets the
// microphone; release undoes them in reverse
static void test_pcm_spk(void)
{
	static const sct_codec_write_t lol_mute = { 1, 0x12, 0x40 }, lol_level = { 1, 0x12, 0x05 };
	static const sct_codec_write_t to_rf = { 0, 0x3F, 0xDA }, from_rf = { 0, 0x3F, 0xD6 };
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	int n0, calls;

	pr.pcm_ctl = 0x7DF4;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	pr.codec_rec = &lol_mute;
	pr.codec_rec_end = &lol_level;
	pr.codec_rec_count = 1;
	pr.spk_pull = spk_pull_test;
	pr.spk_codec = &to_rf;
	pr.spk_codec_end = &from_rf;
	pr.spk_codec_count = 1;
	sct_dmr_init(&pr);
	pcm_stop_in_cb = false;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));

	// Receive: the callback's blocks
	nsent = 0;
	chip_spk_request(0x00, 100);
	mic_run(-300, 105);
	CHECK(nsent == 1 && spk_block_is(0, -300));

	// Key-up: the record path's writes, then the feed's
	nsent = 0;
	m->pcm_tx(true);
	CHECK(nsent == 2 && is_codec(0, &lol_mute) && is_codec(1, &to_rf));

	// The microphone still reaches the callback, whose block isn't sent; the requests take the board's samples
	nsent = 0;
	calls = pcm_calls;
	mic_run(1000, 125);
	CHECK(pcm_calls == calls + 1 && pcm_last_mic0 == 1000 && nsent == 0);
	spk_next = 0;
	chip_spk_request(0x02, 126);
	chip_spk_request(0x00, 146);
	CHECK(nsent >= 1 && spk_block_is(0, 0));
	n0 = nsent;
	chip_spk_request(0x02, 166);
	chip_spk_request(0x00, 186);
	CHECK(nsent > n0 && spk_block_is(n0, (int16_t)(n0 * AUDIO_BLOCK_SAMPLES)));

	// Release: the feed's writes undone, then the record path's
	nsent = 0;
	m->pcm_tx(false);
	CHECK(nsent == 2 && is_codec(0, &from_rf) && is_codec(1, &lol_level));
	m->pcm_stop();
	sct_dmr_init(&port);
}

// A transmission on the stream's microphone (pcm_tx): the board's record-path codec writes take the codec's outputs
// off the RF chip's modulation from before key-up to after release. Without them the room's sound went out on the
// air with silence written to the speaker. Kept through a chip restart, undone by the end and by a DMR start
static void test_pcm_tx(void)
{
	static const sct_codec_write_t lol_mute = { 1, 0x12, 0x40 }, lol_level = { 1, 0x12, 0x05 };
	static const uint8_t off[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x00, 0x3F, 0x7D, 0xF4, 0x00, 0x00 };
	static const uint8_t setup[] = { SCT_F_CARRIER_READY, 0, SCT_F_WORK_MODE, 0, 0, 0, SCT_F_PROCESS_MODE, 0x02 };
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;

	pr.pcm_ctl = 0x7DF4;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	pr.codec_rec = &lol_mute;
	pr.codec_rec_end = &lol_level;
	pr.codec_rec_count = 1;
	sct_dmr_init(&pr);
	pcm_stop_in_cb = false;
	CHECK(m->pcm_tx != NULL);

	// Receive keeps the outputs: the speaker plays the stream's blocks
	nsent = 0;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	CHECK(nsent == 4 && codec_count(&lol_mute) == 0);

	// Key-up mutes them once; release gives them back
	nsent = 0;
	m->pcm_tx(true);
	CHECK(nsent == 1 && is_codec(0, &lol_mute));
	m->pcm_tx(true);
	CHECK(nsent == 1);
	mic_run(100, 500);
	CHECK(codec_count(&lol_level) == 0);
	// A chip restart during the transmission: muted again before the work mode
	nsent = 0;
	sct_dmr_restarted(true, 600);
	CHECK(nsent == 5 && is_codec(0, &lol_mute) && pkt_is(1, SCT_TYPE_DMR, setup, sizeof(setup)));
	nsent = 0;
	m->pcm_tx(false);
	CHECK(nsent == 1 && is_codec(0, &lol_level));
	m->pcm_tx(false);
	CHECK(nsent == 1);

	// The stream's end during a transmission gives them back, after the switch is off
	m->pcm_tx(true);
	nsent = 0;
	m->pcm_stop();
	CHECK(nsent == 3 && memcmp(sent[0].pkt, off, sizeof(off)) == 0 && is_codec(2, &lol_level));
	nsent = 0;
	m->pcm_tx(false);
	CHECK(nsent == 0);

	// Key-up before the stream runs: nothing to send yet, muted at its start
	m->pcm_tx(true);
	CHECK(nsent == 0);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	CHECK(nsent == 5 && is_codec(0, &lol_mute));

	// A DMR start takes the chip back: the outputs too, and the transmission is over
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL));
	CHECK(codec_count(&lol_level) == 1);
	m->stop();
	nsent = 0;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	CHECK(nsent == 4 && codec_count(&lol_mute) == 0);
	m->pcm_stop();
	sct_dmr_init(&port);
}

// With the board's task (pcm_wake): a microphone block wakes it and waits for its run, one more meanwhile is dropped,
// the run's block goes on the chip's request; a stop during the run waits for its end and sends no block after it
static void test_pcm_task(void)
{
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	sct_dmr_stats_t st;

	pr.pcm_ctl = 0x7DF4;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	pcm_calls = pcm_wakes = pcm_waits = 0;
	pcm_stop_in_cb = false;
	CHECK(m->pcm_start(buf, pcm_cb_task, NULL));
	nsent = 0;
	chip_spk_request(0x00, 100);
	chip_mic(-300, 105);
	CHECK(pcm_wakes == 1 && pcm_calls == 0 && nsent == 0 && !sct_dmr_pcm_busy());
	chip_mic(500, 125);
	CHECK(pcm_wakes == 1 && pcm_calls == 0);
	sct_dmr_pcm_run();
	CHECK(pcm_calls == 1 && pcm_last_mic0 == -300 && nsent == 1 && spk_block_is(0, -300) && !sct_dmr_pcm_busy());
	sct_dmr_pcm_run();
	CHECK(pcm_calls == 1 && nsent == 1);
	sct_dmr_get_stats(&st);
	CHECK(st.pcm_mic == 1 && st.pcm_mic_lost == 1 && st.pcm_spk == 1);

	// The next block after the run, and its request
	chip_mic(1000, 145);
	sct_dmr_pcm_run();
	chip_spk_request(0x02, 146);
	CHECK(pcm_wakes == 2 && pcm_calls == 2 && nsent == 2 && spk_block_is(1, 1000));

	// A stop during the run: the switch off at once, the wait, no block after; a start again once the run ended
	nsent = 0;
	chip_spk_request(0x00, 165);
	chip_mic(2000, 166);
	pcm_stop_in_cb = true;
	sct_dmr_pcm_run();
	pcm_stop_in_cb = false;
	CHECK(pcm_calls == 3 && pcm_waits == 1 && nsent == 2 && !sct_dmr_pcm_busy());
	CHECK(m->pcm_start(buf, pcm_cb_task, NULL));
	m->pcm_stop();
	CHECK(pcm_waits == 1);
	sct_dmr_init(&port);
}

// Speaker handshake guards with pcm_ctl: hold back any second write within PCM_SPK_MIN_MS (back-to-back queued
// requests or a delayed vocoder callback racing a newly polled request) and answer the held request at the first poll
// after the window, keep turning away a repeat of the half just answered, and clear pending callback speaker state
// when pcm_tx switches to/from spk_pull
static void test_pcm_spk_handshake(void)
{
	static int16_t buf[HAL_DMR_PCM_WORDS];
	sct_dmr_port_t pr = port;
	sct_dmr_stats_t st;

	pr.pcm_ctl = 0x7DF4;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	pr.spk_pull = spk_pull_test;
	sct_dmr_init(&pr);
	pcm_stop_in_cb = false;
	CHECK(m->pcm_start(buf, pcm_cb, NULL));

	// 1. Back-to-back queued requests during spk_feed() (same poll pass / within 5 ms): the second waits, no samples
	//    pulled, and a repeat of the half just answered is turned away. The first poll after 5 ms answers the
	//    waiting request; a repeat of that half after it is still turned away
	m->pcm_tx(true);
	nsent = 0;
	spk_next = 0;
	chip_spk_request(0x00, 100);
	CHECK(nsent == 1 && spk_block_is(0, 0));
	chip_spk_request(0x02, 100);
	chip_spk_request(0x00, 104);
	sct_dmr_poll(104);
	sct_dmr_get_stats(&st);
	CHECK(nsent == 1 && st.spk_held == 2 && spk_next == AUDIO_BLOCK_SAMPLES);
	sct_dmr_poll(105);
	CHECK(nsent == 2 && spk_block_is(1, AUDIO_BLOCK_SAMPLES));
	chip_spk_request(0x02, 106);
	sct_dmr_poll(111);
	sct_dmr_get_stats(&st);
	CHECK(nsent == 2 && st.spk_held == 3);
	m->pcm_stop();

	// 2. Late first read on a 20 ms stream, polled every 2 ms: 12 and 14 ms late answer all six requests at once;
	//    20 ms late holds the queued second request for one window, and all six still get their block
	static const uint32_t late_ms[3] = { 12, 14, 20 };
	for (int c = 0; c < 3; c++) {
		sct_dmr_init(&pr);
		CHECK(m->pcm_start(buf, pcm_cb, NULL));
		m->pcm_tx(true);
		nsent = 0;
		spk_next = 0;
		sct_dmr_poll(100);
		nsent = 0;	// the poll's own writes, if any, before the first request
		for (uint32_t t = 102, i = 0; t <= 220; t += 2) {
			sct_dmr_poll(t);
			for (; i < 6 && t == (i == 0 ? 100 + late_ms[c] : 100 + 20 * i); i++)
				chip_spk_request((i & 1u) ? 0x02 : 0x00, t);
		}
		sct_dmr_get_stats(&st);
		CHECK(nsent == 6 && st.spk_held == (late_ms[c] < 20 ? 0u : 1u));
		m->pcm_stop();
	}

	// 3. Back-to-back queued requests during rec_begin() (spk_request path), starting immediately after pcm_stop()
	//    to verify pcm_switch() clears spk_sent across sessions
	CHECK(m->rec_begin());
	nsent = 0;
	spk_next = 0;
	chip_spk_request(0x00, 202);	// 2 ms after previous session's send at 200: not held after pcm_switch()
	chip_spk_request(0x02, 203);	// 1 ms after 202 in same session: held
	sct_dmr_get_stats(&st);
	CHECK(nsent == 1 && st.spk_held == 2 && spk_block_is(0, 0));
	sct_dmr_poll(207);		// the held request, once the window has passed
	CHECK(nsent == 2 && spk_block_is(1, AUDIO_BLOCK_SAMPLES));
	m->rec_end();

	// 4. Delayed vocoder callback calling pcm_send() just before pcm_tx(true) and a queued opposite-half request:
	//    the queued request is held instead of overwriting the chip's speaker mailbox, and answered after the window
	sct_dmr_init(&pr);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	nsent = 0;
	spk_next = 0;
	chip_spk_request(0x00, 100);
	chip_mic(-300, 105);
	sct_dmr_poll(120);
	sct_dmr_pcm_run();
	CHECK(nsent == 1 && spk_block_is(0, -300));
	m->pcm_tx(true);
	nsent = 0;
	chip_spk_request(0x02, 121);	// already queued from the 120 ms tick; 1 ms after pcm_send()
	sct_dmr_get_stats(&st);
	CHECK(nsent == 0 && st.spk_held == 1 && spk_next == 0);
	sct_dmr_poll(125);
	CHECK(nsent == 1 && spk_block_is(0, 0));
	chip_spk_request(0x00, 140);
	sct_dmr_get_stats(&st);
	CHECK(nsent == 2 && st.spk_held == 1 && spk_block_is(1, AUDIO_BLOCK_SAMPLES));
	m->pcm_stop();

	// 5. RX pcm_report() with pcm_ready == true and a request within 5 ms: held, and the block goes out once the window
	//    has passed
	sct_dmr_init(&pr);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	nsent = 0;
	mic_run(1000, 200);
	chip_spk_request(0x00, 200);
	CHECK(nsent == 1 && spk_block_is(0, 1000));
	mic_run(2000, 203);
	chip_spk_request(0x02, 204);
	sct_dmr_get_stats(&st);
	CHECK(nsent == 1 && st.spk_held == 1);
	sct_dmr_poll(205);
	CHECK(nsent == 2 && spk_block_is(1, 2000));

	// 6. RX sct_dmr_pcm_run() answering pcm_want within 5 ms of the previous write: held, pcm_want kept, and the
	//    block goes out once the window has passed
	nsent = 0;
	mic_run(3000, 300);
	chip_spk_request(0x00, 300);	// step 5 left half 0 expected
	CHECK(nsent == 1 && spk_block_is(0, 3000));
	chip_spk_request(0x02, 302);	// sets pcm_want
	chip_mic(4000, 304);
	sct_dmr_pcm_run();		// 4 ms after send at 300: held, pcm_want kept, block stays in pcm_ready
	sct_dmr_get_stats(&st);
	CHECK(nsent == 1 && st.spk_held == 2);
	sct_dmr_poll(305);		// the window has passed: the block goes on the held request
	CHECK(nsent == 2 && spk_block_is(1, 4000));
	mic_run(4500, 315);		// no second write without a new speaker request
	CHECK(nsent == 2);
	chip_spk_request(0x00, 320);
	sct_dmr_get_stats(&st);
	CHECK(nsent == 3 && st.spk_held == 2 && spk_block_is(2, 4500));
	m->pcm_stop();

	// 7. pcm_tx(true) with spk_pull:
	//    (a) clears abandoned pcm_want and resets spk_half so the opposite half is accepted immediately in TX,
	//        and leaves no stale pcm_want on return to RX
	sct_dmr_init(&pr);
	CHECK(m->pcm_start(buf, pcm_cb, NULL));
	nsent = 0;
	spk_next = 0;
	chip_spk_request(0x00, 100);	// sets pcm_want, spk_half = 0
	m->pcm_tx(true);
	nsent = 0;
	chip_spk_request(0x02, 120);	// opposite half: accepted immediately without stale-half hold
	sct_dmr_get_stats(&st);
	CHECK(nsent == 1 && st.spk_held == 0 && spk_block_is(0, 0));
	m->pcm_tx(false);
	nsent = 0;
	mic_run(5000, 140);		// no stale pcm_want firing without an RX request
	CHECK(nsent == 0);
	//    (b) clears stale pcm_ready so the first TX mic block does not falsely increment pcm_spk_lost
	sct_dmr_get_stats(&st);
	uint32_t lost0 = st.pcm_spk_lost;
	m->pcm_tx(true);
	mic_run(6000, 160);
	sct_dmr_get_stats(&st);
	CHECK(st.pcm_spk_lost == lost0);
	m->pcm_tx(false);
	//    (c) when pcm_want is false, pcm_tx(true) preserves spk_half so a stale repeat of the answered half is held
	mic_run(7000, 200);
	nsent = 0;
	chip_spk_request(0x00, 200);	// answers half 0, spk_half becomes 1, pcm_want is false
	CHECK(nsent == 1);
	m->pcm_tx(true);
	nsent = 0;
	chip_spk_request(0x00, 220);	// stale repeat of half 0 -> held
	sct_dmr_get_stats(&st);
	CHECK(nsent == 0 && st.spk_held == 1);
	chip_spk_request(0x02, 240);	// expected half 1 -> accepted
	CHECK(nsent == 1);
	m->pcm_stop();

	// 8. Without pcm_ctl (pcm_play_io playback), the PCM_SPK_MIN_MS guard stays off: a request right after the
	//    priming block is answered immediately
	sct_dmr_port_t play_pr = port;
	play_pr.pcm_rec_io = 0x01;
	play_pr.pcm_play_io = 0x80;
	play_pr.pcm_wake = pcm_wake;
	play_pr.pcm_wait = pcm_wait;
	sct_dmr_init(&play_pr);
	sct_dmr_poll(100);
	nsent = 0;
	CHECK(m->pcm_start(buf, play_cb, NULL));	// primes at s.now == 100
	nsent = 0;
	chip_spk_request(0x00, 101);			// 1 ms after priming block
	sct_dmr_pcm_run();
	sct_dmr_get_stats(&st);
	CHECK(nsent == 1 && st.spk_held == 0 && spk_block_is(0, 500));
	m->pcm_stop();
	sct_dmr_init(&port);
}

static bool pcm_restart_due_in_cb;

static void pcm_cb_restart_check(const int16_t *mic, int16_t *spk, void *ctx)
{
	(void)mic;
	(void)spk;
	(void)ctx;
	CHECK(sct_dmr_pcm_busy());
	for (uint8_t i = 0; i < SCT_HEALTH_MISSES; i++)
		sct_dmr_board_answer(false, 200u);
	pcm_restart_due_in_cb = sct_dmr_restart_due(200u);
}

// A chip restart waits for encoder-loopback transmit (s.rec) and an in-flight PCM callback (s.pcm_busy) to end, and
// PCM reports stop waking the vocoder task while a persistent restart is due (outside pcm_tx)
static void test_restart_guards(void)
{
	static int16_t buf[HAL_DMR_PCM_WORDS];
	dmr_config_t cfg = { .own_id = 1234567, .cc = 2, .access = DMR_ACCESS_IMPOLITE };
	sct_dmr_port_t pr = port;
	sct_dmr_stats_t st;
	sct_health_t sh;

	// Encoder-loopback transmit holds off a chip restart until rec_end
	sct_dmr_init(&port);
	CHECK(m->rec_begin());
	for (uint8_t i = 0; i < SCT_HEALTH_MISSES; i++)
		sct_dmr_board_answer(false, 100u);
	CHECK(!sct_dmr_restart_due(100u));
	m->rec_end();
	CHECK(sct_dmr_restart_due(100u));

	// An unlocked PCM callback holds off a chip restart until sct_dmr_pcm_run finishes; a live microphone block on
	// SCT_FAULT_SILENT clears the fault and still wakes the vocoder normally
	pr.pcm_ctl = 0x7DF4;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	pcm_wakes = 0;
	pcm_restart_due_in_cb = true;
	CHECK(m->pcm_start(buf, pcm_cb_restart_check, NULL));
	chip_mic(100, 180u);
	CHECK(pcm_wakes == 1);
	sct_dmr_pcm_run();
	CHECK(!pcm_restart_due_in_cb);
	CHECK(sct_dmr_restart_due(200u));
	chip_mic(200, 220u);
	CHECK(pcm_wakes == 2);
	CHECK(!sct_dmr_restart_due(220u));
	sct_dmr_pcm_run();
	m->pcm_stop();

	// Persistent fault (SCT_FAULT_MODE) with full-duplex PCM: pcm_tx(true) holds off the restart and keeps waking
	// the vocoder; once pcm_tx(false) allows the restart, mic reports stop waking it without discarding s.pcm_ready
	sct_dmr_init(&pr);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_poll(0);
	sct_dmr_poll(SCT_DMR_START_WAIT_MS);
	m->stop();
	sct_dmr_get_health(&sh);
	CHECK(sh.fault == SCT_FAULT_MODE);
	pcm_wakes = pcm_calls = 0;
	CHECK(m->pcm_start(buf, pcm_cb_task, NULL));
	m->pcm_tx(true);
	CHECK(!sct_dmr_restart_due(2000u));
	chip_mic(300, 2000u);
	CHECK(pcm_wakes == 1);
	sct_dmr_pcm_run();	// leaves s.pcm_ready = true (no spk request yet)
	CHECK(pcm_calls == 1);
	m->pcm_tx(false);
	CHECK(sct_dmr_restart_due(2020u));
	chip_mic(400, 2020u);
	sct_dmr_get_stats(&st);
	CHECK(pcm_wakes == 1 && st.pcm_spk_lost == 0);
	m->pcm_stop();

	// Persistent fault (SCT_FAULT_MODE) in half-duplex playback: speaker requests stop waking the vocoder while
	// the restart is due
	pr = port;
	pr.pcm_play_io = 0x80;
	pr.pcm_rec_io = 0x20;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	CHECK(m->start(&cfg, on_event, NULL));
	sct_dmr_poll(0);
	sct_dmr_poll(SCT_DMR_START_WAIT_MS);
	m->stop();
	pcm_wakes = 0;
	CHECK(m->pcm_start(buf, pcm_cb_task, NULL));
	CHECK(sct_dmr_restart_due(2000u));
	chip_spk_request(0x00, 2020u);
	CHECK(pcm_wakes == 0);
	m->pcm_stop();

	// A queued vocoder wake does not run the unlocked callback if port->ready() became false (chip reboot started)
	pr = port;
	pr.pcm_ctl = 0x7DF4;
	pr.pcm_wake = pcm_wake;
	pr.pcm_wait = pcm_wait;
	sct_dmr_init(&pr);
	pcm_wakes = pcm_calls = 0;
	CHECK(m->pcm_start(buf, pcm_cb_task, NULL));
	chip_mic(500, 100u);
	CHECK(pcm_wakes == 1);
	booted = false;
	sct_dmr_pcm_run();
	CHECK(pcm_calls == 0 && !sct_dmr_pcm_busy());
	booted = true;
	m->pcm_stop();
	sct_dmr_init(&port);
}

// A reader stall while the vocoder plays is no fault (its loop-back mode holds the fill pointers); one after is
static void test_link_play_stall(void)
{
	static const sct_host_t h = { .write = lk_write, .read = lk_read, .read_bulk = lk_bulk, .now_ms = lk_now_ms };
	static sct_rx_t lrx;
	static sct_ring_t rg;
	sct_link_t l = { .host = &h, .rx = &lrx, .now_us = lk_now_us, .ring = &rg };
	sct_health_t sh;
	uint8_t misses;

	memset(&rg, 0, sizeof(rg));
	lk_len = lk_pos = 0;
	sct_rx_reset(&lrx);
	sct_dmr_init(&port);
	sct_link_poll(&l);
	sct_dmr_get_health(&sh);
	misses = sh.misses;
	CHECK(m->play_begin());
	rg.stalls++;
	sct_link_poll(&l);
	sct_dmr_get_health(&sh);
	CHECK(sh.misses == misses);
	m->play_end();
	rg.stalls++;
	sct_link_poll(&l);
	sct_dmr_get_health(&sh);
	CHECK(sh.misses == misses + 1u);
}

static void test_field_raw(void)
{
	const uint8_t slot_ok[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, SCT_F_DMR_CALL_SLOT, 0x00 };
	const uint8_t three[3] = { 0xAB, 0xCD, 0xEF };
	uint8_t d[1], n;

	CHECK(sct_field_len(0x03) == SCT_LEN_UNKNOWN);
	start();
	sct_dmr_packet(slot_ok, sizeof(slot_ok), 5);
	nsent = 0;
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x03, three, 3, false));
	CHECK(nsent == 1 && sent[0].pkt[4] == 4 && sent[0].pkt[6] == 0x03 && memcmp(&sent[0].pkt[7], three, 3) == 0);
	sct_dmr_field_cancel();
	// CHAN_D has a length byte: written before the data
	nsent = 0;
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, SCT_F_CHAN_D, three, 3, false));
	CHECK(nsent == 1 && sent[0].pkt[6] == SCT_F_CHAN_D && sent[0].pkt[7] == 3 && memcmp(&sent[0].pkt[8], three, 3) == 0);
	sct_dmr_field_cancel();
	nsent = 0;
	CHECK(!sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x2F, three, 3, false) && nsent == 0);
	CHECK(sct_dmr_field_poll(d, sizeof(d), &n) == 0);
	// A raw request whose answer is a report: a data memory read (0x3F, address MSB first) is answered by
	// `20 3F <word>`, which the parser can't size by its ID: the rest of the packet is the answer, not a bad packet
	const uint8_t addr[2] = { 0x01, 0x68 };
	const uint8_t word[] = { 0x84, 0xA9, 0x61, 0x00, 0x03, SCT_TYPE_READ, 0x3F, 0x00, 0x03 };
	uint8_t w[4];
	nsent = 0;
	CHECK(sct_dmr_field_begin(SCT_TYPE_READ, 0x3F, addr, 2, false));
	CHECK(nsent == 1 && sent[0].pkt[5] == SCT_TYPE_READ && sent[0].pkt[6] == 0x3F && sent[0].pkt[7] == 0x01 &&
	      sent[0].pkt[8] == 0x68);
	sct_dmr_stats_t st0, st1;
	sct_dmr_get_stats(&st0);
	sct_dmr_packet(word, sizeof(word), 10);
	CHECK(sct_dmr_field_poll(w, sizeof(w), &n) == 1 && n == 2 && w[0] == 0x00 && w[1] == 0x03);
	sct_dmr_get_stats(&st1);
	CHECK(st1.rx_bad == st0.rx_bad);
	// With no raw write waiting, the same report is a bad packet
	sct_dmr_packet(word, sizeof(word), 12);
	sct_dmr_get_stats(&st1);
	CHECK(st1.rx_bad == st0.rx_bad + 1);
	// A plain ACK still ends a raw write with no bytes
	const uint8_t ack3f[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x3F, 0x00 };
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, 0x3F, three, 3, false));
	sct_dmr_packet(ack3f, sizeof(ack3f), 15);
	CHECK(sct_dmr_field_poll(w, sizeof(w), &n) == 1 && n == 0);
	sct_dmr_modem.stop();
	// With the engine stopped (FM, or a voice mode the chip doesn't demodulate) the bench still reaches the chip
	nsent = 0;
	CHECK(sct_dmr_field_begin(SCT_TYPE_CONTROL, SCT_F_CHAN_D, three, 3, false) && nsent == 1);
	sct_dmr_field_cancel();
}

// The identity queries: codec= from Q_SW_VER, one query at a time and only with the field slot taken, the rest asked
// only once read, an unanswered query asked again later
static int slot_held, slot_free = 1;
static bool slot_take(void)
{
	if (!slot_free || slot_held)
		return false;
	slot_held = 1;
	return true;
}
static void slot_give(void)
{
	CHECK(slot_held);
	slot_held = 0;
}

static void test_ident(void)
{
	static const sct_ident_slot_t slot = { .take = slot_take, .give = slot_give };
	const uint8_t slot_ok[] = { 0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, SCT_F_DMR_CALL_SLOT, 0x00 };
	static const uint8_t ver[] = { 0x84, 0xA9, 0x61, 0x00, 0x0E, 0x23, SCT_F_Q_SW_VER, 0x0C,
				       'V', '2', '.', '0', '1', '.', '0', '1', 'P', 'F', ' ', 0 };
	static const uint8_t hw[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x23, SCT_F_Q_HW_VER, 0x03, 'H', 'W', '1' };
	const uint8_t *d = NULL;

	sct_ident_init("sct3288-");
	CHECK(strcmp(sct_ident_codec(), "sct3288-unknown") == 0);
	start();
	sct_dmr_packet(slot_ok, sizeof(slot_ok), 5);
	// The slot held by a CHIP_REG: nothing asked
	slot_free = 0;
	nsent = 0;
	sct_ident_step(&slot, 10);
	CHECK(nsent == 0 && !slot_held);
	slot_free = 1;
	sct_ident_step(&slot, 20);
	CHECK(nsent == 1 && slot_held && sent[0].pkt[5] == 0x23 && sent[0].pkt[6] == SCT_F_Q_SW_VER);
	// No answer within the wait: the slot given back, asked again a second later
	sct_ident_step(&slot, 20 + SCT_FIELD_WAIT_MS);
	CHECK(!slot_held && strcmp(sct_ident_codec(), "sct3288-unknown") == 0);
	sct_ident_step(&slot, 500);
	CHECK(nsent == 1);
	sct_ident_step(&slot, 20 + SCT_FIELD_WAIT_MS + 1000);
	CHECK(nsent == 2 && slot_held);
	sct_dmr_packet(ver, sizeof(ver), 1300);
	sct_ident_step(&slot, 1300);
	CHECK(!slot_held && strcmp(sct_ident_codec(), "sct3288-V2.01.01PF") == 0);
	CHECK(!sct3258_tx_aux_ok());
	// The rest only once read
	sct_ident_step(&slot, 60000);
	CHECK(nsent == 2);
	CHECK(sct_ident_get(SCT_IDENT_HW, &d) == -1);
	sct_ident_step(&slot, 60010);
	CHECK(nsent == 3 && sent[2].pkt[6] == SCT_F_Q_PRO_STR);
	sct_ident_step(&slot, 60010 + SCT_FIELD_WAIT_MS);	// unanswered three times: left for the next pass
	sct_ident_step(&slot, 61210);
	sct_ident_step(&slot, 61210 + SCT_FIELD_WAIT_MS);
	sct_ident_step(&slot, 62410);
	sct_ident_step(&slot, 62410 + SCT_FIELD_WAIT_MS);
	CHECK(nsent == 5 && !slot_held);
	sct_ident_step(&slot, 62700);
	CHECK(nsent == 6 && sent[5].pkt[6] == SCT_F_Q_HW_VER);
	sct_dmr_packet(hw, sizeof(hw), 62710);
	sct_ident_step(&slot, 62710);
	CHECK(sct_ident_get(SCT_IDENT_HW, &d) == 3 && memcmp(d, "HW1", 3) == 0);
	CHECK(sct_ident_get(SCT_IDENT_SW, &d) > 0 && strcmp((const char *)d, "V2.01.01PF") == 0);
	// A data memory word the board names: a raw MEMORY_RW read after the serial, its answer's last two bytes kept
	static const uint8_t cid[] = { 0x84, 0xA9, 0x61, 0x00, 0x0A, 0x23, SCT_F_Q_CID_SN, 0x08, 1, 2, 3, 4, 5, 6, 7, 8 };
	static const uint8_t word[] = { 0x84, 0xA9, 0x61, 0x00, 0x05, 0x20, 0x3F, 0x12, 0x34, 0xA5, 0x01 };
	CHECK(sct_ident_get(SCT_IDENT_WORD, &d) == 0);	// none named: an empty answer
	CHECK(sct_ident_supported() == -1 && !sct_ident_version_unsupported());
	sct_ident_word(0x1234, 0xA501);
	CHECK(sct_ident_get(SCT_IDENT_WORD, &d) == -1);
	sct_ident_step(&slot, 62760);
	CHECK(nsent == 7 && sent[6].pkt[6] == SCT_F_Q_CID_SN);
	sct_dmr_packet(cid, sizeof(cid), 62770);
	sct_ident_step(&slot, 62770);
	sct_ident_step(&slot, 62820);
	CHECK(nsent == 7);	// all answered: the word waits for the next pass
	sct_ident_step(&slot, 62770 + 30000);
	CHECK(nsent == 8 && sent[7].pkt[5] == 0x20 && sent[7].pkt[6] == 0x3F && sent[7].pkt[7] == 0x12 &&
	      sent[7].pkt[8] == 0x34);
	sct_dmr_packet(word, sizeof(word), 92780);
	sct_ident_step(&slot, 92780);
	CHECK(!slot_held && sct_ident_get(SCT_IDENT_WORD, &d) == 2 && d[0] == 0xA5 && d[1] == 0x01);
	CHECK(sct_ident_supported() == 1 && !sct_ident_version_unsupported());
	sct_ident_word(0x1234, 0xA502);		// another version wanted: the same answer is now unsupported
	CHECK(sct_ident_get(SCT_IDENT_WORD, &d) == -1 && sct_ident_supported() == -1);
	// Asked again on a later pass (other queries may go first): answered with the same word
	int asked = nsent;
	for (uint32_t t = 92790; t < 92790 + 200000 && sct_ident_supported() < 0; t += 1000) {
		sct_ident_step(&slot, t);
		if (nsent != asked && sent[nsent - 1].pkt[6] == 0x3F) {
			sct_dmr_packet(word, sizeof(word), t + 10);
			sct_ident_step(&slot, t + 10);
		}
		asked = nsent;
	}
	CHECK(sct_ident_supported() == 0 && sct_ident_version_unsupported());
	sct_dmr_modem.stop();
}

int main(void)
{
	test_build();
	test_parse();
	test_lost_word();
	test_pcm_switch();
	test_boot();
	test_boot_rom_self();
	test_spi_gap();
	test_spi_link();
	test_spi_framed();
	test_tap_redirect();
	test_tap_restart();
	test_tap_stall();
	test_ring();
	test_sct_air();
	test_link();
	test_link_tap();
	test_link_both();
	test_link_realign();
	test_voice();
	test_dmr_start();
	test_call_option_at_boot();
	test_direct_slot();
	test_enter_leave();
	test_dmr_voice_tx();
	test_dmr_data_tx();
	test_dmr_burst_f();
	test_dmr_pi_header_tx();
	test_dmr_tx_answer_on_air();
	test_dmr_rx();
	test_dmr_rx_mbc_cont();
	test_dmr_rx_udt_crc();
	test_dmr_carrier_false_lock();
	test_dmr_rx_mbc_two_cont();
	test_dmr_rx_bad_crc();
	test_dmr_rx_bad_crc_slotted();
	test_dmr_rx_slot_count();
	test_dmr_rx_outbound();
	test_dmr_rx_voice_ticks();
	test_dmr_rx_voice_cut_by_control();
	test_dmr_rx_slot_sync();
	test_dmr_rx_other_term();
	test_dmr_rx_call_ended();
	test_dmr_slot_lock();
	test_dmr_rx_bs_direct();
	test_dmr_rx_cach_at();
	test_dmr_rx_voice_count();
	test_dmr_rx_end_carrier();
	test_dmr_rx_fec_lc();
	test_dmr_options();
	test_dmr_carrier();
	test_dmr_carrier_rearm();
	test_dmr_carrier_ends_call();
	test_dmr_health();
	test_dmr_probe_resync();
	test_dmr_rx_other_cc();
	test_health_tracker();
	test_board_answer();
	test_dmr_restart();
	test_dmr_carrier_settle();
	test_dmr_carrier_late();
	test_dmr_carrier_rehunt();
	test_dmr_carrier_gap();
	test_dmr_rx_acquiring();
	test_dmr_rx_acquiring_after_tx();
	test_dmr_hunt_stall();
	test_dmr_carrier_deaf();
	test_dmr_voice_frames();
	test_dmr_voice_frames_pi();
	test_dmr_voice_frames_two_calls();
	test_dmr_voice_frames_no_slot();
	test_dmr_voice_codec();
	test_dmr_tx_early_end();
	test_dmr_tx_first();
	test_dmr_tx_aux();
	test_dmr_tx_fields();
	test_dmr_codec_start();
	test_chip_answers();
	test_field_access();
	test_field_raw();
	test_ident();
	test_play();
	test_link_play_stall();
	test_rec();
	test_pcm();
	test_pcm_recorder();
	test_pcm_ring();
	test_play_ring();
	test_rec_ring();
	test_pcm_playback();
	test_pcm_stall();
	test_spk_stall();
	test_rec_spk();
	test_pcm_spk();
	test_pcm_tx();
	test_pcm_task();
	test_pcm_spk_handshake();
	test_restart_guards();
#if CONFIG_DEBUGLINK
	test_report_log();
#endif
	CHECK(lock_depth == 0 && lock_max == 1);
	// Not booted (a restart's boot runs): the start stands and sends nothing; the boot's end starts DMR
	booted = false;
	dmr_config_t cfg = { .own_id = 1, .cc = 1 };
	sct_dmr_init(&port);
	nsent = 0;
	CHECK(m->start(&cfg, on_event, NULL) && nsent == 0);
	sct_dmr_restarted(false, 10);
	CHECK(nsent == 0);
	booted = true;
	sct_dmr_restarted(true, 1010);
	CHECK(nsent >= 3 && sent_field(nsent - 1, SCT_F_DMR_CALL_SLOT, NULL) != NULL);
	printf("sctTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
