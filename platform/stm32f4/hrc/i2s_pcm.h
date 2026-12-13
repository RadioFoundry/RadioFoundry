// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// PCM audio over I2S3 to the built-in codec of an HR_C6000 or HR_C5000, shared by the STM32F4 radios with one of
// them: the stream behind hal_audio_t's start and stop (i2s_pcm.c). The chip is the I2S master; SPI3 receives the
// microphone on PC12 (I2S3_SD), I2S3ext sends speaker PCM on PC11 (I2S3ext_SD), CK on PC10 and WS on PA15. The pins are
// the same on every such board. The board keeps the speaker routing (hal_audio_t.speaker_pcm).
#ifndef STM32_I2S_PCM_H
#define STM32_I2S_PCM_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hal_audio.h"
#include "modem/hrc_common/hrc.h"

typedef struct {
	bool ckpol;		// clock idle high, else idle low: as the board's chip set-up leaves it
	// Bench knob: when neither CK nor WS is driven, the STM32 generates them (SPI3 master receive). Only for a chip
	// that doesn't drive its I2S; both lines must follow a pull-up and a pull-down first
	bool master_if_free;
	// Optional: the chip's I2S clocks on (start) and off (stop), for chips whose set-ups leave them off
	void (*clock)(bool on);
	// Optional: every block as received, left and right interleaved (2 x AUDIO_BLOCK_SAMPLES), before the callback.
	// Audio task context
	void (*raw_block)(const int16_t *lr);
	// The chip's prompt FIFO reaches this board's speaker: while the chip is in FM mode, where I2S doesn't reach its
	// line out (the FM copy, stm32_hrc_copy_chip, or FM receive, stm32_i2s_pcm_fm_chip), the speaker blocks go there
	// too (i2s_pcm.c). CONFIG_AIR or CONFIG_BEEP builds
	bool prompt_fifo;
	// The prompt FIFO's feeder task and ring go back to the heap whenever no chip uses the FIFO, and are taken again at
	// the next use: for a board whose heap needs that space for another mode (DMR's soft combiner). Off: taken once, at
	// the first use, and kept
	bool prompt_fifo_free;
} stm32_i2s_pcm_cfg_t;

typedef struct {
	uint32_t blocks;	// 20 ms blocks processed
	uint32_t overruns;	// a DMA half completed before the task took the previous one
	uint32_t dropped;	// blocks skipped because the task was a whole block late
} stm32_i2s_pcm_stats_t;

#if CONFIG_DMR
// hal_audio_t.start with the board's set-up (cfg stays valid). False: no I2S clock from the chip (powered down, or its
// codec not running)
bool stm32_i2s_pcm_start(const stm32_i2s_pcm_cfg_t *cfg, audio_block_cb_t cb, void *ctx);
// hal_audio_t.stop. Safe from the block callback itself: streaming stops, the task stays for the next start
void stm32_i2s_pcm_stop(void);
bool stm32_i2s_pcm_running(void);
// hal_audio_t.spk_pending: the last two blocks held speaker audio other than silence (still in the DMA halves)
bool stm32_i2s_pcm_spk_pending(void);
void stm32_i2s_pcm_stats(stm32_i2s_pcm_stats_t *out);
void stm32_i2s_pcm_reset_stats(void);
// hal_audio_t.stream_stats
void stm32_i2s_pcm_stream_stats(audio_stream_stats_t *out);
// The board's hal_audio_t.speaker_pcm passes its state here: the prompt FIFO (cfg->prompt_fifo) carries the speaker
// blocks only while the PCM route is on, silence otherwise
void stm32_i2s_pcm_speaker(bool on);
// The board's chip in FM receive (4:0x10 bit 7, its line out playing the chip's own FM audio), NULL otherwise: while
// the PCM route is on (a beep), the speaker blocks go to that chip's prompt FIFO (cfg->prompt_fifo). NULL before the
// chip leaves FM mode (a DMR set-up writes page 3 for the vocoder) and before a transmission, set after the FM receive
// set-up. Any task
void stm32_i2s_pcm_fm_chip(hrc_t *chip);
// The speaker blocks' gain on the way to the prompt FIFO, in dB (0 until called): for a board whose chip PCM gain, its
// volume, doesn't act on the FIFO path, so the knob still sets the level there. Any task
void stm32_i2s_pcm_fifo_gain_db(int8_t db);
#if CONFIG_VOX
// The microphone level for VOX (hal_power_t.mic_level, 0..100), measured on the mic PCM, for a radio with no analog
// mic level tap. Task level. The first call starts the meter (the I2S without the stream if it isn't running) and
// returns 0; 1 s without a call stops it. 0 on a board with cfg.clock, and for 1 s after a start found no clock
uint8_t stm32_i2s_pcm_mic_level(const stm32_i2s_pcm_cfg_t *cfg);
// The meter now: its level, the last half's peak from its mean (0..32767), halves measured, running. Doesn't start it
void stm32_i2s_pcm_mic_stats(uint8_t *level, uint16_t *peak, uint32_t *halves, bool *on);
#endif
#else
static inline void stm32_i2s_pcm_fm_chip(hrc_t *chip) { (void)chip; }
static inline void stm32_i2s_pcm_fifo_gain_db(int8_t db) { (void)db; }
#endif

#endif
