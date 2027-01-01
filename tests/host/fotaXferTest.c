// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA transfer engine (core/fota/fota_xfer.c) end to end on simulated flashes, as any carrier drives it: chunks out
// of order, lost, repeated and damaged, STATUS for the missing ones, a resumed START, VERIFY to the plan, INSTALL, then
// the BL2 (fota_stage.c) puts the new app in place; the same with a delta built from the running app; the
// refusals (another radio's image, a delta for another app, an install on trial) and the confirm after start. Then
// the same through an external image (hal_fota_t.image): units programmed whole, in order, blocks scattered by a map,
// the running image copied for the rollback, the stage copying from the blocks the plan's map names.
#include <stdio.h>
#include <string.h>
#include "fota/fota_xfer.h"
#include "fota/fota_stage.h"
#include "fota/fota_record.h"
#include "fota/fota_delta.h"
#include "fota/fota_format.h"
#include "support/sha256.h"
#include "cps/cps_lz4.h"

static int failures, checks;

#define CHECK(cond, ...)                                                                                            \
	do {                                                                                                        \
		checks++;                                                                                           \
		if (!(cond)) {                                                                                      \
			failures++;                                                                                 \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                 \
			printf(__VA_ARGS__);                                                                        \
			printf("\n");                                                                               \
		}                                                                                                   \
	} while (0)

#define UNIT		8192u
#define QW		16u
#define APP_PAGES	24u
#define AREA_PAGES	48u
#define APP_ADDR	0x0800E000u
#define BOARD		"testboard"

typedef struct {
	uint8_t *mem, *used;
	uint32_t size;
} sim_t;

static uint8_t app_mem[APP_PAGES * UNIT], area_mem[AREA_PAGES * UNIT];
static uint8_t app_used[APP_PAGES * UNIT / QW], area_used[AREA_PAGES * UNIT / QW];
static sim_t app_sim = { app_mem, app_used, sizeof app_mem }, area_sim = { area_mem, area_used, sizeof area_mem };
static bool rule_broken;

static bool rd(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	sim_t *s = ctx;
	if (off > s->size || len > s->size - off) {
		rule_broken = true;
		return false;
	}
	memcpy(dst, s->mem + off, len);
	return true;
}

static bool er(void *ctx, uint32_t off)
{
	sim_t *s = ctx;
	if (off % UNIT != 0 || off >= s->size) {
		rule_broken = true;
		return false;
	}
	memset(s->mem + off, 0xFF, UNIT);
	memset(s->used + off / QW, 0, UNIT / QW);
	return true;
}

static int pg_fails;	// the next this many programs fail

static bool pg(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	sim_t *s = ctx;
	if (pg_fails > 0) {
		pg_fails--;
		return false;
	}
	if (off % QW != 0 || len % QW != 0 || off > s->size || len > s->size - off) {
		rule_broken = true;
		return false;
	}
	for (uint32_t q = off / QW; q < (off + len) / QW; q++) {
		if (s->used[q]) {
			rule_broken = true;
			return false;
		}
		s->used[q] = 1;
	}
	memcpy(s->mem + off, src, len);
	return true;
}

static const hal_fota_t hal = {
	.area = { &area_sim, sizeof area_mem, UNIT, QW, rd, er, pg },
	.app = { &app_sim, sizeof app_mem, UNIT, QW, rd, er, pg },
	.app_addr = APP_ADDR,
	.app_max = sizeof app_mem,
};

static int restarts;
static uint32_t last_token;
static uint8_t restart(uint32_t token)
{
	last_token = token;
	if (token != 0x1234u) {
		return 3;
	}
	restarts++;
	return 0;
}

static const fota_xfer_cfg_t cfg = { &hal, BOARD, restart, true, NULL, NULL, NULL, NULL, NULL };

// A carrier that gives the time: every look at the clock is 10 ms later
static uint32_t fake_ms;
static uint32_t now_ms(void) { return fake_ms += 10u; }
static const fota_xfer_cfg_t cfg_time = { &hal, BOARD, restart, true, NULL, NULL, now_ms, NULL, NULL };

// A carrier whose link is off at every start (the Bluetooth host link)
static int links_on;
static bool link_used(void) { return true; }
static void link_on(void) { links_on++; }
static const fota_xfer_cfg_t cfg_link = { &hal, BOARD, restart, true, link_used, link_on, NULL, NULL, NULL };
static bool batt_low;
static bool battery_low(void) { return batt_low; }
static const fota_xfer_cfg_t cfg_batt = { &hal, BOARD, restart, true, NULL, NULL, NULL, battery_low, NULL };

// A carrier that can take back an armed restart
static int cancels;
static void restart_cancel(void) { cancels++; }
static const fota_xfer_cfg_t cfg_cancel = { &hal, BOARD, restart, true, NULL, NULL, NULL, NULL, restart_cancel };

static uint8_t old_img[APP_PAGES * UNIT], new_img[APP_PAGES * UNIT];
static uint32_t old_len, new_len;
static uint8_t out[1024];

static void make_image(uint8_t *img, uint32_t len, uint32_t seed, uint16_t flags, const char *board)
{
	memset(img, 0xFF, APP_PAGES * UNIT);
	uint32_t v = seed;
	for (uint32_t k = 0; k < len; k++) {
		v = v * 1103515245u + 12345u;
		img[k] = (k / 512u) % 3u == 0 ? (uint8_t)k : (uint8_t)(v >> 16);
	}
	fota_app_hdr_t h = {
		.magic = FOTA_APP_MAGIC,
		.version = FOTA_APP_HDR_VERSION,
		.size = sizeof h,
		.app_start = APP_ADDR,
		.app_end = APP_ADDR + len,
		.build_seq = seed,
		.stage_abi = FOTA_STAGE_ABI,
		.flags = flags,
	};
	strncpy(h.board, board, sizeof h.board);
	memcpy(img + FOTA_APP_HDR_OFFSET, &h, sizeof h);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void sha(const uint8_t *p, uint32_t n, uint8_t h[32])
{
	sha256_t s;
	sha256_init(&s);
	sha256_update(&s, p, n);
	sha256_final(&s, h);
}

static size_t req(const uint8_t *r, size_t n)
{
	return fota_xfer_handle(r, n, out, sizeof out);
}

static uint8_t op(uint8_t o)
{
	req(&o, 1);
	return out[0];
}

static void fresh(uint16_t flags, const char *board)
{
	memset(app_mem, 0xFF, sizeof app_mem);
	memset(area_mem, 0xFF, sizeof area_mem);
	memset(app_used, 0, sizeof app_used);
	memset(area_used, 0, sizeof area_used);
	old_len = 9 * UNIT + 1000;
	new_len = 11 * UNIT + 77;
	make_image(old_img, old_len, 1, flags, BOARD);
	make_image(new_img, new_len, 2, flags, board);
	// The new image keeps most of the old one, as the next build does
	memcpy(new_img + 4 * UNIT, old_img + 4 * UNIT, 3 * UNIT);
	memcpy(app_mem, old_img, sizeof app_mem);
	memset(app_used, 1, sizeof app_used);
	fota_xfer_init(&cfg);
	restarts = 0;
	pg_fails = 0;
}

static uint8_t start(uint8_t kind, const uint8_t *obj, uint32_t n, uint32_t *have)
{
	uint8_t r[38] = { FOTA_OP_START, kind };
	put32(r + 2, n);
	sha(obj, n, r + 6);
	req(r, sizeof r);
	if (have != NULL) {
		*have = get32(out + 7);
	}
	return out[0];
}

static uint8_t send(const uint8_t *obj, uint32_t n, uint32_t i, bool damage)
{
	uint8_t r[FOTA_DATA_HDR + FOTA_CHUNK];
	const uint32_t k = (i + 1u) * FOTA_CHUNK <= n ? FOTA_CHUNK : n - i * FOTA_CHUNK;
	r[0] = FOTA_OP_DATA;
	put32(r + 1, i);
	memcpy(r + FOTA_DATA_HDR, obj + i * FOTA_CHUNK, k);
	put32(r + 5, fota_crc32(0, r + FOTA_DATA_HDR, k));
	if (damage) {
		r[FOTA_DATA_HDR + 3] ^= 1;
	}
	req(r, FOTA_DATA_HDR + k);
	return out[0];
}

// The chunks STATUS says are missing, from 0
static uint32_t missing(uint32_t *first)
{
	uint8_t r[5] = { FOTA_OP_STATUS };
	put32(r + 1, 0);
	const size_t n = req(r, sizeof r);
	const uint32_t chunks = get32(out + 6);
	uint32_t miss = 0;
	*first = chunks;
	for (uint32_t i = 0; i < chunks && 14u + i / 8u < n; i++) {
		if (!((out[14 + i / 8u] >> (i % 8u)) & 1u)) {
			if (miss++ == 0) {
				*first = i;
			}
		}
	}
	return miss;
}

static uint8_t verify(unsigned *calls)
{
	uint8_t st;
	*calls = 0;
	do {
		st = op(FOTA_OP_VERIFY);
		(*calls)++;
	} while (st == FOTA_X_BUSY && *calls < 10000);
	return st;
}

static uint8_t install(uint32_t token)
{
	uint8_t r[5] = { FOTA_OP_INSTALL };
	put32(r + 1, token);
	req(r, sizeof r);
	return out[0];
}

static uint8_t stage(void)
{
	static uint8_t buf[UNIT];
	const fota_stage_io_t io = { &hal.app, &hal.area, buf, NULL, BOARD, APP_ADDR, NULL, NULL, NULL };
	return fota_stage_run(&io);
}

// The chunks STATUS says are missing, sent
static void push_rest(const uint8_t *obj, uint32_t n)
{
	uint32_t first;
	while (missing(&first) > 0) {
		CHECK(send(obj, n, first, false) == FOTA_X_OK, "resend %u", (unsigned)first);
	}
}

// Every chunk but every seventh, the fifth twice, the ninth damaged; then what STATUS says is missing
static void push(uint8_t kind, const uint8_t *obj, uint32_t n)
{
	uint32_t have = 99, first;
	CHECK(start(kind, obj, n, &have) == FOTA_X_OK && have == 0, "start");
	const uint32_t chunks = (n + FOTA_CHUNK - 1u) / FOTA_CHUNK;
	for (uint32_t i = chunks; i-- > 0;) {
		if (i % 7u == 3u) {
			continue;
		}
		CHECK(send(obj, n, i, i == 9u) == (i == 9u ? FOTA_X_BAD_ARG : FOTA_X_OK), "chunk %u", (unsigned)i);
		if (i == 5u) {
			CHECK(send(obj, n, i, false) == FOTA_X_OK, "repeat");
		}
	}
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_REFUSED, "verify refused with chunks missing");
	const uint32_t miss = missing(&first);
	CHECK(miss == chunks / 7u + (chunks % 7u > 3u) + 1u, "missing %u", (unsigned)miss);
	// The link dropped: START again resumes
	CHECK(start(kind, obj, n, &have) == FOTA_X_OK && have == chunks - miss, "resume keeps %u", (unsigned)have);
	while (missing(&first) > 0) {
		CHECK(send(obj, n, first, false) == FOTA_X_OK, "resend %u", (unsigned)first);
	}
}

static void test_full(void)
{
	fresh(0, BOARD);
	CHECK(op(FOTA_OP_INFO) == FOTA_X_OK && out[1] == FOTA_WIRE && out[2] == FOTA_ST_NONE, "info");
	CHECK(get32(out + 35) == 1 && memcmp(out + 39, BOARD, sizeof BOARD) == 0, "info: running build and board");
	CHECK(get32(out + 56) == old_len, "info: running image length");
	push(FOTA_KIND_FULL, new_img, new_len);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK, "verified in %u calls", calls);
	CHECK(install(0x9999u) == FOTA_X_REFUSED && out[1] == 3, "wrong token refused");
	CHECK(install(0x1234u) == FOTA_X_OK && restarts == 1, "install");
	CHECK(install(0x1234u) == FOTA_X_OK && restarts == 2, "the restart didn't come: asked again");
	CHECK(memcmp(app_mem, old_img, sizeof app_mem) == 0, "app untouched until the restart");
	CHECK(stage() == FOTA_ST_CONFIRMED, "stage installs");
	CHECK(memcmp(app_mem, new_img, new_len) == 0, "new app in place");
	CHECK(!rule_broken, "flash rules kept");
}

static void test_trial_confirm(void)
{
	fresh(FOTA_APP_CONFIRMS, BOARD);
	push(FOTA_KIND_FULL, new_img, new_len);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK && install(0x1234u) == FOTA_X_OK, "installed");
	CHECK(stage() == FOTA_ST_TRIAL, "on trial");
	fota_xfer_init(&cfg);	// the new app starts
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, NULL) == FOTA_X_REFUSED, "no transfer while on trial");
	fota_xfer_service(FOTA_CONFIRM_MS - 1u);
	fota_xfer_status_t st;
	fota_xfer_status(&st);
	CHECK(st.rec_state == FOTA_ST_TRIAL, "not yet");
	fota_xfer_service(FOTA_CONFIRM_MS);
	fota_xfer_status(&st);
	CHECK(st.rec_state == FOTA_ST_CONFIRMED, "confirmed");
	CHECK(stage() == FOTA_ST_CONFIRMED, "stage leaves it");

	// INSTALL whose record fails to write takes back the restart it armed: no restart without the install
	fresh(0, BOARD);
	fota_xfer_init(&cfg_cancel);
	push(FOTA_KIND_FULL, new_img, new_len);
	CHECK(verify(&calls) == FOTA_X_OK, "verified");
	cancels = 0;
	pg_fails = 1000;
	CHECK(install(0x1234u) == FOTA_X_FLASH && cancels == 1, "record failed, restart taken back (%d)", cancels);
	pg_fails = 0;
	CHECK(install(0x1234u) == FOTA_X_OK && cancels == 1 && stage() == FOTA_ST_CONFIRMED, "INSTALL again installs");
	fota_xfer_init(&cfg);

	// A confirm whose write fails is tried again
	fresh(FOTA_APP_CONFIRMS, BOARD);
	push(FOTA_KIND_FULL, new_img, new_len);
	CHECK(verify(&calls) == FOTA_X_OK && install(0x1234u) == FOTA_X_OK && stage() == FOTA_ST_TRIAL, "on trial again");
	fota_xfer_init(&cfg);
	pg_fails = 1000;	// the log's own retry on its other page fails too
	fota_xfer_service(FOTA_CONFIRM_MS);
	pg_fails = 0;
	fota_xfer_status(&st);
	CHECK(st.rec_state == FOTA_ST_TRIAL, "first confirm write failed");
	fota_xfer_service(FOTA_CONFIRM_MS + 100u);
	fota_xfer_status(&st);
	CHECK(st.rec_state == FOTA_ST_CONFIRMED, "confirmed on the retry");
	CHECK(memcmp(app_mem, new_img, new_len) == 0, "new app stays");
}

// A low battery holds INSTALL back without a restart or a pending record; the verified image stays for after a charge
static void test_battery(void)
{
	fresh(0, BOARD);
	fota_xfer_init(&cfg_batt);
	push(FOTA_KIND_FULL, new_img, new_len);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK, "verified");
	batt_low = true;
	CHECK(install(0x1234u) == FOTA_X_BATTERY && restarts == 0, "battery low: refused, no restart");
	CHECK(stage() == FOTA_ST_NONE && memcmp(app_mem, old_img, sizeof app_mem) == 0, "nothing pending: the stage leaves the app");
	batt_low = false;
	CHECK(install(0x1234u) == FOTA_X_OK && restarts == 1, "charged: installs");
	batt_low = true;
	CHECK(install(0x1234u) == FOTA_X_OK && restarts == 2, "taken before the battery fell: the restart is asked again");
	batt_low = false;
	CHECK(stage() == FOTA_ST_CONFIRMED && memcmp(app_mem, new_img, new_len) == 0, "installed");
}

// An install over a link that is off at every start turns it on at the next start, once, on trial or rolled back
static void test_link_back(void)
{
	fresh(FOTA_APP_CONFIRMS, BOARD);
	fota_xfer_init(&cfg_link);
	push(FOTA_KIND_FULL, new_img, new_len);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK && install(0x1234u) == FOTA_X_OK, "installed over the link");
	CHECK(stage() == FOTA_ST_TRIAL, "on trial");
	links_on = 0;
	fota_xfer_init(&cfg_link);	// the new app starts
	fota_xfer_service(0);
	CHECK(links_on == 1, "link back on at the start after");
	fota_xfer_service(FOTA_CONFIRM_MS);
	fota_xfer_status_t st;
	fota_xfer_status(&st);
	CHECK(st.rec_state == FOTA_ST_CONFIRMED && links_on == 1, "confirmed, link turned on once");
	fota_xfer_init(&cfg_link);	// a later start
	fota_xfer_service(0);
	CHECK(links_on == 1, "not again");
	// Over a cable (no link to bring back): nothing turns on
	fresh(FOTA_APP_CONFIRMS, BOARD);
	push(FOTA_KIND_FULL, new_img, new_len);
	CHECK(verify(&calls) == FOTA_X_OK && install(0x1234u) == FOTA_X_OK && stage() == FOTA_ST_TRIAL, "installed by cable");
	links_on = 0;
	fota_xfer_init(&cfg_link);
	fota_xfer_service(0);
	CHECK(links_on == 0, "cable install leaves the link off");
}

// A delta in the patch format: the new image as old plus differences, then the new image's extra tail
static uint32_t varint(uint8_t *p, uint32_t v)
{
	uint32_t n = 0;
	for (; v >= 0x80u; v >>= 7) {
		p[n++] = (uint8_t)(v | 0x80u);
	}
	p[n++] = (uint8_t)v;
	return n;
}

// One record: the common prefix as an add (sparse differences), the rest as extra (docs/spec/fota.md 6)
static uint32_t make_delta_at(uint8_t *d, uint32_t cap, const uint8_t *old, uint32_t olen, const uint8_t *nw,
			      uint32_t nlen, uint32_t block, uint32_t base)
{
	static uint8_t raw[2u * APP_PAGES * UNIT + 64];
	const uint32_t add = olen < nlen ? olen : nlen;
	uint32_t r = varint(raw, add);
	r += varint(raw + r, nlen - add);
	r += varint(raw + r, 0);
	for (uint32_t i = 0; i < add;) {
		uint32_t z = i, j;
		while (z < add && nw[z] == old[z]) {
			z++;
		}
		for (j = z; j < add; j++) {
			if (j + 4u <= add && memcmp(nw + j, old + j, 4) == 0) {
				break;
			}
		}
		r += varint(raw + r, z - i);
		r += varint(raw + r, j - z);
		for (uint32_t k = z; k < j; k++) {
			raw[r++] = (uint8_t)(nw[k] - old[k]);
		}
		i = j;
	}
	memcpy(raw + r, nw + add, nlen - add);
	r += nlen - add;
	fota_delta_hdr_t h = { .magic = FOTA_DELTA_MAGIC, .version = FOTA_DELTA_VERSION, .hdr_size = sizeof h,
			      .old_len = olen, .new_len = nlen, .block = block, .raw_len = r, .base = base };
	sha(old, olen, h.old_sha);
	sha(nw, nlen, h.new_sha);
	h.crc = fota_crc32(0, &h, sizeof h - 4u);
	memcpy(d, &h, sizeof h);
	uint32_t n = sizeof h;
	for (uint32_t at = 0; at < r; at += block) {
		const uint32_t k = r - at < block ? r - at : block;
		const uint32_t c = cps_lz4_encode(raw + at, k, d + n + 2, 0, cap - n - 2);
		d[n] = (uint8_t)c;
		d[n + 1] = (uint8_t)(c >> 8);
		n += 2u + c;
	}
	return n;
}

static uint32_t make_delta(uint8_t *d, uint32_t cap, const uint8_t *old, uint32_t olen, const uint8_t *nw, uint32_t nlen,
			   uint32_t block)
{
	return make_delta_at(d, cap, old, olen, nw, nlen, block, olen > 0 ? APP_ADDR : 0);
}

static void test_delta(void)
{
	static uint8_t patch[APP_PAGES * UNIT * 2];
	fresh(0, BOARD);
	const uint32_t n = make_delta(patch, sizeof patch, old_img, old_len, new_img, new_len, FOTA_DELTA_BLOCK_MAX);
	push(FOTA_KIND_DELTA, patch, n);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK, "delta verified in %u calls, status %u phase %u", calls, out[0], out[1]);
	CHECK(install(0x1234u) == FOTA_X_OK, "install");
	CHECK(stage() == FOTA_ST_CONFIRMED, "stage installs the delta's image");
	CHECK(memcmp(app_mem, new_img, new_len) == 0, "new app from the delta");

	// A full image as a delta from nothing: no old reads, the old image's hash is the empty one
	fresh(0, BOARD);
	const uint32_t f = make_delta(patch, sizeof patch, old_img, 0, new_img, new_len, FOTA_DELTA_BLOCK_MAX);
	push(FOTA_KIND_DELTA, patch, f);
	CHECK(verify(&calls) == FOTA_X_OK, "full image as a delta verified, status %u phase %u", out[0], out[1]);
	CHECK(install(0x1234u) == FOTA_X_OK, "install");
	CHECK(stage() == FOTA_ST_CONFIRMED, "stage installs the image from nothing");
	CHECK(memcmp(app_mem, new_img, new_len) == 0, "new app from the empty delta");

	// A delta made for another app
	fresh(0, BOARD);
	static uint8_t other[APP_PAGES * UNIT];
	memcpy(other, old_img, sizeof other);
	other[100] ^= 1;
	const uint32_t m = make_delta(patch, sizeof patch, other, old_len, new_img, new_len, FOTA_DELTA_BLOCK_MAX);
	push(FOTA_KIND_DELTA, patch, m);
	CHECK(verify(&calls) == FOTA_X_DELTA, "delta for another app refused");
	CHECK(install(0x1234u) == FOTA_X_REFUSED && restarts == 0, "no install");

	// The running image itself, but the delta says it was linked elsewhere: refused before anything is applied
	fresh(0, BOARD);
	const uint32_t b = make_delta_at(patch, sizeof patch, old_img, old_len, new_img, new_len, FOTA_DELTA_BLOCK_MAX,
					 APP_ADDR - UNIT);
	push(FOTA_KIND_DELTA, patch, b);
	CHECK(verify(&calls) == FOTA_X_BASE && out[1] == FOTA_PH_HASH, "delta from another base refused, status %u phase %u",
	      out[0], out[1]);
	CHECK(install(0x1234u) == FOTA_X_REFUSED && restarts == 0, "no install");
}

// VERIFY with the carrier's clock: several steps a request, the same result
static void test_verify_budget(void)
{
	static uint8_t patch[APP_PAGES * UNIT * 2];
	unsigned one, timed;
	fresh(0, BOARD);
	uint32_t n = make_delta(patch, sizeof patch, old_img, old_len, new_img, new_len, FOTA_DELTA_BLOCK_MAX);
	push(FOTA_KIND_DELTA, patch, n);
	CHECK(verify(&one) == FOTA_X_OK, "one step a request");
	fresh(0, BOARD);
	fota_xfer_init(&cfg_time);
	n = make_delta(patch, sizeof patch, old_img, old_len, new_img, new_len, FOTA_DELTA_BLOCK_MAX);
	push(FOTA_KIND_DELTA, patch, n);
	CHECK(verify(&timed) == FOTA_X_OK && timed * 5u < one, "timed: %u requests, one step each: %u", timed, one);
	CHECK(install(0x1234u) == FOTA_X_OK && stage() == FOTA_ST_CONFIRMED && memcmp(app_mem, new_img, new_len) == 0,
	      "timed verify installs");
}

static void send_range(const uint8_t *obj, uint32_t n, uint32_t from, uint32_t to)
{
	for (uint32_t i = from; i < to; i++) {
		CHECK(send(obj, n, i, false) == FOTA_X_OK, "chunk %u", (unsigned)i);
	}
}

// A restart mid-transfer: START of the same object resumes from the progress log (whole pages); another object, a
// cancelled one or one that failed VERIFY starts over
static void test_restart(void)
{
	const uint32_t per = UNIT / FOTA_CHUNK, chunks = (new_len + FOTA_CHUNK - 1u) / FOTA_CHUNK;
	uint32_t have, first;
	unsigned calls;
	fresh(0, BOARD);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == 0, "start");
	send_range(new_img, new_len, 0, 5 * per + per / 2);
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == 5 * per, "resumed with %u", (unsigned)have);
	CHECK(missing(&first) == chunks - 5 * per && first == 5 * per, "STATUS after the restart");
	send_range(new_img, new_len, 5 * per, 7 * per + 3);
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == 7 * per, "second restart: %u", (unsigned)have);
	// A torn entry (page 1's) loses that page only
	area_mem[FOTA_PG_SCRATCH * UNIT + sizeof(fota_xlog_hdr_t) + sizeof(fota_xlog_page_t) + 5] ^= 0x40;
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == 6 * per, "torn entry: %u", (unsigned)have);
	while (missing(&first) > 0) {
		CHECK(send(new_img, new_len, first, false) == FOTA_X_OK, "resend %u", (unsigned)first);
	}
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == chunks, "all logged: %u", (unsigned)have);
	CHECK(verify(&calls) == FOTA_X_OK && install(0x1234u) == FOTA_X_OK, "resumed transfer verifies and installs");
	CHECK(stage() == FOTA_ST_CONFIRMED && memcmp(app_mem, new_img, new_len) == 0, "resumed image installed");
	CHECK(!rule_broken, "flash rules kept");

	// A delta resumes at the area's top
	static uint8_t patch[APP_PAGES * UNIT * 2];
	fresh(0, BOARD);
	const uint32_t n = make_delta(patch, sizeof patch, old_img, old_len, new_img, new_len, FOTA_DELTA_BLOCK_MAX);
	const uint32_t dchunks = (n + FOTA_CHUNK - 1u) / FOTA_CHUNK;
	CHECK(dchunks > per + 2u, "delta spans pages");
	CHECK(start(FOTA_KIND_DELTA, patch, n, &have) == FOTA_X_OK, "delta start");
	send_range(patch, n, 0, per + 2u);
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_DELTA, patch, n, &have) == FOTA_X_OK && have == per, "delta resumed with %u", (unsigned)have);
	while (missing(&first) > 0) {
		CHECK(send(patch, n, first, false) == FOTA_X_OK, "resend %u", (unsigned)first);
	}
	CHECK(verify(&calls) == FOTA_X_OK && install(0x1234u) == FOTA_X_OK && stage() == FOTA_ST_CONFIRMED &&
	      memcmp(app_mem, new_img, new_len) == 0, "resumed delta installs");

	// Another object after a restart starts over, and so does the first one after that
	fresh(0, BOARD);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK, "start");
	send_range(new_img, new_len, 0, 3 * per);
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_FULL, old_img, old_len, &have) == FOTA_X_OK && have == 0, "another image starts over");
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == 0, "the first one is gone");

	// Cancelled: gone after a restart
	fresh(0, BOARD);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK, "start");
	send_range(new_img, new_len, 0, 2 * per);
	CHECK(op(FOTA_OP_CANCEL) == FOTA_X_OK, "cancel");
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == 0, "cancelled transfer starts over");

	// Failed VERIFY: neither START again nor a restart keeps the bad chunks
	fresh(0, BOARD);
	push(FOTA_KIND_FULL, new_img, new_len);
	area_mem[FOTA_PG_IMAGE * UNIT + 3 * FOTA_CHUNK + 5] ^= 0x10;
	CHECK(verify(&calls) == FOTA_X_HASH, "hash mismatch");
	fota_xfer_init(&cfg);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == 0, "failed object not resumed");
	push_rest(new_img, new_len);
	CHECK(verify(&calls) == FOTA_X_OK, "sent again, verified");
	CHECK(!rule_broken, "flash rules kept");
}

static void test_refusals(void)
{
	unsigned calls;
	fresh(0, "otherboard");
	push(FOTA_KIND_FULL, new_img, new_len);
	CHECK(verify(&calls) == FOTA_X_IMAGE, "another radio's image refused");
	CHECK(install(0x1234u) == FOTA_X_REFUSED, "no install");

	// An image that needs a newer stage than this build's
	fresh(0, BOARD);
	const uint16_t abi = FOTA_STAGE_ABI + 1u;
	memcpy(new_img + FOTA_APP_HDR_OFFSET + offsetof(fota_app_hdr_t, stage_abi), &abi, sizeof abi);
	push(FOTA_KIND_FULL, new_img, new_len);
	CHECK(verify(&calls) == FOTA_X_IMAGE, "image for a newer stage refused");
	CHECK(install(0x1234u) == FOTA_X_REFUSED, "no install");

	// A chunk changed in flash after it was taken: the hash catches it, and a new START starts over
	fresh(0, BOARD);
	push(FOTA_KIND_FULL, new_img, new_len);
	area_mem[FOTA_PG_IMAGE * UNIT + 3 * FOTA_CHUNK + 5] ^= 0x10;
	CHECK(verify(&calls) == FOTA_X_HASH, "hash mismatch");
	uint32_t have;
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == 0, "start again starts over");

	fresh(0, BOARD);
	uint8_t r[38] = { FOTA_OP_START, FOTA_KIND_FULL };
	put32(r + 2, AREA_PAGES * UNIT);
	req(r, sizeof r);
	CHECK(out[0] == FOTA_X_ROOM, "too big");
	CHECK(send(new_img, new_len, 0, false) == FOTA_X_REFUSED, "data without a start");
	CHECK(op(FOTA_OP_CANCEL) == FOTA_X_OK, "cancel");
	CHECK(op(0x77) == FOTA_X_BAD_ARG, "unknown op");
	CHECK(!rule_broken, "flash rules kept");
}

// --- An external image: 4 KB units, each programmed whole and replacing what it held; 64 KB blocks, logical block b
// at physical (3b + 1) mod 8, a block never written reading 0xFF (as a NAND layer's)
#define XU		4096u
#define XSHIFT		16u
#define XBLOCKS		8u
static uint8_t x_phys[XBLOCKS << XSHIFT];
static bool x_written[XBLOCKS];
static unsigned x_programs;

static uint32_t x_where(uint32_t off)
{
	return ((off >> XSHIFT) * 3u + 1u) % XBLOCKS << XSHIFT | (off & ((1u << XSHIFT) - 1u));
}

static bool x_map(uint32_t b, uint16_t *phys)
{
	if (b >= XBLOCKS || !x_written[b]) {
		return false;
	}
	*phys = (uint16_t)((b * 3u + 1u) % XBLOCKS);
	return true;
}

static bool x_rd(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	(void)ctx;
	if (off > sizeof x_phys || len > sizeof x_phys - off) {
		rule_broken = true;
		return false;
	}
	for (uint32_t k = 0; k < len; k++) {
		((uint8_t *)dst)[k] = x_written[(off + k) >> XSHIFT] ? x_phys[x_where(off + k)] : 0xFFu;
	}
	return true;
}

static void x_fresh_block(uint32_t off)
{
	if (!x_written[off >> XSHIFT]) {
		memset(x_phys + x_where(off >> XSHIFT << XSHIFT), 0xFF, 1u << XSHIFT);
		x_written[off >> XSHIFT] = true;
	}
}

static bool x_er(void *ctx, uint32_t off)
{
	(void)ctx;
	if (off % XU != 0 || off >= sizeof x_phys) {
		rule_broken = true;
		return false;
	}
	if (x_written[off >> XSHIFT]) {
		memset(x_phys + x_where(off), 0xFF, XU);
	}
	return true;
}

static bool x_pg(void *ctx, uint32_t off, const void *src, uint32_t len)
{
	(void)ctx;
	if (off % XU != 0 || len != XU || off >= sizeof x_phys) {
		rule_broken = true;	// whole units only
		return false;
	}
	if (pg_fails > 0) {
		pg_fails--;
		return false;
	}
	x_fresh_block(off);
	memcpy(x_phys + x_where(off), src, XU);
	x_programs++;
	return true;
}

static bool x_phys_rd(void *ctx, uint32_t off, void *dst, uint32_t len)
{
	(void)ctx;
	if (off > sizeof x_phys || len > sizeof x_phys - off) {
		rule_broken = true;
		return false;
	}
	memcpy(dst, x_phys + off, len);
	return true;
}

static bool x_dead;	// the external image's chip doesn't answer
static bool x_ready(void)
{
	return !x_dead;
}
static const fota_image_t x_img = { { NULL, sizeof x_phys, XU, XU, x_rd, x_er, x_pg }, XSHIFT, x_map, x_ready };
static const fota_flash_t x_phys_f = { NULL, sizeof x_phys, XU, XU, x_phys_rd, NULL, NULL };
static const hal_fota_t hal_x = {
	.area = { &area_sim, FOTA_PG_META * UNIT, UNIT, QW, rd, er, pg },
	.app = { &app_sim, sizeof app_mem, UNIT, QW, rd, er, pg },
	.app_addr = APP_ADDR,
	.app_max = sizeof app_mem,
	.image = &x_img,
};
static const fota_xfer_cfg_t cfg_x = { &hal_x, BOARD, restart, true, NULL, NULL, NULL, NULL, NULL };

static void fresh_x(uint16_t flags)
{
	fresh(flags, BOARD);
	memset(x_phys, 0x5A, sizeof x_phys);	// leftovers
	memset(x_written, 0, sizeof x_written);
	x_programs = 0;
	fota_xfer_init(&cfg_x);
}

static const fota_flash_t *x_image(void)
{
	return &x_phys_f;
}

static uint8_t stage_x(void)
{
	static uint8_t buf[UNIT];
	const fota_stage_io_t io = { &hal_x.app, &hal_x.area, buf, NULL, BOARD, APP_ADDR, x_image, NULL, NULL };
	return fota_stage_run(&io);
}

static bool area_meta_only(void)
{
	for (uint32_t k = FOTA_PG_META * UNIT; k < sizeof area_mem; k++) {
		if (area_mem[k] != 0xFF) {
			return false;
		}
	}
	return true;
}

// In order, chunks 40 and 100 lost: the units after the one each falls in wait (busy) until it is whole. Then a
// restart: the two units programmed sit in a block not yet whole (a NAND layer's open copy), so none counts, and
// what STATUS says is missing goes again
static void push_x(uint8_t kind, const uint8_t *obj, uint32_t n)
{
	uint32_t have = 99;
	CHECK(start(kind, obj, n, &have) == FOTA_X_OK && have == 0, "ext: start");
	const uint32_t chunks = (n + FOTA_CHUNK - 1u) / FOTA_CHUNK;
	unsigned busy = 0, bad = 0;
	for (uint32_t i = 0; i < chunks; i++) {
		if (i == 40u || i == 100u) {
			continue;
		}
		const uint8_t st = send(obj, n, i, false);
		busy += st == FOTA_X_BUSY;
		bad += st != FOTA_X_OK && st != FOTA_X_BUSY;
		// Chunks of the unit with the lost one are taken; the next units wait
		CHECK(i < 48u ? st == FOTA_X_OK : st == FOTA_X_BUSY, "ext: chunk %u status %u", (unsigned)i, st);
	}
	CHECK(busy == chunks - 48u - 1u && bad == 0, "ext: %u busy, %u bad", busy, bad);
	CHECK(x_programs == 2u, "ext: the two whole units programmed, %u", x_programs);
	fota_xfer_init(&cfg_x);	// the radio restarted
	CHECK(start(kind, obj, n, &have) == FOTA_X_OK && have == 0u, "ext: no unit of an open block counts, %u",
	      (unsigned)have);
	push_rest(obj, n);
}

static void test_ext_full(void)
{
	fresh_x(0);
	CHECK(op(FOTA_OP_INFO) == FOTA_X_OK && get32(out + 15) == sizeof app_mem, "ext: largest full image %u",
	      (unsigned)get32(out + 15));
	CHECK(get32(out + 19) == sizeof x_phys - sizeof app_mem, "ext: largest delta %u", (unsigned)get32(out + 19));
	push_x(FOTA_KIND_FULL, new_img, new_len);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK, "ext: verified, status %u phase %u", out[0], out[1]);
	uint8_t back[UNIT];
	CHECK(x_rd(NULL, sizeof app_mem, back, UNIT) && memcmp(back, old_img, UNIT) == 0, "ext: running image copied");
	CHECK(install(0x1234u) == FOTA_X_OK, "ext: install");
	CHECK(memcmp(app_mem, old_img, sizeof app_mem) == 0, "ext: app untouched until the restart");
	CHECK(stage_x() == FOTA_ST_CONFIRMED, "ext: stage installs");
	CHECK(memcmp(app_mem, new_img, sizeof app_mem) == 0, "ext: new app in place");
	CHECK(area_meta_only(), "ext: the area's fixed pages only");
	CHECK(!rule_broken, "ext: flash rules kept");
}

// The staging chip doesn't answer: no room, START refused, nothing written; the app goes on
static void test_ext_dead(void)
{
	fresh_x(0);
	x_dead = true;
	CHECK(op(FOTA_OP_INFO) == FOTA_X_OK && get32(out + 15) == 0 && get32(out + 19) == 0, "ext dead: no room");
	uint32_t have;
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_ROOM, "ext dead: START refused");
	CHECK(x_programs == 0 && memcmp(app_mem, old_img, sizeof app_mem) == 0, "ext dead: nothing written");
	x_dead = false;
	CHECK(op(FOTA_OP_INFO) == FOTA_X_OK && get32(out + 15) == sizeof app_mem, "ext back: room again");
}

// Map blocks so small that the plan's FOTA_PLAN_MAP_MAX of them end before the running image's copy starts: INFO offers
// no room, and START refuses, instead of a transfer the plan step can't map
static const fota_image_t x_img_fine = { { NULL, sizeof x_phys, XU, XU, x_rd, x_er, x_pg }, 12u, x_map, x_ready };
static const hal_fota_t hal_x_fine = {
	.area = { &area_sim, FOTA_PG_META * UNIT, UNIT, QW, rd, er, pg },
	.app = { &app_sim, sizeof app_mem, UNIT, QW, rd, er, pg },
	.app_addr = APP_ADDR,
	.app_max = sizeof app_mem,
	.image = &x_img_fine,
};
static const fota_xfer_cfg_t cfg_x_fine = { &hal_x_fine, BOARD, restart, true, NULL, NULL, NULL, NULL, NULL };

static void test_ext_map(void)
{
	uint32_t have;

	fresh_x(0);
	fota_xfer_init(&cfg_x_fine);
	CHECK(op(FOTA_OP_INFO) == FOTA_X_OK && get32(out + 15) == 0, "ext map: largest full image %u",
	      (unsigned)get32(out + 15));
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_ROOM, "ext map: START refused");
	CHECK(x_programs == 0, "ext map: nothing written");
	fota_xfer_init(&cfg_x);
}

static void test_ext_delta(void)
{
	static uint8_t patch[APP_PAGES * UNIT * 2];
	fresh_x(FOTA_APP_CONFIRMS);
	const uint32_t n = make_delta(patch, sizeof patch, old_img, old_len, new_img, new_len, FOTA_DELTA_BLOCK_MAX);
	CHECK(n > 101u * FOTA_CHUNK, "ext: delta long enough for the losses (%u)", (unsigned)n);
	push_x(FOTA_KIND_DELTA, patch, n);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK, "ext: delta verified, status %u phase %u", out[0], out[1]);
	// The running image's copy went over the delta: the same START again sends it again
	uint32_t have = 99;
	CHECK(start(FOTA_KIND_DELTA, patch, n, &have) == FOTA_X_OK && have == 0, "ext: delta again from the start, %u",
	      (unsigned)have);
	push_rest(patch, n);
	CHECK(verify(&calls) == FOTA_X_OK, "ext: delta verified again, status %u phase %u", out[0], out[1]);
	CHECK(install(0x1234u) == FOTA_X_OK, "ext: install");
	CHECK(stage_x() == FOTA_ST_TRIAL, "ext: delta's image on trial");
	CHECK(memcmp(app_mem, new_img, sizeof app_mem) == 0, "ext: new app from the delta");
	// Never confirmed: the copy of the old image goes back
	for (int k = 0; k < 2; k++) {
		CHECK(stage_x() == FOTA_ST_TRIAL, "ext: trial");
	}
	CHECK(stage_x() == FOTA_ST_ROLLED_BACK, "ext: rolled back");
	CHECK(memcmp(app_mem, old_img, sizeof app_mem) == 0, "ext: old app back");
	CHECK(area_meta_only(), "ext: the area's fixed pages only");
	CHECK(!rule_broken, "ext: flash rules kept");
}

// A restart after a whole block and part of the next: the whole block's units count, the rest go again
static void test_ext_resume(void)
{
	const uint32_t per_block = (1u << XSHIFT) / FOTA_CHUNK;
	uint32_t have = 99;
	fresh_x(0);
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK, "ext: start");
	for (uint32_t i = 0; i < per_block + 40u; i++) {
		CHECK(send(new_img, new_len, i, false) == FOTA_X_OK, "ext: chunk %u", (unsigned)i);
	}
	fota_xfer_init(&cfg_x);	// the radio restarted
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK && have == per_block,
	      "ext: the whole block's units count, %u", (unsigned)have);
	push_rest(new_img, new_len);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK && install(0x1234u) == FOTA_X_OK && stage_x() == FOTA_ST_CONFIRMED,
	      "ext: installed after the resume");
	CHECK(memcmp(app_mem, new_img, sizeof app_mem) == 0, "ext: new app in place");
	CHECK(!rule_broken, "ext: flash rules kept");
}

// A unit's program fails: its chunks go again
static void test_ext_flash_error(void)
{
	fresh_x(0);
	uint32_t have, first;
	CHECK(start(FOTA_KIND_FULL, new_img, new_len, &have) == FOTA_X_OK, "ext: start");
	for (uint32_t i = 0; i < 31u; i++) {
		CHECK(send(new_img, new_len, i, false) == FOTA_X_OK, "ext: chunk %u", (unsigned)i);
	}
	pg_fails = 1;
	CHECK(send(new_img, new_len, 31u, false) == FOTA_X_FLASH, "ext: the unit's program fails");
	CHECK(missing(&first) == (new_len + FOTA_CHUNK - 1u) / FOTA_CHUNK - 16u && first == 16u,
	      "ext: the unit's chunks go again from %u", (unsigned)first);
	push_rest(new_img, new_len);
	unsigned calls;
	CHECK(verify(&calls) == FOTA_X_OK && install(0x1234u) == FOTA_X_OK && stage_x() == FOTA_ST_CONFIRMED,
	      "ext: installed after the retry");
	CHECK(memcmp(app_mem, new_img, sizeof app_mem) == 0, "ext: new app in place");
	CHECK(!rule_broken, "ext: flash rules kept");
}

int main(void)
{
	test_full();
	test_trial_confirm();
	test_link_back();
	test_battery();
	test_delta();
	test_refusals();
	test_verify_budget();
	test_restart();
	test_ext_full();
	test_ext_dead();
	test_ext_map();
	test_ext_delta();
	test_ext_resume();
	test_ext_flash_error();
	printf("fotaXferTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
