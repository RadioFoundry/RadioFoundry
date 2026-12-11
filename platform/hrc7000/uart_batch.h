// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Whether the host port's wait keeps collecting a stream's characters before the host link task runs a pass (uart.c).
// A wait that returned with characters pending looks again after each tick while new ones arrived in that tick, the
// batch is under max_chars and fewer than max_ticks ticks have passed. A 116-byte USRP frame at 115200 baud arrives over
// 10 ms, so one pass handles a frame where the FIFO's 4-character trigger ran a pass 29 times for it (36 % of the CPU
// for the stream alone, measured); a lone command (a few characters, then silence) is handed over after one quiet tick.
#ifndef HRC7000_UART_BATCH_H
#define HRC7000_UART_BATCH_H
#include <stdbool.h>
#include <stdint.h>

// held_before / held_now: characters in the ring before and after the tick just slept; ticks: ticks slept so far
static inline bool hrc_uart_batch_more(uint32_t held_before, uint32_t held_now, uint32_t ticks, uint32_t max_ticks,
	uint32_t max_chars)
{
	return held_now != held_before && held_now < max_chars && ticks < max_ticks;
}

#endif
