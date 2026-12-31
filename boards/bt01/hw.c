// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: pins, serial ports, beeps, backlight and the watchdog, on the platform's drivers
#include "pins.h"
#include "board.h"
#include "hal_watchdog.h"
#include "app/watchdog.h"
#include "crash/crash.h"
#include "usb/usb_device.h"
#include "FreeRTOS.h"
#include "task.h"
#include "hw.h"
#include "lcd_bus.h"
#include "nr.h"
#include "dlink.h"

#define UART_PRIORITY	5u	// above USB's: a byte takes 87 us at 115200 baud
#define TONE_PRIORITY	7u

// From any context (board.h). A mic has no transmitter: only the speaker amplifier goes off
void board_rf_safe(void)
{
	mcu_pin_force(PIN_AMP_OFF, true);
}

// The power key still powers the mic here (it is held to turn it on), and the BL2 set the latch; a start without the
// BL2's would lose the supply as the key is let go, so it is set again first
void board_early_init(void)
{
	mcu_jtag_release();			// PA15, PB3 and PB4
	mcu_pin_out(PIN_POWER_LATCH, true, false);
	led_set(2);				// the first sign of life: red, then green once the crystal and the PLL run
	if (mcu_clock_init(BT01_CRYSTAL_HZ, BT01_CORE_HZ)) {
		led_set(1);
	}
	mcu_dac_init(DAC_BACKLIGHT);
	backlight(200);

	mcu_pin_in(PIN_POWER_KEY, MCU_PULL_DOWN);
	mcu_pin_analog(GPIOA, MCU_PIN(ADC_BATTERY) | MCU_PIN(ADC_SIDE_KEYS));
	mcu_pin_af(GPIOA, MCU_PIN(2) | MCU_PIN(9), 7, false);
	mcu_pin_rx(GPIOA, MCU_PIN(3) | MCU_PIN(10), 7, MCU_PULL_UP);
	mcu_pin_out(PIN_BT_ENABLE, false, false);	// link.c turns it on
	lcd_bus_pins();
	mcu_pin_out(PIN_FLASH_CS, true, false);
	mcu_pin_in(GPIOB, MCU_PIN(10), MCU_PULL_UP);	// not identified: held high, never driven
	mcu_pin_in(GPIOC, 0x000Fu, MCU_PULL_UP);
	mcu_pin_analog(GPIOC, MCU_PIN(4));
	mcu_pin_in(PIN_PTT, MCU_PULL_UP);
	mcu_pin_in(GPIOC, MCU_PIN(13), MCU_PULL_UP);	// not identified: as PB10
	nr_pins();
}

// ---- time and the watchdog ----
// Fed by the mic's task, not the idle task: a task that waits for good is as stuck as one that spins
static volatile uint32_t fed_ms;

void wdg_kick(void)
{
	if (!dl_wdg_starved()) {	// a debug link watchdog test stops the feeds
		hal_watchdog_feed();
		fed_ms = hal_millis();
	}
}

void delay_ms(uint32_t ms)
{
	while (ms != 0u) {
		uint32_t n = ms < 500u ? ms : 500u;
		hal_delay_ms(n);
		wdg_kick();
		ms -= n;
	}
}

void vApplicationIdleHook(void);
void vApplicationIdleHook(void)
{
	hal_idle_wait();
}

// From the tick interrupt (platform/cortexm/dwt_time.c), as core/app/watchdog.c's on a radio: the uptime the next start
// reports, and a record of the hang shortly before the watchdog's reset (docs/spec/crash-log.md 1.1)
void watchdog_tick(void)
{
	uint32_t now = hal_millis();
	uint32_t timeout = hal_watchdog_timeout_ms();
	crash_alive(now);
	if (fed_ms != 0u && timeout != 0u && now - fed_ms >= timeout - timeout / 4u) {
		hal_crash_hang(CRASH_KIND_HANG, now - fed_ms);
	}
}

void sys_reset(uint8_t why)
{
	(void)crash_reboot(&mcu_system, HAL_REBOOT_NORMAL, why);
	NVIC_SystemReset();
}

// ---- the serial ports: received by interrupt into a ring, sent by polling ----
#define RXQ 1024u
static volatile uint8_t rxq[2][RXQ];
static volatile uint16_t rxh[2], rxt[2];

static void uart_rx(int p, mcu_uart_t *u)
{
	int32_t c = mcu_uart_take(u);
	if (c >= 0) {
		uint16_t h = rxh[p], n = (uint16_t)((h + 1u) % RXQ);
		if (n != rxt[p]) {
			rxq[p][h] = (uint8_t)c;
			rxh[p] = n;
		}
	}
}

void MCU_USART1_HANDLER(void)
{
	uart_rx(PORT_CABLE, MCU_USART1);
}

void MCU_USART2_HANDLER(void)
{
	uart_rx(PORT_BT, MCU_USART2);
}

void uart_put(int port, const void *b, unsigned n)
{
	const uint8_t *s = b;
	for (unsigned i = 0; i < n; i++) {
		mcu_uart_put(port == PORT_BT ? MCU_USART2 : MCU_USART1, s[i]);
	}
}

int uart_get(int port)
{
	uint16_t t = rxt[port];
	if (t == rxh[port]) {
		return -1;
	}
	int c = rxq[port][t];
	rxt[port] = (uint16_t)((t + 1u) % RXQ);
	return c;
}

void hw_start(void)
{
	mcu_adc_init();
	NVIC_SetPriority(MCU_USART1_IRQn, UART_PRIORITY);
	NVIC_SetPriority(MCU_USART2_IRQn, UART_PRIORITY);
	mcu_uart_start(MCU_USART1, 115200u, true);
	mcu_uart_start(MCU_USART2, 115200u, true);
	NVIC_EnableIRQ(MCU_USART1_IRQn);
	NVIC_EnableIRQ(MCU_USART2_IRQn);
}

// ---- analog ----
uint16_t adc_read(unsigned ch)
{
	return mcu_adc_read((uint8_t)ch);
}

void backlight(uint8_t level)
{
	mcu_dac_write(DAC_BACKLIGHT, (uint16_t)(level << 4));
}

void led_set(int mode)
{
	if (mode == 0) {
		mcu_pin_in(PIN_LED, MCU_PULL_NONE);
	} else {
		mcu_pin_out(PIN_LED, mode == 2, false);
	}
}

// The beeps: a 16-step sine on the DAC (its output buffer off), stepped by TIM2, into the speaker amp. Level 1-8 (8 =
// 2.2 of the DAC's 4 thousand steps, peak to peak)
static const uint8_t sine[16] = {0, 7, 26, 55, 90, 125, 154, 173, 180, 173, 154, 125, 90, 55, 26, 7};
static volatile uint8_t tone_i, tone_level;

void MCU_TIM2_HANDLER(void)
{
	MCU_TIM_SR(MCU_TIM(2)) = 0;
	tone_i = (uint8_t)((tone_i + 1u) & 15u);
	mcu_dac0_put((uint16_t)((sine[tone_i] * tone_level >> 3) * 12u));
}

void tone_stop(void)
{
	if (!mcu_tim_clocked(2)) {
		return;			// no beep yet
	}
	MCU_TIM_CR1(MCU_TIM(2)) = 0;
	NVIC_DisableIRQ(MCU_TIM2_IRQn);
	mcu_dac0_put(0);
}

void tone_start(uint32_t hz, uint8_t level)
{
	if (!mcu_tim_clocked(2)) {
		mcu_tim_clock_on(2);
		DAC_CTL |= DAC_CTL_DBOFF0;	// the DAC's clock is on for the backlight
		mcu_dac_init(DAC_TONE);
		NVIC_SetPriority(MCU_TIM2_IRQn, TONE_PRIORITY);
	}
	tone_stop();
	tone_i = 0;
	tone_level = level > 8u ? 8u : level;
	MCU_TIM_PSC(MCU_TIM(2)) = 0;
	MCU_TIM_ARR(MCU_TIM(2)) = SystemCoreClock / (16u * hz) - 1u;
	MCU_TIM_EGR(MCU_TIM(2)) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(MCU_TIM(2)) = 0;
	MCU_TIM_DIER(MCU_TIM(2)) = MCU_TIM_DIER_UIE;
	NVIC_ClearPendingIRQ(MCU_TIM2_IRQn);
	NVIC_EnableIRQ(MCU_TIM2_IRQn);
	MCU_TIM_CR1(MCU_TIM(2)) = MCU_TIM_CR1_CEN;
}

void amp_set(bool on)
{
	mcu_pin_write(PIN_AMP_OFF, !on);
}

void bt_power(bool on)
{
	mcu_pin_write(PIN_BT_ENABLE, on);
}

void power_hold(bool on)
{
	mcu_pin_write(PIN_POWER_LATCH, on);
}

// SWD's pins become GPIO: PA13 high (the mic's audio enable), PA14 the second PTT input
void hw_late(void)
{
	mcu_swd_release();
	mcu_pin_out(PIN_AUDIO_ENABLE, true, false);
	mcu_pin_in(PIN_PTT2, MCU_PULL_UP);
}

bool usb_ready(void)
{
	return usb_cdc_stream.present();
}
