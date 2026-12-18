// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: updating itself over USB, so a new build goes on without holding PTT + PF3.
//
// The new image comes in over the debug link into the second flash bank (0x08080000, unused by this firmware), is
// checked there (length, CRC-32, a vector table for 0x08004000), and only then copied over the running program by a
// routine that runs from RAM with interrupts off. The mic's startup program (0x08000000-0x08003FFF) is never in reach:
// every erase and write checks its address against the two windows below first. If the copy is cut short (power
// lost), the startup program's update mode (PTT + PF3 + power) still puts any build back, as before.
#include <stdint.h>
#include <stdbool.h>
#include "hw.h"
#include "selfupd.h"
#include "settings.h"

#define REG32(a)	(*(volatile uint32_t *)(a))
// The flash controller: bank 1 (0x08000000-0x0807FFFF) and bank 2 (0x08080000-), F1 XL-style register pairs
#define FL_UNLOCK(b)	REG32(0x40022004u + 0x40u * (b))
#define FL_STS(b)	REG32(0x4002200Cu + 0x40u * (b))
#define FL_CTRL(b)	REG32(0x40022010u + 0x40u * (b))
#define FL_ADDR(b)	REG32(0x40022014u + 0x40u * (b))
#define CTRL_FPRGM	(1u << 0)
#define CTRL_SECERS	(1u << 1)
#define CTRL_ERSTR	(1u << 6)
#define CTRL_OPLK	(1u << 7)
#define STS_OBF		(1u << 0)
#define STS_ERR		((1u << 2) | (1u << 4))	// program error (not erased), write protected
#define STS_ODF		(1u << 5)
#define SECTOR		2048u

#define APP		0x08004000u
#define APP_MAX		(0x08040000u - APP)	// 240 KB: the program (75 KB now); bank 2 past the staging area holds the
					// menu cache (mcache.c, from 0x080C0000)
#define STAGE		0x08080000u
#define IWDG_KR		REG32(0x40003000u)

static uint32_t want_size, want_crc, got;	// the image being received
static bool staged_ok;

// ---- flash, from flash (bank 2 only, while the program runs from bank 1) ----
static bool stage_addr_ok(uint32_t a, uint32_t n)
{
	return a >= STAGE && n <= APP_MAX && a + n <= STAGE + APP_MAX;
}

static bool fl_wait(unsigned b)
{
	for (uint32_t t = 0; (FL_STS(b) & STS_OBF) != 0u; t++) {
		if ((t & 0x3FFu) == 0u) {
			wdg_kick();
		}
		if (t > 20000000u) {
			return false;
		}
	}
	bool ok = (FL_STS(b) & STS_ERR) == 0u;
	FL_STS(b) = STS_ERR | STS_ODF;		// cleared by writing 1
	return ok;
}

static void fl_unlock(unsigned b)
{
	if ((FL_CTRL(b) & CTRL_OPLK) != 0u) {
		FL_UNLOCK(b) = 0x45670123u;
		FL_UNLOCK(b) = 0xCDEF89ABu;
	}
}

static bool stage_erase(uint32_t a)
{
	flash2_settle();	// a menu cache erase still running on bank 2
	if (!stage_addr_ok(a, SECTOR)) {
		return false;
	}
	fl_unlock(1);
	FL_CTRL(1) |= CTRL_SECERS;
	FL_ADDR(1) = a;
	FL_CTRL(1) |= CTRL_ERSTR;
	bool ok = fl_wait(1);
	FL_CTRL(1) &= ~CTRL_SECERS;
	FL_CTRL(1) |= CTRL_OPLK;
	for (uint32_t i = 0; ok && i < SECTOR; i += 4u) {
		ok = REG32(a + i) == 0xFFFFFFFFu;
	}
	return ok;
}

static bool stage_write(uint32_t a, const uint8_t *p, unsigned n)
{
	if ((a & 3u) != 0u || !stage_addr_ok(a, n)) {
		return false;
	}
	fl_unlock(1);
	FL_CTRL(1) |= CTRL_FPRGM;
	bool ok = true;
	for (unsigned i = 0; ok && i < n; i += 4u) {
		uint32_t w = 0xFFFFFFFFu;
		for (unsigned k = 0; k < 4u && i + k < n; k++) {
			w = (w & ~(0xFFu << (8u * k))) | ((uint32_t)p[i + k] << (8u * k));
		}
		REG32(a + i) = w;
		ok = fl_wait(1) && REG32(a + i) == w;
	}
	FL_CTRL(1) &= ~CTRL_FPRGM;
	FL_CTRL(1) |= CTRL_OPLK;
	return ok;
}

static uint32_t crc32(uint32_t a, uint32_t n)
{
	uint32_t c = 0xFFFFFFFFu;
	for (uint32_t i = 0; i < n; i++) {
		c ^= *(const volatile uint8_t *)(a + i);
		for (int k = 0; k < 8; k++) {
			c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
		}
		if ((i & 0xFFFu) == 0u) {
			wdg_kick();
		}
	}
	return ~c;
}

// ---- the commands (the debug link's 0x42) ----
unsigned su_begin(uint32_t size, uint32_t crc)
{
	staged_ok = false;
	got = 0;
	if (size < 64u || size > APP_MAX || (size & 3u) != 0u) {
		return SU_BAD_SIZE;
	}
	for (uint32_t a = STAGE; a < STAGE + size; a += SECTOR) {
		if (!stage_erase(a)) {
			return SU_FLASH;
		}
	}
	want_size = size;
	want_crc = crc;
	return SU_OK;
}

unsigned su_data(uint32_t off, const uint8_t *p, unsigned n)
{
	if (want_size == 0u || off != got || (n & 3u) != 0u || off + n > want_size) {
		return SU_ORDER;
	}
	if (!stage_write(STAGE + off, p, n)) {
		return SU_FLASH;
	}
	got += n;
	return SU_OK;
}

unsigned su_check(void)
{
	staged_ok = false;
	if (want_size == 0u || got != want_size) {
		return SU_ORDER;
	}
	if (crc32(STAGE, want_size) != want_crc) {
		return SU_CRC;
	}
	// A vector table for this place: the stack in RAM (as the startup program checks it), the reset handler inside
	// the image, in Thumb code
	uint32_t sp = REG32(STAGE), rst = REG32(STAGE + 4u);
	if ((sp & 0x2FFE0000u) != 0x20000000u || (rst & 1u) == 0u || rst < APP || rst >= APP + want_size) {
		return SU_IMAGE;
	}
	staged_ok = true;
	return SU_OK;
}

uint32_t su_received(void)
{
	return got;
}

bool su_ready(void)
{
	return staged_ok;
}

// ---- the copy: from RAM, interrupts off, nothing from flash called (the program under it is being replaced) ----
__attribute__((section(".ramfunc"), noinline, used, noreturn)) static void copy_ram(uint32_t n)
{
	__asm volatile("cpsid i");
	if (FL_CTRL(0) & CTRL_OPLK) {
		FL_UNLOCK(0) = 0x45670123u;
		FL_UNLOCK(0) = 0xCDEF89ABu;
	}
	for (int tries = 0; tries < 2; tries++) {
		bool ok = true;
		for (uint32_t a = APP; a < APP + n; a += SECTOR) {
			if (a < APP || a >= APP + APP_MAX) {	// never below the program's own start
				break;
			}
			IWDG_KR = 0xAAAAu;
			FL_CTRL(0) |= CTRL_SECERS;
			FL_ADDR(0) = a;
			FL_CTRL(0) |= CTRL_ERSTR;
			while (FL_STS(0) & STS_OBF) {
				IWDG_KR = 0xAAAAu;
			}
			FL_STS(0) = STS_ERR | STS_ODF;
			FL_CTRL(0) &= ~CTRL_SECERS;
		}
		FL_CTRL(0) |= CTRL_FPRGM;
		for (uint32_t i = 0; i < n; i += 4u) {
			uint32_t w = REG32(STAGE + i);
			REG32(APP + i) = w;
			while (FL_STS(0) & STS_OBF) {
			}
			FL_STS(0) = STS_ERR | STS_ODF;
			if ((i & 0x3FFu) == 0u) {
				IWDG_KR = 0xAAAAu;
			}
		}
		FL_CTRL(0) &= ~CTRL_FPRGM;
		for (uint32_t i = 0; i < n; i += 4u) {
			if (REG32(APP + i) != REG32(STAGE + i)) {
				ok = false;
				break;
			}
		}
		if (ok) {
			break;
		}
	}
	FL_CTRL(0) |= CTRL_OPLK;
	// Restart: the startup program starts the new image (or, if the copy failed twice, its update mode still works)
	__asm volatile("dsb");
	REG32(0xE000ED0Cu) = 0x05FA0004u;
	for (;;) {
	}
}

void su_apply(void)
{
	if (!staged_ok) {
		return;
	}
	void (*volatile go)(uint32_t) = copy_ram;	// a pointer: RAM is out of a direct branch's reach from flash
	go(want_size);
}
