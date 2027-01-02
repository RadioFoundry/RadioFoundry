// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D890UV debug link view keys (the `board` section, docs/spec/debuglink.md 3.7): the MCU's microphone stream, the
// option board, the Bluetooth module and the KTMicro receiver, then the baseband's lines (sct_board_view_line)
#include "config.h"
#if CONFIG_DEBUGLINK	// the whole file
#include "d890uv.h"
#include "debuglink/dl_fmt.h"
#include "platform.h"
#include "pins.h"
#include "mcu_io.h"
#include "modem/sct/sct_board.h"
#include "optboard/optb_link.h"

// The mic stream (audio_d890uv.c): running, blocks, late, dropped, failed, read us last/max, peak
static void line_mic(char *buf, uint8_t len)
{
#if CONFIG_DMR
	d890uv_mic_stats_t m;
	audio_stream_stats_t a;

	d890uv_mic_stats(&m);
	d890uv_audio.stream_stats(&a);
	dl_fmt(buf, len, "mic=%u,%lu,%lu,%lu,%lu,%lu,%lu,%d", (unsigned)m.running, (unsigned long)a.blocks,
	       (unsigned long)a.late, (unsigned long)a.dropped, (unsigned long)m.failed, (unsigned long)m.read_us,
	       (unsigned long)m.read_max_us, (int)m.peak);
#else
	dl_fmt(buf, len, "mic.built=0");
#endif
}

// The option board link (optb_link.h): presence, frames, bad bytes, resends, packets, FCS errors
static void line_optb(char *buf, uint8_t len)
{
#if CONFIG_APRS_RX || CONFIG_BT
	const optb_link_t *o = (const optb_link_t *)d890uv_optb_state();

	dl_fmt(buf, len, "optb=%u,%lu,%lu,%lu,%lu,%lu", (unsigned)o->presence, (unsigned long)o->frames,
	       (unsigned long)o->bad, (unsigned long)o->resends, (unsigned long)o->packets, (unsigned long)o->fcs_errors);
#else
	dl_fmt(buf, len, "optb.built=0");
#endif
}

#if !CONFIG_BT
static void line_bt(char *buf, uint8_t len)
{
	dl_fmt(buf, len, "bt.built=0");
}
#endif

static void (*const lines[])(char *buf, uint8_t len) = {
	line_mic,
	line_optb,
#if CONFIG_BT
	d890uv_bt_view,	// the Bluetooth module's serial link (bt_d890uv.c)
#else
	line_bt,
#endif
	d890uv_kt_view,	// the KTMicro receiver (radio_d890uv.c)
};
#define BOARD_LINES	(sizeof(lines) / sizeof(lines[0]))	// the board's own, then the baseband's

bool d890uv_view_line(uint8_t i, char *buf, uint8_t len)
{
	if (i >= BOARD_LINES) {
		return sct_board_view_line((uint8_t)(i - BOARD_LINES), buf, len);
	}
	lines[i](buf, len);
	return true;
}

#endif
