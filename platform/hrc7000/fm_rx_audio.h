// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 FM receive audio for the APRS demodulator or a data modem's flat receive, one at a time (fm_rx_audio.c):
// the modem's own copy of its demodulated FM audio, 8 kHz, into a ring the radio task drains (hal_afsk.h receive side,
// hal_audio_tap.h fm_rx_flat_*, modem-hrc7000.md 8.5)
#ifndef HRC_FM_RX_AUDIO_H
#define HRC_FM_RX_AUDIO_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "modem/hrc7000/hrc7000.h"
#include "hal_afsk.h"

#if CONFIG_APRS_RX || CONFIG_FM_FLAT
// Once, from the radio init, after the modem is attached
void hrc_fm_rx_attach(hrc7000_t *modem);
// Start and stop (task level). Start takes the ring from the RTOS heap and fails without it, while another consumer
// has it, or without the DMR glue's system interrupt (CONFIG_DMR off)
bool hrc_fm_rx_start(void);
void hrc_fm_rx_stop(void);
// Up to max samples since the last call (hal_afsk_t rx_read, hal_audio_tap_t fm_rx_flat_read)
uint16_t hrc_fm_rx_read(int16_t *buf, uint16_t max);
// Drop what the ring holds (task level): the next read starts with the half after this one. After a transmission or
// a retune, whose samples belong to no reception
void hrc_fm_rx_flush(void);
// Halves taken and halves dropped because the ring was full
void hrc_fm_rx_stats(uint32_t *halves, uint32_t *dropped);

// The receive half of hal_afsk_t: start and stop with the board's listen hook (task level; may be NULL) around them,
// which keeps the receiver's audio on the HR_C7000's input while APRS listens
void hrc_fm_rx_listen_hook(void (*listen)(bool on));
// For a listen hook on a board whose RF chip demodulates FM into the modem's audio input: the modem's FM receive copy
// on (wide: 25 kHz) with FM playback off, so the speaker keeps the RF chip's own route; off leaves playback off too
void hrc_fm_rx_copy(bool on, bool wide);
// The modem plays its FM receive copy to its line out (a listen hook's speaker route while the copy runs)
void hrc_fm_rx_play(bool on);
bool hrc_fm_rx_afsk_start(void);
void hrc_fm_rx_afsk_stop(void);
#if CONFIG_DMR
#define HRC_FM_RX_AFSK	.rx_rate_hz = HAL_AFSK_RX_RATE(HRC7000_FM_RX_RATE), .rx_start = hrc_fm_rx_afsk_start, \
			.rx_read = hrc_fm_rx_read, .rx_stop = hrc_fm_rx_afsk_stop, \
			.rx_stats = hrc_fm_rx_stats
#endif
#else
static inline void hrc_fm_rx_attach(hrc7000_t *modem) { (void)modem; }
static inline void hrc_fm_rx_listen_hook(void (*listen)(bool on)) { (void)listen; }
#endif
// Without receive (CONFIG_APRS_RX or the DMR glue's interrupt off): no receive half
#ifndef HRC_FM_RX_AFSK
#define HRC_FM_RX_AFSK	.rx_rate_hz = 0
#endif

#endif
