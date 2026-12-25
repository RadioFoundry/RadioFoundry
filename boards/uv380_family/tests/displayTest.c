// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The UV380 family's backlight (display_uvf.c) on registers in memory: the pin is steady while the radio transmits or
// plays receive audio, also when that starts in the middle of a brightness change from another task
#include <stdio.h>
#include <string.h>
#include "../display_uvf.c"

GPIO_TypeDef test_gpio[5];
TIM_TypeDef test_tim1;
DMA_TypeDef test_dma2;
DMA_Stream_TypeDef test_stream1, test_stream5;
FSMC_Bank1_TypeDef test_fsmc;
const uvf_variant_t uvf_variant = { .panel_type = { 0, 1, 2, 3 } };	// the MD-UV380's

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// The radio task has the higher priority: it can run up to the moment the UI's task turns interrupts off
static void (*preempt)(void);
static bool pin;

void __disable_irq(void)
{
	void (*run)(void) = preempt;
	preempt = NULL;
	if (run != NULL)
		run();
}
uint32_t __get_PRIMASK(void) { return 0; }
void __set_PRIMASK(uint32_t primask) { (void)primask; }
void stm32_pin_write(GPIO_TypeDef *port, uint32_t mask, bool level)
{
	if (port == PIN_PORT(PIN_LCD_BACKLIGHT) && mask == PIN_MASK(PIN_LCD_BACKLIGHT))
		pin = level;
}
void stm32_pin_out(GPIO_TypeDef *p, uint32_t m, bool level, bool od) { (void)p; (void)m; (void)level; (void)od; }
void stm32_pin_af(GPIO_TypeDef *p, uint32_t m, uint32_t af, bool od, uint32_t pull) { (void)p; (void)m; (void)af; (void)od; (void)pull; }
void stm32_gpio_clock(GPIO_TypeDef *port) { (void)port; }
// The factory panel byte (security register 3, 0x1D); -1: the chip doesn't answer the read
static int panel_byte = -1;
bool stm32_spi_flash_read_security(uint8_t reg, uint32_t addr, void *buf, uint32_t len)
{
	if (panel_byte < 0 || reg != 3 || addr != 0x1D || len != 1)
		return false;
	*(uint8_t *)buf = (uint8_t)panel_byte;
	return true;
}
void hal_delay_ms(uint32_t ms) { (void)ms; }
void uvf_lcdbus_lock(void) {}
void uvf_lcdbus_unlock(void) {}
void st7735_init(const st7735_t *p) { (void)p; }
void st7735_write_rows_indexed(const st7735_t *p, const uint8_t *fb, const uint16_t *palette, uint16_t y0, uint16_t y1)
{
	(void)p; (void)fb; (void)palette; (void)y0; (void)y1;
}

static bool pwm(void) { return (test_stream1.CR & DMA_SxCR_EN) != 0 && (test_stream5.CR & DMA_SxCR_EN) != 0; }
static void key_up(void) { uvf_backlight_tx(true); }
static void audio_opens(void) { uvf_backlight_rx(true); }

int main(void)
{
	uvf_display.init();
	uvf_display.set_backlight(30);
	CHECK(pwm() && test_tim1.CCR1 == uvf_bl_compare(30, false));
	uvf_backlight_tx(true);
	CHECK(!pwm() && pin);
	uvf_backlight_tx(false);
	CHECK(pwm());
	uvf_display.set_backlight(0);
	CHECK(!pwm() && !pin);

	// The key-up or the receive audio starts while the UI's task sets the brightness
	preempt = key_up;
	uvf_display.set_backlight(30);
	CHECK(!pwm() && pin);
	uvf_backlight_tx(false);
	CHECK(pwm());
	preempt = audio_opens;
	uvf_display.set_backlight(60);
	CHECK(!pwm() && pin);
	uvf_backlight_rx(false);
	CHECK(pwm() && test_tim1.CCR1 == uvf_bl_compare(60, false));

	// A raw duty from the debug link while transmitting or playing audio: the pin stays steady
	uvf_backlight_tx(true);
	uvf_display.set_backlight_raw(1000);
	CHECK(!pwm() && pin);
	uvf_backlight_tx(false);
	uvf_backlight_rx(true);
	uvf_display.set_backlight_raw(1);
	CHECK(!pwm() && pin);
	uvf_display.set_backlight_raw(0);
	CHECK(!pwm() && !pin);
	uvf_backlight_rx(false);
	uvf_display.set_backlight_raw(1000);
	CHECK(pwm() && test_tim1.CCR1 == 1000);

	// The panel type from the factory byte; erased (0xFF) says nothing, as an unread byte: type 0
	static const struct { int byte; uint8_t type; const char *source; } panels[] = {
		{ -1, 0, "default" }, { 0x02, 2, "factory" }, { 0x03, 3, "factory" }, { 0xFF, 0, "default" },
	};
	for (unsigned i = 0; i < sizeof(panels) / sizeof(panels[0]); i++) {
		hal_display_panel_t info;
		panel_byte = panels[i].byte;
		uvf_display.init();
		uvf_display.panel(&info);
		CHECK(uvf_display_panel_type() == panels[i].type && strcmp(info.source, panels[i].source) == 0);
	}

	printf("displayTest: %s\n", failures == 0 ? "passed" : "FAILED");
	return failures != 0;
}
