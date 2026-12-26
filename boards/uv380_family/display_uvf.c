// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// UV380 family display: 160x128 TFT on FSMC bank 1 (8-bit on D0-D7), PWM backlight (docs/spec/hardware-dm1701.md 2.4,
// 2.5, 3.2, 3.3, 9, 10.1). The DM-1701's lens hides 8 rows, the MD-UV380 shows all 128 (hardware-mduv380.md 4): board.mk
// says how many with UVF_LCD_HIDDEN_ROWS. The backlight pin is the board's (PD8, or PC6 on the 10 W radio)
//
// The LCD data lines D0-D7 are also the keypad columns. Every LCD burst holds uvf_lcdbus_lock(), and starts by
// calling uvf_lcd_pins_fsmc() itself, so the keypad scan may leave the lines in GPIO mode when it unlocks. Each
// burst ends with CS high and a 0x00 write to the data address so the lines rest low for the next key scan.
#include "uvf.h"
#include "FreeRTOS.h"
#include "config.h"
#include "pins.h"
#include "hal_time.h"
#include "display/st7735/st7735.h"
#include "backlight_uvf.h"
#include "timing_uvf.h"


#define LCD_AF		12	// GPIO_AF12_FSMC
#define LCD_CTRL_PORTD	(GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_12)	// NOE, NWE, A17 (RS)

#ifndef UVF_LCD_HIDDEN_ROWS
#error "board.mk: UVF_LCD_HIDDEN_ROWS (the panel rows the radio's lens hides)"
#endif
#define VISIBLE_W	160
#define VISIBLE_H	(128 - UVF_LCD_HIDDEN_ROWS)
#define HIDDEN_ROWS	UVF_LCD_HIDDEN_ROWS

// ---- FSMC bus ----

// Bank 1 SRAM, 16-bit bus (so HADDR bit 18 drives A17 = RS), byte writes on D0-D7. The phases as times (timing_uvf.h),
// the fields from the real HCLK (clock_math.h stm32_fsmc_btr, rounded up): address setup 2, NWE low 4 and turnaround
// 1 cycles at 72 MHz (13.9 ns), about 100-125 ns per byte, inside an 8080 write cycle; 4, 8 and 2 at 144 MHz. The
// hardware's own cycle of NWE high at the end of a write is one HCLK at any clock (13.9 ns at 72, 6.9 ns at 144)
static const stm32_fsmc_ns_t lcd_timing = {
	.addset_ns = UVF_LCD_ADDSET_NS, .datast_ns = UVF_LCD_DATAST_NS, .busturn_ns = UVF_LCD_BUSTURN_NS,
};

static void fsmc_init(void)
{
	uint32_t btr;

	(void)stm32_fsmc_btr(&lcd_timing, SystemCoreClock, &btr);	// every profile fits the fields (host test)
	__HAL_RCC_FSMC_CLK_ENABLE();
	FSMC_Bank1->BTCR[0] &= ~FSMC_BCR1_MBKEN;
	FSMC_Bank1->BTCR[1] = btr;
	// SRAM type, 16-bit width, writes enabled; bit 7 is reserved and kept at its reset value of 1
	FSMC_Bank1->BTCR[0] = FSMC_BCR1_MWID_0 | FSMC_BCR1_WREN | (1u << 7) | FSMC_BCR1_MBKEN;
}

static void set_af12(GPIO_TypeDef *port, uint16_t pins)
{
	for (uint32_t i = 0; i < 16; i++) {
		if ((pins & (1u << i)) == 0) {
			continue;
		}
		volatile uint32_t *afr = &port->AFR[i >> 3];
		uint32_t shift = (i & 7) * 4;
		*afr = (*afr & ~(0xFu << shift)) | ((uint32_t)LCD_AF << shift);
		port->OSPEEDR |= 3u << (i * 2);
		port->OTYPER &= ~(1u << i);
		port->PUPDR &= ~(3u << (i * 2));
		port->MODER = (port->MODER & ~(3u << (i * 2))) | (2u << (i * 2));
	}
}

// (Re)connect D0-D7 to the FSMC. Called at the start of every LCD burst, with the bus lock held
void uvf_lcd_pins_fsmc(void)
{
	uint32_t primask = __get_PRIMASK();
	__disable_irq();	// the port registers are shared with other pins on PD and PE
	set_af12(GPIOD, STM32_FSMC_D0_D3);
	set_af12(GPIOE, STM32_FSMC_D4_D7);
	__set_PRIMASK(primask);
}

// FSMC writes are posted: give the last one time to finish on the pins before CS moves. Eight turns of the loop at 72
// MHz, as many more as the clock is faster, so the wait is the same time at any profile (one write is about 110 ns)
#define SETTLE_SPINS	(8u * STM32_SYSCLK_MHZ / 72u)

static void bus_settle(void)
{
	__DSB();
	for (volatile uint32_t i = 0; i < SETTLE_SPINS; i++) {
	}
}

static void bus_begin(void)
{
	uvf_lcdbus_lock();
	uvf_lcd_pins_fsmc();
	PIN_WRITE(PIN_LCD_CS, false);
}

static void bus_end(void)
{
	bus_settle();
	PIN_WRITE(PIN_LCD_CS, true);
	__DSB();
	*LCD_DATA_ADDR = 0x00;	// panel deselected: only parks the shared lines low
	bus_settle();
	uvf_lcdbus_unlock();
}

static void bus_cmd(uint8_t c)
{
	*LCD_CMD_ADDR = c;
}

static void bus_data(const uint8_t *d, uint32_t n)
{
	volatile uint8_t *port = LCD_DATA_ADDR;
	for (uint32_t i = 0; i < n; i++) {
		*port = d[i];
	}
}

static void bus_pixels(const uint16_t *px, uint32_t n, bool swap_rb)
{
	volatile uint8_t *port = LCD_DATA_ADDR;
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
	PIN_WRITE(PIN_LCD_RST, level);
}

static const st7735_bus_t bus = {
	.begin = bus_begin,
	.end = bus_end,
	.cmd = bus_cmd,
	.data = bus_data,
	.pixels = bus_pixels,
	.reset = bus_reset,
	.delay_ms = hal_delay_ms,
};

static st7735_t panel = {
	.bus = &bus,
	.type = 0,
	.width = VISIBLE_W,
	.height = VISIBLE_H,
	.col_offset = 0,
	.row_offset = HIDDEN_ROWS,
};

static bool ready;
static int16_t factory = -1;	// the factory panel byte (security register 3, 0x1D), -1: not read or erased

// ---- Backlight: TIM1 paces two one-word DMA writes to the backlight port's BSRR (backlight_uvf.h) ----
// The update (DMA2 Stream5 channel 6) sets the pin, the CC1 match (DMA2 Stream1 channel 6) clears it: duty = CCR1 /
// period, two transfers per cycle at 2 kHz. 0 %, 100 % and any lit level during TX or open receive audio stop both and
// drive the pin steady.

#define BL_MASK		PIN_MASK(PIN_LCD_BACKLIGHT)

static uint32_t bl_set = BL_MASK;			// main SRAM, reachable by DMA2
static uint32_t bl_clear = (uint32_t)BL_MASK << 16;
static bool bl_running;
static uint8_t bl_percent;	// the brightness set last
static bool bl_tx, bl_rx_open;

static void bl_stream_stop(DMA_Stream_TypeDef *st)
{
	st->CR &= ~DMA_SxCR_EN;
	while (st->CR & DMA_SxCR_EN) {
	}
}

static void bl_stream_start(DMA_Stream_TypeDef *st, uint32_t *word, uint32_t prio)
{
	st->PAR = (uint32_t)&PIN_PORT(PIN_LCD_BACKLIGHT)->BSRR;
	st->M0AR = (uint32_t)word;
	st->NDTR = 1;
	st->FCR = 0;	// direct mode
	st->CR = (6u << DMA_SxCR_CHSEL_Pos) | prio | DMA_SxCR_MSIZE_1 | DMA_SxCR_PSIZE_1 | DMA_SxCR_CIRC |
		DMA_SxCR_DIR_0;
	st->CR |= DMA_SxCR_EN;
}

static void bl_dma_stop(void)
{
	bl_stream_stop(DMA2_Stream5);
	bl_stream_stop(DMA2_Stream1);
	DMA2->LIFCR = DMA_LIFCR_CTCIF1 | DMA_LIFCR_CHTIF1 | DMA_LIFCR_CTEIF1 | DMA_LIFCR_CDMEIF1 | DMA_LIFCR_CFEIF1;
	DMA2->HIFCR = DMA_HIFCR_CTCIF5 | DMA_HIFCR_CHTIF5 | DMA_HIFCR_CTEIF5 | DMA_HIFCR_CDMEIF5 | DMA_HIFCR_CFEIF5;
	bl_running = false;
}

static void bl_dma_start(void)
{
	DMA_RAM_OK(&bl_set);
	DMA_RAM_OK(&bl_clear);
	// Set above clear: on a priority tie the lower stream (1, the clear) wins, which could land it first at a low duty
	bl_stream_start(DMA2_Stream1, &bl_clear, DMA_SxCR_PL_1);
	bl_stream_start(DMA2_Stream5, &bl_set, DMA_SxCR_PL);
	bl_running = true;
}

static void bl_init(void)
{
	stm32_pin_out(PIN_PORT(PIN_LCD_BACKLIGHT), PIN_MASK(PIN_LCD_BACKLIGHT), false, false);
	__HAL_RCC_DMA2_CLK_ENABLE();
	__HAL_RCC_TIM1_CLK_ENABLE();
	bl_dma_stop();

	TIM1->CR1 = 0;
	TIM1->PSC = stm32_timer_psc(stm32_tim_apb2_hz(), UVF_BL_TIMER_HZ);	// 72 MHz counts at any profile
	TIM1->ARR = UVF_BL_PERIOD - 1;
	TIM1->CCR1 = 1;
	TIM1->CCMR1 = TIM_CCMR1_OC1PE;	// CC1 output compare, frozen, preloaded: a new duty starts at the next cycle
	TIM1->DIER = TIM_DIER_UDE | TIM_DIER_CC1DE;	// DMA requests on update (set) and CC1 match (clear)
	TIM1->EGR = TIM_EGR_UG;
	TIM1->CR1 = TIM_CR1_ARPE | TIM_CR1_CEN;
}

// The PWM at a compare value, or the pin steady at 0 and at the full period. Interrupts off. The compare is preloaded,
// so a new duty starts at the next cycle
static void bl_drive(uint16_t cmp)
{
	if (ready) {
		TIM1->CCR1 = cmp;
	}
	if (!ready || cmp == 0 || cmp >= UVF_BL_PERIOD) {
		if (bl_running) {
			bl_dma_stop();
		}
		PIN_WRITE(PIN_LCD_BACKLIGHT, cmp > 0);
	} else {
		if (!bl_running) {
			bl_dma_start();
		}
	}
}

// The brightness, or fully on during TX or open receive audio (uvf_backlight_rx). Called from the backlight's task, the
// radio's tx and the radio task's rx_open, where the pin is steady before the PA or receive audio comes on. Interrupts
// off before bl_tx and bl_rx_open are read: a key-up between the two would leave the PWM on for the transmission
static void bl_apply(void)
{
	uint32_t primask = __get_PRIMASK();
	__disable_irq();
	bl_drive(uvf_bl_compare(bl_percent, bl_tx || bl_rx_open));
	__set_PRIMASK(primask);
}

// 0 = off, 100 or more = fully on, otherwise PWM duty in percent
static void set_backlight(uint8_t percent)
{
	bl_percent = percent;
	bl_apply();
}

#if CONFIG_BACKLIGHT_TEST
static void set_backlight_raw(uint16_t value)
{
	if (!ready) {
		return;
	}
	uint32_t primask = __get_PRIMASK();
	__disable_irq();
	bl_drive(value > UVF_BL_PERIOD || (value != 0 && (bl_tx || bl_rx_open)) ? UVF_BL_PERIOD : value);	// as bl_apply
	__set_PRIMASK(primask);
}

static uint16_t backlight_raw(void)
{
	return ready ? (uint16_t)TIM1->CCR1 : 0;
}

// The prescaler is buffered: it takes effect at the next update event, within one period
static uint32_t set_backlight_rate(uint8_t i)
{
	if (i >= UVF_BL_RATES) {
		i = UVF_BL_RATES - 1u;
	}
	if (ready) {
		// The divisors are of the 72 MHz count clock (UVF_BL_TIMER_HZ), whatever clocks the timer
		TIM1->PSC = stm32_timer_psc(stm32_tim_apb2_hz(), UVF_BL_TIMER_HZ / uvf_bl_div[i]);
	}
	return uvf_bl_rate_hz(i);
}
#endif

void uvf_backlight_tx(bool tx)
{
	if (tx != bl_tx) {
		bl_tx = tx;
		bl_apply();
	}
}

void uvf_backlight_rx(bool open)
{
	if (open != bl_rx_open) {
		bl_rx_open = open;
		bl_apply();
	}
}

// ---- hal_display_t ----

static void init(void)
{
	uint8_t type = 0;

	stm32_pin_out(PIN_PORT(PIN_LCD_CS), PIN_MASK(PIN_LCD_CS), true, false);
	stm32_pin_out(PIN_PORT(PIN_LCD_RST), PIN_MASK(PIN_LCD_RST), true, false);
	stm32_pin_af(GPIOD, LCD_CTRL_PORTD, LCD_AF, false, GPIO_NOPULL);
	stm32_gpio_clock(GPIOE);
	fsmc_init();
	bl_init();

	factory = -1;
	if (stm32_spi_flash_read_security(3, 0x1D, &type, 1) && type != 0xFF) {
		factory = type;
	} else {
		type = 0;	// not read, or erased: says nothing
	}
	// hardware-dm1701.md 9.2: what each factory type means is the radio's (the DM-1701 runs its type 2 as type 3 in RGB
	// order, the MD-UV380 keeps every type and is always RGB)
	panel.type = uvf_variant.panel_type[type & 3] & 3;
	panel.force_rgb = uvf_variant.panel_rgb[type & 3];
	st7735_init(&panel);
	ready = true;
}

static void flush(const void *fb, const uint16_t *palette, uint16_t y0, uint16_t y1)
{
	if (!ready || fb == NULL) {
		return;
	}
	st7735_write_rows_indexed(&panel, (const uint8_t *)fb, palette, y0, y1);
}

// What init chose the panel's type from (the support info): the factory byte as read, nothing from the bus
static void panel_info(hal_display_panel_t *p)
{
	p->factory = factory;
	p->type = panel.type;
	p->source = factory >= 0 ? "factory" : "default";
}

const hal_display_t uvf_display = {
	// Safe area from the build (the board's config.mk)
	.inset_top = DISPLAY_INSET_TOP, .inset_bottom = DISPLAY_INSET_BOTTOM,
	.inset_left = DISPLAY_INSET_LEFT, .inset_right = DISPLAY_INSET_RIGHT,
	.width = VISIBLE_W,
	.height = VISIBLE_H,
	.bpp = 4,
	.init = init,
	.flush_indexed = flush,
	.set_backlight = set_backlight,
#if CONFIG_BACKLIGHT_TEST
	.backlight_raw_max = UVF_BL_PERIOD,
	.set_backlight_raw = set_backlight_raw,
	.backlight_raw = backlight_raw,
	.backlight_rates = UVF_BL_RATES,
	.backlight_rate_std = UVF_BL_RATE_STD,
	.set_backlight_rate = set_backlight_rate,
#endif
	.panel = panel_info,
};

uint8_t uvf_display_panel_type(void)
{
	return panel.type;
}
