// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FM receive audio from the receive tap as a PCM stream (tap_stream.h)
#include "tap_stream.h"
#include <string.h>
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"

#define TASK_STACK	388u		// words: 1,200 bytes deep (make stack-check), with the port's 212, the 128 margin and a few
#if __has_include("stack_sizes.h")
#include "stack_sizes.h"	// this build's own task stacks with STACK_SIZES=1 (docs/dev/stack-check.md)
#endif
#ifdef STACK_WORDS_TAPSTREAM
#undef TASK_STACK
#define TASK_STACK	STACK_WORDS_TAPSTREAM
#endif
#define FIFO_CAP	(AUDIO_BLOCK_SAMPLES * 3u)
#define READ_MAX	128u		// tap samples a read: 8 ms at 16 kHz

static const tap_stream_cfg_t *cfg;
static TaskHandle_t task;
static volatile bool running;
static audio_block_cb_t volatile block_cb;
static void *volatile block_ctx;
static tap_stream_dsp_t dsp;
static int16_t fifo[FIFO_CAP];
static uint16_t fill;
static int16_t blk[AUDIO_BLOCK_SAMPLES];
static int16_t spk[AUDIO_BLOCK_SAMPLES];	// the callback's output: dropped
static tap_stream_stats_t st;

static void put(const int16_t *s, uint16_t n)
{
	if (n > FIFO_CAP - fill) {
		st.dropped += n - (FIFO_CAP - fill);
		n = (uint16_t)(FIFO_CAP - fill);
	}
	memcpy(fifo + fill, s, n * sizeof *s);
	fill = (uint16_t)(fill + n);
}

static void block(void)
{
	uint16_t n = fill < AUDIO_BLOCK_SAMPLES ? fill : AUDIO_BLOCK_SAMPLES;
	memcpy(blk, fifo, n * sizeof *blk);
	memset(blk + n, 0, (AUDIO_BLOCK_SAMPLES - n) * sizeof *blk);
	memmove(fifo, fifo + n, (fill - n) * sizeof *fifo);
	fill = (uint16_t)(fill - n);
	if (n == 0) {
		st.silent++;
	} else if (n < AUDIO_BLOCK_SAMPLES) {
		st.short_blocks++;
	}
	// More than a block ahead after this one: the tap's clock runs fast against ours, so the oldest go
	if (fill > AUDIO_BLOCK_SAMPLES) {
		uint16_t drop = (uint16_t)(fill - AUDIO_BLOCK_SAMPLES);
		memmove(fifo, fifo + drop, (fill - drop) * sizeof *fifo);
		fill = AUDIO_BLOCK_SAMPLES;
		st.dropped += drop;
	}
	audio_block_cb_t cb = block_cb;
	if (running && cb != NULL) {
		cb(blk, spk, block_ctx);
		st.blocks++;
	}
}

static void stream_task(void *arg)
{
	(void)arg;
	static int16_t in[READ_MAX], out[READ_MAX / 2u + 1u];
	bool tapped = false;
	uint32_t next_ms = 0;

	for (;;) {
		if (!running) {
			if (tapped) {
				cfg->rx_stop();
				tapped = false;
			}
			ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
			fill = 0;
			tap_stream_dsp_init(&dsp, cfg->deemph, cfg->invert, cfg->gain_q8);
			next_ms = hal_millis() + AUDIO_BLOCK_MS;
			continue;
		}
		if (!tapped) {
			tapped = cfg->rx_start();
			if (!tapped) {
				st.start_fails++;
			}
		}
		if (tapped) {
			uint16_t n;
			while ((n = cfg->rx_read(in, READ_MAX)) != 0) {
				put(out, tap_stream_dsp_run(&dsp, in, n, out));
			}
		}
		uint32_t now = hal_millis();
		while ((int32_t)(now - next_ms) >= 0) {
			block();
			next_ms += AUDIO_BLOCK_MS;
		}
		vTaskDelay(pdMS_TO_TICKS(TAP_STREAM_POLL_MS));
	}
}

static bool start(audio_block_cb_t cb, void *ctx)
{
	if (cfg == NULL) {
		return false;
	}
	if (task == NULL) {
		RTOS_TASK(stream_task, "tapstream", TASK_STACK, NULL, cfg->priority, &task);
	}
	block_ctx = ctx;
	block_cb = cb;
	running = true;
	xTaskNotifyGive(task);
	return true;
}

static void stop(void)
{
	running = false;
	block_cb = NULL;
}

static void speaker_pcm(bool on)
{
	(void)on;
}

const hal_audio_t tap_stream_audio = { .start = start, .stop = stop, .speaker_pcm = speaker_pcm };

void tap_stream_setup(const tap_stream_cfg_t *c)
{
	cfg = c;
}

void tap_stream_stats(tap_stream_stats_t *out)
{
	*out = st;
}
