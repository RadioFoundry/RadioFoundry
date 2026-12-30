// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// PCM audio over I2S to an HR_C6000 / HR_C5000 codec (hrc_pcm.h; docs/spec/hardware-dm1701.md 3.2, 4.4, 8,
// hardware-md380.md 6.2, hardware-md9600.md 4.3).
//
// The chip drives the I2S clocks. Philips standard, 16-bit data in 32-bit channels, 8 kHz, so every sample period has a
// left and a right halfword. Both directions run circular DMA over two 20 ms halves (the platform's, hrc_port.h); they
// share the bit clock and start together, so the receive stream's half / full interrupts pace both. The interrupt only
// wakes the audio task, which calls the block callback (never from the ISR) and fills the TX half that has just been
// sent, one block (20 ms) of latency.
//
// Channels: the microphone is taken from the left channel (unverified which one the chip fills); speaker samples are
// written to both.
//
// Mic level for VOX (CONFIG_VOX, hrc_pcm_mic_level): for a radio with no analog mic level tap, the level is
// measured on the same mic PCM (docs/spec/radio-features.md 3.4). The first call starts the I2S and its DMA without the
// stream (the meter); the DMA interrupt measures each half itself, so the audio task isn't woken for it. It reaches
// the meter through meter_irq, set by that first call, so a radio that never asks links none of it. Once nobody
// has asked for METER_IDLE_HALVES halves the interrupt hands the stop to the audio task, unless the stream runs. The
// stream and the meter share the I2S: each stops it only when the other isn't using it (hw_on). Their start and stop
// decisions run with the scheduler suspended, since VOX (the radio task) and the debug link ask from different tasks.
//
// The prompt FIFO (cfg->prompt_fifo, CONFIG_AIR or CONFIG_BEEP): in FM mode I2S PCM doesn't reach the chip's line out
// (modem-hrc6000.md 8). While the PCM route is on, with the FM copy holding the chip (a profile the correlator can't
// take, such as NXDN) or in FM receive (beeps; the board reports the chip, hrc_pcm_fm_chip), every speaker block
// also goes into a ring that a feeder task keeps the chip's 64-sample (8 ms) prompt FIFO topped up from. The I2S stream and the FIFO run
// on the chip's clock, so they never drift. The feeder runs at the top priority (with the RTOS timer task): the DMR
// glue's copy interrupt reads 512 bytes with interrupts masked every 32 ms, and a feeder below the audio task missed
// its turn there (8 ms gaps).
#include "hrc_pcm.h"

#if CONFIG_DMR	// the whole file: DMR only
#include <string.h>
#include "hrc_port.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"
#include "debuglink/dlog.h"
#include "dmr_glue.h"
#include "pcm_ring.h"
#if CONFIG_VOX
#include "audio/miclevel/miclevel.h"
#endif

#define AUDIO_TASK_PRIORITY	5	// above the radio task: a late block is an audible gap
#define AUDIO_TASK_STACK	1280	// words: the vocoder in the callback needs about 4 KB (stock_vocoder.c)
#define AUDIO_IRQ_PRIORITY	6	// numerically >= 4 for FreeRTOS API calls

#define HALF_WORDS		(AUDIO_BLOCK_SAMPLES * 2)	// one 20 ms block, left + right

// DMA buffers where the platform's DMA reaches them; a whole number of cache lines on a part with a data cache
static int16_t rx_buf[2 * HALF_WORDS] HRC_DMA_RAM __attribute__((aligned(HRC_DMA_ALIGN)));
static int16_t tx_buf[2 * HALF_WORDS] HRC_DMA_RAM __attribute__((aligned(HRC_DMA_ALIGN)));
_Static_assert(sizeof(rx_buf) / 2 % HRC_DMA_ALIGN == 0, "a half is a whole number of cache lines");
static int16_t mic[AUDIO_BLOCK_SAMPLES];
static int16_t spk[AUDIO_BLOCK_SAMPLES];

static TaskHandle_t task;
static audio_block_cb_t block_cb;
static void *block_ctx;
static volatile bool running;
static volatile uint8_t pending;	// bit 0: half 0 received, bit 1: half 1
static volatile uint32_t overruns;	// blocks the task did not get to in time
static volatile uint32_t blocks;	// blocks processed (one per 20 ms while streaming)
static volatile uint8_t spk_tail;	// blocks left that may still hold speaker audio (the DMA plays two halves behind the task)
static volatile uint32_t dropped;	// blocks skipped: both halves pending, the older one overwritten
static const hrc_pcm_cfg_t *cfg;
static volatile bool hw_on;		// the I2S and its DMA run (the stream, the meter or both)

#if CONFIG_VOX
#define METER_IDLE_HALVES	50u	// halves (1 s) without a mic_level() call: the meter stops
#define METER_RETRY_MS		1000u	// after the I2S found no clock: no new try for this long

static miclevel_t meter;
static volatile bool meter_on;
static volatile bool meter_stop;	// the interrupt asks the audio task to stop the I2S
static volatile uint8_t meter_idle;	// halves since the last mic_level() call
static uint32_t meter_fail_ms;		// when the last start found no clock, 0: none
static void (*volatile meter_irq)(uint8_t done, BaseType_t *woken);	// meter_halves, from the first mic_level() call
#endif

// The FIFO path: the FM copy (an air interface) and beeps in FM receive use it
#define I2S_FIFO	(CONFIG_AIR || CONFIG_BEEP)

#if I2S_FIFO
#define FIFO_TASK_PRIORITY	(configMAX_PRIORITIES - 1)
#define FIFO_TASK_STACK		176	// words: 704 B, the stack check's 336 deepest with the port overhead and the 128 B margin
_Static_assert(AUDIO_BLOCK_SAMPLES % PCM_RING_CHUNK == 0, "a block is whole chunks");
_Static_assert(PCM_RING_CHUNK == HRC_PROMPT_CHUNK, "a ring chunk is one FIFO write");
static pcm_ring_t ring_store RFOUNDRY_CPU_RAM;	// CPU only: the audio task fills it, the feeder empties it
static pcm_ring_t *const ring = &ring_store;
static TaskHandle_t feeder;
static hrc_t *volatile fifo_chip;	// the chip whose FIFO the speaker blocks go to, NULL: none
static hrc_t *volatile fm_chip;		// the board's chip in FM receive (hrc_pcm_fm_chip), NULL: not
static volatile bool fifo_spk;		// the speaker's PCM route is on (hrc_pcm_speaker)
#define FIFO_PRIME	(2u * AUDIO_BLOCK_SAMPLES)	// in the ring before the first write: 40 ms in hand
_Static_assert(FIFO_PRIME + AUDIO_BLOCK_SAMPLES <= PCM_RING_SAMPLES, "a block fits on top of the priming");
static volatile uint32_t fifo_chunks, fifo_gaps, fifo_full;
static volatile int32_t fifo_gain_q12 = 4096;	// hrc_pcm_fifo_gain_db: 1.0
// Writes a poll may make: the FIFO's depth in chunks, plus one for what drains meanwhile. A bound, so a chip that never
// reports full (reset, or the bit read wrong) can't keep the top-priority feeder in a loop that starves every task
#define FIFO_POLL_CHUNKS	((uint32_t)(HRC_PROMPT_DEPTH / HRC_PROMPT_CHUNK) + 1u)
#endif

// --- I2S and DMA (the platform's, hrc_port.h) ---

static void hw_setup(void)
{
	hrc_port_pcm_setup(cfg);
	NVIC_SetPriority(HRC_PCM_IRQn, AUDIO_IRQ_PRIORITY);
	NVIC_EnableIRQ(HRC_PCM_IRQn);
}

// The DMA is stopped here (never started, or stopped by hw_stop or a failed start)
static bool hw_start(void)
{
	memset(tx_buf, 0, sizeof tx_buf);
	hrc_port_pcm_tx_sync(tx_buf, sizeof tx_buf);
	pending = 0;
	HRC_DMA_RAM_OK(rx_buf);
	HRC_DMA_RAM_OK(tx_buf);
	return hrc_port_pcm_start(rx_buf, tx_buf, 2 * HALF_WORDS);
}

static void hw_stop(void)
{
	hrc_port_pcm_stop();
}

void HRC_PCM_IRQHandler(void)
{
	uint8_t done = hrc_port_pcm_take();
	if (done == 0 || task == NULL) {
		return;
	}
	BaseType_t woken = pdFALSE;
#if CONFIG_VOX
	void (*m)(uint8_t, BaseType_t *) = meter_irq;
	if (m != NULL && meter_on) {
		m(done, &woken);
	}
#endif
	if (!running) {
		portYIELD_FROM_ISR(woken);
		return;
	}
	if (pending & done) {
		overruns++;	// the task hasn't taken the previous one
	}
	pending |= done;
	vTaskNotifyGiveFromISR(task, &woken);
	portYIELD_FROM_ISR(woken);
}

static void process(uint8_t half)
{
	const int16_t *in = &rx_buf[half * HALF_WORDS];
	int16_t *out = &tx_buf[half * HALF_WORDS];
	hrc_port_pcm_rx_sync(in, HALF_WORDS * sizeof in[0]);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = in[2 * i];
	}
	if (cfg->raw_block != NULL) {
		cfg->raw_block(in);	// both channels, before the callback looks at them
	}
	audio_block_cb_t cb = block_cb;
	if (cb != NULL) {
		cb(mic, spk, block_ctx);
	} else {
		memset(spk, 0, sizeof spk);
	}
	bool sound = false;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		sound |= spk[i] != 0;
	}
	if (sound) {
		spk_tail = 2;
	} else if (spk_tail != 0) {
		spk_tail--;
	}
#if I2S_FIFO
	// Silence while the PCM route is off: the FIFO goes past the switch that keeps the stream off the amplifier, which
	// stays on for the hang after a call, so what the stream holds then (not a call) would play
	if (fifo_chip != NULL) {
		int32_t g = fifo_gain_q12;
		if (fifo_spk && g != 4096) {
			// The board's volume, which its chip's PCM gain doesn't give the FIFO path. In place: while the FIFO is
			// in use the I2S stream doesn't reach the line out
			for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
				int32_t v = ((int32_t)spk[i] * g) >> 12;
				spk[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
			}
		}
		if (!pcm_ring_push(ring, fifo_spk ? spk : NULL, AUDIO_BLOCK_SAMPLES)) {
			fifo_full++;
		}
	}
#endif
	// This half has just gone out (TX runs in step with RX), so it is free until the DMA comes back in 20 ms
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		out[2 * i] = spk[i];
		out[2 * i + 1] = spk[i];
	}
	hrc_port_pcm_tx_sync(out, HALF_WORDS * sizeof out[0]);
}

#if I2S_FIFO
// The chip in a mode whose line out the FIFO reaches: the FM copy's, else the board's in FM receive. The feeder writes
// page 3 only while this is still its chip: back in DMR, page 3 is the vocoder's
static hrc_t *fifo_mode_chip(void)
{
	hrc_t *copy = hrc_glue_copy_chip();
	return copy != NULL ? copy : fm_chip;
}

// Waits for FIFO_PRIME in the ring before the first write, so the FIFO starts with 40 ms in hand (20 ms left a few gaps a
// call); after that a chunk the ring hasn't got is a gap (silence written)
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
			primed = pcm_ring_level(ring) >= FIFO_PRIME;
		}
		// Stops as soon as the chip leaves the mode too: the prompt bit stays on until the audio task's next block
		for (uint32_t n = 0; n < FIFO_POLL_CHUNKS && primed && fifo_chip == chip && fifo_mode_chip() == chip
				     && hrc_prompt_room(chip); n++) {
			if (!pcm_ring_pop(ring, buf)) {
				fifo_gaps++;
			}
			(void)hrc_prompt_write(chip, buf);
			fifo_chunks++;
		}
		vTaskDelay(1);	// the FIFO holds 8 ms: polled every 1 ms, as the chip's manual does
	}
}

// The FIFO off. fifo_chip first: the feeder runs above any caller, and one let in between would write page 3 with the
// prompt bit already clear
static void fifo_release(void)
{
	hrc_t *chip = fifo_chip;
	fifo_chip = NULL;
	(void)hrc_prompt_on(chip, false);
}

// Per block: the speaker to the prompt FIFO too while the FM copy holds the chip, or while a beep plays in FM receive
// (pcm_fifo_chip). A beep's route stays on for its hold after the tone, so the ring has played the tone out by the
// time the route's end turns the FIFO off
static void fifo_follow(void)
{
	hrc_t *chip = cfg->prompt_fifo ? pcm_fifo_chip(hrc_glue_copy_chip(), fm_chip, fifo_spk) : NULL;
	if (chip == fifo_chip) {
		return;
	}
	if (chip != NULL && feeder == NULL) {
		RTOS_TASK(feeder_task, "fifo", FIFO_TASK_STACK, NULL, FIFO_TASK_PRIORITY, &feeder);
	}
	if (fifo_chip != NULL) {
		fifo_release();
		vTaskDelay(2);	// the feeder sees it stopped before the ring is reset below
	}
	if (chip != NULL) {
		pcm_ring_reset(ring);
		(void)hrc_prompt_on(chip, true);
		fifo_chip = chip;
		xTaskNotifyGive(feeder);
	}
}

void hrc_pcm_speaker(bool on)
{
	fifo_spk = on;
}

void hrc_pcm_fm_chip(hrc_t *chip)
{
	fm_chip = chip;
}

// 4096 x 10^(db/20), a dB at a time in Q28 so the steps' rounding stays far under the Q12 result's: no libm (powf
// costs several KB of flash, docs/spec/gotchas.md 13.12). 73533/65536 is +1 dB, 58409/65536 is -1 dB
void hrc_pcm_fifo_gain_db(int8_t db)
{
	uint64_t g = 1ull << 28;
	for (int i = 0; i < db; i++) {
		g = (g * 73533u + 32768u) >> 16;
	}
	for (int i = 0; i > db; i--) {
		g = (g * 58409u + 32768u) >> 16;
	}
	fifo_gain_q12 = (int32_t)((g + (1u << 15)) >> 16);
}

static void fifo_off(void)
{
	if (fifo_chip != NULL) {
		fifo_release();
		dlog("i2s: prompt FIFO off");
	}
}
#else
void hrc_pcm_speaker(bool on)
{
	(void)on;
}

void hrc_pcm_fm_chip(hrc_t *chip)
{
	(void)chip;
}

void hrc_pcm_fifo_gain_db(int8_t db)
{
	(void)db;
}

static void fifo_follow(void) {}
static void fifo_off(void) {}
#endif

static void audio_task(void *arg)
{
	(void)arg;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
#if CONFIG_VOX
		if (meter_stop) {
			meter_stop = false;
			vTaskSuspendAll();
			if (hw_on && !running && !meter_on) {
				hw_stop();
				hw_on = false;
			}
			(void)xTaskResumeAll();
		}
#endif
		for (;;) {
			taskENTER_CRITICAL();
			uint8_t p = pending;
			uint8_t half;
			if (p == 3) {
				// Both pending: we are a block late and the DMA is already overwriting the older half. Take the
				// one it is not writing and drop the other
				half = (hrc_port_pcm_left() > HALF_WORDS) ? 1 : 0;
				pending = 0;
				dropped++;
			} else {
				half = (p & 1) ? 0 : 1;
				pending = 0;
			}
			taskEXIT_CRITICAL();
			if (p == 0 || !running) {
				break;
			}
			fifo_follow();
			process(half);
			blocks++;
		}
	}
}

// --- hal_audio_t ---

static void clock(bool on)
{
	if (cfg->clock != NULL) {
		cfg->clock(on);
	}
}

// The I2S set up and the audio task created, once
static void setup(const hrc_pcm_cfg_t *c)
{
	if (task == NULL) {
		cfg = c;
		hw_setup();
		RTOS_TASK(audio_task, "audio", AUDIO_TASK_STACK, NULL, AUDIO_TASK_PRIORITY, &task);
	}
}

static bool meter_running(void)
{
#if CONFIG_VOX
	return meter_on;
#else
	return false;
#endif
}

bool hrc_pcm_start(const hrc_pcm_cfg_t *c, audio_block_cb_t cb, void *ctx)
{
	setup(c);
	block_ctx = ctx;
	block_cb = cb;
	if (running) {
		return true;	// already streaming: just the new callback
	}
	clock(true);
	// The meter may run the I2S already. Streaming starts only once it runs: blocks the DMA caught before a failed
	// clock check must not reach the callback. No clock from the chip: powered down, or its codec not running
	vTaskSuspendAll();
	bool ok = hw_on || hw_start();
	if (ok) {
		pending = 0;
		hw_on = true;
		running = true;
	}
	(void)xTaskResumeAll();
	if (!ok) {
		block_cb = NULL;
		clock(false);
	}
	return ok;
}

void hrc_pcm_stop(void)
{
	running = false;
	if (task == NULL) {
		return;		// never started: nothing set up
	}
	fifo_off();
	vTaskSuspendAll();
	bool keep = meter_running();
	if (keep) {
		memset(tx_buf, 0, sizeof tx_buf);	// the DMA goes on sending it: not the last speaker audio again
	} else if (hw_on) {
		hw_stop();
		hw_on = false;
	}
	pending = 0;
	spk_tail = 0;
	(void)xTaskResumeAll();
	block_cb = NULL;
	if (!keep) {
		clock(false);
	}
}

bool hrc_pcm_spk_pending(void)
{
	return running && spk_tail != 0;
}

#if CONFIG_VOX
// The meter's part of the DMA interrupt: each half received measured, and the stop once nobody asks
static void meter_halves(uint8_t done, BaseType_t *woken)
{
	for (uint8_t half = 0; half < 2; half++) {
		if (done & (1u << half)) {
			hrc_port_pcm_rx_sync(&rx_buf[half * HALF_WORDS], HALF_WORDS * sizeof rx_buf[0]);
			miclevel_block_step(&meter, &rx_buf[half * HALF_WORDS], AUDIO_BLOCK_SAMPLES, 2u);
		}
	}
	if (++meter_idle >= METER_IDLE_HALVES) {
		meter_on = false;	// nobody reads it (VOX off): the stream's use alone decides now
		if (!running) {
			meter_stop = true;
			vTaskNotifyGiveFromISR(task, woken);
		}
	}
}

uint8_t hrc_pcm_mic_level(const hrc_pcm_cfg_t *c)
{
	// A chip whose clocks need turning on (cfg.clock) would have them turned on and off from VOX's poll: not done
	if (c->clock != NULL) {
		return 0;
	}
	setup(c);
	meter_irq = meter_halves;
	vTaskSuspendAll();
	meter_idle = 0;
	bool was_on = meter_on;
	if (!was_on) {
		uint32_t now = hal_millis();
		bool ok = hw_on;
		if (!ok && (meter_fail_ms == 0 || now - meter_fail_ms >= METER_RETRY_MS)) {
			ok = hw_start();
			meter_fail_ms = ok ? 0 : (now != 0 ? now : 1u);
		}
		if (ok) {
			miclevel_reset(&meter);
			meter_stop = false;
			hw_on = true;
			meter_on = true;
		}
	}
	(void)xTaskResumeAll();
	// A new meter needs a half first
	return was_on ? meter.level : 0;
}

void hrc_pcm_mic_stats(uint8_t *level, uint16_t *peak, uint32_t *halves, bool *on)
{
	*level = meter.level;
	*peak = meter.peak;
	*halves = meter.blocks;
	*on = meter_on;
}
#endif

bool hrc_pcm_running(void)
{
	return running;
}

void hrc_pcm_stats(hrc_pcm_stats_t *out)
{
	out->blocks = blocks;
	out->overruns = overruns;
	out->dropped = dropped;
}

void hrc_pcm_stream_stats(audio_stream_stats_t *out)
{
	out->blocks = blocks;
	out->late = overruns;
	out->dropped = dropped;
#if I2S_FIFO
	out->fifo_chunks = fifo_chunks;
	out->fifo_gaps = fifo_gaps;
	out->fifo_full = fifo_full;
	out->fifo_fm = fm_chip != NULL && (cfg == NULL || cfg->prompt_fifo);	// before the first start: the board's word
#else
	out->fifo_chunks = out->fifo_gaps = out->fifo_full = 0;
	out->fifo_fm = false;
#endif
}

void hrc_pcm_reset_stats(void)
{
	taskENTER_CRITICAL();
	blocks = 0;
	overruns = 0;
	dropped = 0;
#if I2S_FIFO
	fifo_chunks = 0;
	fifo_gaps = 0;
	fifo_full = 0;
#endif
	taskEXIT_CRITICAL();
}

#endif	// CONFIG_DMR
