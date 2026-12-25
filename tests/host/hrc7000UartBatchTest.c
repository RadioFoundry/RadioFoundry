// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The HR_C7000 host port's batching of a stream's characters (platform/hrc7000/uart_batch.h): the host link task runs a
// pass per frame of a stream, not per FIFO trigger, and a lone command still gets through after one quiet tick.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "../../platform/hrc7000/uart_batch.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define TICKS	4u
#define CHARS	256u

// Ticks the wait sleeps before the pass, with arrivals[] characters landing in each tick (held counts up); as uart.c,
// the wait always sleeps one tick first, then looks
static unsigned ticks_waited(const uint32_t *arrivals, unsigned n)
{
	uint32_t held = arrivals[0];
	unsigned t = 0;
	for (;;) {
		uint32_t now = held + (t + 1 < n ? arrivals[t + 1] : 0);
		t++;
		if (!hrc_uart_batch_more(held, now, t, TICKS, CHARS)) {
			return t;
		}
		held = now;
	}
}

int main(void)
{
	// A stream: 12 characters a tick keep the wait going to the tick limit
	const uint32_t stream[] = { 12, 12, 12, 12, 12, 12, 12 };
	CHECK(ticks_waited(stream, 7) == TICKS);
	// A command of 5 characters, then silence: handed over after one quiet tick
	const uint32_t cmd[] = { 5, 0, 0 };
	CHECK(ticks_waited(cmd, 3) == 1);
	// A frame that ends in the second tick: the quiet third tick ends the wait
	const uint32_t frame[] = { 60, 56, 0, 0, 0 };
	CHECK(ticks_waited(frame, 5) == 2);
	// A full batch stops the wait before the tick limit
	const uint32_t burst[] = { 200, 100, 100, 100, 100 };
	CHECK(ticks_waited(burst, 5) == 1);
	// The first look with nothing new ends it at once
	CHECK(!hrc_uart_batch_more(7, 7, 0, TICKS, CHARS));
	CHECK(hrc_uart_batch_more(0, 1, 0, TICKS, CHARS));
	CHECK(!hrc_uart_batch_more(0, 1, TICKS, TICKS, CHARS));
	CHECK(!hrc_uart_batch_more(0, CHARS, 1, TICKS, CHARS));
	printf("hrc7000UartBatchTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
