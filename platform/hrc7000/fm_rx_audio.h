// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 FM receive audio (fm_rx_audio.c): the modem's own copy of its demodulated FM audio, 8 kHz, into a ring two
// readers drain: the APRS demodulator in the radio task (hal_afsk.h receive side) and a host audio session's stream in
// the audio task (hrc_audio_tap.c). modem-hrc7000.md 8.5
#ifndef HRC_FM_RX_AUDIO_H
#define HRC_FM_RX_AUDIO_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "modem/hrc7000/hrc7000.h"
#include "hal_afsk.h"

// The host's reader: a USRP session takes FM receive audio through it (HR_C7000 boards' audio tap)
#define HRC_FM_RX_HOST		(CONFIG_APRS_RX && CONFIG_NET_USRP && CONFIG_DMR)

#if CONFIG_APRS_RX
typedef enum { HRC_FM_RX_APRS, HRC_FM_RX_STREAM, HRC_FM_RX_READERS } hrc_fm_rx_reader_t;

// Once, from the radio init, after the modem is attached
void hrc_fm_rx_attach(hrc7000_t *modem);
// A reader starts or stops (task level). The first start routes the receiver (the listen hook) and takes the ring from
// the RTOS heap; it fails without the ring or the DMR glue's system interrupt (CONFIG_DMR off, a P25, NXDN or YSF
// session holding it). The last stop lets go of both
bool hrc_fm_rx_use(hrc_fm_rx_reader_t r, bool on);
// Up to max of the reader's samples since its last read; avail: how many there are
uint16_t hrc_fm_rx_read_by(hrc_fm_rx_reader_t r, int16_t *buf, uint16_t max);
uint16_t hrc_fm_rx_avail(hrc_fm_rx_reader_t r);
// APRS's read (hal_afsk_t rx_read)
uint16_t hrc_fm_rx_read(int16_t *buf, uint16_t max);
// Halves taken and halves dropped because the ring was full
void hrc_fm_rx_stats(uint32_t *halves, uint32_t *dropped);

// The board's listen hook (task level; may be NULL): keeps the receiver's audio on the HR_C7000's input while a reader
// takes it
void hrc_fm_rx_listen_hook(void (*listen)(bool on));
// The board's APRS hook (task level; may be NULL): the APRS reader only, after it starts and after it stops
void hrc_fm_rx_aprs_hook(void (*aprs_rx)(bool on));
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
static inline void hrc_fm_rx_aprs_hook(void (*aprs_rx)(bool on)) { (void)aprs_rx; }
#endif
// Without receive (CONFIG_APRS_RX or the DMR glue's interrupt off): no receive half
#ifndef HRC_FM_RX_AFSK
#define HRC_FM_RX_AFSK	.rx_rate_hz = 0
#endif

#endif
