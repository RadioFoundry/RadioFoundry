// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The sample tap's codes (drivers/audio/sample_tap): sample_tap_code against the formulas the boards used before the
// tap was shared, over every 16-bit sample, so moving a board onto the tap leaves its levels as they were. A PWM duty
// (128 + s x gain / 2^23 in Q15 gain, within 1..255) and a DAC code (center + s x gain / 2^15, within 0..4095)
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "audio/sample_tap/sample_tap.h"
#include "audio/tone_synth/tone_synth.h"

static int failures, checks;

static void check(int ok, const char *what, int32_t s, int32_t gain, int got, int want)
{
	checks++;
	if (!ok) {
		if (failures++ < 10) {
			printf("FAIL %s: s %d gain %d: %d, want %d\n", what, (int)s, (int)gain, got, want);
		}
	}
}

// The PWM duty a Q15 gain gave: 1/256 duty steps a sample unit
static int pwm_old(int32_t s, int32_t gain_q15)
{
	int32_t d = 128 + (((s * gain_q15 >> 15) + 128) >> 8);
	return d < 1 ? 1 : d > 255 ? 255 : d;
}

// The DAC code a Q15 gain gave
static int dac_old(int32_t s, int32_t center, int32_t gain_q15)
{
	int32_t c = center + (int32_t)(((int64_t)s * gain_q15 + (1 << 14)) >> 15);
	return c < 0 ? 0 : c > 4095 ? 4095 : c;
}

// --- The ring by DMA (sample_tap_ring_*): a simulated circular DMA that takes a code a tick and calls the half
// interrupt at each half, and a writer that does what sample_tap.c's dma_put does. The codes count up from 1, so
// the order of what plays shows every replay, skip or gap ---
#define SIM_LEN		64u
static struct {
	uint16_t mem[SIM_LEN];
	sample_tap_ring_t r;
	uint32_t taken;		// the DMA's codes taken since its start
	bool on, tx_on;
	uint16_t out;		// the output's code
	uint16_t next;		// the writer's next code
} sim;

static void sim_tick(void)
{
	if (!sim.on) {
		return;			// the output holds
	}
	sim.out = sim.mem[sim.taken % SIM_LEN];
	sim.taken++;
	if (sim.taken % (SIM_LEN / 2u) == 0u && sample_tap_ring_half(&sim.r, (uint16_t)(sim.taken % SIM_LEN))) {
		sim.on = false;
	}
}

static uint16_t sim_put(uint16_t n)
{
	bool restart = sim.tx_on && !sim.on, moving = sim.on;

	if (restart) {
		sample_tap_ring_init(&sim.r, SIM_LEN);
		sim.taken = 0;
	}
	uint32_t done = moving ? sample_tap_ring_done(&sim.r, (uint16_t)(sim.taken % SIM_LEN)) : 0u;
	uint16_t room = sample_tap_ring_room(&sim.r, done, moving);

	if (n > room) {
		n = room;
	}
	for (uint16_t k = 0; k < n; k++) {
		sim.mem[(sim.r.w + k) % SIM_LEN] = sim.next++;
	}
	sim.r.w += n;
	sample_tap_ring_hold(&sim.r, sim.mem, true, done, 0u);
	if (restart) {
		sim.on = true;
	}
	return n;
}

// Ticks with the writer putting chunk codes every period ticks while ahead is below keep, absent for ticks
// [gap_from, gap_to). What plays: each code the next new one or the hold code (0), or (stopped) the output held. No
// code plays twice or is skipped. Returns the codes played
static uint32_t sim_run(uint32_t ticks, uint16_t chunk, uint32_t period, uint32_t keep, uint32_t gap_from,
			uint32_t gap_to, const char *what)
{
	uint16_t want = (uint16_t)(sim.out + 1u);	// the next new code expected
	uint32_t played = 0;
	bool bad = false;

	for (uint32_t t = 0; t < ticks; t++) {
		if (t % period == 0u && (t < gap_from || t >= gap_to)) {
			uint32_t ahead = sim.on ? sim.r.w - sample_tap_ring_done(&sim.r, (uint16_t)(sim.taken % SIM_LEN)) : 0u;
			if (ahead < keep) {
				sim_put(chunk);
			}
		}
		uint16_t before = sim.out;
		bool was_on = sim.on;
		sim_tick();
		if (!was_on) {
			bad |= sim.out != before;
			continue;
		}
		played++;
		if (sim.out == want) {
			want++;
		} else if (sim.out != 0u) {
			bad = true;	// not the hold code (0) or the next code: a replay or a skip
		}
	}
	check(!bad, what, (int32_t)want, chunk, sim.out, want);
	return played;
}

static void test_ring_dma(void)
{
	memset(&sim, 0, sizeof(sim));
	sim.next = 1;
	sample_tap_ring_init(&sim.r, SIM_LEN);
	// Written ahead before the start (as the air tap does), then the start: the ring from its first code
	sim_put(40);
	check(sim.r.w == 40 && sim.r.fill == SIM_LEN - 1u, "ring start fill", 0, 0, (int)sim.r.fill, SIM_LEN - 1);
	sim.tx_on = sim.on = true;
	// Kept ahead: every code once, in order, over many laps
	sim_run(2000, 5, 4, 40, 0, 0, "ring steady");
	check(sim.on, "ring steady runs", 0, 0, sim.on, 1);
	// The writer gone for less than the ring: what it wrote, then the hold code, then the next codes in order (the
	// writer moved on to the DMA). No old code replayed
	sim_run(400, 5, 4, 40, 100, 160, "ring short gap");
	check(sim.on, "ring short gap runs", 0, 0, sim.on, 1);
	// Gone for longer: the DMA stops, the output holds; the next write starts the ring over
	sim_run(600, 5, 4, 40, 100, 300, "ring long gap");
	check(sim.on, "ring long gap restarts", 0, 0, sim.on, 1);
	// Not one put: the ring stops within a ring, holding a recent code
	sim_run(200, 5, 4, 40, 0, 200, "ring writer gone");
	check(!sim.on && sim.out == 0u, "ring stops holding", 0, 0, sim.out, 0);

	// The DMA's count from a stale base: the same within a lap
	sample_tap_ring_t r;
	sample_tap_ring_init(&r, 64);
	r.base = 128;
	check(sample_tap_ring_done(&r, 40) == 168, "ring done", 40, 0, (int)sample_tap_ring_done(&r, 40), 168);
	r.base = 160;
	check(sample_tap_ring_done(&r, 40) == 168, "ring done stale", 40, 0, (int)sample_tap_ring_done(&r, 40), 168);
	check(sample_tap_ring_done(&r, 10) == 202, "ring done wrap", 10, 0, (int)sample_tap_ring_done(&r, 10), 202);
	// A writer the DMA passed moves to LEAD codes past it; one ahead keeps its place, with room up to the code before
	r.w = 150;
	check(sample_tap_ring_room(&r, 168, true) == 63 - SAMPLE_TAP_RING_LEAD && r.w == 168 + SAMPLE_TAP_RING_LEAD,
	      "ring resync", 150, 0, (int)r.w, 168 + SAMPLE_TAP_RING_LEAD);
	r.w = 200;
	check(sample_tap_ring_room(&r, 168, true) == 31 && r.w == 200, "ring room", 200, 0, (int)r.w, 200);
	// Stopped (before the start): no move
	r.w = 2;
	check(sample_tap_ring_room(&r, 0, false) == 61 && r.w == 2, "ring room stopped", 2, 0, (int)r.w, 2);
	// Bytes: the hold code fills to the code before the DMA's, from the end of the last fill; written codes stay
	uint8_t b[16];
	memset(b, 0xAA, sizeof(b));
	sample_tap_ring_init(&r, 16);
	r.w = 3;
	sample_tap_ring_hold(&r, b, false, 0, 0x7F);
	check(b[2] == 0xAA && b[3] == 0x7F && b[14] == 0x7F && b[15] == 0xAA && r.fill == 15, "ring hold bytes", 0, 0, b[14], 0x7F);
	b[3] = b[4] = 0x11;
	r.w = 9;
	sample_tap_ring_hold(&r, b, false, 4, 0x7F);	// fills only 15..18 (15, 0, 1, 2)
	check(b[3] == 0x11 && b[15] == 0x7F && b[2] == 0x7F && r.fill == 19, "ring hold more", 0, 0, b[2], 0x7F);
}

int main(void)
{
	static const int32_t pwm_gains[] = {1, 4150, 16384, 32768, 65535};
	static const int32_t dac_gains[] = {1, 972, 4096, 32768, 98304};

	for (unsigned g = 0; g < sizeof pwm_gains / sizeof pwm_gains[0]; g++) {
		sample_tap_out_t o = {.reg = NULL, .min = 1, .max = 255, .center = 128, .gain = pwm_gains[g] * 2};
		for (int32_t s = -32768; s <= 32767; s++) {
			int got = sample_tap_code(&o, s), want = pwm_old(s, pwm_gains[g]);
			check(got == want, "pwm", s, pwm_gains[g], got, want);
		}
	}
	for (unsigned g = 0; g < sizeof dac_gains / sizeof dac_gains[0]; g++) {
		sample_tap_out_t o = {.reg = NULL, .min = 0, .max = 4095, .center = 0x763, .gain = dac_gains[g] * 512};
		for (int32_t s = -32768; s <= 32767; s++) {
			int got = sample_tap_code(&o, s), want = dac_old(s, 0x763, dac_gains[g]);
			check(got == want, "dac", s, dac_gains[g], got, want);
		}
	}
	// The tones (sample_tap_tones): DTMF's pair at peaks 39 and 63 through the same output gives the duty the board's
	// own handler wrote (128 plus the two sines), and the board's rate (core clock / 4592) gives back its period of 4592
	// clocks at 120 MHz, so the tone steps are the same
	{
		sample_tap_out_t t = {.reg = NULL, .min = 1, .max = 255, .center = 128, .gain = 1 << 16};
		for (uint32_t p = 0; p < 65536u; p += 7u) {
			uint16_t lo = (uint16_t)p, hi = (uint16_t)(p * 3u + 11u);
			int32_t sum = tone_sine(lo, 39) + tone_sine(hi, 63);
			int got = sample_tap_code(&t, sum * 256), want = 128 + sum;
			check(got == want, "dtmf", (int32_t)p, 1 << 16, got, want);
		}
		uint32_t clk = 120000000u, hz = clk / 4592u;
		check(clk / hz == 4592u, "dtmf period", (int32_t)hz, 0, (int)(clk / hz), 4592);
	}
	// AFSK: a sample unit of 256 a duty step (Q24 gain 2^16) puts tone_synth's duty back as it was
	sample_tap_out_t o = {.reg = NULL, .min = 1, .max = 255, .center = 128, .gain = 1 << 16};
	for (int32_t d = 1; d <= 255; d++) {
		int got = sample_tap_code(&o, (d - 128) * 256);
		check(got == d, "afsk", (d - 128) * 256, 1 << 16, got, d);
	}
	// The DMA's readings averaged into the ring: four to a sample, rounded, across the buffer's wrap, a part of four
	// left for the next call, and a late call that takes both halves
	{
		uint16_t dma[16], pcm_buf[64], at = 0, n;
		adc_pcm_t ring;
		adc_pcm_init(&ring, pcm_buf, 64, 12, 2048);
		for (int i = 0; i < 16; i++) {
			dma[i] = (uint16_t)(100 * i);
		}
		n = sample_tap_average(dma, 16, &at, 10, 4, &ring);	// readings 0..9: two samples, 8 and 9 wait
		check(n == 2 && at == 8, "average count", 10, 4, n, 2);
		check(pcm_buf[0] == 150 && pcm_buf[1] == 550, "average value", 0, 4, pcm_buf[1], 550);
		dma[15] = 1501;					// 1200 + 1300 + 1400 + 1501 = 5401: rounds to 1350
		n = sample_tap_average(dma, 16, &at, 2, 4, &ring);	// 10 more, through the wrap: 8..15, then 0..1 wait
		check(n == 2 && at == 0, "average wrap", 2, 4, n, 2);
		check(pcm_buf[2] == 950 && pcm_buf[3] == 1350, "average round", 1501, 4, pcm_buf[3], 1350);
		n = sample_tap_average(dma, 16, &at, 0, 1, &ring);	// at == to: nothing
		check(n == 0, "average none", 0, 1, n, 0);
	}
	test_ring_dma();
	printf("sampleTapTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
