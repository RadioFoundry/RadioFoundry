// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DB25-D BL2 (boot/README.md): drives the transmitter off, holds the power latch once the power key is down or the
// start is a restart, then offers the boot ROM's handshake on UART1 (the K1 programming cable; boot/hrc7000/stage.c).
// Without a host it goes on to the application. On that path only the power latch, the transmitter pins and the clock
// gates are changed, to what the application sets them to itself.
#define STAGE_UART		0x14040000u	// UART1
// IO_DIPLEX0 bits 9 / 10: 1 = PTA9 / PTA10 are GPIO, 0 = UART1 RXD / TXD
#define STAGE_UART_PINS()	wr(IO_DIPLEX0, rd(IO_DIPLEX0) & ~0x600u)

#include "../hrc7000/stage.c"
#include "../../hal/hal_crash.h"

#define KEY		(1u << 12)	// PTB12 reads low while the power key is down
#define LATCH		(1u << 13)	// PTB13 high keeps the radio on once the power key is let go
#define GPIO_EXT	0x50u		// a bank's pin levels
// Reads of the key in a row that must be low before it counts as pressed. A spike on the line while the supply comes
// up must not start the radio. The time is a radio's, not a measurement: with 20000 a press had to last close to a
// second, with 2000 a short press is enough (2027-01-02). A read here takes far longer than HS_SPINS suggests
#define KEY_SETTLE	2000u
// The transmitter's pins (hardware-db25d.md 3.2, boards/db25d/pins.h): PTA26 UHF PA select, PTA27 TX supply A, PTB2 TX
// supply B, PTB3 VHF PA select, all low = off; PTA23 high = receive. A soft reset can leave them as they were, and the
// stage may wait here for the power key or a host, so they go off before anything that takes time
// (docs/spec/crash-log.md 8)
#define TX_OFF_A	((1u << 26) | (1u << 27))
#define RX_ON_A		(1u << 23)
#define TX_OFF_B	((1u << 2) | (1u << 3))

// A restart, not a new supply: RadioFoundry has run since the supply came up (its start-up stamps the magic), or
// software asked for this reset (the application's reboot, a stub's reset after an install). The chip keeps no reset
// cause, so the kept words are all there is to go by (docs/spec/crash-log.md 1.3)
static int restarted(void)
{
	return rd(KEPT_BOOT) == CRASH_BOOT_MAGIC || crash_soft_tagged(rd(KEPT_BOOT + 4u));
}

// The power key pressed: PTB12 low KEY_SETTLE reads in a row. Without wait, false at the first high read. With it,
// this is a mobile whose supply was connected with the key up, which is not the radio being switched on: the latch
// goes low, and the stage stays here until the key is pressed. A key already down never sees the latch low. The loader
// may have left the watchdog running, and nothing else feeds it here; a knock does nothing while it is off
static int power_key(int wait)
{
	for (uint32_t low = 0; low < KEY_SETTLE;) {
		wr(WDT + 0x00, 0x5ADA7200u);
		wr(WDT + 0x14, 0x55AADD22u);
		wr(WDT + 0x00, 0);
		if (!(rd(GPIOB + GPIO_EXT) & KEY)) {
			low++;
			continue;
		}
		if (!wait) {
			return 0;
		}
		low = 0;
		wr(GPIOB, rd(GPIOB) & ~LATCH);	// level first, then output
		wr(GPIOB + 4, rd(GPIOB + 4) | LATCH);
	}
	return 1;
}

void boot_main(void)
{
	wr(GPIOA, (rd(GPIOA) & ~TX_OFF_A) | RX_ON_A);	// level first, then output: the pins never glitch
	wr(GPIOA + 4, rd(GPIOA + 4) | TX_OFF_A | RX_ON_A);
	wr(GPIOB, rd(GPIOB) & ~TX_OFF_B);
	wr(GPIOB + 4, rd(GPIOB + 4) | TX_OFF_B);
	wr(GPIOB + 4, rd(GPIOB + 4) & ~KEY);
	// The key first: a press starts the radio whatever the kept memory holds, and without reading it. With the key up,
	// the restart cause's words, which are in the modem's SRAM. Every clock gate on before they are read, as the
	// application has them when it reads the same words: what the loader leaves on isn't known (uart_setup() turns
	// them on only when the loader left the UART alone)
	if (!power_key(0)) {
		wr(CLK_GATES, 0xFFFFFFFFu);
		if (!restarted()) {
			(void)power_key(1);
		}
	}
	wr(GPIOB, rd(GPIOB) | LATCH);		// the same for the latch: it never goes low on the way
	wr(GPIOB + 4, rd(GPIOB + 4) | LATCH);
	uart_setup();
	while (!handshake()) {
		boot_resume();			// starts the application; returns only when there is none
	}
	for (;;) {
		frame();
	}
}
