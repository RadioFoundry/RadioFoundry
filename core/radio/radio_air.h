// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The transmit side of an air-framed digital mode's radio core (P25, NXDN, YSF: radio_p25.h, radio_nxdn.h,
// radio_ysf.h), as radio_sm.c drives it: one way to key, time, end and refuse a transmission for every such mode
// (docs/spec/air-interface.md 6).
// Each mode's module fills one table; radio_sm.c picks the table of the mode that runs.
#ifndef RADIO_AIR_H
#define RADIO_AIR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "config.h"

typedef struct {
	bool (*running)(void);		// the engine runs on this channel
	// The provider can't transmit this mode's profile (it opened for receive only): PTT is refused with
	// TXDENY_AIR_NO_TX before anything is queued. NULL: not checked (the prepare refuses instead)
	bool (*no_tx)(void);
	bool (*tx_prepare)(void);	// the preamble and first frame queued; false: refused
	bool (*tx_go)(void);		// after hal_radio_t.tx(): the provider starts
	void (*tx_stop)(void);		// PTT released: the frame on air is finished, then the end of the transmission
	void (*tx_abort)(void);
	uint8_t (*tx_state)(void);	// air_tx_state_t
	void (*tx_clear)(void);		// after AIR_TX_DONE and hal_radio_t.tx_off()
	bool (*tx_failed)(void);	// at AIR_TX_DONE: the provider's path ended it early (air_session_tx_failed)
} radio_air_ops_t;

// The counters every air voice mode keeps (radio_nxdn_stats_t, radio_ysf_stats_t): its engine's and its session's
typedef struct {
	uint32_t rx_calls, tx_calls, tx_filler;
	uint32_t rx_chunks, tx_underruns, tx_syms;
	uint32_t tx_failed;		// transmissions the provider's path ended early
} radio_air_counts_t;

// Where the NXDN, YSF and D-STAR engines run: P25's memory while P25 idles, where the board's vocoder doesn't lend P25
// its own; else one block they share (radio_air_mem.c), as only one air mode runs at a time. *len: its size; NULL: none
#if CONFIG_NXDN || CONFIG_YSF || CONFIG_DSTAR
#include "air/air_session.h"
#include "hal_traits.h"
// A board whose modem codes the DMR voice has no vocoder on the MCU to lend YSF's VW its memory. With RAM to spare
// (BOARD_YSF_VW_OWN in its board.mk) the full-rate voice sits after the YSF engine in this block, which holds both.
// Not given (the host tests): on
#ifndef RFOUNDRY_YSF_VW_OWN
#define RFOUNDRY_YSF_VW_OWN	1
#endif
#define RADIO_AIR_VW_OWN	(CONFIG_YSF && CONFIG_IMBE && RFOUNDRY_YSF_VW_OWN)
#if RADIO_AIR_VW_OWN
#include "ysf/ysf_engine.h"
#include "imbe/imbeVoice.h"
#include "hal_traits.h"
#include "hal_dmr_modem.h"
typedef struct {
	ysf_engine_t eng;
	imbe_voice_mem_t voice __attribute__((aligned(8)));
#if RFOUNDRY_NO_PCM
	int16_t pcm[HAL_DMR_PCM_WORDS];	// the modem's PCM stream's block (radio_imbe.h)
#endif
} radio_air_vw_mem_t;
#endif

// D-STAR's voice is always the MCU's codec on the PCM voice path (imbeVoice.h), in the memory the vocoder lends. A
// board with no vocoder to lend (its modem codes the DMR voice and carries the PCM, RFOUNDRY_NO_PCM) has the path's
// memory after the D-STAR engine in this block instead
#define RADIO_AIR_DV_OWN	(CONFIG_DSTAR && CONFIG_IMBE && RFOUNDRY_NO_PCM)
#if CONFIG_DSTAR
#include "dstar/dstar_engine.h"
#include "dstar/dstar_codeplug.h"
// What D-STAR keeps while its engine runs, in the engine's block: the engine, the counters already counted
// (radio_air_count: they restart with each engine), and what PTT sends as loaded from the codeplug at the begin (the
// station and the channel's routing)
typedef struct {
	dstar_engine_t e;
	radio_air_counts_t air_base;
	uint32_t rx_base[11], gaps_base;
	dstar_station_t station;
	dstar_chan_t chan;
	bool tx_first;		// the transmission's first voice frame is still to be taken (radio_dstar.c v_tx)
} radio_dstar_run_t;
#endif
#if RADIO_AIR_DV_OWN
#include "imbe/imbeVoice.h"
#include "hal_dmr_modem.h"
typedef struct {
	radio_dstar_run_t eng;
	imbe_voice_mem_t voice __attribute__((aligned(8)));
	int16_t pcm[HAL_DMR_PCM_WORDS];	// the modem's PCM stream's block (radio_imbe.h)
} radio_air_dv_mem_t;
#endif

void *radio_air_engine_mem(size_t *len);
// That memory for an engine of `need` bytes; NULL: none, too small or not 8-aligned
void *radio_air_engine_get(size_t need);
// The engine's counters into *total. They restart with each engine (*base zeroed at its begin), so what moved since
// the last look is added
void radio_air_count(radio_air_counts_t *total, radio_air_counts_t *base, uint32_t rx_calls, uint32_t tx_calls,
		     uint32_t tx_filler, const air_session_stats_t *a);
#endif

#if CONFIG_NXDN || CONFIG_YSF
// The DMR side's voice path as NXDN and YSF use it (radio_air_voice.c): on receive voice_play.h (the MCU's vocoder,
// or a modem that plays the voice itself, CAP_MODEM_VOICE), on transmit the MCU's encoder (ambeVoice.h) or the
// modem's (hal_dmr_modem_t.rec_begin). open and close in the radio task, around the engine; the receive and the
// frame source run in the provider's task, the only one feeding the path while such a mode runs (the DMR stack is
// stopped)
bool radio_air_voice_modem(void);	// the modem plays and encodes the voice
void radio_air_voice_open(void);
void radio_air_voice_close(void);
bool radio_air_voice_rx_start(void);	// false: the modem refused its vocoder (the call is not played)
bool radio_air_voice_rx_frame(const uint8_t *v);	// true: the frame went to the modem
void radio_air_voice_rx_end(void);
bool radio_air_voice_tx_next(uint8_t *v);
// The encoder from the header on (on), so the first voice frames are ready when the engine asks, or off (the modem's
// at tx_clear, once the transmitter is off: ending it may restore codec outputs that share the modulator with the
// samples still queued). false: the modem refused its encoder
bool radio_air_voice_tx(bool on);
#endif

#endif
