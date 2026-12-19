// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-32UV's board.* view rows (view_rows.h): the board's own keys, then the shared PTT gate's log from its first
// line. Rows 2 and 3 are board.ptt_gate and board.ptt_tail; an offset one short skipped ptt_gate and its nr and dr counts
#include <stdio.h>
#include <string.h>
#include "view_rows.h"
#include "input/sharedptt/shared_ptt.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
	uint8_t line = 0xFFu;

	// The board's own rows (amp_users, rx_gain) aren't the log
	for (uint8_t row = 0; row < DM32_VIEW_OWN_ROWS; row++) {
		CHECK(!dm32_view_log_row(row, &line));
	}
	CHECK(DM32_VIEW_OWN_ROWS == 2u);

	// Then the log from its first line, through the real formatter
	static shared_ptt_log_t l;
	memset(&l, 0, sizeof(l));
	static shared_ptt_t s;
	shared_ptt_line_t idle = { 0 };
	shared_ptt_log(&l, &s, false, &idle, false, 0);	// one scan, so the log has an event line
	char buf[96];
	CHECK(dm32_view_log_row(2, &line) && line == 0u);
	CHECK(shared_ptt_log_line(&l, line, buf, sizeof(buf)) && strncmp(buf, "ptt_gate=", 9) == 0);
	CHECK(strstr(buf, " nr") != NULL && strstr(buf, " dr") != NULL);
	CHECK(dm32_view_log_row(3, &line) && line == 1u);
	CHECK(shared_ptt_log_line(&l, line, buf, sizeof(buf)) && strncmp(buf, "ptt_tail=", 9) == 0);
	CHECK(dm32_view_log_row(4, &line) && line == 2u);
	CHECK(shared_ptt_log_line(&l, line, buf, sizeof(buf)) && strncmp(buf, "ptt_log", 7) == 0);

	if (failures) {
		printf("viewRowsTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("viewRowsTest: all passed\n");
	return 0;
}
