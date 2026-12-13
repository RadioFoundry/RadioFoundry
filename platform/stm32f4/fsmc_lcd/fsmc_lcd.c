// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An 8080 LCD on FSMC bank 1 as the st7735 driver's bus (fsmc_lcd.h)
#include "fsmc_lcd.h"
#include "hal_time.h"

#define FSMC_AF		12u	// GPIO_AF12_FSMC
#define BANK1		0x60000000u
#define PIN_NOE		GPIO_PIN_4	// PD4
#define PIN_NWE		GPIO_PIN_5	// PD5
#define PIN_NE1		GPIO_PIN_7	// PD7

// Reads want a longer strobe than writes (ST7735S: 45 ns RD low for the IDs, more on other controllers): at HCLK
// 168 MHz 15 cycles of address set-up, 60 of data phase (357 ns), 15 of turnaround
#define BTR_READ	((15u << FSMC_BTR1_ADDSET_Pos) | (60u << FSMC_BTR1_DATAST_Pos) | (15u << FSMC_BTR1_BUSTURN_Pos))

static const stm32_fsmc_lcd_cfg_t *cfg;
static volatile uint8_t *const cmd_addr = (volatile uint8_t *)BANK1;	// every address line low: RS low
static volatile uint8_t *data_addr;

static uint32_t pupdr_bits(uint32_t pull)
{
	return pull == GPIO_PULLUP ? 1u : pull == GPIO_PULLDOWN ? 2u : 0u;
}

// Pins in mask to the FSMC with interrupts off: the port registers are shared with other pins on PD and PE
static void pins_fsmc(GPIO_TypeDef *port, uint16_t mask, uint32_t pull)
{
	uint32_t primask = __get_PRIMASK();
	__disable_irq();
	for (uint32_t i = 0; i < 16; i++) {
		if ((mask & (1u << i)) == 0) {
			continue;
		}
		volatile uint32_t *afr = &port->AFR[i >> 3];
		uint32_t shift = (i & 7u) * 4u;
		*afr = (*afr & ~(0xFu << shift)) | (FSMC_AF << shift);
		port->OSPEEDR |= 3u << (i * 2);
		port->OTYPER &= ~(1u << i);
		port->PUPDR = (port->PUPDR & ~(3u << (i * 2))) | (pupdr_bits(pull) << (i * 2));
		port->MODER = (port->MODER & ~(3u << (i * 2))) | (2u << (i * 2));
	}
	__set_PRIMASK(primask);
}

void stm32_fsmc_lcd_init(const stm32_fsmc_lcd_cfg_t *c)
{
	cfg = c;
	data_addr = (volatile uint8_t *)(BANK1 | (1u << c->rs_line));
	if (c->cs_port != NULL) {
		stm32_pin_out(c->cs_port, c->cs_pin, true, false);
	}
	if (c->rst_port != NULL) {
		stm32_pin_out(c->rst_port, c->rst_pin, true, false);
	}
	stm32_gpio_clock(GPIOD);
	stm32_gpio_clock(GPIOE);
	stm32_gpio_clock(c->rs_port);
	__HAL_RCC_FSMC_CLK_ENABLE();
	(void)RCC->AHB3ENR;
	FSMC_Bank1->BTCR[0] &= ~FSMC_BCR1_MBKEN;
	FSMC_Bank1->BTCR[1] = ((uint32_t)c->addset << FSMC_BTR1_ADDSET_Pos) | ((uint32_t)c->datast << FSMC_BTR1_DATAST_Pos) |
			      ((uint32_t)c->busturn << FSMC_BTR1_BUSTURN_Pos);
	// SRAM type, not multiplexed, 8 bits wide (address line n is HADDR bit n), writes allowed; bit 7 is reserved and
	// reads 1 at reset
	FSMC_Bank1->BTCR[0] = FSMC_BCR1_WREN | (1u << 7) | FSMC_BCR1_MBKEN;
	pins_fsmc(GPIOD, PIN_NOE | PIN_NWE | (c->cs_port == NULL ? PIN_NE1 : 0), GPIO_NOPULL);
	pins_fsmc(c->rs_port, c->rs_pin, GPIO_NOPULL);
	pins_fsmc(GPIOD, STM32_FSMC_D0_D3, c->data_pull);
	pins_fsmc(GPIOE, STM32_FSMC_D4_D7, c->data_pull);
}

// FSMC writes are posted: give the last one time to finish on the pins before CS moves or the lock goes
static void bus_settle(void)
{
	__DSB();
	for (volatile uint32_t i = 0; i < 8; i++) {
	}
}

static void bus_begin(void)
{
	cfg->lock();
	pins_fsmc(GPIOD, STM32_FSMC_D0_D3, cfg->data_pull);
	pins_fsmc(GPIOE, STM32_FSMC_D4_D7, cfg->data_pull);
	if (cfg->cs_port != NULL) {
		stm32_pin_write(cfg->cs_port, cfg->cs_pin, false);
	}
}

static void bus_end(void)
{
	bus_settle();
	if (cfg->cs_port != NULL) {
		stm32_pin_write(cfg->cs_port, cfg->cs_pin, true);
		if (cfg->park_low) {
			__DSB();
			*data_addr = 0x00;	// panel deselected: only parks the shared lines low
		}
		bus_settle();
	}
	cfg->unlock();
}

static void bus_cmd(uint8_t c)
{
	*cmd_addr = c;
}

static void bus_data(const uint8_t *d, uint32_t n)
{
	volatile uint8_t *port = data_addr;
	for (uint32_t i = 0; i < n; i++) {
		*port = d[i];
	}
}

static void bus_pixels(const uint16_t *px, uint32_t n, bool swap_rb)
{
	volatile uint8_t *port = data_addr;
	for (uint32_t i = 0; i < n; i++) {
		uint16_t v = px[i];
		if (swap_rb) {
			v = (uint16_t)((v & 0x07E0) | (v >> 11) | (v << 11));
		}
		*port = (uint8_t)(v >> 8);
		*port = (uint8_t)v;
	}
}

static void bus_reset(bool level)
{
	if (cfg->rst_port != NULL) {
		stm32_pin_write(cfg->rst_port, cfg->rst_pin, level);
	}
}

const st7735_bus_t stm32_fsmc_lcd_bus = {
	.begin = bus_begin,
	.end = bus_end,
	.cmd = bus_cmd,
	.data = bus_data,
	.pixels = bus_pixels,
	.reset = bus_reset,
	.delay_ms = hal_delay_ms,
};

void stm32_fsmc_lcd_read(uint8_t c, uint8_t *out, uint32_t n)
{
	bus_begin();
	uint32_t btr = FSMC_Bank1->BTCR[1];
	FSMC_Bank1->BTCR[1] = BTR_READ;
	*cmd_addr = c;
	bus_settle();
	(void)*data_addr;	// dummy
	for (uint32_t i = 0; i < n; i++) {
		out[i] = *data_addr;
	}
	FSMC_Bank1->BTCR[1] = btr;
	bus_end();
}
