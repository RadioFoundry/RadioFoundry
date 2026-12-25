// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The MD-380's receive tap (disc_md380.c): its interrupt and reader run on stand-in registers. Every sample keeps its
// time through a lost half, a full ring and a restart, and the signal's sign follows the band's mixer
#include <stdio.h>
#include <string.h>
#include "../disc_md380.c"

static int failures, checks;

#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

DMA_TypeDef fake_dma2;
DMA_Stream_TypeDef fake_stream2;
ADC_TypeDef fake_adc2;
TIM_TypeDef fake_tim2;
RCC_TypeDef fake_rcc;
uint32_t fake_primask, fake_mask_count;
GPIO_TypeDef fake_port[3];

#define HALF_US		4000u
#define STEP_US		125u

static uint32_t clock_us;
static bool powered, refuse;

uint32_t hrc_glue_air_now_us(void) { return clock_us; }
void hal_delay_us(uint32_t us) { (void)us; }
bool md380_disc_power(bool on)
{
	powered = on && !refuse;
	return !refuse;
}

// The interrupt with these halves finished, the DMA now in the first half or the second
static void irq(uint32_t flags, bool dma_in_second)
{
	fake_dma2.LISR = flags | 1u << 5;	// another stream's flag is not ours to clear
	fake_dma2.LIFCR = 0;
	fake_stream2.NDTR = dma_in_second ? HALF_SCANS * PINS : 2u * HALF_SCANS * PINS;
	DMA2_Stream2_IRQHandler();
	CHECK(fake_dma2.LIFCR == flags);	// only what was read: a half that ends meanwhile still interrupts
}

static bool next_second;
static void half(void)
{
	irq(next_second ? DMA_LISR_TCIF2 : DMA_LISR_HTIF2, !next_second);
	next_second = !next_second;
}

// Both flags at once: the older half is gone, the younger one is taken
static void late_half(void)
{
	irq(DMA_LISR_TCIF2 | DMA_LISR_HTIF2, next_second);
}

static void fill(int pc3, int pa2)
{
	for (uint32_t i = 0; i < 2u * HALF_SCANS; i++) {
		raw[i * PINS] = (uint16_t)(MID + pc3);
		raw[i * PINS + 1u] = (uint16_t)(MID + pa2);
	}
}

static uint32_t start(void)
{
	rx_stop();
	fill(0, 0);
	next_second = false;
	CHECK(rx_start() && powered);
	return rx_time_us();
}

static int16_t buf[RING];

// The clock enables share registers with other tasks' clocks: written with interrupts off, those bits kept
static void test_clocks(void)
{
	rx_stop();
	fake_rcc.APB1ENR = 1u << 18;
	fake_rcc.APB2ENR = 1u << 8;
	uint32_t n = fake_mask_count;
	(void)start();
	CHECK(fake_mask_count == n + 1 && fake_primask == 0);
	CHECK(fake_rcc.APB1ENR == (1u << 18 | RCC_APB1ENR_TIM2EN) && fake_rcc.APB2ENR == (1u << 8 | RCC_APB2ENR_ADC2EN));
	rx_stop();
	CHECK(fake_mask_count == n + 2 && fake_primask == 0 && fake_rcc.APB2ENR == 1u << 8);
}

static void test_order(void)
{
	uint32_t t0 = start();

	CHECK(rx_read(buf, RING) == 0);
	half();
	half();
	CHECK(rx_time_us() == t0 && rx_read(buf, 40) == 40);
	CHECK(rx_time_us() == t0 + 40 * STEP_US && rx_read(buf, RING) == 24);
	CHECK(rx_time_us() == t0 + 2 * HALF_US && rx_read(buf, RING) == 0);
	irq(DMA_LISR_TEIF2, false);		// no half finished: nothing made
	CHECK(rx_read(buf, RING) == 0);
}

static void test_lost_half(void)
{
	uint32_t t0 = start();

	half();
	CHECK(rx_read(buf, 8) == 8);
	late_half();		// the second half lost, the first one after it whole
	// What was left before the hole goes with it, and the time is the first sample's after it
	CHECK(rx_time_us() == t0 + 2 * HALF_US);
	CHECK(rx_read(buf, RING) == HALF_OUT && rx_time_us() == t0 + 3 * HALF_US);
	next_second = true;
	half();
	CHECK(rx_time_us() == t0 + 3 * HALF_US);
	next_second = false;
	late_half();		// between the time and the read: nothing under a stale time
	CHECK(rx_read(buf, RING) == 0);
	CHECK(rx_time_us() == t0 + 5 * HALF_US && rx_read(buf, RING) == HALF_OUT);
	late_half();		// two holes before the reader comes
	late_half();
	CHECK(rx_time_us() == t0 + 9 * HALF_US && rx_read(buf, RING) == HALF_OUT);
	CHECK(rx_time_us() == t0 + 10 * HALF_US);
}

// Which half a late interrupt takes: the one the DMA isn't in, whichever that is
static void test_late_half_choice(void)
{
	for (int in_second = 0; in_second <= 1; in_second++) {
		(void)start();
		for (uint32_t i = 0; i < 2u * HALF_SCANS; i++) {
			raw[i * PINS + 1u] = (uint16_t)(MID + (i < HALF_SCANS ? 200 : -200));
		}
		irq(DMA_LISR_TCIF2 | DMA_LISR_HTIF2, in_second != 0);
		(void)rx_time_us();
		CHECK(rx_read(buf, RING) == HALF_OUT);
		int up = in_second ? 1 : -1;	// the first half is the high one
		CHECK((RFOUNDRY_BAND_VHF ? -up : up) * buf[HALF_OUT - 1u] > 100);
	}
}

static void test_slow_reader(void)
{
	uint32_t t0 = start();

	for (int i = 0; i < 40; i++) {
		half();
	}
	uint32_t t = rx_time_us();
	uint16_t n = rx_read(buf, RING);
	CHECK(n > 0 && n <= RING && t == t0 + 40 * HALF_US - n * STEP_US);
	CHECK(rx_time_us() == t0 + 40 * HALF_US);
}

static void test_restart(void)
{
	(void)start();
	half();
	late_half();
	clock_us += 1000000;
	fake_adc2.SR = ADC_SR_OVR;
	CHECK(rx_read(buf, RING) == 0 && fake_adc2.SR == 0);
	next_second = false;
	uint32_t t0 = rx_time_us();
	CHECK(t0 == clock_us - DISC_DELAY_US - LOOK * 1000000u / SCAN_HZ);
	half();
	CHECK(rx_time_us() == t0 && rx_read(buf, RING) == HALF_OUT);
	fake_stream2.CR &= ~DMA_SxCR_EN;	// a transfer error stops the stream alone
	clock_us += 1000000;
	CHECK(rx_read(buf, RING) == 0 && (fake_stream2.CR & DMA_SxCR_EN));
	CHECK(rx_time_us() == t0 + 1000000);
	next_second = false;
	half();
	rx_stop();
	CHECK(rx_read(buf, RING) == 0);		// what was left at the stop
	CHECK(!powered && !(fake_stream2.CR & DMA_SxCR_EN));
	refuse = true;
	CHECK(!rx_start());
	refuse = false;
}

// A carrier off to one side holds the low pin off its middle: at UHF up is above the carrier, at VHF the mixer is on
// the other side of the signal
static void test_sign(void)
{
	for (int dir = -1; dir <= 1; dir += 2) {
		(void)start();
		fill(0, dir * 200);
		for (int i = 0; i < 4; i++) {
			half();
		}
		uint16_t n = rx_read(buf, RING);
		CHECK(n == 4 * HALF_OUT);
		CHECK((RFOUNDRY_BAND_VHF ? -dir : dir) * buf[n - 1] > 100);
	}
}

int main(void)
{
	clock_us = 50000;
	test_clocks();
	test_order();
	test_lost_half();
	test_late_half_choice();
	test_slow_reader();
	test_restart();
	test_sign();
	printf("md380DiscTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
