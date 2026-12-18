// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The update mode's protocol engine (core/appupdate/app_update.c) on stdin / stdout, over a simulated NAND span, for
// app_update_wire_check.py to drive with the host tool, answering the identity a board gives (model and version on
// the command line). At the end of the input the span from the window's first address to its end goes to the file
// named first, erased bytes as 0xFF.
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "appupdate/app_update.h"

#define BASE	0x08000000u
#define SPAN	0x200000u
#define FIRST	0x0800C000u
#define BLOCK	0x40000u
#define PAGE	4096u

static uint8_t nand[SPAN];
static uint8_t page_buf[PAGE];

static bool begin(void)
{
	return true;
}

static bool erase(uint32_t addr)
{
	memset(nand + (addr - BASE), 0xFF, BLOCK);
	return true;
}

static bool program(uint32_t addr, const uint8_t *data)
{
	memcpy(nand + (addr - BASE), data, PAGE);
	return true;
}

static hal_app_update_t target = {
	.keys = 3,		// model and version from the command line
	.first = FIRST,
	.end = BASE + SPAN,
	.block_size = BLOCK,
	.page_size = PAGE,
	.page_buf = page_buf,
	.begin = begin,
	.erase = erase,
	.program = program,
};

static void reply(const uint8_t *buf, size_t len)
{
	if (write(1, buf, len) != (ssize_t)len) {
		_exit(2);
	}
}

static uint32_t millis(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000);
}

int main(int argc, char **argv)
{
	static app_update_t u;
	uint8_t buf[4096];
	ssize_t n;

	if (argc != 4) {
		fprintf(stderr, "usage: appUpdateSim OUT MODEL VERSION\n");
		return 2;
	}
	target.model = argv[2];
	target.version = argv[3];
	memset(nand, 0x5A, sizeof(nand));	// not erased until the engine erases
	app_update_init(&u, &target, reply);
	while ((n = read(0, buf, sizeof(buf))) > 0) {
		app_update_feed(&u, buf, (size_t)n, millis());
	}
	FILE *f = fopen(argv[1], "wb");
	if (f == NULL || fwrite(nand + (FIRST - BASE), 1, BASE + SPAN - FIRST, f) != BASE + SPAN - FIRST) {
		return 2;
	}
	fclose(f);
	return u.status == APP_UPDATE_DONE ? 0 : 1;
}
