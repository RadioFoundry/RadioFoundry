// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 flash stub's image header and entry registers (docs/spec/stub-stm32u5.md 3): the one definition shared
// by the stub (u5stub_main.c), RadioFoundry (platform/stm32u5/stub_entry.c) and the host tests. The layout is the
// other stubs' (stub/stm32f4/f4stub_header.h, stub/gd32f30x/gd32stub_header.h) with this target's own magic, so a host
// or a RadioFoundry can't take one target's image for another's. Little endian, as the image.
#ifndef U5STUB_HEADER_H
#define U5STUB_HEADER_H

#include <stdbool.h>
#include <stdint.h>

#define U5STUB_HDR_OFFSET	0x10u		// u5stub.ld places .stub_header here
#define U5STUB_HDR_MAGIC	0x48533555u	// "U5SH" in image byte order
#define U5STUB_HDR_LAYOUT	1u
#define U5STUB_HDR_SIZE	16u

// The stub's version, in the header and in HELLO (the host protocol's). 1: the first, with the shared engine's CONFIG
// and the IWDG feed
#define U5STUB_VERSION		1u
#define U5STUB_FLAG_FEEDS_IWDG		0x00000001u	// feeds the watchdog in every loop that can take time
#define U5STUB_FLAG_POWER		0x00000002u	// takes U5STUB_ENTRY_POWER

#define U5STUB_RUN_ADDR	0x20000000u	// the link address: RadioFoundry copies the image here before the jump
#define U5STUB_IMAGE_MAX	(8u * 1024u)	// u5stub.ld refuses a bigger image
// What the first stage's loader takes (HAL_REBOOT_LOADER, boot/README.md): room for a stub that outgrows what the
// application stages, up to u5stub.ld's 32 KB less a 4 KB stack
#define U5STUB_LOADER_MAX	(28u * 1024u)

// The registers at entry (Thread mode, main stack, interrupts masked, every NVIC source off):
//   r0  U5STUB_ENTRY_* flags
//   r1  the core clock in Hz, as RadioFoundry set it (the stub's timing; no crystal fact needed)
//   r2  where the stub's RESET writes U5STUB_SOFT_MARK (RadioFoundry's restart-cause word, docs/spec/crash-log.md
//       1.3), 0 for none. The address is RadioFoundry's to give: the kept RAM sits at the top of each board's SRAM
#define U5STUB_ENTRY_USB_ADOPT	0x1u	// the OTG_FS core is RadioFoundry's configured CDC-ACM device
//   r3  with U5STUB_ENTRY_POWER: the power hold output and the power switch input (U5STUB_POWER). The stub drives the
//       hold high and drops it once the switch has read off for U5STUB_POWER_OFF_MS, so the radio can still be
//       switched off while the stub runs (on external power it stays on). Without the flag r3 is ignored
#define U5STUB_ENTRY_POWER	0x2u
#define U5STUB_POWER_OFF_MS	100u
// Ports 0 = GPIOA; off_high: the switch reads high when off; pull_up: the switch input's pull-up on
#define U5STUB_POWER(hold_port, hold_pin, sw_port, sw_pin, off_high, pull_up)                                       \
	((uint32_t)(hold_port) << 12 | (uint32_t)(hold_pin) << 8 | (uint32_t)(sw_port) << 4 | (uint32_t)(sw_pin) |     \
	 ((off_high) ? 0x10000u : 0u) | ((pull_up) ? 0x20000u : 0u))
#define U5STUB_SOFT_MARK		0x54464F53u	// "SOFT", CRASH_BOOT_SOFT

typedef struct {
	uint32_t magic;		// U5STUB_HDR_MAGIC
	uint16_t layout;	// U5STUB_HDR_LAYOUT
	uint16_t size;		// U5STUB_HDR_SIZE
	uint32_t version;	// U5STUB_VERSION
	uint32_t flags;		// U5STUB_FLAG_*
} u5stub_header_t;

static inline uint32_t u5stub_hdr_le(const uint8_t *p, unsigned n)
{
	uint32_t v = 0;
	while (n-- > 0) {
		v = (v << 8) | p[n];
	}
	return v;
}

// The image may run here: it has this target's header, and with the watchdog running, the feed flag. The header is
// required either way: RadioFoundry copies the image to the run address before it jumps, and only an image built for
// that address and this chip may go there. Read byte by byte: the staging span need not be aligned
static inline bool u5stub_image_fits(const uint8_t *img, uint32_t len, bool wdt_running, uint32_t max)
{
	if (img == 0 || len < U5STUB_HDR_OFFSET + U5STUB_HDR_SIZE || len > max) {
		return false;
	}
	const uint8_t *h = img + U5STUB_HDR_OFFSET;
	if (u5stub_hdr_le(h, 4) != U5STUB_HDR_MAGIC || u5stub_hdr_le(h + 4, 2) < U5STUB_HDR_LAYOUT ||
	    u5stub_hdr_le(h + 6, 2) < U5STUB_HDR_SIZE || u5stub_hdr_le(h + 8, 4) < 1u) {
		return false;
	}
	return !wdt_running || (u5stub_hdr_le(h + 12, 4) & U5STUB_FLAG_FEEDS_IWDG) != 0;
}

static inline bool u5stub_image_ok(const uint8_t *img, uint32_t len, bool wdt_running)
{
	return u5stub_image_fits(img, len, wdt_running, U5STUB_IMAGE_MAX);
}

#endif
