// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 HR_C6000 bus (hardware-dm1702.md 15.11, 15.13) on the shared STM32F4 HR_C6000 ports
// (platform/stm32f4/hrc/hrc_bus.c), the same lines as the boards it was written for: the configuration port bit-banged
// on PE2 (/CS), PE3 (SCK), PE4 (MOSI), PE5 (MISO, pull-up), the voice port on SPI2 (SCK PB13, MISO PB14, MOSI PB15,
// AF5) with its chip select on PB12. The shared transfers mask the modem interrupts instead of taking a lock, so the
// DMR engine's interrupt handlers may use the bus as well as the radio task and the debug link's chip 3 (board.c).
//
// The stock firmware clocks the configuration port idling low and the voice port in SPI mode 1 at PCLK1 / 128 (15.11,
// 15.13); the shared code idles the configuration clock high and runs the voice port in mode 2. In both pairs the data
// is stable at the clock's falling edge, which is where the chip takes it. The voice port runs at PCLK1 / 32 (1.3 MHz):
// faster than the stock firmware's, well below what another board found to corrupt voice reads.
//
// PE6 is the chip's power-down line: the stock firmware pulses it high for 100 ms and leaves it low before the RF
// bring-up (15.11), and the AT1846S answers with it low.
#include "dm1702.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "hrc/hrc_bus.h"

#define PWD_PULSE_MS	100u
#define PWD_WAIT_MS	12u	// at least 10 ms after power-down goes low before the first access
#define VOICE_BR	4u	// PCLK1 / 2^(4 + 1) = 42 MHz / 32
#define CFG_HALF_NS	1000u	// configuration port at about 500 kHz until the chip's init has run: at the default's few
				// MHz it didn't answer at power-up
#define CFG_HALF_NS_RUN	250u	// about 2 MHz after it: reads and write-backs were clean down to 80 ns (bench)

static stm32_hrc_bus_cfg_t cfg = {	// the clock speeds up once the chip is initialized (dm1702_c6000_bus_run)
	.port = GPIOE,
	.cs = PIN_MASK(PIN_C6000_CS), .clk = PIN_MASK(PIN_C6000_SCK), .mosi = PIN_MASK(PIN_C6000_MOSI),
	.miso = PIN_MASK(PIN_C6000_MISO), .clk_half_ns = CFG_HALF_NS,
	.voice_spi = SPI2, .voice_br = VOICE_BR,
	.voice_cs_port = PIN_PORT(PIN_C6000_VCS), .voice_cs = PIN_MASK(PIN_C6000_VCS),
};
static hrc_bus_t bus;
static bool bus_ready;

static void bus_init(void)
{
	if (!bus_ready) {
		RCC->APB1ENR |= RCC_APB1ENR_SPI2EN;
		(void)RCC->APB1ENR;
		stm32_pin_af(PIN_PORT(PIN_C6000_VSCK), PIN_MASK(PIN_C6000_VSCK) | PIN_MASK(PIN_C6000_VMISO) |
			     PIN_MASK(PIN_C6000_VMOSI), GPIO_AF5_SPI2, false, GPIO_NOPULL);
		stm32_hrc_bus_init(&cfg, &bus);
		bus_ready = true;
	}
}

const hrc_bus_t *dm1702_c6000_power_up(void)
{
	bus_init();
	stm32_pin_out(PIN_PORT(PIN_C6000_PWD), PIN_MASK(PIN_C6000_PWD), true, false);
	hal_delay_ms(PWD_PULSE_MS);
	PIN_WRITE(PIN_C6000_PWD, false);
	hal_delay_ms(PWD_WAIT_MS);
	return &bus;
}

// The debug link's chip 3 (board.c): page and register as the chip numbers them
void dm1702_c6000_bus_run(void)
{
	cfg.clk_half_ns = CFG_HALF_NS_RUN;
}

#if CONFIG_AUDIO_PROBE
// Bench: the configuration clock's half period (0 keeps it); returns the one in force
uint16_t dm1702_c6000_half_ns(uint16_t ns)
{
	if (ns != 0) {
		cfg.clk_half_ns = ns;
	}
	return cfg.clk_half_ns;
}

// len bytes from reg of a page in one configuration port transaction (the audio probe: the prompt tone FIFO, page 3
// address 0, which the stock firmware fills this way, 15.13)
bool dm1702_c6000_burst(uint8_t page, uint8_t reg, const uint8_t *buf, uint16_t len)
{
	if (page > 7) {
		return false;
	}
	bus_init();
	uint8_t hdr[2] = { page, reg };
	return bus.transfer(bus.ctx, hdr, 2, buf, NULL, len);
}
#endif

bool dm1702_c6000_reg(uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	if (page > 7) {
		return false;
	}
	bus_init();
	uint8_t hdr[2] = { (uint8_t)(write ? page : (0x80u | page)), reg };
	uint8_t v = (uint8_t)*val;
	bool ok = bus.transfer(bus.ctx, hdr, 2, write ? &v : NULL, write ? NULL : &v, 1);
	*val = v;
	return ok;
}
