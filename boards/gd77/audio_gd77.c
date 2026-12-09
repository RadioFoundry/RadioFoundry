// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 PCM audio (hal_audio_t): I2S0 as a slave of the HR_C6000's codec, with one DMA ring each way
// (docs/spec/hardware-gd77.md 8). Beeps and DMR voice use it; FM receive audio doesn't (the HR_C6000 passes it to the
// line out itself).
//
// The codec drives a 512 kHz bit clock and an 8 kHz frame sync. platform/k22f/i2s.c runs the receiver on those clocks
// and the transmitter in step with it; DMA channel 0 fills rx_ring and channel 1 drains tx_ring, 320 halfwords
// (20 ms) each, with an interrupt every half (10 ms). The interrupt does the framing (pcm_gd77.c: slot 0 of the
// receive frames into 160-sample blocks, speaker samples into both transmit slots) and wakes the audio task once a
// microphone block is complete. The task runs the block callback, never the interrupt. One block of latency each way.
//
// In FM the codec's I2S PCM doesn't reach the line out (RR01). While a beep plays there (gd77_audio_prompt), every
// speaker block also goes into a ring that a feeder task keeps the HR_C6000's 64-sample prompt tone FIFO topped up from,
// polling every 1 ms as OpenGD77 does (sound.c). The I2S stream and the FIFO both run on the chip's clock, so they
// don't drift (platform/stm32f4/hrc/i2s_pcm.c does the same on the STM32 radios).
//
// Unverified: the pins (hardware-gd77.md 11), and which slot the codec fills with the microphone.
#include "gd77.h"
#include "config.h"

#if CONFIG_BEEP || CONFIG_DMR	// the PCM stream's only users
#include <string.h>
#include "pcm_gd77.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"
#include "modem/hrc_common/hrc.h"
#include "../../platform/stm32f4/hrc/pcm_ring.h"	// pure, no STM32 code

#define AUDIO_TASK_PRIORITY	5	// above the radio task: a late block is an audible gap
#define FIFO_TASK_PRIORITY	(configMAX_PRIORITIES - 1)	// above the audio task: an 8 ms FIFO
#define FIFO_TASK_STACK		176	// words
#define FIFO_PRIME		(2u * GD77_PCM_BLOCK)	// in the ring before the first write: 40 ms in hand
#define FIFO_POLL_CHUNKS	((uint32_t)(HRC_PROMPT_DEPTH / HRC_PROMPT_CHUNK) + 1u)
_Static_assert(GD77_PCM_BLOCK % PCM_RING_CHUNK == 0, "whole chunks per block");
_Static_assert(FIFO_PRIME + GD77_PCM_BLOCK <= PCM_RING_SAMPLES, "a block fits on top of the priming");
#define AUDIO_TASK_STACK	1280	// words: the vocoder in the callback needs about 4 KB (as stm32f4/hrc/i2s_pcm.c; 640 overflowed at the first DMR transmission on RR01)
#define CLOCK_WAIT_MS		25u	// a half interrupt comes every 10 ms once the codec clocks run

static int16_t rx_ring[GD77_I2S_RING_HALFWORDS] __attribute__((aligned(4)));
static int16_t tx_ring[GD77_I2S_RING_HALFWORDS] __attribute__((aligned(4)));
static gd77_pcm_t pcm;
static int16_t mic[GD77_PCM_BLOCK];
static int16_t spk[GD77_PCM_BLOCK];

static TaskHandle_t task;
static audio_block_cb_t block_cb;
static void *block_ctx;
static volatile bool running;
static volatile uint32_t halves;	// receive halves seen since the last start
static volatile uint32_t processed;	// blocks handed to the callback

static void dma_half(bool rx, bool second_half);

// --- Prompt tone FIFO (FM beeps) ---

static pcm_ring_t ring;
static TaskHandle_t feeder;
static hrc_t *volatile fifo_want;	// the radio's choice (gd77_audio_prompt)
static hrc_t *volatile fifo_chip;	// the one the feeder writes to, set by the audio task

void gd77_audio_prompt(hrc_t *chip)
{
	fifo_want = chip;
}

static void feeder_task(void *arg)
{
	(void)arg;
	int16_t buf[PCM_RING_CHUNK];
	bool primed = false;
	for (;;) {
		hrc_t *chip = fifo_chip;
		if (chip == NULL) {
			primed = false;
			ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
			continue;
		}
		if (!primed) {
			primed = pcm_ring_level(&ring) >= FIFO_PRIME;
		}
		for (uint32_t n = 0; n < FIFO_POLL_CHUNKS && primed && fifo_chip == chip && hrc_prompt_room(chip); n++) {
			(void)pcm_ring_pop(&ring, buf);	// a chunk the ring hasn't got plays as silence
			(void)hrc_prompt_write(chip, buf);
		}
		vTaskDelay(1);
	}
}

// Per block, from the audio task: the FIFO on or off as the radio wants it. fifo_chip first on the way off, so the
// feeder stops before the prompt bit clears
static void fifo_follow(void)
{
	hrc_t *want = fifo_want;
	if (want == fifo_chip) {
		return;
	}
	if (want != NULL && feeder == NULL &&
	    xTaskCreate(feeder_task, "fifo", FIFO_TASK_STACK, NULL, FIFO_TASK_PRIORITY, &feeder) != pdPASS) {
		feeder = NULL;
		return;
	}
	hrc_t *old = fifo_chip;
	if (old != NULL) {
		fifo_chip = NULL;
		vTaskDelay(2);	// the feeder sees it stopped before the ring is reset
		(void)hrc_prompt_on(old, false);
	}
	if (want != NULL) {
		pcm_ring_reset(&ring);
		(void)hrc_prompt_on(want, true);
		fifo_chip = want;
		xTaskNotifyGive(feeder);
	}
}

// The I2S frame: two 32-bit words, the 16-bit sample in the low half, MSB first, frame sync one bit early (I2S style)
static const k22f_i2s_stream_t stream = {
	.fmt = { .words = 2, .word_bits = 32, .first_bit = 15, .early_fs = true, .fs_active_low = false },
	.rx_ring = rx_ring,
	.tx_ring = tx_ring,
	.ring_samples = GD77_I2S_RING_HALFWORDS,
	.half = dma_half,
};

// DMA interrupt (priority 6, below the RTOS syscall level)
static void dma_half(bool rx, bool second_half)
{
	uint32_t off = second_half ? GD77_I2S_RING_HALFWORDS / 2u : 0u;
	if (!rx) {
		gd77_pcm_tx_half(&pcm, &tx_ring[off], GD77_I2S_HALF_FRAMES);
		return;
	}
	halves++;
	if (gd77_pcm_rx_half(&pcm, &rx_ring[off], GD77_I2S_HALF_FRAMES) && task != NULL) {
		BaseType_t woken = pdFALSE;
		vTaskNotifyGiveFromISR(task, &woken);
		portYIELD_FROM_ISR(woken);
	}
}

static void process(void)
{
	for (;;) {
		taskENTER_CRITICAL();
		int8_t b = gd77_pcm_mic_take(&pcm);
		taskEXIT_CRITICAL();
		if (b < 0 || !running) {
			return;
		}
		memcpy(mic, pcm.mic[b], sizeof mic);	// the receive side writes the other block meanwhile
		audio_block_cb_t cb = block_cb;
		if (cb != NULL) {
			cb(mic, spk, block_ctx);
		} else {
			memset(spk, 0, sizeof spk);
		}
		fifo_follow();
		if (fifo_chip != NULL) {
			(void)pcm_ring_push(&ring, spk, GD77_PCM_BLOCK);	// full: the block is dropped
		}
		taskENTER_CRITICAL();
		int8_t s = gd77_pcm_spk_slot(&pcm);
		taskEXIT_CRITICAL();
		if (s >= 0) {
			memcpy(pcm.spk[s], spk, sizeof spk);	// not sent until committed
			taskENTER_CRITICAL();
			gd77_pcm_spk_commit(&pcm);
			taskEXIT_CRITICAL();
		}
		processed++;
	}
}

static void audio_task(void *arg)
{
	(void)arg;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		process();
	}
}

// --- hal_audio_t ---

static bool start(audio_block_cb_t cb, void *ctx)
{
	if (task == NULL &&
	    xTaskCreate(audio_task, "audio", AUDIO_TASK_STACK, NULL, AUDIO_TASK_PRIORITY, &task) != pdPASS) {
		task = NULL;
		return false;
	}
	block_ctx = ctx;
	block_cb = cb;
	if (running) {
		return true;	// already streaming: just the new callback
	}
	gd77_pcm_reset(&pcm);
	memset(tx_ring, 0, sizeof tx_ring);
	halves = 0;
	running = true;
	if (k22f_i2s_start(&stream) != K22F_OK) {
		running = false;
		return false;
	}
	// No receive half within a few periods: the codec isn't clocking (powered down, or its I2S port is off)
	uint32_t t0 = hal_millis();
	while (halves == 0) {
		if ((uint32_t)(hal_millis() - t0) > CLOCK_WAIT_MS) {
			k22f_i2s_stop();
			running = false;
			return false;
		}
		hal_delay_ms(1);
	}
	return true;
}

// Safe to call from the block callback itself (the audio task): streaming stops, the task stays for the next start()
static void stop(void)
{
	if (fifo_chip != NULL) {
		hrc_t *old = fifo_chip;
		fifo_chip = NULL;
		(void)hrc_prompt_on(old, false);
	}
	running = false;
	k22f_i2s_stop();
	block_cb = NULL;
}

static void speaker_pcm(bool on)
{
	gd77_speaker_pcm(on);
}

void gd77_audio_stats(gd77_audio_stats_t *out)
{
	out->blocks = processed;
	out->dropped = pcm.dropped;
	out->underruns = pcm.underruns;
	out->i2s_errors = k22f_i2s_errors();
	out->running = running;
}

const hal_audio_t gd77_audio = { .start = start, .stop = stop, .speaker_pcm = speaker_pcm };

#endif	// CONFIG_BEEP || CONFIG_DMR
