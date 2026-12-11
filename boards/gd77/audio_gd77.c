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
// While the FM copy holds the chip (YSF, NXDN, D-STAR) the chip is in FM mode and its line out plays no I2S PCM
// (gotchas.md 1.14). The speaker blocks then also go into a ring, which a feeder task keeps the chip's 64-sample (8 ms)
// prompt tone FIFO filled from, as on the STM32 radios (platform/stm32f4/hrc/i2s_pcm.c). Both run on the chip's clock.
// The copy's interrupt reads 512 bytes with interrupts masked every 32 ms: at the port's 1.5 MHz (bus_gd77.c) that is
// 3 ms, less than the FIFO still holds when its next 32 samples are due
//
// Unverified: the pins (hardware-gd77.md 11), and which slot the codec fills with the microphone.
#include "gd77.h"
#include "config.h"

#if CONFIG_BEEP || CONFIG_DMR	// the PCM stream's only users
#include <string.h>
#include "pcm_gd77.h"
#include "dmr_gd77.h"
#include "modem/hrc_common/pcm_ring.h"
#include "debuglink/dlog.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"

#define AUDIO_TASK_PRIORITY	5	// above the radio task: a late block is an audible gap
#if CONFIG_DMR
// The AMBE+2 codec runs on the callback stack and needs about 4 KiB (docs/spec/codec-gd77.md).
#define AUDIO_TASK_STACK	1280	// words
#else
#define AUDIO_TASK_STACK	640	// words for the beep callback
#endif
#define COPY_FIFO		(CONFIG_AIR || CONFIG_FM_FLAT)	// builds that receive through the FM copy
#define FIFO_TASK_PRIORITY	(configMAX_PRIORITIES - 1)	// a feeder below the audio task misses its 8 ms
#define FIFO_TASK_STACK		192	// words
#define FIFO_PRIME		(2u * GD77_PCM_BLOCK)	// in the ring before the first write: 40 ms in hand
#define FIFO_POLL_CHUNKS	((uint32_t)(HRC_PROMPT_DEPTH / HRC_PROMPT_CHUNK) + 1u)	// writes a poll at most
// The route stays up this long after the sound while the FIFO plays. The last blocks are still in the ring and the FIFO
// when the route is asked off (about 50 ms), and the amplifier pops when it goes off: overs and key beeps that follow
// each other closely share one pop. The line out is silent meanwhile
#define FIFO_HANG_BLOCKS	150u	// 3 s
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

#if COPY_FIFO
_Static_assert(PCM_RING_CHUNK == HRC_PROMPT_CHUNK, "the feeder moves a ring chunk a write");
_Static_assert(FIFO_PRIME + GD77_PCM_BLOCK <= PCM_RING_SAMPLES, "a block fits on top of the priming");
static pcm_ring_t ring;
static TaskHandle_t feeder;
static hrc_t *volatile fifo_chip;	// the chip whose FIFO plays the speaker blocks, NULL: none
static volatile bool fifo_spk;		// the PCM route is on: silence otherwise, as the FIFO goes past that switch
static volatile uint8_t fifo_hang;	// blocks until the route asked off goes off, 0: none waits
static volatile uint32_t fifo_chunks, fifo_gaps, fifo_full;	// stream_stats

// Writes page 3 only while the copy still holds this chip: back in DMR that page is the vocoder's. A chunk the ring
// hasn't got is a gap (silence written)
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
		for (uint32_t n = 0; n < FIFO_POLL_CHUNKS && primed && fifo_chip == chip && gd77_copy_chip() == chip
				     && hrc_prompt_room(chip); n++) {
			if (!pcm_ring_pop(&ring, buf)) {
				fifo_gaps++;
			}
			(void)hrc_prompt_write(chip, buf);
			fifo_chunks++;
		}
		vTaskDelay(1);
	}
}

// fifo_chip first: the feeder runs above any caller, and one let in between would write with the prompt bit clear
static void fifo_off(void)
{
	hrc_t *chip = fifo_chip;
	if (chip != NULL) {
		fifo_chip = NULL;
		(void)hrc_prompt_on(chip, false);
	}
}

// Once a block, in the audio task
static void fifo_follow(void)
{
	hrc_t *chip = gd77_copy_chip();
	if (chip == fifo_chip) {
		return;
	}
	if (fifo_chip != NULL) {
		fifo_off();
		vTaskDelay(2);	// the feeder sees it stopped before the ring is reset below
	}
	if (chip == NULL || !running) {
		return;
	}
	if (feeder == NULL &&
	    xTaskCreate(feeder_task, "fifo", FIFO_TASK_STACK, NULL, FIFO_TASK_PRIORITY, &feeder) != pdPASS) {
		feeder = NULL;
		static bool told;	// tried again each block; said once
		if (!told) {
			told = true;
			dlog("audio: no memory for the prompt FIFO, speaker silent in the FM copy");
		}
		return;
	}
	pcm_ring_reset(&ring);
	(void)hrc_prompt_on(chip, true);
	fifo_chip = chip;
	xTaskNotifyGive(feeder);
}

static void fifo_block(const int16_t *s)
{
	if (fifo_hang != 0 && (--fifo_hang == 0 || fifo_chip == NULL)) {	// at once when the copy ends (keyed, or FM)
		fifo_hang = 0;
		fifo_spk = false;
		gd77_speaker_pcm(false);
	}
	if (fifo_chip != NULL && !pcm_ring_push(&ring, fifo_spk ? s : NULL, GD77_PCM_BLOCK)) {
		fifo_full++;
	}
}
#else
static void fifo_off(void) {}
static void fifo_follow(void) {}
static void fifo_block(const int16_t *s) { (void)s; }
#endif

static void process(void)
{
	for (;;) {
		taskENTER_CRITICAL();
		int8_t b = gd77_pcm_mic_take(&pcm);
		taskEXIT_CRITICAL();
		if (b < 0 || !running) {
			return;
		}
		fifo_follow();
		memcpy(mic, pcm.mic[b], sizeof mic);	// the receive side writes the other block meanwhile
		audio_block_cb_t cb = block_cb;
		if (cb != NULL) {
			cb(mic, spk, block_ctx);
		} else {
			memset(spk, 0, sizeof spk);
		}
		fifo_block(spk);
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

static void speaker_pcm(bool on)
{
#if COPY_FIFO
	if (!on && running && fifo_spk && fifo_chip != NULL) {
		if (fifo_hang == 0) {
			fifo_hang = FIFO_HANG_BLOCKS;
		}
		return;
	}
	fifo_hang = 0;
	fifo_spk = on;
#endif
	gd77_speaker_pcm(on);
}

// Safe to call from the block callback itself (the audio task): streaming stops, the task stays for the next start()
static void stop(void)
{
	running = false;
	k22f_i2s_stop();
	block_cb = NULL;
#if COPY_FIFO
	if (fifo_hang != 0) {
		speaker_pcm(false);	// no block comes to end the hang
	}
#endif
	fifo_off();
}

void gd77_audio_stats(gd77_audio_stats_t *out)
{
	out->blocks = processed;
	out->dropped = pcm.dropped;
	out->underruns = pcm.underruns;
	out->i2s_errors = k22f_i2s_errors();
	out->running = running;
}

#if CONFIG_DEBUGLINK
static void stream_stats(audio_stream_stats_t *out)
{
	out->blocks = processed;
	out->late = pcm.underruns;
	out->dropped = pcm.dropped;
#if COPY_FIFO
	out->fifo_chunks = fifo_chunks;
	out->fifo_gaps = fifo_gaps;
	out->fifo_full = fifo_full;
#endif
}
#endif

const hal_audio_t gd77_audio = {
	.start = start, .stop = stop, .speaker_pcm = speaker_pcm,
#if CONFIG_DEBUGLINK
	.stream_stats = stream_stats,
#endif
};

#endif	// CONFIG_BEEP || CONFIG_DMR
