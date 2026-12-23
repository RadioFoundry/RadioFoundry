// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-32UV's board.* view rows (view_dm32.c): the board's own keys first, then the shared PTT gate's log lines
// (board.ptt_gate, board.ptt_tail, board.ptt_log0, ...) in a CONFIG_BENCH_DIAG build. Kept apart so a host test can check the mapping
#ifndef DM32_VIEW_ROWS_H
#define DM32_VIEW_ROWS_H

#include <stdbool.h>
#include <stdint.h>

// Rows view_dm32.c answers itself (amp_users, rx_gain): a key added there moves the log, so this moves with it
#define DM32_VIEW_OWN_ROWS	2u

// The log line (shared_ptt_log_line) a view row shows; false for one of the board's own rows
static inline bool dm32_view_log_row(uint8_t row, uint8_t *line)
{
	if (row < DM32_VIEW_OWN_ROWS) {
		return false;
	}
	*line = (uint8_t)(row - DM32_VIEW_OWN_ROWS);
	return true;
}

#endif
