// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32U5 internal flash: page erase and quad-word program through the non-secure flash registers (RM0456, embedded
// flash memory: the NSKEYR key sequence, NSCR PER / PNB / BKER / STRT and PG, the NSSR busy, write-buffer and error
// flags, written 1 to clear). With TrustZone off (TZEN 0) every page is non-secure. The two banks are half the flash
// each; with the option bit SWAP_BANK set, the bank at 0x08000000 is bank 2, so BKER names the physical bank. The stub
// runs from SRAM, so the CPU keeps going while the flash is busy; the erase wait services USB meanwhile. The
// instruction cache also caches the flash's data reads, so it is invalidated after every change. Nothing here touches
// the option bytes.
#include "stm32u5xx.h"
#include "u5stub.h"
#include "u5stub_flash.h"
#include "stubusb_dwc2.h"

#define SR_ERRORS	(FLASH_NSSR_OPERR | FLASH_NSSR_PROGERR | FLASH_NSSR_WRPERR | FLASH_NSSR_PGAERR | \
			 FLASH_NSSR_SIZERR | FLASH_NSSR_PGSERR)
#define SR_BUSY		(FLASH_NSSR_BSY | FLASH_NSSR_WDW)
#define KEY1		0x45670123u
#define KEY2		0xCDEF89ABu
#define ERASE_MS	100u	// one page: a few ms in the data sheet; more before calling it failed
#define PROGRAM_MS	10u	// one quad-word: tens of us
#define CACHE_SPINS	100000u

static uint32_t bank_size;	// bytes in one bank: half the flash

static bool unlock(void)
{
	if (FLASH->NSCR & FLASH_NSCR_LOCK) {
		FLASH->NSKEYR = KEY1;
		FLASH->NSKEYR = KEY2;
	}
	return (FLASH->NSCR & FLASH_NSCR_LOCK) == 0;
}

static void lock(void)
{
	FLASH->NSCR = FLASH_NSCR_LOCK;
}

static bool wait_idle(uint32_t ms, bool poll_usb)
{
	uint32_t t0 = stub_ms();
	while (FLASH->NSSR & SR_BUSY) {
		if (poll_usb) {
			usb_poll();
		}
		if (stub_ms() - t0 > ms) {
			return false;
		}
	}
	return (FLASH->NSSR & SR_ERRORS) == 0;
}

// Reads after a change see the flash, not what the cache kept (a no-op with the cache off)
static void cache_invalidate(void)
{
	if ((ICACHE->CR & ICACHE_CR_EN) == 0) {
		return;
	}
	ICACHE->CR |= ICACHE_CR_CACHEINV;
	for (uint32_t i = 0; i < CACHE_SPINS && (ICACHE->SR & ICACHE_SR_BUSYF); i++) {
	}
	ICACHE->FCR = ICACHE_FCR_CBSYENDF;
}

void u5flash_init(uint16_t flash_kb)
{
	bank_size = (uint32_t)flash_kb * 1024u / 2u;
	lock();
}

static bool start(void)
{
	if (FLASH->NSSR & SR_BUSY) {
		return false;
	}
	FLASH->NSSR = SR_ERRORS | FLASH_NSSR_EOP;
	return unlock();
}

bool u5flash_erase(uint32_t addr)
{
	uint32_t off = addr - U5_FLASH_START;
	if (bank_size == 0 || !start()) {
		return false;
	}
	bool second = off >= bank_size;
	if (FLASH->OPTR & FLASH_OPTR_SWAP_BANK) {
		second = !second;
	}
	uint32_t page = (off % bank_size) / U5_SECTOR_SIZE;
	FLASH->NSCR = FLASH_NSCR_PER | (page << FLASH_NSCR_PNB_Pos) | (second ? FLASH_NSCR_BKER : 0u);
	FLASH->NSCR |= FLASH_NSCR_STRT;
	__DSB();
	bool ok = wait_idle(ERASE_MS, true);
	lock();
	cache_invalidate();
	return ok;
}

// Quad-words: the four stores of one fill the write buffer, which then programs by itself
bool u5flash_program(uint32_t addr, const uint32_t *words, uint32_t n)
{
	if (addr % U5_PROG_UNIT != 0 || n % 4u != 0 || !start()) {
		return false;
	}
	FLASH->NSCR = FLASH_NSCR_PG;
	bool ok = true;
	for (uint32_t i = 0; i < n && ok; i += 4u) {
		volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)(addr + 4u * i);
		for (uint32_t k = 0; k < 4u; k++) {
			dst[k] = words[i + k];
		}
		__DSB();
		ok = wait_idle(PROGRAM_MS, false);
	}
	lock();
	cache_invalidate();
	return ok;
}
