// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 FM receive readers' board hooks (platform/hrc7000/fm_rx_audio.c): listen runs for the first reader of
// any kind, the APRS hook only for the APRS decoder, so a host audio stream alone leaves the receive filters as they
// are (docs/spec/aprs.md 5.3). The test includes fm_rx_audio.c with the platform and RTOS calls stubbed.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define PLATFORM_HRC7000_H
#define HRC_DMR_GLUE_H
#define CONFIG_APRS_RX 1
#define CONFIG_DMR 1
#define HRC_RAMFUNC
#define HRC_HEAP_FM_RX 0x10000u

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static void *pvPortMalloc(size_t n) { return malloc(n); }
static void vPortFree(void *p) { free(p); }
static unsigned hrc_irq_save(void) { return 0; }
static void hrc_irq_restore(unsigned s) { (void)s; }
static void (*fm_half)(void);
static bool hrc_dmr_fm_rx_hook(void (*fn)(void)) { fm_half = fn; return true; }
static void hrc_barrier(void) {}

#include "../../platform/hrc7000/fm_rx_audio.c"

// The modem calls the file makes, none of which this test looks at
void hrc7000_fm_rx_audio_irq(hrc7000_t *m, bool on) { (void)m; (void)on; }
void hrc7000_fm_rx(hrc7000_t *d, bool wide) { (void)d; (void)wide; }
void hrc7000_audio_bits(hrc7000_t *d, uint32_t set, uint32_t clear) { (void)d; (void)set; (void)clear; }

static int listen_on, aprs_on, listen_calls, aprs_calls;
static void listen(bool on) { listen_on = on; listen_calls++; }
static void aprs(bool on) { aprs_on = on; aprs_calls++; }

int main(void)
{
	static hrc7000_t m;
	hrc_fm_rx_attach(&m);
	hrc_fm_rx_listen_hook(listen);
	hrc_fm_rx_aprs_hook(aprs);

	// A host stream alone: the route, not the APRS set
	CHECK(hrc_fm_rx_use(HRC_FM_RX_STREAM, true));
	CHECK(listen_on && listen_calls == 1 && aprs_calls == 0);
	CHECK(hrc_fm_rx_use(HRC_FM_RX_STREAM, false));
	CHECK(!listen_on && listen_calls == 2 && aprs_calls == 0);

	// APRS: both, the APRS set after its reader runs and after it stops
	CHECK(hrc_fm_rx_afsk_start());
	CHECK(listen_on && aprs_on && aprs_calls == 1);
	hrc_fm_rx_afsk_stop();
	CHECK(!listen_on && !aprs_on && aprs_calls == 2);

	// APRS beside a stream: the APRS set follows APRS, the route the last reader
	CHECK(hrc_fm_rx_use(HRC_FM_RX_STREAM, true));
	CHECK(hrc_fm_rx_afsk_start());
	CHECK(aprs_on && aprs_calls == 3);
	hrc_fm_rx_afsk_stop();
	CHECK(!aprs_on && aprs_calls == 4 && listen_on);
	CHECK(hrc_fm_rx_use(HRC_FM_RX_STREAM, false));
	CHECK(!listen_on && aprs_calls == 4);

	printf("fmRxHooksTest: %d failures\n", failures);
	return failures != 0;
}
