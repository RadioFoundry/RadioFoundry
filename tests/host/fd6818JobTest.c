// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FD6818 family transceiver and LO jobs: the pure helpers (frequency word, superhet plan, sub-bands, CTCSS detector
// thresholds, drive word, RSSI) and the register sequences on a fake register bus
#include <stdio.h>
#include <string.h>
#include "rf/bk48xx/bk48xx.h"
#include "rf/fd6818/fd6818_job.h"
#include "rf/subaudio/subaudio.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// --- A fake chip behind an rfbus_t: logs writes, answers reads from its registers ---

typedef struct {
	uint8_t reg;
	uint16_t val;
} frame_t;

typedef struct {
	rfbus_t bus;	// first
	frame_t log[512];
	int n;
	uint16_t regs[128];
	int reads;
} fake_t;

static int delays_ms;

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
	f->reads++;
	return f->regs[reg & 0x7F];
}

static void fake_delay(uint32_t ms)
{
	delays_ms += (int)ms;
}

static void fake_init(fake_t *f)
{
	memset(f, 0, sizeof(*f));
	f->bus.write = fake_write;
	f->bus.read = fake_read;
	f->bus.delay_ms = fake_delay;
}

// The log from index from on equals want (n frames); prints the first difference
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

#define SEQ(f, from, ...) do { static const frame_t w_[] = { __VA_ARGS__ }; \
	seq_eq(f, from, w_, (int)(sizeof(w_) / sizeof(w_[0])), __LINE__); } while (0)

static void test_pure(void)
{
	CHECK(fd6818_job_freq_word(446000000u) == 44600000u);
	CHECK(fd6818_job_freq_word(446000004u) == 44600000u);
	CHECK(fd6818_job_freq_word(446000005u) == 44600001u);

	// The superhet plan at the 300 MHz split, and the LO's sub-band for it
	superhet_rx_plan_t p;
	superhet_rx_plan(446000000u, 38850000u, FD6818_JOB_PLAN_SPLIT_HZ, NULL, &p);	// UHF: low-side LO
	CHECK(p.lo_hz == 407150000u && !p.lo_above && fd6818_job_lo_subband(p.lo_hz, p.lo_above) == 0);
	superhet_rx_plan(400000000u, 38850000u, FD6818_JOB_PLAN_SPLIT_HZ, NULL, &p);	// 361.15 MHz is still at least 300
	CHECK(p.lo_hz == 361150000u && fd6818_job_lo_subband(p.lo_hz, p.lo_above) == 0);
	superhet_rx_plan(146520000u, 38850000u, FD6818_JOB_PLAN_SPLIT_HZ, NULL, &p);	// VHF: high-side LO
	CHECK(p.lo_hz == 185370000u && p.lo_above && fd6818_job_lo_subband(p.lo_hz, p.lo_above) == 2);
	superhet_rx_plan(120000000u, 38850000u, FD6818_JOB_PLAN_SPLIT_HZ, NULL, &p);	// LO below 160 MHz
	CHECK(p.lo_hz == 158850000u && fd6818_job_lo_subband(p.lo_hz, p.lo_above) == 3);
	superhet_rx_plan(338849999u, 38850000u, FD6818_JOB_PLAN_SPLIT_HZ, NULL, &p);	// just under the 300 MHz rule
	CHECK(p.lo_hz == 377699999u && fd6818_job_lo_subband(p.lo_hz, p.lo_above) == 2);

	CHECK(fd6818_job_tx_subband(446000000u) == 0);
	CHECK(fd6818_job_tx_subband(400000000u) == 0);
	CHECK(fd6818_job_tx_subband(399999999u) == 2);
	CHECK(fd6818_job_tx_subband(222000000u) == 2);
	CHECK(fd6818_job_tx_subband(146520000u) == 3);

	CHECK(fd6818_job_ctcss_detect(625) == 0x22A8);
	CHECK(fd6818_job_ctcss_detect(670) == 0x22A8);
	CHECK(fd6818_job_ctcss_detect(693) == 0x2328);
	CHECK(fd6818_job_ctcss_detect(700) == 0x2328);	// not in the set: the next tone up
	CHECK(fd6818_job_ctcss_detect(1000) == 0x2316);
	CHECK(fd6818_job_ctcss_detect(1567) == 0x23E8);
	CHECK(fd6818_job_ctcss_detect(2541) == 0x2667);
	CHECK(fd6818_job_ctcss_detect(2600) == 0x200A);	// above the set: the catch-all

	CHECK(fd6818_job_drive_word(446000000u, false, 0x40) == 0x3980);
	CHECK(fd6818_job_drive_word(446000000u, true, 0x40) == 0x3880);
	CHECK(fd6818_job_drive_word(446000000u, false, 0x90) == 0x3820);	// drive << 1 carries: one step down
	CHECK(fd6818_job_drive_word(222000000u, false, 0x10) == 0x3820);
	CHECK(fd6818_job_drive_word(146520000u, false, 0x10) == 0x3720);
	CHECK(fd6818_job_drive_word(146520000u, true, 0x10) == 0x3620);

	CHECK(bk48xx_rssi_dbm(0x46) == -125);
	CHECK(bk48xx_rssi_dbm(0x140) == 0);
	CHECK(bk48xx_rssi_dbm(0xFE80) == -96);		// only bits 8:0
}

static void test_init(void)
{
	fake_t f;
	fd6818_job_t c;

	fake_init(&f);
	delays_ms = 0;
	fd6818_job_attach(&c, &f.bus, true);
	fd6818_job_init_lo(&c);
	SEQ(&f, 0,
	    { 0x7F, 0 }, { 0x00, 0x8000 }, { 0x00, 0 },
	    { 0x30, 0x5FE0 }, { 0x34, 0x086F }, { 0x35, 0xF708 }, { 0x40, 0 }, { 0x1B, 0x8200 }, { 0x1F, 0x3EC8 },
	    { 0x7F, 1 }, { 0x16, 0x9AE8 }, { 0x7F, 0 }, { 0x40, 0 },
	    { 0x3C, 0x1000 }, { 0x3D, 0x9D8A }, { 0x1A, 0xEF50 }, { 0x2A, 0x22F2 },	// sub-band 0, the LO's 0x1A
	    { 0x38, 0xF2B4 }, { 0x39, 0x0297 },					// 435.125 MHz
	    { 0x03, 0xBDF1 }, { 0x04, 0 }, { 0x04, 0x0300 }, { 0x03, 0 },
	    { 0x28, 0x0005 }, { 0x28, 0x0022 });
	CHECK(delays_ms == 40);
	CHECK(c.subband == 0);

	fake_init(&f);
	delays_ms = 0;
	fd6818_job_attach(&c, &f.bus, false);
	fd6818_job_init_trx(&c, 0x0001, 0x26AC);
	SEQ(&f, 0,
	    { 0x03, 0 }, { 0x7F, 0 }, { 0x00, 0x8000 }, { 0x00, 0 },
	    { 0x10, 0x0038 }, { 0x18, 0x4125 }, { 0x26, 0 }, { 0x27, 0 }, { 0x25, 0x0001 },
	    { 0x1F, 0x0EF8 }, { 0x30, 0x5FE0 }, { 0x34, 0x086F }, { 0x35, 0xF208 }, { 0x40, 0x39D0 }, { 0x49, 0x26AC },
	    { 0x4B, 0x2442 }, { 0x50, 0x073C }, { 0x77, 0x88EF }, { 0x7B, 0xC3A8 }, { 0x7D, 0x4200 },
	    { 0x10, 0x0038 }, { 0x11, 0x031A }, { 0x11, 0x025A }, { 0x12, 0x035B }, { 0x13, 0x0396 }, { 0x49, 0x26AC },
	    { 0x7F, 1 }, { 0x10, 0x8308 }, { 0x15, 0xC9A7 }, { 0x17, 0x0AA8 }, { 0x18, 0x0A18 }, { 0x19, 0x7900 },
	    { 0x1A, 0x0728 }, { 0x1D, 0x39FD }, { 0x35, 0x100F }, { 0x7F, 0 },
	    { 0x7F, 1 }, { 0x1B, 0x0004 }, { 0x1C, 0x04D7 }, { 0x1D, 0x39FD }, { 0x27, 0x091B }, { 0x36, 0x9D08 },
	    { 0x21, 0xC8F7 }, { 0x22, 0x2136 }, { 0x2A, 0x8537 }, { 0x2B, 0x3B20 }, { 0x7F, 0 },
	    { 0x3C, 0x1000 }, { 0x3D, 0x9D8A }, { 0x1A, 0x1F50 }, { 0x2A, 0x22F2 },	// the transceiver's 0x1A
	    { 0x38, 0xF2B4 }, { 0x39, 0x0297 },
	    { 0x03, 0xBDF1 }, { 0x04, 0x0044 }, { 0x04, 0x0344 }, { 0x03, 0 },
	    { 0x28, 0x0005 },
	    { 0x04, 0x0302 }, { 0x09, 0x0000 }, { 0x09, 0x105B }, { 0x09, 0x205F }, { 0x09, 0x3056 }, { 0x09, 0x4061 },
	    { 0x09, 0x5054 }, { 0x09, 0x604C }, { 0x09, 0x7067 }, { 0x09, 0x807B }, { 0x09, 0x9076 },
	    { 0x7F, 1 }, { 0x11, 0x06FF }, { 0x14, 0x8C29 }, { 0x7F, 0 });
	CHECK(delays_ms == 20);
	CHECK(f.reads == 1);
	CHECK(c.gpio == 0x0001);
}

static void test_tune_gpio(void)
{
	fake_t f;
	fd6818_job_t c;
	fake_init(&f);
	fd6818_job_attach(&c, &f.bus, false);

	fd6818_job_tune(&c, FD6818_JOB_SUBBAND_IF, 38850000u);
	SEQ(&f, 0, { 0x3C, 0x1007 }, { 0x3D, 0x6276 }, { 0x1A, 0x1F22 }, { 0x2A, 0xC2F2 }, { 0x38, 0x47C8 }, { 0x39, 0x003B });
	int n = f.n;
	fd6818_job_tune(&c, FD6818_JOB_SUBBAND_IF, 38850000u);	// the same sub-band: frequency only
	SEQ(&f, n, { 0x38, 0x47C8 }, { 0x39, 0x003B });
	n = f.n;
	fd6818_job_tune(&c, 3, 146520000u);
	SEQ(&f, n, { 0x3C, 0x1001 }, { 0x3D, 0xD89E }, { 0x1A, 0x1F28 }, { 0x2A, 0xA2F2 }, { 0x38, 0x9260 }, { 0x39, 0x00DF });
	n = f.n;
	fd6818_job_tune(&c, FD6818_SUBBANDS, 146520000u);	// out of range: no sub-band write
	CHECK(f.n == n + 2);

	n = f.n;
	fd6818_job_gpio(&c, 0x00D8, 0x0018);
	SEQ(&f, n, { 0x25, 0x0018 });
	n = f.n;
	fd6818_job_gpio(&c, 0x00D8, 0x0018);		// unchanged: no write
	CHECK(f.n == n);
	fd6818_job_gpio(&c, 0x0020, 0x0020);
	fd6818_job_gpio(&c, 0x0020, 0);
	SEQ(&f, n, { 0x25, 0x0038 }, { 0x25, 0x0018 });
}

static void test_paths(void)
{
	fake_t f;
	fd6818_job_t c;
	fake_init(&f);
	fd6818_job_attach(&c, &f.bus, false);

	fd6818_job_path(&c, false, false, true, 0x26AC);	// RX, 25 kHz
	SEQ(&f, 0,
	    { 0x10, 0x0038 }, { 0x11, 0x031A }, { 0x11, 0x025A }, { 0x12, 0x035B }, { 0x13, 0x0396 }, { 0x49, 0x26AC },
	    { 0x7F, 1 }, { 0x1B, 0x0004 }, { 0x1C, 0x04D7 }, { 0x1D, 0x39FD }, { 0x27, 0x091B }, { 0x36, 0x9D08 },
	    { 0x21, 0xC8F7 }, { 0x22, 0x2136 }, { 0x2A, 0x8537 }, { 0x2B, 0x3B20 }, { 0x7F, 0 },
	    { 0x44, 0x43EC }, { 0x4B, 0x7EB7 }, { 0x73, 0x564A }, { 0x7E, 0x342E });
	int n = f.n;
	fd6818_job_path(&c, true, false, false, 0x26AC);	// TX, 12.5 kHz
	CHECK(f.regs[0x36] == 0x1D08 && f.regs[0x73] == 0x464A);
	n = f.n;
	fd6818_job_path(&c, false, true, false, 0x26AC);	// DMR
	CHECK(f.regs[0x36] == 0x1D59 && f.regs[0x44] == 0x53EC && f.regs[0x7E] == 0x361E && f.regs[0x1B] == 0x07FF);
	// page 1 0x1D: the analog value in DMR receive (beeps at the analog path's level), the digital one in DMR transmit
	CHECK(f.regs[0x1D] == 0x39FD);
	fd6818_job_path(&c, true, true, false, 0x26AC);
	CHECK(f.regs[0x1D] == 0x29A1);
	fd6818_job_path(&c, false, true, false, 0x26AC);
	CHECK(f.regs[0x13] == 0x0375 && f.regs[0x73] == 0x4E8A);	// the digital values without a second receiver
	(void)n;

	n = f.n;
	fd6818_job_rx_setup(&c, false, false);
	SEQ(&f, n,
	    { 0x53, 0x57DD }, { 0x23, 0x8F87 }, { 0x3A, 0x0040 }, { 0x43, 0x6009 },
	    { 0x7F, 1 }, { 0x16, 0x04EE }, { 0x18, 0x0A18 }, { 0x7F, 0 },
	    { 0x04, 0x0302 }, { 0x7F, 1 }, { 0x25, 0xC02A }, { 0x26, 0x169C }, { 0x28, 0xECD8 }, { 0x29, 0x0AC9 },
	    { 0x30, 0x8B0B }, { 0x31, 0x35C0 }, { 0x7F, 0 }, { 0x50, 0x073C }, { 0x53, 0x57DD });
	// Digital: the wide channel filter, and 0x18 / page 1 0x17 as the digital TX sets them
	n = f.n;
	fd6818_job_rx_setup(&c, true, true);
	SEQ(&f, n,
	    { 0x18, 0x4125 }, { 0x7F, 1 }, { 0x17, 0x0AA8 }, { 0x7F, 0 }, { 0x53, 0x97DD }, { 0x23, 0x8F85 },
	    { 0x3A, 0x0040 }, { 0x43, 0x6E09 },
	    { 0x7F, 1 }, { 0x16, 0x04EE }, { 0x18, 0x0A18 }, { 0x7F, 0 },
	    { 0x04, 0x0302 }, { 0x7F, 1 }, { 0x25, 0xC02A }, { 0x26, 0x169C }, { 0x28, 0xECD8 }, { 0x29, 0x0AC9 },
	    { 0x30, 0x8B0B }, { 0x31, 0x35C0 }, { 0x7F, 0 }, { 0x50, 0x073C }, { 0x53, 0x57DD });
	n = f.n;
	fd6818_job_gain(&c, 0x52);
	SEQ(&f, n, { 0x4F, 0x7E2B }, { 0x78, 0x52FF });

	n = f.n;
	fd6818_job_rx_on(&c, false, false);
	SEQ(&f, n, { 0x34, 0x086F }, { 0x35, 0xF208 }, { 0x47, 0x6140 }, { 0x03, 0xBFF5 });
	// DMR: the demodulator out, inverted where the LO is above the signal
	n = f.n;
	fd6818_job_rx_on(&c, true, false);
	SEQ(&f, n, { 0x34, 0x086F }, { 0x35, 0xF208 }, { 0x47, 0x4840 }, { 0x03, 0xBFF5 });
	fd6818_job_rx_on(&c, true, true);
	CHECK(f.regs[0x47] == 0x6840);
	// A beep in receive: the tone generator to the AF output at half the transmit word (it sounds at twice the word's
	// frequency with the receiver on), then the receive output back
	n = f.n;
	fd6818_job_beep(&c, 1000, 0x7F, fd6818_job_af_rx(true, true));
	// On a digital channel page 1 0x1B takes the analog value for the beep and the digital one back after it
	SEQ(&f, n, { 0x7F, 1 }, { 0x1B, 0x0004 }, { 0x7F, 0 }, { 0x71, 0x0A14 }, { 0x70, 0xFF00 }, { 0x47, 0x6341 },
	    { 0x03, 0xBFF7 });
	n = f.n;
	fd6818_job_beep(&c, 0, 0, fd6818_job_af_rx(true, true));
	SEQ(&f, n, { 0x70, 0 }, { 0x7F, 1 }, { 0x1B, 0x07FF }, { 0x7F, 0 }, { 0x47, 0x6840 }, { 0x03, 0xBFF5 });
	// On an analog channel nothing but the tone and the output
	n = f.n;
	fd6818_job_beep(&c, 1000, 0x7F, fd6818_job_af_rx(false, true));
	SEQ(&f, n, { 0x71, 0x0A14 }, { 0x70, 0xFF00 }, { 0x47, 0x6341 }, { 0x03, 0xBFF7 });
	n = f.n;
	fd6818_job_beep(&c, 0, 0, fd6818_job_af_rx(false, true));
	SEQ(&f, n, { 0x70, 0 }, { 0x47, 0x6140 }, { 0x03, 0xBFF5 });
	CHECK(fd6818_job_af_rx(false, false) == 0x6140 && fd6818_job_af_rx(true, false) == 0x4840);
	n = f.n;
	fd6818_job_tx_on(&c, false);
	SEQ(&f, n, { 0x47, 0x6140 }, { 0x03, 0xC1FE });
	// Digital: the AF DAC on and the receive output word kept, so the baseband's input keeps its level
	f.regs[0x47] = 0x6840;
	n = f.n;
	fd6818_job_tx_on(&c, true);
	SEQ(&f, n, { 0x03, 0xC3FE });
	CHECK(f.regs[0x47] == 0x6840);
	n = f.n;
	fd6818_job_lo_on(&c);
	SEQ(&f, n, { 0x03, 0 }, { 0x03, 0xC1FE });

	n = f.n;
	fd6818_job_fm_tx(&c, 146520000u);
	SEQ(&f, n,
	    { 0x7F, 1 }, { 0x17, 0x03B8 }, { 0x19, 0x7800 }, { 0x22, 0x1B00 }, { 0x1B, 0x0004 }, { 0x27, 0x88D3 },
	    { 0x1E, 0x4494 }, { 0x1F, 0xC1F3 }, { 0x20, 0x22A7 }, { 0x23, 0xD124 }, { 0x24, 0x087F }, { 0x7F, 0 },
	    { 0x3A, 0x0040 }, { 0x43, 0x6009 }, { 0x28, 0x0018 });
	fd6818_job_fm_tx(&c, 446000000u);
	CHECK(f.regs[0x28] == 0x0009);

	// DMR TX: the digital order (output stage, 0x18, page 1 0x17, tone off, drive off), nothing of the FM set
	f.regs[0x51] = 0x90C5;
	n = f.n;
	fd6818_job_dmr_tx(&c, 146520000u);
	SEQ(&f, n,
	    { 0x28, 0x0018 }, { 0x3A, 0x0040 }, { 0x18, 0x4125 }, { 0x7F, 1 }, { 0x17, 0x0AA8 }, { 0x7F, 0 }, { 0x51, 0x1050 },
	    { 0x52, 0x028A }, { 0x40, 0x0000 }, { 0x51, 0x1000 });
	fd6818_job_dmr_tx(&c, 446000000u);
	CHECK(f.regs[0x28] == 0x0009 && f.regs[0x40] == 0);
}

static void test_tones(void)
{
	fake_t f;
	fd6818_job_t c;
	fake_init(&f);
	fd6818_job_attach(&c, &f.bus, false);

	uint16_t w100 = subaudio_ctcss_word(1000, false);
	CHECK(w100 == 2064);		// 100.0 Hz x 20.64888, truncated
	fd6818_job_rx_tone(&c, FD6818_TONE_CTCSS, 1000);
	SEQ(&f, 0, { 0x52, 0x2316 }, { 0x07, 2064 }, { 0x07, 0x2470 }, { 0x51, 0x90C5 });

	int n = f.n;
	fd6818_job_rx_tone(&c, FD6818_TONE_DCS, 023);	// word 0x763813
	SEQ(&f, n, { 0x08, 0x0813 }, { 0x08, 0x8763 }, { 0x07, 0x0AD7 }, { 0x07, 0x2AD7 }, { 0x51, 0x80B0 }, { 0x52, 0x028A });
	n = f.n;
	fd6818_job_rx_tone(&c, FD6818_TONE_DCS_INV, 023);	// the normal word: the chip flags the inverted match itself
	SEQ(&f, n, { 0x08, 0x0813 }, { 0x08, 0x8763 }, { 0x07, 0x0AD7 }, { 0x07, 0x2AD7 }, { 0x51, 0x80B0 }, { 0x52, 0x028A });
	n = f.n;
	fd6818_job_rx_tone(&c, FD6818_TONE_NONE, 0);
	SEQ(&f, n, { 0x51, 0x1050 }, { 0x52, 0x028A });

	n = f.n;
	fd6818_job_tx_tone(&c, FD6818_TONE_CTCSS, 1000, 0x45, 0x30);
	SEQ(&f, n, { 0x07, 2064 }, { 0x07, 2064 | 0x2000 }, { 0x51, 0x90C5 }, { 0x52, 0x028A });
	n = f.n;
	fd6818_job_tx_tone(&c, FD6818_TONE_DCS, 023, 0x45, 0xB0);	// the level is 7 bits
	SEQ(&f, n, { 0x08, 0x0813 }, { 0x08, 0x8763 }, { 0x07, 0x0AD7 }, { 0x07, 0x2AD7 }, { 0x51, 0x80B0 }, { 0x52, 0x028A });
	n = f.n;
	fd6818_job_tx_tone(&c, FD6818_TONE_NONE, 0, 0x45, 0x30);
	SEQ(&f, n, { 0x07, 0x0473 }, { 0x07, 0x2473 }, { 0x51, 0x1050 }, { 0x52, 0x028A });

	// Drive: 0x40, then 0x51's low 7 bits replaced, read-modify-write
	f.regs[0x51] = 0x90C5;
	n = f.n;
	int reads = f.reads;
	fd6818_job_tx_drive(&c, 446000000u, false, 0x40, 0x12);
	CHECK(f.reads == reads + 1);
	CHECK(f.n - n == 13);
	CHECK(f.log[f.n - 2].reg == 0x40 && f.log[f.n - 2].val == 0x3980);
	CHECK(f.log[f.n - 1].reg == 0x51 && f.log[f.n - 1].val == 0x9092);
	n = f.n;
	fd6818_job_tx_drive_off(&c);
	SEQ(&f, n, { 0x40, 0 }, { 0x51, 0x9080 });
}

// FM TX tones: the 1750 Hz burst's sequence and the DTMF set-up, then the microphone again
static void test_tx_tones(void)
{
	CHECK(fd6818_job_tone_word(1750) == 0x2346);	// 18060 / 2: 10.32 x Hz, halved
	CHECK(fd6818_job_tone_word(1000) == 5160);
	CHECK(fd6818_job_tone_word(2100) == 10836);
	CHECK(fd6818_job_tone_word(1) == 5);		// 10.32 truncates to 10

	CHECK(fd6818_job_drive_raw(0x3900, 0x32, false) == 0x3964);
	CHECK(fd6818_job_drive_raw(0x3900, 0x32, true) == 0x3864);
	CHECK(fd6818_job_drive_raw(0x3900, 0xB4, false) == 0x3868);	// level << 1 carries: one step down
	CHECK(fd6818_job_drive_raw(0x3900, 0xB4, true) == 0x3768);
	CHECK(fd6818_job_line_drive_word(446000000u, false, 0xC2) == 0x3884);	// carry: one step down from 0x3900
	CHECK(fd6818_job_line_drive_word(446000000u, true, 0xC2) == 0x3784);
	CHECK(fd6818_job_line_drive_word(300000000u, false, 0xC4) == 0x3788);	// "above 300 MHz", not "at least"
	CHECK(fd6818_job_line_drive_word(222000000u, false, 0xC4) == 0x3788);
	CHECK(fd6818_job_line_drive_word(200000000u, false, 0x92) == 0x3624);
	CHECK(fd6818_job_line_drive_word(146520000u, false, 0x92) == 0x3624);
	CHECK(fd6818_job_line_drive_word(146520000u, true, 0x92) == 0x3524);
	CHECK(fd6818_job_line_drive_word(446000000u, false, 0x40) == 0x3980);
	CHECK(fd6818_job_line_drive_word(222000000u, false, 0x40) == 0x3880);
	CHECK(fd6818_job_line_drive_word(146520000u, true, 0x40) == 0x3680);

	fake_t f;
	fd6818_job_t c;
	fake_init(&f);
	fd6818_job_attach(&c, &f.bus, false);

	// The burst: page 1 0x19, the tone drive, page 1 0x1B = 5, then the generator off, the tone word and on
	fd6818_job_tx_aux(&c, false, 0x3964);
	fd6818_job_tone_start(&c, 1750);
	SEQ(&f, 0,
	    { 0x7F, 1 }, { 0x19, 0x7800 }, { 0x7F, 0 }, { 0x40, 0x3964 }, { 0x7F, 1 }, { 0x1B, 0x0005 }, { 0x7F, 0 },
	    { 0x70, 0 }, { 0x71, 0x2346 }, { 0x70, 0xFF00 });
	// A new tone while one sounds (the roger beep's second step): a running generator keeps its tone until it goes
	// off, so the new word goes in with the generator off
	int n = f.n;
	fd6818_job_tone_start(&c, 900);
	SEQ(&f, n, { 0x70, 0 }, { 0x71, 0x1224 }, { 0x70, 0xFF00 });
	n = f.n;
	fd6818_job_tone_gen(&c, false);
	fd6818_job_tone_gen(&c, true);
	SEQ(&f, n, { 0x70, 0 }, { 0x70, 0xFF00 });

	// The microphone again: 0x1B, the microphone's level (0x18, page 1 0x17), the generator off, then the voice drive
	// with 0x51's level (read-modify-write)
	f.regs[0x51] = 0x90C5;
	n = f.n;
	int reads = f.reads;
	fd6818_job_tx_mic(&c, 0x3980, 0x12, FD6818_JOB_MIC_GAIN_DEFAULT, 0x37);
	SEQ(&f, n,
	    { 0x7F, 1 }, { 0x1B, 0x0004 }, { 0x7F, 0 }, { 0x18, 0x2125 }, { 0x7F, 1 }, { 0x17, 0x03B8 }, { 0x7F, 0 },
	    { 0x70, 0 }, { 0x40, 0x3980 }, { 0x51, 0x9092 });
	CHECK(f.reads == reads + 1);

	// The microphone's level: both fields masked to their width
	n = f.n;
	fd6818_job_mic_level(&c, 7, 0x15);
	SEQ(&f, n, { 0x18, 0x3925 }, { 0x7F, 1 }, { 0x17, 0x02A8 }, { 0x7F, 0 });
	n = f.n;
	fd6818_job_mic_level(&c, 2, 0xFF);
	SEQ(&f, n, { 0x18, 0x1125 }, { 0x7F, 1 }, { 0x17, 0x03F8 }, { 0x7F, 0 });
	n = f.n;
	fd6818_job_mic_level(&c, 15, 0x37);
	SEQ(&f, n, { 0x18, 0x7925 }, { 0x7F, 1 }, { 0x17, 0x03B8 }, { 0x7F, 0 });

	// The audio input pin (DTMF): 0x18 and page 1 0x17 bit 0 as well
	n = f.n;
	fd6818_job_tx_aux(&c, true, 0x3880);
	SEQ(&f, n,
	    { 0x7F, 1 }, { 0x19, 0x7800 }, { 0x7F, 0 }, { 0x18, 0x4125 }, { 0x7F, 1 }, { 0x17, 0x03B9 }, { 0x7F, 0 },
	    { 0x40, 0x3880 }, { 0x7F, 1 }, { 0x1B, 0x0005 }, { 0x7F, 0 });
}

static void test_status(void)
{
	fake_t f;
	fd6818_job_t c;
	fake_init(&f);
	fd6818_job_attach(&c, &f.bus, false);
	f.regs[0x0C] = 0x0002;
	f.regs[0x65] = 0xFF2A;
	f.regs[0x67] = 0xFE46;
	f.regs[0x60] = 0x0001;
	fd6818_job_status_t s;
	fd6818_job_status(&c, &s);
	CHECK(s.signal);
	CHECK(s.noise == 0x2A);
	CHECK(fd6818_job_noise(s.noise) == 0x2A + FD6818_JOB_NOISE_OFFSET && fd6818_job_noise(0xFF) == 0x7F + FD6818_JOB_NOISE_OFFSET);
	CHECK(s.rssi == 0x046);
	CHECK(s.tone_flags == 0x0001);
	CHECK(f.n == 0);		// reads only

	// The flags measured on a radio set for DCS 023: 023N heard, 023I heard, a wrong code, a carrier's start
	CHECK(fd6818_job_tone_heard(FD6818_TONE_DCS, 0x0500) && !fd6818_job_tone_heard(FD6818_TONE_DCS_INV, 0x0500));
	CHECK(fd6818_job_tone_heard(FD6818_TONE_DCS_INV, 0x0A00) && !fd6818_job_tone_heard(FD6818_TONE_DCS, 0x0A00));
	CHECK(!fd6818_job_tone_heard(FD6818_TONE_DCS, 0x0200) && !fd6818_job_tone_heard(FD6818_TONE_DCS, 0x0300));
	CHECK(!fd6818_job_tone_heard(FD6818_TONE_DCS, 0x0007) && !fd6818_job_tone_heard(FD6818_TONE_DCS_INV, 0x0007));
	CHECK(fd6818_job_tone_heard(FD6818_TONE_CTCSS, 0x0010 | FD6818_CTCSS_HEARD) && !fd6818_job_tone_heard(FD6818_TONE_CTCSS, 0x0500));
	CHECK(fd6818_job_tone_heard(FD6818_TONE_NONE, 0));
	// The LO above the signal: a normal code is flagged inverted and the other way round; below it, as sent. Only DCS
	CHECK(fd6818_job_tone_heard(fd6818_job_tone_heard_as(FD6818_TONE_DCS, true), 0x0A00) &&
	      !fd6818_job_tone_heard(fd6818_job_tone_heard_as(FD6818_TONE_DCS, true), 0x0500));
	CHECK(fd6818_job_tone_heard(fd6818_job_tone_heard_as(FD6818_TONE_DCS_INV, true), 0x0500));
	CHECK(fd6818_job_tone_heard(fd6818_job_tone_heard_as(FD6818_TONE_DCS, false), 0x0500) &&
	      !fd6818_job_tone_heard(fd6818_job_tone_heard_as(FD6818_TONE_DCS, false), 0x0A00));
	CHECK(fd6818_job_tone_heard_as(FD6818_TONE_CTCSS, true) == FD6818_TONE_CTCSS &&
	      fd6818_job_tone_heard_as(FD6818_TONE_NONE, true) == FD6818_TONE_NONE);
	f.regs[0x0C] = 0x0001;
	fd6818_job_status(&c, &s);
	CHECK(!s.signal);
}

// The output register from another task while the chip is on page 1 (between a page-1 block's writes): page 0's
// 0x25 is written, then page 1 again; on page 0 the one write
static void test_gpio_page(void)
{
	fake_t f;
	fd6818_job_t c;

	fake_init(&f);
	fd6818_job_attach(&c, &f.bus, false);
	c.io.page = 1;
	fd6818_job_gpio(&c, 0x0004, 0x0004);
	CHECK(f.n == 3 && f.log[0].reg == FD6818_REG_PAGE && f.log[0].val == 0 && f.log[1].reg == FD6818_REG_GPIO_OUT &&
	      f.log[1].val == 0x0004 && f.log[2].reg == FD6818_REG_PAGE && f.log[2].val == 1 && c.io.page == 1);
	fake_init(&f);
	fd6818_job_attach(&c, &f.bus, false);
	fd6818_job_gpio(&c, 0x0004, 0x0004);
	fd6818_job_gpio(&c, 0x0004, 0x0004);	// unchanged: nothing
	CHECK(f.n == 1 && f.log[0].reg == FD6818_REG_GPIO_OUT);
}

// fd6818_job_reg (the debug link's CHIP_REG): the page it needs, then the page the driver had; a GPIO write keeps the shadow
static void test_reg(void)
{
	fake_t f;
	fd6818_job_t c;
	fake_init(&f);
	fd6818_job_attach(&c, &f.bus, false);

	int n = f.n;
	CHECK(fd6818_job_reg(&c, 0, 0x3A, 0x00E0, true) == 0x00E0);	// page 0 as selected: no page writes
	SEQ(&f, n, { 0x3A, 0x00E0 });
	n = f.n;
	int reads = f.reads;
	CHECK(fd6818_job_reg(&c, 1, 0x17, 0, false) == f.regs[0x17]);
	SEQ(&f, n, { FD6818_REG_PAGE, 1 }, { FD6818_REG_PAGE, 0 });
	CHECK(f.reads == reads + 1);
	CHECK(c.io.page == 0);

	n = f.n;
	fd6818_job_reg(&c, 0, FD6818_REG_GPIO_OUT, 0x0018, true);
	fd6818_job_gpio(&c, 0x0018, 0x0018);	// the shadow follows the write: no write
	CHECK(f.n == n + 1);
}

// --- Jobs: each writes exactly what the board's step-by-step sequence wrote before the jobs ---

static bool same_log(const fake_t *a, const fake_t *b)
{
	if (a->n != b->n) {
		printf("  job wrote %d frames, the steps %d\n", a->n, b->n);
		return false;
	}
	for (int i = 0; i < a->n; i++) {
		if (a->log[i].reg != b->log[i].reg || a->log[i].val != b->log[i].val) {
			printf("  frame %d: job 0x%02X=0x%04X, steps 0x%02X=0x%04X\n", i, a->log[i].reg, a->log[i].val,
			       b->log[i].reg, b->log[i].val);
			return false;
		}
	}
	return true;
}

#define R49_TEST	0x0E3Cu

// Two transceivers set up alike, one for the job, one for the steps
static void pair(fake_t *fa, fd6818_job_t *a, fake_t *fb, fd6818_job_t *b, bool lo)
{
	fake_init(fa);
	fake_init(fb);
	fd6818_job_attach(a, &fa->bus, lo);
	fd6818_job_attach(b, &fb->bus, lo);
	if (!lo) {
		fd6818_job_init_trx(a, 0x0011, R49_TEST);
		fd6818_job_init_trx(b, 0x0011, R49_TEST);
	}
	fa->n = fb->n = 0;
}

static void test_jobs(void)
{
	static fake_t fa, fb;
	fd6818_job_t a, b;

	// Receive: analog CTCSS narrow, analog DCS wide, DMR below and above the split (the AF polarity)
	static const struct { uint32_t hz; superhet_tone_t tone; uint16_t value; bool digital, wide; uint8_t gain; } rx[] = {
		{ 446000000u, SUPERHET_TONE_CTCSS, 1000, false, false, 0x52 },
		{ 146520000u, SUPERHET_TONE_DCS_INV, 0x13, false, true, 0x60 },
		{ 146520000u, SUPERHET_TONE_NONE, 0, true, false, 0x48 },
		{ 461462500u, SUPERHET_TONE_NONE, 0, true, true, 0x70 },
	};
	for (size_t i = 0; i < sizeof(rx) / sizeof(rx[0]); i++) {
		pair(&fa, &a, &fb, &b, false);
		superhet_rx_plan_t p;
		superhet_rx_plan(rx[i].hz, 38850000u, FD6818_JOB_PLAN_SPLIT_HZ, NULL, &p);
		superhet_rx_t r = { 38850000u, rx[i].tone, rx[i].value, rx[i].digital, rx[i].wide, p.lo_above, rx[i].gain };
		fd6818_job_rx_run(&a, &r);
		fd6818_job_tune(&b, FD6818_JOB_SUBBAND_IF, 38850000u);
		fd6818_job_path(&b, false, rx[i].digital, rx[i].wide, R49_TEST);
		fd6818_job_rx_setup(&b, rx[i].digital, rx[i].wide);
		fd6818_job_tone_gen(&b, false);
		fd6818_job_rx_tone(&b, rx[i].digital ? FD6818_TONE_NONE : (fd6818_tone_t)rx[i].tone, rx[i].value);
		fd6818_job_gain(&b, rx[i].gain);
		fd6818_job_out(&b, FD6818_JOB_OUT_RX);
		fd6818_job_rx_on(&b, rx[i].digital, rx[i].hz < 300000000u);
		CHECK(same_log(&fa, &fb));
		CHECK(fa.regs[0x3A] == (rx[i].wide && !rx[i].digital ? 0x00E0 : 0x0040));	// wide FM only, not wide DMR
	}
	// A 25 kHz FM receive, then a DMR or an FM key-up on the same chip (dual watch): 0x3A is back at the transmit value
	for (int digital = 0; digital < 2; digital++) {
		pair(&fa, &a, &fb, &b, false);
		superhet_rx_t r = { 38850000u, SUPERHET_TONE_NONE, 0, false, true, false, 0x52 };
		fd6818_job_rx_run(&a, &r);
		CHECK(fa.regs[0x3A] == 0x00E0);
		superhet_tx_t t = { 446000000u, 446000037u, SUPERHET_TONE_NONE, 0, digital != 0, true, 0, 0, 0, 0, 0 };
		fd6818_job_tx_run(&a, &t);
		CHECK(fa.regs[0x3A] == 0x0040);
	}
	// The board's IF values: the sub-band, 0x13 analog and digital
	for (int digital = 0; digital < 2; digital++) {
		pair(&fa, &a, &fb, &b, false);
		fd6818_job_if_set(&a, 6, 0x0376, 0x0374);
		superhet_rx_t r = { 49950000u, SUPERHET_TONE_NONE, 0, digital != 0, false, false, 0x52 };
		fd6818_job_rx_run(&a, &r);
		CHECK(a.subband == 6 && fa.regs[0x13] == (digital ? 0x0374 : 0x0376) && fa.regs[0x49] == R49_TEST);
	}

	// Local oscillator: both sides of the plan
	static const uint32_t lo_hz[] = { 407150000u, 185370000u };
	for (size_t i = 0; i < 2; i++) {
		pair(&fa, &a, &fb, &b, true);
		uint8_t sb = fd6818_job_lo_subband(lo_hz[i], i == 1);
		fd6818_job_lo_run(&a, sb, lo_hz[i]);
		fd6818_job_tune(&b, sb, lo_hz[i]);
		fd6818_job_out(&b, FD6818_JOB_OUT_LO);
		fd6818_job_lo_on(&b);
		CHECK(same_log(&fa, &fb));
	}

	// FM transmit with each tone kind and bandwidth, VHF and UHF; then DMR
	static const struct { uint32_t hz; superhet_tone_t tone; uint16_t value; bool wide; } fm[] = {
		{ 446000000u, SUPERHET_TONE_NONE, 0, false },
		{ 146520000u, SUPERHET_TONE_CTCSS, 885, true },
		{ 461462500u, SUPERHET_TONE_DCS, 0x23, false },
		{ 223700000u, SUPERHET_TONE_DCS_INV, 0x13, true },
	};
	for (size_t i = 0; i < sizeof(fm) / sizeof(fm[0]); i++) {
		pair(&fa, &a, &fb, &b, false);
		superhet_tx_t t = { fm[i].hz, fm[i].hz + 37u, fm[i].tone, fm[i].value, false, fm[i].wide, 0x41, 0x2C, 0x33,
				    FD6818_JOB_MIC_GAIN_DEFAULT, 0x1E };
		fd6818_job_tx_run(&a, &t);
		bool dcs = fm[i].tone == SUPERHET_TONE_DCS || fm[i].tone == SUPERHET_TONE_DCS_INV;
		CHECK(superhet_tx_level(&t) == (dcs ? 0x33 : 0x2C));
		fd6818_job_tune(&b, fd6818_job_tx_subband(fm[i].hz), fm[i].hz + 37u);
		fd6818_job_path(&b, true, false, fm[i].wide, R49_TEST);
		fd6818_job_fm_tx(&b, fm[i].hz);
		fd6818_job_mic_level(&b, FD6818_JOB_MIC_GAIN_DEFAULT, 0x1E);
		fd6818_job_tone_gen(&b, false);
		fd6818_job_tx_tone(&b, (fd6818_tone_t)fm[i].tone, fm[i].value, 0x2C, 0x33);
		fd6818_job_tx_drive(&b, fm[i].hz, fm[i].wide, 0x41, dcs ? 0x33 : 0x2C);
		fd6818_job_tx_on(&b, false);
		CHECK(same_log(&fa, &fb));
	}
	pair(&fa, &a, &fb, &b, false);
	superhet_tx_t d = { 446000000u, 446000037u, SUPERHET_TONE_NONE, 0, true, true, 0, 0, 0, 0, 0 };
	fd6818_job_tx_run(&a, &d);
	fd6818_job_tune(&b, fd6818_job_tx_subband(446000000u), 446000037u);
	fd6818_job_path(&b, true, true, true, R49_TEST);
	fd6818_job_dmr_tx(&b, 446000000u);
	fd6818_job_tx_on(&b, true);
	CHECK(same_log(&fa, &fb));
}

int main(void)
{
	test_pure();
	test_init();
	test_tune_gpio();
	test_paths();
	test_tones();
	test_tx_tones();
	test_status();
	test_gpio_page();
	test_reg();
	test_jobs();

	if (failures) {
		printf("fd6818JobTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("fd6818JobTest: all passed\n");
	return 0;
}
