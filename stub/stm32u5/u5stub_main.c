// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 flash stub's entry and main loop (docs/spec/stub-stm32u5.md). RadioFoundry copies the image to 0x20000000
// and jumps to u5stub_entry with interrupts masked, every NVIC source off, the DMA channels stopped and the entry
// registers of u5stub_header.h (r0 flags, r1 the core clock, r2 the restart-cause word). The clocks, the GPIO levels
// and the USB core are as RadioFoundry left them. The stub never enables an interrupt: it polls the USB core and runs
// until a RESET request or a power cycle.
//
// Nothing here is a board fact. USB is the chip's OTG_FS core on PA11 / PA12, with RadioFoundry's serial number (the
// UID); the device itself is the shared one (stub/common/stubusb_dwc2.c). The bootloader's end comes from the host's
// board record (CONFIG, u5stub.h), and in layout 2 the SPI NAND's pins; until then the stub reads the internal flash
// and writes nothing (stub/common/stubeng.h).
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "stm32u5xx.h"
#include "u5stub.h"
#include "stubeng.h"
#include "u5stub_flash.h"
#include "stubusb_dwc2.h"
#include "u5stub_hw.h"

#define IDLE_MS			200u	// a request that stops arriving for this long is dropped (as the debug link's)
#define SRAM_END		0x200C0000u	// SRAM1-3's end on the STM32U575/585 (768 KB): the kept RAM lies below it
#define CLOCK_DEFAULT_HZ	4000000u	// MSIS after a reset, if RadioFoundry passed no clock

extern uint32_t _sbss, _ebss, _estack;
void stub_main(uint32_t flags, uint32_t hclk, uint32_t soft_mark, uint32_t power) __attribute__((noreturn, used));

// First bytes of the image (the linker puts .entry at 0x20000000): set the stack, keep r0-r3, go to C
__attribute__((naked, section(".entry"))) void u5stub_entry(void)
{
	__asm volatile(
		"ldr r4, =_estack\n\t"
		"mov sp, r4\n\t"
		"b stub_main\n\t"
		".ltorg\n\t");
}

// ---- freestanding C library pieces the compiler may call

void *memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = dst;
	const uint8_t *s = src;
	while (n-- > 0) {
		*d++ = *s++;
	}
	return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
	uint8_t *d = dst;
	const uint8_t *s = src;
	if (d < s) {
		while (n-- > 0) {
			*d++ = *s++;
		}
	} else {
		while (n-- > 0) {
			d[n] = s[n];
		}
	}
	return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a, *y = b;
	for (; n > 0; n--, x++, y++) {
		if (*x != *y) {
			return *x - *y;
		}
	}
	return 0;
}

void *memset(void *dst, int c, size_t n)
{
	uint8_t *d = dst;
	while (n-- > 0) {
		*d++ = (uint8_t)c;
	}
	return dst;
}

// ---- time: the cycle counter at the clock RadioFoundry left running

static uint32_t cycles_per_ms;
static uint32_t last_cyc, acc_cyc, now_ms;
static uint32_t soft_mark_addr;

// The image header (u5stub_header.h), at U5STUB_HDR_OFFSET by the linker script. RadioFoundry reads it before the copy
// and the jump (docs/spec/stub-stm32u5.md 3)
_Static_assert(sizeof(u5stub_header_t) == U5STUB_HDR_SIZE, "the image header is 16 bytes");
__attribute__((section(".stub_header"), used)) const u5stub_header_t u5stub_header = {
	.magic = U5STUB_HDR_MAGIC,
	.layout = U5STUB_HDR_LAYOUT,
	.size = U5STUB_HDR_SIZE,
	.version = U5STUB_VERSION,
	.flags = U5STUB_FLAG_FEEDS_IWDG | U5STUB_FLAG_POWER,
};

// The watchdog (IWDG): RadioFoundry started it and nothing but a reset stops it, so the stub feeds it
// everywhere it can spend time. The feed key while it isn't running does nothing
static void stub_feed(void)
{
	IWDG->KR = 0xAAAAu;
}

static void port_feed(void *ctx)
{
	(void)ctx;
	stub_feed();
}

// Every loop that waits reads the time here (the main loop, the flash busy waits, the USB waits, the delays), so it
// feeds the watchdog too
uint32_t stub_ms(void)
{
	stub_feed();
	uint32_t c = DWT->CYCCNT;
	acc_cyc += c - last_cyc;
	last_cyc = c;
	now_ms += acc_cyc / cycles_per_ms;
	acc_cyc %= cycles_per_ms;
	return now_ms;
}

void stub_delay_ms(uint32_t ms)
{
	uint32_t t0 = stub_ms();
	while (stub_ms() - t0 < ms) {
	}
}

// ---- the port the protocol engine drives

static stubeng_port_t port;

static void port_write(void *ctx, const uint8_t *buf, uint32_t n)
{
	(void)ctx;
	(void)usb_write(buf, n);
}

static void port_read(void *ctx, uint32_t addr, void *dst, uint32_t n)
{
	(void)ctx;
	memcpy(dst, (const void *)(uintptr_t)addr, n);
}

static bool port_erase(void *ctx, unsigned sector)
{
	(void)ctx;
	return u5flash_erase(stubeng_sector_addr(&port.flash, sector));
}

static bool port_program(void *ctx, uint32_t addr, const uint32_t *words, uint32_t n)
{
	(void)ctx;
	return u5flash_program(addr, words, n);
}

static bool port_xread(void *ctx, uint32_t addr, void *dst, uint32_t n)
{
	(void)ctx;
	return stubnand_read(addr, dst, n);
}

// CONFIG: the board record gives the bootloader's end and, in layout 2, an SPI NAND: the external memory, read only.
// A NAND that doesn't answer leaves the external memory absent (xsize 0), the rest of the record applied
static bool port_configure(void *ctx, const uint8_t *rec, uint32_t n, stubeng_config_t *out)
{
	(void)ctx;
	u5_board_t b;
	if (!u5_board_parse(rec, n, &b)) {
		return false;
	}
	out->app_base = b.app_base;
	if (b.nand && u5nand_init(&b, out->xid)) {
		out->xsize = (uint32_t)b.nand_cfg.mb << 20;
		port.xread = port_xread;
	}
	return true;
}

static void port_reset(void *ctx)
{
	(void)ctx;
	usb_flush(200);		// the RESET reply leaves the packet buffer first
	stub_delay_ms(20);
	if (soft_mark_addr != 0) {
		*(volatile uint32_t *)(uintptr_t)soft_mark_addr = U5STUB_SOFT_MARK;	// asked for: not the watchdog
	}
	__DSB();
	NVIC_SystemReset();
}

static stubeng_t engine;
static char serial[25];

// The soft mark goes above the stub's own RAM (the kept words lie at the top of SRAM on every board), never into it
static bool soft_mark_ok(uint32_t a)
{
	return a % 4u == 0 && a >= (uint32_t)(uintptr_t)&_estack && a < SRAM_END;
}

void stub_main(uint32_t flags, uint32_t hclk, uint32_t soft_mark, uint32_t r3)
{
	stub_feed();			// first: RadioFoundry stretched the watchdog for the copy and the jump, nothing more
	for (uint32_t *p = &_sbss; p < &_ebss; p++) {
		*p = 0;
	}
	soft_mark_addr = soft_mark_ok(soft_mark) ? soft_mark : 0;
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CYCCNT = 0;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	cycles_per_ms = (hclk != 0 ? hclk : CLOCK_DEFAULT_HZ) / 1000u;
	u5stub_power_init(flags, r3);

	uint16_t flash_kb = *(volatile const uint16_t *)FLASHSIZE_BASE;
	u5flash_init(flash_kb);
	u5stub_serial(serial);
	port.name = U5STUB_NAME;
	port.version = U5STUB_VERSION;
	port.magic = U5STUB_MAGIC;
	port.flash = u5_flash(flash_kb);
	port.peek = u5_peek_ranges;
	port.npeek = sizeof(u5_peek_ranges) / sizeof(u5_peek_ranges[0]);
	port.write = port_write;
	port.read = port_read;
	port.erase = port_erase;
	port.program = port_program;
	port.reset = port_reset;
	port.configure = port_configure;
	port.feed = port_feed;
	if (usb_start((flags & U5STUB_ENTRY_USB_ADOPT) != 0, serial)) {
		port.flags |= U5_HELLO_USB_ADOPTED;
	}
	stubeng_init(&engine, &port);

	uint32_t last_rx = stub_ms();
	for (;;) {
		uint8_t buf[64];
		usb_poll();
		u5stub_power_poll();
		uint32_t n = usb_read(buf, sizeof(buf));
		if (n > 0) {
			stubeng_feed(&engine, buf, n);
			last_rx = stub_ms();
		} else if (stub_ms() - last_rx > IDLE_MS) {
			stubeng_idle(&engine);
			last_rx = stub_ms();
		}
	}
}
