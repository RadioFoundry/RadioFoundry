// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dlog(): printf-style log lines into a small RAM ring that the debug link reads (GET_LOG, docs/spec/debuglink.md).
// Cheap: a call stores a binary record (the ms clock, the format's address, the arguments) under a short critical
// section, and the line is formatted when it is read (dl_fmt, no libc printf). The format must be a string literal. A
// %s argument in the image's read-only data is kept as its address; any other is copied, up to DLOG_LINE_MAX
// characters. From tasks only, never from an interrupt. When the ring is full the oldest lines are dropped (counted).
// Built without CONFIG_DEBUGLINK it compiles to nothing, so firmware code may call it unconditionally.
#ifndef DLOG_H
#define DLOG_H

#include <stdint.h>
#include <stddef.h>
#include "config.h"

#define DLOG_LINE_MAX	80	// characters per line, longer lines are cut
#define DLOG_RING_BYTES	2048

#if CONFIG_DEBUGLINK
void (dlog)(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// The record keeps the format's address: anything but a literal fails to compile
#define dlog(...)	(dlog)("" __VA_ARGS__)
// Take whole lines, oldest first, as "<ms> text\n", into buf (at most cap bytes). Returns the bytes taken; *more is
// set when lines remain. *dropped: lines lost to overflow since the last read (then zeroed). From one task only
size_t dlog_read(char *buf, size_t cap, uint8_t *more, uint32_t *dropped);
#else
#define dlog(...)	((void)0)
#endif

#endif
