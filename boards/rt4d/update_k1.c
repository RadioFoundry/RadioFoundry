// SPDX-License-Identifier: MIT
// RT-4D resident K1 diagnostics/update engine.
//
// The updater lives at the top 8 KiB of application flash (0x0803E000..0x0803FFFF). A normal firmware update
// rewrites only 0x08002800..0x0803DFFF, so this engine survives and can always be entered from the running app.
// It speaks a small binary frame protocol over K1 (USART6, 115200 8N1):
//   host->radio  A5 5A type len_lo len_hi payload... crc32(LE, over type..payload)
//   radio->host  A5 5A (type|0x80) len_lo len_hi payload... crc32(LE)
// Ops: 01 INFO, 02 ERASE(len), 03 WRITE(addr + up to 512 data bytes), 04 READ(addr + len<=512),
//      05 FINISH(addr,len,crc32), 06 REBOOT. The engine never writes outside the app window and keeps the
//      factory bootloader (0x08000000..0x080027FF) and updater region intact. Everything here is freestanding
//      (no libc calls) because the app region may be erased while it runs.
#include <stdint.h>
#include <stdbool.h>
#include "at32f423.h"
#include "update_k1.h"

#define FLASH_UNLOCK	(*(volatile uint32_t *)0x40023C04u)
#define FLASH_STS	(*(volatile uint32_t *)0x40023C0Cu)
#define FLASH_CTRL	(*(volatile uint32_t *)0x40023C10u)
#define FLASH_ADDR	(*(volatile uint32_t *)0x40023C14u)
#define F_STS_BUSY	(1u << 0)
#define F_STS_PGMERR	(1u << 2)
#define F_STS_EPPERR	(1u << 4)
#define F_STS_ODF	(1u << 5)
#define F_STS_CLEAR	(F_STS_PGMERR | F_STS_EPPERR | F_STS_ODF)
#define F_CTRL_FPRGM	(1u << 0)
#define F_CTRL_SECERS	(1u << 1)
#define F_CTRL_ERSTR	(1u << 6)
#define F_CTRL_OPLK	(1u << 7)
#define F_KEY1		0x45670123u
#define F_KEY2		0xCDEF89ABu
#define CYCLES_PER_MS	144000u
#define UPDATE_SECTION	__attribute__((section(".updater"), noinline, used))

static uint8_t rxbuf[RT4D_KUPD_MAX_DATA + 8u];

static UPDATE_SECTION void upd_feed(void)
{
	WDT_CMD = 0xAAAAu;
}

static UPDATE_SECTION bool upd_elapsed(uint32_t start, uint32_t ms)
{
	uint64_t elapsed = (uint32_t)(DWT->CYCCNT - start);
	return elapsed >= (uint64_t)ms * CYCLES_PER_MS;
}

static UPDATE_SECTION void upd_delay_ms(uint32_t ms)
{
	uint32_t start = DWT->CYCCNT;
	while (!upd_elapsed(start, ms)) {
		upd_feed();
	}
}

static UPDATE_SECTION void upd_reset(void)
{
	*(volatile uint32_t *)0xE000ED0Cu = 0x05FA0004u;	/* SCB->AIRCR: VECTKEY | SYSRESETREQ */
	__DSB();
	for (;;) {
	}
}

static UPDATE_SECTION void upd_put(uint8_t c)
{
	while ((USART6->STS & USART_STS_TDBE) == 0u) {
		upd_feed();
	}
	USART6->DT = c;
}

static UPDATE_SECTION bool upd_get(uint8_t *out, uint32_t timeout_ms)
{
	uint32_t start = DWT->CYCCNT;
	for (;;) {
		uint32_t st = USART6->STS;
		if ((st & (USART_STS_PERR | USART_STS_FERR | USART_STS_NERR | USART_STS_ROERR)) != 0u) {
			(void)USART6->DT;	// clears the error flags
		} else if ((st & USART_STS_RDBF) != 0u) {
			*out = (uint8_t)USART6->DT;
			return true;
		}
		if (upd_elapsed(start, timeout_ms)) {
			return false;
		}
		upd_feed();
	}
}

static UPDATE_SECTION uint32_t upd_crc32(uint32_t crc, const uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		crc ^= p[i];
		for (uint8_t b = 0; b < 8u; b++) {
			crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
		}
	}
	return crc;
}

static UPDATE_SECTION uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static UPDATE_SECTION void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

// Stream the reply frame out directly instead of assembling it in a 528-byte txbuf: the updater's RAM use
// matters beside the P25 audio bridge, and the CRC covers the same header/payload bytes on the wire.
static UPDATE_SECTION void upd_send(uint8_t type, const uint8_t *payload, uint16_t len)
{
	uint8_t hdr[3] = { (uint8_t)(type | 0x80u), (uint8_t)len, (uint8_t)(len >> 8) };
	uint32_t crc = 0xFFFFFFFFu;

	crc = upd_crc32(crc, hdr, 3u);
	if (len != 0u && payload != (const uint8_t *)0) {
		crc = upd_crc32(crc, payload, len);
	}
	crc ^= 0xFFFFFFFFu;
	upd_put(RT4D_KUPD_SYNC0);
	upd_put(RT4D_KUPD_SYNC1);
	for (uint8_t i = 0; i < 3u; i++) {
		upd_put(hdr[i]);
	}
	for (uint16_t i = 0; i < len && payload != (const uint8_t *)0; i++) {
		upd_put(payload[i]);
	}
	upd_put((uint8_t)crc);
	upd_put((uint8_t)(crc >> 8));
	upd_put((uint8_t)(crc >> 16));
	upd_put((uint8_t)(crc >> 24));
}

static UPDATE_SECTION void upd_reply_status(uint8_t type, uint8_t status)
{
	upd_send(type, &status, 1u);
}

static UPDATE_SECTION bool upd_flash_unlock(void)
{
	if ((FLASH_CTRL & F_CTRL_OPLK) != 0u) {
		FLASH_UNLOCK = F_KEY1;
		FLASH_UNLOCK = F_KEY2;
	}
	return (FLASH_CTRL & F_CTRL_OPLK) == 0u;
}

static UPDATE_SECTION void upd_flash_lock(void)
{
	FLASH_CTRL = F_CTRL_OPLK;
}

static UPDATE_SECTION bool upd_flash_wait(uint32_t ms)
{
	uint32_t start = DWT->CYCCNT;
	while ((FLASH_STS & F_STS_BUSY) != 0u) {
		upd_feed();
		if (upd_elapsed(start, ms)) {
			return false;
		}
	}
	return (FLASH_STS & (F_STS_PGMERR | F_STS_EPPERR)) == 0u;
}

static UPDATE_SECTION bool upd_erase_page(uint32_t addr)
{
	if ((addr < RT4D_KUPD_APP_BASE) || (addr >= RT4D_KUPD_APP_LIMIT) ||
	    (addr & (RT4D_KUPD_PAGE_SIZE - 1u)) != 0u) {
		return false;
	}
	if ((FLASH_STS & F_STS_BUSY) != 0u) {
		return false;
	}
	FLASH_STS = F_STS_CLEAR;
	if (!upd_flash_unlock()) {
		return false;
	}
	FLASH_CTRL = F_CTRL_SECERS;
	FLASH_ADDR = addr;
	FLASH_CTRL = F_CTRL_SECERS | F_CTRL_ERSTR;
	__DSB();
	bool ok = upd_flash_wait(500u);
	upd_flash_lock();
	if (!ok) {
		return false;
	}
	for (uint32_t off = 0; off < RT4D_KUPD_PAGE_SIZE; off += 4u) {
		if (*(const volatile uint32_t *)(addr + off) != 0xFFFFFFFFu) {
			return false;
		}
	}
	return true;
}

static UPDATE_SECTION bool upd_program_words(uint32_t addr, const uint8_t *data, uint16_t len)
{
	if ((addr < RT4D_KUPD_APP_BASE) || (addr + len > RT4D_KUPD_APP_LIMIT) ||
	    (addr & 1u) != 0u || (len == 0u) || (len & 1u) != 0u) {
		return false;
	}
	if ((FLASH_STS & F_STS_BUSY) != 0u) {
		return false;
	}
	if (!upd_flash_unlock()) {
		return false;
	}
	bool ok = true;
	/* Halfword program, FPRGM set around each store and cleared after the
	 * wait: the vendor bootloader does exactly this (strh), and a 32-bit
	 * store here leaves the flash controller in a bad state. */
	for (uint16_t i = 0; i < len && ok; i += 2u) {
		uint16_t h = (uint16_t)(data[i] | ((uint16_t)data[i + 1u] << 8));
		FLASH_STS = F_STS_CLEAR;
		FLASH_CTRL |= F_CTRL_FPRGM;
		*(volatile uint16_t *)(addr + i) = h;
		__DSB();
		ok = upd_flash_wait(20u);
		FLASH_CTRL &= ~F_CTRL_FPRGM;
		if (ok && *(const volatile uint16_t *)(addr + i) != h) {
			ok = false;
		}
	}
	upd_flash_lock();
	return ok;
}

static UPDATE_SECTION bool upd_handle(uint8_t type, uint16_t len)
{
	if (type == RT4D_KUPD_T_INFO) {
		uint8_t p[24];
		p[0] = 'R'; p[1] = 'T'; p[2] = '4'; p[3] = 'D';
		p[4] = 1u;
		p[5] = 0u;
		p[6] = (uint8_t)RT4D_KUPD_PAGE_SIZE;
		p[7] = (uint8_t)(RT4D_KUPD_PAGE_SIZE >> 8);
		put32(p + 8, RT4D_KUPD_APP_BASE);
		put32(p + 12, RT4D_KUPD_APP_LIMIT);
		put32(p + 16, RT4D_KUPD_UPD_BASE);
		put32(p + 20, RT4D_KUPD_UPD_SIZE);
		upd_send(type, p, 24u);
		return true;
	}
	if (type == RT4D_KUPD_T_ERASE) {
		if (len != 4u) {
			upd_reply_status(type, 1u);
			return true;
		}
		uint32_t n = get32(rxbuf);
		if (n == 0u || n > (RT4D_KUPD_APP_LIMIT - RT4D_KUPD_APP_BASE)) {
			upd_reply_status(type, 1u);
			return true;
		}
		uint32_t pages = (n + RT4D_KUPD_PAGE_SIZE - 1u) / RT4D_KUPD_PAGE_SIZE;
		for (uint32_t i = 0; i < pages; i++) {
			if (!upd_erase_page(RT4D_KUPD_APP_BASE + i * RT4D_KUPD_PAGE_SIZE)) {
				upd_reply_status(type, 2u);
				return true;
			}
		}
		upd_reply_status(type, RT4D_KUPD_ST_OK);
		return true;
	}
	if (type == RT4D_KUPD_T_WRITE) {
		if (len < 8u || len > 4u + RT4D_KUPD_MAX_DATA) {
			upd_reply_status(type, 1u);
			return true;
		}
		uint32_t addr = get32(rxbuf);
		uint16_t dlen = (uint16_t)(len - 4u);
		if (!upd_program_words(addr, rxbuf + 4, dlen)) {
			upd_reply_status(type, 2u);
			return true;
		}
		upd_reply_status(type, RT4D_KUPD_ST_OK);
		return true;
	}
	if (type == RT4D_KUPD_T_READ) {
		if (len != 6u) {
			upd_reply_status(type, 1u);
			return true;
		}
		uint32_t addr = get32(rxbuf);
		uint16_t n = (uint16_t)(rxbuf[4] | ((uint16_t)rxbuf[5] << 8));
		if (n == 0u || n > RT4D_KUPD_MAX_DATA || addr < 0x08000000u || addr + n > 0x08040000u) {
			upd_send(type, (const uint8_t *)0, 0u);
			return true;
		}
		for (uint16_t i = 0; i < n; i++) {
			rxbuf[i] = *(const volatile uint8_t *)(addr + i);
		}
		upd_send(type, rxbuf, n);
		return true;
	}
	if (type == RT4D_KUPD_T_FINISH) {
		if (len != 12u) {
			upd_reply_status(type, 1u);
			return true;
		}
		uint32_t addr = get32(rxbuf);
		uint32_t n = get32(rxbuf + 4);
		uint32_t want = get32(rxbuf + 8);
		if (n == 0u || addr < RT4D_KUPD_APP_BASE || addr + n > RT4D_KUPD_APP_LIMIT) {
			upd_reply_status(type, 1u);
			return true;
		}
		uint32_t crc = 0xFFFFFFFFu;
		const uint8_t *p = (const uint8_t *)addr;
		for (uint32_t i = 0; i < n; i++) {
			crc ^= p[i];
			for (uint8_t b = 0; b < 8u; b++) {
				crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
			}
		}
		crc ^= 0xFFFFFFFFu;
		upd_reply_status(type, crc == want ? RT4D_KUPD_ST_OK : 3u);
		return true;
	}
	if (type == RT4D_KUPD_T_REBOOT) {
		upd_reply_status(type, RT4D_KUPD_ST_OK);
		upd_delay_ms(20u);
		upd_reset();
		return false;
	}
	upd_reply_status(type, 0x0Bu);
	return true;
}

/* Returns 1 for a valid request frame, 0 for resync noise, -1 on idle timeout. */
static UPDATE_SECTION int upd_recv_frame(uint8_t *type_out, uint16_t *len_out)
{
	uint8_t b = 0, prev = 0;
	uint32_t idle_start = DWT->CYCCNT;
	/* Find A5 5A. */
	for (;;) {
		if (!upd_get(&b, 50u)) {
			if (upd_elapsed(idle_start, 30000u)) {
				return -1;
			}
			continue;
		}
		if (prev == RT4D_KUPD_SYNC0 && b == RT4D_KUPD_SYNC1) {
			break;
		}
		prev = b;
	}
	uint8_t hdr[3];
	for (uint8_t i = 0; i < 3u; i++) {
		if (!upd_get(&hdr[i], 500u)) {
			return 0;	/* resync */
		}
	}
	uint8_t type = hdr[0];
	uint16_t len = (uint16_t)(hdr[1] | ((uint16_t)hdr[2] << 8));
	if (len > RT4D_KUPD_MAX_DATA + 8u) {
		return 0;
	}
	uint32_t crc = 0xFFFFFFFFu;
	crc = upd_crc32(crc, hdr, 3u);
	for (uint16_t i = 0; i < len; i++) {
		if (!upd_get(&rxbuf[i], 500u)) {
			return 0;
		}
	}
	uint8_t cb[4];
	for (uint8_t i = 0; i < 4u; i++) {
		if (!upd_get(&cb[i], 500u)) {
			return 0;
		}
	}
	/* Compute the payload CRC after the trailing bytes are already in RAM:
	 * the bitwise CRC takes long enough that doing it before reading cb[]
	 * lets the UART overrun on larger WRITE frames. */
	crc = upd_crc32(crc, rxbuf, len) ^ 0xFFFFFFFFu;
	if (crc != get32(cb)) {
		return 0;
	}
	*type_out = type;
	*len_out = len;
	return 1;
}

__attribute__((section(".updater"), noreturn, noinline, used))
void rt4d_k1_updater_main(void)
{
	__disable_irq();
	SysTick->CTRL = 0;
	/* Park RF/audio/baseband and show the update LED (red on, green off). */
	GPIOB->SCR = (uint32_t)(1u << 8);                                /* BK4819 CS high */
	GPIOB->SCR = (uint32_t)(1u << 1) << 16;                          /* baseband power off */
	GPIOA->SCR = (uint32_t)(1u << 2);                                /* audio mute */
	GPIOA->SCR = (uint32_t)(1u << 13);                               /* red LED on */
	GPIOA->SCR = (uint32_t)(1u << 14) << 16;                         /* green LED off */
	/* USART6 keeps the app's baud rate; poll it, no RDBF interrupt. */
	USART6->CTRL1 = 0;
	(void)USART6->STS;
	(void)USART6->DT;
	USART6->CTRL1 = USART_CTRL1_UEN | USART_CTRL1_REN | USART_CTRL1_TEN;
	upd_feed();
	/* Small settle delay so the host's first INFO request is not missed. */
	upd_delay_ms(20u);
	uint8_t type = 0;
	uint16_t len = 0;
	for (;;) {
		upd_feed();
		int r = upd_recv_frame(&type, &len);
		if (r < 0) {
			upd_reset();
		}
		if (r > 0) {
			(void)upd_handle(type, len);
		}
	}
}

// Fixed entry for app->resident-updater calls: .updater.entry is placed first in .updater at 0x0803E000 by
// memory.ld. The resident updater is preserved across app-only K1 updates, so an app must call this stable
// address; changes to the updater body (below/above) then never shift the entry the running app uses.
__attribute__((section(".updater.entry"), noreturn, noinline, used))
void rt4d_updater_entry(void)
{
	rt4d_k1_updater_main();
}
