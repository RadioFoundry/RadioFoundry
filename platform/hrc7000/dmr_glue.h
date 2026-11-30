// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 DMR modem glue shared by the boards (dmr_glue.c): the slot engine on the SoC's modem interrupts, the PA
// one-shot, the deferred event task and the hal_dmr_modem_t over them. A board supplies what differs: how its RF chip
// switches between receive and transmit for each burst and how its PA is keyed
#ifndef HRC_DMR_GLUE_H
#define HRC_DMR_GLUE_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hal_dmr_modem.h"
#include "modem/hrc7000/hrc7000.h"
#include "dmr_rfburst.h"

typedef struct {
	// The board's per-burst TX on and TX off sequences (dmr_rfburst.h): the glue runs them on the RF-burst task, timed
	// from the RF TX interrupt, and rf_switch and pa_on are not used. The board arms and disarms the task itself
	// (hrc_rfburst_arm, hrc_rfburst_disarm) from tx(), tx_off() and rx()
	const hrc_rfburst_board_t *burst;
	// Without burst. From the modem interrupts (ISR context, interrupts off): the RF chip to TX for our burst or back to
	// RX after it. After a burst the board also drops the PA drive
	void (*rf_switch)(bool tx);
	// Without burst. The PA one-shot expired (ISR context): key the PA if the transmission is still on
	void (*pa_on)(void);
	// Microseconds from the start of a burst to the PA one-shot (a stock "DMR PA" setting, default 28 ms)
	uint32_t pa_delay_us;
	// Optional (task level, hrc_dmr_tx_end): the end of our DMR transmission with the last burst's switch back on
	// receive. End it as tx_off() does, but leave the RF receiving as it is when it is on the last rx() settings (same
	// frequency, trim, awake); else set receive up again as tx_off() does. NULL: the glue leaves it to tx_off()
	void (*tx_end)(void);
	// The RF is back on the receive frequency after every burst, so a transmission can listen between its bursts on
	// a split channel too (the modem's tx_listen_split)
	bool listen_split;
	// Profiles checked on air on this board (1u << air_profile_id_t); fit directions without a bit keep AIR_FIT_UNTESTED
	uint16_t air_verified_rx;
	uint16_t air_verified_tx;
} hrc_dmr_board_t;

#if CONFIG_DMR
// Once, from the radio init, after the modem is attached: interrupts, PA timer, task
void hrc_dmr_board_init(hrc7000_t *modem, const hrc_dmr_board_t *hooks);
void hrc_dmr_enter(void);		// the modem has just entered DMR: engine on, interrupts on
void hrc_dmr_leave(void);
void hrc_dmr_rx_restart(void);
// hal_radio_t.dmr_tx_end: when the last burst's switch put the RF back to receive (no burst, new channel or DMR entered
// or left since), the board's tx_end ends the transmission and true; else false (the core calls tx_off())
bool hrc_dmr_tx_end(void);
bool hrc_dmr_tx_active(void);
// The transmission receives between its bursts (the modem's tx_listen: an SFR's inbound slot, a repeater's outbound
// on a split channel). Without it the slot engine ignores what it hears while it sends
bool hrc_dmr_tx_listening(void);
void hrc_dmr_tx_drop(void);
// FM receive audio (fm_rx_audio.c): fn runs from the modem's system interrupt for each half the modem fills; NULL
// stops it. The system interrupt stays on for it outside DMR
bool hrc_dmr_fm_rx_hook(void (*fn)(void));

extern const hal_dmr_modem_t hrc_dmr;

#if CONFIG_AIR
#include "hal_air.h"
#include "hal_baseband.h"
#include "modem/hrc7000/hrc7000_air.h"
// The air interface provider and the receive tap (modem-hrc7000.md 10): board.air and board.baseband. Each needs the
// radio in DMR (set_mode) and takes the chip from the slot engine until close / rx_stop
extern const hal_air_t hrc_air;
extern const hal_baseband_t hrc_baseband;
// The counters of the session or tap open now (zero when none)
void hrc_air_stats(hrc7000_air_stats_t *st);
#endif

// Bring-up counters: lines of at most about 20 characters, and the reset
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
#define HRC_DMR_DIAG_LINES	16	// and the split duplex TX half's BS outbound (two "bs" lines)
#else
#define HRC_DMR_DIAG_LINES	14
#endif
bool hrc_dmr_stats_line(uint8_t i, char *buf, uint8_t len);
void hrc_dmr_stats_reset(void);
#else
static inline void hrc_dmr_board_init(hrc7000_t *modem, const hrc_dmr_board_t *hooks) { (void)modem; (void)hooks; }
static inline void hrc_dmr_enter(void) {}
static inline void hrc_dmr_leave(void) {}
static inline void hrc_dmr_rx_restart(void) {}
static inline bool hrc_dmr_tx_end(void) { return false; }
static inline bool hrc_dmr_tx_active(void) { return false; }
static inline bool hrc_dmr_tx_listening(void) { return false; }
static inline void hrc_dmr_tx_drop(void) {}
static inline bool hrc_dmr_fm_rx_hook(void (*fn)(void)) { (void)fn; return false; }
#endif

#endif
