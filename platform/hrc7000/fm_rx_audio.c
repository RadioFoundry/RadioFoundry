// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 FM receive audio (fm_rx_audio.h, modem-hrc7000.md 8.5). In FM the modem writes its demodulated audio into
// two 256-sample halves of its RX RAM in turn and raises system interrupt bit 14 as each fills (every 32 ms). The DMR
// glue owns that interrupt and calls half_ready for the bit; it copies the half into the ring. Each reader has its own
// tail: the radio task polls for APRS every 25 ms, the audio task takes a 20 ms block, so the ring holds four halves
// (128 ms) for a late one. A half that would overrun the slowest reader is dropped. The ring comes from the RTOS heap
// only while a reader runs: static RAM is short on these radios.
#include "config.h"
#if CONFIG_APRS_RX
#include "fm_rx_audio.h"
#include "dmr_glue.h"
#include "platform.h"
#include "FreeRTOS.h"

#define RING_HALVES	4u
#define RING		(RING_HALVES * HRC7000_FM_RX_SAMPLES)	// samples, a power of two
_Static_assert(RING * sizeof(int16_t) <= HRC_HEAP_FM_RX, "the heap is sized for the ring (FreeRTOSConfig.h)");

static hrc7000_t *modem;
static int16_t *ring;
static volatile uint16_t head;				// free running, in samples: the interrupt moves it
static volatile uint16_t tail[HRC_FM_RX_READERS];	// each reader moves its own
static volatile uint8_t readers;			// bit per running reader
static volatile uint32_t halves, dropped;
static void (*listen_fn)(bool on);
static void (*aprs_fn)(bool on);

static HRC_RAMFUNC void half_ready(void)
{
	for (uint32_t r = 0; r < HRC_FM_RX_READERS; r++) {
		if ((readers & (1u << r)) != 0 && (uint16_t)(head - tail[r]) > RING - HRC7000_FM_RX_SAMPLES) {
			dropped++;	// a reader hasn't read: keep what is there, lose this half
			return;
		}
	}
	if (hrc7000_fm_rx_audio(modem, &ring[head & (RING - 1u)]) != 0) {
		head = (uint16_t)(head + HRC7000_FM_RX_SAMPLES);
		halves++;
	}
}

void hrc_fm_rx_attach(hrc7000_t *m)
{
	modem = m;
}

static bool start(void)
{
	if (!CONFIG_DMR || modem == NULL) {	// without DMR nothing feeds the ring, and the heap isn't sized for it
		return false;
	}
	ring = pvPortMalloc(RING * sizeof(int16_t));
	if (ring == NULL) {
		return false;
	}
	head = 0;
	if (!hrc_dmr_fm_rx_hook(half_ready)) {
		vPortFree(ring);
		ring = NULL;
		return false;
	}
	hrc7000_fm_rx_audio_irq(modem, true);
	return true;
}

static void stop(void)
{
	hrc7000_fm_rx_audio_irq(modem, false);
	hrc_dmr_fm_rx_hook(NULL);	// after this the interrupt no longer touches the ring
	vPortFree(ring);
	ring = NULL;
}

bool hrc_fm_rx_use(hrc_fm_rx_reader_t r, bool on)
{
	uint8_t bit = (uint8_t)(1u << r);
	if (on == ((readers & bit) != 0)) {
		return true;
	}
	if (on) {
		if (readers == 0) {
			if (listen_fn != NULL) {
				listen_fn(true);
			}
			if (!start()) {
				if (listen_fn != NULL) {
					listen_fn(false);
				}
				return false;
			}
		}
		uint32_t s = hrc_irq_save();
		tail[r] = head;		// from the next half on
		readers = (uint8_t)(readers | bit);
		hrc_irq_restore(s);
		return true;
	}
	uint32_t s = hrc_irq_save();
	readers = (uint8_t)(readers & ~bit);
	hrc_irq_restore(s);
	if (readers == 0) {
		stop();
		if (listen_fn != NULL) {
			listen_fn(false);
		}
	}
	return true;
}

uint16_t hrc_fm_rx_avail(hrc_fm_rx_reader_t r)
{
	return (readers & (1u << r)) != 0 ? (uint16_t)(head - tail[r]) : 0u;
}

uint16_t hrc_fm_rx_read_by(hrc_fm_rx_reader_t r, int16_t *buf, uint16_t max)
{
	if ((readers & (1u << r)) == 0) {
		return 0;
	}
	uint16_t t = tail[r], n = (uint16_t)(head - t);
	if (n > max) {
		n = max;
	}
	for (uint16_t i = 0; i < n; i++) {
		buf[i] = ring[(uint16_t)(t + i) & (RING - 1u)];
	}
	hrc_barrier();
	tail[r] = (uint16_t)(t + n);
	return n;
}

uint16_t hrc_fm_rx_read(int16_t *buf, uint16_t max)
{
	return hrc_fm_rx_read_by(HRC_FM_RX_APRS, buf, max);
}

void hrc_fm_rx_stats(uint32_t *h, uint32_t *d)
{
	*h = halves;
	*d = dropped;
}

void hrc_fm_rx_play(bool on)
{
	if (modem == NULL) {
		return;
	}
	uint32_t s = hrc_irq_save();	// the AUDIO_CONTROL shadow is shared with the audio task
	hrc7000_audio_bits(modem, on ? C7_AUDIO_FM_PLAY : 0, on ? 0 : C7_AUDIO_FM_PLAY);
	hrc_irq_restore(s);
}

void hrc_fm_rx_copy(bool on, bool wide)
{
	if (modem == NULL) {
		return;
	}
	uint32_t s = hrc_irq_save();	// the AUDIO_CONTROL shadow is shared with the audio task
	if (on) {
		hrc7000_fm_rx(modem, wide);
	}
	hrc7000_audio_bits(modem, 0, C7_AUDIO_FM_PLAY);
	hrc_irq_restore(s);
}

void hrc_fm_rx_listen_hook(void (*listen)(bool on))
{
	listen_fn = listen;
}

void hrc_fm_rx_aprs_hook(void (*aprs_rx)(bool on))
{
	aprs_fn = aprs_rx;
}

bool hrc_fm_rx_afsk_start(void)
{
	if (!hrc_fm_rx_use(HRC_FM_RX_APRS, true)) {
		return false;
	}
	if (aprs_fn != NULL) {
		aprs_fn(true);
	}
	return true;
}

void hrc_fm_rx_afsk_stop(void)
{
	hrc_fm_rx_use(HRC_FM_RX_APRS, false);
	if (aprs_fn != NULL) {
		aprs_fn(false);
	}
}
#endif
