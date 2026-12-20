// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D890UV PCM stream (hal_audio.h), microphone side only. The microphone reaches only the SCT3288, which pushes its
// 8 kHz speech buffer every 20 ms while the stream runs (d890uv_mic_push_start, modem_d890uv.c): the chip paces the
// stream, and this task hands each block to the callback. The speaker side is not written: the callback's speaker
// block is discarded, and the board keeps beeps on PB9 (BOARD_NO_PCM), so the stream is not on board.audio yet.
#include "config.h"
#if CONFIG_DMR	// the mic reader talks to the DMR baseband
#include <stddef.h>
#include <string.h>
#include "d890uv.h"
#include "hal_audio.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"

// The blocks come from the modem task; a block the chip didn't push within PUSH_WAIT_MS is given as silence, so the
// callback still sees one block every 20 ms or so
#define AUDIO_TASK_PRIORITY	(tskIDLE_PRIORITY + 2)
#define AUDIO_TASK_STACK	524	// words: 1,736 bytes deep (make stack-check), with the port's 212, the 128 margin and a few
#define PUSH_WAIT_MS		30

static TaskHandle_t task;
static volatile bool running;
static audio_block_cb_t block_cb;
static void *block_ctx;
static int16_t mic[AUDIO_BLOCK_SAMPLES];
static int16_t spk[AUDIO_BLOCK_SAMPLES];	// filled by the callback, not played (no speaker path yet)
static audio_stream_stats_t stats;
static d890uv_mic_stats_t mic_stats;

static void push_notify(void)
{
	TaskHandle_t t = task;
	if (t != NULL)
		xTaskNotifyGive(t);
}

static void audio_task(void *arg)
{
	(void)arg;
	bool pushing = false;
	uint32_t seq = 0, last_ms = 0;

	for (;;) {
		if (!running) {
			if (pushing) {
				d890uv_mic_push_stop();
				pushing = false;
			}
			ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
			continue;
		}
		if (!pushing) {
			pushing = d890uv_mic_push_start(push_notify);
			if (!pushing) {
				mic_stats.failed++;
				vTaskDelay(pdMS_TO_TICKS(AUDIO_BLOCK_MS));
				continue;
			}
			last_ms = hal_millis();
		}
		(void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(PUSH_WAIT_MS));
		if (!running)
			continue;
		d890uv_mic_push_gain();
		if (d890uv_mic_push_take(mic, &seq)) {
			uint32_t now = hal_millis();
			mic_stats.read_us = (now - last_ms) * 1000u;	// the time since the last block
			if (mic_stats.read_us > mic_stats.read_max_us)
				mic_stats.read_max_us = mic_stats.read_us;
			last_ms = now;
			int16_t peak = 0;
			for (uint16_t i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
				int16_t a = mic[i] < 0 ? (int16_t)(mic[i] == INT16_MIN ? INT16_MAX : -mic[i]) : mic[i];
				if (a > peak)
					peak = a;
			}
			mic_stats.peak = peak;
		} else {
			memset(mic, 0, sizeof mic);	// no block in time: silence
			mic_stats.failed++;
			stats.late++;
		}
		audio_block_cb_t cb = block_cb;
		if (running && cb != NULL) {
			cb(mic, spk, block_ctx);
			stats.blocks++;
		}
	}
}

static bool start(audio_block_cb_t cb, void *ctx)
{
	if (task == NULL &&
	    xTaskCreate(audio_task, "audio", AUDIO_TASK_STACK, NULL, AUDIO_TASK_PRIORITY, &task) != pdPASS) {
		task = NULL;
		return false;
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
	(void)on;	// no speaker path yet
}

static void stream_stats(audio_stream_stats_t *out)
{
	*out = stats;
}

const hal_audio_t d890uv_audio = {
	.start = start,
	.stop = stop,
	.speaker_pcm = speaker_pcm,
	.stream_stats = stream_stats,
};

void d890uv_mic_stats(d890uv_mic_stats_t *out)
{
	*out = mic_stats;
	out->running = running;
}

#endif
