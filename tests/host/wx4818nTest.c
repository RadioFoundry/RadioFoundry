// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// WX4818N-class transceiver driver: the bus's two address formats bit by bit, the probe against a QA4818N, a WX4818N
// and an empty slot, the pure helpers (frequency words, tone words and thresholds, superhet plan) and the register
// sequences on a fake register bus
#include <stdio.h>
#include <string.h>
#include "rf/wx4818n/wx4818n.h"
#include "rf/fd6818/fd6818_job.h"
#include "rf/subaudio/subaudio.h"
#include "radio/radio_squelch.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// --- A chip on the wires: decodes frames in its own address format ---

typedef enum { WIRE_NONE, WIRE_QA, WIRE_WX } wire_kind_t;

static struct {
	wire_kind_t kind;
	bool cs_low, clk, data;
	bool driven;		// the MCU drives the data line
	int bits;		// clocked in this frame
	uint32_t shift;
	bool reading;
	uint16_t out;		// what the chip shifts out
	int out_bit;
	bool out_level;
	uint16_t regs[128];
	uint8_t last_addr;	// the address byte as sent, last frame
	int frames;
} ws;

static void w_cs(bool level)
{
	if (!level) {
		ws.bits = 0;
		ws.shift = 0;
		ws.reading = false;
		ws.out_bit = 0;
	} else if (ws.cs_low) {
		ws.frames++;
	}
	ws.cs_low = !level;
}

static void w_decode_addr(uint8_t a, uint8_t *reg, bool *read)
{
	if (ws.kind == WIRE_WX) {
		*reg = a >> 1;
		*read = (a & 1u) != 0;
	} else {
		*reg = a & 0x7Fu;
		*read = (a & 0x80u) != 0;
	}
}

static void w_clk(bool level)
{
	bool rising = level && !ws.clk;
	ws.clk = level;
	if (!rising || !ws.cs_low) {
		return;
	}
	if (ws.reading) {
		ws.out_level = ((ws.out >> (15 - ws.out_bit)) & 1u) != 0;
		ws.out_bit++;
		return;
	}
	ws.shift = ws.shift << 1 | (ws.data ? 1u : 0u);
	ws.bits++;
	if (ws.bits == 8) {
		ws.last_addr = (uint8_t)ws.shift;
		uint8_t reg;
		bool read;
		w_decode_addr(ws.last_addr, &reg, &read);
		if (read) {
			ws.reading = true;
			ws.out = ws.kind == WIRE_NONE ? 0 : ws.regs[reg];
		}
	} else if (ws.bits == 24 && ws.kind != WIRE_NONE) {
		uint8_t reg;
		bool read;
		w_decode_addr((uint8_t)(ws.shift >> 16), &reg, &read);
		ws.regs[reg] = (uint16_t)ws.shift;
		// A QA4818N answers its id at 0x00 whatever was written there; 0x57 echoes on a WX4818N
		if (ws.kind == WIRE_QA) {
			ws.regs[0] = FD6818_ID_7813;
		}
	}
}

static void w_out(bool level) { ws.data = level; ws.driven = true; }
static void w_release(void) { ws.driven = false; }
static bool w_in(void) { return ws.kind == WIRE_NONE ? false : ws.out_level; }
static void w_us(uint32_t us) { (void)us; }
static int ms_total;
static void w_ms(uint32_t ms) { ms_total += (int)ms; }

static const rfbus_3w_pins_t pins = { w_cs, w_clk, w_out, w_release, w_in, w_us, NULL, NULL, w_ms, true };
static const rfbus_3w_pins_t pins_slow = { w_cs, w_clk, w_out, w_release, w_in, w_us, NULL, NULL, w_ms, false };

static void wire(wire_kind_t kind)
{
	memset(&ws, 0, sizeof ws);
	ws.kind = kind;
	ws.regs[0] = kind == WIRE_QA ? FD6818_ID_7813 : 0;
	ms_total = 0;
}

// The RSSI word's scale: quarter-dB steps, 652 at 0 dBm
static void test_rssi(void)
{
	CHECK(wx4818n_rssi_dbm(252) == -100);
	CHECK(wx4818n_rssi_dbm(452) == -50);
	CHECK(wx4818n_rssi_dbm(194) == -114);	// -114.5, toward zero
	CHECK(wx4818n_rssi_dbm(0xFC00u | 252u) == -100);	// bits above 9 ignored
}

static void test_frames(void)
{
	rfbus_3w_t a, b;
	for (int fast = 0; fast < 2; fast++) {
		const rfbus_3w_pins_t *p = fast ? &pins : &pins_slow;
		wire(WIRE_WX);
		rfbus_3w_attach_lsb(&b, p);
		rfbus_write(&b.bus, 0x57, 0xA888);
		CHECK(ws.last_addr == 0xAE);		// 0x57 << 1, write
		CHECK(ws.regs[0x57] == 0xA888);
		CHECK(rfbus_read(&b.bus, 0x57) == 0xA888);
		CHECK(ws.last_addr == 0xAF);		// ... read
		rfbus_write(&b.bus, 0x69, 0x1A2B);
		CHECK(ws.last_addr == 0xD2 && ws.regs[0x69] == 0x1A2B);

		wire(WIRE_QA);
		rfbus_3w_attach(&a, p);
		rfbus_write(&a.bus, 0x38, 0x1234);
		CHECK(ws.last_addr == 0x38 && ws.regs[0x38] == 0x1234);
		CHECK(rfbus_read(&a.bus, 0x38) == 0x1234);
		CHECK(ws.last_addr == 0xB8);
	}
	// The two formats are separate buses on the same pins
	wire(WIRE_WX);
	rfbus_3w_attach(&a, &pins);
	rfbus_3w_attach_lsb(&b, &pins);
	CHECK(a.bus.write != b.bus.write && a.bus.read != b.bus.read);
	CHECK(a.pins == b.pins);
}

// The board's order: the QA4818N probe first, then the WX4818N's; each chip alone
static wire_kind_t probe(wire_kind_t kind, int *frames, int *ms)
{
	rfbus_3w_t a, b;
	wire(kind);
	rfbus_3w_attach(&a, &pins);
	rfbus_3w_attach_lsb(&b, &pins);
	wire_kind_t got = WIRE_NONE;
	if (fd6818_job_probe(&a.bus, 101)) {
		got = WIRE_QA;
	} else if (wx4818n_probe(&b.bus, 101)) {
		got = WIRE_WX;
	}
	*frames = ws.frames;
	*ms = ms_total;
	return got;
}

static void test_probe(void)
{
	int frames, ms;
	CHECK(probe(WIRE_QA, &frames, &ms) == WIRE_QA);
	CHECK(frames == 2 && ms == 1);		// cheap: 0x7F = 0 and one read
	CHECK(probe(WIRE_WX, &frames, &ms) == WIRE_WX);
	CHECK(ms == 101 + 2);			// the QA4818N tries, then one 0x57 echo
	CHECK(probe(WIRE_NONE, &frames, &ms) == WIRE_NONE);
	CHECK(ms == 101 + 2 * 101);

	// Mixed board: each slot answers for itself
	wire_kind_t slots[4] = { WIRE_WX, WIRE_QA, WIRE_NONE, WIRE_WX };
	for (int i = 0; i < 4; i++) {
		CHECK(probe(slots[i], &frames, &ms) == slots[i]);
	}
}

// --- The register-level fake ---

typedef struct {
	uint8_t reg;
	uint16_t val;
} frame_t;

typedef struct {
	rfbus_t bus;
	frame_t log[512];
	int n;
	uint16_t regs[128];
	int reads;
	uint8_t read_reg[32];
} fake_t;

static void fake_write(rfbus_t *bus, uint8_t reg, uint16_t val)
{
	fake_t *f = (fake_t *)bus;
	if (f->n < 512) {
		f->log[f->n].reg = reg;
		f->log[f->n].val = val;
		f->n++;
	}
	f->regs[reg & 0x7F] = val;
}

static uint16_t fake_read(rfbus_t *bus, uint8_t reg)
{
	fake_t *f = (fake_t *)bus;
	if (f->reads < 32) {
		f->read_reg[f->reads] = reg;
	}
	f->reads++;
	return f->regs[reg & 0x7F];
}

static int fake_ms;
static void fake_delay(uint32_t ms) { fake_ms += (int)ms; }

static void fake_init(fake_t *f)
{
	memset(f, 0, sizeof(*f));
	f->bus.write = fake_write;
	f->bus.read = fake_read;
	f->bus.delay_ms = fake_delay;
	fake_ms = 0;
}

static bool seq_eq(const fake_t *f, int from, const frame_t *want, int n, int line)
{
	if (f->n - from != n) {
		printf("FAIL line %d: %d frames, want %d\n", line, f->n - from, n);
		failures++;
		return false;
	}
	for (int i = 0; i < n; i++) {
		const frame_t *g = &f->log[from + i];
		if (g->reg != want[i].reg || g->val != want[i].val) {
			printf("FAIL line %d: frame %d is %02X=%04X, want %02X=%04X\n", line, i, g->reg, g->val, want[i].reg,
			       want[i].val);
			failures++;
			return false;
		}
	}
	return true;
}
#define SEQ(f, from, ...) do { static const frame_t want_[] = { __VA_ARGS__ }; \
	seq_eq((f), (from), want_, (int)(sizeof want_ / sizeof want_[0]), __LINE__); } while (0)

static void test_pure(void)
{
	uint16_t hi, lo;
	wx4818n_freq_regs(446006250u, &hi, &lo);	// rounds to 10 Hz: 446006250 is already a multiple
	CHECK(((uint32_t)hi << 16 | lo) == 446006250u);
	wx4818n_freq_regs(145000004u, &hi, &lo);
	CHECK(((uint32_t)hi << 16 | lo) == 145000000u);
	wx4818n_freq_regs(145000005u, &hi, &lo);
	CHECK(((uint32_t)hi << 16 | lo) == 145000010u);
	// The 10 Hz word f10 as (f10 x 5 & 0x7FFFFFFF) >> 15 and (f10 x 10) & 0xFFFF gives the same pair
	uint32_t f10 = 44600625u;
	wx4818n_freq_regs(f10 * 10u, &hi, &lo);
	CHECK(hi == (uint16_t)(((f10 * 5u) & 0x7FFFFFFFu) >> 15) && lo == (uint16_t)(f10 * 10u));

	CHECK(wx4818n_ctcss_word(670) == 1405);		// 67.0 Hz x 20.97152 = 1405.09
	CHECK(wx4818n_ctcss_word(1000) == 2097);
	CHECK(wx4818n_ctcss_word(2541) == 5328);
	// The mode changes between 131.8 Hz (word 2764) and 136.5 Hz (2862)
	CHECK(wx4818n_ctcss_mode(wx4818n_ctcss_word(1318)) == 0x0215);
	CHECK(wx4818n_ctcss_mode(wx4818n_ctcss_word(1365)) == 0x3215);
	CHECK(wx4818n_ctcss_mode(0x0ACC) == 0x0215 && wx4818n_ctcss_mode(0x0ACD) == 0x3215);
	CHECK(wx4818n_ctcss_detect(670) == 0xE48A);
	CHECK(wx4818n_ctcss_detect(1000) == 0xE58C);
	CHECK(wx4818n_ctcss_detect(2541) == 0xE9D9);
	CHECK(wx4818n_ctcss_detect(3000) == 0xE9D9);	// above the set: the last's
	CHECK(wx4818n_ctcss_detect(0) == 0xE48A);
	CHECK(wx4818n_tone_word(1000) == 10485);
	CHECK(wx4818n_tone_word(1750) == 18348);
	CHECK(wx4818n_gpio_word(0, true) == 0x0041);
	CHECK(wx4818n_gpio_word(6, true) == 0x6041);
	CHECK(wx4818n_gpio_word(7, false) == 0x7040);

	// Superhet plans at the three IFs, spur bands moving the LO up
	static const superhet_spur_t spur_4995 = { 449460000u, 449625000u };
	superhet_rx_plan_t p;
	superhet_rx_plan(446000000u, 49950000u, WX4818N_PLAN_SPLIT_HZ, &spur_4995, &p);
	CHECK(p.lo_hz == 396050000u && !p.lo_above && !p.flipped);
	superhet_rx_plan(449500000u, 49950000u, WX4818N_PLAN_SPLIT_HZ, &spur_4995, &p);
	CHECK(p.lo_hz == 499450000u && p.lo_above && p.flipped);
	superhet_rx_plan(449700000u, 49950000u, WX4818N_PLAN_SPLIT_HZ, &spur_4995, &p);
	CHECK(p.lo_hz == 399750000u && !p.flipped);
	superhet_rx_plan(145000000u, 49950000u, WX4818N_PLAN_SPLIT_HZ, &spur_4995, &p);
	CHECK(p.lo_hz == 194950000u && p.lo_above && !p.flipped);
	superhet_rx_plan(146000000u, 46350000u, WX4818N_PLAN_SPLIT_HZ, NULL, &p);
	CHECK(p.lo_hz == 192350000u && p.lo_above);
	static const superhet_spur_t none = { 0, 0 };
	superhet_rx_plan(449500000u, 49950000u, WX4818N_PLAN_SPLIT_HZ, &none, &p);
	CHECK(!p.flipped && !p.lo_above);
}

static const rfbus_regval_t init_pre[] = { { 0x40, 0x70E6 }, { 0x41, 0x711A } };
static const rfbus_regval_t init_post[] = { { 0x49, 0x0050 }, { 0x56, 0x0000 }, { 0x3C, 0x00FC } };

static void test_init(void)
{
	fake_t f;
	wx4818n_t c;
	fake_init(&f);
	wx4818n_attach(&c, &f.bus, false);
	f.regs[0x51] = 3;
	wx4818n_init_t t = { init_pre, 2, 0x27FE, 0x67FE, init_post, 3 };
	CHECK(wx4818n_init(&c, &t) == 3);
	SEQ(&f, 0, { 0x50, 0x0001 }, { 0x58, 0xF1F0 }, { 0x40, 0x70E6 }, { 0x41, 0x711A }, { 0x47, 0x27FE },
	    { 0x49, 0x0050 }, { 0x56, 0x0000 }, { 0x3C, 0x00FC });
	CHECK(f.reads == 1 && f.read_reg[0] == 0x51);

	fake_init(&f);
	wx4818n_attach(&c, &f.bus, false);
	f.regs[0x51] = 1;
	CHECK(wx4818n_init(&c, &t) == 1);
	CHECK(f.log[4].reg == 0x47 && f.log[4].val == 0x67FE);

	// An LO's table holds its own 0x47: no read
	fake_init(&f);
	wx4818n_attach(&c, &f.bus, true);
	wx4818n_init_t lo = { init_pre, 2, 0, 0, init_post, 3 };
	CHECK(wx4818n_init(&c, &lo) == 0xFFFF);
	CHECK(f.reads == 0 && f.n == 7);
}

static void test_run_tune(void)
{
	fake_t f;
	wx4818n_t c;
	fake_init(&f);
	wx4818n_attach(&c, &f.bus, true);
	wx4818n_tune_lo(&c, 396050000u);
	SEQ(&f, 0, { 0x5E, 0x0569 }, { 0x60, 0x0309 }, { 0x69, 0x179B }, { 0x68, 0x3E50 });
	int n = f.n;
	wx4818n_tune_lo(&c, 194950000u);
	SEQ(&f, n, { 0x5E, 0x0468 }, { 0x60, 0x0306 }, { 0x69, 0x0B9E }, { 0x68, 0xB370 });
	n = f.n;
	wx4818n_lo_on(&c);
	SEQ(&f, n, { 0x5C, 0 }, { 0x56, 0 }, { 0x56, 6 });
	n = f.n;
	wx4818n_rx_on(&c);
	SEQ(&f, n, { 0x58, 0xF1F0 }, { 0x5F, 0x0768 }, { 0x60, 0x0302 }, { 0x5C, 0 }, { 0x56, 1 });
	n = f.n;
	wx4818n_run(&c, WX4818N_RUN_OFF);
	SEQ(&f, n, { 0x56, 0 });
}

static void test_paths(void)
{
	fake_t f;
	wx4818n_t c;
	fake_init(&f);
	wx4818n_attach(&c, &f.bus, false);
	wx4818n_path(&c, false, false);
	SEQ(&f, 0, { 0x11, 0x041A }, { 0x2B, 0x708D }, { 0x53, 0x773F }, { 0x26, 0x6468 }, { 0x27, 0x6080 },
	    { 0x27, 0x199C }, { 0x18, 0x006E }, { 0x24, 0xF4AF }, { 0x25, 0x0B56 }, { 0x32, 0x22A2 },
	    { 0x20, 0x8D15 }, { 0x21, 0x3B99 }, { 0x22, 0x8D90 }, { 0x23, 0x3B15 },
	    { 0x1C, 0x810A }, { 0x1D, 0x3F0D }, { 0x1E, 0x80C3 }, { 0x1F, 0x3F54 });
	int n = f.n;
	wx4818n_path(&c, true, false);
	SEQ(&f, n, { 0x19, 0x0381 }, { 0x24, 0xA192 }, { 0x25, 0x2590 }, { 0x26, 0x0010 }, { 0x27, 0xA300 },
	    { 0x32, 0x0600 }, { 0x53, 0x7000 }, { 0x18, 0x0068 }, { 0x2B, 0x708D },
	    { 0x20, 0x8D90 }, { 0x21, 0x3B15 }, { 0x22, 0x8D15 }, { 0x23, 0x3B99 },
	    { 0x1C, 0x80D8 }, { 0x1D, 0x3F3F }, { 0x1E, 0x80F0 }, { 0x1F, 0x3F27 });
	n = f.n;
	wx4818n_path(&c, false, true);
	SEQ(&f, n, { 0x2B, 0x708D }, { 0x18, 0x026E }, { 0x24, 0xF4AF }, { 0x25, 0x0B56 }, { 0x26, 0x6068 },
	    { 0x32, 0x0622 }, { 0x53, 0x773F });
	n = f.n;
	wx4818n_path(&c, true, true);
	SEQ(&f, n, { 0x19, 0x0381 }, { 0x24, 0xA192 }, { 0x25, 0x2590 }, { 0x26, 0x0010 }, { 0x32, 0x0600 },
	    { 0x53, 0x7000 }, { 0x2B, 0xF08D }, { 0x18, 0x006E });
	n = f.n;
	wx4818n_mode(&c, false);
	wx4818n_mode(&c, true);
	SEQ(&f, n, { 0x2A, 0x1081 }, { 0x19, 0x03A1 }, { 0x2A, 0x108C }, { 0x19, 0x0385 });
}

static void test_tones(void)
{
	fake_t f;
	wx4818n_t c;
	fake_init(&f);
	wx4818n_attach(&c, &f.bus, false);
	uint16_t w = wx4818n_ctcss_word(885);		// 88.5 Hz
	CHECK(w == 1855);
	wx4818n_rx_tone(&c, WX4818N_TONE_CTCSS, 885);
	SEQ(&f, 0, { 0x2E, 0xE58C }, { 0x2E, 1855 }, { 0x2E, 0x2485 }, { 0x2E, (1855 + 0x50) | 0x4000 },
	    { 0x2E, (1855 - 0x50) | 0x6000 }, { 0x2C, 0x3850 }, { 0x2D, 0x0215 });
	int n = f.n;
	wx4818n_rx_tone(&c, WX4818N_TONE_CTCSS, 1000);	// 100.0 Hz takes the high mode
	CHECK(f.log[f.n - 1].reg == 0x2D && f.log[f.n - 1].val == 0x3215);
	n = f.n;
	uint32_t dcs = subaudio_dcs_word(023);
	wx4818n_rx_tone(&c, WX4818N_TONE_DCS_INV, 023);
	SEQ(&f, n, { 0x2E, (uint16_t)((0x763813u & 0xFFFu) | 0x8000u) },
	    { 0x2E, (uint16_t)(((0x763813u >> 12) & 0x7FFu) | 0xA000u) }, { 0x2E, 0x0B03 }, { 0x2E, 0x2B03 },
	    { 0x2C, 0x3950 }, { 0x2D, 0x3214 });
	CHECK(dcs == 0x763813u);
	n = f.n;
	wx4818n_rx_tone(&c, WX4818N_TONE_NONE, 0);
	CHECK(f.n == n);

	// TX
	wx4818n_tx_tone(&c, WX4818N_TONE_CTCSS, 2035, 0x15);
	SEQ(&f, n, { 0x2E, 4267 }, { 0x2E, 4267 | 0x2000 }, { 0x2E, 0xC015 }, { 0x2D, 0x3215 },
	    { 0x2F, 0x0A0F });
	n = f.n;
	wx4818n_tx_tone(&c, WX4818N_TONE_DCS, 023, 0x20);
	SEQ(&f, n, { 0x2E, 0x8813 }, { 0x2E, 0xA763 }, { 0x2E, 0x0B03 }, { 0x2E, 0x2B03 }, { 0x2E, 0xC020 },
	    { 0x2D, 0x3294 }, { 0x2F, 0x0A0F });
	n = f.n;
	wx4818n_tx_tone(&c, WX4818N_TONE_DCS_INV, 023, 0x20);	// the same code words, the mode inverts
	CHECK(f.log[n].val == 0x8813 && f.log[f.n - 2].val == 0x3214);
	n = f.n;
	wx4818n_tx_tone(&c, WX4818N_TONE_NONE, 0, 0);
	SEQ(&f, n, { 0x2F, 0x0A0F }, { 0x2D, 0x3205 });
	n = f.n;
	wx4818n_tone_reset(&c);
	SEQ(&f, n, { 0x2F, 0x8A0F }, { 0x2F, 0x0A0F });

	CHECK(wx4818n_tone_heard(WX4818N_TONE_NONE, 0));
	CHECK(wx4818n_tone_heard(WX4818N_TONE_CTCSS, 0x4001) && !wx4818n_tone_heard(WX4818N_TONE_CTCSS, 0x4000));
	CHECK(wx4818n_tone_heard(WX4818N_TONE_DCS, 0x0040) && !wx4818n_tone_heard(WX4818N_TONE_DCS, 0x0080));
	CHECK(wx4818n_tone_heard(WX4818N_TONE_DCS_INV, 0x0080));
}

static void test_tx(void)
{
	fake_t f;
	wx4818n_t c;
	fake_init(&f);
	wx4818n_attach(&c, &f.bus, false);
	wx4818n_tx_on(&c, 446006250u, false);
	SEQ(&f, 0, { 0x5E, 0x0569 }, { 0x60, 0x0309 }, { 0x2B, 0x708D }, { 0x56, 2 });
	CHECK(fake_ms == 0);
	// Near a weak point (435.5 MHz): the relock
	int n = f.n;
	wx4818n_tx_on(&c, 435450000u, true);
	SEQ(&f, n, { 0x5E, 0x0569 }, { 0x60, 0x0309 }, { 0x2B, 0xF08D }, { 0x56, 2 }, { 0x60, 0x000F }, { 0x56, 0 },
	    { 0x56, 2 }, { 0x60, 0x0309 });
	CHECK(fake_ms == 4);
	n = f.n;
	wx4818n_tx_on(&c, 435500000u, false);		// on the point itself: none
	CHECK(f.n - n == 4);
	n = f.n;
	wx4818n_tx_on(&c, 487650000u, false);		// 150 kHz above the last
	CHECK(f.n - n == 8);
	n = f.n;
	wx4818n_tx_on(&c, 487660010u, false);
	CHECK(f.n - n == 4);
	n = f.n;
	wx4818n_tune(&c, 446006250u);
	wx4818n_out(&c, true);
	wx4818n_out(&c, false);
	SEQ(&f, n, { 0x69, 0x1A95 }, { 0x68, 0x83EA }, { 0x5C, 1 }, { 0x5C, 0 });
	n = f.n;
	// 0x2E's level: an octave in bits 9:7, so wide is +0x80; the top octave stops at 0x3FF, bits above 9 dropped
	CHECK(wx4818n_sub_level(0x2B7, false) == 0x2B7 && wx4818n_sub_level(0x2B7, true) == 0x337);
	CHECK(wx4818n_sub_level(0x3C0, true) == 0x3FF && wx4818n_sub_level(0, true) == 0);
	CHECK(wx4818n_sub_level(0x12B7, false) == 0x2B7);
	wx4818n_tx_drive(&c, 0x55, 0x15);
	wx4818n_tx_drive(&c, 0, 0);
	SEQ(&f, n, { 0x31, 0x1055 }, { 0x2E, 0xC015 }, { 0x31, 0 }, { 0x2E, 0xC000 });
	n = f.n;
	wx4818n_mic(&c, false, 0x25);
	wx4818n_mic(&c, true, 0);
	SEQ(&f, n, { 0x10, 0xA3A5 }, { 0x11, 0x041A }, { 0x18, 0x0068 }, { 0x10, 0xA3E0 }, { 0x11, 0x0423 });
	// The audio input pin: the line words, then the board's extras; off puts the microphone's 0x11 and 0x18 back
	// and leaves 0x10 at the line word unless the board gives its microphone word
	static const wx4818n_line_t plain = { 0 };
	static const wx4818n_line_t bit19 = { .digital_bit = true };
	static const wx4818n_line_t all = { .mic_word = 0xA3A3, .r30_line = 0x4006, .r30_mic = 0x4026 };
	n = f.n;
	wx4818n_line_in(&c, true, &plain);
	wx4818n_line_in(&c, false, &plain);
	SEQ(&f, n, { 0x10, 0xA0A3 }, { 0x11, 0x000A }, { 0x18, 0x2068 }, { 0x11, 0x041A }, { 0x18, 0x0068 });
	n = f.n;
	wx4818n_line_in(&c, true, &bit19);
	wx4818n_line_in(&c, false, &bit19);
	SEQ(&f, n, { 0x10, 0xA0A3 }, { 0x11, 0x000A }, { 0x18, 0x2068 }, { 0x19, 0x03A5 }, { 0x11, 0x041A },
	    { 0x18, 0x0068 }, { 0x19, 0x0381 });	// back to the voice's word, not the receive path's (#2279)
	n = f.n;
	wx4818n_line_in(&c, true, &all);
	wx4818n_line_in(&c, false, &all);
	SEQ(&f, n, { 0x10, 0xA0A3 }, { 0x11, 0x000A }, { 0x18, 0x2068 }, { 0x30, 0x4006 }, { 0x10, 0xA3A3 },
	    { 0x11, 0x041A }, { 0x18, 0x0068 }, { 0x30, 0x4026 });
	n = f.n;
	wx4818n_compander(&c, true, false);
	wx4818n_compander(&c, true, true);
	wx4818n_compander(&c, false, true);
	SEQ(&f, n, { 0x1A, 0x60C1 }, { 0x1B, 0x1258 }, { 0x1A, 0x60C1 }, { 0x1B, 0x125C }, { 0x1A, 0x64C1 },
	    { 0x1B, 0x1258 });
	n = f.n;
	wx4818n_beep(&c, 1000, false);
	wx4818n_beep(&c, 0, false);
	SEQ(&f, n, { 0x14, 10485 }, { 0x3C, 0x00FC }, { 0x3F, 0x3232 }, { 0x2A, 0x1085 }, { 0x16, 0xB000 },
	    { 0x18, 0x2868 }, { 0x2A, 0x1081 }, { 0x19, 0x03A1 }, { 0x16, 0 }, { 0x3F, 0x3232 }, { 0x18, 0x006E });
	// On a digital channel the end puts back the digital receive words: DMR receive works after a beep
	n = f.n;
	wx4818n_beep(&c, 1000, true);
	wx4818n_beep(&c, 0, true);
	CHECK(f.regs[0x2A] == 0x108C && f.regs[0x18] == 0x026E && f.regs[0x19] == 0x0385 && f.regs[0x16] == 0);
	n = f.n;
	wx4818n_squelch(&c, 0x50);
	SEQ(&f, n, { 0x49, 0x0050 });
}

// The noise reading on the core's squelch scale: no signal and the weakest carrier measured stay shut at level 1, the
// reading at level 1's and level 9's dBm opens those levels, and a stronger signal never reads noisier
static void test_noise_scale(void)
{
	for (int b = 0; b < 2; b++) {
		uint32_t hz = b == 0 ? 155100000u : 440000000u;
		const wx4818n_noise_pt_t *c = b == 0 ? wx4818n_noise_vhf : wx4818n_noise_uhf;
		size_t n = b == 0 ? wx4818n_noise_vhf_n : wx4818n_noise_uhf_n;
		CHECK(wx4818n_noise_db(hz, 0xFF) >= radio_squelch_open_below(1) + RADIO_SQL_HYST_DB);
		CHECK(wx4818n_noise_db(hz, c[0].raw) >= radio_squelch_open_below(1) + RADIO_SQL_HYST_DB);
		CHECK(wx4818n_noise_db(hz, c[1].raw) >= radio_squelch_open_below(1) + RADIO_SQL_HYST_DB);	// -130.6 dBm
		CHECK(wx4818n_noise_db(hz, c[n - 1].raw) < radio_squelch_open_below(RADIO_SQUELCH_MAX));
		uint8_t last = 255;
		for (int raw = 255; raw >= 0; raw--) {
			uint8_t v = wx4818n_noise_db(hz, (uint8_t)raw);
			CHECK(v <= last);
			last = v;
		}
		// Each level opens on a stronger signal than the one below it
		for (uint8_t l = 2; l <= RADIO_SQUELCH_MAX; l++) {
			int need_lo = -1, need_hi = -1;
			for (int raw = 255; raw >= 0; raw--) {
				uint8_t v = wx4818n_noise_db(hz, (uint8_t)raw);
				if (need_lo < 0 && v < radio_squelch_open_below((uint8_t)(l - 1))) {
					need_lo = raw;
				}
				if (need_hi < 0 && v < radio_squelch_open_below(l)) {
					need_hi = raw;
				}
			}
			CHECK(need_hi >= 0 && need_hi < need_lo);
		}
	}
	// Level 1 opens between the -134 and -132 dBm points, just over the floor; level 9 between -120 and -115 dBm
	CHECK(wx4818n_noise_db(155100000u, 66) >= radio_squelch_open_below(1));
	CHECK(wx4818n_noise_db(155100000u, 53) < radio_squelch_open_below(1));
	CHECK(wx4818n_noise_db(155100000u, 2) >= radio_squelch_open_below(9));
	CHECK(wx4818n_noise_db(155100000u, 1) < radio_squelch_open_below(9));
	CHECK(wx4818n_noise_db(440000000u, 58) >= radio_squelch_open_below(1));
	CHECK(wx4818n_noise_db(440000000u, 40) < radio_squelch_open_below(1));
	CHECK(wx4818n_noise_db(440000000u, 12) >= radio_squelch_open_below(9));
	CHECK(wx4818n_noise_db(440000000u, 6) < radio_squelch_open_below(9));
}

static void test_gpio_status(void)
{
	fake_t f;
	wx4818n_t c;
	fake_init(&f);
	wx4818n_attach(&c, &f.bus, false);
	wx4818n_gpio(&c, 1, false);			// the first write of an output always goes out
	wx4818n_gpio(&c, 1, false);
	wx4818n_gpio(&c, 1, true);
	wx4818n_gpio(&c, 1, true);
	SEQ(&f, 0, { 0x52, 0x1040 }, { 0x52, 0x1041 });
	int n = f.n;
	wx4818n_gpio_mask(&c, 0x0048, 0x0008);		// bits 3 and 6
	SEQ(&f, n, { 0x52, 0x3041 }, { 0x52, 0x6040 });
	n = f.n;
	wx4818n_gpio_mask(&c, 0x0048, 0x0040);
	SEQ(&f, n, { 0x52, 0x3040 }, { 0x52, 0x6041 });
	CHECK(c.gpio == 0x0042);
	n = f.n;
	wx4818n_gpio_mask(&c, 0x004A, 0x0042);
	CHECK(f.n == n);

	f.regs[0x0E] = 0x4041;
	f.regs[0x01] = 0x3A07;
	f.regs[0x02] = 0xFD23;
	wx4818n_status_t st;
	wx4818n_status(&c, &st);
	CHECK(st.carrier && st.flags == 0x4041 && st.noise == 0x3A && st.rssi == 0x123);
	f.regs[0x0E] = 0;
	wx4818n_status(&c, &st);
	CHECK(!st.carrier);
	// RSSI 0 while the receiver restarts after a retune: the last reading stands
	f.regs[0x02] = 0xFC00;
	wx4818n_status(&c, &st);
	CHECK(st.rssi == 0x123);
	f.regs[0x02] = 0x0050;
	wx4818n_status(&c, &st);
	CHECK(st.rssi == 0x050);

	n = f.n;
	f.regs[0x30] = 0;
	CHECK(wx4818n_reg(&c, 0x30, 0x5F6B, true) == 0x5F6B);
	CHECK(wx4818n_reg(&c, 0x30, 0, false) == 0x5F6B);
	CHECK(f.n == n + 1);

	// The audio output: bits 6 and 5 of 0x30 only, and no write when they already match
	n = f.n;
	wx4818n_audio_out(&c, false);
	SEQ(&f, n, { 0x30, 0x5F0B });
	n = f.n;
	wx4818n_audio_out(&c, false);
	CHECK(f.n == n);
	wx4818n_audio_out(&c, true);
	SEQ(&f, n, { 0x30, 0x5F6B });
	f.regs[0x30] = 0x5F2B;				// one bit on: the other is set too
	n = f.n;
	wx4818n_audio_out(&c, true);
	SEQ(&f, n, { 0x30, 0x5F6B });
}

// --- Jobs ---

static const rfbus_regval_t job_band[] = { { 0x53, 0x773F }, { 0x43, 0x1A40 } };
static const wx4818n_board_t job_board = { job_band, 2, 0x082E, 0x9826, 0x09EE, 0x25, NULL };

static void test_jobs(void)
{
	static fake_t f;
	wx4818n_t c;
	fake_init(&f);
	wx4818n_attach(&c, &f.bus, false);

	// Receive, DMR with the IF spectrum reversed: the whole sequence, the inverted polarity at its end
	superhet_rx_t r = { 49950000u, SUPERHET_TONE_NONE, 0, true, false, true, 0x52 };
	wx4818n_rx_run(&c, &job_board, &r);
	CHECK(f.log[0].reg == 0x56 && f.log[0].val == 0);
	CHECK(f.regs[0x69] == (uint16_t)(49950000u >> 16) && f.regs[0x48] == 0x09EE && f.regs[0x49] == 0x52);
	CHECK(f.regs[0x2A] == 0x108C && f.regs[0x29] == WX4818N_POL_INVERTED && f.regs[0x56] == WX4818N_RUN_RX);
	// Analog: the normal polarity whatever the plan, the channel's 0x48 by bandwidth, the gain code as the squelch
	f.n = 0;
	superhet_rx_t ra = { 49950000u, SUPERHET_TONE_CTCSS, 1000, false, true, true, 0x60 };
	wx4818n_rx_run(&c, &job_board, &ra);
	CHECK(f.regs[0x29] == WX4818N_POL_NORMAL && f.regs[0x48] == 0x9826 && f.regs[0x2A] == 0x1081);
	bool sq = false;
	for (int i = 0; i < f.n; i++) {
		sq |= f.log[i].reg == WX4818N_REG_SQ && f.log[i].val == 0x60;
	}
	CHECK(sq);

	// LO
	f.n = 0;
	wx4818n_lo_run(&c, 396050000u);
	SEQ(&f, 0, { 0x56, 0 }, { 0x5E, 0x0569 }, { 0x60, 0x0309 }, { 0x69, 0x179B }, { 0x68, 0x3E50 }, { 0x5C, 0 },
	    { 0x56, 0 }, { 0x56, 6 });

	// FM transmit: the calibrated drive and the DCS level; DMR: drive 0 every time, keyed digital
	f.n = 0;
	superhet_tx_t t = { 446000000u, 446000000u, SUPERHET_TONE_DCS, 0x23, false, false, 0x41, 0x2C, 0x33, 4, 0x1E };
	wx4818n_tx_run(&c, &job_board, &t);
	CHECK(f.regs[WX4818N_REG_DRIVE] == (0x41u | 0x1000u) && f.regs[0x48] == 0x082E && f.regs[0x5C] == 1);
	CHECK(f.regs[WX4818N_REG_MIC] == (0xA380u | 0x25u) && f.regs[0x2B] == 0x708D && f.regs[0x56] == WX4818N_RUN_TX);
	// The voice's words (#2279): 0x11 = 0x041A, 0x19 bit 5 clear
	CHECK(f.regs[0x11] == 0x041A && f.regs[0x19] == 0x0381);
	f.n = 0;
	superhet_tx_t d = { 446000000u, 446000000u, SUPERHET_TONE_NONE, 0, true, true, 0x41, 0x2C, 0x33, 4, 0x1E };
	wx4818n_tx_run(&c, &job_board, &d);
	CHECK(f.regs[WX4818N_REG_DRIVE] == 0 && f.regs[0x48] == 0x09EE && f.regs[0x2B] == 0xF08D);
	CHECK(f.regs[WX4818N_REG_MIC] == 0xA3E0 && f.regs[0x56] == WX4818N_RUN_TX);
	CHECK(f.regs[0x11] == 0x0423 && f.regs[0x19] == 0x0385);	// DMR unchanged

	// The factory's own 16-bit transmit words (the chip's calibration block) replace the calibration bytes: drive by
	// band (above 300 MHz, below 200 MHz, 200 to 300 MHz), the CTCSS or the DCS level
	static const uint16_t cal[WX4818N_CAL_WORDS] = { 0x046C, 0x046D, 0x046E, 0x02AD, 0x0253, 1 };
	wx4818n_board_t fac = job_board;
	fac.tx_cal = cal;
	wx4818n_tx_run(&c, &fac, &t);	// 446 MHz, DCS
	CHECK(f.regs[WX4818N_REG_DRIVE] == (0x046Cu | 0x1000u) && f.regs[WX4818N_REG_SUB_DATA] == (0x0253u | 0xC000u));
	superhet_tx_t v = { 146520000u, 146520000u, SUPERHET_TONE_CTCSS, 0x23, false, false, 0x41, 0x2C, 0x33, 4, 0x1E };
	wx4818n_tx_run(&c, &fac, &v);	// 146 MHz, CTCSS
	CHECK(f.regs[WX4818N_REG_DRIVE] == (0x046Du | 0x1000u) && f.regs[WX4818N_REG_SUB_DATA] == (0x02ADu | 0xC000u));
	wx4818n_tx_run(&c, &job_board, &v);	// no calibration block: the bytes, as before
	CHECK(f.regs[WX4818N_REG_DRIVE] == (0x41u | 0x1000u) && f.regs[WX4818N_REG_SUB_DATA] == (0x2Cu | 0xC000u));
	// wx4818n_tx_levels gives what the job wrote: a board puts the drive back after the line input's step with it
	uint16_t jd = 0, jl = 0;
	wx4818n_tx_levels(&fac, &t, &jd, &jl);
	CHECK(jd == 0x046C && jl == 0x0253);
	wx4818n_tx_levels(&job_board, &v, &jd, &jl);
	CHECK((jd | 0x1000u) == (0x41u | 0x1000u) && (jl | 0xC000u) == (0x2Cu | 0xC000u));
	// The pick itself, for boards that key the chip without the job sequence: the band edges and a 25 kHz octave
	uint16_t dr = 0, lv = 0;
	wx4818n_tx_words(cal, 300000001u, false, false, &dr, &lv);
	CHECK(dr == 0x046C && lv == 0x02AD);
	wx4818n_tx_words(cal, 199999999u, true, false, &dr, &lv);
	CHECK(dr == 0x046D && lv == 0x0253);
	wx4818n_tx_words(cal, 223500000u, false, true, &dr, &lv);
	CHECK(dr == 0x046E && lv == wx4818n_sub_level(0x02AD, true));
}

int main(void)
{
	test_rssi();
	test_frames();
	test_probe();
	test_pure();
	test_init();
	test_run_tune();
	test_paths();
	test_tones();
	test_tx();
	test_gpio_status();
	test_noise_scale();
	test_jobs();

	if (failures) {
		printf("wx4818nTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("wx4818nTest: all passed\n");
	return 0;
}
