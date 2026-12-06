// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Bring-up probe of an 8080 LCD's controller, RS line and enable lines on FSMC bank 1 (fsmc_lcd_probe.h)
#include "config.h"
#include "fsmc_lcd_probe.h"
#include "hal_time.h"
#include "display/lcd_id/lcd_id.h"
#if CONFIG_DEBUGLINK
#include "debuglink/dl_fmt.h"
#endif

#define FSMC_AF		12u	// GPIO_AF12_FSMC
#define FSMC_CTRL_PORTD	(GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_7)	// NOE, NWE, NE1
#define BANK1		0x60000000u
#define STATIC_MS	2u	// a pin's level to the bus lines, through whatever it switches
#define EN_SETTLE_MS	150u	// an enable pin's level to a panel that answers: a reset's or a supply's start-up
#define MAX_RECS	6u	// distinct non-uniform results printed in full

// The slowest the FSMC goes (RM0090, FSMC_BTR): at HCLK 168 MHz 15 cycles of address set-up (89 ns), 255 of data
// phase (1.5 us: the RD and WR strobes) and 15 of bus turnaround. Every 8080 controller's read cycle fits
static const uint32_t btr_slow = (15u << FSMC_BTR1_ADDSET_Pos) | (255u << FSMC_BTR1_DATAST_Pos) |
				 (15u << FSMC_BTR1_BUSTURN_Pos);

static volatile uint8_t *data_addr;	// the address whose line under test is high: D/C high

static void bus_cmd(uint8_t c)
{
	*(volatile uint8_t *)BANK1 = c;		// every address line low: D/C low
	__DSB();
	// FSMC writes are posted; then the pull-ups' time to lift a line the write left low, so an undriven read gives
	// 0xFF and not the command's echo. 20 us left D6 low on the first reads (owner's unit)
	hal_delay_us(100);
}

static uint8_t bus_read(void)
{
	return *data_addr;
}

static const lcd_id_bus_t bus = {
	.cmd = bus_cmd,
	.read = bus_read,
	.delay_ms = hal_delay_ms,
};

static const stm32_lcd_probe_cfg_t *cfg;
static bool probed;
static uint8_t st_base, st_lo[STM32_LCD_PROBE_MAX_RS], st_hi[STM32_LCD_PROBE_MAX_RS];
static lcd_id_t base;
// [enable pin][level][RS candidate]
static lcd_id_t cold[STM32_LCD_PROBE_MAX_EN][2][STM32_LCD_PROBE_MAX_RS];
static lcd_id_t wake[STM32_LCD_PROBE_MAX_EN][2][STM32_LCD_PROBE_MAX_RS];
// The distinct results that aren't one byte throughout, printed in full as lcd.r<n>
static const lcd_id_t *recs[MAX_RECS];
static uint8_t rec_count;
static bool rec_overflow;

static void fsmc_init(void)
{
	__HAL_RCC_FSMC_CLK_ENABLE();
	(void)RCC->AHB3ENR;
	FSMC_Bank1->BTCR[0] &= ~FSMC_BCR1_MBKEN;
	FSMC_Bank1->BTCR[1] = btr_slow;
	// SRAM type, not multiplexed, 8 bits wide (address line n is HADDR bit n), writes allowed; bit 7 is reserved and
	// reads 1 at reset
	FSMC_Bank1->BTCR[0] = FSMC_BCR1_WREN | (1u << 7) | FSMC_BCR1_MBKEN;
}

static void pin_release(const stm32_lcd_pin_t *p)
{
	stm32_pin_in(p->port, p->pin, GPIO_NOPULL);
}

static bool same_pin(const stm32_lcd_pin_t *a, const stm32_lcd_pin_t *b)
{
	return a->port == b->port && a->pin == b->pin;
}

// D0-D7 as GPIO inputs with pull-ups: each RS candidate's pin low, then high, no bus cycle
static void static_pass(void)
{
	stm32_pin_in(GPIOD, STM32_FSMC_D0_D3, GPIO_PULLUP);
	stm32_pin_in(GPIOE, STM32_FSMC_D4_D7, GPIO_PULLUP);
	hal_delay_ms(STATIC_MS);
	st_base = stm32_fsmc_data_pins();
	for (uint8_t k = 0; k < cfg->rs_count; k++) {
		const stm32_lcd_pin_t *p = &cfg->rs[k];
		stm32_pin_out(p->port, p->pin, false, false);
		hal_delay_ms(STATIC_MS);
		st_lo[k] = stm32_fsmc_data_pins();
		stm32_pin_write(p->port, p->pin, true);
		hal_delay_ms(STATIC_MS);
		st_hi[k] = stm32_fsmc_data_pins();
		pin_release(p);
		hal_delay_ms(STATIC_MS);
	}
}

static void read_through(lcd_id_t *out, const stm32_lcd_pin_t *rs, bool woken)
{
	if (rs != NULL) {
		stm32_pin_af(rs->port, rs->pin, FSMC_AF, false, GPIO_NOPULL);
		data_addr = (volatile uint8_t *)(BANK1 | (1u << rs->line));
	} else {
		data_addr = (volatile uint8_t *)BANK1;
	}
	if (woken) {
		lcd_id_wake(&bus);
	}
	lcd_id_read(&bus, out);
	__DSB();
	if (rs != NULL) {
		pin_release(rs);
	}
}

static void combo_pass(lcd_id_t (*out)[2][STM32_LCD_PROBE_MAX_RS], bool woken)
{
	for (uint8_t e = 0; e < cfg->en_count; e++) {
		const stm32_lcd_pin_t *en = &cfg->en[e];
		for (uint8_t level = 0; level < 2; level++) {
			stm32_pin_out(en->port, en->pin, level != 0, false);
			hal_delay_ms(EN_SETTLE_MS);
			for (uint8_t k = 0; k < cfg->rs_count; k++) {
				if (!same_pin(en, &cfg->rs[k])) {
					read_through(&out[e][level][k], &cfg->rs[k], woken);
				}
			}
			pin_release(en);
		}
	}
}

static void rec_add(const lcd_id_t *r)
{
	uint8_t v;
	if (lcd_id_uniform(r, &v)) {
		return;
	}
	for (uint8_t i = 0; i < rec_count; i++) {
		if (lcd_id_equal(recs[i], r)) {
			return;
		}
	}
	if (rec_count < MAX_RECS) {
		recs[rec_count++] = r;
	} else {
		rec_overflow = true;
	}
}

static void recs_build(void)
{
	rec_count = 0;
	rec_overflow = false;
	rec_add(&base);
	for (uint8_t e = 0; e < cfg->en_count; e++) {
		for (uint8_t level = 0; level < 2; level++) {
			for (uint8_t k = 0; k < cfg->rs_count; k++) {
				if (!same_pin(&cfg->en[e], &cfg->rs[k])) {
					rec_add(&cold[e][level][k]);
					rec_add(&wake[e][level][k]);
				}
			}
		}
	}
}

void stm32_fsmc_lcd_probe(const stm32_lcd_probe_cfg_t *c)
{
	static stm32_lcd_probe_cfg_t clamped;
	clamped = *c;
	if (clamped.rs_count > STM32_LCD_PROBE_MAX_RS) {
		clamped.rs_count = STM32_LCD_PROBE_MAX_RS;
	}
	if (clamped.en_count > STM32_LCD_PROBE_MAX_EN) {
		clamped.en_count = STM32_LCD_PROBE_MAX_EN;
	}
	cfg = &clamped;
	probed = false;

	stm32_pin_af(GPIOD, FSMC_CTRL_PORTD, FSMC_AF, false, GPIO_NOPULL);
	fsmc_init();		// NOE, NWE and NE1 high from here on: no panel selected
	static_pass();
	stm32_pin_af(GPIOD, STM32_FSMC_D0_D3, FSMC_AF, false, GPIO_PULLUP);
	stm32_pin_af(GPIOE, STM32_FSMC_D4_D7, FSMC_AF, false, GPIO_PULLUP);
	read_through(&base, NULL, false);
	combo_pass(cold, false);
	combo_pass(wake, true);
	stm32_pin_in(GPIOD, STM32_FSMC_D0_D3, cfg->data_rest_pull);
	stm32_pin_in(GPIOE, STM32_FSMC_D4_D7, cfg->data_rest_pull);
	recs_build();
	probed = true;
}

#if CONFIG_DEBUGLINK
// A result in two characters: the byte in hex when every byte is the same, r<n> for lcd.r<n>, r? past the last
static void code(const lcd_id_t *r, char out[3])
{
	static const char digits[] = "0123456789abcdef";
	uint8_t v;
	if (lcd_id_uniform(r, &v)) {
		out[0] = digits[v >> 4];
		out[1] = digits[v & 0xFu];
	} else {
		out[0] = 'r';
		out[1] = '?';
		for (uint8_t i = 0; i < rec_count; i++) {
			if (lcd_id_equal(recs[i], r)) {
				out[1] = (char)('0' + i);
			}
		}
	}
	out[2] = '\0';
}

// lcd.static, lcd.none, lcd.<en>l and lcd.<en>h per enable pin, lcd.r<n> per distinct result, lcd.rmore
bool stm32_fsmc_lcd_probe_view_line(uint8_t i, char *buf, uint8_t len)
{
	char c1[3], c2[3];
	size_t n;

	if (!probed) {
		return false;
	}
	if (i == 0) {
		n = dl_fmt(buf, len, "lcd.static=%02x", st_base);
		for (uint8_t k = 0; k < cfg->rs_count; k++) {
			n += dl_fmt(buf + n, len - n, ",%s:%02x/%02x", cfg->rs[k].name, st_lo[k], st_hi[k]);
		}
		return true;
	}
	if (i == 1) {
		code(&base, c1);
		dl_fmt(buf, len, "lcd.none=%s", c1);
		return true;
	}
	i = (uint8_t)(i - 2);
	if (i < cfg->en_count * 2u) {
		uint8_t e = i / 2u, level = i % 2u;
		n = dl_fmt(buf, len, "lcd.%s%c=", cfg->en[e].name, level ? 'h' : 'l');
		bool first = true;
		for (uint8_t k = 0; k < cfg->rs_count; k++) {
			if (same_pin(&cfg->en[e], &cfg->rs[k])) {
				continue;
			}
			code(&cold[e][level][k], c1);
			code(&wake[e][level][k], c2);
			n += dl_fmt(buf + n, len - n, "%s%s:%s>%s", first ? "" : ",", cfg->rs[k].name, c1, c2);
			first = false;
		}
		return true;
	}
	i = (uint8_t)(i - cfg->en_count * 2u);
	if (i < rec_count) {
		char hex[LCD_ID_HEX];
		lcd_id_hex(recs[i], hex, sizeof(hex));
		dl_fmt(buf, len, "lcd.r%u=%s", (unsigned)i, hex);
		return true;
	}
	if (i == rec_count && rec_overflow) {
		dl_fmt(buf, len, "lcd.rmore=1");
		return true;
	}
	return false;
}
#endif
